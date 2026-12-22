// NFSU2 Pursuit Mod - game interface for Need for Speed Underground 2 v1.2 (SPEED2.EXE, 4,800,512 bytes).
// Every address below was found by static analysis of that executable; see NOTES.md for how.
#pragma once
#include <windows.h>
#include <math.h>

namespace game {

// ---- Globals -------------------------------------------------------------------------------
constexpr DWORD kGameFlowManager = 0x8654A4;  // int: 3 = frontend, 4/5 = loading, 6 = in game
constexpr DWORD kPlayersByNumber = 0x8900AC;  // Player*[]; Player+4 = Car*
constexpr DWORD kCarTable        = 0x89CCF8;  // Car*[22], filled by CarManager rebuild (0x5F0D20); moved by carpool.cpp
constexpr int   kMaxCars         = 64;        // the car pool's limit (U2's own: 22; P7: 32 -> 64)
// The car table in use: carpool.cpp moves it to a 32-entry array when the car pool is on.
extern void** g_carTable;
// Non-zero freezes the simulation (the frame loop at 0x5813xx steps with dt 0 while it is set; U2's pause uses it).
constexpr DWORD kGamePaused     = 0x890084;
constexpr DWORD kSimTicks        = 0x86518C;  // int: simulation clock, 4000 ticks per second, frozen while paused
constexpr DWORD kRaceType        = 0x89E7B0;  // int: 0 = career free roam, 7 = outrun, 8 = quick race free run, others = races
constexpr DWORD kCareerCash      = 0x85AD40 + 0x7134;  // int: PlayerCareerState::mCash
// AudioSettings (0x83AA28, BSS): Master Volume first, float 0..1 in 0.05 steps, written by the options slider 0x49A720
// (vtable 0x7918F8, state 0 of the audio options builder 0x4B6E60) and handed to the audio manager by 0x469050.
constexpr DWORD kMasterVolume    = 0x83AA28;
constexpr DWORD kD3DDevice       = 0x870974;  // IDirect3DDevice9*
constexpr DWORD kU2DepthSurface  = 0x870854;  // IDirect3DSurface9*: the device's depth surface (0x5BA780)
constexpr DWORD kGameHwnd        = 0x870990;  // HWND
constexpr DWORD kGoalSlotPool    = 0x81CB70;  // SlotPool* used for AIGoal objects
constexpr DWORD kCarTypeTable    = 0x8A1CCC;  // CarTypeInfo* (GlobalB chunk 0x34600), 0x890 bytes each, name first
constexpr int   kCarTypeStride   = 0x890;
constexpr int   kCarTypeMaxInstances     = 0x854;  // BYTE[5], traffic contexts
constexpr int   kCarTypeWantToKeepLoaded = 0x859;  // BYTE[5]
constexpr DWORD kParkCarCallSite = 0x40C002;      // call 0x5F6E20 (Car::Park) in the traffic recycler 0x40BFB0
constexpr int   kCarAIDriving = 0x550;            // BYTE: traffic driver active (cleared by a hard hit and by Park)
constexpr int   kCarBody = 0x3C;                  // physics body: matrix rows +0x70/+0x80/+0x90, position +0xB0, velocity +0xC0
// The body above is a per-frame copy (SPEED2.EXE 0x593210) of the car's rigid body, [[car+0x34]+0x20], whose
// integrated state (0x5A80F0) is position +0x20, orientation rows +0x30/+0x40/+0x50, momentum +0x70 and angular
// momentum +0x80; velocity +0xA0 = momentum x inverse mass +0x168 (0x59C5F0).
constexpr int   kCarPhysics = 0x34;
// Car::SetSimMode(mode) (thiscall, 0x5F46A0) swaps the simulator at car+0x34: 1 PhysMov 0x5B5CC0 (Engine, separate Wheel objects:
// a human player, 0x5F4400), 3 MeloMvr 0x5B6D00 rigid body (pool at [0x86B300], tyre pass 0x5A38E0: units, AI, the hidden test car
// only under -melomvr), 4 the spline lane follower (0x59EC80) that ordinary traffic uses, 5 NISMvr 0x5B6FC0 (scenes, tyre pass 0x5AB540).
// Modes other than 0/4 are refused unless car+0x5C0 is set (the car stands in loaded collision).
constexpr DWORD kSetSimMode = 0x5F46A0;
// Car::SetDriverType(type) (thiscall, 0x5EBA30) replaces the driver at car+0x2C (type at +0x24): 3 is the AI racer
// driver Player::AutoPilotOn (0x5FAE20) hands the player's car to, 4 U2's traffic driver.
constexpr DWORD kSetDriverType = 0x5EBA30;
constexpr DWORD kCarUnpark = 0x5F6D50;   // fastcall(car): the recycler's un-park (driver by class, sim mode, body re-enabled)
// stdcall(car): U2's traffic hide (body disabled, sim mode 0, driver +0x77D hidden / +0x77C respawn wanted; driver type
// kept), which U2's traffic respawner 0x42F910 brings back. Car::Park 0x5F6E20 is for racers only (recycler 0x40BFB0
// walks the racer range): on a traffic car its driver-type-0 stub crashed that respawner (0x417BB0 vt+0x68).
constexpr DWORD kTrafficHide = 0x409960;
// Views (eViews, 0x832DE0, stride 0x70): view 1 (the player's) active flag and camera pointer (MW: 0x919658, 0x919690).
// Camera (MW 0x40B0D0 / 0x40B140): position +0x40, forward +0x50.
constexpr DWORD kView1Active = 0x832E58;
constexpr DWORD kView1Camera = 0x832E90;
// eViews[1] +0: its platform info (MW eViewPlatInfo): view matrix +0x00, projection +0x40, view x projection +0x80,
// D3D row-vector matrices as U2 renders with them (camera y down, projection y scale negative, far at infinity, near
// 0.5; the projection carries WidescreenFix's field of view). Read 2026-10-31 (NF11): 0x8734A0.
constexpr DWORD kView1PlatInfo = 0x832E50;
constexpr int   DRIVER_AI_RACER = 3, DRIVER_TRAFFIC = 4;
// Car::PlaceOnRoad (thiscall 0x5FBED0, 8 stack args): puts a car on a road node and resets it there (Car::Reset
// 0x5F52C0). U2's traffic teleporter (0x409770) and other systems move cars with it; its prologue is 6 whole bytes.
constexpr DWORD kPlaceOnRoad = 0x5FBED0;
// Car::Reset (thiscall 0x5F52C0; const float* pos, float speed, short heading): how PlaceOnRoad moves a car. It drops the
// simulator (sim mode 0), sets position/heading/wheel spin, sets the car on the ground (0x5F5010) and restores the previous
// sim mode, so the rigid body is built afresh at the new spot. Heading from a direction: cdecl 0x43E6D0(x, y) (0x10000/turn).
constexpr DWORD kCarReset = 0x5F52C0;
constexpr DWORD kHeadingAngle = 0x43E6D0;
constexpr int   kCarSimMode = 0x28, kCarPhysicsAllowed = 0x5C0;
constexpr DWORD kPhysicsPool = 0x86B300;
constexpr int   SIM_FROZEN = 0;        // placeholder simulator (vtable 0x7A5BB0): the car is out of play and not drawn
// Car::UpdateTrackSection (fastcall 0x5F6CD0): looks up the collision section under car+0x60 (+0x5CC) and sets +0x5C0.
constexpr DWORD kUpdateTrackSection = 0x5F6CD0;
constexpr int   SIM_PHYSICS = 3, SIM_LANE = 4;
// EA Trax: the jukebox player [0x82B974] streams the licensed song on handle +0x17C; the audio library's
// pause call (cdecl 0x739030, handle, pause) is what U2's own pause menu uses (music manager, 0x482350).
constexpr DWORD kTraxPlayer = 0x82B974;
constexpr int   kTraxStream = 0x17C;
constexpr DWORD kPauseStream = 0x739030;
constexpr DWORD kRigidBodyVtable = 0x7A20C4;
constexpr int   kRbMatrix = 0x30, kRbMomentum = 0x70, kRbAngMomentum = 0x80, kRbVelocity = 0xA0, kRbInvMass = 0x168;
constexpr int   kCarCrashed = 0x998;              // BYTE: traffic "crashed" stop state
constexpr int   kCarCrashTime = 0x974;            // int sim ticks when the crash stop started (0 = none)
constexpr DWORD kAssignTrafficCallSite = 0x57F996;  // call 0x412BE0 (thiscall streamer, int context)
constexpr DWORD kEventCars        = 0x89E7A0;  // +0x70: car slots of the current event
constexpr DWORD kEventCarCount    = 0x89E814;
constexpr int   kEventCarStride   = 0x940;
constexpr int   kCarTypeUsage     = 0x844;     // int: 2 = traffic
constexpr DWORD kTrafficStreamer  = 0x81E810;  // int loadedCount; +0x900 list of candidate models; +0x908 wanted count
constexpr DWORD kCarStreamPool    = 0x8A3288;  // streaming pool the traffic models load into
constexpr DWORD kStreamPoolLoad   = 0x63BC70;  // __thiscall(pool, int* typeIndex, 0, 0) -> handle
constexpr DWORD kStreamPoolFlush  = 0x63BCD0;  // __thiscall(pool, 0, 0)
constexpr DWORD kStreamPoolUnload = 0x63AE00;  // __thiscall(pool, handle)
constexpr DWORD kPickSkin         = 0x61BC20;  // __thiscall(CarTypeInfo*, int* seed) -> skin number
constexpr DWORD kRandom           = 0x43C1C0;  // __cdecl(int range)
constexpr DWORD kRandomContext    = 0x890080;  // optional RNG object
constexpr DWORD kRandomFrom       = 0x5EA4E0;  // __thiscall(rng, int range)

// ---- Hook site -----------------------------------------------------------------------------
// Main loop: "call 0x4022C0" (an empty function). ExtraOptions already takes the call at 0x581470,
// so we take its twin right after it.
constexpr DWORD kMainLoopCallSite = 0x581475;

// ---- Car layout ----------------------------------------------------------------------------
// Car+0x08 short  index into kCarTable
// Car+0x14 ptr    -> info, info+4 = class (1 human, 2 racer, 3 traffic)
// Car+0x24 int    driver type (1 human, 2/3/4 AI kinds; the game only gives chase goals to 2, 3, 4)
// Car+0x2C ptr    AIDriver*
// Car+0x60 float3 world position (z up). z == -123456 means the car is parked off-world.
constexpr float kOffWorldZ = -123456.0f;

// AIDriver+0x04 Car* owner, AIDriver+0x6FC AIGoal* current goal (goal+0x14 = goal type)
enum GoalType {
    GOAL_WIN_ROAD_RACE = 1, GOAL_WIN_DRAG_RACE = 2, GOAL_STEER_DRAG = 3, GOAL_ROLLING_START = 4,
    GOAL_CHASE_CAR = 5, GOAL_FLEE_CAR = 6, GOAL_TRAFFIC = 7, GOAL_AMBIENT_TRAFFIC = 8,
    GOAL_OFFSET_PURSUIT = 9, GOAL_ROLLING_ROADBLOCK = 10, GOAL_PARK = 11,
};

struct Vec3 { float x, y, z; };

inline Vec3 operator-(Vec3 a, Vec3 b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
inline Vec3 operator+(Vec3 a, Vec3 b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
inline Vec3 operator*(Vec3 a, float s) { return {a.x * s, a.y * s, a.z * s}; }
inline float Len2D(Vec3 a) { return sqrtf(a.x * a.x + a.y * a.y); }
inline float Dot2D(Vec3 a, Vec3 b) { return a.x * b.x + a.y * b.y; }
inline float Dot(Vec3 a, Vec3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
inline float Len(Vec3 a) { return sqrtf(Dot(a, a)); }

// ---- Raw accessors (callers guard them with SEH) -------------------------------------------
template <class T> inline T Read(DWORD addr) { return *reinterpret_cast<T*>(addr); }
template <class T> inline T ReadAt(const void* base, int off) {
    return *reinterpret_cast<const T*>(reinterpret_cast<const BYTE*>(base) + off);
}
// U2 adaptation (B54): the mod's MW streams play on their own waveOut handles, outside U2's mixer, so each one scales
// its samples by this (linear, like the stored setting; U2's internal curve was not traced). 0 before settings load.
// U2's HUD element mask (0x600090, 64 bits), stored on the player at +0x258/+0x25C by 0x600590 (each Player update,
// 0x6005F0) before it shows/hides the elements (0x4CA090). 0 = U2 hides its whole HUD (player states 1/6/7, NIS,
// FE overlays 0x5012C0/0x5012D0, [0x82A3A4] > 0). No player: true.
inline bool NativeHudShown() {
    const BYTE* p = Read<const BYTE*>(kPlayersByNumber);
    return !p || (ReadAt<DWORD>(p, 0x258) | ReadAt<DWORD>(p, 0x25C)) != 0;
}
inline float MasterVolume() { float v = Read<float>(kMasterVolume); return v > 0 ? (v < 1 ? v : 1.0f) : 0.0f; }

inline void*  PlayerCar() { DWORD p = Read<DWORD>(kPlayersByNumber); return p ? ReadAt<void*>((void*)p, 4) : nullptr; }
inline void*  CarAt(int i) { return i < 22 || g_carTable != reinterpret_cast<void**>(kCarTable) ? g_carTable[i] : nullptr; }
inline int    CarClass(void* car) { void* info = ReadAt<void*>(car, 0x14); return info ? ReadAt<int>(info, 4) : 0; }
inline int    CarDriverType(void* car) { return ReadAt<int>(car, 0x24); }
inline void*  CarAI(void* car) { return ReadAt<void*>(car, 0x2C); }
inline BYTE*  RigidBody(void* car) {
    __try {   // traffic far from the player holds other objects here
        BYTE* phys = ReadAt<BYTE*>(car, kCarPhysics);
        BYTE* rb = phys ? *reinterpret_cast<BYTE**>(phys + 0x20) : nullptr;
        return rb && *reinterpret_cast<DWORD*>(rb) == kRigidBodyVtable ? rb : nullptr;
    } __except (1) { return nullptr; }
}
// The rigid body's velocity (m/s, world frame). Position deltas per rendered frame are no velocity: U2's physics
// doesn't step every frame at high frame rates, so they swing between 0 and twice the speed (live test 6).
inline bool   BodyVelocity(void* car, Vec3* v) {
    BYTE* rb = RigidBody(car);
    if (!rb) return false;
    *v = *reinterpret_cast<const Vec3*>(rb + kRbVelocity);
    return true;
}
inline Vec3   CarPos(void* car) { return ReadAt<Vec3>(car, 0x60); }
inline bool   CarInWorld(void* car) { return fabsf(ReadAt<float>(car, 0x68) - kOffWorldZ) > 0.001f; }
inline void*  AIGoal(void* ai) { return ReadAt<void*>(ai, 0x6FC); }
inline int    AIGoalType(void* ai) { void* g = AIGoal(ai); return g ? ReadAt<int>(g, 0x14) : 0; }
inline double SimSeconds() { return Read<int>(kSimTicks) / 4000.0; }

// ---- Game functions ------------------------------------------------------------------------
using SetGoalChaseFn  = void(__thiscall*)(void* ai, void* targetCar);                                  // 0x4285A0
using SetGoalOffsetFn = void(__thiscall*)(void* ai, void* targetCar, float along, float side, float seconds); // 0x428630
using SetGoalTypeFn   = void(__thiscall*)(void* ai, int goalType);                                     // 0x42AA20
using DeleteGoalFn    = void(__thiscall*)(void* ai);                                                   // 0x402070
using RefreshActionFn = void(__thiscall*)(void* ai);                                                   // 0x428490
using PoolAllocFn     = void*(__cdecl*)(void* pool);                                                   // 0x440E50
using RollingRBCtorFn = void*(__thiscall*)(void* mem, float prio, void* targetCar, float ahead, float side); // 0x40DD90

inline const SetGoalChaseFn  SetGoalChase  = reinterpret_cast<SetGoalChaseFn>(0x4285A0);
inline const SetGoalOffsetFn SetGoalOffset = reinterpret_cast<SetGoalOffsetFn>(0x428630);
inline const SetGoalTypeFn   SetGoalType   = reinterpret_cast<SetGoalTypeFn>(0x42AA20);
inline const DeleteGoalFn    DeleteGoal    = reinterpret_cast<DeleteGoalFn>(0x402070);
inline const RefreshActionFn RefreshAction = reinterpret_cast<RefreshActionFn>(0x428490);
inline const PoolAllocFn     PoolAlloc     = reinterpret_cast<PoolAllocFn>(0x440E50);
inline const RollingRBCtorFn RollingRBCtor = reinterpret_cast<RollingRBCtorFn>(0x40DD90);

// Mirrors AIDriver::SetGoalChaseCar but builds an AIGoalRollingRoadblock (type 10), which the
// shipped game never assigns: the cop drives `ahead` metres in front of the target, `side` metres
// to the side, and brakes.
inline void SetGoalRollingRoadblock(void* ai, void* target, float ahead, float side) {
    DeleteGoal(ai);
    void* mem = PoolAlloc(Read<void*>(kGoalSlotPool));
    void* goal = mem ? RollingRBCtor(mem, -1.0f, target, ahead, side) : nullptr;
    *reinterpret_cast<void**>(reinterpret_cast<BYTE*>(ai) + 0x6FC) = goal;
    RefreshAction(ai);
}

// ---- Version check -------------------------------------------------------------------------
struct Signature { DWORD addr; const char* hex; const char* name; };
inline const Signature kSignatures[] = {
    {0x4285A0, "578bf98b87fc060000", "AIDriver::SetGoalChaseCar"},
    {0x428630, "5356578bf98bb7fc06", "AIDriver::SetGoalOffsetPursuit"},
    {0x42AA20, "578bf9e8", "AIDriver::SetGoal"},
    {0x402070, "568bf18b8efc060000", "AIDriver::DeleteGoal"},
    {0x428490, "568bf18b86e0060000", "AIDriver::RefreshAction"},
    {0x440E50, "8b4c2404e9", "SlotPool::Malloc"},
    {0x40DD90, "8b44240456508bf1", "AIGoalRollingRoadblock::AIGoalRollingRoadblock"},
    {0x5F0D20, "53568bf133db578b3e", "CarManager::RebuildCarTable"},
    {0x581475, "e8", "main loop call site"},  // only the opcode: another mod may have chained it already
    {0x57F996, "e84532e9ff", "traffic model assignment call"},
    {0x40C002, "e819ae1e00", "traffic recycler park call"},
    {0x5F46A0, "6aff68a29b7700", "Car::SetSimMode prologue"},
};

}  // namespace game
