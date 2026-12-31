#include "testsession.h"
#include "game.h"
#include "overlay.h"
#include <shlobj.h>
#include <stdio.h>
#include <string.h>
#include <algorithm>

#pragma comment(lib, "shell32.lib")
void Log(const char* fmt, ...);

namespace testsession {
namespace {
bool g_requested = false, g_installed = false;
bool g_guardInstalled = false;
unsigned g_redirects = 0, g_blocked = 0;
char g_dir[MAX_PATH] = "", g_source[MAX_PATH] = "", g_save[MAX_PATH] = "";
char g_moved[MAX_PATH] = "";   // B123: the save folder another mod moved out of LocalAppData ("" = not moved)
const char* g_reason = "SET DebugMenu = 1 IN NFSU2Pursuit.ini AND RESTART FOR AN ISOLATED CAREER COPY";
char g_recent[128][768] = {};
unsigned g_line = 0;
SRWLOCK g_recentLock = SRWLOCK_INIT;
SRWLOCK g_audioLock = SRWLOCK_INIT;
char g_audioHistory[48][256] = {};
unsigned g_audioLine = 0;
using FolderFn = HRESULT(WINAPI*)(HWND, int, HANDLE, DWORD, LPSTR);
using CreateFn = HANDLE(WINAPI*)(LPCSTR, DWORD, DWORD, LPSECURITY_ATTRIBUTES, DWORD, DWORD, HANDLE);
FolderFn g_folder = nullptr, g_lateFolder = nullptr;
CreateFn g_create = nullptr;

bool Path(char* out, const char* parent, const char* child) {
    // Leave room for U2's own fixed-size save-path suffixes.
    return _snprintf_s(out, MAX_PATH, _TRUNCATE, "%s\\%s", parent, child) > 0 && strlen(out) < 210;
}
bool Mkdir(const char* path) {
    if (!CreateDirectoryA(path, nullptr) && GetLastError() != ERROR_ALREADY_EXISTS) return false;
    const DWORD a = GetFileAttributesA(path);
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY) && !(a & FILE_ATTRIBUTE_REPARSE_POINT);
}
bool CopyTree(const char* from, const char* to) {
    const DWORD attr = GetFileAttributesA(from);
    if (attr == INVALID_FILE_ATTRIBUTES)
        return GetLastError() == ERROR_FILE_NOT_FOUND || GetLastError() == ERROR_PATH_NOT_FOUND;
    if (!(attr & FILE_ATTRIBUTE_DIRECTORY) || (attr & FILE_ATTRIBUTE_REPARSE_POINT) || !Mkdir(to)) return false;
    char pattern[MAX_PATH];
    if (!Path(pattern, from, "*")) return false;
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA(pattern, &fd);
    if (h == INVALID_HANDLE_VALUE) return GetLastError() == ERROR_FILE_NOT_FOUND;
    bool ok = true;
    do {
        if (!strcmp(fd.cFileName, ".") || !strcmp(fd.cFileName, "..")) continue;
        char src[MAX_PATH], dst[MAX_PATH];
        if ((fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) || !Path(src, from, fd.cFileName) ||
            !Path(dst, to, fd.cFileName)) { ok = false; break; }
        ok = (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) ? CopyTree(src, dst) : !!CopyFileA(src, dst, TRUE);
        if (!ok) break;
    } while (FindNextFileA(h, &fd));
    if (ok && GetLastError() != ERROR_NO_MORE_FILES) ok = false;
    FindClose(h);
    return ok;
}

// Only the executable's import is changed; our own Shell32/Kernel32 imports stay normal.
// Chain existing executable import wrappers (Ultimate ASI Loader wraps CreateFileA).
// Do not replace their implementation or patch another module's imports.
bool Import(const char* name, void* replacement, void** previous) {
    BYTE* base = reinterpret_cast<BYTE*>(GetModuleHandleA(nullptr));
    auto* nt = reinterpret_cast<IMAGE_NT_HEADERS*>(base + reinterpret_cast<IMAGE_DOS_HEADER*>(base)->e_lfanew);
    auto& dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    for (auto* d = reinterpret_cast<IMAGE_IMPORT_DESCRIPTOR*>(base + dir.VirtualAddress); d->Name; ++d) {
        if (!d->OriginalFirstThunk) continue;
        auto* names = reinterpret_cast<IMAGE_THUNK_DATA*>(base + d->OriginalFirstThunk);
        auto* funcs = reinterpret_cast<IMAGE_THUNK_DATA*>(base + d->FirstThunk);
        for (; names->u1.AddressOfData; ++names, ++funcs) {
            if (IMAGE_SNAP_BY_ORDINAL(names->u1.Ordinal)) continue;
            auto* n = reinterpret_cast<IMAGE_IMPORT_BY_NAME*>(base + names->u1.AddressOfData);
            if (strcmp(reinterpret_cast<char*>(n->Name), name)) continue;
            void* original = reinterpret_cast<void*>(funcs->u1.Function);
            MEMORY_BASIC_INFORMATION mem{};
            if (!VirtualQuery(original, &mem, sizeof(mem)) || mem.State != MEM_COMMIT ||
                !(mem.Protect & (PAGE_EXECUTE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY))) return false;
            char module[MAX_PATH] = "unknown"; HMODULE owner = nullptr;
            if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                  reinterpret_cast<const char*>(original), &owner)) GetModuleFileNameA(owner, module, MAX_PATH);
            DWORD prot;
            if (!VirtualProtect(&funcs->u1.Function, sizeof(void*), PAGE_READWRITE, &prot)) return false;
            *previous = original;
            funcs->u1.Function = reinterpret_cast<ULONG_PTR>(replacement);
            VirtualProtect(&funcs->u1.Function, sizeof(void*), prot, &prot);
            Log("DB1 sandbox: chained %s import %p in %s", name, original, module);
            return true;
        }
    }
    return false;
}
HRESULT WINAPI Folder(HWND wnd, int csidl, HANDLE token, DWORD flags, LPSTR out) {
    if ((csidl & 0xFF) != CSIDL_LOCAL_APPDATA) return g_folder(wnd, csidl, token, flags, out);
    if (!out) return E_INVALIDARG;
    strcpy_s(out, MAX_PATH, g_dir);
    ++g_redirects;
    Log("DB1 sandbox: redirected U2 LocalAppData request %u to %s", g_redirects, g_dir);
    return S_OK;
}
// B123 (GitHub issue 7): installed over another mod's hook of U2's LocalAppData request (WidescreenFix's
// CustomUserFilesDirectoryInGameDir: a direct call in place of U2's call of the import; or the import, after ours).
// A function of its own, because that hook may call Folder for the other folders.
HRESULT WINAPI LateFolder(HWND wnd, int csidl, HANDLE token, DWORD flags, LPSTR out) {
    if ((csidl & 0xFF) != CSIDL_LOCAL_APPDATA) return g_lateFolder(wnd, csidl, token, flags, out);
    return Folder(wnd, csidl, token, flags, out);
}
bool Under(const char* full, const char* root) {
    const size_t n = strlen(root);
    return n && !_strnicmp(full, root, n) && (full[n] == '\\' || full[n] == '/' || !full[n]);
}
HANDLE WINAPI Create(LPCSTR path, DWORD access, DWORD share, LPSECURITY_ATTRIBUTES sa, DWORD disposition,
                     DWORD flags, HANDLE templ) {
    char full[MAX_PATH];
    if (path && GetFullPathNameA(path, MAX_PATH, full, nullptr) < MAX_PATH) {
        if (Under(full, g_source) || Under(full, g_moved)) {
            ++g_blocked;
            Log("DB1 sandbox: BLOCKED production profile access %s access=%08X disposition=%u", full, access, disposition);
            SetLastError(ERROR_ACCESS_DENIED);
            return INVALID_HANDLE_VALUE;
        }
    }
    return g_create(path, access, share, sa, disposition, flags, templ);
}
constexpr DWORD kFolderCall = 0x4A9C57;   // U2's only LocalAppData request: call [0x7832DC] (FF 15)
void* FolderCallTarget() {
    const BYTE* p = reinterpret_cast<const BYTE*>(kFolderCall);
    if (p[0] == 0xFF && p[1] == 0x15) return **reinterpret_cast<void** const*>(p + 2);
    if (p[0] == 0xE8 && p[5] == 0x90) return reinterpret_cast<void*>(kFolderCall + 5 + *reinterpret_cast<const DWORD*>(p + 1));
    return nullptr;
}
bool FolderIsOurs() {
    void* f = FolderCallTarget();
    return f == reinterpret_cast<void*>(&Folder) || (g_lateFolder && f == reinterpret_cast<void*>(&LateFolder));
}
bool NativeRootMatches() {
    // U2 0x4A9CA2..0x4A9CAF -> 0x6FC01E -> 0x6FCCFE:
    // filesystem [ [0x836498]+0x5C ], implementation [filesystem], root at +0x174.
    // 0x4A9C40 obtains LocalAppData, appends NFS Underground 2, and sets this root.
    __try {
        const BYTE* manager = game::Read<const BYTE*>(0x836498);
        const BYTE* fs = manager ? game::ReadAt<const BYTE*>(manager, 0x5C) : nullptr;
        const BYTE* impl = fs ? game::ReadAt<const BYTE*>(fs, 0) : nullptr;
        if (!impl) return false;
        char root[MAX_PATH];
        strncpy_s(root, reinterpret_cast<const char*>(impl + 0x174), _TRUNCATE);
        size_t len = strlen(root);
        while (len && (root[len - 1] == '\\' || root[len - 1] == '/')) root[--len] = 0;
        return !_stricmp(root, g_save);
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
}  // namespace

bool Init(char* statsIni, bool iniRequested) {
    const char* cmd = GetCommandLineA();
    g_requested = iniRequested || strstr(cmd, "-debugmenu") != nullptr || strstr(cmd, "-pursuittest") != nullptr;
    if (!g_requested) return true;
    g_reason = "SANDBOX INITIALIZATION FAILED - SHORTCUTS LOCKED";
    char local[MAX_PATH], parent[MAX_PATH], leaf[64], ini[MAX_PATH];
    if (FAILED(SHGetFolderPathA(nullptr, CSIDL_LOCAL_APPDATA, nullptr, 0, local)) ||
        !Path(g_source, local, "NFS Underground 2") || !Path(parent, local, "NFSU2PursuitTests") || !Mkdir(parent)) return false;
    sprintf_s(leaf, "%08X-%08X", GetCurrentProcessId(), GetTickCount());
    if (!Path(g_dir, parent, leaf) || !CreateDirectoryA(g_dir, nullptr) ||
        !Path(g_save, g_dir, "NFS Underground 2") || !CopyTree(g_source, g_save) || !Mkdir(g_save) ||
        !Path(ini, g_dir, "NFSU2PursuitStats.ini") || !CopyFileA(statsIni, ini, TRUE)) return false;
    g_folder = &SHGetFolderPathA;
    g_create = &CreateFileA;
    // Redirect discovery before profile loading. Ultimate ASI Loader temporarily
    // owns/restores CreateFileA while loading ASIs; install that guard on the first
    // game frame, after the loader has restored its executable import.
    if (!Import("SHGetFolderPathA", reinterpret_cast<void*>(&Folder), reinterpret_cast<void**>(&g_folder))) return false;
    strcpy_s(statsIni, MAX_PATH, ini);
    g_installed = true;
    Log("DB1 sandbox: process-lifetime career copy=%s stats=%s (never copied back)", g_save, ini);
    return true;
}
void AfterAsis() {
    if (!g_installed) return;
    void* now = FolderCallTarget();
    if (now == reinterpret_cast<void*>(&Folder)) return;
    if (!now) { Log("DB1 sandbox: U2's save folder request changed in an unknown way; debug menu stays locked"); return; }
    // Where does the other mod keep the saves? That career is the one to copy.
    char root[MAX_PATH] = "", full[MAX_PATH] = "", from[MAX_PATH] = "", dir[MAX_PATH] = "", save[MAX_PATH] = "";
    const HRESULT hr = reinterpret_cast<FolderFn>(now)(nullptr, CSIDL_LOCAL_APPDATA | CSIDL_FLAG_CREATE, nullptr, 0, root);
    const bool elsewhere = SUCCEEDED(hr) && root[0] && GetFullPathNameA(root, MAX_PATH, full, nullptr) < MAX_PATH && _stricmp(full, g_dir);
    if (elsewhere) {
        if (!Path(from, full, "NFS Underground 2") || !Path(dir, g_dir, "moved") || !CreateDirectoryA(dir, nullptr) ||
            !Path(save, dir, "NFS Underground 2") || !CopyTree(from, save) || !Mkdir(save)) {
            Log("DB1 sandbox: the career in %s could not be copied; debug menu stays locked", full);
            return;
        }
        strcpy_s(g_moved, from); strcpy_s(g_dir, dir); strcpy_s(g_save, save);
    }
    g_lateFolder = reinterpret_cast<FolderFn>(now);
    BYTE call[6] = {0xE8, 0, 0, 0, 0, 0x90};
    *reinterpret_cast<DWORD*>(call + 1) = DWORD(&LateFolder) - (kFolderCall + 5);
    DWORD prot;
    if (!VirtualProtect(reinterpret_cast<void*>(kFolderCall), sizeof(call), PAGE_EXECUTE_READWRITE, &prot)) return;
    memcpy(reinterpret_cast<void*>(kFolderCall), call, sizeof(call));
    VirtualProtect(reinterpret_cast<void*>(kFolderCall), sizeof(call), prot, &prot);
    FlushInstructionCache(GetCurrentProcess(), reinterpret_cast<void*>(kFolderCall), sizeof(call));
    Log("DB1 sandbox: another mod's save folder hook chained; career copied from %s", g_moved[0] ? g_moved : g_source);
}
void OnFrame() {
    if (g_installed && !g_guardInstalled)
        g_guardInstalled = Import("CreateFileA", reinterpret_cast<void*>(&Create), reinterpret_cast<void**>(&g_create));
}
bool Requested() { return g_requested; }
bool Ready() {
    // Confirm our executable imports still own the boundary after other ASIs load.
    return g_installed && g_guardInstalled && g_redirects && game::Read<void*>(0x7831D0) == reinterpret_cast<void*>(&Create) &&
        FolderIsOurs() && NativeRootMatches();
}
bool VerifyStorage() {
    if (!Ready()) return false;
    const auto nativeCreate = game::Read<CreateFn>(0x7831D0);
    // Exercise the installed boundary using a read-only directory open. If another
    // wrapper bypassed the guard, this probe still cannot mutate the real career.
    HANDLE denied = nativeCreate(g_source, GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                                 FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    bool guard = denied == INVALID_HANDLE_VALUE && GetLastError() == ERROR_ACCESS_DENIED;
    if (denied != INVALID_HANDLE_VALUE) CloseHandle(denied);
    char path[MAX_PATH], final[MAX_PATH + 8];
    if (!guard || !Path(path, g_dir, "storage-probe.txt")) return false;
    HANDLE f = nativeCreate(path, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    const char text[] = "DB1 isolated storage verification\r\n";
    DWORD bytes = 0;
    const DWORD n = GetFinalPathNameByHandleA(f, final, sizeof(final), FILE_NAME_NORMALIZED);
    const bool location = n && n < sizeof(final) && !_stricmp(!strncmp(final, "\\\\?\\", 4) ? final + 4 : final, path);
    const bool write = location && WriteFile(f, text, sizeof(text) - 1, &bytes, nullptr) && bytes == sizeof(text) - 1 && FlushFileBuffers(f);
    CloseHandle(f);
    Log("DB1 storage verification: production-read-denied=%d sandbox-final-path=%d write-flushed=%d path=%s",
        int(guard), int(location), int(write), path);
    return guard && location && write;
}
const char* Reason() {
    if (Ready()) return "CAREER COPY + NATIVE SAVE ROOT + SEPARATE MOD STATS VERIFIED";
    if (!g_installed) return g_reason;
    if (g_redirects && !NativeRootMatches()) return "UNAVAILABLE: ANOTHER MOD MOVED THE SAVE FOLDER (WIDESCREENFIX: SET CustomUserFilesDirectoryInGameDir = 0)";
    if (g_guardInstalled && !g_redirects && game::Read<int>(game::kGameFlowManager) >= 3)
        return "UNAVAILABLE: ANOTHER MOD CHANGED THE SAVE FOLDER (WIDESCREENFIX: SET CustomUserFilesDirectoryInGameDir = 0)";
    return "WAITING FOR VERIFIED U2 SANDBOX SAVE ROOT";
}
const char* Directory() { return g_dir; }
void LogReady() {
    Log("DB1 sandbox: ready=%d redirected=%u blocked=%u root=%s reason=%s", int(Ready()), g_redirects, g_blocked,
        g_save, Reason());
    Log("DB1 boundary: create=%p/%p folder=%p/%p native-root=%d", game::Read<void*>(0x7831D0),
        reinterpret_cast<void*>(&Create), game::Read<void*>(0x7832DC), reinterpret_cast<void*>(&Folder), int(NativeRootMatches()));
}
void Record(const char* line) {
    AcquireSRWLockExclusive(&g_recentLock);
    strncpy_s(g_recent[g_line++ % 128], line, _TRUNCATE);
    ReleaseSRWLockExclusive(&g_recentLock);
}
void AudioEvent(const char* backend, const char* state, int cue, const char* reason) {
    SYSTEMTIME t; GetLocalTime(&t);
    char line[256];
    AcquireSRWLockExclusive(&g_audioLock);
    sprintf_s(line, "DB17 #%u %02u:%02u:%02u.%03u %s %s cue=%d: %.120s", ++g_audioLine,
        t.wHour, t.wMinute, t.wSecond, t.wMilliseconds, backend, state, cue, reason);
    strcpy_s(g_audioHistory[(g_audioLine - 1) % 48], line);
    ReleaseSRWLockExclusive(&g_audioLock);
    Log("%s; audible=UNVERIFIED", line);
}
int AudioHistory(char out[][256], int maximum) {
    if (!out || maximum <= 0) return 0;
    AcquireSRWLockShared(&g_audioLock);
    const unsigned count = std::min(g_audioLine, unsigned(std::min(maximum, 48)));
    for (unsigned i = 0; i < count; ++i) strcpy_s(out[i], 256, g_audioHistory[(g_audioLine - count + i) % 48]);
    ReleaseSRWLockShared(&g_audioLock);
    return int(count);
}
bool Capture(const char* iniPath, const char* label) {
    char prefix[MAX_PATH], path[MAX_PATH];
    SYSTEMTIME t; GetLocalTime(&t);
    char base[MAX_PATH]; strcpy_s(base, iniPath);
    char* end = strrchr(base, '\\');
    if (!end) return false;
    end[1] = 0;
    if (_snprintf_s(prefix, _TRUNCATE, "%sincident-%04d%02d%02d-%02d%02d%02d-%03d-%u", base,
                   t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond, t.wMilliseconds, GetCurrentProcessId()) < 0)
        return false;
    if (_snprintf_s(path, _TRUNCATE, "%s.txt", prefix) < 0) return false;
    FILE* f = nullptr;
    if (fopen_s(&f, path, "wx") || !f) return false;
    fprintf(f, "DB14 INCIDENT: %s\nSandbox requested=%d ready=%d directory=%s\nRecent diagnostics (up to 128 lines):\n",
            label, int(Requested()), int(Ready()), Directory());
    AcquireSRWLockShared(&g_recentLock);
    const unsigned begin = g_line > 128 ? g_line - 128 : 0;
    for (unsigned i = begin; i < g_line; ++i) fprintf(f, "%s\n", g_recent[i % 128]);
    ReleaseSRWLockShared(&g_recentLock);
    fclose(f);
    if (_snprintf_s(path, _TRUNCATE, "%s.bmp", prefix) < 0) return false;
    overlay::RequestShot(path);
    Log("DB14 incident: diagnostics saved; screenshot REQUESTED %s (shot: line confirms result)", path);
    return true;
}
}  // namespace testsession
