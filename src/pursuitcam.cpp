// NF3: Most Wanted's pursuit-start camera, ported from speed.exe:
//  * 0x471BF0 -> 0x469EC0: when the player becomes a pursuit's target (AIPursuit 0x423DF0) the camera director's timer
//    +0x2B4 is set to 2.5 s (and MW's "MomentStrm" stinger plays).
//  * 0x479DE0 / 0x479900: the timer runs down while the game isn't paused; between 2.0 s and 0 the director shows
//    CDActionTrackCop (0x485D40 -> 0x485210: MW's TrackCar camera mover 0x47AB00, type 7, aimed at a unit); below 0
//    it goes back to CDActionDrive.
// B44 U2 gameplay adaptation: omit MW's unmatched 0.5 s CDActionDrive lead-in and
// start the paused 2 s TrackCop shot and authentic MomentStrm cue in the pursuit-start call. The caller supplies the cop
// before recruitment, and defers chase UI/audio/recruitment until this mover has ended.
//  * The mover: setup 0x475350 (unit pick 0x475170), update 0x47E190. Three cubic Bezier curves (MW 0x46B6B0) run
//    from the current camera to the end shot: the eye swings to 5 m beyond the car on the far side from the unit, the
//    look-at point moves onto the unit and the field of view narrows to 2 atan(3 m / distance).
// U2 side: the mover is a U2 camera mover (base 0x44AB90, type 7 as MW's) whose update slot (vt[1], called for the
// first mover of each view by 0x44EFE0) runs the port; U2's look-at matrix 0x5BA9A0 and SetCameraMatrix 0x447280 stand
// in for MW's 0x6CF0A0 / 0x4700D0 (U2's own TrackCar mover 0x44C350 uses the same pair). U2's drive mover stays below
// it in the view's list and takes over again afterwards (MW builds a new one for CDActionDrive).
#include "mwmix.h"
#include "pursuitcam.h"
#include "introaudio.h"
#include <string>
#include <vector>
#include "worldray.h"
#include "overlay.h"
#include "testsession.h"
#include "carpool.h"
#include "copdamage.h"
#include <stdio.h>
#include <windows.h>
#include <math.h>
#include <string.h>

void Log(const char* fmt, ...);
namespace arrest { bool Active(); bool MomentActive(); }

namespace pursuitcam {
namespace {

using game::Read;

constexpr DWORD kView1 = 0x832E50;          // the player view (0x48B1E0(1)); +0x40 camera, +0x44 mover list
constexpr DWORD kMoverBaseVt = 0x787CF0;    // U2 CameraMover vtable (18 slots)
constexpr DWORD kDirector1 = 0x8900B4;      // the player view's camera director
constexpr DWORD kGamePaused = 0x890084;     // U2's pause flag: the world stops, drawing goes on
constexpr DWORD kDt = 0x865154, kDtMatrix = 0x865198, kCamFrozen = 0x828640;   // U2 TrackCar 0x44C350 reads these

float g_timer = 0;          // MW camera director +0x2B4
BYTE* g_mover = nullptr;
void* g_vt[18];
std::vector<Vec3> g_units;
Vec3 g_player{};

// mover state (MW TrackCar mover): Bezier control points and parameters
Vec3 g_eye[4], g_look[4];   // +0x170.. (t +0x1B0) / +0x210.. (t +0x250)
float g_fov[4];             // +0xD0.. (t +0x110), degrees
float g_tEye, g_tLook, g_tFov;
DWORD g_endShotAt = 0;
bool g_froze = false;       // the camera set U2's pause flag (MW [0x911092])
DWORD g_lastUpdate = 0;     // real time of the last mover update      // test: a frame 1 s after the camera handed back
DWORD g_beginReal = 0;
int g_beginSim = 0;
bool g_wheelInspection = false;
Vec3 g_wheelEyes[4], g_wheelTargets[4];
char g_wheelModel[16] = "";

// MW TrackCop0x475350 suspends gameplay through911092; the standalone U2 mover
// does not enter MW's HUD state. U2 adaptation: hide native HUD package objects,
// using FEng's visibility bit (0x50CA00/0x50CA50), preserving each object's prior bit.
// Snapshot descendants too: native FEng hide0x50CA00 visits group+64 recursively.
// No package unload, recursive reveal, or gameplay/menu state change.
struct HudRoot { BYTE* object; DWORD visible; };
std::vector<HudRoot> g_hudRoots;
BYTE* g_hudPackage = nullptr;
constexpr const char* kHudPackage = "HUD_SingleRace.fng";
BYTE* NativeHud() { return reinterpret_cast<BYTE*(__cdecl*)(const char*)>(0x52CEF0)(kHudPackage); }
void RetainHudObjects(BYTE* object, int depth = 0) {
    if (depth > 32) return;
    for (int i = 0; object && i < 1024 && g_hudRoots.size() < 4096; ++i, object = *reinterpret_cast<BYTE**>(object + 4)) {
        for (const auto& saved : g_hudRoots) if (saved.object == object) return;
        g_hudRoots.push_back({object, *reinterpret_cast<DWORD*>(object + 0x1C) & 1});
        if (*reinterpret_cast<int*>(object + 0x18) == 5)
            RetainHudObjects(*reinterpret_cast<BYTE**>(object + 0x64), depth + 1);
    }
}
void HideNativeHud() {
    BYTE* package = NativeHud();
    if (!package) return;
    if (package != g_hudPackage) {
        g_hudRoots.clear(); g_hudPackage = package;
        // U2 FEng0x504880 roots package+4C;0x504830 groups+64, next+4.
        RetainHudObjects(*reinterpret_cast<BYTE**>(package + 0x4C));
        Log("NF3 HUD: retained %u native object visibility bits", unsigned(g_hudRoots.size()));
    }
    for (const auto& root : g_hudRoots)
        *reinterpret_cast<DWORD*>(root.object + 0x1C) |= 0x400001; // hidden + dirty, U2 0x50CA00
}
void RestoreNativeHud() {
    // World/menu teardown may already have freed the old package; resolve it afresh.
    if (g_hudPackage && game::Read<int>(game::kGameFlowManager) == 6 && NativeHud() == g_hudPackage) {
        for (const auto& root : g_hudRoots) {
            DWORD& flags = *reinterpret_cast<DWORD*>(root.object + 0x1C);
            flags = (flags & ~1u) | root.visible | 0x400000;
        }
        unsigned mismatches = 0;
        for (const auto& root : g_hudRoots) mismatches += ((*reinterpret_cast<DWORD*>(root.object + 0x1C) & 1) != root.visible);
        Log("NF3 HUD: restored %u native objects visibility-mismatches=%u", unsigned(g_hudRoots.size()), mismatches);
    } else if (g_hudPackage) Log("NF3 HUD: old package discarded after world/package change; no stale writes");
    g_hudRoots.clear(); g_hudPackage = nullptr;
}

Vec3 Bez(const Vec3 p[4], float t) {   // MW 0x46B6B0: (s^3, s^2, s, 1) x Bezier basis x points, s = 1 - t
    const float s = 1.0f - t, a = s * s * s, b = 3 * s * s * t, c = 3 * s * t * t, d = t * t * t;
    return {a * p[0].x + b * p[1].x + c * p[2].x + d * p[3].x, a * p[0].y + b * p[1].y + c * p[2].y + d * p[3].y,
            a * p[0].z + b * p[1].z + c * p[2].z + d * p[3].z};
}
float Bez(const float p[4], float t) {
    const float s = 1.0f - t;
    return s * s * s * p[0] + 3 * s * s * t * p[1] + 3 * s * t * t * p[2] + t * t * t * p[3];
}

// MW 0x468A90 -> 0x4689E0: both points raised 0.5 m, world ray 0x7854B0 with flags 3. U2 adaptation: worldray on U2's
// flag-2 polygons (walls / barriers, as the mod's other MW ray ports); MW's flag 1 has no mapped U2 counterpart.
bool Blocked(Vec3 a, Vec3 b) {
    a.z += 0.5f;
    b.z += 0.5f;
    return worldray::Hit(a, b, worldray::CAT_F2);
}

BYTE* Camera() { return g_mover ? *reinterpret_cast<BYTE**>(g_mover + 0x1C) : nullptr; }

// MW 0x475170: the nearest unit (to the anchor = the player car) chasing the player that the camera can see, within
// 300 m (0x894AE4).
bool PickUnit(const Vec3& eye, Vec3* out) {
    float best = 300.0f;
    for (const Vec3& c : g_units) {
        if (Blocked(eye, c)) continue;
        const float d = Len(c - g_player);
        if (d < best) { best = d; *out = c; }
    }
    return best < 300.0f;
}

// MW 0x475350
void Setup() {
    BYTE* cam = Camera();
    if (!cam) { g_timer = -1.0f; return; }
    const Vec3 E = *reinterpret_cast<const Vec3*>(cam + 0x40), T = *reinterpret_cast<const Vec3*>(cam + 0x60);
    for (int i = 0; i < 4; ++i) { g_eye[i] = E; g_look[i] = T; }
    g_tEye = g_tLook = g_tFov = 0;
    Vec3 C{};
    const bool found = PickUnit(E, &C);
    if (found) {
        const Vec3 d = E - T, g = T - C;
        float l = sqrtf(g.x * g.x + g.y * g.y);
        if (l < 0.1f) l = 0.1f;                                // 0x890CD4
        const float nx = g.x * (1.0f / l) * 5.0f, ny = g.y * (1.0f / l) * 5.0f;   // 0x894820
        float h = d.z < g.z ? g.z : d.z;
        if (h > 2.25f) h = 2.25f;                              // 0x8947B0
        h += 0.25f;                                            // 0x8910F0
        const float endY = ny + T.y, endZ = h + T.z;
        float k = (d.x * nx + d.z * h + d.y * ny) / (sqrtf(h * h + nx * nx + ny * ny) * Len(d));
        if (k < 0.0f) {
            k = (1.0f - k) * 0.5f;                             // 0x894594
            if (d.x * ny - d.y * nx < 0.0f) k = -k;
            const Vec3 e1 = {-(d.y * k) + E.x, d.x * k + E.y, E.z};
            const Vec3 l1 = {ny * k + nx + T.x, -(nx * k) + endY, endZ};
            if (!Blocked(e1, T) && !Blocked(l1, T)) {
                g_eye[1] = e1;
                g_eye[2] = l1;
                g_eye[3] = {nx + T.x, endY, endZ};
            }
        }
        g_look[3] = C;
    }
    // field of view: 2 atan(3 m / distance) of the end shot (0x45DED0(dist, 3.0) in 65536ths of a turn), 1000..0x332C
    float dist = Len(g_eye[3] - g_look[3]);
    if (dist < 1.0f) dist = 1.0f;
    const unsigned short ang = static_cast<unsigned short>(2 * int(atan2f(3.0f, dist) * (65536.0f / 6.28318531f)));
    const float cur = *reinterpret_cast<const unsigned short*>(cam + 0xC4) * 0.0054931640625f;   // 0x894958
    for (float& f : g_fov) f = cur;
    if (ang) g_fov[3] = (ang < 1001 ? 1000 : ang > 0x332C ? 0x332C : ang) * 0.0054931640625f;
    if (!Read<int>(kCamFrozen)) {   // no depth of field for this mover (+0x284 = 0, as 0x485210 builds it)
        *reinterpret_cast<float*>(cam + 0xB4) = 0.0f;
        *reinterpret_cast<float*>(cam + 0xB8) = 0.0f;
    }
    Log("pursuit cam: start, unit %s, eye %.1f %.1f %.1f -> %.1f %.1f %.1f, look -> %.1f %.1f %.1f, fov %.1f -> %.1f deg",
        found ? "found" : "none", E.x, E.y, E.z, g_eye[3].x, g_eye[3].y, g_eye[3].z, g_look[3].x, g_look[3].y, g_look[3].z,
        cur, g_fov[3]);
    if (!found) g_timer = -1.0f;   // no visible unit: immediate hand-back, no frozen empty shot
}

// -shots: frames 0.2 / 1.0 / 1.8 s into the camera (scripts\shot_cam_NN.bmp, 9 per game)
void TestShot(BYTE* self, const Vec3& eye, const Vec3& look, float fov) {
    static const bool wantShots = strstr(GetCommandLineA(), "-shots") != nullptr;
    static int shots = 0, taken = 0;
    static BYTE* lastMover = nullptr;
    if (lastMover != self) { lastMover = self; taken = 0; }
    if (!wantShots || shots >= 9 || taken >= 3 || g_tLook < (taken == 0 ? 0.15f : taken == 1 ? 0.765f : 1.0f)) return;
    char path[64];
    wsprintfA(path, "scripts\\shot_cam_%02d.bmp", shots++);
    overlay::RequestShot(path);
    Log("pursuit cam: shot %s, t %.2f, eye %.1f %.1f %.1f, look %.1f %.1f %.1f, fov %.1f", path, g_tLook, eye.x, eye.y, eye.z,
        look.x, look.y, look.z, fov);
    ++taken;
}

// MW 0x47E190, called by U2 as the view's mover update (thiscall, no arguments; dt from U2's frame time).
void __fastcall Update(BYTE* self, void*) {
    if (self != g_mover) return;
    __try {
        HideNativeHud();
        BYTE* cam = Camera();
        // real time: the world is held while the shot runs, so U2's frame time [0x865154] may stand still
        const DWORD now = GetTickCount();
        float dt = g_lastUpdate ? (now - g_lastUpdate) * 0.001f : Read<float>(kDt);
        if (dt > 0.1f) dt = 0.1f;
        g_lastUpdate = now;
        if (g_wheelInspection) {
            const int view = int((now - g_beginReal) / 1500);
            if (view >= 4) { g_timer = -1; return; }
            for (int i = 0; i < 4; ++i) {
                g_eye[i] = g_wheelEyes[view]; g_look[i] = g_wheelTargets[view]; g_fov[i] = 48.0f;
            }
            static int captured = -1;
            if (view != captured && (now - g_beginReal) % 1500 > 500) {
                char path[96];
                sprintf_s(path, strstr(GetCommandLineA(), "-modelinspect ") ? "scripts\\shot_model_%s_%d.bmp" : "scripts\\shot_wheel_%s_%d.bmp",
                          g_wheelModel, view);
                overlay::RequestShot(path); captured = view;
                Log("B43 wheel camera: %s view %d (normal render, MW tread/sidewall RUBBER 78743CA1)", g_wheelModel, view);
            }
        }
        g_tEye += dt * 1.275f;                      // 0x8947C0
        if (g_tEye > 1.0f) g_tEye = 1.0f;
        const Vec3 eye = Bez(g_eye, g_tEye);
        const float f = dt * 0.765f;                // 0x8947C4
        g_tLook += f;
        if (g_tLook > 1.0f) g_tLook = 1.0f;
        const Vec3 look = Bez(g_look, g_tLook);
        g_tFov += f;
        if (g_tFov > 1.0f) g_tFov = 1.0f;
        const float fov = Bez(g_fov, g_tFov);
        if (!Read<int>(kCamFrozen)) *reinterpret_cast<unsigned short*>(cam + 0xC4) = static_cast<unsigned short>(int(fov * 65536.0f) / 360);
        // MW adds a side offset scaled by 0 and the anchor's rotated zero vector to the look-at point: no change
        float m[16], e[4] = {eye.x, eye.y, eye.z, 1}, t[4] = {look.x, look.y, look.z, 1}, up[4] = {0, 0, 1, 0};
        reinterpret_cast<void(__cdecl*)(float*, float*, float*, float*)>(0x5BA9A0)(m, e, t, up);
        if (!Read<int>(kCamFrozen)) *reinterpret_cast<float*>(cam + 0xB0) = Len(g_player - eye);   // focus on the anchor
        reinterpret_cast<void(__thiscall*)(void*, float*, DWORD)>(0x447280)(cam, m, Read<DWORD>(kDtMatrix));
        TestShot(self, eye, look, fov);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        Log("pursuit cam: exception in the update");
        g_timer = -1.0f;
    }
}

bool InViewList(BYTE* mover) {
    const BYTE* head = reinterpret_cast<const BYTE*>(kView1 + 0x44);
    const BYTE* n = Read<const BYTE*>(kView1 + 0x44);
    for (int i = 0; n && n != head && i < 64; ++i, n = *reinterpret_cast<const BYTE* const*>(n))
        if (n == mover + 4) return true;
    return false;
}

void Begin() {
    __try {
        BYTE* m = reinterpret_cast<BYTE*(__cdecl*)(size_t)>(0x575620)(0x40);   // U2 malloc, freed by the base dtor
        if (!m) return;
        memset(m, 0, 0x40);
        reinterpret_cast<void*(__thiscall*)(void*, int, int)>(0x44AB90)(m, 1, 7);   // attaches to view 1 as its head
        memcpy(g_vt, reinterpret_cast<const void*>(kMoverBaseVt), sizeof(g_vt));
        g_vt[1] = reinterpret_cast<void*>(&Update);
        *reinterpret_cast<void***>(m) = g_vt;
        g_mover = m;
        g_lastUpdate = 0;
        // MW 0x475350 sets [0x911092]: 0x6EF150 (also false in the pause menu and in NIS scenes) then reports gameplay
        // suspended, so the world holds still for the shot. U2 stand-in: its pause flag, as the results page uses it.
        if (!Read<int>(kGamePaused)) { *reinterpret_cast<int*>(kGamePaused) = 1; g_froze = true; }
        g_beginReal = GetTickCount();
        g_beginSim = Read<int>(game::kSimTicks);
        Setup();
        if (g_timer > 0.0f) HideNativeHud();
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        Log("pursuit cam: exception creating the camera");
        g_timer = -1.0f;   // caller runs End(), including releasing an acquired pause and any attached mover
    }
}

void End() {
    g_wheelInspection = false;
    __try { RestoreNativeHud(); } __except (EXCEPTION_EXECUTE_HANDLER) {
        g_hudRoots.clear(); g_hudPackage = nullptr; Log("NF3 HUD: restore fault; ownership discarded");
    }
    if (g_mover) {
        __try {
            Log("B44: camera release after %u ms, sim advanced %.4f s, player moved %.3f m, pause flag %d",
                GetTickCount() - g_beginReal, (Read<int>(game::kSimTicks) - g_beginSim) / 4000.0f,
                game::PlayerCar() ? Len(game::CarPos(game::PlayerCar()) - g_player) : -1.0f, Read<int>(kGamePaused));
        } __except (EXCEPTION_EXECUTE_HANDLER) {}
    }
    if (g_froze) { *reinterpret_cast<int*>(kGamePaused) = 0; g_froze = false; }   // MW 0x4750F0 clears [0x911092]
    mwmix::SetShot(false, 0.0f);   // Car Pos off; MW's Uves envelope runs on (mwmix::Update)
    if (!g_mover) return;
    BYTE* m = g_mover;
    g_mover = nullptr;
    __try {
        if (InViewList(m)) reinterpret_cast<void(__thiscall*)(void*, int)>(reinterpret_cast<void**>(g_vt)[0])(m, 1);
        Log("pursuit cam: end");
        g_endShotAt = GetTickCount() + 1000;
    } __except (EXCEPTION_EXECUTE_HANDLER) { Log("pursuit cam: exception ending the camera"); }
}

}  // namespace

// DB20 diagnostic subset, explicitly a U2 test adaptation. Reuse the existing
// native mover/pause ownership, not an alternate wheel renderer. Four close
// oblique views of the selected model while the simulation is held still.
// No ordinary launch can activate this camera; full DB20 UI/wireframe remains open.
void WheelInspectionTest() {
    static bool done = false;
    // B50: -modelinspect MODEL takes the same held camera round the whole body (front-left, rear-right, left side, top-front)
    const char* bodyArg = strstr(GetCommandLineA(), "-modelinspect ");
    const char* arg = bodyArg ? bodyArg : strstr(GetCommandLineA(), "-wheelinspect ");
    if (done || !arg || !strstr(GetCommandLineA(), "-bgtest") ||
        !strstr(GetCommandLineA(), "-shots") || !testsession::Ready() ||
        g_mover || Read<int>(kGamePaused)) return;
    // B81 test: -modelinspect takes a comma-separated list (A,B,C); each model is inspected once, in the order met
    char list[160] = "";
    if (sscanf_s(arg + 14, "%159s", list, unsigned(sizeof(list))) != 1) return;
    static std::vector<std::string> inspected;
    for (int i = 0; i < game::kMaxCars; ++i) {
        void* car = game::CarAt(i);
        if (!car || !game::CarInWorld(car)) continue;
        const BYTE* slot = game::ReadAt<const BYTE*>(car, 0x14);
        const int type = slot ? *reinterpret_cast<const int*>(slot + 0x10) : -1;
        if (!carpool::IsCopType(type)) continue;
        char model[16] = "";
        strcpy_s(model, carpool::CopTypeName(type));
        bool listed = false, seen = false;
        for (const char* t = list; *t;) {
            const char* e = strchr(t, ',');
            const size_t n = e ? size_t(e - t) : strlen(t);
            listed |= n == strlen(model) && !_strnicmp(t, model, n);
            if (!e) break;
            t = e + 1;
        }
        for (const auto& s : inspected) seen |= !_stricmp(s.c_str(), model);
        if (!listed || seen) continue;
        if (game::Len(game::CarPos(car) - game::CarPos(game::PlayerCar())) > 30.0f) continue;
        // B28/NF1 test adaptation: -glassinspect waits for a unit MW's damage has reached (-dmgzonetest) and looks at its glass
        const bool glass = bodyArg && strstr(GetCommandLineA(), "-glassinspect");
        if (glass && !copdamage::Zones(car)) continue;
        const BYTE* body = game::ReadAt<const BYTE*>(car, game::kCarBody);
        if (!body) continue;
        const Vec3 forward = game::ReadAt<Vec3>(body, 0x70), side = game::ReadAt<Vec3>(body, 0x80);
        const Vec3 up = game::ReadAt<Vec3>(body, 0x90), pos = game::CarPos(car);
        const BYTE* types = Read<const BYTE*>(game::kCarTypeTable);
        for (int w = 0; w < 4; ++w) {
            const float* wheel = reinterpret_cast<const float*>(types + type * game::kCarTypeStride + 0x120 + w * 0x30);
            const float sign = wheel[7] < 0.0f ? -1.0f : 1.0f;
            g_wheelTargets[w] = pos + forward * wheel[0] + side * wheel[7] + up * wheel[2];
            g_wheelEyes[w] = g_wheelTargets[w] + side * (sign * 1.1f) + forward * 0.8f + up * 0.25f;
        }
        if (bodyArg) {
            static const float kEye[4][3] = {{5.5f, -3.5f, 1.6f}, {-5.5f, 3.5f, 1.6f}, {0.0f, -6.5f, 1.2f}, {4.5f, 0.0f, 4.5f}};
            for (int w = 0; w < 4; ++w) {
                g_wheelTargets[w] = pos + up * 0.6f;
                g_wheelEyes[w] = pos + forward * kEye[w][0] + side * kEye[w][1] + up * kEye[w][2];
            }
        }
        if (glass) {   // windshield from the front-left, rear window from the rear-right, left side glass, windshield from above
            static const float kEye[4][3] = {{3.4f, -1.3f, 1.5f}, {-3.6f, 1.3f, 1.5f}, {0.2f, -3.0f, 1.3f}, {2.6f, 0.0f, 2.6f}};
            static const float kLook[4][2] = {{0.7f, 1.0f}, {-1.0f, 1.0f}, {0.0f, 1.0f}, {0.7f, 1.0f}};
            for (int w = 0; w < 4; ++w) {
                g_wheelTargets[w] = pos + forward * kLook[w][0] + up * kLook[w][1];
                g_wheelEyes[w] = pos + forward * kEye[w][0] + side * kEye[w][1] + up * kEye[w][2];
            }
        }
        g_player = game::CarPos(game::PlayerCar()); g_units = {pos}; g_timer = 8.0f;
        Begin();
        if (!g_mover) { End(); return; }
        g_timer = 8.0f; g_wheelInspection = true; strcpy_s(g_wheelModel, model);
        inspected.push_back(model);
        int count = 1;
        for (const char* c = list; *c; ++c) count += *c == ',';
        done = int(inspected.size()) >= count;
        Log("B43 wheel camera: selected %s car %p, simulation held", model, car);
        return;
    }
}

bool OnPursuitStart(const Vec3& player, const std::vector<Vec3>& units, bool sound) {
    // 0x471BF0: no scene camera (0x9885C8), a camera director for the player; 0x469EC0 only when the timer is out
    if (arrest::Active() || arrest::MomentActive() || !Read<void*>(kDirector1) || !game::PlayerCar() || Read<int>(kGamePaused) ||
        g_mover || units.empty()) return false;
    g_units = units;
    g_player = player;
    g_timer = 2.0f;   // B44: omit unmatched MW 0.5 s lead-in; retain its 2 s TrackCop duration
    Begin();
    if (!g_mover || g_timer <= 0.0f) { g_timer = 0; End(); return false; }
    if (sound) introaudio::Play();
    Log("B44: camera started immediately with %u supplied unit(s), pause flag %d", unsigned(units.size()), Read<int>(kGamePaused));
    return true;
}

// 2-D distance from view 1's camera (+0x40 position) to the player car (MW SFXCTL_3DObjPos: object -> camera)
float CameraToCar() {
    __try {
        const BYTE* cam = Read<const BYTE*>(game::kView1Camera);
        if (!cam || !game::PlayerCar()) return 0.0f;
        const Vec3 c = game::ReadAt<Vec3>(cam, 0x40), p = game::CarPos(game::PlayerCar());
        return sqrtf((c.x - p.x) * (c.x - p.x) + (c.y - p.y) * (c.y - p.y));
    } __except (EXCEPTION_EXECUTE_HANDLER) { return 0.0f; }
}

void Tick(float dt, bool paused) {
    const HWND hwnd = Read<HWND>(game::kGameHwnd);
    introaudio::Tick((paused && !g_froze) || (hwnd && GetForegroundWindow() != hwnd && !strstr(GetCommandLineA(), "-bgtest")));
    static const bool wantShots = strstr(GetCommandLineA(), "-shots") != nullptr;
    static int endShots = 0;
    if (g_endShotAt && GetTickCount() >= g_endShotAt) {   // -shots: the view 1 s after the hand-back (3 per game)
        g_endShotAt = 0;
        if (wantShots && endShots < 3) {
            char path[64];
            wsprintfA(path, "scripts\\shot_camend_%02d.bmp", endShots++);
            overlay::RequestShot(path);
            const BYTE* cam = Read<const BYTE*>(kView1 + 0x40);
            Log("pursuit cam: shot %s after the camera, fov %.1f deg", path,
                cam ? *reinterpret_cast<const unsigned short*>(cam + 0xC4) * 0.0054931640625f : 0.0f);
        }
    }
    if (arrest::Active() || Read<int>(game::kGameFlowManager) != 6 || !game::PlayerCar()) {
        Cancel();
        return;
    }
    WheelInspectionTest();
    // NF3: MW's listener is the camera; while the shot is away from the car, MW's "Car Pos" roll-off (mwmix.cpp)
    const float camToCar = g_mover && !g_wheelInspection ? CameraToCar() : 0.0f;
    mwmix::SetShot(g_mover != nullptr && !g_wheelInspection, camToCar);   // (mwmix::Update runs from dllmain)
    if (g_froze) paused = false;                     // our own hold isn't a pause (MW's FE-pause test 0x525B20)
    if (!paused && g_timer > 0.0f) g_timer -= dt;   // 0x479DE0
    if (g_timer <= 0.0f && g_mover) {                // 0x479900: back to CDActionDrive (including exact zero)
        g_timer = 0;
        End();
        return;
    }
}

void Cancel() { introaudio::Stop(); g_timer = 0; End(); g_units.clear(); }

bool Active() { return g_mover != nullptr; }

// MW draws no HUD under its post-pursuit screens (FE screens over the paused game). U2 adaptation: the same native HUD
// hide as the pursuit-start shot (U2 FEng visibility bit, prior bits restored), held while those screens are up.
// NF14 (U2 adaptation): MW's FADE_OUT fades its gauge groups; U2's gauges have no such scripts, so the same hide.
static int g_holders = 0;
void HoldHudHidden(bool on, int holder) {
    __try {
        if (on) { HideNativeHud(); g_holders |= holder; }
        else if (g_holders & holder) { g_holders &= ~holder; if (!g_holders && !g_mover) RestoreNativeHud(); }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        g_hudRoots.clear(); g_hudPackage = nullptr; g_holders = 0; Log("NF3 HUD: hold fault; ownership discarded");
    }
}
bool HudHeld() { return g_holders != 0; }
void ReapplyHudHidden() {
    if (!g_holders) return;
    __try { HideNativeHud(); } __except (EXCEPTION_EXECUTE_HANDLER) {}
}
bool HudHeldBy(int holder) { return (g_holders & holder) != 0; }

}  // namespace pursuitcam
