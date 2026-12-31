// NF17 photo mode: U2's DebugWorldCameraMover on the player view while the world is held. See photomode.h.
#include "photomode.h"
#include "config.h"
#include "game.h"
#include "overlay.h"
#include "pursuitcam.h"
#include "pursuit.h"
#include "arrest.h"
#include "bgtest.h"
#include <windows.h>
#define DIRECTINPUT_VERSION 0x0800
#include <dinput.h>
#include <stdio.h>
#include <string.h>
#include <math.h>
#include <vector>

void Log(const char* fmt, ...);
extern Config g_cfg;
namespace photomode {
namespace {

using game::Read;
using game::Vec3;

// down transitions while the game has focus (as pursuit.cpp's hotkeys: a press made in another window never counts)
bool KeyPressed(int vk) {
    static bool wasDown[256] = {}, wasFocused[256] = {};
    if (vk <= 0 || vk >= 256) return false;
    const HWND hwnd = Read<HWND>(game::kGameHwnd);
    const bool focus = hwnd && GetForegroundWindow() == hwnd;
    const bool down = (GetAsyncKeyState(vk) & 0x8000) != 0;
    const bool pressed = focus && wasFocused[vk] && down && !wasDown[vk];
    wasDown[vk] = down;
    wasFocused[vk] = focus;
    return pressed;
}

constexpr DWORD kView1 = 0x832E50;            // the player view; +0x40 camera, +0x44 mover list
constexpr DWORD kDebugWorldVt = 0x787E88;     // DebugWorldCameraMover vtable (18 slots): [0] dtor 0x4512F0, [1] update
constexpr DWORD kDebugWorldCtor = 0x455B10;   // thiscall(view, eye*, look*, pad port); attaches as the view's head mover
constexpr DWORD kDebugWorldUpdate = 0x44D420;
constexpr DWORD kEye = 0x7EC4D0, kLook = 0x8286A0;   // the mover's eye and look-at point (U2 globals, look kept 20 m out)
// speed modifiers the mover reads (actions 0x60 / 0x61 / 0x62): x3.06 / x7.16 / x0.05 ([0x7EB5E8] / [0x7EB5EC] / [0x7EB5F0])
constexpr DWORD kFast = 0x828668, kFaster = 0x82866C, kSlow = 0x828670;
constexpr float kRange = 100.0f;              // the camera stays within 100 m of the car (the world streams round it)

BYTE* g_mover = nullptr;
void* g_vt[18];
bool g_froze = false;          // photo mode set U2's pause flag
bool g_help = true;
float g_fov = 55.0f;           // degrees, written to the camera (+0xC4, 65536ths of a turn) after U2's update
float g_yaw = 0.0f, g_pitch = 0.0f;   // radians, the camera's heading (from +x towards +y) and pitch
Vec3 g_anchor{};               // the player car when photo mode began
DWORD g_lastUpdate = 0, g_beganAt = 0, g_shotAt = 0, g_savedAt = 0;
char g_savedName[64] = "";
// U2's own whole-HUD hide: 0x600590 (each Player update, 0x6005F0) stores 0x600090's HUD element mask on the player
// (+0x258) and shows / hides the HUD by it (0x4CA090); 0 hides everything, as in U2's scenes. Photo mode returns 0 from
// that one call (0x600595). The real mask is kept: U2's pause menu / overlays drop it to 0 (photo mode then ends).
DWORD g_origMask = 0x600090;
bool g_maskHooked = false;
unsigned __int64 g_realMask = 1;
unsigned g_maskCalls = 0, g_maskCallsSeen = 0, g_maskForced = 0;
DWORD g_blockedAt = 0;
char g_blockedWhy[48] = "";
bool RealHudShown() { return g_maskHooked ? g_realMask != 0 : game::NativeHudShown(); }
// U2's game state machine [0x8900D8] (6 = its pause; 0x5CFBF0 then reads the keyboard through the menu map 1)
int U2State() { const BYTE* s = Read<const BYTE*>(0x8900D8); return s ? game::ReadAt<int>(s, 0) : -1; }

// -phototest (hidden runs only): scripted controls instead of the keyboard
struct Input { float fwd, side, up, yaw, pitch, zoom; bool fast, slow; };
bool g_scripted = false;
Input g_script{};

bool Held(int vk) {
    const HWND hwnd = Read<HWND>(game::kGameHwnd);
    return hwnd && GetForegroundWindow() == hwnd && (GetAsyncKeyState(vk) & 0x8000) != 0;
}

Input ReadInput() {
    if (g_scripted) return g_script;
    Input in{};
    in.fwd = float(Held('W')) - float(Held('S'));
    in.side = float(Held('A')) - float(Held('D'));        // + = left (U2: yaw + 0x4000)
    in.up = float(Held('E')) - float(Held('Q'));
    in.yaw = float(Held(VK_LEFT)) - float(Held(VK_RIGHT)); // + = turn left (actions 0x56 / 0x57)
    in.pitch = float(Held(VK_UP)) - float(Held(VK_DOWN));  // + = look up (actions 0x59 / 0x58)
    in.zoom = float(Held('Z')) - float(Held('X'));         // + = zoom in
    in.fast = Held(VK_SHIFT);
    in.slow = Held(VK_CONTROL);
    return in;
}

// U2 0x44D420 run as the view's mover update, with the control fields its pad handler 0x451310 would set:
// +0x2C vertical (actions 0x5A / 0x5B: 100 x -0.25 / +0.25 m/s), +0x34 forward and +0x38 left (analog actions 0x69 /
// 0x68: -0.2 x (stick - 128), so full stick = 25.4 m/s), +0x3C / +0x3E yaw / pitch (0x56-0x59: +-11000 per s).
void __fastcall Update(BYTE* self, void*) {
    if (self != g_mover) return;
    __try {
        const DWORD now = GetTickCount();
        float dt = g_lastUpdate ? (now - g_lastUpdate) * 0.001f : 0.0f;
        if (dt > 0.1f) dt = 0.1f;
        g_lastUpdate = now;
        const Input in = ReadInput();
        // Turning and vertical moves are done here (named fix of a U2 bug): U2's update reads its heading back each frame
        // from the look vector through 0x43C6F0, whose atan saturates at ~88.8 deg (only x < y / 16384 counts as 90), so
        // with ~0.3 deg steps per frame the camera could never turn past 90 / 270 deg (hidden -phototest: stuck at 88.8).
        // With +0x2C / +0x3C / +0x3E at 0 that block of U2's update doesn't run; the mod keeps heading and pitch (U2's
        // rate 11000 / 65536 of a turn per s, pitch clamp as 0x3FF6 / 0xC00A) and vertical speed (25 m/s, U2's x3.06 /
        // x0.05 modifiers) and sets U2's look point 20 m out. Forward / sideways stay U2's (+0x34 / +0x38).
        const float mult = (in.slow ? 0.05f : 1.0f) * (in.fast && !in.slow ? 3.06f : 1.0f);
        constexpr float kTurn = 11000.0f / 65536.0f * 6.2831853f;   // rad/s
        g_yaw += in.yaw * kTurn * dt;
        g_pitch += in.pitch * kTurn * dt;
        if (g_pitch > 1.5690f) g_pitch = 1.5690f;    // 0x3FF6 = 89.9 deg
        if (g_pitch < -1.5690f) g_pitch = -1.5690f;
        Vec3& eye = *reinterpret_cast<Vec3*>(kEye);
        Vec3& look = *reinterpret_cast<Vec3*>(kLook);
        eye.z += in.up * 25.0f * mult * dt;
        // range: pull the eye back onto the 100 m sphere round the car
        const Vec3 d = eye - g_anchor;
        const float len = sqrtf(d.x * d.x + d.y * d.y + d.z * d.z);
        if (len > kRange) eye = eye + d * (kRange / len - 1.0f);
        look = {eye.x + 20.0f * cosf(g_pitch) * cosf(g_yaw), eye.y + 20.0f * cosf(g_pitch) * sinf(g_yaw),
                eye.z + 20.0f * sinf(g_pitch)};
        *reinterpret_cast<float*>(self + 0x2C) = 0.0f;
        *reinterpret_cast<float*>(self + 0x30) = 0.0f;
        *reinterpret_cast<float*>(self + 0x34) = in.fwd * 25.4f;
        *reinterpret_cast<float*>(self + 0x38) = in.side * 25.4f;
        *reinterpret_cast<short*>(self + 0x3C) = 0;
        *reinterpret_cast<short*>(self + 0x3E) = 0;
        *reinterpret_cast<int*>(kFast) = in.fast && !in.slow;
        *reinterpret_cast<int*>(kFaster) = 0;
        *reinterpret_cast<int*>(kSlow) = in.slow;
        reinterpret_cast<void(__fastcall*)(BYTE*)>(kDebugWorldUpdate)(self);
        g_fov += in.zoom * -30.0f * dt * (in.slow ? 0.25f : 1.0f);
        if (g_fov < 10.0f) g_fov = 10.0f;
        if (g_fov > 100.0f) g_fov = 100.0f;
        if (BYTE* cam = *reinterpret_cast<BYTE**>(self + 0x1C))
            *reinterpret_cast<unsigned short*>(cam + 0xC4) = static_cast<unsigned short>(int(g_fov * 65536.0f / 360.0f));
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        Log("photo mode: exception in the camera update");
        g_mover = nullptr;   // never touched again; Tick leaves photo mode (pause and HUD released)
    }
}

bool InViewList(BYTE* mover) {
    const BYTE* head = reinterpret_cast<const BYTE*>(kView1 + 0x44);
    const BYTE* n = Read<const BYTE*>(kView1 + 0x44);
    for (int i = 0; n && n != head && i < 64; ++i, n = *reinterpret_cast<const BYTE* const*>(n))
        if (n == mover + 4) return true;
    return false;
}

// why photo mode can't start now (nullptr: it can)
const char* BlockReason() {
    if (Read<int>(game::kGameFlowManager) != 6 || !game::PlayerCar() || !Read<const BYTE*>(game::kView1Camera)) return "not driving";
    if (pursuitcam::Active()) return "pursuit camera";
    if (arrest::Active() || arrest::Preparing() || arrest::MomentActive()) return "scene playing";
    if (Read<int>(game::kGamePaused)) return "game paused";
    if (!game::NativeHudShown()) return "menu or scene up";
    return nullptr;
}
bool CanEnter() { return BlockReason() == nullptr; }

void Enter() {
    __try {
        const BYTE* cam = Read<const BYTE*>(game::kView1Camera);
        Vec3 eye = game::ReadAt<Vec3>(cam, 0x40), look = game::ReadAt<Vec3>(cam, 0x60);
        g_fov = *reinterpret_cast<const unsigned short*>(cam + 0xC4) * (360.0f / 65536.0f);
        if (g_fov < 10.0f || g_fov > 100.0f) g_fov = 55.0f;
        const Vec3 dir = look - eye;
        g_yaw = atan2f(dir.y, dir.x);
        g_pitch = atan2f(dir.z, sqrtf(dir.x * dir.x + dir.y * dir.y));
        BYTE* m = reinterpret_cast<BYTE*(__cdecl*)(size_t)>(0x575620)(0x48);   // U2 malloc (director case 2: 0x48)
        if (!m) return;
        memset(m, 0, 0x48);
        reinterpret_cast<void*(__thiscall*)(void*, int, Vec3*, Vec3*, int)>(kDebugWorldCtor)(m, 1, &eye, &look, 1);
        memcpy(g_vt, reinterpret_cast<const void*>(kDebugWorldVt), sizeof(g_vt));
        g_vt[1] = reinterpret_cast<void*>(&Update);
        *reinterpret_cast<void***>(m) = g_vt;
        g_mover = m;
        g_lastUpdate = 0;
        g_anchor = game::CarPos(game::PlayerCar());
        if (!Read<int>(game::kGamePaused)) { *reinterpret_cast<int*>(game::kGamePaused) = 1; g_froze = true; }
        // FEng visibility bits as well as U2's mask: the top-left D-pad / mode icon stays under mask 0 (live53 photos)
        pursuitcam::HoldHudHidden(true, pursuitcam::HUD_HOLD_PHOTO);
        g_maskCallsSeen = g_maskCalls;
        g_beganAt = GetTickCount();
        g_help = true;
        Log("photo mode: on, eye %.1f %.1f %.1f, look %.1f %.1f %.1f, fov %.1f, car %.1f %.1f %.1f, sim %d, U2 state %d, HUD by %s",
            eye.x, eye.y, eye.z, look.x, look.y, look.z, g_fov, g_anchor.x, g_anchor.y, g_anchor.z, Read<int>(game::kSimTicks),
            U2State(), g_maskHooked ? "U2's mask" : "FEng bits");
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        Log("photo mode: exception creating the camera");
        Cancel();
    }
}

void TakePhoto() {
    CreateDirectoryA("Photos", nullptr);   // in the game folder (the working directory)
    SYSTEMTIME t;
    GetLocalTime(&t);
    sprintf_s(g_savedName, "NFSU2_%04d-%02d-%02d_%02d-%02d-%02d.png", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute,
              t.wSecond);
    char path[MAX_PATH];
    sprintf_s(path, "Photos\\%s", g_savedName);
    overlay::RequestShot(path);   // saved at this frame's Present, after the overlay (the help line is hidden for it)
    g_shotAt = GetTickCount();
    g_savedAt = 0;
    Log("photo mode: photo %s", path);
}

// -phototest: hidden run, -nopursuit. 15 s into free roam photo mode turns on and drives the camera 1 s per control
// (forward, left, up, turn left, look up, zoom in), logging the camera after each; then a photo and the exit.
void PhotoTest() {
    static const bool on = bgtest::On() && strstr(GetCommandLineA(), "-phototest") != nullptr;
    if (!on) return;
    static DWORD inWorldAt = 0;
    static int step = -1;
    static DWORD stepAt = 0;
    static Vec3 carAt{};
    static int simAt = 0;
    const DWORD now = GetTickCount();
    if (step < 0) {
        if (Read<int>(game::kGameFlowManager) != 6 || !game::PlayerCar()) { inWorldAt = 0; return; }
        if (!inWorldAt) inWorldAt = now;
        static const DWORD delay = [] {   // -photodelay N: start N s into the world (e.g. after a -rbtest roadblock)
            const char* a = strstr(GetCommandLineA(), "-photodelay ");
            return a ? DWORD(atoi(a + 12)) * 1000u : 15000u;
        }();
        if (now - inWorldAt < delay || !CanEnter()) return;
        Enter();
        if (!g_mover) { Log("photo test: could not enter (FAIL)"); step = 99; return; }
        g_scripted = true;
        carAt = game::CarPos(game::PlayerCar());
        simAt = Read<int>(game::kSimTicks);
        step = 0;
        stepAt = now;
        overlay::RequestShot("scripts\\shot_photo_0.bmp");
        return;
    }
    if (step >= 99 || now - stepAt < 1000) return;
    const Vec3 eye = Read<Vec3>(kEye), look = Read<Vec3>(kLook);
    const Vec3 dl = look - eye;
    Log("photo test: step %d done, eye %.2f %.2f %.2f, look dir %.2f %.2f %.2f (%.1f m), heading %.1f deg, fov %.1f, "
        "HUD mask %d (real %d), mask calls %u (forced %u), pause %d", step, eye.x, eye.y, eye.z, dl.x, dl.y, dl.z,
        sqrtf(dl.x * dl.x + dl.y * dl.y + dl.z * dl.z), atan2f(dl.y, dl.x) * 57.29578f, g_fov, int(game::NativeHudShown()),
        int(g_realMask != 0), g_maskCalls, g_maskForced, Read<int>(game::kGamePaused));
    g_script = Input{};
    ++step;
    stepAt = now;
    switch (step) {
    case 1: g_script.fwd = 1; break;
    case 2: g_script.side = 1; break;
    case 3: g_script.up = 1; break;
    case 4: case 5: case 6: case 7: case 8: case 9: case 10: case 11: g_script.yaw = 1; break;   // 8 s: a full turn and more
    case 12: g_script.pitch = 1; break;
    case 13: g_script.zoom = 1; break;
    case 14: TakePhoto(); break;
    default: {
        const Vec3 car = game::CarPos(game::PlayerCar());
        Log("photo test: car moved %.3f m, sim advanced %d ticks while held (PASS if both 0)", game::Len(car - carAt),
            Read<int>(game::kSimTicks) - simAt);
        g_scripted = false;
        Cancel();
        step = 99;
        return;
    }
    }
    char path[64];
    sprintf_s(path, "scripts\\shot_photo_%d.bmp", step);
    if (step < 14 && (step < 4 || step > 11 || step == 8)) overlay::RequestShot(path);
}

char g_copShotDone[512] = ";";   // -copshot: the models photographed

// NF5 -copshot: hidden run. Each cop model within 30 m of the player (then one traffic car and the player's own car, for
// comparison) is held and photographed from 5 sides: scripts\\shot_cs_<MODEL>_<n>.bmp. Test tool, not a port.
void CopShotTest() {
    static const bool on = bgtest::On() && strstr(GetCommandLineA(), "-copshot") != nullptr;
    if (!on) return;
    static char done[512] = ";";
    static char model[24];
    static Vec3 at{}, fwd{};
    static int view = -1;
    static bool shot = false;
    static DWORD stepAt = 0, inWorldAt = 0;
    static int taken = 0;
    const DWORD now = GetTickCount();
    if (Read<int>(game::kGameFlowManager) != 6 || !game::PlayerCar()) { inWorldAt = 0; return; }
    if (!inWorldAt) inWorldAt = now;
    if (view < 0) {
        if (now - inWorldAt < 15000 || now - stepAt < 1500 || !CanEnter()) return;
        void* car = nullptr;
        // (-breakerkill: a wreck rolls on for up to 35 m)
        bool got = pursuit::TestNearestCar(0, strstr(GetCommandLineA(), "-breakerkill") ? 80.0f : 30.0f, done, &car, &at.x, &fwd.x, model);
        if (!got && strstr(GetCommandLineA(), "-dbmodeltest all")) return;   // the cop models only
        if (!got && taken >= 1 && !strstr(done, ";traffic;") && pursuit::TestNearestCar(1, 30.0f, done, &car, &at.x, &fwd.x, model)) {
            strcat_s(done, "traffic;");
            got = true;
        }
        if (!got && taken >= 1 && !strstr(done, ";player;")) {
            car = game::PlayerCar();
            at = game::CarPos(car);
            const BYTE* cam = Read<const BYTE*>(game::kView1Camera);
            fwd = at - game::ReadAt<Vec3>(cam, 0x40);
            const float l = sqrtf(fwd.x * fwd.x + fwd.y * fwd.y);
            fwd = {fwd.x / l, fwd.y / l, 0};
            strcpy_s(model, "player");
            got = true;
        }
        if (!got) return;
        strcat_s(done, model);
        strcat_s(done, ";");
        Enter();
        if (!g_mover) { Log("copshot: could not enter"); stepAt = now; return; }
        g_scripted = true;
        g_script = Input{};
        view = 0;
        shot = false;
        stepAt = now;
        Log("copshot: %s at %.1f %.1f %.1f", model, at.x, at.y, at.z);
    }
    // yaw off the nose (deg), distance, eye height over the car's centre, field of view
    static const float kViews[5][4] = {{35, 5.8f, 1.3f, 50}, {90, 6.0f, 0.9f, 50}, {145, 5.8f, 1.5f, 50}, {20, 9.0f, 4.5f, 40}, {-60, 5.0f, 0.3f, 50}};
    const float* v = kViews[view];
    const float a = atan2f(fwd.y, fwd.x) + v[0] / 57.29578f;
    const Vec3 eye{at.x + cosf(a) * v[1], at.y + sinf(a) * v[1], at.z + v[2]};
    const Vec3 d = at - eye;
    *reinterpret_cast<Vec3*>(kEye) = eye;
    g_yaw = atan2f(d.y, d.x);
    g_pitch = atan2f(d.z, sqrtf(d.x * d.x + d.y * d.y));
    g_fov = v[3];
    if (!shot && now - stepAt > 500) {   // the environment map and the car's detail level settle on the new camera
        char path[80];
        sprintf_s(path, "scripts\\shot_cs_%s_%d.bmp", model, view);
        overlay::RequestShot(path);
        shot = true;
        stepAt = now;
    } else if (shot && now - stepAt > 250) {
        shot = false;
        stepAt = now;
        if (++view == 5) {
            view = -1;
            ++taken;
            g_scripted = false;
            Cancel();
            strcat_s(g_copShotDone, model);
            strcat_s(g_copShotDone, ";");
            Log("copshot: %s done (%d cars)", model, taken);
        }
    }
}

}  // namespace

bool Active() { return g_mover != nullptr; }

bool TestCopShotDone(const char* model) {
    char key[32];
    sprintf_s(key, ";%s;", model);
    _strupr_s(key);
    return strstr(g_copShotDone, key) != nullptr;
}

// ---- key filter: U2 binds the photo-mode key (P by default) to its own pause, so the press that opens photo mode also
// opened U2's pause menu (user, live42). In gameplay the photo-mode key is taken out of U2's DirectInput keyboard reads
// (immediate state and buffered events; the device vtable is shared, wrapped once, chained with bgtest's wrapper) before
// any of U2's pause paths see it; U2's pause stays on Esc.
// U2 reads the keyboard through DirectInput action mapping (TECHNICAL 7.25): its input-mode switch 0x5CFBF0 (each frame)
// picks one of four action formats (0x86F348 + map x 0x148; map 1 = 0x86F490 = menus / pause screen, the others driving)
// and sets it with SetActionMap (0x5CF320, device vtable +0x78). An event then carries the action's offset in that
// format (4 x action index) and its uAppData, not the DIK (live45: P = offset 92 / app data 12 driving, 52 / 46 in
// map 1), so the key is found through the format: the action BuildActionMap bound to this keyboard's button with the
// key's DIK as instance. Live44/45's 0x606730 hook (swallowing U2's pause action 7) is gone: U2 had already started its
// pause by then, so the world stayed held with no pause screen to release it (live45: sim clock stuck at 33221 after
// the first exit, keys in map 1).
namespace {
using GetStateFn = HRESULT(WINAPI*)(IDirectInputDevice8A*, DWORD, LPVOID);
using GetDataFn = HRESULT(WINAPI*)(IDirectInputDevice8A*, DWORD, LPDIDEVICEOBJECTDATA, LPDWORD, DWORD);
using SetFormatFn = HRESULT(WINAPI*)(IDirectInputDevice8A*, LPCDIDATAFORMAT);
using SetMapFn = HRESULT(WINAPI*)(IDirectInputDevice8A*, LPDIACTIONFORMATA, LPCSTR, DWORD);
GetStateFn g_prevState = nullptr;
GetDataFn g_prevData = nullptr;
SetFormatFn g_prevFormat = nullptr;
SetMapFn g_prevSetMap = nullptr;
constexpr DWORD kU2Maps = 0x86F348, kU2MapSize = 0x148, kU2MenuMap = 0x86F490;
struct Kbd { IDirectInputDevice8A* dev; GUID guid; const DIACTIONFORMATA* map; };   // map: nullptr = DIK data format
Kbd g_kbd[4] = {};
IDirectInputDevice8A* g_notKbd[8] = {};
Kbd* FindKbd(IDirectInputDevice8A* d) {
    for (auto& k : g_kbd) if (k.dev == d) return &k;
    for (auto* n : g_notKbd) if (n == d) return nullptr;
    DIDEVICEINSTANCEA info{}; info.dwSize = sizeof(info);
    if (SUCCEEDED(d->GetDeviceInfo(&info)) && GET_DIDEVICE_TYPE(info.dwDevType) == DI8DEVTYPE_KEYBOARD) {
        for (auto& k : g_kbd) if (!k.dev) { k.dev = d; k.guid = info.guidInstance; k.map = nullptr; return &k; }
        return nullptr;
    }
    for (auto*& n : g_notKbd) if (!n) { n = d; break; }
    return nullptr;
}
int U2MapIndex(const void* f) {
    const DWORD a = DWORD(reinterpret_cast<uintptr_t>(f));
    return a >= kU2Maps && a < kU2Maps + 4 * kU2MapSize && (a - kU2Maps) % kU2MapSize == 0 ? int((a - kU2Maps) / kU2MapSize) : -1;
}
int PhotoDik() {
    if (!g_cfg.keyPhotoMode) return -1;
    const UINT sc = MapVirtualKeyA(UINT(g_cfg.keyPhotoMode), MAPVK_VK_TO_VSC);   // DIK codes are the scan codes
    return sc > 0 && sc < 256 ? int(sc) : -1;
}
// the key's DIK while it is hidden: in game flow 6 while U2 drives (not its menu map 1) or photo mode is on
int HiddenDik(const Kbd& k) {
    if (Read<int>(game::kGameFlowManager) != 6) return -1;
    if (k.map && DWORD(reinterpret_cast<uintptr_t>(k.map)) == kU2MenuMap && !g_mover) return -1;
    return PhotoDik();
}
// action a is bound by BuildActionMap to the key with this DIK on keyboard k
bool ActionIsKey(const Kbd& k, const DIACTIONA& a, int dik) {
    return a.dwHow != DIAH_UNMAPPED && !(a.dwHow & DIAH_ERROR) && IsEqualGUID(a.guidInstance, k.guid) &&
           (a.dwObjID & DIDFT_BUTTON) && int(DIDFT_GETINSTANCE(a.dwObjID)) == dik;
}
bool IsKeyEvent(const Kbd& k, const DIDEVICEOBJECTDATA* e, DWORD cbObj, int dik) {
    if (!k.map) return e->dwOfs == DWORD(dik);   // c_dfDIKeyboard: offset = DIK
    __try {
        const DIACTIONFORMATA* f = k.map;
        const DWORD i = e->dwOfs / 4;
        if (e->dwOfs % 4 || i >= f->dwNumActions || !f->rgoAction) return false;
        const DIACTIONA& a = f->rgoAction[i];
        if (cbObj >= sizeof(DIDEVICEOBJECTDATA) && a.uAppData != e->uAppData) {
            static bool logged = false;   // the offset = 4 x index reading doesn't hold: say so once
            if (!logged) {
                logged = true;
                Log("photo mode: key filter: event offset %u, app data %u, but action %u has app data %u (format %p)",
                    e->dwOfs, unsigned(e->uAppData), i, unsigned(a.uAppData), f);
            }
            return false;
        }
        return ActionIsKey(k, a, dik);
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
void LogMap(const Kbd& k) {
    static const void* logged[8] = {};
    for (auto* l : logged) if (l == k.map) return;
    for (auto*& l : logged) if (!l) { l = k.map; break; }
    const int dik = PhotoDik();
    char found[160] = "";
    __try {
        for (DWORD i = 0; i < k.map->dwNumActions && strlen(found) < 120; ++i)
            if (ActionIsKey(k, k.map->rgoAction[i], dik))
                sprintf_s(found + strlen(found), sizeof(found) - strlen(found), " action %u (offset %u, app data %u)", i, i * 4,
                          unsigned(k.map->rgoAction[i].uAppData));
        Log("photo mode: key filter: keyboard %p action map %p (U2 map %d, %u actions): photo key DIK 0x%02X =%s", k.dev, k.map,
            U2MapIndex(k.map), unsigned(k.map->dwNumActions), dik, found[0] ? found : " not bound");
    } __except (EXCEPTION_EXECUTE_HANDLER) { Log("photo mode: key filter: action map %p unreadable", k.map); }
}
HRESULT WINAPI FilterSetMap(IDirectInputDevice8A* d, LPDIACTIONFORMATA f, LPCSTR user, DWORD flags) {
    const HRESULT hr = g_prevSetMap(d, f, user, flags);
    if (SUCCEEDED(hr) && f)
        if (Kbd* k = FindKbd(d)) { k->map = f; LogMap(*k); }
    return hr;
}
HRESULT WINAPI FilterFormat(IDirectInputDevice8A* d, LPCDIDATAFORMAT f) {
    const HRESULT hr = g_prevFormat(d, f);
    if (SUCCEEDED(hr))
        if (Kbd* k = FindKbd(d)) k->map = nullptr;   // a plain data format replaces the action map
    return hr;
}
HRESULT WINAPI FilterState(IDirectInputDevice8A* d, DWORD cb, LPVOID data) {
    const HRESULT hr = g_prevState(d, cb, data);
    if (FAILED(hr) || !data) return hr;
    Kbd* k = FindKbd(d);
    const int dik = k ? HiddenDik(*k) : -1;
    if (dik < 0) return hr;
    BYTE* b = static_cast<BYTE*>(data);
    if (!k->map) { if (DWORD(dik) < cb) b[dik] = 0; return hr; }
    __try {   // action-mapped state: one DWORD per action
        for (DWORD i = 0; i < k->map->dwNumActions && (i + 1) * 4 <= cb; ++i)
            if (ActionIsKey(*k, k->map->rgoAction[i], dik) && reinterpret_cast<DWORD*>(b)[i]) {
                static bool logged = false;
                if (!logged) { logged = true; Log("photo mode: key filter hid the key from a state read (%u bytes, action %u)", cb, i); }
                reinterpret_cast<DWORD*>(b)[i] = 0;
            }
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
    return hr;
}
HRESULT WINAPI FilterData(IDirectInputDevice8A* d, DWORD cbObj, LPDIDEVICEOBJECTDATA rg, LPDWORD inOut, DWORD flags) {
    const HRESULT hr = g_prevData(d, cbObj, rg, inOut, flags);
    // DirectInput 8 also takes the DX3 record (16 bytes, no uAppData), dwOfs first in both; peeked copies are filtered
    // too (the events stay in DirectInput's buffer either way, and a peek must not show what the read then hides)
    if (FAILED(hr) || !rg || !inOut || !*inOut || cbObj < 16) return hr;
    Kbd* k = FindKbd(d);
    const int dik = k ? HiddenDik(*k) : -1;
    if (dik < 0) return hr;
    BYTE* base = reinterpret_cast<BYTE*>(rg);
    DWORD kept = 0;
    for (DWORD i = 0; i < *inOut; ++i) {
        auto* e = reinterpret_cast<DIDEVICEOBJECTDATA*>(base + cbObj * i);
        if (IsKeyEvent(*k, e, cbObj, dik)) {
            static int logged = 0;
            if (logged < 6) {
                ++logged;
                Log("photo mode: key filter hid the key (%s, offset %u, app data %u, U2 map %d, flags %u)",
                    (e->dwData & 0x80) ? "down" : "up", e->dwOfs,
                    cbObj >= sizeof(DIDEVICEOBJECTDATA) ? unsigned(e->uAppData) : 0u, U2MapIndex(k->map), flags);
            }
            continue;
        }
        if (kept != i) memmove(base + cbObj * kept, e, cbObj);
        ++kept;
    }
    *inOut = kept;
    return hr;
}
}  // namespace

void InstallKeyFilter() {
    IDirectInput8A* di = nullptr;
    IDirectInputDevice8A* dev = nullptr;
    if (FAILED(DirectInput8Create(GetModuleHandleA(nullptr), DIRECTINPUT_VERSION, IID_IDirectInput8A, reinterpret_cast<void**>(&di), nullptr)) ||
        FAILED(di->CreateDevice(GUID_SysKeyboard, &dev, nullptr))) {
        Log("photo mode: no DirectInput keyboard; U2 also sees the photo-mode key");
        if (di) di->Release();
        return;
    }
    void** vt = *reinterpret_cast<void***>(dev);
    DWORD prot;
    if (VirtualProtect(vt, 31 * sizeof(void*), PAGE_EXECUTE_READWRITE, &prot)) {
        g_prevState = reinterpret_cast<GetStateFn>(vt[9]); vt[9] = reinterpret_cast<void*>(&FilterState);
        g_prevData = reinterpret_cast<GetDataFn>(vt[10]); vt[10] = reinterpret_cast<void*>(&FilterData);
        g_prevFormat = reinterpret_cast<SetFormatFn>(vt[11]); vt[11] = reinterpret_cast<void*>(&FilterFormat);
        g_prevSetMap = reinterpret_cast<SetMapFn>(vt[30]); vt[30] = reinterpret_cast<void*>(&FilterSetMap);
        VirtualProtect(vt, 31 * sizeof(void*), prot, &prot);
        Log("photo mode: key filter on (the photo-mode key is hidden from U2 in gameplay, through U2's action maps)");
    }
    dev->Release();
    di->Release();
}

void HideEngageWidget(bool hide);   // NF12, below
unsigned __int64 __fastcall HudMaskHook(void* player) {
    unsigned __int64 m = reinterpret_cast<unsigned __int64(__fastcall*)(void*)>(g_origMask)(player);
    g_realMask = m;
    ++g_maskCalls;
    // NF15: also 0 under MW's post-pursuit screens. The mod's results pause stops physics only: the player update
    // (0x6005F0 -> 0x600590 -> HUD update 0x4EC5A0) keeps running, and U2's cash widget (HUD +0x80, update 0x4A9EF0,
    // mask high bit 0x80000 in career free roam) shows Cash_Bank / Cash_data / Cash_header with 0x50CA50 every frame,
    // over the FEng-bit hide (live49: "escaped: still shows Bank"). With mask 0 U2 hides it itself (0x50CA00).
    static bool resultsHeld = false;
    const bool held = pursuitcam::HudHeldBy(pursuitcam::HUD_HOLD_RESULTS);
    if (held != resultsHeld) {
        resultsHeld = held;
        Log("NF15: U2 HUD mask %s under MW's post-pursuit screens (U2's mask %08X%08X, cash widget bit %d)", held ? "0" : "back",
            unsigned(m >> 32), unsigned(m), int((m >> 32) & 0x80000 ? 1 : 0));
    }
    if (held) return 0;
    // NF12 (user: hide the "Enter Store/Garage?" prompt and the top-left icon during a chase): U2's engage widget
    // (ctor 0x4F83D0, built at 0x4F9005: Engage_Backing / DPAD backing and highlight / Mode_Icon, the event or shop
    // prompt at the top left) shows while the mask's high dword has its bit 0x2 (widget +0x14 = 2; the widget test
    // is mask & bits, as the cash widget 0x4A9EF0). Cleared while entry is blocked (active chase, not cooldown, where
    // entering a shop stays the escape); U2 shows it again by the real mask after.
    static bool engageHidden = false;
    const bool hideEngage = pursuit::EngageBlocked();
    if (hideEngage != engageHidden) {
        engageHidden = hideEngage;
        Log("NF12: U2 engage prompt %s (mask high bit 0x2 was %d)", hideEngage ? "hidden for the chase" : "back", int((m >> 32) & 2 ? 1 : 0));
    }
    if (hideEngage) m &= ~(static_cast<unsigned __int64>(2) << 32);
    HideEngageWidget(hideEngage);
    return g_mover ? 0 : m;
}
// NF12 (live63, user: the top-left engage icon still showed in a chase): clearing the mask bit alone left the widget's
// objects visible. U2's engage widget (HUD = Player +0x9A4, widget = HUD +0x58, ctor 0x4F83D0) lists every FEng object it
// found (0x537A60) in its own ring list (head = the widget, node +0 next, +8 object); while entry is blocked they get the
// FEng hidden bit (object +0x1C bit 0, dirty 0x400000, as U2's 0x50CA00 and NF3's HUD hide), prior bits restored after.
namespace {
struct SavedVis { BYTE* obj; DWORD visible; };
std::vector<SavedVis> g_engageSaved;
BYTE* g_engageWidget = nullptr;
}
void HideEngageWidget(bool hide) {
    __try {
        BYTE* player = Read<BYTE*>(game::kPlayersByNumber);
        BYTE* hud = player ? *reinterpret_cast<BYTE**>(player + 0x9A4) : nullptr;
        BYTE* w = hud ? *reinterpret_cast<BYTE**>(hud + 0x58) : nullptr;
        if (w != g_engageWidget) { g_engageSaved.clear(); g_engageWidget = w; }   // a new world: old objects are gone
        if (!w) return;
        if (hide) {
            if (g_engageSaved.empty()) {
                int n = 0;
                for (BYTE* node = *reinterpret_cast<BYTE**>(w); node && node != w && n < 64; node = *reinterpret_cast<BYTE**>(node), ++n)
                    if (BYTE* o = *reinterpret_cast<BYTE**>(node + 8))
                        g_engageSaved.push_back({o, *reinterpret_cast<DWORD*>(o + 0x1C) & 1});
                Log("NF12: engage widget %p: %u FEng objects hidden for the chase", w, unsigned(g_engageSaved.size()));
            }
            for (const SavedVis& v : g_engageSaved) *reinterpret_cast<DWORD*>(v.obj + 0x1C) |= 0x400001;
        } else if (!g_engageSaved.empty()) {
            for (const SavedVis& v : g_engageSaved) {
                DWORD& f = *reinterpret_cast<DWORD*>(v.obj + 0x1C);
                f = (f & ~1u) | v.visible | 0x400000;
            }
            Log("NF12: engage widget objects restored (%u)", unsigned(g_engageSaved.size()));
            g_engageSaved.clear();
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) { g_engageSaved.clear(); }
}

DWORD* HudMaskOriginal() { return &g_origMask; }
void HudMaskHooked() { g_maskHooked = true; }

void Cancel() {
    BYTE* m = g_mover;
    g_mover = nullptr;
    if (m) {
        __try {
            if (InViewList(m)) reinterpret_cast<void(__thiscall*)(void*, int)>(g_vt[0])(m, 1);
        } __except (EXCEPTION_EXECUTE_HANDLER) { Log("photo mode: exception removing the camera"); }
    }
    *reinterpret_cast<int*>(kFast) = 0;
    *reinterpret_cast<int*>(kFaster) = 0;
    *reinterpret_cast<int*>(kSlow) = 0;
    if (g_froze) { *reinterpret_cast<int*>(game::kGamePaused) = 0; g_froze = false; }
    if (g_beganAt) {
        pursuitcam::HoldHudHidden(false, pursuitcam::HUD_HOLD_PHOTO);
        Log("photo mode: off after %.1f s, sim %d, U2 state %d, pause %d", (GetTickCount() - g_beganAt) * 0.001f,
            Read<int>(game::kSimTicks), U2State(), Read<int>(game::kGamePaused));
        g_beganAt = 0;
    }
}

void Tick() {
    __try {
        PhotoTest();
        CopShotTest();
        if (g_beganAt && !g_mover) { Cancel(); return; }   // the camera faulted
        if (g_mover) {
            // world exit, a scene, or U2's own pause menu / overlays (its HUD mask drops to 0) end photo mode
            // U2's Player update (0x6005F0 -> 0x600590) may not run while the world is held: then U2's HUD apply is
            // run here once a frame, so its mask (0 from the hook) takes effect and its real value stays current
            if (g_maskHooked && g_maskCalls == g_maskCallsSeen) {
                if (const BYTE* pl = Read<const BYTE*>(game::kPlayersByNumber)) {
                    reinterpret_cast<void(__fastcall*)(const BYTE*)>(0x600590)(pl);
                    ++g_maskForced;
                }
            }
            g_maskCallsSeen = g_maskCalls;
            if (!g_scripted && Read<int>(game::kGameFlowManager) == 6 && !RealHudShown()) {
                // U2's pause menu (or another FE overlay) came up: it holds the world with the same flag, so the flag
                // is left to it (cleared when the menu closes) instead of starting the world under the menu
                g_froze = false;
                Log("photo mode: U2 overlay up (HUD mask 0), pause flag left to it");
                Cancel();
                return;
            }
            if (Read<int>(game::kGameFlowManager) != 6 || !game::PlayerCar() || arrest::Active() || !InViewList(g_mover)) {
                Cancel();
                return;
            }
            pursuitcam::HoldHudHidden(true, pursuitcam::HUD_HOLD_PHOTO);
            if (g_savedName[0] && g_shotAt && !g_savedAt && GetTickCount() - g_shotAt > 400) g_savedAt = GetTickCount();
            if (g_scripted) return;
            if (g_cfg.keyPhotoMode && KeyPressed(g_cfg.keyPhotoMode)) { Cancel(); return; }
            if (g_cfg.keyPhotoShot && KeyPressed(g_cfg.keyPhotoShot)) TakePhoto();
            if (KeyPressed('H')) g_help = !g_help;
            return;
        }
        if (g_cfg.keyPhotoMode && KeyPressed(g_cfg.keyPhotoMode)) {
            if (const char* why = BlockReason()) {   // said on screen, so a refused press isn't mistaken for photo mode
                g_blockedAt = GetTickCount();
                strcpy_s(g_blockedWhy, why);
                Log("photo mode: not available (%s)", why);
            } else {
                Enter();
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        Log("photo mode: exception in the tick");
    }
}

void Draw() {
    const DWORD now = GetTickCount();
    if (!g_mover) {
        if (g_blockedAt && now - g_blockedAt < 2000)
            overlay::Textf(overlay::Width() * 0.5f, overlay::Height() * 0.08f, 2.0f * overlay::UiScale(),
                           overlay::RGBA(255, 220, 120), overlay::CENTER, "PHOTO MODE NOT AVAILABLE NOW (%s)", g_blockedWhy);
        return;
    }
    if (g_shotAt && now - g_shotAt < 400) return;   // nothing over the photo
    const float s = overlay::UiScale();
    using overlay::RGBA;
    if (g_savedAt && now - g_savedAt < 2000)
        overlay::Textf(overlay::Width() * 0.5f, overlay::Height() * 0.08f, 2.0f * s, RGBA(255, 255, 255), overlay::CENTER,
                       "SAVED PHOTOS\\%s", g_savedName);
    if (!g_help) return;
    const float y = overlay::Height() - 28.0f * s;
    overlay::Rect(0, y - 8.0f * s, overlay::Width(), 30.0f * s, RGBA(0, 0, 0, 140));
    overlay::Text(overlay::Width() * 0.5f, y, 1.6f * s, RGBA(255, 255, 255), overlay::CENTER,
                  "PHOTO MODE   WASD MOVE   Q/E DOWN/UP   ARROWS LOOK   Z/X ZOOM   SHIFT FAST   CTRL SLOW   "
                  "SPACE PHOTO   H HIDE HELP   P EXIT");
}

}  // namespace photomode
