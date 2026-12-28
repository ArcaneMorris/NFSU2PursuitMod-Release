// NF2 part 2: MW's arrest cinematic after a bust (see arrest.h). U2 scene player facts: HANDOVER 7.12.
#include <windows.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <algorithm>
#include <string>
#include <vector>
#include "arrest.h"
#include "arrestaudio.h"
#include "game.h"
#include "wroad.h"
#include "worldray.h"
#include "overlay.h"
#include "carpool.h"
#include "copdamage.h"
#include "mw_arrestdoors.h"

void Log(const char* fmt, ...);
// MW EBecomeAICar / EBecomePlayerCar on the player's car (pursuit.cpp)
namespace pursuit { bool MomentAiBegin(); void MomentAiEnd(const char* why); }

namespace arrest {
namespace {

constexpr DWORD kScenePlayer = 0x827B88;   // U2's scene player (this of 0x43B240 / 0x43AA40 / 0x432490 / 0x43B1F0)
constexpr DWORD kSceneTable = 0x827AD8;    // -> +0 count, (name hash, file ranges) pairs from +4, 0x40 B file records from +0x808
constexpr DWORD kSceneLoading = 0x827B00;  // byte: a scene load is being serviced (0x432400 per frame)
void* Player() { return reinterpret_cast<void*>(kScenePlayer); }

// MW 0x44D770: (int) heat (perp vt+4) picks the table, (int)(bRandom(0.99) * 8.0) the scene. Heat 2 and 3 have tables
// of their own (M04 / F23 and M07 / M14 / F14), but those cases fall through into the next (no break): every heat of
// 2 and up ends on the last table. Ported as MW plays it.
const char* const kHeat01[8] = {"ArrestM01", "ArrestM16", "ArrestF02", "ArrestF18",
                                "ArrestM01b", "ArrestM16b", "ArrestF02b", "ArrestF18b"};
const char* const kHeat2Up[8] = {"ArrestM06", "ArrestM19", "ArrestF06", "ArrestF07",
                                 "ArrestM06b", "ArrestM19b", "ArrestF06b", "ArrestF07b"};

// NF11: MW's breaker moment scenes (EPlayRaceNIS "Moment", NIS\Scene_WM*_BundleB.bun) for the breakers with a ported
// model (gazebo_seq has none).
const char* const kMoments[] = {"WMWaterTower", "WMConsScaffold", "WMPorch", "WMAmphitheatre", "WMPoliceGround",
                                "WMRadioTower", "WMStripMall", "WMGate", "WMTrailerPark", "WMBoat", "WMTorusRoofShop"};
constexpr int kMomentCount = int(sizeof(kMoments) / sizeof(kMoments[0]));

enum class State { Idle, Loading, FadingOut, Priming, FadingIn, Playing };
State g_state = State::Idle;
const char* g_name = "NONE", *g_reason = "NO SCENE REQUESTED";
int g_heat = 0;
bool g_loadAccepted = false, g_playbackStarted = false;
int g_hash = 0, g_inst = 0;
DWORD g_since = 0;
constexpr DWORD kFadeMs = 200, kPrimeMs = 200, kTransitionLimitMs = 10000;
DWORD g_phaseAt = 0, g_holdAt = 0;
bool g_ownsPause = false, g_primeReady = false;
int g_blackFrames = 0, g_readyFrames = 0, g_holdSim = 0;
game::Vec3 g_holdPos{};
float g_root[3][16];
void* g_cop = nullptr;
int g_copIndex = -1, g_copDriver = 0, g_copMode = 0, g_copGoal = game::GOAL_AMBIENT_TRAFFIC;
alignas(16) BYTE g_copAnim[0x80]{};
bool g_copAnimReady = false;
float g_copTime = 0;
int g_copFrames = 0;
// B100: MW's NISActivity::PrepareVehicles makes the scene's cop1 a new vehicle copmidsize_nis (MODEL COPMIDSIZEINT, the
// interior cop car with door markers). U2 adaptation (as B40 binds a real unit): the unit takes that model for the scene
// (carpool::ReRide, as the mod gives units their models) and its own back afterwards.
int g_copOrigType = -1;
bool g_nisRide = false;
float g_doorTime = -1.0f;   // scene time of the last door event pass

int CarType(void* car) {
    const BYTE* slot = car ? game::ReadAt<const BYTE*>(car, 0x14) : nullptr;
    return slot ? *reinterpret_cast<const int*>(slot + 0x10) : -1;
}
std::vector<BYTE> g_table;

// The player view's (0x48B1E0(1) = 0x832E50) first camera mover (+0x44 list) and its mode (+8; 0x12 = scene camera), as
// U2 0x450790 checks it; -1 without one.
int CameraMode() {
    const BYTE* n = game::Read<const BYTE*>(0x832E94);
    return (n && n != reinterpret_cast<const BYTE*>(0x832E94) && n != reinterpret_cast<const BYTE*>(4)) ? *reinterpret_cast<const int*>(n + 8) : -1;
}

int Hash(const char* s) { return reinterpret_cast<int(__cdecl*)(const char*)>(0x43DB50)(s); }

int NativeInstances(const char* phase) {
    int count = 0;
    __try {
        const DWORD sentinel = kScenePlayer + 4;
        for (DWORD node = game::Read<DWORD>(sentinel); node && node != sentinel && count < 16; node = game::Read<DWORD>(node)) {
            const BYTE* sc = reinterpret_cast<const BYTE*>(node - 0x10);
            if (phase) Log("arrest native instance (%s): ptr=%p id=%d state=%d descriptor=%p", phase, sc,
                game::ReadAt<int>(sc, 0x18), game::ReadAt<int>(sc, 0x28), game::ReadAt<void*>(sc, 0x1C));
            ++count;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) { return 16; }
    return count;
}

void ReleaseHold() {
    if (!g_ownsPause) return;
    // Do not undo a native menu pause opened while we owned the world hold.
    const BYTE* flow = game::Read<const BYTE*>(0x8900D8);
    if (!flow || game::ReadAt<int>(flow, 0) != 6) *reinterpret_cast<int*>(game::kGamePaused) = 0;
    g_ownsPause = false;
    Log("arrest transition: hold released after %u ms, sim ticks %d, player moved %.3f m, pause %d",
        GetTickCount() - g_holdAt, game::Read<int>(game::kSimTicks) - g_holdSim,
        game::Read<int>(game::kGameFlowManager) == 6 && game::PlayerCar() ? game::Len(game::CarPos(game::PlayerCar()) - g_holdPos) : -1.0f,
        game::Read<int>(game::kGamePaused));
}

bool StreamReady() {
    // Nonblocking form of U2 streamer0x5E79D0 /0x5E7A40's completion predicate.
    // The main loop still services0x88EB00 via0x5E79A0 while the world is paused.
    const BYTE* stream = reinterpret_cast<const BYTE*>(0x88EB00);
    return game::ReadAt<int>(stream, 0x168) == 0 &&
        game::ReadAt<int>(stream, 0x24) + game::ReadAt<int>(stream, 0x28) == game::ReadAt<int>(stream, 0x298);
}

void TransitionShot(const char* phase) {
    if (!strstr(GetCommandLineA(), "-bgtest") || !strstr(GetCommandLineA(), "-shots")) return;
    char path[96];
    sprintf_s(path, "scripts\\shot_arrest_transition_%s.bmp", phase);
    overlay::RequestShot(path);
}

bool CopValid() {
    return game::Read<int>(game::kGameFlowManager) == 6 && g_cop && g_copIndex >= 0 && g_copIndex < 32 &&
        game::CarAt(g_copIndex) == g_cop;
}

void ReleaseCop() {
    // U2 animation destructor 0x4383A0 releases channels/skeleton buffers before the NIS bank unloads.
    if (g_copAnimReady) reinterpret_cast<void(__thiscall*)(void*)>(0x4383A0)(g_copAnim);
    g_copAnimReady = false;
    if (CopValid() && g_nisRide) {   // B100: the unit's own model back (MW deletes its NIS car)
        const bool back = g_copOrigType >= 0 && carpool::ReRide(g_cop, g_copOrigType);
        if (back) {   // ReRide leaves sim mode 0 and a new body: put the car where it stands (0x5FBD60), as DriveSceneCop
            const game::Vec3 p = game::CarPos(g_cop);
            const BYTE* body = game::ReadAt<const BYTE*>(g_cop, game::kCarBody);
            const game::Vec3 f = body ? game::ReadAt<game::Vec3>(body, 0x70) : game::Vec3{1, 0, 0};
            const int angle = reinterpret_cast<int(__cdecl*)(float, float)>(game::kHeadingAngle)(f.x, f.y);
            reinterpret_cast<void(__thiscall*)(void*, const game::Vec3*, int, int, int)>(0x5FBD60)(g_cop, &p, 0, angle, 0);
        }
        Log("B100: cop %p back to car type %d (%s)", g_cop, g_copOrigType, back ? "re-ridden" : "re-ride failed, keeps the NIS model");
    }
    g_nisRide = false;
    if (CopValid()) {
        reinterpret_cast<void(__thiscall*)(void*, int)>(game::kSetSimMode)(g_cop, g_copMode);
        reinterpret_cast<void(__thiscall*)(void*, int)>(game::kSetDriverType)(g_cop, g_copDriver);
        // SetDriverType recreates the AI with no goal. U2 0x41E796 dereferences that goal
        // in the next traffic tick: restore it as pursuit::Release does, before returning the car.
        if (g_copDriver >= 2 && g_copDriver <= 4)
            if (void* ai = game::CarAI(g_cop)) game::SetGoalType(ai, g_copGoal);
        Log("B40: released cop %p after %d animated frames, driver %d/%d mode %d/%d", g_cop, g_copFrames,
            game::CarDriverType(g_cop), g_copDriver, game::ReadAt<int>(g_cop, game::kCarSimMode), g_copMode);
    }
    g_cop = nullptr; g_copIndex = -1;
}

bool BindCop() {
    if (!CopValid()) return false;
    {   // B100: the scene's cop car is MW's NIS car (copmidsize_nis, COPMIDSIZEINT)
        const int nis = carpool::CopTypeByName(copdamage::kNisCopCar);
        g_nisRide = false;
        if (nis < 0) Log("B100: %s not installed: the scene uses the unit's own car", copdamage::kNisCopCar);
        else if (CarType(g_cop) == nis) g_nisRide = true;
        else if (!carpool::ModelReady(nis)) { carpool::RequestModel(nis); Log("B100: %s not loaded yet: the scene uses the unit's own car", copdamage::kNisCopCar); }
        else g_nisRide = carpool::ReRide(g_cop, nis);
        copdamage::NisDoorsReset();
        g_doorTime = -1.0f;
        if (g_nisRide) Log("B100: cop %p takes the NIS car %s for the scene (own type %d)", g_cop, copdamage::kNisCopCar, g_copOrigType);
    }
    // MW 0x44E750 binds <scene>ZPM_Cop1_t/q directly to a vehicle. U2 adaptation:
    // use its 0x43ACF0 animation setup outside the race-slot table (the actor is a traffic car).
    // convert_nis.py already removes the scene prefix from all ZPM_* channel names.
    void* skeleton = reinterpret_cast<void*(__cdecl*)(int)>(0x434DC0)(game::Read<int>(0x827F60));
    if (!skeleton) return false;
    reinterpret_cast<void(__thiscall*)(void*)>(0x4364E0)(g_copAnim);
    g_copAnimReady = true;
    *reinterpret_cast<int*>(g_copAnim + 0x1C) = Hash("ZPM_Cop1");
    *reinterpret_cast<float*>(g_copAnim + 0x60) = 0.5f;
    *reinterpret_cast<DWORD*>(g_copAnim + 0x34) |= 8;
    if (!reinterpret_cast<int(__thiscall*)(void*, void*)>(0x434F20)(g_copAnim + 0x20, skeleton)) return false;
    const bool t = reinterpret_cast<int(__thiscall*)(void*, int, int)>(0x434A80)(g_copAnim, Hash("ZPM_Cop1_t"), 0) != 0;
    const bool q = reinterpret_cast<int(__thiscall*)(void*, int, int)>(0x434A80)(g_copAnim, Hash("ZPM_Cop1_q"), 1) != 0;
    Log("B40: cop %p ZPM_Cop1 channels t=%d q=%d", g_cop, int(t), int(q));
    g_copTime = 0; g_copFrames = 0;
    if (t && q) reinterpret_cast<void(__thiscall*)(void*, int)>(game::kSetDriverType)(g_cop, 0);
    return t && q;
}

// B100: the scene's ENISCopCarDoors events (mw_arrestdoors.h) as its clock passes them, then MW's door update
// (CAnimPlayer::UpdateTime -> UpdateCopDoorPositions(time step)).
void SceneDoors(float time) {
    if (!g_nisRide) return;
    const float from = g_doorTime;
    for (const auto& e : mwarrestdoors::kEvents)
        if (!_stricmp(e.scene, g_name) && e.time > from && e.time <= time) {
            copdamage::NisDoorStart(e.door, e.start, e.seconds, e.end);
            Log("B100: %s t %.2f door %d %.2f -> %.2f over %.2f s", g_name, time, e.door, e.start, e.end, e.seconds);
        }
    copdamage::NisDoorsUpdate(from < 0.0f ? 0.0f : std::max(0.0f, time - from));
    g_doorTime = time;
}

void DriveSceneCop(BYTE* sc) {
    if (!sc || !CopValid() || !g_copAnimReady) return;
    const float time = *reinterpret_cast<float*>(sc + 0x2C);
    SceneDoors(time);
    // U2 0x439240: advance and evaluate the car animation; 0x4309D0 composes local * rotation * translation.
    reinterpret_cast<int(__thiscall*)(void*, float)>(0x434B00)(g_copAnim, std::max(0.0f, time - g_copTime));
    reinterpret_cast<int(__thiscall*)(void*, char)>(0x431400)(g_copAnim, 1);
    g_copTime = time;
    const BYTE* transforms = *reinterpret_cast<BYTE**>(g_copAnim + 0x2C);
    if (!transforms) return;
    float m[16];
    memcpy(m, transforms + 0x40, sizeof(m));
    auto multiply = reinterpret_cast<void(__cdecl*)(float*, const void*, const float*)>(0x43C990);
    multiply(m, sc + 0x60, m); multiply(m, sc + 0xA0, m);
    const int angle = reinterpret_cast<int(__cdecl*)(float, float)>(game::kHeadingAngle)(m[0], m[1]);
    // Same U2 car-animation bridge as 0x4309D0; retain the car's road height as that function does.
    game::Vec3 p{m[12], m[13], game::CarPos(g_cop).z};
    if (!g_copFrames) reinterpret_cast<void(__thiscall*)(void*, const game::Vec3*, int, int, int)>(0x5FBD60)(g_cop, &p, 0, angle, 0);
    if (game::ReadAt<int>(g_cop, game::kCarSimMode) != 5)
        reinterpret_cast<void(__thiscall*)(void*, int)>(game::kSetSimMode)(g_cop, 5);
    if (game::ReadAt<int>(g_cop, game::kCarSimMode) == 5) {
        reinterpret_cast<void(__thiscall*)(void*, const game::Vec3*, int, int)>(0x5A40A0)(game::ReadAt<void*>(g_cop, 0x34), &p, angle, g_copFrames);
        ++g_copFrames;
    }
}

int Filter(EXCEPTION_POINTERS* ep, const char* step) {
    const CONTEXT* c = ep->ContextRecord;
    Log("arrest: exception 0x%08X at %p in %s (eax %08X ebx %08X ecx %08X esi %08X edi %08X)", ep->ExceptionRecord->ExceptionCode,
        ep->ExceptionRecord->ExceptionAddress, step, c->Eax, c->Ebx, c->Ecx, c->Esi, c->Edi);
    return EXCEPTION_EXECUTE_HANDLER;
}

// U2's scene table has no MW arrest scenes: a copy with room for them takes its place ([0x827AD8] is only read
// through the pointer), one (hash, 1 file from record N) pair and one file record per scene. Redone when U2 sets the
// pointer again (InGameCommon.bun loaded anew).
bool RegisterScenes() {
    BYTE* cur = game::Read<BYTE*>(kSceneTable);
    if (!cur) return false;
    if (!g_table.empty() && cur == g_table.data()) return true;
    const int count = *reinterpret_cast<int*>(cur);
    const DWORD* pairs = reinterpret_cast<const DWORD*>(cur + 4);
    int records = 0;
    for (int k = 0; k < count; ++k) {
        const DWORD r = pairs[2 * k + 1];   // byte 0 count A, 1 first A, 2 count B, 3 first B
        records = std::max(records, int(((r >> 8) & 0xFF) + (r & 0xFF)));
        records = std::max(records, int(((r >> 24) & 0xFF) + ((r >> 16) & 0xFF)));
    }
    constexpr int added = 16 + kMomentCount;
    if (count + added > 256 || records + added > 256) { Log("arrest: scene table full (%d scenes, %d files)", count, records); return false; }
    std::vector<BYTE> t(0x808 + (records + added) * 0x40, 0);
    memcpy(t.data(), cur, 0x808 + records * 0x40);
    int n = count;
    for (const char* const* list : {kHeat01, kHeat2Up})
        for (int i = 0; i < 8; ++i) {
            DWORD* p = reinterpret_cast<DWORD*>(t.data() + 4) + 2 * n;
            p[0] = DWORD(Hash(list[i]));
            p[1] = 1 | (DWORD(records) << 8);
            sprintf_s(reinterpret_cast<char*>(t.data() + 0x808 + records * 0x40), 0x40, "NIS\\Scene_%s_BundleB.bun", list[i]);
            ++n;
            ++records;
        }
    for (const char* name : kMoments) {
        DWORD* p = reinterpret_cast<DWORD*>(t.data() + 4) + 2 * n;
        p[0] = DWORD(Hash(name));
        p[1] = 1 | (DWORD(records) << 8);
        sprintf_s(reinterpret_cast<char*>(t.data() + 0x808 + records * 0x40), 0x40, "NIS\\Scene_%s_BundleB.bun", name);
        ++n;
        ++records;
    }
    *reinterpret_cast<int*>(t.data()) = n;
    g_table.swap(t);
    *reinterpret_cast<BYTE**>(kSceneTable) = g_table.data();
    Log("arrest: scene table %p -> %p, %d -> %d scenes", cur, g_table.data(), count, n);
    return true;
}

bool CallService() {
    __try { reinterpret_cast<void(__cdecl*)()>(0x432400)(); return true; }
    __except (Filter(GetExceptionInformation(), "service 0x432400")) { return false; }
}
bool CallCameraHandler(BYTE* chunk) {
    __try { reinterpret_cast<void(__thiscall*)(void*, BYTE*)>(0x44A6C0)(reinterpret_cast<void*>(0x828770), chunk); return true; }
    __except (Filter(GetExceptionInformation(), "camera 0x44A6C0")) { return false; }
}
int FindLoaded(int hash) {
    __try { return reinterpret_cast<int(__cdecl*)(int)>(0x432570)(hash); }
    __except (Filter(GetExceptionInformation(), "find 0x432570")) { return 0; }
}

}  // namespace

// U2's scene loader 0x435BE0(name hash, camera track) is __stdcall (ret 8): a __cdecl call popped its arguments twice.
bool Load(int hash) {
    __try { return reinterpret_cast<char(__stdcall*)(int, int)>(0x435BE0)(hash, 0) != 0; }
    __except (Filter(GetExceptionInformation(), "load 0x435BE0")) { return false; }
}

BYTE* SceneInstance(int id) {
    __try { return reinterpret_cast<BYTE*(__thiscall*)(void*, int)>(0x432490)(Player(), id); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return nullptr; }
}

// The scene's root transform (CAnimScene +0x60 rotation, +0xA0 translation, +0xE0 both, +0x120 the characters' parent
// node; U2 sets them from the scene's anchor 0x431990 in 0x43B000) on the player car: rotation from its heading (row 0 forward, row 1 left), its position. Taken once at the
// start, then held: the scene drives the player car itself relative to the root, so a root re-taken every frame
// followed the car it moved (2026-10-26: the car ended at the world origin, out of the loaded sections).
// MW's arrest scene placement. 0x44DA10: the suspect car's transform (vt+0x64, sim frame), heading = 1 - bATan(row0.x,
// row0.z) + 0.25 turns (0x5CB5D0); a WRoadNav (type 2, 0x77B9E0 / 0x76E2D0(1)) put on the road at the car, centred,
// along row 0 (0x7862D0(pos, dir, 1, 0)); no road -> no scene; the place = the middle of its span edges (+0xA4 / +0xB0).
// 0x6EA330 / 0x446E80 keep it as (render frame position, (int)(heading * 65536)); 0x446F00 builds the scene root:
// rotation about up by (angle - 0x4000) (0x6BDD20 / 0x6BDB50: row 0 = cos, sin), height snapped to the ground (0x44A3C0).
// U2 stand-ins: bATan = U2's 0x43E6D0 (same helper), the ground ray = worldray on the road polygons. 0x7658A0(0) on the
// nav isn't ported (not identified).
// U2 adaptation (live16 2026-11-08): U2's scene build 0x43B240 moves the player car to the scene's stored anchor (sim
// mode 1 -> 5, caller 0x435F8C) before the root is set, so every arrest used to land at the same spot (1706, -888). MW
// 0x44DA10 reads the suspect where it was busted: its position and forward are taken before the build (g_bustPos /
// g_bustFwd, SaveBustTransform) and used here.
game::Vec3 g_bustPos{};
float g_bustFwd[3]{};
bool g_bustValid = false;
void SaveBustTransform(void* car) {
    const BYTE* body = car ? game::ReadAt<const BYTE*>(car, game::kCarBody) : nullptr;
    g_bustValid = body != nullptr;
    if (!body) return;
    g_bustPos = game::CarPos(car);
    memcpy(g_bustFwd, body + 0x70, sizeof(g_bustFwd));
}
bool MwArrestRoot(float rot[16], game::Vec3& at) {
    if (!g_bustValid || !wroad::Loaded()) return false;
    const game::Vec3 p = g_bustPos;
    float V[3], P[3];
    wroad::ToMW(g_bustFwd, V);
    const float pu[3] = {p.x, p.y, p.z};
    wroad::ToMW(pu, P);
    const int a = reinterpret_cast<int(__cdecl*)(float, float)>(game::kHeadingAngle)(V[0], V[2]) & 0xFFFF;
    const float heading = 1.0f - a / 65536.0f + 0.25f;
    wroad::Nav n;
    n.navType = 2;
    n.mode = 0;
    n.EnableBuffer(true);
    if (!n.PlaceAt(P, V, true, 0.0f)) return false;
    const float mid[3] = {(n.posL[0] + n.posR[0]) * 0.5f, (n.posL[1] + n.posR[1]) * 0.5f, (n.posL[2] + n.posR[2]) * 0.5f};
    float u[3];
    wroad::ToU2(mid, u);
    at = {u[0], u[1], u[2]};
    game::Vec3 hit;
    if (worldray::Hit({at.x, at.y, at.z + 3.0f}, {at.x, at.y, at.z - 6.0f}, worldray::CAT_PLAIN, &hit)) at.z = hit.z;
    float r = float(short(int(heading * 65536.0f) - 0x4000)) * (6.2831853f / 65536.0f);
    if (strstr(GetCommandLineA(), "-arrestnorot")) r = 0.0f;   // test: the scene unrotated
    const float c = cosf(r), s = sinf(r);
    const float m[16] = {c, s, 0, 0, -s, c, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    memcpy(rot, m, sizeof(m));
    const float* f = g_bustFwd;
    Log("arrest: MW place %.1f %.1f %.1f (car %.1f %.1f %.1f), scene x axis %.0f deg, car forward %.0f deg, bATan %d",
        at.x, at.y, at.z, p.x, p.y, p.z, r * 57.29578f, atan2f(f[1], f[0]) * 57.29578f, a);
    return true;
}

void PlaceAtCar(BYTE* sc, bool start) {
    if (sc && !start) { memcpy(sc + 0x60, g_root, sizeof(g_root)); return; }
    void* car = game::PlayerCar();
    const BYTE* body = car ? game::ReadAt<const BYTE*>(car, game::kCarBody) : nullptr;
    if (!sc || !body) return;
    float rot[16];
    game::Vec3 p;
    if (!MwArrestRoot(rot, p)) {   // off the road network: on the car where it was busted
        const float* fw = g_bustValid ? g_bustFwd : reinterpret_cast<const float*>(body + 0x70);
        const float l = sqrtf(fw[0] * fw[0] + fw[1] * fw[1]);
        if (l < 1e-3f) return;
        const float m[16] = {fw[0] / l, fw[1] / l, 0, 0, -fw[1] / l, fw[0] / l, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
        memcpy(rot, m, sizeof(m));
        p = g_bustValid ? g_bustPos : game::CarPos(car);
        Log("arrest: no road at the car, scene root on the car");
    }
    float* m60 = reinterpret_cast<float*>(sc + 0x60);
    float* mA0 = reinterpret_cast<float*>(sc + 0xA0);
    float* mE0 = reinterpret_cast<float*>(sc + 0xE0);
    for (int i = 0; i < 16; ++i) { m60[i] = rot[i]; mA0[i] = (i % 5 == 0) ? 1.0f : 0.0f; }
    mA0[12] = p.x; mA0[13] = p.y; mA0[14] = p.z;
    // As U2's scene init 0x43B000: +0xE0 = 0x43C990(+0xA0, +0x60), and the characters' parent SpaceNode (+0x120, the
    // events start under it in 0x435FC0) gets it as its local matrix (+0x50) and is marked dirty (0x6147E0). The
    // build ran 0x43B000 with U2's own root, so the node is set again here (before, only the camera took the new root).
    reinterpret_cast<void(__cdecl*)(float*, float*, float*)>(0x43C990)(mE0, mA0, m60);
    if (BYTE* node = *reinterpret_cast<BYTE**>(sc + 0x120)) {
        memcpy(node + 0x50, mE0, 0x40);
        reinterpret_cast<void(__fastcall*)(void*)>(0x6147E0)(node);
    }
    memcpy(g_root, sc + 0x60, sizeof(g_root));
}

// U2's play 0x43B8E0 in its steps, the root put on the car between building the instance (0x43B240) and starting it
// (0x43AA40). `cam`: the player view's camera director ([0x8900B4]) into its scene-camera mode 0x12 (0x5F1FD0(mode, 0),
// as 0x5FB050 does when a scene camera is due); that mode's mover evaluates the scene's camera track (0x44FE80).
int BuildAndStart(int scene, int track, bool cam) {
    __try {
        NativeInstances("before build");
        SaveBustTransform(game::PlayerCar());
        const int inst = reinterpret_cast<int(__thiscall*)(void*, int, int, int, int)>(0x43B240)(Player(), scene, track, 0, 0);
        Log("arrest build: id=%d descriptor=%08X", inst, scene);
        if (!inst) return 0;
        PlaceAtCar(SceneInstance(inst), true);
        if (g_cop && !BindCop()) { Log("B40: cop track unavailable; releasing actor"); ReleaseCop(); }
        reinterpret_cast<void(__thiscall*)(void*, int)>(0x43AA40)(Player(), inst);
        DriveSceneCop(SceneInstance(inst));
        if (cam)
            if (void* director = game::Read<void*>(0x8900B4))
                reinterpret_cast<void(__thiscall*)(void*, int, char)>(0x5F1FD0)(director, 0x12, 0);
        NativeInstances("after build/start");
        return inst;
    } __except (Filter(GetExceptionInformation(), "build / start")) { return -1; }
}

// As U2's scene end 0x43B570: the instance stopped (state 0, 0x439070, time 0) and destroyed (0x43B1F0), the scene
// files unloaded (0x437660, not while a load is serviced), 0x4791B0(1) on [0x82B884] when [0x827C38] is set; the views'
// camera directors back to gameplay (0x5FA820(1), as the scene tick's end branch 0x43ABC0 does).
void End(int id) {
    __try {
        Log("arrest end: requested id=%d", id);
        arrestaudio::Stop("scene end");   // MW NISFinished -> NISActivityDone: DMIX 6/7 = 0
        NativeInstances("before end");
        ReleaseCop();
        if (BYTE* sc = SceneInstance(id)) {
            const int state = *reinterpret_cast<int*>(sc + 0x28);
            if (state == 1 || state == 2) {
                *reinterpret_cast<int*>(sc + 0x28) = 0;
                reinterpret_cast<void(__thiscall*)(void*)>(0x439070)(sc);
                *reinterpret_cast<float*>(sc + 0x2C) = 0.0f;
            }
            reinterpret_cast<void(__thiscall*)(void*, int)>(0x43B1F0)(Player(), id);
        }
        const int remaining = NativeInstances("after destroy");
        if (remaining) Log("arrest: bank unload DEFERRED; %d native instances still reference scene storage", remaining);
        if (!remaining && !game::Read<BYTE>(kSceneLoading)) {
            reinterpret_cast<void(__cdecl*)()>(0x437660)();
            if (game::Read<BYTE>(0x827C38))
                reinterpret_cast<void(__thiscall*)(void*, int)>(0x4791B0)(game::Read<void*>(0x82B884), 1);
        }
        const int views = game::Read<int>(0x8900BC);
        for (int v = 0; v < views && v < 4; ++v)
            if (void* director = game::Read<void*>(0x8900B4 + 4 * v))
                reinterpret_cast<void(__thiscall*)(void*, int)>(0x5FA820)(director, 1);
    } __except (Filter(GetExceptionInformation(), "end")) {}
}

// The scene's camera record (Scene_<name>_Camera.bin from convert_nis.py, a 0x8003B201 chunk) registered once with U2's
// camera handler 0x44A6C0 (this = camera manager 0x828770, as its chunk loader 0x44AB60 calls it). The handler links the
// record's track headers into the scene's camera entry and the camera mover keeps a pointer to its track, so the record
// stays in memory for good, as U2's own scene cameras do in their resident InGame bundle. (Inside the scene bundle it was
// freed with the scene: the next scene's camera read freed memory, AV 0x442B7E, second bust.)
bool RegisterCamera(const char* name) {
    static std::vector<std::string> done;
    for (const auto& n : done) if (n == name) return true;
    char file[64];
    sprintf_s(file, "NIS\\Scene_%s_Camera.bin", name);
    FILE* f = nullptr;
    if (fopen_s(&f, file, "rb") || !f) { Log("arrest: %s missing", file); return false; }
    fseek(f, 0, SEEK_END);
    const long size = ftell(f);
    fseek(f, 0, SEEK_SET);
    BYTE* chunk = size >= 8 ? new BYTE[size_t(size)] : nullptr;   // never freed (see above)
    const bool ok = chunk && fread(chunk, 1, size_t(size), f) == size_t(size) && *reinterpret_cast<DWORD*>(chunk) == 0x8003B201;
    fclose(f);
    if (!ok) { Log("arrest: %s unreadable", file); return false; }
    if (!CallCameraHandler(chunk)) return false;
    done.push_back(name);
    return true;
}

int SceneCount() { return 17; }
const char* SceneName(int index) {
    if (index < 1 || index >= SceneCount()) return nullptr;
    return index <= 8 ? kHeat01[index - 1] : kHeat2Up[index - 9];
}
bool Start(int heat, void* cop, const char* selectedScene) {
    if (g_state != State::Idle) { g_reason = "REQUEST REJECTED: ANOTHER SCENE IS ACTIVE"; return false; }
    g_heat = heat; g_hash = g_inst = 0; g_loadAccepted = g_playbackStarted = false;
    if (NativeBusy()) { g_reason = "NATIVE U2 SCENE PLAYER / LOADER BUSY"; Log("arrest: refused overlap with native U2 scene"); return false; }
    const int pick = int(float(rand()) / (float(RAND_MAX) + 1.0f) * 0.99f * 8.0f);   // MW: bRandom(0.99) * 8.0
    const char* name = (heat < 2 ? kHeat01 : kHeat2Up)[pick];
    // hidden test (U2 test adaptation, -bgtest only): -arrestscene NAME plays that scene instead of MW's random pick
    if (const char* a = strstr(GetCommandLineA(), "-arrestscene "))
        if (strstr(GetCommandLineA(), "-bgtest") && !selectedScene)
            for (int i = 1; i < SceneCount(); ++i)
                if (!_strnicmp(a + 13, SceneName(i), strlen(SceneName(i))) && (a[13 + strlen(SceneName(i))] == ' ' || !a[13 + strlen(SceneName(i))]))
                    { name = SceneName(i); Log("arrest: hidden test scene %s (-arrestscene)", name); }
    if (selectedScene) {
        bool found = false;
        for (int i = 1; i < SceneCount(); ++i) if (!_stricmp(selectedScene, SceneName(i))) { name = SceneName(i); found = true; break; }
        if (!found) { g_reason = "REQUEST REJECTED: UNKNOWN CATALOGUE SCENE"; return false; }
        Log("DB5 arrest selection: explicit=%s heat=%d (forced, not MW random selection)", name, heat);
    }
    g_name = name;
    LARGE_INTEGER qf, q0, q1, q2; QueryPerformanceFrequency(&qf); QueryPerformanceCounter(&q0);   // NF2 hitch probe
    arrestaudio::Load(name);
    QueryPerformanceCounter(&q1);   // B47: MW queues the scene's NIS stream while the scene preloads
    if (!RegisterScenes()) { g_reason = "SCENE TABLE UNAVAILABLE / FULL"; return false; }
    char file[64];
    sprintf_s(file, "NIS\\Scene_%s_BundleB.bun", name);
    if (GetFileAttributesA(file) == INVALID_FILE_ATTRIBUTES) { g_reason = "BUNDLE MISSING"; Log("arrest: %s not installed (heat %d)", file, heat); return false; }
    if (!RegisterCamera(name)) { g_reason = "CAMERA REGISTRATION FAILED (SEE LOG)"; return false; }
    g_hash = Hash(name);
    if (!Load(g_hash)) { g_reason = "LOADER REJECTED REQUEST"; Log("arrest: U2's loader did not take %s", name); return false; }
    QueryPerformanceCounter(&q2);
    Log("NF2 probe: Start audio decode %.1f ms, scene register+load request %.1f ms",
        (q1.QuadPart - q0.QuadPart) * 1000.0 / qf.QuadPart, (q2.QuadPart - q1.QuadPart) * 1000.0 / qf.QuadPart);
    g_loadAccepted = true; g_reason = "LOAD ACCEPTED; WAITING FOR PLAYBACK";
    if (cop) {
        g_cop = cop;
        g_copIndex = game::ReadAt<short>(cop, 8);
        g_copMode = game::ReadAt<int>(cop, game::kCarSimMode);
        g_copDriver = game::CarDriverType(cop);
        const void* ai = game::CarAI(cop);
        const int goal = ai ? game::AIGoalType(const_cast<void*>(ai)) : 0;
        g_copGoal = goal == game::GOAL_TRAFFIC || goal == game::GOAL_AMBIENT_TRAFFIC || goal == game::GOAL_PARK ? goal : game::GOAL_AMBIENT_TRAFFIC;
        // Keep its ordinary simulator until the track is ready. Mode5 without a first pose
        // drove the actor below the road during the asynchronous loading wait.
        g_copFrames = 0;
        g_copOrigType = CarType(cop);
        g_nisRide = false;
        carpool::RequestModel(carpool::CopTypeByName(copdamage::kNisCopCar));   // B100 (normally streamed with the pursuit)
        Log("B40: retained cop %p slot %d driver %d mode %d", cop, g_copIndex, g_copDriver, g_copMode);
    }
    g_state = State::Loading;
    g_inst = 0;
    g_since = GetTickCount();
    g_blackFrames = g_readyFrames = 0;
    g_primeReady = false;
    Log("arrest: heat %d, scene %s loading", heat, name);
    return true;
}

bool Tick(bool hold, bool skip, float* length) {
    {   // NF2 hitch probe: wall-clock gap between arrest ticks (one per frame) over 34 ms
        static LARGE_INTEGER qf{}, last{}; if (!qf.QuadPart) QueryPerformanceFrequency(&qf);
        LARGE_INTEGER now; QueryPerformanceCounter(&now);
        const double ms = last.QuadPart ? (now.QuadPart - last.QuadPart) * 1000.0 / qf.QuadPart : 0;
        if (ms > 34 && ms < 5000) Log("NF2 probe: %.1f ms frame, state %d hold %d, %u ms since start", ms, int(g_state), int(hold), GetTickCount() - g_since);
        last = now;
    }
    arrestaudio::Tick(game::Read<int>(game::kGamePaused) != 0);
    if (g_state == State::Loading) {
        if (game::Read<BYTE>(kSceneLoading) && !CallService()) { Cancel("LOAD SERVICE FAILED"); return false; }
        if (game::Read<int>(game::kGamePaused)) return false; // wait for an existing pause; never own/release it
        if (hold) {
            if (GetTickCount() - g_since > 10000) { g_reason = "BUSTED MESSAGE HOLD TIMED OUT"; Log("arrest: scene not ready after 10 s"); End(0); g_state = State::Idle; }
            return false;
        }
        // MW0x621D60/0x621CC0 cover/uncover with FadeScreenNoLoadingBar.fng.
        // U2 adaptation: a short overlay fade and owned world pause, not a menu transition.
        // Wait for an opaque presented frame before building/repositioning either scene car.
        g_state = State::FadingOut;
        g_phaseAt = g_holdAt = GetTickCount();
        g_holdSim = game::Read<int>(game::kSimTicks);
        g_holdPos = game::CarPos(game::PlayerCar());
        *reinterpret_cast<int*>(game::kGamePaused) = 1;
        g_ownsPause = true;
        Log("arrest transition: fade out, world held, scene loaded %d", FindLoaded(g_hash) != 0);
        TransitionShot("before");
        return false;
    }
    if (g_state == State::FadingOut || g_state == State::Priming) {
        if (GetTickCount() - g_holdAt > kTransitionLimitMs) {
            Log("arrest transition: preparation timed out; cancelling scene"); Cancel("PREPARATION TIMED OUT (CAMERA/STREAM/RENDER)"); return false;
        }
        if (game::Read<BYTE>(kSceneLoading) && !CallService()) { Cancel("LOAD SERVICE FAILED DURING PREPARATION"); return false; }
    }
    if (g_state == State::FadingOut) {
        if (!g_blackFrames || game::Read<BYTE>(kSceneLoading)) return false;
        const int scene = FindLoaded(g_hash);
        if (!scene) return false;
        g_inst = BuildAndStart(scene, 0, true);
        BYTE* sc = g_inst > 0 ? SceneInstance(g_inst) : nullptr;
        if (!sc) { Log("arrest: scene did not start (%d)", g_inst); Cancel("BUILD / PLAY START FAILED"); return false; }
        // Evaluate all actors at t0 while covered, then use native scene state1 to hold its clock.
        // 0x43ABC0 skips state0/1; camera updates and world streaming continue independently.
        reinterpret_cast<void(__thiscall*)(void*, float)>(0x43ABC0)(sc, 0.0f);
        *reinterpret_cast<int*>(sc + 0x28) = 1;
        DriveSceneCop(sc);
        g_state = State::Priming; g_phaseAt = GetTickCount();
        Log("arrest transition: priming under black, scene t %.3f, camera mode %d, stream ready %d, black frames %d",
            *reinterpret_cast<float*>(sc + 0x2C), CameraMode(), int(StreamReady()), g_blackFrames);
        TransitionShot("black");
        return false;
    }
    if (g_state == State::Priming) {
        BYTE* sc = SceneInstance(g_inst);
        if (!sc) { Cancel("SCENE INSTANCE LOST DURING PRIMING"); return false; }
        const DWORD minPrime = strstr(GetCommandLineA(), "-bgtest") && strstr(GetCommandLineA(), "-arrestwarmupdelay") ? 2000 : kPrimeMs;
        g_primeReady = CameraMode() == 0x12 && !game::Read<BYTE>(kSceneLoading) && StreamReady();
        // Hidden-only fault injection exercises the real timeout/cancel path, including pause ownership.
        if (strstr(GetCommandLineA(), "-bgtest") && strstr(GetCommandLineA(), "-arrestwarmupfail")) g_primeReady = false;
        if (!g_primeReady) g_readyFrames = 0;
        if (GetTickCount() - g_phaseAt < minPrime || g_readyFrames < 2) return false;
        Log("arrest transition: ready after %u ms, scene t %.3f, camera mode %d, stream ready %d, ready frames %d",
            GetTickCount() - g_phaseAt, *reinterpret_cast<float*>(sc + 0x2C), CameraMode(), int(StreamReady()), g_readyFrames);
        *reinterpret_cast<int*>(sc + 0x28) = 2;
        ReleaseHold();
        arrestaudio::Play();   // B47: MW StartNIS plays the queued stream as the scene starts
        g_state = State::FadingIn; g_phaseAt = GetTickCount();
        g_playbackStarted = true; g_reason = "NATIVE PLAY STARTED; VERIFY IMAGE/AUDIO";
        if (length) *length = *reinterpret_cast<float*>(sc + 0x30);
        Log("arrest: playing, %.2f s, after %u ms", *reinterpret_cast<float*>(sc + 0x30), GetTickCount() - g_since);
        return true;
    }
    if (g_state == State::FadingIn || g_state == State::Playing) {
        if (g_state == State::FadingIn && GetTickCount() - g_phaseAt >= kFadeMs) {
            g_state = State::Playing;
            Log("arrest transition: revealed"); TransitionShot("revealed");
        }
        BYTE* sc = SceneInstance(g_inst);
        const float t = sc ? *reinterpret_cast<float*>(sc + 0x2C) : 0.0f;
        // Hidden-only verification of the same skip branch used by Enter; never enabled in live play.
        if (strstr(GetCommandLineA(), "-bgtest") && strstr(GetCommandLineA(), "-arrestskip") && t >= 1.0f) skip = true;
        if (sc && !skip && t < *reinterpret_cast<float*>(sc + 0x30)) {
            PlaceAtCar(sc, false);
            DriveSceneCop(sc);
            static DWORD lastLog = 0;   // once a second: where the camera, the root (+0xE0 translation) and the car are
            if (GetTickCount() - lastLog > 1000) {
                lastLog = GetTickCount();
                const BYTE* cam = game::Read<const BYTE*>(0x832E90);
                const float* c = cam ? reinterpret_cast<const float*>(cam + 0x40) : nullptr;
                const float* r = reinterpret_cast<const float*>(sc + 0x110);
                void* car = game::PlayerCar();
                const game::Vec3 p = car ? game::CarPos(car) : game::Vec3{};
                Log("arrest: t %.2f camera %.1f %.1f %.1f, root %.1f %.1f %.1f, car %.1f %.1f %.1f, camera mode %d", t,
                    c ? c[0] : 0.0f, c ? c[1] : 0.0f, c ? c[2] : 0.0f, r[0], r[1], r[2], p.x, p.y, p.z, CameraMode());
                if (CopValid()) {
                    const game::Vec3 cp = game::CarPos(g_cop);
                    Log("B40: t %.2f cop %.1f %.1f %.1f mode %d frames %d", t, cp.x, cp.y, cp.z,
                        game::ReadAt<int>(g_cop, game::kCarSimMode), g_copFrames);
                }
            }
            return false;
        }
        Log("arrest: %s at %.2f s", skip ? "skipped" : "ended", t);
        g_reason = skip ? "SKIPPED DURING PLAYBACK" : sc ? "FINISHED" : "SCENE INSTANCE LOST DURING PLAYBACK";
        End(g_inst);
        g_state = State::Idle;
    }
    return false;
}

bool Active() { return g_state != State::Idle; }
bool NativeBusy() { return game::Read<BYTE>(kSceneLoading) || NativeInstances(nullptr) != 0; }
bool StreamingReady() { return StreamReady(); }
Status GetStatus() {
    static const char* phases[] = {"IDLE", "LOADING", "FADING OUT", "PRIMING", "FADING IN", "PLAYING"};
    Status s{phases[int(g_state)], g_name, g_reason, g_heat, g_hash, g_inst, -1,
        g_loadAccepted, g_playbackStarted, g_ownsPause, 0, 0};
    __try {
        if (game::Read<int>(game::kGameFlowManager) == 6) {
            s.cameraMode = CameraMode();
            if (Active()) if (const BYTE* sc = SceneInstance(g_inst)) {
                s.time = game::ReadAt<float>(sc, 0x2C); s.length = game::ReadAt<float>(sc, 0x30);
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) { s.reason = "STATUS READ UNAVAILABLE (WORLD TRANSITION)"; }
    return s;
}
bool Playing() { return g_state == State::FadingIn || g_state == State::Playing; }
bool Preparing() { return g_state == State::FadingOut || g_state == State::Priming; }
void DrawTransition() {
    float alpha = 0;
    if (g_state == State::FadingOut) alpha = std::min(1.0f, (GetTickCount() - g_phaseAt) / float(kFadeMs));
    else if (g_state == State::Priming) alpha = 1;
    else if (g_state == State::FadingIn) alpha = std::max(0.0f, 1.0f - (GetTickCount() - g_phaseAt) / float(kFadeMs));
    else return;
    overlay::Rect(0, 0, overlay::Width(), overlay::Height(), overlay::RGBA(0, 0, 0, int(alpha * 255)));
    if (alpha >= 1) ++g_blackFrames;
    if (g_state == State::Priming && g_primeReady) ++g_readyFrames;
}
bool OwnsCar(void* car) { return car && car == g_cop; }
// ---- NF11 moment scenes -------------------------------------------------------------------------------------------
// MW (speed.exe, L32 2026-11-19): a breaker moment is INIS::Load(CAnimChooser::Moment = 4) -> NISActivity::Load
// 0x6F51F0: GetClosestMarker(scene, position, 75 m) 0x4491E0 (none within 75 m, flt 0x8B02F4: no moment), then
// `new EBecomeAICar` (0x620A20; body 0x640120) and `new CAnimMomentScene(scene, camera track, rotation, translation)`
// (0x6EF2C0), state PLAYING. No CAnimScene is loaded for a moment: the bundle's ZPM_Car1 car track is never used (the
// CAnimScene car binding, ControlRaceCars / SetNISPosition, is the race-start / NIS path). CAnimMomentScene is camera
// only: elapsed +0xC = 0, length +0x10 = its ICE camera track's Length (ICEManager::GetCameraData 0x47B3F0 -> track
// +0x10; 1.0 s without camera data). NISActivity::UpdatePlaying 0x6EA750, moment branch: elapsed += dT (0 while paused),
// elapsed >= length -> COMPLETE; nothing else ends it (no collision test). NISActivity::Release 0x6F7520: type 4 ->
// `new EBecomePlayerCar` (0x620A50; body 0x640250). EBecomeAICar / EBecomePlayerCar (the player's car) are ported in
// pursuit.cpp (MomentAiBegin / MomentAiEnd / MomentAiDrive).
// Root (CAnimLocator::GetInitialAnimMatricies): translation = the origin set by SetAnimOriginPosition(marker position,
// angle), height snapped to the ground, rotation about up by (angle - 90 deg). U2 adaptations: the start marker (MW map,
// CAnimCandidateData::GetClosestMarker) = the breaker spot (user decision 2026-10-31), its angle = the nearest U2 road's
// direction at the spot, the way closer to the knocking car's travel (B57); U2's scene player plays the camera (as the
// arrest scenes, convert_nis.py), started directly without the arrest's fade / world hold (MW cuts to the moment).
// U2's scene player binds the player car to the scene's car slot 0 at the build (0x43B000 -> 0x4328B0, SceneType 2) and
// its per-frame drive 0x439240 -> 0x4309D0 poses it (sim mode 5) from the car track. Here the car stays bound (U2's end
// 0x437A00 -> 0x5F6D50 then hands the controls back as in the scene-driven version: unbinding left them dead in B57
// live2-live7) but 0x4309D0 is skipped for it while the moment plays (SceneCarDriveHook), so MW's AI drives it.
namespace {
// MW's moment camera track lengths (GLOBAL\InGameB.bun container 0x8003B200, record 0x3B210 per scene, track +0x18
// Length; every moment record has one track). U2's converted scene records all end at frame 90 (3.0 s).
struct MomentLen { const char* scene; float len; };
constexpr MomentLen kMomentCameraLength[] = {
    {"WMWaterTower", 3.0f}, {"WMConsScaffold", 3.0f}, {"WMPorch", 3.333f}, {"WMAmphitheatre", 3.0f},
    {"WMPoliceGround", 3.0f}, {"WMRadioTower", 3.0f}, {"WMStripMall", 3.333f}, {"WMGate", 3.0f},
    {"WMTrailerPark", 3.333f}, {"WMBoat", 3.333f}, {"WMTorusRoofShop", 3.333f}};
float MomentCameraLength(const char* scene) {
    for (const MomentLen& m : kMomentCameraLength) if (!strcmp(m.scene, scene)) return m.len;
    return 1.0f;   // CAnimMomentScene's length without camera data
}
struct Moment { int phase = 0, hash = 0, inst = 0; const char* name = ""; game::Vec3 at{}; float heading = 0; DWORD since = 0;
                float root[3][16]{};
                float len = 0;                          // MW's camera track length (the shot's end)
                bool aiDrive = false;                   // the scene's car drive skipped, MW's AI drives the car
                int skipped = 0;                        // 0x4309D0 calls skipped for the player car
                game::Vec3 pos{}, vel{}, fwd{};         // the car's pose and velocity (build / end hand-over)
                int released = 0; bool endRequested = false; };
Moment g_mo;
DWORD g_origSceneCarDrive = 0x4309D0;

void MomentRoot(BYTE* sc) {
    // MW rotate Z (angle - 90 deg) in its unswizzled (z up) world; U2's world is z up too, so angle = the spot heading
    // (a first version took it through MW's swizzled axes as the arrest root does and came out mirrored: the scene drove
    // the car backwards off the road).
    const float r = (g_mo.heading - 90.0f) * 0.017453292f, c = cosf(r), s = sinf(r);
    game::Vec3 at = g_mo.at, hit;
    if (worldray::Hit({at.x, at.y, at.z + 3.0f}, {at.x, at.y, at.z - 6.0f}, worldray::CAT_PLAIN, &hit)) at.z = hit.z;
    float* m60 = reinterpret_cast<float*>(sc + 0x60);
    float* mA0 = reinterpret_cast<float*>(sc + 0xA0);
    float* mE0 = reinterpret_cast<float*>(sc + 0xE0);
    const float m[16] = {c, s, 0, 0, -s, c, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    for (int i = 0; i < 16; ++i) { m60[i] = m[i]; mA0[i] = (i % 5 == 0) ? 1.0f : 0.0f; }
    mA0[12] = at.x; mA0[13] = at.y; mA0[14] = at.z;
    reinterpret_cast<void(__cdecl*)(float*, float*, float*)>(0x43C990)(mE0, mA0, m60);   // as PlaceAtCar / U2 0x43B000
    if (BYTE* node = *reinterpret_cast<BYTE**>(sc + 0x120)) {
        memcpy(node + 0x50, mE0, 0x40);
        reinterpret_cast<void(__fastcall*)(void*)>(0x6147E0)(node);
    }
    memcpy(g_mo.root, sc + 0x60, sizeof(g_mo.root));
    Log("NF11 moment scene: root %.1f %.1f %.1f, spot heading %.0f deg, scene x axis %.0f deg", at.x, at.y, at.z, g_mo.heading,
        r * 57.29578f);
}
// The car's pose and velocity into g_mo: position, body forward (+0x70), rigid-body velocity (the body's +0xC0 copy
// for a car outside physics).
void SaveCar(void* car) {
    g_mo.pos = game::CarPos(car);
    if (const BYTE* body = game::ReadAt<const BYTE*>(car, game::kCarBody)) {
        g_mo.fwd = *reinterpret_cast<const game::Vec3*>(body + 0x70);
        g_mo.vel = *reinterpret_cast<const game::Vec3*>(body + 0xC0);
    }
    if (const BYTE* rb = game::RigidBody(car)) g_mo.vel = *reinterpret_cast<const game::Vec3*>(rb + game::kRbVelocity);
}
// The car at g_mo's pose and velocity: car position / heading (0x5FBD60, as DriveSceneCop), the physics body (+0x20,
// as UpdateBreakers' push-out) and the car body (+0xB0 position, +0xC0 velocity).
void PutCar(void* car) {
    const game::Vec3 p = g_mo.pos;
    const int angle = reinterpret_cast<int(__cdecl*)(float, float)>(game::kHeadingAngle)(g_mo.fwd.x, g_mo.fwd.y);
    reinterpret_cast<void(__thiscall*)(void*, const game::Vec3*, int, int, int)>(0x5FBD60)(car, &p, 0, angle, 0);
    if (BYTE* rb = game::RigidBody(car)) {
        float* pos = reinterpret_cast<float*>(rb + 0x20);
        float* vel = reinterpret_cast<float*>(rb + game::kRbVelocity);
        float* mom = reinterpret_cast<float*>(rb + game::kRbMomentum);
        const float im = *reinterpret_cast<float*>(rb + game::kRbInvMass);
        const float v[3] = {g_mo.vel.x, g_mo.vel.y, g_mo.vel.z}, pp[3] = {p.x, p.y, p.z};
        for (int c = 0; c < 3; ++c) { pos[c] = pp[c]; vel[c] = v[c]; if (im > 1e-6f) mom[c] = v[c] / im; }
    }
    if (BYTE* body = game::ReadAt<BYTE*>(car, game::kCarBody)) {
        *reinterpret_cast<game::Vec3*>(body + 0xB0) = p;
        *reinterpret_cast<game::Vec3*>(body + 0xC0) = g_mo.vel;
    }
}
}  // namespace

bool MomentStart(const char* scene, const game::Vec3& at, float headingDeg) {
    if (g_mo.phase || Active() || NativeBusy()) { Log("NF11 moment scene %s: refused (scene player busy)", scene); return false; }
    bool known = false;
    for (const char* n : kMoments) if (!strcmp(n, scene)) known = true;
    if (!known || !RegisterScenes()) { Log("NF11 moment scene %s: not registered", scene); return false; }
    char file[64];
    sprintf_s(file, "NIS\\Scene_%s_BundleB.bun", scene);
    if (GetFileAttributesA(file) == INVALID_FILE_ATTRIBUTES) { Log("NF11 moment scene: %s not installed", file); return false; }
    if (!RegisterCamera(scene)) return false;
    g_mo = Moment{};
    g_mo.name = scene; g_mo.at = at; g_mo.heading = headingDeg; g_mo.hash = Hash(scene); g_mo.since = GetTickCount();
    if (!Load(g_mo.hash)) { Log("NF11 moment scene %s: U2's loader did not take it", scene); g_mo = Moment{}; return false; }
    g_mo.phase = 1;
    Log("NF11 moment scene %s loading", scene);
    return true;
}

bool MomentActive() { return g_mo.phase == 1 || g_mo.phase == 2; }   // 3 = released, only observed
bool MomentAiDriving() { return g_mo.phase == 2 && g_mo.aiDrive; }
void MomentRequestEnd() { if (g_mo.phase == 2) g_mo.endRequested = true; }

// The call 0x439240 -> 0x4309D0 (thiscall: the scene, slot index, the slot's car animation; ret 8) at 0x4392C5: U2's
// per-frame pose of a scene-bound car (first frame placed at the track start by 0x5FBD60, then sim mode 5 and
// 0x5A40A0 each frame; driver type 0). Skipped for the player's car while MW's AI drives it in a moment (MW never
// animates the car in a moment, see above); the slot stays bound for U2's own end.
void __fastcall SceneCarDriveHook(void* scene, void*, int slot, void* anim) {
    void* car = nullptr;
    __try {
        const int idx = *reinterpret_cast<const int*>(0x827BA8 + 0x14 * slot);
        BYTE* list = game::Read<BYTE*>(0x890080);
        if (list && idx >= 0) car = *reinterpret_cast<void**>(list + carpool::WorldCarsOffset() + idx * 4);
    } __except (EXCEPTION_EXECUTE_HANDLER) { car = nullptr; }
    if (g_mo.phase == 2 && g_mo.aiDrive && car && car == game::PlayerCar()) { ++g_mo.skipped; return; }
    reinterpret_cast<void(__thiscall*)(void*, int, void*)>(g_origSceneCarDrive)(scene, slot, anim);
}
unsigned long* SceneCarDriveOriginal() { return &g_origSceneCarDrive; }

// B114 (GitHub issue 5): in a race U2's scene build binds every car with a grid slot (0x432860) to its scene slots
// 0x827BA8 + 0x14 x i, 0x435F40 takes them all out of the race (driver type 0, sim mode 5, body off) and the end 0x437A00
// puts them back (0x5F6D50, then 0x5EF090 for the AI racers): the opponents stood still or jumped along the route for
// each shot. MW's moment turns only the player's car over (EBecomeAICar 0x640120), the others race on. So during a
// moment only slot 0 (the player, 0x4307F0(0, 1)) stays bound, and 0x5EF090 runs for the human players' cars only
// (world +0x14 = their count, +0x18 = the end of the AI racers).
// -dbscenebindall (hidden tests): the old behaviour, to compare.
DWORD g_origSceneBind = 0x4328B0, g_origSceneEndRoutes = 0x5EF090;
bool SceneBindAll() { static const bool on = strstr(GetCommandLineA(), "-dbscenebindall") != nullptr; return on; }
void __fastcall SceneBindHook(void* scene) {
    reinterpret_cast<void(__fastcall*)(void*)>(g_origSceneBind)(scene);
    if (g_mo.phase != 1 || SceneBindAll()) return;   // phase 1: MomentTick's build
    int freed = 0;
    for (int i = 1; i < 8; ++i) {
        int* slot = reinterpret_cast<int*>(0x827BA8 + 0x14 * i);
        if (*slot >= 0) { *slot = -1; ++freed; }
    }
    if (freed) Log("NF11 moment scene: %d other racers left out of the scene (B114)", freed);
}
unsigned long* SceneBindOriginal() { return &g_origSceneBind; }
void __fastcall SceneEndRoutesHook(void* self) {
    int* end = nullptr;
    int was = 0;
    if (g_mo.phase == 2 && !SceneBindAll())
        if (BYTE* world = game::Read<BYTE*>(0x890080)) {
            end = reinterpret_cast<int*>(world + 0x18);
            was = *end;
            *end = *reinterpret_cast<int*>(world + 0x14);
        }
    reinterpret_cast<void(__fastcall*)(void*)>(g_origSceneEndRoutes)(self);
    if (end) *end = was;
}
unsigned long* SceneEndRoutesOriginal() { return &g_origSceneEndRoutes; }

// Race gaps for the log: each AI racer's race distance (car +0x8FC) less the player's, with its driver type.
void LogRaceGaps(const char* when) {
    if (!game::Read<BYTE>(0x88F2BE)) return;   // no race with route distances
    BYTE* world = game::Read<BYTE*>(0x890080);
    void* me = game::PlayerCar();
    if (!world || !me) return;
    char line[256] = "";
    const float mine = game::ReadAt<float>(me, 0x8FC);
    for (int i = *reinterpret_cast<int*>(world + 0x14), n = 0; i < *reinterpret_cast<int*>(world + 0x18) && n < 7; ++i, ++n) {
        void* car = *reinterpret_cast<void**>(world + carpool::WorldCarsOffset() + i * 4);
        if (!car) continue;
        const game::Vec3 d = game::CarPos(car) - game::CarPos(me);
        char one[64];
        sprintf_s(one, " [%+.0f m along, %.0f m away, driver %d]", game::ReadAt<float>(car, 0x8FC) - mine,
                  sqrtf(d.x * d.x + d.y * d.y), game::CarDriverType(car));
        strcat_s(line, one);
    }
    Log("NF11 moment race gaps (%s): player at %.0f m;%s", when, mine, line);
}

void MomentTick() {
    if (!g_mo.phase) return;
    __try {
        if (game::Read<int>(game::kGameFlowManager) != 6 || !game::PlayerCar()) {
            if (g_mo.aiDrive) pursuit::MomentAiEnd("left gameplay");
            g_mo = Moment{};
            return;
        }
        if (g_mo.phase == 1) {
            if (game::Read<BYTE>(kSceneLoading)) { if (!CallService()) { End(0); g_mo = Moment{}; } return; }
            const int scene = FindLoaded(g_mo.hash);
            if (!scene) {
                if (GetTickCount() - g_mo.since > 5000) { Log("NF11 moment scene %s: not loaded after 5 s", g_mo.name); End(0); g_mo = Moment{}; }
                return;
            }
            void* car = game::PlayerCar();
            LogRaceGaps("shot starts");
            SaveCar(car);   // MW leaves the car where it is: U2's build moves it to the car track's start and stops it
            const int mode = game::ReadAt<int>(car, game::kCarSimMode);
            const int inst = reinterpret_cast<int(__thiscall*)(void*, int, int, int, int)>(0x43B240)(Player(), scene, 0, 0, 0);
            BYTE* sc = inst ? SceneInstance(inst) : nullptr;
            if (!sc) { Log("NF11 moment scene %s: build failed", g_mo.name); End(0); g_mo = Moment{}; return; }
            MomentRoot(sc);
            reinterpret_cast<void(__thiscall*)(void*, int)>(0x43AA40)(Player(), inst);
            if (void* director = game::Read<void*>(0x8900B4))
                reinterpret_cast<void(__thiscall*)(void*, int, char)>(0x5F1FD0)(director, 0x12, 0);
            // CAnimMomentScene's length: MW's camera track length. U2's scene tick 0x43ABC0 ends the scene at +0x30 (end
            // of play) and the record's end is +0x34; both 3.0 s from the converted record, raised to MW's length.
            g_mo.len = MomentCameraLength(g_mo.name);
            float* endPlay = reinterpret_cast<float*>(sc + 0x30);
            float* endScene = reinterpret_cast<float*>(sc + 0x34);
            const float u2Len = *endPlay;
            if (*endPlay < g_mo.len) *endPlay = g_mo.len;
            if (*endScene < g_mo.len) *endScene = g_mo.len;
            // EBecomeAICar's EEnableAIPhysics (0x638040): the player's chassis is overridden by MW's AI chassis
            // (SuspensionSimple, string 0x89169C) while the AI drives. U2 stand-in: U2's AI-car simulator, sim mode 3
            // (MeloMvr, as the cops); the build left the car in mode 5 (0x435F40).
            g_mo.skipped = 0;
            // U2's SetSimMode turns mode 3 into the lane follower (4, no rigid body: the AI can't drive it) unless car+0x5C0
            // (in loaded collision) is set. The scene build moved the car to the car track's start and the player's PhysMov
            // never refreshed the flag (live33 2026-11-20: mode 5 -> 3 came out 4, "moment AI: not started ... body 0", the
            // car stood still for the whole shot; the hidden test car had it set from its earlier mode 3). So: car back at
            // its own pose, the collision section looked up again (Car::UpdateTrackSection 0x5F6CD0, as for units), then mode 3.
            PutCar(car);
            reinterpret_cast<void(__fastcall*)(void*)>(game::kUpdateTrackSection)(car);
            const int inColl = game::ReadAt<BYTE>(car, game::kCarPhysicsAllowed);
            if (game::ReadAt<int>(car, game::kCarSimMode) != game::SIM_PHYSICS)
                reinterpret_cast<void(__thiscall*)(void*, int)>(game::kSetSimMode)(car, game::SIM_PHYSICS);
            if (game::ReadAt<int>(car, game::kCarSimMode) != game::SIM_PHYSICS)
                Log("NF11 moment scene: car not in physics after the switch (sim mode %d, in collision %d)",
                    game::ReadAt<int>(car, game::kCarSimMode), inColl);
            PutCar(car);
            g_mo.inst = inst; g_mo.phase = 2;
            // aiDrive only once MW's AI really drives: a failed start left the car with neither the scene's pose nor a
            // driver (review 2026-11-20, the live33 freeze). Then the moment ends at once through its normal release, the
            // car handed back to the player at its pose (U2 adaptation: MW has no such case).
            g_mo.aiDrive = pursuit::MomentAiBegin();
            if (!g_mo.aiDrive) {
                g_mo.endRequested = true;
                Log("NF11 moment scene %s: MW's AI not started, moment released at once", g_mo.name);
            }
            Log("NF11 moment scene %s playing after %u ms: MW camera track %.3f s (U2 record %.2f s), car kept at %.1f %.1f %.1f "
                "%.0f km/h, sim mode %d -> %d, driver type %d", g_mo.name, GetTickCount() - g_mo.since, g_mo.len, u2Len,
                g_mo.pos.x, g_mo.pos.y, g_mo.pos.z, sqrtf(g_mo.vel.x * g_mo.vel.x + g_mo.vel.y * g_mo.vel.y) * 3.6f, mode,
                game::ReadAt<int>(car, game::kCarSimMode), game::CarDriverType(car));
            return;
        }
        BYTE* sc = SceneInstance(g_mo.inst);
        const float t = sc ? *reinterpret_cast<float*>(sc + 0x2C) : 0.0f;
        void* car = game::PlayerCar();
        const game::Vec3 cp = game::CarPos(car);
        if (g_mo.phase == 3) {   // after the release: logged for 2 s
            if (++g_mo.released % 30 == 0)
                Log("NF11 moment scene: released +%d frames, car %.1f %.1f %.1f sim mode %d driver type %d", g_mo.released, cp.x,
                    cp.y, cp.z, game::ReadAt<int>(car, game::kCarSimMode), game::CarDriverType(car));
            if (g_mo.released >= 120) { LogRaceGaps("120 frames later"); g_mo = Moment{}; }
            return;
        }
        // MW NISActivity::UpdatePlaying: the moment runs until its camera track's length; only the Speedbreaker key ends
        // it sooner (NF14, user 2026-10-31). (Until L32 2026-11-19 a world ray ahead of the car's scene path released it
        // early before walls, B57: the scene drove the car then.)
        if (sc && t < g_mo.len && !g_mo.endRequested) {
            memcpy(sc + 0x60, g_mo.root, sizeof(g_mo.root));
            static DWORD lastLog = 0;
            if (GetTickCount() - lastLog > 500) {
                lastLog = GetTickCount();
                Log("NF11 moment scene: t %.2f car %.1f %.1f %.1f sim mode %d driver type %d (scene drive skipped %d)", t, cp.x,
                    cp.y, cp.z, game::ReadAt<int>(car, game::kCarSimMode), game::CarDriverType(car), g_mo.skipped);
            }
            return;
        }
        if (g_mo.endRequested) Log("NF11 moment scene %s: ended early at t %.2f (%s)", g_mo.name, t, g_mo.aiDrive ? "Speedbreaker key" : "no AI");
        Log("NF11 moment scene %s ended at %.2f s (MW camera track %.3f s), car %.1f %.1f %.1f sim mode %d", g_mo.name, t,
            g_mo.len, cp.x, cp.y, cp.z, game::ReadAt<int>(car, game::kCarSimMode));
        // NISActivity::Release -> EBecomePlayerCar. U2's scene tick usually got there first: at end of play (+0x30) it ends
        // the scene itself (0x437A00 -> 0x5F6D50 on the bound car: driver type 1, the controller, the player's simulator
        // 0x5F4400, input on). If it hasn't (driver type still the build's 0: Speedbreaker key), the car goes back into
        // the state U2's scene drive keeps a bound car in (sim mode 5: 0x4309D0 / 0x435F40) so End's restore runs as in
        // the scene-driven version. Pose and velocity are put back after.
        SaveCar(car);
        g_mo.aiDrive = false;
        pursuit::MomentAiEnd(g_mo.endRequested ? "Speedbreaker key" : "camera track length");
        const bool restored = game::CarDriverType(car) != 0;
        Log("NF11 moment scene: %s", restored ? "U2's scene end already handed the car back" : "car handed back through U2's scene end");
        if (!restored && game::ReadAt<int>(car, game::kCarSimMode) != 5 && game::ReadAt<void*>(car, 0x5CC))
            reinterpret_cast<void(__thiscall*)(void*, int)>(game::kSetSimMode)(car, 5);
        End(g_mo.inst);
        PutCar(car);
        Log("NF11 moment scene: car released at %.1f %.1f %.1f, %.0f km/h, sim mode %d, driver type %d", g_mo.pos.x, g_mo.pos.y,
            g_mo.pos.z, sqrtf(g_mo.vel.x * g_mo.vel.x + g_mo.vel.y * g_mo.vel.y) * 3.6f, game::ReadAt<int>(car, game::kCarSimMode),
            game::CarDriverType(car));
        LogRaceGaps("shot ends");
        g_mo.phase = 3; g_mo.released = 0;
    } __except (Filter(GetExceptionInformation(), "moment")) {
        if (g_mo.aiDrive) pursuit::MomentAiEnd("exception");
        g_mo = Moment{};
    }
}

void Cancel(const char* reason) {
    if (Active()) g_reason = reason;
    ReleaseHold();
    if (Active() || g_cop) End(g_inst);
    g_inst = 0; g_state = State::Idle;
    // End is exception-guarded: stale world data must never retain an actor into the next world.
    g_cop = nullptr; g_copIndex = -1; g_copAnimReady = false;
}

}  // namespace arrest
