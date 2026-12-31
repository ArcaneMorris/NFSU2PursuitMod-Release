// NFSU2 Pursuit Mod - entry point. Loaded by Ultimate ASI Loader (dinput8.dll) from scripts\.
#ifndef MOD_VERSION
#define MOD_VERSION "dev"   // build.bat passes the root VERSION file
#endif
#ifndef MOD_COMMIT
#define MOD_COMMIT "unknown"
#endif
#include <windows.h>
#include <stdio.h>
#include <stdarg.h>
#include <string.h>
#include <share.h>
#include "config.h"
#include "game.h"
#include "pursuit.h"
#include "siren.h"
#include "music.h"
#include "chatter.h"
#include "nativespeech.h"
#include "carpool.h"
#include "lightbar.h"
#include "copengine.h"
#include "bgtest.h"
#include "roads.h"
#include "wroad.h"
#include "mwhud.h"
#include "watch.h"
#include "worldray.h"
#include "testsession.h"
#include "introaudio.h"
#include "arrestaudio.h"
#include "radaraudio.h"
#include "rewardaudio.h"
#include "speedbreaker.h"
#include "mwmix.h"
#include "collisionaudio.h"
#include "copdamage.h"
#include "rbprops.h"
#include "arrest.h"
#include "pursuitcam.h"
#include "photomode.h"
#include "overlay.h"
#include "visualtreatment.h"
#include "uitextures.h"

namespace autotest { void Tick(); void PlayerDumpTick(); }

Config g_cfg;
namespace game { void** g_carTable = reinterpret_cast<void**>(kCarTable); }
char g_statsPath[MAX_PATH];   // scripts\NFSU2PursuitStats.ini (career [Stats]; the DB1 sandbox redirects it)
void Log(const char* fmt, ...);

namespace {

FILE* g_log = nullptr;
// Log flushing (2026-11-29, v0.6.4): a pursuit writes ~190 lines/s and each used to be flushed to disk on its own. Now the
// file has a 64 KB buffer flushed at most once a second (LogFlushDue, also polled each frame by pursuit::Draw), at once
// for a line that mentions an exception, from an unhandled-exception filter (chained to the previous one) and at unload.
DWORD g_logFlushedAt = 0;
bool g_logDirty = false;
// DebugLog = 2 (GitHub issue 5): the short log. Each kind of line (one format string) at most once every 10 s.
constexpr DWORD kShortLogGap = 10000;
struct LogKind { const char* fmt; DWORD at; };
LogKind g_logKinds[4096];
bool ShortLogSkips(const char* fmt) {
    if (g_cfg.debugLog != 2) return false;
    const DWORD now = GetTickCount();
    LogKind& k = g_logKinds[(DWORD(fmt) >> 2) % 4096];   // (two kinds in one slot: both are written)
    if (k.fmt == fmt && now - k.at < kShortLogGap) return true;
    k = {fmt, now};
    return false;
}
LPTOP_LEVEL_EXCEPTION_FILTER g_prevCrashFilter = nullptr;
LONG WINAPI CrashFlushLog(EXCEPTION_POINTERS* e) {
    if (g_log) fflush(g_log);
    return g_prevCrashFilter ? g_prevCrashFilter(e) : EXCEPTION_CONTINUE_SEARCH;
}
char g_dir[MAX_PATH];
char g_mwDir[MAX_PATH] = "";   // Most Wanted's install folder, with a trailing backslash
DWORD g_origMainLoopTarget = 0;

bool Matches(DWORD addr, const char* hex) {
    __try {
        const BYTE* p = reinterpret_cast<const BYTE*>(addr);
        for (size_t i = 0; hex[i * 2] && hex[i * 2 + 1]; ++i) {
            char byteStr[3] = {hex[i * 2], hex[i * 2 + 1], 0};
            if (p[i] != BYTE(strtoul(byteStr, nullptr, 16))) return false;
        }
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// Most Wanted's SOUND\PFDATA folder: the ini's MWPath, else MW's install path from the registry,
// else a "Need For Speed Most Wanted*" folder next to this game's folder.
bool FindMostWanted(char* out) {
    char base[MAX_PATH] = "";
    // release test: a player without Most Wanted (this PC's registry always finds it); hidden runs only
    if (strstr(GetCommandLineA(), "-bgtest") && strstr(GetCommandLineA(), "-nomwtest")) {
        Log("music: Most Wanted not found - set MWPath in the ini (-nomwtest)");
        return false;
    }
    if (g_cfg.mwPath[0]) strcpy_s(base, g_cfg.mwPath);
    const char* keys[] = {"SOFTWARE\\EA GAMES\\Need for Speed Most Wanted",
                          "SOFTWARE\\EA GAMES\\Need for Speed Most Wanted Black Edition"};
    for (const char* k : keys) {
        if (base[0]) break;
        HKEY h;
        if (RegOpenKeyExA(HKEY_LOCAL_MACHINE, k, 0, KEY_READ, &h) == ERROR_SUCCESS) {
            DWORD n = sizeof(base), type = 0;
            if (RegQueryValueExA(h, "Install Dir", nullptr, &type, reinterpret_cast<BYTE*>(base), &n) != ERROR_SUCCESS) base[0] = 0;
            RegCloseKey(h);
        }
    }
    if (!base[0]) {  // <U2 folder>\..\Need For Speed Most Wanted*  (this dll lives in <U2 folder>\scripts\)
        char pattern[MAX_PATH];
        sprintf_s(pattern, "%s..\\..\\Need For Speed Most Wanted*", g_dir);
        WIN32_FIND_DATAA fd;
        HANDLE f = FindFirstFileA(pattern, &fd);
        if (f != INVALID_HANDLE_VALUE) {
            sprintf_s(base, "%s..\\..\\%s", g_dir, fd.cFileName);
            FindClose(f);
        }
    }
    if (!base[0]) { Log("music: Most Wanted not found - set MWPath in the ini"); return false; }
    size_t n = strlen(base);
    sprintf_s(g_mwDir, "%s%s", base, n && base[n - 1] != '\\' ? "\\" : "");
    sprintf_s(out, MAX_PATH, "%sSOUND\\PFDATA\\", g_mwDir);
    return true;
}

// Frame times, logged every 30 s: average fps, frames over 50 ms (stutters) and the worst one.
void FrameStats() {
    static LARGE_INTEGER freq{}, last{};
    static double total = 0, worst = 0;
    static int frames = 0, slow = 0;
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    if (!freq.QuadPart) QueryPerformanceFrequency(&freq);
    if (last.QuadPart) {
        double ms = double(now.QuadPart - last.QuadPart) * 1000.0 / double(freq.QuadPart);
        total += ms;
        ++frames;
        if (ms > 50.0) ++slow;
        if (ms > worst) worst = ms;
        if (total >= 30000.0) {
            Log("frames: %.0f fps average, %d over 50 ms, worst %.0f ms", frames * 1000.0 / total, slow, worst);
            worldray::LogStats();
            pursuit::LogDriveStats();
            // Memory headroom: U2's Main Pool (0x828218, grown from the CRT heap by 0x43FAB0: +0x24 size, +0x28 in
            // use, +0x2C peak) and the process's address space (SPEED2.EXE isn't large-address-aware: 2 GB).
            const int* pool = reinterpret_cast<const int*>(0x828218);
            MEMORYSTATUSEX ms = {sizeof(ms)};
            GlobalMemoryStatusEx(&ms);
            Log("memory: main pool %d MB (in use %d, peak %d), address space used %llu of %llu MB",
                pool[9] >> 20, pool[10] >> 20, pool[11] >> 20, (ms.ullTotalVirtual - ms.ullAvailVirtual) >> 20,
                ms.ullTotalVirtual >> 20);
            // U2's car slot pools (0x440B40: +0x14 flags, bit 0 growable; +0x18 in use, +0x1C peak, +0x2C slots), B11
            static const struct { DWORD at; const char* name; } kPools[] = {
                {0x8A1BE4, "PartModel"}, {0x8A1C1C, "EmitterPos"}, {0x86AD60, "CollisionBody"}, {0x8A1CF4, "TexPack"},
                {0x8A1CF8, "SolidPack"}, {0x8A1CFC, "SkinLayer"}, {0x8A1D00, "RideInfo"},
                // P7: the per-car physics and AI pools (0x598F10: rigid bodies = cars + 32, the rest = cars; 0x41xxxx AI)
                {0x86B2E0, "RigidBody"}, {0x86B2E8, "Wheel"}, {0x86B2F0, "DriveTrain"}, {0x81CB70, "AIGoal"},
                {0x81CB6C, "AIAction"}, {0x89012C, "Extrapolated"}};
            char line[1024];
            int n = 0;
            // a world reload frees pools without clearing these globals (live test 6 crash): guard the reads
            __try {
                for (const auto& p : kPools) {
                    const int* q = *reinterpret_cast<int* const*>(p.at);
                    if (q) n += wsprintfA(line + n, " %s %d/%d (peak %d, fl %X)", p.name, q[6], q[11], q[7], q[5]);
                }
            } __except (EXCEPTION_EXECUTE_HANDLER) {
                n += wsprintfA(line + n, " (stale pool)");
            }
            {   // P7: the AI world's car array (now / capacity / peak)
                int now = 0, cap = 0, peak = 0;
                __try { carpool::WorldCarStats(&now, &cap, &peak); } __except (EXCEPTION_EXECUTE_HANDLER) {}
                n += wsprintfA(line + n, " WorldCars %d/%d (peak %d)", now, cap, peak);
            }
            Log("pools:%s", n ? line : " none");
            carpool::AuditSkinLayers("periodic", nullptr);
            carpool::LogLoaderRides();
            // B11: the car texture packs (TexPack slots, 0x61C570: name +8, users +0x50, state +0x52 (2 = no file),
            // +0x53, flags +0x54), every slot of the pool's chunks (+8 next chunk, +0x24 slots, +0x28 slot size)
            __try {
                n = 0;
                for (const BYTE* c = *reinterpret_cast<const BYTE* const*>(0x8A1CF4); c && n < 440;
                     c = *reinterpret_cast<const BYTE* const*>(c + 8)) {
                    const int count = *reinterpret_cast<const int*>(c + 0x24), size = *reinterpret_cast<const int*>(c + 0x28);
                    for (int i = 0; i < count && n < 440; ++i) {
                        const BYTE* s = c + 0x30 + i * size;
                        if (_strnicmp(reinterpret_cast<const char*>(s + 8), "CARS", 4)) continue;
                        const char* nm = reinterpret_cast<const char*>(s + 13);
                        char shortName[20];
                        lstrcpynA(shortName, nm, 16);
                        if (char* e = strchr(shortName, '\\')) *e = 0;
                        n += wsprintfA(line + n, " %s:%d/%d/%d/%X", shortName, *reinterpret_cast<const short*>(s + 0x50),
                                       s[0x52], s[0x53], *reinterpret_cast<const int*>(s + 0x54));
                    }
                }
                Log("texpacks (users/state/+53/flags):%s", n ? line : " none");
            } __except (EXCEPTION_EXECUTE_HANDLER) {}
            pursuit::LogRacers();
            total = worst = 0;
            frames = slow = 0;
        }
    }
    last = now;
}

// Hidden-test harness: where autotest::Tick faulted (code, address, AV target), then the handler stops it.
static int AutotestFault(EXCEPTION_POINTERS* e) {
    const EXCEPTION_RECORD* r = e->ExceptionRecord;
    HMODULE mod = nullptr;   // which image, and the offset in it (build\NFSU2Pursuit.map has the mod's symbols)
    char name[MAX_PATH] = "?";
    if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           static_cast<LPCSTR>(r->ExceptionAddress), &mod) && mod)
        GetModuleFileNameA(mod, name, MAX_PATH);
    const char* base = strrchr(name, '\\');
    Log("autotest: fault %08X at %p = %s+0x%X (image base %p, access %p, ebp %08X, esp %08X)", r->ExceptionCode,
        r->ExceptionAddress, base ? base + 1 : name, unsigned(uintptr_t(r->ExceptionAddress) - uintptr_t(mod)), mod,
        r->NumberParameters > 1 ? reinterpret_cast<void*>(r->ExceptionInformation[1]) : nullptr,
        unsigned(e->ContextRecord->Ebp), unsigned(e->ContextRecord->Esp));
    // return addresses on the stack that point into the mod (a poor man's call stack)
    if (mod) {
        const uintptr_t lo = uintptr_t(mod), hi = lo + 0x240000;
        const DWORD* sp = reinterpret_cast<const DWORD*>(e->ContextRecord->Esp);
        char buf[512] = ""; size_t n = 0; int found = 0;
        for (int i = 0; i < 256 && found < 12; ++i) {
            DWORD v = 0;
            if (IsBadReadPtr(sp + i, 4)) break;
            v = sp[i];
            if (v > lo && v < hi) { n += sprintf_s(buf + n, sizeof(buf) - n, " +0x%X", unsigned(v - lo)); ++found; }
        }
        Log("autotest: stack (mod offsets):%s", buf);
    }
    return EXCEPTION_EXECUTE_HANDLER;
}

// -sbpause (hidden tests, with -sbtest): U2's pause flag held for 2 s from 3 s into the Speedbreaker (mwmix pause guard)
void SbPauseTest(DWORD now) {
    static const bool test = bgtest::On() && strstr(GetCommandLineA(), "-sbpause");
    static DWORD sbOnAt = 0;
    static int phase = 0;
    if (!test) return;
    if (phase == 0 && speedbreaker::Active()) { sbOnAt = now; phase = 1; }
    if (phase == 1 && now - sbOnAt >= 3000) { *reinterpret_cast<int*>(game::kGamePaused) = 1; phase = 2; Log("SBPAUSE: paused (test)"); }
    if (phase == 2 && now - sbOnAt >= 5000) { *reinterpret_cast<int*>(game::kGamePaused) = 0; phase = 3; Log("SBPAUSE: resumed (test)"); }
}

// -musicpause (hidden tests): U2's pause flag held for 10 s once the pursuit music has played 20 s (music freeze check)
void MusicPauseTest(DWORD now) {
    static const bool test = bgtest::On() && strstr(GetCommandLineA(), "-musicpause");
    static DWORD playingAt = 0, pausedAt = 0;
    static int phase = 0;
    if (!test) return;
    if (phase == 0 && music::Playing()) { playingAt = now; phase = 1; }
    if (phase == 1 && now - playingAt >= 20000) { *reinterpret_cast<int*>(game::kGamePaused) = 1; pausedAt = now; phase = 2; Log("MUSICPAUSE: paused (test)"); }
    if (phase == 2 && now - pausedAt >= 10000) { *reinterpret_cast<int*>(game::kGamePaused) = 0; phase = 3; Log("MUSICPAUSE: resumed (test)"); }
}

// B90 diagnostic (live35 2026-11-20: after minimizing several times the audio stayed muted; the log had no main-loop
// frame from 22:55:05 to the exit 63 s later): the main loop's last frame, the window state, and a watcher thread that
// logs a stall over 5 s and how it ended.
volatile DWORD g_lastFrameTick = 0;
DWORD WINAPI FrameWatch(LPVOID) {
    bool stalled = false;
    DWORD since = 0;
    for (;;) {
        Sleep(1000);
        const DWORD last = g_lastFrameTick;
        if (!last) continue;
        const DWORD gap = GetTickCount() - last;
        const HWND hwnd = game::Read<HWND>(game::kGameHwnd);
        const int flow = game::Read<int>(game::kGameFlowManager);   // 4/5 = loading: no frames by design, not B90
        if (!stalled && gap > 5000 && flow == 6) {
            stalled = true; since = last;
            Log("B90 watch: main loop stalled %.1f s in game (window %p iconic %d visible %d foreground %d, paused %d)", gap / 1000.0, hwnd,
                hwnd ? int(IsIconic(hwnd)) : -1, hwnd ? int(IsWindowVisible(hwnd)) : -1, int(hwnd && GetForegroundWindow() == hwnd),
                game::Read<int>(game::kGamePaused));
        } else if (stalled && last != since) {
            stalled = false;
            Log("B90 watch: main loop running again (game flow %d, window iconic %d foreground %d)", flow,
                hwnd ? int(IsIconic(hwnd)) : -1, int(hwnd && GetForegroundWindow() == hwnd));
        }
    }
}
void FocusLog() {
    const HWND hwnd = game::Read<HWND>(game::kGameHwnd);
    if (!hwnd) return;
    static int last = -1;
    const int state = int(GetForegroundWindow() == hwnd) | int(IsIconic(hwnd)) << 1 | int(game::Read<int>(game::kGamePaused) != 0) << 2;
    if (state != last) {
        Log("B90 focus: game window %s%s, U2 paused %d", state & 1 ? "in front" : "not in front", state & 2 ? ", minimized" : "",
            (state >> 2) & 1);
        last = state;
    }
}

// B122 / B123: U2's entry point calls its main function (0x75BE2B -> 0x580E00) once every ASI is loaded.
DWORD g_origMain = 0;
void AfterAsis() {
    static bool done = false;
    if (done) return;
    done = true;
    carpool::AfterAsis();
    testsession::AfterAsis();
}
__declspec(naked) void MainThunk() {
    __asm {
        pushad
        pushfd
        call AfterAsis
        popfd
        popad
        jmp dword ptr [g_origMain]
    }
}

void __cdecl FrameHook() {
    g_lastFrameTick = GetTickCount();
    FocusLog();
    testsession::OnFrame();
    if (!g_origMain) AfterAsis();   // (only if the entry point's call wasn't there)
    FrameStats();
    if (!g_cfg.enabled || !g_cfg.mwHud || game::Read<int>(game::kGameFlowManager)!=6 || !mwhud::ResultsWaiting()) rewardaudio::Stop();
    else rewardaudio::Tick(!bgtest::On() && GetForegroundWindow()!=game::Read<HWND>(game::kGameHwnd));
    const HWND audioHwnd = game::Read<HWND>(game::kGameHwnd);
    radaraudio::Tick(g_cfg.enabled && g_cfg.mwHud && g_cfg.mwCopRadar && game::Read<int>(game::kGameFlowManager)==6 &&
        !game::Read<int>(game::kGamePaused) && (bgtest::On() || !audioHwnd || GetForegroundWindow()==audioHwnd));
    static bool audioTried = false;  // winmm must not be started under the loader lock in DllMain
    if (!audioTried) {
        audioTried = true;
        char soundDir[MAX_PATH];
        sprintf_s(soundDir, "%sNFSU2Pursuit\\", g_dir);
        if (g_cfg.siren && !siren::Start(g_cfg.sirenVolume, soundDir)) Log("siren: waveOut unavailable, running silent");
        if (HANDLE w = CreateThread(nullptr, 0, FrameWatch, nullptr, 0, nullptr)) CloseHandle(w);   // B90
        {   // the mod's on-screen text in U2's UI font (photo mode, debug menu, messages)
            char globalA[MAX_PATH];
            sprintf_s(globalA, "%s..\\GLOBAL\\GLOBALA.BUN", g_dir);
            overlay::LoadGameFont(globalA);
        }
        char pfdata[MAX_PATH];
        bool haveMW = (g_cfg.music || g_cfg.mwHud || g_cfg.chatter || g_cfg.copEngine || g_cfg.mwPursuitCam) && FindMostWanted(pfdata);
        if (haveMW && g_cfg.copEngine) {
            char u2Dir[MAX_PATH];
            sprintf_s(u2Dir, "%s..\\", g_dir);
            copengine::CopyAssets(g_mwDir, u2Dir);
        }
        if (haveMW && g_cfg.music) music::Init(pfdata, g_cfg.musicVolume);
        if (haveMW && g_cfg.mwPursuitCam) introaudio::Init(g_mwDir, g_cfg.musicVolume);
        if (haveMW) arrestaudio::Init(g_mwDir, g_cfg.musicVolume);   // B47 arrest scene stream
        if (haveMW && g_cfg.mwHud && g_cfg.mwCopRadar) radaraudio::Init(g_mwDir, g_cfg.musicVolume);
        if (haveMW && g_cfg.mwHud) rewardaudio::Init(g_mwDir, g_cfg.musicVolume);
        if (haveMW && g_cfg.speedbreaker) speedbreaker::Init(g_mwDir, g_cfg.musicVolume);
        if (haveMW) visualtreatment::Init(g_mwDir);   // P16 / NF3 / NF14 screen treatment
        if (haveMW && g_cfg.mwHud) mwhud::Init(g_mwDir);
        if (g_cfg.mwHud) {   // NF25: does nothing when MW's screens loaded
            char icons[MAX_PATH];
            sprintf_s(icons, "%sNFSU2Pursuit\\MWIcons.bin", g_dir);
            mwhud::InitWithoutArt(icons);
        }
        if (haveMW) pursuit::SetMwDir(g_mwDir);
        if (haveMW) rbprops::Init(g_mwDir, g_cfg.musicVolume);   // NF6 tyre sounds
        if (haveMW) collisionaudio::Init(g_mwDir);                // NF16 MW collision audio (smackables)
        if (!haveMW) g_cfg.chatter = false;   // NF25: no police radio without MW (as CopChatter = 0: the two fixed lines show as text)
        if (haveMW && g_cfg.chatter && !chatter::Init(g_mwDir, g_cfg.chatterVolume)) g_cfg.chatter = false;
        if (g_cfg.chatter) nativespeech::Init(g_mwDir, pursuit::NativeLine);   // P9: MW speech director (roadblock flow)
        nativespeech::SetForce911Callback(pursuit::Force911);                 // B26
        if (g_cfg.chatter && bgtest::On()) chatter::DrainWhenMuted(true);   // hidden window: lines still run out (silently)
        char routes[MAX_PATH];
        sprintf_s(routes, "%s..\\TRACKS\\ROUTESL4RA\\RoutesFreeRoam.bin", g_dir);
        if (g_cfg.copDriver) {
            roads::Load(routes);
            DWORD t0 = GetTickCount();
            char stream[MAX_PATH];
            sprintf_s(stream, "%s..\\TRACKS\\STREAML4RA.BUN", g_dir);
            if (const char* ab = strstr(GetCommandLineA(), "-b126 ")) wroad::g_b126 = atoi(ab + 6);   // hidden-test A/B
            if (wroad::LoadWalls(stream)) Log("wwalls: read in %u ms", GetTickCount() - t0);   // B126
            t0 = GetTickCount();
            if (wroad::Build(routes)) Log("wroad: built in %u ms", GetTickCount() - t0);
        }
    }
    bgtest::OnFrame(game::Read<HWND>(game::kGameHwnd));
    pursuit::OnFrame();
    photomode::Tick();   // NF17
    __try { copdamage::Update(); } __except (EXCEPTION_EXECUTE_HANDLER) {}   // B28/NF1
    // NF14: MW's Speedbreaker (sets U2's simulation speed; cinematics = MW's NIS gate)
    __try {
        const bool inWorld = game::Read<int>(game::kGameFlowManager) == 6 && game::PlayerCar();
        speedbreaker::Tick(g_cfg.enabled && g_cfg.speedbreaker && inWorld,
                           arrest::Active() || arrest::MomentActive() || pursuitcam::Active() || photomode::Active() ||
                           !game::NativeHudShown());
    } __except (EXCEPTION_EXECUTE_HANDLER) { speedbreaker::Restore(); }
    // NF3 / NF14: MW mixer events (inputs 1 and 8) on U2's own volume sliders, on real time
    __try {
        static DWORD mixLast = GetTickCount();
        const DWORD mixNow = GetTickCount();
        const float mixDt = (mixNow - mixLast) * 0.001f;
        mixLast = mixNow;
        const bool inWorld = game::Read<int>(game::kGameFlowManager) == 6 && game::PlayerCar();
        SbPauseTest(mixNow);
        MusicPauseTest(mixNow);
        const bool paused = game::Read<int>(game::kGamePaused) != 0 && !pursuitcam::Active();   // (the camera's hold: Uves)
        mwmix::Update(g_cfg.enabled && inWorld, speedbreaker::Active(), mixDt > 0.1f ? 0.1f : mixDt, paused);
        // P16 / NF3 / NF14: MW's IVisualTreatment (INIS stand-in = the arrest scene; rendered from pursuit::HudPassHook)
        visualtreatment::Tick(g_cfg.enabled && inWorld && !photomode::Active(), arrest::Active(), pursuit::VtHeat(),
                              pursuit::VtPursued(), speedbreaker::Active(), mixDt > 0.1f ? 0.1f : mixDt, paused);
        collisionaudio::Update(g_cfg.enabled && inWorld, game::Read<int>(game::kGamePaused) != 0, mixDt > 0.1f ? 0.1f : mixDt);   // NF16
    } __except (EXCEPTION_EXECUTE_HANDLER) { mwmix::Restore(); }
    static DWORD modelsDumped = 0;
    if (g_cfg.logModels && GetTickCount() - modelsDumped > 20000) {
        modelsDumped = GetTickCount();
        char path[MAX_PATH];
        sprintf_s(path, "%smodels.log", g_dir);
        models::Dump(path);
    }
    __try { autotest::PlayerDumpTick(); } __except (EXCEPTION_EXECUTE_HANDLER) {}
    if (g_cfg.autoTest) {
        __try { autotest::Tick(); } __except (AutotestFault(GetExceptionInformation())) { g_cfg.autoTest = false; Log("autotest: exception, stopped"); }
    }
}

// Replaces the rel32 of "call 0x4022C0" at 0x581475. Preserves every register and the flags,
// runs our frame, then continues into whatever that call pointed at before us.
__declspec(naked) void MainLoopThunk() {
    __asm {
        pushad
        pushfd
        call FrameHook
        popfd
        popad
        jmp dword ptr [g_origMainLoopTarget]
    }
}

bool PatchCall(DWORD site, void* fn, DWORD* oldTarget) {
    DWORD prot;
    if (!VirtualProtect(reinterpret_cast<void*>(site), 5, PAGE_EXECUTE_READWRITE, &prot)) return false;
    DWORD* rel = reinterpret_cast<DWORD*>(site + 1);
    *oldTarget = site + 5 + *rel;
    *rel = DWORD(fn) - (site + 5);
    VirtualProtect(reinterpret_cast<void*>(site), 5, prot, &prot);
    FlushInstructionCache(GetCurrentProcess(), reinterpret_cast<void*>(site), 5);
    return true;
}

// Jump detour: the first `len` bytes (whole instructions) move to an executable trampoline that jumps back.
bool Detour(DWORD target, void* fn, int len, DWORD* trampoline) {
    BYTE* t = static_cast<BYTE*>(VirtualAlloc(nullptr, 32, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
    if (!t) return false;
    memcpy(t, reinterpret_cast<void*>(target), len);
    t[len] = 0xE9;
    *reinterpret_cast<DWORD*>(t + len + 1) = (target + len) - DWORD(t + len + 5);
    DWORD prot;
    if (!VirtualProtect(reinterpret_cast<void*>(target), len, PAGE_EXECUTE_READWRITE, &prot)) return false;
    BYTE* p = reinterpret_cast<BYTE*>(target);
    p[0] = 0xE9;
    *reinterpret_cast<DWORD*>(p + 1) = DWORD(fn) - (target + 5);
    for (int i = 5; i < len; ++i) p[i] = 0x90;
    VirtualProtect(reinterpret_cast<void*>(target), len, prot, &prot);
    FlushInstructionCache(GetCurrentProcess(), reinterpret_cast<void*>(target), len);
    *trampoline = DWORD(t);
    return true;
}

void Init(HMODULE self) {
    GetModuleFileNameA(self, g_dir, MAX_PATH);
    if (char* slash = strrchr(g_dir, '\\')) slash[1] = 0;
    char ini[MAX_PATH], logPath[MAX_PATH];
    sprintf_s(ini, "%sNFSU2Pursuit.ini", g_dir);
    sprintf_s(g_statsPath, "%sNFSU2PursuitStats.ini", g_dir);   // B86: career progress in its own file
    sprintf_s(logPath, "%sNFSU2Pursuit.log", g_dir);
    MoveStats(ini, g_statsPath);   // an older version's [Stats] block moves out of the settings
    UpdateConfig(ini);           // B86: adds options an older ini lacks, drops retired ones
    LoadConfig(g_cfg, ini);
    if (bgtest::Init()) g_cfg.autoTest = true;   // launched with -bgtest: unattended self-test, out of sight
    if (g_cfg.debugLog) g_log = _fsopen(logPath, "w", _SH_DENYNO);  // readable while the game runs
    if (g_log) {
        setvbuf(g_log, nullptr, _IOFBF, 1 << 16);
        g_prevCrashFilter = SetUnhandledExceptionFilter(&CrashFlushLog);
    }
    Log("NFSU2 Pursuit Mod %s (%s) loading", MOD_VERSION, MOD_COMMIT);   // build.bat: the root VERSION file, git HEAD

    bool ok = true;
    for (const auto& sig : game::kSignatures) {
        if (!Matches(sig.addr, sig.hex)) {
            Log("signature mismatch at 0x%06X (%s): this is not the SPEED2.EXE v1.2 the mod was built for", sig.addr, sig.name);
            ok = false;
        }
    }
    if (!ok) {
        Log("mod disabled. Install the v1.2 patch (4,800,512-byte SPEED2.EXE) and try again.");
        return;
    }
    if (!testsession::Init(g_statsPath, g_cfg.debugMenu)) {
        g_cfg.autoTest = false;
        g_cfg.enabled = false;
        Log("DB1 sandbox failed; mod/autotest disabled. Exit this launch and inspect the log.");
        return;
    }
    // Debug career copy only (user 2026-11-01: mark breakers / hiding spots in areas the career hasn't opened): no
    // area barriers. U2 enables its barrier scenery groups by name at world load (0x578060: "BARRIERS_%d" by region,
    // "PLAYER_BARRIERS_%d", "BARRIERS_CAREER%d" by career stage [0x862838]; the player car's barrier collision 0x5F54A0
    // uses the same formats); with the first letter changed the names match no group, so none is shown or solid.
    if (g_cfg.debugMenu) {
        int changed = 0;
        for (DWORD at : {0x7A0794u, 0x7A0780u, 0x7A0738u}) {
            char* fmt = reinterpret_cast<char*>(at);
            DWORD old = 0;
            if ((!strncmp(fmt, "BARRIERS_", 9) || !strncmp(fmt, "PLAYER_BARRIERS_", 16)) &&
                VirtualProtect(fmt, 1, PAGE_READWRITE, &old)) {
                fmt[0] = 'X';
                VirtualProtect(fmt, 1, old, &old);
                ++changed;
            }
        }
        Log("debug career copy: area barriers off (%d of 3 barrier group names changed)", changed);
    }
    pursuit::Init();
    if (!PatchCall(game::kMainLoopCallSite, &MainLoopThunk, &g_origMainLoopTarget)) {
        Log("could not patch the main loop");
        return;
    }
    Log("main loop hooked at 0x%06X (previous target 0x%06X)", game::kMainLoopCallSite, g_origMainLoopTarget);
    // Whole first instruction = mov eax,[0x863444], 5 bytes, no relative operand to relocate.
    if (Matches(0x499640, "a14434860085c07439568b354c348600") &&
        Detour(0x499640, reinterpret_cast<void*>(&pursuit::ShopEnterHook), 5, pursuit::ShopEnterOriginal()))
        Log("NF12: confirmed shop entry hooked (cooldown escapes)");
    else Log("NF12: shop-entry hook unavailable (signature mismatch or detour failed)");
    // The accepted race callback starts with the same complete5-byte absolute load.
    if (Matches(0x499B10, "a1443486008b1548348600f7d81bc0") &&
        Detour(0x499B10, reinterpret_cast<void*>(&pursuit::RaceEnterHook), 5, pursuit::RaceEnterOriginal()))
        Log("NF12: accepted race entry hooked (active-pursuit restriction)");
    else Log("NF12: race-entry hook unavailable (signature mismatch or detour failed)");
    // U2's engage-trigger check 0x5278F0: push esi / mov esi,ecx / mov al,[esi+0x7138] (9 bytes, no relative operand).
    if (Matches(0x5278F0, "568bf18a863871000084c0") &&
        Detour(0x5278F0, reinterpret_cast<void*>(&pursuit::EngageAvailableHook), 9, pursuit::EngageAvailableOriginal()))
        Log("NF12: engage-trigger check hooked (engage key ignored during a chase)");
    else Log("NF12: engage-trigger hook unavailable (signature mismatch or detour failed)");
    // NF19: the minimap's per-icon "draw it?" call (0x4CAD16 -> 0x4CA6D0, element in ecx)
    if (Matches(0x4CAD16, "e8b5f9ffff") &&
        PatchCall(0x4CAD16, reinterpret_cast<void*>(&pursuit::MinimapIconHook), pursuit::MinimapIconOriginal()))
        Log("NF19: minimap icon call hooked (race icons hidden during a chase)");
    else Log("NF19: minimap icon hook unavailable (signature mismatch)");
    // L32: U2's per-frame pose of a scene-bound car (0x439240 -> 0x4309D0), skipped for the player while MW's AI
    // drives it in a breaker moment (arrest.cpp)
    if (Matches(0x4392C5, "e80677ffff") && PatchCall(0x4392C5, reinterpret_cast<void*>(&arrest::SceneCarDriveHook), arrest::SceneCarDriveOriginal()))
        Log("NF11: scene car drive call hooked (original 0x%06X)", *arrest::SceneCarDriveOriginal());
    else Log("NF11: scene car drive hook unavailable (signature mismatch)");
    // B114: a breaker moment takes only the player's car, never the opponents of a race (arrest.cpp)
    if (Matches(0x43B135, "e87677ffff") && Matches(0x437A66, "e825761b00") &&
        PatchCall(0x43B135, reinterpret_cast<void*>(&arrest::SceneBindHook), arrest::SceneBindOriginal()) &&
        PatchCall(0x437A66, reinterpret_cast<void*>(&arrest::SceneEndRoutesHook), arrest::SceneEndRoutesOriginal()))
        Log("B114: scene car binding hooked (originals 0x%06X, 0x%06X)", *arrest::SceneBindOriginal(), *arrest::SceneEndRoutesOriginal());
    else Log("B114: scene car binding hook unavailable (signature mismatch)");
    // B120: U2's race-over message for a result it has no text for (0xA074449F "Bad HUD string."): a bust says BUSTED
    if (Matches(0x4C83B2, "689f4474a052e8") && PatchCall(0x4C83B8, reinterpret_cast<void*>(&pursuit::RaceOverTextHook), pursuit::RaceOverTextOriginal()))
        Log("B120: race-over message hooked (original 0x%06X)", *pursuit::RaceOverTextOriginal());
    else Log("B120: race-over message hook unavailable (signature mismatch)");
    // NF17: U2's HUD mask (0x600590's call of 0x600090) is 0 while photo mode is on: U2 hides its whole HUD itself
    photomode::InstallKeyFilter();
    if (Matches(0x600595, "e8f6faffff") &&
        PatchCall(0x600595, reinterpret_cast<void*>(&photomode::HudMaskHook), reinterpret_cast<DWORD*>(photomode::HudMaskOriginal()))) {
        photomode::HudMaskHooked();
        Log("NF17: HUD mask call hooked (original 0x%06X)", *photomode::HudMaskOriginal());
    } else Log("NF17: HUD mask hook unavailable (signature mismatch): photo mode hides the HUD through FEng bits");
    if (PatchCall(game::kAssignTrafficCallSite, reinterpret_cast<void*>(&pursuit::AssignTrafficHook), pursuit::AssignTrafficOriginal()))
        Log("traffic model assignment hooked (original 0x%06X)", *pursuit::AssignTrafficOriginal());
    // U2's traffic recycler parks cars (Car::Park 0x5F6E20: out of play, moved off-map) from three places; units
    // in a pursuit are exempt from all of them (0x40BEE0 far recently-added cars, 0x40BF60 cars off a valid road
    // section, 0x40BFB0 cars over 250 m away)
    for (DWORD site : {0x40BF46u, 0x40BF99u}) {
        DWORD old = 0;
        if (PatchCall(site, reinterpret_cast<void*>(&pursuit::ParkCarHook), &old)) Log("traffic park call at 0x%06X hooked", site);
    }
    if (PatchCall(game::kParkCarCallSite, reinterpret_cast<void*>(&pursuit::ParkCarHook), pursuit::ParkCarOriginal()))
        Log("traffic recycler hooked (original 0x%06X)", *pursuit::ParkCarOriginal());
    if (PatchCall(0x42FA8D, reinterpret_cast<void*>(&pursuit::RespawnCheckHook), pursuit::RespawnCheckOriginal()))
        Log("traffic respawner check hooked (original 0x%06X)", *pursuit::RespawnCheckOriginal());
    if (PatchCall(0x42FA9D, reinterpret_cast<void*>(&pursuit::RespawnPlaceHook), pursuit::RespawnPlaceOriginals(0)) &&
        PatchCall(0x42F86A, reinterpret_cast<void*>(&pursuit::RespawnFirstHook), pursuit::RespawnPlaceOriginals(1)) &&
        PatchCall(0x42F8D7, reinterpret_cast<void*>(&pursuit::RespawnPursuitHook), pursuit::RespawnPlaceOriginals(2)) &&
        PatchCall(0x42F8F7, reinterpret_cast<void*>(&pursuit::RespawnRoamHook), pursuit::RespawnPlaceOriginals(3)))
        Log("traffic respawner placement diagnostic hooked");
    if (PatchCall(0x41826D, reinterpret_cast<void*>(&pursuit::StoppedCarNearHook), pursuit::StoppedCarNearOriginal()))
        Log("traffic respawner stopped-car check replaced");
    if (Detour(game::kCarReset, reinterpret_cast<void*>(&pursuit::CarResetHook), 6, pursuit::CarResetOriginal()))
        Log("Car::Reset diagnostic hooked");
    if (Detour(game::kSetSimMode, reinterpret_cast<void*>(&pursuit::SetSimModeHook), 7, pursuit::SetSimModeOriginal()))
        Log("Car::SetSimMode hooked (trampoline 0x%08X)", *pursuit::SetSimModeOriginal());
    if (carpool::PatchLimits() &&
        Detour(0x4FE9F0, reinterpret_cast<void*>(&carpool::AddTrafficSlotsHook), 6, carpool::AddTrafficSlotsOriginal()))
        Log("traffic slot setup hooked (police cars added after it)");
    if (carpool::PatchNisMemory())
        Log("NIS scene loader patched: scenes over 20,000 B get their own memory (MW's arrest scenes keep the world loaded)");
    if (g_cfg.carPool && Detour(0x4690E0, reinterpret_cast<void*>(&carpool::AudioAddCarHook), 5, carpool::AudioAddCarOriginal()))
        Log("car audio registration hooked (police cars kept out of the 16 traffic sounds)");
    if (g_cfg.carPool && Detour(0x475B30, reinterpret_cast<void*>(&carpool::TrafficHornHook), 6, carpool::TrafficHornOriginal()))
        Log("traffic horn test hooked: B63 cop cars don't honk");
    if (g_cfg.copPhysicsDriving && Detour(0x5A29A0, reinterpret_cast<void*>(&pursuit::NavBridge), 6, pursuit::NavBridgeOriginal()))
        Log("navigator -> physics copy hooked (pursuit units drive with MW's AI controls through U2's physics)");
    lightbar::Install(&Detour);
    if (g_cfg.carPool) copdamage::Install(&Detour);   // B28/NF1 MW visible cop damage
    copdamage::InstallLightMaterials(&Detour);          // B93 cop driver: MW's DRIVER light material
    if (Detour(0x5AA760, reinterpret_cast<void*>(&pursuit::EngineTickHook), 6, pursuit::EngineTickOriginal()) &&
        Detour(0x594300, reinterpret_cast<void*>(&pursuit::EngineTorqueHook), 6, pursuit::EngineTorqueOriginal()))
        Log("NF2: busted-player engine RPM and torque gates installed");
    copengine::Install(&Detour);
    mwmix::InstallPitch(&PatchCall);   // NF14: MW's Speedbreaker pitch on U2's sounds
    copengine::InstallRpmFollow(&Detour);    if (Detour(game::kPlaceOnRoad, reinterpret_cast<void*>(&pursuit::PlaceOnRoadHook), 6, pursuit::PlaceOnRoadOriginal()))
        Log("Car::PlaceOnRoad hooked (trampoline 0x%08X)", *pursuit::PlaceOnRoadOriginal());
    if (Detour(0x59E620, reinterpret_cast<void*>(&speedbreaker::AeroHook), 6, speedbreaker::AeroOriginal()))
        Log("aerodynamics hooked: NF14 Speedbreaker drag (trampoline 0x%08X)", *speedbreaker::AeroOriginal());
    DWORD crashGate2 = 0;
    if (PatchCall(0x604BA6, reinterpret_cast<void*>(&speedbreaker::CrashCamGate), reinterpret_cast<DWORD*>(speedbreaker::CrashCamOriginal())) &&
        PatchCall(0x5A00E2, reinterpret_cast<void*>(&speedbreaker::CrashCamGate), &crashGate2))   // same gate 0x5F1EE0
        Log("crash camera gates hooked: NF14 no traffic-crash camera during Speedbreaker");
    if (Detour(0x59FB70, reinterpret_cast<void*>(&pursuit::BodyContactHook), 6, pursuit::BodyContactOriginal()))
        Log("body contact event hooked: B60 MW reaction zone from the contact point and impulse");
    if (PatchCall(0x5B2784, reinterpret_cast<void*>(&speedbreaker::PairSolveHook), speedbreaker::PairSolveOriginal()))
        Log("body pair solver hooked: NF14 Speedbreaker collision mass");
    if (Detour(0x59DEF0, reinterpret_cast<void*>(&speedbreaker::PhysSteerHook), 6, speedbreaker::PhysSteerOriginal()) &&
        Detour(0x5ABDF0, reinterpret_cast<void*>(&speedbreaker::PhysWheelsHook), 6, speedbreaker::PhysWheelsOriginal()))
        Log("PhysMov steering and wheel pass hooked: NF14 Speedbreaker handling on the player's simulator");
    {   // NF14 steering drag: 0x59D884 fmul dword [0x7844F0] (0.15, MW's Tweak_SteerDragReduction) -> speedbreaker's factor
        BYTE* op = reinterpret_cast<BYTE*>(0x59D884);
        DWORD prot;
        if (op[0] == 0xD8 && op[1] == 0x0D && *reinterpret_cast<DWORD*>(op + 2) == 0x7844F0 &&
            VirtualProtect(op + 2, 4, PAGE_EXECUTE_READWRITE, &prot)) {
            *reinterpret_cast<DWORD*>(op + 2) = reinterpret_cast<DWORD>(speedbreaker::SteerDragAddr());
            VirtualProtect(op + 2, 4, prot, &prot);
            FlushInstructionCache(GetCurrentProcess(), op, 6);
            Log("wheel finish steering drag redirected: NF14 Speedbreaker steering drag 1.0");
        } else Log("NF14 steering drag: 0x59D884 not the expected fmul, left as is");
    }
    if (Detour(0x5AB990, reinterpret_cast<void*>(&pursuit::PhysMovControlsHook), 6, pursuit::PhysMovControlsOriginal()))
        Log("PhysMov controls hooked: the mod's drivers on mode 1 cars");
    if (Detour(0x5A38E0, reinterpret_cast<void*>(&pursuit::TyreForcesHook), 6, pursuit::TyreForcesOriginal()))
        Log("tyre force pass hooked: cop cars get MW's tires/cops YAW_SPEED (trampoline 0x%08X)", *pursuit::TyreForcesOriginal());
    if (*reinterpret_cast<const BYTE*>(0x6034AA) == 0xE8 &&
        PatchCall(0x6034AA, reinterpret_cast<void*>(&pursuit::ManualResetHook), pursuit::ManualResetOriginal()))
        Log("manual reset call hooked (original 0x%06X)", *pursuit::ManualResetOriginal());
    if (PatchCall(0x601369,reinterpret_cast<void*>(&pursuit::TrafficRecoverHook), pursuit::TrafficRecoverOriginal()) &&
        PatchCall(0x601383, reinterpret_cast<void*>(&pursuit::TrafficHideHook), pursuit::TrafficHideOriginal()))
        Log("traffic recovery calls hooked (originals 0x%06X, 0x%06X)", *pursuit::TrafficRecoverOriginal(), *pursuit::TrafficHideOriginal());
    if (*reinterpret_cast<const BYTE*>(0x5CBADC) == 0xE8 &&
        PatchCall(0x5CBADC, reinterpret_cast<void*>(&pursuit::HudPassHook), pursuit::HudPassOriginal()))
        Log("frame tail call hooked: NF11 breakers drawn before U2's HUD (original 0x%06X)", *pursuit::HudPassOriginal());
    // NF14: MW ApplyCameraShake (0x64C420) returns while the sim runs slowed; U2's 0x572A50 is called at 0x44BE7B / 0x453B55
    if (*reinterpret_cast<const BYTE*>(0x44BE7B) == 0xE8 && *reinterpret_cast<const BYTE*>(0x453B55) == 0xE8 &&
        PatchCall(0x44BE7B, reinterpret_cast<void*>(&visualtreatment::CameraShakeHook), visualtreatment::CameraShakeOriginal()) &&
        PatchCall(0x453B55, reinterpret_cast<void*>(&visualtreatment::CameraShakeHook), visualtreatment::CameraShakeOriginal()))
        Log("camera shake calls hooked: no shake while the Speedbreaker slows the sim (original 0x%06X)", *visualtreatment::CameraShakeOriginal());
    // NF22: AI-upscaled HUD / menu / map textures, swapped in after U2 creates each D3D texture (0x5CE170)
    if (g_cfg.upscaledUI && Matches(0x5CE170, "83EC24535556")) {
        uitextures::Init(g_dir);
        if (Detour(0x5CE170, reinterpret_cast<void*>(&uitextures::CreateHook), 6, uitextures::CreateOriginal()))
            Log("NF22 UI textures: texture creation hooked (0x5CE170)");
    }
    if (g_cfg.logModels && Detour(0x493600, reinterpret_cast<void*>(&models::InitHook), 5, models::InitOriginal()))
        Log("eModel::Init hooked: model names go to models.log every 20 s");
    // P7: last, so the stubs copy the code as the other hooks left it
    if (g_cfg.carPool) carpool::MoveWorldCars();
    if (*reinterpret_cast<const BYTE*>(0x75BE2B) != 0xE8 || !PatchCall(0x75BE2B, reinterpret_cast<void*>(&MainThunk), &g_origMain))
        Log("U2's main call not found: hooks on other mods' code wait for the first frame");
    Log(g_cfg.debugMenu ? "ready. F9 toggles the mod, F7 opens the debug menu, F8 starts a pursuit (in free roam)"
                        : "ready. F9 toggles the mod, F7 shows the debug overlay (F8 needs DebugMenu = 1 in the ini)");
}

}  // namespace

void LogFlushDue();

void Log(const char* fmt, ...) {
    SYSTEMTIME t;
    GetLocalTime(&t);
    char body[1536], line[1600];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf_s(body, _TRUNCATE, fmt, ap);
    va_end(ap);
    sprintf_s(line, "[%02d:%02d:%02d.%03d] %s", t.wHour, t.wMinute, t.wSecond, t.wMilliseconds, body);
    testsession::Record(line);
    if (!g_log || (!strstr(body, "exception") && ShortLogSkips(fmt))) return;
    fprintf(g_log, "%s\n", line);
    g_logDirty = true;
    if (strstr(body, "exception")) { fflush(g_log); g_logDirty = false; g_logFlushedAt = GetTickCount(); return; }
    LogFlushDue();
}

void LogFlushDue() {
    if (!g_log || !g_logDirty || GetTickCount() - g_logFlushedAt < 1000) return;
    fflush(g_log);
    g_logDirty = false;
    g_logFlushedAt = GetTickCount();
}

BOOL APIENTRY DllMain(HMODULE module, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(module);
        Init(module);
    } else if (reason == DLL_PROCESS_DETACH && g_log) {
        fflush(g_log);
    }
    return TRUE;
}
