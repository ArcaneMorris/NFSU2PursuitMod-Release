// Unattended background testing: launched with "-bgtest" on the command line, the game runs the self-test
// (autotest.cpp: free roam, autopilot, pursuits) out of sight and silent, while the user keeps working.
//  - U2 pauses when its window loses activation (WndProc 0x5CCD60: WM_ACTIVATEAPP stores the flag at 0x870988,
//    WM_ACTIVATE pauses the sound); the window procedure is wrapped so U2 always hears "active".
//  - The window moves off-screen and the user's window gets the focus back.
//  - The process's audio session is muted.
#include "bgtest.h"

#define DIRECTINPUT_VERSION 0x0800
#include <windows.h>
#include <dinput.h>
#include <mmdeviceapi.h>
#include <audiopolicy.h>
#include "game.h"

#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "dinput8.lib")
#pragma comment(lib, "dxguid.lib")

void Log(const char* fmt, ...);
extern char g_statsPath[MAX_PATH];   // scripts\NFSU2PursuitStats.ini (dllmain.cpp)

namespace bgtest {
namespace {

bool g_on = false;
HWND g_userWindow = nullptr;
WNDPROC g_origProc = nullptr;

LRESULT CALLBACK Proc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_ACTIVATEAPP) wp = TRUE;                            // never "deactivated"
    else if (msg == WM_ACTIVATE && LOWORD(wp) == WA_INACTIVE) wp = MAKEWPARAM(WA_ACTIVE, HIWORD(wp));
    else if (msg == WM_KILLFOCUS) return 0;
    return CallWindowProcA(g_origProc, h, msg, wp, lp);
}

// U2 reads the Windows cursor every frame (0x5BF750) and treats any movement as mouse use, which takes the keyboard
// focus off menu buttons. The user's mouse must not reach a hidden test game: it sees a fixed point at the window's
// top-left corner, where nothing is clickable.
HWND g_game = nullptr;

BOOL WINAPI FixedCursorPos(LPPOINT p) {
    RECT r{};
    if (!p || !GetWindowRect(g_game, &r)) return FALSE;
    p->x = r.left + 2;
    p->y = r.top + 2;
    return TRUE;
}

bool PatchImport(const char* dll, const char* name, void* hook) {
    auto* base = reinterpret_cast<BYTE*>(GetModuleHandleA(nullptr));
    auto* nt = reinterpret_cast<IMAGE_NT_HEADERS*>(base + reinterpret_cast<IMAGE_DOS_HEADER*>(base)->e_lfanew);
    auto& dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    for (auto* d = reinterpret_cast<IMAGE_IMPORT_DESCRIPTOR*>(base + dir.VirtualAddress); d->Name; ++d) {
        if (_stricmp(reinterpret_cast<char*>(base + d->Name), dll) != 0 || !d->OriginalFirstThunk) continue;
        auto* names = reinterpret_cast<IMAGE_THUNK_DATA*>(base + d->OriginalFirstThunk);
        auto* funcs = reinterpret_cast<IMAGE_THUNK_DATA*>(base + d->FirstThunk);
        for (; names->u1.AddressOfData; ++names, ++funcs) {
            if (IMAGE_SNAP_BY_ORDINAL(names->u1.Ordinal)) continue;
            auto* byName = reinterpret_cast<IMAGE_IMPORT_BY_NAME*>(base + names->u1.AddressOfData);
            if (strcmp(reinterpret_cast<char*>(byName->Name), name) != 0) continue;
            DWORD prot;
            if (!VirtualProtect(&funcs->u1.Function, sizeof(void*), PAGE_READWRITE, &prot)) return false;
            funcs->u1.Function = reinterpret_cast<ULONG_PTR>(hook);
            VirtualProtect(&funcs->u1.Function, sizeof(void*), prot, &prot);
            return true;
        }
    }
    return false;
}

// Windows remembers a program's mute between runs, so a test run leaves a marker (scripts\NFSU2Pursuit.ini.muted)
// and the next normal run unmutes the game and removes it.
void MarkerPath(char* out) {
    // DB1 redirects g_statsPath to sandbox Stats. The process audio mute persists
    // across runs, so its recovery marker must stay beside the real game config.
    GetModuleFileNameA(nullptr, out, MAX_PATH);
    if (char* end = strrchr(out, '\\')) end[1] = 0;
    strcat_s(out, MAX_PATH, "scripts\\NFSU2Pursuit.ini.muted");
}

DWORD WINAPI MuteThread(LPVOID param) {
    const BOOL mute = param == nullptr;   // nullptr: mute (test run), anything else: unmute
    if (FAILED(CoInitializeEx(nullptr, COINIT_MULTITHREADED))) return 0;
    IMMDeviceEnumerator* en = nullptr;
    IMMDevice* dev = nullptr;
    IAudioSessionManager* mgr = nullptr;
    ISimpleAudioVolume* vol = nullptr;
    bool ok = false;
    if (SUCCEEDED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, __uuidof(IMMDeviceEnumerator),
                                   reinterpret_cast<void**>(&en))) &&
        SUCCEEDED(en->GetDefaultAudioEndpoint(eRender, eConsole, &dev)) &&
        SUCCEEDED(dev->Activate(__uuidof(IAudioSessionManager), CLSCTX_ALL, nullptr, reinterpret_cast<void**>(&mgr))) &&
        SUCCEEDED(mgr->GetSimpleAudioVolume(nullptr, FALSE, &vol)))
        ok = SUCCEEDED(vol->SetMute(mute, nullptr));
    if (vol) vol->Release();
    if (mgr) mgr->Release();
    if (dev) dev->Release();
    if (en) en->Release();
    CoUninitialize();
    char marker[MAX_PATH];
    MarkerPath(marker);
    if (ok && mute) CloseHandle(CreateFileA(marker, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr));
    if (ok && !mute) DeleteFileA(marker);
    Log(mute ? "bgtest: game audio %s" : "game audio %s (muted by a background test run)",
        ok ? (mute ? "muted" : "unmuted") : "left as it was");
    return 0;
}

// ---- virtual keyboard: U2 reads its keyboard through DirectInput, which gives an unfocused window nothing. The
// keyboard device's methods (shared vtable) are wrapped: reads that fail for lack of focus return an idle keyboard,
// and queued presses are added to both the immediate state and the buffered events.
struct Press { DWORD at; BYTE dik; DWORD hold = 70; };
Press g_queue[32];
int g_queued = 0, g_next = 0;
BYTE g_down = 0;          // key held this moment (one at a time)
DWORD g_downUntil = 0;
DWORD g_seq = 1;
bool g_pendingDown = false, g_pendingUp = false;
using GetStateFn = HRESULT(WINAPI*)(IDirectInputDevice8A*, DWORD, LPVOID);
using GetDataFn = HRESULT(WINAPI*)(IDirectInputDevice8A*, DWORD, LPDIDEVICEOBJECTDATA, LPDWORD, DWORD);
using AcquireFn = HRESULT(WINAPI*)(IDirectInputDevice8A*);
GetStateFn g_getState = nullptr;
GetDataFn g_getData = nullptr;
AcquireFn g_acquire = nullptr;
IDirectInputDevice8A* g_keyboards[4] = {};
IDirectInputDevice8A* g_mice[4] = {};   // the user's mouse reaches a background DirectInput mouse; it reads idle
LONG g_stateCalls = 0, g_dataCalls = 0;   // which read path the game polls: a press goes down one path only, so it
                                          // isn't counted twice (buffered events when the game reads them)

bool Known(IDirectInputDevice8A* const (&list)[4], IDirectInputDevice8A* d) {
    for (auto* k : list) if (k == d) return true;
    return false;
}

void Classify(IDirectInputDevice8A* d) {
    if (Known(g_keyboards, d) || Known(g_mice, d)) return;
    DIDEVICEINSTANCEA info{};
    info.dwSize = sizeof(info);
    if (FAILED(d->GetDeviceInfo(&info))) return;
    DWORD type = GET_DIDEVICE_TYPE(info.dwDevType);
    auto& list = type == DI8DEVTYPE_KEYBOARD ? g_keyboards : g_mice;
    if (type != DI8DEVTYPE_KEYBOARD && type != DI8DEVTYPE_MOUSE) return;
    for (auto*& k : list) if (!k) { k = d; break; }
}

bool IsKeyboard(IDirectInputDevice8A* d) { Classify(d); return Known(g_keyboards, d); }
bool IsMouse(IDirectInputDevice8A* d) { Classify(d); return Known(g_mice, d); }

void Pump() {   // advances the queue: a press holds the key for 70 ms (as tools/test/keys.ps1 does) or its own hold
    DWORD now = GetTickCount();
    if (g_down && now >= g_downUntil) { g_down = 0; g_pendingUp = true; }
    if (!g_down && g_next < g_queued && now >= g_queue[g_next].at) {
        g_downUntil = now + g_queue[g_next].hold;
        g_down = g_queue[g_next++].dik;
        g_pendingDown = true;
        Log("bgtest: press %d/%d (%s), flow %d, keyboard reads: state %ld, buffered %ld", g_next, g_queued,
            g_down == DIK_RETURN ? "enter" : g_down == DIK_LEFT ? "left" : "key", game::Read<int>(game::kGameFlowManager),
            g_stateCalls, g_dataCalls);
    }
}

HRESULT WINAPI Acquire(IDirectInputDevice8A* d) {
    HRESULT hr = g_acquire(d);
    return FAILED(hr) && (IsKeyboard(d) || IsMouse(d)) ? DI_OK : hr;
}

HRESULT WINAPI GetState(IDirectInputDevice8A* d, DWORD cb, LPVOID data) {
    HRESULT hr = g_getState(d, cb, data);
    if (IsMouse(d)) { memset(data, 0, cb); return DI_OK; }
    if (cb != 256 || !IsKeyboard(d)) return hr;
    if (FAILED(hr)) { memset(data, 0, cb); hr = DI_OK; }
    InterlockedIncrement(&g_stateCalls);
    Pump();
    if (g_down && g_dataCalls == 0) static_cast<BYTE*>(data)[g_down] = 0x80;
    return hr;
}

HRESULT WINAPI GetData(IDirectInputDevice8A* d, DWORD cbObj, LPDIDEVICEOBJECTDATA rg, LPDWORD inOut, DWORD flags) {
    DWORD room = inOut ? *inOut : 0;
    HRESULT hr = g_getData(d, cbObj, rg, inOut, flags);
    if (inOut && IsMouse(d)) {
        static bool logged = false;
        if (!logged) { logged = true; Log("bgtest: the game reads a DirectInput mouse; it reads idle"); }
        *inOut = 0;
        return DI_OK;
    }
    if (!inOut || !IsKeyboard(d)) return hr;
    if (FAILED(hr)) { *inOut = 0; hr = DI_OK; }
    InterlockedIncrement(&g_dataCalls);
    Pump();
    static BYTE lastKey = 0;
    if (g_pendingDown) lastKey = g_down;
    for (int i = 0; i < 2; ++i) {
        bool* pending = i == 0 ? &g_pendingDown : &g_pendingUp;
        if (!*pending) continue;
        if (!rg || *inOut >= room || cbObj < sizeof(DIDEVICEOBJECTDATA)) {
            Log("bgtest: key %s held back (room %lu, used %lu, size %lu, flags %lu)", i == 0 ? "down" : "up", room, *inOut, cbObj, flags);
            continue;
        }
        DIDEVICEOBJECTDATA* e = reinterpret_cast<DIDEVICEOBJECTDATA*>(reinterpret_cast<BYTE*>(rg) + cbObj * *inOut);
        memset(e, 0, cbObj);
        e->dwOfs = lastKey;
        e->dwData = i == 0 ? 0x80 : 0;
        e->dwTimeStamp = GetTickCount();
        e->dwSequence = g_seq++;
        ++*inOut;
        *pending = false;
        Log("bgtest: key 0x%02X %s sent (room %lu, flags %lu)", lastKey, i == 0 ? "down" : "up", room, flags);
    }
    return hr;
}

void HookKeyboard() {
    IDirectInput8A* di = nullptr;
    IDirectInputDevice8A* dev = nullptr;
    if (FAILED(DirectInput8Create(GetModuleHandleA(nullptr), DIRECTINPUT_VERSION, IID_IDirectInput8A, reinterpret_cast<void**>(&di), nullptr)) ||
        FAILED(di->CreateDevice(GUID_SysKeyboard, &dev, nullptr))) {
        Log("bgtest: no DirectInput keyboard to wrap");
        if (di) di->Release();
        return;
    }
    void** vt = *reinterpret_cast<void***>(dev);
    DWORD prot;
    if (VirtualProtect(vt, 11 * sizeof(void*), PAGE_EXECUTE_READWRITE, &prot)) {
        g_acquire = reinterpret_cast<AcquireFn>(vt[7]);   vt[7] = reinterpret_cast<void*>(&Acquire);
        g_getState = reinterpret_cast<GetStateFn>(vt[9]); vt[9] = reinterpret_cast<void*>(&GetState);
        g_getData = reinterpret_cast<GetDataFn>(vt[10]);  vt[10] = reinterpret_cast<void*>(&GetData);
        VirtualProtect(vt, 11 * sizeof(void*), prot, &prot);
        Log("bgtest: DirectInput keyboard wrapped");
    }
    dev->Release();
    di->Release();
}

}  // namespace

// The career route a player takes from boot: title Enter, "load complete" Enter, Main Menu left to Career and Enter,
// Resume Career Enter, garage "Return to Explore Mode" Enter, "Yes" (left, Enter). Same timings as tools/test/launch.ps1.
void StartCareer() {
    static const struct { DWORD wait; BYTE dik; } kSteps[] = {
        {0, DIK_RETURN}, {4500, DIK_RETURN}, {2500, DIK_LEFT}, {700, DIK_RETURN}, {2500, DIK_RETURN},
        {7000, DIK_RETURN}, {1500, DIK_LEFT}, {300, DIK_RETURN}};
    DWORD t = GetTickCount();
    g_queued = g_next = 0;
    for (auto& s : kSteps) {
        if (g_queued) t += 70 + 250;   // keys.ps1: 70 ms hold, then 250 ms before its next wait
        t += s.wait;
        g_queue[g_queued++] = {t, s.dik};
    }
    Log("bgtest: driving the menus to career free roam");
}

void Hold(BYTE dik, DWORD ms) {
    if (g_queued >= int(sizeof(g_queue) / sizeof(g_queue[0]))) return;
    g_queue[g_queued++] = {GetTickCount(), dik, ms};
}

bool Tap(BYTE dik) {
    if (g_down || g_next < g_queued) return false;
    g_queued = g_next = 0;   // idle: reuse the queue
    g_queue[g_queued++] = {GetTickCount(), dik};
    return true;
}

bool Probe() { return g_on && strstr(GetCommandLineA(), "-probe") != nullptr; }

bool Init() {
    g_on = strstr(GetCommandLineA(), "-bgtest") != nullptr;
    if (!g_on) return false;
    g_userWindow = GetForegroundWindow();   // before the game makes its window
    Log("bgtest: background test run");
    return true;
}

bool On() { return g_on; }

void OnFrame(HWND game) {
    if (!g_on) {   // a normal run: undo a test run's mute
        static bool checked = false;
        char marker[MAX_PATH];
        if (checked || !game) return;
        checked = true;
        MarkerPath(marker);
        if (GetFileAttributesA(marker) == INVALID_FILE_ATTRIBUTES) return;
        HANDLE t = CreateThread(nullptr, 0, MuteThread, reinterpret_cast<LPVOID>(1), 0, nullptr);
        if (t) CloseHandle(t);
        return;
    }
    if (!game) return;
    if (g_origProc) {
        // U2 polls its input devices only while its "window active" flag is set (0x870988, written from
        // WM_ACTIVATEAPP); keep it on, and log each time it had dropped
        static int drops = 0;
        if (game::Read<int>(0x870988) == 0) {
            *reinterpret_cast<int*>(0x870988) = 1;
            if (++drops <= 5) Log("bgtest: game's active flag had dropped (%d), set again", drops);
        }
        return;
    }
    g_game = game;
    Log("bgtest: cursor %s", PatchImport("user32.dll", "GetCursorPos", reinterpret_cast<void*>(&FixedCursorPos))
                                 ? "pinned (the user's mouse doesn't reach the game)" : "import not found");
    g_origProc = reinterpret_cast<WNDPROC>(SetWindowLongPtrA(game, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(&Proc)));
    // "-observed" (observed test): the same unattended run, but the window stays on screen in front, so it can be
    // watched and captured; still muted
    const bool observed = strstr(GetCommandLineA(), "-observed") != nullptr;
    if (observed) {
        SetWindowPos(game, HWND_TOP, 0, 0, 0, 0, SWP_NOSIZE);
        SetForegroundWindow(game);
    } else {
        SetWindowPos(game, HWND_BOTTOM, -4000, -4000, 0, 0, SWP_NOSIZE | SWP_NOACTIVATE);
        if (g_userWindow && IsWindow(g_userWindow)) SetForegroundWindow(g_userWindow);
    }
    HookKeyboard();
    HANDLE t = CreateThread(nullptr, 0, MuteThread, nullptr, 0, nullptr);
    if (t) CloseHandle(t);
    Log(observed ? "bgtest: observed test: window on screen in front, muted" : "bgtest: window moved off-screen, focus returned, activation kept");
}

}  // namespace bgtest
