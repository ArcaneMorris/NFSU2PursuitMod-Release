// Optional unattended test run ([Test] AutoTest = 1 in NFSU2Pursuit.ini): boots career free roam
// from the main menu, puts the player car on the game's own autopilot, and starts a pursuit, so
// the mod can be exercised without anyone at the keyboard. Off by default.
#include <windows.h>
#include <math.h>
#include <string.h>
#include <stdlib.h>
#include <stdio.h>
#include "worldray.h"
#include "carpool.h"
#include "game.h"
#include "pursuit.h"
#include "bgtest.h"
#include "overlay.h"
#include "arrest.h"
#include "mwhud.h"
#include "config.h"

void Log(const char* fmt, ...);
extern Config g_cfg;

namespace autotest {
namespace {

using StartRaceFn = void(__cdecl*)(bool freeRoam);       // 0x526970, career "drive to free roam" path
using AutoPilotOnFn = void(__thiscall*)(void* player);   // 0x5FAE20 Player::AutoPilotOn
const StartRaceFn StartRace = reinterpret_cast<StartRaceFn>(0x526970);
// 0x5404A0: career world (track 4000) with the career traffic setting, as the main menu and garage start it
const auto StartCareerFreeRoam = reinterpret_cast<void(__cdecl*)()>(0x5404A0);
const AutoPilotOnFn AutoPilotOn = reinterpret_cast<AutoPilotOnFn>(0x5FAE20);

int g_step = 0;
// Test heat: -heat N on the command line (1-9; above [Pursuit] MaxHeat the heat stops at MaxHeat), else 3.
int TestHeat() {
    const char* h = strstr(GetCommandLineA(), "-heat ");
    int n = h ? h[6] - '0' : 3;
    return n >= 1 && n <= 9 ? n : 3;
}
DWORD g_t0 = 0;

// -testcar NAME (hidden runs, test tool, B91 2026-12-02): the run's player car is a stock U2 car type NAME (e.g. GTO)
// instead of the career's car. 0x5404A0 builds the player's ride at 0x540663 (RideInfo init 0x610270, type -1), fills it
// from the career car at 0x540681 (0x528600, thiscall on 0x85AD40: ride*, 0) and hands it to the slot builder 0x6373E0;
// that one call is redirected: the ride gets type NAME (0x610270) and its stock parts (0x637040) instead.
int g_testCarType = -1;
void __fastcall TestCarRide(void* self, void*, void* ride, int arg) {
    if (g_testCarType < 0) { reinterpret_cast<void(__thiscall*)(void*, void*, int)>(0x528600)(self, ride, arg); return; }
    reinterpret_cast<void(__thiscall*)(void*, int, int, int, int)>(0x610270)(ride, g_testCarType, -1, 0, 0);
    reinterpret_cast<void(__thiscall*)(void*, int)>(0x637040)(ride, 0);
    Log("autotest: -testcar: player ride = stock car type %d (%s)", g_testCarType,
        reinterpret_cast<const char*>(*reinterpret_cast<BYTE**>(0x8A1CCC) + g_testCarType * 0x890));
}
void ArmTestCar() {
    const char* a = strstr(GetCommandLineA(), "-testcar ");
    if (!a) return;
    char name[32] = {};
    sscanf_s(a + 9, "%31s", name, unsigned(sizeof(name)));
    BYTE* types = *reinterpret_cast<BYTE**>(0x8A1CCC);   // the game's car types, 0x890 bytes each, name first
    for (int i = 0; types && i < carpool::BaseTypeCount(); ++i)
        if (!_stricmp(reinterpret_cast<const char*>(types + i * 0x890), name)) g_testCarType = i;
    BYTE* site = reinterpret_cast<BYTE*>(0x540681);
    const LONG expect = LONG(0x528600 - 0x540686);
    if (g_testCarType < 0 || site[0] != 0xE8 || *reinterpret_cast<LONG*>(site + 1) != expect) {
        Log("autotest: -testcar %s: not applied (type %d, call site %02X)", name, g_testCarType, site[0]);
        g_testCarType = -1;
        return;
    }
    DWORD old;
    VirtualProtect(site + 1, 4, PAGE_EXECUTE_READWRITE, &old);
    *reinterpret_cast<LONG*>(site + 1) = LONG(reinterpret_cast<BYTE*>(&TestCarRide) - (site + 5));
    VirtualProtect(site + 1, 4, old, &old);
    FlushInstructionCache(GetCurrentProcess(), site, 5);
    Log("autotest: -testcar %s: car type %d", name, g_testCarType);
}

// -loadprofile NAME (hidden runs, test tool, B91 2026-12-02: the user's saved career car): U2's own profile restore, without
// the menus. Save file %LOCALAPPDATA%\NFS Underground 2\NAME\NAME: 36-byte header ('20CM', total size, 8, data size, 12-byte
// hash, version 0x10D, data size), then the data. U2's load (0x4A9850) checks version 0x10D and the size, then restores
// with 0x534770 (thiscall on the profile database 0x83A9D0: data*, size; 0x5344D0 also rebuilds the car list 0x85AD40,
// which career free roam 0x5404A0 reads the player's car from). Every write into the save folder is refused for the
// run (CreateFileA import), so a hidden run never changes the career.
using CreateFileAFn = HANDLE(WINAPI*)(LPCSTR, DWORD, DWORD, LPSECURITY_ATTRIBUTES, DWORD, DWORD, HANDLE);
CreateFileAFn g_origCreateFileA = nullptr;
bool InSaveFolder(const char* path) {
    static const char kDir[] = "nfs underground 2\\";
    for (const char* p = path; *p; ++p)
        if (!_strnicmp(p, kDir, sizeof(kDir) - 1)) return true;
    return false;
}
HANDLE WINAPI NoSaveCreateFileA(LPCSTR path, DWORD access, DWORD share, LPSECURITY_ATTRIBUTES sa, DWORD disp, DWORD flags, HANDLE tmpl) {
    if (path && (access & (GENERIC_WRITE | GENERIC_ALL)) && InSaveFolder(path)) {
        Log("autotest: -loadprofile: save write refused (%s)", path);
        SetLastError(ERROR_ACCESS_DENIED);
        return INVALID_HANDLE_VALUE;
    }
    return g_origCreateFileA(path, access, share, sa, disp, flags, tmpl);
}
bool BlockSaveWrites() {
    BYTE* base = reinterpret_cast<BYTE*>(GetModuleHandleA(nullptr));
    auto* nt = reinterpret_cast<IMAGE_NT_HEADERS*>(base + reinterpret_cast<IMAGE_DOS_HEADER*>(base)->e_lfanew);
    const IMAGE_DATA_DIRECTORY& dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    void* target = reinterpret_cast<void*>(GetProcAddress(GetModuleHandleA("kernel32.dll"), "CreateFileA"));
    int patched = 0;
    for (auto* imp = reinterpret_cast<IMAGE_IMPORT_DESCRIPTOR*>(base + dir.VirtualAddress); dir.VirtualAddress && imp->Name; ++imp)
        for (auto* t = reinterpret_cast<IMAGE_THUNK_DATA*>(base + imp->FirstThunk); t->u1.Function; ++t)
            if (reinterpret_cast<void*>(t->u1.Function) == target) {
                DWORD old;
                VirtualProtect(&t->u1.Function, sizeof(t->u1.Function), PAGE_READWRITE, &old);
                g_origCreateFileA = reinterpret_cast<CreateFileAFn>(t->u1.Function);
                t->u1.Function = reinterpret_cast<DWORD>(&NoSaveCreateFileA);
                VirtualProtect(&t->u1.Function, sizeof(t->u1.Function), old, &old);
                ++patched;
            }
    return patched > 0;
}
void LoadTestProfile() {
    const char* a = strstr(GetCommandLineA(), "-loadprofile ");
    if (!a) return;
    char name[64] = {}, dir[MAX_PATH] = {}, path[MAX_PATH * 2] = {};
    sscanf_s(a + 13, "%63s", name, unsigned(sizeof(name)));
    if (!BlockSaveWrites()) { Log("autotest: -loadprofile: CreateFileA import not found, profile not loaded (saves not blockable)"); return; }
    GetEnvironmentVariableA("LOCALAPPDATA", dir, MAX_PATH);
    sprintf_s(path, "%s\\NFS Underground 2\\%s\\%s", dir, name, name);
    HANDLE f = g_origCreateFileA(path, GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE) { Log("autotest: -loadprofile: can't open %s (%lu)", path, GetLastError()); return; }
    const DWORD size = GetFileSize(f, nullptr);
    BYTE* buf = size > 0x24 && size < 0x400000 ? static_cast<BYTE*>(malloc(size)) : nullptr;
    DWORD got = 0;
    const bool read = buf && ReadFile(f, buf, size, &got, nullptr) && got == size;
    CloseHandle(f);
    const DWORD* h = reinterpret_cast<const DWORD*>(buf);
    if (!read || h[0] != 0x4D433032 || h[1] != size || h[7] != 0x10D || h[8] != size - 0x24) {
        Log("autotest: -loadprofile: %s not a U2 v0x10D save (%lu bytes)", path, size);
        free(buf);
        return;
    }
    reinterpret_cast<void(__thiscall*)(void*, void*, DWORD)>(0x534770)(reinterpret_cast<void*>(0x83A9D0), buf + 0x24, h[8]);
    free(buf);
    Log("autotest: -loadprofile: restored %s (%lu bytes of profile data), career car handle %08X", path, size - 0x24,
        *reinterpret_cast<DWORD*>(0x83AAB8));
}

// B44 integration test: let traffic/patrol models finish streaming before the first forced camera start.
// Hidden-only; ordinary tests retain their 8 s delay. Example: -pursuitdelay 35.
DWORD PursuitDelayMs() {
    const char* arg = strstr(GetCommandLineA(), "-pursuitdelay ");
    if (!bgtest::On() || !arg) return 8000;
    const int seconds = atoi(arg + 14);
    return DWORD(seconds < 8 ? 8 : seconds > 120 ? 120 : seconds) * 1000;
}

// ---- "-bgtest -probe": where U2 keeps a car's throttle, brake and steering. The player's car is driven with the
// virtual keyboard (up, left, down held in turn) and the objects around it are compared idle vs. each key; values
// that are ~0 idle and within +-1 under a key are logged.
constexpr BYTE kUp = 0xC8, kLeft = 0xCB, kDown = 0xD0;   // DIK_UP, DIK_LEFT, DIK_DOWN
struct Region { const char* name; BYTE* base; int size; BYTE snap[4][0x1000]; };
Region g_regions[6];
int g_regionCount = 0;

void AddRegion(const char* name, void* p, int size) {
    if (p && g_regionCount < 6) g_regions[g_regionCount++] = {name, static_cast<BYTE*>(p), size, {}};
}

void Snap(int k) {
    for (int r = 0; r < g_regionCount; ++r) {
        Region& g = g_regions[r];
        __try { memcpy(g.snap[k], g.base, g.size); } __except (EXCEPTION_EXECUTE_HANDLER) { memset(g.snap[k], 0, g.size); }
    }
}

void Report() {
    static const char* kKeys[] = {"idle", "20s", "24s", "28s"};
    for (int r = 0; r < g_regionCount; ++r) {
        Region& g = g_regions[r];
        int lines = 0;
        for (int o = 0; o + 4 <= g.size && lines < 40; o += 4) {
            float v[4];
            for (int k = 0; k < 4; ++k) memcpy(&v[k], g.snap[k] + o, 4);
            bool control = fabsf(v[0]) < 0.01f;
            bool moved = false;
            for (int k = 1; k < 4; ++k) {
                control = control && fabsf(v[k]) <= 1.05f && v[k] == v[k];
                moved = moved || fabsf(v[k]) > 0.05f;
            }
            if (control && moved) {
                Log("probe: %-6s +0x%03X  %s %.3f  %s %.3f  %s %.3f  %s %.3f", g.name, o, kKeys[0], v[0], kKeys[1], v[1], kKeys[2],
                    v[2], kKeys[3], v[3]);
                ++lines;
                continue;
            }
            // digital controls: bytes that are 0 idle and set under exactly one key
            for (int b = o; b < o + 4; ++b) {
                int set = 0, which = 0;
                for (int k = 1; k < 4; ++k) if (g.snap[k][b]) { ++set; which = k; }
                if (g.snap[0][b] || set != 1) continue;
                Log("probe: %-6s +0x%03X  byte %u under %s only", g.name, b, g.snap[which][b], kKeys[which]);
                ++lines;
            }
        }
    }
    for (int r = 0; r < g_regionCount; ++r) {   // the body's velocity (+0xA0) at each snapshot: did the car move?
        if (strcmp(g_regions[r].name, "body")) continue;
        for (int k = 0; k < 4; ++k) {
            float v[3];
            memcpy(v, g_regions[r].snap[k] + 0xA0, 12);
            Log("probe: %s speed %.1f km/h", kKeys[k], sqrtf(v[0] * v[0] + v[1] * v[1]) * 3.6f);
        }
    }
    Log("probe: done");
}

bool ProbeStep(DWORD t) {   // t: ms since the probe started; false when finished
    static int stage = 0;
    // The direct career start never binds a controller to the player (the title screen's Enter does), so the keys
    // don't reach the car; U2's autopilot drives it through the same physics instead: standing (snapshot 0), then
    // pulling away and steering (1-3). key 0 = no key, 1 = autopilot on.
    static const struct { DWORD at; int snap; BYTE key; DWORD hold; } kStages[] = {
        {1000, 0, 0, 0}, {21000, 1, 0, 0}, {25000, 2, 0, 0}, {29000, 3, 0, 0}, {29500, -1, 0, 0}, {30000, -1, 0, 0}};
    if (t < 1000) return true;
    if (stage == 0) {   // autopilot first (it replaces the driver), then the objects, snapshot 0 in this same frame
        DWORD player = game::Read<DWORD>(game::kPlayersByNumber);
        if (player) AutoPilotOn(reinterpret_cast<void*>(player));
        BYTE* car = static_cast<BYTE*>(game::PlayerCar());
        BYTE* sim = car ? *reinterpret_cast<BYTE**>(car + 0x34) : nullptr;
        AddRegion("car", car, 0x1000);
        AddRegion("driver", car ? *reinterpret_cast<void**>(car + 0x2C) : nullptr, 0x820);
        AddRegion("input", car ? *reinterpret_cast<void**>(car + 0x30) : nullptr, 0x220);
        AddRegion("sim", sim, 0x800);
        AddRegion("body", sim ? *reinterpret_cast<void**>(sim + 0x20) : nullptr, 0x200);
        AddRegion("player", reinterpret_cast<void*>(game::Read<DWORD>(game::kPlayersByNumber)), 0x400);
        Log("probe: car %p driver type %d, %d regions", car, car ? *reinterpret_cast<int*>(car + 0x24) : -1, g_regionCount);
    }
    while (stage < 6 && t >= kStages[stage].at) {
        if (kStages[stage].snap >= 0) Snap(kStages[stage].snap);
        if (kStages[stage].key) bgtest::Hold(kStages[stage].key, kStages[stage].hold);
        ++stage;
    }
    if (stage < 6 || t < 30000) return true;
    Report();
    return false;
}

}  // namespace

// Player dump (task 3 of 2026-10-25, player shift lag after a garage reload), every run: 20 s into each world the
// player's car type entry (0x890), RideInfo (0x1240), car (0xA00) and simulator (+0x34, 0x600) are appended to
// scripts\playerdump.bin (record: 'PDMP', world number, car, type index, then the four blocks; a new file per game).
// (Calling U2's career free-roam start 0x5404A0 in a world doesn't reload it: the game stayed in flow 4.)
int g_world = 0;
DWORD g_worldAt = 0;
bool g_dumped = false;
void CopyGuarded(BYTE* to, const BYTE* from, DWORD size) {
    memset(to, 0xCD, size);
    if (!from) return;
    __try { memcpy(to, from, size); } __except (EXCEPTION_EXECUTE_HANDLER) {}
}
void DumpPlayer() {
    static BYTE buf[16 + 0x890 + 0x1240 + 0xA00 + 0x600];
    BYTE* car = static_cast<BYTE*>(game::PlayerCar());
    if (!car) return;
    BYTE *ride = nullptr, *sim = nullptr;
    int type = -1;
    __try {
        ride = *reinterpret_cast<BYTE**>(car + 0x10);
        sim = *reinterpret_cast<BYTE**>(car + 0x34);
        type = ride ? *reinterpret_cast<int*>(ride) : -1;
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
    int* h = reinterpret_cast<int*>(buf);
    h[0] = 'PMDP'; h[1] = g_world; h[2] = int(DWORD(car)); h[3] = type;
    BYTE* types = game::Read<BYTE*>(0x8A1CCC);
    CopyGuarded(buf + 16, types && type >= 0 ? types + type * 0x890 : nullptr, 0x890);
    CopyGuarded(buf + 16 + 0x890, ride, 0x1240);
    CopyGuarded(buf + 16 + 0x890 + 0x1240, car, 0xA00);
    CopyGuarded(buf + 16 + 0x890 + 0x1240 + 0xA00, sim, 0x600);
    if (g_world == 1) DeleteFileA("scripts\\playerdump.bin");
    HANDLE f = CreateFileA("scripts\\playerdump.bin", FILE_APPEND_DATA, FILE_SHARE_READ, nullptr, OPEN_ALWAYS, 0, nullptr);
    if (f != INVALID_HANDLE_VALUE) { DWORD w = 0; WriteFile(f, buf, sizeof(buf), &w, nullptr); CloseHandle(f); }
    Log("player dump: world %d, car %p type %d ride %p sim %p entry %p", g_world, car, type, ride, sim,
        types && type >= 0 ? types + type * 0x890 : nullptr);
}
// -telemetry (task 3, rpm out of step with the acceleration): every 100 ms from 10 s into each world for 150 s, one
// record to scripts\telemetry.bin: 'TLMT', ms since the world began, body velocity (3 floats), then the car (0xA00:
// +0x434 gear, 2 = first; +0x440 engine rpm), its navigator +0x30 (0x300: controls, +0x20C gas), simulator +0x34
// (0x800) and the object at car +0x968 (0x100: +0x58 = the rpm U2's tachometer shows for the player, 0x4C68D0).
void TelemetryTick(DWORD now) {
    static DWORD last = 0;
    if (now - g_worldAt < 10000 || now - g_worldAt > 160000 || now - last < 100) return;
    last = now;
    static BYTE buf[20 + 0xA00 + 0x300 + 0x800 + 0x100];
    BYTE* car = static_cast<BYTE*>(game::PlayerCar());
    if (!car) return;
    BYTE *nav = nullptr, *sim = nullptr, *eng = nullptr;
    __try {
        nav = *reinterpret_cast<BYTE**>(car + 0x30);
        sim = *reinterpret_cast<BYTE**>(car + 0x34);
        eng = *reinterpret_cast<BYTE**>(car + 0x968);
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
    int* h = reinterpret_cast<int*>(buf);
    h[0] = 'TLMT'; h[1] = int(now - g_worldAt);
    game::Vec3 v{};
    game::BodyVelocity(car, &v);
    memcpy(buf + 8, &v, 12);
    CopyGuarded(buf + 20, car, 0xA00);
    CopyGuarded(buf + 20 + 0xA00, nav, 0x300);
    CopyGuarded(buf + 20 + 0xA00 + 0x300, sim, 0x800);
    CopyGuarded(buf + 20 + 0xA00 + 0x300 + 0x800, eng, 0x100);
    static int world = 0;
    if (world != g_world) {
        world = g_world;
        if (g_world == 1) DeleteFileA("scripts\\telemetry.bin");
        Log("telemetry: world %d, car %p, navigator %p, simulator %p, tachometer object %p", g_world, car, nav, sim, eng);
    }
    HANDLE f = CreateFileA("scripts\\telemetry.bin", FILE_APPEND_DATA, FILE_SHARE_READ, nullptr, OPEN_ALWAYS, 0, nullptr);
    if (f != INVALID_HANDLE_VALUE) { DWORD w = 0; WriteFile(f, buf, sizeof(buf), &w, nullptr); CloseHandle(f); }
}
// -nistest <scene> (NF2 part 2 research): 30 s into the world the named NIS scene is loaded with U2's scene loader
// (0x435BE0(name hash, camera track 0): scene table [0x827AD8], NISMemory), the load serviced (0x432400 per frame while
// [0x827B00] is set), then played with 0x43B8E0(this = the scene player 0x827B88; hash, track, 0, 0) (0x432570 finds the loaded scene, 0x43B240 builds the
// CAnimScene, 0x43AA40 starts it); a frame every second for 12 s (scripts\shot_nis_NN.bmp).
int CallInt(DWORD fn, int a, int b, int c, int d) {
    __try { return reinterpret_cast<int(__cdecl*)(int, int, int, int)>(fn)(a, b, c, d); }
    __except (EXCEPTION_EXECUTE_HANDLER) { Log("nistest: exception in %08X", fn); return -1; }
}
int PlayScene(int hash) {   // 0x43B8E0 is a method of the scene player at 0x827B88 (U2 0x43B98E: mov ecx, 0x827B88)
    __try { return reinterpret_cast<int(__thiscall*)(void*, int, int, int, int)>(0x43B8E0)(reinterpret_cast<void*>(0x827B88), hash, 0, 0, 0); }
    __except (EXCEPTION_EXECUTE_HANDLER) { Log("nistest: exception in 0043B8E0"); return -1; }
}
int g_nisInst = 0;
using arrest::SceneInstance;   // the arrest module (arrest.cpp) holds the scene helpers
void LogSceneMatrices(BYTE* sc) {
    for (int m = 0; m < 3; ++m) {
        const float* f = reinterpret_cast<const float*>(sc + 0x60 + 0x40 * m);
        Log("nistest: scene +%X  %.2f %.2f %.2f %.2f | %.2f %.2f %.2f %.2f | %.2f %.2f %.2f %.2f | %.2f %.2f %.2f %.2f", 0x60 + 0x40 * m,
            f[0], f[1], f[2], f[3], f[4], f[5], f[6], f[7], f[8], f[9], f[10], f[11], f[12], f[13], f[14], f[15]);
    }
}
// -nisatcar: arrest::BuildAndStart (U2 0x43B8E0 in its steps, the scene root on the player car, held from the
// start); -niscam: the camera director in its scene-camera mode 0x12.
int PlaySceneAtCar(int scene, int track) {
    return arrest::BuildAndStart(scene, track, strstr(GetCommandLineA(), "-niscam") != nullptr);
}
bool CallVoid(DWORD fn) {
    __try { reinterpret_cast<void(__cdecl*)()>(fn)(); return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { Log("nistest: exception in %08X", fn); return false; }
}
void NisTestTick(DWORD now, bool in) {
    static int stage = 0;
    static DWORD at = 0;
    static int hash = 0, playHash = 0, shots = 0;
    static const char* arg = strstr(GetCommandLineA(), "-nistest ");
    auto word = [](const char* key, char* out) {   // the word after `key` on the command line
        const char* a = strstr(GetCommandLineA(), key);
        int i = 0;
        if (a) for (const char* p = a + strlen(key); *p && *p != ' ' && i < 63; ++p) out[i++] = *p;
        out[i] = 0;
        return i > 0;
    };
    if (!arg || !in || stage < 0) return;
    if (stage == 0) {
        if (now - g_worldAt < 30000) return;
        char name[64] = {};
        int i = 0;
        for (const char* p = arg + 9; *p && *p != ' ' && i < 63; ++p) name[i++] = *p;
        hash = reinterpret_cast<int(__cdecl*)(const char*)>(0x43DB50)(name);
        playHash = hash;
        const int table = game::Read<int>(0x827AD8);
        int found = -1, count = table ? *reinterpret_cast<int*>(table) : 0;
        for (int k = 0; k < 256; ++k)
            if (reinterpret_cast<int*>(table + 4)[2 * k] == hash) { found = k; break; }
        // -nisfile <file>: the entry's first file record is replaced by that file (the entry then has that one record);
        // -nisplay <scene>: the scene played is that one (its own name hash inside the bundle)
        char file[64], play[64];
        if (found >= 0 && word("-nisfile ", file)) {
            int* pair = reinterpret_cast<int*>(table + 4) + 2 * found;
            const int first = (pair[1] >> 8) & 0xFF;
            char* rec = reinterpret_cast<char*>(table + 0x808 + first * 0x40);
            Log("nistest: entry %d files %08X, record %d was %s, now %s", found, pair[1], first, rec, file);
            strncpy_s(rec, 0x40, file, _TRUNCATE);
            pair[1] = 1 | (first << 8);
        }
        if (word("-nisplay ", play)) {   // (converted MW scenes: their camera record from NIS\Scene_<name>_Camera.bin)
            playHash = reinterpret_cast<int(__cdecl*)(const char*)>(0x43DB50)(play);
            arrest::RegisterCamera(play);
        }
        const int loaded = arrest::Load(hash) ? 1 : 0;
        Log("nistest: scene %s hash %08X, table %08X with %d scenes, entry %d, load started %d, NISMemory %08X", name, hash,
            table, count, found, loaded, game::Read<int>(0x827B0C));
        stage = loaded == 1 ? 1 : -1;
        at = now;
        return;
    }
    if (stage == 1) {
        if (game::Read<BYTE>(0x827B00)) {
            if (!CallVoid(0x432400)) stage = -1;
            return;
        }
        const int scene = CallInt(0x432570, playHash, 0, 0, 0);
        if (!scene) { if (now - at > 20000) { Log("nistest: not loaded after 20 s"); stage = -1; } return; }
        static const bool atCar0 = strstr(GetCommandLineA(), "-nisatcar") != nullptr;
        char trk[64];
        const int track = word("-nistrack ", trk) ? atoi(trk) : 0;   // -nistrack <n>: the camera track
        const int inst = atCar0 ? PlaySceneAtCar(scene, track) : PlayScene(playHash);
        Log("nistest: camera track %d", track);
        g_nisInst = inst;
        Log("nistest: loaded after %u ms (scene %08X), play returned %08X", now - at, scene, inst);
        if (void* car = game::PlayerCar())   // for watchpoints (tools	est\watchread.py): who places the car in the scene
            Log("nistest: player car %p (position +0x60 at %p), body position at %p, rigid body %p", car, static_cast<BYTE*>(car) + 0x60,
                game::ReadAt<BYTE*>(car, game::kCarBody) + 0xB0, game::RigidBody(car));
        stage = 2;
        at = now;
        return;
    }
    static const bool atCar = strstr(GetCommandLineA(), "-nisatcar") != nullptr;
    if (stage == 2 && atCar) arrest::PlaceAtCar(SceneInstance(g_nisInst), false);
    // per frame: does the scene clock +0x2C move (the scene tick 0x43ABC0 runs for scenes in the player's list +4)
    static float lastT = -1.0f;
    static int moved = 0, frames = 0;
    if (stage == 2)
        if (BYTE* sc = SceneInstance(g_nisInst)) {
            const float t = *reinterpret_cast<float*>(sc + 0x2C);
            ++frames;
            if (t != lastT) ++moved;
            lastT = t;
        }
    static int instId = 0;
    if (stage == 2 && shots == 1 && instId == 0) {
        instId = -1;
        if (BYTE* sc = SceneInstance(g_nisInst)) { Log("nistest: instance %p", sc); LogSceneMatrices(sc); }
        if (void* car = game::PlayerCar()) { game::Vec3 p = game::CarPos(car); Log("nistest: player car at %.1f %.1f %.1f", p.x, p.y, p.z); }
    }
    if (stage == 2 && shots < 12 && now - at > DWORD(1000 * (shots + 1))) {
        {
            const BYTE* cam = game::Read<const BYTE*>(0x832E90);
            if (cam) Log("nistest: t %d s: camera %.1f %.1f %.1f (view 1 active %d)", shots + 1, reinterpret_cast<const float*>(cam + 0x40)[0],
                         reinterpret_cast<const float*>(cam + 0x40)[1], reinterpret_cast<const float*>(cam + 0x40)[2], game::Read<BYTE>(0x832E58));
        }
        if (BYTE* sc = SceneInstance(g_nisInst))
            Log("nistest: t %d s: instance state +0x28 %d, +0x2C %.2f, +0x20 %08X; loading [827B00] %d, ready [827AF9] %d, "
                "game flow %d, [827C38] %d", shots + 1, *reinterpret_cast<int*>(sc + 0x28), *reinterpret_cast<float*>(sc + 0x2C),
                *reinterpret_cast<int*>(sc + 0x20), game::Read<BYTE>(0x827B00), game::Read<BYTE>(0x827AF9),
                game::Read<int>(game::kGameFlowManager), game::Read<BYTE>(0x827C38));
        {   // the track streamer's focus per view (0x88EB00 +0xB0 + view * 0x5C: section or -1, position, velocity;
            // set each frame by 0x44EFE0 from the camera mover: vt+0x44 object's short +8 = section (0x5D6020), else
            // the camera's position / velocity (0x5D6040))
            const BYTE* f = reinterpret_cast<const BYTE*>(0x88EB00 + 0xB0);
            for (int v = 0; v < 2; ++v, f += 0x5C)
                Log("nistest: t %d s: streamer view %d: section %d, pos %.1f %.1f, vel %.1f %.1f, set %d", shots + 1, v,
                    *reinterpret_cast<const int*>(f), reinterpret_cast<const float*>(f)[1], reinterpret_cast<const float*>(f)[2],
                    reinterpret_cast<const float*>(f)[3], reinterpret_cast<const float*>(f)[4], f[0x14]);
        }
        if (BYTE* sc = SceneInstance(g_nisInst)) {
            Log("nistest: t %d s: clock moved in %d of %d frames; +0x30 %.2f +0x34 %.2f +0x50 %d; scene %p, list head [827B8C] %08X",
                shots + 1, moved, frames, *reinterpret_cast<float*>(sc + 0x30), *reinterpret_cast<float*>(sc + 0x34), sc[0x50], sc,
                game::Read<int>(0x827B8C));
            moved = frames = 0;
        }
        char path[64];
        wsprintfA(path, "scripts\\shot_nis_%02d.bmp", shots++);
        overlay::RequestShot(path);
        if (shots == 12) { Log("nistest: done"); stage = -1; }
    }
}

// Every frame (dllmain), test mode or not: counts the worlds (game flow 6 with a player car) and dumps 20 s into each.
void PlayerDumpTick() {
    static bool inWorld = false;
    const DWORD now = GetTickCount();
    const bool in = game::Read<int>(game::kGameFlowManager) == 6 && game::PlayerCar();
    if (in && !inWorld) { ++g_world; g_worldAt = now; g_dumped = false; }
    inWorld = in;
    if (in && !g_dumped && now - g_worldAt > 20000) { g_dumped = true; DumpPlayer(); }
    static const bool telemetry = strstr(GetCommandLineA(), "-telemetry") != nullptr;
    if (in && telemetry) TelemetryTick(now);
    NisTestTick(now, in);
    // -shots: a frame every second while a bust's arrest scene plays (NF2), scripts\shot_arrest_NN.bmp, 24 per game
    static DWORD lastArrestShot = 0;
    static int arrestShots = 0;
    if (arrest::Active() && arrestShots < 24 && now - lastArrestShot > 1000 && strstr(GetCommandLineA(), "-shots")) {
        lastArrestShot = now;
        char path[64];
        wsprintfA(path, "scripts\\shot_arrest_%02d.bmp", arrestShots++);
        overlay::RequestShot(path);
    }
    // -careerdump (NF23 research): 10 s into the world, U2's career stage [0x862838], its 0x104-byte block at
    // 0x8620A4 + stage x 0x104, the stage record ([block +0x74], 0x48 bytes) and the race list entries (count [0x838420],
    // 0x18 bytes each at [0x838424]) of every stage: +4 stage, +6 state, +7 unlock counter, +0x14 type.
    static bool careerDumped = false;
    if (in && !careerDumped && now - g_worldAt > 10000 && strstr(GetCommandLineA(), "-careerdump")) {
        careerDumped = true;
        const int stage = game::Read<int>(0x862838);
        Log("careerdump: stage %d, [0x85B948] %d, [0x86347D] %d, [0x86347E] %d", stage, game::Read<int>(0x85B948),
            game::Read<BYTE>(0x86347D), game::Read<BYTE>(0x86347E));
        // NF23 per-car heat: the career car handle 0x528600 picks ([0x863480] when [0x850078] == 1, else [0x83AAB8]) and
        // the stable (0x503510 on 0x83AD90: car pointers at +0x9BD8, 0x5B of them; +8 handle, +0x10, +0x14 flags)
        Log("careerdump: mode [0x850078] %d, [0x863480] %08X, [0x83AAB8] %08X", game::Read<int>(0x850078),
            game::Read<DWORD>(0x863480), game::Read<DWORD>(0x83AAB8));
        for (int i = 0; i < 0x5B; ++i) {
            const BYTE* c = game::Read<const BYTE*>(0x83AD90 + 0x9BD8 + i * 4);
            if (!c || IsBadReadPtr(c, 0x40)) continue;
            char line[400];
            int o = sprintf_s(line, "careerdump: stable %2d %p:", i, c);
            for (int j = 0; j < 0x40; j += 4) o += sprintf_s(line + o, sizeof(line) - o, " %08X", *reinterpret_cast<const DWORD*>(c + j));
            Log("%s", line);
        }
        for (int s = 0; s <= 6; ++s) {
            const BYTE* b = reinterpret_cast<const BYTE*>(0x8620A4 + s * 0x104);
            char line[1024];
            int o = sprintf_s(line, "careerdump: block %d:", s);
            for (int i = 0; i < 0x104; i += 4) o += sprintf_s(line + o, sizeof(line) - o, " %X", *reinterpret_cast<const DWORD*>(b + i));
            Log("%s", line);
            const BYTE* rec = *reinterpret_cast<BYTE* const*>(b + 0x74);
            if (rec && !IsBadReadPtr(rec, 0x48)) {
                o = sprintf_s(line, "careerdump: record %d:", s);
                for (int i = 0; i < 0x48; ++i) o += sprintf_s(line + o, sizeof(line) - o, " %02X", rec[i]);
                Log("%s", line);
            }
        }
        // career database chunk 0x34A11 (0x5105xx loader: base [0x8383E0], count [0x8383E4], 0x88 bytes each): the events
        {
            const int ne = game::Read<int>(0x8383E4);
            const BYTE* ev = game::Read<BYTE*>(0x8383E0);
            Log("careerdump: chunk 34A11: %d records", ne);
            for (int i = 0; ev && i < ne && i < 400; ++i) {
                char line[700];
                int o = sprintf_s(line, "careerdump: event %3d:", i);
                for (int j = 0; j < 0x88; ++j) o += sprintf_s(line + o, sizeof(line) - o, " %02X", ev[i * 0x88 + j]);
                Log("%s", line);
            }
        }
        const int n = game::Read<int>(0x838420);
        const BYTE* list = game::Read<BYTE*>(0x838424);
        for (int i = 0; list && i < n && i < 400; ++i) {
            const BYTE* e = list + i * 0x18;
            Log("careerdump: race %3d: stage %d state %d unlock %d type %d id %08X +8 %08X +C %08X +10 %08X", i,
                *reinterpret_cast<const short*>(e + 4), e[6], char(e[7]), e[0x14], *reinterpret_cast<const DWORD*>(e),
                *reinterpret_cast<const DWORD*>(e + 8), *reinterpret_cast<const DWORD*>(e + 0xC), *reinterpret_cast<const DWORD*>(e + 0x10));
        }
    }
    // -rearview (NF9 research): from 15 s on, U2's own rear-view mirror option on ([0x83AA18], GORearview 0x49AE00) and
    // the player's camera on the bumper view ([0x83AA74] = 0, the views U2's HUD 0x600090 shows the mirror in), a frame
    // every 8 s: scripts\shot_mirror_NN.bmp, 4 per game
    static DWORD lastMirror = 0;
    static int mirrorShots = 0;
    if (in && now - g_worldAt > 15000 && mirrorShots < 4 && now - lastMirror > 8000 && strstr(GetCommandLineA(), "-rearview")) {
        lastMirror = now;
        *reinterpret_cast<BYTE*>(0x83AA18) = 1;
        if (game::Read<int>(0x83AA74) != 0 || game::Read<int>(0x83AA9C) != 0) {   // both players' camera settings
            Log("rearview test: camera settings %d %d -> 0", game::Read<int>(0x83AA74), game::Read<int>(0x83AA9C));
            *reinterpret_cast<int*>(0x83AA74) = 0;
            *reinterpret_cast<int*>(0x83AA9C) = 0;   // then the director rebuilds the gameplay camera
            // 0x5F1FD0 returns when the director already runs the requested mover (type 1) and +0x24A is clear, so
            // go through the scene-camera mode 0x12 first (as arrest.cpp), then back to gameplay (0x5FA820(1))
            if (void* director = game::Read<void*>(0x8900B4)) {
                reinterpret_cast<void(__thiscall*)(void*, int, char)>(0x5F1FD0)(director, 0x12, 0);
                reinterpret_cast<void(__thiscall*)(void*, int)>(0x5FA820)(director, 1);
            }
            lastMirror = now - 6000;   // the frame 2 s later
            return;
        }
        char path[64];
        wsprintfA(path, "scripts\\shot_mirror_%02d.bmp", mirrorShots++);
        overlay::RequestShot(path);
        Log("rearview test: %s, option %d, camera %d", path, game::Read<BYTE>(0x83AA18), game::Read<int>(0x83AA74));
    }
    // -shots: a screenshot (overlay::RequestShot, from the back buffer, so the window can stay off-screen) whenever a
    // unit or patrol is in front of the camera within 30 m, at most one per 4 s and 16 per game:
    // scripts\shot_NN_<model>.bmp.
    static DWORD lastShot = 0;
    static int shots = 0;
    const char* model = nullptr;
    if (in && shots < 16 && now - lastShot > 4000 && strstr(GetCommandLineA(), "-shots") &&
        pursuit::TestCopInView(30.0f, &model)) {
        char path[64];
        wsprintfA(path, "scripts\\shot_%02d_%s.bmp", shots++, model ? model : "cop");
        overlay::RequestShot(path);
        lastShot = now;
    }
    // -wrecktest: from 60 s on, every 20 s the nearest unit within 40 m in front of the camera is wrecked (wreck trace
    // and -shots of wrecks in hidden runs).
    static DWORD lastWreck = 0;
    if (in && now - g_worldAt > 60000 && now - lastWreck > 20000 && strstr(GetCommandLineA(), "-wrecktest") &&
        pursuit::TestWreckNearest(40.0f))
        lastWreck = now;
    // -dmgzonetest (B28/NF1): from 40 s on, every 8 s the nearest unit within 20 m near the middle of the view (cosine
    // 0.85) is shot (shot_dmg_NN_a), takes MW's damage level 2 in the next zone (front, rear, left, right, ...) 250 ms
    // later, is shot again 250 ms after that (shot_dmg_NN_b) and 2 s after it (shot_dmg_NN_c): the same car before and after.
    static DWORD zoneAt = 0;
    static int zoneNext = 0, zonePhase = 0;
    static void* zoneCar = nullptr;
    const bool zoneTest = in && strstr(GetCommandLineA(), "-dmgzonetest") != nullptr;
    const bool zoneShots = strstr(GetCommandLineA(), "-shots") != nullptr;
    char zonePath[64];
    if (zoneTest && zonePhase == 0 && now - g_worldAt > 40000 && now - zoneAt > 8000 &&
        (zoneCar = pursuit::TestZonePick(20.0f, 0.85f)) != nullptr) {
        zoneAt = now;
        zonePhase = 1;
        if (zoneShots) { wsprintfA(zonePath, "scripts\\shot_dmg_%02d_a.bmp", zoneNext); Log("dmgzonetest: %s", zonePath); overlay::RequestShot(zonePath); }
    } else if (zoneTest && zonePhase == 1 && now - zoneAt >= 250) {
        zonePhase = pursuit::TestZoneDamage(zoneCar, zoneNext % 10) ? 2 : 0;
    } else if (zoneTest && zonePhase == 2 && now - zoneAt >= 500) {
        if (zoneShots) { wsprintfA(zonePath, "scripts\\shot_dmg_%02d_b.bmp", zoneNext); Log("dmgzonetest: %s", zonePath); overlay::RequestShot(zonePath); }
        zonePhase = 3;
    } else if (zoneTest && zonePhase == 3 && now - zoneAt >= 2250) {   // after MW's 1 s sequencer actions (queued stimuli)
        if (zoneShots) { wsprintfA(zonePath, "scripts\\shot_dmg_%02d_c.bmp", zoneNext); Log("dmgzonetest: %s", zonePath); overlay::RequestShot(zonePath); }
        ++zoneNext;
        zonePhase = 0;
    }
    // with -shots: the wreck 0.5 / 1.5 / 3 s after it was made (B66/B56: HUD message, light bar), with the message state
    static int wreckShots = 0, wreckStep = 0;
    static const DWORD kWreckAt[3] = {500, 1500, 3000};
    if (lastWreck && wreckShots < 12 && strstr(GetCommandLineA(), "-wrecktest") && strstr(GetCommandLineA(), "-shots")) {
        if (now - lastWreck < 400) wreckStep = 0;
        if (wreckStep < 3 && now - lastWreck >= kWreckAt[wreckStep]) {
            char path[64];
            wsprintfA(path, "scripts\\shot_wreck_%02d.bmp", wreckShots++);
            Log("wrecktest: %s at +%u ms, HUD message showing %d, MW HUD ready %d", path, now - lastWreck, int(mwhud::MessageShowing()), int(mwhud::Ready()));
            overlay::RequestShot(path);
            ++wreckStep;
        }
    }
    // -raytest (P8 research): from 20 s on, every 15 s the U2 world collision polygons around the player car and 8
    // horizontal rays from it are logged (worldray::Dump).
    static DWORD lastRay = 0;
    if (in && now - g_worldAt > 20000 && now - lastRay > 15000 && strstr(GetCommandLineA(), "-raytest")) {
        lastRay = now;
        static int n = 0;
        void* car = game::PlayerCar();
        const BYTE* body = car ? game::ReadAt<const BYTE*>(car, game::kCarBody) : nullptr;
        if (body && n < 8) {
            const float* f = reinterpret_cast<const float*>(body + 0x70);   // body matrix row 0 = forward
            char path[64];
            wsprintfA(path, "scripts\\shot_ray_%02d.bmp", n);
            Log("raytest frame %s", path);
            overlay::RequestShot(path);
            worldray::Dump(game::CarPos(car), {f[0], f[1], f[2]});
            ++n;
        }
    }
    // -simcycle (field research with tools/test/watchread.py): from 25 s on, the player's simulator is rebuilt every
    // 3 s (Car::SetSimMode 0x5F46A0: 0, then physics 3), so the code reading the car's physics data at setup runs.
    static DWORD lastCycle = 0;
    if (in && now - g_worldAt > 25000 && now - lastCycle > 3000 && strstr(GetCommandLineA(), "-simcycle")) {
        lastCycle = now;
        void* car = game::PlayerCar();
        reinterpret_cast<void(__thiscall*)(void*, unsigned)>(0x5F46A0)(car, 0);
        reinterpret_cast<void(__thiscall*)(void*, unsigned)>(0x5F46A0)(car, 3);
    }
}
// -race N (hidden runs, B114): a quick circuit race on U2 track N (4001-4179) with three opponents, started as the menu's
// Quick Race does (0x53FC20, mode [0x83AAB4] = 0; the mode's settings, 0x14 bytes at 0x83AAC4: +0 players, +1 opponents,
// +2 difficulty, +8 track, +0xA laps, +0xC direction). -racelaps N (default 2), -raceback: the route's other direction.
int TestRace() {
    static const int track = [] { const char* a = strstr(GetCommandLineA(), "-race "); return a ? atoi(a + 6) : 0; }();
    return track;
}
void StartTestRace() {
    const char* l = strstr(GetCommandLineA(), "-racelaps ");
    *reinterpret_cast<int*>(0x83AAB4) = 0;
    BYTE* r = reinterpret_cast<BYTE*>(0x83AAC4);
    r[0] = 1; r[1] = 3;
    *reinterpret_cast<WORD*>(r + 8) = WORD(TestRace());
    *reinterpret_cast<WORD*>(r + 0xA) = WORD(l ? atoi(l + 10) : 2);
    *reinterpret_cast<DWORD*>(r + 0xC) = strstr(GetCommandLineA(), "-raceback") ? 1 : 0;
    g_cfg.raceTypes = {0, 1};   // this run only
    Log("autotest: starting a quick race on track %d (0x53FC20)", TestRace());
    reinterpret_cast<void(__cdecl*)()>(0x53FC20)();
}
// The race's own U2 driver on the player's car (Player::AutoPilotOn, driver type 3), again after a breaker's shot.
void DriveRace(DWORD now) {
    static DWORD last = 0;
    if (game::Read<int>(game::kGameFlowManager) != 6 || !game::PlayerCar()) return;
    // B118: -escapeafter N / -bustafter N: the outcome N s into the race's pursuit
    static DWORD since = 0;
    if (!pursuit::TestPursuitActive()) since = 0;
    else if (!since) since = now;
    else {
        const char* e = strstr(GetCommandLineA(), "-escapeafter ");
        const char* b = strstr(GetCommandLineA(), "-bustafter ");
        if (e && now - since > DWORD(atoi(e + 13)) * 1000u) { pursuit::TestForceEscape(); since = 0; }
        else if (b && now - since > DWORD(atoi(b + 11)) * 1000u) { pursuit::TestForceBust(); since = 0; }
    }
    // B120: after a bust U2's race-over screens: a frame every 2 s with the packages up; Enter on the standings, then on
    // the post-race menu's Restart (or as -racefailkeys gives them)
    static DWORD failedAt = 0, lastFail = 0; static int failShots = 0;
    if (!pursuit::TestRaceResult()) failedAt = 0;
    else {
        if (!failedAt) { failedAt = lastFail = now; }
        if (now - lastFail > 2000 && failShots < 30) {
            lastFail = now;
            const auto shown = reinterpret_cast<char(__cdecl*)(const char*)>(0x52CF60);
            const bool results = shown("UI_PostRaceResults.fng") != 0, menu = shown("UI_PostRace.fng") != 0;
            char name[64]; sprintf_s(name, "scripts\\shot_racefail_%02d.bmp", failShots++);
            overlay::RequestShot(name);
            Log("autotest: B120 %s: %.0f s after the finish (result %d), results %d, post-race menu %d, race state %d", name,
                (now - failedAt) * 0.001f, pursuit::TestRaceResult(), int(results), int(menu), game::Read<int>(game::Read<DWORD>(0x890118)));
            static int seen = 0;
            seen = results || menu ? seen + 1 : 0;
            if (seen >= 3) {   // U2's accept message to the screen (0x55DDA0), as its Enter key sends
                seen = 0;
                const char* pkg = menu ? "UI_PostRace.fng" : "UI_PostRaceResults.fng";
                Log("autotest: B120 accept on %s", pkg);
                // (the menu's Restart icon, 0x4BEC90: event 10; its career-event part 0x541580 has no event in a quick race)
                if (menu) reinterpret_cast<void(__thiscall*)(void*, int, int)>(0x5F41E0)(game::Read<void*>(0x8900D8), 10, 0);
                else reinterpret_cast<void(__cdecl*)(unsigned, const char*)>(0x55DDA0)(0x406415E3, pkg);
            }
        }
        return;
    }
    if (arrest::MomentActive()) last = now + 2000;   // the car as the shot leaves it for 3 s
    if (int(now - last) < 1000) return;
    const DWORD player = game::Read<DWORD>(game::kPlayersByNumber);
    if (!player || game::CarDriverType(game::PlayerCar()) == 3) return;
    last = now;
    AutoPilotOn(reinterpret_cast<void*>(player));
    Log("autotest: race driver on (driver %d)", game::CarDriverType(game::PlayerCar()));
}

// Background runs: keep the player car driving (put on a road once, out of the garage, then driven by the mod) so the
// pursuit has a moving suspect.
void KeepDriving(DWORD now) {
    if (TestRace()) { DriveRace(now); return; }
    static DWORD last = now;
    static bool placed = false;
    float dt = (now - last) / 1000.0f;
    last = now;
    // Only in a world: after a bust the garage return unloads it (flow 6 -> 1 -> 3) while steps 3-5 still run, and the
    // test driver read the freed player car (the intermittent "autotest: exception": fault in TestDrivePlayer +0x9B,
    // 2026-11-08 run 2 of 2 / run 2 of 3).
    if (game::Read<int>(game::kGameFlowManager) != 6 || !game::PlayerCar()) return;
    if (!placed) { placed = pursuit::TestPutPlayerOnRoad(60.0f, 300.0f); return; }
    if (pursuit::TestNF2EngineScenario()) return; // stationary before bust; NF2 enables native autodrive only afterwards
    // -racer: U2's own racer driver drives the suspect like the open world's roaming racers - Player::AutoPilotOn
    // (driver type 3, physics) with the road-following goal (7) - instead of the mod's test driver.
    if (strstr(GetCommandLineA(), "-racer")) {
        static bool on = false;
        DWORD player = game::Read<DWORD>(game::kPlayersByNumber);
        void* car = game::PlayerCar();
        if (!player || !car) return;
        if (!on) {
            AutoPilotOn(reinterpret_cast<void*>(player));
            if (void* ai = game::CarAI(car)) game::SetGoalType(ai, game::GOAL_TRAFFIC);
            on = true;
            Log("autotest: racer driver on (driver %d, goal %d)", game::CarDriverType(car), game::CarAI(car) ? game::AIGoalType(game::CarAI(car)) : -1);
        }
        if (pursuit::TestKeepPlayerDriving(dt)) on = false;   // stood still 6 s: moved to another road, autopilot again
        return;
    }
    // -bustme (NF2 tests): 25 s into each pursuit the car brakes to a halt and stays there until the pursuit ends
    static DWORD pursuitSince = 0;
    static bool coasting = false;
    if (!pursuit::TestPursuitActive()) { pursuitSince = 0; coasting = false; }
    else if (!pursuitSince) pursuitSince = now;
    // -coastme is hidden-only: reproduce the user's released accelerator with neither brake applied.
    const bool coast = strstr(GetCommandLineA(), "-bgtest") && strstr(GetCommandLineA(), "-coastme");
    if (pursuitSince && now - pursuitSince > 25000) {
        if (coast && !coasting && pursuit::TestCoastReady()) coasting = true;
        if (coasting || strstr(GetCommandLineA(), "-bustme")) {
            pursuit::TestStopPlayer(coasting); return;
        }
    }
    // -escapeafter N (hidden tests): N s into each pursuit, the debug menu's forced escape (chase state action 3)
    if (const char* ea = strstr(GetCommandLineA(), "-escapeafter ")) {
        static bool escaped = false;
        if (!pursuitSince) escaped = false;
        else if (!escaped && now - pursuitSince > DWORD(atoi(ea + 13)) * 1000u) { escaped = true; pursuit::TestForceEscape(); }
    }
    pursuit::TestDrivePlayer(dt);
}

// -realcareer menu driver (hidden tests): reads which U2 screens are up (0x52CF60, package shown) and presses what a
// player would, so the run loads the saved profile and drives its own car. Enter on the title, on the profile list
// (MC_List: the saved profile), on "Load complete" (MC_Main alone), on the main menu's "Continue" (UI_Main; Left + Enter
// after 3 tries, for a carousel layout), on Resume Career and on the crib's "Return to Explore Mode"; dialogs get Enter, Left + Enter
// or Right + Enter in turn; screens off the route get Escape. A back-buffer frame of each new screen and every 8 s.
void RealCareerMenus(DWORD now, int flow) {
    if (flow != 3) return;
    const auto shown = reinterpret_cast<char(__cdecl*)(const char*)>(0x52CF60);
    static const char* const kPk[] = {"MC_List.fng", "MC_Main.fng", "MC_Bootup.fng", "GenericDialog.fng",
        "GenericDialog_SMALL.fng", "GenericDialog_MED.fng", "GenericDialog_LARGE.fng", "GenericDialog_Animate_SMALL.fng",
        "GenericDialog_Animate_MED.fng", "GenericDialog_Animate_LARGE.fng", "GenericDialog_ThreeButton.fng", "UI_Main.fng",
        "MU_Main_PC.fng", "UI_StartCareer.fng", "UI_CareerCrib.fng", "GarageMain.fng", "FEPkg_GarageMain.fng",
        "UI_ProfileManager.fng", "PC_Loading.fng", "loading_boot.fng", "Loading_Tips.fng", "UG_LS_Splash.fng",
        "UI_QRModeSelect.fng", "UI_OptionsMain.fng", "MU_QuickRaceCarSelect.fng", "UI_CareerCarSelect.fng",
        "UI_Status_Master.fng", "UI_ChooseCustomizeCategory.fng", "UI_OLMain.fng", "UI_QRCarSelect.fng"};
    constexpr int kCount = int(sizeof(kPk) / sizeof(kPk[0])), kDialogFirst = 3, kDialogLast = 10, kOffRoute = 22;
    unsigned mask = 0;
    for (int i = 0; i < kCount; ++i) if (shown(kPk[i])) mask |= 1u << i;
    static unsigned lastMask = ~0u;
    static DWORD since = 0, lastFrame = 0, nextAt = 0;
    static int tries = 0, frames = 0, dialogs = 0;
    static BYTE pending = 0;
    if (mask != lastMask) {
        char buf[512] = ""; size_t n = 0;
        for (int i = 0; i < kCount; ++i) if (mask & (1u << i)) n += sprintf_s(buf + n, sizeof(buf) - n, " %s", kPk[i]);
        Log("autotest: -realcareer screens:%s", n ? buf : " (none known)");
        lastMask = mask; since = now; tries = 0;
    }
    if (frames < 80 && (since == now || now - lastFrame > 20000)) {
        char name[64]; sprintf_s(name, "scripts\\shot_rc_%02d.bmp", frames++);
        overlay::RequestShot(name);
        Log("autotest: -realcareer frame %s", name);
        lastFrame = now;
    }
    if (now < nextAt) return;
    if (pending) { if (bgtest::Tap(pending)) pending = 0; nextAt = now + 1500; return; }
    const auto has = [&](int i) { return (mask & (1u << i)) != 0; };
    bool dialog = false, other = false;
    for (int i = kDialogFirst; i <= kDialogLast; ++i) dialog |= has(i);
    for (int i = kOffRoute; i < kCount; ++i) other |= has(i);
    BYTE key = 0;
    if (dialog) {                                                // each time a dialog opens: Enter, Left + Enter, Right + Enter
        const int v = tries == 0 ? dialogs++ % 3 : (dialogs + 2) % 3;
        if (v == 0) key = 0x1C; else { key = v == 1 ? kLeft : 0xCD; pending = 0x1C; }
    }
    else if (other) key = 0x01;                                  // a screen off the route: Escape back
    else if (has(11) || has(12)) {                               // main menu (over the GarageMain backdrop)
        if (tries < 3) key = 0x1C;                               // "Continue"
        else { key = kLeft; pending = 0x1C; }
    }
    else if (has(13)) key = 0x1C;                                // Resume Career
    else if (has(14)) key = 0x1C;                                // crib: Return to Explore Mode
    else if (has(0)) key = 0x1C;                                 // profile list: the saved (highlighted) profile
    else if (has(1)) key = 0x1C;                                 // Save/Load frame alone: "Load complete" Continue
    else if (has(2) || has(17) || has(18) || has(19) || has(20)) key = 0;   // loading
    else key = 0x1C;                                             // title "Press Enter Key" (no known package)
    if (key) ++tries;
    if (key && bgtest::Tap(key)) Log("autotest: -realcareer key 0x%02X%s", key, pending ? " (+ Enter)" : "");
    nextAt = now + (pending ? 600 : has(0) ? 30000 : 2500);   // the list loads slowly: a second Enter cancels it
}

void Tick() {
    if (pursuit::TestNF2EngineScenario() && pursuit::TestNF2Done()) {
        static DWORD frontendSince = 0;
        static bool shot = false;
        if (!shot && game::Read<int>(game::kGameFlowManager) == 3) {
            if (!frontendSince) frontendSince = GetTickCount();
            if (GetTickCount() - frontendSince > 5000) {
                const auto shown = reinterpret_cast<char(__cdecl*)(const char*)>(0x52CF60);
                Log("NF2 garage probe: flow3, GarageMain %d CareerCrib %d", int(shown("GarageMain.fng")), int(shown("UI_CareerCrib.fng")));
                overlay::RequestShot("scripts\\shot_nf2_garage.bmp");
                shot = true;
            }
        }
        return; // leave the returned garage alone
    }
    DWORD now = GetTickCount();
    int flow = game::Read<int>(game::kGameFlowManager);
    if (bgtest::On() && strstr(GetCommandLineA(), "-dbresultstest") && g_step >= 2) {
        pursuit::TestResultsSequence();
        return;
    }
    if (bgtest::On() && strstr(GetCommandLineA(), "-sightcompare") && g_step >= 2 && flow == 6)
        pursuit::TestSightSample(); // read-only ray replay; normal hidden driving continues
    if (bgtest::On() && strstr(GetCommandLineA(), "-dbsearchtest") && g_step >= 2) {
        pursuit::TestSearchProgress();
        return;
    }
    if (bgtest::On() && strstr(GetCommandLineA(), "-dbnaturalbusttest") && g_step >= 2) {
        pursuit::TestNaturalBustAndReturn();
        return;
    }
    if (bgtest::On() && strstr(GetCommandLineA(), "-dbscenetest") && g_step >= 2) {
        pursuit::TestArrestCatalogue();
        return;
    }
    if (bgtest::On() && strstr(GetCommandLineA(), "-dbtransitiontest") && g_step >= 2) {
        pursuit::TestDebugTransitionControls();
        return;
    }
    if (bgtest::On() && strstr(GetCommandLineA(), "-dbaudiotest") && g_step >= 2) {
        pursuit::TestDebugAudioControls();
        return;
    }
    if (bgtest::On() && strstr(GetCommandLineA(), "-dbcoptest") && g_step >= 2) {
        pursuit::TestDebugCopControls();
        return;
    }
    if (bgtest::On() && strstr(GetCommandLineA(), "-dbmodeltest ") && g_step >= 2) {
        pursuit::TestDebugModelView();
        return;
    }
    if (bgtest::On() && strstr(GetCommandLineA(), "-dbdetectiontest") && g_step >= 2) {
        pursuit::TestDebugDetectionControls();
        return;
    }
    if (bgtest::On() && strstr(GetCommandLineA(), "-dbflowtest") && g_step >= 2) {
        pursuit::TestDebugFlowControls();
        return; // this probe owns driving/steps; ordinary KeepDriving must not fight it
    }
    if (bgtest::On() && strstr(GetCommandLineA(), "-dbtest")) pursuit::TestDebugControls();
    if (bgtest::On() && strstr(GetCommandLineA(), "-dbbreakertest") && g_step >= 2) pursuit::TestDebugBreakers();   // normal driving/pursuit continue
    if (bgtest::On() && strstr(GetCommandLineA(), "-dbbreakerdraw") && g_step >= 2) pursuit::TestBreakerDraw();
    if (bgtest::On() && strstr(GetCommandLineA(), "-dbpittest") && g_step >= 2) pursuit::TestPit();
    if (bgtest::On() && strstr(GetCommandLineA(), "-dbmenutest") && g_step >= 2) pursuit::TestDebugMenu();
    static int lastFlow = -1;
    if (flow != lastFlow) { Log("autotest: game flow %d -> %d", lastFlow, flow); lastFlow = flow; }
    if (g_step == 1 && bgtest::On() && strstr(GetCommandLineA(), "-realcareer")) RealCareerMenus(now, flow);
    switch (g_step) {
        case 0:  // wait for a settled frontend
            if (flow != 3) { g_t0 = now; break; }
            if (now - g_t0 > 12000 && bgtest::On() && strstr(GetCommandLineA(), "-realcareer")) {
                // -realcareer: the player's route through the menus (bgtest::StartCareer: Resume Career on the saved
                // profile, then Explore), so the run drives the save's own car; the caller backs the save up
                Log("autotest: -realcareer: pressing through the menus into the saved career");
                g_step = 1;
                g_t0 = now;
            } else if (now - g_t0 > 12000 && bgtest::On()) {   // background run: career free roam, without menu input
                Log("autotest: starting career free roam (0x5404A0), career traffic setting %d",
                    *reinterpret_cast<BYTE*>(0x83AA1C));
                LoadTestProfile();
                ArmTestCar();
                if (TestRace()) StartTestRace(); else StartCareerFreeRoam();
                g_step = 1;
                g_t0 = now;
            } else if (now - g_t0 > 12000 && !bgtest::On()) {
                *reinterpret_cast<BYTE*>(0x83AA1B) = 2;  // frontend traffic option -> heavy
                Log("autotest: starting free roam from the frontend");
                StartRace(true);
                g_step = 1;
                g_t0 = now;
            }
            break;
        case 1:
            if (flow == 6 && game::PlayerCar()) { Log("autotest: in game"); g_step = 2; g_t0 = now; }
            break;
        case 2:
            if (now - g_t0 > 6000 && bgtest::Probe()) { g_step = 20; g_t0 = now; break; }
            if (now - g_t0 > 6000) {
                DWORD player = game::Read<DWORD>(game::kPlayersByNumber);
                if (player && !bgtest::On()) { AutoPilotOn(reinterpret_cast<void*>(player)); Log("autotest: autopilot on"); }
                g_step = 3; g_t0 = now;
            }
            break;
        case 20:
            if (!ProbeStep(now - g_t0)) g_step = 21;
            break;
        case 3: {
            if (now - g_t0 > 1000 && bgtest::On()) KeepDriving(now);   // out of the garage, onto a road
            if (now - g_t0 > 8000 && strstr(GetCommandLineA(), "-nopursuit")) {   // free roam only (patrol tests)
                static bool heatSet = false;   // -heat N: the car's heat in free roam (patrol engagement tests)
                if (!heatSet && strstr(GetCommandLineA(), "-heat ")) { heatSet = true; pursuit::SetHeat(TestHeat()); Log("autotest: free-roam heat %d", TestHeat()); }
                break;
            }
            if (now - g_t0 > PursuitDelayMs()) {
                Log("autotest: forcing pursuit");
                pursuit::ForceStart();
                if (TestHeat() != 3) pursuit::SetHeat(TestHeat());
                g_step = 4; g_t0 = now;
            }
            break;
        }
        case 4: {
            static DWORD lastLog = 0;
            if (now - lastLog > 2000) { lastLog = now; pursuit::LogStatus(); }
            if (bgtest::On()) KeepDriving(now);
            if (now - g_t0 > 45000) { Log("autotest: raising heat to %d", TestHeat()); pursuit::SetHeat(TestHeat()); g_step = 5; }
            if (bgtest::On() && !pursuit::TestPursuitActive()) g_step = 5;   // lost early: restart from step 5
            break;
        }
        case 5: {
            if (pursuit::TestNF2EngineScenario() && pursuit::TestNF2Busted()) break;
            static DWORD lastLog = 0;
            if (now - lastLog > 2000) { lastLog = now; pursuit::LogStatus(); }
            if (bgtest::On()) KeepDriving(now);
            static DWORD idleSince = 0;   // background runs: a lost pursuit starts again after 5 s, for more test time
            if (bgtest::On() && !pursuit::TestPursuitActive() && !strstr(GetCommandLineA(), "-norestart")) {   // -norestart: one pursuit only
                if (!idleSince || arrest::Active()) idleSince = now;   // (not during a bust's arrest scene)
                else if (now - idleSince > 5000 && !strstr(GetCommandLineA(), "-bustafter ")) { Log("autotest: pursuit over, forcing a new one"); pursuit::ForceStart(); pursuit::SetHeat(TestHeat()); idleSince = 0; }
            } else idleSince = 0;
            break;
        }
    }
}

}  // namespace autotest
