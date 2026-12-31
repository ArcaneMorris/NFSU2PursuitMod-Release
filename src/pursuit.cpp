// Most Wanted pursuit system for NFSU2.
//
// Rules and numbers come from NFS Most Wanted itself: every heat level, cop roster, formation
// table, escalation curve and infraction fine is read out of MW's GLOBAL/attributes.bin
// (tools/gen_tables.py -> mw_tables.h). The behaviours MW hardcodes (5 s bust inside 15 m,
// 7 s lose-sight phase inside evadetimeout (P10), front/rear line of sight, collapse below
// CollapseSpeed, weighted formations after StaggerFormationTime, engagement pool + backup) are
// reproduced here as documented by the MW modding community.
//
// U2 has no police, so units are drawn from U2 traffic (and optionally free-roam racers) and
// driven through the cop AI goals EA left in U2's engine: ChaseCar, OffsetPursuit and
// RollingRoadblock.
#include "simtick.h"
#include "pursuit.h"
#include "config.h"
#include "game.h"
#include "mw_tables.h"
#include "mw_roadblocks.h"
#include "rbprops.h"
#include "mw_breakers.h"
#include "mw_breakermodels.h"
#include "mw_hidering.h"
#include "mw_copai.h"
#include "mw_formation.h"
#include "overlay.h"
#include "pursuitcam.h"
#include "photomode.h"
#include "siren.h"
#include "music.h"
#include "chatter.h"
#include "nativespeech.h"
#include "mwmix.h"
#include "mw_carspeech.h"
#include "carpool.h"
#include "mw_copcars.h"
#include "mw_rbreact.h"
#include "roads.h"
#include "worldray.h"
#include "wroad.h"
#include "watch.h"
#include "mwhud.h"
#include "customhud.h"
#include "mwfe.h"
#include "bgtest.h"
#include "arrest.h"
#include "testsession.h"
#include "introaudio.h"
#include "speedbreaker.h"
#include "breakerpieces.h"
#include "mwfx.h"
#include "lightbar.h"
#include "cue.h"
#include "u2hud.h"
#include "copdamage.h"
#include "mwchassis.h"
#include "mw_copdrivetrain.h"
#include "visualtreatment.h"
#include <stdio.h>
#include <stdarg.h>
#include <intrin.h>
#include <math.h>
#include <map>
#include <set>
#include <vector>
#include <string>
#include <algorithm>
#include <memory>

using namespace game;
using namespace overlay;

extern Config g_cfg;
extern char g_statsPath[MAX_PATH];
extern char g_dir[MAX_PATH];   // scripts (dllmain.cpp)
void Log(const char* fmt, ...);
void LogFlushDue();   // dllmain.cpp: the buffered log, flushed at most once a second

namespace {

// MW constants that live in code rather than in the attribute database.
constexpr float kBustTime = 5.0f;          // MW bust meter (AIPursuit +0x11C): busted above 5.0 (0x890DA4)
constexpr float kBustDistance = 15.0f;     // MW 0x890DAC: nearest unit (|dz| < 1.5 m, 0x890D44) for the meter to rise
constexpr float kLoseSightTime = 7.0f;     // MW [0x890858]: out of sight this long -> search mode (P10)
constexpr int kMaxCopsInWorld = 8;         // MW AICopManager +0x98: active cop vehicles at most (ctor 0x43C8B0)
constexpr float kSpawnMin = 150.0f, kSpawnMax = 400.0f;   // MW AICopManager +0x4C/+0x50 (0x8EB1A8/0x8EB1AC): camera distances

enum class Mode { Idle, Pursuit, Cooldown };
enum Formation { F_NONE = 0, F_PIT = 1, F_BOX_IN = 2, F_ROLLING_BLOCK = 3, F_FOLLOW = 4, F_HELI = 5, F_HERD = 6, F_STAGGER = 7 };
const char* kFormationNames[] = {"SPREAD", "PIT", "BOX IN", "ROLLING BLOCK", "FOLLOW", "HELI PURSUIT", "HERD", "STAGGER FOLLOW"};

struct Cop {
    void* car;
    bool sawLast = true; // sight state last logged
    Vec3 observedPlayer{}; // DB16 diagnostic sample, never used to steer the cop
    bool haveObservedPlayer = false;
    int unit;            // radio call sign
    const mw::CopType* kind = nullptr;   // its heat roster entry (MW vehicle type): kept when the heat changes
    bool fleeing = false;      // ordered off (AIGoalFleePursuit): driven away, no longer a pursuit unit
    mwai::V3 fleeGoal{};       // AIActionRace +0x68 while fleeing
    bool fleeGoalSet = false;
    // P13: IInput controls fNOS (EngineRacer::DoNos fires the bottle while set; mwchassis) and AIActionPursuitOffRoad's
    // mNOSCountDown (+0xB8, ctor -1) / mUserNOSLastTime (+0xBC)
    bool nosReq = false;
    float offNosCountDown = -1.0f;
    bool offUserNosLast = false;
    float raceNosTimer = 0.0f;   // AIActionRace mNOSTimer (+0xB8; ctor / BeginAction 0)
    float unseenFor = 99.0f;   // MW AIVehiclePursuit +0x798 (IPursuitAI vt+0x74): time since it last saw the suspect
    const char* typeName;
    int slot;
    float side, along;   // current offset order
    int origGoal;        // goal to restore when released
    int origDriver = -1; // driver type to restore when released (CopRacerAI)
    double lastOrder;
    float dist;
    float stalled;       // seconds spent (almost) stopped while chasing
    float facingAway;    // seconds spent driving away from the suspect
    int unstickTries;
    double lastTurn;     // when this unit was last turned around
    std::vector<roads::Point> path;   // route to the suspect over Bayview's roads (kinematic driver)
    std::shared_ptr<wroad::Nav> nav;  // MW WRoadNav (AIVehicle nav, vt+0x48) of the physics driver (§3b 12)
    std::shared_ptr<wroad::RoadTrack> roadTrack;   // AIVehicle +0x140 / +0x428 (0x442420): GetFutureRoad for Race's turn-around
    double pathTime;
    bool driving;        // the mod is moving this unit
    float speed, z;      // its speed (m/s) and smoothed height while driven
    float px, py, hx, hy;   // where the mod put the unit last frame and its heading (telemetry)
    bool bumped;         // collided since last frame: take the game's position and heading
    bool velSet;         // setVel holds the velocity the driver gave the rigid body last frame
    float setVel[2];
    float contact;       // seconds left in which a collision is left to U2's physics
    float pushed;        // metres the game moved the unit between frames (telemetry)
    float damage;        // 0..1, wrecked at 1
    float shock = 0.0f;  // MW DamageVehicle mShockTimer (0..1, IVehicle::InShock while > 0), see MwImpactDamage
    float tipped;        // seconds spent tipped over
    double playerHitAt;  // NF6 roadblock car: last collision with the player (MW causality for CheckUpright)
    double lastHit, lastLog, simSwitch;
    float noBody;        // seconds without a rigid body (not physically in the world)
    bool beltTrack = false; Vec3 beltFrom{}; double beltAt = 0;   // B77: window while U2's BeltMover (sim mode 4) carries it
    float fallen;        // seconds spent below the road surface (fell through the world)
    float regain;        // MW AIVehiclePursuit mVisibiltyTestTimer: CanSeeTarget every 0.25 s (see the sight loop)
    Vec3 lastPos;        // last frame's position (U2's traffic teleporter shows up as a jump)
    bool havePos;
    float behindFor;     // seconds out of sight and far behind the suspect
    double rejoinLog;    // B126: last RejoinRoad log line
    float mwStuckTime;   // MW AIActionGetUnstuck (0x4115C0): seconds into the current 3 s window, its start point,
    float mwStuckX, mwStuckY;   // the reversing time left, and last frame's gas
    float mwReverse, mwLastGas;
    float reverseTestTime = 0.0f;
    double reverseLog = -100.0;
    bool ramHolding = false; // B5/B42 editor: Codex; MW PullOver brake hold (0x428100)
    double pullOverLog = -100.0; // B5: throttled MW circle-target diagnostic
    double dbgTraceUntil = 0, dbgTraceNext = 0;   // test diagnostic: per-frame trace of a stalled unit
    float stepAcc = 0, heldFrac = 0, heldU = 0;   // MW's drive step (0x408690, DriveStep() = 1/60 s; MW 1/180): time owed, held outputs
    float pedal = 0;                              // gas/brake output after the brake-onset limit (task 1)
    float lastFrac = 0, lastU = 0;                // drive stats: the previous frame's outputs
    bool revGear = false;       // AIVehicle 0x415140: the gearbox in reverse (transmission vt+0x14)
    bool engaged = false;       // AIVehicle +0x77A (cop iface 0x4038E0 vt+0x88 / +0x8C): came within FullEngagementRadius
    float overlap;       // seconds spent overlapping the suspect with no impact (ghost telemetry)
    Vec3 bodyVel{};           // last frame's rigid body velocity (MW damage: the impulse U2's collision gave it)
    Vec3 bodyAngMom{};        // and angular momentum (collision reactions)
    bool haveBodyVel = false;
    float reactScale = 1.0f;  // MW collision reaction: the mass / inertia scale now applied to its rigid body
    void* reactBody = nullptr;   // ... on this rigid body, whose mass (+0x164) was then reactMass
    float reactMass = 0.0f;
    mwai::PursuitDriver mw;   // MW's pursuit steering and gas/brake controllers' state
    const char* dropWhy;      // set from a game hook: leaves the pursuit on the next update
    bool offRoad;             // MW's current action: AIActionPursuitOffRoad (else AIActionRace)
    mwai::SpeedHistory offHist;   // AIActionPursuitOffRoad: the suspect's speed record (+0x60) and speed ramp (+0xB0)
    float offRamp;
    float offThinkT = 0.0f, ramThinkT = 0.0f;   // the PursuitOffRoad / Ram speed ramps' think spans (L36, as L33's Race ramp)
    float vzMax = 0.0f, upMin = 1.0f;   // test diagnostic (B38 bounce): largest |vertical speed|, lowest body up.z since the last drive line
    bool mwSees;             // AIVehicle +0xA6: clear line to the suspect (set by DriveCop)
    double b23Log = 0;        // B23 telemetry rate limit
    bool mwSeesNav = true;    // IVehicleAI vt+0x4C: clear line to the navigation point (kept beyond 200 m)
    bool inFormation, inPosition;   // IPursuitAI +0x20 (on a formation slot) / within 4 m of it
    float slotB[2];           // the slot's second offset (IPursuitAI +0x30) and goal, for the goal phase
    int slotGoal;
    int goal = 0;             // its running formation goal (IPursuitAI vt+0x1C started it): mwai::GOAL_PIT/RAM/COLLAPSE
    float goalB[2] = {};      // the goal's offset B (side, along): the slot's, or the collapse ring's
    bool ramming = false;     // MW's current action is AIActionRam (the goals' first action)
    float ramRamp = 0.0f;     // AIActionRam's speed ramp (+0x64, begin 0x4135B0: the current speed)
    bool raceBegun;           // AIActionRace state: ramped speed (+0x58), last forward speed (+0x7C)
    bool roadblock = false;   // NF6: a roadblock car (g_rbCops: collisions and damage only; goal AIGoalStaticRoadBlock)
    bool support = false;     // NF8: a HeavySupport RAM vehicle (Rhino, IPursuit vt+0x4C), goal AIGoalHeadOnRam
    bool leader = false;      // NF10: with support: the LeaderSupport car (Cross), goal AIGoalPursuit
    double tiltLogAt = 0;     // B66 diagnostic: last tilted-Rhino log line
    bool headOnRam = false;   // its current action is AIActionHeadOnRam (priority 0.1 over Race; runs once begun)
    float thinkAcc = 0.0f, heldSeek[2] = {}, heldWant = 0.0f;   // actions held between thinks ([Pursuit] CopThinkInterval)
    bool thinkHeld = false, heldRamHold = false, heldUnstick = false;
    bool unstickFwd = false;      // MW SetReverseOverride (0x4086E0) found the car reversing: the override drives forward
    bool trafficAction = false;   // MW AIGoalPursuit's AIActionTraffic is the current action (search mode, DriveCop)
    float trafficWant = 0.0f;     // its wanted speed (0x411820)
    bool airFlag = false, airAction = false;   // MW AIActionAirborne +0x54 (no wheel on the ground) / it is the current action
    float airTime = 0.0f;                      // AIActionAirborne +0x58 (never reset after the ctor, as MW)
    float avWall = 0, avCars = 0, avEdge = 0;   // last avoidance pushes (|W|, |C|, |R|), telemetry
    float edgeL = -1, edgeR = -1;   // B67 telemetry: last road edge distances from the left / right edge (nav span: width = sum; -1 none)
    int edgeSrc = 0;                // 0 none, 1 navigator span (0x406B70), 2 route node fallback
    float dbgTl0 = -1, dbgTlAv = -1, dbgLim = -1;   // trace: PursuitOffRoad |travel| capped, after avoidance, turn limit
    float dbgSeek = -1;   // -gaslog THINK: PursuitOffRoad |seek| before the limiter
    float b67Ref = -1.0f; double b67RefAt = 0.0;     // B67 diagnostic: speed a second ago
    float b91Along = 0; double b91AlongAt = -1, b91BandAt = 0, b91Log = 0; int b91Band = 0;   // B91 diagnostic (-b91why)
    float b91Gas = -1, b91Brake = -1, b91Steer = 0;   // B91 diagnostic: the last controls sent (SetNavControls)
    float raceS, racePrevV;
    float raceAccF = 0.0f;    // B69: the ramp's measured acceleration, low-passed over 0.1 s (U2 frame jitter)
    double rampLog = 0; float rampPull = 0, rampRise = 0, rampTime = 0;   // L33 ramp diagnostic (per 1 s window)
    double pullTraceAt = -100; int pullTraceN = 0;                         // L33 pull-down trace (40 frames per 10 s)
    float raceThinkT = 0.0f, raceThinkV = 0.0f;                            // L33: the ramp's think span and speed at its start
    float bumpV[3] = {}; double bumpLog = 0;   // last frame's velocity / last bump log (B3 diagnostic)
    int sirenState = -1;           // MW AIVehiclePursuit +0x788 mSirenState (siren::Type, OFF -1), UpdateCopSiren
    bool sirenInit = false;        // +0x78C mSirenInit
    bool sirenTimers = false;      // mT_siren set (the AI's ctor / ResetInternals: here, its first siren update)
    double tSiren[3] = {0, 0, 0};  // +0x790 mT_siren
};

struct CarInfo {
    void* car = nullptr;
    Vec3 pos{}, heading{0, 1, 0};
    Vec3 vel{}, prevVel{};   // from movement: this frame's and the frame before
    float dist = 1e9f, speed = 0;
    int cls = 0, driverType = 0, goal = 0;
    bool inWorld = false, usable = false, patrol = false, cop = false;
    bool copModel = false;
    char model[24] = "";
};

struct Message { std::string text; DWORD color; double until; };

// ---- state ----
Mode g_mode = Mode::Idle;
bool g_traxPaused = false;   // EA Trax song paused by the mod (UpdateTrax)
double g_traxAsserted = 0;
bool g_moodMusic = false;        // this pursuit's music follows the mood (MusicInit accepted)
bool g_escapeMusicCut = false;   // an escape ended: stop the graph once its results close (CutEscapeMusic)
bool g_active = false, g_allowedHere = false, g_forced = false, g_debug = false, g_paused = false;
bool g_logTableSoon = false, g_logTableNow = false;
double g_now = 0, g_lastSim = -1;
bool g_hitchFrame = false;   // this frame's sim step was over 0.25 s (dt clamped)
DWORD g_lastAdvance = 0;
unsigned g_rng = 0x1234567;

Vec3 g_playerPos{}, g_lastPlayerPos{}, g_vel{}, g_heading{0, 1, 0};
Vec3 g_playerDv{};   // the player body's velocity change this frame (contact attribution)
float g_playerSlip = 0, g_playerAcc = 0;   // test trace: body forward vs travel (deg), acceleration along the body (m/s2)
float g_speed = 0;  // m/s
bool g_havePlayerSample = false;
void* g_playerCar = nullptr;

CarInfo g_cars[kMaxCars];
Vec3 g_carLastPos[kMaxCars];
void* g_carSeen[kMaxCars] = {};
bool g_carWasInWorld[kMaxCars] = {};
std::vector<void*> g_patrols;
std::map<void*, float> g_copOffscreen;   // IVehicle::GetOffscreenTime of cop cars (units, patrols, roadblock cars): TrafficInView
// MW's one vehicle pool for traffic and cops, U2 side: traffic-slot cars lent to the cop manager (car -> its traffic
// model, to give back), cars to hide into the pool next frame, and when a cop last needed a vehicle (0x426C10).
std::map<void*, int> g_lentTraffic;
std::vector<void*> g_lendNext;
double g_copsNeedAt = -100;
std::vector<Cop> g_cops;

int g_heat = 1;              // MW heat persists on the car between pursuits
std::vector<Cop> g_fleeingCops;   // units ordered off by the heat (DismissExcess), driving away
std::vector<Cop> g_stopShort;     // the units at a bust, braked until the arrest scene (MW AIGoalStopShort)
double g_stopShortAt = 0;
float g_heatFraction = 0;    // MW fractional car heat above g_heat, preserved between pursuits
float g_bustTimer = 0;       // MW bust meter AIPursuit +0x11C (0..kBustTime)
float g_sinceSeen = 99.0f;   // MW AIPursuit +0x168: shortest time since any unit saw the suspect
float g_loseSight = 0;       // 0..kLoseSightTime
Vec3 g_lastSeenPos{};       // MW AIPursuit +0x158 (IPursuit vt+0x38): the suspect where a unit last saw it
float g_meterLead = 0;       // MW AIPursuit +0x150: the busted/evade meter's lead-in (P10 part 2, MwMeterLead)
// MW IPursuit vt+0x1C (0x4338D0, +0xFC = AIPursuit +0x144 = 0x443BA0's this(+8) +0x13C): the evade meter. 0x443BA0, in
// search mode (+0x16C): unseen over 7 s ([0x890858]) -> (hiding-zone time + unseen) / EvadeTimeout, under 0.05
// ([0x890EA8]) -> 0.05, from 1.0 -> 1.0; seen within 7 s -> x 0.93 ([0x892FAC]) per update, not under 0.05; outside
// search mode 0. Read by the Strategy speech flow (P9, nativespeech).
float g_evadeMeter = 0;
float g_searchTimer = 0;     // MW AIPursuit +0x170 (P10): time since the last search-mode switch
bool g_forceStop = false;    // NF2: the suspect's car force-stopped after a bust (MW EForceCarStop)
bool g_engineCut = false, g_garageAfterBust = false;
double g_raceFailAt = 0;     // B120: when (0 = no bust waiting)
bool g_raceFailed = false;   // B120: busted in a race: the race is lost, the car stays stopped until it is restarted or left
int g_nf2GarageStage = 0;
bool g_engineProbe = false, g_engineProbeDone = false;
DWORD g_engineProbeAt = 0;
Vec3 g_engineProbePos{};
int g_engineProbeTicks = 0, g_engineRpmCuts = 0, g_engineTorqueCuts = 0;
double g_manualResetAt = -100.0;   // the player's last manual reset (ManualResetHook): MW's 2 s invulnerability
int g_nosCapped = 0;        // PursuitOffRoad updates with the suspect's NOS on (x0.2 acceleration), logged every 10 s
float g_engineProbeGas = 0;
DWORD g_origEngineTick = 0, g_origEngineTorque = 0;
BYTE* g_cutEngine = nullptr;

bool NF2EngineTest() { return bgtest::On() && strstr(GetCommandLineA(), "-nf2enginetest"); }
BYTE* PlayerEngine() {
    __try {
        return g_cutEngine && g_playerCar && Read<int>(kGameFlowManager) == 6 &&
            ReadAt<DWORD>(g_cutEngine, 0) == 0x7A235C &&
            ReadAt<BYTE*>(g_cutEngine, 0x1C) == static_cast<BYTE*>(g_playerCar) + 0x40 ? g_cutEngine : nullptr;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return nullptr; }
}
bool __fastcall CutThisEngine(void* engine) {
    __try {
        // U2 0x5B5CC0 passes car+0x40 to Engine ctor0x5AA5A0, stored at Engine+0x1C.
        // Car+0x34 is a mover wrapper, not that PhysMov; do not treat wrapper+0x48 as Engine*.
        const bool cut = g_engineCut && engine && g_playerCar && Read<int>(kGameFlowManager) == 6 &&
            ReadAt<BYTE*>(engine, 0x1C) == static_cast<BYTE*>(g_playerCar) + 0x40;
        if (cut) g_cutEngine = static_cast<BYTE*>(engine);
        return cut;
    }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

void __fastcall EngineTickCut(BYTE* engine) {
    if (!CutThisEngine(engine)) { reinterpret_cast<void(__fastcall*)(BYTE*)>(g_origEngineTick)(engine); return; }
    // NF2 U2 engine-off adaptation: MW 0x638850/0x68CFE0 supplies force-stop, not an ignition API.
    // Skip U2's 0x5AA760 idle-RPM clamp while busted; 0x594300 is gated separately so a new AI
    // driver cannot produce drive torque. Engine+0x14 is angular speed; +0x7C is external torque.
    *reinterpret_cast<float*>(engine + 0x14) = 0;
    *reinterpret_cast<float*>(engine + 0x7C) = 0;
    ++g_engineRpmCuts;
}

__declspec(naked) void EngineTorqueCut() {
    __asm {
        pushad
        call CutThisEngine
        test al, al
        popad
        jz nativeTorque
        inc g_engineTorqueCuts
        fldz
        ret
    nativeTorque:
        jmp dword ptr [g_origEngineTorque]
    }
}
bool g_startPending = false;   // B44: camera owns the world; chase announcement/recruitment await hand-back
void* g_startSpotter = nullptr;
int g_startInfraction = -1;
bool g_arrestPending = false, g_arrestShown = false;   // NF2: bust -> arrest scene -> results (see the frame tick)
mwhud::Results g_bustResults{};
// NF12 U2 adaptation: retain only the accepted selection while results precede native entry.
struct PendingShopEntry {
    bool active = false, mwResults = false;
    void* context = nullptr; void* shop = nullptr; void* player = nullptr;
    DWORD id = 0, at = 0;
};
PendingShopEntry g_pendingShop;
DWORD g_entryBlockedUntil = 0;
float g_cooldownLeft = 0, g_cooldownTotal = 1;
// NF13 hiding spots. MW AIPursuit +0x154 mHiddenZoneTime (AIPursuit.cpp, update 0x443BA0); AIPerpVehicle +0x79C
// mHiddenFromCars, +0x7A8 mHiddenZoneTimer, +0x7AC mHiddenZoneLatchTime, +0x7B0 mWasInZoneLastUpdate (AIVehicle.cpp).
float g_hiddenZoneTime = 0, g_hzTimer = 0, g_hzLatch = 0.05f;
bool g_hzWasIn = false, g_hidden = false;
struct HidingSpot { Vec3 pos; float radius; };
std::vector<HidingSpot> g_hidingSpots;
const std::vector<HidingSpot>& HidingSpots();
float g_spawnTimer = 0;      // MW IPursuit +0xCC (AIPursuit +0x114): the next unit may come once it is below 0
int g_allowanceTotal = 0;    // IPursuit +0x160: allowance total of the last next-unit pick (0x42BA50)
bool g_quickSpawnToggle = false;   // AIPursuit +0x180 (0x423DF0)
int g_spawned = 0;           // units that joined this pursuit (MW AIPursuit +0x148, this = +0x38)
// MW AIPursuit's engagement pool (P = the AIPursuit): +0x18C pool (FullEngagementCopCount), +0x190 backup trigger
// (NumCopsToTriggerBackup), +0x194 engaged units lost, +0x154 units engaged now, +0x260 backup state (1 = called; MW keeps
// its search / end states in the same field), +0x264 backup timer.
struct Engagement { int pool = 0, trigger = 0, lost = 0, engaged = 0, state = 0; float timer = 0; };
Engagement g_eng;
int g_formation = F_NONE;
double g_formationUntil = 0;
float g_goalBuild = 0.0f;    // MW AIPursuit +0xF4: time built up towards the formation's goal phase
float g_goalTime = -1.0f;    // +0xF8: time into the goal phase, -1 = none
bool g_collapsed = false;    // +0x100: the collapse ring is on (0x4410A0)
// MW AIPursuit::UpdateJerk (nfsmw AIPursuit.cpp:2824, run every pursuit task before UpdateFormation): a lag position
// follows the suspect at dt x 0.1, the lag distance and the suspect's speed are smoothed at dt x 0.1 / x 0.05; the
// suspect is a jerk once lagSpeed x 10 / lagDistance reaches 3 (circling or doubling back fast near one spot) and stops
// being one at 1.75 or under. Its readers: the collapse speed (125 km/h, UpdateFormation), Ram (PullOver aggression 1;
// TopSpeedMultiplier x1.2, AccelerationMultiplier x1.5, MAXIMUM_AI_SPEED x1.1), PursuitOffRoad (the same three) and
// Race (distant cop speed x1.1, TopSpeedMultiplier x1.2, AccelerationMultiplier x1.5). Ctor: lag (0, 0, 0), 1000, 0, off.
struct JerkState { Vec3 lagPos{}; float lagDist = 1000.0f, lagSpeed = 0.0f; bool on = false; } g_jerk;
int g_formationTurns = 0;               // AIPursuit +0xFC
int g_formationHeat = 0;                // AIPursuit +0xD8: the heat (ftol) the formation clock last saw (0 at the start)
mwai::FormationDef g_formationDef;      // AIPursuit +0xC8, built by 0x440330
double g_lastCollision = -10;
// MW AIPursuit +0xDC mTotalPursuitTime (IPursuit vt+0x18 GetPursuitDuration 0x4338C0, [+0xB4]): += dT only while the
// status isn't PS_COOL_DOWN (nfsmw AIPursuit.cpp:1650). Read by the 10 s bounty, MinimumSupportDelay (roadblocks,
// support), the HUD board's timer (0x6F13F0 -> board vt+0x1C) and the results' pursuit length.
float g_pursuitTime = 0;
// MW AIPursuit mMinDistanceToTarget (IPursuit vt+0x128 0x433C20, [+0x220]): the nearest unit (3-D) or, not hidden from
// cars, roadblock car (nfsmw AIPursuit.cpp:1797-1871); set each update (B85, the infraction gates' 25 m).
float g_minDistToTarget = 3.4e38f;
int g_civiHits = 0;          // towards a 911 call
double g_lastTrafficHit = -1.0;   // P1: MW AIPerpVehicle::LastTrafficHitTime (perp +0x64, vt+0x54 GetLastTrafficHitTime), -1 = none
float g_911Left = 0;         // MW perp +0x68: a 911 call's time left (Lifetime911), patrols that see the player engage
float g_lockout = 0;         // B117: MW ICopMgr +0x58 (0x430D20, vt+0x38): seconds without police left (LockoutCops)
bool g_911Req = false;       // B26: the 911 requirement met (MW SoundAI +0x14C >= NumCiviHitsFor911), until the report is said
double g_lastCiviHit = -1000;
int g_nearMisses = 0;
double g_nearMissCooldown = 0;
float g_destroyBonusLeft = 0;  // MW DestroyCopBonusTime window for the next wreck's multiplier
int g_destroyMultiplier = 1;   // 1..3
struct Wreck { void* car; Vec3 pos; float destroyedFor = 0; double lastLog = 0; bool engaged = false; float shock = 0; };   // engaged: NF4 minimap (the unit's Cop::engaged)   // pos: last frame's position (a jump means U2 recycled the car)
std::vector<Wreck> g_wrecks;   // destroyed units: out of the pursuit and never recruited again; destroyedFor = vehicle vt+0x60
// NF6: MW AIRoadBlock (factory 0x43DB80, IRoadBlock at +0x48, vt 0x892130): its cars (vt+4 adds one, vt+0x14 counts
// them; with none left 0x439EE0 deletes it), position +0x34 / forward +0x40 (vt+0x40 sets both), dodged +0x2C
// (vt+0x20 / +0x24). ofPursuit = the pursuit's roadblock (IPursuit +0x84, set by vt+0x80 0x40AE30). U2 frame.
struct RoadBlock { std::vector<void*> cars; Vec3 pos{}, fwd{}; bool dodged = false, ofPursuit = true; int id = 0;   // id: P9 speech identity
    // P9: MW IRoadBlock IncNumCopsDamaged / IncNumCopsDestroyed (vt+0x30 0x4329B0 -> +0x2E, vt+0x34 0x432990 -> +0x30), called by
    // AIPursuit::NotifyCopDamaged (the perp's first fast hit on a cop, AIVehicle.cpp collision -> SetDamagedByPerp) and
    // AIPursuit::IncNumCopsDestroyed when the car IsComprisedOf the pursuit's roadblock (nfsmw AIPursuit.cpp:2670 / :917).
    int damaged = 0, destroyed = 0;
    // B71: AIRoadBlock mPerpCheatPoint / mPerpCheatTime / mPerpCheating (nfsmw AIRoadBlock.cpp GetMinDistanceToTarget) and
    // the pursuit's mNearestCopInRoadblock / mNumRBCopsAdded (AIPursuit.cpp; mNumRBCopsAdded = 0 in AddRoadBlock :2511)
    Vec3 cheatPoint{}; float cheatTime = 0.0f; bool cheating = false, inSight = false; void* nearest = nullptr; int copsAdded = 0; };
int g_rbSerial = 0;
std::vector<RoadBlock> g_roadblocks;   // AICopManager's roadblock list (+0x134)
std::map<void*, Cop> g_rbCops;          // NF6: each roadblock car's collision / damage state (CollisionStep)
float g_rbTimer = 0;          // IPursuit +0xC8 (AIPursuit +0x110, 0 in the ctor, -= dt by 0x443BA0): next roadblock roll
bool g_rbRolled = false;      // IPursuit +0x190: the last roll passed (vt+0x84 answers it on its next call)
int g_rbPending = 0;          // AICopManager +0xB8 / +0xBC: a roadblock asked for and not built yet
int g_rbDodged = 0;           // IPursuit vt+0xE8: roadblocks dodged in this pursuit (results screen)
int g_spikesDodged = 0;       // NF6: IPursuit NotifySpikeStripsDodged (results "Spike Strips Dodged")
int g_rbCarsWanted = 0;       // cars the waiting roadblock needs (U2 adaptation: the pool is lent that many, RespawnCheckHook)
// NF8: MW's pursuit support request (IPursuit +0x194; 0x419680 asks, 0x43E770 dispatches, 0x42B410 ends): heavy option
// (+0), the cars taken for it (+8.., vector), duration (+0x1D x4 = +0x74) and state (+0x78: 0 none, 1 asked, 2 created).
// Cars taken but not placed yet are reserved (Managed). NF10: leader (+0x198) = the LeaderSupport option (Cross).
struct SupportRequest {
    const mw::HeavyOption* heavy = nullptr;
    const mw::LeaderOption* leader = nullptr;
    std::vector<void*> cars;
    std::vector<int> types;    // the model each car is for (copsuv / copsuvl)
    float duration = 0;
    int state = 0;
};
SupportRequest g_support;
float g_supportTimer = 0;     // IPursuit +0x210: 10 s between support rolls (0x419680)
float g_heavyWait = 0;        // AICopManager +0xB0: 3 s after a RAM car is taken (0x41F130)
int g_supportCarsWanted = 0;  // cars the support request still needs (U2 adaptation as g_rbCarsWanted)
// NF10 (nfsmw AIPursuit): mCrossState (AVAILABLE at the pursuit's start; SPAWNED once copcross is attached, OnAttached; on
// OnDetached DISABLED when he was destroyed - never again in this pursuit - else AVAILABLE), mSupportPriorityCheckDone,
// and mNumSupportVehiclesActive as last counted (0 again -> the request is reset, OnDetached).
enum CrossState { CROSS_AVAILABLE, CROSS_SPAWNED, CROSS_DISABLED };
int g_crossState = CROSS_AVAILABLE;
bool g_supportPriorityDone = false;
int g_supportActive = 0;
bool IsCross(const mw::CopType* kind) { return kind && !_stricmp(kind->vehicle, "copcross"); }
void EndSupport(const char* why);
bool IsSupportReserved(void* car) { return std::find(g_support.cars.begin(), g_support.cars.end(), car) != g_support.cars.end(); }
bool IsRoadblockCar(void* car) {
    for (const auto& rb : g_roadblocks) for (void* c : rb.cars) if (c == car) return true;
    return false;
}
int RoadblockCars() { int n = 0; for (const auto& rb : g_roadblocks) n += int(rb.cars.size()); return n; }
// NF11: MW AICopManager breaker zones (list +0x78, count +0x7C; 0x1C-byte nodes: +8 position, +0x14 end time, +0x18
// radius). MessageBreakerStopCops 0x439E60 adds one per fallen breaker; ApplyBreakerZones 0x42E930 kills cops in them.
struct BreakerZone { Vec3 pos; float radius; double endTime; };
std::vector<BreakerZone> g_breakerZones;
// NF11 placements (U2 adaptation: MW's breakers stand on MW's map; the user marks U2 spots with the debug menu and they
// are kept in scripts\NFSU2Breakers.ini). record = index into mw::kBreakers. Models/fall not ported yet (stage 2).
// heading: degrees, atan2(forward.y, forward.x); lift: metres above the ground found under pos (debug placement, NUM + / -)
// model: index into mw::kBreakerModels (-1: the record's first ported model); MW places one script on several models
// (donutshoproof_seq: the donut shop and the tire shop)
struct BreakerSpot { int record; Vec3 pos; float heading; float lift = 0; int model = -1; };
std::vector<BreakerSpot> g_breakerSpots;
// NF11 stage 2: each spot's breaker (parallel to g_breakerSpots): 0 standing, 1 falling, 2 down (until MW's RESPAWN_TIME).
struct BreakerState { int state = 0; float angle = 0, rate = 0; Vec3 fallDir{1, 0, 0}; double downAt = 0; bool ground = false; float groundZ = 0; };
std::vector<BreakerState> g_breakerState;
// MW AIVehicle +0xB0 (seconds since it was spawned: += dt in 0x42AA80, reset by 0x414CE0) and +0xB4 (set once the
// unspawn check found it on screen, 0x408A20), for every cop vehicle the cop manager handles (units, fleeing units,
// patrols, wrecks).
struct MwVehicle { float age = 0; bool seenOnce = false; };
std::map<void*, MwVehicle> g_mwVehicles;
// MW 0x42BFE0's road segments for patrol spawns: ring 0x90D520 (50 entries, -1 = empty), filled count 0x90D644, next
// write 0x90D998, scan position 0x90D99C, prune position 0x90D994; lane counter 0x90D978 (0x419F40).
int g_patrolSegs[50], g_patrolSegCount = 0, g_patrolSegNext = 0, g_patrolScan = 0, g_patrolPrune = 0;
unsigned g_laneCounter = 0;
// MW AIActionTraffic state per patrol (DrivePatrol)
struct PatrolDrive {
    std::shared_ptr<wroad::Nav> nav;   // the vehicle's navigator (cop: mode 0 + path buffer)
    mwai::PursuitDriver mw;            // MW's steering / gas controllers
    bool begun = false;
    float slow = 15.64605f, fast = 24.58665f;   // +0x50 / +0x54 (0x417A5639 / 0x41C4B176)
    float seek[3] = {};                // +0x9C (MW frame)
    float steer = 0, want = 0;         // wanted speed (vt+0x38, kept between thinks); steering telemetry
    float curv = 0;                    // telemetry: 0x778910 at the last think
    float ahead = -1;                  // telemetry: gap to the car ahead when 0x411820 slowed for it, else -1
    float stepAcc = 0, frac = 0, u = 0;   // MW's drive step (0x408690 per sim step, DriveStep()): time owed, held outputs
    float seekDist = 0, seekAng = 0;   // telemetry: the seek point's distance (m) and bearing off the heading (deg, + left)
    double nextThink = 0;              // the cop AI task (0x43B1C0 -> 0x43ADA0(0.125) = rate per sim step): every 8 MW sim steps, 0.0444 s
    // test diagnostic (B23 sway / B38 bounce) over 2 s: steering range, steering reversals, largest sideways slip and
    // vertical speed, lowest body up.z
    float dSteerLo = 1, dSteerHi = -1, dSlip = 0, dVz = 0, dUp = 1, dLastFrac = 0;
    int dFlips = 0, resets = 0;
    double dLog = 0, lastReset = -10;
};
std::map<void*, PatrolDrive> g_patrolDrive;
std::map<void*, PatrolDrive> g_unitTraffic;   // the same for pursuit units while AIActionTraffic runs (DriveCop)
void ResetPatrolSegments() {
    for (int& s : g_patrolSegs) s = -1;
    g_patrolSegCount = g_patrolSegNext = g_patrolScan = g_patrolPrune = 0;
}

std::set<void*> g_tradedPaint;   // MW cop iface vt+0x68 / +0x6C "traded paint" marks (see the collision listener)
struct Stats {
    double start = 0;
    float duration = 0;
    // copsDamaged = MW "trade paint" (IPursuit vt+0xF0 / vt+0x94: the HUD board's left counter and the results' Cops Damaged)
    int copsInvolved = 0, copsRammed = 0, copsDamaged = 0, copsDestroyed = 0, civilianHits = 0, formations = 0;
    int bounty = 0;
    std::vector<mwhud::BountyGain> gains;
    bool infraction[mw::INFRACTION_COUNT] = {};
} g_stats;
long long g_totalBounty = 0;

void RecordBounty(int amount, const char* description, bool time) {
    if (amount <= 0) return;
    g_stats.bounty += amount;
    g_stats.gains.push_back({description, amount, time});
    Log("NF15 gain recorded: amount=%d bounty=%d count=%u description=%s", amount, g_stats.bounty,
        unsigned(g_stats.gains.size()), description);
}

// DB1/DB2: process sandbox protects native career saves; each explicit session also
// restores the mod's in-memory totals and cash. No native career data is copied back.
struct DebugSession {
    bool active = false, heatLock = false, table = false;
    bool arrestPanel = false, preview = false, skipScene = false, holdTimers = false, requestCooldown = false;
    int scene = 0, stateAction = 0, pedals = 0; // 0 normal, 1 full brake, 2 both pedals released
    int previewSettleFrames = 0;
    int triggerChoice = 0, triggerArmed = 0, visionSlot = 0;
    bool cameraPreview = false, visionPanel = false;
    DWORD triggerAt = 0;
    int copModel = 0, copCount = 1, copDistance = 30, copSide = 0, copAction = 0;
    double poolRequestUntil = 0;
    int audioCue = 0;
    bool audioPanel = false;
    char triggerLast[160] = "NO NATURAL REQUEST OBSERVED";
    void* previewCar = nullptr;
    Vec3 previewPos{}, previewHeading{};
    int row = 0, requestedHeat = 1, heat = 1, cash = 0, unserved = 0, unservedCount = 0;
    float heatProgress = 0;
    long long bounty = 0;
    unsigned actions = 0;
    Stats stats;
    char status[160] = "SELECT A CONTROL; NUMPAD 5 APPLIES IT";
} g_test;
std::set<void*> g_testCops; // only cops created by DB7; erased before pool reuse/world exit
const char* kTestCopModels[] = {"copmidsize", "copghost", "copgto", "copgtoghost", "copsport", "copsportghost", "copsuv", "copsuvl", "copsuvpatrol", "copsporthench"};
const char* kTestCopSides[] = {"FRONT", "BEHIND", "LEFT", "RIGHT"};
struct DebugReturn {
    int action = 0, phase = 0;
    bool panel = false, bookmark = false, requested = false, actual = false;
    Vec3 bookmarkPos{}, requestedPos{}, actualPos{};
    WORD bookmarkHeading = 0;
    DWORD at = 0, garageAt = 0, spawnAt = 0, frontendAt = 0;
    double clockBefore = 0, clockAfter = 0;
    bool departed = false;
} g_return;
struct NativeGarageExit {
    bool valid = false, expectReturn = false, leftWorld = false;
    DWORD shopId = 0, markerHash = 0;
    Vec3 pos{};
    WORD heading = 0;
    bool headingValid = false;
    char name[32] = "UNAVAILABLE";
} g_garageExit;

bool ResolveNativeGarageExit() {
    __try {
    // U2 shop resource0x34A12: base0x8383F0/count0x8383F4, stride0xA0.
    // Type+0x50==0 selects UI_CareerCrib in0x528560. Marker hash+0x3C.
    // Native lookup0x4FFC50 matches world marker+0x30. Native marker warp
    // 0x5150D0 reads world xyz from +4/+8/+0x14 (not a contiguous Vec3).
    g_garageExit.valid = false;
    const BYTE* shops = Read<const BYTE*>(0x8383F0);
    const int count = Read<int>(0x8383F4);
    if (!shops || count < 1 || count > 128) return false;
    const BYTE* current = Read<const BYTE*>(0x863474);
    const BYTE* selected = nullptr; const BYTE* only = nullptr;
    int garages = 0;
    for (int i = 0; i < count; ++i) {
        const BYTE* shop = shops + i * 0xA0;
        if (ReadAt<BYTE>(shop, 0x50) != 0) continue;
        ++garages; only = shop;
        if (shop == current) selected = shop;
    }
    if (!selected && garages == 1) selected = only;
    // U2 Quit-to-Crib always opens the crib. Its return-point lookup must not
    // depend on0x513110's *physical shop-entry* story gate (false in No Profile).
    // This does not alter/unlock that gate. Reject an ambiguous modified catalogue.
    if (selected) {
        const BYTE* shop = selected;
        const DWORD markerHash = ReadAt<DWORD>(shop, 0x3C);
        const BYTE* marker = reinterpret_cast<const BYTE*(__cdecl*)(DWORD)>(0x4FFC50)(markerHash);
        if (!marker) return false;
        Vec3 p{ReadAt<float>(marker, 4), ReadAt<float>(marker, 8), ReadAt<float>(marker, 0x14)};
        if (!_finite(p.x) || !_finite(p.y) || !_finite(p.z) || fabsf(p.x) > 100000 || fabsf(p.y) > 100000 || fabsf(p.z) > 10000) return false;
        g_garageExit.valid = true; g_garageExit.pos = p;
        g_garageExit.shopId = ReadAt<DWORD>(shop, 0x38); g_garageExit.markerHash = markerHash;
        const float hx = ReadAt<float>(marker, 0xC), hy = ReadAt<float>(marker, 0x10);
        g_garageExit.headingValid = _finite(hx) && _finite(hy) && hypotf(hx, hy) > 0.001f;
        if (g_garageExit.headingValid) g_garageExit.heading = reinterpret_cast<WORD(__cdecl*)(float, float)>(kHeadingAngle)(hx, hy);
        sprintf_s(g_garageExit.name, "%.31s", reinterpret_cast<const char*>(shop));
        Log("NF2 native garage exit: name=%s shop=%08X marker=%08X at=%.3f %.3f %.3f heading-valid=%d heading=%u (native0x4FFC50/0x5150D0/0x5FBE00)",
            g_garageExit.name, g_garageExit.shopId, markerHash, p.x, p.y, p.z, int(g_garageExit.headingValid), unsigned(g_garageExit.heading));
        return true;
    }
    Log("NF2 native garage exit: UNAVAILABLE (no unique/current native crib marker); existing return context retained");
    return false;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        g_garageExit.valid = false;
        Log("NF2 native garage exit: native lookup fault; existing return context retained"); return false;
    }
}
void ApplyNativeGarageReturn() {
    if (!g_garageExit.valid) return;
    const Vec3 before = Read<Vec3>(0x863490);
    *reinterpret_cast<Vec3*>(0x863490) = g_garageExit.pos;
    *reinterpret_cast<BYTE*>(0x863484) = 1;
    // Native marker warp0x5FBE00 reads direction+0xC/+0x10 through0x43E6D0.
    if (g_garageExit.headingValid) *reinterpret_cast<WORD*>(0x8634A0) = g_garageExit.heading;
    g_garageExit.expectReturn = true; g_garageExit.leftWorld = false;
    Log("NF2 native garage return: requested %s %.3f %.3f %.3f; replaced %.3f %.3f %.3f; native marker heading=%u; NO POST-LOAD TELEPORT",
        g_garageExit.name, g_garageExit.pos.x, g_garageExit.pos.y, g_garageExit.pos.z, before.x, before.y, before.z, unsigned(Read<WORD>(0x8634A0)));
}

const char* kTriggerNames[] = {"CANCEL REQUEST", "PATROL SIGHT/ENGAGE", "COP CONTACT (AT FAULT)", "CIVILIAN HIT", "911 TIMER RAISED"};
// DB3 observes the existing trigger sites. Arming does not fabricate a collision,
// change visibility/speed/heat, raise 911, play speech or bypass -noengage.
void DebugObserveTrigger(int kind, const CarInfo* car, const char* detail) {
    if (!g_test.active || g_test.triggerArmed != kind) return;
    sprintf_s(g_test.triggerLast, "%s OBSERVED: %s", kTriggerNames[kind], detail);
    strncpy_s(g_test.status, g_test.triggerLast, _TRUNCATE);
    Log("DB3 natural observation: kind=%d source=%p elapsed-ms=%u mode=%d heat=%d speed=%.2f 911=%.2f detail=%s; pursuit acceptance is separate",
        kind, car ? car->car : nullptr, GetTickCount() - g_test.triggerAt, int(g_mode), g_heat, g_speed * 3.6f, g_911Left, detail);
    g_test.triggerArmed = 0;
}

Message g_center, g_radio, g_small;
struct Summary { bool show = false; double until = 0; bool busted = false; Stats s; int fine = 0; int heat = 0; } g_summary;

float Rand01() { g_rng ^= g_rng << 13; g_rng ^= g_rng >> 17; g_rng ^= g_rng << 5; return (g_rng & 0xFFFFFF) / float(0x1000000); }
template <class T> T Clamp(T v, T lo, T hi) { return v < lo ? lo : v > hi ? hi : v; }
float Kmh() { return g_speed * 3.6f; }
const mw::HeatLevel& H() { return mw::kHeat[Clamp(g_heat, 1, 10) - 1]; }

// IPursuit vt+0x138 (0x40A9B0): the pool from the heat (pursuit start: the update 0x443BA0 while the pool is 0; each heat
// rise, 0x42EBF0; backup arriving). (Its evadetimeout copy, +0x14C, is the mod's own evade code's.)
void ResetEngagement() {
    g_eng.pool = H().fullEngagementCopCount;
    g_eng.trigger = H().numCopsToTriggerBackup;
    g_eng.lost = 0;
}
// IPursuit vt+0x40 (0x433CA0) without its floor of 1: units the pool still has (pool - lost, at least 0, as 0x424110)
int CopsAvailable() { return std::max(g_eng.pool - g_eng.lost, 0); }
// The pool part of AIPursuit's RemoveVehicle (0x42B550, this = +0x38): a unit that had been engaged (0x4038E0 vt+0x8C)
// and isn't a support vehicle (IPursuit vt+0x4C: NF8's Rhinos) counts as lost when it leaves the pursuit (+0xF0:
// set in free roam, 0x443C3F).
// NF10: AIPursuit::OnDetached's Cross part (destroyed -> CROSS_DISABLED, else CROSS_AVAILABLE).
void LeavePursuit(const Cop& c, bool destroyed = false) {
    if (c.engaged && !c.support) g_eng.lost++;
    if (IsCross(c.kind)) {
        g_crossState = destroyed ? CROSS_DISABLED : CROSS_AVAILABLE;
        Log("NF10: Cross (unit %d) %s", c.unit, destroyed ? "destroyed: not called again in this pursuit" : "left the pursuit: can be called again");
    }
}

bool MwHud() { return g_cfg.mwHud && mwhud::Ready(); }
bool InRace() { return Read<int>(kRaceType) != 0; }   // 0 = career free roam
void Center(const char* text, DWORD color, float seconds = 2.5f) {
    // B118 (user 2026-12-28): no pursuit HUD over U2's race HUD, its messages included; a bust ends the drive, so it shows
    if (InRace() && strcmp(text, "BUSTED")) { Log("race: message \"%s\" not shown", text); return; }
    if (MwHud()) { mwhud::Message(text); return; }   // MW's own message in the middle of the screen
    g_center = {text, color, g_now + seconds};
}
void Radio(const char* fmt, ...) {
    char buf[200];
    va_list ap; va_start(ap, fmt); _vsnprintf_s(buf, sizeof(buf), _TRUNCATE, fmt, ap); va_end(ap);
    if (!g_cfg.chatter || g_cfg.radioText) g_radio = {buf, RGBA(150, 200, 255), g_now + 4.5};   // MW's own voices say it otherwise
    Log("radio: %s", buf);
}
double g_lastChatter = 0;   // last time the police radio spoke
void Voice(chatter::Event e) {
    if (g_cfg.chatter && chatter::Say(e)) g_lastChatter = g_now;
}
void Small(const char* text, DWORD color = RGBA(255, 220, 120)) {
    if (MwHud()) { mwhud::Message(text); return; }
    g_small = {text, color, g_now + 2.0};
}

// One infraction's fine: MW's (attributes.bin) x [Rewards] FinesPercent (mod option, GitHub issue 4; 100 = MW's).
int FineOf(int infraction) { return int((long long)(mw::kInfractions[infraction].fine) * g_cfg.finesPercent / 100); }
// The infractions' fines (attributes.bin): the bust ticket / fine.
int InfractionFines() {
    int sum = 0;
    for (int i = 0; i < mw::INFRACTION_COUNT; ++i) if (g_stats.infraction[i]) sum += FineOf(i);
    return sum;
}

// P12: MW AIPursuit::CalcTotalCostToState (nfsmw AIPursuit.cpp:733) and the IPursuit notifications behind it
// (AIPursuit.h): mCopsDestroyed (IncNumCopsDestroyed) x 5000 + mNumHeliSpawns x 2000 + mNumRoadblocksDeployed
// (NotifyRoadblockDeployed, end of AICopManager::CreateRoadBlock) x 500 + mNumCopsDamaged (NotifyCopDamaged = trade
// paint) x 250 + mNumTrafficCarsHit (NotifyTrafficCarHit: AIPerpVehicle::OnCausedCollision, closing speed over
// Tweak_MinAICausalityHitSpeed 4 m/s and an intentional hit on a traffic car) x 500 + mNumSpikeStripsDeployed
// (NotifySpikeStripDeployed: CreateRoadBlock calls it for every smackable it places, sawhorses too) x 250 +
// mNumHeliSpikeStripsDeployed x 225 + mNumCopCarsDeployed / mNumSupportVehiclesDeployed (AIPursuit::OnAttached: copsuv,
// copsuvl, copcross, copsporthench are support, a helicopter neither) x 250 / x 450 + mPropertyDamageValue
// (NotifyPropertyDamaged from AIPerpVehicle::AddCostToState). U2 adaptations: no helicopter (both helicopter terms 0);
// AddCostToState counts in U2's career free roam (MW: career or challenge race context); property damage = MW's cop-hit
// cost (OnCausedCollision: a direct intentional hit on a pursuit vehicle not destroyed costs
// Tweak_CostToStateHittingCop_Direct 2000 x Ramp(closing speed, 4, 30) rounded down to 50, at least 50) plus the
// smackables' COST_TO_STATE (SmackableHitCost, 2026-12-21). Speed.exe 0x4299B0 (OnCausedCollision, listener vt+4):
// causality time within 2 s ([0x890D3C]); a cop not destroyed: intentional direct hit 2000, any indirect hit (an object
// the player's causality reached) 500, x Ramp(closing, 4 [0x890E98], 30); the hit object then inherits the causality
// (a vehicle only from an intentional direct hit). Not kept: the indirect 500 (no causality on U2 traffic or the
// pieces; MW's chain from a breaker to its fragments isn't traced) and 0x4163F0's explosion 2000 (OnCausedExplosion,
// listener vt+8: MW's explosion reaches only smackables, 0x66FF10, so a cop car is never in one). U2's own world props
// have no MW smackable attributes.
struct CostCounters { int roadblocks = 0, smackables = 0, trafficHits = 0, copCars = 0, supportCars = 0, property = 0; };
CostCounters g_cts;   // reset with each new pursuit (AIPursuit ctor)
int CostToState() {
    return g_stats.copsDestroyed * 5000 + g_cts.roadblocks * 500 + g_stats.copsDamaged * 250 + g_cts.trafficHits * 500 +
           g_cts.smackables * 250 + g_cts.copCars * 250 + g_cts.supportCars * 450 + g_cts.property;
}

// The mod's infractions (attributes.bin infractions/<name>) as MW's infraction bits (HUD list, results page). B85: by MW's
// own names (nfsmw GInfractionManager.h, GameCube symbols): kInfraction_Speeding = 1, kInfraction_Racing = 2,
// kInfraction_Reckless = 4; MW's HUD / results print bit 1 as "Excessive Speeding" and bit 2 as "Speeding"
// (0x5A2050: 0x5DE350(2) -> 0x4B0FF103, (1) -> 0x8EC1A6EC), so infractions/speeding is the HUD's Excessive Speeding and
// infractions/racing the HUD's Speeding.
const int kMwInfractionBit[mw::INFRACTION_COUNT] = {mwhud::INF_RAMMING, mwhud::INF_DAMAGE, mwhud::INF_HIT_AND_RUN, mwhud::INF_OFF_ROAD,
                                                    mwhud::INF_SPEEDING, mwhud::INF_RECKLESS, mwhud::INF_RESISTING, mwhud::INF_EXCESSIVE_SPEEDING};

// P9: the MW bit of the last infraction this pursuit (MW's "Infraction" message -> speech controller +0x1E8, 0x700FD0)
int g_speechInfraction = 0;
bool InfractionWitnessed();   // B85 (defined before UpdatePursuit)
void PropertyHit(const char* what);
struct CarInfo;
void SpeechContact(const CarInfo& unit, const Vec3& playerPos, const Vec3& playerVel, float closing);
void AddInfraction(mw::InfractionId id) {
    if (g_stats.infraction[id]) return;  // MW lists (and fines) each infraction once per pursuit
    g_stats.infraction[id] = true;
    if (kMwInfractionBit[id]) g_speechInfraction = kMwInfractionBit[id];
    if (MwHud()) {   // MW's infraction list, with MW's names
        int total = 0;
        for (bool b : g_stats.infraction) total += b;
        mwhud::AddInfraction(kMwInfractionBit[id], mw::kInfractions[id].display, total);
    } else {
        Small(mw::kInfractions[id].display, RGBA(255, 190, 80));
    }
    Log("infraction: %s ($%d)", mw::kInfractions[id].display, FineOf(id));
}

// NF23 (user 2026-12-14, "option 1 + A"): MW's Blacklist rank from U2's career. MW gives a free-roam pursuit two values
// by rank: the heat cap (gameplay vault race_bin_NN MaxOpenWorldHeat -> AIPursuit mMaximumHeat, nfsmw AIPursuit.cpp:
// 618-631) and the heat rise (pursuitlevels escalation[bin], the heat clock 0x443BA0 reading the career's Blacklist byte).
// U2 adaptation (U2 has no Blacklist; the mapping is the user's choice): the rank is the slower (higher number) of
//  (1) the career rank: U2's stage [0x862838] (0 = opening stage, 1-5, > 5 finished); stage s covers 3 ranks from
//      15 - 3(s - 1) down, stepping with the stage's races won (block 0x8620A4 + s x 0x104, +0x58: live80 2026-12-14,
//      0 -> 2 after the user's two stage-2 wins; 5 in the finished stage 1) against the stage record's required wins
//      ([block +0x74] +0x40: 5 / 10 / 15 / 20 / 20; user: "Keep required wins"); opening stage #15, finished #1;
//  (2) the bounty rank, MW's RequiredBounty gate: bin N is left for N - 1 once the total bounty reaches
//      RequiredBounty[N] (mw::kRequiredBounty). MW's third gate (milestones) has no counterpart.
// [Pursuit] FixedBlacklistRank 1-15 replaces both.
struct CareerRankInfo { int stage = 0, counter = 0, required = 0, career = 15, bounty = 15, rank = 15; };
CareerRankInfo ReadCareerRank() {
    CareerRankInfo c;
    for (c.bounty = 15; c.bounty > 1 && g_totalBounty >= mw::kRequiredBounty[c.bounty]; --c.bounty) {}
    c.stage = Read<int>(0x862838);
    if (c.stage <= 0) c.career = 15;
    else if (c.stage > 5) c.career = 1;
    else {
        const BYTE* block = reinterpret_cast<const BYTE*>(0x8620A4 + c.stage * 0x104);
        c.counter = *reinterpret_cast<const int*>(block + 0x58);   // races won in the stage
        const BYTE* rec = *reinterpret_cast<BYTE* const*>(block + 0x74);
        c.required = rec && !IsBadReadPtr(rec, 0x41) ? int(static_cast<signed char>(rec[0x40])) : 0;
        const int step = c.required > 0 ? Clamp(c.counter * 3 / c.required, 0, 2) : 0;
        c.career = 15 - 3 * (c.stage - 1) - step;
    }
    c.rank = std::max(c.career, c.bounty);
    return c;
}
// U2 adaptation (user 2026-12-14; again 2026-12-22 with heat 6): MW's free-roam caps (mw::kMaxOpenWorldHeat: ranks 15-13
// heat 2, 12-9 heat 3, 8-5 heat 4, 4-1 heat 5) never open heat 6, which MW only plays in its final pursuit (epic_pursuit
// forces it). Here heats 2-6 are spread evenly over the 15 ranks, 3 each = one more heat per U2 career stage (1..5).
constexpr int kCareerHeatCap[16] = {0, 6, 6, 6, 5, 5, 5, 4, 4, 4, 3, 3, 3, 2, 2, 2};
int BlacklistRank() {
    if (g_cfg.fixedBlacklistRank >= 1) return Clamp(g_cfg.fixedBlacklistRank, 1, 15);
    const CareerRankInfo c = ReadCareerRank();
    static int logged = 0;
    if (c.rank != logged) {
        logged = c.rank;
        Log("NF23 Blacklist rank #%d (career #%d: stage %d, counter %d of %d; bounty #%d: %lld): heat cap %d, heat 1 rise %.0f s",
            c.rank, c.career, c.stage, c.counter, c.required, c.bounty, g_totalBounty, kCareerHeatCap[c.rank],
            mw::kHeat[0].escalation[std::min(c.rank, 14)] * mw::kHeat[0].timePerHeatLevel);
    }
    return c.rank;
}
// NF23 career text (user live81 2026-12-15: U2 terms, no Blacklist; "Two pages, 5 s each"): page 1 what the next U2
// stage needs, page 2 the progress towards it. MW basis for the swap: its Milestone board shows the next goal every 5 s
// (nfsmw FeMilestoneBoard.cpp, mScrollTimer >= 5.0). The next stage needs (1) the stage's required wins (stage record
// +0x40, U2's own unlock) and (2) MW's bounty gate for the next stage's first rank R = 15 - 3 x stage: total bounty >=
// RequiredBounty[R + 1] (ReadCareerRank's loop); stage 5's next is the career's end (rank 1, RequiredBounty[2]).
std::string Thousands(long long v) {
    std::string t = std::to_string(v);
    for (int i = int(t.size()) - 3; i > 0; i -= 3) t.insert(size_t(i), ",");
    return t;
}
void StageTexts(const CareerRankInfo& c, char* need, size_t needN, char* progress, size_t progressN) {
    if (c.stage > 5) { strcpy_s(need, needN, "CAREER COMPLETE"); strcpy_s(progress, progressN, "CAREER COMPLETE"); return; }
    int counter = c.counter, required = c.required;
    if (c.stage <= 0) {   // the opening stage: its own block (stage 0) when U2 has a record for it
        counter = Read<int>(0x8620A4 + 0x58);
        const BYTE* rec = Read<const BYTE*>(0x8620A4 + 0x74);
        required = rec && !IsBadReadPtr(rec, 0x41) ? int(static_cast<signed char>(rec[0x40])) : 0;
    }
    const int nextRank = std::max(1, 15 - 3 * std::max(c.stage, 0));
    const long long bounty = nextRank < 15 ? mw::kRequiredBounty[nextRank + 1] : 0;
    const std::string next = c.stage >= 5 ? std::string("CAREER END") : "STAGE " + std::to_string(c.stage + 1);
    const std::string wins = c.stage <= 0 ? std::string("OPENING") : "STAGE " + std::to_string(c.stage);
    std::string n = next + " NEEDS: ", p = "PROGRESS: ";
    if (required > 0) {
        n += std::to_string(required) + " " + wins + " WINS";
        p += std::to_string(std::min(counter, required)) + " / " + std::to_string(required) + " WINS";
    } else {
        n += "THE " + wins + " RACES";
        p += std::to_string(counter) + " WINS";
    }
    if (bounty > 0) {
        n += ", BOUNTY " + Thousands(bounty);
        p += ", BOUNTY " + Thousands(std::min<long long>(g_totalBounty, 999999999LL));
    }
    strcpy_s(need, needN, n.c_str());
    strcpy_s(progress, progressN, p.c_str());
}
// The heat cap: MW's MaxOpenWorldHeat for the rank, never above [Pursuit] MaxHeat. The debug menu's career copy and
// hidden tests (they set their own heat) keep MaxHeat alone; a hidden test with -careercap uses the career's cap.
// NF23 per-car heat (user 2026-12-14: "personalizing your car and changing your car should imply in a Heat change, like
// how MW does it"). MW keeps the heat per car (FECareerRecord::VehicleHeat, a float, nfsmw VehicleDB.hpp:407; a new car's
// record starts at 0, FECareerRecord::Default) and, for each new visual part bought in the career, multiplies it by that
// part's fecooling/default value (CarCustomizeManager::Checkout -> UpdateHeatOnVehicle, nfsmw CustomizeManager.cpp:494;
// speed.exe 0x7AF330; mw::kFeCooling). Performance parts don't count. U2 adaptations:
// - the car = the handle U2's 0x528600 builds the player's ride from: [0x863480] in the career ([0x850078] == 1), else
//   [0x83AAB8] (hidden tests run in mode 2); 0x503510 on the stable 0x83AD90 finds the car whose +8 is it (stable dump
//   2026-12-14: career garage slots 319A8CA1..A5 flag 4, quick-race cars flag 2). Its heat is kept in the mod's Stats
//   [CarHeat] (one Stats per install, as the rest). A slot now holding another model (sold, another bought) is a new car;
// - U2's shops are front-end screens, so a bought part is seen on entering career free roam: the car's part in one of
//   MW's slots (RideInfo +0x590 + slot x 4, the part's first DWORD) differs from the last time ([CarParts]); one change
//   per slot = one part bought;
// - MW's slots by name in U2's CarSlotID (NFSU2Unlimiter CarSlotID.h); MW's back-room x 0.75 (Blacklist markers) has no
//   U2 counterpart (x 1.0);
// - heat below 1 (a car never chased, or cooled below 1) starts a pursuit at heat 1, as MW's lowest heat level;
// - the first car seen after this arrived takes the install's saved heat ([Stats] Heat + HeatProgress); later new cars 0.
// Hidden tests use a copy of the Stats file (NFSU2PursuitStats.bgtest.ini, kept between runs), never the career's.
struct CoolSlot { int slot; float mw::FeCooling::* f; };
const CoolSlot kCoolSlots[] = {
    {12, &mw::FeCooling::NewSpoiler}, {9, &mw::FeCooling::NewHood}, {7, &mw::FeCooling::NewRoofScoop},   // ROOF
    {29, &mw::FeCooling::NewRim}, {153, &mw::FeCooling::NewWindowTint}, {63, &mw::FeCooling::NewPaint},
    {73, &mw::FeCooling::NewRimPaint}, {64, &mw::FeCooling::NewVinyl}, {5, &mw::FeCooling::NewBodyKit},
    {127, &mw::FeCooling::NewBodyKit},   // MW: DECAL_LEFT_DOOR_LNUMBER (U2 DECAL_LEFT_DOOR_TEX6) shares the body kit case
    {105, &mw::FeCooling::NewDecal}, {113, &mw::FeCooling::NewDecal},   // FRONT / REAR_WINDOW_TEX0
    {121, &mw::FeCooling::NewDecal}, {122, &mw::FeCooling::NewDecal}, {123, &mw::FeCooling::NewDecal},   // LEFT_DOOR_TEX0-5
    {124, &mw::FeCooling::NewDecal}, {125, &mw::FeCooling::NewDecal}, {126, &mw::FeCooling::NewDecal},
    {129, &mw::FeCooling::NewDecal}, {130, &mw::FeCooling::NewDecal}, {131, &mw::FeCooling::NewDecal},   // RIGHT_DOOR_TEX0-5
    {132, &mw::FeCooling::NewDecal}, {133, &mw::FeCooling::NewDecal}, {134, &mw::FeCooling::NewDecal},
    {137, &mw::FeCooling::NewDecal}, {145, &mw::FeCooling::NewDecal}};   // LEFT / RIGHT_QUARTER_TEX0
int g_carHandle = 0;     // the career car whose heat g_heat / g_heatFraction hold (0 = none yet)
float g_carHeat = 0;     // MW's VehicleHeat of that car

const char* CarStatsPath() {
    if (!bgtest::On()) return g_statsPath;
    static char path[MAX_PATH] = {}, from[MAX_PATH] = {};
    if (strcmp(from, g_statsPath)) {   // the profile's Stats file (ProfileStats) can change
        strcpy_s(from, g_statsPath);
        strcpy_s(path, g_statsPath);
        if (char* dot = strrchr(path, '.')) *dot = 0;
        strcat_s(path, ".bgtest.ini");
        CopyFileA(g_statsPath, path, TRUE);   // kept between hidden runs (delete it to start again from the career's)
    }
    return path;
}
void CarHeatToLevels(float h) {
    g_carHeat = h;
    g_heat = h >= 1.0f ? Clamp(int(h), 1, 6) : 1;
    g_heatFraction = h >= 1.0f ? Clamp(h - float(int(h)), 0.0f, 0.999f) : 0.0f;
}
float LevelsToCarHeat() {   // a car below heat 1 keeps its value until a pursuit raises it
    if (g_heat == 1 && g_heatFraction == 0.0f && g_carHeat < 1.0f) return g_carHeat;
    return float(g_heat) + g_heatFraction;
}
void SaveCarHeat() {
    if (!g_carHandle || g_test.active) return;
    g_carHeat = LevelsToCarHeat();
    char key[16], buf[32];
    sprintf_s(key, "%08X", unsigned(g_carHandle));
    sprintf_s(buf, "%.6f", g_carHeat);
    WritePrivateProfileStringA("CarHeat", key, buf, CarStatsPath());
}
// NF23 (user 2026-12-14: "Yes, port them"): MW's heat cuts for every car in the stable (AdjustStableHeat_EventWin /
// _EvadePursuit, nfsmw VehicleDB.cpp; FECareerRecord::AdjustHeatOnEventWin / OnEvadePursuit x pursuitlevels/default
// EventWinHeatAdjust 0.94 / EvadeSuccessHeatAdjust 0.95, mw_tables.h). Callers (speed.exe): the stable loops 0x590260
// (event win, layout +0x84) from the race-result handler 0x611850 (0x611C17) and 0x590160 (evade, +0xA8) from
// AICopManager::PursuitIsEvaded (0x411211; nfsmw AICopManager.cpp:1699). The driven car: MW's evade cut changes its
// record, but ~AIVehicleHuman (nfsmw AIVehicle.cpp:214-236) writes the live perpetrator heat over the record when the car
// leaves the world, so the evade cut stays on the other cars only; the race-win cut reaches the car it was won with (it
// starts free roam from its record). MilestoneComplete (loop 0x5901E0, no caller found) has no U2 counterpart.
// U2 adaptations: the stable = the cars in [CarHeat]; a career race win = U2's races won in stages 1-5 (stage blocks
// +0x58, NF23) rising between two free-roam entries, one cut per win.
void CutStableHeat(float f, int times, bool current, const char* why) {
    if (g_test.active || times <= 0) return;
    const char* path = CarStatsPath();
    static char sect[16384];
    if (!GetPrivateProfileSectionA("CarHeat", sect, sizeof(sect), path)) sect[0] = sect[1] = 0;
    std::vector<std::pair<std::string, float>> cars;
    for (const char* e = sect; *e; e += strlen(e) + 1)
        if (const char* eq = strchr(e, '=')) cars.push_back({std::string(e, eq), float(atof(eq + 1))});
    char cur[16];
    sprintf_s(cur, "%08X", unsigned(g_carHandle));
    const float m = powf(f, float(times));
    int n = 0;
    for (const auto& c : cars) {
        if (g_carHandle && c.first == cur) continue;
        char buf[32];
        sprintf_s(buf, "%.6f", c.second * m);
        WritePrivateProfileStringA("CarHeat", c.first.c_str(), buf, path);
        ++n;
    }
    float was = 0, now = 0;
    if (current && g_carHandle) {
        was = LevelsToCarHeat();
        CarHeatToLevels(was * m);
        SaveCarHeat();
        now = g_carHeat;
    }
    Log("NF23 stable heat cut (%s): x %.2f ^ %d = x %.3f on %d other car(s)%s; driven car %s %.3f -> %.3f", why, f, times, m, n,
        current ? "" : " (driven car kept: MW writes its live heat back)", cur, was, now);
}
int CareerStageWins() {
    int w = 0;
    for (int s = 1; s <= 5; ++s) w += Read<int>(0x8620A4 + s * 0x104 + 0x58);
    return w;
}
// On entering career free roam: the car's own heat, MW's race-win cuts, then MW's cooling for each part changed.
void CarHeatOnEnter() {
    if (g_test.active || Read<int>(kRaceType) != 0 || g_mode != Mode::Idle || !g_playerCar) return;
    const int handle = Read<int>(Read<int>(0x850078) == 1 ? 0x863480 : 0x83AAB8);   // as 0x528600
    const BYTE* ride = ReadAt<const BYTE*>(g_playerCar, 0x10);
    if (!handle || !ride || IsBadReadPtr(ride + 0x590, 154 * 4)) return;
    const char* path = CarStatsPath();
    char key[16], buf[2048];
    sprintf_s(key, "%08X", unsigned(handle));
    const int model = *reinterpret_cast<const int*>(ride);   // U2 car type
    char tagModel[24];
    sprintf_s(tagModel, "T:%d;", model);
    GetPrivateProfileStringA("CarParts", key, "", buf, sizeof(buf), path);
    const bool otherModel = buf[0] && strncmp(buf, tagModel, strlen(tagModel)) != 0;
    if (handle != g_carHandle || otherModel) {
        if (handle != g_carHandle) SaveCarHeat();
        float h = 0.0f;
        const char* from = otherModel ? "another model in this garage slot: new car (MW: 0)" : "new car (MW: 0)";
        char sect[64];
        if (otherModel) WritePrivateProfileStringA("CarParts", key, nullptr, path);
        else if (GetPrivateProfileStringA("CarHeat", key, "", buf, sizeof(buf), path) > 0) { h = float(atof(buf)); from = "saved"; }
        else if (!g_carHandle && GetPrivateProfileSectionA("CarHeat", sect, sizeof(sect), path) == 0) {
            h = float(g_heat) + g_heatFraction; from = "the install's heat (first car)";
        }
        g_carHandle = handle;
        CarHeatToLevels(h);
        SaveCarHeat();
        Log("NF23 car heat: car %s heat %.3f (%s) -> pursuit heat %d + %.3f", key, h, from, g_heat, g_heatFraction);
    }
    {   // MW's race-win cut: U2's career race wins since the last free-roam entry (-dbcarwin: one more, hidden tests)
        const int wins = CareerStageWins() + (bgtest::On() && strstr(GetCommandLineA(), "-dbcarwin") ? 1 : 0);
        const int saved = GetPrivateProfileIntA("Stats", "CareerRaceWins", -1, path);
        if (saved >= 0 && wins > saved && wins - saved <= 20) CutStableHeat(mw::kEventWinHeatAdjust, wins - saved, true, "career race win");
        if (wins != saved) {
            sprintf_s(buf, "%d", wins);
            WritePrivateProfileStringA("Stats", "CareerRaceWins", buf, path);
            Log("NF23 career race wins %d (was %d)", wins, saved);
        }
    }
    // -dbcarpart SLOT (hidden tests): the stored part of SLOT reads as another, as if a new part were bought there
    int forced = -1;
    if (const char* a = strstr(GetCommandLineA(), "-dbcarpart ")) if (bgtest::On()) forced = atoi(a + 11);
    const DWORD* const* slots = reinterpret_cast<const DWORD* const*>(ride + 0x590);
    std::string now = tagModel;
    for (const auto& c : kCoolSlots) {
        char e[32];
        sprintf_s(e, "%d:%08X;", c.slot, unsigned(slots[c.slot] ? slots[c.slot][0] : 0u));
        now += e;
    }
    const bool known = GetPrivateProfileStringA("CarParts", key, "", buf, sizeof(buf), path) > 0;
    if (known) {
        float h = LevelsToCarHeat();
        const float before = h;
        int changed = 0;
        for (const auto& c : kCoolSlots) {
            char tag[8];
            sprintf_s(tag, "%d:", c.slot);
            const char* o = strstr(buf, tag);
            const char* n = strstr(now.c_str(), tag);
            if (o && (o == buf || o[-1] == ';') && n && (strncmp(o, n, strlen(tag) + 8) || c.slot == forced)) {
                h *= mw::kFeCooling.*c.f;
                ++changed;
                Log("NF23 car heat: new part in slot %d (%.8s -> %.8s) x %.2f", c.slot, o + strlen(tag), n + strlen(tag), mw::kFeCooling.*c.f);
            }
        }
        if (changed) {
            CarHeatToLevels(h);
            SaveCarHeat();
            Log("NF23 car heat: %d new part(s): %.3f -> %.3f, pursuit heat %d + %.3f", changed, before, h, g_heat, g_heatFraction);
        }
    }
    WritePrivateProfileStringA("CarParts", key, now.c_str(), path);
}
// NF23 shop heat meter (user live81 2026-12-15: "The heat reduction does not display in the garage like in MW"). MW: the
// customize screens show CustomizeMeter with current = GetActualHeat (the car record's heat) and preview = GetCartHeat
// (the record's heat x fecooling of the highlighted part when it differs from the installed one and of every cart item,
// nfsmw CustomizeManager.cpp), only in the career (0x9EA22E0B hidden otherwise). U2 (speed2.exe): a shop visit fills
// two RideInfos from the career car [0x863480] (0x520420): 0x8392C0 = the installed car (a purchase sets the part
// there, copies it to the other and commits it to the car record, 0x503950; e.g. rims 0x567BAD) and 0x8389D0 = the
// preview (the installed car + the highlighted part, the one on display); U2's Visual Rating meter
// (UI_Menu_Asset_Reputation.fng, 0x55B1A0) rates exactly these two. U2 adaptations: U2 buys a part at once, so
// current = the car's saved heat x MW's fecooling for each MW slot changed since the car last entered free roam
// ([CarParts], what CarHeatOnEnter will cut there), preview = current x fecooling for each MW slot where the preview
// differs from the installed car (the highlighted part, U2's counterpart of MW's selected part + cart).
struct ShopHeat { float current = 0, preview = 0; int bought = 0, previewed = 0; };
DWORD ShopPart(const BYTE* ride, int slot) {
    const DWORD* p = *reinterpret_cast<const DWORD* const*>(ride + 0x590 + slot * 4);
    return p && !IsBadReadPtr(p, 4) ? p[0] : 0u;
}
bool ReadShopHeat(ShopHeat& out) {
    const int handle = Read<int>(0x863480);
    const BYTE* installed = reinterpret_cast<const BYTE*>(0x8392C0);
    const BYTE* preview = reinterpret_cast<const BYTE*>(0x8389D0);
    if (!handle) return false;
    static unsigned long long lastSig = 0;
    static ShopHeat last;
    unsigned long long sig = 1469598103934665603ULL ^ unsigned(handle) ^ (unsigned long long)(unsigned(*reinterpret_cast<const int*>(installed))) << 32;
    for (const auto& c : kCoolSlots) {
        sig = (sig ^ ShopPart(installed, c.slot)) * 1099511628211ULL;
        sig = (sig ^ ShopPart(preview, c.slot)) * 1099511628211ULL;
    }
    sig ^= (unsigned long long)(g_carHandle == handle ? unsigned(LevelsToCarHeat() * 1000.0f) : 0u) << 20;
    if (sig == lastSig) { out = last; return true; }
    lastSig = sig;
    const char* path = CarStatsPath();
    char key[16], buf[2048], tagModel[24], sect[64];
    sprintf_s(key, "%08X", unsigned(handle));
    sprintf_s(tagModel, "T:%d;", *reinterpret_cast<const int*>(installed));
    GetPrivateProfileStringA("CarParts", key, "", buf, sizeof(buf), path);
    const bool otherModel = buf[0] && strncmp(buf, tagModel, strlen(tagModel)) != 0;
    float h = 0.0f;   // as CarHeatOnEnter takes the car's heat
    if (otherModel) h = 0.0f;
    else if (handle == g_carHandle) h = LevelsToCarHeat();
    else if (GetPrivateProfileStringA("CarHeat", key, "", sect, sizeof(sect), path) > 0) h = float(atof(sect));
    else if (!g_carHandle && GetPrivateProfileSectionA("CarHeat", sect, sizeof(sect), path) == 0) h = float(g_heat) + g_heatFraction;
    ShopHeat r;
    const float saved = h;
    if (buf[0] && !otherModel)
        for (const auto& c : kCoolSlots) {
            char tag[8], now[12];
            sprintf_s(tag, "%d:", c.slot);
            sprintf_s(now, "%08X", unsigned(ShopPart(installed, c.slot)));
            const char* o = strstr(buf, tag);
            if (o && (o == buf || o[-1] == ';') && strncmp(o + strlen(tag), now, 8)) { h *= mw::kFeCooling.*c.f; ++r.bought; }
        }
    r.current = h;
    for (const auto& c : kCoolSlots)
        if (ShopPart(preview, c.slot) != ShopPart(installed, c.slot)) { h *= mw::kFeCooling.*c.f; ++r.previewed; }
    r.preview = h;
    if (r.bought != last.bought || r.previewed != last.previewed || r.current != last.current || r.preview != last.preview)
        Log("NF23 shop heat meter: car %s heat %.3f%s, %d part(s) bought since free roam -> current %.3f; %d previewed -> %.3f",
        key, saved, otherModel ? " (another model: new car)" : "", r.bought, r.current, r.previewed, r.preview);
    out = last = r;
    return true;
}
void DrawShopHeatMeter() {
    static DWORD lastTick = GetTickCount();
    const DWORD now = GetTickCount();
    const float dt = std::min(0.1f, float(now - lastTick) / 1000.0f);
    lastTick = now;
    if (!g_cfg.enabled || !MwHud() || !mwhud::ShopHeatReady()) return;
    // -bgtest -dbshopheat: the meter in career free roam with set values (current 2.55, then a 2.20 preview), -shots
    const bool test = bgtest::On() && strstr(GetCommandLineA(), "-dbshopheat") && Read<int>(kGameFlowManager) == 6 && g_active;
    ShopHeat h;
    static double testFrom = -1.0;
    if (test) {
        if (testFrom < 0) testFrom = g_now;
        const double t = g_now - testFrom;
        h.current = 2.55f;
        h.preview = t < 4.0 ? 2.55f : t < 8.0 ? 2.20f : 1.75f;
        static int shots = 0;
        static const double at[] = {3.0, 6.0, 10.0};
        if (shots < 3 && t >= at[shots] && strstr(GetCommandLineA(), "-shots")) {
            char path[48];
            sprintf_s(path, "scripts\\shot_shopheat_%02d.bmp", shots++);
            overlay::RequestShot(path);
            Log("NF23 shop heat meter test shot %s: current %.2f preview %.2f", path, h.current, h.preview);
        }
    } else {
        if (Read<int>(kGameFlowManager) == 6 || Read<int>(0x850078) != 1) return;   // MW: career only
        const auto shown = reinterpret_cast<char(__cdecl*)(const char*)>(0x52CF60);
        if (!shown("UI_Menu_Asset_Reputation.fng")) return;
        // live82 (user: "The icon overlaps the menus"): the overlay draws over U2's screens, so it steps aside while one
        // of U2's dialogs (FrontB's dialog packages) is up, as the meter would sit under it in MW
        for (const char* d : {"GenericDialog.fng", "GenericDialog_SMALL.fng", "GenericDialog_MED.fng", "GenericDialog_LARGE.fng",
                              "GenericDialog_Animate_SMALL.fng", "GenericDialog_Animate_MED.fng", "GenericDialog_Animate_LARGE.fng",
                              "GenericDialog_ThreeButton.fng", "HelpDialog_SMALL.fng", "HelpDialog_MED.fng", "HelpDialog_LARGE.fng",
                              // live83 (user: it still covered the Save/Load overwrite question): U2's memory card screens
                              // and its remaining dialog packages (names from SPEED2_DEV.EXE)
                              "MC_Background.fng", "MC_Main.fng", "MC_List.fng", "MC_Bootup.fng", "GenericDialog_Small.fng",
                              "GenericerDialog.fng", "MU_UG_InGameDialogBox.fng", "UI_SponsorPopup.fng"})
            if (shown(d)) return;
        if (!ReadShopHeat(h)) return;
    }
    // placement (U2 adaptation; live82: under the panel it covered U2's own items): MW's ring (centre 220,-58 of its
    // 640x480 screen) with its "x" plate (right edge 304) at 75 %, in the empty space left of U2's Visual Rating panel
    // (U2 FE 180..291 x -87..-38, rows at -78 / -51), the plate ending at FE 172. U2's front end is 4:3, centred.
    const float scale = 0.75f, right = 172.0f, rowY = -62.0f;
    mwhud::DrawShopHeat(h.current, h.preview, 241.0f, -58.0f,
                        overlay::Width() * 0.5f + (right - (304.0f - 241.0f) * scale) * u2hud::ScaleX(),
                        overlay::Height() * 0.5f + rowY * u2hud::ScaleY(), scale, dt);
}
int MaxHeat() {
    if (g_test.active || (bgtest::On() && !strstr(GetCommandLineA(), "-careercap"))) return g_cfg.maxHeat;
    return std::max(1, std::min(g_cfg.maxHeat, kCareerHeatCap[BlacklistRank()]));
}

float EscalationTime() {
    int bin = BlacklistRank();
    const mw::HeatLevel& h = H();
    return h.escalation[std::min(bin, 14)] * h.timePerHeatLevel * g_cfg.heatEscalationScale;
}

bool FindCopIndex(void* car, size_t* out) {
    for (size_t i = 0; i < g_cops.size(); ++i) if (g_cops[i].car == car) { *out = i; return true; }
    return false;
}
const CarInfo* InfoFor(void* car) {
    for (auto& c : g_cars) if (c.car == car) return &c;
    return nullptr;
}
// Full physics is possible when the car stands in loaded collision and the rigid-body pool has a free slot
// (or may grow): SpeedSlotPool at [0x86B300], free list +0x10, flags +0x14 (bit 0 = growable).
bool PhysicsAvailable(void* car) {
    if (!ReadAt<BYTE>(car, kCarPhysicsAllowed)) return false;
    BYTE* pool = Read<BYTE*>(kPhysicsPool);
    return pool && (*reinterpret_cast<DWORD*>(pool + 0x10) || (pool[0x14] & 1));
}
DWORD g_origSetSimMode = 0;   // trampoline to the original Car::SetSimMode
void SetSimMode(void* car, int mode) {
    if (g_origSetSimMode) reinterpret_cast<void(__thiscall*)(void*, unsigned)>(g_origSetSimMode)(car, unsigned(mode));
}
void RefreshTrackSection(void* car) {
    __try { reinterpret_cast<void(__fastcall*)(void*)>(kUpdateTrackSection)(car); } __except (EXCEPTION_EXECUTE_HANDLER) {}
}

bool IsPatrol(void* car) { return std::find(g_patrols.begin(), g_patrols.end(), car) != g_patrols.end(); }

// MW 0x408810 (the AI's sight test, within 200 m: 40000 = 200^2 at [0x890DB4]): a world ray (0x7854B0, flag 2 =
// barriers only) between the two points raised 0.5 m ([0x890634], MW's up axis = U2 z); the line counts as clear when
// nothing is hit or the hit lies within sqrt(0.5) m of the far point (squared distance < [0x890634]). U2 adaptation:
// U2 adaptation: plain ground/decks plus F2 walls supply occlusion. F2 alone misses the observed plain solid.
// F8 (U2 byte-3 flag 8, 2026-12-21 hidden count): ceilings, 99 % facing straight down (overpass / bridge undersides),
// surface 1; MW's barrier-only test has no counterpart, so they stay out of the sight test (diagnostic in DB16 only).
// B23 / live28 (2026-11-15): only steep polygons (|normal z| < 0.5) block, as MW's barriers are vertical strips (0x7732B0);
// ground and decks blocked the line over crests (48 of 95 lost nav lines in live28 had the nav over 1.5 m higher or lower),
// which MW's barrier-only test never does. The plain building walls P1 added stay.
// Beyond 200 m MW returns "blocked"; callers that keep their last value there do so themselves.
constexpr int kSightCollisionCats = worldray::CAT_PLAIN | worldray::CAT_F2 | worldray::STEEP_ONLY;
struct SightComparison { Vec3 a{}, b{}, hit{}; DWORD at = 0; int shots = 0; } g_sightComparison;
bool MwRayClear(Vec3 a, Vec3 b) {
    a.z += 0.5f;
    b.z += 0.5f;
    Vec3 h;
    if (!worldray::Hit(a, b, kSightCollisionCats, &h)) return true;
    const Vec3 r = b - h;
    const bool clear = r.x * r.x + r.y * r.y + r.z * r.z < 0.5f;
    static const bool compare = bgtest::On() && strstr(GetCommandLineA(), "-sightcompare");
    if (compare && !clear && GetTickCount() - g_sightComparison.at > 1000) {
        Vec3 oldHit{}; const bool oldBlocked = worldray::Hit(a, b, worldray::CAT_F2, &oldHit);
        if (!oldBlocked || Len(b - oldHit) * Len(b - oldHit) < 0.5f) {
            g_sightComparison.a = a; g_sightComparison.b = b; g_sightComparison.hit = h; g_sightComparison.at = GetTickCount();
            Log("P1 sight comparison: old-F2-clear=1 solid-clear=0 a=%.3f %.3f %.3f b=%.3f %.3f %.3f hit=%.3f %.3f %.3f plain=%d F8=%d endpoint-error=%.3f",
                a.x, a.y, a.z, b.x, b.y, b.z, h.x, h.y, h.z, int(worldray::Hit(a, b, worldray::CAT_PLAIN)),
                int(worldray::Hit(a, b, worldray::CAT_F8)), Len(b - h));
            if (g_sightComparison.shots < 4) {
                char path[80]; sprintf_s(path, "scripts\\shot_sightcompare_%02d.bmp", g_sightComparison.shots++); overlay::RequestShot(path);
            }
        }
    }
    return clear;
}

// The cops' sight line to the suspect: MW's ray test 0x408810 ([Pursuit] SightBlockedByBuildings = 0 turns it off).
// (Until P8 the mod's road corridor stood in: U2 road widths plus a steep-line rule.)
bool SightLineClear(const CarInfo& c, float d) {
    if (!g_cfg.sightBlocking) return true;
    if (d * d > 40000.0f) return false;
    return MwRayClear(c.pos, g_playerPos);
}

// MW AIVehicleCopCar::CanSeeTarget (0x416540, nfsmw AIVehicleCopCar.cpp :91) hidden latch: perp +0x2C IsHiddenFromCars
// (NF13 g_hidden), cop +0x7A8 mPerpHiddenFromMe. While the suspect is hidden, a cop that failed a check stays blind to it
// (early out); the flag clears at the first check made while the suspect isn't hidden, and is set by a failed check
// while it is.
std::set<void*> g_perpHiddenFromMe;
bool HiddenFromMe(void* car) {
    if (g_hidden && g_perpHiddenFromMe.count(car)) return true;
    g_perpHiddenFromMe.erase(car);
    return false;
}
bool HiddenLatch(void* car, bool sees) {
    if (!sees && g_hidden) g_perpHiddenFromMe.insert(car);
    return sees;
}

// MW AIVehicleCopCar::CanSeeTarget (0x416540, nfsmw AIVehicleCopCar.cpp :91) for a unit in a pursuit: out of sight at a
// 3-D distance >= the pursuit level's frontLOSdistance (+0xB0), or >= rearLOSdistance (+0xB8) with dot(rigid body forward,
// unit direction to the target) <= -0.3 (+0x7A4, ctor 0x43D270); out while IPursuit::PursuitMeterCanShowBusted is false
// (search mode displayed and at most 2.5 s since the switch: !mCoolDownMeterDisplayed || mPursuitMeterModeTimer > 2.5);
// else the world ray 0.5 m up (SightLineClear). Hidden latch as above. Until 2026-11-17 the mod split front / rear at
// 90 deg on the 2-D distance and had no search-mode gate. [Pursuit] LowHeatSightScale (default 1 = MW) scales both ranges.
bool CanSee(const CarInfo& c) {
    if (HiddenFromMe(c.car)) return false;
    const Vec3 toPlayer = g_playerPos - c.pos;
    const float d = sqrtf(toPlayer.x * toPlayer.x + toPlayer.y * toPlayer.y + toPlayer.z * toPlayer.z);
    const float scale = g_heat <= 2 ? g_cfg.lowHeatSightScale : 1.0f;   // ini [Pursuit] LowHeatSightScale
    Vec3 f = c.heading;
    if (const BYTE* rb = RigidBody(c.car)) { const float* r = reinterpret_cast<const float*>(rb + kRbMatrix); f = {r[0], r[1], r[2]}; }
    const float fl = sqrtf(f.x * f.x + f.y * f.y + f.z * f.z);
    const float dot = fl > 1e-4f && d > 1e-4f ? (f.x * toPlayer.x + f.y * toPlayer.y + f.z * toPlayer.z) / (fl * d) : 1.0f;
    if (d >= H().frontLOS * scale || (d >= H().rearLOS * scale && dot <= -0.3f)) return HiddenLatch(c.car, false);
    if (g_mode == Mode::Cooldown && g_searchTimer <= 2.5f) return HiddenLatch(c.car, false);   // PursuitMeterCanShowBusted
    return HiddenLatch(c.car, SightLineClear(c, d));
}

// MW AIVehicleCopCar IPursuitAI vt+0x7C, 0x416540, for a cop that isn't in a pursuit (a patrol): ranges far / near =
// 150 / 50 m (0x4165E8; a cop in a pursuit takes the pursuit level's +0xB0 / +0xB8 instead); out at d >= far, in at
// d < near, else in when dot(cop forward, unit direction to the target) > cop +0x7A4 = -0.3 (ctor 0x43D270); then the
// world ray 0x7854B0 from the cop to the target (SightLineClear: MwRayClear on U2's walls, P8). The early out on the
// perp's +0x2C (IsHiddenFromCars, NF13 g_hidden) with cop +0x7A8 (mPerpHiddenFromMe): HiddenFromMe / HiddenLatch.
bool HiddenFromMe(void* car);
bool HiddenLatch(void* car, bool sees);
bool MwPatrolCanSee(const CarInfo& c) {
    if (HiddenFromMe(c.car)) return false;
    return HiddenLatch(c.car, [&] {
    const Vec3 d = g_playerPos - c.pos;
    const float dist = sqrtf(d.x * d.x + d.y * d.y + d.z * d.z);
    if (dist >= 150.0f) return false;   // 0x43160000
    if (dist >= 50.0f) {                // 0x42480000
        Vec3 f = c.heading;
        const BYTE* body = ReadAt<const BYTE*>(c.car, kCarBody);   // rigid body forward (vt+0x34), matrix row +0x70
        if (body) { const float* r = reinterpret_cast<const float*>(body + 0x70); f = {r[0], r[1], r[2]}; }
        const float fl = sqrtf(f.x * f.x + f.y * f.y + f.z * f.z);
        if (fl < 1e-4f || (f.x * d.x + f.y * d.y + f.z * d.z) / (fl * dist) <= -0.3f) return false;   // 0xBE99999A
    }
    return SightLineClear(c, dist);
    }());
}

// MW 0x429EF0 (cop not in a pursuit, candidate vehicle = the player): engage (cop target = the candidate, Acquire
// 0x423860) when the cop sees it (vt+0x7C, 0x416540) and any of: the candidate is in a pursuit (IVehicleAI vt+0xA0);
// perp vt+0x5C (+0x68) > 0; a traffic hit (perp vt+0x54, +0x64) under 1 s ago; int(heat) (perp vt+4, +0x1C) >= 4; its
// speed (vt+0x90) >= 29.056772 m/s ([0x891694], 65 mph). Perp +0x68 (vt+0x5C) is the 911 timer: a 911 call
// (game event 0x66, handler 0x71EA00 -> 0x70AD40) raises it to Lifetime911 through perp vt+0x58 (0x408FC0, keeps the
// larger) and it runs down each update (g_911Left). Perp +0x64 = IPerpetrator::GetLastTrafficHitTime (nfsmw IAI.h,
// vt+0x54; AIVehicleCopCar.cpp:207: hittraffic = time > 0 && now - time < 1 s), written by AIPerpVehicle's collision
// handler (AIVehicle.cpp:2514) on a causality, intentional hit on a traffic car = g_lastTrafficHit (the mod: fast && fault).
bool MwEngageTest(const CarInfo& c, bool suspectInPursuit, const char** why) {
    if (!MwPatrolCanSee(c)) return false;
    const bool hitTraffic = g_lastTrafficHit > 0.0 && g_now - g_lastTrafficHit < 1.0;
    *why = suspectInPursuit ? "in pursuit" : g_911Left > 0.0f ? "911 call" : hitTraffic ? "hit traffic" : g_heat >= 4 ? "heat"
         : g_speed >= 29.056772f ? "speed" : nullptr;
    return *why != nullptr;
}

// ---- AI orders -----------------------------------------------------------------------------
// What a unit is doing in MW's terms (logs, debug overlay): its running formation goal, else its formation slot
// (IPursuitAI +0x20), else the default spread.
const char* UnitState(const Cop& c) {
    if (c.goal == mwai::GOAL_PIT) return "PIT";
    if (c.goal == mwai::GOAL_RAM) return "RAM";
    if (c.goal == mwai::GOAL_COLLAPSE) return "COLLAPSE";
    return c.inFormation ? kFormationNames[Clamp(g_formation, 0, 7)] : "SPREAD";
}

void Order(Cop& cop) {
    void* ai = CarAI(cop.car);
    if (!ai) return;
    // U2 adaptation: MW has no U2 AI goal (its units run the MW goals/actions ported here: c.goal, Ram, PursuitOffRoad,
    // Race), but a U2 traffic car without one drives as traffic whenever the mod isn't steering it. Every unit gets
    // U2's plain chase; the mod's old role goals (offset / rolling roadblock, §3b 1) steered units aside on their own.
    SetGoalChase(ai, g_playerCar);
    cop.lastOrder = g_now;
}

// MW's cop AI drives its cars through the car physics. U2's racer driver does the same and runs the cop goals
// (AIDriver +0x6FC), where U2's traffic driver only follows lanes: a unit gets it the way Player::AutoPilotOn
// (0x5FAE20) gives it to the player's car - driver type 3, full physics, the body's AI flag (+0x19) and the
// driver switched on (vtable +0x30).
void SetDriver(void* car, int type) {
    reinterpret_cast<void(__thiscall*)(void*, int)>(kSetDriverType)(car, type);
    if (BYTE* body = ReadAt<BYTE*>(car, kCarBody)) body[0x19] = type == DRIVER_AI_RACER;
    BYTE* ai = static_cast<BYTE*>(CarAI(car));
    if (!ai) return;
    reinterpret_cast<void(__thiscall*)(void*, int)>((*reinterpret_cast<void***>(ai))[0x30 / 4])(ai, 1);
    // then which way along its road segment (driver +0xC) the car points: velocity (+0x70), or heading (+0x90)
    // when slow; the segment's direction is two shorts (+0x18) scaled by [0x89CF08]
    BYTE* seg = *reinterpret_cast<BYTE**>(ai + 0xC);
    if (!seg) return;
    const float* v = reinterpret_cast<const float*>(static_cast<BYTE*>(car) + (ReadAt<float>(car, 0x430) <= Read<float>(0x784250) ? 0x90 : 0x70));
    float s = Read<float>(0x89CF08);
    ai[0x10] = float(*reinterpret_cast<short*>(seg + 0x18)) * s * v[0] + float(*reinterpret_cast<short*>(seg + 0x1A)) * s * v[1] > Read<float>(0x7D7D3C);
}

void UseRacerAI(Cop& cop) {
    if (!g_cfg.copRacerAI || CarDriverType(cop.car) == DRIVER_AI_RACER) return;
    cop.origDriver = CarDriverType(cop.car);
    if (PhysicsAvailable(cop.car) && ReadAt<int>(cop.car, kCarSimMode) != SIM_PHYSICS) SetSimMode(cop.car, SIM_PHYSICS);
    SetDriver(cop.car, DRIVER_AI_RACER);
}

void SetReactionScale(Cop& c, float s);
void Release(Cop& cop, bool carStillValid) {
    g_testCops.erase(cop.car); // normal release relinquishes DB7 ownership before pool reuse
    if (!carStillValid) return;
    SetReactionScale(cop, 1.0f);   // back to its own mass (MW collision reactions)
    if (cop.origDriver >= 0) SetDriver(cop.car, cop.origDriver);
    void* ai = CarAI(cop.car);
    if (!ai) return;
    int g = cop.origGoal;
    if (g != GOAL_TRAFFIC && g != GOAL_AMBIENT_TRAFFIC && g != GOAL_PARK) g = GOAL_AMBIENT_TRAFFIC;
    SetGoalType(ai, g);
}

void ReleaseAll() {
    for (auto& c : g_cops) if (!arrest::OwnsCar(c.car)) Release(c, InfoFor(c.car) != nullptr);
    for (auto& c : g_fleeingCops) Release(c, InfoFor(c.car) != nullptr);
    for (auto* list : {&g_cops, &g_fleeingCops}) for (auto& c : *list) { g_mwVehicles.erase(c.car); g_testCops.erase(c.car); }
    g_cops.clear();
    g_fleeingCops.clear();
}

int Rand16() { return int(Rand01() * 65536.0f); }   // MW bRandom (0x627320): 0..0xFFFF

// MW IPursuit vt+0x50 (AIPursuit 0x42BA50): the next unit's vehicle. None while the spawn timer (+0xCC) is still >= 0
// (+0xE8/+0xE9 gates: not mapped). Per roster entry (0x424110, AdjustedCopCounts) the allowance is its
// count minus the pursuit's vehicles of that name (list +0x8C/+0x90: units and fleeing units), at least 0; their total
// goes to +0x160 and none is picked when it is 0. Weight = chance (0 counts as 100), 0 without allowance and for the
// helicopter (MW's heli branch +0xD5: the mod has no helicopter, so it stays shut as when its gates are closed);
// support vehicles (IPursuit vt+0x4C: NF8's Rhinos) aren't in the per-vehicle list until their support ends;
// pick = rand16 x total weight >> 16 down the list. Returns the roster index, -1 for none.
// 0x424110 (nfsmw AIPursuit::GetAdjustedCopCounts): the roster scaled to the units the pursuit may have: the pool's
// (pool - lost, at least 0) or, in search mode (state 2), NumPatrolCars; at most the roster's own total (no cap: IPursuit
// vt+0x8C, its target is a vehicle). Down the roster each entry but the helicopter gets count x total / sum rounded
// (ftol 0x7C4B80 of + 0.5); an entry that gets 0 is left out (scaled 0), the others reduce total and sum.
void AdjustedCopCounts(int (&scaled)[16]) {
    const mw::HeatLevel& h = H();
    const int n = std::min(h.numCopTypes, 16);
    for (int& s : scaled) s = 0;
    {
        int rosterSum = 0;
        for (int i = 0; i < n; ++i) if (_stricmp(h.cops[i].vehicle, "copheli")) rosterSum += h.cops[i].count;
        int left = g_eng.state == 2 ? h.numPatrolCars : std::min(CopsAvailable(), rosterSum);
        int sumLeft = rosterSum;
        for (int i = 0; i < n; ++i) {
            if (!_stricmp(h.cops[i].vehicle, "copheli")) { scaled[i] = h.cops[i].count; continue; }
            if (sumLeft <= 0) break;
            const int k = int(float(h.cops[i].count * left) / float(sumLeft) + 0.5f);
            if (!k) continue;
            scaled[i] = k;
            left -= k;
            sumLeft -= h.cops[i].count;
        }
    }
}

int PickNextUnit() {
    if (g_spawnTimer >= 0.0f) return -1;
    const mw::HeatLevel& h = H();
    int allowance[16] = {}, weight[16] = {};
    int total = 0, sum = 0;
    const int n = std::min(h.numCopTypes, 16);
    int scaled[16];
    AdjustedCopCounts(scaled);
    for (int i = 0; i < n; ++i) {
        int units = 0;
        for (const auto* list : {&g_cops, &g_fleeingCops})
            for (const auto& c : *list)
                if (c.kind && !c.support && !_stricmp(c.kind->vehicle, h.cops[i].vehicle)) ++units;
        allowance[i] = std::max(scaled[i] - units, 0);
        total += allowance[i];
    }
    g_allowanceTotal = total;
    if (total == 0) return -1;
    for (int i = 0; i < n; ++i) {
        weight[i] = h.cops[i].chance ? h.cops[i].chance : 100;
        if (!_stricmp(h.cops[i].vehicle, "copheli") || !allowance[i]) weight[i] = 0;
        sum += weight[i];
    }
    int r = (Rand16() * sum) >> 16;
    for (int i = 0; i < n; ++i)
        if ((r -= weight[i]) < 0) return i;
    return -1;
}

// MW 0x419AE0: a patrol's vehicle (and the type of a cop whose car is no roster car): chance-weighted pick from the
// heat's roster without the helicopter (weight = chance as it is), rand16 x total >> 16; nullptr for none (0x426610
// then takes "copmidsize").
const mw::CopType* PickPatrolType() {
    const mw::HeatLevel& h = H();
    int sum = 0;
    for (int i = 0; i < h.numCopTypes; ++i) if (_stricmp(h.cops[i].vehicle, "copheli")) sum += h.cops[i].chance;
    int r = (Rand16() * sum) >> 16;
    for (int i = 0; i < h.numCopTypes; ++i)
        if (_stricmp(h.cops[i].vehicle, "copheli") && (r -= h.cops[i].chance) < 0) return &h.cops[i];
    return nullptr;
}

// MW 0x423DF0 (AIPursuit add-unit, this = +0x38), the spawn timer part: before the count of units added (+0x148) is
// raised, fewer than 3 so far and not in search mode (nfsmw AIPursuit.cpp:790: mPursuitStatus != PS_COOL_DOWN; B84) ->
// TimeBetweenFirstFourSpawn, else TimeBetweenCopSpawn,
// where with an allowance total (+0x170) above 2 every second reset is 0.2 s (toggle +0x180).
void SpawnTimerOnUnitAdded() {
    const mw::HeatLevel& h = H();
    if (g_spawned < 3 && g_eng.state != 2) { g_spawnTimer = h.timeBetweenFirstFourSpawn; return; }
    g_spawnTimer = h.timeBetweenCopSpawn;
    if (g_allowanceTotal > 2) {
        if (!g_quickSpawnToggle) g_quickSpawnToggle = true;
        else { g_spawnTimer = 0.2f; g_quickSpawnToggle = false; }
    }
}

int MaxActiveCops() {
    int n = 0;
    const mw::HeatLevel& h = H();
    for (int i = 0; i < h.numCopTypes; ++i) if (strcmp(h.cops[i].vehicle, "copheli") != 0) n += h.cops[i].count;
    return std::min(n, kMaxCopsInWorld);
}

// Rotates a car 180 degrees about its up axis, keeping its speed: the physics body's matrix
// (forward +0x70, side +0x80) and velocity (+0xC0) plus the car's copies (+0x90/+0xA0, +0xD0/+0xE0,
// velocity +0x70).
bool TurnAround(void* carPtr) {
    __try {
        BYTE* car = static_cast<BYTE*>(carPtr);
        BYTE* body = *reinterpret_cast<BYTE**>(car + kCarBody);
        if (!body) return false;
        auto flipXY = [](BYTE* p) { float* f = reinterpret_cast<float*>(p); f[0] = -f[0]; f[1] = -f[1]; };
        flipXY(body + 0x70); flipXY(body + 0x80); flipXY(body + 0xC0);
        flipXY(car + 0x90); flipXY(car + 0xA0); flipXY(car + 0xD0); flipXY(car + 0xE0); flipXY(car + 0x70);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

// ---- police driver ----------------------------------------------------------------------------
// U2 moves traffic with a lane follower, not with physics: velocity writes are ignored, while position
// writes stick (tested in game). So units in a pursuit are driven by the mod: a route to the suspect
// over U2's road network (roads.cpp, A*), a look-ahead point on it, a heading turned toward that point
// at a limited rate, and the car's position advanced along its heading at the unit's own speed, with
// the height taken from the road (node elevation) or the suspect. Close to the suspect the unit heads
// for its formation slot (or the suspect itself) directly.
//
// How hard the unit accelerates, how fast it goes, brakes and corners comes from its car's handling data
// (CarTypeInfo; the cop type carries a racer's, [Pursuit] CopPhysics): mass +0x220 (t), final drive +0x2C8,
// gears +0x2E8 (six, 0 = none), idle/shift/max rpm +0x300/+0x304/+0x308, torque curve +0x310 (9 points, kNm,
// idle to max rpm), speed limiter +0x3A0 (mph, racers only) and tyre grip +0x1EC/+0x20C (front/rear). Grip is
// taken relative to an average U2 racer (1.68): 1 g of traction and the driver's braking and cornering at that.
struct Perf {
    bool ok = false;
    float mass, finalDrive, gears[6], idle, shift, maxRpm, torque[9], top, grip, drag;
    float staticGrip;   // min(front, rear) static grip coefficient (+0x1EC / +0x20C), B69 RacePotentialsNow
    float torTable[10] = {}, torTop = 0;   // MW AccelTor (0x673810) of this car: FillAccelTor / AccelTor
    int numGears;
};
constexpr float kWheelRadius = 0.33f;   // m (U2's tyre size isn't in the handling data)
constexpr float kAverageGrip = 1.68f;
int ReadTypeIndex(void* car, int ptrOff, int off);
extern int g_typeOffset, g_typePtrOffset, g_copTypeIndex;

float EngineAccel(const Perf& p, float v) {   // m/s^2 from the engine at speed v, best gear below the shift rpm
    float wheelRpm = fabsf(v) / (2.0f * 3.14159265f * kWheelRadius) * 60.0f, best = 0;
    for (int g = 0; g < p.numGears; ++g) {
        float rpm = std::max(p.idle, wheelRpm * p.gears[g] * p.finalDrive);
        if (rpm > (g + 1 < p.numGears ? p.shift : p.maxRpm)) continue;
        float x = Clamp((rpm - p.idle) / (p.maxRpm - p.idle), 0.0f, 1.0f) * 8.0f;
        int i = std::min(int(x), 7);
        float torque = (p.torque[i] + (p.torque[i + 1] - p.torque[i]) * (x - i)) * 1000.0f;
        best = std::max(best, torque * p.gears[g] * p.finalDrive / (kWheelRadius * p.mass));
    }
    return std::min(best, 9.81f * p.grip);   // traction
}
float Accel(const Perf& p, float v) { return std::max(0.0f, EngineAccel(p, v) - p.drag * v * v); }

// MW's player side of AIActionRace::GetPotentialAcceleration (0x422080 -> AccelTor = the 0x673810 table, the same
// formula tools/gen_copphysics.py ports for the cop side): mean torque 0x673120 from the peak-torque rpm 0x66C180 to the
// red line, per forward gear the force torque x final x ratio x efficiency / radius at the gear's red-line speed
// red / (final x ratio) x radius x 2pi/60, acceleration (force - DRAG_COEFFICIENT v^2) / MASS (the speed where it reaches
// 0 interpolated between gears), the gear points' piecewise-linear graph (0x653790) sampled at i x top / 9 into 10
// entries, read back by speed. No traction cap. (B91 live 2026-11-24: the mod's own model - best gear's instantaneous
// torque, traction cap, drag fitted to zero at the top speed - planned the cops' ramp 20-40 % under MW's.) U2 stand-ins:
// U2's torque curve (9 points idle..max rpm, kNm, upgrades applied) without MW's induction boost, red line = U2's shift
// rpm, radius kWheelRadius, gear efficiency 1 (MW's cop transmissions), DRAG_COEFFICIENT = MW chassis/default 0.3.
void FillAccelTor(Perf& p) {
    const float red = p.shift;
    const float step = (p.maxRpm - p.idle) / 8.0f;
    float rpm = p.idle, best = 0.0f, peak = p.idle;   // 0x66C180
    for (int k = 0; k < 9; ++k, rpm += step) if (best < p.torque[k]) { best = p.torque[k]; peak = rpm; }
    peak = Clamp(std::min(peak, red), p.idle, red);
    float total = 0.0f, count = 0.0f;   // 0x673120 (torque converter weight 1 at and above the peak)
    rpm = p.idle;
    for (int k = 0; k < 9; ++k) {
        if (peak <= rpm) { total += p.torque[k] * 1000.0f; count += 1.0f; }
        rpm += step;
        if (red <= rpm) break;
    }
    const float torque = count > 0.0f ? total / count : 0.0f;
    constexpr float kDrag = 0.3f;   // MW chassis/default DRAG_COEFFICIENT
    float pv[6], pa[6], top = 0.0f, lastV = 0.0f, lastA = 0.0f;
    int n = 0;
    for (int g = 0; g < p.numGears; ++g) {
        const float gr = p.finalDrive * p.gears[g];
        if (gr <= 0.0f) break;
        const float force = (1.0f / kWheelRadius) * gr * torque;
        float spd = (red / gr) * kWheelRadius * 0.10471976f;
        float acc = (force - spd * kDrag * spd) / p.mass;
        if (acc <= 0.0f) {
            if (lastA <= 0.0f) break;
            spd = (spd - lastV) * (1.0f - lastA / (lastA - acc)) + lastV;
            acc = 0.0f;
        }
        lastV = spd; lastA = acc;
        top = std::max(top, spd);
        pv[n] = spd; pa[n] = acc; ++n;
    }
    p.torTop = top;
    for (int i = 0; i < 10; ++i) {
        const float x = i * top / 9.0f;
        float y = n ? pa[0] : 0.0f;
        if (n && x >= pv[n - 1]) y = pa[n - 1];
        else for (int j = 0; j + 1 < n; ++j)
            if (pv[j] <= x && x < pv[j + 1]) { y = (x - pv[j]) / (pv[j + 1] - pv[j]) * (pa[j + 1] - pa[j]) + pa[j]; break; }
        p.torTable[i] = y;
    }
}
float AccelTor(const Perf& p, float v) {
    return p.torTop > 0.0f ? mwai::Table(p.torTable, 10, 0.0f, 9.0f / p.torTop, fabsf(v)) : Accel(p, v);
}

// Perf from a handling block in CarTypeInfo layout (e = the type entry, or a car's own block - 0x110).
bool FillPerf(Perf& p, const BYTE* e) {
    auto f = [e](int o) { return *reinterpret_cast<const float*>(e + o); };
    p.mass = f(0x220) * 1000.0f;
    p.finalDrive = f(0x2C8);
    p.numGears = 0;
    for (int g = 0; g < 6; ++g) if (f(0x2E8 + 4 * g) > 0) p.gears[p.numGears++] = f(0x2E8 + 4 * g);
    p.idle = f(0x300), p.shift = f(0x304), p.maxRpm = f(0x308);
    for (int i = 0; i < 9; ++i) p.torque[i] = f(0x310 + 4 * i);
    p.grip = (f(0x1EC) + f(0x20C)) * 0.5f / kAverageGrip;
    p.staticGrip = std::min(f(0x1EC), f(0x20C));
    if (p.mass < 100 || p.numGears == 0 || p.finalDrive <= 0 || p.maxRpm <= p.idle) return false;
    // top speed: the limiter, or the top gear at the shift rpm; drag makes the engine run out there
    p.top = f(0x3A0) > 0 ? f(0x3A0) / 2.237f
                         : p.shift / 60.0f / (p.gears[p.numGears - 1] * p.finalDrive) * 2.0f * 3.14159265f * kWheelRadius;
    p.drag = 0;
    p.drag = EngineAccel(p, p.top) / (p.top * p.top);
    FillAccelTor(p);
    p.ok = true;
    return true;
}
float ZeroTo100(const Perf& p) {
    float v = 0, s = 0;
    for (; v < 27.78f && s < 60.0f; s += 0.01f) v += Accel(p, v) * 0.01f;
    return s;
}

const Perf& PerfOf(void* car) {
    static Perf cache[64];
    static Perf none;
    int t = g_typeOffset >= 0 ? ReadTypeIndex(car, g_typePtrOffset, g_typeOffset) : g_copTypeIndex;
    if (t < 0 || t >= 64) return none;
    Perf& p = cache[t];
    if (p.ok) return p;
    if (!FillPerf(p, Read<const BYTE*>(kCarTypeTable) + t * kCarTypeStride)) { p = Perf{}; return none; }
    Log("unit car type %d: %.0f kg, top %.0f km/h, 0-100 %.1f s, grip x%.2f", t, p.mass, p.top * 3.6f, ZeroTo100(p), p.grip);
    return p;
}

// B69: the player's car as MW reads it (its own car, upgrades included: MW's AI interfaces on the player vehicle). U2
// keeps a car's handling in a block of its own: car+0x20 -> RideInfo (car+0x10) + 0x40, the simulator's +0x2C (hidden
// probe 2026-11-09: a copy apart from the type's +0x110, equal to it on the harness's stock car), in CarTypeInfo layout
// from +0x110 (field accessor 0x59B200). U2's upgrades are applied to such blocks: 0x599D90 takes the installed parts'
// deltas off mass (+0x110), tyre grip (+0xDC / +0xE0 / +0xFC / +0x100) and the torque curve (+0x200..), and its
// counterpart puts them on. Re-read every second (garage changes); the type's stock figures when the block isn't valid.
// MW IEngine::IsNOSEngaged (vt+0x20) of the suspect, read by AIActionPursuitOffRoad::Update (0x427040: QI 0x404020 on
// the target's IVehicleAI, then max acceleration x 0.2 [0x890864]). U2 adaptation: U2's IsNOSEngaged is 0x59FA30 on
// the car's engine part (car+0x40, as the NOS button handler 0x602BD0 -> 0x5EB560 reaches it from the player): +0x420
// = the time NOS was engaged, 0 / 0x7FFFFFFF when off (0x59FAF0 sets it, 0x592500 clears it). Read only: 0x59FA30 also
// releases an empty bottle, and U2 calls it every frame itself (engine, sound, effects).
bool PlayerNosEngaged() {
    if (!g_playerCar) return false;
    __try {
        const int t = *reinterpret_cast<const int*>(static_cast<const BYTE*>(g_playerCar) + 0x40 + 0x420);
        return t != 0 && t != 0x7FFFFFFF;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
// P13: the player's side of AIActionRace's NosTor (ComputePotentials 0x428450: Boost = max(Physics::Info::NosBoost(nos,
// tunings) - 1, 0), the lowest over the players). U2 adaptation: U2's NOS torque is the engine's 0x594300: torque x (1 +
// handling +0x2AC x the stage factor 0x7A1798[0x59FA30's stage]: 1.0 at a normal fill, 1.4 / 1.7 only for overfill), and
// U2's NOS parts add to +0x2AC (0x5997E0 +0x2B8), so Boost = +0x2AC of the player's own handling block (car+0x20, as
// PlayerPerf); 0 without a bottle (engine part car+0x40 +0x414 = 0 / 0x7FFFFFFF, U2's capacity read 0x5925B0), as MW's
// NosBoost of a car without NOS. -racenosboost=X (hidden tests: the harness car has no NOS) overrides it.
static float ForcedPlayerNosBoost() {
    const char* a = strstr(GetCommandLineA(), "-racenosboost=");
    return bgtest::On() && a ? float(atof(a + 14)) : -1.0f;
}
static float ReadPlayerNosBoost() {
    __try {
        const BYTE* car = static_cast<const BYTE*>(g_playerCar);
        const int bottle = *reinterpret_cast<const int*>(car + 0x40 + 0x414);
        if (bottle == 0 || bottle == 0x7FFFFFFF) return 0.0f;
        const BYTE* blk = *reinterpret_cast<const BYTE* const*>(car + 0x20);
        const float b = blk ? *reinterpret_cast<const float*>(blk + 0x2AC) : 0.0f;
        return b > 0.0f ? b : 0.0f;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return 0.0f; }
}
float PlayerNosBoost() {
    static const float forced = ForcedPlayerNosBoost();
    if (forced >= 0.0f) return forced;
    return g_playerCar ? ReadPlayerNosBoost() : 0.0f;
}
bool FillPerfSafe(Perf& p, const BYTE* e) {
    __try { return FillPerf(p, e); } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
const Perf& PlayerPerf() {
    static Perf tuned;
    static void* lastCar = nullptr;
    static double next = 0;
    static Perf none;
    if (!g_playerCar) return none;
    if (g_playerCar != lastCar || g_now >= next || g_now < next - 2.0) {
        lastCar = g_playerCar;
        next = g_now + 1.0;
        const BYTE* blk = ReadAt<const BYTE*>(g_playerCar, 0x20);   // = RideInfo (car+0x10) + 0x40, the simulator's +0x2C
        Perf p;
        if (blk && FillPerfSafe(p, blk - 0x110)) {
            const Perf& stock = PerfOf(g_playerCar);
            const float peak = *std::max_element(p.torque, p.torque + 9);
            const float oldPeak = tuned.ok ? *std::max_element(tuned.torque, tuned.torque + 9) : -1.0f;
            if (!tuned.ok || fabsf(peak - oldPeak) > 1e-4f || fabsf(p.mass - tuned.mass) > 1.0f || fabsf(p.staticGrip - tuned.staticGrip) > 1e-3f)
                Log("B69 player car (own handling block): %.0f kg, torque peak %.0f Nm, grip %.2f, top %.0f km/h, 0-100 %.1f s; "
                    "stock type: %.0f kg, %.0f Nm, grip %.2f, top %.0f km/h, 0-100 %.1f s", p.mass, peak * 1000.0f, p.staticGrip,
                    p.top * 3.6f, ZeroTo100(p), stock.mass, stock.ok ? *std::max_element(stock.torque, stock.torque + 9) * 1000.0f : 0.0f,
                    stock.staticGrip, stock.top * 3.6f, stock.ok ? ZeroTo100(stock) : 0.0f);
            if (!tuned.ok || fabsf(peak - oldPeak) > 1e-4f || fabsf(p.mass - tuned.mass) > 1.0f) {
                // L33: the acceleration the race ramp takes for the player (MW AccelTor, player side) per 20 km/h, to
                // compare with the measured acceleration (L33 player accel lines)
                char tab[400]; int n = 0;
                for (int k = 0; k <= 260; k += 20) n += sprintf_s(tab + n, sizeof(tab) - n, " %d:%.1f", k, AccelTor(p, k / 3.6f));
                Log("L33 player accel model (m/s2 at km/h):%s", tab);
            }
            tuned = p;
        } else tuned = Perf{};
    }
    return tuned.ok ? tuned : PerfOf(g_playerCar);
}

// ---- driving through U2's physics with MW's AI controls ----
// U2 keeps a car's controls in its navigator (car+0x30): +0x1E0 u16 steering angle (rad x 65536/2pi; U2's AI clamps
// it to +-45 deg, 0x405990), +0x20C gas, +0x214 brake, +0x210 handbrake. Every physics tick 0x5A2A60 (this+4 = the
// navigator) copies them into the car's physics (steer -> wheels +0x130, gas +0x128, brake +0x12C, gear request
// +0x1E4 -> +0x134). The mod's
// controls for a unit are written into its navigator inside that copy, so nothing else changes them in between.
struct NavControls { BYTE* nav; DWORD stamp; float gas, brake, handbrake; short steer; int gear; };
NavControls g_navControls[16];
void* g_stepProbeCar = nullptr;
void* g_gasCar = nullptr;     // -gaslog: the recorded unit (GASLOG per step, THINK per think) until g_gasUntil
double g_gasUntil = 0;   // -stepprobe: the probed unit; NavBridgeHook logs what its physics gets (STEPNAV)
DWORD g_origNavBridge = 0;
int g_bridgeCalls = 0, g_bridgeHits = 0;   // telemetry
// MW's drive step (0x408690: steering 0x42A390, gas / brake 0x42A0B0) runs every sim step, 1/180 s (MW log 2026-12-05:
// `MW step` dT 0.0056, ~180 calls per real second, several per drawn frame). U2 moves a car once per drawn frame, so at
// >= 180 fps each step gets a fresh speed, as in MW; at 60 fps three steps share one reading. The mod runs 1/60 (B23,
// 2026-10-26): 1/180 (2026-12-06..08) cut the cops in front at 180+ km/h to 6 % (live74; live73 at 1/60 42 %, MW heat 5
// 36 %), so the user chose 1/60 back (2026-12-08). Test option -step180 = MW's 1/180. Backlog capped at 4/60 s.
static float DriveStep() {
    static const float step = strstr(GetCommandLineA(), "-step180") ? 1.0f / 180.0f : 1.0f / 60.0f;
    return step;
}
constexpr float kDriveBacklog = 4.0f / 60.0f;
// drive stats (B23 / 60 Hz step): unit frames driven, frames at full lock, steering reversals (|frac| > 0.3 on both
// sides), gas <-> brake switches; logged and reset with the 30 s "frames:" line (pursuit::LogDriveStats). Rates are per
// unit-second of real frame time (until 2026-10-27 they assumed 180 fps: x3 too high at 60 fps).
int g_dsFrames = 0, g_dsLock = 0, g_dsFlips = 0, g_dsSwitch = 0;
double g_dsSecs = 0;
void DriveStatsLog() {
    if (g_dsFrames)
        Log("drive stats: %d unit frames, full lock %.1f%%, steering reversals %.2f / unit-s, gas<->brake %.2f / unit-s "
            "(%s)", g_dsFrames, 100.0 * g_dsLock / g_dsFrames, g_dsFlips / std::max(g_dsSecs, 1e-3), g_dsSwitch / std::max(g_dsSecs, 1e-3),
            strstr(GetCommandLineA(), "-perframe") ? "per frame" : DriveStep() > 0.01f ? "60 Hz" : "180 Hz");
    g_dsFrames = g_dsLock = g_dsFlips = g_dsSwitch = 0;
    g_dsSecs = 0;
}

void SetNavControls(void* car, float gas, float brake, float handbrake, float steerRad, bool reverseGear) {
    BYTE* nav = ReadAt<BYTE*>(car, 0x30);
    if (!nav) return;
    NavControls* slot = nullptr;
    for (auto& n : g_navControls)
        if (n.nav == nav || (!slot && GetTickCount() - n.stamp > 500)) { slot = &n; if (n.nav == nav) break; }
    if (!slot) return;
    const float kMaxWheel = 0.7853982f;   // U2's AI wheel limit (0x78449C)
    slot->nav = nav; slot->stamp = GetTickCount();
    slot->gas = gas; slot->brake = brake; slot->handbrake = handbrake;
    slot->steer = short(Clamp(steerRad, -kMaxWheel, kMaxWheel) * 10430.378f);   // 0x78423C
    slot->gear = reverseGear ? 0 : -1;
}

// Detour on 0x5A29A0 (thiscall mover): the movers' per-tick updates (0x5AAD20, 0x5AB190) call it right before
// copying the navigator's controls into the physics, so the controls written here are the ones copied. (0x5A2A60
// copies them too but runs only now and then.) U2's own AI keeps writing the navigator in between.
void __fastcall NavBridgeHook(BYTE* self) {
    reinterpret_cast<void(__fastcall*)(BYTE*)>(g_origNavBridge)(self);
    __try {
        BYTE* nav = *reinterpret_cast<BYTE**>(self + 4);
        // MW 0x68CFE0: clear controls and apply full brake even after driver replacement.
        // The hidden engine-only probe deliberately bypasses this brake override.
        if (g_engineCut && !g_engineProbe && ReadAt<void*>(self, 0x34) == g_playerCar) {
            *reinterpret_cast<float*>(nav + 0x20C) = 0;
            *reinterpret_cast<float*>(nav + 0x214) = 1;
            *reinterpret_cast<float*>(nav + 0x210) = 0;
            return;
        }
        if (nav && g_test.active && g_test.pedals && !g_test.preview && ReadAt<void*>(self, 0x34) == g_playerCar) {
            *reinterpret_cast<float*>(nav + 0x20C) = 0;
            *reinterpret_cast<float*>(nav + 0x214) = g_test.pedals == 1 ? 1.0f : 0.0f;
            *reinterpret_cast<float*>(nav + 0x210) = 0;
            return; // DB4 artificial input request; bust eligibility remains in UpdatePursuit
        }
        ++g_bridgeCalls;
        for (auto& n : g_navControls)
            if (n.nav == nav && nav && GetTickCount() - n.stamp < 500) {
                ++g_bridgeHits;
                if (g_stepProbeCar && ReadAt<void*>(self, 0x34) == g_stepProbeCar) {
                    // physics (mover +0x24) +0x128 gas / +0x12C brake: what the previous copy gave it (the copy follows this call)
                    const BYTE* phys = ReadAt<const BYTE*>(self, 0x24);
                    Log("STEPNAV sim %d nav gas %.2f brake %.2f -> writing gas %.2f brake %.2f | physics had gas %.2f brake %.2f",
                        *reinterpret_cast<int*>(kSimTicks), ReadAt<float>(nav, 0x20C), ReadAt<float>(nav, 0x214), n.gas, n.brake,
                        phys ? ReadAt<float>(phys, 0x128) : -1.0f, phys ? ReadAt<float>(phys, 0x12C) : -1.0f);
                }
                *reinterpret_cast<short*>(nav + 0x1E0) = n.steer;
                *reinterpret_cast<float*>(nav + 0x20C) = n.gas;
                *reinterpret_cast<float*>(nav + 0x214) = n.brake;
                *reinterpret_cast<float*>(nav + 0x210) = n.handbrake;
                // gear request (-> physics +0x134, used by the gearbox 0x5AB3xx): -1 = automatic through the forward
                // gears, 0 = reverse. U2 sets it only for human and racer drivers (0x407310: 2 or -1); a traffic
                // driver's stays 0, i.e. reverse.
                *reinterpret_cast<int*>(nav + 0x1E4) = n.gear;
                break;
            }
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
}

// PhysMov 0x5B5CC0 (mode 1) never calls 0x5A29A0: its tick 0x5B72D0 starts with 0x5AB990, then reads the navigator directly (gas /
// brake 0x5A49A0, 0x5A4D80; steering 0x5ABBF0). So the mod's controls (hidden test driver, DB4 pedals) are written before 0x5AB990.
// Not MW code: test bridge for the same navigator fields as NavBridgeHook, plus its bust brake (MW 0x68CFE0), which until 2026-11-07
// never reached the player's car: 0x5A29A0 isn't on PhysMov's path.
static DWORD g_origPhysMovControls = 0;
void PhysMovControlsBody(unsigned char* self) {
    __try {
        BYTE* nav = *reinterpret_cast<BYTE**>(self + 4);
        if (nav && g_engineCut && !g_engineProbe && ReadAt<void*>(self, 0x5C) == g_playerCar) {
            // MW 0x68CFE0: clear controls and apply full brake (mover+0x5C = car, PhysMov ctor 0x5B5CC0 param 5)
            *reinterpret_cast<float*>(nav + 0x20C) = 0;
            *reinterpret_cast<float*>(nav + 0x214) = 1;
            *reinterpret_cast<float*>(nav + 0x210) = 0;
            static int brakeLogs = 0;
            if (brakeLogs < 2) { ++brakeLogs; Log("NF2: bust brake on the player's PhysMov (MW 0x68CFE0)"); }
        } else if (nav && g_test.active && g_test.pedals && !g_test.preview && ReadAt<void*>(self, 0x5C) == g_playerCar) {
            *reinterpret_cast<float*>(nav + 0x20C) = 0;
            *reinterpret_cast<float*>(nav + 0x214) = g_test.pedals == 1 ? 1.0f : 0.0f;
            *reinterpret_cast<float*>(nav + 0x210) = 0;
        } else
            for (auto& n : g_navControls)
                if (n.nav == nav && nav && GetTickCount() - n.stamp < 500) {
                    *reinterpret_cast<short*>(nav + 0x1E0) = n.steer;
                    *reinterpret_cast<float*>(nav + 0x20C) = n.gas;
                    *reinterpret_cast<float*>(nav + 0x214) = n.brake;
                    *reinterpret_cast<float*>(nav + 0x210) = n.handbrake;
                    *reinterpret_cast<int*>(nav + 0x1E4) = n.gear;
                    break;
                }
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
    reinterpret_cast<void(__fastcall*)(unsigned char*)>(g_origPhysMovControls)(self);
}

// ---- MW WRoadNav on U2's roads (wroad.h, §3b 12) ----
void ToMWv(float x, float y, float z, float* m) {
    const float u[3] = {x, y, z};
    wroad::ToMW(u, m);
}
Vec3 FromMW(const float* m) {
    float u[3];
    wroad::ToU2(m, u);
    return {u[0], u[1], u[2]};
}
// A navigator put on the road at p facing d (0x7862D0: lateral offset kept, no direction weight) and advanced `dist`
// by type 2 with d as the wanted direction (0x77BBA0), as MW 0x430E60 walks a spawn spot; out = where it ends, dir = its
// direction there (U2 world).
bool NavWalk(Vec3 p, Vec3 d, float dist, wroad::Nav& n) {
    if (!wroad::Loaded()) return false;
    n.navType = 2;
    n.mode = 0;
    float P[3], D[3];
    ToMWv(p.x, p.y, p.z, P);
    ToMWv(d.x, d.y, d.z, D);
    if (!n.PlaceAt(P, D, false, 0.0f)) return false;
    if (dist > 0.0f) n.Advance(dist, D, 0.0f);
    return true;
}
bool NavWalk(Vec3 p, Vec3 d, float dist, Vec3* out, Vec3* dir) {
    wroad::Nav n;
    if (!NavWalk(p, d, dist, n)) return false;
    *out = FromMW(n.pos);
    Vec3 f = FromMW(n.fwd);
    float l = hypotf(f.x, f.y);
    *dir = l > 1e-4f ? Vec3{f.x / l, f.y / l, 0} : Vec3{d.x, d.y, 0};
    return true;
}
// A unit's own navigator (AIVehicle nav of a cop: mode 0, path buffer 0x76E2D0(1), vehicle half width 0x76F3D0).
float CarHalfWidth(void* car);
std::map<void*, std::shared_ptr<wroad::Nav>> g_spawnNavs;   // spawned units' navigators until DriveCop takes them
std::shared_ptr<wroad::Nav> NewUnitNav(void* car) {
    auto nav = std::make_shared<wroad::Nav>();
    nav->EnableBuffer(true);
    nav->mode = 0;
    nav->navType = 2;   // AIVehicle reset 0x416900 / AIActionRace begin 0x42EF90 (the copy 0x777660 doesn't carry it)
    nav->width = CarHalfWidth(car);
    return nav;
}

// IVehicleAI vt+0xA8 (0x442AF0) for the suspect: first the suspect's road tracking (0x442420, wroad::RoadTrack: its
// +0x140 nav kept where it is on the road by MW's road matcher 0x441C80), then every 0.33 s (0x890694) a navigator
// copied from that nav (vt+0xB4, 0x777660), mode 0, lane mask 3, type 2, is advanced with no wanted direction (straight
// on at junctions) by its speed x 7.8 s plus 8 m (0x890DBC), at most 500 m (0x8916D0); AIActionRace routes its cops to
// that point (+0x68, FindPath 0x788F30). With the pursuit's vt+0x124 (GetIsAJerk) set, 3.12 s instead of 7.8 s (0x442C0B /
// 0x442C21: 0x40F9999A / 0x4047AE15; L32 audit 2026-11-17, was always 7.8 s). g_suspectRoadDir = the
// tracked nav's direction (as 0x4141D0 sees it).
Vec3 g_raceTarget{}, g_suspectRoadDir{0, 1, 0};
bool g_raceTargetOk = false;
double g_raceTargetTime = -10;
wroad::RoadTrack g_suspectTrack;
void UpdateRaceTarget() {
    if (!wroad::Loaded()) return;
    Vec3 f = g_heading;
    if (BYTE* pb = g_playerCar ? ReadAt<BYTE*>(g_playerCar, kCarBody) : nullptr) {
        const float* r = reinterpret_cast<const float*>(pb + 0x70);
        float l = hypotf(r[0], r[1]);
        if (l > 0.1f) f = {r[0] / l, r[1] / l, 0};
    }
    float P[3], V[3], F[3];
    ToMWv(g_playerPos.x, g_playerPos.y, g_playerPos.z, P);
    ToMWv(g_vel.x, g_vel.y, g_vel.z, V);
    ToMWv(f.x, f.y, f.z, F);
    g_suspectTrack.Update(g_now, P, V, F);
    if (g_now - g_raceTargetTime < 0.33) return;
    g_raceTargetTime = g_now;
    const wroad::Nav& road = g_suspectTrack.nav;
    g_raceTargetOk = road.valid;
    if (!g_raceTargetOk) return;
    Vec3 rd = FromMW(road.fwd);
    float rl = hypotf(rd.x, rd.y);
    if (rl > 1e-4f) g_suspectRoadDir = {rd.x / rl, rd.y / rl, 0};
    const float sp = sqrtf(g_vel.x * g_vel.x + g_vel.y * g_vel.y + g_vel.z * g_vel.z);
    wroad::Nav ahead;
    ahead.CopyFrom(road, false);
    ahead.mode = 0;
    ahead.laneSel = 3;
    ahead.navType = 2;
    const float none[3] = {0, 0, 0};   // 0x8A2FB4
    static bool s_jerkLead = false;
    if (s_jerkLead != g_jerk.on) { s_jerkLead = g_jerk.on; Log("race target: lead %.2f s x suspect speed %.0f km/h (%s)", g_jerk.on ? 3.12f : 7.8f, sp * 3.6f, g_jerk.on ? "jerk, 0x442C21" : "0x442C0B"); }
    ahead.Advance(std::min(sp * (g_jerk.on ? 3.12f : 7.8f) + 8.0f, 500.0f), none, 0.0f);
    g_raceTarget = FromMW(ahead.pos);
    static double s_log = -100;   // test diagnostic: the tracking's matches and where its nav is
    if (g_now - s_log > 10.0) {
        s_log = g_now;
        Vec3 np = FromMW(road.pos);
        Log("suspect road: seg %d dir %d lane %+.1f, %.1f m from the car, target %.0f %.0f (%.0f m on); matches %d, misses %d",
            road.seg, int(road.dir), road.laneOff, hypotf(np.x - g_playerPos.x, np.y - g_playerPos.y), g_raceTarget.x,
            g_raceTarget.y, hypotf(g_raceTarget.x - g_playerPos.x, g_raceTarget.y - g_playerPos.y), g_suspectTrack.matches,
            g_suspectTrack.misses);
    }
}

// aivehicle/<car> AccelerationMultiplier (0xCC320329) of the unit's own MW car (mw_copcars.h), 1.05 (copmidsize) else.
float CopAccelMult(const CarInfo& ci) {
    for (const auto& m : mwcars::kCopCars) if (!_stricmp(m.name, ci.model)) return m.accelMult;
    return 1.05f;
}
// aivehicle/<car> MAXIMUM_AI_SPEED (km/h; MW 0x4141D0 reads [[IVehicleAI vt+0x94]+8]+8) and TopSpeedMultiplier (0xEC57E16B,
// 0x4141D0 / 0x40A5E0 callers) of the unit's own MW car (mw_copcars.h); copmidsize's 280 / 1.6 for a model not listed.
// L32 (2026-11-17): every unit used copmidsize's values before.
// -copai280 (hidden-test A/B only): the old copmidsize values for every unit.
bool CopAi280() { static const bool on = bgtest::On() && strstr(GetCommandLineA(), "-copai280"); return on; }
float CopMaxAiKmh(const CarInfo& ci) {
    if (!CopAi280()) for (const auto& m : mwcars::kCopCars) if (!_stricmp(m.name, ci.model)) return m.maxAiSpeed;
    return 280.0f;
}
float CopTopSpeedMult(const CarInfo& ci) {
    if (!CopAi280()) for (const auto& m : mwcars::kCopCars) if (!_stricmp(m.name, ci.model)) return m.topSpeedMult;
    return 1.6f;
}

// B69: MW AIActionRace::ComputePotentials in free roam (mw_copai.h RacePotentials): min(cop, player) grip and top speed.
// MW reads the player's MW car, upgrades included (GripTor / SpeedTor). U2 stand-ins from PlayerPerf (the car's own
// handling block, upgrades applied): StartGrip = its min static grip (U2's coefficient means MW's STATIC_GRIP x
// GRIP_SCALE, 1 on MW's racers); top speed as Ram / PursuitOffRoad; EndGrip's AerodynamicDownforce(top) / MASS = U2's
// own downforce per m/s measured on the player car (speedbreaker::PlayerDownforcePerMps, 0 until it has driven above
// 15 m/s) x top. The cop side: the unit's own MW car (CopPlannerOf).
// -raceowncar (hidden-test tool, B69 comparison): the pre-B69 planner (the cop's own MW figures, AccelerationMultiplier 1.05).
bool RaceOwnCar() {
    static const bool own = strstr(GetCommandLineA(), "-bgtest") && strstr(GetCommandLineA(), "-raceowncar");
    return own;
}
// The unit's own MW car's planner figures (mw_copphysics.h kCopPlanners), copmidsize for any other model.
const mwai::CopPlanner& CopPlannerOf(const CarInfo& ci) {
    for (const auto& p : mwai::kCopPlanners) if (!_stricmp(p.name, ci.model)) return p;
    return mwai::kCopPlanners[0];
}
mwai::RacePotentials RacePotentialsNow(const CarInfo& ci) {
    const mwai::CopPlanner& cop = RaceOwnCar() ? mwai::kCopPlanners[0] : CopPlannerOf(ci);
    mwai::RacePotentials r(cop);
    if (!g_playerCar || RaceOwnCar()) return r;
    const Perf& sp = PlayerPerf();
    if (!sp.ok || sp.staticGrip <= 0.0f) return r;
    const float df = speedbreaker::PlayerDownforcePerMps();
    const float start = sp.staticGrip, end = start * (1.0f + df * sp.top / 9.81f);
    r.startGrip = std::min(r.startGrip, start);
    r.endGrip = std::min(r.endGrip, end);
    r.top = std::min(r.top, sp.top);
    static float logged[16][3] = {};
    float* lg = logged[(&cop - mwai::kCopPlanners) & 15];
    if (fabsf(lg[0] - r.startGrip) > 0.02f || fabsf(lg[1] - r.endGrip) > 0.05f * lg[1] + 0.02f || fabsf(lg[2] - r.top) > 1.0f) {
        lg[0] = r.startGrip; lg[1] = r.endGrip; lg[2] = r.top;
        Log("B69 race potentials: player grip %.2f -> %.2f at top %.0f km/h (downforce %.4f m/s^2 per m/s); cop %s %.2f -> %.2f, %.0f km/h; "
            "used min: %.2f -> %.2f, %.0f km/h", start, end, sp.top * 3.6f, df, cop.name, cop.gripA, cop.gripB,
            cop.top * 3.6f, r.startGrip, r.endGrip, r.top * 3.6f);
    }
    return r;
}

// ---- MW avoidance inputs on U2 (mw_copai.h: CarPush 0x418A50, WallPush 0x412310, RoadEdgePush 0x406B70) ----
// U2 stand-ins: a vehicle's half-extents (MW vehicle vt+0x10) = CarTypeInfo +0x224 (full length, width) / 2, its matrix
// (vt+4) = the body rows +0x70 (forward) / +0x80 (side) and car +0x60, its velocity (vt+8) = the rigid body's (+0xA0),
// else the car's copy (+0x70) for cars outside physics.
bool CarCapsule(void* car, mwai::Capsule* out, mwai::V3* vel) {
    __try {
        BYTE* c = static_cast<BYTE*>(car);
        BYTE* ride = *reinterpret_cast<BYTE**>(c + 0x10);
        BYTE* body = *reinterpret_cast<BYTE**>(c + kCarBody);
        BYTE* types = Read<BYTE*>(kCarTypeTable);
        if (!ride || !body || !types) return false;
        const int t = *reinterpret_cast<int*>(ride);
        if (t < 0 || t >= 64) return false;
        const float* size = reinterpret_cast<const float*>(types + t * kCarTypeStride + 0x224);
        const float* f = reinterpret_cast<const float*>(body + 0x70);
        const float* sd = reinterpret_cast<const float*>(body + 0x80);
        const float* p = reinterpret_cast<const float*>(c + 0x60);
        *out = mwai::MakeCapsule({p[0], p[1], p[2]}, {f[0], f[1], f[2]}, {sd[0], sd[1], sd[2]}, size[0] * 0.5f, size[1] * 0.5f);
        BYTE* rb = RigidBody(car);
        const float* v = rb ? reinterpret_cast<const float*>(rb + kRbVelocity) : reinterpret_cast<const float*>(c + 0x70);
        *vel = {v[0], v[1], v[2]};
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

// MW 0x76F3D0: the nav's vehicle half width (+0x88, vehicle vt+0x10 dims x; 1 m without one) = CarTypeInfo +0x224 width / 2
float CarHalfWidth(void* car) {
    __try {
        BYTE* c = static_cast<BYTE*>(car);
        BYTE* ride = *reinterpret_cast<BYTE**>(c + 0x10);
        BYTE* types = Read<BYTE*>(kCarTypeTable);
        if (!ride || !types) return 1.0f;
        const int t = *reinterpret_cast<int*>(ride);
        if (t < 0 || t >= 64) return 1.0f;
        float w = reinterpret_cast<const float*>(types + t * kCarTypeStride + 0x224)[1] * 0.5f;
        return w > 0.3f && w < 3.0f ? w : 1.0f;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return 1.0f; }
}

// B78 (live23 2026-11-13): MW's avoidance list holds only active vehicles with a rigid body: AIVehicle::OnUpdateAvoidable
// (nfsmw AIVehicle.cpp:581) returns false unless IsActive() and GetRigidBody(), and AvoidableManager drops the grid node
// of such a car (AvoidableManager.cpp:89-104). U2: a car with a rigid body (sim mode 1 / 3) that isn't frozen. Until
// 2026-11-13 the mod counted every car U2 lists in the world, including the inactive traffic cars the MW traffic manager
// (P11) leaves frozen and undrawn (sim 0, no rigid body; live23 logged 63 near the player) and lane followers (sim 4).
// P14 (2026-11-21, user: MW cops sway round traffic, the mod's don't): U2's ordinary moving traffic is driven by the lane
// follower (sim 4, 0x59EC80), which has no rigid body, so B78's rigid-body test dropped every moving traffic car from both
// lists and units drove into traffic as if it wasn't there. In MW an active traffic car is an AIVehicle with a rigid body
// (MW traffic always runs physics), so it is avoidable: U2 adaptation, a lane follower counts as active (it is drawn and
// moving). CarCapsule / NavCarOf read its pose from the body and its velocity from car +0x70. IsActive() for a traffic car
// = not inactive in the MW traffic manager (TrafficHidden, AI +0x77D): hidden traffic can still sit in sim 4 for a while.
// That flag belongs to U2's traffic driver only (class 3, driver type 4), so the player's and the units' drivers are
// never read there (review 2026-11-21).
bool TrafficHidden(void* car);
bool Avoidable(void* car) {
    __try {
        if (!car) return false;
        const int sim = ReadAt<int>(car, kCarSimMode);
        const bool trafficDriver = CarClass(car) == 3 && CarDriverType(car) == DRIVER_TRAFFIC;
        return sim != SIM_FROZEN && !(trafficDriver && TrafficHidden(car)) && (sim == SIM_LANE || RigidBody(car) != nullptr);
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

bool Managed(void* car);

// B98 avoidance telemetry (user 2026-11-28: focus on avoidance), the same summary as the MW logger's `MW avoidance in
// 10 s` (tools/mwlog): per close-chase update the three avoidance terms (walls 0x412310, cars 0x423990, road edge
// 0x406B70) in km/h; a term is on above 1 km/h; per 10 s: updates, and per term how many were on, mean while on, largest.
struct AvoidStat { int on; double sum; float max; };
AvoidStat g_av[3];
int g_avUpdates = 0;
double g_avAt = -1;
void NoteAvoidance(float wall, float cars, float edge) {   // m/s
    if (g_avAt < 0) g_avAt = g_now;
    ++g_avUpdates;
    const float m[3] = {wall * 3.6f, cars * 3.6f, edge * 3.6f};
    for (int i = 0; i < 3; ++i)
        if (m[i] > 1.0f) { ++g_av[i].on; g_av[i].sum += m[i]; if (m[i] > g_av[i].max) g_av[i].max = m[i]; }
    if (g_now - g_avAt < 10.0) return;
    auto M = [](const AvoidStat& a) { return a.on ? float(a.sum / a.on) : 0.0f; };
    Log("avoidance in %.0f s (close chase, km/h): updates %d | walls on %d (mean %.0f, max %.0f) | separation on %d (mean %.0f, max %.0f) "
        "| road on %d (mean %.0f, max %.0f)", g_now - g_avAt, g_avUpdates, g_av[0].on, M(g_av[0]), g_av[0].max, g_av[1].on, M(g_av[1]),
        g_av[1].max, g_av[2].on, M(g_av[2]), g_av[2].max);
    memset(g_av, 0, sizeof(g_av)); g_avUpdates = 0; g_avAt = g_now;
}

// MW 0x423990: the sum of every listed vehicle's push (0x418A50) on the unit. MW's list (AI vt+0x6C, the vehicles near
// the unit: AvoidableManager neighbours) holds only active cars with a rigid body (B78, Avoidable); U2 stand-in for the
// neighbour test: every such car in the world and the player's (the push fades as (r/gap)^2 anyway).
// g_lastPushCar / g_lastPush: the car giving the largest push in the last call (B78 diagnostic).
void* g_lastPushCar = nullptr;
float g_lastPush = 0.0f;
mwai::V3 CarAvoidance(void* self, float p4, float p5) {
    mwai::Capsule me;
    mwai::V3 myVel;
    mwai::V3 sum{0, 0, 0};
    g_lastPushCar = nullptr; g_lastPush = 0.0f;
    if (!CarCapsule(self, &me, &myVel)) return sum;
    auto add = [&](void* other) {
        mwai::Capsule o;
        mwai::V3 ov;
        if (other && other != self && Avoidable(other) && CarCapsule(other, &o, &ov)) {
            const mwai::V3 push = mwai::CarPush(me, myVel, o, ov, p4, p5);
            const float l = mwai::Len(push);
            if (l > g_lastPush) { g_lastPush = l; g_lastPushCar = other; }
            sum = sum + push;
        }
    };
    for (const auto& c : g_cars) if (c.car && c.inWorld) add(c.car);
    add(g_playerCar);
    return sum;
}

// P14 diagnostic (2026-11-21): over 10 s, the Race nav updates' avoid lists (traffic cars by simulator), the cars that
// narrowed a unit's road (0x775BE0) by kind, how often the drive target was an avoidable occlusion (+0x5C), and a check
// of a lane follower's velocity (car +0x70) against its movement.
bool NavCarOf(void* car, wroad::NavCar* out);
void P14AvoidStats(const Cop& c, void* const* cars, int n, DWORD cutMask, bool avoidOccluded) {
    static int s_updates = 0, s_listTraffic = 0, s_listLane = 0, s_cutTraffic = 0, s_cutLane = 0, s_cutCop = 0, s_cutPlayer = 0,
               s_occluded = 0, s_velN = 0;
    static float s_velErr = 0, s_velSpd = 0, s_fwdCos = 0, s_aheadMin = 1e9f;
    static int s_ahead = 0;
    static double s_at = 0;
    ++s_updates;
    if (avoidOccluded) ++s_occluded;
    for (int i = 0; i < n && i < 32; ++i) {
        void* o = cars[i];
        if (!o) continue;
        const bool player = o == g_playerCar, cop = !player && Managed(o);
        const bool lane = ReadAt<int>(o, kCarSimMode) == SIM_LANE;
        if (!player && !cop) {
            ++s_listTraffic;
            if (lane) ++s_listLane;
            const CarInfo* oi = lane ? InfoFor(o) : nullptr;
            // a lane follower ahead of the unit within 3 m of its line, 60 m on (every update, not only sampled ones)
            if (oi && oi->speed > 3.0f) {
                const CarInfo* mi = InfoFor(c.car);
                if (mi && mi->speed > 3.0f) {
                    const Vec3 d = oi->pos - mi->pos, h = mi->vel * (1.0f / mi->speed);
                    const float along = d.x * h.x + d.y * h.y, side = fabsf(d.x * h.y - d.y * h.x);
                    if (along > 0.0f && along < 60.0f && side < 3.0f) { ++s_ahead; s_aheadMin = std::min(s_aheadMin, along); }
                }
            }
            if (lane && s_velN < 2000) {
                if (oi && oi->speed > 3.0f) {
                    const float* v = reinterpret_cast<const float*>(static_cast<BYTE*>(o) + 0x70);
                    s_velErr += Len(Vec3{v[0], v[1], v[2]} - oi->vel);
                    s_velSpd += oi->speed;
                    wroad::NavCar nc;
                    if (NavCarOf(o, &nc)) {   // the body's forward axis against the direction it moves (MW frame)
                        const float vl = sqrtf(nc.vel[0] * nc.vel[0] + nc.vel[2] * nc.vel[2]);
                        if (vl > 0.1f) s_fwdCos += (nc.fwd[0] * nc.vel[0] + nc.fwd[2] * nc.vel[2]) / vl;
                    }
                    ++s_velN;
                }
            }
        }
        if (cutMask & (1u << i)) {
            if (player) ++s_cutPlayer;
            else if (cop) ++s_cutCop;
            else { ++s_cutTraffic; if (lane) ++s_cutLane; }
        }
    }
    if (g_now - s_at < 10.0) return;
    s_at = g_now;
    Log("P14 avoid: %d race nav updates (unit %d last), traffic in the lists %d (lane followers %d); road narrowed by traffic %d "
        "(lane followers %d), police %d, player %d; avoidable occlusion %d; lane follower +0x70 vs moved: err %.1f m/s at %.1f m/s, "
        "body fwd . travel %.2f (%d); lane followers in a unit's line ahead (< 3 m, 60 m): %d, nearest %.0f m",
        s_updates, c.unit, s_listTraffic, s_listLane, s_cutTraffic, s_cutLane, s_cutCop, s_cutPlayer, s_occluded,
        s_velN ? s_velErr / s_velN : 0.0f, s_velN ? s_velSpd / s_velN : 0.0f, s_velN ? s_fwdCos / s_velN : 0.0f, s_velN,
        s_ahead, s_ahead ? s_aheadMin : 0.0f);
    s_fwdCos = 0; s_ahead = 0; s_aheadMin = 1e9f;
    s_updates = s_listTraffic = s_listLane = s_cutTraffic = s_cutLane = s_cutCop = s_cutPlayer = s_occluded = s_velN = 0;
    s_velErr = s_velSpd = 0;
}

// B78 diagnostic: a unit whose car push exceeds 5 m/s names the car (at most once a second per unit).
void LogBigPush(const Cop& c, const char* action) {
    static std::map<void*, double> last;
    if (g_lastPush < 5.0f || !g_lastPushCar) return;
    double& t = last[c.car];
    if (g_now - t < 1.0) return;
    t = g_now;
    const CarInfo* oi = InfoFor(g_lastPushCar);
    const CarInfo* mi = InfoFor(c.car);
    Log("B78 push: unit %d (%s) pushed %.1f m/s by %s %p (%s, sim %d, %.0f km/h, %.1f m away)", c.unit, action, g_lastPush,
        g_lastPushCar == g_playerCar ? "the player" : Managed(g_lastPushCar) ? "a police car" : "traffic", g_lastPushCar,
        oi ? oi->model : "?", ReadAt<int>(g_lastPushCar, kCarSimMode), oi ? oi->speed * 3.6f : 0.0f,
        oi && mi ? Len(oi->pos - mi->pos) : -1.0f);
}

// A car for WRoadNav's car avoidance (0x775BE0, wroad::NavCar, MW frame). U2 stand-ins as CarCapsule: matrix rows =
// body +0x80 (side) / +0x90 (up) / +0x70 (forward), position car +0x60, half extents = CarTypeInfo +0x224 (length, width,
// height) / 2, velocity = the rigid body's (else the car's copy +0x70).
bool NavCarOf(void* car, wroad::NavCar* out) {
    __try {
        BYTE* c = static_cast<BYTE*>(car);
        BYTE* ride = *reinterpret_cast<BYTE**>(c + 0x10);
        BYTE* body = *reinterpret_cast<BYTE**>(c + kCarBody);
        BYTE* types = Read<BYTE*>(kCarTypeTable);
        if (!ride || !body || !types) return false;
        const int t = *reinterpret_cast<int*>(ride);
        if (t < 0 || t >= 64) return false;
        const float* size = reinterpret_cast<const float*>(types + t * kCarTypeStride + 0x224);
        BYTE* rb = RigidBody(car);
        const float* v = rb ? reinterpret_cast<const float*>(rb + kRbVelocity) : reinterpret_cast<const float*>(c + 0x70);
        wroad::ToMW(reinterpret_cast<const float*>(c + 0x60), out->pos);
        wroad::ToMW(v, out->vel);
        wroad::ToMW(reinterpret_cast<const float*>(body + 0x80), out->right);
        wroad::ToMW(reinterpret_cast<const float*>(body + 0x90), out->up);
        wroad::ToMW(reinterpret_cast<const float*>(body + 0x70), out->fwd);
        out->dims[0] = size[1] * 0.5f;
        out->dims[1] = size[2] > 0.3f && size[2] < 6.0f ? size[2] * 0.5f : 0.7f;
        out->dims[2] = size[0] * 0.5f;
        out->speed = sqrtf(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

// MW 0x775A20: the vehicles near a unit (its AI's list, vt+0x6C, at most 0x20) for 0x775BE0. U2 stand-in as
// CarAvoidance: every avoidable car (B78) in the world and the player's, nearest first.
// WRoadNav::FetchAvoidables (nfsmw WRoadNetwork.cpp:1629): a cop in formation (IPursuitAI::GetInFormation) leaves out
// its pursuit's target and the other cops of that pursuit that are in formation, so its road isn't narrowed round the
// suspect it is driving past to a slot ahead, nor round the block's other cars (rolling block, user 2026-11-21: the side
// cars held beside the player instead of lining up in front; live36 rolling-block units sat a median 0-9 m alongside or
// behind, short of their 14 m slots). U2 stand-in: every managed unit is in the player's pursuit.
int NavCarsNear(void* self, const float* pos, wroad::NavCar* out, int max, void** carsOut = nullptr) {
    std::vector<std::pair<float, void*>> cars;
    bool formationCop = false;
    static const bool noFilter = strstr(GetCommandLineA(), "-noformfilter") != nullptr;   // A/B test: the old (filterless) list
    if (g_mode != Mode::Idle && !noFilter)
        for (const auto& c : g_cops) if (c.car == self) { formationCop = c.inFormation; break; }
    auto skipForFormation = [&](void* car) {
        if (!formationCop) return false;
        if (car == g_playerCar) return true;
        for (const auto& c : g_cops) if (c.car == car) return c.inFormation;
        return false;
    };
    auto add = [&](void* car) {
        if (!car || car == self || !Avoidable(car) || skipForFormation(car)) return;
        const float* p = reinterpret_cast<const float*>(static_cast<BYTE*>(car) + 0x60);
        cars.push_back({(p[0] - pos[0]) * (p[0] - pos[0]) + (p[1] - pos[1]) * (p[1] - pos[1]), car});
    };
    for (const auto& c : g_cars) if (c.car && c.inWorld) add(c.car);
    add(g_playerCar);
    std::sort(cars.begin(), cars.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    int n = 0;
    for (const auto& c : cars) {
        if (n >= max) break;
        if (NavCarOf(c.second, &out[n])) {
            if (carsOut) carsOut[n] = c.second;
            ++n;
        }
    }
    return n;
}

int g_rejoins = 0;   // B126: RejoinRoad re-placements this session (log)

// B126 diagnostic: what stopped a police car: the walls around it and every car body near it, hidden cars' too (their
// drawn position +0x60, the body's own +0x3C +0xB0, its disable count +0x17, the rigid body's +0x20).
void LogStuckAround(const char* what, void* car, const Vec3& p) {
    worldray::LogAround(what, car, p, 6.0f);
    for (int i = 0; i < kMaxCars; ++i) {
        void* o = CarAt(i);
        if (!o || o == car) continue;
        BYTE* body = ReadAt<BYTE*>(o, kCarBody);
        BYTE* rb = RigidBody(o);
        const Vec3 at = CarPos(o), bp = body ? *reinterpret_cast<Vec3*>(body + 0xB0) : at, rp = rb ? *reinterpret_cast<Vec3*>(rb + 0x20) : bp;
        const float d = std::min(Len2D(at - p), std::min(Len2D(bp - p), Len2D(rp - p)));
        if (d > 12.0f) continue;
        Log("B126   car slot %d %p class %d driver %d sim %d: drawn %.1f %.1f %.1f, body %.1f %.1f %.1f off-count %d, rigid %.1f %.1f %.1f, %.1f m",
            i, o, CarClass(o), CarDriverType(o), ReadAt<int>(o, kCarSimMode), at.x, at.y, at.z, bp.x, bp.y, bp.z, body ? int(body[0x17]) : -1,
            rp.x, rp.y, rp.z, d);
    }
}

// MW 0x412310: from the unit's position (vt+0x20, no height offset) a world ray (0x7854B0, flag 2) along its velocity,
// min(speed + 10, 80) m long; the push from the hit's distance and normal (mwai::WallPush). U2 adaptation: worldray::Hit
// on U2's flag-2 wall polygons (P8; until then the road edges stood in), normal as MW's barrier test gives it.
mwai::V3 WallAvoidance(const float pos[3], const float vel[3]) {
    const mwai::V3 v{vel[0], vel[1], vel[2]};
    const float sp = mwai::Len(v);
    if (sp < 2.0f) return {0, 0, 0};
    const float len = mwai::WallRayLength(sp);
    const Vec3 a{pos[0], pos[1], pos[2]}, b{pos[0] + vel[0] / sp * len, pos[1] + vel[1] / sp * len, pos[2] + vel[2] / sp * len};
    Vec3 h, n;
    if (!worldray::Hit(a, b, worldray::CAT_F2, &h, &n)) return {0, 0, 0};
    const Vec3 r = h - a;
    return mwai::WallPush(v, sqrtf(r.x * r.x + r.y * r.y + r.z * r.z), {n.x, n.y, n.z});
}

// MW 0x406B70: the unit's road navigator (+0x48 vt+0x48) entry +0xC (WRoadNav::cur, 0x776600): span edges a (+0) and
// b (+8), road direction (+0x10), all (x, z) in MW's frame; L = (dir.z, -dir.x); from the left edge (car - a).L, from the
// right (b - car).L (car = vt+0x20). B3: this replaced the nearest road segment, which at corners and junctions is often
// the cross street. Fallback without a valid navigator: the nearest segment's edges from the route nodes' widths (+0x16
// on the (-dy, dx) side's opposite, +0x14 on it; U2 0x401B70); no road within 40 m: no push.
float g_edgeL = -1, g_edgeR = -1; int g_edgeSrc = 0;   // B67 telemetry: RoadEdgeAvoidance's last edge distances
mwai::V3 RoadEdgeAvoidance(const wroad::Nav* nav, const float pos[3], const float vel[3]) {
    g_edgeL = g_edgeR = -1; g_edgeSrc = 0;
    if (nav && nav->valid) {
        float m[3];
        wroad::ToMW(pos, m);
        const wroad::NavPoint& e = nav->cur;
        const float lx = e.dir[1], lz = -e.dir[0];
        const float fromLeft = (m[0] - e.a[0]) * lx + (m[2] - e.a[1]) * lz;
        const float fromRight = (e.b[0] - m[0]) * lx + (e.b[1] - m[2]) * lz;
        static int s_checks = 0, s_reversed = 0;   // test check: a is the left edge along L (span width > 0)
        if (++s_checks % 2000 == 0) Log("B3 road edge: %d of %d nav spans reversed; last left %.1f right %.1f", s_reversed, s_checks, fromLeft, fromRight);
        if (fromLeft + fromRight < 0.0f) ++s_reversed;
        const float lm[3] = {lx, 0.0f, lz};
        float lu[3];
        wroad::ToU2(lm, lu);
        g_edgeL = fromLeft; g_edgeR = fromRight; g_edgeSrc = 1;
        return mwai::RoadEdgePush({vel[0], vel[1], vel[2]}, {lu[0], lu[1], lu[2]}, fromLeft, fromRight);
    }
    if (!roads::Loaded()) return {0, 0, 0};
    roads::Point c{};
    float dx = 0, dy = 0, w14 = 0, w16 = 0;
    if (roads::NearestRoadPoint(pos[0], pos[1], pos[2], 40.0f, &c, &dx, &dy, &w14, &w16) >= 40.0f) return {0, 0, 0};
    const mwai::V3 lat{-dy, dx, 0.0f};
    const float off = (pos[0] - c.x) * lat.x + (pos[1] - c.y) * lat.y;
    g_edgeL = off + w16; g_edgeR = w14 - off; g_edgeSrc = 2;
    return mwai::RoadEdgePush({vel[0], vel[1], vel[2]}, lat, off + w16, w14 - off);
}

// ---- B23: AIActionPursuitOffRoad's drive-to nav (nfsmw AI/Actions/AIActionPursuitOffRoad.cpp) ----
// MW's off-road action owns the vehicle's drive-to nav while it runs; until 2026-11-15 the mod kept advancing Race's
// look-ahead (RaceNavPoint) during it, which at a ramp lay behind the barrier: the sight flag to it (0x415080) failed,
// OffRoad finished, Race took over, and the action and seek point flipped every update (live27, B23).
// The nav's sight flag as ResetDriveToNav ends (0x422610 -> 0x415080): from where the car will be in 0.65 s (0x8910E4)
// to the nav position, a world ray within 200 m (kept beyond, 0x408810); only with a valid nav (+0x50).
void RefreshSeesNav(Cop& c, const float pos[3], const float vel[3]) {
    if (!c.nav || !c.nav->valid) return;
    const Vec3 a{pos[0] + vel[0] * 0.65f, pos[1] + vel[1] * 0.65f, pos[2] + vel[2] * 0.65f};
    Vec3 b = FromMW(c.nav->pos);
    b.z += 0.4f;   // as the per-update flag's nav point (DriveCop)
    const float dx = b.x - a.x, dy = b.y - a.y, dz = b.z - a.z;
    if (dx * dx + dy * dy + dz * dz <= 40000.0f) c.mwSeesNav = MwRayClear(a, b);
}

// BeginAction (0x412200) / UpdateSeek's reset branch (0x420400 end): nav type 2 (+0x78, kTypeDirection), lane type 3
// (+0x80, kLaneCop), cookie trail on (0x76E2D0(1)) and reset (0x774230: 0x76E320's header reset, then 0x76EC70(3.0)),
// ResetDriveToNav(laneMode) (vt+0x50: 1 = SELECT_CURRENT_LANE on begin, 2 = SELECT_VALID_LANE on reset), which ends with
// the sight flag (0x415080).
void OffRoadNavReset(Cop& c, const float pos[3], const float vel[3], float hx, float hy, int laneMode) {
    wroad::Nav& nav = *c.nav;
    nav.navType = 2;
    nav.laneSel = 3;
    nav.EnableBuffer(true);
    nav.ClearBuffer();
    nav.PushPoint(3.0f);
    float P[3], F[3];
    ToMWv(pos[0], pos[1], pos[2], P);
    ToMWv(hx, hy, 0.0f, F);
    nav.ResetDriveTo(P, F, laneMode);
    RefreshSeesNav(c, pos, vel);
}

// UpdateSeek's nav part (0x420400 after the aim; source lines from "drivenav->SetRaceFilter"): blended = car + travel
// (mw_copai.h OffRoadTravel = blendedpos - position). Race filter (+0x51) = the target is racing and [0x9B3829]: off in
// a pursuit. With a valid nav: lane type 4 (kLaneCopReckless) from heat 3.0 ([0x890604]), else 3; the nav's forward
// offset to the aim along its direction (+0xBC) at least -5 m ([0x890DB8]): it steps 5 m ([0x890DA4], IncNavPosition
// 0x77BBA0, wanted direction = the seek direction) while more than 5 m remain, the rest is at least 0.1 ([0x890CD4]);
// the lane offset to the aim (side = (dir.z, 0, -dir.x) in MW's frame) + +0x2C4 snapped by SnapToSelectableLane
// (0x7749A0 = 0x76E340 on the nav's segment and direction); within 4 m ([0x890E98]) ChangeLanes(snap, 0) (0x778250),
// IncNavPosition(rest), UpdateOccludedPosition(true) (0x776600(1)), and the aim is pulled onto the occluded position
// (+0x164 when the cookie trail (+0x55) has an occlusion count (+0x58 / +0x5C), else the nav position) at the aim's
// distance (when over 1e-5, 0x8910CC). Otherwise the nav is reset (SELECT_VALID_LANE). Returns the new travel.
mwai::V3 OffRoadNavSeek(Cop& c, const float pos[3], const float vel[3], float hx, float hy, mwai::V3 travel, mwai::V3 facing) {
    using mwai::V3;
    wroad::Nav& nav = *c.nav;
    nav.f51 = false;   // +0x51 race filter
    bool reset = true;
    V3 blended{pos[0] + travel.x, pos[1] + travel.y, pos[2] + travel.z};
    if (nav.valid) {
        nav.laneSel = g_heat >= 3 ? 4 : 3;
        // the seek direction (0x420400's fStack_28): the suspect's velocity direction, its facing below 1 m/s (as OffRoadTravel)
        const float gv = sqrtf(g_vel.x * g_vel.x + g_vel.y * g_vel.y + g_vel.z * g_vel.z);
        V3 sd = gv >= 1.0f ? V3{g_vel.x / gv, g_vel.y / gv, g_vel.z / gv} : facing;
        float B[3], E[3];
        ToMWv(blended.x, blended.y, blended.z, B);
        ToMWv(sd.x, sd.y, sd.z, E);
        const float el = sqrtf(E[0] * E[0] + E[1] * E[1] + E[2] * E[2]);
        if (el > 1e-5f) for (float& e : E) e /= el;
        float off[3], dir[3];
        auto measure = [&] {
            const float dl = sqrtf(nav.fwd[0] * nav.fwd[0] + nav.fwd[1] * nav.fwd[1] + nav.fwd[2] * nav.fwd[2]);
            for (int k = 0; k < 3; ++k) { dir[k] = dl > 1e-6f ? nav.fwd[k] / dl : 0.0f; off[k] = B[k] - nav.pos[k]; }
            return off[0] * dir[0] + off[1] * dir[1] + off[2] * dir[2];
        };
        float inc = measure();
        int steps = 0;
        if (inc >= -5.0f) {
            while (5.0f < inc) {
                nav.Advance(5.0f, E, 0.0f);
                inc = measure();
                if (++steps > 200) break;   // U2 safety (not in MW): at most 1 km of 5 m steps per update
            }
            if (inc < 0.1f) inc = 0.1f;
            float side[3] = {dir[2], 0.0f, -dir[0]};
            const float sl = sqrtf(side[0] * side[0] + side[2] * side[2]);
            if (sl > 1e-6f) { side[0] /= sl; side[2] /= sl; }
            const float laneOffset = off[0] * side[0] + off[1] * side[1] + off[2] * side[2] + nav.laneOff;
            const float snap = nav.PickLane(laneOffset, nav.seg, nav.dir);
            if (fabsf(snap - laneOffset) < 4.0f) {
                nav.SetLaneOffset(snap, 0.0f);
                reset = false;
                nav.Advance(inc, E, 0.0f);
                float Pm[3], Vm[3];
                ToMWv(pos[0], pos[1], pos[2], Pm);
                ToMWv(vel[0], vel[1], vel[2], Vm);
                wroad::NavCar self{}, nearCars[32];   // 0x776600(1)'s car avoidance, as DriveCop sets it for Race
                const int nearCount = NavCarOf(c.car, &self) ? NavCarsNear(c.car, pos, nearCars, 32) : 0;
                nav.self = nearCount > 0 ? &self : nullptr;
                nav.others = nearCars;
                nav.otherCount = nearCount;
                nav.Update(true, Pm, Vm);
                nav.self = nullptr;
                nav.others = nullptr;
                nav.otherCount = 0;
                const Vec3 occ = FromMW(nav.hasBuffer && (nav.sideL || nav.sideR) ? nav.aim : nav.pos);
                V3 oo{occ.x - pos[0], occ.y - pos[1], occ.z - pos[2]};
                const float ol = mwai::Len(oo);
                if (ol > 1e-5f) oo = oo * (mwai::Len(travel) / ol);
                blended = V3{pos[0] + oo.x, pos[1] + oo.y, pos[2] + oo.z};
            }
        }
    }
    if (reset) OffRoadNavReset(c, pos, vel, hx, hy, 2);
    {   // B23 telemetry: how the nav upkeep ends (kept / reset), every 10 s
        static int s_kept = 0, s_reset = 0; static double s_at = 0;
        (reset ? s_reset : s_kept)++;
        if (g_now - s_at > 10.0) { s_at = g_now; Log("B23 off-road nav: %d kept, %d reset in 10 s", s_kept, s_reset); s_kept = s_reset = 0; }
    }
    return V3{blended.x - pos[0], blended.y - pos[1], blended.z - pos[2]};
}

mwai::V3 HeadOnRamSeek(const float* own, float ownSpeed, const float* tgt, const float* tv);
void* g_pitCar = nullptr;   // -dbpittest: the trial's unit (TestPit)
int CopWheelsOnGround(const BYTE* rb);   // L32 (defined with g_copBodies)
void TrafficStep(void* carp, const CarInfo& ci, PatrolDrive& pd, const float* targetDir, bool searchSpeeds, bool stepDue, int unit);
// L36 port fix (user 2026-11-21: rolling block side cars held beside the player instead of lining up in front): MW runs
// AIActionPursuitOffRoad::Update and AIActionRam::Update, their performance_limiter ramps included (nfsmw AIAction.cpp:20,
// speed.exe 0x40A5E0), in the cop's think task (2026-12-05: every 8 MW sim steps = 0.0444 s, see config.h; AIVehiclePursuit 0x43B1C0 -> 0x43ADA0(0.125)), as L33 found
// for AIActionRace. The mod stepped both ramps every frame on U2's per-frame speed, whose one-frame dips (L33: -26..-59
// m/s2 on full gas) pull the limiter down to the car's own speed ((limit - speed) / 5 km/h squared), so the wanted
// speed stayed a few km/h over the unit's own and it couldn't pull 14 m ahead to its slot. True on the frame the action
// outputs are sampled ([Pursuit] CopThinkInterval, the same test as the Race ramp; 0 / -perframeai: every frame).
// B91 diagnostic (hidden `-b91why`, test tool, not a port): the mod's close chase logged with the MW logger's terms
// (tools/mwlog/mwpursuitlog.cpp `MW close unit` / `MW close why` / `MW pass` / `MW block share`), for a like-for-like
// comparison with MW run 8. Suspect frame = its velocity's direction (its heading under 1 m/s), as MW's seek 0x420400;
// along + ahead, side + right; vectors in km/h. Same rules as the MW logger: passes with -3 / +3 m bands, |side| < 12 m,
// a break on a >= 1 s gap or a >= 15 m jump; share per formation with the slot >= 10 m ahead and the suspect >= 60 km/h
// (in front >= 8 m, beside > -5 m, behind).
bool B91On() { static const bool on = strstr(GetCommandLineA(), "-b91why") != nullptr; return on; }
void B91Frame(float* fx, float* fy, float* sspeed) {
    *sspeed = hypotf(g_vel.x, g_vel.y);
    if (*sspeed >= 1.0f) { *fx = g_vel.x / *sspeed; *fy = g_vel.y / *sspeed; }
    else { const float hl = std::max(hypotf(g_heading.x, g_heading.y), 1e-4f); *fx = g_heading.x / hl; *fy = g_heading.y / hl; }
}
int g_b91Share[8][3] = {}; int g_b91Ahead = 0, g_b91Behind = 0; double g_b91ShareAt = -1;
void B91Pass(Cop& c, const float* pos, float ownKmh, const char* mode) {
    if (!B91On()) return;
    float fx, fy, ss;
    B91Frame(&fx, &fy, &ss);
    const float dx = pos[0] - g_playerPos.x, dy = pos[1] - g_playerPos.y, along = dx * fx + dy * fy, side = dx * fy - dy * fx;
    if (c.b91AlongAt < 0 || g_now - c.b91AlongAt >= 1.0 || fabsf(along - c.b91Along) >= 15.0f) c.b91Band = 0;
    const int band = along >= 3.0f ? 1 : along <= -3.0f ? -1 : 0;
    if (band && c.b91Band && band != c.b91Band && fabsf(side) < 12.0f) {
        const bool ahead = band > 0;
        if (ahead) ++g_b91Ahead; else ++g_b91Behind;
        Log("B91 pass: unit %d (%s) %s the suspect: side %+.1f m, along %+.1f m, speed %.0f km/h, suspect %.0f km/h, %.1f s after its last flip, formation %s",
            c.unit, mode, ahead ? "got ahead of" : "fell behind", side, along, ownKmh, ss * 3.6f, g_now - c.b91BandAt,
            kFormationNames[Clamp(g_formation, 0, 7)]);
    }
    if (band && band != c.b91Band) { c.b91Band = band; c.b91BandAt = g_now; }
    c.b91Along = along; c.b91AlongAt = g_now;
}
void B91Why(Cop& c, const float* pos, float ownKmh, const mwai::V3& seek, float limiter, const mwai::V3& W, const mwai::V3& C,
            const mwai::V3& R, float drive) {
    if (!B91On() || g_now - c.b91Log < 0.5) return;
    c.b91Log = g_now;
    float fx, fy, ss;
    B91Frame(&fx, &fy, &ss);
    auto A = [&](const mwai::V3& v) { return (v.x * fx + v.y * fy) * 3.6f; };
    auto S = [&](const mwai::V3& v) { return (v.x * fy - v.y * fx) * 3.6f; };
    const float dx = pos[0] - g_playerPos.x, dy = pos[1] - g_playerPos.y, along = dx * fx + dy * fy, side = dx * fy - dy * fx;
    const int f = c.inFormation ? Clamp(g_formation, 0, 7) : 0;
    Log("B91 close unit %d: side %+.1f along %+.1f m, slot %+.1f %+.1f (%s, in formation %d, in position %d), speed %.0f km/h, suspect %.0f km/h, limiter %.0f km/h (%+.0f over own), gas %.2f brake %.2f steer %+.2f",
        c.unit, side, along, c.side, c.along, kFormationNames[f], int(c.inFormation), int(c.inPosition), ownKmh, ss * 3.6f,
        limiter * 3.6f, limiter * 3.6f - ownKmh, c.b91Gas, c.b91Brake, c.b91Steer);
    Log("B91 close why %d: seek %+.0f/%+.0f (len %.0f), limiter %.0f, walls %+.0f/%+.0f, separation %+.0f/%+.0f, road %+.0f/%+.0f, drive speed %.0f (km/h along/side)",
        c.unit, A(seek), S(seek), mwai::Len(seek) * 3.6f, limiter * 3.6f, A(W), S(W), A(C), S(C), A(R), S(R), drive * 3.6f);
    if (g_b91ShareAt < 0) g_b91ShareAt = g_now;
    if (c.inFormation && c.along >= 10.0f && ss * 3.6f >= 60.0f) ++g_b91Share[f][along >= 8.0f ? 0 : along > -5.0f ? 1 : 2];
    if (g_now - g_b91ShareAt < 10.0) return;
    char buf[600]; int n = 0;
    for (int i = 0; i < 8; ++i) {
        const int t = g_b91Share[i][0] + g_b91Share[i][1] + g_b91Share[i][2];
        if (t) n += sprintf_s(buf + n, sizeof(buf) - n, "%s%s n %d: in front %d, beside %d, behind %d", n ? "; " : "", kFormationNames[i], t,
                              g_b91Share[i][0], g_b91Share[i][1], g_b91Share[i][2]);
    }
    if (n || g_b91Ahead || g_b91Behind)
        Log("B91 block share in %.0f s (slot ahead, suspect >= 60 km/h): %s | passes: got ahead %d, fell behind %d", g_now - g_b91ShareAt,
            n ? buf : "no samples", g_b91Ahead, g_b91Behind);
    memset(g_b91Share, 0, sizeof(g_b91Share)); g_b91Ahead = g_b91Behind = 0; g_b91ShareAt = g_now;
}

bool ActionThinkTick(const Cop& c, float dt) {
    static const bool perFrame = strstr(GetCommandLineA(), "-perframeai") != nullptr;
    const float step = perFrame ? 0.0f : g_cfg.copThinkInterval;
    return step <= 0.0f || !c.thinkHeld || c.thinkAcc + dt >= step;
}

void DriveCop(Cop& c, const CarInfo& ci, float dt) {
    if (dt <= 0 || dt > 0.2f) return;
    BYTE* car = static_cast<BYTE*>(c.car);
    const Perf& perf = PerfOf(c.car);
    const float gripScale = perf.ok ? perf.grip : 1.0f;
    BYTE* body = *reinterpret_cast<BYTE**>(car + kCarBody);
    if (!body) return;
    float* fwd = reinterpret_cast<float*>(body + 0x70);
    float* side = reinterpret_cast<float*>(body + 0x80);
    float* pos = reinterpret_cast<float*>(car + 0x60);
    float fl = sqrtf(fwd[0] * fwd[0] + fwd[1] * fwd[1]);
    float* up = reinterpret_cast<float*>(body + 0x90);
    BYTE* rb = RigidBody(c.car);
    if (!rb && g_now - c.simSwitch > 1.0) {   // lane follower: hand the unit to full physics
        c.simSwitch = g_now;
        RefreshTrackSection(c.car);   // the lane follower doesn't keep +0x5C0 current
    }
    if (!rb && c.simSwitch == g_now && PhysicsAvailable(c.car)) {
        int was = ReadAt<int>(c.car, kCarSimMode);
        SetSimMode(c.car, SIM_PHYSICS);
        rb = RigidBody(c.car);
        Log("unit %d: sim mode %d -> %d, rigid body %p", c.unit, was, ReadAt<int>(c.car, kCarSimMode), rb);
    }
    // A rigid body outside loaded collision (+0x5C0 clear) has no ground, walls or cars to hit: driven on, the unit is a
    // ghost. It isn't driven, and leaves the pursuit if it stays that way (UpdatePursuit, noBody).
    if (rb && !car[kCarPhysicsAllowed] && g_now - c.simSwitch > 1.0) { c.simSwitch = g_now; RefreshTrackSection(c.car); }
    const bool solid = rb && car[kCarPhysicsAllowed];
    c.noBody = solid ? 0.0f : c.noBody + dt;
    if (rb && !solid) {
        if (g_now - c.lastLog > 2.0) { c.lastLog = g_now; Log("drive unit %d: outside loaded collision, not driven", c.unit); }
        c.velSet = false;
        return;
    }
    if (rb) {   // heading from the rigid body itself (the body at +0x3C is a per-frame copy of it)
        fwd = reinterpret_cast<float*>(rb + kRbMatrix);
        fl = sqrtf(fwd[0] * fwd[0] + fwd[1] * fwd[1]);
    }
    float bhx = fl > 0.05f ? fwd[0] / fl : 1.0f, bhy = fl > 0.05f ? fwd[1] / fl : 0.0f;   // the body's heading
    // The car is moved on from where the game has it: what U2 draws follows its own state, so a position
    // kept by the mod drifts away from the visible car. `pushed` measures how far the game moved it between
    // frames (telemetry).
    if (!c.driving) { c.speed = ci.speed; c.z = pos[2]; c.driving = true; }
    else c.pushed += hypotf(pos[0] - c.px, pos[1] - c.py);
    c.bumped = false;
    float hx = bhx, hy = bhy;

    // target: formation slot / suspect when close, else a point down the road route
    Vec3 pf = g_heading, pr = {g_heading.y, -g_heading.x, 0};
    // aim ahead of a fleeing suspect (units ram and PIT at speed); a slow or stopped suspect is approached
    // directly and the unit pulls up beside it to make the bust
    bool suspectSlow = Len2D(g_vel) < 8.0f;
    float lead = c.dist > 25.0f || !suspectSlow ? Clamp(Len2D(g_vel) * 0.35f, 0.0f, 12.0f) : 0.0f;
    float tx = g_playerPos.x + pf.x * lead, ty = g_playerPos.y + pf.y * lead, tz = g_playerPos.z;
    // (the mod's lead point and slow-suspect approach: kinematic driver only (CopPhysicsDriving = 0). The physics
    // driver uses MW's actions throughout: Ram / PursuitOffRoad travel and the Race route (§3b 2/13/14, 2026-10-23:
    // the switch to this target below 8 m/s made units swerve, B15).)
    const float slotX = tx, slotY = ty, slotZ = tz;   // the direct (off-road) target
    float cornerLimit = 1e9f;   // speed allowed by the bends ahead (m/s) - kinematic driver only
    float raceCurv = 0.0f;      // MW 0x778910 over the route ahead
    bool haveNav = false;       // the road route's navigation point (tx, ty, tz below)
    // MW AIVehicle::UpdateRoadNavInfo (nfsmw AIVehicle.cpp): the drive-to-nav flag tests the navigator's own position
    // (pdrivetonav->GetPosition()), not the corner-cut aim the unit steers at. Until live20 (2026-11-10) the mod tested
    // the aim in Race frames and the position in Ram frames, and units flipped between the two every few frames.
    Vec3 navRay{};
    bool navRaySet = false;
    UpdateRaceTarget();
    if (c.fleeing) {   // AIGoalFleePursuit: AIActionRace's flee route goal (0x428844, mw_copai.h FleeGoal)
        c.fleeGoal = mwai::FleeGoal({pos[0], pos[1], pos[2]}, {g_playerPos.x, g_playerPos.y, g_playerPos.z},
                                    {g_vel.x, g_vel.y, g_vel.z}, {g_heading.x, g_heading.y, 0.0f},
                                    c.fleeGoalSet ? &c.fleeGoal : nullptr);
        c.fleeGoalSet = true;
    }
    const bool useNav = g_cfg.copPhysicsDriving && rb && wroad::Loaded();
    // MW AIGoalPursuit (ctor 0x43B800) also lists AIActionTraffic for every non-player owner (factory score 0.1, ctor
    // 0x41FE30, vt 0x89100C): attemptable while the pursuit's suspect is out of sight (nfsmw AIActionTraffic::
    // CanBeAttempted: pursuit vt+0x28 IsPerpInSight false = no cop saw the suspect for 7 s, g_sinceSeen), finished once it
    // is in sight again (IsFinished). In the goal update 0x42B070 it replaces Race (0), PursuitOffRoad (0.01) and Airborne
    // (0); GetUnstuck / TooDamaged (high) replace it. The Ram / PIT / HeadOnRam / FleePursuit / StopShort goals don't
    // list it (c.goal set, c.support, c.fleeing). Until 2026-11-17 the port had none for units (B17 read AIActionRace
    // only): in search mode they kept racing to the suspect's live position.
    {
        // (the choice doesn't depend on this frame's rigid body: live 2026-11-17 hidden run, a unit bumping a wall lost it
        // for single frames and Traffic restarted every ~0.45 s; the nav part below still needs it)
        const bool traffic = g_cfg.copPhysicsDriving && wroad::Loaded() && c.goal == mwai::GOAL_NONE && !c.fleeing && (!c.support || c.leader) &&
                             !c.ramming && !c.headOnRam && g_sinceSeen >= kLoseSightTime;
        if (traffic != c.trafficAction) {
            c.trafficAction = traffic;
            g_unitTraffic.erase(c.car);   // a new BeginAction (0x420180) each time it takes over
            c.raceBegun = false;          // Race begins again after it (0x42EF90)
            if (traffic) { c.offRoad = false; c.airAction = false; c.revGear = false; }
            Log("unit %d: MW action %s (suspect unseen %.1f s, dist %.0f%s%s%s%s%s)", c.unit, traffic ? "Traffic" : "Traffic finished",
                g_sinceSeen, c.dist, c.goal != mwai::GOAL_NONE ? ", goal set" : "", c.fleeing ? ", fleeing" : "",
                c.support ? ", support" : "", c.ramming || c.headOnRam ? ", ramming" : "", !wroad::Loaded() ? ", no road net" : "");
        }
    }
    if (useNav) {
        // MW AIActionRace (0x428720) on MW's WRoadNav (wroad.h): the unit's own navigator (cop: mode 0, path buffer, lane
        // mask 0; type 3 on FindPath's path, type 2 without one) is kept the straight-line distance L ahead (0x414960: circle /
        // nav-direction intersection, IncNavPosition 0x77BBA0, 0x776600(1)), wanting the direction to the route goal
        // (+0x68: the suspect's predicted point, or the flee goal) at junctions (0x774430). L from the action's speed by
        // the tables at 0x8EB448/0x8EB434 (30 m at rest to 100 m at 100 m/s). The unit steers at the corner-cut target
        // (+0x164) when the road ahead is occluded, else at the nav position; cornering curvature 0x778910.
        // The navigator is the one the spawn put the unit on (0x422690); a unit without one is put on the road where it
        // is (AIVehicle reset 0x416900: ResetDriveToNav(2), type 2). MW re-places a cop's navigator while it drives only when
        // GetUnstuck fires (0x4115C0: ResetDriveToNav(0)); FindPath (below) turns it round when the route lies behind.
        if (!c.nav) {   // the navigator the spawn put the unit on (0x422690), else a new one
            auto it = g_spawnNavs.find(c.car);
            if (it != g_spawnNavs.end()) { c.nav = it->second; g_spawnNavs.erase(it); }
            else c.nav = NewUnitNav(c.car);
        }
        wroad::Nav& nav = *c.nav;
        const float* rvel = reinterpret_cast<const float*>(rb + kRbVelocity);
        float P[3], V[3], F[3];
        ToMWv(pos[0], pos[1], pos[2], P);
        ToMWv(rvel[0], rvel[1], rvel[2], V);
        ToMWv(bhx, bhy, 0.0f, F);
        const Vec3 goal = c.fleeing ? Vec3{c.fleeGoal.x, c.fleeGoal.y, c.fleeGoal.z} : g_raceTargetOk ? g_raceTarget : g_playerPos;
        float G[3];
        ToMWv(goal.x - pos[0], goal.y - pos[1], goal.z - pos[2], G);
        const float look = 30.0f + 0.7f * Clamp(c.raceBegun ? c.raceS : c.speed, 0.0f, 100.0f);
        if (!nav.valid) {
            nav.laneSel = 0;
            nav.ResetDriveTo(P, F, 2);
            nav.navType = 2;
            Log("unit %d: nav placed on segment %d (%s)", c.unit, nav.seg, nav.valid ? "ok" : "no road");
        }
        if (c.trafficAction) {
            // AIActionTraffic (TrafficStep): the drive-to nav in traffic lanes (type 1, lane mask 1), its look-ahead point
            // moved towards the suspect at junctions (0x411A70: the AI target's direction); seek and wanted speed every
            // 0.125 s think; DoDriving(3) (0x411F80: no reverse rule, below)
            PatrolDrive& td = g_unitTraffic[c.car];
            td.nav = c.nav;
            if (c.mwReverse > 0.0f) td.begun = false;   // GetUnstuck runs over it; Traffic begins again after (0x420180)
            else {
                float D[3];
                ToMWv(g_playerPos.x - pos[0], g_playerPos.y - pos[1], g_playerPos.z - pos[2], D);
                const float dlen = sqrtf(D[0] * D[0] + D[1] * D[1] + D[2] * D[2]);
                if (dlen > 1e-3f) { D[0] /= dlen; D[1] /= dlen; D[2] /= dlen; }
                const auto mv = g_mwVehicles.find(c.car);
                TrafficStep(c.car, ci, td, dlen > 1e-3f ? D : nullptr, mv != g_mwVehicles.end() && mv->second.age > 0.0f,
                            c.stepAcc + dt >= DriveStep(), c.unit);
            }
            // (a Traffic that took over during GetUnstuck has no seek yet: the nav position, as Ram's, until it begins;
            // review 2026-11-20: the empty seek was the world origin)
            const bool haveSeek = td.seek[0] != 0.0f || td.seek[1] != 0.0f || td.seek[2] != 0.0f;
            const Vec3 s3 = FromMW(haveSeek ? td.seek : nav.pos);
            tx = s3.x; ty = s3.y; tz = s3.z + 0.4f;
            const Vec3 np = FromMW(nav.pos);
            navRay = {np.x, np.y, np.z + 0.4f};
            navRaySet = true;
            haveNav = nav.valid;
            raceCurv = td.curv;
            c.trafficWant = td.want;
        } else if (nav.valid && (c.ramming || c.headOnRam || c.offRoad)) {
            // MW: only AIActionRace moves the drive-to nav (nfsmw AIActionRam.cpp / AIActionHeadOnRam.cpp never touch it;
            // AIActionPursuitOffRoad moves it itself, OffRoadNavSeek below: B23, 2026-11-15);
            // while Ram / HeadOnRam runs, AIVehicleCopCar::Update's UpdateRoadNavInfo tests the point Race left. Until live20
            // (2026-11-10) the mod kept advancing it here: near a stopped suspect it sat 3-8 m off at its path's end, the
            // sight ray to it failed, Ram dropped to Race every few frames and the units drove through the suspect.
            Vec3 t3 = FromMW(nav.pos);
            tx = t3.x; ty = t3.y; tz = t3.z + 0.4f;
            navRay = {tx, ty, tz};
            navRaySet = true;
            haveNav = true;
        } else if (nav.valid) {
            nav.laneSel = 0;   // 0x428720: +0x80 = 0 for a cop
            // 0x776600(1)'s car avoidance (0x775BE0): the unit and the cars near it
            wroad::NavCar self{}, nearCars[32];
            void* nearPtrs[32] = {};
            int nearCount = NavCarOf(c.car, &self) ? NavCarsNear(c.car, pos, nearCars, 32, nearPtrs) : 0;
            nav.self = nearCount > 0 ? &self : nullptr;
            nav.others = nearCars;
            nav.otherCount = nearCount;
            // 0x428720: while no search runs for it (0x770090) the unit asks for a path to the goal (FindPath 0x788F30, no
            // goal direction); the PathFinder (UpdatePursuit) gives it the path and turns it round when that starts behind
            if (!wroad::PathPending(nav)) {
                float GA[3];
                ToMWv(goal.x, goal.y, goal.z, GA);
                wroad::FindPath(nav, GA, nullptr);
            }
            wroad::RaceNavPoint(nav, P, V, look, G);
            {   // B126: back onto the car's own road when a permanent wall stands between it and its aim
                float F[3];
                ToMWv(bhx, bhy, 0.0f, F);
                const float was = nav.margin;
                if (wroad::RejoinRoad(nav, P, F, V, look, G)) {
                    ++g_rejoins;
                    if (g_now - c.rejoinLog > 5.0) {
                        c.rejoinLog = g_now;
                        Log("B126 unit %d: walled off its road (%.1f m outside), nav back on the car's road, seg %d (%d so far)", c.unit, was, nav.seg, g_rejoins);
                    }
                }
            }
            P14AvoidStats(c, nearPtrs, nearCount, nav.cutMask, nav.sideR != 0);
            nav.self = nullptr;
            nav.others = nullptr;
            nav.otherCount = 0;
            const float* aimAt = nav.hasBuffer && (nav.sideL || nav.sideR) ? nav.aim : nav.pos;
            Vec3 t3 = FromMW(aimAt);
            tx = t3.x; ty = t3.y; tz = t3.z + 0.4f;
            const Vec3 np = FromMW(nav.pos);
            navRay = {np.x, np.y, np.z + 0.4f};
            navRaySet = true;
            raceCurv = nav.Curvature(P, V);
            haveNav = true;
        }
    } else if (roads::Loaded()) {
        if (g_now - c.pathTime > 1.5) {   // (the route is now kept up close too: MW's sight flag uses its point)
            const Vec3 goal = c.fleeing ? Vec3{c.fleeGoal.x, c.fleeGoal.y, c.fleeGoal.z} : g_raceTargetOk ? g_raceTarget : g_playerPos;
            // (a flee goal can lie far off Bayview's roads - MW's FindPath takes any point; here its nearest road node)
            int a = roads::Nearest(pos[0], pos[1], 250.0f), b = c.fleeing ? roads::NearestAny(goal.x, goal.y) : roads::Nearest(goal.x, goal.y, 250.0f);
            if (!roads::FindPath(a, b, c.path)) c.path.clear();
            c.pathTime = g_now;
        }
        if (c.path.size() >= 2) {
            haveNav = true;
            // closest point on the route polyline (segments near its start)
            size_t seg = 0;
            float bt = 0, bd = 1e9f;
            for (size_t i = 0; i + 1 < c.path.size() && i < 16; ++i) {
                float ax = c.path[i].x, ay = c.path[i].y, sx = c.path[i + 1].x - ax, sy = c.path[i + 1].y - ay;
                float len2 = sx * sx + sy * sy;
                float t = len2 > 0.01f ? Clamp(((pos[0] - ax) * sx + (pos[1] - ay) * sy) / len2, 0.0f, 1.0f) : 0.0f;
                float d = hypotf(ax + sx * t - pos[0], ay + sy * t - pos[1]);
                if (d < bd) { bd = d; seg = i; bt = t; }
            }
            const roads::Point& p0 = c.path[seg];
            const roads::Point& p1 = c.path[seg + 1];
            tz = p0.z + (p1.z - p0.z) * bt + 0.4f;
            // MW AIActionRace (0x428720): the navigator's point is kept a straight-line distance L ahead of the car along
            // the road path (0x414960: circle/path intersection, then WRoadNav advance 0x77BBA0), L from the speed by
            // the tables at 0x8EB448/0x8EB434 (30 m at rest to 100 m at 100 m/s). MW's input is the action's own speed
            // (+0x58, ramped to its wanted speed). The path is the mod's route over U2's road polylines (U2 has no
            // WRoadNetwork); its nodes are lane-less centreline points.
            const float look = 30.0f + 0.7f * Clamp(c.raceBegun ? c.raceS : c.speed, 0.0f, 100.0f);
            float cx = p0.x + (p1.x - p0.x) * bt, cy = p0.y + (p1.y - p0.y) * bt;
            tx = cx; ty = cy;
            for (size_t i = seg + 1; i < c.path.size(); ++i) {
                float bx = c.path[i].x, by = c.path[i].y;
                if (hypotf(bx - pos[0], by - pos[1]) >= look) {   // the circle of radius L crosses this stretch
                    float dx2 = bx - cx, dy2 = by - cy, ax2 = cx - pos[0], ay2 = cy - pos[1];
                    float qa = dx2 * dx2 + dy2 * dy2, qb = 2.0f * (dx2 * ax2 + dy2 * ay2), qc = ax2 * ax2 + ay2 * ay2 - look * look;
                    float disc = qb * qb - 4.0f * qa * qc;
                    float t = qa > 1e-4f && disc >= 0.0f ? Clamp((sqrtf(disc) - qb) / (2.0f * qa), 0.0f, 1.0f) : 1.0f;
                    tx = cx + dx2 * t; ty = cy + dy2 * t;
                    break;
                }
                cx = bx; cy = by;
                tx = cx; ty = cy;
            }
            // MW 0x778910 runs over the navigator's path points; here the route's points ahead of the car, each with its
            // discrete curvature (turn angle over the mean length of its two stretches) standing in for the spline's.
            {
                float curv[17] = {}, len[17] = {};
                float qx[17], qy[17];
                int n = 0;
                qx[n] = p0.x + (p1.x - p0.x) * bt; qy[n] = p0.y + (p1.y - p0.y) * bt; ++n;
                for (size_t i = seg + 1; i < c.path.size() && n < 17; ++i) { qx[n] = c.path[i].x; qy[n] = c.path[i].y; ++n; }
                for (int i = 1; i < n; ++i) len[i] = hypotf(qx[i] - qx[i - 1], qy[i] - qy[i - 1]);
                for (int i = 1; i + 1 < n; ++i) {
                    float ax = qx[i] - qx[i - 1], ay = qy[i] - qy[i - 1], bx = qx[i + 1] - qx[i], by = qy[i + 1] - qy[i];
                    float la = len[i], lb = len[i + 1];
                    if (la > 0.01f && lb > 0.01f)
                        curv[i] = atan2f(ax * by - ay * bx, ax * bx + ay * by) / (0.5f * (la + lb));
                }
                raceCurv = mwai::PathCurvature(curv, len, n);
            }
            // bends ahead (kinematic driver only): each turn of the route within braking range caps the speed now
            float dist = hypotf(p1.x - pos[0], p1.y - pos[1]);
            float range = 25.0f + c.speed * c.speed / (2.0f * 9.0f);
            for (size_t i = seg + 1; i + 1 < c.path.size() && dist < range; ++i) {
                float ax = c.path[i].x - c.path[i - 1].x, ay = c.path[i].y - c.path[i - 1].y;
                float bx = c.path[i + 1].x - c.path[i].x, by = c.path[i + 1].y - c.path[i].y;
                float la = hypotf(ax, ay), lb = hypotf(bx, by);
                if (la > 0.5f && lb > 0.5f) {
                    float turnAng = acosf(Clamp((ax * bx + ay * by) / (la * lb), -1.0f, 1.0f));
                    float vc = turnAng > 1.4f ? 9.0f : turnAng > 0.9f ? 14.0f : turnAng > 0.5f ? 21.0f : turnAng > 0.25f ? 32.0f : 1e9f;
                    vc *= sqrtf(gripScale);   // cornering speed goes with the square root of the tyres' grip
                    if (vc < 1e8f) cornerLimit = std::min(cornerLimit, sqrtf(vc * vc + 2.0f * 9.0f * gripScale * dist));
                }
                dist += lb;
            }
        }
    }
    // MW's pursuit goals choose between AIActionRace (on the road, priority 0) and AIActionPursuitOffRoad (priority
    // 0.01) every update (goal 0x42B070): OffRoad takes over whenever it can be attempted and hands back once it is
    // finished, i.e. when it can't (0x412180 / 0x4121D0, both on 0x411FE0): the suspect within 60 m plus the suspect's
    // own distance from its road position, relative speed at most 38.9 m/s (0x891038), and the AIVehicle's two sight
    // flags - a clear line to the suspect (+0xA6, 0x4158B0) and from where the car will be in 0.65 s (0x8910E4) to its
    // navigation point (+0x80, 0x415080), each a world raycast 0.5 m up within 200 m (0x408810, MwRayClear on U2's
    // walls since P8). The off-road action's own targeting is ported below (0x427040 / 0x420400, physics branch); a
    // slow suspect still gets the mod's bust approach.
    bool direct = false;
    {
        const float* rv = rb ? reinterpret_cast<const float*>(rb + kRbVelocity) : nullptr;
        float vx = rv ? rv[0] : bhx * ci.speed, vy = rv ? rv[1] : bhy * ci.speed, vz = rv ? rv[2] : 0.0f;
        Vec3 sp = g_playerPos;
        float dz = sp.z - pos[2], dist3 = sqrtf((sp.x - pos[0]) * (sp.x - pos[0]) + (sp.y - pos[1]) * (sp.y - pos[1]) + dz * dz);
        float suspectOffRoad = roads::Loaded() ? roads::DistanceToRoad(sp.x, sp.y, sp.z, 60.0f) : 0.0f;
        float rvx = g_vel.x - vx, rvy = g_vel.y - vy, rvz = g_vel.z - vz;
        bool inRange = dist3 <= 60.0f + std::min(suspectOffRoad, 60.0f) && sqrtf(rvx * rvx + rvy * rvy + rvz * rvz) <= 38.888889f;
        auto clear = [&](float ax, float ay, float az, float bx, float by, float bz, bool last) {
            float ddx = bx - ax, ddy = by - ay, ddz = bz - az;
            // beyond the raycast range (200 m) the flag keeps its last value (0x408810); until 2026-10-24 it was set, so
            // Ram (0x406F30: both flags) ran on units 200-300 m out (live test 1: units 74 / 83 into walls)
            if (ddx * ddx + ddy * ddy + ddz * ddz > 40000.0f) return last;
            return MwRayClear({ax, ay, az}, {bx, by, bz});
        };
        bool seeSuspect = clear(pos[0], pos[1], pos[2], sp.x, sp.y, sp.z, c.mwSees);
        c.mwSees = seeSuspect;
        const Vec3 navAt = navRaySet ? navRay : Vec3{tx, ty, tz};
        // 0x415080 writes the flag only with a valid nav (+0x50); without one it keeps its value (B23: was forced set)
        bool seeNav = haveNav ? clear(pos[0] + vx * 0.65f, pos[1] + vy * 0.65f, pos[2] + vz * 0.65f, navAt.x, navAt.y, navAt.z, c.mwSeesNav) : c.mwSeesNav;
        if (c.offRoad && haveNav && !seeNav && c.mwSeesNav && g_now - c.b23Log > 1.0) {   // B23 telemetry: the nav ray dropped
            c.b23Log = g_now;
            const float nx = navAt.x - pos[0], ny = navAt.y - pos[1];
            Log("B23 unit %d nav sight lost in off-road: nav %.1f m ahead, %.1f m right, dz %.1f, valid %d type %d lane %.1f seg %d",
                c.unit, nx * bhx + ny * bhy, nx * bhy - ny * bhx, navAt.z - pos[2], c.nav ? int(c.nav->valid) : -1,
                c.nav ? c.nav->navType : -1, c.nav ? c.nav->laneOff : 0.0f, c.nav ? int(c.nav->seg) : -1);
        }
        c.mwSeesNav = seeNav;
        // A formation goal's first action, AIActionRam (priority 0.1, over PursuitOffRoad's 0.01), can be attempted
        // while the goal runs and both sight flags are set (0x406F30 / 0x406F10; its IPursuitAI vt+0x64 GetChicken is
        // never set in MW, so it always passes); it is finished when either flag drops (0x406F80).
        bool ram = c.goal != mwai::GOAL_NONE && seeSuspect && seeNav && !c.fleeing && !c.support;
        // NF8: a Rhino's AIGoalHeadOnRam has HeadOnRam (priority 0.1, 0x421480), Race, TooDamaged, GetUnstuck and
        // Airborne - no Ram or PursuitOffRoad. HeadOnRam can be attempted with both sight flags (0x406E80; its cop iface
        // vt+0x64 GetChicken always passes, as for Ram) and goes on while the target's +0x2C byte is clear (0x406ED0), which
        // nothing sets: once begun it runs until the goal ends.
        // (NF10: Cross's support goal is AIGoalPursuit: Race / PursuitOffRoad / Traffic as any unit, no HeadOnRam.)
        if (c.support && !c.leader && !c.headOnRam && seeSuspect && seeNav) {
            c.headOnRam = true;
            Log("unit %d: MW action HeadOnRam (%s, dist %.0f)", c.unit, ci.model, dist3);
        }
        if (ram != c.ramming) {
            c.ramming = ram;
            if (ram) { c.ramRamp = vx * bhx + vy * bhy; c.ramThinkT = 0.0f; }   // begin 0x4135B0: the action's ramp from the current speed
            Log("unit %d: MW action %s (goal %d, B %.1f %.1f, dist %.0f, sees suspect %d, sees nav %d, nav %.0f m)", c.unit,
                ram ? "Ram" : "Ram finished", c.goal, c.goalB[0], c.goalB[1], dist3, seeSuspect, seeNav,
                hypotf(navAt.x - pos[0], navAt.y - pos[1]));
        }
        direct = !ram && inRange && seeSuspect && seeNav && !c.fleeing && (!c.support || c.leader)   // fleeing: AIActionRace only (its +0x66 branch)
                 && !c.trafficAction;   // PursuitOffRoad (0.01) doesn't replace Traffic (0.1)
        if (direct != c.offRoad) {
            c.offRoad = direct;
            if (direct) {   // AIActionPursuitOffRoad begin (0x412200): speed record and ramp from the current speeds
                c.offHist.Reset(sqrtf(g_vel.x * g_vel.x + g_vel.y * g_vel.y + g_vel.z * g_vel.z));
                c.offRamp = vx * bhx + vy * bhy;
                c.offThinkT = 0.0f;
                // B23: the drive-to nav at the car, SELECT_CURRENT_LANE (OffRoadNavReset)
                if (c.nav && wroad::Loaded()) { const float v3[3] = {vx, vy, vz}; OffRoadNavReset(c, pos, v3, bhx, bhy, 1); }
            }
            Log("unit %d: MW action %s (dist %.0f, rel speed %.0f km/h, sees suspect %d, sees nav %d)", c.unit,
                direct ? "PursuitOffRoad" : "Race", dist3, sqrtf(rvx * rvx + rvy * rvy + rvz * rvz) * 3.6f, seeSuspect, seeNav);
        }
    }
    if (c.ramming || c.headOnRam) direct = true;   // Ram / HeadOnRam steer straight at their seek (physics branch below)
    if (direct) { tx = slotX; ty = slotY; tz = slotZ; cornerLimit = 1e9f; }
    float dx = tx - pos[0], dy = ty - pos[1], dl = sqrtf(dx * dx + dy * dy);
    if (dl < 0.5f) return;
    dx /= dl; dy /= dl;
    float seekDist = dl;   // distance of the point the unit steers at (held between thinks, CopThinkInterval)
    float angle = atan2f(hx * dy - hy * dx, hx * dx + hy * dy);   // + = target to the left

    // speed: top speed by heat, the bends ahead, the current heading error, the suspect when close
    float top = std::min(g_cfg.copTopSpeedKmh + g_cfg.copTopSpeedPerHeat * float(g_heat - 1), 225.0f) / 3.6f;   // ini [Pursuit]
    if (perf.ok) top = std::min(top, perf.top);   // and no faster than the car itself
    float want = std::min(top, cornerLimit);
    if (g_cfg.copPhysicsDriving && rb) {
        // MW's wanted speed (speed.exe 0x4141D0) on the way in: without a formation spot (AIVehicle +0x64 clear) MW
        // drives at the road's cornering speed (0x407940) - as fast as the road allows; the car's own engine and
        // speed limiter cap it, and the unit's MAXIMUM_AI_SPEED (aivehicle/<car>) above that. (The route's bend
        // limit stands in for MW's cornering function.) MW's catch-up gains apply only to a unit holding a spot
        // next to the suspect (the direct case below); using them on the way in had units 100-200 m back "ahead"
        // of the suspect along its line, crawling at the 10 km/h floor.
        const float maxAi = CopMaxAiKmh(ci) / 3.6f;
        want = std::min(perf.ok ? std::min(perf.top, maxAi) : maxAi, cornerLimit);   // replaced below (Race)
    }
    float a = fabsf(angle);
    // heading error caps (kinematic driver only): MW's physically driven units keep their wanted speed and only
    // steer (DoSteering) - capping at 29/58/101 km/h whenever a unit pointed 17-75 deg off made them drop back
    if (!(g_cfg.copPhysicsDriving && rb)) {
        if (a > 1.3f) want = std::min(want, 8.0f);
        else if (a > 0.6f) want = std::min(want, 16.0f);
        else if (a > 0.3f) want = std::min(want, 28.0f);
    }
    if (direct) {
        // close in and match the suspect's speed, braking to stop ~6 m off a slow or stopped suspect (MW
        // units pull up around a stopped car to bust it rather than shove it about)
        // (inside that distance it drops below the suspect's speed, so it never pushes the suspect along)
        float gap = c.inFormation ? dl - 2.0f : suspectSlow ? c.dist - 6.0f : dl - 6.0f;
        float closeIn = gap > 0 ? std::min(sqrtf(2.0f * 7.0f * gap), !c.inFormation ? 6.0f : 3.0f) : std::max(gap * 2.5f, -8.0f);
        want = std::min(want, std::max(0.0f, Len2D(g_vel) + closeIn));
        if (a > 0.8f) want = std::min(want, std::max(4.0f, dl * 0.5f));   // target inside the turning circle: tighten up
    }
    // suspect close behind: back up towards it instead of circling (MW cops reverse out too)
    bool reverse = direct && a > 2.2f && dl < 25.0f;
    if (reverse) want = -7.0f;
    float steer = reverse ? angle - (angle > 0 ? 3.14159265f : -3.14159265f) : angle;

    if (g_cfg.copPhysicsDriving && rb) {
        // MW's AI controls through U2's physics: the target point and wanted speed above stand in for MW's
        // actions; steering and gas/brake are MW's pursuit class controllers (0x42A390 / 0x42A0B0, mw_copai.h).
        const float* vel = reinterpret_cast<const float*>(rb + kRbVelocity);
        float spd = vel[0] * bhx + vel[1] * bhy;
        // Speed fed to MW's speed ramp 0x40A5E0 (Ram, PursuitOffRoad). U2 adaptation: U2's physics holds a car standing on
        // the brake at exactly 0 m/s, where MW's body always keeps some motion; the ramp takes <= 0 as reversing and stays
        // at one frame of acceleration (~0.12 m/s), under the gas controller's 0.5 m/s floor (0x890634): the unit braked
        // where it stood for good (stalls after rams, bgtest 2026-10-23: spd 0.0000, ram ramp 0.120). A car standing
        // still counts as at 0 going forward. "Standing" = under that 0.5 m/s floor: in the reverse gear (0x415140) U2
        // holds the car within -0.03 m/s, the ramp then gives |v| + one frame of acceleration (~0.14) < 0.5, and gas and
        // brake alternate frame by frame with the car never moving (Ram, obs-stall1 2026-10-23: 40 % gas / 60 % brake,
        // spd -0.02..0, 10+ s).
        const float rampSpd = fabsf(spd) < 0.5f ? 0.01f : spd;
        B91Pass(c, pos, spd * 3.6f, !direct ? "race" : c.ramming || c.headOnRam ? "ram" : "close");
        if (c.trafficAction) want = c.trafficWant;   // AIActionTraffic's wanted speed (0x411820, TrafficStep), no Race ramp
        else if (direct) c.raceBegun = false;
        else {
            // MW AIActionRace (0x428720) speed: wanted speed 0x4141D0 (mw_copai.h RaceWantedSpeed: the cop chasing its
            // pursuit target, suspect's predicted point g_raceTarget, cornering 0x407940 on the route's curvature),
            // acceleration 0x422080, the ramp +0x58 (begin 0x42EF90: the forward speed, at least 0), and 0 (brake)
            // when the velocity points well away from the navigation point above 11.1 m/s (0x428F06..: cos < -0.3,
            // 0x891644; MW then steers at its second navigator, the turn-around below). skill = IVehicleAI vt+0xCC, which
            // AIVehicleCopCar overrides with a constant 1.0 (0x4334E0, vtable 0x892480; the base AIVehicle's 0x409340
            // sum +0x760 + 0x75C is for racers). B38 (live 10, cops couldn't keep up): the port took 0 from the base
            // class, so the ramp accelerated at 0.65 x 1.05 of the car's acceleration instead of 1.0 x 1.05.
            if (!c.raceBegun) {
                c.raceS = std::max(spd, 0.0f);
                c.racePrevV = spd;
                c.raceAccF = 0.0f;
                c.raceThinkT = 0.0f;
                c.raceThinkV = spd;
                c.raceNosTimer = 0.0f;   // BeginAction: mNOSTimer = 0
                c.raceBegun = true;
                // 0x42EF90's navigator part: type 2, lane mask 0, path buffer on and restarted (0x774230), then
                // ResetDriveToNav(2) (0x422610: back on the road at the car, its search dropped)
                if (c.nav && wroad::Loaded()) {
                    wroad::Nav& nav = *c.nav;
                    nav.navType = 2;
                    nav.laneSel = 0;
                    nav.EnableBuffer(true);
                    nav.ClearBuffer();
                    nav.PushPoint(3.0f);
                    float P[3], F[3];
                    ToMWv(pos[0], pos[1], pos[2], P);
                    ToMWv(bhx, bhy, 0.0f, F);
                    nav.ResetDriveTo(P, F, 2);
                }
            }
            float accelNow = (spd - c.racePrevV) / dt;
            c.racePrevV = spd;
            using mwai::V3;
            const float* fr = reinterpret_cast<const float*>(rb + kRbMatrix);
            V3 tgt = g_raceTargetOk ? V3{g_raceTarget.x, g_raceTarget.y, g_raceTarget.z} : V3{g_playerPos.x + g_heading.x * 50.0f, g_playerPos.y + g_heading.y * 50.0f, g_playerPos.z};
            constexpr float kCopSkill = 1.0f;   // 0x4334E0
            const mwai::RacePotentials pot = RacePotentialsNow(ci);   // B69: MW free-roam min(cop, player)
            float wantRace = c.fleeing ? mwai::FleeWantedSpeed(raceCurv, kCopSkill, pot, CopTopSpeedMult(ci), g_jerk.on)
                           : mwai::RaceWantedSpeed({pos[0], pos[1], pos[2]}, {fr[0], fr[1], fr[2]}, {tx, ty, tz},
                                                   {g_playerPos.x, g_playerPos.y, g_playerPos.z},
                                                   sqrtf(g_vel.x * g_vel.x + g_vel.y * g_vel.y + g_vel.z * g_vel.z), tgt,
                                                   {g_suspectRoadDir.x, g_suspectRoadDir.y, 0.0f}, raceCurv, kCopSkill, pot,
                                                   CopMaxAiKmh(ci), CopTopSpeedMult(ci), g_jerk.on);
            {   // L32: the unit's own aivehicle figures, once per unit
                static std::set<int> s_logged;
                if (s_logged.insert(c.unit).second)
                    Log("L32 race planner: unit %d %s MAXIMUM_AI_SPEED %.0f km/h, TopSpeedMultiplier %.2f%s", c.unit, ci.model,
                        CopMaxAiKmh(ci), CopTopSpeedMult(ci), CopAi280() ? " (-copai280)" : "");
            }
            const float raceV = std::max(c.raceS, spd);
            const Perf& sp = PlayerPerf();
            const bool own = RaceOwnCar();
            // Live76 (2026-12-11): MW's planned acceleration (MWPursuitLog, 0x422080's result) equals the cop's own figure
            // in every speed band (heat 5 run: 30.4 / 30.3 / 28.6 / 23.3 / 17.5 / 13.3 m/s2 at 0 / 40 / 80 / 120 / 160 / 200+
            // km/h; the mod's cop column 30.9 / 30.7 / 29.5 / 23.7 / 17.6 / 15.6): 0x40EDD0's player list (0x92CD7C) never
            // lowers it in free roam (entries whose vt+0xAC is null are skipped). The min with the player's AccelTor planned
            // 2.5-4.5x less and held far cops near 20 km/h with a slow player car. -raceplayerclamp (hidden A/B) keeps it.
            static const bool playerClamp = bgtest::On() && strstr(GetCommandLineA(), "-raceplayerclamp");
            // P13 (AIActionRace NOS): ComputePotentials' NosTor - mNosCapability = Lerp(lowest over the players starting
            // from the unit's own Boost, own, mPerformanceBias.Acceleration 0 in free roam) = min(own TORQUE_BOOST, player);
            // pursuit / flee: mUsableNOS 1, mBottleTime = own NOS_CAPACITY. was_nos = fNOS && GetNOSCapacity() > 0;
            // GetPotentialAcceleration x (mNosCapability + 1) while it is on (the ramp's acceleration too).
            float nosCapSecs = 0.0f, nosOwnBoost = 0.0f, nosBottle = 0.0f;
            const bool nosUnit = mwchassis::NosAttributes(rb, &nosCapSecs, &nosOwnBoost) && mwchassis::NosState(rb, &nosBottle, nullptr);
            const float nosCapability = nosUnit ? std::min(std::max(nosOwnBoost, 0.0f), PlayerNosBoost()) : 0.0f;
            const bool wasNos = nosUnit && c.nosReq && nosBottle > 0.0f;
            float acc = mwai::RaceAccel(*pot.cop, raceV, kCopSkill, playerClamp && g_playerCar && sp.ok && !own ? AccelTor(sp, raceV) : -1.0f,
                                        (own ? 1.05f : CopAccelMult(ci)) * (g_jerk.on ? 1.5f : 1.0f) * (wasNos ? nosCapability + 1.0f : 1.0f),
                                        own ? 0.0f : fr[2]);
            // (B69's brake-pedal hold on the pull-down's input, a stand-in for U2's tyres, was removed with B91: MW's tyres
            // and drivetrain answer the pedals as MW's car does, so MW 0x428D14's input is used as MW reads it.)
            // U2 adaptation (B69): the measured acceleration is low-passed over 0.1 s. MW measures it inside its
            // fixed physics step; read once per frame from U2, a unit on full gas reads e.g. +17 m/s^2 for 4 frames, then
            // -8 (b69r2-h2f-diag), and each such dip below minus the planned ~3.5-9 m/s^2 pulled the ramp down
            // (10-20 times per 2 s). Slowing from a slope or contact lasts longer and still pulls it down.
            c.raceAccF += (accelNow - c.raceAccF) * std::min(dt / 0.1f, 1.0f);
            // L33 port fix: MW's AIActionRace::Update (ramp included) runs in the cop's think task (0.0444 s, config.h CopThinkInterval)
            // (AIVehiclePursuit 0x43B1C0 -> 0x43ADA0(0.125)), so actual_acceleration = (speed - mLastSpeed) / dT spans
            // 0.125 s and the ramp moves once per think. The mod ran the ramp every frame (hidden bg-l33-pull: 98 % of the
            // pull-down came from single frames reading -26..-59 m/s2 on full gas, straight, no contact: U2's physics
            // stepping, while the speed rose steadily ~4.4 m/s2). Now on the think tick ([Pursuit] CopThinkInterval, the
            // same phase as the action sampling below) with MW's span; CopThinkInterval = 0 / -perframeai keep the per-frame
            // ramp with the 0.1 s low-pass (the second B69 adaptation, needed only there).
            static const bool perFrameRamp = strstr(GetCommandLineA(), "-perframeai") != nullptr;
            const float rampStep = perFrameRamp ? 0.0f : g_cfg.copThinkInterval;
            c.raceThinkT += dt;
            const bool rampThink = rampStep <= 0.0f || !c.thinkHeld || c.thinkAcc + dt >= rampStep;
            const float rdt = rampThink ? c.raceThinkT : 0.0f;
            float rampAccelNow = 0.0f;
            if (rampThink) {
                rampAccelNow = RaceOwnCar() ? accelNow : rampStep > 0.0f ? (rdt < 0.5f ? (spd - c.raceThinkV) / rdt : 0.0f) : c.raceAccF;
                c.raceThinkV = spd;
                c.raceThinkT = 0.0f;
            }
            const float rampBefore = c.raceS;
            const float pull = (rampThink && rampAccelNow < 0.0f && c.raceS < wantRace && c.raceS > spd) ? std::min(rampAccelNow + acc, 0.0f) * rdt : 0.0f;
            if (pull < 0.0f) {   // L33 pull-down trace: each update that pulls the ramp down, with what the car was doing
                if (g_now - c.pullTraceAt > 10.0) { c.pullTraceAt = g_now; c.pullTraceN = 0; }
                if (c.pullTraceN < 40) {
                    ++c.pullTraceN;
                    const float jx = vel[0] - c.bumpV[0], jy = vel[1] - c.bumpV[1], jz = vel[2] - c.bumpV[2];
                    const float v3 = sqrtf(vel[0] * vel[0] + vel[1] * vel[1] + vel[2] * vel[2]);
                    Log("L33 pull unit %d: %.0f km/h, ramp %+.1f km/h over, accel raw %+.2f filtered %+.2f, pull %.2f m/s2 | last output %+.2f "
                        "pedal %+.2f steer %+.2f, fwd up %+.3f, jolt %.2f m/s, side %.1f m/s, air %d, dist %.0f, hit %.1f s ago",
                        c.unit, spd * 3.6f, (c.raceS - spd) * 3.6f, accelNow, rampAccelNow, pull / rdt, c.lastU, c.pedal, c.lastFrac, fr[2],
                        sqrtf(jx * jx + jy * jy + jz * jz), sqrtf(std::max(v3 * v3 - spd * spd, 0.0f)), int(c.airFlag), c.dist,
                        float(g_now - c.lastHit));
                }
            }
            if (rampThink) mwai::RaceRamp(c.raceS, wantRace, spd, rampAccelNow, acc, kCopSkill, rdt);
            {   // L33 diagnostic: what holds a far unit's ramp (rise per s vs the planned acceleration, pull-downs, brake share)
                c.rampPull += pull; c.rampRise += c.raceS - rampBefore; c.rampTime += dt;
                if (g_now - c.rampLog >= 1.0) {
                    if (c.dist > 60.0f && c.rampTime > 0.0f)
                        Log("L33 ramp unit %d: dist %.0f m, speed %.0f km/h, ramp %.0f, wanted %.0f, suspect %.0f km/h | ramp rise %.2f m/s2 "
                            "(pull-down %.2f), planned %.2f (cop %.2f, player model %.2f at %.0f km/h), measured %.2f, pedal %+.2f",
                            c.unit, c.dist, spd * 3.6f, c.raceS * 3.6f, wantRace * 3.6f, Len2D(g_vel) * 3.6f, c.rampRise / c.rampTime,
                            c.rampPull / c.rampTime, acc, mwai::CopAccelAt(*pot.cop, raceV), g_playerCar && sp.ok ? AccelTor(sp, raceV) : -1.0f,
                            raceV * 3.6f, c.raceAccF, c.pedal);
                    c.rampLog = g_now; c.rampPull = c.rampRise = c.rampTime = 0.0f;
                }
            }
            want = c.raceS;
            float vl3 = sqrtf(vel[0] * vel[0] + vel[1] * vel[1] + vel[2] * vel[2]);
            float nx = tx - pos[0], ny = ty - pos[1], nz = tz - pos[2], nl = sqrtf(nx * nx + ny * ny + nz * nz);
            const bool turnAround = vl3 > 11.111112f && nx * vel[0] + ny * vel[1] + nz * vel[2] < nl * vl3 * -0.3f;
            if (turnAround) {
                // MW AIActionRace (nfsmw :1013, mTurnAroundActive): drive speed 0 and the drive target =
                // GetAI()->GetFutureRoad()->GetPosition(): IVehicleAI vt+0xB8 (0x442A90) runs the unit's road tracking
                // 0x442420 (UpdateRoads: road matcher 0x441C80 every 0.33 s or 20 m off, else both navs follow the car)
                // and returns its +0x428 nav, about 1 s of travel ahead on the car's own road (wroad::RoadTrack, as the
                // suspect's g_suspectTrack). MW updates a vehicle's tracking only when it is read, as here.
                want = 0.0f;
                if (!c.roadTrack) c.roadTrack = std::make_shared<wroad::RoadTrack>();
                float P[3], V[3], F[3];
                ToMWv(pos[0], pos[1], pos[2], P);
                ToMWv(vel[0], vel[1], vel[2], V);
                ToMWv(fr[0], fr[1], fr[2], F);
                c.roadTrack->Update(g_now, P, V, F);
                if (c.roadTrack->ahead.valid) {
                    const Vec3 fp = FromMW(c.roadTrack->ahead.pos);
                    float sx = fp.x - pos[0], sy = fp.y - pos[1], sl = hypotf(sx, sy);
                    if (sl > 0.5f) { dx = sx / sl; dy = sy / sl; seekDist = sl; }
                    static double s_log = 0;
                    if (g_now - s_log > 2.0) {
                        s_log = g_now;
                        Log("Race turn-around unit %d: future road %.0f m ahead at %.0f deg off the velocity (segment %d), %d matches / %d misses",
                            c.unit, sl, acosf(Clamp((sx * vel[0] + sy * vel[1]) / (sl * std::max(hypotf(vel[0], vel[1]), 0.01f)), -1.0f, 1.0f)) * 57.29578f,
                            int(c.roadTrack->ahead.seg), c.roadTrack->matches, c.roadTrack->misses);
                    }
                }
            }
            if (rampThink && nosUnit) {
                // P13: AIActionRace::Update's NOS block (nfsmw AIActionRace.cpp; after the ramp and the turn-around, on the
                // think tick as the ramp). GetPotentialNOS: 0 under fMinSpeedForNOS 10 m/s or at / over the ramp (fSpeedLimit),
                // else useable = mUsableNOS 1 x Lerp(0.33, 1, skill 1) = 1, needed = (was on ? 0 : 1 x Lerp(0.5, 0.3, skill)
                // = 0.3), (bottle - needed) x mBottleTime when the bottle is above it. can_nos = !mTurnAroundActive &&
                // !need_to_stop && !is_staging && potential > 0 (need_to_stop = IsDestroyed: wrecked units don't drive here;
                // no staging in pursuit). skill_scale = AiNosScaleTable(1) = 1 (no speed traps in pursuit). Off: on after
                // mNOSTimer < -Lerp(20, 4, 1) = -4 s, the nav not occluded (WRoadNav::IsOccluded = cookie trail &&
                // occlusion: hasBuffer && (sideL || sideR)), speed gap (fPotentialSpeed - speed) > 15 m/s and acceleration gap
                // (potential - actual) > 0.5 x potential. On: stays on until mNOSTimer > Lerp(2, 4, 1) = 4 s and (speed gap < 5
                // or acceleration gap < 0.15 x potential). Timer: max(t + dT, 0) while wanted, min(t - dT, 0) while not.
                constexpr float kSkill = 1.0f;
                float potentialNos = 0.0f;
                if (spd >= 10.0f && spd < c.raceS && nosCapability > 0.0f) {
                    const float needed = wasNos ? 0.0f : 1.0f * (0.5f + (0.3f - 0.5f) * kSkill);
                    if (nosBottle > needed) potentialNos = (nosBottle - needed) * nosCapSecs;
                }
                const bool occluded = c.nav && c.nav->hasBuffer && (c.nav->sideL || c.nav->sideR);
                const bool canNos = !turnAround && potentialNos > 0.0f;
                bool wantNos = false;
                if (canNos) {
                    const float speedGap = wantRace - spd, accelGap = acc - rampAccelNow;
                    if (!wasNos) {
                        if (c.raceNosTimer < -(20.0f + (4.0f - 20.0f) * kSkill) && !occluded && speedGap > 15.0f && accelGap > acc * 0.5f) wantNos = true;
                    } else {
                        wantNos = true;
                        if (c.raceNosTimer > 2.0f + (4.0f - 2.0f) * kSkill && (speedGap < 5.0f || accelGap < acc * 0.15f)) wantNos = false;
                    }
                }
                c.raceNosTimer = wantNos ? std::max(c.raceNosTimer + rdt, 0.0f) : std::min(c.raceNosTimer - rdt, 0.0f);
                c.nosReq = wantNos;
                {   // diagnostic: how often each gate holds for Race NOS units, every 10 s
                    static double s_at = 0; static int s_n, s_pot, s_timer, s_occ, s_gap, s_acc, s_on;
                    ++s_n; s_pot += potentialNos > 0.0f; s_timer += c.raceNosTimer < -4.0f || wasNos; s_occ += occluded;
                    s_gap += wantRace - spd > 15.0f; s_acc += acc - rampAccelNow > acc * 0.5f; s_on += wantNos;
                    if (g_now - s_at > 10.0) {
                        if (s_n) Log("P13 Race NOS gates (think updates %d, capability %.2f = min(own, player %.2f; U2 +0x2AC read %.3f)): potential > 0 %d, "
                                     "timer %d, occluded %d, speed gap > 15 m/s %d, accel gap > half %d, on %d", s_n, nosCapability, PlayerNosBoost(),
                                     g_playerCar ? ReadPlayerNosBoost() : -1.0f,
                                     s_pot, s_timer, s_occ, s_gap, s_acc, s_on);
                        s_at = g_now; s_n = s_pot = s_timer = s_occ = s_gap = s_acc = s_on = 0;
                    }
                }
            }
        }
        c.dbgTl0 = c.dbgTlAv = c.dbgLim = c.dbgSeek = -1.0f;
        bool ramHold = false;
        if (c.headOnRam) {
            // NF8, MW AIActionHeadOnRam::Execute (0x421560, HeadOnRamSeek): seek = position + the intercept velocity at
            // the car's own speed (rigid body vt+0x2C), wanted speed 27.78 m/s. No avoidance. A car standing still has
            // no intercept velocity (its seek is itself): it keeps its heading until it moves.
            float own[3], ov[3], tp[3], tv[3];
            ToMWv(pos[0], pos[1], pos[2], own);
            ToMWv(vel[0], vel[1], vel[2], ov);
            Vec3 pv = g_vel;
            if (g_playerCar) BodyVelocity(g_playerCar, &pv);
            ToMWv(g_playerPos.x, g_playerPos.y, g_playerPos.z, tp);
            ToMWv(pv.x, pv.y, pv.z, tv);
            const float ownSpeed = sqrtf(ov[0] * ov[0] + ov[1] * ov[1] + ov[2] * ov[2]);
            const mwai::V3 seekM = HeadOnRamSeek(own, ownSpeed, tp, tv);
            const float sm[3] = {seekM.x, seekM.y, seekM.z};
            const Vec3 seek = FromMW(sm);
            const float sx = seek.x - pos[0], sy = seek.y - pos[1], sl = hypotf(sx, sy);
            if (sl > 0.01f) { dx = sx / sl; dy = sy / sl; seekDist = sl; } else { dx = bhx; dy = bhy; }
            want = 27.777779f;   // 0x41DE38E4
            c.dbgTl0 = sl;
        } else if (c.ramming) {
            // MW AIActionRam::Execute (0x427C40): travel from 0x4135F0 / 0x413AB0 (mw_copai.h RamTravel: the goal's
            // offset B in the suspect's frame, led along its velocity), wanted speed |travel| capped by the action's
            // ramp (+0x64, 0x40A5E0): the current speed rising by the suspect car's acceleration at that speed (target
            // vt+0x78; U2: PlayerPerf, the car's own handling block with its upgrades) x the cop's AccelerationMultiplier (0xCC320329), to at most
            // min(MAXIMUM_AI_SPEED, the suspect's top speed (vt+0x74) x TopSpeedMultiplier, 0xEC57E16B; the unit's own); seek =
            // position + travel. No turn limit or slope term (unlike PursuitOffRoad). The x1.2/x1.5/x1.1 boosts behind
            // vt+0x124 (IPursuit::GetIsAJerk) are ported since 2026-11-11 (g_jerk).
            using mwai::V3;
            V3 facing = {g_heading.x, g_heading.y, 0};
            if (BYTE* pb = g_playerCar ? ReadAt<BYTE*>(g_playerCar, kCarBody) : nullptr) {
                const float* r = reinterpret_cast<const float*>(pb + 0x70);
                facing = {r[0], r[1], r[2]};
            }
            bool redirected = false;
            V3 travel = mwai::RamTravel({pos[0], pos[1], pos[2]}, {g_playerPos.x, g_playerPos.y, g_playerPos.z},
                                        {g_vel.x, g_vel.y, g_vel.z}, facing, c.goalB[0], c.goalB[1],
                                        c.goal == mwai::GOAL_COLLAPSE, &redirected);
            if (redirected && g_now - c.pullOverLog >= 1.0) {
                c.pullOverLog = g_now;
                const V3 raw = mwai::RamTravel({pos[0], pos[1], pos[2]}, {g_playerPos.x, g_playerPos.y, g_playerPos.z},
                                              {g_vel.x, g_vel.y, g_vel.z}, facing, c.goalB[0], c.goalB[1]);
                Log("MW PullOver redirect unit %d: slot %.1f %.1f dist %.1f travel %.1f %.1f -> %.1f %.1f", c.unit,
                    c.goalB[0], c.goalB[1], c.dist, raw.x, raw.y, travel.x, travel.y);
            }
            c.dbgTl0 = mwai::Len(travel);
            // B5/B42 editor: Codex. MW 0x427C8E..0x427CE0 skips ALL car avoidance unless the goal is
            // AIGoalPullOver (collapse: hash initialised at 0x8847A0 -> [0x90D6F0]). PIT / Ram go straight
            // to 0x427F19. PullOver uses CollapseAggression, not zero: p4=(1-x)*4, p5=p4+1.5.
            // Pursuit vt+0x124's (GetIsAJerk) aggression 1 override: ported 2026-11-11 (g_jerk).
            c.avCars = c.avWall = c.avEdge = 0.0f;
            if (c.goal == mwai::GOAL_COLLAPSE) {
                const float aggression = g_jerk.on ? 1.0f : H().collapseAggression;   // (nfsmw AIActionRam: 1 for a jerk)
                const float p4 = (1.0f - aggression) * 4.0f;
                const V3 C = CarAvoidance(c.car, p4, p4 + 1.5f);
                LogBigPush(c, "collapse ram");
                c.avCars = mwai::Len(C);
                travel = mwai::BlendAvoidance(travel, C, 15.277779f, 0.06545454f);
                // MW 0x4280B1..0x428148: hold brake + handbrake when the original led travel is tiny.
                ramHold = c.dbgTl0 < (1.0f - aggression) * 0.05555556f + 0.1388889f;
            }
            c.dbgTlAv = mwai::Len(travel);
            float tl = mwai::Len(travel);
            const Perf& sp = PlayerPerf();
            if (sp.ok) {   // (jerk: TopSpeedMultiplier x1.2, AccelerationMultiplier x1.5, MAXIMUM_AI_SPEED x1.1)
                const float jT = g_jerk.on ? 1.2f : 1.0f, jA = g_jerk.on ? 1.5f : 1.0f, jM = g_jerk.on ? 1.1f : 1.0f;
                c.ramThinkT += dt;   // (on the think tick, see ActionThinkTick)
                if (ActionThinkTick(c, dt)) {
                    mwai::SpeedRamp(c.ramRamp, rampSpd, std::min(CopMaxAiKmh(ci) / 3.6f * jM, sp.top * CopTopSpeedMult(ci) * jT),
                                    AccelTor(sp, spd) * CopAccelMult(ci) * jA, c.ramThinkT);
                    c.ramThinkT = 0.0f;
                }
                if (c.ramRamp < tl) c.dbgLim = c.ramRamp;
                tl = std::min(tl, c.ramRamp);
            }
            float sl = hypotf(travel.x, travel.y);
            if (sl > 0.01f) { dx = travel.x / sl; dy = travel.y / sl; seekDist = sl; }
            want = tl;
        } else if (direct) {
            // MW AIActionPursuitOffRoad::Execute (0x427040): wanted travel from 0x420400 (mw_copai.h OffRoadTravel),
            // capped by the action's speed ramp (+0xB0, 0x40A5E0): the car's own speed rising by the suspect car's
            // acceleration at that speed (MW: its table from engine and gears, 0x673810 / IVehicleAI vt+0x78; here
            // U2: PlayerPerf, its own handling block with upgrades) x AccelerationMultiplier less the slope's share of g (9.81), to at
            // most min(MAXIMUM_AI_SPEED, the suspect's top speed x TopSpeedMultiplier) (the unit's own aivehicle/
            // <car>, L32); then the turn limit 125 - (1 - cos)/|travel| x speed x 263.9, at least 11.1 m/s
            // (0x8915F8/0x8915FC/0x8915F4). Seek = position + travel, wanted speed = |travel|. Avoidance: below
            // (WallAvoidance / CarAvoidance / RoadEdgeAvoidance). The suspect's NOS (0x404020 vt+0x20) takes the acceleration x0.2
            // (PlayerNosEngaged). The cop's own NOS (P13): AIVehicle::DoNOS 0x414DB0 at the end of this branch.
            using mwai::V3;
            c.offHist.Add(sqrtf(g_vel.x * g_vel.x + g_vel.y * g_vel.y + g_vel.z * g_vel.z), dt);
            float reacted = c.offHist.Get(mwai::kSpeedReactionTime[Clamp(g_heat, 1, 10) - 1]);
            V3 facing = {g_heading.x, g_heading.y, 0};
            if (BYTE* pb = g_playerCar ? ReadAt<BYTE*>(g_playerCar, kCarBody) : nullptr) {
                const float* r = reinterpret_cast<const float*>(pb + 0x70);
                facing = {r[0], r[1], r[2]};
            }
            V3 travel = mwai::OffRoadTravel({pos[0], pos[1], pos[2]}, {g_playerPos.x, g_playerPos.y, g_playerPos.z},
                                            {g_vel.x, g_vel.y, g_vel.z}, facing, c.side, c.along, reacted);
            if (c.nav && wroad::Loaded()) travel = OffRoadNavSeek(c, pos, vel, bhx, bhy, travel, facing);   // B23: 0x420400's nav part
            const V3 b91Seek = travel;   // (B91 diagnostic: the seek before the limiter)
            V3 b91W{}, b91C{}, b91R{};
            float tl = mwai::Len(travel);
            c.dbgSeek = tl;
            // (jerk, nfsmw AIActionPursuitOffRoad: TopSpeedMultiplier x1.2, AccelerationMultiplier x1.5, MAXIMUM_AI_SPEED x1.1)
            const float jT = g_jerk.on ? 1.2f : 1.0f, jA = g_jerk.on ? 1.5f : 1.0f, jM = g_jerk.on ? 1.1f : 1.0f;
            float cap = CopMaxAiKmh(ci) / 3.6f * jM;   // the unit's aivehicle MAXIMUM_AI_SPEED x 0.2778 (0x89098C)
            const Perf& sp = PlayerPerf();
            if (sp.ok) {
                cap = std::min(cap, sp.top * CopTopSpeedMult(ci) * jT);
                float accel = AccelTor(sp, spd) * CopAccelMult(ci) * jA - fwd[2] * 9.81f;
                if (PlayerNosEngaged()) { accel *= 0.2f; ++g_nosCapped; }   // 0x427040: the suspect's NOS on -> x0.2 (0x890864)
                {   static double s_nosAt = 0;
                    if (g_now - s_nosAt > 10.0) { if (g_nosCapped) Log("NOS: suspect's NOS on, off-road acceleration x0.2 on %d unit updates in 10 s", g_nosCapped); s_nosAt = g_now; g_nosCapped = 0; } }
                c.offThinkT += dt;   // (on the think tick, see ActionThinkTick)
                if (ActionThinkTick(c, dt)) {
                    mwai::SpeedRamp(c.offRamp, rampSpd, cap, accel, c.offThinkT);
                    c.offThinkT = 0.0f;
                }
                cap = c.offRamp;
            }
            const float b91Lim = cap;
            if (cap < tl && tl > 0.0f) { travel = travel * (cap / tl); tl = cap; }
            c.dbgTl0 = tl;
            // 0x427040: avoidance = road edge (0x406B70) + cars (0x423990, p4 2.7 / p5 5.3) + wall (0x412310), blended
            // into the travel (9.7222 / 0.144), then the turn limit below
            {
                const V3 W = WallAvoidance(pos, vel), C = CarAvoidance(c.car, 2.7f, 5.3f), R = RoadEdgeAvoidance(c.nav.get(), pos, vel);
                LogBigPush(c, "off-road");
                c.avWall = mwai::Len(W); c.avCars = mwai::Len(C); c.avEdge = mwai::Len(R);
                b91W = W; b91C = C; b91R = R;
                NoteAvoidance(c.avWall, c.avCars, c.avEdge);
                c.edgeL = g_edgeL; c.edgeR = g_edgeR; c.edgeSrc = g_edgeSrc;
                travel = mwai::BlendAvoidance(travel, R + C + W, 9.722222f, 0.144f);
                tl = mwai::Len(travel);
                c.dbgTlAv = tl;
            }
            float vl = sqrtf(vel[0] * vel[0] + vel[1] * vel[1] + vel[2] * vel[2]);
            if (vl > 0.1f && tl > 0.1f) {   // 0x890CD4
                float bend = 1.0f - (travel.x * vel[0] + travel.y * vel[1] + travel.z * vel[2]) / (tl * vl);
                float lim = std::max(125.0f - bend / tl * vl * 263.88892f, 11.111112f);
                if (lim < tl) { travel = travel * (lim / tl); tl = lim; c.dbgLim = lim; }
            }
            B91Why(c, pos, spd * 3.6f, b91Seek, b91Lim, b91W, b91C, b91R, tl);
            float sl = hypotf(travel.x, travel.y);
            if (sl > 0.01f) { dx = travel.x / sl; dy = travel.y / sl; seekDist = sl; }
            want = tl;
            // P13, end of 0x427040: the suspect's NOS input starting (and the unit's own off) holds the unit's NOS off for
            // kNOSDelay 1.5 s (+0xB8 = 0x3FC00000; while > 0: -dt, SetControlNOS(false)); else IVehicleAI vt+0x30 =
            // AIVehicle::DoNOS 0x414DB0. U2 adaptation: the suspect's fNOS input = U2's NOS engaged (PlayerNosEngaged).
            {
                const bool userLast = c.offUserNosLast;
                c.offUserNosLast = PlayerNosEngaged();
                if (c.offNosCountDown > 0.0f) { c.offNosCountDown -= dt; c.nosReq = false; }
                else if (!c.nosReq && c.offUserNosLast && !userLast) c.offNosCountDown = 1.5f;
                else {
                    // DoNOS (0x414DB0), hysteresis on the current fNOS: wanted speed (+0x38) > 33.33 / 25 m/s on, speed
                    // (IVehicle vt+0x90) > 22.22 / 13.89, wanted - speed > 16.67 / 2.78 (0x8910DC..0x89103C), and the
                    // velocity (rigid body vt+0x24) along the direction to the seek (+0x3C) > 0.95 / 0.8 x speed.
                    const bool on = c.nosReq;
                    bool nos = false;
                    if (want > (on ? 25.000002f : 33.333336f) && spd > (on ? 13.888889f : 22.222223f) &&
                        want - spd > (on ? 2.7777779f : 16.666668f)) {
                        const float l = mwai::Len(travel);
                        if (l > 1e-6f) {
                            const float along = (travel.x * vel[0] + travel.y * vel[1] + travel.z * vel[2]) / l;
                            nos = along > (on ? 0.8f : 0.95f) * spd;
                        }
                    }
                    c.nosReq = nos;
                    // diagnostic: how close the off-road units with MW NOS come to DoNOS's gates (10 s summary)
                    static int s_n = 0, s_want = 0, s_spd = 0, s_gap = 0, s_on = 0;
                    static double s_at = 0;
                    if (mwchassis::NosState(rb, nullptr, nullptr)) {
                        ++s_n; s_want += want > 33.333336f; s_spd += spd > 22.222223f; s_gap += want - spd > 16.666668f; s_on += nos;
                    }
                    if (g_now - s_at > 10.0) {
                        if (s_n) Log("P13 DoNOS gates (NOS units, off-road updates %d): wanted > 120 km/h %d, speed > 80 km/h %d, wanted - speed > 60 km/h %d, on %d", s_n, s_want, s_spd, s_gap, s_on);
                        s_at = g_now; s_n = s_want = s_spd = s_gap = s_on = 0;
                    }
                }
            }
        }
        {   // test diagnostic: a unit 8-30 m ahead of the suspect, in the chase camera's view (screenshots)
            static double s_aheadLog = 0;
            const float ax = pos[0] - g_playerPos.x, ay = pos[1] - g_playerPos.y, along = ax * g_heading.x + ay * g_heading.y;
            if (along > 8.0f && along < 30.0f && fabsf(ax * g_heading.y - ay * g_heading.x) < 0.6f * along && g_now - s_aheadLog > 3.0) {
                s_aheadLog = g_now;
                Log("in view: unit %d %.0f m ahead (%s)", c.unit, along, ci.model);
            }
        }
        {   // B3 diagnostic: a sudden velocity change = a hit; where (nearest car, offset from the road centreline)
            float bx = vel[0] - c.bumpV[0], by = vel[1] - c.bumpV[1], bz = vel[2] - c.bumpV[2];
            float bdv = sqrtf(bx * bx + by * by + bz * bz);
            if (bdv > 4.0f && g_now - c.bumpLog > 1.0) {
                c.bumpLog = g_now;
                float nd = hypotf(g_playerPos.x - pos[0], g_playerPos.y - pos[1]);
                const char* nk = "the player";   // B98: what the nearest car is (as the MW logger's contact kinds)
                for (const auto& o : g_cars)
                    if (o.car && o.inWorld && o.car != c.car) {
                        const float d = hypotf(o.pos.x - pos[0], o.pos.y - pos[1]);
                        if (d < nd) { nd = d; nk = Managed(o.car) ? "police" : "traffic"; }
                    }
                roads::Point rp{}; float rdx = 1, rdy = 0, w14 = 0, w16 = 0;
                float rd = roads::Loaded() ? roads::NearestRoadPoint(pos[0], pos[1], pos[2], 40.0f, &rp, &rdx, &rdy, &w14, &w16) : 40.0f;
                float off = (pos[0] - rp.x) * -rdy + (pos[1] - rp.y) * rdx;
                Log("unit %d bump dv %.1f at %.0f km/h (%s), nearest car %.1f m (%s), road off %+.1f (dist %.1f) w14 %.1f w16 %.1f, pos %.0f %.0f",
                    c.unit, bdv, sqrtf(c.bumpV[0] * c.bumpV[0] + c.bumpV[1] * c.bumpV[1]) * 3.6f,
                    c.headOnRam ? "HeadOnRam" : c.ramming ? "Ram" : direct ? "OffRoad" : "Race", nd, nk, off, rd, w14, w16, pos[0], pos[1]);
                {   // B126: how the unit met it: velocity before / after, its last aim, and the permanent wall on the way there
                    const float up[3] = {pos[0], pos[1], pos[2]}, ua[3] = {c.heldSeek[0], c.heldSeek[1], pos[2]};
                    const float al = hypotf(ua[0] - up[0], ua[1] - up[1]), wt = wroad::WallAlong(up, ua);
                    Log("B126 hit unit %d: v %.1f %.1f -> %.1f %.1f, facing %.2f %.2f, aim %.0f m at %.0f %.0f, wall on the way %.1f m, nav seg %d type %d "
                        "side %d/%d margin %.1f, avoid W %.2f, unstick %d", c.unit, c.bumpV[0], c.bumpV[1], vel[0], vel[1], bhx, bhy, al, ua[0], ua[1],
                        wt <= 1.0f ? wt * al : -1.0f, c.nav ? c.nav->seg : -1, c.nav ? c.nav->navType : -1, c.nav ? c.nav->sideL : 0,
                        c.nav ? c.nav->sideR : 0, c.nav ? c.nav->margin : 0.0f, c.avWall, int(c.mwReverse > 0.0f));
                }
                if (bdv > 8.0f && nd > 6.0f) LogStuckAround("hit", c.car, {pos[0], pos[1], pos[2]});
            }
            c.bumpV[0] = vel[0]; c.bumpV[1] = vel[1]; c.bumpV[2] = vel[2];
        }
        {   // B126 diagnostic, 10 s summary: units on the chase, how often a permanent wall lies between the car and its aim,
            // and how often a unit on full gas stands still
            static int s_n = 0, s_wall = 0, s_stand = 0;
            static double s_at = 0;
            const float up[3] = {pos[0], pos[1], pos[2]}, ua[3] = {c.heldSeek[0], c.heldSeek[1], pos[2]};
            if (c.thinkHeld) {
                ++s_n;
                s_wall += wroad::WallAlong(up, ua) <= 1.0f;
                s_stand += c.mwLastGas > 0.9f && spd < 1.0f;
            }
            if (g_now - s_at > 10.0) {
                if (s_n) Log("B126 aims: %d unit updates, wall between car and aim %.2f %%, standing on full gas %.2f %%", s_n, 100.0 * s_wall / s_n, 100.0 * s_stand / s_n);
                s_at = g_now; s_n = s_wall = s_stand = 0;
            }
        }
        // MW AIActionGetUnstuck (0x4115C0): while the driver is trying to move, every 3 s (0x890604) check how far the
        // car got; under 3 m, back up for 2 s (AIVehicle reversing, which the steering and gas/brake follow).
        bool unstick = c.mwReverse > 0.0f;
        if (unstick) {
            c.mwReverse -= dt;
            if (c.mwReverse <= 0.0f) {
                // UpdateReverseOverride (0x408730): timer out -> first gear; GetUnstuck finished (IsFinished = no override):
                // FinishAction ResetDriveToNav(SELECT_VALID_LANE = 2), then the goal's next action begins again (Race begin
                // 0x42EF90 / PursuitOffRoad 0x412200 / Ram 0x4135B0 / Traffic 0x420180 / HeadOnRam, Airborne re-tested).
                // Until 2026-11-17 the interrupted action carried on with its old state and nav.
                c.revGear = false;
                if (c.nav && wroad::Loaded()) {
                    float P[3], F[3];
                    ToMWv(pos[0], pos[1], pos[2], P);
                    ToMWv(bhx, bhy, 0.0f, F);
                    c.nav->ResetDriveTo(P, F, 2);
                }
                c.raceBegun = c.offRoad = c.ramming = c.headOnRam = c.airAction = false;
                const auto ut = g_unitTraffic.find(c.car);
                if (ut != g_unitTraffic.end()) ut->second.begun = false;
                Log("unit %d: MW GetUnstuck finished (nav reset to a valid lane, %s action begins again)", c.unit,
                    c.trafficAction ? "Traffic" : "the goal's");
            }
        }
        else if (c.mwLastGas < 0.5f) c.mwStuckTime = 0.0f;   // not on the gas (input +0x14 < 0.5; +8 is 0 for AI cars): not stuck
        else if (c.mwStuckTime <= 0.0f) { c.mwStuckTime = dt; c.mwStuckX = pos[0]; c.mwStuckY = pos[1]; }
        else if ((c.mwStuckTime += dt) >= 3.0f) {
            c.mwStuckTime = 0.0f;
            if (hypotf(pos[0] - c.mwStuckX, pos[1] - c.mwStuckY) < 3.0f) {
                c.mwReverse = 2.0f;   // IVehicleAI vt+0x10(2.0): reverse timer (0x4086E0)
                // 0x4086E0 shifts the other way: to reverse, or to first when the car was already reversing (the reverse
                // rule's gear, c.revGear): then the 2 s override drives forward. Until 2026-11-17 always backwards.
                c.unstickFwd = c.revGear;
                // vt+0x50(0) = ResetDriveToNav(0) (0x422610): the navigator back on the road at the car (centre line), its
                // search dropped. Without it a unit stopped by a crash kept steering at a nav left ~100 m ahead (it only
                // moves forward, 0x414960), straight back into the same wreck (play test 16, unit 76: margin 114 m).
                if (c.nav && wroad::Loaded()) {
                    float P[3], F[3];
                    ToMWv(pos[0], pos[1], pos[2], P);
                    ToMWv(bhx, bhy, 0.0f, F);
                    c.nav->ResetDriveTo(P, F, 0);
                }
                Log("unit %d stuck (moved under 3 m in 3 s): %s for 2 s (MW GetUnstuck)", c.unit, c.unstickFwd ? "driving forward" : "backing up");
            }
        }
        // nfsmw AIActionGetUnstuck::Update: while it runs (AIACTION_SCORE_HIGH, over the other actions until the reverse
        // override ends) the drive speed is 15 m/s and the interrupted action's outputs (Ram's PullOver hold) don't apply.
        // Until 2026-11-11 the interrupted action's wanted speed stayed: under 0.5 m/s the gas/brake controller braked
        // instead of backing up.
        if (unstick) { want = 15.0f; ramHold = false; }
        // MW runs a unit's actions (target point, wanted speed, holds) in its think task (0.0444 s, config.h; AIVehiclePursuit
        // 0x43B1C0 -> 0x43ADA0(0.125)) and only the drive step (steering, gas / brake, gear) every tick, towards the last
        // drive target (mDest) and drive speed. The mod's actions run every frame; their outputs are sampled every
        // [Pursuit] CopThinkInterval (default 0.125 = MW) and held: the target as a world point (steered at from where the
        // car is now), the wanted speed and the PullOver hold. Default since 2026-11-18 (user, after the A/B: steering
        // reversals 0.52-0.59 -> 0.20-0.30 per unit-s, gas<->brake +25 %, fewer hits on the suspect); CopThinkInterval = 0
        // = every frame as before (the user's way back if the pursuit feels off). -perframeai (test) forces 0.
        static const bool perFrameAi = strstr(GetCommandLineA(), "-perframeai") != nullptr;
        const float thinkStep = perFrameAi ? 0.0f : g_cfg.copThinkInterval;
        if (thinkStep > 0.0f) {
            c.thinkAcc += dt;
            // (GetUnstuck starting or ending samples at once: the held Ram outputs - PullOver hold, its wanted speed - must
            // not run over the reverse override; review 2026-11-20)
            const bool unstickChanged = unstick != c.heldUnstick;
            if (c.thinkAcc >= thinkStep || !c.thinkHeld || unstickChanged) {
                if (!unstickChanged || c.thinkAcc >= thinkStep) c.thinkAcc = std::max(0.0f, std::min(c.thinkAcc - thinkStep, thinkStep));
                c.thinkHeld = true;
                c.heldUnstick = unstick;
                c.heldSeek[0] = pos[0] + dx * std::max(seekDist, 1.0f);
                c.heldSeek[1] = pos[1] + dy * std::max(seekDist, 1.0f);
                c.heldWant = want;
                // -gaslog THINK (B91 braking on straights, 2026-12-04): the recorded unit's off-road pieces per think, as
                // MWPursuitLog's `MW think` (seek before the limiter, the limiter +0xB0, after it, after the avoidance
                // blend, the turn limit when it cut, the wanted speed)
                if (g_gasCar == c.car && g_now < g_gasUntil && c.offRoad)
                    Log("THINK u%d sim %d spd %.3f lim %.3f | seek %.3f capped %.3f blended %.3f turn %.3f | want %.3f | walls %.2f sep %.2f road %.2f",
                        c.unit, *reinterpret_cast<int*>(kSimTicks), spd, c.offRamp, c.dbgSeek, c.dbgTl0, c.dbgTlAv, c.dbgLim, want,
                        c.avWall, c.avCars, c.avEdge);
                c.heldRamHold = ramHold;
            } else {
                want = c.heldWant;
                ramHold = c.heldRamHold;
                const float hx2 = c.heldSeek[0] - pos[0], hy2 = c.heldSeek[1] - pos[1], hl2 = hypotf(hx2, hy2);
                if (hl2 > 0.5f) { dx = hx2 / hl2; dy = hy2 / hl2; }
            }
        }
        // MW AIVehicle 0x415140, on for MW's actions (they set the drive flags to 7 each update, IVehicleAI vt+0x2C; bit 4 =
        // this rule): below 15 m/s (0x890DAC), or once in reverse, the gearbox takes reverse while the seek point lies
        // over 135 deg behind the car (dot < -0.707, 0x8910E8) and drive again once it is ahead (dot > 0). The
        // steering and gas/brake follow the reverse gear (0x42A390 / 0x42A0B0).
        if (c.trafficAction) c.revGear = false;   // AIActionTraffic drives with flags 3 (0x411F80): no reverse rule (bit 4)
        else if (unstick) {}                       // OnReverse 0x415140 returns at once under the reverse override
        else if (c.revGear || spd < 15.0f) {
            float sl = hypotf(dx, dy);
            float dot = sl > 1e-3f ? (dx * bhx + dy * bhy) / sl : 1.0f;
            if (c.revGear && dot > 0.0f) c.revGear = false;
            else if (!c.revGear && dot < -0.707f) c.revGear = true;
        }
        // B25 test: hold reverse for 6 s after this unit begins driving, then release it to normal AI.
        // Hidden harness only; exercise the real gearbox/tyres, never write velocity or position.
        static const bool reverseTest = strstr(GetCommandLineA(), "-bgtest") && strstr(GetCommandLineA(), "-reversetest");
        if (reverseTest) c.reverseTestTime += dt;
        const bool forceReverse = reverseTest && c.reverseTestTime >= 2.0f && c.reverseTestTime < 8.0f;
        const bool reversing = forceReverse || (unstick ? !c.unstickFwd : c.revGear);
        // MW's pursuit class controllers (mw_copai.h): PID steering 0x42A390, gas/brake 0x42A0B0. Neither has the
        // generic AI's handbrake turn for a target behind (0x42A390 clears +0xA8).
        const float simNow = float(*reinterpret_cast<int*>(kSimTicks)) / 4000.0f;
        const float speed3d = sqrtf(vel[0] * vel[0] + vel[1] * vel[1] + vel[2] * vel[2]);
        // MW runs this drive step every sim step (0x408690, 1/180 s; the mod 1/60, DriveStep()); the outputs are held between steps. Per frame (as
        // until 2026-10-26; test option -perframe) at ~180 fps GasBrake's per-call integration ran 3x fast and the PIDs'
        // 5-sample derivative means covered 28 ms instead of 83 ms.
        static const bool perFrame = strstr(GetCommandLineA(), "-perframe") != nullptr;
        if (perFrame) {
            c.heldFrac = c.mw.Steer(bhx, bhy, dx, dy, speed3d, spd, std::max(want, 0.0f), reversing, dt, simNow);
            c.heldU = c.mw.GasBrake(spd, std::max(want, 0.0f), reversing, dt);
        } else {
            const float kStep = DriveStep();
            c.stepAcc = std::min(c.stepAcc + dt, kDriveBacklog);
            // -gaslog (test): every controller step of one close-chase unit for 10 s, with the frame's sim clock, to see
            // how U2's speed readings feed 0x42A0B0's rate-of-change term (B91, user 2026-11-21: units won't get ahead)
            static const bool gasLog = strstr(GetCommandLineA(), "-gaslog") != nullptr;
            if (gasLog && g_gasCar && g_now > g_gasUntil + 5.0) g_gasCar = nullptr;   // next record 5 s after (B91 brake trace)
            if (gasLog && c.offRoad && !g_gasCar && spd > 15.0f) { g_gasCar = c.car; g_gasUntil = g_now + 10.0; Log("GASLOG: unit %d", c.unit); }
            int steps = 0;
            while (c.stepAcc >= kStep) {
                c.stepAcc -= kStep;
                c.heldFrac = c.mw.Steer(bhx, bhy, dx, dy, speed3d, spd, std::max(want, 0.0f), reversing, kStep, simNow);
                c.heldU = c.mw.GasBrake(spd, std::max(want, 0.0f), reversing, kStep);
                if (gasLog && c.car == g_gasCar && g_now < g_gasUntil)
                    Log("GASLOG u%d step %d frame dt %.4f sim %d spd %.3f want %.3f err %+.3f | I %+.3f D %+.3f (de %+.2f) P %+.3f -> state %+.3f steer %+.3f",
                        c.unit, steps, dt, *reinterpret_cast<int*>(kSimTicks), spd, want, spd - want, c.mw.lastI, c.mw.lastD,
                        c.mw.speed.de.mean, c.mw.lastP, c.mw.gasState, c.heldFrac);   // steer: 0x42A390's output (MW step lines' steer)
                ++steps;
            }
            if (gasLog && c.car == g_gasCar && g_now < g_gasUntil && steps == 0)
                Log("GASLOG u%d no step frame dt %.4f sim %d spd %.3f", c.unit, dt, *reinterpret_cast<int*>(kSimTicks), spd);
        }
        float frac = c.heldFrac, u = c.heldU;
        c.pedal = u;
        // MW PullOver's early input-write branch bypasses gas/brake and clears steer (0x428100).
        if (ramHold) { u = c.pedal = -1.0f; frac = 0.0f; }
        if (ramHold != c.ramHolding) {
            c.ramHolding = ramHold;
            Log("MW PullOver hold unit %d: %d travel %.3f", c.unit, int(ramHold), c.dbgTl0);
        }
        ++g_dsFrames;
        g_dsSecs += dt;
        if (fabsf(frac) > 0.95f) ++g_dsLock;
        if ((frac > 0.3f && c.lastFrac < -0.3f) || (frac < -0.3f && c.lastFrac > 0.3f)) ++g_dsFlips;
        if ((u > 0.05f && c.lastU < -0.05f) || (u < -0.05f && c.lastU > 0.05f)) ++g_dsSwitch;
        c.lastFrac = frac;
        c.lastU = u;
        float gas = std::max(u, 0.0f), brake = std::max(-u, 0.0f);
        if (forceReverse) { gas = spd > 1.0f ? 0.0f : 1.0f; brake = spd > 1.0f ? 1.0f : 0.0f; frac = 0.0f; }
        if (reversing && g_now - c.reverseLog >= 0.5) {
            c.reverseLog = g_now;
            Log("B25 reverse unit %d: speed %+.2f km/h gas %.3f brake %.3f forced %d", c.unit,
                spd * 3.6f, gas, brake, int(forceReverse));
        }
        // GetUnstuck checks the AI's intent (MW input gas >= 0.5).
        c.mwLastGas = std::max(u, 0.0f);
        // MW AIActionAirborne (factory 0x428220, ctor 0x421BD0, vt 0x8914A0, priority 0; in every pursuit goal). The goal's
        // update 0x42B070 asks every other action CanBeAttempted (0x407080) and switches when the current one is finished
        // (vt+0xC) or its priority is not above the candidate's: Airborne (0) takes over from Race (0), not from PursuitOffRoad
        // (0.01), Ram / HeadOnRam (0.1). 0x407080: with +0x54 set, +0x58 += dt and attemptable once over 1.5 s (0x890D44);
        // else +0x54 = no wheel on the ground. Execute 0x4070F0: gas, brake, steering, handbrake, NOS = 0, +0x54 refreshed;
        // finished (0x4070E0) once +0x54 is clear (then Race takes over again). U2 adaptations: wheels on the ground from
        // U2's MeloMvr wheel system (g_copWheelsOn; unknown = on the ground, e.g. a car not in the tyre pass); GetUnstuck's
        // reversing is kept as a higher action (its priority wasn't traced).
        {
            const int onGround = CopWheelsOnGround(RigidBody(c.car));
            if (c.airAction && !c.airFlag) c.airAction = false;   // 0x4070E0 finished: the goal's next action (Race)
            if (!c.airAction) {
                if (c.airFlag) {
                    c.airTime += dt;
                    if (c.airTime > 1.5f && !c.ramming && !c.headOnRam && !direct && !unstick && !c.trafficAction) {   // (Traffic 0.1)
                        c.airAction = true;
                        Log("unit %d: MW action Airborne (%.1f s airborne in all, %d wheels down)", c.unit, c.airTime, onGround);
                    }
                } else {
                    c.airFlag = onGround == 0;
                }
            }
            if (c.airAction) c.airFlag = onGround == 0;   // Execute 0x4070F0 (controls below)
        }
        {   // test diagnostic, traced frame by frame for 1.5 s (once per 8 s): a unit trying to drive but standing still, or
            // one braking hard near the suspect at speed (play test 16: brake 1.0 alongside at the wanted speed)
            const bool stalled = fabsf(spd) < 0.5f && c.dist > 12.0f, closeBrake = c.dist < 15.0f && brake > 0.5f && spd > 10.0f;
            // (live 2026-10-27: a hard brake at 150 km/h in route mode, 15+ m away, went untraced)
            const bool hardBrake = c.dist < 60.0f && brake > 0.5f && spd > 15.0f && want < spd * 0.7f;
            if ((stalled || closeBrake || hardBrake) && g_now > c.dbgTraceNext) { c.dbgTraceUntil = g_now + 1.5; c.dbgTraceNext = g_now + 4.0; }
            if (g_now < c.dbgTraceUntil)
                Log("trace unit %d: dt %.4f dist %.1f spd %+.3f sus %.2f want %.3f ram %d ramp %.3f off %.3f rev %d unstick %d gas %.2f brake %.2f state %+.3f I %+.3f D %+.3f steer %+.2f tl %.2f av %.2f lim %.2f avC %.2f avW %.2f avR %.2f mode %s goal %d hold %d | player slip %.0f acc %+.1f",
                    c.unit, dt, c.dist, spd, Len2D(g_vel), want, int(c.ramming), c.ramRamp, c.offRamp, int(c.revGear), int(unstick), gas,
                    brake, c.mw.gasState, c.mw.speed.Integral(), c.mw.speed.de.mean, frac, c.dbgTl0, c.dbgTlAv, c.dbgLim, c.avCars, c.avWall, c.avEdge, c.headOnRam ? "headonram" : c.ramming ? "ram" : direct ? "direct" : "route", c.goal, int(ramHold), g_playerSlip, g_playerAcc);
        }
        if (c.car == g_pitCar) { gas = brake = frac = 0.0f; }   // -dbpittest: the trial's unit coasts (no AI recovery)
        if (c.airAction) { gas = brake = frac = 0.0f; ramHold = false; c.nosReq = false; }   // MW AIActionAirborne Execute 0x4070F0 (NOS 0 too)
        // P13: AIActionRace::Update ends with SetControlNOS(want_nos) (its NOS block above, on the think tick; the control
        // holds between thinks). Ram / HeadOnRam / Traffic leave the control as it was (MW: they never set it).
        mwchassis::SetNosRequest(rb, c.nosReq);
        {   // -stepprobe (hidden test tool, B91): U2's response delay to a control step. One unit at a time at >= 20 m/s:
            // gas 1 for 0.5 s, brake 0.5 (raw U2 input) for 0.5 s, gas 1 for 0.5 s; every frame logged (time from the
            // step, sim ticks, speed, the inputs written), then 4 s of its own driving.
            static const bool stepProbe = strstr(GetCommandLineA(), "-bgtest") && strstr(GetCommandLineA(), "-stepprobe");
            static void* s_car = nullptr;
            static double s_start = 0, s_next = 0;
            static int s_n = 0;
            if (stepProbe) {
                if (s_car && g_now - s_start > 3.0) { s_car = nullptr; s_next = g_now + 4.0; }
                if (!s_car && g_now > s_next && spd >= 20.0f && !reversing && !ramHold && !c.airAction) {
                    s_car = c.car; s_start = g_now; ++s_n; g_stepProbeCar = s_car;
                    Log("STEPPROBE %d unit %d start at %.2f m/s", s_n, c.unit, spd);
                }
                if (s_car == c.car) {
                    const double t = g_now - s_start;
                    if (t < 0.5) { gas = 1.0f; brake = 0.0f; }
                    else if (t < 1.0) { gas = 0.0f; brake = 0.5f; }
                    else if (t < 1.5) { gas = 1.0f; brake = 0.0f; }
                    if (t < 1.5)
                        Log("STEPPROBE %d t %.4f sim %d spd %.3f gas %.1f brake %.1f steer %+.2f", s_n, t, *reinterpret_cast<int*>(kSimTicks),
                            spd, gas, brake, frac);
                    else { s_car = nullptr; s_next = g_now + 4.0; g_stepProbeCar = nullptr; }
                }
            }
        }
        c.b91Gas = gas; c.b91Brake = brake; c.b91Steer = frac;
        SetNavControls(c.car, gas, brake, ramHold ? 1.0f : 0.0f, frac * 0.7853982f * g_cfg.copSteerSign, reversing);
        c.speed = spd; c.velSet = false;
        c.z = pos[2]; c.px = pos[0]; c.py = pos[1];
        if (const BYTE* rbv = RigidBody(c.car)) c.vzMax = std::max(c.vzMax, fabsf(reinterpret_cast<const float*>(rbv + 0xA0)[2]));
        if (const BYTE* bd = ReadAt<const BYTE*>(c.car, kCarBody)) c.upMin = std::min(c.upMin, reinterpret_cast<const float*>(bd + 0x90)[2]);
        if (g_now - c.lastLog > 2.0) {
            c.lastLog = g_now;
            Log("bounce unit %d: vz max %.2f m/s, up.z min %.2f, speed %.0f km/h", c.unit, c.vzMax, c.upMin, spd * 3.6f);
            c.vzMax = 0.0f; c.upMin = 1.0f;
            Log("drive unit %d: mw %s dist %.0f speed %.0f km/h want %.0f angle %.0f deg steer %+.2f gas %.2f brake %.2f K %.2f/%.3f/%.2f z %.1f sim %d coll %d (ticks %d/%d) spd %.4f m/s offRamp %.3f ramRamp %.3f ram %d suspectSlow %d avoid W %.3f C %.2f R %.3f nav type %d path %d seg %d side %d/%d margin %.1f flips %d rev %d",
                c.unit, c.trafficAction ? "traffic" : direct ? "direct" : "route", c.dist, spd * 3.6f, want * 3.6f, angle * 57.3f, frac, gas, brake,
                c.mw.out.gain[0], c.mw.out.gain[1], c.mw.out.gain[2], pos[2], ReadAt<int>(c.car, kCarSimMode), car[kCarPhysicsAllowed], g_bridgeHits, g_bridgeCalls, spd, c.offRamp, c.ramRamp, int(c.ramming), int(suspectSlow), c.avWall, c.avCars, c.avEdge,
                c.nav ? c.nav->navType : -1, c.nav ? c.nav->pathCount : 0, c.nav ? c.nav->seg : -1, c.nav ? c.nav->sideL : 0,
                c.nav ? c.nav->sideR : 0, c.nav ? c.nav->margin : 0.0f, c.nav ? c.nav->flips : 0, int(c.revGear));
            if (c.fleeing)
                // (live31: this printed the kinematic driver's route, always empty for MW's physics driver: now the
                // unit's navigator path, type 3 with one; MW's goal search (0x787C90 -> 0x785A00, box +-32 m) finds no road
                // for a goal kilometres off the map, as the close-range flee goal (FleeGoal, suspect speed x 500 m) is)
                Log("   fleeing unit %d: goal %.0f %.0f (%.0f m from the suspect, %.0f m from the unit), nav type %d path %d, aim %.0f %.0f",
                    c.unit, c.fleeGoal.x, c.fleeGoal.y, hypotf(c.fleeGoal.x - g_playerPos.x, c.fleeGoal.y - g_playerPos.y),
                    hypotf(c.fleeGoal.x - pos[0], c.fleeGoal.y - pos[1]), c.nav ? c.nav->navType : -1, c.nav ? c.nav->pathCount : 0, tx, ty);
        }
        return;
    }

    // turn: rate limited by a ~7 m turning circle at low speed, gentler at speed
    float sp = fabsf(c.speed);
    float maxYaw = Clamp(sp / 7.0f, 0.6f, 2.0f);
    if (sp > 25.0f) maxYaw = std::min(maxYaw, 55.0f * gripScale / (sp * 1.6f));
    float yaw = Clamp(steer, -maxYaw * dt, maxYaw * dt);
    float nhx = hx * cosf(yaw) - hy * sinf(yaw), nhy = hx * sinf(yaw) + hy * cosf(yaw);
    float nl = hypotf(nhx, nhy);
    nhx /= nl; nhy /= nl;
    c.hx = nhx; c.hy = nhy;

    if (rb) {
        // U2's rigid body (SPEED2.EXE 0x59C5F0): velocity = momentum (+0x70) x inverse mass (+0x168); the
        // orientation rows at +0x30/+0x40/+0x50 are integrated state. The unit is steered by turning those
        // rows about the vertical and setting the momentum towards its wanted speed; collisions, gravity,
        // the road surface and tipping over stay with U2's physics.
        float* mom = reinterpret_cast<float*>(rb + kRbMomentum);
        float* vel = reinterpret_cast<float*>(rb + kRbVelocity);
        float* angMom = reinterpret_cast<float*>(rb + kRbAngMomentum);
        float invMass = *reinterpret_cast<float*>(rb + kRbInvMass);
        // A collision shows as the physics changing the velocity the driver set last frame. Overriding it
        // made the unit push and pin like an unstoppable car (rear-end shoves, PITs slamming the suspect into
        // walls); for a moment after a hit the unit's heading, sliding and spin stay U2's, and its speed is
        // the physical one, regained only through its engine, as for MW's physically driven cops.
        if (c.velSet && hypotf(vel[0] - c.setVel[0], vel[1] - c.setVel[1]) > 1.0f) c.contact = 0.6f;
        else c.contact = std::max(0.0f, c.contact - dt);
        const bool contact = c.contact > 0;
        if (contact) { nhx = bhx; nhy = bhy; c.hx = bhx; c.hy = bhy; }
        float* rows = reinterpret_cast<float*>(rb + kRbMatrix);
        float cyaw = bhx * nhx + bhy * nhy, syaw = bhx * nhy - bhy * nhx;
        for (int r = 0; r < 3 && !contact; ++r) {
            float* v = rows + r * 4;
            float x = v[0], y = v[1];
            v[0] = x * cyaw - y * syaw;
            v[1] = x * syaw + y * cyaw;
        }
        if (invMass > 1e-6f) {
            // the unit keeps its own speed (the traffic driver's brakes would hold it back); a jump in the
            // physics speed, or any contact, is an impact and is taken over
            float physSpeed = vel[0] * nhx + vel[1] * nhy;
            float latX = vel[0] - nhx * physSpeed, latY = vel[1] - nhy * physSpeed;
            float fwdSpeed = contact || fabsf(physSpeed - c.speed) > 4.0f ? physSpeed : c.speed;
            float grip = contact ? 1.0f : std::max(0.0f, 1.0f - 8.0f * dt);   // tyres kill sideways sliding
            float accel = perf.ok ? Accel(perf, fwdSpeed) : 9.0f;   // the car's engine, gears and traction
            fwdSpeed += Clamp(want - fwdSpeed, -18.0f * gripScale * dt, accel * dt);
            float nv[3] = {nhx * fwdSpeed + latX * grip, nhy * fwdSpeed + latY * grip, vel[2]};
            for (int k = 0; k < 3; ++k) { vel[k] = nv[k]; mom[k] = nv[k] / invMass; }
            if (!contact) angMom[2] *= std::max(0.0f, 1.0f - 10.0f * dt);  // the driver holds the car straight; roll and pitch stay physical
            c.speed = fwdSpeed;
            c.setVel[0] = nv[0]; c.setVel[1] = nv[1]; c.velSet = true;
        }
        c.z = pos[2];
    } else c.velSet = false;
    c.px = pos[0]; c.py = pos[1];
    if (g_now - c.lastLog > 2.0) {   // driver telemetry
        c.lastLog = g_now;
        Log("drive unit %d: %s dist %.0f speed %.0f km/h want %.0f route %d pts angle %.0f deg z %.1f pushed %.1f m damage %.2f", c.unit,
            reverse ? "reverse" : direct ? "direct" : "route", c.dist, c.speed * 3.6f, want * 3.6f, int(c.path.size()), angle * 57.3f, c.z,
            c.pushed, c.damage);
        if (!rb) Log("drive unit %d: no rigid body (sim mode %d)", c.unit, ReadAt<int>(c.car, kCarSimMode));
        c.pushed = 0;
    }
}

bool IsWreck(void* car);
int BodyDisabled(void* car);
void Unhide(BYTE* car);
bool Unpark(void* car) {
    __try { reinterpret_cast<void(__fastcall*)(void*)>(kCarUnpark)(car); return true; } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
// The roster entry a car serves as: the entry for its MW vehicle (this heat's roster first, else any heat's: a car the
// heat no longer calls for is still that car; then MW's support cars, copsuv HEAVY RHINO / copsuvl RHINO, which no heat
// roster lists: B80, live24: a roadblock Rhino was named and paid as the heat's patrol type), else (a car that is no MW
// cop car) MW's patrol type pick 0x419AE0.
const mw::CopType* KindOf(const CarInfo& ci) {
    for (int i = 0; i < H().numCopTypes; ++i)
        if (!_stricmp(H().cops[i].vehicle, ci.model)) return &H().cops[i];
    if (!_stricmp(ci.model, "COPSPORT")) return &mw::kSupportCops[2];   // NF10: the COPSPORT car type is copcross's (its MODEL)
    for (const auto& h : mw::kHeat)
        for (int i = 0; i < h.numCopTypes; ++i)
            if (!_stricmp(h.cops[i].vehicle, ci.model)) return &h.cops[i];
    for (const auto& t : mw::kSupportCops)
        if (!_stricmp(t.vehicle, ci.model)) return &t;
    const mw::CopType* t = PickPatrolType();
    return t ? t : H().numCopTypes ? &H().cops[0] : nullptr;
}

bool Recruit(const CarInfo& ci, bool announce, int rosterType = -1) {
    for (auto& c : g_cops) if (c.car == ci.car) return false;   // already in the pursuit
    if (IsWreck(ci.car)) return false;                           // a destroyed unit is out for good (MW)
    if (BodyDisabled(ci.car) > 0) {   // a hidden or parked car: back into play first (Unhide)
        Log("recruit: car %p has its body disabled (%d): un-hiding it", ci.car, BodyDisabled(ci.car));
        Unhide(static_cast<BYTE*>(ci.car));
    }
    // B28/NF1: a car new to the pursuit is a new MW vehicle (DamageVehicle::ResetDamage); a roadblock car joining keeps
    // its damage (B71: damage carried over below)
    if (!g_rbCops.count(ci.car)) copdamage::Reset(ci.car);
    Cop cop{};
    cop.car = ci.car;
    cop.unit = 10 + int(ReadAt<short>(ci.car, 8)) * 3 + int(Rand01() * 3);
    cop.kind = rosterType >= 0 && rosterType < H().numCopTypes ? &H().cops[rosterType] : KindOf(ci);
    cop.typeName = cop.kind ? cop.kind->display : "UNIT";
    cop.origGoal = ci.goal;
    cop.lastOrder = -100;
    cop.dist = ci.dist;
    cop.regain = 0.25f;   // MW: the visibility timer starts at 0.25 (StartPursuit / not in pursuit), so it tests at once
    g_cops.push_back(cop);
    g_patrols.erase(std::remove(g_patrols.begin(), g_patrols.end(), ci.car), g_patrols.end());
    g_mwVehicles.emplace(ci.car, MwVehicle{});   // a car new to the cop manager starts its age (0x414CE0); a patrol keeps its own
    g_stats.copsInvolved++;
    {   // P12: AIPursuit::OnAttached -> mNumSupportVehiclesDeployed / mNumCopCarsDeployed
        const bool support = !_stricmp(ci.model, "copsuv") || !_stricmp(ci.model, "copsuvl") || IsCross(cop.kind) ||
                             !_stricmp(ci.model, "copsporthench");
        if (IsCross(cop.kind)) g_crossState = CROSS_SPAWNED;   // NF10
        ++(support ? g_cts.supportCars : g_cts.copCars);
    }
    SpawnTimerOnUnitAdded();
    g_spawned++;
    UseRacerAI(g_cops.back());
    Order(g_cops.back());
    if (g_cfg.watchCops) {   // diagnostics: which U2 code moves a pursuit car (teleports)
        BYTE* rb = RigidBody(ci.car);
        void* addrs[2] = {static_cast<BYTE*>(ci.car) + 0x60, rb ? rb + 0x20 : static_cast<BYTE*>(ci.car) + 0x64};
        watch::Arm(addrs, 2, g_now, 120.0, "cop position");
    }
    Log("recruit %s car %p idx %d class %d driver %d goal %d dist %.0f pool %d", cop.typeName, ci.car,
        int(ReadAt<short>(ci.car, 8)), ci.cls, ci.driverType, ci.goal, ci.dist, CopsAvailable());
    // (P9: a unit joining is MW's join line, BUArrives / UnitBUReply from the native speech director's 0x71FA90;
    // `announce` no longer speaks)
    return true;
}

bool IsWreck(void* car) {
    for (auto& w : g_wrecks) if (w.car == car) return true;
    return false;
}

// A destroyed unit leaves the pursuit for good (MW AIPursuit cop-destroyed handler, speed.exe 0x418F30):
// RepPointsForDestroying at the current heat, times a multiplier that climbs to x3 while each wreck
// follows the last one within DestroyCopBonusTime.
void AwardDestroyed(const Cop& c, const char* why);
void DestroyCop(size_t i, const char* why) {
    SetReactionScale(g_cops[i], 1.0f);   // the wreck keeps its own mass
    Cop c = g_cops[i];
    LeavePursuit(c, true);
    g_cops.erase(g_cops.begin() + i);
    AwardDestroyed(c, why);
}

// The cop-destroyed handler's part common to units and (NF6) roadblock cars: the wreck, the bounty with the
// DestroyCopBonusTime multiplier, the count, HUD message and radio call.
void AwardDestroyed(const Cop& c, const char* why) {
    // car +0x550 stays set: clearing it made U2 stop drawing the car (live test 6: wrecks vanished in view; -wrecktest
    // -shots: invisible with it clear, drawn with it set). The wreck gets MW's AIActionTooDamaged controls (no gas;
    // brake 0.25 above 2.5 m/s once out of shock: UpdatePursuit's wreck loop) and stops there.
    const CarInfo* ci = InfoFor(c.car);
    // B28/NF1: a destroy that isn't the impact damage reaching 1 is MW's DamageVehicle::Destroy (only while mDamageTotal
    // < 1): every zone shows level 6 (flipped, breaker, test); a car totaled by impacts keeps the zones its hits made.
    copdamage::Destroy(c.car, c.damage >= 1.0f);
    g_wrecks.push_back({c.car, ci ? ci->pos : Vec3{}});
    g_wrecks.back().engaged = c.engaged;
    g_wrecks.back().shock = c.shock;   // NF4: MW keeps drawing an engaged unit's wreck, grey
    if (g_destroyBonusLeft <= 0) g_destroyMultiplier = 1;
    else g_destroyMultiplier = std::min(g_destroyMultiplier + 1, 3);
    g_destroyBonusLeft = H().destroyCopBonusTime;
    int heatIdx = Clamp(g_heat, 1, 10) - 1;
    int base = c.kind ? c.kind->bountyForDestroying[heatIdx] : 0;
    int bounty = base * g_destroyMultiplier;
    char reward[100]; sprintf_s(reward, "%s x%d", c.kind ? c.kind->display : "COP DESTROYED", g_destroyMultiplier);
    RecordBounty(bounty, reward, false);
    g_stats.copsDestroyed++;
    if (MwHud()) {
        mwhud::CopDestroyed(c.kind ? c.kind->vehicle : "copmidsize", bounty);
    } else {
        char buf[64];
        if (g_destroyMultiplier > 1) sprintf_s(buf, "COP DESTROYED  +%d  x%d", bounty, g_destroyMultiplier);
        else sprintf_s(buf, "COP DESTROYED  +%d", bounty);
        Small(buf, RGBA(255, 150, 60));
    }
    // (P9: MW's UnitDisabled, from the native speech director when the wreck's speaker leaves the pursuit, vt+0x64)
    Log("%s %d destroyed (%s): damage %.2f, bounty %d x%d, %d left", c.roadblock ? "roadblock car" : "unit", c.unit, why, c.damage,
        base, g_destroyMultiplier, int(g_cops.size()));
}

// MW's vehicle damage (DamageVehicle vt+0x28 0x69C030 via the cop's 0x69CA30) for one collision on unit i: impulse J
// (MW collision force), its direction n and the contact point, both in the body frame (x right, y up, z forward).
// SUPPRESS_DIST: no damage further from the view (0x6ED550 -> 0x6ECE90: the smaller of the scaled camera distance and
// a second point's). Zone (0x69C14A): a contact beyond half the body's dimension (vt+0x48) in front (rear) is a corner
// when n points more than 0.8 across the car the other way, else FRONT (REAR); between them TOP / BOTTOM by the same
// rule on y, else RIGHT (x > 0) / LEFT. a = J / (FORCE x 1000); with the zone's hit-point scale z, a hit counts when
// a z / HIT_POINTS > HP_THRESHOLD / HIT_POINTS: damage += a z / HIT_POINTS; above 1 the vehicle is totaled
// (0x627400(0xC) event: the cop-destroyed handler, DestroyCop). Hits from objects other than vehicles count only when
// fixed or over 2000 kg (0x69CA30; U2's world gives the mod no such objects). Returns true if destroyed.
// U2 adaptations (no contact event): J = the MW car's mass x the change in the unit's body velocity; the contact point
// = where the line from the unit's centre to the other car (no car: against the impulse) leaves the MW body box
// (mw_copcars.h box: MW's dimension read as its half size); the view distance = the smaller of camera and player.
// MW collision reactions (AIVehicle 0x422480: aivehicle PlayerCollisionsDefault, or the AIGoalPit entry while the cop
// runs a PIT; applied by 0x69ABF0 to each contact with the player, zone 0x68BEF0): the contact's body takes mass and
// inertia x r3 (+0xD0 / +0x80, 0x487310), r0 added to +0x10C, centre of mass + (0, r1, r2) (+0x8C). Zone: contact in
// front of the centre (along the car's forward) -> FRONT when |normal . forward| >= 0.707, else FRONTSIDE; behind ->
// REAR / REARSIDE (B60: ported, from U2's contact event; see BodyContact). U2 adaptation (no per-contact solver data): while the player is within touching distance the
// unit's rigid body itself is scaled (mass +0x164, inverse mass +0x168, inverse inertia +0x170 / +0x1B0; momentum
// +0x70 and angular momentum +0x80 rescaled so its motion doesn't jump);
// r0 and the centre-of-mass offset: stand-ins in ApplyCollisionReaction (2026-10-27).
void SetReactionScale(Cop& c, float s) {
    BYTE* rb = RigidBody(c.car);
    if (!rb) { c.reactScale = 1.0f; c.reactBody = nullptr; return; }
    float* mass = reinterpret_cast<float*>(rb + 0x164);
    if (c.reactBody != rb || fabsf(*mass - c.reactMass) > 1e-4f) c.reactScale = 1.0f;   // a new body / U2 reset it
    const float f = s / c.reactScale;
    if (fabsf(f - 1.0f) > 1e-4f) {
        *mass *= f;
        reinterpret_cast<float*>(rb + kRbInvMass)[0] /= f;
        for (int k = 0; k < 16; ++k) {
            reinterpret_cast<float*>(rb + 0x170)[k] /= f;
            reinterpret_cast<float*>(rb + 0x1B0)[k] /= f;
        }
        for (int k = 0; k < 3; ++k) {
            reinterpret_cast<float*>(rb + kRbMomentum)[k] *= f;
            reinterpret_cast<float*>(rb + kRbAngMomentum)[k] *= f;
        }
    }
    c.reactScale = s;
    c.reactBody = rb;
    c.reactMass = *mass;
}

// The player's rigid body velocity and angular momentum last frame (collision reactions: what U2's contact changed).
Vec3 g_playerPrevBodyVel{}, g_playerPrevAngMom{};
bool g_havePlayerPrevBody = false;

// Live test 7 adaptation of the reactions: scaling the unit's body for as long as the player was near (first version)
// left U2's tyre / brake / suspension forces (from the car type's mass) acting on a lighter body: units braked hard
// whenever they were close behind the player. MW scales only inside the contact, so now U2 resolves the contact with
// the real masses and the result is corrected to MW's: with effective cop mass r3 m, the contact impulse becomes
// k = mu' / mu of U2's (mu = m mp / (m + mp), mu' with r3 m: k = r3 (m + mp) / (r3 m + mp)); the unit's change in
// velocity and angular momentum is scaled to k / r3 of U2's, the player's to k. Returns k (1: no reaction).
// -dbpittest (TestPit): the last reaction on the test's unit (zone, mass scale r3, impulse k) and contacts skipped
// because the player's car barely moved (the 0.5 m/s gate below).
int g_pitZone = -1, g_pitSkipped = 0, g_pitReactions = 0;
float g_pitR3 = 0, g_pitK = 0;

// B60: U2's contact event 0x59FB70(this, world contact point, contact impulse; from 0x5A9620, which sums the impulse at
// +0x50), the two sides' objects at [this+0x64]+0x238 / +0x23C, each with its Car at +0x130: what MW's zone rule 0x68BEF0 reads from its contact. U2
// adaptation: MW's contact normal = the direction of U2's impulse. Kept for ~100 ms: the mod's impact check runs after
// the physics step that made the contact.
struct BodyContact { const void* a, *b; Vec3 point, impulse; float mag; DWORD at; };
BodyContact g_contacts[16];
int g_contactNext = 0;
const BodyContact* FindContact(const void* x, const void* y) {
    const BodyContact* best = nullptr;
    const DWORD now = GetTickCount();
    for (const auto& k : g_contacts)
        if (((k.a == x && k.b == y) || (k.a == y && k.b == x)) && now - k.at < 100 && (!best || k.mag > best->mag)) best = &k;
    return best;
}
float ApplyCollisionReaction(Cop& c, const CarInfo& ci, const Vec3& dvCop, const Vec3& dLCop) {
    BYTE* rb = RigidBody(c.car);
    BYTE* prb = g_playerCar ? RigidBody(g_playerCar) : nullptr;
    const mwcars::CopCar* mw = nullptr;
    for (const auto& m : mwcars::kCopCars) if (!_stricmp(m.name, ci.model)) mw = &m;
    if (!rb || !prb || !mw || !g_havePlayerPrevBody) return 1.0f;
    const Vec3 d = g_playerPos - ci.pos;
    const float dl = Len(d);
    if (dl < 1e-3f) return 1.0f;
    const float* mx = reinterpret_cast<const float*>(rb + kRbMatrix);
    const Vec3 f{mx[0], mx[1], mx[2]};
    const BodyContact* contact = FindContact(c.car, g_playerCar);
    // MW 0x68BEF0: front = (contact point - centre) . forward > 0, end = |normal . forward| >= 0.7071 ([0x891058]);
    // no contact record: the line between the cars (the old stand-in)
    const bool front = Dot(contact ? contact->point - ci.pos : d, f) > 0.0f;
    const bool end = contact ? fabsf(Dot(contact->impulse, f)) / contact->mag >= 0.7071f : fabsf(Dot(d, f)) / dl >= 0.7071f;
    const int zone = front ? (end ? 2 : 1) : (end ? 3 : 0);   // REARSIDE, FRONTSIDE, FRONT, REAR
    const float* rec = c.goal == mwai::GOAL_PIT ? mw->pitReact : mw->react;
    if (c.roadblock)   // NF6: AIGoalStaticRoadBlock's PlayerCollisions entry (mw_rbreact.h); none: the default
        for (const auto& r : mwcars::kRoadblockReactions) if (!_stricmp(r.name, ci.model)) rec = r.react;
    const float r3 = rec[zone * 4 + 3];
    if (!(r3 > 0.0f)) return 1.0f;
    const float m = *reinterpret_cast<const float*>(rb + 0x164), mp = *reinterpret_cast<const float*>(prb + 0x164);
    if (!(m > 0.0f && mp > 0.0f)) return 1.0f;
    // NF14: during the Speedbreaker U2's contact ran with the player's collision mass (MW: twice its mass)
    const float mpc = mp * speedbreaker::CollisionMassScale();
    const float k = r3 * (m + mpc) / (r3 * m + mpc);
    auto add = [](BYTE* body, float mass, const Vec3& dv, const Vec3& dL, float scale) {
        float* mom = reinterpret_cast<float*>(body + kRbMomentum);
        float* vel = reinterpret_cast<float*>(body + kRbVelocity);
        float* ang = reinterpret_cast<float*>(body + kRbAngMomentum);
        const float dvv[3] = {dv.x, dv.y, dv.z}, dll[3] = {dL.x, dL.y, dL.z};
        for (int i = 0; i < 3; ++i) {
            mom[i] += mass * dvv[i] * (scale - 1.0f);
            vel[i] += dvv[i] * (scale - 1.0f);
            ang[i] += dll[i] * (scale - 1.0f);
        }
    };
    Vec3 pv{};
    BodyVelocity(g_playerCar, &pv);
    const float* pL = reinterpret_cast<const float*>(prb + kRbAngMomentum);
    const Vec3 dvp = pv - g_playerPrevBodyVel, dLp = Vec3{pL[0], pL[1], pL[2]} - g_playerPrevAngMom;
    // the player's car took a share of it too, else the unit hit something else beside the player (hidden run: dv 0.1)
    if (Len(dvp) < 0.5f) { if (c.car == g_pitCar) ++g_pitSkipped; return 1.0f; }
    Vec3 vNow{};
    BodyVelocity(c.car, &vNow);
    const Vec3 vCopPrev = vNow - dvCop;   // (the unit's velocity before U2's contact)
    add(rb, m, dvCop, dLCop, k / r3);
    add(prb, mp, dvp, dLp, k);
    // MW 0x69ABF0 also moves the contact body's centre of mass by (0, r1, r2) (+0x8C, MW body frame: up, forward) and
    // adds r0 to the contact's elasticity (+0x10C) - MW Pursuit System Info: ROLL HEIGHT, WEIGHT BIAS, ELASTICITY. U2
    // stand-ins (U2's contact has no per-contact centre of mass or elasticity), on MW's impulse J = k m dvCop:
    // - centre of mass: the torque about the shifted centre differs by -(offset x J); the unit's angular momentum takes
    //   that / r3 (MW's inertia is r3 x; U2 keeps its own);
    // - elasticity: an extra separating impulse r0 x closing speed x mu' along the line between the cars (mu' = r3 m mp /
    //   (r3 m + mp)), the unit's share / (r3 m), the player's / mp.
    const float r0 = rec[zone * 4 + 0], r1 = rec[zone * 4 + 1], r2 = rec[zone * 4 + 2];
    const Vec3 up{mx[8], mx[9], mx[10]};
    const Vec3 offs = up * r1 + f * r2, J = dvCop * (k * m);
    const Vec3 tq{offs.y * J.z - offs.z * J.y, offs.z * J.x - offs.x * J.z, offs.x * J.y - offs.y * J.x};
    float* ang = reinterpret_cast<float*>(rb + kRbAngMomentum);
    ang[0] -= tq.x / r3; ang[1] -= tq.y / r3; ang[2] -= tq.z / r3;
    const Vec3 n = d * (1.0f / dl);
    const float closing = Dot(vCopPrev - g_playerPrevBodyVel, n);
    float jn = 0.0f;
    if (r0 > 0.0f && closing > 0.0f) {
        jn = r0 * closing * (r3 * m * mpc / (r3 * m + mpc));
        auto push = [](BYTE* body, float mass, const Vec3& dv) {
            float* mom = reinterpret_cast<float*>(body + kRbMomentum);
            float* vel = reinterpret_cast<float*>(body + kRbVelocity);
            const float a[3] = {dv.x, dv.y, dv.z};
            for (int i = 0; i < 3; ++i) { vel[i] += a[i]; mom[i] += mass * a[i]; }
        };
        push(rb, m, n * (-jn / (r3 * m)));
        push(prb, mp, n * (jn / mpc));
    }
    if (c.car == g_pitCar) { g_pitZone = zone; g_pitR3 = r3; g_pitK = k; ++g_pitReactions; }
    static const char* kZone[] = {"rear side", "front side", "front", "rear"};
    Log("unit %d reaction (%s by %s%s): mass x%.2f -> impulse x%.2f, unit dv %.1f -> %.1f m/s, suspect dv %.1f -> %.1f m/s, CG offset %.2f up %.2f fwd -> spin dL %.0f (up.z %.2f), elastic %.2f x %.1f m/s",
        c.unit, kZone[zone], contact ? "contact" : "centres", c.goal == mwai::GOAL_PIT ? ", PIT" : "", r3, k, Len(dvCop), Len(dvCop) * k / r3, Len(dvp),
        Len(dvp) * k, r1, r2, Len(tq) / r3, up.z, r0, std::max(closing, 0.0f));
    return k;
}

bool CameraPos(Vec3* pos, Vec3* fwd);
bool MwImpactDamage(Cop& c, const Vec3& dvWorld, const void* other, const Vec3& otherPos, float jScale) {
    // MW DamageVehicle::OnCollision -> SetShockForce (nfsmw DamageVehicle.cpp :77 / :314, object collisions only): scale =
    // force / mass / SHOCK_FORCE (damagespecs cops 40), kept when > 0.2: mShockTimer = min(max(timer, scale), 1); it
    // recovers by dt / SHOCK_TIME (3 s). U2 adaptation: force / mass = the hit's velocity change (U2 has no collision
    // force record; the damage below uses the same dv).
    if (other) {
        const float scale = Len(dvWorld) / 40.0f;
        if (scale > 0.2f) c.shock = std::min(std::max(c.shock, scale), 1.0f);
    }
    const CarInfo* ci = InfoFor(c.car);
    const char* model = ci ? ci->model : (c.kind ? c.kind->vehicle : "");
    const mwcars::CopCar* mw = nullptr;
    for (const auto& m : mwcars::kCopCars) if (!_stricmp(m.name, model)) mw = &m;
    BYTE* rb = RigidBody(c.car);
    if (!mw || !rb || !ci || mw->damage[0] <= 0.0f || c.damage >= 1.0f) return false;
    const float hitPoints = mw->damage[0], threshold = mw->damage[1], force = mw->damage[2], suppress = mw->damage[3];
    Vec3 cam, fwd;
    float view = Len(ci->pos - g_playerPos);
    if (CameraPos(&cam, &fwd)) view = std::min(view, Len(ci->pos - cam));
    if (suppress > 0.0f && view > suppress) return false;
    const float* m = reinterpret_cast<const float*>(rb + kRbMatrix);   // rows: forward, side, up
    const Vec3 f{m[0], m[1], m[2]}, up{m[8], m[9], m[10]};
    const Vec3 right{f.y * up.z - f.z * up.y, f.z * up.x - f.x * up.z, f.x * up.y - f.y * up.x};
    auto local = [&](const Vec3& w) { return Vec3{Dot(w, right), Dot(w, up), Dot(w, f)}; };
    const float dvl = Len(dvWorld);
    if (dvl < 1e-3f) return false;
    const Vec3 n = local(dvWorld * (1.0f / dvl));
    Vec3 d = other ? local(otherPos - ci->pos) : n * -1.0f;
    const float half[3] = {(mw->box[4] - mw->box[1]) * 0.5f, (mw->box[5] - mw->box[2]) * 0.5f, (mw->box[3] - mw->box[0]) * 0.5f};
    float t = 1e9f;
    const float dd[3] = {d.x, d.y, d.z};
    for (int k = 0; k < 3; ++k) if (fabsf(dd[k]) > 1e-4f) t = std::min(t, half[k] / fabsf(dd[k]));
    if (t > 1e8f) return false;
    const Vec3 p = d * t;
    int zone;
    if (p.z > half[2] * 0.5f) zone = p.x > half[0] * 0.5f && n.x < -0.8f ? 5 : p.x < -half[0] * 0.5f && n.x > 0.8f ? 4 : 0;
    else if (p.z < -half[2] * 0.5f) zone = p.x > half[0] * 0.5f && n.x < -0.8f ? 7 : p.x < -half[0] * 0.5f && n.x > 0.8f ? 6 : 1;
    else if (p.y > half[1] * 0.5f && n.y < -0.8f) zone = 8;
    else if (p.y < -half[1] * 0.5f && n.y > 0.8f) zone = 9;
    else zone = p.x > 0.0f ? 3 : 2;
    const float massKg = g_cfg.copMass > 0.0f ? g_cfg.copMass : mw->mass;   // the car's mass ([Pursuit] CopMass)
    const float a = massKg * jScale * dvl / (force * 1000.0f);   // jScale: MW's impulse (collision reactions)
    const float amount = a / hitPoints * mw->zones[zone * 2 + 1];
    // B28/NF1: the same impact's visual level in the zone (DamageVehicle::OnImpact: ratio x the zone's VisualScale, applied
    // whether or not the hit-point part below passes its threshold)
    int hit = 0;   // OnImpact: COLLISION_VEHICLE for a vehicle, _COP for a cop's, _PLAYER for the player's
    if (other) {
        hit |= copdamage::IMPACT_VEHICLE;
        if (other == g_playerCar) hit |= copdamage::IMPACT_PLAYER;
        const BYTE* ride = ReadAt<const BYTE*>(other, 0x10);
        if (ride && carpool::IsCopType(*reinterpret_cast<const int*>(ride))) hit |= copdamage::IMPACT_COP;
    }
    copdamage::Impact(c.car, zone, a, mw->zones[zone * 2], hit, &ci->vel.x);
    if (!(amount > threshold / hitPoints)) return false;
    static const char* kZone[] = {"front", "rear", "left", "right", "left front", "right front", "left rear", "right rear", "top", "bottom"};
    c.damage += amount;
    c.lastHit = g_now;
    Log("unit %d hit on the %s (impulse %.0f, dv %.1f m/s%s): +%.2f = %.2f", c.unit, kZone[zone], massKg * jScale * dvl, dvl,
        other == g_playerCar ? ", the suspect" : other ? ", a car" : "", amount, c.damage);
    return c.damage >= 1.0f;   // wrecked at 1 (live 2026-10-27: 0.83 + 0.17 landed on 1.00 and never wrecked)
}

// ---- transitions ---------------------------------------------------------------------------
// MW's ticket was dismissed with "Pay with Cash": the fines come out of the bank. What the bank can't cover stays on
// record as unserved infractions and is billed again on the next ticket (MW would add an impound strike).
int g_ticketFine = 0, g_ticketCount = 0, g_unservedFines = 0, g_unservedCount = 0;
void SaveTotals();
void SaveCarHeat();
void PayTicket() {
    int* wallet = reinterpret_cast<int*>(kCareerCash);
    int total = g_ticketFine + g_unservedFines;
    int paid = std::min(*wallet, total);
    *wallet -= paid;
    if (paid < total) { g_unservedFines = total - paid; g_unservedCount += g_ticketCount; }
    else { g_unservedFines = 0; g_unservedCount = 0; }
    Log("ticket paid: $%d of $%d, unserved $%d (%d infractions)", paid, total, g_unservedFines, g_unservedCount);
    g_ticketFine = g_ticketCount = 0;
    SaveTotals();
}

void SaveTotals() {
    if (g_test.active) {
        Log("DB1 session: mod Stats persistence suppressed (sandbox remains active)");
        return;
    }
    // hidden tests write the Stats copy (CarStatsPath), never the career's (2026-12-14: a forced escape had set the
    // user's saved heat 3 to 2)
    const char* statsPath = CarStatsPath();
    char buf[32];
    sprintf_s(buf, "%lld", g_totalBounty);
    WritePrivateProfileStringA("Stats", "TotalBounty", buf, statsPath);
    sprintf_s(buf, "%d", g_heat);
    WritePrivateProfileStringA("Stats", "Heat", buf, statsPath);
    // P10: MW keeps the car's heat as a float in the career record (FECareerRecord::SetVehicleHeat(float), nfsmw
    // VehicleDB.hpp:383), so the fraction towards the next level survives a reload. U2 adaptation: the mod's Stats.
    sprintf_s(buf, "%.6f", g_heatFraction);
    WritePrivateProfileStringA("Stats", "HeatProgress", buf, statsPath);
    SaveCarHeat();   // NF23: the car's own heat
    sprintf_s(buf, "%d", g_unservedFines);
    WritePrivateProfileStringA("Stats", "UnservedFines", buf, g_statsPath);
    sprintf_s(buf, "%d", g_unservedCount);
    WritePrivateProfileStringA("Stats", "UnservedInfractions", buf, g_statsPath);
}

// Test option -noengage (B23 patrol tests, user 2026-10-26): no pursuit starts on its own (a patrol seeing the
// player at high heat / speed, collisions, infractions); only the forced start (F8, autotest) still starts one.
bool g_forcingStart = false;
void FinishPursuitStart() {
    // B44 U2 adaptation: MW 0x469EC0 / 0x475350's camera transition completes before U2 chase presentation.
    // Store a car identity rather than a CarInfo pointer; SampleWorld may replace those records while we wait.
    g_startPending = false;
    if (g_cfg.music) {   // B59: PFEATrax goes interactive (0x4DF1F2) and sends the mood its Init (0x70ACA0)
        music::Begin();
        const Perf& sp = PlayerPerf();
        // U2 adaptation: without the speech controller (CopChatter off) there is no mood; MW's start code 0x11 is posted here
        g_moodMusic = g_cfg.chatter && nativespeech::MusicInit(sp.ok ? sp.top : 0.0f);
        if (!g_moodMusic) music::PostCode(0x11);
    }
    Center("PURSUIT", RGBA(255, 60, 60), 3.0f);
    // (P9: the pursuit's opening lines are MW's Pursuit speech flow, nativespeech)
    Log("B44: chase handoff, camera active %d, pause flag %d, spotter %p", int(pursuitcam::Active()),
        Read<int>(kGamePaused), g_startSpotter);
    Log("pursuit start heat %d pool %d, escalation in %.0f s", g_heat, g_eng.pool, EscalationTime());
    if (const CarInfo* spotter = InfoFor(g_startSpotter))
        if (spotter->car && CarInWorld(spotter->car)) Recruit(*spotter, false);
    g_startSpotter = nullptr;
    const int infraction = g_startInfraction;
    g_startInfraction = -1;
    if (infraction >= 0) AddInfraction(mw::InfractionId(infraction));
}

// DB_COOLDOWN action 1 (debug menu, forced search state) and the B71 hidden test -rbcooldown.
void ForceCooldownState() {
    g_mode = Mode::Cooldown; g_eng.state = 2; g_searchTimer = 0; g_bustTimer = 0;
    g_sinceSeen = kLoseSightTime + 0.01f; g_loseSight = kLoseSightTime;
    g_cooldownTotal = std::max(1.0f, H().evadeTimeout - kLoseSightTime);
    g_cooldownLeft = std::max(0.0f, H().evadeTimeout - g_sinceSeen);
    g_spawnTimer = std::min(g_spawnTimer, H().timeBetweenCopSpawn);
    AddInfraction(mw::INF_RESISTING_ARREST);
}

int g_pursuitSerial = 0;   // B104: stands in for MW's pursuit record id (+8 of interface 0x4028F0) the HUD compares
void StartPursuit(int infraction, const CarInfo* spotter) {
    if (g_mode != Mode::Idle) return;
    static const bool noEngage = strstr(GetCommandLineA(), "-noengage") != nullptr;
    if (noEngage && !g_forcingStart && g_mode == Mode::Idle) {
        static double lastLog = -100;
        if (g_now - lastLog > 10.0) {
            lastLog = g_now;
            Log("noengage: pursuit start suppressed (infraction %d, spotter %p)", infraction, spotter ? spotter->car : nullptr);
        }
        return;
    }
    g_mode = Mode::Pursuit;
    ++g_pursuitSerial;
    chatter::StopPreview(); music::StopPreview();
    if (g_test.active) Log("DB3 pursuit ACCEPTED: forced=%d spotter=%p infraction=%d (observation alone does not imply acceptance)",
        int(g_forcingStart), spotter ? spotter->car : nullptr, infraction);
    g_stats = Stats{};
    g_tradedPaint.clear();
    g_cts = CostCounters{};   // P12: AIPursuit ctor (cost-to-state counters 0)
    g_stats.start = g_now;
    g_pursuitTime = 0;   // AIPursuit ctor (nfsmw AIPursuit.cpp:610)
    g_heat = Clamp(g_heat, 1, MaxHeat());   // NF23: MW's AIPursuit clamps the heat to mMaximumHeat (:1687)
    g_bustTimer = g_loseSight = 0;
    g_hiddenZoneTime = g_hzTimer = 0; g_hzWasIn = g_hidden = false;
    g_sinceSeen = -5.0f;   // MW AIPursuit ctor 0x442D00: +0x168 = -5 (P10)
    g_searchTimer = 0.0f;
    g_spawned = 0;
    // NF6, a new AIPursuit (ctor 0x442D00): roadblock timer +0x110 = 0, roadblock +0xCC = 0, no roll pending; a
    // roadblock left from the last pursuit stays in the cop manager's list until its cars are unspawned
    g_rbTimer = 0.0f;
    g_rbRolled = false;
    g_rbPending = g_rbCarsWanted = g_rbDodged = g_spikesDodged = 0;
    for (auto& rb : g_roadblocks) rb.ofPursuit = false;
    g_support = SupportRequest{};   // NF8: a new pursuit's support request (+0x194) and timer (+0x210) start clear
    g_supportTimer = g_heavyWait = 0.0f;
    g_supportCarsWanted = g_supportActive = 0;
    g_crossState = CROSS_AVAILABLE;   // NF10 (AIPursuit ctor)
    g_supportPriorityDone = false;
    ResetEngagement();   // (MW: the first update, the pool being 0 from the ctor 0x442D00)
    g_eng.state = 0;
    g_eng.timer = 0;
    g_eng.engaged = 0;
    g_spawnTimer = 0;            // AIPursuit ctor
    g_allowanceTotal = 0;
    g_quickSpawnToggle = false;
    g_formation = F_NONE;
    g_formationUntil = 0;
    g_formationTurns = 0;
    g_formationHeat = 0;
    g_goalBuild = 0.0f;
    g_goalTime = -1.0f;
    g_collapsed = false;
    g_jerk = JerkState{};   // AIPursuit ctor (nfsmw AIPursuit.cpp:676-679)
    g_formationDef = mwai::FormationDef{};
    g_nearMisses = 0;
    g_destroyBonusLeft = 0;
    g_destroyMultiplier = 1;
    g_summary.show = false;
    g_startSpotter = spotter ? spotter->car : nullptr;
    g_startInfraction = infraction;
    std::vector<Vec3> units;
    if (spotter && CarInWorld(spotter->car) && !IsWreck(spotter->car)) units.push_back(CarPos(spotter->car));
    // Seed from the initiating cop, not c.cop from last frame's SampleWorld (false until after recruitment).
    g_startPending = g_cfg.mwPursuitCam && pursuitcam::OnPursuitStart(CarPos(g_playerCar), units);
    if (g_startPending) Log("B44: chase presentation/recruitment deferred until camera ends (spotter %p)", g_startSpotter);
    else { Log("B44: no camera shot; immediate chase handoff"); FinishPursuitStart(); }
}

mwhud::Results SnapshotResults(bool busted) {
    int infractions = 0;
    for (bool f : g_stats.infraction) infractions += f;
    mwhud::Results r{busted, g_stats.duration, g_heat, g_stats.copsInvolved, g_stats.copsDamaged, g_stats.copsDestroyed,
                     g_rbDodged /* IPursuit vt+0xE8 (0x439EE0) */, infractions, g_stats.bounty, CostToState()};
    r.spikesDodged = g_spikesDodged;
    r.gains = g_stats.gains;
    for (int i = 0; i < mw::INFRACTION_COUNT; ++i) if (g_stats.infraction[i]) {
        r.infractionNames.push_back(mw::kInfractions[i].display);
        r.infractionBits |= unsigned(kMwInfractionBit[i]);
    }
    return r;
}

void EndPursuit(bool busted, const char* selectedScene = nullptr) {
    g_test.pedals = 0; g_test.requestCooldown = false;
    for (auto& rb : g_roadblocks) rb.ofPursuit = false;   // NF6: the pursuit object (and its +0x84 link) is gone
    g_rbPending = g_rbCarsWanted = 0;
    nativespeech::PursuitEnded();   // P9: speech flows reset (vt+0x14), speakers released, the queue cleared (0x71CB10)
    if (g_moodMusic) music::ArmOutcomeCut();   // B59: the frozen mood ends the music at the sting part (0x4E7570)
    if (busted) nativespeech::Busted();   // P9: MW's arrest NIS line (0x6F7300 -> DispArrestReply)
    g_speechInfraction = 0;         // (+0x1E8 = 0)
    g_support = SupportRequest{};   // NF8: and its support request
    g_supportCarsWanted = 0;
    g_stats.duration = g_pursuitTime;   // pursuit_length / GetPursuitDuration
    g_summary = Summary{};
    g_summary.show = true;
    g_summary.until = g_now + 9.0;
    g_summary.busted = busted;
    g_summary.s = g_stats;
    g_summary.heat = g_heat;
    mwhud::Results r = SnapshotResults(busted);
    if (MwHud()) {   // MW's bust camera and results page instead of the mod's summary box
        g_summary.show = false;
        if (busted) {   // MW: "BUSTED" from the bust meter (0x595A40: string 0x532B5186, else 0x9BB9CCC3; text script
                        // 0x9D73BC15, no icon), then the arrest scene with BUSTED_OVERLAY (arrest.cpp), then the results
            const char* text = mwhud::Str(0x532B5186);
            if (!*text) text = mwhud::Str(0x9BB9CCC3);
            mwhud::Message(*text ? text : "BUSTED", 0x9D73BC15);
            g_bustResults = r;
            g_arrestPending = true;
            g_arrestShown = false;
            // B40: MW 0x44E750 binds the cop vehicle directly. U2 adaptation: retain the nearest
            // real pursuit car for ZPM_Cop1, outside U2's race-car-only scene slot table.
            Cop* actor = nullptr;
            for (auto& c : g_cops) {
                const CarInfo* ci = InfoFor(c.car);
                if (ci && ci->usable && ci->inWorld && (!actor || c.dist < actor->dist)) actor = &c;
            }
            if (!g_cfg.bustedScene && !selectedScene) actor = nullptr;   // GitHub issue 5: no scene, results after the message
            if (actor) Release(*actor, true); // restore its traffic driver/physics before scene ownership
            const bool accepted = (g_cfg.bustedScene || selectedScene) && arrest::Start(g_heat, actor ? actor->car : nullptr, selectedScene);
            if (!g_cfg.bustedScene && !selectedScene) Log("bust: BustedScene = 0, no arrest scene");
            const arrest::Status status = arrest::GetStatus();
            Log("DB15 integrated arrest: heat=%d scene=%s load-accepted=%d reason=%s", g_heat, status.scene, int(accepted), status.reason);
            // MW AIPursuit::Update at the bust (nfsmw AIPursuit.cpp :1940): every active, undestroyed vehicle of the
            // pursuit gets GlareOff(LIGHT_COPS) and SetInPositionGoal(AIGoalStopShort) + DoInPositionGoal. The light
            // bars already go dark with the pursuit (HasLightBar); the units stay the mod's, braked by UpdateStopShort.
            for (auto& c : g_cops) {
                const CarInfo* ci = InfoFor(c.car);
                if (&c == actor || c.damage >= 1.0f || !ci || !ci->inWorld || arrest::OwnsCar(c.car)) continue;
                g_stopShort.push_back(std::move(c));
                c.car = nullptr;
            }
            g_cops.erase(std::remove_if(g_cops.begin(), g_cops.end(), [](const Cop& c) { return !c.car; }), g_cops.end());
            g_stopShortAt = g_now;
            float fastest = 0.0f;
            for (auto& c : g_stopShort) { Vec3 v{}; if (BodyVelocity(c.car, &v)) fastest = std::max(fastest, Len(v)); }
            if (!g_stopShort.empty()) Log("bust: %d units on AIGoalStopShort until the arrest scene, fastest %.1f m/s", int(g_stopShort.size()), fastest);
        } else if (InRace()) {
            // B118 (user 2026-12-28): the race goes on, so an escape has no results page (it pauses the game): MW's ending
            // piece plays, then U2's soundtrack comes back. The user's rule; what MW shows there isn't traced.
            Log("race: escape without the results page");
        } else {
            mwhud::ShowResults(r);
        }
    }
    if (!busted && InRace()) g_summary.show = false;
    ReleaseAll();
    // MW posts code 0xF at the bust itself (0x700F70): event 54's branch is routed through the playing node's router
    // to a ~10 s ending piece, and its sting follows near the arrest scene's end. (The 2026-10-29 deferral to U2's
    // scene start dates from when the router wasn't ported and only the 1.9 s sting played.)
    music::End(busted, false);
    g_escapeMusicCut = !busted;
    if (busted) {
        g_engineCut = true;
        g_garageAfterBust = Read<int>(kRaceType) == 0; // U2 adaptation: native garage return in career free roam
        Log("NF2: engine cut armed; garage return %d", int(g_garageAfterBust));
        g_forceStop = true;   // NF2
        if (InRace()) g_lockout = 1e9f;   // B120: the race is lost: no more police in it (a restart sets its own lockout)
        Log("bust: the suspect's car is force-stopped (MW EForceCarStop)");
        if (g_cfg.fines && MwHud()) {   // MW's ticket: paid with Continue ("Pay with Cash"), see PayTicket
            int count = 0;
            for (bool f : g_stats.infraction) count += f;
            g_ticketFine = InfractionFines();
            g_ticketCount = count;
            mwhud::SetTicket({count, g_ticketFine, g_unservedCount, g_unservedFines, Read<int>(kCareerCash)});
        } else if (g_cfg.fines) {
            int fine = InfractionFines();
            int* wallet = reinterpret_cast<int*>(kCareerCash);
            *wallet = *wallet > fine ? *wallet - fine : 0;
            g_summary.fine = fine;
        }
        if (!MwHud()) Center("BUSTED", RGBA(255, 50, 50), 4.0f);   // MW's HUD shows MW's own (above)
        g_heat = 1; g_heatFraction = 0;
    } else {
        Center("EVADED", RGBA(80, 255, 120), 4.0f);
        Radio("DISPATCH: ALL UNITS, CALL OFF THE SEARCH. SUSPECT HAS ESCAPED.");
        Voice(chatter::EVADED);
        g_totalBounty += g_stats.bounty;
        if (Read<int>(kRaceType) == 0) CutStableHeat(mw::kEvadeSuccessHeatAdjust, 1, false, "evaded pursuit");   // NF23
        if (g_cfg.bountyCashPercent > 0) {
            int cash = g_stats.bounty * g_cfg.bountyCashPercent / 100;
            *reinterpret_cast<int*>(kCareerCash) += cash;
            g_summary.fine = -cash;
        }
    }
    SaveTotals();
    Log("pursuit end busted=%d duration %.0f bounty %d cost to state %d heat %d", busted, g_stats.duration, g_stats.bounty,
        CostToState(), g_heat);
    Log("P12 cost to state: %d destroyed x5000, %d roadblocks x500, %d damaged x250, %d traffic hits x500, %d roadblock props x250,"
        " %d cop cars x250, %d support x450, property %d; fines %d", g_stats.copsDestroyed, g_cts.roadblocks, g_stats.copsDamaged,
        g_cts.trafficHits, g_cts.smackables, g_cts.copCars, g_cts.supportCars, g_cts.property, InfractionFines());
    g_mode = Mode::Idle;
    g_forced = false;
    g_bustTimer = g_loseSight = 0;
    g_hiddenZoneTime = g_hzTimer = 0; g_hzWasIn = g_hidden = false;
}

// NF2 (MW run 11 2026-11-29, REGISTER_NOTES NF2 port spec): MW's VehicleSpawningEnabled(isdespawn = 1) 0x410E20 is false
// while INIS [0x9885C8] exists and is not a moment (vt+0x64 IsWorldMomement), and AICopManager::UpdatePatrols 0x4314C0
// (nfsmw AICopManager.cpp:1421-1431) then removes every active cop vehicle (RemoveActiveCopVehicle 0x406450: pursuit /
// roadblock RemoveVehicle, AIVehicle::UnSpawn 0x415DB0 -> IVehicle::Deactivate, not drawn; MUnspawnCop(6)). INIS is
// created on MPerpBusted (NISActivity ctor 0x6FD3A0), kBustedHUDTime 3 s after the bust (AIPursuit.cpp:1975-1983).
// Stand-in for that INIS: the mod's arrest scene (loaded at the bust) once the BUSTED message is over (it holds the scene
// while the message shows). NF11 moments aren't arrest scenes (arrest::MomentActive), so they never unspawn here.
bool ArrestNisHolds() { return arrest::Active() && !mwhud::MessageShowing(); }

// MW AIActionStopShort::Update (nfsmw AIActionStopShort.cpp; AIGoalStopShort's first action, AIACTION_SCORE_LOW, always
// attemptable): gas 0, brake 1, steering 0, handbrake 1, NOS off, until the arrest NIS takes the cars (MW plays it after
// kBustedHUDTime, 3 s). Once the arrest NIS holds (ArrestNisHolds) the cop manager removes them like every cop (MW's
// UpdatePatrols: the stop-short units are still pursuit units in AICopManager's list); with no scene loading they are
// released to U2 after 3 s as ReleaseAll did at the bust (20 s at most). (Before 2026-11-29 they were released to U2
// traffic when the scene played, which MW never does.)
void UpdateStopShort() {
    if (g_stopShort.empty() || ArrestNisHolds()) return;
    const double held = g_now - g_stopShortAt;
    if (arrest::Playing() || (!arrest::Active() && held > 3.0) || held > 20.0) {
        float fastest = 0.0f;
        for (auto& c : g_stopShort) { Vec3 v{}; if (InfoFor(c.car) && BodyVelocity(c.car, &v)) fastest = std::max(fastest, Len(v)); }
        Log("bust: %d units released from AIGoalStopShort after %.1f s (%s), fastest %.1f m/s", int(g_stopShort.size()), held,
            arrest::Playing() ? "arrest scene playing" : arrest::Active() ? "timeout" : "no arrest scene", fastest);
        for (auto& c : g_stopShort) {
            if (!arrest::OwnsCar(c.car)) Release(c, InfoFor(c.car) != nullptr);
            g_mwVehicles.erase(c.car); g_testCops.erase(c.car);
        }
        g_stopShort.clear();
        return;
    }
    for (auto& c : g_stopShort)
        if (InfoFor(c.car) && !arrest::OwnsCar(c.car)) SetNavControls(c.car, 0.0f, 1.0f, 1.0f, 0.0f, false);
}

void ResetSilently() {
    g_pendingShop = PendingShopEntry{};
    music::ReleaseArrestEnd("WORLD EXIT FALLBACK (NO LIVE NIS)");
    chatter::StopPreview(); music::StopPreview();
    g_testCops.clear();
    g_test.pedals = 0; g_test.preview = false; g_test.previewCar = nullptr;
    g_test.skipScene = false; g_test.requestCooldown = false;
    g_test.previewSettleFrames = 0;
    g_engineCut = g_garageAfterBust = g_engineProbe = false;
    g_nf2GarageStage = 0;
    g_cutEngine = nullptr;
    g_forceStop = g_raceFailed = false;
    g_raceFailAt = 0;
    arrest::Cancel();
    g_arrestPending = g_arrestShown = false;
    g_startPending = false;
    g_startSpotter = nullptr;
    g_startInfraction = -1;
    // The world is gone (loading, menus): drop every pointer without touching the cars.
    if (g_mode != Mode::Idle) music::End(false);
    g_traxPaused = false;   // a new world starts its own song
    g_cops.clear();
    g_fleeingCops.clear();
    g_stopShort.clear();
    g_patrols.clear();
    g_wrecks.clear();
    g_roadblocks.clear();
    rbprops::Clear();   // NF6: the props and the player's spiked tyres
    g_breakerZones.clear();
    g_rbPending = g_rbCarsWanted = 0;
    g_support = SupportRequest{};
    g_supportCarsWanted = 0;
    g_mwVehicles.clear();
    g_lentTraffic.clear();
    g_lendNext.clear();
    ResetPatrolSegments();   // a new world (AICopManager ctor 0x43C8B0)
    g_suspectTrack.nav.valid = g_suspectTrack.ahead.valid = false;   // a new world: the suspect's road tracking starts over
    g_suspectTrack.lastSeg = -1;
    g_mode = Mode::Idle;
    g_forced = false;
    g_bustTimer = g_loseSight = 0;
    g_hiddenZoneTime = g_hzTimer = 0; g_hzWasIn = g_hidden = false;
    g_havePlayerSample = false;
    for (int i = 0; i < kMaxCars; ++i) { g_carWasInWorld[i] = false; g_carSeen[i] = nullptr; }
}

// ---- per-frame -----------------------------------------------------------------------------
const char* g_stage = "";

int ExceptionFilter(EXCEPTION_POINTERS* ep, const char* where) {
    const EXCEPTION_RECORD* r = ep->ExceptionRecord;
    ULONG_PTR access = r->NumberParameters >= 2 ? r->ExceptionInformation[1] : 0;
    // Parked/stale car-table entries fault every frame until the game reuses the slot: log each
    // faulting address once, and only the first few dozen overall.
    static ULONG_PTR seen[64];
    static int nSeen = 0, total = 0;
    for (int i = 0; i < nSeen; ++i) if (seen[i] == access) return EXCEPTION_EXECUTE_HANDLER;
    if (nSeen < 64) seen[nSeen++] = access;
    if (++total > 32) return EXCEPTION_EXECUTE_HANDLER;
    Log("exception 0x%08X at code %p (%s, stage '%s'), data address %p", r->ExceptionCode, r->ExceptionAddress, where, g_stage,
        (void*)access);
    return EXCEPTION_EXECUTE_HANDLER;
}

struct RawCar { bool inWorld; int cls, driverType, goal; void* ai; Vec3 pos; };

// ---- car model lookup --------------------------------------------------------------------------
// U2 keeps each car's CarTypeInfo index somewhere in its car object; rather than hard-code a guess,
// find the field at runtime: the one that, for every traffic car, indexes a CarTypeInfo whose name
// is a U2 traffic model.
int g_typeOffset = -1;      // byte offset of the type index inside the car (or inside *[car+ptrOffset])
int g_typePtrOffset = -1;   // >= 0: index lives at [*(car + g_typePtrOffset) + g_typeOffset]
double g_nextCalibration = 0;

const char* kTrafficModels[] = {"4DR_SEDAN", "4DR_SEDAN02", "TAXI", "TAXI02", "SUV", "PICKUP", "MINIVAN", "COUPE",
                                "HATCHBACK", "HATCHBACK02", "BUS", "AMBULANCE", "FIRETRUCK", "PANELVAN", "PARCELVAN"};

const char* TypeName(int idx) {
    __try {
        const char* base = Read<const char*>(kCarTypeTable);
        if (!base || idx < 0 || idx > 256) return nullptr;
        const char* n = base + idx * kCarTypeStride;
        for (int i = 0; i < 24; ++i) {
            if (!n[i]) return i ? n : nullptr;
            if (n[i] < 32 || n[i] > 126) return nullptr;
        }
        return nullptr;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return nullptr; }
}

// U2 picks which traffic models to stream in when the world loads. Each CarTypeInfo ends with
// MaxInstances[5] (+0x854) and WantToKeepLoaded[5] (+0x859), one per traffic context; TAXI, SUV and
// MINIVAN ship with a keep-loaded flag. Setting it on the cop's slot in every context makes the game
// always load the cop model, so police are on the streets in every session. Re-applied whenever the
// table is reloaded.
int g_copTypeIndex = -1;

// U2 ships AMBULANCE, FIRETRUCK and BUS as traffic models (usage 2, models in CARS\) but with MaxInstances 0 in
// every context, so they never appear. They get the instance limits of U2's own vans (PANELVAN/PARCELVAN: 3 per
// context, 1 in the last); the streamer still picks at most 7 traffic models per session.
void EnableServiceVehicles(char* base) {
    static const BYTE kVan[5] = {3, 3, 3, 3, 1};
    for (int i = 0; i < 256; ++i) {
        const char* n = TypeName(i);
        if (!n) break;
        // (not the BUS: U2 never shipped it in traffic; in live test 4 it bounced and blocked streets, untextured, its
        // front wheels visibly misplaced)
        if (_stricmp(n, "AMBULANCE") && _stricmp(n, "FIRETRUCK")) continue;
        BYTE* t = reinterpret_cast<BYTE*>(base + i * kCarTypeStride);
        if (*reinterpret_cast<int*>(t + kCarTypeUsage) != 2) continue;
        bool none = true;
        for (int c = 0; c < 5; ++c) none = none && !t[kCarTypeMaxInstances + c];
        if (!none) continue;
        for (int c = 0; c < 5; ++c) t[kCarTypeMaxInstances + c] = kVan[c];
        Log("traffic: %s (car type %d) enabled", n, i);
    }
}

void KeepCopModelLoaded() {
    static const char* doneFor = nullptr;
    static const char* servicesFor = nullptr;
    char* base = Read<char*>(kCarTypeTable);
    if (base && base != servicesFor && g_cfg.serviceVehicles) { EnableServiceVehicles(base); servicesFor = base; }
    if (!base || base == doneFor || !g_cfg.copModel[0]) return;
    for (int i = 0; i < 256; ++i) {
        const char* n = TypeName(i);
        if (!n) break;
        if (_stricmp(n, g_cfg.copModel)) continue;
        BYTE* t = reinterpret_cast<BYTE*>(base + i * kCarTypeStride);
        for (int c = 0; c < 5; ++c) {
            t[kCarTypeWantToKeepLoaded + c] = 1;
            // with the added slots shared (AssignCopSlots) U2's traffic never picks the cop model (0x412BE0 / 0x420030):
            // a traffic car with it would be taken for a cop-pool car
            if (carpool::PoliceSlotCount() > 0) t[kCarTypeMaxInstances + c] = 0;
            else if (!t[kCarTypeMaxInstances + c]) t[kCarTypeMaxInstances + c] = 3;
        }
        Log("%s (car type %d) set to always load as traffic", n, i);
        g_copTypeIndex = i;
        doneFor = base;
        return;
    }
}

// U2's traffic: when the world loads, 0x412BE0 gives each of the event's traffic car slots
// (0x89E7A0+0x70, 0x940 bytes each) a model (slot+0x908), at most 7 distinct models, counting the
// assignments per model in the streamer's candidate list (0x81E810+0x900, entry+0x910). 0x412DB0
// then streams in every model with assignments, and each traffic car keeps its model for the whole
// session. So police only exist if some slots get the cop model: after the game's own pick, the
// least-used model is replaced by the cop model and more slots are moved over from the most-used
// ones, which keeps the distinct-model count unchanged.
DWORD g_origAssignTraffic = 0;

void AssignCopSlots(BYTE* streamer, int ctx) {
    KeepCopModelLoaded();
    if (g_copTypeIndex < 0 || g_cfg.copTrafficCars <= 0) return;
    BYTE* types = Read<BYTE*>(kCarTypeTable);
    BYTE* slots = Read<BYTE*>(kEventCars + 0x70);
    int n = Read<int>(kEventCarCount);
    if (!types || !slots || n <= 0 || n > 64) return;
    std::map<int, std::vector<BYTE*>> byType;
    int traffic = 0;
    for (int i = 0; i < n; ++i) {
        BYTE* slot = slots + i * kEventCarStride;
        int t = *reinterpret_cast<int*>(slot + 0x10);
        if (t < 0 || t >= 256 || *reinterpret_cast<int*>(types + t * kCarTypeStride + kCarTypeUsage) != 2) continue;
        byType[*reinterpret_cast<int*>(slot + 0x908)].push_back(slot);
        ++traffic;
    }
    if (carpool::PoliceSlotCount() > 0) {
        // MW keeps one vehicle pool for traffic and cops (0x426380 / 0x41ECD0) and reserves none for the police: the
        // added slots drive as traffic too, and the cop manager borrows cars from the traffic (RespawnCheckHook,
        // PoolVehicle). Every slot that drew the cop model goes to the most common other model.
        int civilian = -1;
        for (auto& kv : byType)
            if (kv.first != g_copTypeIndex && (civilian < 0 || kv.second.size() > byType[civilian].size())) civilian = kv.first;
        if (civilian >= 0) {
            auto& copSlots = byType[g_copTypeIndex];
            for (BYTE* slot : copSlots) byType[civilian].push_back(slot);
            copSlots.clear();
        }
        for (auto& kv : byType)
            for (BYTE* slot : kv.second) *reinterpret_cast<int*>(slot + 0x908) = kv.first;
        BYTE* h = streamer + 0x900;
        int g = 0;
        char models[256] = "";
        for (BYTE* e = *reinterpret_cast<BYTE**>(h); e && e != h && g < 255; e = *reinterpret_cast<BYTE**>(e), ++g) {
            auto it = byType.find(*reinterpret_cast<int*>(e + 0x10));
            *reinterpret_cast<int*>(e + 0x910) = it == byType.end() ? 0 : int(it->second.size());
            if (lstrlenA(models) < 240) wsprintfA(models + lstrlenA(models), " %d", *reinterpret_cast<int*>(e + 0x10));
        }
        Log("traffic: streamer 0x%08X lists models%s", DWORD(streamer), models);
        BYTE* cop = types + g_copTypeIndex * kCarTypeStride;   // U2's runtime re-ride (0x420030) never gives it to traffic
        for (int c = 0; c < 5; ++c) cop[kCarTypeMaxInstances + c] = 0;
        Log("traffic: %d traffic cars, %d of them on the added slots (shared with the cop pool, context %d)", traffic,
            carpool::PoliceSlotCount(), ctx);
        return;
    }
    auto& cops = byType[g_copTypeIndex];
    const int want = std::min(g_cfg.copTrafficCars, traffic / 2);
    const size_t before = cops.size();
    if (int(cops.size()) < want && cops.empty()) {           // take over the least-used model entirely
        int pick = -1;
        for (auto& kv : byType)
            if (kv.first != g_copTypeIndex && !kv.second.empty() && (pick < 0 || kv.second.size() < byType[pick].size())) pick = kv.first;
        if (pick >= 0) { cops.insert(cops.end(), byType[pick].begin(), byType[pick].end()); byType[pick].clear(); }
    }
    while (int(cops.size()) < want) {                         // then top up from the most-used ones
        int pick = -1;
        for (auto& kv : byType)
            if (kv.first != g_copTypeIndex && kv.second.size() > 1 && (pick < 0 || kv.second.size() > byType[pick].size())) pick = kv.first;
        if (pick < 0) break;
        cops.push_back(byType[pick].back());
        byType[pick].pop_back();
    }
    if (cops.size() == before) {
        Log("traffic: the game already gave %d of %d traffic cars the police model", int(before), traffic);
        return;
    }
    for (auto& kv : byType)
        for (BYTE* slot : kv.second) *reinterpret_cast<int*>(slot + 0x908) = kv.first;
    BYTE* head = streamer + 0x900;
    int guard = 0;
    for (BYTE* e = *reinterpret_cast<BYTE**>(head); e && e != head && guard < 255; e = *reinterpret_cast<BYTE**>(e), ++guard) {
        auto it = byType.find(*reinterpret_cast<int*>(e + 0x10));
        *reinterpret_cast<int*>(e + 0x910) = it == byType.end() ? 0 : int(it->second.size());
    }
    BYTE* cop = types + g_copTypeIndex * kCarTypeStride;
    for (int c = 0; c < 5; ++c)
        if (cop[kCarTypeMaxInstances + c] < want) cop[kCarTypeMaxInstances + c] = BYTE(want);
    Log("traffic: %d of %d traffic cars assigned to the police model %s (context %d)", int(cops.size()), traffic, g_cfg.copModel, ctx);
}

bool IsTrafficModel(const char* n) {
    if (!n) return false;
    for (const char* t : kTrafficModels) if (!strcmp(n, t)) return true;
    return !_stricmp(n, g_cfg.copModel) || carpool::CopTypeByName(n) >= 0;   // the cops' own car types (carpool.cpp)
}

int ReadTypeIndex(void* car, int ptrOff, int off) {
    __try {
        const BYTE* base = reinterpret_cast<const BYTE*>(car);
        if (ptrOff >= 0) base = *reinterpret_cast<const BYTE* const*>(base + ptrOff);
        if (!base) return -1;
        return *reinterpret_cast<const int*>(base + off);
    } __except (EXCEPTION_EXECUTE_HANDLER) { return -1; }
}

void CalibrateTypeOffset(const std::vector<void*>& traffic) {
    int best = -1, bestPtr = -1, bestScore = 0;
    auto score = [&](int ptrOff, int off) {
        int s = 0;
        for (void* car : traffic) if (IsTrafficModel(TypeName(ReadTypeIndex(car, ptrOff, off)))) s++;
        return s;
    };
    for (int off = 0; off < 0x1000; off += 4) {
        int s = score(-1, off);
        if (s > bestScore) { bestScore = s; best = off; bestPtr = -1; }
    }
    if (bestScore < int(traffic.size())) {
        for (int p = 0; p < 0x100; p += 4)
            for (int off = 0; off < 0x40; off += 4) {
                int s = score(p, off);
                if (s > bestScore) { bestScore = s; best = off; bestPtr = p; }
            }
    }
    if (bestScore == int(traffic.size())) {
        g_typeOffset = best;
        g_typePtrOffset = bestPtr;
        if (bestPtr >= 0) Log("car model field found: [car+0x%X]+0x%X (all %d traffic cars matched)", bestPtr, best, bestScore);
        else Log("car model field found: car+0x%X (all %d traffic cars matched)", best, bestScore);
    } else {
        Log("car model field not found yet (best %d/%d); drafting any traffic car meanwhile", bestScore, int(traffic.size()));
    }
}


// Each car is read under its own guard: one odd object (say, a traffic car without an AI driver)
// must not take the whole mod down.
// U2's car table briefly holds stale values while the world streams in (floats such as 0x3F800000, freed
// 0xABADCAFE-style memory): those slots are skipped quietly.
bool ReadCar(void* car, RawCar* out) {
    DWORD p = DWORD(car);
    if (p < 0x10000 || p >= 0x7FFF0000 || (p & 3)) return false;
    __try {
        out->inWorld = CarInWorld(car);
        out->cls = CarClass(car);
        out->driverType = CarDriverType(car);
        out->ai = CarAI(car);
        out->goal = -1;
        out->pos = CarPos(car);
        if (out->ai) out->goal = AIGoalType(out->ai);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

double g_lastUnusableLog[kMaxCars] = {};

void SampleWorld(float dt) {
    for (int i = 0; i < kMaxCars; ++i) {
        CarInfo& ci = g_cars[i];
        Vec3 prevHeading = ci.heading, prevVel = ci.vel;
        void* prevCar = ci.car;
        ci = CarInfo{};
        void* car = CarAt(i);
        if (!car || car == g_playerCar) { g_carWasInWorld[i] = false; continue; }
        RawCar raw;
        if (!ReadCar(car, &raw)) {
            static void* reported[kMaxCars];
            (void)reported;
            g_carWasInWorld[i] = false;
            continue;
        }
        ci.car = car;
        ci.inWorld = raw.inWorld;
        ci.cls = raw.cls;
        ci.driverType = raw.driverType;
        void* ai = raw.ai;
        ci.goal = raw.goal;
        ci.pos = raw.pos;
        // distance with height: a unit metres below the road (fallen through) or on a bridge above isn't next to you
        float dz = std::max(0.0f, fabsf(ci.pos.z - g_playerPos.z) - 2.5f);
        ci.dist = ci.inWorld ? hypotf(Len2D(ci.pos - g_playerPos), dz) : 1e9f;
        // Facing, from movement (needed for MW's front/rear line of sight).
        bool fresh = !ci.inWorld || !g_carWasInWorld[i] || g_carSeen[i] != car || prevCar != car;
        ci.heading = fresh ? Vec3{0, 1, 0} : prevHeading;
        if (!fresh && dt > 0) {
            Vec3 d = ci.pos - g_carLastPos[i];
            float m = Len2D(d);
            ci.speed = m / dt;
            if (m > 0.05f && m < 30.0f) ci.heading = {d.x / m, d.y / m, 0};
            if (m < 30.0f) {   // (collision fault test, UpdatePlayer)
                ci.prevVel = prevVel;
                if (BodyVelocity(car, &ci.vel)) ci.speed = Len2D(ci.vel);
                else ci.vel = d * (1.0f / dt);
            }
        }
        g_carLastPos[i] = ci.pos;
        g_carWasInWorld[i] = ci.inWorld;
        g_carSeen[i] = car;
        if (g_typeOffset >= 0) {
            const int t = ReadTypeIndex(car, g_typePtrOffset, g_typeOffset);
            const char* n = TypeName(t);
            if (n) strncpy_s(ci.model, n, _TRUNCATE);
            ci.copModel = carpool::IsCopType(t) || (n && !_stricmp(n, g_cfg.copModel));   // any MW cop car type
        }
        bool aiKind = ci.driverType == 2 || ci.driverType == 3 || ci.driverType == 4;
        bool modelOk = !g_cfg.copModelOnly || g_typeOffset < 0 || ci.copModel;
        ci.usable = ci.inWorld && ai && aiKind && modelOk && (ci.cls == 3 || (ci.cls == 2 && g_cfg.recruitRacers)) && !IsWreck(car) &&
                    ReadAt<int>(car, kCarSimMode) != SIM_FROZEN;   // frozen cars are not drawn
        if (ci.copModel && !ci.usable && g_now - g_lastUnusableLog[i] > 10.0) {   // diagnostic: why a police car can't serve
            g_lastUnusableLog[i] = g_now;
            Log("police car %p idx %d unusable: inWorld %d ai %p driver %d class %d wreck %d sim %d aiDriving %d dist %.0f", car, i,
                int(ci.inWorld), ai, ci.driverType, ci.cls, int(IsWreck(car)), ReadAt<int>(car, kCarSimMode),
                int(ReadAt<BYTE>(car, kCarAIDriving)), ci.dist);
        }
        size_t k;
        // a fleeing unit (ordered off, still driven away) isn't free to be recruited again
        ci.cop = FindCopIndex(car, &k) ||
                 std::any_of(g_fleeingCops.begin(), g_fleeingCops.end(), [car](const Cop& f) { return f.car == car; });
        ci.patrol = !ci.cop && IsPatrol(car);
    }
    if (g_typeOffset < 0 && g_now >= g_nextCalibration) {
        g_nextCalibration = g_now + 3.0;
        std::vector<void*> traffic;
        for (auto& c : g_cars) if (c.car && c.inWorld && c.cls == 3) traffic.push_back(c.car);
        if (traffic.size() >= 4) CalibrateTypeOffset(traffic);
    }
}

// B11: the racers (class 2) in the world, with their ride's texture pack (RideInfo record +0x310 from 0x63AE70: the
// CARS\<car>\TEXTURES.BIN pack) users / state.
void LogRacersImpl() {
    char line[600];
    int n = 0;
    for (const CarInfo& c : g_cars) {
        if (!c.car || c.cls != 2 || n > 520) continue;
        int users = -1, state = -1;
        __try {
            const BYTE* ride = *reinterpret_cast<const BYTE* const*>(static_cast<const BYTE*>(c.car) + 0x10);
            const BYTE* tp = ride ? *reinterpret_cast<const BYTE* const*>(ride + 0x310) : nullptr;
            if (tp) { users = *reinterpret_cast<const short*>(tp + 0x50); state = tp[0x52]; }
        } __except (EXCEPTION_EXECUTE_HANDLER) {}
        n += wsprintfA(line + n, " %s world %d dist %d tex %d/%d;", c.model, int(c.inWorld), int(c.inWorld ? c.dist : -1.0f), users, state);
    }
    Log("racers:%s", n ? line : " none");
}

void LogCarTable(const char* why) {
    Log("car table (%s): player %p pos %.1f %.1f %.1f race type %d", why, g_playerCar, g_playerPos.x, g_playerPos.y,
        g_playerPos.z, Read<int>(kRaceType));
    for (int i = 0; i < kMaxCars; ++i) {
        const CarInfo& c = g_cars[i];
        if (!c.car) continue;
        Log("  [%2d] %p %-12s class %d driver %d goal %d world %d usable %d patrol %d cop %d dist %.0f", i, c.car, c.model, c.cls,
            c.driverType, c.goal, c.inWorld, c.usable, c.patrol, c.cop, c.inWorld ? c.dist : -1.0f);
    }
}

void UpdatePlayer(float dt, bool rules) {
    Vec3 p = CarPos(g_playerCar);
    if (!g_havePlayerSample) { g_lastPlayerPos = p; g_havePlayerSample = true; g_vel = {}; g_speed = 0; }
    Vec3 d = p - g_lastPlayerPos;
    float jump = sqrtf(d.x * d.x + d.y * d.y + d.z * d.z);
    Vec3 newVel = jump > 80.0f ? Vec3{} : d * (1.0f / dt);  // teleport (reset/respawn): no velocity spike
    if (jump <= 80.0f) BodyVelocity(g_playerCar, &newVel);  // MW's collision test reads the bodies' velocities
    Vec3 dv = newVel - g_vel;
    g_playerDv = jump <= 80.0f ? dv : Vec3{};
    float dvLen = sqrtf(dv.x * dv.x + dv.y * dv.y + dv.z * dv.z);
    float speedBefore = Len2D(g_vel);   // m/s before this frame (who rammed whom)
    const Vec3 vOld = g_vel;
    g_vel = newVel;
    if (BYTE* rb = RigidBody(g_playerCar)) {   // (test trace) body forward = matrix row +0x30
        const float* f = reinterpret_cast<const float*>(rb + 0x30);
        float fl = hypotf(f[0], f[1]), vh = Len2D(g_vel);
        if (fl > 1e-3f && dt > 0.0f) {
            g_playerAcc = ((g_vel.x - vOld.x) * f[0] + (g_vel.y - vOld.y) * f[1]) / fl / dt;
            g_playerSlip = vh > 2.0f ? acosf(Clamp((g_vel.x * f[0] + g_vel.y * f[1]) / (fl * vh), -1.0f, 1.0f)) * 57.29578f : 0.0f;
        }
        // -poscheck (test, user 2026-12-04: cops must follow the car's real position): the position the AI uses (car +0x60)
        // against the physics body's (rigid body +0x20), along / across the body's heading, every 2 s
        static const bool posCheck = strstr(GetCommandLineA(), "-poscheck") != nullptr;
        static double posLog = 0;
        if (posCheck && g_now - posLog >= 2.0 && fl > 1e-3f) {
            posLog = g_now;
            const float* bp = reinterpret_cast<const float*>(rb + 0x20);
            const float ex = p.x - bp[0], ey = p.y - bp[1], ez = p.z - bp[2];
            Log("poscheck player: car+0x60 - body = along %+.3f side %+.3f up %+.3f m at %.0f km/h", (ex * f[0] + ey * f[1]) / fl,
                (ex * f[1] - ey * f[0]) / fl, ez, vh * 3.6f);
        }
    }
    g_speed = sqrtf(g_vel.x * g_vel.x + g_vel.y * g_vel.y + g_vel.z * g_vel.z);
    {   // L33 diagnostic: the player's measured acceleration over 0.5 s next to the model the race ramp uses (the envelope
        // of these over a session is the car's full-throttle acceleration)
        static double t0 = -1; static float v0 = 0;
        const float vh = Len2D(g_vel);
        if (t0 < 0 || jump > 80.0f || g_now < t0) { t0 = g_now; v0 = vh; }
        else if (g_now - t0 >= 0.5 && g_active && g_mode != Mode::Idle) {
            const Perf& sp = PlayerPerf();
            Log("L33 player accel: %.0f km/h, measured %+.2f m/s2, model %.2f", vh * 3.6f, (vh - v0) / float(g_now - t0),
                sp.ok ? AccelTor(sp, vh) : -1.0f);
            t0 = g_now; v0 = vh;
        }
    }
    g_lastPlayerPos = p;
    g_playerPos = p;
    float h = Len2D(g_vel);
    if (h > 2.0f) {
        Vec3 dir = {g_vel.x / h, g_vel.y / h, 0};
        if (Dot2D(dir, g_heading) > -0.3f || h > 15.0f) g_heading = dir;  // reversing slowly keeps the old facing
    }
    if (!rules) return;

    // Near misses at speed are what MW calls reckless driving.
    if (g_mode != Mode::Idle && Kmh() > 100.0f && g_now > g_nearMissCooldown) {
        for (auto& c : g_cars) {
            if (c.inWorld && !c.cop && c.dist < 4.0f) { g_nearMissCooldown = g_now + 1.5; ++g_nearMisses; break; }   // (B85: MW's reckless driving is the speed sensor, UpdateSpeedInfractions)
        }
    }

    // Crash detection: a sudden velocity change; with a car next to us it's a car hit.
    if (jump <= 80.0f && dvLen > 4.5f && g_now - g_lastCollision > 1.0) {
        g_lastCollision = g_now;
        const CarInfo* hit = nullptr;
        // (U2 adaptation, live 2026-10-27: only a car the jolt pushed the player away from, as for the units' contacts)
        auto pushedFrom = [&](const CarInfo& c) { const Vec3 n = p - c.pos; const float nl = Len(n);
                                                  return nl > 1e-3f && dvLen > 1e-3f && Dot(dv, n) / (dvLen * nl) > 0.3f; };
        for (auto& c : g_cars) if (c.inWorld && c.dist < 7.0f && (!hit || c.dist < hit->dist) && pushedFrom(c)) hit = &c;
        // (a roadblock car is a cop vehicle with the same listener: NF6, not a civilian hit)
        bool police = hit && (hit->cop || hit->patrol || IsRoadblockCar(hit->car));
        // MW AIVehicle collision listener (+0x760 vt+4, 0x4299B0) on the player's AIPerpVehicle, a car hit (type 1):
        // fast = |relative velocity| > 4.0 ([0x890E98]); at fault = the player's closing speed along the contact normal
        // above the other car's (0x429C01..0x429C3E: -s(n . v_own) > s(n . v_other), n read as pointing at the player).
        // U2 adaptation: no contact event in U2, so the mod's impact detection stands in, with n = the direction
        // between the two cars and the velocities of the frame before the impact.
        bool fast = false, fault = false;
        float mine = 0, theirs = 0;
        if (hit) {
            Vec3 u = hit->pos - p;
            const float ul = sqrtf(u.x * u.x + u.y * u.y + u.z * u.z);
            if (ul > 1e-3f) u = u * (1.0f / ul);
            const Vec3 rel = vOld - hit->prevVel;
            fast = sqrtf(rel.x * rel.x + rel.y * rel.y + rel.z * rel.z) > 4.0f;
            mine = vOld.x * u.x + vOld.y * u.y + vOld.z * u.z;   // towards the other car
            theirs = -(hit->prevVel.x * u.x + hit->prevVel.y * u.y + hit->prevVel.z * u.z);   // towards the player
            fault = mine > theirs;
            // U2 adaptation (no contact event): the nearest car only counts as hit when the two were closing on each
            // other; a jolt from a wall with a cop alongside counted as ramming it (live test 4: units "destroyed by
            // ram" beside the player, false radio calls).
            if (mine + theirs < 1.0f) { hit = nullptr; fast = fault = false; police = false; }
        }
        Log("impact dv %.1f with %p cop=%d patrol=%d roadblock=%d fast=%d fault=%d (closing %.1f / %.1f m/s)", dvLen,
            hit ? hit->car : nullptr, hit && hit->cop, hit && hit->patrol, hit && IsRoadblockCar(hit->car), fast, fault, mine, theirs);
        // P9: MW SoundAI's collision callback 0x71B990, the suspect against the world or a traffic car (cop contacts go
        // through the unit branch, SpeechContact): mT_lastCrashed from the speed kept (Observer::AssessBraking) and the
        // Observer's events 5 / 7. U2 adaptation (no contact event): the collision speed (MW impulses A + B) = the
        // player's velocity change plus the other car's.
        if (!police) {
            const float otherDv = hit ? Len(hit->vel - hit->prevVel) : 0.0f;
            nativespeech::PlayerCrash(Len(vOld), g_speed, g_now, hit ? 1 : 0, dvLen + otherDv);
        }
        if (g_mode == Mode::Idle) {
            if (!g_allowedHere) return;
            // 0x429D4F..0x429DC5: a cop not in a pursuit whose target is clear takes the player as its target when the
            // player is at fault (then 0x4314C0 hands it to a pursuit); no infraction (bit 8 needs a pursuit).
            if (police) {
                if (fault) { DebugObserveTrigger(2, hit, "AT-FAULT CONTACT; REQUESTING EXISTING START PATH"); StartPursuit(-1, hit); }
                return;
            }
            if (hit) {
                DebugObserveTrigger(3, hit, "EXISTING IMPACT DETECTOR; WITNESS/911 THRESHOLD STILL REQUIRED");
                g_stats.civilianHits++;
                if (g_now - g_lastCiviHit > 120.0) g_civiHits = 0;  // MW TimeInactiveFor911 (default node: 120 s)
                g_lastCiviHit = g_now;
                // P1: MW has no direct start on a traffic hit: a causality, intentional hit sets LastTrafficHitTime and a
                // patrol that sees the player within 1 s engages through EngageTest (MwEngageTest, CheckForPursuit).
                if (fast && fault) { g_lastTrafficHit = g_now; Log("P1: traffic hit at fault: patrols that see you within 1 s engage"); }
                if (++g_civiHits >= H().numCiviHitsFor911) {  // somebody called 911
                    g_civiHits = 0;
                    // B26 (2026-12-01): MW's SoundAI update 0x71D080 then requests Disp911Report (0x717560) and, once it
                    // has been said, Force911State (0x70AD40) arms the perp's 911 timer (Force911 below, from
                    // nativespeech). U2 adaptation: without MW speech (CopChatter off / no MW) the timer arms here.
                    if (g_cfg.chatter && nativespeech::Ready()) {
                        if (!g_911Req) Log("911: requirement met (%d civilian hits): dispatch's 911 report requested", H().numCiviHitsFor911);
                        g_911Req = true;
                        DebugObserveTrigger(4, hit, "HIT THRESHOLD MET; 911 REPORT REQUESTED");
                    } else {
                        g_911Left = std::max(g_911Left, H().lifetime911);
                        DebugObserveTrigger(4, hit, "EXISTING HIT THRESHOLD RAISED TIMER; SPEECH/ENGAGEMENT UNVERIFIED");
                        Radio("DISPATCH: 911 CALL, MULTIPLE COLLISIONS REPORTED. UNITS RESPOND.");
                        Log("911 call: patrols that see you engage for %.0f s", g_911Left);
                    }
                }
            }
        } else if (police) {
            g_stats.copsRammed++;
            if (fault && !IsWreck(hit->car)) {   // P12: OnCausedCollision cost of an intentional hit on a pursuit vehicle
                const Vec3 rel = vOld - hit->prevVel;
                const float amount = Clamp((Len(rel) - 4.0f) / (30.0f - 4.0f), 0.0f, 1.0f);   // UMath::Ramp(closing, 4, 30)
                const int cost = std::max(50, int(float(2000 / 50) * amount) * 50);
                g_cts.property += cost;
                Log("P12: cop hit costs the state %d (closing %.1f m/s), property damage %d", cost, Len(rel), g_cts.property);
            }
            SpeechContact(*hit, p, vOld, mine + theirs);   // P9: MW's collision callback 0x71B990 (ram lines, the unit's hit)
            // 0x429B9C..0x429C4F: a cop not yet marked (cop iface 0x4038E0 vt+0x6C) hit fast is marked (vt+0x68) and
            // counted by the pursuit (IPursuit vt+0xF0, 0x40AF40: +0x15C "trade paint"); ramming it (bit 8) when the
            // player is at fault (0x429C40..0x429CC5). (MW's mark lives on the vehicle; the mod's cars are reused, so
            // the marks are cleared at each pursuit start: adaptation.)
            if (fast && g_tradedPaint.insert(hit->car).second) {
                g_stats.copsDamaged++;
                for (auto& rbk : g_roadblocks)   // P9: AIPursuit::NotifyCopDamaged -> mRoadBlock->IncNumCopsDamaged when it is a member
                    if (std::find(rbk.cars.begin(), rbk.cars.end(), hit->car) != rbk.cars.end()) {
                        ++rbk.damaged; Log("P9: roadblock %d car damaged by the suspect (%d)", rbk.id, rbk.damaged); }
                Log("trade paint: %p (%d cops so far), board middle %d", hit->car, g_stats.copsDamaged, std::max(g_eng.pool - g_eng.lost, 1));
                if (fault) AddInfraction(mw::INF_ASSAULT);
            }
            // B9: 0x429D4F..0x429DC5 runs with the suspect in a pursuit too: a cop not in a pursuit, hit with the player
            // at fault, takes the player as its target and 0x4314C0 hands it to the pursuit (+0xC0).
            if (hit->patrol && !hit->cop && !IsRoadblockCar(hit->car) && fault && int(g_cops.size()) < MaxActiveCops() && CopsAvailable() > 0 &&
                Recruit(*hit, true))
                Log("B9: patrol %p rammed at fault (mode %d) joins the pursuit", hit->car, int(g_mode));
            // (the unit's damage comes from its own body, MwImpactDamage; P9: the ram lines are MW's, nativespeech::UnitContact)
        } else if (hit) {
            g_stats.civilianHits++;
            if (fast && fault) {
                ++g_cts.trafficHits; g_lastTrafficHit = g_now;   // P12: NotifyTrafficCarHit; P1: LastTrafficHitTime
                // B85: MW AIPerpVehicle::OnCausedCollision (nfsmw AIVehicle.cpp:2508-2531): ReportHitAndRun only for that
                // causality + intentional traffic hit, with the suspect in sight and a cop within 25 m
                if (InfractionWitnessed()) AddInfraction(mw::INF_HIT_AND_RUN);
            }
        }
        // (B85: a hit without a car is a wall or U2 prop: MW reports Damage to Property only for a direct hit on a movable
        // smackable (AIVehicle.cpp:2424-2443; immobile objects return first); the mod's MW smackables report it: PropertyHit)
    }
}

void UpdateIdle() {
    if (!g_allowedHere) return;
    // Test option -traffichittest (P1): marks a traffic hit at fault every 10 s, as the collision handler does, to show
    // MW's hittraffic engage path (a patrol that sees the player within 1 s engages).
    static const bool trafficHitTest = strstr(GetCommandLineA(), "-traffichittest") != nullptr;
    static double trafficHitTestAt = 0;
    if (trafficHitTest && g_now - trafficHitTestAt > 10.0) {   // at a moment a patrol sees the player
        int seeing = 0;
        for (auto& c : g_cars) seeing += c.patrol && c.inWorld && MwPatrolCanSee(c);
        if (seeing) {
            trafficHitTestAt = g_now; g_lastTrafficHit = g_now;
            Log("P1 traffichittest: traffic hit marked, %d patrols can see you, %.0f km/h", seeing, Kmh());
        }
    }
    // MW CheckForPursuit 0x42F570 (end of the cop car update 0x431EF0): each cop not in a pursuit runs 0x429EF0 on the
    // players (list 0x92CD7C) and stops at the first it engages; AICopManager 0x4314C0 then hands it to a pursuit (+0xC0)
    // with no infraction of its own (infractions come from 0x5FDDA0's sources). Not ported: the AI-racer loop (list
    // 0x92CF5C, when AICopManager vt+0x24): the mod pursues only the player.
    for (auto& c : g_cars) {
        const char* why = nullptr;
        if (c.patrol && c.inWorld && MwEngageTest(c, false, &why)) {
            DebugObserveTrigger(1, &c, why);
            Log("patrol %p engages (%s): %.0f m, %.0f km/h, heat %d", c.car, why, c.dist, Kmh(), g_heat);
            {   // (test aid, live 2026-10-27: an engagement without a direct view) what lies on the sight line
                const Vec3 a{c.pos.x, c.pos.y, c.pos.z + 0.5f}, b{g_playerPos.x, g_playerPos.y, g_playerPos.z + 0.5f};
                Log("  sight: cop %.0f %.0f %.0f, player %.0f %.0f %.0f; line crosses walls %d, plain (ground / decks) %d, "
                    "flag 8 %d", a.x, a.y, a.z, b.x, b.y, b.z, worldray::Hit(a, b, worldray::CAT_F2),
                    worldray::Hit(a, b, worldray::CAT_PLAIN), worldray::Hit(a, b, worldray::CAT_F8));
            }
            StartPursuit(-1, &c);
            return;
        }
    }
}

// MW AIPursuit's formation clock (update 0x443BA0, around 0x443FB7): when the formation timer (+0x104) has run out, the
// pursuit is past its first 15 s (0x890DAC; MW times from +0x118) and the heat level lists formations (CopFormations,
// 0x402FB0): every other turn (+0xFC odd) a weighted pick from that list (type and duration of the record, random
// 0..total frequency), otherwise STAGGER (7) for StaggerFormationTime (0x403340); a changed type rebuilds the formation
// (0x440330); the next turn comes after a random 0..3 s plus the duration. FOLLOW (4) instead of either while the
// pursuit's roadblock (+0xC4 mRoadBlock, IPursuit +0x84 here: RoadBlock::ofPursuit) is not dodged (vt+0x24) and has no
// damaged (vt+0x28) or destroyed (vt+0x2C) cop (nfsmw AIPursuit::Update :1740). No turn while the formation's goal phase
// runs (IsFinisherActive: mBreakerTimer +0xF8 >= 0, g_goalTime); busted (+0x128) and bailed (+0x129) end the mod's
// pursuit outright.
// AIPursuit::UpdateJerk (see g_jerk). -jerktest (hidden tests): the flag forced on 20 s into each pursuit, to check its
// readers; the natural factor is logged every 5 s either way.
void UpdateJerk(float dt) {
    const float lerp = dt * 0.1f;
    g_jerk.lagPos = g_jerk.lagPos + (g_playerPos - g_jerk.lagPos) * lerp;
    g_jerk.lagDist += (Len(g_playerPos - g_jerk.lagPos) - g_jerk.lagDist) * lerp;
    g_jerk.lagSpeed += (g_speed - g_jerk.lagSpeed) * (lerp * 0.5f);
    const float factor = g_jerk.lagDist > 0.01f ? g_jerk.lagSpeed * 10.0f / g_jerk.lagDist : 0.0f;
    const bool was = g_jerk.on;
    if (g_jerk.on) { if (factor <= 1.75f) g_jerk.on = false; }
    else if (factor >= 3.0f) g_jerk.on = true;
    static const bool test = bgtest::On() && strstr(GetCommandLineA(), "-jerktest");
    if (test && g_now - g_stats.start >= 20.0) g_jerk.on = true;
    if (g_jerk.on != was) Log("pursuit: suspect %s a jerk (MW UpdateJerk factor %.2f: lag speed %.1f m/s, lag distance %.0f m)%s",
                              g_jerk.on ? "is" : "is no longer", factor, g_jerk.lagSpeed, g_jerk.lagDist, test ? " [-jerktest]" : "");
    static double logAt = 0;
    if (g_now >= logAt) { logAt = g_now + 5.0; Log("jerk factor %.2f (lag speed %.1f m/s, lag distance %.0f m, %s)", factor, g_jerk.lagSpeed, g_jerk.lagDist, g_jerk.on ? "on" : "off"); }
}

void BuildFormation(int type) {
    const mw::HeatLevel& h = H();
    g_formationDef = mwai::MakeFormation(type, h.boxinTightness, h.rollingBlockTightness);
}

// ---- units the heat no longer calls for (MW AIPursuit 0x42B820 and 0x419240) ----
// Units ordered off (MW IPursuitAI vt+0xC, 0x423370: lights and siren off, goal AIGoalFleePursuit) leave g_cops for
// g_fleeingCops: no longer pursuit units (light bar and siren are for those only), still driven by DriveCop with MW's
// flee route and speed (mw_copai.h FleeGoal / FleeWantedSpeed) until they're out of range (UpdateFleeing).
int FleeingCount() { return int(g_fleeingCops.size()); }

// 0x419240(vehicle type, max): among the units of that type, the farthest two from the suspect (+40 m, 0x891184,
// for one that hasn't seen the suspect lately) are ordered off, while fewer than `max` units are fleeing; a unit that
// sees the suspect only goes if 3 or more do.
// B75's replacement wait (named deviation 2026-11-12) was removed after live30 (user 2026-11-15: back to MW).
void Dismiss(const char* vehicle, int max) {
    int fleeing = FleeingCount(), seeing = 0;
    Cop *far1 = nullptr, *far2 = nullptr;
    float d1 = 0, d2 = 0;
    for (auto& c : g_cops) {
        if (c.dropWhy || c.support) continue;   // (nfsmw FleeCopOfType: support vehicles aren't looked at)
        if (c.unseenFor <= 0.0f) ++seeing;
        if (!c.kind || _stricmp(c.kind->vehicle, vehicle)) continue;
        float d = c.dist + (c.unseenFor > 0.0f ? 40.0f : 0.0f);
        if (d > d1 || !far1) { d2 = d1; far2 = far1; far1 = &c; d1 = d; }
        else if (d > d2) { d2 = d; far2 = &c; }
    }
    auto order = [](Cop& c) {
        c.dropWhy = "ordered off: the heat no longer calls for its car (MW AIGoalFleePursuit)";
        c.fleeing = true;
    };
    if (far1 && fleeing < max) {
        bool keep = false;
        if (far1->unseenFor <= 0.0f) {
            if (seeing < 3) keep = true;
            else --seeing;
        }
        if (!keep) order(*far1);
    }
    if (far2 && fleeing + 1 < max && (far2->unseenFor > 0.0f || seeing > 2)) order(*far2);
}

// 0x42B820 (nfsmw AIPursuit::RemoveUnwantedVehicles): the pursuit's units per vehicle type (contingent, fleeing units
// included) against the scaled roster (0x424110, AdjustedCopCounts; first entry of that vehicle); the first type over it
// (MW's weighted walk takes the first with typecount 0; a type the scaled roster leaves out: all its units) has up to 2
// of its units ordered off. Then, with the suspect out of sight (+0x144, the bust meter's 7 s) and an active heavy
// support (request state ACTIVE, 2), each support vehicle of the pursuit StartFlee()s (AIGoalFleePursuit) and the request
// is reset (EndSupport).
void DismissExcess() {
    const mw::HeatLevel& h = H();
    if (g_sinceSeen >= 7.0f && g_support.state == 2 && g_support.heavy) {
        int fled = 0;
        for (auto& c : g_cops)
            if (c.support && !c.dropWhy) { c.dropWhy = "support vehicle, suspect out of sight (MW StartFlee, AIGoalFleePursuit)"; c.fleeing = true; ++fled; }
        Log("support: suspect out of sight %.1f s, %d support vehicles flee (0x42B820)", g_sinceSeen, fled);
        EndSupport("suspect out of sight");
    }
    int scaled[16];
    AdjustedCopCounts(scaled);
    std::vector<std::pair<const char*, int>> counts;   // fleeing units stay in MW's per-type counts (+0xD4)
    std::vector<const Cop*> all;
    for (auto& c : g_cops) if (!c.dropWhy && !c.support) all.push_back(&c);   // (support: not in +0x8C until it ends)
    for (auto& c : g_fleeingCops) all.push_back(&c);
    for (const Cop* cp : all) {
        const Cop& c = *cp;
        if (!c.kind) continue;
        auto it = std::find_if(counts.begin(), counts.end(), [&](const auto& p) { return !_stricmp(p.first, c.kind->vehicle); });
        if (it == counts.end()) counts.push_back({c.kind->vehicle, 1});
        else ++it->second;
    }
    for (auto& [vehicle, n] : counts) {
        int excess = n;
        for (int i = 0; i < std::min(h.numCopTypes, 16); ++i)
            if (scaled[i] && !_stricmp(h.cops[i].vehicle, vehicle)) { excess -= scaled[i]; break; }
        if (excess <= 0) continue;
        static double s_log = 0;   // (MW runs this every update; the log line at most every 5 s)
        if (g_now - s_log > 5.0) { s_log = g_now; Log("heat %d roster: %d %s over its allowance", g_heat, excess, vehicle); }
        Dismiss(vehicle, std::min(excess, 2));
        return;
    }
}

// MW 0x443BA0 calls 0x42B820 (DismissExcess) on every update: each of the formation turn's skip conditions (timer
// still running 0x443F61, first 15 s 0x443F9C, no formations at this heat 0x443FAD, ...) jumps to the call at
// 0x4440D7, and a turn falls through to it after setting the next time (B4: the port ran it on turns only).
void FormationTurn();
void FormationClock() {
    FormationTurn();
    DismissExcess();
}

void FormationTurn() {
    const mw::HeatLevel& h = H();
    // MW 0x443DF2..0x443E2D (before the timer step and the turn): when ftol(heat) differs from +0xD8 the formation timer
    // +0x104 = 0 (a turn now, past the other gates), +0xD8 = the heat, the support state +0x254 (IPursuit +0x20C =
    // g_support.state; a byte write) = 0 and +0x174 = the level's +0x88 (the 10 s bounty, read at 0x444533; the mod
    // reads H().bountyPer10s at each tick, the same value). The support's cars and option stay, as in MW; the U2 pool
    // lending for a request nobody takes now (g_supportCarsWanted, U2 adaptation) stops.
    if (g_heat != g_formationHeat) {
        if (g_formationHeat) Log("formation clock: heat %d -> %d, timer reset (0x443DFF), support state %d -> 0", g_formationHeat,
                                 g_heat, g_support.state);
        g_formationUntil = g_now;
        g_formationHeat = g_heat;
        g_support.state = 0;
        g_supportCarsWanted = 0;
    }
    if (g_now < g_formationUntil || g_now - g_stats.start <= 15.0 || h.numFormations <= 0 || g_goalTime >= 0.0f) return;
    int type = F_STAGGER;
    float duration = h.staggerFormationTime;
    const RoadBlock* rb = nullptr;
    for (const auto& r : g_roadblocks) if (r.ofPursuit) rb = &r;
    if (rb && !rb->dodged && !rb->damaged && !rb->destroyed) type = F_FOLLOW;
    else if (g_formationTurns & 1) {
        float total = 0;
        for (int i = 0; i < h.numFormations; ++i) total += h.formations[i].frequency;
        float r = Rand01() * total;
        for (int i = 0; i < h.numFormations; ++i) {
            r -= h.formations[i].frequency;
            if (r <= 0.0f) { type = h.formations[i].type; duration = h.formations[i].duration; break; }
        }
    }
    // -rbfast (hidden): every formation is a rolling block, the suspect driven fast (TestDrivePlayer), B67 (test tool, not a port)
    static const bool rbFast = strstr(GetCommandLineA(), "-bgtest") && strstr(GetCommandLineA(), "-rbfast");
    if (rbFast) { type = F_ROLLING_BLOCK; duration = h.rollingBlockDuration + 30.0f; }
    if (strstr(GetCommandLineA(), "-bgtest") && strstr(GetCommandLineA(), "-herdtest")) type = F_HERD;   // (test tool)
    ++g_formationTurns;
    if (type != g_formation) {
        g_formation = type;
        BuildFormation(type);
        g_stats.formations++;
        Log("formation %s for %.0f s", kFormationNames[Clamp(g_formation, 0, 7)], duration);
        // (P9: the strategy lines are MW's Strategy speech flow, nativespeech, reading IPursuit vt+0x68 = this type)
    }
    g_formationUntil = g_now + Rand01() * 3.0f + duration;
}

// A cop's position relative to the suspect in the suspect's frame (MW: the target body's transform, vt+0xA4): x = side
// (+ right), z = along (+ ahead), y = height.
mwai::LocalPos SuspectLocal(const Vec3& p) {
    Vec3 f = g_heading;
    if (BYTE* pb = g_playerCar ? ReadAt<BYTE*>(g_playerCar, kCarBody) : nullptr) {
        const float* r = reinterpret_cast<const float*>(pb + 0x70);
        float l = hypotf(r[0], r[1]);
        if (l > 0.1f) f = {r[0] / l, r[1] / l, 0};
    }
    Vec3 d = p - g_playerPos;
    return {d.x * f.y - d.y * f.x, d.z, d.x * f.x + d.y * f.y};
}

// MW AIPursuit formation update (0x443300), placement part: the cops that see the suspect within 60 m plus the
// suspect's distance from its road (the PursuitOffRoad range, same sight flag +0xA6) lose their formation flag and are
// placed on the formation's slots (0x4404F0 picks the records, 0x4407E0 matches cops to them: offset A, B, goal,
// in-formation); every cop still outside the formation then gets the default spread (0x4414E0) through the same
// matching; a cop on a slot within 4 m (0x890E98) of it is in position. The goal phase (0x443300), the collapse
// (0x4410A0) and AIActionRam follow below.
// MW AIPursuit 0x4410A0, the collapse: every unit within 60 m (0x8905F8) of the suspect that sees it (IVehicleAI
// vt+0x68), isn't a roadblock car (cop iface vt+0x80 = +0x7A0 is the null hash [0x91DDBC]; the mod has none), isn't on
// AIGoalFleePursuit (vt+0xC0; fleeing units are out of g_cops) and isn't a helicopter is put on a ring around the
// suspect - units already on a goal (the collapse included) are re-ringed on every call, so it keeps returning true
// while the suspect is slow and units are near (AIPursuit +0x100; B37, live 10: the port skipped units on a goal, the
// flag dropped to false and the collapse goals were never ended at speed). Each gets a pseudo-angle (0x40AAA0) of
// its position along/across the suspect's direction (velocity from 1.39 m/s, 0x891080, else facing) and its
// distance; past MaxCopsCollapsing the records (sorted by distance, 0x40AB90) go first to a ring at
// CollapseOuterRadius, the rest to one at CollapseInnerRadius (at least 3 m, 0x890604; outer at least inner + 1).
// 0x40ABB0 per ring: sorted by angle (0x40AB70), starting with the unit nearest the front, unit k gets offset B =
// (sin, cos)(k 2pi / n) x r and the collapse goal (DAT_0090D6F0), started at once. Returns whether anyone collapsed.
bool Collapse() {
    const mw::HeatLevel& h = H();
    float inner = float(h.collapseInnerRadius), outer = h.collapseOuterRadius;
    if (inner < 3.0f) inner = 3.0f;
    if (outer < inner + 1.0f) outer = inner + 1.0f;
    float vl = Len2D(g_vel);
    Vec3 f = vl >= 1.3888889f ? Vec3{g_vel.x / vl, g_vel.y / vl, 0} : g_heading;
    if (BYTE* pb = vl < 1.3888889f && g_playerCar ? ReadAt<BYTE*>(g_playerCar, kCarBody) : nullptr) {
        const float* r = reinterpret_cast<const float*>(pb + 0x70);
        float l = hypotf(r[0], r[1]);
        if (l > 0.1f) f = {r[0] / l, r[1] / l, 0};
    }
    struct Rec { Cop* c; float angle, dist; };
    std::vector<Rec> recs;
    for (auto& c : g_cops) {
        const CarInfo* ci = InfoFor(c.car);
        if (!ci || !c.mwSees) continue;
        // nfsmw AIPursuit::SetupCollapse: no support goal (NF8 Rhinos) and not on AIGoalFleePursuit (a unit ordered off
        // this update is still in g_cops). Until 2026-11-11 both took ring slots.
        if (c.support || c.fleeing || c.dropWhy) continue;
        Vec3 d = ci->pos - g_playerPos;
        float d3 = sqrtf(d.x * d.x + d.y * d.y + d.z * d.z);
        if (d3 > 60.0f) continue;
        recs.push_back({&c, mwai::PseudoAngle(d.x * f.x + d.y * f.y, d.x * f.y - d.y * f.x), d3});
    }
    static int s_lastCount = 0;   // (runs every update while the suspect is slow: logged when the count changes)
    if (recs.empty()) { s_lastCount = 0; return false; }
    auto ring = [](Rec* r, int n, float radius) {
        std::sort(r, r + n, [](const Rec& a, const Rec& b) { return a.angle < b.angle; });
        int start = 0;
        for (int i = 1; i < n; ++i) if (fabsf(r[i].angle) < fabsf(r[start].angle)) start = i;
        for (int k = 0; k < n; ++k) {
            float t = float(k) * (6.2831852f / float(n));   // 0x890EA0
            Cop& c = *r[(k + start) % n].c;
            c.goalB[0] = sinf(t) * radius;
            c.goalB[1] = cosf(t) * radius;
            c.goal = mwai::GOAL_COLLAPSE;
        }
    };
    int n = int(recs.size()), first = 0;
    if (h.maxCopsCollapsing < n) {
        std::sort(recs.begin(), recs.end(), [](const Rec& a, const Rec& b) { return a.dist < b.dist; });
        first = n - h.maxCopsCollapsing;
        ring(recs.data(), first, outer);
        n = h.maxCopsCollapsing;
    }
    ring(recs.data() + first, n, inner);
    if (int(recs.size()) != s_lastCount)
        Log("collapse: %d units on the ring (inner %.0f m, outer %.0f m), suspect %.0f km/h, collapse speed %.0f km/h%s",
            int(recs.size()), inner, outer, Len2D(g_vel) * 3.6f, g_jerk.on ? 125.0f : h.collapseSpeed, g_jerk.on ? " (jerk)" : "");
    s_lastCount = int(recs.size());
    return true;
}

// MW AIPursuit 0x443300, the goal phase (after the formation placement above). Units within 4 m of their slot are in
// position. Outside a goal phase (+0xF8 < 0) or once it has run the formation's goal time (vt+0xC):
// - the suspect slower than CollapseSpeed, units placed and a unit ever involved (+0x15C) -> the collapse (+0x100);
// - else, not collapsed: for a formation with a goal phase and units in position, +0xF4 builds up by
//   clamp((2 R - mean distance) / R, -1, 1) per second (R = 4 m x vt+8); at the formation's build time (vt+0x10) the
//   goal phase starts if enough units (+8) are in position (else it waits 0.01 s short, 0x890DC4): every placed unit
//   with a slot goal starts it (IPursuitAI vt+0x1C, offset B = the slot's);
// - else (the phase ran out, or the collapse ended): goals off, timers reset.
// During a goal phase +0xF8 counts up. (+0x130/+0x131, set by systems the mod doesn't have, stay clear. The flee order
// for support state +0x254 == 2 when a collapse starts is NF8 below.)
void GoalPhase(float dt) {
    const mw::HeatLevel& h = H();
    int placed = 0, inPos = 0;
    float sum = 0.0f;
    for (auto& c : g_cops) {
        if (!c.inFormation || c.support) continue;   // (NF10: Cross has the flag, but MW counts its assigned units only)
        ++placed;
        if (!c.inPosition) continue;
        const CarInfo* ci = InfoFor(c.car);
        if (!ci) continue;
        mwai::LocalPos lp = SuspectLocal(ci->pos);
        sum += hypotf(c.side - lp.x, c.along - lp.z);
        ++inPos;
    }
    const float goalTime = mwai::FormationGoalTime(g_formation, h.boxinDuration, h.rollingBlockDuration);
    if (g_goalTime >= 0.0f && g_goalTime < goalTime) { g_goalTime += dt; return; }
    // -rbfast (test tool): no collapse, its ring holds the test car below the speed the rolling block needs
    static const bool noCollapse = strstr(GetCommandLineA(), "-bgtest") && strstr(GetCommandLineA(), "-rbfast");
    // MW 0x4437CD..0x44380A (nfsmw AIPursuit::UpdateFormation): the suspect under CollapseSpeed (125 km/h while a jerk),
    // units in formation, not busted (+0x130), the perp in sight (+0x15C = mIsPerpInSight = mTimeSinceAnyCopSawPerp < 7
    // s) and not bailed (+0x131). Until 2026-11-11 the port read +0x15C as "a unit ever involved" (copsInvolved > 0), so
    // a slow suspect no unit had seen for 7 s still got the collapse ring.
    const float collapseKmh = g_jerk.on ? 125.0f : h.collapseSpeed;
    if (!noCollapse && Len2D(g_vel) < collapseKmh / 3.6f && placed > 0 && g_sinceSeen < kLoseSightTime) {
        g_collapsed = Collapse();   // AIPursuit +0x100 (0x443844)
        // NF8, 0x443850: a collapse with a created heavy support orders its vehicles off (IPursuitAI vt+0xC, 0x423370:
        // AIGoalFleePursuit) and ends the support (0x42B410)
        if (g_collapsed && g_support.state == 2 && g_support.heavy) {
            for (auto& c : g_cops)
                if (c.support) { c.dropWhy = "ordered off: collapse ends the heavy support (MW 0x443850)"; c.fleeing = true; }
            EndSupport("collapse");
        }
        return;
    }
    if (g_goalTime < 0.0f && !g_collapsed) {
        if (!g_formationDef.goalPhase || inPos == 0) { g_goalBuild = 0.0f; return; }
        const float r = mwai::FormationRadiusScale(g_formation) * 4.0f, build = mwai::FormationBuildTime(g_formation);
        g_goalBuild = std::max(0.0f, g_goalBuild + Clamp((r + r - sum / float(inPos)) / r, -1.0f, 1.0f) * dt);
        if (g_goalBuild < build) return;
        if (inPos < g_formationDef.required) { g_goalBuild = build - 0.01f; return; }
        g_goalTime = 0.0f;
        int started = 0;
        for (auto& c : g_cops)
            if (c.inFormation && c.slotGoal != mwai::GOAL_NONE) {
                c.goal = c.slotGoal;
                c.goalB[0] = c.slotB[0]; c.goalB[1] = c.slotB[1];
                ++started;
            }
        Log("formation %s: goal phase for %.1f s, %d units (%d in position)", kFormationNames[Clamp(g_formation, 0, 7)],
            goalTime, started, inPos);
        return;
    }
    g_goalBuild = 0.0f;
    g_goalTime = -1.0f;
    g_collapsed = false;
    int ended = 0;
    for (auto& c : g_cops) if (c.goal != mwai::GOAL_NONE) { c.goal = mwai::GOAL_NONE; ++ended; }
    if (ended) Log("formation goals ended (%d units)", ended);
}

void AssignRoles(float dt) {
    FormationClock();
    if (g_formationDef.n == 0) BuildFormation(F_STAGGER);
    {   // 0x443300: formation vt+4 (B53)
        const mw::HeatLevel& h = H();
        mwai::UpdateFormationSlots(g_formationDef, g_formation, h.boxinTightness, h.rollingBlockTightness,
                                   mwai::FormationBuildTime(g_formation) - g_goalBuild);
        if (g_formation == F_HERD && wroad::Loaded()) {   // HERD vt+4 0x42B130 (its gate, the target's IVehicleAI vt+0x48
            // GetDriveToNav non-null, always passes for the player: AIVehicle's ctor news it, nfsmw AIVehicle.cpp :469)
            float p[3], v[3], side = 0.0f;
            ToMWv(g_playerPos.x, g_playerPos.y, g_playerPos.z, p);
            ToMWv(g_vel.x, g_vel.y, g_vel.z, v);
            if (wroad::HerdSideOffset(p, v, &side)) {
                for (int i = 0; i < g_formationDef.n; ++i) g_formationDef.s[i].ax = side;
                static double lastLog = 0;
                if (g_now - lastLog >= 3.0) {
                    lastLog = g_now;
                    Log("formation HERD: slots at side %.2f", side);
                }
            }
        }
    }
    const float suspectOffRoad = roads::Loaded() ? std::min(roads::DistanceToRoad(g_playerPos.x, g_playerPos.y, g_playerPos.z, 60.0f), 60.0f) : 0.0f;
    mwai::LocalPos pts[16];
    int idx[16], np = 0;
    for (size_t i = 0; i < g_cops.size() && np < 16; ++i) {
        Cop& c = g_cops[i];
        const CarInfo* ci = InfoFor(c.car);
        if (!ci) continue;
        Vec3 d = ci->pos - g_playerPos;
        float d3 = sqrtf(d.x * d.x + d.y * d.y + d.z * d.z);
        if (!c.mwSees || d3 > 60.0f + suspectOffRoad || c.support) continue;   // (NF8: Rhinos keep AIGoalHeadOnRam)
        c.inFormation = false;
        pts[np] = SuspectLocal(ci->pos);
        idx[np++] = int(i);
    }
    int chosen[6];
    int ns = mwai::SelectSlots(g_formationDef, pts, np, chosen);
    if (ns > 0) {
        float sx[6], sz[6];
        for (int j = 0; j < ns; ++j) { sx[j] = g_formationDef.s[chosen[j]].ax; sz[j] = g_formationDef.s[chosen[j]].az; }
        int slotOf[16];
        mwai::MatchSlots(pts, np, sx, sz, ns, slotOf);
        for (int i = 0; i < np; ++i) {
            if (slotOf[i] < 0) continue;
            Cop& c = g_cops[idx[i]];
            const mwai::FormationSlot& sl = g_formationDef.s[chosen[slotOf[i]]];
            c.side = sl.ax; c.along = sl.az; c.slotB[0] = sl.bx; c.slotB[1] = sl.bz; c.slotGoal = sl.goal;
            c.inFormation = true;
        }
    }
    // default spread for the rest (0x4414E0)
    np = 0;
    for (size_t i = 0; i < g_cops.size() && np < 16; ++i) {
        Cop& c = g_cops[i];
        const CarInfo* ci = InfoFor(c.car);
        if (!ci || c.inFormation || c.support) continue;
        pts[np] = SuspectLocal(ci->pos);
        idx[np++] = int(i);
    }
    if (np > 0) {
        float sx[16], sz[16];
        for (int k = 0; k < np; ++k) mwai::DefaultSpot(k, sx[k], sz[k]);
        int slotOf[16];
        mwai::MatchSlots(pts, np, sx, sz, np, slotOf);
        for (int i = 0; i < np; ++i) {
            if (slotOf[i] < 0) continue;
            Cop& c = g_cops[idx[i]];
            c.side = sx[slotOf[i]]; c.along = sz[slotOf[i]]; c.slotGoal = mwai::GOAL_NONE;
        }
    }
    for (auto& c : g_cops) {
        const CarInfo* ci = InfoFor(c.car);
        if (!ci) continue;
        mwai::LocalPos lp = SuspectLocal(ci->pos);
        bool was = c.inPosition;
        c.inPosition = c.inFormation && !c.support && hypotf(c.side - lp.x, c.along - lp.z) < 4.0f;
        if (c.inPosition != was) Log("unit %d %s its %s slot (%.1f, %.1f)", c.unit, c.inPosition ? "reached" : "left",
                                     kFormationNames[Clamp(g_formation, 0, 7)], c.side, c.along);
        void* ai = CarAI(c.car);
        if (ai && AIGoalType(ai) != GOAL_CHASE_CAR && g_now - c.lastOrder > 3.0) Order(c);
    }
    if (g_formation == F_ROLLING_BLOCK)   // B67 diagnostic: a formation unit losing over 20 km/h within a second, with what acted on it
        for (auto& c : g_cops) {
            const CarInfo* ci = c.inFormation ? InfoFor(c.car) : nullptr;
            if (!ci) { c.b67Ref = -1.0f; continue; }
            Vec3 v{};
            BodyVelocity(c.car, &v);
            const float s = Len(v);
            if (c.b67Ref < 0.0f || g_now - c.b67RefAt >= 1.0) { c.b67Ref = s; c.b67RefAt = g_now; continue; }
            if (c.b67Ref - s > 20.0f / 3.6f) {
                mwai::LocalPos lp = SuspectLocal(ci->pos);
                Log("B67 drop: unit %d %.0f -> %.0f km/h in %.2f s at (%.1f, %.1f) slot (%.1f, %.1f), suspect %.0f km/h, wants %.0f / %.0f, car push %.1f, wall %.1f, edge %.1f (left %.1f right %.1f span %.1f src %d), damaging hit %s",
                    c.unit, c.b67Ref * 3.6f, s * 3.6f, float(g_now - c.b67RefAt), lp.x, lp.z, c.side, c.along, Len2D(g_vel) * 3.6f,
                    c.dbgTl0 * 3.6f, c.dbgTlAv * 3.6f, c.avCars, c.avWall, c.avEdge, c.edgeL, c.edgeR, c.edgeL + c.edgeR, c.edgeSrc, g_now - c.lastHit < 1.0 ? "yes" : "no");
                c.b67Ref = s; c.b67RefAt = g_now;
            }
        }
    {   // B67 diagnostic: each rolling block unit against its slot, once a second
        static double lastRb = 0;
        if (g_formation == F_ROLLING_BLOCK && g_now - lastRb >= 1.0) {
            lastRb = g_now;
            for (const auto& c : g_cops) {
                const CarInfo* ci = c.inFormation ? InfoFor(c.car) : nullptr;
                if (!ci) continue;
                mwai::LocalPos lp = SuspectLocal(ci->pos);
                Vec3 v{};
                BodyVelocity(c.car, &v);
                Log("B67 unit %d at (%.1f, %.1f) slot (%.1f, %.1f), %.0f km/h, suspect %.0f km/h, wants %.0f / %.0f km/h, car push %.1f, wall %.1f, edge %.1f, goal %d, slots %d, in pos %d, build %.1f/%.1f, collapsed %d",
                    c.unit, lp.x, lp.z, c.side, c.along, Len(v) * 3.6f, Len2D(g_vel) * 3.6f, c.dbgTl0 * 3.6f, c.dbgTlAv * 3.6f, c.avCars, c.avWall, c.avEdge,
                    c.goal, g_formationDef.count, int(c.inPosition), g_goalBuild, mwai::FormationBuildTime(g_formation), int(g_collapsed));
            }
        }
    }
    GoalPhase(dt);
}

// Places a car on a road node 90-170 m behind the suspect (out of view), facing along the route towards
// them, and hands it to U2's rigid-body physics. Returns false if no spot was found.
// The car is moved the way U2 moves traffic (PlaceOnRoad -> Car::Reset): writing the position into a live rigid body left
// its collision state at the old spot, and the unit drove as a ghost (through walls, the suspect and the ground).
// U2 car body (+0x3C) +0x17: disable count, raised by Car::Park (0x5930F0), cleared on un-park (0x593100(1)).
int BodyDisabled(void* car) {
    BYTE* body = ReadAt<BYTE*>(car, kCarBody);
    return body ? body[0x17] : -1;
}
// U2's traffic hide (kTrafficHide 0x409960): sim mode 0, driver +0x550 off, hidden flags +0x77D / +0x77C, and the body's
// disable count raised (0x5930F0), but the count only when +0x77D was still clear. A car re-ridden while hidden
// (carpool::ReRide -> SetRide 0x601110 gives it a new body, count 0) and hidden again kept a live collision body: not
// drawn but solid where it stood (B92, live48: roadblock COPSUV 0F99E880 re-ridden to a TAXI at 11:17:36, hit at the
// old roadblock spot 11:18:16). The new body is disabled here too (U2's count, undone by Unhide / un-park as usual).
bool TrafficHidden(void* car);
void HideCar(void* car) {
    __try {
        reinterpret_cast<void(__stdcall*)(void*)>(kTrafficHide)(car);
        BYTE* body = ReadAt<BYTE*>(car, kCarBody);
        if (body && body[0x17] == 0 && TrafficHidden(car)) {
            reinterpret_cast<void(__fastcall*)(void*)>(0x5930F0)(body);
            static int logged = 0;
            if (logged < 20) { ++logged; Log("B92: hidden car %p kept a live collision body (re-ridden while hidden): disabled", car); }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
}

std::map<void*, double> g_placedAt;   // when PlaceCar last moved each car (telemetry)
float PlacedAgo(void* car) {
    auto it = g_placedAt.find(car);
    return it == g_placedAt.end() ? -1.0f : float(g_now - it->second);
}

// Brings a hidden or parked car back into play. A traffic car keeps its AI driver: U2's un-park 0x5F6D50 rebuilds it
// (SetDriverType 0x5EBA30 frees the old one while U2 still points at it), and cars un-parked again and again later
// crashed U2's AI update at 0x41E796 (driver without a goal; play tests 7 and 9). So it gets 0x5F6D50's other steps
// only: crash flag (+0x998) off, traffic driver on (+0x550), the body re-enabled (body thiscall 0x593100(1)), and the
// traffic hide's driver flags (0x409960: +0x77D hidden, +0x77C respawn wanted) cleared so U2's respawner leaves it.
// Cars without a traffic AI driver (the player's car, cars U2 parked as racers) still go through 0x5F6D50.
void Unhide(BYTE* car) {
    BYTE* ai = static_cast<BYTE*>(CarAI(car));
    if (!ai || CarClass(car) != 3 || CarDriverType(car) != DRIVER_TRAFFIC) {
        if (BodyDisabled(car) > 0 || CarDriverType(car) == 0) {
            Log("spawn: car %p has its body disabled (%d): un-parking it", car, BodyDisabled(car));
            reinterpret_cast<void(__fastcall*)(void*)>(kCarUnpark)(car);
        }
        return;
    }
    car[kCarCrashed] = 0;
    car[kCarAIDriving] = 1;
    ai[0x77D] = 0;
    ai[0x77C] = 0;
    BYTE* body = ReadAt<BYTE*>(car, kCarBody);
    if (body && body[0x17] > 0) reinterpret_cast<void(__thiscall*)(void*, int)>(0x593100)(body, 1);
}

// speed: the car's speed along its heading after the reset (the old behind-the-suspect spawn: 15 m/s; MW's unit/patrol
// placement, IVehicleAI vt+0x58 = 0x422690 -> vehicle vt+0x68(position, direction), passes no speed: 0).
bool g_modReset = false;   // PlaceCar's own Car::Reset (CarResetHook logs only U2's)
bool PlaceCar(BYTE* car, const float pos[4], float hx, float hy, float speed = 15.0f) {
    __try {
        Unhide(car);
        memcpy(car + 0x60, pos, 12);   // the collision section under the new spot decides whether physics is possible there
        reinterpret_cast<void(__fastcall*)(void*)>(kUpdateTrackSection)(car);
        if (!PhysicsAvailable(car)) { Log("spawn: no collision at %.0f %.0f", pos[0], pos[1]); return false; }
        // Car::Reset rebuilds the simulator in the car's current mode: a parked or lane-following car gets physics first
        if (ReadAt<int>(car, kCarSimMode) != SIM_PHYSICS) SetSimMode(car, SIM_PHYSICS);
        short heading = reinterpret_cast<short(__cdecl*)(float, float)>(kHeadingAngle)(hx, hy);
        g_modReset = true;
        reinterpret_cast<void(__thiscall*)(void*, const float*, float, int)>(kCarReset)(car, pos, speed, heading);
        g_modReset = false;
        reinterpret_cast<void(__fastcall*)(void*)>(kUpdateTrackSection)(car);
        BYTE* rb = RigidBody(car);
        if (!rb || !car[kCarPhysicsAllowed]) { Log("spawn: no rigid body for %p (sim mode %d)", car, ReadAt<int>(car, kCarSimMode)); return false; }
        *reinterpret_cast<int*>(car + 0x974) = 0;   // crash timer, cleared as U2's PlaceOnRoad 0x5FBED0 does
        g_placedAt[car] = g_now;
        float initial[3] = {hx * speed, hy * speed, 0};
        float invMass = *reinterpret_cast<float*>(rb + kRbInvMass);
        for (int k = 0; k < 3; ++k) {
            reinterpret_cast<float*>(rb + kRbVelocity)[k] = initial[k];
            reinterpret_cast<float*>(rb + kRbMomentum)[k] = invMass > 1e-6f ? initial[k] / invMass : 0;
            reinterpret_cast<float*>(rb + kRbAngMomentum)[k] = 0;
        }
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) { Log("spawn: exception placing %p", car); return false; }
}

bool SpawnBehindForF8(const CarInfo& ci, int rideType = -1) {
    int goal = roads::Nearest(g_playerPos.x, g_playerPos.y, 250.0f);
    if (goal < 0) { Log("spawn: suspect is off the road network"); return false; }
    int pick[24], n = 0;
    for (int i = 0, count = roads::NodeCount(); i < count && n < 24; ++i) {
        roads::Point p = roads::NodePos(i);
        float dx = p.x - g_playerPos.x, dy = p.y - g_playerPos.y, d = hypotf(dx, dy);
        if (d < 90.0f || d > 170.0f || fabsf(p.z - g_playerPos.z) > 12.0f) continue;
        if ((dx * g_heading.x + dy * g_heading.y) > -0.3f * d) continue;   // behind the suspect (and the camera)
        pick[n++] = i;
    }
    if (!n) { Log("spawn: no road 90-170 m behind the suspect"); return false; }
    std::vector<roads::Point> route;
    int from = pick[int(Rand01() * n) % n];
    if (!roads::FindPath(from, goal, route) || route.size() < 2) { Log("spawn: no route from node %d to %d", from, goal); return false; }
    float hx = route[1].x - route[0].x, hy = route[1].y - route[0].y, hl = hypotf(hx, hy);
    if (hl < 0.1f) return false;
    float pos[4] = {route[0].x, route[0].y, route[0].z + 1.5f, 1.0f};   // drops onto the road: the route height is approximate
    // The new model goes on only now, right before the car is placed: ReRide leaves it in sim mode 0, and a car left
    // there looked parked - ReviveParkedPolice un-parked it again every frame, and U2's AI update crashed on a driver
    // without a goal (0x41E796 from 0x42CD60, play test 7).
    bool rode = rideType >= 0 && carpool::ReRide(ci.car, rideType);
    if (rode) Log("spawn: car %p becomes a %s", ci.car, carpool::CopTypeName(rideType));
    if (!PlaceCar(static_cast<BYTE*>(ci.car), pos, hx / hl, hy / hl)) {
        if (rode) SetSimMode(ci.car, SIM_PHYSICS);   // (lane follower when collision isn't loaded) - never left "parked"
        return false;
    }
    for (int i = 0; i < kMaxCars; ++i) {
        if (g_cars[i].car != ci.car) continue;
        g_cars[i].pos = {pos[0], pos[1], pos[2]};
        g_cars[i].dist = Len2D(g_cars[i].pos - g_playerPos);
        g_cars[i].heading = {hx / hl, hy / hl, 0};
        g_carLastPos[i] = g_cars[i].pos;
    }
    Log("spawn: %s %p placed %.0f m behind the suspect at %.0f %.0f %.1f", ci.model, ci.car,
        hypotf(pos[0] - g_playerPos.x, pos[1] - g_playerPos.y), pos[0], pos[1], pos[2]);
    return true;
}

// ---- MW AICopManager (ctor 0x43C8B0): patrols, the pursuit's new units, unspawning ----
// The car source is U2's police slots (carpool.cpp) instead of MW's vehicle pool: a vehicle MW creates or takes from its
// pool is a police-slot car nobody here uses (re-ridden to the wanted model, carpool::ReRide), and MW's unspawn to the
// pool is U2's traffic hide (kTrafficHide: out of play). U2's traffic also drives police-slot cars around on its
// own; MW has no cop outside AICopManager, so such a car is parked as soon as it is off-screen (0x419E20).

// MW 0x40B0D0 / 0x40B140: the player view's camera position and forward (eViews[1], only while that view is active).
bool CameraPos(Vec3* pos, Vec3* fwd) {
    __try {
        if (!Read<BYTE>(kView1Active)) return false;
        const BYTE* cam = Read<const BYTE*>(kView1Camera);
        if (!cam) return false;
        const float* p = reinterpret_cast<const float*>(cam + 0x40);
        const float* f = reinterpret_cast<const float*>(cam + 0x50);
        *pos = {p[0], p[1], p[2]};
        *fwd = {f[0], f[1], f[2]};
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

// MW 0x419E20: out of the player's view - more than (150 + 400) / 2 m from the camera (2D), or more than 150 m with
// the direction from the camera (normalised, 0x40FE20) at a camera-forward dot in [-0.707, 0.8).
bool OffScreen(const Vec3& p, const Vec3& cam, const Vec3& fwd) {
    float d = hypotf(cam.x - p.x, cam.y - p.y);
    if (!(d > kSpawnMin)) return false;
    if (d > (kSpawnMin + kSpawnMax) * 0.5f) return true;
    Vec3 v = p - cam;
    float l = sqrtf(v.x * v.x + v.y * v.y + v.z * v.z);
    if (l < 1e-4f) return false;
    float dot = (v.x * fwd.x + v.y * fwd.y + v.z * fwd.z) / l;
    return dot < 0.8f && dot >= -0.707f;
}

// MW AIVehicle vt+0x90 (0x408A20, this = IVehicleAI: +0x64 = age, +0x68 = seen once): may this vehicle be unspawned?
bool UnspawnAllowed(MwVehicle& v, bool off) {
    if (!off) v.seenOnce = true;
    if (v.seenOnce && v.age > 8.0f) return true;   // 0x890DBC
    return off && v.age > 10.0f;                   // 0x890BF8
}

// MW 0x419FC0 (spot check, range test on): 2D camera distance in [150, 400] m and no active vehicle within the
// clearance (squared 3D distance: 1600, or 225 / 25 on a road spot). MW's 0x727480 world test (type 0xD) has no U2
// equivalent; patrol spots use the stand-in SpotInWall.
// *why (diagnostic): 1 nearer than kSpawnMin, 2 beyond kSpawnMax, 3 a car within the clearance.
bool SpotClear(const Vec3& p, const Vec3& cam, float clearance, int* why = nullptr) {
    int w = 0;
    if (!why) why = &w;
    float d = hypotf(cam.x - p.x, cam.y - p.y);
    if (d < kSpawnMin || d > kSpawnMax) { *why = d < kSpawnMin ? 1 : 2; return false; }
    auto tooClose = [&](const Vec3& q) { Vec3 v = q - p; return v.x * v.x + v.y * v.y + v.z * v.z < clearance * clearance; };
    *why = 3;
    if (g_playerCar && tooClose(g_playerPos)) return false;
    for (const auto& c : g_cars) if (c.car && c.inWorld && tooClose(c.pos)) return false;
    *why = 0;
    return true;
}

bool Managed(void* car) {
    if (arrest::OwnsCar(car)) return true;
    if (IsPatrol(car) || IsWreck(car) || IsRoadblockCar(car) || IsSupportReserved(car)) return true;
    for (const auto* list : {&g_cops, &g_fleeingCops, &g_stopShort}) for (const auto& c : *list) if (c.car == car) return true;
    return false;
}

// MW AICopManager +0x94: active cop vehicles (units, fleeing units, patrols, wrecks not yet unspawned, roadblock cars:
// 0x43DD30 counts each car it places).
int ActiveCopVehicles() { return int(g_cops.size() + g_fleeingCops.size() + g_stopShort.size() + g_patrols.size() + g_wrecks.size()) + RoadblockCars(); }

// MW ICopMgr vt+0x14 (0x426C10): a cop needs a vehicle - pursuits allowed and a pursuit whose next unit is due
// (0x42BA50) while active cop vehicles (+0x94) are under +0x98 (8), or a roadblock is waiting (+0x1C); set by the
// spawn step (UpdatePursuit). The pursuit's vt+0x54 is ShouldEnd (nfsmw AICopManager::IsCopRequestPending: target gone,
// evade level >= 1, evaded, busted with no units: the mod ends its pursuit at those points) and vt+0x70
// PendingRoadBlockRequest (g_rbPending). Not ported: the +0x68 request (helicopter: the mod has none).
bool CopsNeedVehicle() { return g_now - g_copsNeedAt < 0.5; }
double g_patrolNeedsCarAt = -100;   // SpawnPatrol found no pool car
bool PatrolNeedsCar() { return g_now - g_patrolNeedsCarAt < 0.5 || (g_test.active && g_now < g_test.poolRequestUntil); }

// Pool cars free right now: hidden or frozen cop-model cars and lent traffic cars nobody manages.
int SparePoolCars() {
    int n = 0;
    for (const auto& c : g_cars) {
        if (!c.car || Managed(c.car) || c.car == g_playerCar || !(c.copModel || g_lentTraffic.count(c.car))) continue;
        if (!c.inWorld || ReadAt<int>(c.car, kCarSimMode) == SIM_FROZEN) ++n;
    }
    return n;
}

// MW 0x41ECD0 (the pool's vehicle of that name, else a new one) on U2's police slots plus the traffic cars lent to the
// pool (RespawnCheckHook): a free car, the wanted model first; one that U2's traffic drives in view is not taken.
// *ride = the type to re-ride it to (-1: none).
// skip: cars already picked for the same request (a roadblock takes several at once).
// P11 (MW AITrafficManager::OnQueryVehicleCache, AITM 218): while MW's traffic manager runs, the cop manager may also
// take any traffic car that isn't active (U2: hidden); an active one is the traffic manager's (VCR_WANT). Such a car is
// recorded as lent (g_lentTraffic) so it gets its traffic model back later (UpdateLentTraffic).
bool TrafficManagerOn();
bool TrafficHidden(void* car);
CarInfo* PoolVehicle(int type, const Vec3& cam, const Vec3& fwd, int* ride, const std::vector<void*>* skip = nullptr) {
    CarInfo* best = nullptr;
    bool bestSame = false;
    const bool shared = TrafficManagerOn();
    for (auto& c : g_cars) {
        if (!c.car || Managed(c.car) || c.car == g_playerCar) continue;
        if (skip && std::find(skip->begin(), skip->end(), c.car) != skip->end()) continue;
        const bool inactiveTraffic = shared && type >= 0 && c.cls == 3 && c.driverType == DRIVER_TRAFFIC && TrafficHidden(c.car);
        if (!c.copModel && !inactiveTraffic && (type < 0 || !g_lentTraffic.count(c.car))) continue;
        bool out = !c.inWorld || ReadAt<int>(c.car, kCarSimMode) == SIM_FROZEN;
        if (!out && !OffScreen(c.pos, cam, fwd)) continue;
        bool same = type < 0 || ReadTypeIndex(c.car, g_typePtrOffset, g_typeOffset) == type;
        if (!best || (same && !bestSame)) { best = &c; bestSame = same; }
    }
    *ride = best && !bestSame ? type : -1;
    if (best && shared && !best->copModel && !g_lentTraffic.count(best->car)) {
        g_lentTraffic[best->car] = ReadTypeIndex(best->car, g_typePtrOffset, g_typeOffset);
        Log("pool: inactive traffic car %p (type %d) taken by the cop manager", best->car, g_lentTraffic[best->car]);
    }
    return best;
}

// Puts a pool car on a spot (U2 adaptation of MW's AI vt+0x58 placement): out of the parked state first (U2's
// un-park 0x5F6D50: driver by class, body enabled), the new model right before placing (see SpawnBehindForF8), then
// PlaceCar (U2's Car::Reset; fails where no collision is loaded, U2 freezes cars beyond ~300 m: retried next frame).
bool SpotInWall(const Vec3& p, float hx, float hy);
int SpotNotOnRoad(const Vec3& p);
bool PutInPlay(CarInfo& ci, int ride, const Vec3& p, float hx, float hy, float speed = 0.0f) {
    bool rode = ride >= 0 && carpool::ReRide(ci.car, ride);
    if (rode) Log("spawn: car %p becomes a %s", ci.car, carpool::CopTypeName(ride));
    float pos[4] = {p.x, p.y, p.z + 1.5f, 1.0f};   // drops onto the road: the road height is approximate
    if (!PlaceCar(static_cast<BYTE*>(ci.car), pos, hx, hy, speed)) {   // at rest (MW 0x422690) unless given; PlaceCar un-hides it first
        // back to U2's hidden state (sim mode 0 with the hide's flags), not a frozen car with its driver on
        HideCar(ci.car);
        return false;
    }
    static_cast<BYTE*>(ci.car)[kCarAIDriving] = 1;
    for (int i = 0; i < kMaxCars; ++i) {
        if (g_cars[i].car != ci.car) continue;
        g_cars[i].pos = {pos[0], pos[1], pos[2]};
        g_cars[i].dist = Len2D(g_cars[i].pos - g_playerPos);
        g_cars[i].heading = {hx, hy, 0};
        g_cars[i].inWorld = true;
        g_cars[i].usable = CarAI(ci.car) != nullptr;
        g_cars[i].driverType = CarDriverType(ci.car);
        g_carLastPos[i] = g_cars[i].pos;
        g_carWasInWorld[i] = true;
    }
    g_mwVehicles[ci.car] = MwVehicle{};   // 0x414CE0: age and seen flag reset
    return true;
}

// MW 0x430E60 (free roam): the unit's spot. P = the suspect's predicted road point (vt+0xA8 = 0x442AF0,
// UpdateRaceTarget); d = suspect - P turned by +-1/6 x 2pi = +-60 deg (0x4050A0, sign 50 %); a navigator at P facing
// d is advanced |suspect - P| (0x7862D0 + 0x77BBA0, NavWalk), turned round (0x77BAC0) once its spot passes 0x419FC0
// (40 m clear); the car goes where the unit's navigator, copied from it, is (0x422690). Else (or with
// no road): suspect + 200 m x its velocity direction (its road direction when slower than 1 m/s, 0x41CE30) + a random point in a 190 m disc (0x406340: radius sqrt(rand), angle rand x 2pi),
// navigator there facing that direction, same check. Not ported: search mode (PS_COOL_DOWN, nfsmw
// SpawnPursuitIVehicle: GetSpawnLocation 0x42FA40, MW's spawn zones, B27) and race mode
// (0x41EED0, 0x1960 == 1), and the navigator's branch preference flags.
bool PatrolSpot(const Vec3& cam, std::shared_ptr<wroad::Nav>& nav, Vec3& p, float& hx, float& hy, int& seg, int& lane);
bool SpawnUnit(int roster) {
    Vec3 cam, fwd;
    if (!CameraPos(&cam, &fwd) || !roads::Loaded()) return false;
    const mw::CopType& kind = H().cops[roster];
    const int type = carpool::CopTypeByName(kind.vehicle);
    static double lastWaitLog = -100;
    if (type >= 0 && !carpool::ModelReady(type)) {   // MW creates the vehicle at once; U2 streams the model first
        carpool::RequestModel(type);
        if (g_now - lastWaitLog > 5.0) { lastWaitLog = g_now; Log("spawn: %s still streaming in", kind.vehicle); }
        return false;
    }
    int ride = -1;
    CarInfo* ci = PoolVehicle(type, cam, fwd, &ride);
    static double lastNoCarLog = -100;
    if (!ci) {
        if (g_now - lastNoCarLog > 10.0) { lastNoCarLog = g_now; Log("spawn: no free police car for a %s", kind.vehicle); }
        return false;
    }
    Vec3 spot{};
    float hx = 0, hy = 0;
    const char* how = nullptr;
    std::shared_ptr<wroad::Nav> unitNav;
    // diagnostic (fix 3, overpass spawns): why the main branch failed since the last spawn: no target, no walk, spot
    // nearer than 150 m / beyond 400 m from the camera, car within 40 m
    static int s_mainFail[5] = {};
    static float s_lastLen = 0;
    int why = 0;
    // P10, 0x430E60 with the pursuit in search mode (IPursuit vt+0x114 == 2): the unit is placed at a patrol spot
    // (0x42FA40) and put there through vt+0x54 with that navigator; no spot -> no spawn this time.
    if (g_eng.state == 2) {
        int seg, lane;
        if (!PatrolSpot(cam, unitNav, spot, hx, hy, seg, lane)) return false;
        how = "search";
    }
    if (!how && !g_raceTargetOk) s_mainFail[0]++;
    if (!how && g_raceTargetOk) {
        Vec3 P = g_raceTarget, d = g_playerPos - P;
        float len = sqrtf(d.x * d.x + d.y * d.y + d.z * d.z);
        float a = (Rand16() * (1.0f / 65536.0f) > 0.5f ? -1.0f : 1.0f) / 6.0f * 6.2831855f;
        float c = cosf(a), s = sinf(a), rx = c * d.x - s * d.y, ry = s * d.x + c * d.y, rl = hypotf(rx, ry);
        wroad::Nav walk;
        s_lastLen = len;
        if (!(rl > 1e-3f && NavWalk(P, {rx / rl, ry / rl, 0.0f}, len, walk))) s_mainFail[1]++;
        else {
            spot = FromMW(walk.pos);
            if (!SpotClear(spot, cam, 40.0f, &why)) s_mainFail[1 + why]++;
            else {
                how = "main";
                walk.Flip();   // 0x431183: the unit faces back along the walk
                unitNav = NewUnitNav(ci->car);
                unitNav->CopyFrom(walk, false);
            }
        }
    }
    if (!how) {
        Vec3 dir{g_vel.x, g_vel.y, 0};
        float sp = Len2D(dir);
        if (sp >= 1.0f) dir = dir * (1.0f / sp);
        else dir = g_suspectRoadDir;
        float r = sqrtf(Rand16() * (1.0f / 65536.0f)) * 190.0f, ang = Rand16() * (1.0f / 65536.0f) * 6.2831855f;
        Vec3 q{g_playerPos.x + dir.x * 200.0f + sinf(ang) * r, g_playerPos.y + dir.y * 200.0f + cosf(ang) * r, g_playerPos.z};
        wroad::Nav walk;
        if (NavWalk(q, dir, 0.0f, walk)) {
            spot = FromMW(walk.pos);
            // U2 stand-in for MW's spot test 0x727480(pos, 0xD) (fix 3: no zone data in U2): a fallback spot more than
            // 3 m above or below the suspect (an overpass or the road under one) is refused. User 2026-11-15 after live31
            // (a unit placed on the highway 3.9 m above): MW's map has no highways over normal roads, so 10 m -> 3 m.
            if (fabsf(spot.z - g_playerPos.z) <= 3.0f && SpotClear(spot, cam, 40.0f)) {
                how = "fallback";
                unitNav = NewUnitNav(ci->car);
                unitNav->CopyFrom(walk, false);
            }
        }
    }
    if (!how) return false;
    // 0x422690 (IVehicleAI vt+0x58): the unit's navigator copies the spawn navigator (0x777660; with its path buffer the
    // lane offset is clamped into the road, 0x76F4A0) and the car is put at its position facing its direction
    spot = FromMW(unitNav->pos);
    {
        Vec3 f = FromMW(unitNav->fwd);
        float l = hypotf(f.x, f.y);
        if (l > 1e-4f) { hx = f.x / l; hy = f.y / l; }
    }
    // B65 (live15: units spawned inside walls): MW's 0x419FC0 world test 0x727480(pos, 0xD) applies to every unit spot;
    // its U2 stand-in (SpotInWall, ceiling part of SpotNotOnRoad) only ran in PatrolSpot, so main / fallback units skipped it
    if (SpotInWall(spot, hx, hy) || SpotNotOnRoad(spot) == 2) {
        static double lastWallLog = 0;
        if (g_now - lastWallLog > 5.0) { lastWallLog = g_now; Log("spawn: %s unit spot refused (%s): in a wall / under a ceiling at %.0f %.0f %.0f", kind.vehicle, how, spot.x, spot.y, spot.z); }
        return false;
    }
    if (!PutInPlay(*ci, ride, spot, hx, hy)) return false;
    g_spawnNavs[ci->car] = unitNav;
    // B97 check: the unit's facing against the suspect's travel and against the line to the suspect (deg; 0 = same way)
    const Vec3 sdir = Len2D(g_vel) >= 1.0f ? Vec3{g_vel.x, g_vel.y, 0} * (1.0f / Len2D(g_vel)) : g_suspectRoadDir;
    const Vec3 toS{g_playerPos.x - spot.x, g_playerPos.y - spot.y, 0};
    const float toSl = Len2D(toS);
    const float aTravel = acosf(std::max(-1.0f, std::min(1.0f, hx * sdir.x + hy * sdir.y))) * 57.29578f;
    const float aToS = toSl > 1e-3f ? acosf(std::max(-1.0f, std::min(1.0f, (hx * toS.x + hy * toS.y) / toSl))) * 57.29578f : 0.0f;
    const float ahead = sdir.x * -toS.x + sdir.y * -toS.y;
    Log("spawn: %s unit (%s) %p at %.0f %.0f %.1f, %.0f m from the camera, %.0f m from the suspect, timer %.1f, allowance %d;"
        " B97 facing %.0f deg from the suspect's travel, %.0f deg from the line to it, %.0f m ahead along its travel",
        kind.vehicle, how, ci->car, spot.x, spot.y, spot.z, hypotf(spot.x - cam.x, spot.y - cam.y),
        hypotf(spot.x - g_playerPos.x, spot.y - g_playerPos.y), g_spawnTimer, g_allowanceTotal, aTravel, aToS, ahead);
    Log("spawn: main branch fails since the last spawn: no target %d, no walk %d, < 150 m %d, > 400 m %d, car near %d"
        " (walk %.0f m); spot dz %.1f m from the suspect", s_mainFail[0], s_mainFail[1], s_mainFail[2], s_mainFail[3],
        s_mainFail[4], s_lastLen, spot.z - g_playerPos.z);
    for (int& f : s_mainFail) f = 0;
    Recruit(*ci, true, roster);
    return true;
}

// ---- NF6: MW roadblocks (stage 1: the cars; sawhorse and spike-belt pieces aren't placed yet) ----

// Test option -rbtest (hidden tests only): every roadblock roll passes and MinimumSupportDelay is skipped, so a short
// run gets roadblocks; logged with each request. Normal play never sets it.
bool RoadblockTest() { static const bool on = bgtest::On() && strstr(GetCommandLineA(), "-rbtest"); return on; }
// -spiketest (hidden tests only, NF6): every roadblock takes the spike-belt layouts. Normal play never sets it.
bool SpikeTest() { static const bool on = bgtest::On() && strstr(GetCommandLineA(), "-spiketest"); return on; }

bool PursuitHasRoadblock() {   // IPursuit vt+0x3C (0x433980): +0x84
    for (const auto& rb : g_roadblocks) if (rb.ofPursuit) return true;
    return false;
}

// MW IPursuit vt+0x84 (0x4194B0): does the pursuit want a roadblock? 0 while +0xE8 / +0xE9 (not mapped), while it has
// one (+0x84), while the timer +0xC8 is >= 0, or before the support level's MinimumSupportDelay (0x418EE0 ->
// 0x4036E0) has passed in pursuit time (+0xB4). Else the timer restarts at bRandom(4.0) + 8 s (0x890DBC) and the
// answer is the previous roll's (+0x190 set: 4, else 0); then, with the suspect in sight (vt+0x28: +0x114 == 1), the
// chance is RoadblockProbability (pursuitlevels +0x5C) and bRandom(100.0) < chance sets +0x190 for the next call.
// Not in sight: the chance is SearchModeRoadblockChance (+0x68) / SearchModeRoadblockRadius (+0xC0) x (radius - the
// suspect's distance from the last-seen point IPursuit +0x118 = AIPursuit +0x158, written by 0x443BA0 while a unit has
// seen it within 7 s: g_lastSeenPos).
int RoadblockRequest() {
    if (PursuitHasRoadblock() || g_rbTimer >= 0.0f) return 0;
    const float time = g_pursuitTime;   // mTotalPursuitTime (nfsmw AIPursuit.cpp:2473 / 2550)
    if (H().support.minimumDelay > time && !RoadblockTest()) return 0;
    g_rbTimer = Rand01() * 4.0f + 8.0f;
    const int answer = g_rbRolled ? 4 : 0;
    float chance = H().roadblockProbability;
    if (g_sinceSeen >= kLoseSightTime) {   // vt+0x28 (+0x154) clear
        const mw::HeatLevel& h = H();
        const Vec3 d = g_lastSeenPos - g_playerPos;
        const float radius = h.searchModeRoadblockRadius;
        chance = radius > 0.0f ? h.searchModeRoadblockChance / radius * (radius - sqrtf(d.x * d.x + d.y * d.y + d.z * d.z)) : 0.0f;
    }
    if (RoadblockTest()) chance = 100.0f;
    g_rbRolled = Rand01() * 100.0f < chance;
    Log("roadblock roll: %s (chance %.0f%%%s), answer %d, next roll in %.1f s, pursuit time %.0f s", g_rbRolled ? "passed" : "failed",
        chance, RoadblockTest() ? ", -rbtest" : "", answer, g_rbTimer, time);
    return answer;
}

// MW 0x4063D0: the layout for a road width (+1 m) and the cars at hand - from the spike-belt table (0x8EBC68) or the
// other (0x8EB5E8), the one whose width is closest under it (0 < difference) needing no more cars than there are.
const mw::RoadblockSetup* PickRoadblockSetup(float width, int cars, bool spikes) {
    const mw::RoadblockSetup* best = nullptr;
    float bestDiff = 3.4028235e38f;   // 0x890CD8
    auto scan = [&](const mw::RoadblockSetup* t, int n) {
        for (int i = 0; i < n && t[i].width > 0.1f; ++i) {   // list end: width <= 0.1 (0x890CD4)
            const float d = width - t[i].width;
            if (d > 0.0f && t[i].cars <= cars && d < bestDiff) { best = &t[i]; bestDiff = d; }
        }
    };
    if (spikes) scan(mw::kRoadblocksSpikes, int(std::size(mw::kRoadblocksSpikes)));
    else scan(mw::kRoadblocks, int(std::size(mw::kRoadblocks)));
    return best;
}

// The suspect's facing, MW target record +0x20 (0x43DD30, 0x41EED0 and 0x4131C0 read it as a direction): the player
// body's forward row (+0x70), else the mod's heading.
Vec3 SuspectFacing() {
    if (BYTE* pb = g_playerCar ? ReadAt<BYTE*>(g_playerCar, kCarBody) : nullptr) {
        const float* r = reinterpret_cast<const float*>(pb + 0x70);
        return {r[0], r[1], r[2]};
    }
    return {g_heading.x, g_heading.y, 0.0f};
}

// MW 0x43DD30, regular roadblock (heavy = nullptr) or HEAVY_ROADBLOCK (NF8: the support request's SUVs, param 4): a
// navigator on the suspect's road (0x7862D0 at its position (+0x10) facing its +0x20, lateral offset kept; mode 0, type 2,
// path buffer on) is advanced 250 m
// with no wanted direction (0x77BBA0). Its segment must be no connector (flags bit 0), not flag bit 1, at least 40 m
// long, and its heading node's lane profile (0x765410) must have lanes. Road width w = |left - right drivable edge|
// (nav +0xA4 / +0xB0, 0x4100A0); cars wanted = {2,2,3,3,4,4,5}[min(6, (int)((w + 1) x 0.25))] + 1. Each comes from the
// pool (0x426610: the roster pick 0x419AE0, none -> copmidsize) - for HEAVY_ROADBLOCK the request's cars instead - then
// topped up with far cop cars (0x410E70); fewer than wanted - 1 -> no roadblock this time.
// Spike-belt table when bRandom x 100 / 65536 < RoadblockSpikeChance (never in search mode, vt+0x114 == 2). Layout
// 0x4063D0(w + 1, cars). Centre = the road edge nearer the suspect + (far - near) x (layout width / w) / 2; piece
// offsets (x x clamp((w + 1) / layout width, 1, 1.14), 0, z) through the matrix of the nav's direction (0x6F1220: right
// = up x forward), the piece facing that direction turned by angle x 2pi in the ground plane; cars in order go there
// (vehicle vt+0x5C). The roadblock gets the centre and the nav's direction and becomes the pursuit's (vt+0x80).
// Every car counts as an active cop vehicle (+0x94). U2 adaptations: the cars are pool cars put in play at rest
// (PutInPlay); MW's AIGoalStaticRoadBlock is UpdateRoadblocks' brake hold. NF6 stage 2/3: sawhorses (type 2,
// XO_Sawhorse_1b_00 / smackable sawhorse) and spike belts (type 3, XO_SpikeBelt_1b_DW_00 / spikestrip) go to rbprops at
// the piece position facing D (MW: 0x6816A0, the ground ray 0x789870 for the normal, matrix 0x6F1220, IRoadBlock vt+8
// AddSmackable with the spike flag, IPursuit vt+0x100 NotifySpikeStripDeployed, prop vt+8 Place; a spike belt sends
// MReqRoadBlock "Position" with its offset x). Missing cars from out of view (0x410E70): below. Not ported: the
// "Created" message (no speech subscriber, as the support's, DispatchSupport) and the helicopter argument. P12: NotifySpikeStripDeployed per prop, NotifyRoadblockDeployed at the end.
bool BuildRoadblock(SupportRequest* heavy = nullptr) {
    Vec3 cam, camFwd;
    if (!wroad::Loaded() || !CameraPos(&cam, &camFwd)) return false;
    static double lastFailLog = -100;
    auto fail = [&](const char* why) {
        if (g_now - lastFailLog > 5.0) { lastFailLog = g_now; Log("roadblock: not built: %s", why); }
        return false;
    };
    wroad::Nav nav;
    nav.EnableBuffer(true);   // 0x76E2D0(1)
    nav.mode = 0;             // 0x7658A0(0)
    nav.navType = 2;
    float P[3], V[3];
    ToMWv(g_playerPos.x, g_playerPos.y, g_playerPos.z, P);
    const Vec3 facing = SuspectFacing();
    ToMWv(facing.x, facing.y, facing.z, V);
    if (!nav.PlaceAt(P, V, false, 0.0f)) return fail("suspect off the road network");
    const float none[3] = {0, 0, 0};   // 0x8A2FB4
    nav.Advance(250.0f, none, 0.0f);
    if (nav.seg < 0 || nav.seg >= short(wroad::g_segs.size())) return fail("no segment 250 m ahead");
    const wroad::Segment& seg = wroad::Seg(nav.seg);
    if ((seg.flags & 2) || (seg.flags & 1)) return fail("connector or flagged segment 250 m ahead");
    if (wroad::SegLength(seg) < 40.0f) return fail("segment 250 m ahead shorter than 40 m");
    if (!wroad::ProfileOf(wroad::NodeAt(seg.node[nav.dir & 1])).count) return fail("no lanes 250 m ahead");
    const float* L = nav.posL;
    const float* R = nav.posR;
    const float width = sqrtf((L[0] - R[0]) * (L[0] - R[0]) + (L[1] - R[1]) * (L[1] - R[1]) + (L[2] - R[2]) * (L[2] - R[2]));
    if (width < 0.01f) return fail("no road width");
    const float widthPlus = width + 1.0f;   // 0x89096C
    static const int kCarsByWidth[7] = {2, 2, 3, 3, 4, 4, 5};
    const int wanted = kCarsByWidth[std::min(6, int(widthPlus * 0.25f))] + 1;   // 0x8910F0, ftol 0x7C4B80
    std::vector<void*> cars;
    std::vector<int> rides;
    std::vector<CarInfo*> infos;
    if (heavy) {
        for (size_t k = 0; k < heavy->cars.size(); ++k) {
            CarInfo* ci = nullptr;
            for (auto& c : g_cars) if (c.car == heavy->cars[k]) ci = &c;
            if (!ci) continue;
            cars.push_back(ci->car);
            rides.push_back(ReadTypeIndex(ci->car, g_typePtrOffset, g_typeOffset) == heavy->types[k] ? -1 : heavy->types[k]);
            infos.push_back(ci);
        }
    } else g_rbCarsWanted = wanted;
    for (int k = 0; !heavy && k < wanted; ++k) {
        const mw::CopType* kind = PickPatrolType();
        const int type = carpool::CopTypeByName(kind ? kind->vehicle : "copmidsize");
        if (type >= 0 && !carpool::ModelReady(type)) { carpool::RequestModel(type); continue; }
        int ride = -1;
        CarInfo* ci = PoolVehicle(type, cam, camFwd, &ride, &cars);
        if (!ci) continue;
        cars.push_back(ci->car);
        rides.push_back(ride);
        infos.push_back(ci);
    }
    // MW CreateRoadBlock (nfsmw AICopManager.cpp :1179): the cars still missing come from the active cop vehicles,
    // GetActiveCopVehicleFromOutOfView (0x410E70): class CAR, off screen for over 5 s (GetOffscreenTime), the farthest from
    // the view beyond 100 m (DistanceToView), removed from its pursuit (RemoveActiveCopVehicle: IPursuit::RemoveVehicle,
    // LeavePursuit) or roadblock and unspawned. It keeps its model and damage (ResetVehicleToRoadPos). Not ported: the
    // MUnspawnCop(5) SoundAI message.
    const size_t fromPool = cars.size();
    for (int k = int(cars.size()); k < wanted; ++k) {
        void* best = nullptr;
        float bestScore = 0.0f;
        auto consider = [&](void* car) {
            const CarInfo* ci = InfoFor(car);
            auto it = g_copOffscreen.find(car);
            if (!ci || !ci->inWorld || it == g_copOffscreen.end() || it->second <= 5.0f) return;
            const float score = Len(ci->pos - cam);
            if (score > bestScore && score > 100.0f) { bestScore = score; best = car; }
        };
        for (const auto& c : g_cops) if (!c.dropWhy && !c.support) consider(c.car);
        for (void* car : g_patrols) consider(car);
        for (const auto& r : g_roadblocks) for (void* car : r.cars) consider(car);
        if (!best) {
            float maxOff = 0.0f;
            for (const auto& [car, t] : g_copOffscreen) maxOff = std::max(maxOff, t);
            Log("roadblock: no cop car out of view for 0x410E70 (%d tracked, longest off screen %.1f s)", int(g_copOffscreen.size()), maxOff);
            break;
        }
        const char* from = "patrol";
        for (size_t i = 0; i < g_cops.size(); ++i)
            if (g_cops[i].car == best) {
                LeavePursuit(g_cops[i]);
                Release(g_cops[i], true);
                g_testCops.erase(best);
                g_cops.erase(g_cops.begin() + i);
                from = "unit";
                break;
            }
        g_patrols.erase(std::remove(g_patrols.begin(), g_patrols.end(), best), g_patrols.end());
        for (auto& r : g_roadblocks) {
            const size_t before = r.cars.size();
            r.cars.erase(std::remove(r.cars.begin(), r.cars.end(), best), r.cars.end());
            if (r.cars.size() != before) from = "roadblock car";
        }
        g_copOffscreen.erase(best);
        CarInfo* ci = nullptr;
        for (auto& c : g_cars) if (c.car == best) ci = &c;
        if (!ci) break;
        Log("roadblock: %s %p taken from out of view (%.0f m from the camera, 0x410E70)", from, best, bestScore);
        cars.push_back(best);
        rides.push_back(-1);
        infos.push_back(ci);
    }
    if (int(cars.size()) < wanted - 1) {
        char why[64]; sprintf_s(why, "%d of %d pool cars free", int(cars.size()), wanted);
        return fail(why);
    }
    bool spikes = Rand16() * 100.0f * (1.0f / 65536.0f) < H().roadblockSpikeChance;   // 0x890FC8, 0x890980
    if (g_eng.state == 2) spikes = false;
    if (SpikeTest()) spikes = true;
    const mw::RoadblockSetup* setup = PickRoadblockSetup(widthPlus, int(cars.size()), spikes);
    if (!setup) return fail("no layout for the width");
    // centre: from the edge nearer the suspect
    auto d2 = [&](const float* e) { return (e[0] - P[0]) * (e[0] - P[0]) + (e[1] - P[1]) * (e[1] - P[1]) + (e[2] - P[2]) * (e[2] - P[2]); };
    const float* nearE = d2(L) <= d2(R) ? L : R;
    const float* farE = nearE == L ? R : L;
    const float sc = setup->width / width * 0.5f;   // 0x890634
    const float C[3] = {nearE[0] + (farE[0] - nearE[0]) * sc, nearE[1] + (farE[1] - nearE[1]) * sc, nearE[2] + (farE[2] - nearE[2]) * sc};
    float xs = widthPlus / setup->width;
    if (!(xs > 1.0f)) xs = 1.0f;
    else if (xs > 1.14f) xs = 1.14f;   // 0x892ED8
    // 0x6F1220(forward, up = (0, 1, 0)): rows right = up x f, up' = f x right, f (normalised)
    const float* F = nav.fwd;
    const float fl = sqrtf(F[0] * F[0] + F[1] * F[1] + F[2] * F[2]);
    if (fl < 1e-4f) return fail("no road direction");
    const float f[3] = {F[0] / fl, F[1] / fl, F[2] / fl};
    float right[3] = {f[2], 0.0f, -f[0]};   // (0,1,0) x f
    const float rl = sqrtf(right[0] * right[0] + right[2] * right[2]);
    if (rl < 1e-4f) return fail("vertical road direction");
    right[0] /= rl; right[2] /= rl;
    RoadBlock rb;
    rb.pos = FromMW(C);
    rb.fwd = FromMW(f);
    rb.id = ++g_rbSerial;
    size_t next = 0;
    int props = 0;
    for (const auto& piece : setup->pieces) {
        if (piece.type == mw::RB_NONE) break;
        const float x = piece.x * xs, z = piece.z;
        const float W[3] = {C[0] + right[0] * x + f[0] * z, C[1] + right[1] * x + f[1] * z, C[2] + right[2] * x + f[2] * z};
        const float a = piece.angle * 6.2831855f, s = sinf(a), c = cosf(a);   // 0x890510
        const float D[3] = {F[0] * c - F[2] * s, F[1], F[2] * c + F[0] * s};
        if (piece.type == mw::RB_SAWHORSE || piece.type == mw::RB_SPIKES) {   // NF6 stage 2/3
            rbprops::Place(rb.id, piece.type, FromMW(W), FromMW(D));
            ++g_cts.smackables;   // P12: IPursuit vt+0x100 NotifySpikeStripDeployed (every smackable, as CreateRoadBlock)
            // MReqRoadBlock(int(mOffsetX)).Send("Position") for a spike belt (ftol 0x7C4B80: towards zero)
            if (piece.type == mw::RB_SPIKES) nativespeech::RoadblockPosition(int(piece.x));
            ++props;
            continue;
        }
        if (piece.type != mw::RB_CAR) continue;
        if (next >= cars.size()) break;
        const size_t k = next++;
        const Vec3 pos = FromMW(W), dir = FromMW(D);
        const float hl = hypotf(dir.x, dir.y);
        if (hl < 1e-4f || !PutInPlay(*infos[k], rides[k], pos, dir.x / hl, dir.y / hl)) {
            Log("roadblock: car %p not placed at %.0f %.0f %.1f", cars[k], pos.x, pos.y, pos.z);
            continue;
        }
        if (k < fromPool) copdamage::Reset(cars[k]);   // B28/NF1: a pool car is a new MW vehicle (ResetDamage)
        rb.cars.push_back(cars[k]);
    }
    if (heavy) { heavy->cars.clear(); heavy->types.clear(); }   // (unplaced ones go back to the pool)
    g_roadblocks.push_back(rb);
    ++g_cts.roadblocks;   // P12: ipursuit->NotifyRoadblockDeployed() (end of CreateRoadBlock)
    const RoadBlock& made = g_roadblocks.back();
    Log("roadblock%s: built %.0f m ahead at %.0f %.0f %.1f, road %.1f m wide (seg %d), layout %s %d (width %.1f, x scale %.2f),"
        " %d of %d cars placed (%d wanted), %d props (%d spike belts), %.0f m from the camera",
        heavy ? " (HEAVY_ROADBLOCK)" : "", Len2D(made.pos - g_playerPos), made.pos.x, made.pos.y, made.pos.z, width, int(nav.seg), spikes ? "spikes" : "plain",
        int(setup - (spikes ? mw::kRoadblocksSpikes : mw::kRoadblocks)), setup->width, xs, int(made.cars.size()), setup->cars,
        wanted, props, rbprops::SpikeBelts(made.id), Len2D(made.pos - cam));
    return true;
}

// P9: the state MW's speech controller (0x993CC8) reads, for its director (nativespeech): pursuit running (+0x138),
// heat (+0x104), suspect speed in mph (+0x108), the pursuit's roadblock (0x704E00: distance, spike belts placed =
// IRoadBlock +0x32: none yet, NF6 stage 3) and the AI vehicles it follows: the pursuit units (in pursuit = not fleeing,
// vehicle vt+0x88; sight = AIVehicle +0xA6) and the pursuit roadblock's cars (sight: the pursuit sight test CanSee,
// IPursuitAI vt+0x7C with the level's LOS ranges, standing in for cop iface vt+0x74 <= 0). Strategy flow: search mode
// (+0x138 0x29A), the pursuit's time (+0x140 from +0x228), IPursuit vt+0x68 formation type (g_formation), vt+0x30
// collapse, vt+0x58 goal phase, vt+0x1C evade meter, vt+0x120 backup timer; per unit its MW vehicle (class mask), its
// IPursuitAI slot flags / offset (0x707BF0) and whether it is ahead of the suspect (0x720DC0).
float MwPursuitMeter();
// P9: a unit's contact with the player for MW's collision callback 0x71B990. U2 stand-ins (no contact event; as
// CarCapsule): bodies = the body rows +0x70 (forward) / +0x80 (side), car +0x60, half extents = CarTypeInfo +0x224 / 2;
// velocities of the frame before the impact; closing = both closing speeds along the line between the cars.
bool SpeechBody(void* car, float pos[3], float fwd[3], float side[3], float half[2]) {
    __try {
        BYTE* c = static_cast<BYTE*>(car);
        BYTE* ride = *reinterpret_cast<BYTE**>(c + 0x10);
        BYTE* body = *reinterpret_cast<BYTE**>(c + kCarBody);
        BYTE* types = Read<BYTE*>(kCarTypeTable);
        if (!ride || !body || !types) return false;
        const int t = *reinterpret_cast<int*>(ride);
        if (t < 0 || t >= 64) return false;
        const float* size = reinterpret_cast<const float*>(types + t * kCarTypeStride + 0x224);
        for (int i = 0; i < 3; ++i) {
            pos[i] = reinterpret_cast<const float*>(c + 0x60)[i];
            fwd[i] = reinterpret_cast<const float*>(body + 0x70)[i];
            side[i] = reinterpret_cast<const float*>(body + 0x80)[i];
        }
        half[0] = size[1] * 0.5f;   // width
        half[1] = size[0] * 0.5f;   // length
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
void SpeechContact(const CarInfo& unit, const Vec3& playerPos, const Vec3& playerVel, float closing) {
    if (!g_cfg.chatter || !nativespeech::Ready()) return;
    nativespeech::Contact ct{};
    ct.unit = unit.car;
    if (!SpeechBody(unit.car, ct.unitPos, ct.unitFwd, ct.unitSide, ct.unitHalf)) return;
    if (!SpeechBody(game::PlayerCar(), ct.suspectPos, ct.suspectFwd, ct.suspectSide, ct.suspectHalf)) return;
    const Vec3 uv = unit.prevVel;
    ct.unitVel[0] = uv.x; ct.unitVel[1] = uv.y; ct.unitVel[2] = uv.z;
    ct.suspectVel[0] = playerVel.x; ct.suspectVel[1] = playerVel.y; ct.suspectVel[2] = playerVel.z;
    (void)playerPos;
    ct.closing = closing;
    ct.roadblockCar = IsRoadblockCar(unit.car);
    nativespeech::UnitContact(ct);
}
// P9 car description words of the player's car (MW: the controller's pvehicle +0x170 VerbalType and 0x71D080's
// customisation record +0x230 from SoundAI::GetCustomized 0x7012E0). U2: RideInfo = [car+0x10] (0x601110: car type at +0,
// parts at +0x590 + slot * 4, RideInfo::GetPart 0x6102F0); slots from NFSU2Unlimiter's CarSlotID.h: BASE_PAINT 63,
// VINYL_LAYER0 64, DECAL_LEFT_DOOR / RIGHT_DOOR / LEFT_QUARTER / RIGHT_QUARTER 55..58, DECAL_LEFT_DOOR_TEX6 / TEX7 127 /
// 128, DECAL_RIGHT_DOOR_TEX6 / TEX7 135 / 136 (MW 0x4C, 0x4D, 0x48..0x4B, 0x69 / 0x6A / 0x71 / 0x72). U2 adaptations:
// - VerbalType and colour from src/mw_carspeech.h (tools/speech/gen_carspeech.py: MW's VerbalType for MW cars, the make's
//   word for other U2 models of a MW make; the SPEECHCOLOUR of the nearest MW base paint, U2 paints have none).
// - IsVehicleTypeOK's parent walk (traffic / cops / tractors -> not commentable) = U2 usage 2 (traffic) or a mod cop type.
// - Read every update (MW makes the record once a colour is found; a car's paint can't change in a pursuit). MW leaves
//   PAINT clear (has_custom_paint is never set) and nothing on PC reads the flags.
void PlayerCarWords(nativespeech::World& w) {
    w.kph = Read<BYTE>(0x83AA1A) == 1;   // Player::IsHudKPH 0x5EA8B0
    if (!g_playerCar) return;
    __try {
        const BYTE* ride = ReadAt<const BYTE*>(g_playerCar, 0x10);
        if (!ride) return;
        const int type = *reinterpret_cast<const int*>(ride);
        const BYTE* types = Read<const BYTE*>(kCarTypeTable);
        // -dbcartype NAME (hidden tests only): the words of U2 car type NAME (e.g. COROLLA) instead of the driven car's
        // type, for a car the no-profile test can't drive; paint, gate and requests stay the real ones
        static char forced[32] = "?";
        if (forced[0] == '?') {
            forced[0] = 0;
            const char* a = strstr(GetCommandLineA(), "-dbcartype ");
            if (a && bgtest::On()) sscanf_s(a + 11, "%31s", forced, unsigned(sizeof(forced)));
        }
        if (types && type >= 0 && type < carpool::BaseTypeCount()) {   // the game's own types (carpool adds the cop types after them)
            const BYTE* info = types + type * kCarTypeStride;
            const char* name = forced[0] ? forced : reinterpret_cast<const char*>(info);
            for (const auto& t : mwcarspeech::kCarTypes)
                if (!_stricmp(name, t.u2Type)) w.carType = t.verbalType;
            w.carTypeOK = w.carType != 0 && w.carType != 0x800000 && *reinterpret_cast<const int*>(info + kCarTypeUsage) != 2;
        }
        const DWORD* const* slots = reinterpret_cast<const DWORD* const*>(ride + 0x590);
        if (const DWORD* paint = slots[63]) {
            for (const auto& p : mwcarspeech::kPaints)
                if (p.part == paint[0]) { w.carColour = p.colour; break; }
            if (slots[64]) w.carCustom |= 1;
            if (slots[127] || slots[128] || slots[135] || slots[136]) w.carCustom |= 4;
            if (slots[55] || slots[56] || slots[57] || slots[58]) w.carCustom |= 8;
        }
        static unsigned logged[5] = {~0u, ~0u, ~0u, ~0u, ~0u};
        const unsigned now[5] = {unsigned(type), w.carType, unsigned(w.carTypeOK), w.carColour, w.carCustom | (w.kph ? 0x100u : 0u)};
        if (memcmp(now, logged, sizeof(now))) {
            memcpy(logged, now, sizeof(now));
            const DWORD* paint = reinterpret_cast<const DWORD* const*>(ride + 0x590)[63];
            Log("P9 car words: type %d %s%s%s, VerbalType 0x%X (ok %d), paint part 0x%08X -> colour 0x%X, custom 0x%X, %s", type,
                types && type >= 0 && type < carpool::BaseTypeCount() ? reinterpret_cast<const char*>(types + type * kCarTypeStride) : "?",
                forced[0] ? " -> words of -dbcartype " : "", forced, w.carType,
                int(w.carTypeOK), paint ? paint[0] : 0u, w.carColour, w.carCustom, w.kph ? "km/h" : "mph");
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
}
// P9 CollWorld_Air: MW's jump trigger. The vehicle update 0x686060 posts an event (0x623B90) on the update the car's
// wheels on the ground (+0xF0 vt+0x4C) go from some to none; the event's handler 0x63A7F0 runs 0x479F80 for the player:
// speed (|velocity|) >= 10 m/s [0x89481C] -> the prediction 0x471CD0(car, 3 s) -> average height < 20.1, max height < 20.1
// [0x895014], air time < 3.1 [0x895010] and average height > 1 [0x89096C] -> (the jump camera and its MomentStrm sound,
// then) Observer::NotifyAirborne(max height, air time) while an Observer exists.
// 0x471CD0: steps = round(speed x horizon x 1/3) [0x894C30], dt = horizon / steps; start = the average of the wheels'
// bottoms (wheel position - up x radius, x 0.25); height h0 = start - ground (>= 0); the path start + v t + a t^2 / 2 with
// a = gravity - downforce / mass at the current speed; a world ray start -> start + v x 0.5 that hits ends it (0); else
// for steps 1..n-1 (t = i dt, + dt when h0 > 0) the ground under each point (normal up >= 0.5 [0x894594]): height <= 0 ->
// landed; else summed and maxed. Out: max height, air time = the last step's t; returns sum / steps taken.
// U2 adaptations: wheels = PhysMov's four Wheel objects (mover [car+0x34] +0x38..+0x44; grounded = Wheel +0x11C, the
// flag 0x59D160 sets; centre +0xA0, radius [[+0x14]+0x10]), checked once a frame (MW: each vehicle update); gravity =
// the body's +0x160 (9.8, set at 0x5B03B3); downforce / mass = speedbreaker's measured per-m/s value (B69) x speed;
// ground = a vertical worldray from 2 m above the point to 40 m below (as breakerpieces), its polygon normal for MW's
// up >= 0.5 test; MW's event flag +0x140 and the camera gates (0x469E30, 0x4677F0, replay) are not modelled.
namespace {
int g_airWheelsPrev = -1;
bool GroundBelow(const Vec3& p, float* z, float* upN) {
    Vec3 hit{}, n{};
    if (!worldray::HitSurface({p.x, p.y, p.z + 2.0f}, {p.x, p.y, p.z - 40.0f}, worldray::CAT_ALL, &hit, &n)) return false;
    *z = hit.z;
    *upN = n.z;
    return true;
}
}  // namespace

float PredictAir(const BYTE* car, float horizon, float* maxHeight, float* airTime) {
    const BYTE* mover = ReadAt<const BYTE*>(car, kCarPhysics);
    const BYTE* rb = mover ? ReadAt<const BYTE*>(mover, 0x20) : nullptr;
    const BYTE* body = ReadAt<const BYTE*>(car, kCarBody);
    if (!rb || !body) return 0.0f;
    const Vec3 v = *reinterpret_cast<const Vec3*>(rb + kRbVelocity);
    const float speed = sqrtf(v.x * v.x + v.y * v.y + v.z * v.z);
    if (speed < 10.0f) return 0.0f;
    const int n = int(lroundf(speed * horizon * (1.0f / 3.0f)));
    if (n < 1) return 0.0f;
    const Vec3 up = *reinterpret_cast<const Vec3*>(body + 0x90);
    Vec3 start{0, 0, 0};
    for (int i = 0; i < 4; ++i) {
        const BYTE* wheel = ReadAt<const BYTE*>(mover, 0x38 + 4 * i);
        const BYTE* arm = wheel ? ReadAt<const BYTE*>(wheel, 0x14) : nullptr;
        if (!arm) return 0.0f;
        const Vec3 c = *reinterpret_cast<const Vec3*>(wheel + 0xA0);
        start = start + (c - up * ReadAt<float>(arm, 0x10)) * 0.25f;
    }
    float gz = 0.0f, gn = 0.0f, h0 = 0.0f;
    if (GroundBelow(start, &gz, &gn)) h0 = std::max(0.0f, start.z - gz);
    const float dt = horizon / float(n);
    const float tOff = h0 > 0.0f ? dt : 0.0f;
    float maxH = h0, sum = h0, air = tOff;
    const Vec3 a{0.0f, 0.0f, -(ReadAt<float>(rb, 0x160) + speedbreaker::PlayerDownforcePerMps() * speed)};
    if (worldray::Hit(start, start + v * 0.5f, worldray::CAT_ALL)) return 0.0f;
    int i = 1;
    for (; i < n; ++i) {
        const float t = float(i) * dt + tOff;
        air = t;
        const Vec3 p = start + v * t + a * (0.5f * t * t);
        if (!GroundBelow(p, &gz, &gn) || gn < 0.5f) continue;
        const float h = p.z - gz;
        if (h <= 0.0f) break;
        sum += h;
        maxH = std::max(maxH, h);
    }
    if (maxHeight) *maxHeight = maxH;
    if (airTime) *airTime = air;
    return sum / float(i);
}

// -dbair (hidden test aid): 40 s into a pursuit, at 25 m/s or more on four wheels, the car is thrown up at 9 m/s
void DbAirThrow(const BYTE* mover, int grounded) {
    static const bool t = bgtest::On() && strstr(GetCommandLineA(), "-dbair");
    static double next = 0;
    if (!t) return;
    BYTE* rb = ReadAt<BYTE*>(mover, 0x20);
    if (rb && g_mode != Mode::Idle && grounded == 4 && g_now - g_stats.start > 40.0 && g_now > next) {
        const Vec3 v = *reinterpret_cast<const Vec3*>(rb + kRbVelocity);
        const float im = ReadAt<float>(rb, kRbInvMass);
        if (v.x * v.x + v.y * v.y > 625.0f && im > 0.0f) {
            next = g_now + 20.0;
            reinterpret_cast<float*>(rb + kRbMomentum)[2] += 9.0f / im;
            Log("DBAIR: car thrown up at %.0f m/s", sqrtf(v.x * v.x + v.y * v.y));
        }
    }
}

void JumpTrigger() {
    const BYTE* car = static_cast<const BYTE*>(g_playerCar);
    if (!car) { g_airWheelsPrev = -1; return; }
    __try {
        const BYTE* mover = ReadAt<const BYTE*>(car, kCarPhysics);
        if (!mover) return;
        int grounded = 0;
        for (int i = 0; i < 4; ++i) {
            const BYTE* wheel = ReadAt<const BYTE*>(mover, 0x38 + 4 * i);
            if (!wheel) return;
            grounded += ReadAt<char>(wheel, 0x11C) != 0;
        }
        static bool s_geomLogged = false;
        if (!s_geomLogged) {   // check of the layout: wheel centres around the body position, radius ~0.3 m
            s_geomLogged = true;
            const BYTE* body = ReadAt<const BYTE*>(car, kCarBody);
            const BYTE* w0 = ReadAt<const BYTE*>(mover, 0x38);
            const BYTE* w3 = ReadAt<const BYTE*>(mover, 0x44);
            const Vec3 bp = *reinterpret_cast<const Vec3*>(body + 0xB0);
            const Vec3 c0 = *reinterpret_cast<const Vec3*>(w0 + 0xA0), c3 = *reinterpret_cast<const Vec3*>(w3 + 0xA0);
            Log("P9 jump trigger: body %.2f %.2f %.2f, wheel 0 %.2f %.2f %.2f r %.3f, wheel 3 %.2f %.2f %.2f, gravity %.2f, %d grounded",
                bp.x, bp.y, bp.z, c0.x, c0.y, c0.z, ReadAt<float>(ReadAt<const BYTE*>(w0, 0x14), 0x10), c3.x, c3.y, c3.z,
                ReadAt<float>(ReadAt<const BYTE*>(mover, 0x20), 0x160), grounded);
        }
        DbAirThrow(mover, grounded);
        const int prev = g_airWheelsPrev;
        g_airWheelsPrev = grounded;
        if (!(prev > 0 && grounded == 0)) return;
        float maxH = 0.0f, air = 0.0f;
        const float avg = PredictAir(car, 3.0f, &maxH, &air);
        const bool jump = avg < 20.1f && maxH < 20.1f && air < 3.1f && avg > 1.0f;
        Log("P9 jump trigger: wheels left the ground, prediction avg %.2f m, max %.2f m, air %.2f s (gravity %.2f, downforce %.3f/mps)%s",
            avg, maxH, air, ReadAt<float>(ReadAt<const BYTE*>(mover, 0x20), 0x160), speedbreaker::PlayerDownforcePerMps(),
            jump ? " -> NotifyAirborne" : "");
        if (jump) nativespeech::NotifyAirborne(maxH, air);
    } __except (EXCEPTION_EXECUTE_HANDLER) { g_airWheelsPrev = -1; }
}

void UpdateNativeSpeech() {
    if (!g_cfg.chatter || !nativespeech::Ready()) return;
    nativespeech::World w;
    PlayerCarWords(w);
    w.pursuit = g_mode != Mode::Idle;
    // B26: MW zeroes the 911 counts in a pursuit (state <= searching) and at its end (0x71CB10 +0x14C / +0x150)
    if (w.pursuit) g_911Req = false;
    {   // -db911test (hidden, with -nopursuit): the 911 requirement met once, 20 s into free roam (as the civilian-hit count)
        static const bool t = bgtest::On() && strstr(GetCommandLineA(), "-db911test");
        static double first = -1;
        static bool done = false;
        if (t && !done && !w.pursuit) {
            if (first < 0) first = g_now;
            if (g_now - first > 20.0) { done = true; g_911Req = true; Log("db911test: 911 requirement met (test aid)"); }
        }
    }
    w.req911 = g_911Req;
    w.copsEnabled = g_allowedHere;
    w.racing = InRace();   // B117
    w.lockout = g_lockout;
    if (w.racing)
        for (const auto& c : g_cars)
            if (c.car && c.car != g_playerCar && c.cls == 2 && c.inWorld) w.racerDist = std::min(w.racerDist, c.dist);
    w.playerVel[0] = g_vel.x; w.playerVel[1] = g_vel.y; w.playerVel[2] = g_vel.z;
    w.heat = g_heat;
    w.speedMph = g_speed * 2.236989974975586f;   // 0x8967E0
    w.searching = g_mode == Mode::Cooldown;
    w.inSight = g_sinceSeen < kLoseSightTime;   // IsPerpInSight: a unit saw the suspect within 7 s
    w.pursuitTime = float(g_now - g_stats.start);
    w.formation = g_formation;
    w.collapsed = g_collapsed;
    w.goalPhase = g_goalTime > 0.0f;
    w.evadeMeter = g_evadeMeter;
    w.backupEta = g_eng.timer;
    w.heatF = float(g_heat) + g_heatFraction;
    w.infraction = g_speechInfraction;
    w.unitsJoined = g_spawned;
    w.pursuitMeter = g_mode == Mode::Cooldown ? -1.0f : MwPursuitMeter();   // IPursuit vt+0x60
    // P9 Observer: the suspect's rigid body rows (forward +0x70, up +0x90) and its drive-to nav. MW's human update
    // (nfsmw AIVehicleHuman::Update, AIVehicle.cpp:345-410) keeps a type 2 nav HumanNavLookAheadTable {50, 60} m (speed
    // 0..100 m/s) ahead, re-placed past fHumanNavTooFar 70 m or when over fHumanNavOutOfBounds 2 m off a better nav: the
    // steps of wroad::KeepNavAhead (0x42F140, the same constants). Mode 4 = human (0x43A9A0).
    if (const BYTE* body = g_playerCar ? ReadAt<const BYTE*>(g_playerCar, kCarBody) : nullptr) {
        const float* f = reinterpret_cast<const float*>(body + 0x70);
        for (int i = 0; i < 3; ++i) w.playerFwd[i] = f[i];
        w.playerUpZ = reinterpret_cast<const float*>(body + 0x90)[2];
    }
    // Observer::AssessBraking: the player's IInput fBrake / fHandBrake = U2's navigator controls (+0x214 brake, +0x210
    // handbrake: the same copy the physics reads, SetNavControls)
    if (const BYTE* nav = g_playerCar ? ReadAt<const BYTE*>(g_playerCar, 0x30) : nullptr) {
        w.playerBrake = *reinterpret_cast<const float*>(nav + 0x214);
        w.playerEBrake = *reinterpret_cast<const float*>(nav + 0x210);
    }
    w.playerPos[0] = g_playerPos.x; w.playerPos[1] = g_playerPos.y; w.playerPos[2] = g_playerPos.z;
    static wroad::Nav playerNav;
    if (wroad::Loaded() && w.pursuit) {
        playerNav.mode = 4;
        float pos[3], dir[3], vel[3];
        ToMWv(g_playerPos.x, g_playerPos.y, g_playerPos.z, pos);
        ToMWv(w.playerFwd[0], w.playerFwd[1], w.playerFwd[2], dir);
        ToMWv(g_vel.x, g_vel.y, g_vel.z, vel);
        const float L = 50.0f + 10.0f * Clamp(g_speed / 100.0f, 0.0f, 1.0f);   // Table {50, 60} over 0..100
        wroad::KeepNavAhead(playerNav, pos, dir, vel, L);
        w.roadValid = playerNav.valid;
        if (playerNav.valid) {
            const Vec3 rf = FromMW(playerNav.fwd);
            w.roadFwd[0] = rf.x; w.roadFwd[1] = rf.y; w.roadFwd[2] = rf.z;
        }
    }
    {   // -dbobserver (hidden tests only): the Observer's inputs replaced once units see the suspect: 15 s in, upside down
        // for 3 s (AssessFlippage); 25 s in, the car's forward turned off the road direction 6 degrees every 0.25 s for 30
        // steps, then held reversed for 7.5 s at the same spot (Assess180); 45 s in, full brake from 70 mph falling 20 mph a
        // second for 4 s (AssessBraking). Times count only while units see it; real values logged every 2 s.
        static const bool test = bgtest::On() && strstr(GetCommandLineA(), "-dbobserver");
        static double seenFor = 0, lastAt = 0, logAt = 0;
        static Vec3 hold{};
        if (test && w.pursuit && g_mode == Mode::Pursuit && g_sinceSeen < 1.0f) {
            if (lastAt > 0 && g_now - lastAt < 0.5) seenFor += g_now - lastAt;   // (time under sight only)
            lastAt = g_now;
            const double t = seenFor;
            if (g_now >= logAt) {
                logAt = g_now + 2.0;
                Log("DBOBSERVER real: up.z %.2f, forward . road %.2f (nav valid %d), %.0f mph", w.playerUpZ,
                    w.playerFwd[0] * w.roadFwd[0] + w.playerFwd[1] * w.roadFwd[1] + w.playerFwd[2] * w.roadFwd[2], int(w.roadValid), w.speedMph);
            }
            if (t >= 15.0 && t < 18.0) w.playerUpZ = -1.0f;
            if (t >= 45.0 && t < 49.0) {   // AssessBraking: full brake, 70 mph falling 20 mph a second
                w.playerBrake = 1.0f;
                w.speedMph = 70.0f - 20.0f * float(t - 45.0);
            }
            if (t >= 25.0 && t < 25.05) hold = g_playerPos;
            if (t >= 25.0 && t < 40.0 && w.roadValid) {
                const float a = 3.14159265f / 30.0f * float(std::min(30, int((t - 25.0) / 0.25)));
                const float c = cosf(a), sn = sinf(a);   // the road direction turned by a about z
                w.playerFwd[0] = w.roadFwd[0] * c - w.roadFwd[1] * sn;
                w.playerFwd[1] = w.roadFwd[0] * sn + w.roadFwd[1] * c;
                w.playerFwd[2] = 0.0f;
                w.playerPos[0] = hold.x; w.playerPos[1] = hold.y; w.playerPos[2] = hold.z;
            }
        } else if (test && g_mode == Mode::Idle) seenFor = 0;
    }
    const auto ahead = [](const CarInfo& ci) {
        const Vec3 d = ci.pos - g_playerPos;
        const float l = Len(d);
        return l > 1e-4f && (d.x * g_heading.x + d.y * g_heading.y + d.z * g_heading.z) / l > 0.0f;
    };
    for (const auto& rb : g_roadblocks)
        if (rb.ofPursuit && w.pursuit) { w.roadblock = reinterpret_cast<const void*>(intptr_t(rb.id)); w.roadblockDist = Len(rb.pos - g_playerPos);
            w.roadblockDamaged = rb.damaged; w.roadblockDestroyed = rb.destroyed; w.roadblockSpikes = rbprops::SpikeBelts(rb.id); }
    if (w.pursuit) {
        for (const auto& c : g_cops) {
            const CarInfo* ci = InfoFor(c.car);
            if (!ci || !ci->inWorld) continue;
            // sees: MW 0x720DC0 (0x720FD7) counts a unit as seeing when its cop iface vt+0x74 (IPursuitAI
            // GetTimeSinceTargetSeen, AIVehiclePursuit +0x798 = unseenFor) is under 0.05 s ([0x890EA8]); until
            // 2026-12-08 the mod passed mwSees (AIVehicle +0xA6, the raw 200 m ray), which feeds +0x148 / mode / music.
            nativespeech::Unit u{c.car, ci->dist, !c.fleeing, c.unseenFor < 0.05f, false};
            u.model = c.kind ? c.kind->vehicle : nullptr;
            u.inFormation = c.inFormation; u.inPosition = c.inPosition;
            u.slotSide = c.side; u.slotAlong = c.along;
            u.ahead = ahead(*ci);
            u.speedMph = ci->speed * 2.236989974975586f;
            u.health = 1.0f - Clamp(c.damage, 0.0f, 1.0f);   // (damage iface vt+0x14: the mod's damage, 0..1)
            w.units.push_back(u);
        }
        // the pursuit's wrecks stay vehicles out of the pursuit, destroyed (damage iface vt+0x18)
        for (const auto& wr : g_wrecks) {
            const CarInfo* ci = InfoFor(wr.car);
            if (!ci || !ci->inWorld) continue;
            nativespeech::Unit u{wr.car, ci->dist, false, false, false};
            u.destroyed = true;
            u.health = 0.0f;
            w.units.push_back(u);
        }
        for (const auto& rb : g_roadblocks) {
            if (!rb.ofPursuit) continue;
            for (void* car : rb.cars) {
                const CarInfo* ci = InfoFor(car);
                if (!ci || !ci->inWorld) continue;
                nativespeech::Unit u{car, ci->dist, true, CanSee(*ci), true};
                const mw::CopType* k = KindOf(*ci);
                u.model = k ? k->vehicle : nullptr;
                u.ahead = ahead(*ci);
                u.speedMph = ci->speed * 2.236989974975586f;
                w.units.push_back(u);
            }
        }
    }
    nativespeech::Update(w, g_now);
    JumpTrigger();
}

// MW AIRoadBlock upkeep, from the cop manager every frame: the roadblock update 0x439EE0 (deleted with no cars left;
// dodged once the suspect is past it: dot(normalised roadblock - suspect, roadblock forward) < 0 -> vt+0x20(1), the
// pursuit's vt+0xE8 count, stat roadblocks_dodged, speech "Dodged" (nativespeech, P9)), each car's AIActionStaticRoadBlock
// (0x407400: gas 0, brake 1, steering 0, handbrake 0 every tick) and the cop manager's unspawn rule for them (0x4314C0:
// off-screen and allowed by 0x408A20; everything where pursuits are off). U2 takes a car out of the world -> it leaves.
void UnspawnCar(void* car);
void UpdateRoadblocks(const Vec3& cam, const Vec3& camFwd, bool allowed) {
    for (auto& rb : g_roadblocks) {
        for (size_t k = 0; k < rb.cars.size();) {
            void* car = rb.cars[k];
            const CarInfo* ci = InfoFor(car);
            if (!ci || !ci->inWorld) {
                Log("roadblock: car %p taken out of the world by U2", car);
                rb.cars.erase(rb.cars.begin() + k);
                continue;
            }
            const bool off = OffScreen(ci->pos, cam, camFwd);
            MwVehicle& v = g_mwVehicles[car];
            if (!allowed || (UnspawnAllowed(v, off) && off)) {
                Log("unspawn: roadblock car %p (%.0f m, age %.0f s)", car, ci->dist, v.age);
                rb.cars.erase(rb.cars.begin() + k);
                UnspawnCar(car);
                continue;
            }
            SetNavControls(car, 0.0f, 1.0f, 0.0f, 0.0f, false);
            ++k;
        }
        if (!rb.dodged && rb.ofPursuit && g_mode != Mode::Idle) {
            Vec3 d = rb.pos - g_playerPos;
            const float l = Len(d);
            if (l > 1e-4f && Dot(d, rb.fwd) / l < 0.0f) {
                rb.dodged = true;
                ++g_rbDodged;
                nativespeech::RoadblockDodged(g_now);   // MReqRoadBlock "Dodged" -> SpeechFlow: Roadblock (0x700B90)
                // NF6: GetNumSpikeStrips > 0 -> IPursuit::NotifySpikeStripsDodged(n) (AICopManager.cpp:1995; the
                // "tire_spikes_dodged" career stat isn't kept: U2 has no MW career stats)
                const int belts = rbprops::SpikeBelts(rb.id);
                g_spikesDodged += belts;
                Log("roadblock dodged (%d this pursuit, %d spike belts): suspect %.0f m past it", g_rbDodged, belts, l);
            }
        }
    }
    g_roadblocks.erase(std::remove_if(g_roadblocks.begin(), g_roadblocks.end(), [](const RoadBlock& rb) {
        if (!rb.cars.empty()) return false;
        Log("roadblock removed: no cars left%s", rb.dodged ? " (dodged)" : "");
        rbprops::Release(rb.id);   // AIRoadBlock::ReleaseAllSmackables
        return true;
    }), g_roadblocks.end());
}

// ---- NF8: MW HeavySupport (Rhinos): RAM and HEAVY_ROADBLOCK ----

// Test option -supporttest N (hidden tests only): every support roll takes the heat's HeavySupport option of strategy N
// (3 RAM, 4 HEAVY_ROADBLOCK) and MinimumSupportDelay is skipped. Normal play never sets it.
int SupportTest() {
    static int s = -2;
    if (s == -2) { const char* a = bgtest::On() ? strstr(GetCommandLineA(), "-supporttest ") : nullptr; s = a ? atoi(a + 13) : 0; }
    return s;
}

// MW 0x42B410, the support's end: the request is cleared (state, options, duration); unless it was a HEAVY_ROADBLOCK
// that was created (its SUVs belong to the roadblock), every car taken for it gets no goal (cop iface vt+0x84(0)) and, if
// it was put in play, is counted with the pursuit's units by its vehicle (IPursuit vt+0xE4 0x440260: the +0x8C list),
// where the roster check (0x42B820, DismissExcess) orders it off - MW's Rhinos flee once the support ends. Cars taken
// but not placed go back to the pool.
void EndSupport(const char* why) {
    if (!g_support.state && g_support.cars.empty() && !g_support.heavy && !g_support.leader) return;
    Log("support ends (%s): strategy %d, state %d", why, g_support.heavy ? g_support.heavy->strategy :
        g_support.leader ? g_support.leader->strategy : 0, g_support.state);
    for (auto& c : g_cops) if (c.support) { c.support = c.leader = false; c.headOnRam = false; }
    g_support = SupportRequest{};
    g_supportCarsWanted = 0;
}

// MW IPursuit vt+0x44 (0x419680), the support request: none while +0xE8 / +0xE9 (not mapped) or without the suspect in
// sight (byte +0x114, mIsPerpInSight: a unit saw it within 7 s; nfsmw AIPursuit.cpp:2535. B84: the port read it as search
// mode, so support could be requested between 7 s unseen and the switch). An active request (+0x20C) is returned as it is. Else, once the 10 s timer +0x210
// has run out (taken as counting down by dt, like +0xC8; its decrement isn't traced), it restarts at 10 s and, after
// MinimumSupportDelay (0x4036E0) of pursuit time (+0xB4), one roll r = bRandom x 100 >> 16 walks down the
// HeavySupportOptions (only while the pursuit has no roadblock, +0x84) subtracting each chance: below 0 -> that option,
// its duration (+8 -> +0x208), state 1 (+0x20C) and the roadblock timer +0xC8 = 15 s. NF10, the LeaderSupportOptions
// (Cross): before it, once per pursuit (+0x214), a roll against the option's PriorityChance as soon as the pursuit is
// older than its PriorityTime; after it, what is left of the heavy roll walks down their chances. Either is dropped
// again unless Cross is available (mCrossState). While his support is active no Rhinos are asked for.
SupportRequest* RequestSupport() {
    if (g_sinceSeen >= kLoseSightTime) return nullptr;
    if (g_support.state) return &g_support;
    if (g_supportTimer >= 0.0f) return nullptr;
    g_supportTimer = 10.0f;   // 0x41200000
    const mw::Support& sup = H().support;
    const float time = g_pursuitTime;   // mTotalPursuitTime (nfsmw AIPursuit.cpp:2473 / 2550)
    if (sup.minimumDelay > time && !SupportTest()) return nullptr;
    int r = (Rand16() * 100) >> 16;
    const auto leader = [&](const mw::LeaderOption& o, const char* how) {
        g_support.leader = &o;
        g_support.duration = o.duration;
        g_support.state = 1;
        Log("NF10 support roll: LeaderSupport strategy %d (%s, chance %d%%, priority %d%% after %.0f s), duration %.0f s, pursuit time %.0f s, Cross %s",
            o.strategy, how, o.chance, o.priorityChance, o.priorityTime, o.duration, time,
            g_crossState == CROSS_AVAILABLE ? "available" : g_crossState == CROSS_SPAWNED ? "already here" : "destroyed");
        if (g_crossState == CROSS_AVAILABLE) return true;
        g_support.state = 0;
        g_support.leader = nullptr;
        return false;
    };
    if (!g_supportPriorityDone && !SupportTest())
        for (int i = 0; i < sup.numLeader; ++i) {
            if (!(sup.leader[i].priorityTime < time)) continue;
            g_supportPriorityDone = true;
            if (sup.leader[i].priorityChance > r) {
                if (leader(sup.leader[i], "priority")) return nullptr;   // (MW returns it on the next call: this roll is >= 0)
                return nullptr;
            }
        }
    r = (Rand16() * 100) >> 16;
    if (!PursuitHasRoadblock())
        for (int i = 0; i < sup.numHeavy; ++i) {
            const mw::HeavyOption& o = sup.heavy[i];
            if (SupportTest() ? o.strategy != SupportTest() : (r -= o.chance) >= 0) continue;
            g_support.heavy = &o;
            g_support.duration = o.duration;
            g_support.state = 1;
            g_rbTimer = 15.0f;   // 0x41700000
            Log("support roll: HeavySupport strategy %d (chance %d%%%s), duration %.0f s, pursuit time %.0f s", o.strategy,
                o.chance, SupportTest() ? ", -supporttest" : "", o.duration, time);
            if (g_support.leader && g_crossState != CROSS_AVAILABLE) {   // (a heat change left Cross's option set: MW drops this roll)
                g_support.state = 0;
                g_support.leader = nullptr;
                g_support.heavy = nullptr;
                return nullptr;
            }
            return &g_support;
        }
    for (int i = 0; i < sup.numLeader; ++i) {
        const mw::LeaderOption& o = sup.leader[i];
        if (SupportTest() ? o.strategy != SupportTest() : (r -= o.chance) >= 0) continue;
        return leader(o, SupportTest() ? "-supporttest" : "chance") ? &g_support : nullptr;
    }
    return nullptr;
}

// MW 0x41F130: the support's cars, taken until it has its count (strategy 3 RAM: 2, AIGoalHeadOnRam; 4 HEAVY_ROADBLOCK:
// 4, AIGoalStaticRoadBlock; 1 / 2: 1 / 2 with AIGoalPursuit, not in MW's data and not ported): each one's vehicle is
// copsuv when bRandom x 100 >> 16 < the option's heavy chance, else copsuvl, from the pool (0x41ECD0); none -> stop for
// now. For RAM each car taken sets the cop manager's +0xB0 to 3 s (taken as counting down by dt; the "Request" speech
// after the last is not ported). Ready once all are taken and +0xB0 < 0. U2 adaptations: the pool is lent cars as for
// roadblocks; a model still streaming in waits (MW creates the car at once).
bool AcquireHeavyCars(SupportRequest& req) {
    const int strategy = req.heavy->strategy;
    const int count = strategy == 3 ? 2 : strategy == 4 ? 4 : 0;
    if (!count) return false;
    Vec3 cam, camFwd;
    if (!CameraPos(&cam, &camFwd)) return false;
    while (int(req.cars.size()) < count) {
        const bool heavyModel = ((Rand16() * 100) >> 16) < req.heavy->heavyChance;
        const char* model = heavyModel ? "copsuv" : "copsuvl";   // 0x891238 / 0x891230
        const int type = carpool::CopTypeByName(model);
        if (type < 0) { Log("support: no car type %s", model); return false; }
        if (!carpool::ModelReady(type)) { carpool::RequestModel(type); break; }
        int ride = -1;
        CarInfo* ci = PoolVehicle(type, cam, camFwd, &ride, &req.cars);
        if (!ci) break;
        req.cars.push_back(ci->car);
        req.types.push_back(type);
        Log("support: took car %p for a %s (%d of %d)", ci->car, model, int(req.cars.size()), count);
        if (strategy == 3) g_heavyWait = 3.0f;   // 0x40400000
    }
    g_supportCarsWanted = count - int(req.cars.size());
    return g_supportCarsWanted == 0 && g_heavyWait < 0.0f;
}

// MW 0x41EED0(pursuit, pos, dir, distance): a navigator at the suspect's position (+0x10) facing its +0x20 (mode 0), nav
// type 2 (0x41EFE0 -> +0x78, kTypeDirection: on along that direction across joins and intersections), placed (0x7862D0)
// and advanced `distance` in one step (0x77BBA0); its position, if that spot passes 0x419FC0 (camera range 150-400 m, 40 m
// clear: SpotClear), and its direction. A negative distance (Cross) walks behind the suspect (0x41EF35: the facing x -1,
// the distance's size); dir is then the road's direction away from the suspect. B51's stop at the first intersection (a
// mod rule, 2026-10-30, on the wrong reading that MW's navigator was type 0) was removed 2026-12-22 (user: "Use MW's rule").
bool RhinoSpot(float distance, Vec3* pos, Vec3* dir) {
    Vec3 cam, camFwd;
    if (!wroad::Loaded() || !CameraPos(&cam, &camFwd)) return false;
    wroad::Nav nav;
    nav.mode = 0;   // 0x7658A0(0)
    nav.navType = 2;   // 0x41EFE0
    float P[3], D[3];
    Vec3 f = SuspectFacing();
    const bool behind = distance < 0.0f;
    if (behind) { f = {-f.x, -f.y, -f.z}; distance = -distance; }
    ToMWv(g_playerPos.x, g_playerPos.y, g_playerPos.z, P);
    ToMWv(f.x, f.y, f.z, D);
    if (!nav.PlaceAt(P, D, false, 0.0f)) return false;
    nav.Advance(distance, D, 0.0f);   // 0x77BBA0(distance, dir, 0)
    *pos = FromMW(nav.pos);
    *dir = FromMW(nav.fwd);
    int why = 0;
    const bool ok = SpotClear(*pos, cam, 40.0f, &why);
    static double lastLog = -100;   // diagnostic: how far the navigator got and why the spot failed
    if (!ok && g_now - lastLog > 2.0) {
        lastLog = g_now;
        const bool segOk = nav.seg >= 0 && nav.seg < short(wroad::g_segs.size());
        Log("support spot%s: asked %.0f m, reached %.0f m from the suspect (seg %d, %.0f m long, at end %d), %.0f m from the camera, fail %d (1 near, 2 far, 3 car)",
            behind ? " behind" : "", distance, Len2D(*pos - g_playerPos), int(nav.seg), segOk ? wroad::SegLength(wroad::Seg(nav.seg)) : -1.0f,
            int(nav.atEnd), Len2D(*pos - cam), why);
    }
    return ok;
}

// MW AIActionHeadOnRam begin (0x4214F0), for a car of age <= 0 (vehicle vt+0x84): its speed is set (vt+0x94) to
// min(0x40A560(a, b), 26.82 m/s (0x8913E0)), where b = the target's speed (AITarget +0x1C vt+0x54 -> vt+0x30) and
// a = (target velocity (AITarget +0x20) . d) x |d|, d = the seek point (0x4131C0: the target position, no offset for a
// support car) - the car, normalised (0x413320). 0x40A560: r = 0.5 a (0x890634) + b; a >= 0: min(r, max(1.2 b
// (0x890E04), 11.18 (0x890E00))); a < 0: max(r, 4.47 (0x890E08)). Head-on (target closing) gives 4.47 m/s.
float HeadOnRamBeginSpeed(const Vec3& car) {
    Vec3 tv = g_vel;
    if (g_playerCar) BodyVelocity(g_playerCar, &tv);
    const Vec3 d = g_playerPos - car;
    const float len = sqrtf(d.x * d.x + d.y * d.y + d.z * d.z);
    if (len < 1e-4f) return 4.4703f;
    const float b = sqrtf(tv.x * tv.x + tv.y * tv.y + tv.z * tv.z);
    const float a = (tv.x * d.x + tv.y * d.y + tv.z * d.z) / len * len;
    const float r = 0.5f * a + b;
    const float v = a >= 0.0f ? std::min(r, std::max(1.2f * b, 11.175750f)) : std::max(r, 4.4703002f);
    return std::min(v, 26.8218f);
}

// MW 0x41F2E0 (RAM): each car's spot ahead of the suspect, from 400 - 60 = 340 m (0x8EB1AC) and 10 m (0x890BF8) closer
// at every try (the distance carries on from car to car), 8 tries per car; any car without one -> not this time. Then
// each car is put in play (vehicle vt+0x80, vt+0x5C at the spot facing back along the road: direction x -1), joins the
// pursuit as a support vehicle (vt+0x78) and counts as active (+0x94); the request is created (state 2, its option's
// duration). U2 adaptation: pool cars put in play at rest (PutInPlay); recruited with the Rhino's own entry
// (mw::kSupportCops) and the support flag; HeadOnRam begins at once with its begin speed (HeadOnRamBeginSpeed).
bool PlaceRhinos(SupportRequest& req) {
    std::vector<Vec3> spots, dirs;
    float back = 60.0f;   // 0x42700000
    for (size_t k = 0; k < req.cars.size(); ++k) {
        bool ok = false;
        for (int tries = 0; tries < 8 && !ok; ++tries) {
            Vec3 p, d;
            const float dist = 400.0f - back;
            back += 10.0f;
            if (RhinoSpot(dist, &p, &d)) { spots.push_back(p); dirs.push_back(d); ok = true; }
        }
        if (!ok) return false;
    }
    for (size_t k = 0; k < req.cars.size(); ++k) {
        CarInfo* ci = nullptr;
        for (auto& c : g_cars) if (c.car == req.cars[k]) ci = &c;
        if (!ci) continue;
        const int ride = ReadTypeIndex(ci->car, g_typePtrOffset, g_typeOffset) == req.types[k] ? -1 : req.types[k];
        const float hl = hypotf(dirs[k].x, dirs[k].y);
        const float launch = HeadOnRamBeginSpeed(spots[k]);   // NF8: HeadOnRam begins at age 0 (below)
        if (hl < 1e-4f || !PutInPlay(*ci, ride, spots[k], -dirs[k].x / hl, -dirs[k].y / hl, launch)) {
            Log("support: car %p not placed at %.0f %.0f %.1f", ci->car, spots[k].x, spots[k].y, spots[k].z);
            continue;
        }
        const bool heavyModel = !_stricmp(carpool::CopTypeName(req.types[k]), "copsuv");
        Recruit(*ci, false);
        Cop& c = g_cops.back();
        c.kind = &mw::kSupportCops[heavyModel ? 0 : 1];
        c.typeName = c.kind->display;
        c.support = true;
        // NF8 (user report 2026-10-30: Rhinos drove off the wrong way and never reached the player): the begin branch of
        // 0x4214F0 only runs for a car of age 0, so MW's Rhinos begin HeadOnRam the update they're created; the
        // attempt (0x406E80) needs both AI sight flags, whose ctor values aren't traced: taken as set at creation.
        // Before, the flags started clear, the Rhino ran AIActionRace (wanted ~0) until it saw the suspect within
        // 200 m, and Race's navigator could turn it along its lane away from the player.
        c.mwSees = c.mwSeesNav = true;
        c.headOnRam = true;
        Log("support: %s %p (unit %d) placed %.0f m ahead at %.0f %.0f %.1f facing the suspect; MW action HeadOnRam at age 0, begin speed %.1f m/s",
            c.kind->vehicle, ci->car, c.unit, Len2D(spots[k] - g_playerPos), spots[k].x, spots[k].y, spots[k].z, launch);
    }
    req.cars.clear();
    req.types.clear();
    req.state = 2;
    req.duration = req.heavy->duration;
    return true;
}

// NF10, MW 0x41F480 (nfsmw AICopManager::GetLeaderSupportVehicles): the leader support's cars: strategy 5 CROSS_FOLLOW =
// one copcross with AIGoalPursuit, pursuit offset (0, 0, -20) (20 m behind the suspect) and no in-position goal. (6 is
// the same car, 7 adds two copsporthench at (-+4, 0, -24): neither is in MW's data, not ported.) U2 adaptation: the
// COPSPORT car type (copcross's MODEL; mw_copcars.h gives it copcross's data), lent and streamed in as the Rhinos.
bool AcquireLeaderCar(SupportRequest& req) {
    if (req.leader->strategy != 5) return false;
    if (req.cars.empty()) {
        g_supportCarsWanted = 1;
        Vec3 cam, camFwd;
        const int type = carpool::CopTypeByName("COPSPORT");
        if (type < 0 || !CameraPos(&cam, &camFwd)) {
            static bool said = false;
            if (type < 0 && !said) { said = true; Log("NF10: no car type COPSPORT (Cross's model isn't installed)"); }
            return false;
        }
        if (!carpool::ModelReady(type)) { carpool::RequestModel(type); return false; }
        int ride = -1;
        CarInfo* ci = PoolVehicle(type, cam, camFwd, &ride, &req.cars);
        if (!ci) return false;
        req.cars.push_back(ci->car);
        req.types.push_back(type);
        Log("NF10: took car %p for Cross", ci->car);
    }
    g_supportCarsWanted = 0;
    return true;
}

// NF10, MW 0x41F650 (nfsmw AICopManager::StartLeaderSupport): a spot behind the suspect, from 150 m (mCopMinSpawnDist)
// and 10 m farther at every try, 8 tries; none -> not this time. The car is put in play facing the suspect's way (the
// backwards walk's direction x -1), in formation, joins the pursuit; the request is active for the option's duration.
bool PlaceLeader(SupportRequest& req) {
    Vec3 spot, dir;
    float adjust = 0.0f;
    bool ok = false;
    for (int tries = 0; tries < 8 && !ok; ++tries) {
        ok = RhinoSpot(-(150.0f + adjust), &spot, &dir);
        adjust += 10.0f;
    }
    if (!ok) return false;
    CarInfo* ci = nullptr;
    for (auto& c : g_cars) if (c.car == req.cars[0]) ci = &c;
    const float hl = hypotf(dir.x, dir.y);
    const int ride = ci && ReadTypeIndex(ci->car, g_typePtrOffset, g_typeOffset) == req.types[0] ? -1 : req.types[0];
    if (!ci || hl < 1e-4f || !PutInPlay(*ci, ride, spot, -dir.x / hl, -dir.y / hl)) {
        Log("NF10: Cross's car %p not placed at %.0f %.0f %.1f", req.cars[0], spot.x, spot.y, spot.z);
        req.cars.clear();   // (another car next time)
        req.types.clear();
        return false;
    }
    if (!Recruit(*ci, false)) { req.cars.clear(); req.types.clear(); return false; }
    Cop& c = g_cops.back();
    c.kind = &mw::kSupportCops[2];
    c.typeName = c.kind->display;
    c.support = c.leader = true;
    c.inFormation = true;
    c.side = 0.0f;
    c.along = -20.0f;
    c.slotGoal = mwai::GOAL_NONE;
    g_crossState = CROSS_SPAWNED;
    Log("NF10: Cross %p (unit %d) placed %.0f m behind the suspect at %.0f %.0f %.1f, support for %.0f s", ci->car, c.unit,
        Len2D(spot - g_playerPos), spot.x, spot.y, spot.z, req.leader->duration);
    req.cars.clear();
    req.types.clear();
    req.state = 2;
    req.duration = req.leader->duration;
    return true;
}

// MW 0x43E770, the support dispatcher (every cop manager update, per pursuit): with a request in state 1, a leader
// request (NF10, Cross) takes his car and places it ("Request" MReqBackup(0x40) once done, "ReqDenied" (0x40) while
// there is no spot); a heavy one takes its cars (0x41F130); then HEAVY_ROADBLOCK waits while the pursuit has a
// roadblock and else builds one from them (0x43DD30(pursuit, 4, 0, cars): created -> state 2, duration again) and RAM
// places them (0x41F2E0), else (not placed) "ReqDenied" MReqBackup(0x10) to the Strategy speech flow (P9, each update
// as in MW). "Created" has no speech subscriber.
void DispatchSupport() {
    // NF10, nfsmw AIPursuit::OnDetached: the last active support vehicle gone (mNumSupportVehiclesActive 0) resets the
    // request, so the next support can be asked for (Rhinos too: until 2026-12-22 theirs ran out its duration).
    const int active = int(std::count_if(g_cops.begin(), g_cops.end(), [](const Cop& c) { return c.support; }));
    if (g_supportActive > 0 && active == 0) EndSupport("no support vehicle left");
    g_supportActive = active;
    SupportRequest* req = RequestSupport();
    if (!req || req->state != 1 || (!req->heavy && !req->leader)) return;
    g_copsNeedAt = g_now;   // (cars wanted: the pool is lent cars meanwhile)
    if (!req->heavy) {
        if (!AcquireLeaderCar(*req)) return;
        if (PlaceLeader(*req)) { nativespeech::BackupRequest(0x40); g_supportActive = 1; return; }
        nativespeech::BackupDenied(0x40);
        static double lastLog = -100;
        if (g_now - lastLog > 5.0) { lastLog = g_now; Log("NF10: no spot behind for Cross yet (ReqDenied 0x40)"); }
        return;
    }
    if (!AcquireHeavyCars(*req)) return;
    if (req->heavy->strategy == 4) {
        if (PursuitHasRoadblock()) return;
        if (BuildRoadblock(req)) { req->state = 2; req->duration = req->heavy->duration; }
        return;
    }
    static double lastDenied = -100;
    if (PlaceRhinos(*req)) return;
    nativespeech::BackupDenied(0x10);
    if (g_now - lastDenied > 5.0) { lastDenied = g_now; Log("support: no spot ahead for the Rhinos yet (ReqDenied 0x10)"); }
}

// MW 0x41F130 / 0x421560 + 0x418200, AIActionHeadOnRam::Execute: wanted speed 27.78 m/s (0x41DE38E4) and seek = the
// car's position + the intercept velocity (0x418200: in the target's ground frame, the time t >= 0 at which a car at its
// own speed s meets the target moving on at its velocity - the quadratic's smaller non-negative root, 0 without one -
// then (target + velocity x t - car) scaled to length s; none under 1e-5). Drive flags 7 (vt+0x2C). Returns the seek.
// MW frame (index 1 up): the solve uses x and z only.
mwai::V3 HeadOnRamSeek(const float* own, float ownSpeed, const float* tgt, const float* tv) {
    const float vt = sqrtf(tv[0] * tv[0] + tv[2] * tv[2] + 0.0f);
    float t = 0.0f;
    if (vt > 1e-5f) {   // 0x8910CC
        const float inv = 1.0f / vt;
        const float dx = tgt[0] - own[0], dy = tgt[1] - own[1], dz = tgt[2] - own[2];
        const float along = dx * (tv[0] * inv) + dy * 0.0f + dz * inv * tv[2];
        const float side = dx * (tv[2] * inv) + dy * 0.0f + dz * (-tv[0] * inv);
        const float a = vt * vt - ownSpeed * ownSpeed, b = along * vt, c = along * along + side * side;
        if (fabsf(a) <= 1e-5f) {
            if (fabsf(b) > 1e-5f) { const float tt = -(c / (b + b)); if (tt > 0.0f) t = tt; }
        } else {
            const float disc = b * b - c * a;
            if (disc >= 0.0f) {
                const float r = sqrtf(disc), t1 = (-b - r) * (1.0f / a), t2 = (r - b) * (1.0f / a);
                if (t1 >= 0.0f) t = t2 < 0.0f ? t1 : std::min(t1, t2);   // 0x401DA0
                else if (t2 >= 0.0f) t = t2;
            }
        }
    }
    const float ex = t * tv[0] + tgt[0] - own[0], ey = t * tv[1] + tgt[1] - own[1], ez = t * tv[2] + tgt[2] - own[2];
    const float el = sqrtf(ex * ex + ey * ey + ez * ez);
    mwai::V3 seek{own[0], own[1], own[2]};
    if (el > 1e-5f) { const float k = ownSpeed / el; seek.x += ex * k; seek.y += ey * k; seek.z += ez * k; }
    return seek;
}

// MW 0x42BFE0: keeps the patrol spawn segments of MW's road network (wroad) - per call 20 more segments are scanned
// (flags & 3 == 0, length >= 10 m) and one with an end within 400 + 50 m (0x90D640, 0x890DD0) of the camera + 1 s of
// the player's velocity goes into the 50-entry ring; 5 entries are checked and dropped once both ends are beyond that.
void UpdatePatrolSegments(const Vec3& cam) {
    const int count = int(wroad::g_segs.size());
    if (count <= 0) return;
    const Vec3 c{cam.x + g_vel.x, cam.y + g_vel.y, cam.z};
    const float radius = 400.0f + 50.0f;
    auto dist = [&](int node) {
        Vec3 q = FromMW(wroad::g_nodes[node].pos);
        float x = c.x - q.x, y = c.y - q.y, z = c.z - q.z;
        return sqrtf(x * x + y * y + z * z);
    };
    int end = std::min(g_patrolScan + 20, count);
    for (int i = g_patrolScan; i < end; ++i) {
        const wroad::Segment& sg = wroad::g_segs[i];
        if ((sg.flags & 3) || wroad::SegLength(sg) < 10.0f) continue;
        if (dist(sg.node[0]) <= radius || dist(sg.node[1]) <= radius) {
            g_patrolSegs[g_patrolSegNext++] = i;
            g_patrolSegCount = std::max(g_patrolSegCount, g_patrolSegNext);
            if (g_patrolSegNext > 49) g_patrolSegNext = 0;
        }
    }
    g_patrolScan = end >= count ? 0 : end;
    end = std::min(g_patrolPrune + 5, 50);
    for (int k = g_patrolPrune; k < end; ++k) {
        if (g_patrolSegs[k] < 0) continue;
        const wroad::Segment& sg = wroad::g_segs[g_patrolSegs[k]];
        if (dist(sg.node[0]) > radius && dist(sg.node[1]) > radius) g_patrolSegs[k] = -1;
    }
    g_patrolPrune = end > 49 ? 0 : end;
}

// MW 0x430D90: one patrol per call. Vehicle 0x426610 (0x419AE0's pick, none -> "copmidsize"), spot 0x42FA40: a random
// entry of the segment ring (U2 adaptation: MW also wants the segment's road record +6, U2's converted network has
// none, so every ring segment - a road, flags & 3 clear - counts), a lane by 0x419F40 (t = rand x 1/65536, lane =
// 0x76DCD0(counter++ % 0x76DD30)), a navigator there (0x777AB0) and its spot checked by 0x419FC0 in road mode (15 m
// clear). The patrol starts at rest at the navigator, facing its travel; AIGoalPatrol's AIActionTraffic drives it
// (DrivePatrol). U2's traffic goal 7 stays set so U2's own driver doesn't park it (goal 8 became 11, live test 1).
// U2 stand-in for MW's world test 0x727480(pos, 0xD) in the spot check 0x419FC0 (adaptation: U2 has no track path zone
// of that type, and MW's zones cover MW's map): the car's footprint at the spot (5 m along its travel, 2 m across, 1 m
// up) must not cross a U2 wall / locked-area barrier polygon (worldray flag 2). The converted road network runs through
// the barriers closing U2's locked areas; a patrol placed there stood in the wall (live 2026-10-27, 03E33B68 at
// 134 -161). Only streamed-in sections are known, so a spot in an unloaded section passes.
bool SpotInWall(const Vec3& p, float hx, float hy) {
    const Vec3 c{p.x, p.y, p.z + 1.0f}, along{hx * 2.5f, hy * 2.5f, 0.0f}, across{-hy, hx, 0.0f};
    return worldray::Hit(c - along, c + along, worldray::CAT_F2) || worldray::Hit(c - across, c + across, worldray::CAT_F2);
}

// U2 adaptation, with SpotInWall (live 2026-10-27: a lane whose probes hit no wall still ran through a building, the
// highway below it): the road surface must be there (a polygon within 1.5 m of the lane height) and nothing solid
// 0.8..4 m over it. 0 = fine, 1 = no ground, 2 = a ceiling.
int SpotNotOnRoad(const Vec3& p) {
    if (!worldray::Hit({p.x, p.y, p.z + 1.5f}, {p.x, p.y, p.z - 1.5f}, worldray::CAT_ALL)) return 1;
    if (worldray::Hit({p.x, p.y, p.z + 0.8f}, {p.x, p.y, p.z + 4.0f}, worldray::CAT_ALL)) return 2;
    return 0;
}

// MW 0x42FA40 (the spot part of the above): a random ring segment, a lane, a navigator there, the spot clear.
bool PatrolSpot(const Vec3& cam, std::shared_ptr<wroad::Nav>& nav, Vec3& p, float& hx, float& hy, int& seg, int& lane) {
    UpdatePatrolSegments(cam);
    if (g_patrolSegCount <= 0 || !wroad::Loaded()) return false;
    seg = g_patrolSegs[(Rand16() * g_patrolSegCount) >> 16];
    if (seg < 0) return false;
    float t = Rand16() * (1.0f / 65536.0f);   // 0x890980
    int lanes = wroad::TrafficLaneCount(seg);
    lane = wroad::NthTrafficLane(seg, int(g_laneCounter++ % unsigned(lanes > 0 ? lanes : 1)));
    nav = std::make_shared<wroad::Nav>();
    nav->EnableBuffer(true);
    nav->mode = 0;
    nav->PlaceInLane(seg, lane, t);
    if (!nav->valid) return false;
    p = FromMW(nav->pos);
    if (!SpotClear(p, cam, 15.0f)) return false;
    Vec3 f = FromMW(nav->fwd);
    float hl = hypotf(f.x, f.y);
    if (hl < 1e-3f) return false;
    hx = f.x / hl; hy = f.y / hl;
    {   // U2 adaptation (live 2026-10-27, 3rd patrol in the building at 134 -176: walls 11..26 m around it in 7 of 8
        // directions, floor at the lane height): a lane boxed in by barriers ahead and behind within 30 m is a closed-off
        // area, refused
        const Vec3 c{p.x, p.y, p.z + 1.0f}, ahead{hx * 30.0f, hy * 30.0f, 0.0f};
        if (worldray::Hit(c, c + ahead, worldray::CAT_F2) && worldray::Hit(c, c - ahead, worldray::CAT_F2)) {
            Log("patrol spot refused: lane boxed in by barriers ahead and behind at %.0f %.0f %.0f, segment %d lane %d", p.x, p.y,
                p.z, seg, lane);
            return false;
        }
    }
    if (SpotInWall(p, hx, hy)) {
        Log("patrol spot refused: in a wall / barrier at %.0f %.0f %.0f, segment %d lane %d (stand-in for 0x727480 0xD)",
            p.x, p.y, p.z, seg, lane);
        return false;
    }
    // U2 adaptation (live 2026-10-27: a patrol spawned inside a building on a segment whose other spots hit walls): the
    // lane is also probed at 5 points along the segment, refused if any lies in a wall / barrier.
    for (int k = 0; k <= 4; ++k) {
        wroad::Nav probe;
        probe.mode = 0;
        probe.PlaceInLane(seg, lane, k * 0.25f);
        if (!probe.valid) continue;
        Vec3 q = FromMW(probe.pos), g = FromMW(probe.fwd);
        float gl = hypotf(g.x, g.y);
        if (int why = SpotNotOnRoad(q)) {
            Log("patrol spot refused: %s at %.0f %.0f %.0f, segment %d lane %d", why == 1 ? "no road surface under the lane"
                : "the lane runs under something solid", q.x, q.y, q.z, seg, lane);
            return false;
        }
        if (gl > 1e-3f && SpotInWall(q, g.x / gl, g.y / gl)) {
            Log("patrol spot refused: lane runs into a wall / barrier at %.0f %.0f %.0f, segment %d lane %d", q.x, q.y, q.z,
                seg, lane);
            return false;
        }
    }
    return true;
}

bool SpawnPatrol(const Vec3& cam, const Vec3& fwd) {
    if (!wroad::Loaded()) return false;
    const mw::CopType* kind = PickPatrolType();
    const char* vehicle = kind ? kind->vehicle : "copmidsize";
    const int type = carpool::CopTypeByName(vehicle);
    if (type >= 0 && !carpool::ModelReady(type)) { carpool::RequestModel(type); return false; }
    std::shared_ptr<wroad::Nav> nav;
    Vec3 p;
    float phx, phy;
    int seg, lane;
    if (!PatrolSpot(cam, nav, p, phx, phy, seg, lane)) return false;
    int ride = -1;
    CarInfo* ci = PoolVehicle(type, cam, fwd, &ride);
    if (!ci) g_patrolNeedsCarAt = g_now;   // (RespawnCheckHook lends it a traffic car)
    if (!ci || !PutInPlay(*ci, ride, p, phx, phy)) return false;
    if (void* ai = CarAI(ci->car)) SetGoalType(ai, GOAL_TRAFFIC);
    g_patrols.push_back(ci->car);
    ci->patrol = true;
    g_patrolDrive.erase(ci->car);
    Log("patrol: %s %p at %.0f %.0f, %.0f m from the camera, segment %d lane %d (%d patrols)", vehicle, ci->car, p.x, p.y,
        hypotf(p.x - cam.x, p.y - cam.y), seg, lane, int(g_patrols.size()));
    worldray::Dump(p, {phx, phy, 0.0f});   // (test aid: the geometry around each patrol spot)
    return true;
}

// U2 stand-in for MW's vehicle radius (rigid body vt+0x14, not traced): half the CarTypeInfo +0x224 length
float CarHalfLength(void* car) {
    __try {
        BYTE* ride = *reinterpret_cast<BYTE**>(static_cast<BYTE*>(car) + 0x10);
        BYTE* types = Read<BYTE*>(kCarTypeTable);
        if (!ride || !types) return 2.5f;
        const int t = *reinterpret_cast<int*>(ride);
        if (t < 0 || t >= 64) return 2.5f;
        float l = reinterpret_cast<const float*>(types + t * kCarTypeStride + 0x224)[0] * 0.5f;
        return l > 1.0f && l < 8.0f ? l : 2.5f;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return 2.5f; }
}

// MW AIGoalPatrol (0x43B730: AIActionTraffic + AIActionTooDamaged) on the mod's driver. AIActionTraffic (ctor 0x41FE30,
// vt 0x89100C): begin 0x420180 = nav type 1 (traffic lane following, wroad 0x774C50), lane mask 1, ResetDriveToNav(2),
// nav point 0x411A70(30); slow / fast speeds +0x50 15.65 / +0x54 24.59 m/s (a fresh patrol has no wanted speed or
// target, so the attribute speeds aren't taken). Execute 0x411CF0 every update: L = clamp01(speed / 25) x 20 + 10 +
// speed x dt + radius (x 1 instead of the clamp with a buffer and +0x5C set); 0x411A70(L): when the nav (+0x98) lies
// less than L ahead along its direction, IncNavPosition(L - along, no wanted direction, L), then 0x776600(1); seek =
// the corner-cut point +0x164 when occluded, else the nav position; wanted speed 0x411820(speed, dt): +0x50 on roads
// with < 4 traffic lanes (0x76DD30), else +0x54, capped by the curvature 0x778910 at 1.6 g for a cop (driver class 2,
// 0x411878: 0x890624 x 9.8; 0.6 g, 0x89062C, for other drivers) and, for other drivers only, ramped from the current
// speed by 2 x dt (0x411A2C skips it for a cop; nfsmw AIActionTraffic::ComputeSpeed); no seek (nav invalid) -> 0. dt = the cop AI task's step: execute runs every
// 0.125 s (0x43B1C0 -> 0x43ADA0(0.125); 0.5 s until 2026-11-17), the drive step every tick: MW's pursuit class controllers (as the units) towards the seek
// point at the wanted speed. 0x411820's car-ahead slowdown (B23, 2026-10-26): when the nav is blocked by a car on its
// side (+0x55 buffer, +0x5C side, +0x60 clear), gap = |nav +0x158 - car position| - 2 x half length (vehicle vt+0x14)
// floored at 0; stopping distance = table 0x8EB394 (0x6533B0: 2 points, 3 m at 0 to 50 m at 80, linear) at
// max(mass (vt+0x18, kg) x 0.0005 ([0x891034]), 1) x speed; when the gap is shorter, wanted = min(clamp(the car
// ahead's speed along the road (nav +0x64) / stopping distance x gap, 0, wanted), speed). Not for cops (nfsmw
// AIActionTraffic): +0xB4 nPullOverState (only ShouldPullOver, always false, starts it), +0xAC mAccident (OnCollision
// skips cop drivers), +0x58 mIsTractor (doubles the mass), +0x4E mFixedSpeed (MSetTrafficSpeed only). AIActionTooDamaged:
// the wreck loop in UpdatePursuit.
// Test diagnostic (B23): the same heading wobble measure for patrols and U2's traffic (its own lane driver), as the
// baseline the patrols should match: yaw-rate reversals (|yaw rate| > 2 deg/s) per 2 s of driving above 20 km/h.
void WobbleStats(float dt) {
    struct W { float lastYaw = 0, lastRate = 0; bool has = false; };
    static std::map<void*, W> s_w;
    static float s_time[2] = {}, s_rev[2] = {};
    static double s_log = 0;
    if (dt <= 0.0f || dt > 0.1f) return;
    for (const auto& c : g_cars) {
        if (!c.car || !c.inWorld || c.cop || (!c.patrol && c.cls != 3)) continue;
        const BYTE* bd = ReadAt<const BYTE*>(c.car, kCarBody);
        const BYTE* rb = RigidBody(c.car);
        if (!bd) continue;
        const float* f = reinterpret_cast<const float*>(bd + 0x70);
        const float* v = rb ? reinterpret_cast<const float*>(rb + kRbVelocity) : reinterpret_cast<const float*>(bd + 0xC0);
        W& w = s_w[c.car];
        const float yaw = atan2f(f[1], f[0]);
        if (hypotf(v[0], v[1]) < 20.0f / 3.6f) { w.has = false; continue; }
        if (w.has) {
            float d = yaw - w.lastYaw;
            if (d > 3.14159f) d -= 6.28318f; else if (d < -3.14159f) d += 6.28318f;
            const float rate = d / dt * 57.29578f;
            const int k = c.patrol ? 1 : 0;
            s_time[k] += dt;
            if (fabsf(rate) > 2.0f) { if (rate * w.lastRate < 0.0f) s_rev[k] += 1.0f; w.lastRate = rate; }
        }
        w.lastYaw = yaw; w.has = true;
    }
    if (g_now - s_log > 10.0) {
        s_log = g_now;
        Log("wobble: traffic %.0f s driving, %.2f yaw reversals per 2 s; patrols %.0f s, %.2f per 2 s", s_time[0],
            s_time[0] > 0 ? s_rev[0] * 2.0f / s_time[0] : 0.0f, s_time[1], s_time[1] > 0 ? s_rev[1] * 2.0f / s_time[1] : 0.0f);
    }
}

// MW AIActionTraffic's navigation and wanted speed (begin 0x420180, execute 0x411CF0), shared by patrols (AIGoalPatrol,
// DrivePatrol) and pursuit units in search mode (AIGoalPursuit 0x43B800, DriveCop). targetDir: the MW-frame unit direction
// to the AI target, the wanted direction of 0x411A70's IncNavPosition (IVehicleAI vt+0x64 target; a patrol has none).
// searchSpeeds: the begin's attribute speeds (0x420180: age vt+0x84 > 0, in a pursuit (vt+0xA0), suspect out of sight
// (pursuit vt+0x28): the "default" pursuitlevels collection's SearchModeCityMPH / SearchModeHwyMPH (+0x8C / +0x94, 50 /
// 71 mph) x 0.44704 -> +0x50 / +0x54; else the ctor's 35 / 55 mph). stepDue: a drive step runs this frame (the B23 seek
// refresh). unit: for the log (-1 = a patrol).
void TrafficStep(void* carp, const CarInfo& ci, PatrolDrive& pd, const float* targetDir, bool searchSpeeds, bool stepDue, int unit) {
    BYTE* car = static_cast<BYTE*>(carp);
    BYTE* rb = RigidBody(carp);
    if (!rb || !pd.nav) return;
    char who[40];
    if (unit < 0) snprintf(who, sizeof who, "patrol %p", carp);
    else snprintf(who, sizeof who, "unit %d", unit);
    const float* pos = reinterpret_cast<const float*>(car + 0x60);
    const float* vel = reinterpret_cast<const float*>(rb + kRbVelocity);
    const float* fr = reinterpret_cast<const float*>(rb + kRbMatrix);
    float fl = hypotf(fr[0], fr[1]);
    const float hx = fl > 0.05f ? fr[0] / fl : 1.0f, hy = fl > 0.05f ? fr[1] / fl : 0.0f;
    float P[3], V[3], F[3];
    ToMWv(pos[0], pos[1], pos[2], P);
    ToMWv(vel[0], vel[1], vel[2], V);
    ToMWv(hx, hy, 0.0f, F);
    const float speed = sqrtf(vel[0] * vel[0] + vel[1] * vel[1] + vel[2] * vel[2]);   // vehicle vt+0x2C
    const float radius = CarHalfLength(carp);
    wroad::Nav& nav = *pd.nav;
    wroad::NavCar self{}, nearCars[32];
    int nearCount = NavCarOf(carp, &self) ? NavCarsNear(carp, pos, nearCars, 32) : 0;
    auto refreshSeek = [&](bool cornerCut) {   // nav update 0x776600(1), then the seek = the corner-cut point or the nav position
        nav.self = nearCount > 0 ? &self : nullptr;
        nav.others = nearCars;
        nav.otherCount = nearCount;
        nav.Update(true, P, V);
        nav.self = nullptr;
        nav.others = nullptr;
        nav.otherCount = 0;
        float fl3 = sqrtf(nav.fwd[0] * nav.fwd[0] + nav.fwd[1] * nav.fwd[1] + nav.fwd[2] * nav.fwd[2]);
        if (fl3 > 1e-6f) {   // 0x890518
            const float* q = cornerCut && nav.hasBuffer && (nav.sideL || nav.sideR) ? nav.aim : nav.pos;
            pd.seek[0] = q[0]; pd.seek[1] = q[1]; pd.seek[2] = q[2];
        }
    };
    auto navPoint = [&](float L) {   // 0x411A70
        if (!nav.atEnd) {
            float f[3] = {nav.fwd[0], nav.fwd[1], nav.fwd[2]};
            float fl3 = sqrtf(f[0] * f[0] + f[1] * f[1] + f[2] * f[2]);
            float along = fl3 > 1e-6f ? ((nav.pos[0] - P[0]) * f[0] + (nav.pos[1] - P[1]) * f[1] + (nav.pos[2] - P[2]) * f[2]) / fl3 : 0.0f;
            const float none[3] = {0, 0, 0};
            if (along < L) nav.Advance(L - along, targetDir ? targetDir : none, L);
        }
        refreshSeek(true);
    };
    if (!pd.begun) {   // 0x420180
        pd.begun = true;
        nav.navType = 1;
        nav.laneSel = 1;
        nav.ResetDriveTo(P, F, 2);
        if (searchSpeeds) { pd.slow = 50.0f * 0.44704f; pd.fast = 71.0f * 0.44704f; }   // 0x890958
        navPoint(30.0f);
        pd.nextThink = g_now;
        Log("%s: AIActionTraffic begin, nav %s segment %d lane %d, speeds %.0f / %.0f km/h", who, nav.valid ? "on" : "off road",
            nav.seg, int(nav.lane), pd.slow * 3.6f, pd.fast * 3.6f);
    }
    // execute 0x411CF0 with the cop AI task's step: AIVehiclePursuit's think task 0x43B1C0 -> 0x43ADA0(0.125), fixed
    // (nfsmw AIVehiclePursuit ctor). Until 2026-11-17 0.5 s, the rate of AIPerpVehicle (0x43CFF0, racers), not cops.
    // The 0.125 is a rate per sim step (SimTask::Run), so the step is 8 MW sim steps = 0.0444 s (0.125 s until 2026-12-05).
    if (g_now >= pd.nextThink) {
    const float tdt = g_cfg.copThinkInterval > 0.0f ? g_cfg.copThinkInterval : 8.0f / 180.0f;
    pd.nextThink = g_now + tdt;
    float c = speed / 25.0f;   // 0x401AE0(speed, 0, 25)
    c = c < 0.0f ? 0.0f : c > 1.0f ? 1.0f : c;
    if (nav.hasBuffer && nav.sideR) c = 1.0f;
    const float L = c * 20.0f + 10.0f + speed * tdt + radius;
    navPoint(L);
    // 0x411820
    float want = 0.0f;
    if (nav.valid && !nav.atEnd) {
        want = wroad::TrafficLaneCount(nav.seg) < 4 ? pd.slow : pd.fast;
        float curv = fabsf(nav.Curvature(P, V));
        pd.curv = curv;
        const float g = 1.6f * 9.8f;   // a cop: 0x890624 x 0x890D58 (0x4118D2)
        float k = g / (want * want);
        if (k <= curv) k = curv;
        float lim = sqrtf(g / k);
        if (lim <= want) want = lim;
        if (nav.hasBuffer && nav.sideR != 0 && !nav.f60) {   // car ahead
            const mwcars::CopCar* mw = nullptr;
            for (const auto& m : mwcars::kCopCars) if (!_stricmp(m.name, ci.model)) mw = &m;
            const float massKg = g_cfg.copMass > 0.0f ? g_cfg.copMass : mw ? mw->mass : 2200.0f;   // as MwImpactDamage
            const float ax = nav.apex[0] - P[0], ay = nav.apex[1] - P[1], az = nav.apex[2] - P[2];
            const float gap = std::max(sqrtf(ax * ax + ay * ay + az * az) - 2.0f * radius, 0.0f);
            const float x = std::max(massKg * 0.0005f, 1.0f) * speed * 0.0125f;   // table input / its step (80)
            const float stop = x <= 0.0f ? 3.0f : x >= 1.0f ? 50.0f : 3.0f + 47.0f * x;
            if (gap < stop) want = std::min(Clamp(nav.f64 / stop * gap, 0.0f, want), speed);
            pd.ahead = gap < stop ? gap : -1.0f;
        } else pd.ahead = -1.0f;
        // (no 2 x dt ramp: 0x411A2C skips it for a cop)
    }
    if (!nav.valid) want = 0.0f;   // no seek (+0x50 clear): vt+0x38(0)
    pd.want = want;
    }
    // the drive step every sim step (0x408690, 1/180 s; the mod 1/60, DriveStep()): MW's controllers towards the seek point at the wanted speed. B23
    // (2026-10-26): run at that rate, the outputs held between steps; per frame (~180 fps) GasBrake's per-call gas
    // integration ran 3x fast (gas pulsing 0 / 1) and the PIDs' 5-sample derivative means covered 28 ms instead of
    // 83 ms (steering jumps up to full lock on straight roads).
    // Gameplay adaptation (B23): before each step the nav is updated and the seek refreshed, as MW's generic steering
    // DoSteering 0x415290 does every tick for lane-following (traffic class) drivers; the cop class's 0x42A390 doesn't,
    // so MW refreshes a patrol's seek only in the 0.5 s execute. On U2's roads the corner-cut point (nav +0x164; its
    // lane span is the car's half width, MW 0x76F4A0 type 1) was the seek in ~72% of the executes, a median 6 m ahead:
    // above ~40 km/h the patrol passed it before the next execute and steered at full lock (hidden runs: full lock 5-7%
    // -> 0.2%, steering reversals 4-5% -> 0.1% of moving samples).
    // B23 (user's choice 2026-10-26): the per-step refresh takes the nav's look-ahead position (MW's seek without a
    // corner-cut point; the 0.5 s execute put it L >= 10 m + half length ahead). The execute still picks the corner-cut
    // point as MW, but the next step replaces it, so in effect the patrol steers at the look-ahead point. Per step, the corner-cut point was often < 6 m ahead on U2's roads: steering reversals 1.91 vs
    // 0.33 per 2 s (logs\2026-10-26-bg-patrolsway.log).
    if (stepDue && nav.valid) refreshSeek(false);
    {   // Adaptation (B23, live 13): at some junctions the nav's advance picks a segment leading back (seek suddenly
        // 150-170 deg behind, the patrol turned round into walls); the begin step 0x420180 again from the car's heading.
        const Vec3 s = FromMW(pd.seek);
        if (nav.valid && g_now - pd.lastReset > 1.0 && (s.x - pos[0]) * hx + (s.y - pos[1]) * hy < 0.0f && hypotf(s.x - pos[0], s.y - pos[1]) > 5.0f) {
            nav.ResetDriveTo(P, F, 2);
            // live 14: after a crash spin the car faced against a one-way carriageway; with no lane that way PickLane
            // took the other direction's lanes and the patrol drove against traffic -> the begin step facing back
            if (nav.valid && nav.TravelLaneCount(nav.seg, nav.dir) == 0) {
                const float B[3] = {-F[0], -F[1], -F[2]};
                nav.ResetDriveTo(P, B, 2);
                Log("%s: no lane facing that way on segment %d, nav turned to the traffic direction", who, nav.seg);
            }
            navPoint(30.0f);
            pd.nextThink = g_now;
            ++pd.resets;
            pd.lastReset = g_now;
            Log("%s: seek behind the car, nav reset (begin 0x420180), segment %d lane %d", who, nav.seg, int(nav.lane));
        }
    }
}

void DrivePatrol(void* carp, const CarInfo& ci, float dt) {
    if (dt <= 0 || dt > 0.2f || !wroad::Loaded()) return;
    BYTE* car = static_cast<BYTE*>(carp);
    PatrolDrive& pd = g_patrolDrive[carp];
    BYTE* rb = RigidBody(carp);
    if (!rb && PhysicsAvailable(carp)) { SetSimMode(carp, SIM_PHYSICS); rb = RigidBody(carp); }
    if (!rb || !car[kCarPhysicsAllowed]) return;
    if (!pd.nav) pd.nav = NewUnitNav(carp);
    const float kStep = DriveStep();
    pd.stepAcc = std::min(pd.stepAcc + dt, kDriveBacklog);
    TrafficStep(carp, ci, pd, nullptr, false, pd.stepAcc >= kStep, -1);
    const float* pos = reinterpret_cast<const float*>(car + 0x60);
    const float* vel = reinterpret_cast<const float*>(rb + kRbVelocity);
    const float* fr = reinterpret_cast<const float*>(rb + kRbMatrix);
    const float fl = hypotf(fr[0], fr[1]);
    const float hx = fl > 0.05f ? fr[0] / fl : 1.0f, hy = fl > 0.05f ? fr[1] / fl : 0.0f;
    const float speed = sqrtf(vel[0] * vel[0] + vel[1] * vel[1] + vel[2] * vel[2]);
    float want = pd.want;
    Vec3 seekU = FromMW(pd.seek);
    float dx = seekU.x - pos[0], dy = seekU.y - pos[1], dl = hypotf(dx, dy);
    if (dl < 0.5f) { dx = hx; dy = hy; }
    else { dx /= dl; dy /= dl; }
    pd.seekDist = dl;
    pd.seekAng = atan2f(hx * dy - hy * dx, hx * dx + hy * dy) * 57.29578f;
    const float spd = vel[0] * hx + vel[1] * hy;
    const float simNow = float(*reinterpret_cast<int*>(kSimTicks)) / 4000.0f;
    while (pd.stepAcc >= kStep) {
        pd.stepAcc -= kStep;
        pd.frac = pd.mw.Steer(hx, hy, dx, dy, speed, spd, want, false, kStep, simNow);
        pd.u = pd.mw.GasBrake(spd, want, false, kStep);
    }
    float frac = pd.frac, u = pd.u;
    // U2 adaptation (P3, user's choice 2026-10-25): the car brakes only when more than 1 m/s above the wanted speed (U2's
    // laggy, boosted cop throttle overshoots and MW's gas/brake then braked at U2's ~30 m/s^2). P3 was made against a
    // 1 m/s-per-think ramp that MW doesn't apply to cops (0x411A2C; removed 2026-11-15); the brake rule stays.
    if (u < 0.0f && spd - want < 1.0f) u = 0.0f;
    SetNavControls(carp, std::max(u, 0.0f), std::max(-u, 0.0f), 0.0f, frac * 0.7853982f * g_cfg.copSteerSign, false);
    pd.steer = frac * 45.0f;
    pd.dSteerLo = std::min(pd.dSteerLo, frac); pd.dSteerHi = std::max(pd.dSteerHi, frac);
    if (fabsf(frac) > 0.05f && frac * pd.dLastFrac < 0.0f) ++pd.dFlips;
    if (fabsf(frac) > 0.05f) pd.dLastFrac = frac;
    pd.dSlip = std::max(pd.dSlip, fabsf(vel[1] * hx - vel[0] * hy));
    pd.dVz = std::max(pd.dVz, fabsf(vel[2]));
    if (const BYTE* bd = ReadAt<const BYTE*>(carp, kCarBody)) pd.dUp = std::min(pd.dUp, reinterpret_cast<const float*>(bd + 0x90)[2]);
    if (g_now - pd.dLog > 2.0) {
        if (pd.dLog > 0)
            Log("sway patrol %p: steer %+.2f..%+.2f flips %d, slip max %.2f m/s, vz max %.2f, up.z min %.2f, speed %.0f want %.0f km/h, seek %.1f m",
                carp, pd.dSteerLo, pd.dSteerHi, pd.dFlips, pd.dSlip, pd.dVz, pd.dUp, spd * 3.6f, want * 3.6f, pd.seekDist);
        pd.dLog = g_now; pd.dSteerLo = 1; pd.dSteerHi = -1; pd.dSlip = 0; pd.dVz = 0; pd.dUp = 1; pd.dFlips = 0;
    }
}

// MW's unspawn (0x406450 + MUnspawnCop, reason 6) on U2: back to traffic, then U2's traffic hide (kTrafficHide: out of
// play, sim mode 0; the car is free again).
void UnspawnCar(void* car) {
    g_testCops.erase(car);
    copdamage::Reset(car);   // B28/NF1: an unspawned vehicle's damage goes with it (MW deletes the vehicle)
    HideCar(car);
    g_mwVehicles.erase(car);
}

// MW AICopManager 0x4314C0, every frame: patrols and unspawning.
// - Patrols wanted: the heat's NumPatrolCars (0x419910), 0 while a pursuit runs (+0x12C; its career exception
//   0x5FACD0 isn't mapped) or where the mod runs no pursuits (stand-in for +0x70 / +0x54); fewer -> 0x430D90.
// - Per active cop: off = 0x419E20, ok = vt+0x90(off). Wreck: unspawn when ok and destroyed over 3 s (0x890604).
//   Else unspawn when ok and off, but a unit in a pursuit (vt+0xA0) only while 375 m (helicopter 600) or more from the
//   suspect + 75 m along its direction (velocity over 1 m/s, else its facing). Everything goes where pursuits are off.
// - Patrols that see the suspect join through UpdatePursuit / UpdateIdle (MW: +0xC0 handed to the pursuit when cop
//   iface vt+0x2C, 0x409890: not in a pursuit and a valid target, set by CheckForPursuit 0x42F570 -> MwEngageTest).
// The lent traffic cars, every frame (UpdateCopManager): queued ones are hidden into the pool; a lent car nobody
// manages goes back to traffic once no cop needs a vehicle: its traffic model again (streamed in first if U2 dropped
// it), then U2's respawner places it like any hidden traffic car.
void UpdateLentTraffic(const Vec3& cam, const Vec3& fwd) {
    for (void* car : g_lendNext) {
        if (Managed(car) || g_lentTraffic.count(car)) continue;
        const int type = ReadTypeIndex(car, g_typePtrOffset, g_typeOffset);
        UnspawnCar(car);
        g_lentTraffic[car] = type;
        Log("pool: traffic car %p (type %d) lent to the cop pool", car, type);
    }
    g_lendNext.clear();
    if (CopsNeedVehicle() || PatrolNeedsCar()) return;
    for (auto it = g_lentTraffic.begin(); it != g_lentTraffic.end();) {
        void* car = it->first;
        if (Managed(car)) { ++it; continue; }
        // only out of view and away from the player: re-riding a car where it stood left an invisible collision body
        // there (live test 4); hidden again after the re-ride (SetRide builds a new body, which only HideCar disables: B92)
        const CarInfo* ci = InfoFor(car);
        if (ci && ci->inWorld && (!OffScreen(ci->pos, cam, fwd) || ci->dist < 150.0f)) { ++it; continue; }
        if (ReadTypeIndex(car, g_typePtrOffset, g_typeOffset) != it->second) {
            if (!carpool::ModelReady(it->second)) { carpool::RequestModel(it->second); ++it; continue; }
            if (!carpool::ReRide(car, it->second)) { ++it; continue; }
            UnspawnCar(car);
        }
        Log("pool: car %p back to traffic (type %d)", car, it->second);
        it = g_lentTraffic.erase(it);
    }
}

// ---- MW AITrafficManager (P11; nfsmw src/Speed/Indep/Src/AI/Activities/AITrafficManager.cpp, "AITM" lines below) ----
// Replaces U2's traffic respawner 0x42F910 in free roam (TrafficManagerOn; RespawnCheckHook then passes no car, so U2
// neither re-places nor hides traffic). MW's manager is a sim activity with a 0.5 s task (AITM 180, Update 0x439BB0).
// MW's vehicle list (cars attached to the manager, AITM 247) = U2's traffic cars (class 3, traffic driver) that the cop
// manager doesn't hold, have no cop model and aren't lent to the cop pool.
// MW "active" (IVehicle::IsActive) = spawned: U2 adaptation = not hidden by U2's traffic hide (driver +0x77D, 0x4020D0 /
// 0x409960) and in the world. U2 cars have no IsLoading state (models are streamed by U2's own streamer 0x412950).
struct TrafficPatternRecord { const char* vehicle; float rate; unsigned maxInstances, percent; };
// trafficpattern "default" (GLOBAL/attributes.bin, tools/dump_vault.py): SpawnTime 4, SpeedStreet 35, SpeedHighway 55
// (mph); records (vehicle, Rate, MaxInstances, Percent). MW's constructor sets it (AITM 178) and ChoosePattern keeps it
// where no TRACK_PATH_ZONE_TRAFFIC_PATTERN zone (0x4307C0: 0x727480(point, 9)) covers the cameras: U2 has none of MW's
// zones, so the default pattern is the one that applies (MW's own fallback).
const TrafficPatternRecord kTrafficDefault[] = {
    {"trafha", 3.0f, 0, 40}, {"trafpickupa", 3.0f, 0, 40}, {"trafnews", 10.0f, 1, 0}, {"traftaxi", 6.0f, 0, 20},
};
constexpr int kTrafficRecords = int(sizeof(kTrafficDefault) / sizeof(kTrafficDefault[0]));
constexpr float kTrafficSpeedStreet = 35.0f, kTrafficSpeedHighway = 55.0f, kMph2Mps = 0.44704f;   // MPH2MPS
// AITM 34-48 (Decl 169 / 176): Tables over density 0..1 (Table::GetValue 0x6533B0, linear between 11 points).
const float kTrafficOffScreenDistance[11] = {130, 120, 110, 100, 90, 80, 70, 60, 55, 45, 40};
const float kTrafficOffScreenTime[11] = {12, 10, 9, 8, 7, 6.5f, 6, 5.5f, 5, 4.5f, 4};
const float kTrafficDensitySpawnRates[11] = {0, 0.05f, 0.1f, 0.125f, 0.2f, 0.4f, 0.6f, 1, 3, 5, 8};
float TableValue(const float* t, float x) {   // Table(t, 11, 0, 1).GetValue(x)
    float f = Clamp(x, 0.0f, 1.0f) * 10.0f;
    int i = std::min(int(f), 9);
    return t[i] + (t[i + 1] - t[i]) * (f - i);
}

struct TrafficMgr {
    float patternTimer[kTrafficRecords] = {};   // +0x70 mPatternTimer (AITM 145)
    unsigned spawnIdx = 0;                      // +0x6C mSpawnIdx
    float taskTime = 0;                         // the 0.5 s task's elapsed time
    bool started = false;
    Vec3 lastCam{}; bool haveCam = false; Vec3 camVel{};   // traffic centre velocity (U2 adaptation, see FindSpawnPoint)
    std::map<void*, float> offscreen;           // IVehicle::GetOffscreenTime stand-in (TrafficInView)
    double nextLog = 0;
    int logged = 0;
} g_tm;
struct TrafficStats {   // telemetry, logged and cleared every 10 s
    int spawns = 0, failNeed = 0, failPoint = 0, failNav = 0, failLane = 0, failColl = 0, failNode = 0, failKey = 0,
        failCar = 0, failPlace = 0, unspawnOff = 0, unspawnWorld = 0, oncoming = 0, maxActive = 0, sumActive = 0,
        samples = 0, street = 0, highway = 0, coll[4] = {};
    float minDist = 1e9f, maxDist = 0, sumDist = 0, densityMin = 1, densityMax = 0;
} g_ts;

bool TrafficManagerOn() { return g_cfg.mwTraffic && g_allowedHere && wroad::Loaded(); }
bool TrafficHidden(void* car) {
    BYTE* ai = static_cast<BYTE*>(CarAI(car));
    return ai && ai[0x77D];
}
bool TrafficCar(const CarInfo& c) {   // in MW's manager list (see above)
    return c.car && c.cls == 3 && c.driverType == DRIVER_TRAFFIC && !c.copModel && !Managed(c.car) &&
           !g_lentTraffic.count(c.car);
}
bool VehicleActive(const CarInfo& c) { return c.car && c.inWorld && !TrafficHidden(c.car); }

// IModel::InView stand-in (U2 adaptation): any corner of the car's box (half length CarHalfLength, 1.2 m half width,
// 0..1.6 m up) inside the player view's frustum (view x projection, eViews[1] platform info +0x80, as ToScreen).
bool TrafficInView(void* car, const Vec3& p) {
    __try {
        if (!Read<BYTE>(kView1Active)) return false;
        const float* vp = Read<const float*>(kView1PlatInfo);
        if (!vp) return false;
        vp += 0x80 / 4;
        const float r = CarHalfLength(car);
        for (int k = 0; k < 8; ++k) {
            const Vec3 w{p.x + ((k & 1) ? r : -r), p.y + ((k & 2) ? r : -r), p.z + ((k & 4) ? 1.6f : 0.0f)};
            const float cw = w.x * vp[3] + w.y * vp[7] + w.z * vp[11] + vp[15];
            if (cw < 0.5f) continue;
            const float cx = w.x * vp[0] + w.y * vp[4] + w.z * vp[8] + vp[12], cy = w.x * vp[1] + w.y * vp[5] + w.z * vp[9] + vp[13];
            if (fabsf(cx) <= cw && fabsf(cy) <= cw) return true;
        }
        return false;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

// ComputeDensity (AITM 625, 0x41EC20): 0 while an NIS plays (INIS::Exists: the arrest scene or an NF11 moment scene) or
// while ICopMgr::IsCopRequestPending (0x426C10 = CopsNeedVehicle); roaming 1.0 (the mod runs it only in free roam:
// TrafficManagerOn); x0.75 while a pursuit exists (IPursuit::Count, search mode included).
float TrafficDensity() {
    if (arrest::Active() || arrest::MomentActive() || CopsNeedVehicle()) return 0.0f;
    float result = 1.0f;
    if (g_mode != Mode::Idle) result *= 0.75f;
    return result;
}

// U2's runtime route banks: count [0x88D218], banks 0x88D21C[i]; a bank's node count +0x34 (short), nodes of 0x38
// bytes from +0x8C (0x5D8C90); node: x +0, y +4, flags +0xC (bank index & 0x7FF -> table 0x88A334), height +0x12
// (short / 8 m, PlaceOnRoad 0x5FBED0), direction +0x18 / +0x1A (shorts); bank lane flags +0x84 (travel along the node
// direction, 4 lanes) / +0x88 (against it), lane id = 2 + k / 6 + k (0x410CA0, 0x42C950).
struct U2Node { BYTE* node = nullptr; BYTE* bank = nullptr; Vec3 pos{}; float d2 = 1e18f; };
U2Node NearestU2Node(const Vec3& p, float maxDist) {
    U2Node best;
    __try {
        const int nb = Read<int>(0x88D218);
        for (int b = 0; b < nb && b < 4096; ++b) {
            BYTE* bank = Read<BYTE*>(0x88D21C + b * 4);
            if (!bank) continue;
            const int n = ReadAt<short>(bank, 0x34);
            for (int i = 0; i < n; ++i) {
                BYTE* nd = bank + 0x8C + i * 0x38;
                const float x = ReadAt<float>(nd, 0), y = ReadAt<float>(nd, 4), z = ReadAt<short>(nd, 0x12) / 8.0f;
                const float dx = x - p.x, dy = y - p.y, d2 = dx * dx + dy * dy;
                if (d2 < best.d2 && d2 < maxDist * maxDist && fabsf(z - p.z) < 4.0f) {
                    best.node = nd; best.bank = bank; best.pos = {x, y, z}; best.d2 = d2;
                }
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) { best = U2Node{}; }
    return best;
}

// FindCollisions (AITM 436): no world height at the point (WCollisionMgr GetWorldHeightAtPointRigorous), a traffic
// centre within 150 m (distsq 22500, x/z = U2 x/y), or an active vehicle within 20 m (distsq 400). U2 adaptation of the
// height test: U2 streams its collision only near the player and drives far traffic in its lane modes (2 / 4) without
// it (2026-11-10 hidden run: most spots 150-250 m out had no streamed collision), so the height is the U2 route node's
// (FindSpawnPoint: a node within 30 m and 4 m of height, else no spawn).
int g_collWhy = 0;   // telemetry: 2 camera within 150 m, 3 a car within 20 m
bool TrafficCollisions(const Vec3& p, const Vec3& cam) {
    g_collWhy = 2;
    const float cx = cam.x - p.x, cy = cam.y - p.y;
    if (cx * cx + cy * cy < 22500.0f) return true;
    g_collWhy = 3;
    auto near20 = [&](const Vec3& q) { float dx = q.x - p.x, dy = q.y - p.y; return dx * dx + dy * dy < 400.0f; };
    if (g_playerCar && near20(g_playerPos)) return true;
    for (const auto& c : g_cars) if (VehicleActive(c) && near20(c.pos)) return true;
    g_collWhy = 0;
    return false;
}
void TrafficFailLog(const char* why, const Vec3& spawn, const Vec3& at, const Vec3& cam) {
    static int n = 0;
    if (n >= 25) return;
    ++n;
    Log("traffic: no spawn (%s): aim %.0f %.0f %.0f (%.0f m from the camera), at %.0f %.0f %.0f", why, spawn.x, spawn.y,
        spawn.z, Len2D(spawn - cam), at.x, at.y, at.z);
}

struct TrafficSpot { U2Node node; int lane = 0; float cruise = 0; Vec3 navPos{}; bool oncoming = false; };

// FindSpawnPoint (AITM 489, 0x437DC0) for the one traffic centre U2 has (U2 adaptation: MW's ITrafficCenter list =
// the player view's camera, 0x832E90 +0x40 / +0x50; its velocity = the camera's movement over the last frame).
bool FindSpawnPoint(const Vec3& cam, const Vec3& fwd, TrafficSpot& out) {
    // direction = basis.v2 turned about the up axis by (bRandom(2) - 1) x 0.125 turn (0x5CB420: x 2 pi) = +-45 deg
    const float angle = (Rand01() * 2.0f - 1.0f) * 0.125f * 6.2831853f;
    const float ca = cosf(angle), sa = sinf(angle);
    Vec3 dir{fwd.x * ca - fwd.y * sa, fwd.x * sa + fwd.y * ca, fwd.z};
    const float offset = (Rand01() * 2.0f - 1.0f) * 50.0f;
    const float camSpeed = g_tm.camVel.x * dir.x + g_tm.camVel.y * dir.y + g_tm.camVel.z * dir.z;
    const float dist = offset + 200.0f + std::max(camSpeed, 0.0f);
    const Vec3 spawn = cam + dir * dist;
    const float t = Clamp(camSpeed / 50.0f, 0.0f, 1.0f);   // UMath::Ramp(camera_speed, 0, 50)
    const float oncomingChance = 1.0f + (0.5f - 1.0f) * t;
    out.oncoming = Rand01() <= oncomingChance;
    if (out.oncoming) dir = dir * -1.0f;
    // nav.InitAtPoint(spawnpoint, direction, false, 1.0) = 0x7862D0
    float sp[3], dm[3];
    ToMWv(spawn.x, spawn.y, spawn.z, sp);
    ToMWv(dir.x, dir.y, dir.z, dm);
    wroad::Nav nav;
    nav.mode = 1;   // traffic (0x43A9A0)
    if (!nav.PlaceAt(sp, dm, false, 1.0f) || !nav.valid) { ++g_ts.failNav; TrafficFailLog("no road", spawn, spawn, cam); return false; }
    // CanTrafficSpawn (WRoadNetwork.cpp 3210): not a decision segment (connector), traffic allowed, one-way, traffic
    // lanes in the travel direction. U2's converted network carries only the connector and curve flags: NoTraffic /
    // OneWay come from U2's own lane flags below (U2 adaptation).
    const wroad::Segment& seg = wroad::g_segs[nav.seg];
    if ((seg.flags & wroad::kSegConnector) || nav.TravelLaneCount(nav.seg, nav.dir) <= 0) {
        ++g_ts.failNav;
        TrafficFailLog((seg.flags & wroad::kSegConnector) ? "decision segment" : "no traffic lane that way", spawn, FromMW(nav.pos), cam);
        return false;
    }
    // CheckRace: free roam (no race with a finish line) -> true
    out.navPos = FromMW(nav.pos);
    static const char* kWhy[] = {"", "", "camera within 150 m", "car within 20 m"};
    if (TrafficCollisions(out.navPos, cam)) { ++g_ts.failColl; ++g_ts.coll[g_collWhy]; TrafficFailLog(kWhy[g_collWhy], spawn, out.navPos, cam); return false; }
    // U2 adaptation: U2's traffic driver drives U2's route banks, not the converted network, so the car goes on the
    // runtime route node nearest the nav point, in a lane of the bank that runs the way MW's direction points
    // (bRandom(num_traffic_lanes) as CanTrafficSpawn, over U2's lane flags).
    out.node = NearestU2Node(out.navPos, 30.0f);
    if (!out.node.node) { ++g_ts.failNode; TrafficFailLog("no U2 route node within 30 m", spawn, out.navPos, cam); return false; }
    const float nx = ReadAt<short>(out.node.node, 0x18), ny = ReadAt<short>(out.node.node, 0x1A);
    const Vec3 travel = FromMW(nav.fwd);
    const bool along = nx * travel.x + ny * travel.y >= 0.0f;
    BYTE* laneBank = Read<BYTE*>(0x88A334 + (ReadAt<DWORD>(out.node.node, 0xC) & 0x7FF) * 4);
    if (!laneBank) laneBank = out.node.bank;
    int lanes[4], n = 0;
    for (int k = 0; k < 4; ++k) if (laneBank[0x84 + (along ? 0 : 4) + k]) lanes[n++] = k;
    if (!n) {
        ++g_ts.failLane;
        char why[96];
        sprintf_s(why, "no U2 lane %s the node direction (flags %02X%02X%02X%02X %02X%02X%02X%02X)", along ? "along" : "against",
                  laneBank[0x84], laneBank[0x85], laneBank[0x86], laneBank[0x87], laneBank[0x88], laneBank[0x89], laneBank[0x8A], laneBank[0x8B]);
        TrafficFailLog(why, spawn, out.node.pos, cam);
        static int dumps = 0;
        if (dumps < 4) {
            ++dumps;
            BYTE* nd = out.node.node;
            Log("traffic: lane dump: node %p flags %08X, bank %p, table entry %p; node +0x20: %02X %02X %02X %02X %02X %02X %02X %02X "
                "%02X %02X %02X %02X | +0x2C: %02X %02X %02X %02X %02X %02X %02X %02X; bank +0x80: %02X %02X %02X %02X %02X %02X %02X "
                "%02X %02X %02X %02X %02X", nd, ReadAt<DWORD>(nd, 0xC), out.node.bank, laneBank, nd[0x20], nd[0x21], nd[0x22],
                nd[0x23], nd[0x24], nd[0x25], nd[0x26], nd[0x27], nd[0x28], nd[0x29], nd[0x2A], nd[0x2B], nd[0x2C], nd[0x2D], nd[0x2E],
                nd[0x2F], nd[0x30], nd[0x31], nd[0x32], nd[0x33], out.node.bank[0x80], out.node.bank[0x81], out.node.bank[0x82],
                out.node.bank[0x83], out.node.bank[0x84], out.node.bank[0x85], out.node.bank[0x86], out.node.bank[0x87],
                out.node.bank[0x88], out.node.bank[0x89], out.node.bank[0x8A], out.node.bank[0x8B]);
        }
        return false;
    }
    out.lane = (along ? 2 : 6) + lanes[(Rand16() * n) >> 16];
    if (TrafficCollisions(out.node.pos, cam)) { ++g_ts.failColl; ++g_ts.coll[g_collWhy]; TrafficFailLog(kWhy[g_collWhy], spawn, out.node.pos, cam); return false; }
    // MSetTrafficSpeed(SpeedStreet, SpeedHighway): MW's traffic action takes street speed on roads with < 4 traffic
    // lanes, highway speed otherwise (0x411820 via 0x76DD30, as for patrols)
    out.cruise = (wroad::TrafficLaneCount(nav.seg) < 4 ? kTrafficSpeedStreet : kTrafficSpeedHighway) * kMph2Mps;
    const float d = Len2D(out.node.pos - cam);
    g_ts.minDist = std::min(g_ts.minDist, d); g_ts.maxDist = std::max(g_ts.maxDist, d); g_ts.sumDist += d;
    return true;
}

// NextSpawn (AITM 283, 0x426230): the next record (round robin from mSpawnIdx) whose timer is over its Rate.
// U2 adaptation: MaxInstances / Percent count vehicles of the record's MW model, which U2 doesn't have (see
// GetAvailableTrafficVehicle), so they aren't applied. Returns the record index or -1 (key 0).
int NextSpawn() {
    int key = -1;
    for (int i = 0; i < kTrafficRecords && key < 0; ++g_tm.spawnIdx, ++i) {
        g_tm.spawnIdx %= kTrafficRecords;
        const TrafficPatternRecord& r = kTrafficDefault[g_tm.spawnIdx];
        if (g_tm.patternTimer[g_tm.spawnIdx] > r.rate && r.rate > 0.0f) key = int(g_tm.spawnIdx);
    }
    return key;
}

// GetAvailableTrafficVehicle (AITM 306, 0x426380): an inactive vehicle of the record's model, else (after SpawnTime) a
// new instance. U2 adaptation: MW's trafficpattern vehicles are MW traffic models that U2 can't load; U2's streamer
// (0x412950 / 0x412BE0) keeps choosing the traffic models, so any inactive (hidden) U2 traffic car is taken, and U2
// can't create cars (no new instance, SpawnTime unused).
CarInfo* AvailableTrafficCar() {
    for (auto& c : g_cars)
        if (TrafficCar(c) && c.car != g_playerCar && TrafficHidden(c.car)) return &c;
    return nullptr;
}

// SpawnTraffic (AITM 336, 0x439A10). NeedsTraffic (AITM 393, 0x41EBD0): fewer than 20 active vehicles (IVehicle::Count
// minus the manager's inactive ones; U2: the player and every car in the world that isn't hidden). P7: MW PC's 20
// (speed.exe 0x41EC13 cmp eax, 0x14; [0x92CD24] - inactive); the GameCube source has 10, which the mod used before.
constexpr int kMwActiveVehicles = 20;
int ActiveVehicles() {
    int n = g_playerCar ? 1 : 0;
    for (const auto& c : g_cars) if (c.car != g_playerCar && VehicleActive(c)) ++n;
    return n;
}
bool SpawnTraffic(const Vec3& cam, const Vec3& fwd) {
    if (ActiveVehicles() >= kMwActiveVehicles) { ++g_ts.failNeed; return false; }
    TrafficSpot spot;
    if (!FindSpawnPoint(cam, fwd, spot)) { ++g_ts.failPoint; return false; }
    const int key = NextSpawn();
    if (key < 0) { ++g_ts.failKey; return false; }
    CarInfo* ci = AvailableTrafficCar();
    if (!ci) { ++g_ts.failCar; return false; }
    // ResetVehicleToRoadNav + SetSpawned + Activate + ITrafficAI::StartDriving(MPH2MPS(min(street, highway)) x 0.75)
    // + MSetTrafficSpeed. U2 adaptation: U2's own traffic placement 0x42C950 (stdcall: car, route node, 0, lane, cruise
    // -> driver +0x79C (read by driver vt+0x7C, capped at 55 mph 0x7845A4), start speed -> PlaceOnRoad / Car::Reset,
    // zone 0): goal 7, PlaceOnRoad 0x5FBED0, sim mode 2. Unhide first (U2's hidden-driver flags, as PlaceCar).
    const float start = std::min(kTrafficSpeedStreet, kTrafficSpeedHighway) * kMph2Mps * 0.75f;
    bool ok = false;
    __try {
        Unhide(static_cast<BYTE*>(ci->car));
        reinterpret_cast<void(__stdcall*)(void*, void*, int, int, float, float, int)>(0x42C950)(
            ci->car, spot.node.node, 0, spot.lane, spot.cruise, start, 0);
        ok = !TrafficHidden(ci->car);
    } __except (EXCEPTION_EXECUTE_HANDLER) { ok = false; }
    if (!ok) {
        HideCar(ci->car);
        ++g_ts.failPlace;
        return false;
    }
    g_tm.patternTimer[key] = 0.0f;   // AITM 383: the spawned record's timer restarts
    g_tm.offscreen[ci->car] = 0.0f;
    ci->inWorld = true;
    ci->pos = CarPos(ci->car);
    ++g_ts.spawns;
    if (spot.oncoming) ++g_ts.oncoming;
    if (spot.cruise < kTrafficSpeedHighway * kMph2Mps) ++g_ts.street; else ++g_ts.highway;
    if (g_tm.logged < 30) {
        ++g_tm.logged;
        Log("traffic: spawned %s %p (record %s) at %.0f %.0f %.1f, %.0f m from the camera (nav point %.1f m from the node, "
            "car %.1f m from it), lane %d, %s, cruise %.0f mph, %d active", ci->model, ci->car, kTrafficDefault[key].vehicle,
            ci->pos.x, ci->pos.y, ci->pos.z, Len2D(ci->pos - cam), sqrtf(spot.node.d2), Len2D(ci->pos - spot.node.pos),
            spot.lane, spot.oncoming ? "oncoming" : "same way", spot.cruise / kMph2Mps, ActiveVehicles());
    }
    return true;
}

// ValidateVehicle (AITM 584, 0x410B00): invalid when off the world (U2 adaptation: a car in physics, sim mode 1 / 3, with
// no collision under it, +0x5C0; U2's lane modes 2 / 4 run far traffic on its lanes without collision by design)
// or off-screen longer than TrafficOffScreenTime(density) and farther than TrafficOffScreenDistance(density) from the
// camera (Sim::DistanceToCamera, 3D); still valid while any part is in view (PartChecker). No trailers in U2.
bool ValidateVehicle(const CarInfo& c, float density, const Vec3& cam, bool* offWorld) {
    const int sim = ReadAt<int>(c.car, kCarSimMode);
    *offWorld = (sim == 1 || sim == SIM_PHYSICS) && !ReadAt<BYTE>(c.car, kCarPhysicsAllowed);
    bool invalid = *offWorld;
    if (!invalid && g_tm.offscreen[c.car] > TableValue(kTrafficOffScreenTime, density)) {
        const Vec3 d = c.pos - cam;
        invalid = sqrtf(d.x * d.x + d.y * d.y + d.z * d.z) > TableValue(kTrafficOffScreenDistance, density);
    }
    if (invalid && TrafficInView(c.car, c.pos)) return true;
    return !invalid;
}

// Every frame from UpdateCopManager: the traffic centre's velocity and each car's off-screen time; Update (AITM 655,
// 0x439BB0) every 0.5 s.
void UpdateTrafficManager(float dt, const Vec3& cam, const Vec3& fwd) {
    if (!TrafficManagerOn()) { g_tm.started = false; g_tm.haveCam = false; return; }
    if (!g_tm.started) {
        g_tm.started = true;
        // SetTrafficPattern (AITM 422): each record's timer starts at Rate x bRandom(1)
        for (int i = 0; i < kTrafficRecords; ++i) g_tm.patternTimer[i] = kTrafficDefault[i].rate * Rand01();
        g_tm.taskTime = 0;
        g_tm.nextLog = g_now + 10.0;
        Log("traffic: MW AITrafficManager on (U2's respawner held; %d route banks)", Read<int>(0x88D218));
    }
    if (dt > 0.0f) {
        if (g_tm.haveCam) {
            const Vec3 v = (cam - g_tm.lastCam) * (1.0f / dt);
            // a camera cut is no movement (U2 cameras jump; 100 m/s is beyond any car)
            g_tm.camVel = sqrtf(v.x * v.x + v.y * v.y + v.z * v.z) < 100.0f ? v : Vec3{0, 0, 0};
        }
        g_tm.lastCam = cam;
        g_tm.haveCam = true;
    }
    for (const auto& c : g_cars) {
        if (!TrafficCar(c) || !VehicleActive(c)) { if (c.car) g_tm.offscreen.erase(c.car); continue; }
        float& t = g_tm.offscreen[c.car];
        t = TrafficInView(c.car, c.pos) ? 0.0f : t + dt;
    }
    g_tm.taskTime += dt;
    if (g_tm.taskTime < 0.5f) return;
    const float taskDt = g_tm.taskTime;
    g_tm.taskTime = 0;
    const float density = TrafficDensity();
    g_ts.densityMin = std::min(g_ts.densityMin, density);
    g_ts.densityMax = std::max(g_ts.densityMax, density);
    if (density > 0.0f) {   // ChoosePattern: the default pattern (see kTrafficDefault)
        const float spawnTime = taskDt * TableValue(kTrafficDensitySpawnRates, density);
        for (float& t : g_tm.patternTimer) t += spawnTime;
        SpawnTraffic(cam, fwd);
    }
    for (auto& c : g_cars) {
        if (!TrafficCar(c) || !VehicleActive(c) || c.car == g_playerCar) continue;
        bool offWorld = false;
        if (!ValidateVehicle(c, density, cam, &offWorld)) {   // UnSpawn: U2's traffic hide
            HideCar(c.car);
            g_tm.offscreen.erase(c.car);
            ++(offWorld ? g_ts.unspawnWorld : g_ts.unspawnOff);
            continue;
        }
        // MW's traffic AI takes SpeedStreet / SpeedHighway by the road it is on (0x411820, < 4 traffic lanes = street);
        // U2 adaptation: U2's one cruise slot (driver +0x79C) is set to it every update.
        float p[3], h[3];
        ToMWv(c.pos.x, c.pos.y, c.pos.z, p);
        ToMWv(c.heading.x, c.heading.y, 0.0f, h);   // (weight 0: distance only; 0x785A00 reads the direction anyway)
        float onRoad[3], tt;
        const int seg = wroad::FindClosestSegment(p, h, 0.0f, false, onRoad, &tt);
        if (seg >= 0) {
            BYTE* ai = static_cast<BYTE*>(CarAI(c.car));
            if (ai) *reinterpret_cast<float*>(ai + 0x79C) =
                (wroad::TrafficLaneCount(seg) < 4 ? kTrafficSpeedStreet : kTrafficSpeedHighway) * kMph2Mps;
        }
    }
    const int active = ActiveVehicles();
    g_ts.maxActive = std::max(g_ts.maxActive, active);
    g_ts.sumActive += active;
    ++g_ts.samples;
    if (g_now >= g_tm.nextLog) {
        g_tm.nextLog = g_now + 10.0;
        int traffic = 0, hidden = 0;
        for (const auto& c : g_cars) if (TrafficCar(c) && c.car != g_playerCar) ++(VehicleActive(c) ? traffic : hidden);
        Log("traffic: density %.2f..%.2f | active vehicles avg %.1f max %d (traffic %d, inactive %d, lent %d) | spawned %d"
            " (oncoming %d, street %d, highway %d), dist %.0f..%.0f avg %.0f | no spawn: need %d, point %d [nav %d, coll %d,"
            " (camera %d, car %d), node %d, lane %d], key %d, car %d, place %d | unspawned off-screen %d, off-world %d",
            g_ts.densityMin, g_ts.densityMax, g_ts.samples ? float(g_ts.sumActive) / g_ts.samples : 0.0f, g_ts.maxActive,
            traffic, hidden, int(g_lentTraffic.size()), g_ts.spawns, g_ts.oncoming, g_ts.street, g_ts.highway,
            g_ts.spawns ? g_ts.minDist : 0.0f, g_ts.maxDist, g_ts.spawns ? g_ts.sumDist / g_ts.spawns : 0.0f, g_ts.failNeed,
            g_ts.failPoint, g_ts.failNav, g_ts.failColl, g_ts.coll[2], g_ts.coll[3], g_ts.failNode, g_ts.failLane, g_ts.failKey, g_ts.failCar,
            g_ts.failPlace, g_ts.unspawnOff, g_ts.unspawnWorld);
        g_ts = TrafficStats{};
    }
}

// B12 diagnostic: a traffic car (class 3, not the cop manager's) standing still (< 1 m/s) for 5 s is logged once per
// stop with U2's state: sim mode +0x28, driver type +0x24, goal (driver +0x6FC), +0x430, crash fields +0x974 / +0x998.
void TraceStoppedTraffic() {
    static std::map<void*, double> since;
    static std::map<void*, bool> logged;
    for (const auto& c : g_cars) {
        if (!c.car || !c.inWorld || c.cls != 3 || Managed(c.car) || c.speed >= 1.0f || c.dist > 500.0f) {
            if (c.car) { since.erase(c.car); logged.erase(c.car); }
            continue;
        }
        auto it = since.find(c.car);
        if (it == since.end()) { since[c.car] = g_now; continue; }
        if (g_now - it->second < 5.0 || logged[c.car]) continue;
        logged[c.car] = true;
        BYTE* car = static_cast<BYTE*>(c.car);
        void* drv = ReadAt<void*>(car, 0x2C);
        Log("stopped traffic %p: %.0f m, sim %d, driver type %d, goal %d, +0x430 %.2f, +0x974 %d, +0x998 %d, body %p, %s",
            c.car, c.dist, ReadAt<int>(car, kCarSimMode), ReadAt<int>(car, 0x24), drv ? ReadAt<int>(drv, 0x6FC) : -1,
            ReadAt<float>(car, 0x430), ReadAt<int>(car, 0x974), ReadAt<int>(car, 0x998), RigidBody(c.car), c.model);
    }
}

// NF11: MW AICopManager::MessageBreakerStopCops (0x439E60): a breaker fell -> zone {position, radius, end time = Sim
// time (0x6E8DE0) + duration}. g_now is U2's sim clock (Speedbreaker slows it, as MW's).
void BreakerStopCops(const Vec3& pos, float radius, float duration) {
    g_breakerZones.push_back({pos, radius, g_now + duration});
    Log("NF11 breaker zone: %.1f %.1f %.1f radius %.1f m for %.1f s (%d zones)", pos.x, pos.y, pos.z, radius, duration,
        int(g_breakerZones.size()));
}

// A cop vehicle that isn't a pursuit unit (patrol, fleeing unit) destroyed by a breaker: it becomes a wreck. MW
// Destroy()s it like any cop (IDamageable vt+0x1C); the bounty / count belong to the pursuit's cop-destroyed handler
// (0x418F30), which isn't reached for cars outside the pursuit (fleeing units: untraced). U2 adaptation: a patrol's U2
// goal is set to park (11) so U2's traffic driver doesn't drive the wreck on.
void WreckOutsidePursuit(void* car, const char* what) {
    const CarInfo* ci = InfoFor(car);
    copdamage::Destroy(car, false);   // B28/NF1: MW Destroy() (a breaker), every zone level 6
    g_wrecks.push_back({car, ci ? ci->pos : Vec3{}});
    if (void* ai = CarAI(car)) if (!strcmp(what, "patrol")) SetGoalType(ai, GOAL_PARK);
    Log("NF11 breaker: %s %p destroyed (outside the pursuit: no bounty)", what, car);
}

// NF11: MW AICopManager::ApplyBreakerZones (0x42E930, first step of the cop manager's simulate task 0x43EF00): with any
// zone, every AI cop vehicle (list +0xC8) that isn't destroyed (vt+0x7C) is Destroy()ed (0x405000 vt+0x1C) when its XZ
// distance (U2: XY) to a zone centre is under the radius; then zones whose end time passed are erased.
void ApplyBreakerZones() {
    if (g_breakerZones.empty()) return;
    auto inZone = [](void* car) {
        const Vec3 p = CarPos(car);
        for (const auto& b : g_breakerZones) if (Len2D(p - b.pos) < b.radius) return true;
        return false;
    };
    for (size_t i = 0; i < g_cops.size();) {
        if (g_cops[i].car && inZone(g_cops[i].car)) { DestroyCop(i, "pursuit breaker"); continue; }
        ++i;
    }
    for (auto& rbk : g_roadblocks)
        for (size_t k = 0; k < rbk.cars.size();) {
            void* car = rbk.cars[k];
            if (!inZone(car)) { ++k; continue; }
            Cop dead = g_rbCops[car];
            if (!dead.car) { dead.car = car; dead.roadblock = true; dead.unit = 10 + int(ReadAt<short>(car, 8)) * 3; }
            if (const CarInfo* ci = InfoFor(car)) { dead.kind = KindOf(*ci); dead.typeName = dead.kind ? dead.kind->display : "UNIT"; }
            g_rbCops.erase(car);
            ++rbk.destroyed;   // P9: AIPursuit::IncNumCopsDestroyed while it is still a member (IsComprisedOf)
            rbk.cars.erase(rbk.cars.begin() + k);
            AwardDestroyed(dead, "pursuit breaker");
        }
    for (size_t i = 0; i < g_fleeingCops.size();) {
        Cop& c = g_fleeingCops[i];
        if (!c.car || !inZone(c.car)) { ++i; continue; }
        SetReactionScale(c, 1.0f);
        void* car = c.car;
        g_fleeingCops.erase(g_fleeingCops.begin() + i);
        WreckOutsidePursuit(car, "fleeing unit");
    }
    for (size_t i = 0; i < g_patrols.size();) {
        void* car = g_patrols[i];
        if (!inZone(car)) { ++i; continue; }
        g_patrols.erase(g_patrols.begin() + i);
        g_patrolDrive.erase(car);
        WreckOutsidePursuit(car, "patrol");
    }
    const size_t before = g_breakerZones.size();
    g_breakerZones.erase(std::remove_if(g_breakerZones.begin(), g_breakerZones.end(),
        [](const BreakerZone& b) { return b.endTime < g_now; }), g_breakerZones.end());
    if (g_breakerZones.size() != before) Log("NF11 breaker zone expired (%d left)", int(g_breakerZones.size()));
}

void UpdateBreakers(float dt);   // NF11 (defined with the breaker drawing)
void PlayBreakerMoment(const mw::BreakerRecord& r, const Vec3& pos);   // NF11 EMomentStrm (defined with the textures)
void TickBreakerStream();
void UpdateCopManager(float dt) {
    TraceStoppedTraffic();
    ApplyBreakerZones();   // MW 0x43EF00 order: before patrols, pursuits, roadblocks and spawns
    Vec3 cam, fwd;
    static double lastCamLog = -100;
    if (!CameraPos(&cam, &fwd)) {
        if (g_now - lastCamLog > 30.0) { lastCamLog = g_now; Log("cop manager: no active player view"); }
        return;
    }
    UpdateLentTraffic(cam, fwd);
    UpdateTrafficManager(dt, cam, fwd);   // P11 MW AITrafficManager (its own 0.5 s task)
    if (g_now - lastCamLog > 30.0) {   // the camera stand-in checked against the player car
        lastCamLog = g_now;
        Log("camera %.0f %.0f %.0f (%.1f m from the player car), forward %.2f %.2f %.2f (dot heading %.2f); %d patrols, %d active",
            cam.x, cam.y, cam.z, Len2D(cam - g_playerPos), fwd.x, fwd.y, fwd.z, Dot2D(fwd, g_heading), int(g_patrols.size()),
            ActiveCopVehicles());
    }
    for (auto it = g_mwVehicles.begin(); it != g_mwVehicles.end();) {   // forget cars the manager no longer has
        if (!Managed(it->first)) it = g_mwVehicles.erase(it);
        else { it->second.age += dt; ++it; }   // 0x42AA80: +0xB0 += dt
    }
    // MW AIActionTooDamaged (nfsmw AIActionTooDamaged.cpp; AIACTION_SCORE_HIGH in every cop goal, attemptable once the
    // vehicle IsDestroyed; its begin ends the vehicle's pursuit: LeavePursuit): gas, brake, steering, handbrake 0, and
    // brake 0.25 while not InShock and the speed in the ground plane is >= 2.5 m/s. Shock recovers by dt / SHOCK_TIME 3 s.
    for (auto& w : g_wrecks) {
        w.destroyedFor += dt;
        w.shock = std::max(w.shock - dt / 3.0f, 0.0f);
        Vec3 v{};
        if (!InfoFor(w.car) || !BodyVelocity(w.car, &v)) continue;
        SetNavControls(w.car, 0.0f, w.shock <= 0.0f && hypotf(v.x, v.y) >= 2.5f ? 0.25f : 0.0f, 0.0f, 0.0f, false);
    }
    for (auto& c : g_cops) c.shock = std::max(c.shock - dt / 3.0f, 0.0f);
    {   // GetOffscreenTime of the cop cars (0x410E70's 5 s), on the traffic manager's InView stand-in
        std::map<void*, float> next;
        auto track = [&](void* car) { const CarInfo* ci = InfoFor(car); if (ci && ci->inWorld) next[car] = TrafficInView(car, ci->pos) ? 0.0f : g_copOffscreen[car] + dt; };
        for (const auto& c : g_cops) track(c.car);
        for (void* car : g_patrols) track(car);
        for (const auto& r : g_roadblocks) for (void* car : r.cars) track(car);
        g_copOffscreen.swap(next);
    }
    // NF2: during the arrest NIS MW's VehicleSpawningEnabled(1) is false (ArrestNisHolds): every branch below that unspawns
    // on !allowed removes the units, stop-short units, fleeing units, patrols, wrecks and roadblock cars on this update
    // (MW: the cop manager's next 0.5 s task run; the mod's cop manager runs every frame)
    const bool nisHold = ArrestNisHolds();
    // B117: and while the cop lockout runs (0x410E20: [+0x58] > 0 -> false)
    const bool allowed = (g_allowedHere || g_forced) && !nisHold && !(g_lockout > 0.0f && g_mode == Mode::Idle);
    {
        static bool s_held = false;
        if (nisHold && !s_held)
            Log("NF2 arrest NIS: MW VehicleSpawningEnabled(1) false -> every active cop removed (%d units, %d stop-short, %d fleeing, "
                "%d patrols, %d wrecks, %d roadblock cars)", int(g_cops.size()), int(g_stopShort.size()), int(g_fleeingCops.size()),
                int(g_patrols.size()), int(g_wrecks.size()), RoadblockCars());
        s_held = nisHold;
    }
    // patrols U2 took out of play (parked, frozen, moved) are no longer patrols
    g_patrols.erase(std::remove_if(g_patrols.begin(), g_patrols.end(), [](void* car) {
        const CarInfo* ci = InfoFor(car);
        if (ci && ci->usable && !ci->cop) return false;
        if (ci && !ci->cop) Log("patrol %p taken out of play by U2", car);
        if (!ci || !ci->cop) g_testCops.erase(car);
        return true;
    }), g_patrols.end());
    // MW AIGoalPatrol: every patrol drives with AIActionTraffic (DrivePatrol); a car that left the patrols drops its state
    for (auto it = g_patrolDrive.begin(); it != g_patrolDrive.end();) it = IsPatrol(it->first) ? std::next(it) : g_patrolDrive.erase(it);
    for (auto it = g_unitTraffic.begin(); it != g_unitTraffic.end();)   // a unit that left the pursuit drops its traffic state
        it = std::any_of(g_cops.begin(), g_cops.end(), [&](const Cop& u) { return u.car == it->first && u.trafficAction; })
                 ? std::next(it) : g_unitTraffic.erase(it);
    if (g_cfg.copPhysicsDriving)
        for (void* car : g_patrols)
            if (const CarInfo* ci = InfoFor(car)) DrivePatrol(car, *ci, dt);
    WobbleStats(dt);
    // diagnostic (B18, patrol spin-outs; B23): each patrol's first 20 s every 0.25 s, then every 2 s: U2's controls
    // (navigator +0x1E0 steer, +0x20C gas, +0x214 brake), speed, heading against its velocity, road offset, U2 goal
    {
        static std::map<void*, double> s_since, s_lastLate;
        static double s_last = 0;
        for (auto it = s_since.begin(); it != s_since.end();) it = IsPatrol(it->first) ? std::next(it) : s_since.erase(it);
        for (auto it = s_lastLate.begin(); it != s_lastLate.end();) it = IsPatrol(it->first) ? std::next(it) : s_lastLate.erase(it);
        bool tick = g_now - s_last >= 0.25;
        if (tick) s_last = g_now;
        for (void* car : g_patrols) {
            auto f = s_since.find(car);
            if (f == s_since.end()) f = s_since.emplace(car, g_now).first;
            const CarInfo* ci = InfoFor(car);
            BYTE* nav = ReadAt<BYTE*>(car, 0x30);
            if (!tick || !ci || !nav) continue;
            {   // B126: a patrol that should drive and stands: what is around it
                static std::map<void*, double> s_stood, s_said;
                auto pd = g_patrolDrive.find(car);
                const bool stands = ci->speed < 0.5f && pd != g_patrolDrive.end() && pd->second.want > 2.0f && g_now - f->second > 5.0;
                if (!stands) s_stood.erase(car);
                else if (!s_stood.count(car)) s_stood[car] = g_now;
                else if (g_now - s_stood[car] > 2.0 && g_now - s_said[car] > 15.0) {
                    s_said[car] = g_now;
                    LogStuckAround("patrol stands", car, ci->pos);
                }
            }
            if (g_now - f->second > 20.0) {
                double& late = s_lastLate[car];
                if (g_now - late < 2.0) continue;
                late = g_now;
            }
            BYTE* rb = RigidBody(car);
            const float* v = rb ? reinterpret_cast<float*>(rb + 0xA0) : nullptr;
            void* ai = CarAI(car);
            void* goal = ai ? AIGoal(ai) : nullptr;
            float slip = 0;
            if (v && hypotf(v[0], v[1]) > 1.0f)
                slip = atan2f(ci->heading.x * v[1] - ci->heading.y * v[0], ci->heading.x * v[0] + ci->heading.y * v[1]) * 57.3f;
            auto pdi = g_patrolDrive.find(car);
            if (pdi != g_patrolDrive.end() && pdi->second.nav)
                Log("patrol trace %p nav type %d seg %d lane %d off %.1f valid %d end %d want %.0f km/h curv %.4f side L/R %d %d margin %.1f ahead %.1f seek %.0f m %+.0f deg",
                    car, pdi->second.nav->navType, pdi->second.nav->seg, int(pdi->second.nav->lane), pdi->second.nav->laneOff,
                    int(pdi->second.nav->valid), int(pdi->second.nav->atEnd), pdi->second.want * 3.6f, pdi->second.curv,
                    pdi->second.nav->sideL, pdi->second.nav->sideR, pdi->second.nav->margin, pdi->second.ahead,
                    pdi->second.seekDist, pdi->second.seekAng);
            Log("patrol trace %p t %.2f pos %.1f %.1f %.1f spd %.0f km/h steer %+.1f deg gas %.2f brake %.2f slip %+.0f deg"
                " road off %.1f goal %d sim %d", car, g_now - f->second, ci->pos.x, ci->pos.y, ci->pos.z, ci->speed * 3.6f,
                *reinterpret_cast<short*>(nav + 0x1E0) * (360.0f / 65536.0f), *reinterpret_cast<float*>(nav + 0x20C),
                *reinterpret_cast<float*>(nav + 0x214), slip, roads::OffRoadBy(ci->pos.x, ci->pos.y, ci->pos.z),
                goal ? ReadAt<int>(goal, 0x14) : -1, ReadAt<int>(car, kCarSimMode));
        }
    }
    int want = H().numPatrolCars;
    if (g_mode != Mode::Idle || !allowed) want = 0;
    if (int(g_patrols.size()) < want && ActiveCopVehicles() < kMaxCopsInWorld) SpawnPatrol(cam, fwd);

    // the suspect's direction for the live-unit rule
    Vec3 sdir = g_heading;
    if (Len2D(g_vel) > 1.0f) sdir = g_vel * (1.0f / Len2D(g_vel));
    const Vec3 ahead{g_playerPos.x + sdir.x * 75.0f, g_playerPos.y + sdir.y * 75.0f, g_playerPos.z};
    auto check = [&](void* car, bool* off) -> MwVehicle* {
        const CarInfo* ci = InfoFor(car);
        if (!ci || !ci->inWorld) return nullptr;
        *off = OffScreen(ci->pos, cam, fwd);
        return &g_mwVehicles[car];
    };
    for (size_t i = 0; i < g_wrecks.size();) {
        bool off = false;
        MwVehicle* v = check(g_wrecks[i].car, &off);
        if (!v) {   // U2 already took the car out of the world
            Log("wreck %p: U2 took it out of the world (sim %d)", g_wrecks[i].car, ReadAt<int>(g_wrecks[i].car, kCarSimMode));
            copdamage::Reset(g_wrecks[i].car);   // B28/NF1
            g_wrecks.erase(g_wrecks.begin() + i);
            continue;
        }
        // live test 6 diagnostic: a flipped wreck vanished in view while it stayed in the world (sim 3, ~60 m)
        if (const CarInfo* wi = InfoFor(g_wrecks[i].car); wi && wi->dist < 200.0f && g_now - g_wrecks[i].lastLog > 1.0) {
            g_wrecks[i].lastLog = g_now;
            Vec3 d = wi->pos - cam;
            const float l = std::max(1e-3f, sqrtf(d.x * d.x + d.y * d.y + d.z * d.z));
            BYTE* wc = static_cast<BYTE*>(g_wrecks[i].car);
            Log("wreck %p: pos %.0f %.0f %.1f, %.0f m, camera dot %.2f, off %d, sim %d, body %p, rigid %p, coll %d, model %s",
                wc, wi->pos.x, wi->pos.y, wi->pos.z, wi->dist, (d.x * fwd.x + d.y * fwd.y + d.z * fwd.z) / l, int(off),
                ReadAt<int>(wc, kCarSimMode), ReadAt<void*>(wc, kCarBody), RigidBody(wc), int(wc[kCarPhysicsAllowed]), wi->model);
        }
        // MW's rule (0x4314C0 at 0x4316AA, checked 2026-12-13): IVehicle vt+0x7C destroyed -> unspawned only when off
        // screen with unspawn permission (0x419E20 / IVehicleAI vt+0x90 = 0x408A20) and destroyed time vt+0x60 > 3.0 s
        // ([0x890604]); until then the wreck stays as a dead car (DestroyCop: AIActionTooDamaged, lights off).
        if (!allowed || (off && UnspawnAllowed(*v, off) && g_wrecks[i].destroyedFor > 3.0f)) {
            Log("unspawn: wreck %p (%.0f s after it was destroyed)", g_wrecks[i].car, g_wrecks[i].destroyedFor);
            UnspawnCar(g_wrecks[i].car);
            g_wrecks.erase(g_wrecks.begin() + i);
            continue;
        }
        ++i;
    }
    for (size_t i = 0; i < g_cops.size();) {
        if (arrest::OwnsCar(g_cops[i].car)) { ++i; continue; }   // B40: the scene's ZPM_Cop1 (MW's NIS cop1, not in AICopManager's list)
        bool off = false;
        MwVehicle* v = check(g_cops[i].car, &off);
        bool go = !allowed;
        if (v && UnspawnAllowed(*v, off) && off) {
            const CarInfo* ci = InfoFor(g_cops[i].car);
            Vec3 d = ci->pos - ahead;
            go = sqrtf(d.x * d.x + d.y * d.y + d.z * d.z) >= 375.0f;   // 0x891984 (helicopter 0x891988: none in the mod)
        }
        if (go) {
            Log("unspawn: unit %d (%.0f m from the suspect, age %.0f s)", g_cops[i].unit, g_cops[i].dist, v ? v->age : -1.0f);
            Release(g_cops[i], true);
            UnspawnCar(g_cops[i].car);
            LeavePursuit(g_cops[i]);
            g_cops.erase(g_cops.begin() + i);
            continue;
        }
        ++i;
    }
    if (nisHold) {   // NF2: the bust's AIGoalStopShort units (MW: still pursuit units, removed by UpdatePatrols with the rest)
        for (auto& c : g_stopShort) {
            if (arrest::OwnsCar(c.car)) continue;
            Log("unspawn: stop-short unit %d (%.0f m, arrest NIS)", c.unit, c.dist);
            Release(c, InfoFor(c.car) != nullptr);
            UnspawnCar(c.car);
            g_mwVehicles.erase(c.car);
        }
        g_stopShort.clear();
    }
    for (size_t i = 0; i < g_fleeingCops.size();) {
        bool off = false;
        MwVehicle* v = check(g_fleeingCops[i].car, &off);
        if (!allowed || (v && UnspawnAllowed(*v, off) && off)) {
            Log("unspawn: fleeing unit %d (%.0f m)", g_fleeingCops[i].unit, g_fleeingCops[i].dist);
            Release(g_fleeingCops[i], true);
            UnspawnCar(g_fleeingCops[i].car);
            g_fleeingCops.erase(g_fleeingCops.begin() + i);
            continue;
        }
        ++i;
    }
    for (size_t i = 0; i < g_patrols.size();) {
        bool off = false;
        MwVehicle* v = check(g_patrols[i], &off);
        if (!allowed || (v && UnspawnAllowed(*v, off) && off)) {
            const CarInfo* ci = InfoFor(g_patrols[i]);
            Log("unspawn: patrol %p (%.0f m)", g_patrols[i], ci ? ci->dist : -1.0f);
            UnspawnCar(g_patrols[i]);
            g_patrols.erase(g_patrols.begin() + i);
            continue;
        }
        ++i;
    }
    UpdateRoadblocks(cam, fwd, allowed);   // NF6
    UpdateNativeSpeech();                  // P9
    for (auto& c : g_cars) c.patrol = !c.cop && IsPatrol(c.car);
    // U2's traffic drives police-slot cars on its own: one nobody here uses goes back to the pool once off-screen
    static double lastParkLog = -100;
    for (auto& c : g_cars) {
        // frozen ones too (live42: units released at a garage entry stay frozen, sim 0, and are still drawn as static cars)
        if (!c.car || !c.copModel || !c.inWorld || Managed(c.car)) continue;
        if (!OffScreen(c.pos, cam, fwd)) continue;
        if (g_now - lastParkLog > 5.0) { lastParkLog = g_now; Log("pool: police car %p (%s, %.0f m) out of U2's traffic", c.car, c.model, c.dist); }
        UnspawnCar(c.car);
        c.usable = false;
    }
}

// P10 part 2: MW AIPursuit +0x150 (0x443BA0, 0x444961 / 0x444A1C..0x444BFB), the lead-in of the busted/evade meter.
// Unseen (+0x168, g_sinceSeen) over 7 s ([0x890858]): -1. Over 0.29 s ([0x892FC4]): -0.5 - unseen x 1/14 ([0x892FC0]),
// clamped -1..-0.5. Else by the nearest unit (FLT_MAX with none): beyond MeterDeadZoneEvadeDist (0xEDA0E29C, 50 m at
// every heat) -0.1 ([0x892FB8], double) - (d - 50) / (frontLOSdistance (layout +0xB0) - 50) x 0.4 ([0x891054]), clamped
// -0.5..-0.1; inside MeterDeadZoneBustedDistance (0x8CE3219F, 35 m) and not over 31.29 m/s ([0x892FB0]): (clamp01((27.78
// ([0x890D40]) - speed) / (27.78 - BustSpeed m/s)) x 0.7 + clamp01((35 - d) / (35 - 15 ([0x890DAC]))) x 0.3) x 0.4 + 0.1;
// else 0 (the dead zone). U2 adaptation: both speeds are the player's speed (MW reads the target 0x409ED0(0, 1) and the
// perp vehicle +0x1C vt+0x54 -> vt+0x30, not separated here).
float MwMeterLead(float nearest) {
    constexpr float kBustedDeadZone = 35.0f, kEvadeDeadZone = 50.0f;
    if (g_sinceSeen > kLoseSightTime) return -1.0f;
    if (g_sinceSeen > 0.29f) return Clamp(-0.5f - g_sinceSeen * 0.0714285746f, -1.0f, -0.5f);
    const mw::HeatLevel& h = H();
    if (nearest > kEvadeDeadZone) {
        const float span = std::max(h.frontLOS - kEvadeDeadZone, 1.0f);
        return Clamp(-0.1f - (nearest - kEvadeDeadZone) / span * 0.4f, -0.5f, -0.1f);
    }
    if (nearest >= kBustedDeadZone || g_speed > 31.291908f) return 0.0f;
    const float bust = h.bustSpeed * 0.2777778f, top = 27.777779f;
    const float bySpeed = Clamp((top - g_speed) / (top - bust), 0.0f, 1.0f);
    const float byDist = Clamp((kBustedDeadZone - nearest) / (kBustedDeadZone - 15.0f), 0.0f, 1.0f);
    return (bySpeed * 0.7f + byDist * 0.3f) * 0.4f + 0.1f;
}

// IPursuit vt+0x60 (0x40AEC0), the value MW's pursuit board draws: bust meter +0x11C over 0.03 ([0x890EAC]) blends
// k = min(+0x11C x 0.2 ([0x890864]), 1) into the lead-in, k + (1 - k) x +0x150; else -1 in search mode (+0x13C >= 0.05,
// [0x890EA8]); else +0x150.
// NF13 hiding spots, MW AIPerpVehicle::OnTaskSimulate (hidden zones) + AIPursuit::Update (mHiddenZoneTime):
// the suspect is in a zone when inside it with its height within 1.25 m of the zone's elevation. On entering, the latch
// is 0.05 s if the suspect isn't seen right now (the pursuit's evade level >= 0.05) else 99999 s (entered while seen:
// never hides until it leaves and comes back); while inside, the timer runs (reset while the latch is 99999); hidden
// once the timer passes the latch. Leaving every zone resets the timer. While hidden and no unit has seen the suspect
// for 7 s, mHiddenZoneTime += dt x HiddenZoneTimeMultiplier (pursuitlevels, mw_tables.h; 3 when missing); a sighting
// within 7 s resets it. Evade = (time unseen + mHiddenZoneTime) / EvadeTimeout.
// U2 adaptations: MW's zones are TrackPathZone polygons of type TRACK_PATH_ZONE_HIDDEN on its map; U2's are circles the
// user marks (debug menu, scripts\NFSU2HidingSpots.ini), elevation = the marked height. MW's car / heli zone data (a
// zone can hide from one only) isn't on a marked spot: every spot hides from both (MW's default branch); the mod has
// no helicopter, so only the cars part applies.
void UpdateHiding(float dt, bool holdTimers) {
    HidingSpots();
    // hidden test (-bgtest -dbhiding): in search mode a 30 m spot follows the test car (not saved)
    static const bool test = bgtest::On() && strstr(GetCommandLineA(), "-dbhiding");
    if (test && g_mode == Mode::Cooldown) {
        if (g_hidingSpots.empty()) { g_hidingSpots.push_back({g_playerPos, 30.0f}); Log("DBHIDING: spot on the test car"); }
        g_hidingSpots[0].pos = g_playerPos;
    }
    const auto& spots = g_hidingSpots;
    const float evadeLevel = g_mode == Mode::Cooldown ? (g_sinceSeen + g_hiddenZoneTime) / std::max(H().evadeTimeout, 1.0f) : 0.0f;
    const bool notSeenRightNow = evadeLevel >= 0.05f;
    int zones = 0;
    for (const HidingSpot& z : spots) {
        if (Len2D(g_playerPos - z.pos) > z.radius || fabsf(g_playerPos.z - z.pos.z) >= 1.25f) continue;
        if (!zones) {
            if (!g_hzWasIn) { g_hzWasIn = true; g_hzLatch = notSeenRightNow ? 0.05f : 99999.0f; }
            else if (g_hzLatch > 999.0f) g_hzTimer = 0.0f;
            else g_hzTimer += dt;
        }
        ++zones;
    }
    if (!zones) { g_hzWasIn = false; g_hzTimer = 0.0f; }
    const bool hidden = zones && g_hzTimer > g_hzLatch;
    if (hidden != g_hidden) {
        g_hidden = hidden;
        Log("NF13 hiding: %s (zone timer %.2f s, latch %.2f s, unseen %.1f s, hidden time %.1f s)", hidden ? "hidden" : "not hidden",
            g_hzTimer, g_hzLatch, g_sinceSeen, g_hiddenZoneTime);
    }
    static int testShots = 0;
    static double hiddenAt = 0;
    if (test && hidden && hiddenAt == 0) hiddenAt = g_now;
    if (test && hiddenAt > 0 && testShots < 3 && g_now - hiddenAt > 1.0 + testShots) {
        char path[64]; sprintf_s(path, "scripts\\shot_hide_%02d.bmp", testShots++);
        overlay::RequestShot(path);
        Log("DBHIDING shot %s (hidden %d, mode %d)", path, int(hidden), int(g_mode));
    }
    if (holdTimers || g_mode == Mode::Idle) return;
    const bool inSight = g_sinceSeen < 7.0f;
    if (hidden && !inSight) {
        const float mult = H().hiddenZoneTimeMultiplier > 0 ? H().hiddenZoneTimeMultiplier : 3.0f;
        g_hiddenZoneTime += dt * mult;
    }
    if (inSight) g_hiddenZoneTime = 0.0f;
}

float MwPursuitMeter() {
    if (g_bustTimer > 0.03f) {
        const float k = std::min(g_bustTimer * 0.2f, 1.0f);
        return k + (1.0f - k) * g_meterLead;
    }
    return g_mode == Mode::Cooldown ? -1.0f : g_meterLead;
}

// B98 hit telemetry, the same terms as the MW logger's `MW hit:` / `MW contacts in 10 s` (tools/mwlog: MW counts a pair's
// contact frames as one hit until the pair has had no contact for 0.5 s). Here a hit is CollisionStep's jolt with the
// car it pushed the unit away from; both units of a cop-cop hit see it, so pairs are counted once per 0.5 s. Kinds: the
// suspect, cop (Managed: units, patrols, roadblock cars...), traffic. Action: race / close (PursuitOffRoad) as MW's,
// ram / headonram / roadblock (MW's logger shows those as "other"). Closing: the relative velocity along the line
// between the two cars (MW: along the contact normal), from the frame before the jolt.
const char* CopAction(const Cop& c) {
    return c.roadblock ? "roadblock" : c.headOnRam ? "headonram" : c.ramming ? "ram" : c.offRoad ? "close" : "race";
}
const char* CarAction(const void* car) {
    for (const auto& o : g_cops) if (o.car == car) return CopAction(o);
    for (const auto& o : g_rbCops) if (o.second.car == car) return "roadblock";
    return "other";
}
struct HitPair { const void* a; const void* b; double last; };
HitPair g_hitPairs[64];
int g_hits[3] = {};   // cop-cop, cop-traffic, cop-suspect
double g_hitsAt = -1;
void NoteHit(const Cop& c, const CarInfo& ci, const Vec3& velBefore, const void* other, const Vec3& otherPos, float dv) {
    if (g_hitsAt < 0) g_hitsAt = g_now;
    if (other) {
        const void *a = c.car, *b = other;
        if (a > b) std::swap(a, b);
        HitPair* slot = &g_hitPairs[0];
        bool fresh = true;
        for (HitPair& q : g_hitPairs) {
            if (q.a == a && q.b == b) { fresh = g_now - q.last > 0.5; slot = &q; break; }
            if (q.last < slot->last) slot = &q;
        }
        slot->a = a; slot->b = b; slot->last = g_now;
        if (fresh) {
            const int kind = other == g_playerCar ? 2 : Managed(const_cast<void*>(other)) ? 0 : 1;
            ++g_hits[kind];
            static double winAt = -1; static int inWin = 0;
            if (g_now - winAt >= 1.0) { winAt = g_now; inWin = 0; }
            if (inWin++ < 8) {
                Vec3 ov = kind == 2 ? g_vel : Vec3{};
                if (kind != 2) if (const CarInfo* oi = InfoFor(const_cast<void*>(other))) ov = oi->vel;
                const Vec3 n = otherPos - ci.pos;
                const float nl = Len(n), closing = nl > 1e-3f ? fabsf(Dot(velBefore - ov, n)) / nl : 0.0f;
                static const char* const kPair[3] = {"cop - cop", "cop - traffic", "cop - suspect"};
                Log("hit: %s (%s%s%s), closing %.0f km/h, speeds %.0f / %.0f km/h, unit dv %.1f m/s, %.0f m from the suspect", kPair[kind],
                    CopAction(c), kind == 0 ? " / " : "", kind == 0 ? CarAction(other) : "", closing * 3.6f, Len2D(velBefore) * 3.6f,
                    Len2D(ov) * 3.6f, dv, Len(ci.pos - g_playerPos));
            }
        }
    }
    if (g_now - g_hitsAt >= 10.0) {
        Log("hits in %.0f s: cop-cop %d, cop-traffic %d, cop-suspect %d", g_now - g_hitsAt, g_hits[0], g_hits[1], g_hits[2]);
        memset(g_hits, 0, sizeof(g_hits)); g_hitsAt = g_now;
    }
}

// One car's collision bookkeeping for MW's reactions and damage (units and NF6 roadblock cars): returns 1 when the
// car was totaled by the suspect, 2 by anything else, 0 otherwise.
int CollisionStep(Cop& c) {
    const CarInfo* ci = InfoFor(c.car);
    Vec3 v;
    BYTE* rb = RigidBody(c.car);
    if (!ci || !rb || !BodyVelocity(c.car, &v)) { c.haveBodyVel = false; return 0; }
    if (c.reactScale != 1.0f) SetReactionScale(c, 1.0f);   // (the first version's body scaling, undone)
    const float* L = reinterpret_cast<const float*>(rb + kRbAngMomentum);
    Vec3 ref = c.bodyVel;
    if (c.velSet) { ref.x = c.setVel[0]; ref.y = c.setVel[1]; }
    const bool had = c.haveBodyVel;
    const Vec3 dL = Vec3{L[0], L[1], L[2]} - c.bodyAngMom;
    const Vec3 dv = v - ref;
    const float dvl = Len(dv);
    float jScale = 1.0f;
    const void* other = nullptr;
    Vec3 otherPos{};
    if (had && dvl > 1.5f && dvl < 60.0f) {
        // U2 adaptation (live 2026-10-27: a unit hitting traffic beside the player counted as the player's hit):
        // the other car is one the jolt pushed the unit away from (dv against the direction to it), and the player
        // only when the player's body took an opposite jolt the same frame
        auto pushedFrom = [&](const Vec3& q) { const Vec3 n = ci->pos - q; const float nl = Len(n);
                                               return nl > 1e-3f && Dot(dv, n) / (dvl * nl) > 0.3f; };
        float best = 6.0f;
        if (g_playerCar && Len(g_playerPos - ci->pos) < best && pushedFrom(g_playerPos) && Len(g_playerDv) > 0.5f &&
            Dot(g_playerDv, dv) < 0.0f) { best = Len(g_playerPos - ci->pos); other = g_playerCar; otherPos = g_playerPos; }
        for (const auto& o : g_cars)
            if (o.car && o.car != c.car && o.inWorld && Len(o.pos - ci->pos) < best && pushedFrom(o.pos)) {
                best = Len(o.pos - ci->pos); other = o.car; otherPos = o.pos;
            }
        if (other == g_playerCar) {
            jScale = ApplyCollisionReaction(c, *ci, dv, dL);
            BodyVelocity(c.car, &v);   // corrected
        }
    }
    if (other && other == g_playerCar) c.playerHitAt = g_now;
    if (had && dvl > 1.5f && dvl < 60.0f) NoteHit(c, *ci, ref, other, otherPos, dvl);
    c.bodyVel = v;
    c.bodyAngMom = Vec3{L[0], L[1], L[2]};
    c.haveBodyVel = true;
    if (had && dvl > 1.5f && dvl < 60.0f && MwImpactDamage(c, dv, other, otherPos, jScale)) return other == g_playerCar ? 1 : 2;
    return 0;
}

// ---- B85: MW's infraction reports (GInfractionManager, ReportInfraction 0x5FDDA0: bit set once per pursuit) ----
// The gate MW's world infractions share (AIVehicle.cpp:426 / 2440 / 2528, 0x42F4F0..0x42F543): the suspect in sight
// (IPursuit vt+0x28, mIsPerpInSight: a unit or roadblock saw it within 7 s), a player pursuit, and the nearest cop
// within 25 m (vt+0x128 GetMinDistanceToTarget < [0x890DC0]).
bool InfractionWitnessed() {
    return g_mode != Mode::Idle && g_sinceSeen < kLoseSightTime && g_minDistToTarget < 25.0f;
}
// Damage to Property (0x20, AIVehicle.cpp:2424-2443): a direct hit on a smackable's root model with the gate above. U2
// adaptation: U2's own world props carry no MW smackable data and the mod gets no contact for them; the MW smackables
// the mod places report it: roadblock sawhorses / spike belts (rbprops contact) and the breakers' supports (NF11).
// P12 (2026-12-21): the same smackable branch of MW AIPerpVehicle::OnCausedCollision (0x4299B0, other's type 2) reads
// the smackable's COST_TO_STATE (attribute 0x6DB7D192) and AddCostToState()s it (0x409410: a pursuit and the career
// context -> IPursuit vt+0xF4 NotifyPropertyDamaged 0x433A10, mPropertyDamageValue +0x174), with no sight gate. U2
// adaptation: counted at the hits the mod reports for PropertyHit (one per smackable: the sawhorse or breaker piece
// knocked out); later contacts with the loose pieces aren't counted.
void SmackableHitCost(const char* smackable, const char* what) {
    if (g_mode == Mode::Idle || !smackable) return;
    const int cost = mw::SmackableCostToState(smackable);
    if (cost <= 0) return;
    g_cts.property += cost;
    Log("P12: %s (%s) costs the state %d, property damage %d", what, smackable, cost, g_cts.property);
}
void PropertyHit(const char* what) {
    if (!InfractionWitnessed()) return;
    if (!g_stats.infraction[mw::INF_DAMAGE]) Log("B85: %s hit with a cop %.0f m away: Damage to Property", what, g_minDistToTarget);
    AddInfraction(mw::INF_DAMAGE);
}
// MW's speed sensor in the HUD update 0x6F13F0 (0x6F218A..0x6F223D): with a pursuit that isn't bailed (IPursuit vt+0x2C,
// +0xE9) and the nearest cop under 25 m ([0x8B01B8]), the player's IVehicle::GetSpeed (vt+0x90, forward m/s) above
// 67.0 / 80.5 / 89.4 m/s ([0x8A3810] / [0x8A380C] / [0x8A3814]: 150 / 180 / 200 mph) sets Racing (0x6E9890, bit 2) /
// Speeding (0x6E9830, bit 1) / Reckless (0x6E9860, bit 4); each reports on its rising edge (flags +0xA / +8 / +9 of
// GInfractionManager, kept while the gate is closed). No sight test here. ("Bailed" has no mod equivalent.)
void UpdateSpeedInfractions() {
    static bool racing = false, speeding = false, reckless = false;
    if (g_mode == Mode::Idle || !g_playerCar || !(g_minDistToTarget < 25.0f)) return;
    Vec3 f = g_heading;
    if (BYTE* pb = ReadAt<BYTE*>(g_playerCar, kCarBody)) {
        const float* r = reinterpret_cast<const float*>(pb + 0x70);
        const float l = sqrtf(r[0] * r[0] + r[1] * r[1] + r[2] * r[2]);
        if (l > 0.1f) f = {r[0] / l, r[1] / l, r[2] / l};
    }
    const float v = g_vel.x * f.x + g_vel.y * f.y + g_vel.z * f.z;
    auto edge = [&](bool now, bool& was, mw::InfractionId id, const char* name) {
        if (now && !was) { Log("B85: %s at %.0f km/h, cop %.0f m away", name, v * 3.6f, g_minDistToTarget); AddInfraction(id); }
        was = now;
    };
    edge(v > 67.0f, racing, mw::INF_RACING, "speed sensor > 67.0 m/s (bit 2, HUD Speeding)");
    edge(v > 89.4f, reckless, mw::INF_RECKLESS_DRIVING, "speed sensor > 89.4 m/s (bit 4, Reckless Driving)");
    edge(v > 80.5f, speeding, mw::INF_SPEEDING, "speed sensor > 80.5 m/s (bit 1, HUD Excessive Speeding)");
}
// Driving off Roadway (0x80): MW AIVehicle update 0x42F140 (0x42F4E0..0x42F550, nfsmw AIVehicle.cpp:426-431): in sight,
// player pursuit, !IsOnLegalRoad (0x76FE90 on GetCurrentRoad: false for an invalid nav; else the segment - for a
// decision segment the road 0x766680 finds - must not have kRoadSegmentNoTraffic, flags bit 1) and the nearest cop
// under 25 m. The current road = the suspect's road tracking (g_suspectTrack.nav, 0x442420). U2 adaptations: the
// converted network has no NoTraffic flag; as P11's CanTrafficSpawn, U2's own lane flags (+0x84 / +0x88 of the banks
// of the U2 route nodes within 30 m and 4 m of height of the nav point) stand for it: none with a traffic lane =
// NoTraffic, no route node = no traffic road; an intersection connector (decision segment) counts as legal (0x766680's road lookup
// has no U2 equivalent).
bool LegalRoad(const wroad::Nav& n, const char** why);
bool SuspectOnLegalRoad(const char** why = nullptr) {
    const char* w = nullptr;
    return LegalRoad(g_suspectTrack.nav, why ? why : &w);
}
bool LegalRoad(const wroad::Nav& n, const char** why) {
    if (!n.valid) { *why = "no road nav"; return false; }
    if (wroad::g_segs[n.seg].flags & wroad::kSegConnector) return true;
    // any U2 route node within 30 m and 4 m of height whose bank has a traffic lane (the nearest one alone can be a
    // crossing bank without lanes at a junction: hidden b85-h2 16:34:00, traffic spawned 45 m away)
    const Vec3 p = FromMW(n.pos);
    int nodes = 0;
    __try {
        const int nb = Read<int>(0x88D218);
        for (int b = 0; b < nb && b < 4096; ++b) {
            BYTE* bank = Read<BYTE*>(0x88D21C + b * 4);
            if (!bank) continue;
            const int cnt = ReadAt<short>(bank, 0x34);
            for (int i = 0; i < cnt; ++i) {
                BYTE* nd = bank + 0x8C + i * 0x38;
                const float dx = ReadAt<float>(nd, 0) - p.x, dy = ReadAt<float>(nd, 4) - p.y, z = ReadAt<short>(nd, 0x12) / 8.0f;
                if (dx * dx + dy * dy >= 900.0f || fabsf(z - p.z) >= 4.0f) continue;
                ++nodes;
                BYTE* laneBank = Read<BYTE*>(0x88A334 + (ReadAt<DWORD>(nd, 0xC) & 0x7FF) * 4);
                if (!laneBank) laneBank = bank;
                for (int k = 0; k < 8; ++k) if (laneBank[0x84 + k]) return true;
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) { return true; }
    *why = nodes ? "U2 banks within 30 m without traffic lanes" : "no U2 route node within 30 m";
    return false;
}
void UpdateOffRoadInfraction() {
    if (!InfractionWitnessed() || g_stats.infraction[mw::INF_OFF_ROAD]) return;
    const char* why = "";
    if (SuspectOnLegalRoad(&why)) return;
    const Vec3 np = FromMW(g_suspectTrack.nav.pos);
    Log("B85: off roadway (%s; road nav seg %d at %.0f %.0f, %.1f m from the car; car at %.0f %.0f %.1f), cop %.0f m away", why,
        g_suspectTrack.nav.seg, np.x, np.y, Len2D(np - g_playerPos), g_playerPos.x, g_playerPos.y, g_playerPos.z, g_minDistToTarget);
    AddInfraction(mw::INF_OFF_ROAD);
}

void UpdatePursuit(float dt) {
    if (wroad::Loaded()) wroad::PathFinderService(1.0f);   // the PathFinder task (0x7887A0): 1 ms of A* a tick
    // Test option -dbcollide (P9, hidden tests): feeds the collision callback's speech part a world crash (30 -> 5 m/s,
    // collision speed 20 m/s) and, 10 s later, a traffic hit (15 m/s) every 20 s of the pursuit. Speech inputs only.
    static const bool dbCollide = strstr(GetCommandLineA(), "-dbcollide") != nullptr;
    static double dbCollideAt = 0;
    if (dbCollide && g_mode == Mode::Pursuit && g_now - dbCollideAt > 10.0) {
        static bool world = true;
        dbCollideAt = g_now;
        Log("dbcollide: %s", world ? "world crash 30 -> 5 m/s, 20 m/s" : "traffic hit, 15 m/s");
        if (world) nativespeech::PlayerCrash(30.0f, 5.0f, g_now, 0, 20.0f);
        else nativespeech::PlayerCrash(30.0f, 25.0f, g_now, 1, 15.0f);
        world = !world;
    }
    // Test option -dbnos (hidden tests): presses the player's NOS button through U2's own handler (0x602BD0 case 0xA3
    // JOY_EVENT_NITRO_BOOST, this = Player, value 1 / 0) for 5 s of every 15 s of the pursuit; logs the engine part's
    // +0x420 (PlayerNosEngaged) and U2's remaining-NOS fraction (0x5925B0).
    // Test option -dblegalroad (hidden tests, B85): once a pursuit runs, the legal-road test at fixed points (a navigator
    // placed there as the road tracking would): the live30-area junction 604 -142 15.8, the traffic road 641 -167 and the
    // test start roads.
    if (strstr(GetCommandLineA(), "-dblegalroad") && g_mode != Mode::Idle) {
        static bool done = false;
        if (!done && wroad::Loaded()) {
            done = true;
            const Vec3 pts[] = {{604, -142, 15.8f}, {641, -167, 15.9f}, {1653, -1003, 24.2f}, {1775, -982, 24.2f}};
            for (const Vec3& q : pts) {
                wroad::Nav n;
                float P[3], D[3];
                ToMWv(q.x, q.y, q.z, P);
                ToMWv(1.0f, 0.0f, 0.0f, D);
                const bool placed = n.PlaceAt(P, D, false, 0.0f);
                const char* why = "";
                const bool legal = placed && LegalRoad(n, &why);
                Log("dblegalroad: %.0f %.0f: %s (%s, seg %d, connector %d)", q.x, q.y, legal ? "legal" : "NOT legal", why,
                    n.seg, placed && n.valid ? int(wroad::g_segs[n.seg].flags & wroad::kSegConnector) : -1);
            }
        }
    }
    static const bool dbNos = strstr(GetCommandLineA(), "-dbnos") != nullptr;
    static double dbNosAt = 0;
    if (dbNos && g_mode == Mode::Pursuit && g_playerCar && g_now - dbNosAt > 5.0) {
        static bool on = false;
        on = !on;
        dbNosAt = g_now + (on ? 0.0 : 5.0);
        if (void* player = Read<void*>(kPlayersByNumber)) {
            using Handler = void(__thiscall*)(void*, int, int, int);
            reinterpret_cast<Handler>(0x602BD0)(player, 0, 0xA3, on ? 1 : 0);
            BYTE* engine = static_cast<BYTE*>(g_playerCar) + 0x40;
            using Frac = float(__fastcall*)(void*);
            const float left = reinterpret_cast<Frac>(0x5925B0)(engine);
            Log("dbnos: NOS button %s: +0x420 = 0x%X, engaged %d, NOS left %.2f (capacity +0x414 = %d ms)", on ? "pressed" : "released",
                *reinterpret_cast<int*>(engine + 0x420), PlayerNosEngaged(), left, *reinterpret_cast<int*>(engine + 0x414));
        }
    }
    // Test option -dbreset (hidden tests): presses the player's reset button through U2's handler (0x602BD0 case 0xA1
    // JOY_EVENT_RESET_CAR, value 1) every 20 s after the pursuit's first 60 s while a unit is within 90 m; logs the bust meter around it.
    static const bool dbReset = strstr(GetCommandLineA(), "-dbreset") != nullptr;
    static double dbResetAt = 0;
    if (dbReset && g_mode == Mode::Pursuit && g_now - dbResetAt > 20.0 && g_now - g_stats.start > 60.0) {
        float nearest = 1e9f;
        for (const auto& c : g_cops) nearest = std::min(nearest, c.dist);
        if (nearest < 90.0f) {
            dbResetAt = g_now;
            if (void* player = Read<void*>(kPlayersByNumber)) {
                Log("dbreset: reset button pressed (nearest unit %.0f m, bust meter %.2f, last seen %.1f s ago)", nearest, g_bustTimer, g_sinceSeen);
                using Handler = void(__thiscall*)(void*, int, int, int);
                reinterpret_cast<Handler>(0x602BD0)(player, 0, 0xA1, 1);
                reinterpret_cast<Handler>(0x602BD0)(player, 0, 0xA1, 0);
            }
        }
    }
    // Wrecks are forgotten only once U2 recycles the car: parked off the map, or teleported (a jump of over 50 m in one
    // frame). A wreck that slides or rolls on after the crash stays a wreck (MW never brings a destroyed cop back; a
    // 30 m limit from the crash spot let flipped cars be recruited and destroyed again for a second bounty).
    g_wrecks.erase(std::remove_if(g_wrecks.begin(), g_wrecks.end(), [](Wreck& w) {
        const CarInfo* ci = InfoFor(w.car);
        if (!ci || !ci->inWorld || Len2D(ci->pos - w.pos) > 50.0f) return true;
        w.pos = ci->pos;
        return false;
    }), g_wrecks.end());
    if (g_destroyBonusLeft > 0) g_destroyBonusLeft -= dt;
    // A unit stays in the pursuit until it is destroyed, ordered off, or unspawned by the cop manager (MW 0x4314C0,
    // UpdateCopManager). Cars U2 itself removed from the world, or can no longer drive (frozen), leave at once.
    for (size_t i = 0; i < g_cops.size();) {
        Cop& c = g_cops[i];
        const CarInfo* ci = InfoFor(c.car);
        const char* why = !ci ? "car gone" : !ci->inWorld ? "removed from the world by U2" : !ci->usable ? "no longer drivable" : c.dropWhy;
        if (why) {
            Log("unit %d leaves the pursuit: %s (%.0f m)", c.unit, why, ci ? ci->dist : -1.0f);
            if (c.fleeing && ci && ci->usable && g_cfg.copDriver && !g_cfg.copRacerAI) {   // drives off (UpdateFleeing)
                c.dropWhy = nullptr;
                c.pathTime = -100;
                c.raceBegun = false;
                g_fleeingCops.push_back(c);
            } else if (ci) Release(c, true);
            LeavePursuit(c);
            g_cops.erase(g_cops.begin() + i);
            continue;
        }
        c.dist = ci->dist;
        ++i;
    }
    // MW vehicle damage (MwImpactDamage) from each unit's collisions: the change in its body velocity since last frame
    // (from the velocity the kinematic driver set, if it did), before this frame's driving; more than 60 m/s is U2
    // placing the car, not a hit. The other car = the nearest one (or the suspect) within 6 m.
    // A contact with the player first gets MW's collision reaction (ApplyCollisionReaction).
    for (size_t i = 0; i < g_cops.size();) {
        const int hit = CollisionStep(g_cops[i]);
        if (hit) { DestroyCop(i, hit == 1 ? "rammed" : "crashed"); continue; }
        ++i;
    }
    // NF6: roadblock cars take the same collisions, reactions (their AIGoalStaticRoadBlock entry) and damage; a
    // totaled one leaves its roadblock as a wreck and counts as a destroyed cop (MW: an AIVehicleCopCar; the
    // cop-destroyed path for roadblock cars isn't traced separately).
    for (auto it = g_rbCops.begin(); it != g_rbCops.end();) it = IsRoadblockCar(it->first) ? std::next(it) : g_rbCops.erase(it);
    for (auto& rbk : g_roadblocks) {
        for (size_t k = 0; k < rbk.cars.size();) {
            void* car = rbk.cars[k];
            const CarInfo* ci = InfoFor(car);
            Cop& rc = g_rbCops[car];
            if (!rc.car && ci) {
                rc.car = car; rc.roadblock = true; rc.dropWhy = nullptr; rc.lastOrder = -100;
                rc.unit = 10 + int(ReadAt<short>(car, 8)) * 3;
                rc.kind = KindOf(*ci);
                rc.typeName = rc.kind ? rc.kind->display : "UNIT";
                Log("roadblock %d car %d: %s as %s (bounty %d)", rbk.id, rc.unit, ci->model, rc.typeName,
                    rc.kind ? rc.kind->bountyForDestroying[0] : 0);   // (B80 check)
            }
            int hit = rc.car ? CollisionStep(rc) : 0;
            // B56: MW DamageCopCar::CheckUpright (decompilation DamageCopCar.cpp): flipped over = not every wheel on
            // the ground and the up vector under 0.5 against the ground normal and the world up; destroyed after 6 s
            // flipped, at once while flipped when the player caused it (ICause = the player). U2 adaptations: flat
            // ground (up.z for both dots, no wheel count), the cause = a collision with the player in the last 3 s.
            // (Roadblock cars rarely total from damage: one or two hits, e.g. 0.26 + 0.38 in -rbtest.)
            if (!hit && rc.car) {
                const BYTE* body = ReadAt<const BYTE*>(car, kCarBody);
                const float upz = body ? reinterpret_cast<const float*>(body + 0x90)[2] : 1.0f;
                rc.tipped = upz < 0.5f ? rc.tipped + dt : 0.0f;
                if (upz < 0.85f && g_now - rc.tiltLogAt >= 1.0) {   // B66 diagnostic (roadblock Rhinos / heavy cars)
                    rc.tiltLogAt = g_now;
                    Log("B66: roadblock car %d (%s) tilted: up.z %.2f, tipped %.2f s", rc.unit, rc.typeName, upz, rc.tipped);
                }
                const bool byPlayer = rc.tipped > 0 && rc.playerHitAt > 0 && g_now - rc.playerHitAt < 3.0;
                if (rc.tipped > 6.0f || byPlayer) {
                    Log("B56: roadblock car %d flipped over (up %.2f, %.1f s%s): MW CheckUpright destroys it", rc.unit, upz,
                        rc.tipped, byPlayer ? ", caused by the player" : "");
                    hit = byPlayer ? 1 : 2;
                }
            }
            if (hit) {
                Cop dead = rc;
                g_rbCops.erase(car);
                ++rbk.destroyed;   // P9: AIPursuit::IncNumCopsDestroyed while it is still a member (IsComprisedOf)
                Log("P9: roadblock %d car destroyed (%d)", rbk.id, rbk.destroyed);
                rbk.cars.erase(rbk.cars.begin() + k);
                AwardDestroyed(dead, hit == 1 ? "rammed" : "crashed");
                continue;
            }
            ++k;
        }
    }
    if (g_playerCar && RigidBody(g_playerCar)) {   // the player's body after this frame's corrections
        const float* pL = reinterpret_cast<const float*>(RigidBody(g_playerCar) + kRbAngMomentum);
        g_havePlayerPrevBody = BodyVelocity(g_playerCar, &g_playerPrevBodyVel);
        g_playerPrevAngMom = Vec3{pL[0], pL[1], pL[2]};
    } else g_havePlayerPrevBody = false;
    // Units ordered off drive away (MW AIGoalFleePursuit, DriveCop's flee branch) until the cop manager unspawns them
    // (MW 0x4314C0: off-screen and allowed by 0x408A20, UpdateCopManager) or U2 takes the car.
    for (size_t i = 0; i < g_fleeingCops.size();) {
        Cop& c = g_fleeingCops[i];
        const CarInfo* ci = InfoFor(c.car);
        const char* why = !ci ? "car gone" : !ci->inWorld ? "removed from the world by U2" : !ci->usable ? "no longer drivable" : nullptr;
        if (why) {
            Log("unit %d fled: %s (%.0f m)", c.unit, why, ci ? ci->dist : -1.0f);
            if (ci) Release(c, true);
            g_mwVehicles.erase(c.car);
            g_fleeingCops.erase(g_fleeingCops.begin() + i);
            continue;
        }
        c.dist = ci->dist;
        // B66: a unit ordered off (Rhinos when the support ends, cops the heat no longer calls for) is still a cop car
        // in MW (AIVehicleCopCar, DamageCopCar::CheckUpright): flipped, it is destroyed and pays its bounty. The same
        // rule as the units' loop (up.z < 0.5 for 0.75 s, or upside down); only that loop used to check it.
        {
            const BYTE* body = ReadAt<const BYTE*>(c.car, kCarBody);
            const float upz = body ? reinterpret_cast<const float*>(body + 0x90)[2] : 1.0f;
            c.tipped = upz < 0.5f ? c.tipped + dt : 0.0f;
            if (upz < 0.0f || c.tipped > 0.75f) {
                SetReactionScale(c, 1.0f);
                Cop dead = c;
                g_fleeingCops.erase(g_fleeingCops.begin() + i);
                AwardDestroyed(dead, upz < 0.0f ? "flipped" : "on its side");
                continue;
            }
        }
        DriveCop(c, *ci, dt);
        ++i;
    }
    // U2 traffic stops dead for a while after any collision (Car+0x998 "crashed" with a timer at
    // +0x974/+0x978; the traffic driver skips steering and throttle while it runs). MW's police shrug
    // off contact, so units in the pursuit get the state cleared and their orders re-issued (damage: MwImpactDamage).
    for (auto& c : g_cops) {
        BYTE* car = static_cast<BYTE*>(c.car);
        if (car[kCarCrashed] || *reinterpret_cast<int*>(car + kCarCrashTime)) {
            car[kCarCrashed] = 0;
            *reinterpret_cast<int*>(car + kCarCrashTime) = 0;
            c.lastOrder = 0;
            c.bumped = true;
            Log("unit %d shook off a collision", c.unit);
        }
    }
    // A unit U2 has taken out of play (no rigid body for a while where collision is loaded) is no longer a car on the
    // road: it leaves the pursuit instead of chasing as an invisible ghost. B39 (live 10: 10 units dropped, 220-420 m
    // behind at up to 216 km/h): one outside U2's loaded collision (car +0x5C0 clear) is put in U2's lane mode and
    // carried along the lanes; it stays a unit (MW keeps it until its unspawn rule, 0x4314C0: off-screen and 375 m
    // from the suspect) and is back in physics once it reaches loaded collision (DriveCop, every 1 s).
    if (g_cfg.copDriver) {
        for (size_t i = 0; i < g_cops.size();) {
            if (g_cops[i].noBody > 1.5f && ReadAt<BYTE>(g_cops[i].car, kCarPhysicsAllowed)) {
                Log("unit %d dropped: not physically in the world (sim mode %d)", g_cops[i].unit, ReadAt<int>(g_cops[i].car, kCarSimMode));
                Release(g_cops[i], true);
                LeavePursuit(g_cops[i]);
                g_cops.erase(g_cops.begin() + i);
                continue;
            }
            ++i;
        }
    }
    // U2's traffic teleporter moves cars left far behind the player onto the road ahead, cops included: the unit
    // pops up in front of the suspect, often where no collision is loaded (then it falls through the world or
    // drops to lane mode). MW never moves a live unit: a jumped unit leaves the pursuit (backup replaces it).
    for (size_t i = 0; i < g_cops.size();) {
        Cop& c = g_cops[i];
        const CarInfo* ci = InfoFor(c.car);
        if (!ci || !ci->inWorld) { c.havePos = false; ++i; continue; }
        float jump = c.havePos ? Len2D(ci->pos - c.lastPos) : 0.0f;
        c.lastPos = ci->pos;
        c.havePos = true;
        // Ghost telemetry: a unit whose centre is deep inside the suspect's car (in the suspect's frame: under 1.2 m to
        // the side and 2.6 m along, same height; two solid cars can't get that close whatever their angle) with no
        // impact in the last 0.5 s has no collision with it.
        {
            Vec3 d = ci->pos - g_playerPos;
            Vec3 f = g_heading;   // the suspect car's own facing (its body's forward row), not its direction of travel
            if (BYTE* pb = g_playerCar ? ReadAt<BYTE*>(g_playerCar, kCarBody) : nullptr) {
                const float* r = reinterpret_cast<const float*>(pb + 0x70);
                float l = hypotf(r[0], r[1]);
                if (l > 0.1f) f = {r[0] / l, r[1] / l, 0};
            }
            float along = fabsf(d.x * f.x + d.y * f.y), side = fabsf(d.x * f.y - d.y * f.x);
            if (side < 1.2f && along < 2.6f && fabsf(d.z) < 1.5f && g_now - g_lastCollision > 0.5) {
                c.overlap += dt;
                if (g_now - c.lastLog > 1.0) {
                    c.lastLog = g_now;
                    BYTE* car = static_cast<BYTE*>(c.car);
                    BYTE* rb = RigidBody(c.car);
                    const float* rp = rb ? reinterpret_cast<float*>(rb + 0x20) : nullptr;
                    Log("GHOST unit %d: inside the suspect's car (side %.1f m, along %.1f m) for %.1f s, no impact; car %.1f %.1f %.1f rb %p at %.1f %.1f %.1f sim %d coll %d driver %d ai %d body-off %d placed %.1f s ago speed %.0f km/h",
                        c.unit, side, along, c.overlap, ci->pos.x, ci->pos.y, ci->pos.z, rb, rp ? rp[0] : 0.0f, rp ? rp[1] : 0.0f,
                        rp ? rp[2] : 0.0f, ReadAt<int>(c.car, kCarSimMode), car[kCarPhysicsAllowed], ReadAt<int>(c.car, 0x24),
                        car[kCarAIDriving], BodyDisabled(c.car), PlacedAgo(c.car), ci->speed * 3.6f);
                }
            } else c.overlap = 0;
        }
        // diagnostic (fix 5): a frame move well beyond the car's own speed (U2 code or a collision push-out)
        if (jump > 8.0f && jump > 2.0f * ci->speed * dt + 5.0f && jump <= 50.0f) {
            BYTE* rb = RigidBody(c.car);
            const float* v = rb ? reinterpret_cast<float*>(rb + 0xA0) : nullptr;
            Log("unit %d moved %.1f m in one frame (dt %.3f, speed %.0f km/h, rb vel %.0f %.0f %.0f) to %.0f %.0f %.1f, sim %d, coll %d",
                c.unit, jump, dt, ci->speed * 3.6f, v ? v[0] : 0.0f, v ? v[1] : 0.0f, v ? v[2] : 0.0f, ci->pos.x, ci->pos.y,
                ci->pos.z, ReadAt<int>(c.car, kCarSimMode), int(static_cast<BYTE*>(c.car)[kCarPhysicsAllowed]));
        }
        // (not after a hitch: the sim ran on for longer than the clamped dt - live test 4 dropped a unit doing 225 km/h
        // across a 1.2 s hitch as "teleported")
        // B77 (U2 adaptation, 2026-11-13): off U2's streamed collision, U2's SetSimMode 0x5F46A0 makes a unit its
        // BeltMover (mode 4, ctor 0x5A9030), which slides it along a lane spline; live22 unit 22 was carried ~200 m in
        // 1.9 s (~107 m/s) in steps under the 50 m test above, then set down blocked and fell through the world. B39
        // keeps units in mode 4 (MW keeps a unit until its unspawn rule); one carried faster than its own car's top
        // speed (+25 %) over a 1 s window has been moved by U2, not driven: it leaves as a teleported unit.
        if (ReadAt<int>(c.car, kCarSimMode) == SIM_LANE && !g_hitchFrame) {
            if (!c.beltTrack) { c.beltTrack = true; c.beltFrom = ci->pos; c.beltAt = g_now; }
            else if (g_now - c.beltAt >= 1.0) {
                const float carried = Len2D(ci->pos - c.beltFrom), speed = carried / float(g_now - c.beltAt);
                const Perf& perf = PerfOf(c.car);
                const float limit = (perf.ok && perf.top > 10.0f ? perf.top : 78.0f) * 1.25f;   // (78 m/s = MW MAXIMUM_AI_SPEED 280 km/h)
                if (speed > limit) {
                    Log("unit %d carried by U2's BeltMover: %.0f m in %.1f s (%.0f km/h, its top %.0f km/h) to %.0f %.0f %.1f",
                        c.unit, carried, g_now - c.beltAt, speed * 3.6f, limit / 1.25f * 3.6f, ci->pos.x, ci->pos.y, ci->pos.z);
                    Log("unit %d leaves the pursuit: moved by U2's lane mover (MW never moves a live unit)", c.unit);
                    Release(c, true);
                    LeavePursuit(c);
                    g_cops.erase(g_cops.begin() + i);
                    continue;
                }
                c.beltFrom = ci->pos; c.beltAt = g_now;
            }
        } else c.beltTrack = false;
        if (jump > 50.0f && !g_hitchFrame) {
            Log("unit %d teleported by U2: jumped %.0f m to %.0f %.0f %.1f (sim mode %d)", c.unit, jump, ci->pos.x, ci->pos.y, ci->pos.z,
                ReadAt<int>(c.car, kCarSimMode));
            Log("unit %d leaves the pursuit: moved by U2's traffic teleporter (MW never moves a live unit)", c.unit);
            Release(c, true);
            LeavePursuit(c);
            g_cops.erase(g_cops.begin() + i);
            continue;
        }
        ++i;
    }
    // A unit that has fallen through the world (well below every road around it, nothing at its own height) keeps
    // "driving" under the streets: invisible, yet on the radar and close enough to bust. It leaves the pursuit
    // (MW never moves a live unit; backup replaces it).
    if (roads::Loaded()) {
        for (size_t i = 0; i < g_cops.size();) {
            Cop& c = g_cops[i];
            const CarInfo* ci = InfoFor(c.car);
            float roadZ = 0;
            bool under = ci && ci->inWorld && roads::NearestRoadZ(ci->pos.x, ci->pos.y, 30.0f, &roadZ) && roadZ - ci->pos.z > 6.0f &&
                         roads::DistanceToRoad(ci->pos.x, ci->pos.y, ci->pos.z, 30.0f) >= 30.0f;
            c.fallen = under ? c.fallen + dt : 0.0f;
            if (c.fallen > 0.5f) {
                Log("unit %d fell through the world: z %.1f, road above at %.1f (%.0f %.0f), sim mode %d", c.unit, ci->pos.z, roadZ,
                    ci->pos.x, ci->pos.y, ReadAt<int>(c.car, kCarSimMode));
                c.fallen = 0;
                Log("unit %d leaves the pursuit: fell through the world (MW never moves a live unit)", c.unit);
                Release(c, true);
                LeavePursuit(c);
                g_cops.erase(g_cops.begin() + i);
                continue;
            }
            ++i;
        }
    }
    // A unit that tips over is destroyed (MW: a flipped cop car is out of the pursuit). The mod's driver
    // only turns a car about the vertical, so any tilt comes from U2's collision physics.
    for (size_t i = 0; i < g_cops.size();) {
        Cop& c = g_cops[i];
        BYTE* body = *reinterpret_cast<BYTE**>(static_cast<BYTE*>(c.car) + kCarBody);
        float upz = body ? reinterpret_cast<float*>(body + 0x90)[2] : 1.0f;
        c.tipped = upz < 0.5f ? c.tipped + dt : 0.0f;
        // B66 diagnostic (user 2026-11-05: Rhinos must be destroyed in active pursuit, RAM and roadblocks): a tilted
        // support unit is logged once a second so a playtest shows why a flipped one survives.
        if (c.support && !c.leader && upz < 0.85f && g_now - c.tiltLogAt >= 1.0) {
            c.tiltLogAt = g_now;
            Log("B66: Rhino unit %d tilted: up.z %.2f, tipped %.2f s, sim mode %d", c.unit, upz, c.tipped,
                ReadAt<int>(c.car, kCarSimMode));
        }
        if (upz < 0.0f || c.tipped > 0.75f) { DestroyCop(i, upz < 0.0f ? "flipped" : "on its side"); continue; }
        ++i;
    }
    // Stall watchdog: a unit standing still away from the suspect gets its AI action rebuilt and its
    // order re-issued; the log records the car's state so the cause can be pinned down.
    for (auto& c : g_cops) {
        const CarInfo* ci = InfoFor(c.car);
        if (!ci) continue;
        // (L38: a car U2 has frozen far away, no rigid body / sim mode 4, stands still without being stuck: not counted)
        bool stuck = ci->speed < 1.0f && c.dist > 12.0f && RigidBody(c.car) != nullptr;
        c.stalled = stuck ? c.stalled + dt : 0.0f;
        Vec3 toPlayer = g_playerPos - ci->pos;
        bool away = Dot2D(toPlayer, ci->heading) < -0.3f * Len2D(toPlayer) && c.dist > 25.0f;
        c.facingAway = away ? c.facingAway + dt : 0.0f;
        if (c.stalled > 1.5f) {
            BYTE* car = static_cast<BYTE*>(c.car);
            void* ai = CarAI(c.car);
            BYTE* act = ai ? *reinterpret_cast<BYTE**>(static_cast<BYTE*>(ai) + 0x6E0) : nullptr;
            Log("unit %d stalled %.1f s at %.0f m: goal %d crashed %d/%d t974 %d f550 %d f5cc %d action %p vt %08X type %d",
                c.unit, c.stalled, c.dist, AIGoalType(ai), car[0x998], car[0x999], *reinterpret_cast<int*>(car + 0x974),
                car[0x550], *reinterpret_cast<int*>(car + 0x5CC), act, act ? *reinterpret_cast<DWORD*>(act) : 0,
                act ? *reinterpret_cast<int*>(act + 0x14) : -1);
            LogStuckAround("stalled", c.car, ci->pos);
            car[kCarAIDriving] = 1;      // a hard hit switches U2's traffic driver off (+0x550 = 0)
            car[0x999] = 0;
            if (ai) RefreshAction(ai);
            Order(c);
            c.stalled = 0;
            c.unstickTries++;
        }
        if (g_cfg.copDriver && !g_cfg.copRacerAI) { DriveCop(c, *ci, dt); continue; }
        // U2's chase goals follow the road in the lane's direction and never turn around, so a unit the
        // suspect has passed would drive off. MW's police spin round: do the same, out of the player's
        // view (behind the camera or far away), then let the AI re-plan in the new direction.
        Vec3 fromPlayer = ci->pos - g_playerPos;
        bool unseen = Dot2D(fromPlayer, g_heading) < 0.0f || c.dist > 120.0f;
        if (c.facingAway > 1.5f && c.dist > 20.0f && c.dist < 250.0f && unseen && g_now - c.lastTurn > 6.0) {
            if (TurnAround(c.car)) {
                if (void* ai = CarAI(c.car)) RefreshAction(ai);
                Order(c);
                Log("unit %d turned around (%.0f m behind)", c.unit, c.dist);
            }
            c.lastTurn = g_now;
            c.facingAway = 0;
        }
    }

    bool seen = false;
    float nearest = 1e9f;
    float bustNearest = 3.4e38f;   // MW 0x443BA0 loop: horizontal distance of the nearest unit within 1.5 m in height
    float min3All = 3.4e38f;       // B85: mMinDistanceToTarget
    const bool holdTimers = g_test.active && g_test.holdTimers; // DB6 explicit state override; actual sight still sampled
    if (!holdTimers) g_sinceSeen += dt; // +0x168 += dt, then the units' own sight memory can lower it
    // test switch -trafficsearch (hidden runs): the units see nothing from 40 s to 75 s after the first pursuit starts,
    // so search mode and the units' AIActionTraffic run (roadblock sight below too)
    static const bool trafficSearch = bgtest::On() && strstr(GetCommandLineA(), "-trafficsearch");
    static double s_tsStart = 0;
    if (trafficSearch && s_tsStart == 0 && g_mode == Mode::Pursuit) s_tsStart = g_now;
    const bool tsBlind = trafficSearch && s_tsStart > 0 && g_now - s_tsStart >= 40.0 && g_now - s_tsStart < 75.0;
    for (auto& c : g_cops) {
        if (g_cfg.copDriver && c.noBody > 0) continue;   // only a unit that is really there sees or busts you
        const CarInfo* ci = InfoFor(c.car);
        // MW AIVehiclePursuit::Update (0x42AC90): +0x798 += dT every update; every 0.25 s (visibility timer, 0.25 at the
        // start so the first update tests) CanSeeTarget, and a pass sets it to -0.25: the unit counts as seeing you
        // (GetTimeSinceTargetSeen <= 0) for 0.25 s after each passed test. Until 2026-11-17 the mod tested every frame
        // and wanted a steady 0.4 s view before a unit that had lost you saw you again (improvised).
        c.unseenFor += dt;
        c.regain += dt;   // (the visibility timer)
        if (c.regain >= 0.25f) {
            c.regain -= 0.25f;
            if (ci && CanSee(*ci) && !tsBlind) c.unseenFor = -0.25f;
        }
        const bool sees = c.unseenFor <= 0.0f;
        if (sees) seen = true;
        if (sees) { c.observedPlayer = g_playerPos; c.haveObservedPlayer = true; }
        if (ci && sees != c.sawLast) {   // sight changes, for tuning the building check
            Log("sight: unit %d %s at %.0f m (cop %.0f %.0f %.0f, you %.0f %.0f %.0f)", c.unit, sees ? "SEES you" : "lost you",
                c.dist, ci->pos.x, ci->pos.y, ci->pos.z, g_playerPos.x, g_playerPos.y, g_playerPos.z);
            c.sawLast = sees;
        }
        nearest = std::min(nearest, c.dist);
        if (!holdTimers) g_sinceSeen = std::min(g_sinceSeen, c.unseenFor);
        if (ci && fabsf(ci->pos.z - g_playerPos.z) < 1.5f) bustNearest = std::min(bustNearest, Len2D(ci->pos - g_playerPos));
        if (ci) min3All = std::min(min3All, Len(ci->pos - g_playerPos));
    }
    // B71: MW AIPursuit::Update, the roadblock block after the units loop (nfsmw AIPursuit.cpp:1853-1882), every state
    // (cooldown included). Not hidden from cars (NF13 g_hidden = IsHiddenFromCars): IRoadBlock::GetMinDistanceToTarget
    // (AIRoadBlock.cpp) = the nearest active, undestroyed roadblock car (3-D) and the nearest within 1.5 m in height
    // (horizontal); under kRoadBlockLOS 60 m the perp is in sight and mTimeSinceAnyCopSawPerp = 0 (no ray: MW's
    // roadblock cars have no sight test of their own, StartRoadBlock clears their target). Perp cheating: the
    // perp within 300 m of the roadblock centre (d^2 < 90000) and a car within engageRadius 300 + 200 m horizontally
    // for over kRoadBlockCheatTimeout 20 s, or at once in PS_COOL_DOWN; else the cheat point/time restart. Cheating,
    // no car added yet (mNumRBCopsAdded == 0) and a nearest car: RemoveVehicle from the roadblock, AddVehicle to the
    // pursuit (OnAttached -> StartPursuit = AIGoalPursuit; mNumCopsRequiredToEvade++). U2 adaptations: z is up;
    // AddVehicle = Recruit (the mod's unit join) with the car's roadblock damage carried over; the engagement pool
    // (g_eng.pool) stands for mNumCopsRequiredToEvade. AIPursuit::SpikesHit (the other release) has no caller in MW.
    for (auto& rb : g_roadblocks) {
        if (!rb.ofPursuit || g_mode == Mode::Idle) continue;
        if (!g_hidden) {
            float min3 = 3.4e38f, minxz = 3.4e38f;
            void* near3 = nullptr;
            for (void* car : rb.cars) {
                const CarInfo* ci = InfoFor(car);
                if (!ci || !ci->inWorld || IsWreck(car)) continue;
                const Vec3 d = ci->pos - g_playerPos;
                const float d3 = Len(d), dxz = Len2D(d);
                if (d3 < min3) { min3 = d3; near3 = car; }
                if (fabsf(d.z) < 1.5f && dxz < minxz) minxz = dxz;
            }
            if (near3) rb.nearest = near3;   // (left unchanged when no car qualifies, as MW's out pointer)
            min3All = std::min(min3All, min3);   // B85: RBMinDistance3 < MinDistanceToTarget3 (AIPursuit.cpp:1858)
            const bool rbSees = min3 < 60.0f && !tsBlind;   // kRoadBlockLOS (AIPursuit.cpp:1609)
            if (rbSees != rb.inSight)
                Log("B71: roadblock %d car %p %.0f m from the suspect: %s", rb.id, near3, min3, rbSees ? "in sight (kRoadBlockLOS 60 m)" : "out of kRoadBlockLOS");
            rb.inSight = rbSees;
            if (rbSees) { if (!holdTimers) g_sinceSeen = 0.0f; seen = true; }
            rb.cheating = false;
            if (minxz < 500.0f) {
                const Vec3 c = g_playerPos - rb.pos;
                if (c.x * c.x + c.y * c.y + c.z * c.z < 90000.0f) {
                    rb.cheatTime += dt;
                    if (rb.cheatTime > 20.0f || g_mode == Mode::Cooldown) rb.cheating = true;
                } else { rb.cheatPoint = g_playerPos; rb.cheatTime = 0.0f; }
            }
        }
        if (rb.cheating && rb.copsAdded == 0 && rb.nearest) {
            void* car = rb.nearest;
            auto it = std::find(rb.cars.begin(), rb.cars.end(), car);
            const CarInfo* ci = InfoFor(car);
            if (it != rb.cars.end() && ci && ci->inWorld) {
                rb.cars.erase(it);   // IRoadBlock::RemoveVehicle (Detach)
                const auto rc = g_rbCops.find(car);
                const float damage = rc != g_rbCops.end() ? rc->second.damage : 0.0f;
                if (Recruit(*ci, false)) {
                    g_cops.back().damage = damage;
                    ++g_eng.pool;    // mNumCopsRequiredToEvade++
                    ++rb.copsAdded;  // mNumRBCopsAdded++
                    Log("B71: roadblock %d car %p leaves the roadblock for the pursuit (%s, cheat time %.1f s, %.0f m from the centre, damage %.2f)",
                        rb.id, car, g_mode == Mode::Cooldown ? "cooldown" : "perp near it over 20 s", rb.cheatTime, Len(g_playerPos - rb.pos), damage);
                }
            }
            rb.nearest = nullptr;
        }
    }
    if (g_sinceSeen < kLoseSightTime) g_lastSeenPos = g_playerPos;   // 0x443BA0: +0x154 set -> +0x158 = target position
    g_minDistToTarget = min3All;   // B85
    UpdateSpeedInfractions();
    UpdateOffRoadInfraction();
    // Patrols that see you join in: MW 0x42F570 / 0x429EF0 with the suspect in a pursuit (handed over by 0x4314C0 +0xC0).
    for (auto& c : g_cars) {
        const char* why = nullptr;
        if (c.patrol && !c.cop && MwEngageTest(c, true, &why) && int(g_cops.size()) < MaxActiveCops() && CopsAvailable() > 0) {
            Recruit(c, true);
            seen = true;
            break;
        }
    }

    // MW AIPursuit update 0x443BA0's engagement pool (0x44411A..0x4442F1, 0x444542..0x444574): the units within
    // FullEngagementRadius (3D, of the suspect) are engaged (+0x154) and get the engaged flag (cop iface 0x4038E0 vt+0x88;
    // not in search mode); the pool grows so it covers them and always has one unit left; with that at or under
    // NumCopsToTriggerBackup backup is called (state 1, BackupCallTimer: HUD countdown) and when the timer runs out the
    // pool is reset (IPursuit vt+0x138, 0x40A9B0). Search mode (the mod's cooldown) is state 2 in the same field: it ends a
    // pending backup call. (Support vehicles, IPursuit vt+0x4C - Rhinos, Cross - aren't counted, only flagged.)
    {
        const mw::HeatLevel& h = H();
        if (g_mode == Mode::Cooldown) g_eng.state = 2;
        else if (g_eng.state == 2) g_eng.state = 0;
        int engaged = 0;
        for (auto& c : g_cops) {
            const CarInfo* ci = InfoFor(c.car);
            if (!ci || !ci->inWorld) continue;
            const Vec3 d = ci->pos - g_playerPos;
            if (sqrtf(d.x * d.x + d.y * d.y + d.z * d.z) >= h.fullEngagementRadius) continue;
            if (!c.support) ++engaged;   // NF8: IPursuit vt+0x4C support vehicles aren't counted...
            if (g_eng.state != 2) {      // ...but get the flag (nfsmw AIPursuit.cpp:1816-1823), so their minimap icon (live83)
                if (c.support && !c.engaged) Log("NF4 minimap: support unit %d (%s) within the engagement radius: has an icon", c.unit, c.typeName);
                c.engaged = true;
            }
        }
        g_eng.engaged = engaged;
        int avail = g_eng.pool - g_eng.lost;
        if (avail <= 0) { ++g_eng.pool; ++avail; }
        if (engaged - avail > 0) g_eng.pool += engaged - avail;
        if (g_eng.pool != 0 && g_eng.state == 0 && avail <= g_eng.trigger) {
            g_eng.state = 1;
            g_eng.timer = h.backupCallTimer;
            Log("backup called: pool %d, lost %d, engaged %d, arriving in %.0f s", g_eng.pool, g_eng.lost, engaged, g_eng.timer);
        }
        // B84: the countdown runs only while the suspect is in sight (nfsmw AIPursuit.cpp:1890-1931: inside
        // mIsPerpInSight && !busted && !bailed; mIsPerpInSight = a unit saw it within 7 s, :2000)
        if (g_eng.state == 1 && g_sinceSeen < kLoseSightTime && (g_eng.timer -= dt) <= 0.0f) {
            g_eng.state = 0;
            ResetEngagement();
            Log("backup arrived: pool %d", g_eng.pool);
        }
    }

    // MW AICopManager update 0x43E8D0, per live pursuit (search mode included; the pick's +0xE8/+0xE9 gates aren't
    // mapped): with no roadblock pending (+0xBC) and fewer active cop vehicles than +0x98, the pursuit's next unit
    // (0x42BA50, its roster scaled to the pool by 0x424110) is placed (0x430E60, SpawnUnit); then, still with none
    // pending, the pursuit is asked for a roadblock (vt+0x84, RoadblockRequest; in search mode too) and a
    // non-zero answer is kept pending (+0xB8). A pending roadblock is built (0x43DD30) once the pursuit has none
    // (vt+0x3C), retried every update until it is (cops need vehicles meanwhile: ICopMgr vt+0x14); one the pursuit
    // already has drops the request.
    g_spawnTimer -= dt;   // AIPursuit update 0x443BA0 (+0x10C)
    g_rbTimer -= dt;      // +0x110 (IPursuit +0xC8)
    // NF8: the support timer +0x210 and the cop manager's +0xB0 (both taken as counting down by dt), and the request's
    // duration (0x443EB7: -= dt while its state is set; run out -> 0x42B410), then the dispatcher (0x43E770, first in
    // 0x43E8D0's per-pursuit loop)
    g_supportTimer -= dt;
    g_heavyWait -= dt;
    if (g_support.state && (g_support.duration -= dt) <= 0.0f) EndSupport("duration");
    DispatchSupport();
    if (!holdTimers) g_searchTimer += dt; // +0x170 (0x443BA0 every update)
    {
        const mw::HeatLevel& h = H();
        for (int i = 0; i < h.numCopTypes; ++i) carpool::RequestModel(carpool::CopTypeByName(h.cops[i].vehicle));
        // B100 (U2 adaptation): MW loads its arrest car (COPMIDSIZEINT) for the scene; here it streams with the pursuit
        // so it is in when a bust starts the scene (arrest.cpp)
        carpool::RequestModel(carpool::CopTypeByName(copdamage::kNisCopCar));
        if (!g_rbPending) {
            if (ActiveCopVehicles() < kMaxCopsInWorld) {
                int pick = PickNextUnit();
                if (pick >= 0) { g_copsNeedAt = g_now; SpawnUnit(pick); }   // (0x426C10: a cop needs a vehicle)
            }
            g_rbPending = RoadblockRequest();   // (in search mode too: 0x4194B0's search chance)
        }
        if (g_rbPending) {
            if (PursuitHasRoadblock()) g_rbPending = g_rbCarsWanted = 0;
            else {
                g_copsNeedAt = g_now;
                if (BuildRoadblock()) g_rbPending = g_rbCarsWanted = 0;   // (the new roadblock is the pursuit's)
            }
        }
    }

    UpdateHiding(dt, holdTimers);

    // NF23: MW's AIPursuit::Update clamps the heat between its base and mMaximumHeat every update (nfsmw AIPursuit.cpp:1687)
    if (g_mode != Mode::Idle && g_heat > MaxHeat()) { g_heat = MaxHeat(); g_heatFraction = 0; }

    if (g_mode == Mode::Pursuit) {
        g_evadeMeter = 0;   // (outside search mode)
        const int previousHeat = g_heat;
        const float previousFraction = g_heatFraction, heatPeriod = std::max(EscalationTime(), 0.001f);
        // MW 0x443CAB excludes search; 0x443DB3 adds dt / (TimePerHeatLevel * bin multiplier)
        // to the car heat float. Carry the fraction across integer rises and subsequent pursuits.
        const int maxHeat = MaxHeat();   // NF23
        if (g_heat < maxHeat && (!g_test.active || !g_test.heatLock))
            g_heatFraction += dt / heatPeriod;
        while (g_heat < maxHeat && g_heatFraction >= 1.0f) {
            g_heat++;
            g_heatFraction -= 1.0f;
            ResetEngagement();   // 0x42EBF0: a heat rise resets the pursuit's pool (IPursuit vt+0x138)
            char buf[32]; sprintf_s(buf, "HEAT LEVEL %d", g_heat);
            Center(buf, RGBA(255, 120, 40), 2.5f);
            // (P9: the heat jump line is MW's, from the native speech director's 0x71D080 reading g_heat + fraction)
            Log("heat %d, next level in %.0f s", g_heat, EscalationTime());
        }
        if (g_heat >= maxHeat) g_heatFraction = 0;
        if (g_heat != previousHeat) Log("P10 heat advance: before=%d+%.8f dt=%.8f period=%.3f after=%d+%.8f",
            previousHeat, previousFraction, dt, heatPeriod, g_heat, g_heatFraction);
        const mw::HeatLevel& h = H();
        // MW (nfsmw AIPursuit.cpp:1650-1653, 1918-1923): mTotalPursuitTime += dT outside PS_COOL_DOWN; RepPointsPerMinute
        // is added when int(time x 0.1) changes while the suspect is in sight (mIsPerpInSight: a unit saw it within 7 s)
        // and not busted. (Before live30 the mod counted wall time from the pursuit start: cooldown time counted, and
        // the bounty it missed was paid the moment the suspect was found again.)
        const float timeBefore = g_pursuitTime;
        g_pursuitTime += dt;
        if (g_sinceSeen < kLoseSightTime && int(timeBefore * 0.1f) != int(g_pursuitTime * 0.1f)) {
            char reward[80]; sprintf_s(reward, "%.0f s PURSUIT TIME", floorf(g_pursuitTime * 0.1f) * 10.0f);
            RecordBounty(h.bountyPer10s, reward, true);
        }
        // (B85: speeding infractions are MW's speed sensor, UpdateSpeedInfractions; SpeedLimitKmh is retired, B86)

        // P10, MW AIPursuit 0x443BA0 (0x444B00..): +0x168 = time since any unit saw the suspect (g_sinceSeen); over
        // 7 s ([0x890858]) and 2.5 s ([0x890D34]) after the last switch (+0x170) the pursuit goes into search mode
        // (+0x16C, state +0x258 = 2): spawn timer capped at TimeBetweenCopSpawn (+0x10C), engaged flags no longer set,
        // the roster cut to NumPatrolCars (0x424110), new units placed at patrol spots (0x430E60, SpawnUnit).
        // +0x168 starts at -5 s
        // (ctor 0x442D00), so a pursuit nobody sees goes into search mode after 12 s.
        g_loseSight = std::min(std::max(g_sinceSeen, 0.0f), kLoseSightTime);
        if (!holdTimers && g_sinceSeen > kLoseSightTime && g_searchTimer > 2.5f) {
            g_searchTimer = 0.0f;
            g_mode = Mode::Cooldown;
            // P10: MW 0x44499C..0x4449A4 loads [0x91E014], pushes 0x40 and calls 0x5FDDA0
            // on entering search, gated by IPursuit vt+0x8C (player pursuit). U2 adaptation: this
            // controller only owns the player's pursuit; AddInfraction replaces MW's career bitfield/event.
            AddInfraction(mw::INF_RESISTING_ARREST);
            Log("search mode: no unit has seen the suspect for %.1f s (evade timeout %.0f s)", g_sinceSeen, H().evadeTimeout);
            g_spawnTimer = std::min(g_spawnTimer, h.timeBetweenCopSpawn);   // MW 0x443BA0 (0x44495C) at cooldown start
            g_cooldownTotal = std::max(1.0f, h.evadeTimeout - kLoseSightTime);
            g_cooldownLeft = std::max(0.0f, h.evadeTimeout - g_sinceSeen - g_hiddenZoneTime);
            Center("COOLDOWN", RGBA(90, 160, 255), 2.0f);
            // (P9: the lost-suspect and search lines are MW's, the native speech director's 0x720850 / 0x71F6E0; B59: the
            // music follows from the mood machine, nativespeech)
        }

        // MW bust meter (AIPursuit 0x443BA0, ~0x444400): the 4 Hz update (task 0.25, AIPursuit +0x54) sets the rate
        // +0x120 = its dt x 0.25 (0x8910F0) while a unit saw the suspect within 7 s (+0x154: +0x168 < 0x890858), the
        // suspect is under BustSpeed (km/h x 0.2778, 0x89098C) and the nearest unit within 1.5 m in height is under 15 m;
        // else its dt x -0.5 (0x891068). The every-update task (1.0, +0x58) adds +0x120 to the meter +0x11C (>= 0), so it
        // moves 4x the rate per second: +1/s, -2/s; busted above 5.0 (0x890DA4). The suspect flashing after a manual reset
        // (0x40E6C0 vt+0x14 == 1, IRBVehicle::GetInvulnerability() == INVULNERABLE_FROM_MANUAL_RESET, nfsmw AIPursuit.cpp
        // :1893): the speed check is skipped, the distance x6 (90 m) and the rate x4 (g_manualResetAt, ManualResetHook).
        // A world-moment NIS (0x9885C8 vt+0x64, INIS::IsWorldMomement: the breakers' EPlayRaceNIS "Moment", NF11's
        // arrest::MomentStart) sets the rate 0. The units' AIGoalStopShort at the bust: UpdateStopShort.
        const bool flashing = g_now - g_manualResetAt < 2.0;   // Tweak_ResetInvulnerablitiyTime
        float rate = g_sinceSeen < 7.0f && (flashing || g_speed < h.bustSpeed * 0.2777778f) &&
                     bustNearest < kBustDistance * (flashing ? 6.0f : 1.0f) ? (flashing ? 1.0f : 0.25f) : -0.5f;
        if (g_sinceSeen < 7.0f && arrest::MomentActive()) rate = 0.0f;
        if (g_cfg.testNoBust) rate = -0.5f;   // [Test] NoBust: long pursuits in background tests
        if (!holdTimers) g_bustTimer = Clamp(g_bustTimer + 4.0f * rate * dt, 0.0f, kBustTime);
        if (!holdTimers && g_bustTimer >= kBustTime) { EndPursuit(true); return; }
    } else {  // Cooldown (MW search mode)
        // P10, 0x443BA0: evaded once (+0x164 hiding-zone time (NF13: g_hiddenZoneTime) + +0x168) / EvadeTimeout (+0x144)
        // reaches 1
        // (state 4, ICopMgr vt+0x2C); the search ends when a unit has seen the suspect within 7 s and 2.5 s have
        // passed since the switch (+0x170), else the meter +0x13C decays (x 0.93).
        g_bustTimer = 0;
        const mw::HeatLevel& h = H();
        if (g_sinceSeen > kLoseSightTime) g_evadeMeter = Clamp((g_hiddenZoneTime + g_sinceSeen) / std::max(h.evadeTimeout, 1.0f), 0.05f, 1.0f);
        else {
            // x 0.93 per AIPursuit update: MW's simulate task runs at rate 0.25 (AIPursuit.cpp:594, 15 a second); the mod's
            // update runs every frame, so the decay is stepped on that rate (simtick.h; at 178 fps it decayed ~12x too fast).
            static SimTick s_pursuitTick;
            if (s_pursuitTick.Step(15.0)) g_evadeMeter = std::max(g_evadeMeter * 0.93f, 0.05f);
        }
        if (!holdTimers && g_sinceSeen <= kLoseSightTime && g_searchTimer > 2.5f) {
            g_searchTimer = 0.0f;
            g_mode = Mode::Pursuit;
            g_loseSight = 0;
            Log("search mode ends: a unit saw the suspect %.1f s ago", std::max(g_sinceSeen, 0.0f));
            Center("PURSUIT", RGBA(255, 60, 60), 2.0f);
            // (P9: found again: MW's ReInitPursuit / Spotted / RegainVisual from the Pursuit flow, state 2 with +0x10 = 3)
        } else if (!holdTimers && g_sinceSeen > kLoseSightTime) {
            const float elapsed = g_sinceSeen + g_hiddenZoneTime;   // MW sumTimeElapsed
            g_cooldownLeft = std::max(0.0f, h.evadeTimeout - elapsed);
            if (elapsed / h.evadeTimeout >= 1.0f) {
                Log("evaded: %.1f s out of sight + %.1f s hiding-zone time", g_sinceSeen, g_hiddenZoneTime);
                EndPursuit(false);
                return;
            }
        }
    }
    g_meterLead = MwMeterLead(nearest);
    g_stage = "roles";
    UpdateJerk(dt);   // AIPursuit::OnTask: UpdateJerk, then UpdateFormation
    AssignRoles(dt);
}

// MW's licensed tracks stop while the pursuit music plays: U2's EA Trax song is paused for the pursuit (and
// its ending) and resumed afterwards. The pause is re-asserted every second because U2's own pause menu
// resumes the song when it closes.
void PauseTrax(bool pause) {
    __try {
        BYTE* player = Read<BYTE*>(kTraxPlayer);
        if (!player) return;
        reinterpret_cast<void(__cdecl*)(DWORD, char)>(kPauseStream)(*reinterpret_cast<DWORD*>(player + kTraxStream), pause ? 1 : 0);
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
}
void UpdateTrax() {
    // B45: MW's event-54 busted music (~3.4 s) finishes before the arrest NIS does. Keep U2's licensed song
    // paused through the bust UI as well (U2 adaptation; the MW music graph is unchanged).
    bool want = g_active && (g_arrestPending || arrest::Active() || mwhud::ShowingResults() ||
        (g_cfg.music && ((!g_startPending && g_mode != Mode::Idle) || music::Playing())));
    if (want && (!g_traxPaused || g_now - g_traxAsserted > 1.0)) {
        if (!g_traxPaused) Log("EA Trax paused for the pursuit");
        PauseTrax(true);
        g_traxPaused = true;
        g_traxAsserted = g_now;
    } else if (!want && g_traxPaused) {
        PauseTrax(false);
        g_traxPaused = false;
        Log("EA Trax resumed");
    }
}

// MW leaves the pursuit music after an escape (live50, user: "escaping still plays the annoying ending sting after a
// while"): PFEATrax's update 0x4E7770 in state 1 (interactive) calls 0x4E7570, which keeps the graph only while the mood
// object's pursuit exists (0x701070: +0x20C vt+0x10 != -1); once it is gone it fades 0.1 s (0x4DF6D0) and posts the
// free-roam event (vt+0x38 = 0x4DF110, state 2). MW log 2026-11-27: escape code 14 at 10:04:50.4, pursuit gone at 53.6,
// free-roam event 17 at 58.8 right after the results page, cutting the 10.3 s ending piece (node 1104) 7 s in, so MW's
// sting never plays. U2 adaptation: U2's free-roam music is EA Trax, so the mod stops the graph (Stop's ~150 ms fade) once
// the escape's results page has closed, and UpdateTrax resumes the song. Busted is unchanged (the arrest keeps it).
void CutEscapeMusic() {
    if (!g_escapeMusicCut) return;
    if (g_moodMusic) { g_escapeMusicCut = false; return; }   // MoodKeepsMusic stops it, as MW
    if (g_startPending || g_mode != Mode::Idle) { g_escapeMusicCut = false; return; }   // a new pursuit took over
    if (mwhud::ShowingResults()) return;
    g_escapeMusicCut = false;
    if (music::Playing()) music::Stop("MW free-roam switch after the escape (0x4E7570)");
}

// PFEATrax 0x4E7570 (state 1, interactive): the graph is kept only while the mood exists and has a state (0x701070:
// [+0x20C] vt+0x10 != -1; also needs volume, untouched here: the mod's mood resets at volume 0). Otherwise it fades
// 0.1 s (0x4DF6D0) and posts the area's ambient event (vt+0x38, [0x8EFD20 + 4 x +0x11C], e.g. 0x134209F: ambstate 0 ->
// branch to node -1 immediate, volume 0, ambient node 3648 fading in). MW 2026-12-09 (logs/2026-12-09-mw-states.log,
// bust 22:53:34.9 and safehouse escape 22:58:47.9): the ending piece plays on (the results screen state 5 pauses only
// stream +0x1C), the sting part begins (22:53:45.160 / 22:58:58.442), the mood goes 999 -> -1 and the ambient event is
// posted in the same millisecond: the sting is cut at its start, so MW's sting is never heard. U2 adaptation: U2's
// free-roam music is EA Trax, so the graph stops (Stop's ~150 ms fade) and UpdateTrax resumes the song; MW's ambient
// beds (MW_Music.mpf section 6) aren't played. Without the mood (CopChatter off) the old escape cut stays.
void MoodKeepsMusic() {
    if (!g_moodMusic || !music::Playing() || nativespeech::MoodState() != -1) return;
    g_moodMusic = false;
    music::Stop("MW 0x4E7570: the mood ended (0x701070), switch to the ambient event");
}

void UpdateMusic() {
    MoodKeepsMusic();
    CutEscapeMusic();
    UpdateTrax();
    HWND hwnd = Read<HWND>(kGameHwnd);
    bool presentationHold = arrest::Active() || (MwHud() && mwhud::ShowingResults());
    const auto pauseState = Read<const BYTE*>(0x8900D8);
    if (presentationHold && pauseState && ReadAt<int>(pauseState, 0) == 6 &&
        reinterpret_cast<char(__cdecl*)(const char*)>(0x52CF60)("UI_Pause.fng")) presentationHold = false;
    music::Freeze(g_paused && !presentationHold);   // MW's pause menu stops the music in place (music.cpp g_frozen)
    music::Mute(hwnd && GetForegroundWindow() != hwnd);
    if (g_cfg.chatter) chatter::Mute((g_paused && !(MwHud() && mwhud::ShowingResults())) || (hwnd && GetForegroundWindow() != hwnd));
    TickBreakerStream();
    arrest::MomentTick();
    // (P9: the status and search lines are MW's, the native speech director's 0x71C930 / 0x720850; B59: the music's
    // controller and part events are the mood machine's, nativespeech MoodUpdate)
}

// ---- MW cop sirens ----
// AIVehiclePursuit::UpdateSiren (nfsmw AIVehiclePursuit.cpp, every update of a pursuit AI): the unit's Sound::SirenState.
// SoundAI reads come from the speech controller (nativespeech::ForSiren). pursuitlevels SirenInitMinPeriod 0.5 /
// SirenInitVariation 1.5 / SirenScreamPeriod 60 (the same in all 21 records, tools/mw_pursuitlevels.json); the other
// three are the heat's (mw_tables.h). Not modelled: race / D-Day pursuits and a second pursuit (U2 has neither);
// !IsGlareOn(LIGHT_COPS) -> SIREN_DIE / OFF (a pursuit unit's light bar is on; units ordered off and wrecks are out of
// the pursuit, so OFF). U2 adaptation: mT_siren is set at the unit's first siren update (MW: the AI's ctor /
// ResetInternals at spawn).
constexpr float kSirenInitMinPeriod = 0.5f, kSirenInitVariation = 1.5f, kSirenScreamPeriod = 60.0f;
float g_sirenVariation = -1.0f;   // UpdateSiren's function-static `variation`, shared by every unit, set on first use

void UpdateCopSiren(Cop& c, const nativespeech::SirenView& sa) {
    if (!c.sirenTimers) { c.tSiren[0] = c.tSiren[1] = c.tSiren[2] = g_now; c.sirenTimers = true; }
    const auto since = [&](int i) { return float(g_now - c.tSiren[i]); };
    // soundai, ipursuit, mInPursuit and GetPursuitSpecs().IsValid()
    if (c.fleeing || g_mode == Mode::Idle || sa.focus == 999) { c.sirenState = siren::OFF; return; }
    bool doAI = true;
    if (sa.focus == 1 && sa.duration < 5.0f) {   // kPursuitFlow, GetPursuitDuration < 5: opening yelps of 0.5 s
        doAI = false;
        if (g_sirenVariation < 0.0f) g_sirenVariation = kSirenInitMinPeriod + Rand01() * kSirenInitVariation;
        if (since(0) > g_sirenVariation && c.sirenState == siren::OFF) { c.tSiren[1] = g_now; c.sirenState = siren::YELP; }
        if (c.sirenState == siren::YELP && since(1) > 0.5f) {
            c.sirenState = siren::OFF;
            g_sirenVariation = kSirenInitMinPeriod + Rand01() * kSirenInitVariation;
            c.tSiren[0] = g_now;
        }
    } else if (sa.focus == 0x29A) {             // kLost
        c.sirenState = siren::OFF;
        doAI = false;
        c.tSiren[0] = g_now;
    }
    if (!doAI) return;
    const mw::HeatLevel& h = H();
    const float tStart = since(0);
    const bool high = sa.highIntensity;          // SoundAI::IsHighIntensity
    const bool initializing = tStart < 6.0f;
    if (!initializing && c.sirenInit) { c.tSiren[1] = g_now; c.sirenState = high ? siren::YELP : siren::WAIL; }
    c.sirenInit = initializing;
    if (initializing) {
        c.sirenState = !high ? siren::YELP : tStart < 3.0f ? siren::SCREAM : siren::YELP;
        return;
    }
    // IsCollapseActive / IsFinisherActive (+0xF8 >= 0) / cop speech playing: ReInitPursuit 160, Spotted 214,
    // BullhornArrest 222, Bullhorn 64 (native event ids) - for a unit in formation
    const int p = sa.playingId;
    if ((g_collapsed || g_goalTime >= 0.0f || p == 160 || p == 214 || p == 222 || p == 64) && c.inFormation) {
        if (high) {
            const float tScream = since(2);
            if (c.sirenState != siren::SCREAM && tScream > kSirenScreamPeriod) { c.sirenState = siren::SCREAM; c.tSiren[2] = g_now; }
            else if (tScream > h.sirenMaxScreamTime) { c.sirenState = siren::YELP; c.tSiren[2] = g_now; }
        } else {
            c.sirenState = siren::YELP;
        }
        c.tSiren[1] = g_now;
    } else {
        const float tConst = since(1);
        if (tConst > h.sirenWailPeriod + h.sirenMaxYelpTime) { c.sirenState = siren::WAIL; c.tSiren[1] = g_now; }
        else if (tConst > h.sirenWailPeriod) c.sirenState = siren::YELP;
    }
}

// EAX_CarState::GetSirenState: the AI's state; a car of any roadblock wails (UpdateSiren's is_in_rb, last)
int SirenStateOf(void* car) {
    if (IsRoadblockCar(car)) return siren::WAIL;
    for (const auto& c : g_cops) if (c.car == car) return c.sirenState;
    return siren::OFF;
}

// CSTATEMGR_CopCar's four states (EnterWorld: 4 x CreateState, m_fConnectDistance 135 m), each with its CARSFX_Siren
// (InitSFX on attach: tSirenState 6 + Random(2), state OFF) and SFXCTL_3DCarPos (SFXCTL_3DObjPos inputs / doppler).
struct SirenSlot {
    void* car = nullptr;
    float tState = 0.0f;                         // CARSFX_Siren tSirenState
    int state = siren::OFF, prev = siren::OFF;   // m_SirenState / m_PrevSirenState
    bool enabled = false;
    double tDeath = 0;                           // mT_death
    int type = siren::OFF, distance = 0;         // the Csis::SIREN TYPE (OFF: none) / DISTANCE set this update
    float prevDist = 0, prevVel = 0;             // SFXCTL_3DObjPos m_fDistToRef[0][0] / m_fdvelmag_car[0]
    bool haveDist = false;
};
SirenSlot g_sirenSlots[siren::kVoices];
mwmix::SirenVoice g_sirenMix[siren::kVoices];
double g_sirenLogAt = 0;

// SFXCTL_3DObjPos::SetCameraAngle: bAngle of the car (2-D, from the camera) against the camera direction, ~ on one side
int SirenCameraAngle(const Vec3& p, const Vec3& cam, const Vec3& fwd) {
    float nx = p.x - cam.x, ny = p.y - cam.y, fx = fwd.x, fy = fwd.y;
    const float l = hypotf(nx, ny), fl = hypotf(fx, fy);
    if (l < 1e-4f || fl < 1e-4f) return 0;
    nx /= l; ny /= l; fx /= fl; fy /= fl;
    int a = int(acosf(Clamp(nx * fx + ny * fy, -1.0f, 1.0f)) * (32768.0f / 3.14159265f)) & 0xFFFF;
    // MW's 90 deg = speaker A = channel 0 (left), so a car on the left (cross(fwd, n) > 0 in U2's frame) is 0..180 and
    // one on the right 180..360. Live35 (2026-11-20, user): the first version inverted the left side and the stereo
    // came out reversed.
    if (fx * ny - fy * nx < 0.0f) a = ~a & 0xFFFF;
    return a;
}

void SirenAttach(SirenSlot& sl, void* car) {
    sl = SirenSlot{};
    sl.car = car;
    sl.tState = 6.0f + Rand01() * 2.0f;   // CARSFX_Siren::InitSFX: Random(2) + 6
}

void UpdateSiren() {
    UpdateMusic();
    static double last = 0;
    const float dt = (g_paused || last <= 0) ? 0.0f : float(std::min(0.1, std::max(0.0, g_now - last)));
    last = g_now;
    if (!g_cfg.siren) return;
    const HWND hwnd = Read<HWND>(kGameHwnd);
    siren::Mute(g_paused || (hwnd && GetForegroundWindow() != hwnd));
    const nativespeech::SirenView sa = nativespeech::ForSiren(g_mode != Mode::Idle, g_heat, g_pursuitTime);   // (B83 pursuit time)
    for (auto& c : g_cops) {
        const int was = c.sirenState;
        UpdateCopSiren(c, sa);
        static const bool sirenLog = strstr(GetCommandLineA(), "-sirenlog") != nullptr;   // test switch: every change
        if (c.sirenState != was && (g_debug || sirenLog))
            Log("siren: unit %d %d -> %d (focus %d, %.1f s, high %d, playing %d)", c.unit, was, c.sirenState, sa.focus,
                sa.duration, int(sa.highIntensity), sa.playingId);
    }
    Vec3 cam{}, camFwd{};
    const bool haveCam = g_active && CameraPos(&cam, &camFwd);
    // CSTATEMGR_CarState::UpdateParams for the cop context, in the car list's order: a car out of the sim leaves its
    // state; one within 135 m of the camera takes the first free state, one beyond it leaves its state.
    for (auto& sl : g_sirenSlots) {
        const CarInfo* ci = sl.car ? InfoFor(sl.car) : nullptr;
        if (sl.car && (!ci || !ci->inWorld || !haveCam)) sl = SirenSlot{};
    }
    if (haveCam) {
        for (const auto& ci : g_cars) {
            if (!ci.car || !ci.inWorld || !ci.copModel) continue;
            SirenSlot* mine = nullptr;
            for (auto& sl : g_sirenSlots) if (sl.car == ci.car) mine = &sl;
            const bool inRadius = Len(ci.pos - cam) < 135.0f;
            if (mine && !inRadius) *mine = SirenSlot{};
            else if (!mine && inRadius)
                for (auto& sl : g_sirenSlots) if (!sl.car) { SirenAttach(sl, ci.car); break; }
        }
    }
    for (int k = 0; k < siren::kVoices; ++k) {
        SirenSlot& sl = g_sirenSlots[k];
        mwmix::SirenVoice& mv = g_sirenMix[k];
        mv.attached = sl.car != nullptr;
        if (!sl.car) { mv.sirenOn = false; sl.type = siren::OFF; continue; }
        const CarInfo* ci = InfoFor(sl.car);
        const int ai = SirenStateOf(sl.car);
        // CARSFX_Siren::UpdateParams, then ProcessUpdate (UpdateSirenState, TYPE)
        sl.enabled = !(ai == siren::OFF || (sl.state == siren::DIE && g_now - sl.tDeath > 10.0));
        sl.type = siren::OFF;
        if (sl.enabled) {
            sl.prev = sl.state;
            sl.tState -= dt;
            if (sl.tState < 0.0f || ai == siren::SCREAM) { sl.tState = Rand01() * 3.0f; sl.state = ai; }
            // SIREN_OFF: Disable() with input 0 = TYPE WAIL (UpdateParams enables it again next update, so the
            // Csis::SIREN stays and wails); SIREN_DIE: input DIE
            if (sl.state == siren::OFF) sl.type = siren::WAIL;
            else if (sl.state == siren::DIE) { sl.type = siren::DIE; if (sl.prev != siren::DIE) sl.tDeath = g_now; }
            else { sl.type = sl.state; sl.tDeath = g_now; }
        }
        mv.sirenOn = sl.enabled;
        // SFXCTL_3DObjPos::GenerateSinglePlayerMix (input 0, input 3) and UpdateDoppler (input 13, input 15 bit 31)
        mv.distCar = Len2D(ci->pos - g_playerPos);
        mv.azimCam = SirenCameraAngle(ci->pos, cam, camFwd);
        mv.velFlip = false;
        if (dt > 0.0f) {
            float v = Len(ci->vel - g_vel);
            const float d = Len(ci->pos - g_playerPos);
            if (sl.haveDist && sl.prevDist > d) v = -v;
            mv.velFlip = sl.haveDist && ((sl.prevVel < 0.0f && v > 0.0f) || (sl.prevVel > 0.0f && v < 0.0f));
            sl.prevDist = d; sl.prevVel = v; sl.haveDist = true;
            mv.velCar = v;
        }
        sl.distance = Clamp(int(Len(ci->pos - cam) * 12.8f), 0, 0x400);   // SetDISTANCE(DistanceToView x 12.8)
    }
    mwmix::SirenMix(g_sirenMix);
    for (int k = 0; k < siren::kVoices; ++k)   // CARSFX_Siren::ProcessUpdate: SetVOL / SetPAN / SetPITCH_OFFS / SetDISTANCE / SetTYPE
        siren::SetVoice(k, g_sirenSlots[k].type, g_sirenMix[k].vol, g_sirenMix[k].pitchOffs, g_sirenSlots[k].distance,
                        g_sirenMix[k].azimCam);
    siren::Update(dt);
    if (g_now >= g_sirenLogAt) {
        g_sirenLogAt = g_now + 2.0;
        char line[512];
        int n = 0, used = 0;
        for (int k = 0; k < siren::kVoices; ++k) {
            const SirenSlot& sl = g_sirenSlots[k];
            if (!sl.car) continue;
            int unit = -1;
            for (const auto& c : g_cops) if (c.car == sl.car) unit = c.unit;
            ++used;
            n += sprintf_s(line + n, sizeof(line) - n, " [%d: unit %d%s ai %d type %d %.0f m %.1f dB x%.3f az %.0f deg]", k, unit,
                           IsRoadblockCar(sl.car) ? " rb" : "", SirenStateOf(sl.car), sl.type, g_sirenMix[k].distCar,
                           g_sirenMix[k].db / 100.0f, g_sirenMix[k].pitch, g_sirenMix[k].azimCam * (360.0f / 65536.0f));
        }
        if (used) Log("siren voices:%s", line);
    }
}

bool KeyPressed(int vk) {
    // Use only down transitions while focused; stale low-bit presses from another
    // application must never activate a test control when the game regains focus.
    static bool wasDown[256] = {}, wasFocused[256] = {};
    if (vk <= 0 || vk >= 256) return false;
    HWND hwnd = Read<HWND>(kGameHwnd);
    bool focus = hwnd && GetForegroundWindow() == hwnd;
    bool down = (GetAsyncKeyState(vk) & 0x8000) != 0;
    bool pressed = focus && wasFocused[vk] && down && !wasDown[vk];
    wasDown[vk] = down; wasFocused[vk] = focus;
    return pressed;
}

void ForceStartNow() {
    const CarInfo* best = nullptr;
    for (auto& c : g_cars) if (c.usable && (!best || c.dist < best->dist)) best = &c;
    if (g_cfg.copDriver && roads::Loaded() && (!best || best->dist > 120.0f)) {   // nobody near: bring one in
        const CarInfo* spare = nullptr;
        for (auto& c : g_cars) if (c.usable && c.copModel && (!spare || c.dist > spare->dist)) spare = &c;
        // a car the heat doesn't call for would be ordered off at once (DismissExcess, play test 16: a left-over COPGTO
        // at heat 1): it becomes the heat's first roster car
        int ride = -1;
        if (spare && g_cfg.maxHeat > 0) {
            const mw::HeatLevel& h = mw::kHeat[Clamp(g_heat, 1, g_cfg.maxHeat) - 1];
            bool onRoster = false;
            for (int i = 0; i < h.numCopTypes; ++i) onRoster |= !_stricmp(h.cops[i].vehicle, spare->model);
            if (!onRoster && h.numCopTypes > 0) {
                const int t = carpool::CopTypeByName(h.cops[0].vehicle);
                if (t >= 0 && carpool::ModelReady(t)) ride = t;
                else if (t >= 0) carpool::RequestModel(t);
            }
        }
        if (spare && SpawnBehindForF8(*spare, ride)) best = spare;
    }
    g_forcingStart = true;
    StartPursuit(-1, best);
    g_forcingStart = false;
    g_forced = true;
}

bool DebugDismissCop(void* car) {
    if (!car || !g_testCops.count(car) || !InfoFor(car) || arrest::OwnsCar(car)) return false;
    for (auto* list : {&g_cops, &g_fleeingCops})
        for (auto it = list->begin(); it != list->end(); ++it) if (it->car == car) {
            if (list == &g_cops) LeavePursuit(*it);
            Release(*it, true); list->erase(it); break;
        }
    g_patrols.erase(std::remove(g_patrols.begin(), g_patrols.end(), car), g_patrols.end());
    g_patrolDrive.erase(car);
    g_wrecks.erase(std::remove_if(g_wrecks.begin(), g_wrecks.end(), [car](const Wreck& w) { return w.car == car; }), g_wrecks.end());
    UnspawnCar(car); // ownership erased before the pool can reuse this pointer
    Log("DB7 dismissed test-owned car=%p; unrelated cars retained", car);
    return true;
}
void DebugDismissAllCops() {
    const auto owned = g_testCops;
    for (void* car : owned) DebugDismissCop(car);
}

// DB7 U2 placement adaptation: nearest eligible lane inside an explicit region,
// not MW's off-screen random spawn. Never fall back to another side/distance.
bool DebugCopSpot(Vec3* out, float* hx, float* hy, int* segOut, int* laneOut) {
    if (!wroad::Loaded()) return false;
    const Vec3 f = g_heading;
    Vec3 direction = g_test.copSide == 0 ? f : g_test.copSide == 1 ? f * -1.0f
        : g_test.copSide == 2 ? Vec3{-f.y, f.x, 0} : Vec3{f.y, -f.x, 0};
    const Vec3 wanted = g_playerPos + direction * float(g_test.copDistance);
    const float tolerance = std::max(10.0f, g_test.copDistance * 0.25f);
    float best = tolerance;
    bool found = false;
    int probes = 0, rejects = 0;
    for (int seg = 0; seg < int(wroad::g_segs.size()) && probes < 512; ++seg) {
        const auto& sg = wroad::g_segs[seg];
        if (sg.flags & 3) continue;
        const Vec3 p0 = FromMW(wroad::NodeAt(sg.node[0]).pos), p1 = FromMW(wroad::NodeAt(sg.node[1]).pos);
        const float extra = wroad::SegLength(sg) + tolerance;
        if (Len2D(p0 - wanted) > extra && Len2D(p1 - wanted) > extra) continue;
        for (int ln = 0, n = wroad::TrafficLaneCount(seg); ln < n && probes < 512; ++ln) {
            const int lane = wroad::NthTrafficLane(seg, ln);
            for (int k = 0; k <= 10 && probes < 512; ++k) {
                wroad::Nav nav; nav.mode = 0; nav.PlaceInLane(seg, lane, k * 0.1f);
                if (!nav.valid) continue;
                const Vec3 p = FromMW(nav.pos), h = FromMW(nav.fwd), delta = p - g_playerPos;
                const float error = Len2D(p - wanted), distance = Len2D(delta), hl = Len2D(h);
                if (error >= best || distance < 10 || Dot2D(delta, direction) < 0.65f * distance || fabsf(p.z - g_playerPos.z) > 5 || hl < 0.1f) continue;
                ++probes;
                const float x = h.x / hl, y = h.y / hl;
                bool clear = !SpotInWall(p, x, y) && !SpotNotOnRoad(p);
                const Vec3 along{x * 4, y * 4, 0}, across{-y * 1.5f, x * 1.5f, 0}, raised{0, 0, 1};
                if (worldray::Hit(p + raised - along, p + raised + along, worldray::CAT_F2) ||
                    worldray::Hit(p + raised - across, p + raised + across, worldray::CAT_F2)) clear = false;
                for (float sign : {-1.0f, 1.0f}) if (SpotNotOnRoad(p + along * (sign * 0.75f))) clear = false;
                for (const auto& c : g_cars) if (c.car && c.inWorld && Len(c.pos - p) < 10) clear = false;
                const Vec3 center{p.x, p.y, p.z + 1}, ahead{x * 30, y * 30, 0};
                if (worldray::Hit(center, center + ahead, worldray::CAT_F2) && worldray::Hit(center, center - ahead, worldray::CAT_F2)) clear = false;
                if (!clear) { ++rejects; continue; }
                best = error; found = true; *out = p; *hx = x; *hy = y; *segOut = seg; *laneOut = lane;
            }
        }
    }
    Log("DB7 placement: side=%s distance=%d tolerance=%.1f requested=%.1f %.1f %.1f probes=%d rejects=%d found=%d error=%.1f",
        kTestCopSides[g_test.copSide], g_test.copDistance, tolerance, wanted.x, wanted.y, wanted.z, probes, rejects, int(found), found ? best : -1);
    return found;
}

enum DebugAction { DB_SESSION, DB_HEAT, DB_LOCK, DB_FORCE_START, DB_CAPTURE, DB_TABLE,
                   DB_BUST, DB_SCENE, DB_COOLDOWN, DB_COP, DB_AUDIO, DB_GARAGE,
                   DB_BRAKE, DB_COAST, DB_INPUT_RESET, DB_SKIP, DB_ARREST_STATUS, DB_HOLD_TIMERS,
                   DB_NATURAL_START, DB_CAMERA_ONLY, DB_VISION, DB_COP_MODEL, DB_COP_COUNT, DB_COP_DISTANCE, DB_COP_SIDE,
                   DB_AUDIO_STOP, DB_AUDIO_HISTORY, DB_BREAKER, DB_BREAKER_TYPE, DB_HIDING, DB_HIDING_RADIUS, DB_RHINOS, DB_ACTION_COUNT };

// NF11 placement tool (U2 authoring adaptation, debug menu): the user drives to a spot, picks the MW breaker record
// and marks it; spots live in scripts\NFSU2Breakers.ini beside the mod's ini (never the career copy of a test session).
int g_breakerAction = 0, g_breakerRecord = 19;   // 19 = watertowersupport_seq (user's first choice, 2026-10-31)
const char* kBreakerActions[] = {"PLACE NEW", "MOVE / ROTATE NEAREST", "DELETE NEAREST", "FIRE NEAREST (ZONE ONLY)"};
constexpr int kBreakerActionCount = 4;
void BreakerFile(char* path, size_t n) {   // the ASI's own folder (g_statsPath moves to the sandbox in a test session)
    HMODULE self = nullptr;
    GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                       reinterpret_cast<LPCSTR>(&BreakerFile), &self);
    char dir[MAX_PATH] = "";
    GetModuleFileNameA(self, dir, MAX_PATH);
    if (char* slash = strrchr(dir, '\\')) slash[1] = 0;
    sprintf_s(path, n, bgtest::On() ? "%sNFSU2Breakers_test.ini" : "%sNFSU2Breakers.ini", dir);   // hidden runs never touch the user's spots
}
const mw::BreakerModel* BreakerModelFor(int record);   // NF11 (with the breaker drawing)
int g_breakerModel = -1;   // the BREAKER TYPE row's model (index into mw::kBreakerModels, -1: the record's first)
// a record's model: `model` when it is one of the record's script's models, else the first
const mw::BreakerModel* BreakerModelFor(int record, int model) {
    if (model >= 0 && model < mw::kBreakerModelCount && !strcmp(mw::kBreakerModels[model].sequencer, mw::kBreakers[record].sequencer))
        return &mw::kBreakerModels[model];
    return BreakerModelFor(record);
}
const mw::BreakerModel* SpotModel(const BreakerSpot& b) { return BreakerModelFor(b.record, b.model); }
int ModelIndex(const mw::BreakerModel* md) { return md ? int(md - mw::kBreakerModels) : -1; }
// BREAKER TYPE row: steps only through breakers with a ported model (user, 2026-10-31), each model of a record a type
// of its own (the donut shop and the tire shop share donutshoproof_seq #0)
void NextBreakerType(int change) {
    std::vector<std::pair<int, int>> types;
    for (int k = 0; k < mw::kBreakerCount; ++k)
        for (int m = 0; m < mw::kBreakerModelCount; ++m)
            if (!strcmp(mw::kBreakerModels[m].sequencer, mw::kBreakers[k].sequencer)) types.push_back({k, m});
    if (types.empty()) return;
    const int cur = ModelIndex(BreakerModelFor(g_breakerRecord, g_breakerModel));
    int at = -1;
    for (size_t i = 0; i < types.size(); ++i)
        if (types[i].first == g_breakerRecord && (types[i].second == cur || cur < 0)) { at = int(i); break; }
    if (at < 0) {   // the record has no ported model: the next one after it
        at = 0;
        while (at < int(types.size()) && types[at].first < g_breakerRecord) ++at;
        if (change > 0) --at;
    }
    const int n = int(types.size());
    at = ((at + change) % n + n) % n;
    g_breakerRecord = types[at].first;
    g_breakerModel = types[at].second;
}
void LoadBreakerSpots() {
    char path[MAX_PATH]; BreakerFile(path, sizeof(path));
    g_breakerSpots.clear();
    const int count = GetPrivateProfileIntA("Breakers", "Count", 0, path);
    for (int i = 1; i <= count; ++i) {
        char sec[24], seq[64], buf[64]; sprintf_s(sec, "Breaker%d", i);
        GetPrivateProfileStringA(sec, "Sequencer", "", seq, sizeof(seq), path);
        const int rec = GetPrivateProfileIntA(sec, "Record", 0, path);
        int record = -1;
        for (int k = 0; k < mw::kBreakerCount; ++k)
            if (!strcmp(mw::kBreakers[k].sequencer, seq) && mw::kBreakers[k].record == rec) record = k;
        if (record < 0) { Log("NF11 breakers: %s has unknown sequencer '%s' record %d, skipped", sec, seq, rec); continue; }
        if (!BreakerModelFor(record)) { Log("NF11 breakers: %s %s has no ported model, skipped", sec, seq); continue; }
        BreakerSpot b{record};
        GetPrivateProfileStringA(sec, "Position", "", buf, sizeof(buf), path);
        if (sscanf_s(buf, "%f %f %f", &b.pos.x, &b.pos.y, &b.pos.z) != 3) { Log("NF11 breakers: %s has no position", sec); continue; }
        GetPrivateProfileStringA(sec, "Heading", "0", buf, sizeof(buf), path);
        b.heading = float(atof(buf));
        GetPrivateProfileStringA(sec, "Lift", "0", buf, sizeof(buf), path);
        b.lift = float(atof(buf));
        GetPrivateProfileStringA(sec, "Model", "", buf, sizeof(buf), path);   // the solid; empty = the record's first model
        for (int m = 0; *buf && m < mw::kBreakerModelCount; ++m)
            if (!strcmp(mw::kBreakerModels[m].solid, buf) && !strcmp(mw::kBreakerModels[m].sequencer, seq)) b.model = m;
        g_breakerSpots.push_back(b);
    }
    Log("NF11 breakers: %d spots loaded from %s", int(g_breakerSpots.size()), path);
    std::string types;
    for (int k = 0; k < mw::kBreakerCount; ++k)
        if (BreakerModelFor(k)) { char t[48]; sprintf_s(t, "%s%s #%d", types.empty() ? "" : ", ", mw::kBreakers[k].sequencer, mw::kBreakers[k].record); types += t; }
    Log("NF11 breakers: debug-menu types (ported models): %s", types.c_str());
    if (bgtest::On() && strstr(GetCommandLineA(), "-dbbreakertypes")) {   // hidden check: step the row both ways
        const int saved = g_breakerRecord;
        std::string seen;
        for (int i = 0; i < 12; ++i) { NextBreakerType(i < 6 ? 1 : -1); seen += std::to_string(g_breakerRecord) + (BreakerModelFor(g_breakerRecord) ? " " : "! "); }
        g_breakerRecord = saved;
        Log("DBBREAKERTYPES records stepped (+6, -6): %s", seen.c_str());
    }
}
bool SaveBreakerSpots() {
    char path[MAX_PATH]; BreakerFile(path, sizeof(path));
    FILE* f = nullptr;
    if (fopen_s(&f, path, "w") || !f) { Log("NF11 breakers: cannot write %s", path); return false; }
    fprintf(f, "; NFSU2 Pursuit Mod - pursuit breaker spots (NF11), marked in game with the debug menu (F7).\n"
               "; Sequencer/Record = MW breaker (src/mw_breakers.h); Position = U2 world x y z; Heading = degrees;\n"
               "; Lift = metres above the ground under Position; Model = the MW solid when the script has several (optional).\n"
               "[Breakers]\nCount = %d\n", int(g_breakerSpots.size()));
    for (size_t i = 0; i < g_breakerSpots.size(); ++i) {
        const BreakerSpot& b = g_breakerSpots[i];
        const mw::BreakerRecord& r = mw::kBreakers[b.record];
        fprintf(f, "\n[Breaker%d]\nSequencer = %s\nRecord = %d\nPosition = %.2f %.2f %.2f\nHeading = %.1f\n",
                int(i + 1), r.sequencer, r.record, b.pos.x, b.pos.y, b.pos.z, b.heading);
        if (b.lift != 0) fprintf(f, "Lift = %.2f\n", b.lift);
        if (SpotModel(b) && SpotModel(b) != BreakerModelFor(b.record)) fprintf(f, "Model = %s\n", SpotModel(b)->solid);
    }
    fclose(f);
    return true;
}
const std::vector<BreakerSpot>& BreakerSpots() {
    static bool loaded = false;
    if (!loaded) { loaded = true; LoadBreakerSpots(); }
    return g_breakerSpots;
}
// NF13 placement tool (U2 authoring adaptation, as the breakers: user 2026-11-01): the user drives to a spot and marks
// a hiding zone of the chosen radius; spots live in scripts\NFSU2HidingSpots.ini beside the mod's ini.
int g_hidingAction = 0;
float g_hidingRadius = 15.0f;
const char* kHidingActions[] = {"MARK HIDING SPOT HERE", "DELETE NEAREST HIDING SPOT"};
void HidingFile(char* path, size_t n) {
    char dir[MAX_PATH]; BreakerFile(dir, sizeof(dir));
    if (char* slash = strrchr(dir, '\\')) slash[1] = 0;
    sprintf_s(path, n, bgtest::On() ? "%sNFSU2HidingSpots_test.ini" : "%sNFSU2HidingSpots.ini", dir);
}
void LoadHidingSpots() {
    char path[MAX_PATH]; HidingFile(path, sizeof(path));
    g_hidingSpots.clear();
    const int count = GetPrivateProfileIntA("HidingSpots", "Count", 0, path);
    for (int i = 1; i <= count; ++i) {
        char sec[24], buf[64]; sprintf_s(sec, "Spot%d", i);
        HidingSpot h{};
        GetPrivateProfileStringA(sec, "Position", "", buf, sizeof(buf), path);
        if (sscanf_s(buf, "%f %f %f", &h.pos.x, &h.pos.y, &h.pos.z) != 3) { Log("NF13 hiding spots: %s has no position", sec); continue; }
        GetPrivateProfileStringA(sec, "Radius", "15", buf, sizeof(buf), path);
        h.radius = std::max(1.0f, float(atof(buf)));
        g_hidingSpots.push_back(h);
    }
    Log("NF13 hiding spots: %d loaded from %s", int(g_hidingSpots.size()), path);
}
bool SaveHidingSpots() {
    char path[MAX_PATH]; HidingFile(path, sizeof(path));
    FILE* f = nullptr;
    if (fopen_s(&f, path, "w") || !f) { Log("NF13 hiding spots: cannot write %s", path); return false; }
    fprintf(f, "; NFSU2 Pursuit Mod - hiding spots (NF13), marked in game with the debug menu (F7).\n"
               "; Position = U2 world x y z (zone elevation = z); Radius = metres.\n[HidingSpots]\nCount = %d\n",
            int(g_hidingSpots.size()));
    for (size_t i = 0; i < g_hidingSpots.size(); ++i)
        fprintf(f, "\n[Spot%d]\nPosition = %.2f %.2f %.2f\nRadius = %.1f\n", int(i + 1), g_hidingSpots[i].pos.x,
                g_hidingSpots[i].pos.y, g_hidingSpots[i].pos.z, g_hidingSpots[i].radius);
    fclose(f);
    return true;
}
const std::vector<HidingSpot>& HidingSpots() {
    static bool loaded = false;
    if (!loaded) { loaded = true; LoadHidingSpots(); }
    return g_hidingSpots;
}
int NearestBreakerSpot(float* dist) {
    int best = -1; *dist = 1e9f;
    const auto& spots = BreakerSpots();
    for (size_t i = 0; i < spots.size(); ++i) {
        const float d = Len(spots[i].pos - g_playerPos);
        if (d < *dist) { *dist = d; best = int(i); }
    }
    return best;
}
const char* kRadioCueNames[] = {"EVADED"};
const char* DebugAudioCue() {
    if (g_test.audioCue < chatter::EVENT_COUNT) return kRadioCueNames[g_test.audioCue];
    const char* extra[] = {"ARREST MUSIC THEME 1", "ARREST MUSIC THEME 2", "ARREST MUSIC THEME 3", "ARREST MUSIC THEME 4", "911 DISPATCH REPORT"};
    return extra[g_test.audioCue - chatter::EVENT_COUNT];
}
void DebugResult(const char* action, const char* result) {
    strncpy_s(g_test.status, result, _TRUNCATE);
    Log("DB control: #%u %s session=%d mode=%d heat=%d requested=%d lock=%d: %s", ++g_test.actions,
        action, int(g_test.active), int(g_mode), g_heat, g_test.requestedHeat, int(g_test.heatLock), result);
}
void DrawVision(float s, bool capture = false);
bool DebugWorldReady() {
    return g_active && Read<int>(kGameFlowManager) == 6 && g_playerCar && g_cfg.enabled &&
        !g_return.phase &&
        !g_test.previewSettleFrames && arrest::StreamingReady() &&
        !g_startPending && !pursuitcam::Active() && !arrest::Active() && !arrest::NativeBusy() && !g_test.preview && !g_arrestPending && !mwhud::ShowingResults() &&
        !g_engineCut && !g_nf2GarageStage && !Read<int>(kGamePaused);
}
bool DebugGarageVisible() {
    const auto shown = reinterpret_cast<char(__cdecl*)(const char*)>(0x52CF60);
    return Read<int>(kGameFlowManager) == 3 && (shown("UI_CareerCrib.fng") || shown("GarageMain.fng"));
}
bool DebugNativeReturn(Vec3* pos, WORD* heading = nullptr) {
    // PlayerCareerState0x85AD40: valid+0x8744, xyz+0x8750, heading+0x8760.
    // Written by native SaveReturnContext0x513B30; consumed by0x5404A0/0x540780.
    if (!Read<BYTE>(0x863484)) return false;
    *pos = Read<Vec3>(0x863490);
    if (heading) *heading = Read<WORD>(0x8634A0);
    return _finite(pos->x) && _finite(pos->y) && _finite(pos->z) && fabsf(pos->x) < 100000 && fabsf(pos->y) < 100000 && fabsf(pos->z) < 10000;
}
void DebugReturnLog(const char* why) {
    Vec3 native{}; const bool valid = DebugNativeReturn(&native);
    Log("DB19 %s: phase=%d bookmark=%d %.2f %.2f %.2f requested=%d %.2f %.2f %.2f actual=%d %.2f %.2f %.2f error=%.2f native-valid=%d %.2f %.2f %.2f request-ms=%u garage-ms=%u spawn-ms=%u clock=%.4f/%.4f garage-exit-details-below",
        why, g_return.phase, int(g_return.bookmark), g_return.bookmarkPos.x, g_return.bookmarkPos.y, g_return.bookmarkPos.z,
        int(g_return.requested), g_return.requestedPos.x, g_return.requestedPos.y, g_return.requestedPos.z,
        int(g_return.actual), g_return.actualPos.x, g_return.actualPos.y, g_return.actualPos.z,
        g_return.requested && g_return.actual ? Len(g_return.actualPos - g_return.requestedPos) : -1,
        int(valid), native.x, native.y, native.z, g_return.at, g_return.garageAt, g_return.spawnAt, g_return.clockBefore, g_return.clockAfter);
    Log("DB19 physical garage: available=%d name=%s id=%08X marker=%08X at=%.3f %.3f %.3f actual-distance=%.3f; native-marker-heading",
        int(g_garageExit.valid), g_garageExit.name, g_garageExit.shopId, g_garageExit.markerHash,
        g_garageExit.pos.x, g_garageExit.pos.y, g_garageExit.pos.z, g_return.actual && g_garageExit.valid ? Len(g_return.actualPos - g_garageExit.pos) : -1);
}
void DebugTransitions() {
    const DWORD now = GetTickCount();
    if (g_garageExit.expectReturn) {
        if (Read<int>(kGameFlowManager) == 3) g_garageExit.leftWorld = true;
        if (g_garageExit.leftWorld && Read<int>(kGameFlowManager) == 6 && PlayerCar()) {
            const Vec3 actual = CarPos(PlayerCar());
            Log("NF2 native garage return OBSERVED: actual=%.3f %.3f %.3f expected=%.3f %.3f %.3f error=%.3f; NO TELEPORT",
                actual.x, actual.y, actual.z, g_garageExit.pos.x, g_garageExit.pos.y, g_garageExit.pos.z, Len(actual - g_garageExit.pos));
            g_garageExit.expectReturn = false;
        }
    }
    if (DebugGarageVisible()) { if (!g_return.frontendAt) g_return.frontendAt = now; }
    else g_return.frontendAt = 0;
    if (!g_return.phase) return;
    if (!g_test.active || !testsession::Ready() || !g_cfg.enabled || now - g_return.at > 45000) {
        DebugReturnLog("REQUEST CANCELLED/EXPIRED (NATIVE FLOW NOT REWOUND)"); g_return.phase = 0;
        DebugResult("NATIVE TRANSITION", "REQUEST EXPIRED/SESSION CHANGED; NATIVE FLOW WAS NOT FORCIBLY REWOUND"); return;
    }
    const int flow = Read<int>(kGameFlowManager);
    if (g_return.phase == 1) {
        const BYTE* state = Read<const BYTE*>(0x8900D8);
        if (state && ReadAt<int>(state, 0) == 6 && reinterpret_cast<char(__cdecl*)(const char*)>(0x52CF60)("UI_Pause.fng")) {
            g_return.phase = 2;
            reinterpret_cast<void(__cdecl*)()>(0x4A7C70)();
            g_return.requested = DebugNativeReturn(&g_return.requestedPos);
            DebugReturnLog("NATIVE QUIT-TO-CRIB ACCEPTED");
        }
    } else if (g_return.phase == 2 && DebugGarageVisible() && now - g_return.frontendAt > 1000) {
        g_return.garageAt = now; g_return.phase = 0;
        DebugReturnLog("NATIVE GARAGE OBSERVED");
        DebugResult("NATIVE GARAGE", "GARAGE OBSERVED; BOOKMARK NATIVE RETURN / APPLY EXPLORE TO REPEAT");
    } else if (g_return.phase == 3) {
        if (flow != 3) g_return.departed = true;
        if (g_return.departed && flow == 6 && PlayerCar()) {
            g_return.actualPos = CarPos(PlayerCar()); g_return.actual = true; g_return.spawnAt = now;
            g_return.clockAfter = g_now; g_return.phase = 0;
            DebugReturnLog("NATIVE WORLD SPAWN OBSERVED (FIRST SAMPLE)");
            DebugResult("NATIVE EXPLORE", "ACTUAL SPAWN RECORDED; PHYSICAL CRIB MARKER SHOWN SEPARATELY; NO TELEPORT USED");
        }
    }
}
bool DebugGuard(const char* action) {
    // B123 (GitHub issue 7): the career copy's own state first; "not ready yet" hid that it would never be ready
    if (!testsession::Ready()) { DebugResult(action, testsession::Reason()); return false; }
    if (!g_test.active) { DebugResult(action, "UNAVAILABLE: DEBUG MENU NOT READY YET (WAIT FOR FREE ROAM)"); return false; }
    if (!DebugWorldReady()) { DebugResult(action, "UNAVAILABLE: WAIT FOR WORLD STREAMING/NATIVE SCENE/CAMERA/RESULTS/PAUSE"); return false; }
    return true;
}
// NF11 placement edit mode (user 2026-11-01: move and rotate the prop with the num keys instead of dropping it at the
// car). The spot being edited is live in g_breakerSpots (drawn as the model, its zone ring in white); it stands on the
// U2 world under it, doesn't block or fire while edited, and is saved on confirm. Moves are relative to the camera.
struct BreakerEdit { bool on = false, isNew = false; int idx = -1; BreakerSpot orig{}; DWORD last = 0; };
BreakerEdit g_bedit;
void BreakerEditGround(int idx) {
    BreakerSpot& b = g_breakerSpots[idx];
    Vec3 hit;
    if (worldray::Hit(b.pos + Vec3{0, 0, 15.0f}, b.pos - Vec3{0, 0, 15.0f}, worldray::CAT_ALL, &hit)) b.pos.z = hit.z;
    if (size_t(idx) < g_breakerState.size()) { g_breakerState[idx].ground = true; g_breakerState[idx].groundZ = b.pos.z + b.lift; }
}
// idx < 0: a new spot (15 m ahead of the camera, or at the car with atCar); else that spot
void BreakerEditStart(int idx, bool atCar) {
    if (g_bedit.on) return;
    BreakerSpots();
    g_bedit = BreakerEdit{};
    Vec3 cam, fwd;
    const bool haveCam = CameraPos(&cam, &fwd) && Len2D(fwd) > 0.1f;
    if (idx < 0) {
        Vec3 f = haveCam ? Vec3{fwd.x, fwd.y, 0} : Vec3{g_heading.x, g_heading.y, 0};
        f = f * (1.0f / std::max(Len2D(f), 1e-3f));
        BreakerSpot b{g_breakerRecord, atCar ? g_playerPos : g_playerPos + f * 15.0f, atan2f(f.y, f.x) * 57.29578f};
        b.model = ModelIndex(BreakerModelFor(g_breakerRecord, g_breakerModel));
        g_breakerSpots.push_back(b);
        g_breakerState.resize(g_breakerSpots.size());
        idx = int(g_breakerSpots.size()) - 1;
        g_bedit.isNew = true;
    }
    g_bedit.on = true; g_bedit.idx = idx; g_bedit.orig = g_breakerSpots[idx]; g_bedit.last = GetTickCount();
    g_breakerState[idx] = BreakerState{};   // a fallen one stands again while it's moved
    pieces::Clear(idx);
    BreakerEditGround(idx);
    const BreakerSpot& b = g_breakerSpots[idx];
    const mw::BreakerRecord& r = mw::kBreakers[b.record];
    Log("NF11 breaker edit: %s spot %d (%s #%d) at %.1f %.1f %.1f heading %.0f", g_bedit.isNew ? "new" : "moving", idx + 1,
        r.sequencer, r.record, b.pos.x, b.pos.y, b.pos.z, b.heading);
    DebugResult(g_bedit.isNew ? "PLACE BREAKER" : "MOVE BREAKER", "NUM 8/2/4/6 MOVE  NUM +/- UP/DOWN  NUM 7/9 ROTATE  NUM 1/3 TYPE  NUM 5 SAVE  NUM 0 CANCEL");
}
// forward / right in metres along the camera's ground directions, up in metres (the spot's lift above the ground),
// turn in degrees, type step
void BreakerEditMove(float forward, float right, float turn, int type, float up = 0) {
    if (!g_bedit.on || size_t(g_bedit.idx) >= g_breakerSpots.size()) return;
    BreakerSpot& b = g_breakerSpots[g_bedit.idx];
    Vec3 cam, fwd;
    Vec3 f = CameraPos(&cam, &fwd) && Len2D(fwd) > 0.1f ? Vec3{fwd.x, fwd.y, 0} : Vec3{g_heading.x, g_heading.y, 0};
    f = f * (1.0f / std::max(Len2D(f), 1e-3f));
    const Vec3 r{f.y, -f.x, 0};
    b.pos = b.pos + f * forward + r * right;
    b.heading = fmodf(b.heading + turn + 360.0f, 360.0f);
    if (type) {
        g_breakerRecord = b.record; g_breakerModel = b.model;   // step from the spot's own type
        NextBreakerType(type);
        b.record = g_breakerRecord; b.model = ModelIndex(BreakerModelFor(g_breakerRecord, g_breakerModel));
    }
    if (up) b.lift += up;
    if (forward || right || up) BreakerEditGround(g_bedit.idx);
}
void BreakerEditEnd(bool save) {
    if (!g_bedit.on) return;
    const int idx = g_bedit.idx;
    g_bedit.on = false;
    if (size_t(idx) >= g_breakerSpots.size()) return;
    if (!save) {
        if (g_bedit.isNew) { g_breakerSpots.erase(g_breakerSpots.begin() + idx); g_breakerState.erase(g_breakerState.begin() + idx); }
        else { g_breakerSpots[idx] = g_bedit.orig; g_breakerState[idx] = BreakerState{}; }
        Log("NF11 breaker edit cancelled");
        DebugResult("BREAKER", g_bedit.isNew ? "PLACEMENT CANCELLED" : "MOVE CANCELLED: BACK WHERE IT WAS");
        return;
    }
    const BreakerSpot& b = g_breakerSpots[idx];
    const bool saved = SaveBreakerSpots();
    const mw::BreakerRecord& r = mw::kBreakers[b.record];
    Log("NF11 breaker %s: %s record %d at %.2f %.2f %.2f heading %.1f lift %.2f (%d spots)", g_bedit.isNew ? "marked" : "moved", r.sequencer,
        r.record, b.pos.x, b.pos.y, b.pos.z, b.heading, b.lift, int(g_breakerSpots.size()));
    char msg[160];
    sprintf_s(msg, "BREAKER %d %s: %s #%d %s", idx + 1, g_bedit.isNew ? "PLACED" : "MOVED", r.sequencer, r.record,
              saved ? "SAVED" : "NOT SAVED: CHECK LOG");
    DebugResult("BREAKER", msg);
}
// held num keys while editing (8 / 2 forward / back and 4 / 6 left / right at 6 m/s, + / - up / down at 2 m/s, 7 / 9
// turn at 60 deg/s)
void BreakerEditKeys() {
    const DWORD now = GetTickCount();
    const float dt = Clamp((now - g_bedit.last) / 1000.0f, 0.0f, 0.1f);
    g_bedit.last = now;
    HWND hwnd = Read<HWND>(kGameHwnd);
    const bool focus = hwnd && GetForegroundWindow() == hwnd;
    auto held = [&](int vk) { return focus && (GetAsyncKeyState(vk) & 0x8000) != 0; };
    const float fw = (held(g_cfg.keyTestUp) ? 1.0f : 0.0f) - (held(g_cfg.keyTestDown) ? 1.0f : 0.0f);
    const float rt = (held(g_cfg.keyTestRight) ? 1.0f : 0.0f) - (held(g_cfg.keyTestLeft) ? 1.0f : 0.0f);
    const float tn = (held(VK_NUMPAD7) ? 1.0f : 0.0f) - (held(VK_NUMPAD9) ? 1.0f : 0.0f);
    const int type = (KeyPressed(VK_NUMPAD3) ? 1 : 0) - (KeyPressed(VK_NUMPAD1) ? 1 : 0);
    const float upk = (held(VK_ADD) ? 1.0f : 0.0f) - (held(VK_SUBTRACT) ? 1.0f : 0.0f);
    if (fw || rt || tn || type || upk) BreakerEditMove(fw * 6.0f * dt, rt * 6.0f * dt, tn * 60.0f * dt, type, upk * 2.0f * dt);
    if (KeyPressed(g_cfg.keyTestApply)) BreakerEditEnd(true);
    else if (KeyPressed(VK_NUMPAD0) || !g_debug) BreakerEditEnd(false);
    if (!g_bedit.on)   // keys still held don't reach the menu
        for (int vk : {g_cfg.keyTestUp, g_cfg.keyTestDown, g_cfg.keyTestLeft, g_cfg.keyTestRight}) KeyPressed(vk);
}

// NF11 placement rows: place / move / delete are authoring (only a drivable world needed); fire is forced.
void DebugBreaker() {
    char msg[160];
    if (!DebugWorldReady()) { DebugResult("BREAKER", "UNAVAILABLE: WAIT FOR WORLD STREAMING/NATIVE SCENE/CAMERA/RESULTS/PAUSE"); return; }
    BreakerSpots();
    if (g_breakerAction == 0) { BreakerEditStart(-1, false); return; }   // place a new one with the num keys
    float dist = 0;
    const int nearIdx = NearestBreakerSpot(&dist);
    if (nearIdx < 0) { DebugResult("BREAKER", "NO BREAKER SPOTS MARKED"); return; }
    const BreakerSpot b = g_breakerSpots[nearIdx];
    const mw::BreakerRecord& r = mw::kBreakers[b.record];
    if (g_breakerAction == 1) {
        if (dist > 50) { sprintf_s(msg, "NEAREST BREAKER IS %.0f M AWAY: DRIVE WITHIN 50 M TO MOVE IT", dist); DebugResult("BREAKER MOVE", msg); return; }
        BreakerEditStart(nearIdx, false);
        return;
    }
    if (g_breakerAction == 2) {
        if (dist > 50) { sprintf_s(msg, "NEAREST BREAKER IS %.0f M AWAY: DRIVE WITHIN 50 M TO DELETE", dist); DebugResult("BREAKER DELETE", msg); return; }
        g_breakerSpots.erase(g_breakerSpots.begin() + nearIdx);
        if (size_t(nearIdx) < g_breakerState.size()) g_breakerState.erase(g_breakerState.begin() + nearIdx);
        pieces::OnErase(nearIdx);
        const bool saved = SaveBreakerSpots();
        Log("NF11 breaker deleted: %s record %d at %.2f %.2f %.2f (%d spots left)", r.sequencer, r.record, b.pos.x, b.pos.y, b.pos.z,
            int(g_breakerSpots.size()));
        sprintf_s(msg, "DELETED %s #%d (%.0f M AWAY) %s", r.sequencer, r.record, dist, saved ? "SAVED" : "NOT SAVED: CHECK LOG");
        DebugResult("BREAKER DELETE (AUTHORING)", msg);
        return;
    }
    // Direct override: no model or fall exists yet (stage 2), so this posts the breaker's MBreakerStopCops itself.
    if (!DebugGuard("BREAKER FIRE (FORCED)")) return;
    BreakerStopCops(b.pos, r.radius, r.duration);
    sprintf_s(msg, "ZONE POSTED: %s #%d RADIUS %.0f M FOR %.0f S (%.0f M AWAY); NOT A NATURAL BREAKER", r.sequencer, r.record,
              r.radius, r.duration, dist);
    DebugResult("BREAKER FIRE (FORCED)", msg);
    return;
}
void DebugHiding() {
    char msg[160];
    if (!DebugWorldReady()) { DebugResult("HIDING SPOT", "UNAVAILABLE: WAIT FOR WORLD STREAMING/NATIVE SCENE/CAMERA/RESULTS/PAUSE"); return; }
    HidingSpots();
    if (g_hidingAction == 0) {
        g_hidingSpots.push_back({g_playerPos, g_hidingRadius});
        const bool saved = SaveHidingSpots();
        Log("NF13 hiding spot marked at %.2f %.2f %.2f radius %.0f m (%d spots)", g_playerPos.x, g_playerPos.y, g_playerPos.z,
            g_hidingRadius, int(g_hidingSpots.size()));
        sprintf_s(msg, "HIDING SPOT %d MARKED: %.0f M %s", int(g_hidingSpots.size()), g_hidingRadius, saved ? "SAVED" : "NOT SAVED: CHECK LOG");
        DebugResult("HIDING SPOT MARK (AUTHORING)", msg);
        return;
    }
    int best = -1; float dist = 1e9f;
    for (size_t i = 0; i < g_hidingSpots.size(); ++i) {
        const float d = Len(g_hidingSpots[i].pos - g_playerPos);
        if (d < dist) { dist = d; best = int(i); }
    }
    if (best < 0) { DebugResult("HIDING SPOT", "NO HIDING SPOTS MARKED"); return; }
    if (dist > 50) { sprintf_s(msg, "NEAREST HIDING SPOT IS %.0f M AWAY: DRIVE WITHIN 50 M TO DELETE", dist); DebugResult("HIDING SPOT DELETE", msg); return; }
    const HidingSpot h = g_hidingSpots[best];
    g_hidingSpots.erase(g_hidingSpots.begin() + best);
    const bool saved = SaveHidingSpots();
    Log("NF13 hiding spot deleted at %.2f %.2f %.2f (%d left)", h.pos.x, h.pos.y, h.pos.z, int(g_hidingSpots.size()));
    sprintf_s(msg, "DELETED HIDING SPOT (%.0f M AWAY) %s", dist, saved ? "SAVED" : "NOT SAVED: CHECK LOG");
    DebugResult("HIDING SPOT DELETE (AUTHORING)", msg);
}
// The test session (career-copy restore point + forced controls) begins by itself once the world is up when
// DebugMenu = 1 (user 2026-11-01: no "start isolated test session" step); DB_SESSION stays for the hidden tests.
void DebugBeginSession() {
    g_test.heat = g_heat; g_test.heatProgress = g_heatFraction; g_test.cash = Read<int>(kCareerCash);
    g_test.bounty = g_totalBounty; g_test.unserved = g_unservedFines; g_test.unservedCount = g_unservedCount;
    g_test.stats = g_stats; g_test.requestedHeat = g_heat; g_test.heatLock = false;
    g_test.pedals = g_test.scene = g_test.stateAction = 0;
    g_test.holdTimers = g_test.skipScene = g_test.requestCooldown = false;
    g_test.active = true;
    g_test.poolRequestUntil = 0;
    g_test.triggerArmed = 0;
    testsession::LogReady();
    DebugResult("DEBUG MENU READY", "CAREER COPY: NOTHING HERE IS SAVED TO YOUR CAREER");
}
void DebugAutoSession() {
    static bool tried = false;
    if (tried || g_test.active || !testsession::Requested() || !testsession::Ready()) return;
    if (bgtest::On() && !strstr(GetCommandLineA(), "-dbautosession")) return;   // hidden tests drive DB_SESSION themselves
    if (!DebugWorldReady() || g_mode != Mode::Idle) return;
    tried = true;
    if (!testsession::VerifyStorage()) { DebugResult("DEBUG MENU", "UNAVAILABLE: CAREER COPY CHECK FAILED (SEE LOG)"); return; }
    Log("DB session: begun automatically (DebugMenu = 1)");
    DebugBeginSession();
}
void DebugDispatch(int action) {
    Log("DB request: action=%d requested-heat=%d scene=%s state-action=%d pedals=%d timers-held=%d", action,
        g_test.requestedHeat, g_test.scene ? arrest::SceneName(g_test.scene) : "HEAT RANDOM", g_test.stateAction, g_test.pedals, int(g_test.holdTimers));
    if (action == DB_COP) Log("DB7 request: operation=%d model=%s count=%d side=%s distance=%d selected-world-slot=%d owned=%u",
        g_test.copAction, kTestCopModels[g_test.copModel], g_test.copCount, kTestCopSides[g_test.copSide], g_test.copDistance, g_test.visionSlot, unsigned(g_testCops.size()));
    if (action == DB_CAPTURE) {
        testsession::LogReady();
        pursuit::LogStatus();
        DebugReturnLog("CAPTURE");
        const arrest::Status a = arrest::GetStatus();
        Log("DB15 capture: heat=%d scene=%s phase=%s load=%d played=%d time=%.2f/%.2f camera=%d reason=%s music-backend=%d audible=UNVERIFIED",
            a.heat, a.scene, a.phase, int(a.loadAccepted), int(a.playbackStarted), a.time, a.length, a.cameraMode, a.reason, int(music::Playing()));
        Log("B47 capture: arrest-ending-pending=%d; audible=UNVERIFIED", int(music::ArrestEndPending()));
        Log("DB14 settings: compiler=%s %s MaxHeat=%d CopMass=%.0f CopTorqueScale=%.2f SightBlocked=%d music=%d chatter=%d NoBust=%d",
            __DATE__, __TIME__, g_cfg.maxHeat, g_cfg.copMass, g_cfg.copTorqueScale, int(g_cfg.sightBlocking), int(g_cfg.music), int(g_cfg.chatter), int(g_cfg.testNoBust));
        Log("DB3 capture: armed=%s last=%s camera-only=%d", kTriggerNames[g_test.triggerArmed], g_test.triggerLast, int(g_test.cameraPreview));
        DrawVision(1, true);
        char history[48][256];
        const int count = testsession::AudioHistory(history, 48);
        Log("DB17 capture: history=%d radio-preview=%d music-preview=%d audible=UNVERIFIED", count, int(chatter::PreviewActive()), int(music::PreviewActive()));
        for (int i = 0; i < count; ++i) Log("DB17 history: %s", history[i]);
        DebugResult("INCIDENT (OBSERVATION)", testsession::Capture(g_statsPath, g_test.active ? "ISOLATED TEST SESSION" : "NORMAL GAMEPLAY")
            ? "INCIDENT LOG SAVED; SCREENSHOT REQUESTED" : "INCIDENT CAPTURE FAILED: CHECK OUTPUT DIRECTORY");
        return;
    }
    if (action == DB_ARREST_STATUS) {
        g_test.arrestPanel = !g_test.arrestPanel;
        DebugResult("ARREST STATUS (OBSERVATION)", g_test.arrestPanel ? "ARREST STATUS PANEL ON" : "ARREST STATUS PANEL OFF");
        return;
    }
    if (action == DB_VISION) {
        g_test.visionPanel = !g_test.visionPanel;
        DebugResult("VISION (OBSERVATION)", g_test.visionPanel ? "VISION PANEL ON; LEFT/RIGHT SELECTS WORLD CAR SLOT" : "VISION PANEL OFF");
        return;
    }
    if (action == DB_AUDIO_HISTORY) {
        g_test.audioPanel = !g_test.audioPanel;
        DebugResult("AUDIO HISTORY (OBSERVATION)", g_test.audioPanel ? "AUDIO HISTORY ON; F6 EXPORTS LAST 48; AUDIBILITY UNVERIFIED" : "AUDIO HISTORY OFF"); return;
    }
    if (action == DB_AUDIO_STOP) {
        // Stopping owned previews is always safe, including during a transition.
        chatter::StopPreview(); music::StopPreview();
        DebugResult("STOP ISOLATED AUDIO", "PREVIEW SOFTWARE BUFFERS CANCELLED; SHORT DEVICE TAIL MAY REMAIN"); return;
    }
    if (action == DB_GARAGE) {
        Log("DB12 request: action=%d flow=%d native-garage=%d; no shop-entry hook / NF12 test", g_return.action,
            Read<int>(kGameFlowManager), int(DebugGarageVisible()));
        if (g_return.action == 3) {
            g_return.panel = !g_return.panel; DebugReturnLog("MARKER PANEL");
            DebugResult("RETURN MARKERS (OBSERVATION)", "NATIVE RETURN / CRIB MARKER / REQUESTED / ACTUAL; NO TELEPORT"); return;
        }
        if (g_return.action == 4) {
            if (!g_garageExit.valid && !(DebugWorldReady() && ResolveNativeGarageExit())) {
                DebugResult("GARAGE BOOKMARK", "UNAVAILABLE: PHYSICAL NATIVE CRIB MARKER NOT RESOLVED IN THIS WORLD"); return;
            }
            g_return.bookmarkPos = g_garageExit.pos; g_return.bookmarkHeading = g_garageExit.heading; g_return.bookmark = true;
            DebugReturnLog("BOOKMARK PHYSICAL NATIVE GARAGE EXIT");
            DebugResult("GARAGE BOOKMARK (OBSERVATION)", "PHYSICAL NATIVE CRIB EXIT BOOKMARKED; THIS DOES NOT TELEPORT OR REPLACE THE NATIVE RETURN CONTEXT"); return;
        }
        if (g_return.action == 0) {
            if (!DebugGarageVisible() || !DebugNativeReturn(&g_return.bookmarkPos, &g_return.bookmarkHeading)) {
                DebugResult("RETURN BOOKMARK", "UNAVAILABLE: NEEDS NATIVE GARAGE WITH A VALID SAVED RETURN CONTEXT"); return;
            }
            g_return.bookmark = true; DebugReturnLog("BOOKMARK NATIVE RETURN (NOT A VERIFIED GARAGE EXIT)");
            DebugResult("RETURN BOOKMARK (OBSERVATION)", "NATIVE RETURN BOOKMARK SAVED; SELECT PHYSICAL GARAGE BOOKMARK FOR THE CRIB MARKER"); return;
        }
        if (g_return.action == 2) {
            if (!g_test.active || !testsession::Ready() || !g_cfg.enabled || !DebugGarageVisible() || g_return.phase ||
                !g_return.frontendAt || GetTickCount() - g_return.frontendAt < 1000 || !DebugNativeReturn(&g_return.requestedPos)) {
                DebugResult("NATIVE EXPLORE", "UNAVAILABLE: NEEDS ISOLATED SESSION, SETTLED NATIVE GARAGE AND SAVED RETURN CONTEXT"); return;
            }
            g_return.requested = true; g_return.actual = false; g_return.phase = 3; g_return.departed = false;
            g_return.at = GetTickCount(); g_return.clockBefore = g_now;
            DebugReturnLog("REQUEST NATIVE EXPLORE (0x5404A0)");
            // Native garage handler0x4AF3A0, event0x9A3B571D: clear0x836324, mark return valid, call0x5404A0.
            *reinterpret_cast<BYTE*>(0x836324) = 0;
            reinterpret_cast<void(__cdecl*)()>(0x5404A0)();
            DebugResult("NATIVE EXPLORE (REQUEST)", "NATIVE WORLD RELOAD REQUESTED; ACTUAL SPAWN WILL BE MEASURED; NO TELEPORT"); return;
        }
        if (!DebugGuard("NATIVE GARAGE") || g_mode != Mode::Idle || Read<int>(kRaceType) != 0) {
            DebugResult("NATIVE GARAGE", "UNAVAILABLE: NEEDS IDLE ISOLATED CAREER FREE ROAM"); return;
        }
        chatter::StopPreview(); music::StopPreview(); DebugDismissAllCops(); g_test.pedals = 0;
        ResolveNativeGarageExit(); // observation only: this control retains native Quit-to-Crib saved-position behavior
        g_return.phase = 1; g_return.at = GetTickCount(); g_return.clockBefore = g_now;
        g_return.actual = false; g_return.panel = true;
        reinterpret_cast<void(__thiscall*)(void*, int)>(0x5F4230)(Read<void*>(0x8900D8), 0);
        DebugResult("NATIVE GARAGE (REQUEST)", "NATIVE PAUSE / QUIT-TO-CRIB REQUESTED; NO PURSUIT OUTCOME OR SHOP ENTRY"); return;
    }
    if (action == DB_INPUT_RESET && g_test.active && testsession::Ready()) {
        g_test.pedals = 0;
        DebugResult("INPUT OVERRIDE RESET", "NORMAL PLAYER INPUTS RESTORED");
        return;
    }
    if (action == DB_SKIP) {
        if (!g_test.active || !testsession::Ready() || !arrest::Playing() || (!g_test.preview && !g_arrestPending)) {
            DebugResult("SCENE SKIP", "UNAVAILABLE: NEEDS TEST-SESSION ARREST PLAYBACK; WAIT FOR LOAD/PREPARATION"); return;
        }
        g_test.skipScene = true;
        DebugResult("SCENE SKIP (FORCED)", "SKIP REQUESTED THROUGH THE SCENE'S NORMAL SKIP BRANCH");
        return;
    }
    if (action == DB_TABLE) { g_test.table = !g_test.table; DebugResult("DIAGNOSTICS (OBSERVATION)", g_test.table ? "CAR TABLE ON" : "CAR TABLE OFF"); return; }
    if (action == DB_SESSION) {
        if (!testsession::Ready()) { DebugResult("SESSION", testsession::Reason()); return; }
        if (!g_cfg.debugLog) { DebugResult("SESSION", "UNAVAILABLE: ENABLE General/DebugLog FOR THE CONTROL AUDIT"); return; }
        if (!DebugWorldReady() || g_mode != Mode::Idle) { DebugResult("SESSION", "UNAVAILABLE: NEEDS IDLE DRIVABLE WORLD WITH NO PENDING OUTCOME"); return; }
        if (!g_test.active) {
            if (!testsession::VerifyStorage()) { DebugResult("SESSION", "UNAVAILABLE: SANDBOX STORAGE/PRODUCTION ACCESS CHECK FAILED"); return; }
            DebugBeginSession();
        } else {
            chatter::StopPreview(); music::StopPreview();
            DebugDismissAllCops(); g_testCops.clear(); g_test.poolRequestUntil = 0;
            g_heat = g_test.heat; g_heatFraction = g_test.heatProgress;
            *reinterpret_cast<int*>(kCareerCash) = g_test.cash;
            g_totalBounty = g_test.bounty; g_unservedFines = g_test.unserved; g_unservedCount = g_test.unservedCount;
            g_stats = g_test.stats; g_test.heatLock = false; g_test.active = false;
            g_test.pedals = 0; g_test.holdTimers = g_test.requestCooldown = g_test.skipScene = false;
            g_test.triggerArmed = 0;
            SaveTotals();
            DebugResult("SESSION END", "HEAT/CASH/FINES/BOUNTY RESTORED; CAREER COPY LASTS UNTIL GAME EXIT");
        }
        return;
    }
    if (action == DB_BREAKER || action == DB_BREAKER_TYPE) { DebugBreaker(); return; }
    if (action == DB_HIDING || action == DB_HIDING_RADIUS) { DebugHiding(); return; }
    if (!DebugGuard("FORCED ACTION")) return;
    switch (action) {
        case DB_AUDIO:
            if (g_mode != Mode::Idle) { DebugResult("ISOLATED AUDIO", "UNAVAILABLE: RETURN TO IDLE TO KEEP GAMEPLAY AUDIO SEPARATE"); break; }
            Log("DB10 ISOLATED request: cue=%d name=%s heat-tag=%d radio-busy=%d music-active=%d (no gameplay trigger)",
                g_test.audioCue, DebugAudioCue(), g_heat, int(chatter::Busy()), int(music::Playing()));
            if (g_test.audioCue == chatter::EVENT_COUNT + 4) {   // B26: MW's Disp911Report (place clip left out), no 911 timer
                const bool ok = g_cfg.chatter && nativespeech::Preview911();
                testsession::AudioEvent("RADIO", ok ? "QUEUED" : "UNAVAILABLE", 0x66, ok ? "MW DISP911REPORT (NO PLACE CLIP)" : "NATIVE SPEECH OFF / BUSY");
                DebugResult("911 PREVIEW", ok ? "ISOLATED 911 REPORT QUEUED (MW DISP911REPORT, PLACE CLIP LEFT OUT); NO 911 TIMER"
                                              : "UNAVAILABLE: NATIVE SPEECH OFF OR RADIO BUSY");
            } else if (g_test.audioCue < chatter::EVENT_COUNT) {
                DebugResult("RADIO PREVIEW (ISOLATED)", chatter::Preview(chatter::Event(g_test.audioCue))
                    ? "ISOLATED RADIO REQUEST QUEUED; HISTORY REPORTS DECODE/OUTPUT; AUDIBILITY UNVERIFIED"
                    : "UNAVAILABLE: RADIO BACKEND BUSY/MISSING/PRIORITY/GAP; SEE HISTORY");
            } else {
                DebugResult("ARREST MUSIC PREVIEW (ISOLATED)", music::PreviewBusted(g_test.audioCue - chatter::EVENT_COUNT)
                    ? "ISOLATED ARREST CUE QUEUED; REPEAT APPLY AFTER FINISH/STOP; NOT NATURAL TRIGGER EVIDENCE"
                    : "UNAVAILABLE: MUSIC BACKEND BUSY OR MISSING; SEE HISTORY");
            }
            break;
        case DB_COP: {
            void* selected = g_cars[g_test.visionSlot].car;
            if (g_test.copAction == 1 || g_test.copAction == 2) {
                if (!g_testCops.count(selected)) { DebugResult("TEST COP", "UNAVAILABLE: SELECT A DB7-OWNED COP WITH THE VISION SLOT ROW"); break; }
                if (g_test.copAction == 1) {
                    DebugResult("DISMISS TEST COP (FORCED)", DebugDismissCop(selected) ? "SELECTED TEST COP RETURNED TO POOL" : "UNAVAILABLE: STALE/SCENE-OWNED COP"); break;
                }
            }
            const int type = carpool::CopTypeByName(kTestCopModels[g_test.copModel]);
            if (type < 0) { DebugResult("TEST COP", "UNAVAILABLE: SELECTED MODEL NOT INSTALLED"); break; }
            if (!carpool::ModelReady(type)) {
                carpool::RequestModel(type); DebugResult("TEST COP", "UNAVAILABLE: MODEL STREAMING REQUESTED; RETRY APPLY WHEN READY"); break;
            }
            Vec3 cam, fwd;
            if (!CameraPos(&cam, &fwd)) { DebugResult("TEST COP", "UNAVAILABLE: NO PLAYER CAMERA"); break; }
            // Replacement first validates a new spot and a free pool car. Keep the old cop on failure.
            int spawned = 0; const int wantedCount = g_test.copAction == 2 ? 1 : g_test.copCount;
            const char* reason = "REQUESTED COUNT PLACED";
            for (; spawned < wantedCount; ++spawned) {
                if (ActiveCopVehicles() >= kMaxCopsInWorld) { reason = "ACTIVE COP LIMIT (8)"; break; }
                Vec3 p; float hx, hy; int seg, lane;
                if (!DebugCopSpot(&p, &hx, &hy, &seg, &lane)) { reason = "NO VALID LOADED ROAD/LANE IN REQUESTED REGION"; break; }
                int ride = -1; CarInfo* ci = PoolVehicle(type, cam, fwd, &ride);
                if (!ci) { g_test.poolRequestUntil = g_now + 10; reason = "NO FREE POOL CAR; REQUEST HELD 10S; RETRY APPLY"; break; }
                if (!PutInPlay(*ci, ride, p, hx, hy)) { reason = "NATIVE MODEL/PHYSICS PLACEMENT FAILED"; break; }
                if (ReadTypeIndex(ci->car, g_typePtrOffset, g_typeOffset) != type) {
                    UnspawnCar(ci->car); reason = "MODEL CHANGE REJECTED; NO TEST COP CREATED"; break;
                }
                if (void* ai = CarAI(ci->car)) SetGoalType(ai, GOAL_TRAFFIC);
                g_patrols.push_back(ci->car); ci->patrol = true; g_patrolDrive.erase(ci->car);
                g_testCops.insert(ci->car); g_test.visionSlot = int(ci - g_cars);
                g_test.poolRequestUntil = 0;
                Log("DB7 spawned: car=%p owned=1 model=%s actual-type=%d segment=%d lane=%d actual=%.2f %.2f %.2f distance=%.2f",
                    ci->car, kTestCopModels[g_test.copModel], ReadTypeIndex(ci->car, g_typePtrOffset, g_typeOffset), seg, lane,
                    ci->pos.x, ci->pos.y, ci->pos.z, ci->dist);
            }
            if (spawned && g_test.copAction == 2) DebugDismissCop(selected);
            char result[160]; sprintf_s(result, "PLACED %d/%d TEST-OWNED COP(S): %s", spawned, wantedCount, reason);
            DebugResult("COP PLACEMENT (FORCED)", result);
            break;
        }
        case DB_COP_MODEL: case DB_COP_COUNT: case DB_COP_DISTANCE: case DB_COP_SIDE:
            DebugResult("TEST COP PARAMETERS", "PARAMETERS SELECTED; USE COP ACTION ROW TO SPAWN/DISMISS/REPLACE"); break;
        case DB_NATURAL_START:
            if (g_mode != Mode::Idle) { DebugResult("NATURAL REQUEST", "UNAVAILABLE: RETURN TO IDLE FIRST"); break; }
            g_test.triggerArmed = g_test.triggerChoice; g_test.triggerAt = GetTickCount();
            Log("DB3 natural request armed=%d (%s); no state/input/visibility/911 override", g_test.triggerArmed, kTriggerNames[g_test.triggerArmed]);
            DebugResult("NATURAL REQUEST (OBSERVATION)", g_test.triggerArmed ? "ARMED: DRIVE THE REAL TRIGGER; NO EVENT IS INJECTED; F11 CAPTURES RESULT" : "NATURAL REQUEST CANCELLED");
            break;
        case DB_CAMERA_ONLY: {
            if (!g_cfg.mwPursuitCam) { DebugResult("CAMERA ONLY", "UNAVAILABLE: ENABLE MwPursuitCamera"); break; }
            std::vector<Vec3> units;
            for (const auto& c : g_cars)
                if (c.inWorld && (c.cop || c.patrol) && !IsWreck(c.car)) units.push_back(c.pos);
            g_test.cameraPreview = pursuitcam::OnPursuitStart(g_playerPos, units, false);
            Log("DB3 camera-only: candidates=%u started=%d mode=%d cops=%u; no pursuit start/recruitment/audio requested",
                unsigned(units.size()), int(g_test.cameraPreview), int(g_mode), unsigned(g_cops.size()));
            DebugResult("CAMERA ONLY (ISOLATED)", g_test.cameraPreview ? "CAMERA PREVIEW; NO PURSUIT/RECRUITMENT/OUTCOME REQUESTED" : "UNAVAILABLE: NO VISIBLE USABLE COP / CAMERA MOVER REJECTED");
            break;
        }
        case DB_HEAT:
            pursuit::SetHeat(g_test.requestedHeat);
            DebugResult("EXACT HEAT (FORCED)", "HEAT APPLIED; ROSTER FOLLOWS MW HEAT TABLE ON NEXT UPDATE");
            break;
        case DB_LOCK:
            g_test.heatLock = !g_test.heatLock;
            DebugResult("ESCALATION LOCK (FORCED)", g_test.heatLock ? "HEAT ESCALATION FROZEN" : "NATURAL HEAT ESCALATION RESTORED");
            break;
        case DB_FORCE_START:
            if (g_mode != Mode::Idle) { DebugResult("PURSUIT (FORCED)", "UNAVAILABLE: PURSUIT ALREADY ACTIVE"); break; }
            ForceStartNow();
            DebugResult("PURSUIT (FORCED)", "DIRECT PURSUIT START - DOES NOT TEST SIGHTING/CONTACT/911 TRIGGERS");
            break;
        case DB_RHINOS: {
            // DB22: the request MW's roll would make (0x419680), without the roll, MinimumSupportDelay and the roadblock
            // check; everything after it (cars, spots ahead, HeadOnRam, end) is the normal dispatcher's. The heat's own RAM
            // option, or heat 4's where the heat has none (heats 1-2: chance and heavy chance 0).
            if (g_mode != Mode::Pursuit) { DebugResult("CALL RHINOS (FORCED)", "UNAVAILABLE: NEEDS A PURSUIT, NOT IN COOLDOWN"); break; }
            if (g_support.state) {
                DebugResult("CALL RHINOS (FORCED)", g_support.leader ? "UNAVAILABLE: CROSS IS HERE (MW: ONE SUPPORT AT A TIME)" : "UNAVAILABLE: RHINOS ALREADY CALLED");
                break;
            }
            const mw::HeavyOption* ram = nullptr;
            for (const mw::Support* sup : {&H().support, &mw::kHeat[3].support})
                for (int i = 0; i < sup->numHeavy && !ram; ++i) if (sup->heavy[i].strategy == 3 && sup->heavy[i].chance > 0) ram = &sup->heavy[i];
            if (!ram) { DebugResult("CALL RHINOS (FORCED)", "UNAVAILABLE: NO RAM OPTION IN MW'S TABLES"); break; }
            g_support.heavy = ram;
            g_support.duration = ram->duration;
            g_support.state = 1;
            Log("DB22 FORCED support: HeavySupport strategy 3 (RAM), heavy chance %d%%, duration %.0f s, heat %d, pursuit time %.0f s, roadblock %d",
                ram->heavyChance, ram->duration, g_heat, g_pursuitTime, int(PursuitHasRoadblock()));
            DebugResult("CALL RHINOS (FORCED)", "TWO RHINOS CALLED: 270-340 M AHEAD, AS SOON AS A SPOT IS FREE; KEEP DRIVING");
            break;
        }
        case DB_BRAKE: case DB_COAST:
            g_test.pedals = action == DB_BRAKE ? 1 : 2;
            DebugResult("BUST OPPORTUNITY (ARTIFICIAL INPUT)", g_test.pedals == 1
                ? "FULL BRAKE / GAS ZERO; NATURAL BUST ELIGIBILITY STILL REQUIRED"
                : "BOTH PEDALS RELEASED; NATURAL BUST ELIGIBILITY STILL REQUIRED");
            break;
        case DB_INPUT_RESET:
            g_test.pedals = 0;
            DebugResult("INPUT OVERRIDE RESET", "NORMAL PLAYER INPUTS RESTORED");
            break;
        case DB_BUST:
            if (g_mode == Mode::Idle) { DebugResult("BUST (FORCED)", "UNAVAILABLE: START A PURSUIT BEFORE FORCING ITS OUTCOME"); break; }
            if (!MwHud()) { DebugResult("BUST (FORCED)", "UNAVAILABLE: MW HUD REQUIRED FOR ARREST SCENE/RESULTS FLOW"); break; }
            Log("DB4 FORCED BUST: bypassing distance/speed/sight/bust meter; heat=%d scene=%s", g_heat,
                g_test.scene ? arrest::SceneName(g_test.scene) : "MW HEAT RANDOM");
            EndPursuit(true, arrest::SceneName(g_test.scene));
            DebugResult("BUST (FORCED)", "FORCED OUTCOME; ARREST/RESULTS/TICKET/GARAGE USE THE INTEGRATED FLOW");
            break;
        case DB_SCENE:
            if (g_mode != Mode::Idle || Kmh() > 1.0f) {
                DebugResult("SCENE PREVIEW", "UNAVAILABLE: PARK BELOW 1 KM/H WITH NO PURSUIT"); break;
            }
            g_test.previewCar = g_playerCar; g_test.previewPos = CarPos(g_playerCar); g_test.previewHeading = g_heading;
            g_test.skipScene = false; g_test.pedals = 0;
            g_test.preview = arrest::Start(g_heat, nullptr, arrest::SceneName(g_test.scene));
            DebugResult("SCENE PREVIEW (ISOLATED)", g_test.preview
                ? "ISOLATED PREVIEW; NO BUST/RESULTS/FINES/GARAGE; NO COP ACTOR BOUND"
                : arrest::GetStatus().reason);
            break;
        case DB_COOLDOWN:
            if (g_mode == Mode::Idle) { DebugResult("CHASE STATE", "UNAVAILABLE: NEEDS AN ACTIVE PURSUIT"); break; }
            if (g_test.stateAction == 0) {
                g_test.requestCooldown = true;
                DebugResult("COOLDOWN (NATURAL REQUEST)", "REQUEST ARMED: LOSE SIGHT NATURALLY; TIMERS/SIGHT ARE NOT CHANGED");
            } else if (g_test.stateAction == 1) {
                ForceCooldownState();
                DebugResult("COOLDOWN (FORCED)", "FORCED SEARCH STATE; ACTUAL SIGHT MAY NATURALLY RESUME THE PURSUIT");
            } else if (g_test.stateAction == 2) {
                g_mode = Mode::Pursuit; g_eng.state = 0; g_searchTimer = 0; g_sinceSeen = g_loseSight = g_bustTimer = 0;
                DebugResult("RESUME (FORCED)", "FORCED PURSUIT STATE; DOES NOT PROVE NATURAL REDETECTION");
            } else if (g_test.stateAction == 3) {
                EndPursuit(false);
                DebugResult("ESCAPE (FORCED)", "FORCED ESCAPE; RESULTS/REWARDS REMAIN INSIDE THE CAREER COPY");
            } else {
                ReleaseAll(); g_mode = Mode::Idle; g_forced = false; g_bustTimer = g_loseSight = 0;
                g_test.pedals = 0; g_test.requestCooldown = false; g_summary.show = false; music::End(false);
                DebugResult("RESET (FORCED)", "PURSUIT RESET WITHOUT RESULTS/REWARD; WORLD/TRAFFIC ARE NOT REWOUND");
            }
            break;
        case DB_HOLD_TIMERS:
            g_test.holdTimers = !g_test.holdTimers;
            DebugResult("BUST/SEARCH TIMERS (FORCED)", g_test.holdTimers ? "TIMERS HELD; ACTUAL SIGHT/AI/SPAWNS CONTINUE" : "NATURAL TIMERS RESTORED");
            break;
        default: DebugResult("CONTROL", "UNAVAILABLE: NOT IMPLEMENTED IN THIS STAGE"); break;
    }
}

// Menu layout (user 2026-11-01: more intuitive): rows grouped in sections; negative entries are section titles.
const int kDebugMenu[] = {-1, DB_BREAKER, DB_BREAKER_TYPE, DB_HIDING, DB_HIDING_RADIUS,
                          -2, DB_HEAT, DB_LOCK, DB_FORCE_START, DB_RHINOS, DB_COOLDOWN, DB_NATURAL_START, DB_HOLD_TIMERS, DB_CAMERA_ONLY,
                          -3, DB_BUST, DB_SCENE, DB_SKIP, DB_BRAKE, DB_COAST, DB_INPUT_RESET, DB_ARREST_STATUS,
                          -4, DB_COP, DB_COP_MODEL, DB_COP_COUNT, DB_COP_DISTANCE, DB_COP_SIDE, DB_VISION,
                          -5, DB_AUDIO, DB_AUDIO_STOP, DB_AUDIO_HISTORY,
                          -6, DB_GARAGE, DB_CAPTURE, DB_TABLE};
const char* kDebugSections[] = {"", "WORLD PROPS", "PURSUIT", "BUST AND ARREST", "TEST COPS", "SOUND", "GARAGE AND DIAGNOSTICS"};
constexpr int kDebugMenuLen = int(sizeof(kDebugMenu) / sizeof(kDebugMenu[0]));
int DebugMenuIndex(int action) {
    for (int i = 0; i < kDebugMenuLen; ++i) if (kDebugMenu[i] == action) return i;
    return 1;
}
void DebugMenuStep(int dir) {
    int i = DebugMenuIndex(g_test.row);
    do i = (i + dir + kDebugMenuLen) % kDebugMenuLen; while (kDebugMenu[i] < 0);
    g_test.row = kDebugMenu[i];
}
void DebugControls() {
    DebugAutoSession();
    if (g_bedit.on) { BreakerEditKeys(); return; }
    if (g_test.row == DB_SESSION) g_test.row = DB_BREAKER;
    if (g_test.triggerArmed && GetTickCount() - g_test.triggerAt > 120000) {
        g_test.triggerArmed = 0;
        DebugResult("NATURAL REQUEST", "EXPIRED AFTER 120S: TRIGGER NOT OBSERVED; NO SUCCESS CLAIM");
    }
    if (KeyPressed(g_cfg.keyIncident)) DebugDispatch(DB_CAPTURE);
    if (g_debug) {
        if (KeyPressed(g_cfg.keyTestUp)) DebugMenuStep(-1);
        if (KeyPressed(g_cfg.keyTestDown)) DebugMenuStep(1);
        int change = (KeyPressed(g_cfg.keyTestRight) ? 1 : 0) - (KeyPressed(g_cfg.keyTestLeft) ? 1 : 0);
        if (g_test.row == DB_HEAT) g_test.requestedHeat = Clamp(g_test.requestedHeat + change, 1, g_cfg.maxHeat);
        if (g_test.row == DB_SCENE) g_test.scene = (g_test.scene + change + arrest::SceneCount()) % arrest::SceneCount();
        if (g_test.row == DB_COOLDOWN) g_test.stateAction = (g_test.stateAction + change + 5) % 5;
        if (g_test.row == DB_NATURAL_START) g_test.triggerChoice = (g_test.triggerChoice + change + 5) % 5;
        if (g_test.row == DB_VISION) g_test.visionSlot = (g_test.visionSlot + change + kMaxCars) % kMaxCars;
        if (g_test.row == DB_COP) g_test.copAction = (g_test.copAction + change + 3) % 3;
        if (g_test.row == DB_COP_MODEL) g_test.copModel = (g_test.copModel + change + 10) % 10;
        if (g_test.row == DB_COP_COUNT) g_test.copCount = Clamp(g_test.copCount + change, 1, 8);
        if (g_test.row == DB_COP_DISTANCE) g_test.copDistance = Clamp(g_test.copDistance + change * 10, 10, 150);
        if (g_test.row == DB_COP_SIDE) g_test.copSide = (g_test.copSide + change + 4) % 4;
        if (g_test.row == DB_AUDIO) g_test.audioCue = (g_test.audioCue + change + chatter::EVENT_COUNT + 5) % (chatter::EVENT_COUNT + 5);
        if (g_test.row == DB_GARAGE) g_return.action = (g_return.action + change + 5) % 5;
        if (g_test.row == DB_BREAKER) g_breakerAction = (g_breakerAction + change + kBreakerActionCount) % kBreakerActionCount;
        if (g_test.row == DB_BREAKER_TYPE && change) NextBreakerType(change);
        if (g_test.row == DB_HIDING) g_hidingAction = (g_hidingAction + change + 2) % 2;
        if (g_test.row == DB_HIDING_RADIUS) g_hidingRadius = Clamp(g_hidingRadius + 5.0f * change, 5.0f, 50.0f);
        if (KeyPressed(g_cfg.keyTestApply)) DebugDispatch(g_test.row);
    } else {
        KeyPressed(g_cfg.keyTestUp); KeyPressed(g_cfg.keyTestDown);
        KeyPressed(g_cfg.keyTestLeft); KeyPressed(g_cfg.keyTestRight); KeyPressed(g_cfg.keyTestApply);
    }
}

// Rigid bodies of the cop cars (COPMIDSIZE type), refreshed every frame for TyreForcesHook.
BYTE* g_copBodies[kMaxCars];
void* g_copBodyCars[kMaxCars];
const mwdrive::CopDrivetrain* g_copBodyDrive[kMaxCars];
int g_copBodyCount = 0;
// B91: the car's MW attributes for the drivetrain / tyre port (mw_copdrivetrain.h, generated in kCopPlanners' order),
// copmidsize for any other model (as CopPlannerOf)
const mwdrive::CopDrivetrain& CopDrivetrainOf(const char* model) {
    for (const auto& d : mwdrive::kCopDrivetrains) if (!_stricmp(d.name, model)) return d;
    return mwdrive::kCopDrivetrains[0];
}
// L32: wheels on the ground per cop rigid body, read in TyreForcesHook from U2's wheel system (MeloMvr): +0x60 + 4 x wheel
// = 1 while that wheel's suspension is within its travel (U2's suspension pass 0x5A3700 sets it with the load +0x50; the
// tyre pass 0x5A38E0 gives a wheel no force when it is 0). Stands in for MW's ISuspension vt+0x4C (wheels on the ground).
// Each entry carries the tick of its tyre pass: one older than 250 ms (a body freed and reused, a car out of the tyre
// pass) reads as unknown (-1 = on the ground), and bodies that left the cop list are dropped (review 2026-11-20).
struct WheelsOn { int count; DWORD tick; };
std::map<const BYTE*, WheelsOn> g_copWheelsOn;
int CopWheelsOnGround(const BYTE* rb) {
    const auto it = rb ? g_copWheelsOn.find(rb) : g_copWheelsOn.end();
    if (it == g_copWheelsOn.end() || GetTickCount() - it->second.tick > 250) return -1;
    return it->second.count;
}
void RefreshCopBodies() {
    int n = 0;
    for (auto& c : g_cars)
        if (c.car && c.inWorld && c.copModel)
            if (BYTE* rb = RigidBody(c.car)) {
                g_copBodyCars[n] = c.car;
                g_copBodyDrive[n] = &CopDrivetrainOf(c.model);
                g_copBodies[n++] = rb;
            }
    g_copBodyCount = n;
    for (auto it = g_copWheelsOn.begin(); it != g_copWheelsOn.end();)
        it = std::find(g_copBodies, g_copBodies + n, it->first) != g_copBodies + n ? std::next(it) : g_copWheelsOn.erase(it);
}
bool CopBodyIn(const BYTE* body) {
    for (int i = 0; i < g_copBodyCount; ++i) if (g_copBodies[i] == body) return true;
    return false;
}

void TickArrest() {
    // NF2: down transitions only, polled every frame. The old GetAsyncKeyState & 1, first read when the scene played, also fired on any Enter
    // pressed since the last read (a menu, a window switch), which skips the scene on its first frame.
    const bool enter = KeyPressed(VK_RETURN);
    if (!g_arrestPending) return;
    const bool skip = g_test.skipScene || (arrest::Playing() && enter);
    g_test.skipScene = false;
    float length = 0.0f;
    if (arrest::Active() && arrest::Tick(mwhud::MessageShowing(), skip, &length)) {
        music::ReleaseArrestEnd("NIS_PLAYBACK_STARTED");
        mwhud::ShowBusted(length + 60.0f);
        g_arrestShown = true;
        Log("bust: arrest scene %.2f s, BUSTED_OVERLAY up", length);
    }
    if (!arrest::Active() && (g_arrestShown || !mwhud::MessageShowing())) {
        music::ReleaseArrestEnd("RESULTS FALLBACK (NIS DID NOT START)");
        if (g_arrestShown) mwhud::EndBusted();
        mwhud::ShowResults(g_bustResults);
        g_arrestPending = g_arrestShown = false;
    }
}

void RestoreDebugPreview() {
    g_test.preview = false; g_test.skipScene = false;
    g_test.previewSettleFrames = 2; // let native sim/streamer observe the restored car before another pause
    bool restored = false;
    if (Read<int>(kGameFlowManager) == 6 && g_test.previewCar && PlayerCar() == g_test.previewCar) {
        const float p[4] = {g_test.previewPos.x, g_test.previewPos.y, g_test.previewPos.z, 1};
        restored = PlaceCar(static_cast<BYTE*>(g_test.previewCar), p, g_test.previewHeading.x, g_test.previewHeading.y, 0);
        g_havePlayerSample = false;
    }
    g_test.previewCar = nullptr;
    DebugResult("SCENE PREVIEW END (ISOLATED)", restored ? "SCENE ENDED; PLAYER START POSITION RESTORED; NO OUTCOME"
        : "SCENE ENDED; PLAYER RESTORE UNAVAILABLE (WORLD/COLLISION); NO OUTCOME");
    const arrest::Status status = arrest::GetStatus();
    Log("DB5 preview result: scene=%s load=%d playback=%d reason=%s player-restored=%d mode=%d", status.scene,
        int(status.loadAccepted), int(status.playbackStarted), status.reason, int(restored), int(g_mode));
}
bool TickDebugPreview() {
    if (!g_test.preview) return false;
    if (PlayerCar() != g_test.previewCar) {
        arrest::Cancel("PREVIEW PLAYER/WORLD CHANGED"); RestoreDebugPreview(); return false;
    }
    float length = 0;
    if (arrest::Tick(false, g_test.skipScene, &length))
        Log("DB5 isolated preview: playback started scene=%s length=%.2f; no integrated bust/outcome", arrest::GetStatus().scene, length);
    g_test.skipScene = false;
    if (arrest::Active()) return true;
    RestoreDebugPreview();
    return false;
}

// B26: SoundAI::Force911State (0x70AD40) after dispatch's 911 report: perp vt+0x58 Set911CallTime(Lifetime911) (0x408FC0
// keeps the larger) - patrols that see the player while it runs engage (0x429EF0); LockoutCops(false) ends a race start's
// lockout (B117).
void Arm911() {
    if (g_lockout > 0.0f) Log("B117: police lockout lifted with %.1f s left", g_lockout);
    g_lockout = 0.0f;
    g_911Req = false;
    g_911Left = std::max(g_911Left, H().lifetime911);
    Log("911 call: report said, patrols that see you engage for %.0f s", g_911Left);
}
// B117 (user 2026-12-28: "no radio chatter about an illegal race and telling units to investigate"), MW's race start: the
// race's prerace script runs Game.ResetCopsForRestart (0x60AB10; the same loop as in 0x5FE3E0), which calls ICopMgr
// LockoutCops(true) (vt+0x2C 0x411410: +0x58 = 60 s [0x42700000]) for a player not in a pursuit. While it runs no police
// spawns (VehicleSpawningEnabled 0x410E20); with under 20 s left dispatch reports the race (nativespeech Update911), and
// the report's end arms the 911 timer and lifts the lockout (Force911): patrols come and engage on sight.
// U2 adaptation: only where the police is allowed ([Pursuit] RaceTypes); the start is the world's entry in a race.
void LockoutAtRaceStart(const char* why) {
    g_lockout = 0.0f;
    const int type = Read<int>(kRaceType);
    if (type == 0 || std::find(g_cfg.raceTypes.begin(), g_cfg.raceTypes.end(), type) == g_cfg.raceTypes.end()) return;
    g_lockout = 60.0f;
    Log("B117: %s: police locked out for %.0f s", why, g_lockout);
}
// B120 (user 2026-12-28: "Getting busted in a race should fail the race, prompting you to restart"). MW's race scripts note
// the bust (stategraph_basicrace_racing_handler_perpbusted: PlayerBusted) and end the race. U2 has the result itself:
// RACING_CAR_ARRESTED (2, name table 0x80222C), never given by U2's own code. RaceStatus 0x608D70 (car, place, remote,
// reason) -> 0x606CB0 finishes the player's racer, called as U2 does for its other lost races (0x6091D0: the last free
// place 0x5EEFB0); U2 then shows its race-over message, the standings and its post-race menu with Restart.
// Called when the arrest scene, results and ticket are done. False: no race is running (or the player had finished).
bool FailRace(void* player) {
    if (!InRace()) return false;
    BYTE* status = Read<BYTE*>(0x890118);
    BYTE* racer = ReadAt<BYTE*>(player, 0x1C);
    if (!status || !racer) return false;
    const int state = ReadAt<int>(status, 0), result = ReadAt<short>(racer, 0x10);
    if (state != 4 || result != 0) {   // RCSTATE_RACE_IN_PROGRESS, RACING_CAR_NOT_FINISHED
        Log("B120: busted, but the race isn't running for the player (race state %d, result %d)", state, result);
        return false;
    }
    const int place = reinterpret_cast<int(__thiscall*)(void*)>(0x5EEFB0)(status);
    reinterpret_cast<void(__thiscall*)(void*, void*, int, int, int)>(0x608D70)(status, player, place, 0, 2);
    Log("B120: busted in a race: race lost (RACING_CAR_ARRESTED, place %d of %d; result now %d)", place,
        ReadAt<int>(status, 0x24), int(ReadAt<short>(racer, 0x10)));
    return true;
}
void TickLockout(float dt) {
    if (g_lockout <= 0.0f) return;
    if (g_mode != Mode::Idle) { g_lockout = 0.0f; return; }   // (a pursuit forced by key: MW has no police to start one)
    g_lockout -= dt;
    // U2 adaptation, as the free-roam 911 call: without MW speech the report's effect comes at once
    if (g_lockout < 20.0f && g_allowedHere && !(g_cfg.chatter && nativespeech::Ready())) {
        Radio("DISPATCH: STREET RACE REPORTED. UNITS INVESTIGATE.");
        Arm911();
    }
    if (g_lockout <= 0.0f) { g_lockout = 0.0f; Log("B117: police lockout over"); }
}

void Tick(bool logic) {
    int flow = Read<int>(kGameFlowManager);
    void* player = flow == 6 ? PlayerCar() : nullptr;
    if (!player) {
        g_test.triggerArmed = 0; g_test.cameraPreview = false;
        pursuitcam::Cancel();
        if (g_active) {
            Log("left gameplay (flow %d)", flow);
            ResetSilently();
            // an ending still playing when the world goes (live47: bust -> Quit-to-Crib, the routed ending and sting
            // ran on into the garage menus); U2 adaptation as the shop-entry stop, MW's front-end switch not traced
            music::Stop("left gameplay");
        }
        g_active = false;
        g_copBodyCount = 0;
        g_lastSim = -1;
        return;
    }
    static bool carHeatPending = false;   // NF23: the career car's own heat, once per entry
    if (!g_active) {
        Log("entered gameplay, race type %d", Read<int>(kRaceType)); g_logTableSoon = true; carHeatPending = true;
        music::NewWorld();   // B125
        LockoutAtRaceStart("race start");
    }
    g_active = true;
    if (player != g_playerCar) { g_playerCar = player; g_havePlayerSample = false; g_test.triggerArmed = 0; }
    if (carHeatPending) { carHeatPending = false; CarHeatOnEnter(); }
    UpdateStopShort();   // the units of a bust (MW AIGoalStopShort)
    if (TickDebugPreview()) return; // service loader/fades even while its owned pause holds simulation
    // Arrest preparation owns a world pause: service it from real/render frames before
    // the no-simulation-step return, so its loader/fade/readiness cannot deadlock.
    TickArrest();

    int raceType = Read<int>(kRaceType);
    g_allowedHere = std::find(g_cfg.raceTypes.begin(), g_cfg.raceTypes.end(), raceType) != g_cfg.raceTypes.end();

    // U2's sim clock restarts at 0 with every new world (menus, garage, loading); g_now keeps counting on, or every stored
    // time from the last world lies in the future: after a reload in play test 16 (22:55, ~1100 s in) the suspect's
    // predicted point stopped updating for the rest of the session (UpdateRaceTarget's 0.33 s gate) and units chased the
    // old one, away from the pursuit, and the 5 / 30 s log timers fell silent.
    static double s_simBase = 0, s_lastRaw = -1;
    const double raw = SimSeconds();
    if (s_lastRaw >= 0 && raw < s_lastRaw) {
        s_simBase += s_lastRaw - raw;
        if (g_raceFailed) { g_raceFailed = g_forceStop = g_engineCut = false; Log("B120: race restarted, car released"); }
        if (g_mode == Mode::Idle) LockoutAtRaceStart("race clock restarted");
    }
    s_lastRaw = raw;
    double sim = raw + s_simBase;
    g_now = sim;

    float dt = g_lastSim < 0 ? 0.0f : float(sim - g_lastSim);
    g_lastSim = sim;
    if (g_cfg.mwPursuitCam) {   // NF3 MW's pursuit-start camera, on real time: it holds the world still while it runs
        static DWORD lastReal = GetTickCount();
        const DWORD nowReal = GetTickCount();
        const float realDt = Clamp((nowReal - lastReal) * 0.001f, 0.0f, 0.1f);
        lastReal = nowReal;
        pursuitcam::Tick(realDt, Read<int>(kGamePaused) != 0);
    }
    else pursuitcam::Cancel();
    if (g_test.cameraPreview && !pursuitcam::Active()) {
        g_test.cameraPreview = false;
        DebugResult("CAMERA ONLY END (ISOLATED)", "CAMERA RESTORED; NO PURSUIT START WAS REQUESTED");
    }
    if ((g_startPending || g_test.cameraPreview) && pursuitcam::Active()) return; // residual sim steps must not run AI in either shot
    if (dt <= 0.0f) {
        g_paused = GetTickCount() - g_lastAdvance > 250;
        return;  // no simulation step this frame (paused, or render-only frame)
    }
    g_lastAdvance = GetTickCount();
    g_paused = false;
    g_hitchFrame = dt > 0.25f;
    if (dt > 0.25f) { dt = 0.25f; g_havePlayerSample = false; }  // after a hitch, don't trust deltas

    g_stage = "player position";
    g_playerPos = CarPos(player);
    g_stage = "sample world";
    SampleWorld(dt);
    if (g_test.previewSettleFrames > 0) --g_test.previewSettleFrames;
    RefreshCopBodies();
    if (g_startPending) FinishPursuitStart();   // first simulation step after hand-back; world records are fresh
    if (g_911Left > 0.0f) g_911Left -= dt;   // MW perp +0x68 (911 timer) runs down each update
    TickLockout(dt);   // B117
    g_stage = "logging";
    static double tableLogAt = 0;
    if (g_logTableSoon) { g_logTableSoon = false; tableLogAt = g_now + 5.0; }
    if (tableLogAt > 0 && g_now >= tableLogAt) { tableLogAt = 0; LogCarTable("5 s into gameplay"); }
    if (g_logTableNow) { g_logTableNow = false; LogCarTable("F7"); }
    g_stage = "player update";
    UpdatePlayer(dt, logic);
    if (g_startPending) return;   // a collision can have started the paused camera in UpdatePlayer
    // NF2, MW's force stop after a bust: EForceCarStop (handler 0x638850) sets the vehicle's force-stop flags (vehicle
    // vt+0x6C, byte +0x154; vt+0x70 clears them, vt+0x74 reads them); while any is set the vehicle's input update
    // 0x68CFE0 clears the driver's inputs (input vt+4) and sets the brake to 1.0 (vt+0x1C) every tick (flag 2 also
    // zeroes the body's velocities; which flags the bust script passes isn't known: 1 is used). U2 adaptation: the
    // player's controls are written through the navigator bridge (SetNavControls), held while MW's bust screens are up
    // (BUSTED camera, results, ticket; without MW's HUD the 9 s summary). NF2 engine-off is the U2
    // EngineTickCut/EngineTorqueCut adapter, independent of this brake hold and of the current driver.
    // NF2: TickArrest above services BUSTED -> covered preparation -> arrest -> results,
    // including render-only frames while the preparation holds the simulation.
    if (g_forceStop) {
        const bool screens = MwHud() ? (mwhud::ShowingResults() || g_arrestPending) : g_now < g_summary.until;
        // B120: 1.5 s after the last screen: U2's HUD is back by then, so its race-over message fades it out completely
        const bool failing = !screens && !g_raceFailed && InRace() && g_mode == Mode::Idle;
        if (failing && g_raceFailAt <= 0) g_raceFailAt = g_now + 1.5;
        const bool waiting = failing && g_now < g_raceFailAt;
        if (failing && !waiting) { g_raceFailAt = 0; g_raceFailed = FailRace(player); }
        if ((!screens && !waiting && !g_raceFailed) || g_mode != Mode::Idle) { g_forceStop = false; Log("bust: force stop released"); }
        else SetNavControls(player, 0.0f, 1.0f, 0.0f, 0.0f, false);
    }
    if (g_engineCut && !g_forceStop && !g_arrestPending && !mwhud::ShowingResults() && !mwhud::ResultsWaiting()) {
        if (NF2EngineTest() && !g_engineProbeDone) {
            if (!g_engineProbe) {
                g_cutEngine = nullptr;
                // User's NF2 test: no autodrive before the bust; enable U2's own driver afterwards.
                reinterpret_cast<void(__thiscall*)(void*)>(0x5FAE20)(reinterpret_cast<void*>(Read<DWORD>(kPlayersByNumber)));
                if (void* ai = CarAI(player)) SetGoalType(ai, GOAL_TRAFFIC);
                g_engineProbe = true; g_engineProbeAt = GetTickCount();
                g_engineProbePos = CarPos(player); g_engineProbeTicks = Read<int>(kSimTicks);
                g_engineProbeGas = 0;
                Log("NF2 probe: native autodrive enabled AFTER bust; brake override bypassed, pause %d driver %d sim %d forceMode %d",
                    Read<int>(kGamePaused), CarDriverType(player), ReadAt<int>(player, kCarSimMode), Read<int>(0x8021AC));
            }
            BYTE* nav = ReadAt<BYTE*>(player, 0x30);
            if (nav) g_engineProbeGas = std::max(g_engineProbeGas, ReadAt<float>(nav, 0x20C));
            static DWORD lastProbe = 0;
            if (GetTickCount() - lastProbe > 1000) {
                lastProbe = GetTickCount();
                BYTE* engine = PlayerEngine();
                Log("NF2 probe: ticks %d move %.3f speed %.3f gas %.2f brake %.2f rpmRad %.2f cuts %d/%d pause %d",
                    Read<int>(kSimTicks) - g_engineProbeTicks, Len(CarPos(player) - g_engineProbePos), Kmh(),
                    nav ? ReadAt<float>(nav, 0x20C) : -1, nav ? ReadAt<float>(nav, 0x214) : -1,
                    engine ? ReadAt<float>(engine, 0x14) : -1, g_engineRpmCuts, g_engineTorqueCuts, Read<int>(kGamePaused));
            }
            if (GetTickCount() - g_engineProbeAt < 8000) return;
            Log("NF2 probe complete: moved %.3f m, sim ticks %d, max requested gas %.2f", Len(CarPos(player) - g_engineProbePos),
                Read<int>(kSimTicks) - g_engineProbeTicks, g_engineProbeGas);
            overlay::RequestShot("scripts\\shot_nf2_probe.bmp");
            reinterpret_cast<void(__thiscall*)(void*)>(0x5FAF10)(reinterpret_cast<void*>(Read<DWORD>(kPlayersByNumber)));
            g_engineProbe = false; g_engineProbeDone = true;
        }
        if (g_garageAfterBust) {
            g_garageAfterBust = false;
            // MW 0x6052B0 requests safehouse entry. U2 adaptation: event7 enters native
            // pause through0x60B3A0 ->0x603630(6) ->0x606730, then invoke Quit-to-Crib.
            g_nf2GarageStage = 1;
            Log("NF2: bust flow complete; requesting native pause substate before garage");
            reinterpret_cast<void(__thiscall*)(void*, int)>(0x5F4230)(Read<void*>(0x8900D8), 0);
            return;
        }
        if (Read<int>(kRaceType) != 0) g_engineCut = false; // non-career mode has no garage transition
    }
    if (!logic) return;  // mod switched off: keep the debug overlay alive only

    if (KeyPressed(g_cfg.keyForcePursuit) && DebugGuard("F8 (FORCED)")) {
        if (GetAsyncKeyState(VK_CONTROL) & 0x8000) {  // Ctrl+F8: lower the heat a level
            pursuit::SetHeat(g_heat - 1);
            char buf[32]; sprintf_s(buf, "HEAT LEVEL %d", g_heat);
            Small(buf, RGBA(255, 255, 255));
            DebugResult("F8 HEAT (FORCED)", "HEAT LOWERED");
        } else if (g_mode == Mode::Idle) DebugDispatch(DB_FORCE_START);
        else { pursuit::SetHeat(g_heat + 1); DebugResult("F8 HEAT (FORCED)", "HEAT RAISED"); }
    }

    if (g_startPending) return;   // F8 may have started the camera in this same iteration
    g_stage = "breakers";
    UpdateBreakers(dt);   // NF11: a knocked-out support posts its zone before the cop manager applies zones
    pursuit::MomentAiDrive(dt);    // L32: MW's AI on the player's car during a breaker moment
    g_stage = "cop manager";
    UpdateCopManager(dt);
    g_stage = g_mode == Mode::Idle ? "idle" : "pursuit";
    if (g_mode == Mode::Idle) UpdateIdle();
    else if (!g_allowedHere && !g_forced) { ReleaseAll(); g_mode = Mode::Idle; }  // a race started mid-pursuit
    else UpdatePursuit(dt);
    pursuit::TestRoadblockCooldown();
    pursuit::TestRhinoCall();
    if (g_test.active && g_test.requestCooldown && g_mode == Mode::Cooldown) {
        g_test.requestCooldown = false;
        DebugResult("COOLDOWN REQUEST", "SEARCH STATE OBSERVED; SEE AUDIT FOR ANY FORCED CONTROLS USED");
    }
}

// ---- HUD -----------------------------------------------------------------------------------
void FmtTime(char* buf, size_t n, float secs) { sprintf_s(buf, n, "%02d:%02d", int(secs) / 60, int(secs) % 60); }

void FmtMoney(char* buf, size_t n, long long v) {
    char tmp[32];
    sprintf_s(tmp, "%lld", v < 0 ? -v : v);
    std::string s = tmp, out;
    for (size_t i = 0; i < s.size(); ++i) {
        if (i && (s.size() - i) % 3 == 0) out += ',';
        out += s[i];
    }
    sprintf_s(buf, n, "%s%s", v < 0 ? "-" : "", out.c_str());
}

void DrawHeat(float x, float y, float s, int heat) {
    Text(x, y, 2.0f * s, RGBA(255, 255, 255), LEFT, "HEAT");
    float bx = x + 56 * s;
    for (int i = 1; i <= g_cfg.maxHeat; ++i) {
        bool on = i <= heat;
        DWORD c = on ? (i >= 5 ? RGBA(255, 40, 40) : i >= 3 ? RGBA(255, 130, 30) : RGBA(255, 210, 60)) : RGBA(255, 255, 255, 50);
        Rect(bx + (i - 1) * 19 * s, y - 1 * s, 15 * s, 16 * s, c);
    }
}

// Units drawn onto U2's own minimap (bottom left). Its transform was measured by projecting U2's road
// network onto the map: heading-up, 0.2366 px per metre per 1000 px of screen height, centred on the
// player's arrow. Scale in units of the screen height (ini [HUD] MinimapScale); centre and radius where U2's HUD
// layout puts its minimap (u2hud: widescreen fix offsets, any resolution).
void DrawMinimap(float s) {
    const float H_ = Height();
    float cx = u2hud::X(u2hud::kMinimapX, u2hud::MINIMAP), cy = u2hud::Y(u2hud::kMinimapY, u2hud::MINIMAP), r = u2hud::kMinimapR * u2hud::ScaleY();
    float scale = g_cfg.minimapScale * H_;
    Vec3 f = g_heading;
    if (g_playerCar) {   // the map turns with the car's body, not its direction of travel
        float fx = ReadAt<float>(g_playerCar, 0x90), fy = ReadAt<float>(g_playerCar, 0x94);
        float m = sqrtf(fx * fx + fy * fy);
        if (m > 0.5f) f = {fx / m, fy / m, 0};
    }
    Vec3 right = {f.y, -f.x, 0};
    if (g_cfg.radarFlipX) right = right * -1.0f;
    const bool hot = g_mode != Mode::Idle;
    float pin = r - 5 * s;
    // NF4: MW Minimap::UpdateCopElements (nfsmw FeMinimap.cpp:368, MinimapShowNonPursuitCops off). Units only while the
    // player is in a pursuit that isn't bailed (cooldown included); MW walks the active AI cops (VEHICLE_AICOPS) and gives
    // each non-chopper an icon slot (8, MMICON_COPCAR_0..7) whether drawn or not; an icon is drawn only for a unit that
    // came within the engagement radius (IPursuitAI mWithinEngagementRadius, AIPursuit::Update :1822; the mod's
    // Cop::engaged). Colour: a unit still in the pursuit (GetInPursuit) blinks on a 9-update cycle, 0xFF0000FF blue
    // for 3, 0xFFCCCCCC, 0xFFA00000 red for 3, 0xFFCCCCCC for 2; out of the pursuit (destroyed: AIActionTooDamaged
    // EndPursuit; ordered off: RemoveVehicle -> EndPursuit) it stays 0xFFCCCCCC grey while the car is active. Patrols,
    // roadblock cars and traffic have no icon (patrols / roadblock cars were never engaged; roadblocks have their own icon).
    // mCopFlashCounter (PC Minimap+0xC0, stepped at 0x579E0C in UpdateCopElements 0x579E00, called by Minimap::Update
    // 0x59DB50 = vt+4 from FEngHud::Update). B76: MW runs the HUD on LocalPlayer's task AddTask("WorldUpdate", 1.0,
    // TASK_FRAME_VARIABLE) (nfsmw LocalPlayer.cpp:64): SimTask::Run (Simulation.cpp:361) runs such a task only inside a
    // sim tick (1/60 s, SimSystem::UpdateFrame) that saw a new render frame, so the counter steps at most 60 times a
    // second and at most once per drawn frame. U2 adaptation: the 1/60 s tick is kept with real time here (the draw
    // has no MW sim tick; simtick.h); the backlog is capped at one tick, as MW's render-frame gate drops the rest.
    static int copFlash = -1;
    static SimTick s_hudTick;
    static int s_flashSteps = 0, s_drawn = 0;   // (log: blink steps and drawn frames since the last NF4 line)
    ++s_drawn;
    if (s_hudTick.Step(60.0)) {
        if (copFlash++ > 7) copFlash = 0;
        ++s_flashSteps;
    }
    const DWORD inPursuitCol = copFlash < 3 ? RGBA(0, 0, 255) : (copFlash >= 4 && copFlash < 7) ? RGBA(160, 0, 0) : RGBA(204, 204, 204);
    const DWORD outCol = RGBA(204, 204, 204);
    struct Mark { const CarInfo* c; bool inPursuit; bool rollingBlock; };
    Mark marks[8]; int nMarks = 0;
    if (g_mode != Mode::Idle) {
        int artIter = 0, supportDrawn = 0;
        for (auto& c : g_cars) {
            if (!c.inWorld || !(c.cop || c.patrol || c.copModel)) continue;   // an active AI cop vehicle
            if (artIter > 7) break;
            ++artIter;
            size_t k;
            bool engaged = false, inPursuit = false, rb = false;
            if (FindCopIndex(c.car, &k)) {
                engaged = g_cops[k].engaged; inPursuit = true;
                rb = g_cops[k].inFormation && g_formation == F_ROLLING_BLOCK;
            } else {
                for (const auto& fc : g_fleeingCops) if (fc.car == c.car) engaged = fc.engaged;
                for (const auto& w : g_wrecks) if (w.car == c.car) engaged = w.engaged;
            }
            if (engaged) marks[nMarks++] = {&c, inPursuit, rb};
            supportDrawn += engaged && inPursuit && g_cops[k].support;
        }
        static double logAt = 0;
        if (g_now - logAt > 5.0) {
            logAt = g_now;
            int grey = 0;
            for (int m = 0; m < nMarks; ++m) grey += !marks[m].inPursuit;
            Log("NF4 minimap: %d cop slots, %d icons (%d in pursuit, %d grey, %d support), units %d, wrecks %d, patrols %d; B76 blink %d steps in %d drawn frames",
                artIter, nMarks, nMarks - grey, grey, supportDrawn, int(g_cops.size()), int(g_wrecks.size()), int(g_patrols.size()), s_flashSteps, s_drawn);
            s_flashSteps = s_drawn = 0;
        }
    }
    // MW UpdateElementArt (FeMinimap.cpp:313): an icon past the map radius (0.06 map units) is put on the rim and fades
    // from 0.125 to 0.23 map units (alpha 1 - (d - 0.125) * 9.523809; mSpeedZoomScale is always 1). U2 adaptation: as
    // multiples of the rim radius (U2's map scale differs), so the fade starts at 2.08 and ends at 3.83 rim radii.
    auto rimAlpha = [&](float len) {
        const float d = len / pin * 0.06f;
        if (d > 0.23f) return 0.0f;
        return d > 0.125f ? 1.0f - (d - 0.125f) * 9.523809f : 1.0f;
    };
    // MW's own minimap art when its HUD is on: the cop icon and the line-of-sight cone texture
    int copTex = MwHud() ? mwfe::TextureId("Minimap_Icon_Car") : 0, coneTex = 0;
    if (g_cfg.minimapTraffic) {   // debug option: civilian traffic as grey dots (MW's minimap has none)
        for (auto& c : g_cars) {
            if (!c.inWorld || c.cop || c.patrol || c.copModel) continue;
            Vec3 rel = c.pos - g_playerPos;
            float px = Dot2D(rel, right) * scale, py = -Dot2D(rel, f) * scale;
            if (px * px + py * py > pin * pin) continue;
            Disc(cx + px, cy + py, 2.2f * s, RGBA(220, 220, 220, 150), 8);
        }
    }
    for (int pass = 0; pass < 2; ++pass) {          // cones first, blips on top
        for (int m = 0; m < nMarks; ++m) {
            const CarInfo& c = *marks[m].c;
            Vec3 rel = c.pos - g_playerPos;
            float px = Dot2D(rel, right) * scale, py = -Dot2D(rel, f) * scale;
            float len = sqrtf(px * px + py * py);
            const float alpha = len > pin ? rimAlpha(len) : 1.0f;
            if (alpha <= 0.0f) continue;
            if (len > pin) { px *= pin / len; py *= pin / len; }
            const DWORD col = WithAlpha(marks[m].inPursuit ? inPursuitCol : outCol, alpha);
            if (pass == 0) {
                if (MwHud()) continue;   // no sight cones with MW's HUD
                if (len > pin || !marks[m].inPursuit) continue;
                // MW's radar shows each unit's view: a cone along its heading, as long as its line of sight.
                float hx = Dot2D(c.heading, right), hy = -Dot2D(c.heading, f);
                float cone = std::min(H().frontLOS * scale, r * 0.45f);
                DWORD coneCol = WithAlpha(col, 70.0f / 255.0f);
                if (coneTex) {   // MW's cone: apex at the unit, opening along its heading
                    float ax = cx + px, ay = cy + py, w = cone * 0.9f;
                    float qx[4] = {ax + hx * cone - hy * w, ax + hx * cone + hy * w, ax + hy * w * 0.05f, ax - hy * w * 0.05f};
                    float qy[4] = {ay + hy * cone + hx * w, ay + hy * cone - hx * w, ay - hx * w * 0.05f, ay + hx * w * 0.05f};
                    QuadUV uv[4] = {{0, 0}, {1, 0}, {1, 1}, {0, 1}};
                    TexQuad(coneTex, qx, qy, uv, WithAlpha(coneCol, 0.9f));
                    continue;
                }
                Tri(cx + px, cy + py, cx + px + (hx * 0.9f - hy * 0.45f) * cone, cy + py + (hy * 0.9f + hx * 0.45f) * cone,
                    cx + px + (hx * 0.9f + hy * 0.45f) * cone, cy + py + (hy * 0.9f - hx * 0.45f) * cone, coneCol);
                continue;
            }
            if (copTex) {   // MW's minimap arrow (MMICON_COPCAR) along the unit's heading
                float h2 = 8.0f * s;
                float ux = Dot2D(c.heading, right), uy = -Dot2D(c.heading, f);   // screen "up" of the icon = heading
                float ox = cx + px, oy = cy + py;
                float qx[4] = {ox + (ux - (-uy)) * h2 * -1.0f, ox + (ux + (-uy)) * h2, ox - (ux - (-uy)) * h2, ox - (ux + (-uy)) * h2};
                float qy[4] = {oy + (uy - ux) * h2 * -1.0f, oy + (uy + ux) * h2, oy - (uy - ux) * h2, oy - (uy + ux) * h2};
                // corners: top-left = centre + heading*h - side*h, top-right = + heading + side, etc. (side = (-uy, ux))
                float sx_ = -uy, sy_ = ux;
                qx[0] = ox + ux * h2 - sx_ * h2; qy[0] = oy + uy * h2 - sy_ * h2;
                qx[1] = ox + ux * h2 + sx_ * h2; qy[1] = oy + uy * h2 + sy_ * h2;
                qx[2] = ox - ux * h2 + sx_ * h2; qy[2] = oy - uy * h2 + sy_ * h2;
                qx[3] = ox - ux * h2 - sx_ * h2; qy[3] = oy - uy * h2 - sy_ * h2;
                QuadUV uv[4] = {{0, 0}, {1, 0}, {1, 1}, {0, 1}};
                TexQuad(copTex, qx, qy, uv, col);
                continue;
            }
            Disc(cx + px, cy + py, 5.5f * s, WithAlpha(RGBA(0, 0, 0, 200), alpha), 12);   // the mod's own marks (no MW HUD)
            if (marks[m].rollingBlock) Rect(cx + px - 4 * s, cy + py - 4 * s, 8 * s, 8 * s, col);
            else Disc(cx + px, cy + py, 4.2f * s, col, 12);
        }
    }
    // NF6: MW's roadblock icon (MMICON_ROADBLOCK_%d, 0x531350): every roadblock of the cop manager's list (0x92FD5C)
    // at its position (IRoadBlock vt+0x38), turned to its forward (vt+0x3C), as icon type 0x20 of 0x52F500, which
    // 0x51F940 gives texture MINIMAP_ICON_ROADBLOCK (0x123F07E2) and colour 0xFFFFED00. Size: WorldMapMain.fng draws
    // MMICON_ROADBLOCK 24 x 24 against MMICON_COPCAR 20 x 20, so 24/20 of the cop arrow here.
    // Roadblock icon is from MW world map, not the minimap (user, 2026-10-31: keep it on the minimap).
    // U2 adaptation: MW draws it only on its pause World Map (WorldMapMain.fng; HUD_SingleRace.fng's minimap has no
    // roadblock icon); the mod has no MW world map, so it goes on the minimap, inside the ring only.
    if (int rbTex = MwHud() ? mwfe::TextureId("MINIMAP_ICON_ROADBLOCK") : 0) {
        const float h2 = 8.0f * s * 24.0f / 20.0f;
        for (const auto& rb : g_roadblocks) {
            Vec3 rel = rb.pos - g_playerPos;
            float px = Dot2D(rel, right) * scale, py = -Dot2D(rel, f) * scale;
            if (sqrtf(px * px + py * py) > pin) continue;
            float ux = Dot2D(rb.fwd, right), uy = -Dot2D(rb.fwd, f);
            const float ul = sqrtf(ux * ux + uy * uy);
            if (ul < 1e-4f) continue;
            ux /= ul; uy /= ul;
            const float ox = cx + px, oy = cy + py, sx_ = -uy, sy_ = ux;
            float qx[4] = {ox + ux * h2 - sx_ * h2, ox + ux * h2 + sx_ * h2, ox - ux * h2 + sx_ * h2, ox - ux * h2 - sx_ * h2};
            float qy[4] = {oy + uy * h2 - sy_ * h2, oy + uy * h2 + sy_ * h2, oy - uy * h2 + sy_ * h2, oy - uy * h2 - sy_ * h2};
            QuadUV uv[4] = {{0, 0}, {1, 0}, {1, 1}, {0, 1}};
            TexQuad(rbTex, qx, qy, uv, RGBA(255, 237, 0));
        }
    }
    // NF11: MW's pursuit breaker icon. MW shows GIcon kType_PursuitBreaker (12, texture Minimap_Icon_Pursuit_Breaker)
    // on its pause World Map while the player is in a pursuit (WorldMap::SetupPursuit -> AddIcons, unrotated: icon
    // rotation 0) and hides a fallen breaker's icon (GManager::HidePursuitBreakerIcon) until the world resets it.
    // U2 adaptation as for the roadblock icon (user request 2026-10-31): on the minimap, in pursuit / cooldown, inside
    // the ring. WorldMapMain.fng's PURSUIT_BREAKER_0: colour 255,121,95,255, 16 x 16 against MMICON_COPCAR_0's 20 x 20
    // (read with -fngprobe 2026-10-31). Spots without a model can't fall, so they get no icon.
    if (int bkTex = MwHud() && g_mode != Mode::Idle ? mwfe::TextureId("MINIMAP_ICON_PURSUIT_BREAKER") : 0) {
        const float h2 = 8.0f * s * 16.0f / 20.0f;
        const auto& spots = BreakerSpots();
        for (size_t i = 0; i < spots.size(); ++i) {
            if (i < g_breakerState.size() && g_breakerState[i].state != 0) continue;   // fallen: icon hidden
            if (!SpotModel(spots[i])) continue;
            Vec3 rel = spots[i].pos - g_playerPos;
            float px = Dot2D(rel, right) * scale, py = -Dot2D(rel, f) * scale;
            if (sqrtf(px * px + py * py) > pin) continue;
            const float ox = cx + px, oy = cy + py;
            float qx[4] = {ox - h2, ox + h2, ox + h2, ox - h2}, qy[4] = {oy - h2, oy - h2, oy + h2, oy + h2};
            QuadUV uv[4] = {{0, 0}, {1, 0}, {1, 1}, {0, 1}};
            TexQuad(bkTex, qx, qy, uv, RGBA(255, 121, 95));
        }
    }
    // NF13: MW's hiding spot icon (GIcon kType_HidingSpot 11, texture Minimap_Icon_Hiding_Spot, InGameB.bun). U2
    // adaptation as for the breaker icon: on the minimap, in cooldown only (user, live10: as MW), inside the ring, unrotated, the
    // breaker icon's size; WorldMapMain.fng HIDING_SPOT_0: colour 200,235,255,200, 16 x 16 like PURSUIT_BREAKER_0
    // (-fngprobe 2026-11-01).
    if (int hsTex = MwHud() && g_mode == Mode::Cooldown ? mwfe::TextureId("MINIMAP_ICON_HIDING_SPOT") : 0) {
        const float h2 = 8.0f * s * 16.0f / 20.0f;
        for (const HidingSpot& z : HidingSpots()) {
            Vec3 rel = z.pos - g_playerPos;
            float px = Dot2D(rel, right) * scale, py = -Dot2D(rel, f) * scale;
            if (sqrtf(px * px + py * py) > pin) continue;
            const float ox = cx + px, oy = cy + py;
            float qx[4] = {ox - h2, ox + h2, ox + h2, ox - h2}, qy[4] = {oy - h2, oy - h2, oy + h2, oy + h2};
            QuadUV uv[4] = {{0, 0}, {1, 0}, {1, 1}, {0, 1}};
            TexQuad(hsTex, qx, qy, uv, RGBA(200, 235, 255, 200));
        }
    }
    // Heat meter in the corner the old radar used (MW's own meter wraps the minimap when its HUD is on).
    if (!hot && !(g_cfg.mwHud && mwhud::Ready())) DrawHeat(Width() - 190 * s, 40 * s, s * 0.8f, g_heat);
}

void DrawPursuitBoard(float s) {
    float w = 400 * s, h = 112 * s;
    float x = (Width() - w) * 0.5f, y = 16 * s;
    Rect(x, y, w, h, RGBA(0, 0, 0, 160));
    Frame(x, y, w, h, 1.5f * s, g_mode == Mode::Cooldown ? RGBA(90, 160, 255, 200) : RGBA(255, 60, 60, 200));
    DrawHeat(x + 12 * s, y + 10 * s, s, g_heat);
    char t[16];
    FmtTime(t, sizeof(t), g_pursuitTime);
    Text(x + w - 12 * s, y + 10 * s, 2.0f * s, RGBA(255, 255, 255), RIGHT, t);

    // MW's meter: BUSTED fills red to the left, EVADE fills green to the right; cooldown is blue.
    float bx = x + 70 * s, bw = w - 140 * s, by = y + 36 * s, bh = 14 * s, half = bw * 0.5f;
    Text(x + 12 * s, by + 1 * s, 1.6f * s, RGBA(255, 80, 80), LEFT, "BUSTED");
    Text(x + w - 12 * s, by + 1 * s, 1.6f * s, RGBA(90, 255, 120), RIGHT, "EVADE");
    Rect(bx, by, bw, bh, RGBA(255, 255, 255, 40));
    if (g_mode == Mode::Cooldown) {
        Rect(bx, by, bw * Clamp(g_cooldownLeft / g_cooldownTotal, 0.0f, 1.0f), bh, RGBA(60, 140, 255, 230));
    } else {
        float b = g_bustTimer / kBustTime, e = g_loseSight / kLoseSightTime;
        if (b > 0) Rect(bx + half - half * b, by, half * b, bh, RGBA(255, 40, 40, 230));
        if (e > 0) Rect(bx + half, by, half * e, bh, RGBA(60, 230, 100, 230));
        Rect(bx + half - 1 * s, by - 2 * s, 2 * s, bh + 4 * s, RGBA(255, 255, 255, 200));
    }

    char bounty[32], cts[32];
    FmtMoney(bounty, sizeof(bounty), g_stats.bounty);
    FmtMoney(cts, sizeof(cts), CostToState());
    Textf(x + 12 * s, y + 62 * s, 1.6f * s, RGBA(220, 220, 220), LEFT, "COPS IN PURSUIT %d", int(g_cops.size()));
    Textf(x + w - 12 * s, y + 62 * s, 1.6f * s, RGBA(220, 220, 220), RIGHT, "COPS AVAILABLE %d", CopsAvailable());
    Textf(x + 12 * s, y + 82 * s, 1.6f * s, RGBA(255, 220, 120), LEFT, "BOUNTY %s", bounty);
    Textf(x + w - 12 * s, y + 82 * s, 1.6f * s, RGBA(255, 160, 120), RIGHT, "COST TO STATE $%s", cts);
    if (g_mode == Mode::Cooldown && fmod(g_now * 2.0, 1.0) < 0.6)
        Text(Width() * 0.5f, y + h + 8 * s, 2.2f * s, RGBA(90, 160, 255), CENTER, "COOLDOWN");
    else if (g_formation != F_NONE && g_formation < 8)
        Text(Width() * 0.5f, y + h + 8 * s, 1.8f * s, RGBA(255, 120, 120), CENTER, kFormationNames[g_formation]);
}

void DrawMessages(float s) {
    if (g_now < g_center.until) {
        float a = Clamp(float(g_center.until - g_now) / 0.6f, 0.0f, 1.0f);
        Text(Width() * 0.5f, Height() * 0.30f, 6.0f * s, WithAlpha(g_center.color, a), CENTER, g_center.text.c_str());
    }
    if (g_now < g_small.until) {
        float a = Clamp(float(g_small.until - g_now) / 0.5f, 0.0f, 1.0f);
        Text(Width() * 0.5f, Height() * 0.30f + 56 * s, 2.4f * s, WithAlpha(g_small.color, a), CENTER, g_small.text.c_str());
    }
    if (g_now < g_radio.until && !(MwHud() && mwhud::ShowingResults())) {
        float a = Clamp(float(g_radio.until - g_now) / 0.6f, 0.0f, 1.0f);
        float tw = TextWidth(g_radio.text.c_str(), 1.7f * s);
        float y = MwHud() ? Height() * 0.70f : Height() - 150 * s;   // above MW's pursuit board
        Rect(Width() * 0.5f - tw * 0.5f - 10 * s, y - 7 * s, tw + 20 * s, 28 * s, RGBA(0, 0, 0, int(140 * a)));
        Text(Width() * 0.5f, y, 1.7f * s, WithAlpha(g_radio.color, a), CENTER, g_radio.text.c_str());
    }
}

void DrawSummary(float s) {
    if (!g_summary.show || g_now > g_summary.until) return;
    const Stats& st = g_summary.s;
    int ninf = 0;
    for (bool b : st.infraction) ninf += b;
    float w = 440 * s, h = 290 * s + 16 * s * float(ninf);
    float x = (Width() - w) * 0.5f, y = Height() * 0.38f;
    Rect(x, y, w, h, RGBA(0, 0, 0, 175));
    DWORD accent = g_summary.busted ? RGBA(255, 60, 60) : RGBA(80, 255, 120);
    Frame(x, y, w, h, 2 * s, accent);
    Text(x + w * 0.5f, y + 14 * s, 3.0f * s, accent, CENTER, g_summary.busted ? "BUSTED" : "PURSUIT EVADED");
    float ly = y + 50 * s;
    auto row = [&](const char* k, const char* v) {
        Text(x + 20 * s, ly, 1.8f * s, RGBA(200, 200, 200), LEFT, k);
        Text(x + w - 20 * s, ly, 1.8f * s, RGBA(255, 255, 255), RIGHT, v);
        ly += 20 * s;
    };
    char b[48], m[32];
    FmtTime(b, sizeof(b), st.duration); row("PURSUIT LENGTH", b);
    sprintf_s(b, "%d", g_summary.heat); row("HEAT LEVEL", b);
    sprintf_s(b, "%d", st.copsInvolved); row("COPS INVOLVED", b);
    sprintf_s(b, "%d", st.copsRammed); row("COPS RAMMED", b);
    sprintf_s(b, "%d", st.copsDamaged); row("COPS DAMAGED", b);
    sprintf_s(b, "%d", st.copsDestroyed); row("COPS DESTROYED", b);
    FmtMoney(b, sizeof(b), st.bounty); row("BOUNTY", b);
    int cts = 0;
    for (int i = 0; i < mw::INFRACTION_COUNT; ++i) if (st.infraction[i]) cts += mw::kInfractions[i].fine;
    FmtMoney(m, sizeof(m), cts); sprintf_s(b, "$%s", m); row("COST TO STATE", b);
    if (g_summary.fine > 0) { FmtMoney(m, sizeof(m), g_summary.fine); sprintf_s(b, "-$%s", m); row("FINES PAID", b); }
    if (g_summary.fine < 0) { FmtMoney(m, sizeof(m), -g_summary.fine); sprintf_s(b, "$%s", m); row("CASH REWARD", b); }
    if (ninf) {
        Text(x + 20 * s, ly, 1.8f * s, RGBA(255, 190, 80), LEFT, "INFRACTIONS");
        ly += 20 * s;
        for (int i = 0; i < mw::INFRACTION_COUNT; ++i) {
            if (!st.infraction[i]) continue;
            Textf(x + 34 * s, ly, 1.6f * s, RGBA(230, 230, 230), LEFT, "%-28s $%d", mw::kInfractions[i].display, FineOf(i));
            ly += 16 * s;
        }
    }
}

// Debug (F7): a health bar over each unit. Projection = the player view's own view x projection (eViews[1] platform
// info +0x80, kView1PlatInfo; 2026-10-31: the camera's 16-bit FOV +0xC4 used before ignored WidescreenFix's FOV and
// U2's speed FOV changes, so projected marks drifted).
bool ToScreen(const Vec3& w, float* sx, float* sy) {
    __try {
        if (!Read<BYTE>(kView1Active)) return false;
        const float* vp = Read<const float*>(kView1PlatInfo);
        if (!vp) return false;
        vp += 0x80 / 4;   // view x projection (U2's own, so it matches the rendered frame and its FOV)
        const float cw = w.x * vp[3] + w.y * vp[7] + w.z * vp[11] + vp[15];
        if (cw < 1.0f) return false;
        const float cx = w.x * vp[0] + w.y * vp[4] + w.z * vp[8] + vp[12], cy = w.x * vp[1] + w.y * vp[5] + w.z * vp[9] + vp[13];
        *sx = Width() * 0.5f * (1.0f + cx / cw);
        *sy = Height() * 0.5f * (1.0f - cy / cw);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

void DrawCopHealth(float s) {
    for (const auto* list : {&g_cops, &g_fleeingCops})
        for (const auto& c : *list) {
            if (!c.car) continue;
            Vec3 p = CarPos(c.car);   // the body centre (= rigid body +0x20, read live)
            p.z += 1.1f;              // just over the roof: higher points project over the car's front from the chase camera
            float x, y;
            if (!ToScreen(p, &x, &y) || x < 0 || y < 0 || x > Width() || y > Height()) continue;
            const float hp = Clamp(1.0f - c.damage, 0.0f, 1.0f), w = 70 * s, h = 7 * s;
            y -= h;   // the bar's bottom edge on the point
            Rect(x - w * 0.5f - s, y - s, w + 2 * s, h + 2 * s, RGBA(0, 0, 0, 200));
            Rect(x - w * 0.5f, y, w * hp, h, RGBA(int(255 * (1 - hp)), int(255 * hp), 40));
            Textf(x, y - 12 * s, 1.2f * s, RGBA(255, 255, 255), CENTER, "UNIT %d  %.0f%%", c.unit, ceilf(hp * 100));
        }
}

void DrawDebug(float s) {
    DrawCopHealth(s);
    float x = 12 * s, y = Height() * 0.22f, px = 0.9f * s, lh = 8 * s;   // (live 2026-10-27: smaller, it covered the road)
    int rows = 0;
    for (int i = 0; i < kMaxCars; ++i) rows += g_cars[i].car != nullptr;
    Rect(x - 4 * s, y - 4 * s, 390 * s, lh * float(rows + 5) + 8 * s, RGBA(0, 0, 0, 150));
    Textf(x, y, px, RGBA(255, 255, 0), LEFT, "PURSUIT MOD DEBUG  FLOW %d  RACETYPE %d (%s)  SIM %.1f", Read<int>(kGameFlowManager),
          Read<int>(kRaceType), g_allowedHere ? "PURSUITS ON" : "PURSUITS OFF HERE", g_now);
    y += lh;
    Textf(x, y, px, RGBA(255, 255, 0), LEFT, "PLAYER %p  POS %.1f %.1f %.1f  SPEED %.0f KMH  HEAD %.2f %.2f", g_playerCar,
          g_playerPos.x, g_playerPos.y, g_playerPos.z, Kmh(), g_heading.x, g_heading.y);
    y += lh;
    Textf(x, y, px, RGBA(255, 255, 0), LEFT, "MODE %d HEAT %d (%.0f/%.0fS) COPS %d POOL %d BUST %.1f LOS %.1f COOL %.1f FORM %d",
          int(g_mode), g_heat, g_heatFraction * EscalationTime(), EscalationTime(), int(g_cops.size()), CopsAvailable(), g_bustTimer, g_loseSight, g_cooldownLeft, g_formation);
    y += lh * 1.5f;
    Text(x, y, px, RGBA(180, 180, 180), LEFT, "IDX MODEL       CLS DRV GOAL  DIST  KMH  FLAGS");
    y += lh;
    for (int i = 0; i < kMaxCars; ++i) {
        const CarInfo& c = g_cars[i];
        if (!c.car) continue;
        const char* role = "";
        size_t k;
        if (c.cop && FindCopIndex(c.car, &k)) role = UnitState(g_cops[k]);
        Textf(x, y, px, c.cop ? RGBA(255, 90, 90) : c.patrol ? RGBA(120, 170, 255) : RGBA(230, 230, 230), LEFT,
              "%2d  %-11s %3d %3d %4d %6.0f %4.0f  %s%s%s%s %s", i, c.model, c.cls, c.driverType, c.goal, c.inWorld ? c.dist : -1.0f,
              c.speed * 3.6f, c.inWorld ? "W" : "-", c.usable ? "U" : "-", c.patrol ? "P" : "-", (c.inWorld && CanSee(c)) ? "S" : "-", role);
        y += lh;
    }
}

void DrawVision(float s, bool capture) {
    if (!g_active || Read<int>(kGameFlowManager) != 6 || !g_playerCar || g_nf2GarageStage) return;
    const CarInfo& c = g_cars[g_test.visionSlot];
    if (!c.car || !c.inWorld || !(c.cop || c.patrol)) {
        if (capture) Log("DB16 vision: slot=%d unavailable (select a current world cop/patrol)", g_test.visionSlot);
        else Textf(12 * s, Height() * 0.56f, s, RGBA(255, 215, 60), LEFT, "VISION SLOT %d UNAVAILABLE: SELECT WORLD COP/PATROL [LEFT/RIGHT]", g_test.visionSlot);
        return;
    }
    Vec3 a = c.pos, b = g_playerPos, hit{}; a.z += 0.5f; b.z += 0.5f;
    const bool blocked = worldray::Hit(a, b, worldray::CAT_F2, &hit);
    Vec3 solidHit{};
    const bool solidBlocked = worldray::Hit(a, b, kSightCollisionCats, &solidHit);
    const bool plainBlocked = worldray::Hit(a, b, worldray::CAT_PLAIN), f8Blocked = worldray::Hit(a, b, worldray::CAT_F8);
    const bool sees = c.patrol ? MwPatrolCanSee(c) : CanSee(c);
    const char* why = nullptr;
    const bool eligible = c.patrol && MwEngageTest(c, g_mode != Mode::Idle, &why);
    size_t index = 0;
    const Cop* cop = FindCopIndex(c.car, &index) ? &g_cops[index] : nullptr;
    if (capture) {
        Log("DB16 solid occlusion: F2=%d plain=%d F8=%d sight-mask=%d hit=%.2f %.2f %.2f endpoint-error=%.2f",
            int(blocked), int(plainBlocked), int(f8Blocked), int(solidBlocked), solidHit.x, solidHit.y, solidHit.z, solidBlocked ? Len(b - solidHit) : -1);
        Log("DB16 vision: slot=%d car=%p model=%s patrol=%d distance=%.2f raw-F2-blocked=%d actual-test=%d sight-blocking=%d engage=%d reason=%s memory-age=%.2f pursuit-age=%.2f observed-pos-valid=%d observed=%.2f %.2f %.2f AI-road-target-valid=%d target=%.2f %.2f %.2f",
            g_test.visionSlot, c.car, c.model, int(c.patrol), Len(b - a), int(blocked), int(sees), int(g_cfg.sightBlocking), int(eligible), why ? why : "NO ELIGIBLE REASON",
            cop ? cop->unseenFor : -1, g_sinceSeen, int(cop && cop->haveObservedPlayer),
            cop ? cop->observedPlayer.x : 0, cop ? cop->observedPlayer.y : 0, cop ? cop->observedPlayer.z : 0,
            int(g_raceTargetOk), g_raceTarget.x, g_raceTarget.y, g_raceTarget.z);
        return;
    }
    float x = 12 * s, y = Height() * 0.56f, lh = 17 * s;
    const DWORD color = sees ? RGBA(90, 255, 130) : RGBA(255, 150, 80);
    Rect(x - 4 * s, y - 4 * s, 550 * s, 126 * s, RGBA(8, 12, 20, 235));
    Textf(x, y, s, color, LEFT, "VISION SLOT %d %s %s %.1f M", g_test.visionSlot, c.model, c.patrol ? "PATROL" : "PURSUIT", Len(b - a)); y += lh;
    Textf(x, y, s, color, LEFT, "CURRENT TEST %s  RAW F2 RAY %s  BLOCKING %s", sees ? "SEES" : "NO SIGHT", blocked ? "HIT" : "CLEAR", g_cfg.sightBlocking ? "ON" : "OFF"); y += lh;
    Textf(x, y, s, RGBA(255, 255, 255), LEFT, "PATROL ENGAGE %s: %s", eligible ? "YES" : "NO", why ? why : "NO ELIGIBLE REASON"); y += lh;
    Textf(x, y, s, RGBA(255, 255, 255), LEFT, "MEMORY AGE UNIT %.2F / PURSUIT %.2F S (NOT CURRENT SIGHT)", cop ? cop->unseenFor : -1, g_sinceSeen); y += lh;
    if (cop && cop->haveObservedPlayer)
        Textf(x, y, s, RGBA(255, 255, 255), LEFT, "LAST OBSERVED PLAYER %.1F %.1F %.1F (DIAGNOSTIC)", cop->observedPlayer.x, cop->observedPlayer.y, cop->observedPlayer.z);
    else Text(x, y, s, RGBA(255, 255, 255), LEFT, "LAST OBSERVED PLAYER: NO PURSUIT SAMPLE");
    y += lh;
    Textf(x, y, s, RGBA(255, 215, 60), LEFT, "AI ROAD TARGET %s %.1F %.1F; SEPARATE FROM SIGHT", g_raceTargetOk ? "VALID" : "NONE", g_raceTarget.x, g_raceTarget.y); y += lh;
    Textf(x, y, 0.85f * s, RGBA(180, 180, 180), LEFT, "SOLID RAY %s; PLAIN %d / F8 %d; ENDPOINT TOLERANCE APPLIES", solidBlocked ? "HIT" : "CLEAR", int(plainBlocked), int(f8Blocked));
    // Dotted projected segment avoids changing the renderer/camera. Unprojectable endpoints leave the numeric panel.
    const Vec3 end = solidBlocked ? solidHit : b;
    for (int i = 0; i <= 40; ++i) {
        const Vec3 p = a + (end - a) * (i / 40.0f);
        float sx, sy;
        if (ToScreen(p, &sx, &sy) && sx >= 0 && sy >= 0 && sx < Width() && sy < Height())
            Disc(sx, sy, 2 * s, solidBlocked ? RGBA(255, 70, 70) : RGBA(80, 255, 120), 6);
    }
}

// NF11 stage 2 prototype: MW's intact breaker meshes (src/mw_breakermodels.h) drawn at the marked spots in U2's world
// through the overlay's depth-tested world pass. U2 adaptation (no MW scenery in U2): drawn by the mod, untextured,
// one fixed light. View and projection = U2's own for the player view (eViews[1] platform info +0x00 / +0x40,
// kView1PlatInfo), so the depth test matches U2's depth buffer. (Until 2026-10-31 they were rebuilt from the camera's
// FOV, which missed WidescreenFix's FOV: models floated in the user's playtest.)
bool BreakerDrawTest() { static const bool on = bgtest::On() && strstr(GetCommandLineA(), "-dbbreakerdraw"); return on; }
const mw::BreakerModel* BreakerModelFor(int record) {
    for (int i = 0; i < mw::kBreakerModelCount; ++i)
        if (!strcmp(mw::kBreakerModels[i].sequencer, mw::kBreakers[record].sequencer)) return &mw::kBreakerModels[i];
    return nullptr;
}
// MW smackable data of the smackable each script belongs to (attributes.bin smackable whose EventSequencer RefSpec names
// the script: DETACH_FORCE; RESPAWN_TIME is 120 s for all): watertowersupport 2000, scaffolding 2000, woodenscaffolding
// 0, radiotowersupport 1000 (radiotowersupport_seq; also amphitheater_base / largemetalsupport 0), radiotower 1
// (radiotower_seq; also amphitheater 1), greenhouse 150, gazebo 0, hinkleybase 500, bigrollingtorus 0 (donut_seq),
// sailboat -1 (the boat itself never detaches: MW drops it from its script's OnSupportsKnockedOut when its supports
// go). 2026-11-01: the boat stands on MW's six support parts (gen_breakermodels PARTS); their smackable isn't decoded
// (the model -> smackable link isn't in the data), so U2 adaptation: a support goes at any hit (0) and weighs 1000 kg
// (the other supports' MASS), user: the boat couldn't be triggered. donutshoproof / seafoodpatio: their scripts'
// smackables (DETACH_FORCE 0, MASS 2000). heavyconcrete_seq (live11): the slab (heavyconcreteobject, DETACH_FORCE 0,
// MASS 20000) stands on five beach scaffolds; the supports the car hits are those scaffolds (woodenscaffolding,
// DETACH_FORCE 0, MASS 10000, the woodenscaffold_seq smackable).
float BreakerDetachForce(const char* seq) {
    static const bool solidTest = bgtest::On() && strstr(GetCommandLineA(), "-breakersolid");   // hidden test: nothing detaches
    if (solidTest) return 1e9f;
    static const struct { const char* seq; float force; } kForce[] = {
        {"watertowersupport_seq", 2000.0f}, {"scaffoldsupport_seq", 2000.0f}, {"woodenscaffold_seq", 0.0f},
        {"radiotowersupport_seq", 1000.0f}, {"radiotower_seq", 1.0f}, {"greenhouse_seq", 150.0f}, {"gazebo_seq", 0.0f},
        {"hinkleybase_seq", 500.0f}, {"donut_seq", 0.0f}, {"sailboat_seq", 0.0f}, {"donutshoproof_seq", 0.0f},
        {"seafoodpatio_seq", 0.0f}, {"heavyconcrete_seq", 0.0f}};
    for (const auto& f : kForce)
        if (!strcmp(f.seq, seq)) return f.force < 0 ? 1e9f : f.force;
    return 0.0f;
}
// MW smackable MASS (kg) of the same smackables (attributes.bin; rigidbodyspecs OBJ_ELASTICITY 0 for all of them).
float BreakerMass(const char* seq) {
    static const struct { const char* seq; float mass; } kMass[] = {
        {"watertowersupport_seq", 1000.0f}, {"scaffoldsupport_seq", 1000.0f}, {"woodenscaffold_seq", 10000.0f},
        {"radiotowersupport_seq", 20000.0f}, {"radiotower_seq", 1000.0f}, {"greenhouse_seq", 100.0f}, {"gazebo_seq", 2000.0f},
        {"hinkleybase_seq", 100.0f}, {"donut_seq", 10000.0f}, {"sailboat_seq", 1000.0f}, {"donutshoproof_seq", 2000.0f},
        {"seafoodpatio_seq", 2000.0f}, {"heavyconcrete_seq", 10000.0f}};
    for (const auto& m : kMass)
        if (!strcmp(m.seq, seq)) return m.mass;
    return 1000.0f;
}
// B70: the smackable the car actually knocks out. MW's separate support parts (BreakerModel::partSupports, TECHNICAL
// 7.20) are their own smackables: the part's script (tools/mw_pieces.py PART_SCRIPT) -> attributes.bin smackable whose
// EventSequencer it is: GAZEBOSUPPORT_1B_00 gazeboroofsupport_seq = gazeboroofsupport (MASS 100, DETACH_FORCE 7500,
// NO_CAR_EFFECT), XO_DONUTSHOPPOST_MD_00 donutshoproofsupport_seq = woodroofsupport (100, 10000, NO_CAR_EFFECT),
// XO_BEACHSCAFFOLD_1B_00 woodenscaffold_seq = woodenscaffolding (10000, 0; B70 deviation: NO_CAR_EFFECT). Before
// 2026-11-10 the breaker script's own smackable stood in (the gazebo's 2000 kg roof for its posts). Others (sailboat
// supports, seafood patio supports, models without parts): the breaker's smackable (BreakerMass / BreakerDetachForce).
struct StruckSmackable { const char* name; float mass, detach; bool noCar; };
StruckSmackable StruckSupport(const char* seq, bool part) {
    static const struct { const char* seq; StruckSmackable s; } kParts[] = {
        {"gazebo_seq", {"gazeboroofsupport", 100.0f, 7500.0f, true}},
        {"donutshoproof_seq", {"woodroofsupport", 100.0f, 10000.0f, true}},
        {"heavyconcrete_seq", {"woodenscaffolding", 10000.0f, 0.0f, false}}};
    static const struct { const char* seq; const char* smackable; } kOwn[] = {
        {"watertowersupport_seq", "watertowersupport"}, {"scaffoldsupport_seq", "scaffolding"},
        {"woodenscaffold_seq", "woodenscaffolding"}, {"radiotowersupport_seq", "radiotowersupport"},
        {"radiotower_seq", "radiotower"}, {"greenhouse_seq", "greenhouse"}, {"gazebo_seq", "gazebo"},
        {"hinkleybase_seq", "hinkleybase"}, {"donut_seq", "bigrollingtorus"}, {"sailboat_seq", "sailboat"},
        {"donutshoproof_seq", "woodroof"}, {"seafoodpatio_seq", "seafoodpatio"}, {"heavyconcrete_seq", "heavyconcreteobject"}};
    StruckSmackable out{"", BreakerMass(seq), BreakerDetachForce(seq), false};
    if (part)
        for (const auto& p : kParts)
            if (!strcmp(p.seq, seq)) { out = p.s; break; }
    if (!*out.name)
        for (const auto& o : kOwn)
            if (!strcmp(o.seq, seq)) { out.name = o.smackable; break; }
    out.noCar = pieces::NoCarEffect(out.name);
    static const bool solidTest = bgtest::On() && strstr(GetCommandLineA(), "-breakersolid");
    if (solidTest) out.detach = 1e9f;
    return out;
}
constexpr float kBreakerRespawn = 120.0f;

// B58: a car that can knock a support out. MW: the smackable trigger (SmackableTrigger ctor 0x667E70, WTrigger flags
// 0x40143, no player-only bit 0x80) fires for any awake rigid body (RigidBody::GetTriggerFlags 0x40), cops included.
// U2 adaptation: the cars the mod tracks (player, pursuit units, fleeing units, patrols, roadblock cars); U2 traffic is
// not tested.
struct BreakerHitter { void* car; Vec3 pos, vel, heading; float mass; bool player; };

// The car's velocity on the ground plane changed by d (physics body velocity / momentum, as the push-out); z is never
// touched: U2's light cars must not be lifted.
void AddCarVelXY(void* car, const Vec3& d) {
    BYTE* rb = RigidBody(car);
    if (!rb) return;
    float* vel = reinterpret_cast<float*>(rb + kRbVelocity);
    float* mom = reinterpret_cast<float*>(rb + kRbMomentum);
    const float im = *reinterpret_cast<float*>(rb + kRbInvMass);
    vel[0] += d.x; vel[1] += d.y;
    if (im > 1e-6f) { mom[0] = vel[0] / im; mom[1] = vel[1] / im; }
}

// A hitter as the piece code's car: the body's rows (B96: forward, side, up, unit length) when U2's matrix reads sane
pieces::Car PieceCar(const BreakerHitter& h) {
    pieces::Car c{h.car, h.pos, h.vel, h.heading, h.mass, false};   // (L32: no moment scene animates the car)
    if (const BYTE* rb = RigidBody(h.car)) {
        for (int r = 0; r < 3; ++r) {
            const float* m = reinterpret_cast<const float*>(rb + kRbMatrix + 0x10 * r);
            const float l = sqrtf(m[0] * m[0] + m[1] * m[1] + m[2] * m[2]);
            if (!(l > 0.5f && l < 2.0f)) break;
            for (int k = 0; k < 3; ++k) c.R[3 * r + k] = m[k] / l;
            c.haveR = r == 2;
        }
    }
    return c;
}

// NF11 stage 2: the player knocks out a support -> the breaker fires. In MW the support smackable detaches when the hit
// exceeds its DETACH_FORCE and its EventSequencer script (the support's own, e.g. watertowersupport_seq) plays the
// moment: EPlayRaceNIS + EBreakerStopCops + EMomentStrm; the structure then falls on MW's rigid-body physics.
// U2 adaptations (MW's smackable detach test and rigid bodies aren't ported): contact = a car point (centre, 1.9 m ahead /
// behind) within support radius + 0.9 m, for the player and the cop cars (B58); hit = car mass x closing speed (kg m/s)
// against DETACH_FORCE, and a knock-out takes the car's speed into the support inelastically (smackable MASS); the whole
// model then tips over as one rigid rod about its base edge in the hit direction (theta'' = 1.5 g / height x sin theta)
// and lies until RESPAWN_TIME has passed with the player over 100 m away. Slow contacts block the car; the
// fallen model has no collision; the EMomentStrm (PlayBreakerMoment) and the moment NIS (arrest::MomentStart) play.
void UpdateBreakers(float dt) {
    const auto& spots = BreakerSpots();
    if (g_breakerState.size() != spots.size()) g_breakerState.resize(spots.size());
    if (!g_playerCar) return;
    // masses from CarTypeInfo (+0x220, tonnes; the player body's inverse mass reads 1 in U2)
    auto massOf = [](void* car) { const float m = PerfOf(car).mass; return m > 100.0f ? m : 1400.0f; };
    std::vector<BreakerHitter> hitters;
    // L32: MW's EBecomeAICar turns the player's object collisions off for the moment (IRBVehicle::EnableObjectCollisions
    // (false): RBVehicle::CanCollideWith false against every other rigid body, smackables included)
    if (!arrest::MomentAiDriving()) hitters.push_back({g_playerCar, g_playerPos, g_vel, g_heading,
                                                           massOf(g_playerCar) * speedbreaker::CollisionMassScale(), true});   // NF14: MW's collision mass
    auto addCop = [&](void* car) {
        if (!car) return;
        if (const CarInfo* ci = InfoFor(car)) hitters.push_back({car, ci->pos, ci->vel, ci->heading, massOf(car), false});
    };
    for (const auto& c : g_cops) addCop(c.car);
    for (const auto& c : g_fleeingCops) addCop(c.car);
    for (void* car : g_patrols) addCop(car);
    for (const auto& rbk : g_roadblocks) for (void* car : rbk.cars) addCop(car);
    for (size_t i = 0; i < spots.size(); ++i) {
        const BreakerSpot& b = spots[i];
        BreakerState& st = g_breakerState[i];
        const mw::BreakerModel* md = SpotModel(b);
        const mw::BreakerRecord& r = mw::kBreakers[b.record];
        if (!md) continue;
        if (g_bedit.on && int(i) == g_bedit.idx) continue;   // being placed with the debug menu
        if (st.state == 1) {
            const float height = md->hi[2] - md->lo[2];
            st.rate += 1.5f * 9.81f / height * sinf(st.angle) * dt;
            st.angle += st.rate * dt;
            if (st.angle >= 1.5707963f) {
                st.angle = 1.5707963f; st.state = 2; st.downAt = g_now;
                Log("NF11 breaker %d down (%s)", int(i + 1), md->solid);
            }
            continue;
        }
        if (st.state == 2) {
            if (g_now - st.downAt > kBreakerRespawn && Len(b.pos - g_playerPos) > 100) {
                st = BreakerState{};
                pieces::Clear(int(i));
                Log("NF11 breaker %d respawned", int(i + 1));
            }
            continue;
        }
        const float a = b.heading * (3.14159265f / 180.0f), ca = cosf(a), sa = sinf(a);
        // Solids (U2 adaptation, no MW collision mesh in U2): a model whose footprint is under 8 m both ways is one
        // oriented box (the scaffolds); a larger one is its support circles (the tower's legs and centre pole; the tank
        // is above car height). The car = centre and 1.9 m ahead / behind, 0.9 m wide.
        const float fx = md->hi[0] - md->lo[0], fy = md->hi[1] - md->lo[1];
        const bool box = fx < 8.0f && fy < 8.0f && !md->partSupports;   // MW's separate supports: their circles
        const StruckSmackable struck = StruckSupport(r.sequencer, md->partSupports != 0);
        const float need = struck.detach, pieceMass = struck.mass;
        for (BreakerHitter& h : hitters) {
            if (fabsf(h.pos.z - (st.ground ? st.groundZ : b.pos.z + b.lift)) > 4.0f || Len2D(h.pos - b.pos) > 40) continue;
            const Vec3 ahead = h.heading * 1.9f;
            const Vec3 pts[3] = {h.pos, h.pos + ahead, h.pos - ahead};
            float bestPen = 0; Vec3 bestN{}; int bestK = -1;
            bool through = false;   // B116: driving through a support MW gives no box against cars
            for (const Vec3& p : pts) {
                const float dx = p.x - b.pos.x, dy = p.y - b.pos.y;
                if (box) {
                    const float lx = dx * ca + dy * sa, ly = -dx * sa + dy * ca;   // model space
                    const float cx = (md->lo[0] + md->hi[0]) * 0.5f, cy = (md->lo[1] + md->hi[1]) * 0.5f;
                    const float ex = fx * 0.5f + 0.9f, ey = fy * 0.5f + 0.9f, ox = lx - cx, oy = ly - cy;
                    const float px = ex - fabsf(ox), py = ey - fabsf(oy);
                    if (px <= 0 || py <= 0) continue;
                    float nx = 0, ny = 0, pen;
                    if (px < py) { nx = ox < 0 ? -1.0f : 1.0f; pen = px; } else { ny = oy < 0 ? -1.0f : 1.0f; pen = py; }
                    if (pen > bestPen) { bestPen = pen; bestN = Vec3{nx * ca - ny * sa, nx * sa + ny * ca, 0}; bestK = 0; }
                } else {
                    for (int k = 0; k < md->supports; ++k) {
                        if (!pieces::SupportSolid(*md, k)) continue;   // B116
                        const float* sp = md->support[k];
                        const Vec3 c{b.pos.x + sp[0] * ca - sp[1] * sa, b.pos.y + sp[0] * sa + sp[1] * ca, b.pos.z};
                        Vec3 d = p - c; d.z = 0;
                        const float dl = Len2D(d), pen = sp[2] + 0.9f - dl;
                        if (pen <= 0) continue;
                        if (pen > bestPen) { bestPen = pen; bestN = dl > 1e-3f ? d * (1.0f / dl) : Vec3{-h.heading.x, -h.heading.y, 0}; bestK = k; }
                    }
                }
            }
            // B116, named deviation (user 2026-12-28, live85: "The water tower breaker should activate when driving through
            // the centre pole"): in MW's data the pole meets no car (pieces::SupportSolid), so only the legs fire the tower
            // there. Here a car inside the pole's circle knocks it out at its whole speed; it still isn't blocked or slowed.
            if (bestK < 0 && !box && Len2D(h.vel) > 0.5f)
                for (int k = 0; k < md->supports && !through; ++k) {
                    if (pieces::SupportSolid(*md, k)) continue;
                    const float* sp = md->support[k];
                    const Vec3 c{b.pos.x + sp[0] * ca - sp[1] * sa, b.pos.y + sp[0] * sa + sp[1] * ca, b.pos.z};
                    for (const Vec3& p : pts) if (Len2D(p - c) < sp[2] + 0.9f) { through = true; bestK = k; }
                    const Vec3 dir{h.vel.x, h.vel.y, 0};
                    bestN = dir * (-1.0f / Len2D(dir));
                }
            if (bestK < 0) continue;
            const float closing = -Dot(h.vel, bestN);   // speed into the solid
            const float hit = h.mass * (closing > 0 ? closing : 0.0f);
            // B105: MW's support detaches out of the car's own rigid-body contact with it, and that contact also gives the
            // support the car's impulse (ResolveObjectCollision PC 0x488F70) before EBecomeAICar (0x640120) turns the
            // player's object collisions off. A model with pieces therefore waits until the car's box touches one of its
            // pieces in the intact pose (pieces::CarTouches); this frame's pieces::Update then resolves that contact on the
            // spawned pieces. U2 adaptation (named): the support circles above stay the hit / block test.
            const Vec3 spawnAt{b.pos.x, b.pos.y, st.ground ? st.groundZ : b.pos.z};
            const char* touched = nullptr;
            // B116: a car on its way out of the circle that touches no piece isn't in contact: no block (at speed the car's
            // front point passes a thin support's centre within a frame, before its box is found touching)
            if (through) { if (hit < need) continue; touched = struck.name; }
            if (!through && closing <= 0 && md->pieces > 0 && !pieces::CarTouches(*md, spawnAt, b.heading, PieceCar(h), dt)) continue;
            if (!through && hit > 0 && hit >= need && md->pieces > 0 && !pieces::CarTouches(*md, spawnAt, b.heading, PieceCar(h), dt, &touched))
                continue;   // not touching yet: no knock-out and no block this frame
            if (hit > 0 && hit >= need) {   // MW: the support detaches -> its script fires the breaker
                if (h.player) PropertyHit("breaker support");   // B85: a direct hit on an MW smackable (Damage to Property)
                if (h.player) SmackableHitCost(touched, "breaker piece hit");   // P12: its COST_TO_STATE
                Vec3 dir{h.vel.x, h.vel.y, 0};
                const float dl = Len2D(dir);
                st.fallDir = dl > 0.5f ? dir * (1.0f / dl) : Vec3{h.heading.x, h.heading.y, 0};
                st.state = 1; st.angle = 0.02f; st.rate = 0.3f;
                // NF11 1e: MW's script spawns the model's pieces (ESpawnFragment, hide parent) as rigid bodies in the
                // same transition; they replace the intact model's fall (breakerpieces.cpp)
                if (md->pieces > 0) {
                    st.state = 2; st.angle = 0; st.downAt = g_now;
                    pieces::Spawn(int(i), *md, spawnAt, b.heading, box ? -1 : bestK);   // the hit support fires its own explosions
                }
                // B58 contact: MW's detached support is a rigid body of smackable MASS with OBJ_ELASTICITY 0, so the hit
                // is inelastic: the car's speed into the support becomes m / (m + MASS) of itself (U2 adaptation: a
                // linear exchange along the contact normal on the ground plane, no rotation of the piece, no lift).
                // B70: MW RBVehicle::ModifyCollision: with NO_CAR_EFFECT the car is immobile in that collision and keeps
                // its speed.
                // B105: a model with pieces gets MW's own contact response from this frame's pieces::Update (the car's box
                // touches a piece), so the exchange here would apply it twice: the car keeps its speed here.
                const float keep = struck.noCar || md->pieces > 0 ? 1.0f : h.mass / (h.mass + pieceMass);
                AddCarVelXY(h.car, bestN * (closing * (1.0f - keep)));
                Log("NF11 breaker %d hit by %s: %s %s %d, hit %.0f (detach %.0f), speed %.0f km/h, %.0f km/h into it -> %.0f "
                    "(car %.0f kg, %s %.0f kg%s) -> fires (radius %.0f m, %.0f s)",
                    int(i + 1), h.player ? "the player" : "a cop", r.sequencer, box ? "box" : through ? "driven through support" : "support", bestK, hit, need,
                    Len(h.vel) * 3.6f, closing * 3.6f, closing * keep * 3.6f, h.mass, struck.name, pieceMass,
                    struck.noCar ? ", NO_CAR_EFFECT" : "", r.radius, r.duration);
                const Vec3 atHit = h.vel;   // the speed of the hit (the moment's root angle below)
                h.vel = h.vel + bestN * (closing * (1.0f - keep));   // B115: later contacts of the frame meet the new speed
                BreakerStopCops(b.pos, r.radius, r.duration);
                PlayBreakerMoment(r, b.pos);
                // EPlayRaceNIS "Moment" at the spot; not while Speedbreaker is on (user, 2026-10-31: no crash camera
                // during it). B79 (user decision 2026-11-13, live23): only the player's knock-out plays the camera; a
                // cop's still fires the breaker (zone, sound, pieces) without it. MW's instigator rule for the NIS isn't
                // traced (SmackableTrigger fires for any car; the CARP script's conditions aren't decompiled). Until
                // 2026-11-13 a cop's knock-out played it with the player within 120 m (B58 adaptation).
                const float away = Len(b.pos - g_playerPos);
                static const bool noScene = bgtest::On() && strstr(GetCommandLineA(), "-nomomentscene");   // hidden test: as with Speedbreaker on (B70)
                static const bool idleCam = bgtest::On() && strstr(GetCommandLineA(), "-dbidlecam");   // hidden test: the shot without a pursuit too
                if (*r.moment && (speedbreaker::Active() || noScene)) Log("NF11 moment scene %s skipped: Speedbreaker on%s", r.moment, noScene ? " (-nomomentscene)" : "");
                // user 2026-12-28 (live85): the breaker camera only during a pursuit (its cooldown included); without one the
                // breaker falls with its sound and no shot. Whether MW's script asks for a pursuit isn't traced.
                else if (*r.moment && h.player && g_mode == Mode::Idle && !idleCam) Log("NF11 moment scene %s skipped: no pursuit", r.moment);
                else if (*r.moment && !h.player) Log("NF11 moment scene %s skipped: knocked out by a cop %.0f m away (B79)", r.moment, away);
                else if (*r.moment) {
                    // root angle = the knocking car's direction of travel at the hit, not the spot heading (B57, after
                    // camera only / racer AI left the controls dead in live2-live7, user 2026-11-01: back to MW's scene
                    // driving the car; along the spot heading it drove the car off the road in live1). U2 adaptation:
                    // MW's marker angle comes from its map.
                    float travel = Len2D(atHit) > 1.0f ? atan2f(atHit.y, atHit.x) * 57.29578f : b.heading;
                    // and along the road (user 2026-11-01, live8: hits at an angle sent the path off the road): the
                    // nearest U2 road's direction within 30 m, the way along it closer to the travel direction
                    roads::Point rp{};
                    float rdx = 0, rdy = 0;
                    if (roads::Loaded() && roads::NearestRoadPoint(b.pos.x, b.pos.y, b.pos.z, 30.0f, &rp, &rdx, &rdy) < 30.0f &&
                        (rdx || rdy)) {
                        const float tr = travel * 0.017453292f;
                        if (rdx * cosf(tr) + rdy * sinf(tr) < 0) { rdx = -rdx; rdy = -rdy; }
                        const float road = atan2f(rdy, rdx) * 57.29578f;
                        Log("NF11 moment: root along the road %.0f deg (travel %.0f deg)", road, travel);
                        travel = road;
                    }
                    arrest::MomentStart(r.moment, b.pos, travel);
                }
                break;
            }
            // under the detach force: the structure stands, the car is stopped at its surface (pushed out, its speed into
            // the solid removed; MW OBJ_ELASTICITY 0: no bounce)
            if (BYTE* rb = RigidBody(h.car)) {
                float* pos = reinterpret_cast<float*>(rb + 0x20);
                pos[0] += bestN.x * bestPen; pos[1] += bestN.y * bestPen;
                const float* vel = reinterpret_cast<const float*>(rb + kRbVelocity);
                const float vn = vel[0] * bestN.x + vel[1] * bestN.y;
                if (vn < 0) { AddCarVelXY(h.car, bestN * -vn); h.vel = h.vel + bestN * -vn; }   // (h.vel: B115)
                static DWORD lastBlock = 0;
                if (GetTickCount() - lastBlock > 1000) {
                    lastBlock = GetTickCount();
                    Log("NF11 breaker %d blocks %s: %s %d, pen %.2f m, hit %.0f < detach %.0f", int(i + 1),
                        h.player ? "the player" : "a cop", box ? "box" : "support", bestK, bestPen, hit, need);
                }
            }
        }
    }
    // NF11 1d/1e: MW's pieces on MW's rigid-body physics, colliding with the same cars
    // NF6: the roadblock props (sawhorse contacts, spike belts against the player's tyres)
    // -spiketest aid (hidden tests only): once, a spike belt 35 m ahead across the player's way at 15+ m/s, to drive
    // over it (the autotest driver doesn't aim at a roadblock's belts). Not MW behaviour; normal play never does this.
    static bool aidPlaced = false;
    if (SpikeTest() && !aidPlaced && Len(g_vel) > 15.0f && g_mode != Mode::Idle) {
        aidPlaced = true;
        const Vec3 at = g_playerPos + Vec3{g_heading.x, g_heading.y, 0} * 35.0f;
        Vec3 hit{};
        const bool ground = worldray::Hit(at + Vec3{0, 0, 3.0f}, at - Vec3{0, 0, 6.0f}, worldray::CAT_ALL, &hit);
        rbprops::Place(-1, mw::RB_SPIKES, ground ? hit : at, Vec3{g_heading.x, g_heading.y, 0});
        Log("NF6 -spiketest: belt placed 35 m ahead at %.0f %.0f %.1f (%s)", at.x, at.y, ground ? hit.z : at.z, ground ? "ground" : "car height");
    }
    std::vector<rbprops::Hitter> propHitters;
    for (const BreakerHitter& h : hitters) propHitters.push_back({h.car, h.pos, h.vel, h.heading, h.mass, h.player});
    rbprops::Update(dt, propHitters, AddCarVelXY);
    for (size_t i = 0; i < hitters.size(); ++i) hitters[i].vel = propHitters[i].vel;   // B115
    std::vector<pieces::Car> cars;
    for (const BreakerHitter& h : hitters) cars.push_back(PieceCar(h));
    pieces::Update(dt, cars, AddCarVelXY);
}

// NF11: MW's breaker textures, read from the MW install's TRACKS\STREAML2RA.BUN at the offsets the generator found
// (top mip only; DXT1 / DXT3 as MW stores them). Overlay texture ids per mw::kBreakerTextures entry; 0 = not loaded.
std::string g_breakerMwDir;
int g_breakerTex[mw::kBreakerTextureCount] = {};
bool g_breakerTexLoaded = false;

// NF11: the breaker script's EMomentStrm. MW: the event (dtor 0x622860) sends MGamePlayMoment(position, key =
// StringToKey(fAttribStrm)) to "MomentStrm"; SFXObj_MomentStrm::ReceiveMoment: "unpause" takes the key of a world marker
// within 25 m on x and z (g_MomentMappings 0x8F20B0) and returns if there is none; ShouldStreamPlay refuses the same key
// while m_TimeBeforeRetrigger > 0; CommitStreamReq selects aud_moment_strm stream / param (Csis::SoundFX_Select),
// stops the stream channel and queues the stream; CBPlayMomentStream plays it and sets m_TimeBeforeRetrigger = 2 s;
// UpdateParams counts it down by sound time and purges a positioned stream once the closest player car is over 120 m
// from it. U2 adaptations: U2's world has none of MW's moment markers, so an "unpause" breaker stands in one at its own
// spot (user decision 2026-10-31) of the type MW's CAnimCandidateData moment table gives the record's moment scene
// (GetSceneMomentMarkerType: WMAmphitheatre 19 AmphitheatreMoment -> amphitheatre, WMGate 6 -> gate, WMRadioTower 2 /
// WMPoliceGround 15 -> comm_tower_crash, ...); a type with no g_MomentMappings key finds none (MW's no-marker return);
// the stream plays on an owned waveOut handle (cue.h) at the mod's music volume x U2 Master Volume, unpositioned
// (MW's 3D position, VolSlot 9 and DMIX input 5 aren't ported); retrigger counted in U2 simulation seconds; MW's
// strmpriority / CanInterupt checks against another current moment and the NIS-channel busy check aren't ported (the
// mod plays no other MW moment on this channel).
OwnedCue g_breakerStream;
const char* g_breakerStreamKey = nullptr;
Vec3 g_breakerStreamPos{};
double g_breakerRetriggerUntil = 0;

const mw::MomentStream* MomentStreamFor(const char* key) {
    for (int i = 0; i < mw::kMomentStreamCount; ++i)
        if (!strcmp(mw::kMomentStreams[i].key, key)) return &mw::kMomentStreams[i];
    return nullptr;
}

void PlayBreakerMoment(const mw::BreakerRecord& r, const Vec3& pos) {
    if (!*r.strm) { Log("NF11 moment: %s has no EMomentStrm in MW's script (no moment stream)", r.sequencer); return; }
    const char* key = r.strm;
    if (!strcmp(key, "unpause")) {
        int type = -1;
        for (int i = 0; i < mw::kMomentSceneCount; ++i)
            if (!strcmp(mw::kMomentScenes[i].scene, r.moment)) type = mw::kMomentScenes[i].markerType;
        const mw::MomentMarker* mk = nullptr;
        for (int i = 0; i < mw::kMomentMarkerCount && !mk; ++i)
            if (mw::kMomentMarkers[i].type == type) mk = &mw::kMomentMarkers[i];
        if (!mk) {
            Log("NF11 moment: %s #%d \"unpause\": no MW marker type for scene %s (MW returns)", r.sequencer, r.record, r.moment);
            return;
        }
        key = mk->key;
        Log("NF11 moment: %s #%d \"unpause\" -> stand-in marker %s (type %d) -> %s", r.sequencer, r.record, mk->marker, mk->type, key);
    }
    if (g_breakerStreamKey && !strcmp(g_breakerStreamKey, key) && g_now < g_breakerRetriggerUntil) {
        Log("NF11 moment: %s refused (same moment within MW's 2 s retrigger)", key);
        return;
    }
    const mw::MomentStream* ms = MomentStreamFor(key);
    if (!ms || ms->streamBit < 0 || ms->paramBit < 0) { Log("NF11 moment: %s selects no NISAudio stream", key); return; }
    if (g_breakerMwDir.empty()) return;
    g_breakerStream.Stop();
    g_breakerStream.channels = 2;
    uint32_t offset = 0;
    if (!introaudio::LoadMoment(g_breakerMwDir.c_str(), ms->streamBit, ms->paramBit, g_breakerStream.pcm, g_breakerStream.rate, &offset)) {
        Log("NF11 moment: %s (stream bit %d, param bit %d) not decoded", key, ms->streamBit, ms->paramBit);
        return;
    }
    g_breakerStreamKey = ms->key; g_breakerStreamPos = pos; g_breakerRetriggerUntil = g_now + 2.0;
    const bool ok = g_breakerStream.Play(g_cfg.musicVolume);
    Log("NF11 moment: %s NISAudio.big %08X, %u frames at %d Hz, %s", key, offset, unsigned(g_breakerStream.pcm.size() / 2),
        g_breakerStream.rate, ok ? "started" : "waveOut failed");
}

void TickBreakerStream() {
    if (!g_breakerStream.Playing()) return;
    if (g_playerCar && Len(g_breakerStreamPos - g_playerPos) > 120.0f) {   // MW UpdateParams: purge beyond 120 m
        g_breakerStream.Stop();
        Log("NF11 moment: %s purged (player over 120 m away)", g_breakerStreamKey);
        return;
    }
    const HWND hwnd = Read<HWND>(kGameHwnd);
    g_breakerStream.Tick(g_paused || (hwnd && GetForegroundWindow() != hwnd && !bgtest::On()));
}
void LoadBreakerTextures() {
    g_breakerTexLoaded = true;
    if (g_breakerMwDir.empty()) return;
    const std::string path = g_breakerMwDir + "TRACKS\\STREAML2RA.BUN";
    FILE* f = nullptr;
    if (fopen_s(&f, path.c_str(), "rb") || !f) { Log("NF11 textures: cannot open %s", path.c_str()); return; }
    int loaded = 0;
    for (int i = 0; i < mw::kBreakerTextureCount; ++i) {
        const mw::BreakerTexture& t = mw::kBreakerTextures[i];
        const size_t bytes = size_t(std::max(1, t.w / 4)) * std::max(1, t.h / 4) * (t.dxt == 1 ? 8 : 16);
        std::vector<BYTE> data(bytes);
        if (_fseeki64(f, t.offset, SEEK_SET) || fread(data.data(), 1, bytes, f) != bytes) continue;
        g_breakerTex[i] = overlay::CreateTexture(t.w, t.h, t.dxt == 1 ? overlay::TEX_DXT1 : t.dxt == 3 ? overlay::TEX_DXT3 : overlay::TEX_DXT5,
                                                 data.data(), bytes);
        loaded += g_breakerTex[i] != 0;
    }
    fclose(f);
    Log("NF11 textures: %d of %d MW breaker textures loaded from STREAML2RA.BUN", loaded, mw::kBreakerTextureCount);
}

void DrawBreakerModels() {
    const auto& spots = BreakerSpots();   // (none: still the NF6 roadblock props and the pieces)
    // the overlay draws after U2's frontend, so a menu over the world (pause screen, playtest live3) would be covered by
    // the models: none while the game is paused (U2 adaptation; MW draws them as world geometry under its menus).
    // NF17 photo mode holds the world with the same flag but has no menu (U2's pause menu ends it): drawn then
    // (live47: no spike belt in a photo)
    const bool photo = photomode::Active();
    if (Read<int>(kGamePaused) && !photo) return;
    static bool photoLogged = false;
    if (!photo) photoLogged = false;
    else if (!photoLogged) {
        photoLogged = true;
        Log("NF17: world models drawn in photo mode (%d roadblock props, %d breaker spots)", rbprops::Count(), int(spots.size()));
    }
    if (!g_breakerTexLoaded) LoadBreakerTextures();
    float view[16], proj[16];
    __try {
        if (!Read<BYTE>(kView1Active)) return;
        const float* plat = Read<const float*>(kView1PlatInfo);
        if (!plat) return;
        for (int i = 0; i < 16; ++i) { view[i] = plat[i]; proj[i] = plat[16 + i]; }
    } __except (EXCEPTION_EXECUTE_HANDLER) { return; }
    overlay::SetWorldView(view, proj);   // U2's own matrices: same placement and depth as its rendered frame
    Vec3 light{0.4f, -0.5f, 0.75f};
    light = light * (1.0f / Len(light));
    for (size_t i = 0; i < spots.size(); ++i) {
        BreakerSpot b = spots[i];
        if (Len(b.pos - g_playerPos) > 800) continue;
        const mw::BreakerModel* md = SpotModel(b);
        if (!md) continue;
        if (i < g_breakerState.size()) {
            BreakerState& gs = g_breakerState[i];
            // the spot was marked at the car body's height: the model stands on U2's world collision under it (a ray
            // 3 m up to 6 m down, polygons are only loaded near the player, so it's found once within 150 m)
            if (!gs.ground && Len(b.pos - g_playerPos) < 150) {
                Vec3 hit{};
                if (worldray::Hit(b.pos + Vec3{0, 0, 3.0f}, b.pos - Vec3{0, 0, 6.0f}, worldray::CAT_ALL, &hit)) {
                    gs.ground = true; gs.groundZ = hit.z + b.lift;
                    Log("NF11 breaker %d ground %.2f (marked %.2f, lift %.2f)", int(i + 1), hit.z, b.pos.z, b.lift);
                }
            }
            if (gs.ground) b.pos.z = gs.groundZ;
        }
        const BreakerState st = i < g_breakerState.size() ? g_breakerState[i] : BreakerState{};
        if (st.state && md->pieces > 0) continue;   // fired: its MW pieces are drawn instead (hide parent)
        const float a = b.heading * (3.14159265f / 180.0f), ca = cosf(a), sa = sinf(a);
        // falling: rotated about the base edge on the fall side (pivot = centre + fallDir x half the smaller footprint)
        const float ct = cosf(st.angle), stn = sinf(st.angle);
        const float half = std::min(md->hi[0] - md->lo[0], md->hi[1] - md->lo[1]) * 0.5f;
        const Vec3 u = st.fallDir, pivot{b.pos.x + u.x * half, b.pos.y + u.y * half, b.pos.z};
        for (int t = 0; t < md->tris; ++t) {
            float w[3][3];
            for (int k = 0; k < 3; ++k) {
                const float* p = md->xyz + t * 9 + k * 3;
                float x = b.pos.x + p[0] * ca - p[1] * sa, y = b.pos.y + p[0] * sa + p[1] * ca, z = b.pos.z + p[2] - md->lo[2];
                if (st.state) {
                    const float qx = x - pivot.x, qy = y - pivot.y, qz = z - pivot.z;
                    const float along = qx * u.x + qy * u.y, ox = qx - along * u.x, oy = qy - along * u.y;
                    const float a2 = along * ct + qz * stn, z2 = -along * stn + qz * ct;
                    x = pivot.x + ox + u.x * a2; y = pivot.y + oy + u.y * a2; z = pivot.z + z2;
                }
                w[k][0] = x; w[k][1] = y; w[k][2] = z;
            }
            const Vec3 e1{w[1][0] - w[0][0], w[1][1] - w[0][1], w[1][2] - w[0][2]};
            const Vec3 e2{w[2][0] - w[0][0], w[2][1] - w[0][1], w[2][2] - w[0][2]};
            Vec3 n{e1.y * e2.z - e1.z * e2.y, e1.z * e2.x - e1.x * e2.z, e1.x * e2.y - e1.y * e2.x};
            const float nl = Len(n);
            const float sh = 0.35f + 0.65f * (nl > 1e-6f ? fabsf(Dot(n, light)) / nl : 0.5f);
            const int ti = md->tex[t];
            const int tex = ti >= 0 && ti < mw::kBreakerTextureCount ? g_breakerTex[ti] : 0;
            if (!tex) { overlay::WorldTri(w[0], w[1], w[2], RGBA(int(190 * sh), int(178 * sh), int(155 * sh))); continue; }
            // MW's baked vertex light (BGRA, ~0.3 grey = MW's 2x lighting scale) x the fixed light, as the tint
            DWORD col[3];
            for (int k = 0; k < 3; ++k) {
                const DWORD c = md->bgra[t * 3 + k];
                auto ch = [&](int shift) { return std::min(255, int(((c >> shift) & 255) * 2.0f * (0.55f + 0.45f * sh))); };
                col[k] = RGBA(ch(16), ch(8), ch(0), 255);
            }
            overlay::WorldTriTex(tex, w[0], w[1], w[2], md->uv + t * 6, col);
        }
    }
    rbprops::Draw(g_breakerTex);   // NF6 roadblock props
    pieces::Draw(g_breakerTex, view, proj);
}

void DrawTestControls(float s) {
    if (g_sightComparison.at && GetTickCount() - g_sightComparison.at < 5000) {
        const Vec3& p = g_sightComparison.hit; float x, y;
        Text(Width() * 0.5f, Height() * 0.8f, 1.5f * s, RGBA(255, 215, 60), CENTER, "SIGHT COMPARISON: F2 CLEAR / SOLID BLOCKED (RED HIT MARKER)");
        if (ToScreen(p, &x, &y)) Disc(x, y, 8 * s, RGBA(255, 50, 50), 10);
    }
    if (g_test.visionPanel) DrawVision(s);
    if (g_return.panel) {
        float x = 12 * s, y = 28 * s, lh = 16 * s;
        Rect(x - 4 * s, y - 4 * s, 600 * s, 104 * s, RGBA(8, 12, 20, 230));
        Textf(x, y, s, RGBA(255, 215, 60), LEFT, "RETURN MARKERS - PHYSICAL GARAGE %s; NATIVE MARKER", g_garageExit.valid ? g_garageExit.name : "UNAVAILABLE"); y += lh;
        Textf(x, y, s, RGBA(120, 220, 255), LEFT, "GARAGE EXIT %s %.1F %.1F %.1F", g_garageExit.valid ? "YES" : "NONE", g_garageExit.pos.x, g_garageExit.pos.y, g_garageExit.pos.z); y += lh;
        Textf(x, y, s, RGBA(100, 200, 255), LEFT, "BOOKMARK %s %.1F %.1F %.1F", g_return.bookmark ? "YES" : "NONE", g_return.bookmarkPos.x, g_return.bookmarkPos.y, g_return.bookmarkPos.z); y += lh;
        Textf(x, y, s, RGBA(255, 215, 60), LEFT, "REQUEST %s %.1F %.1F %.1F", g_return.requested ? "YES" : "NONE", g_return.requestedPos.x, g_return.requestedPos.y, g_return.requestedPos.z); y += lh;
        Textf(x, y, s, RGBA(100, 255, 150), LEFT, "ACTUAL %s %.1F %.1F %.1F ERROR %.2F M", g_return.actual ? "YES" : "NONE", g_return.actualPos.x, g_return.actualPos.y, g_return.actualPos.z,
            g_return.requested && g_return.actual ? Len(g_return.actualPos - g_return.requestedPos) : -1); y += lh;
        Textf(x, y, 0.9f * s, RGBA(255, 255, 255), LEFT, "PHASE %d CLOCK %.3F -> %.3F; NO TELEPORT SHORTCUT IMPLEMENTED", g_return.phase, g_return.clockBefore, g_return.clockAfter);
        if (g_active && Read<int>(kGameFlowManager) == 6 && !g_nf2GarageStage)
            for (int i = 0; i < 4; ++i) {
                if (!(i == 0 ? g_return.bookmark : i == 1 ? g_return.requested : i == 2 ? g_return.actual : g_garageExit.valid)) continue;
                Vec3 p = i == 0 ? g_return.bookmarkPos : i == 1 ? g_return.requestedPos : i == 2 ? g_return.actualPos : g_garageExit.pos;
                p.z += 1.5f; float sx, sy;
                if (ToScreen(p, &sx, &sy) && sx > 0 && sy > 0 && sx < Width() && sy < Height()) {
                    Disc(sx, sy, 5 * s, i == 0 ? RGBA(100, 200, 255) : i == 1 ? RGBA(255, 215, 60) : RGBA(100, 255, 150));
                    Text(sx, sy - 14 * s, s, RGBA(255, 255, 255), CENTER, i == 0 ? "BOOKMARK" : i == 1 ? "REQUESTED RETURN" : i == 2 ? "ACTUAL SPAWN" : "GARAGE EXIT (NATIVE MARKER)");
                }
            }
    }
    if (g_test.audioPanel) {
        char history[6][256]; const int count = testsession::AudioHistory(history, 6);
        const float x = 12 * s, y = Height() * 0.76f;
        Rect(x - 4 * s, y - 4 * s, Width() - 24 * s, 104 * s, RGBA(8, 12, 20, 235));
        Text(x, y, s, RGBA(255, 215, 60), LEFT, "AUDIO HISTORY - REQUEST / BACKEND STATE; AUDIBILITY UNVERIFIED; F6 EXPORTS LAST48");
        for (int i = 0; i < count; ++i) Text(x, y + (i + 1) * 14 * s, 0.72f * s, RGBA(255, 255, 255), LEFT, history[i]);
    }
    const DWORD amber = RGBA(255, 210, 80), white = RGBA(240, 240, 240), grey = RGBA(150, 160, 170);
    if (testsession::Requested() || g_test.active)
        Text(Width() * 0.5f, 5 * s, 1.1f * s, amber, CENTER,
             g_test.cameraPreview ? "ISOLATED CAMERA PREVIEW - NO PURSUIT START REQUESTED" :
             g_test.preview ? "ISOLATED SCENE PREVIEW - NO BUST / FINES / RESULTS / GARAGE" :
             "DEBUG MODE - CAREER COPY, NOTHING IS SAVED TO YOUR CAREER");
    if (g_test.arrestPanel) {
        const arrest::Status a = arrest::GetStatus();
        float ax = 12 * s, ay = Height() * 0.22f;
        Rect(ax - 4 * s, ay - 4 * s, 440 * s, 112 * s, RGBA(8, 12, 20, 230));
        Textf(ax, ay, 1.1f * s, amber, LEFT, "ARREST STATUS: %s  HEAT %d", a.phase, a.heat); ay += 18 * s;
        Textf(ax, ay, 1.0f * s, white, LEFT, "%s  LOAD %s  STARTED %s", a.scene, a.loadAccepted ? "YES" : "NO", a.playbackStarted ? "YES" : "NO"); ay += 18 * s;
        Textf(ax, ay, 1.0f * s, white, LEFT, "TIME %.2f/%.2f  CAMERA %d  HOLD %d", a.time, a.length, a.cameraMode, int(a.ownsPause)); ay += 18 * s;
        Textf(ax, ay, 0.9f * s, amber, LEFT, "%s", a.reason); ay += 18 * s;
        Textf(ax, ay, 0.9f * s, white, LEFT, "MUSIC %s; ARREST CUE %s; AUDIBILITY UNVERIFIED", music::Playing() ? "ACTIVE" : "IDLE", music::ArrestEndPending() ? "WAITING FOR NIS" : "RELEASED/IDLE"); ay += 18 * s;
        Textf(ax, ay, 0.9f * s, white, LEFT, "FLOW: PREVIEW %d ARREST %d RESULTS %d GARAGE %d", int(g_test.preview), int(g_arrestPending), int(mwhud::ShowingResults()), g_nf2GarageStage);
    }
    if (!g_debug) return;
    // Placed props (authoring aid, within 300 m): breakers yellow with MW's zone radius as a ground ring (the one being
    // placed white), live zones red, hiding spots light blue with their radius (user 2026-11-01).
    {
        auto ring = [s](const Vec3& c, float r, DWORD col) {
            for (int k = 0; k < 32; ++k) {
                const float a = k * (6.2831853f / 32);
                float x, y;
                if (ToScreen(Vec3{c.x + r * cosf(a), c.y + r * sinf(a), c.z + 0.3f}, &x, &y)) Disc(x, y, 2 * s, col, 6);
            }
        };
        const auto& spots = BreakerSpots();
        for (size_t i = 0; i < spots.size(); ++i) {
            const BreakerSpot& b = spots[i];
            if (Len(b.pos - g_playerPos) > 300) continue;
            const mw::BreakerRecord& r = mw::kBreakers[b.record];
            const bool editing = g_bedit.on && int(i) == g_bedit.idx;
            const DWORD col = editing ? RGBA(255, 255, 255) : RGBA(255, 215, 60);
            ring(b.pos, r.radius, col);
            float x, y;
            if (ToScreen(b.pos + Vec3{0, 0, 2.0f}, &x, &y)) {
                Disc(x, y, 6 * s, col, 10);
                Textf(x, y - 16 * s, 1.1f * s, col, CENTER, "%sBREAKER %d  %s #%d  %.0f M", editing ? "PLACING " : "", int(i + 1),
                      r.sequencer, r.record, r.radius);
            }
        }
        for (const auto& z : g_breakerZones) ring(z.pos, z.radius, RGBA(255, 60, 60));
        const auto& hs = HidingSpots();
        for (size_t i = 0; i < hs.size(); ++i) {
            if (Len(hs[i].pos - g_playerPos) > 300) continue;
            const DWORD blue = RGBA(120, 200, 255);
            ring(hs[i].pos, hs[i].radius, blue);
            float x, y;
            if (ToScreen(hs[i].pos + Vec3{0, 0, 2.0f}, &x, &y)) {
                Disc(x, y, 6 * s, blue, 10);
                Textf(x, y - 16 * s, 1.1f * s, blue, CENTER, "HIDING SPOT %d  %.0f M", int(i + 1), hs[i].radius);
            }
        }
    }
    static char keys[6][32] = {};
    if (!keys[0][0]) {
        const int codes[] = {g_cfg.keyTestUp, g_cfg.keyTestDown, g_cfg.keyTestLeft, g_cfg.keyTestRight, g_cfg.keyTestApply, g_cfg.keyIncident};
        for (int i = 0; i < 6; ++i)
            if (!GetKeyNameTextA(MapVirtualKeyA(codes[i], MAPVK_VK_TO_VSC) << 16, keys[i], sizeof(keys[i]))) sprintf_s(keys[i], "VK%d", codes[i]);
    }
    float w = 560 * s, x = Width() - w - 12 * s, y = 40 * s, lh = 19 * s;
    if (g_bedit.on && size_t(g_bedit.idx) < g_breakerSpots.size()) {   // placement mode: only its keys
        const BreakerSpot& b = g_breakerSpots[g_bedit.idx];
        const mw::BreakerRecord& r = mw::kBreakers[b.record];
        Rect(x - 8 * s, y - 10 * s, w + 12 * s, 9 * lh + 12 * s, RGBA(8, 12, 20, 235));
        Text(x, y, 1.5f * s, amber, LEFT, g_bedit.isNew ? "PLACE BREAKER" : "MOVE BREAKER"); y += 25 * s;
        Textf(x, y, 1.0f * s, white, LEFT, "%s #%d   ZONE %.0f M   FACING %.0f DEG", r.sequencer, r.record, r.radius, b.heading); y += lh * 1.4f;
        const char* help[] = {"NUM 8 / NUM 2   MOVE AWAY / TOWARDS THE CAMERA", "NUM 4 / NUM 6   MOVE LEFT / RIGHT",
                              "NUM 7 / NUM 9   ROTATE", "NUM 1 / NUM 3   CHANGE TYPE", "NUM 5           SAVE", "NUM 0           CANCEL"};
        for (const char* h : help) { Text(x, y, 1.0f * s, white, LEFT, h); y += lh; }
        return;
    }
    // row labels: the value between < > changes with left / right
    auto label = [&](int action, char* buf, size_t n) {
        const char* stateNames[] = {"REQUEST NATURAL COOLDOWN", "FORCE COOLDOWN", "FORCE RESUME", "FORCE ESCAPE", "FORCE RESET (NO RESULTS)"};
        const char* garageActions[] = {"BOOKMARK NATIVE RETURN", "GO TO GARAGE", "BACK TO FREE ROAM", "RETURN MARKER PANEL", "BOOKMARK GARAGE EXIT"};
        const char* copActions[] = {"SPAWN", "DISMISS SELECTED", "REPLACE SELECTED"};
        const mw::BreakerRecord& br = mw::kBreakers[g_breakerRecord];
        switch (action) {
            case DB_BREAKER: sprintf_s(buf, n, "BREAKER  < %s >   %d PLACED", kBreakerActions[g_breakerAction], int(BreakerSpots().size())); break;
            case DB_BREAKER_TYPE: {
                const mw::BreakerModel* tm = BreakerModelFor(g_breakerRecord, g_breakerModel);
                const bool shared = tm && tm != BreakerModelFor(g_breakerRecord);   // a second model of the script (tire shop)
                sprintf_s(buf, n, "BREAKER TYPE  < %s #%d%s%s >  ZONE %.0f M", br.sequencer, br.record, shared ? " " : "",
                          shared ? tm->solid : "", br.radius);
                break;
            }
            case DB_HIDING: sprintf_s(buf, n, "HIDING SPOT  < %s >   %d PLACED", g_hidingAction ? "DELETE NEAREST" : "PLACE HERE", int(HidingSpots().size())); break;
            case DB_HIDING_RADIUS: sprintf_s(buf, n, "HIDING SPOT SIZE  < %.0f M >", g_hidingRadius); break;
            case DB_HEAT: sprintf_s(buf, n, "SET HEAT  < %d >   (NOW %d)", g_test.requestedHeat, g_heat); break;
            case DB_LOCK: sprintf_s(buf, n, "HEAT LOCK: %s", g_test.heatLock ? "ON" : "OFF"); break;
            case DB_FORCE_START: sprintf_s(buf, n, "START A PURSUIT NOW"); break;
            case DB_RHINOS:
                sprintf_s(buf, n, "CALL RHINOS   (%s)", !g_support.state ? "NONE" : g_support.leader ? "CROSS IS HERE" :
                          g_support.heavy->strategy != 3 ? "ROADBLOCK RHINOS" : g_support.state == 1 ? "ON THEIR WAY" : "CHARGING");
                break;
            case DB_COOLDOWN: sprintf_s(buf, n, "CHASE STATE  < %s >", stateNames[g_test.stateAction]); break;
            case DB_NATURAL_START: sprintf_s(buf, n, "WAIT FOR A NATURAL START  < %s >", kTriggerNames[g_test.triggerChoice]); break;
            case DB_HOLD_TIMERS: sprintf_s(buf, n, "BUST / SEARCH TIMERS: %s", g_test.holdTimers ? "HELD" : "NORMAL"); break;
            case DB_CAMERA_ONLY: sprintf_s(buf, n, "PREVIEW PURSUIT-START CAMERA"); break;
            case DB_BUST: sprintf_s(buf, n, "BUST ME NOW  (SCENE BELOW)"); break;
            case DB_SCENE: sprintf_s(buf, n, "PREVIEW ARREST SCENE  < %s >", g_test.scene ? arrest::SceneName(g_test.scene) : "BY HEAT"); break;
            case DB_SKIP: sprintf_s(buf, n, "SKIP THE ARREST SCENE"); break;
            case DB_BRAKE: sprintf_s(buf, n, "HOLD BRAKE (LET THE COPS BUST ME)"); break;
            case DB_COAST: sprintf_s(buf, n, "RELEASE BOTH PEDALS"); break;
            case DB_INPUT_RESET: sprintf_s(buf, n, "GIVE ME BACK THE CONTROLS"); break;
            case DB_ARREST_STATUS: sprintf_s(buf, n, "ARREST STATUS PANEL: %s", g_test.arrestPanel ? "ON" : "OFF"); break;
            case DB_COP: sprintf_s(buf, n, "TEST COP  < %s >   %u SPAWNED", copActions[g_test.copAction], unsigned(g_testCops.size())); break;
            case DB_COP_MODEL: sprintf_s(buf, n, "  MODEL  < %s >", kTestCopModels[g_test.copModel]); break;
            case DB_COP_COUNT: sprintf_s(buf, n, "  HOW MANY  < %d >", g_test.copCount); break;
            case DB_COP_DISTANCE: sprintf_s(buf, n, "  DISTANCE  < %d M >", g_test.copDistance); break;
            case DB_COP_SIDE: sprintf_s(buf, n, "  WHERE  < %s >", kTestCopSides[g_test.copSide]); break;
            case DB_VISION: sprintf_s(buf, n, "COP VISION PANEL  < SLOT %d >  (SELECTS A COP)", g_test.visionSlot); break;
            case DB_AUDIO: sprintf_s(buf, n, "PLAY  < %s >", DebugAudioCue()); break;
            case DB_AUDIO_STOP: sprintf_s(buf, n, "STOP SOUND PREVIEWS"); break;
            case DB_AUDIO_HISTORY: sprintf_s(buf, n, "SOUND HISTORY PANEL: %s", g_test.audioPanel ? "ON" : "OFF"); break;
            case DB_GARAGE: sprintf_s(buf, n, "GARAGE  < %s >", garageActions[g_return.action]); break;
            case DB_CAPTURE: sprintf_s(buf, n, "SCREENSHOT + LOG FOR A BUG REPORT  (%s)", keys[5]); break;
            case DB_TABLE: sprintf_s(buf, n, "CAR TABLE: %s", g_test.table ? "ON" : "OFF"); break;
            default: sprintf_s(buf, n, "?"); break;
        }
    };
    const int visible = 15;
    Rect(x - 8 * s, y - 10 * s, w + 12 * s, (visible + 5) * lh + 22 * s, RGBA(8, 12, 20, 235));
    Text(x, y, 1.5f * s, amber, LEFT, "DEBUG MENU"); y += 25 * s;
    Textf(x, y, 0.95f * s, white, LEFT, "%s / %s SELECT    %s / %s CHANGE    %s DO IT    F7 HIDE", keys[0], keys[1], keys[2], keys[3], keys[4]); y += lh;
    Text(x, y, 0.9f * s, g_test.active ? RGBA(120, 220, 120) : amber, LEFT,
         g_test.active ? "CAREER COPY: NOTHING HERE IS SAVED TO YOUR CAREER" : testsession::Reason()); y += lh * 1.3f;
    const int sel = DebugMenuIndex(g_test.row);
    const int first = Clamp(sel - visible / 2, 0, kDebugMenuLen - visible);
    for (int i = first; i < first + visible && i < kDebugMenuLen; ++i) {
        if (kDebugMenu[i] < 0) {
            Text(x, y + 2 * s, 0.9f * s, RGBA(120, 200, 255), LEFT, kDebugSections[-kDebugMenu[i]]);
        } else {
            char buf[160];
            label(kDebugMenu[i], buf, sizeof(buf));
            if (i == sel) Rect(x - 3 * s, y - 3 * s, w - 6 * s, lh, RGBA(50, 65, 85));
            Textf(x + 10 * s, y, 1.0f * s, i == sel ? amber : white, LEFT, "%s %s", i == sel ? ">" : " ", buf);
        }
        y += lh;
    }
    y += 6 * s;
    Text(x, y, 0.95f * s, amber, LEFT, g_test.status);
}

// NF3 MW's radar detector feed (speed.exe 0x6EDE30, run each frame by 0x6F13F0): the nearest unit within 300 m
// (0x8B01C4) and 45 degrees (0x988E74 = pi/4) of the car's forward (rigid body vt+0x34 = U2 body row +0x70) -> type 1,
// distance / 300 (0x8B058C), angle acos(dot) made negative when the unit lies on the negative side of vt+0x38 (row
// +0x80). MW walks its AI cop vehicles (not helicopters, active, not destroyed, vt+0x7C clear); here the units and
// patrols in the world that aren't wrecks. MW's speed traps (type 2, its trigger list) don't exist in U2.
void RadarDetector(mwhud::State& st) {
    // 0x6F2136-0x6F2170: on = the player's pursuit (IVehicleAI vt+0xA0) without AIPursuit +0x131 (not mapped: clear);
    // search = IPursuit vt+0x114 (+0x260) == 2
    st.radarOn = g_mode != Mode::Idle;
    st.radarSearch = st.radarOn && g_eng.state == 2;
    const BYTE* body = g_playerCar ? ReadAt<const BYTE*>(g_playerCar, kCarBody) : nullptr;
    if (!body) return;
    const float* fr = reinterpret_cast<const float*>(body + 0x70);
    const float* sr = reinterpret_cast<const float*>(body + 0x80);
    float fl = sqrtf(fr[0] * fr[0] + fr[1] * fr[1] + fr[2] * fr[2]);
    if (fl < 1e-4f) return;
    const Vec3 f = {fr[0] / fl, fr[1] / fl, fr[2] / fl};
    const float cone = cosf(0.785398185f * 1.0f);
    float best = 310.0f, bestDot = 1.0f;   // 0x439B0000
    Vec3 bestDir{};
    int type = 0;
    for (auto& c : g_cars) {
        if (!c.inWorld || !(c.cop || c.patrol) || IsWreck(c.car)) continue;
        Vec3 d = c.pos - g_playerPos;
        const float len = sqrtf(d.x * d.x + d.y * d.y + d.z * d.z);
        if (len > 300.0f || len < 1e-4f) continue;
        d = d * (1.0f / len);
        const float dot = d.x * f.x + d.y * f.y + d.z * f.z;
        if (dot < cone || len >= best) continue;
        type = 1; best = len; bestDot = dot; bestDir = d;
    }
    if (!type) return;
    float angle = acosf(Clamp(bestDot, -1.0f, 1.0f)) * 1.0f;
    if (sr[0] * bestDir.x + sr[1] * bestDir.y + sr[2] * bestDir.z < 0.0f) angle = -angle;
    st.radarType = type;
    st.radarDist = Clamp(best * 0.00333333341f, 0.0f, 1.0f);
    st.radarAngle = angle;
    static DWORD lastLog = 0;
    if (GetTickCount() - lastLog > 2000) {
        lastLog = GetTickCount();
        const Vec3 rel = bestDir * best;
        Log("radar: unit %.0f m, angle %.0f deg (right %.1f, ahead %.1f)", best, angle * 57.29578f,
            rel.x * f.y - rel.y * f.x, rel.x * f.x + rel.y * f.y);
        // -shots: the radar while it points off-centre (up to 6 frames, scripts\shot_radar_NN.bmp)
        static int shots = 0;
        static const bool wantShots = strstr(GetCommandLineA(), "-shots") != nullptr;
        if (wantShots && shots < 6 && !st.radarOn && fabsf(angle) > 0.15f) {
            char path[64];
            wsprintfA(path, "scripts\\shot_radar_%02d.bmp", shots++);
            overlay::RequestShot(path);
        }
    }
}

// Results can be closed by the test/controller path outside HUD drawing. Release owned
// pauses before DrawGame's early returns as well as immediately after player Continue.
bool g_resultsPausedByUs = false;
BYTE* g_resultsPausedAudio = nullptr;
void ReleaseResultsPause() {
    if (mwhud::ResultsWaiting()) return;
    if (g_resultsPausedByUs) {
        *reinterpret_cast<int*>(kGamePaused) = 0; g_resultsPausedByUs = false;
        Log("results physics: owned pause released");
    }
    if (g_resultsPausedAudio) {
        if (g_resultsPausedAudio == Read<BYTE*>(0x82B884)) {
            reinterpret_cast<void(__thiscall*)(void*, int)>(0x481210)(g_resultsPausedAudio, -1);
            Log("results audio: U2 pause released (0x481210), flag %d mute %d", g_resultsPausedAudio[0x13], g_resultsPausedAudio[0x14]);
            if (g_traxPaused) PauseTrax(true);
        }
        g_resultsPausedAudio = nullptr;
    }
}

// Most Wanted's heat meter and pursuit board (mwhud.cpp), fed with this pursuit's state.
void DrawMostWantedHud() {
    static DWORD last = GetTickCount();
    DWORD now = GetTickCount();
    float dt = Clamp((now - last) / 1000.0f, 0.0f, 0.1f);
    last = now;
    mwhud::State st{};
    st.show = true;
    st.race = InRace();                          // B118: no pursuit HUD over U2's race HUD
    st.raceMessage = st.race && g_arrestPending;   // but MW's BUSTED
    st.pursuit = g_mode != Mode::Idle;
    float progress = g_heat < MaxHeat() ? Clamp(g_heatFraction, 0.0f, 0.999f) : 0.0f;
    st.heat = float(g_heat) + progress;
    if (g_mode == Mode::Cooldown) {
        st.meter = -1.0f;
        st.cooldownTotal = g_cooldownTotal;
        st.cooldownElapsed = g_cooldownTotal - g_cooldownLeft;
    } else {
        // P10 part 2: IPursuit vt+0x60. mwhud takes -1 as search mode (the cooldown bar), so the lead-in's -1 in the
        // 2.5 s ([0x890D34]) before search can begin stays just above it.
        st.meter = std::max(MwPursuitMeter(), -0.999f);
    }
    st.backupLeft = g_eng.state == 1 ? g_eng.timer : 0.0f;
    // MW 0x6F13F0 (0x6F1979-0x6F199F): board vt+0x0C <- IPerpetrator vt+0x34 IsPartiallyHidden (0x408FF0): zone timer
    // (AIPerpVehicle +0x788, NF13 g_hzTimer) > 0.07 s -> min(timer / latch (+0x78C, g_hzLatch), 1), else 0
    st.howHidden = g_mode != Mode::Idle && g_hzTimer > 0.07f ? std::min(g_hzTimer / std::max(g_hzLatch, 0.001f), 1.0f) : 0.0f;
    // MW's board middle counter (0x6F13F0 -> board vt+0x28; draw 0x57AEE0): IPursuit vt+0xD0 (0x433CA0) = units
    // still available, max(pool +0x18C - lost +0x194, 1), one less with a helicopter in the pursuit (vt+0x88; the mod
    // has none)
    st.copsEngaged = g_mode != Mode::Idle ? std::max(g_eng.pool - g_eng.lost, 1) : 0;
    st.copsDamaged = g_stats.copsDamaged;
    st.copsDestroyed = g_stats.copsDestroyed;
    st.bounty = g_stats.bounty;
    st.pursuitTime = g_mode != Mode::Idle ? g_pursuitTime : 0.0f;   // 0x6F13F0: IPursuit vt+0x18 -> board vt+0x1C
    st.minimapX = u2hud::X(u2hud::kMinimapX, u2hud::MINIMAP);
    st.minimapY = u2hud::Y(u2hud::kMinimapY, u2hud::MINIMAP);
    st.minimapR = u2hud::kMinimapR * u2hud::ScaleY();
    st.copRadar = g_cfg.mwCopRadar && mwhud::HasArt();   // NF25: the detector is all MW art and sound
    if (st.copRadar) RadarDetector(st);
    st.speedbreaker = g_cfg.speedbreaker ? speedbreaker::Charge() : -1.0f;   // NF14 (MW 0x6F13F0: LocalPlayer +0x84)
    st.speedbreakerOn = g_cfg.speedbreaker && speedbreaker::Active();          // NF14: MW InGameBreaker -> FadeAll
    // B104 Hud_CostToState feed (MW 0x6F13F0 at 0x6F205D): a pursuit that isn't bailed (the mod: pursuit or cooldown),
    // its id, and IPursuit vt+0xE0 CalcTotalCostToState (P12 CostToState())
    st.ctsPursuit = g_mode != Mode::Idle;
    st.ctsPursuitId = g_pursuitSerial;
    st.costToState = g_mode != Mode::Idle ? CostToState() : 0;
    static const bool testMwHud = bgtest::On() && strstr(GetCommandLineA(), "-mwhudlayout");   // hidden test: MostWantedLayout = 1 without the ini
    static const bool testColours = bgtest::On() && strstr(GetCommandLineA(), "-u2colours");
    st.u2Colours = g_cfg.mwHudU2Colours || testColours;
    st.custom = (!g_cfg.mwHudLayout && !testMwHud) || !mwhud::HasArt();   // NF21 [HUD] MostWantedLayout = 0
    // MW's results page pauses the game until Continue (Enter)
    static bool wasDown = true, wasTabDown = true;
    if (!mwhud::ResultsWaiting()) wasDown = wasTabDown = true;   // a key already down when a page opens doesn't count
    else {
        // U2 adaptation for MW's paused results page: physics pause alone leaves engine voices
        // looping. Use U2's own audio pause/resume pair (0x4810F0 / 0x481210, manager [0x82B884]).
        // The nested-pause argument preserves an existing U2 audio pause.
        if (!g_resultsPausedAudio) {
            g_resultsPausedAudio = Read<BYTE*>(0x82B884);
            if (g_resultsPausedAudio) {
                reinterpret_cast<void(__thiscall*)(void*, int, char)>(0x4810F0)(g_resultsPausedAudio, -1, 1);
                Log("results audio: U2 pause entered (0x4810F0), flag %d mute %d", g_resultsPausedAudio[0x13], g_resultsPausedAudio[0x14]);
                if (bgtest::On() && strstr(GetCommandLineA(), "-shots"))
                    overlay::RequestShot("scripts\\shot_results_audio.bmp");
            }
        }
        if (bgtest::On() && strstr(GetCommandLineA(), "-shots")) {   // NF15 evidence: the screens with what is behind them
            static DWORD shotAt = 0;
            static int shots = 0;
            if (shots < 40 && GetTickCount() - shotAt > 1500) {   // (a bust's ticket comes after the escapes' pages)
                shotAt = GetTickCount();
                char path[48];
                sprintf_s(path, "scripts\\shot_results_%02d.bmp", shots++);
                overlay::RequestShot(path);
            }
        }
        if (!g_resultsPausedByUs && !Read<int>(kGamePaused)) { *reinterpret_cast<int*>(kGamePaused) = 1; g_resultsPausedByUs = true; }
        HWND hwnd = Read<HWND>(kGameHwnd);
        bool focus = !hwnd || GetForegroundWindow() == hwnd;
        // A press is the key going down while the page is up and the game in front (live 2026-10-27: the page
        // closed unseen twice - GetAsyncKeyState's "pressed since the last call" bit kept an Enter typed in another
        // window, and an Esc from long before)
        const bool down = focus && ((GetAsyncKeyState(VK_RETURN) | GetAsyncKeyState(VK_ESCAPE)) & 0x8000);
        if (down && !wasDown) {
            Log("results page closed by the player (Enter / Esc)");
            if (mwhud::CloseResults()) PayTicket();
        }
        wasDown = down || !focus;
        const bool tabDown = focus && ((GetAsyncKeyState('2') | GetAsyncKeyState(VK_NUMPAD2)) & 0x8000);
        if (tabDown && !wasTabDown) mwhud::ToggleResultsInfractions();
        wasTabDown = tabDown || !focus;
        static DWORD waitSince = 0;   // hidden test runs: nobody presses Continue, so it's pressed after 3 s
        if (bgtest::On() && !strstr(GetCommandLineA(), "-dbresultstest")) {
            if (!waitSince) waitSince = GetTickCount();
            else if (GetTickCount() - waitSince > 3000) { waitSince = 0; Log("bgtest: closing the results page"); if (mwhud::CloseResults()) PayTicket(); }
        }
    }
    ReleaseResultsPause();
    mwhud::Draw(st, dt);
    if (st.custom && !mwhud::ShowingResults()) customhud::Draw(st);   // NF21: the user's own layout over MW's state
}

// NF23 (user 2026-12-14, "A, HUD text"; live81 2026-12-15: U2 terms, two pages of 5 s): the career status for 10 s
// in career free roam on entering it, after a pursuit (once its results are gone) and when the rank changes
// (customhud::DrawCareerStatus).
void DrawCareerStatus() {
    static bool wasFree = false;
    static int lastRank = 0;
    static double from = -100.0;
    const bool free = g_mode == Mode::Idle && Read<int>(kRaceType) == 0 && !g_pendingShop.active &&
                      !(MwHud() && mwhud::ResultsWaiting()) && !(g_summary.show && g_now <= g_summary.until);
    const int rank = BlacklistRank();
    if (free && (!wasFree || rank != lastRank)) from = g_now;
    wasFree = free;
    if (free) lastRank = rank;
    const double age = g_now - from;
    if (!free || age > 10.0) return;
    const CareerRankInfo c = ReadCareerRank();
    customhud::CareerStatus b;
    b.stage = c.stage;
    b.heatCap = std::max(1, std::min(g_cfg.maxHeat, kCareerHeatCap[rank]));
    b.bounty = g_totalBounty;
    if (g_cfg.fixedBlacklistRank >= 1) {
        strcpy_s(b.need, "FIXED HEAT RANK (FixedBlacklistRank)");
        strcpy_s(b.progress, b.need);
    } else StageTexts(c, b.need, sizeof(b.need), b.progress, sizeof(b.progress));
    static double logged = -1.0;
    if (logged != from) {
        logged = from;
        Log("NF23 career status: stage %d (rank #%d), heat limit %d, bounty %lld | %s | %s", b.stage, rank, b.heatCap, b.bounty,
            b.need, b.progress);
    }
    const float a = float(Clamp(age / 0.3, 0.0, 1.0) * Clamp((10.0 - age) / 0.6, 0.0, 1.0));
    customhud::DrawCareerStatus(b, a, float(age));
}

void DrawGame() {
    // Quit-to-Crib can free the world between this frame's Tick and Present. Do not
    // read cached car/body pointers during our native pause/garage transition.
    if (!g_active || g_nf2GarageStage || Read<int>(kGameFlowManager) != 6) return;
    if (arrest::Preparing()) { arrest::DrawTransition(); return; }
    if (pursuitcam::Active()) return; // NF3: pursuit board/minimap/messages wait for the cinematic hand-back
    pursuitcam::HoldHudHidden(MwHud() && mwhud::ResultsWaiting());   // MW: no HUD under its post-pursuit screens
    // NF14: MW fades its HUD out for the Speedbreaker (FEngHud::FadeAll(false), mwhud); U2's own gauges go with it
    pursuitcam::HoldHudHidden(g_cfg.enabled && MwHud() && g_cfg.speedbreaker && speedbreaker::Active() && NativeHudShown(),
                              pursuitcam::HUD_HOLD_SPEEDBREAKER);
    float s = UiScale() * g_cfg.hudScale;
    if (g_debug && g_test.table) DrawDebug(s);
    if (!g_cfg.enabled) {
        if (g_now < g_small.until) Text(Width() * 0.5f, 40 * s, 2.0f * s, g_small.color, CENTER, g_small.text.c_str());
        return;
    }
    if (MwHud() && mwhud::ShowingResults()) { DrawMostWantedHud(); DrawMessages(s); arrest::DrawTransition(); return; }
    if (g_pendingShop.active && !g_pendingShop.mwResults) { DrawSummary(s); DrawMessages(s); return; }
    if (g_paused) { arrest::DrawTransition(); return; }  // stay out of the pause menu
    static float lastMaster = -1.0f;   // B54: the gain every MW stream applies (siren/music/chatter/intro/radar/reward)
    if (MasterVolume() != lastMaster) { lastMaster = MasterVolume(); Log("B54: U2 Master Volume %.2f, MW audio follows", lastMaster); }
    // NF4: the overlaid HUD (minimap marks, MW heat meter/board) hides and returns with U2's own HUD
    static bool nativeShown = true;
    const bool shown = NativeHudShown();
    if (shown != nativeShown) {
        nativeShown = shown;
        const BYTE* p = Read<const BYTE*>(kPlayersByNumber);
        Log("NF4 HUD: U2 HUD %s (mask %08X%08X), overlay follows", shown ? "shown" : "hidden",
            p ? ReadAt<DWORD>(p, 0x25C) : 0u, p ? ReadAt<DWORD>(p, 0x258) : 0u);
    }
    if (!shown) { DrawMessages(s); DrawSummary(s); arrest::DrawTransition(); return; }
    if (g_cfg.minimap && !pursuitcam::HudHeld()) DrawMinimap(s);   // NF14: U2's minimap is hidden with its HUD
    if (g_cfg.mwHud && mwhud::Ready()) DrawMostWantedHud();
    else if (g_mode != Mode::Idle && !InRace()) DrawPursuitBoard(s);
    DrawCareerStatus();
    DrawMessages(s);
    DrawSummary(s);
    arrest::DrawTransition();
}

// NF11 / NF13 in-world icons, MW GIcon::RefreshEffects (0x5EC270): each icon type's effect from kEffectInfo (speed.exe
// 0x8F5A58, {type, model hash, particle hash}): kType_PursuitBreaker (12) = no model, emitter group 0x7546C031;
// kType_HidingSpot (11) = model CHECKPOINT_GEOMETRY_HIDECAR_00 (InGameA.bun, mw_hidering.h) + emitter group 0xF9F71422.
// The groups (attributes.bin emittergroup) list emitterdata fxgame_icon_pursuit + fxgame_iconbg_pursuit and
// fxgame_icon_hidecar + fxgame_iconbg_hidespot; their values below (Texture, Life, NumParticles per second,
// VolumeCenter height, KeyPositions, Size and Color1-4 at the keys; colours RGBA bytes; no velocity, rotation or
// animation). U2 adaptations: MW's particle renderer isn't ported: each particle is a camera-facing alpha-blended square
// of side Size at the icon position + VolumeCenter, its size / colour interpolated between the keys by age; spawns at
// k / NumParticles s of world time; the background emitter drawn under the icon. Shown as MW's GManager shows them:
// breakers in a pursuit (not fallen), hiding spots in cooldown (user, live10), within the group FarClip 1000 m.
struct MwIconEmitter { const char* texture; float life, rate, height, keyT[4], size[4]; DWORD rgba[4]; };
const MwIconEmitter kBreakerIconFx[2] = {
    {"FX_MARKER_BG", 3.0f, 2.0f, 1.5f, {0, 1.4f, 2, 3}, {2.5f, 2.0f, 2.5f, 2.0f}, {0xFF795F00, 0xFF795F1E, 0xFF795F33, 0xFF795F00}},
    {"FX_WORLD_PURSUITBREAKER", 3.0f, 0.5f, 1.5f, {0, 1.4f, 2, 3}, {1.75f, 1.5f, 1.75f, 1.5f}, {0xFFFFFF00, 0xFFFFFF7F, 0xFFFFFFBF, 0xFFFFFF00}}};
const MwIconEmitter kHidingIconFx[2] = {
    {"FX_MARKER_BG", 3.0f, 2.0f, 1.5f, {0, 1.4f, 2, 3}, {2.5f, 2.0f, 2.5f, 2.0f}, {0x006EFF00, 0x006EFF1E, 0x006EFF33, 0x006EFF00}},
    {"FX_HIDE_CAR_ICON", 3.0f, 0.5f, 1.5f, {0, 1.4f, 2, 3}, {1.75f, 1.5f, 1.75f, 1.5f}, {0xFFFFFF00, 0xFFFFFF7F, 0xFFFFFFBF, 0xFFFFFF00}}};

void DrawMwIconFx(const MwIconEmitter (&fx)[2], const Vec3& at, const float right[3], const float up[3]) {
    const double now = g_now;
    for (const MwIconEmitter& e : fx) {
        const int tex = mwfe::TextureId(e.texture);
        if (!tex) continue;
        const double step = 1.0 / e.rate;
        for (double k = floor((now - e.life) / step) + 1; k * step <= now; k += 1) {
            const float age = float(now - k * step);
            if (age < 0 || age >= e.life) continue;
            int i = 0;
            while (i < 2 && age > e.keyT[i + 1]) ++i;
            const float u = Clamp((age - e.keyT[i]) / std::max(e.keyT[i + 1] - e.keyT[i], 1e-3f), 0.0f, 1.0f);
            auto lerpByte = [&](int shift) {
                const float a = float((e.rgba[i] >> shift) & 255), b = float((e.rgba[i + 1] >> shift) & 255);
                return int(a + (b - a) * u);
            };
            const DWORD col = RGBA(lerpByte(24), lerpByte(16), lerpByte(8), lerpByte(0));
            const float half = (e.size[i] + (e.size[i + 1] - e.size[i]) * u) * 0.5f;
            const float c[3] = {at.x, at.y, at.z + e.height};
            float p[4][3];
            const float sx[4] = {-1, 1, 1, -1}, sy[4] = {1, 1, -1, -1};
            for (int v = 0; v < 4; ++v)
                for (int a = 0; a < 3; ++a) p[v][a] = c[a] + (right[a] * sx[v] + up[a] * sy[v]) * half;
            // V runs down the texture: the top corners (sy +1) take v 1 (live11: v 0 at the top drew the icons upside down)
            const float uv1[6] = {0, 1, 1, 1, 1, 0}, uv2[6] = {0, 1, 1, 0, 0, 0};
            const DWORD cols[3] = {col, col, col};
            static const bool opaqueTest = bgtest::On() && strstr(GetCommandLineA(), "-dbiconopaque");   // hidden diagnostic
            if (opaqueTest) {
                const DWORD solid[3] = {0xFFFF00FF, 0xFFFF00FF, 0xFFFF00FF};
                overlay::WorldTriTex(0, p[0], p[1], p[2], uv1, solid);
                overlay::WorldTriTex(0, p[0], p[2], p[3], uv2, solid);
                continue;
            }
            static const bool flatTest = bgtest::On() && strstr(GetCommandLineA(), "-dbiconflat");   // hidden diagnostic
            if (flatTest) {
                const DWORD half[3] = {0x80FF00FF, 0x80FF00FF, 0x80FF00FF};
                overlay::WorldTriBlend(0, p[0], p[1], p[2], uv1, half);
                overlay::WorldTriBlend(0, p[0], p[2], p[3], uv2, half);
                continue;
            }
            overlay::WorldTriBlend(tex, p[0], p[1], p[2], uv1, cols);
            overlay::WorldTriBlend(tex, p[0], p[2], p[3], uv2, cols);
        }
    }
}

// The hiding ring (GIcon model, snapped to the ground as GIcon::SnapToGround 0x5EA0F0): its texture OBJ_CHECKPOINT_SCROLL
// scrolls (TextureInfo::GetScroll smooth: frac(time x speed), S 0.9375 / T -0.15625 per s) and is additive (AlphaBlendType
// 2); vertex colours as MW bakes them (blue, alpha 0x7F at the foot, 0 at the top). Unrotated (GIcon rotation 0 here).
void DrawHideRing(const Vec3& at) {
    const int tex = mwfe::TextureId("OBJ_CHECKPOINT_SCROLL");
    if (!tex) return;
    const float t = float(fmod(g_now, 4096.0));
    const float su = t * 0.9375f - floorf(t * 0.9375f), sv = t * -0.15625f - floorf(t * -0.15625f);
    for (int i = 0; i < mw::kHideRingTris; ++i) {
        float p[3][3], uv[6];
        DWORD col[3];
        for (int v = 0; v < 3; ++v) {
            const float* q = mw::kHideRingXyz + 9 * i + 3 * v;
            p[v][0] = at.x + q[0]; p[v][1] = at.y + q[1]; p[v][2] = at.z + q[2];
            uv[2 * v] = mw::kHideRingUv[6 * i + 2 * v] + su;
            uv[2 * v + 1] = mw::kHideRingUv[6 * i + 2 * v + 1] + sv;
            col[v] = mw::kHideRingBgra[3 * i + v];
        }
        overlay::WorldTriBlend(tex, p[0], p[1], p[2], uv, col, 2);
    }
}

// NF18: CARFXPOS_ENGINE (MW CarRenderInfo::InitEmitterPositions): the front tyres' midpoint (U2 wheels 0 / 1, centre +0x140),
// raised by 0.2 x the front track (diff.y of FL - FR); the frame = the car's axes (as the tyre burst), inherit = its velocity.
// (MW takes the tyre positions once in the car's frame; these are the live wheel centres, so suspension travel moves it.)
bool CopEnginePos(void* car, Vec3* pos, Vec3 ax[3], Vec3* vel) {
    __try {
        BYTE* mover = game::ReadAt<BYTE*>(car, game::kCarPhysics);
        BYTE* rb = game::RigidBody(car);
        if (!mover || !rb) return false;
        BYTE* w0 = *reinterpret_cast<BYTE**>(mover + 0x38);
        BYTE* w1 = *reinterpret_cast<BYTE**>(mover + 0x3C);
        if (!w0 || !w1) return false;
        const Vec3 fl = *reinterpret_cast<const Vec3*>(w0 + 0x140), fr = *reinterpret_cast<const Vec3*>(w1 + 0x140);
        const float* M = reinterpret_cast<const float*>(rb + game::kRbMatrix);
        ax[0] = Vec3{M[0], M[1], M[2]}; ax[1] = Vec3{M[4], M[5], M[6]}; ax[2] = Vec3{M[8], M[9], M[10]};
        const Vec3 diff = fl - fr;
        const float track = fabsf(diff.x * ax[1].x + diff.y * ax[1].y + diff.z * ax[1].z);
        *pos = (fl + fr) * 0.5f + ax[2] * (track * 0.2f);
        *vel = *reinterpret_cast<const Vec3*>(rb + game::kRbVelocity);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

// NF18, MW CarRenderConn::UpdateEffects' engine effect on every cop car (nfsmw CarRenderConn.cpp:995-1033): ecar DeathEffect
// (fxcar_cop_death1) at health 0, else DamageEffect (fxcar_cop_damage1) at health <= 0.5, else stopped; health =
// DamageVehicle::GetHealth = clamp(1 - damage) (a wreck: 1). Stopped unless TestVisibility(renderModifier x 80 m): drawn in
// view last frame and within that distance (any NIS: always); renderModifier = max(0.25, 1 - cops drawn with the light bar
// on / 5) (Ecstasy.cpp). (MW measures to the car; this to its engine position.)
void UpdateCopSmoke(float dt) {
    Vec3 cam{}, camFwd{};
    const bool haveCam = CameraPos(&cam, &camFwd);
    const float reach = 80.0f * std::max(0.25f, 1.0f - float(lightbar::CherryCount()) / 5.0f);
    const bool nis = arrest::Active();   // TestVisibility: INIS::Get() != nullptr
    std::vector<void*> done;
    auto one = [&](void* car, float damage) {
        if (!car || std::find(done.begin(), done.end(), car) != done.end()) return;
        done.push_back(car);
        const float health = std::max(0.0f, std::min(1.0f, 1.0f - damage));
        const int key = health <= 0.0f ? 2 : health <= 0.5f ? 1 : 0;
        Vec3 pos{}, ax[3]{}, vel{};
        if (!CopEnginePos(car, &pos, ax, &vel)) { mwfx::EngineEffect(car, 0, false, pos, ax[0], ax[1], ax[2], vel, dt, cam, camFwd); return; }
        const bool visible = nis || (haveCam && lightbar::Drawn(car) && Len(pos - cam) <= reach);
        mwfx::EngineEffect(car, key, visible, pos, ax[0], ax[1], ax[2], vel, dt, cam, camFwd);
    };
    for (const auto& w : g_wrecks) one(w.car, 1.0f);
    for (const auto& c : g_cops) one(c.car, c.damage);
    for (const auto& c : g_fleeingCops) one(c.car, c.damage);
    for (const auto& c : g_stopShort) one(c.car, c.damage);
    for (const auto& kv : g_rbCops) one(kv.first, kv.second.damage);
    lightbar::EndFrame();
}

// MW particle effects (mwfx.cpp: the tyre burst, NF18 cop smoke), advanced by the world time since the last frame (frozen
// while paused)
void DrawMwParticles() {
    static double last = 0;
    const float dt = (g_paused || last <= 0) ? 0.0f : float(std::min(0.1, std::max(0.0, g_now - last)));
    last = g_now;
    UpdateCopSmoke(dt);
    if (!mwfx::Count() && dt >= 0) { mwfx::UpdateAndDraw(dt, nullptr, nullptr); return; }
    float view[16], proj[16];
    __try {
        if (!Read<BYTE>(kView1Active)) return;
        const float* plat = Read<const float*>(kView1PlatInfo);
        if (!plat) return;
        for (int i = 0; i < 16; ++i) { view[i] = plat[i]; proj[i] = plat[16 + i]; }
    } __except (EXCEPTION_EXECUTE_HANDLER) { return; }
    overlay::SetWorldView(view, proj);
    const float right[3] = {view[0], view[4], view[8]}, up[3] = {view[1], view[5], view[9]};
    mwfx::UpdateAndDraw(dt, right, up);
}

void DrawMwIcons() {
    if (!MwHud() || g_mode == Mode::Idle || g_paused) return;
    float view[16], proj[16];
    __try {
        if (!Read<BYTE>(kView1Active)) return;
        const float* plat = Read<const float*>(kView1PlatInfo);
        if (!plat) return;
        for (int i = 0; i < 16; ++i) { view[i] = plat[i]; proj[i] = plat[16 + i]; }
    } __except (EXCEPTION_EXECUTE_HANDLER) { return; }
    overlay::SetWorldView(view, proj);
    const float right[3] = {view[0], view[4], view[8]}, up[3] = {view[1], view[5], view[9]};   // camera axes (row-vector view)
    const auto& spots = BreakerSpots();
    for (size_t i = 0; i < spots.size(); ++i) {
        if (i < g_breakerState.size() && g_breakerState[i].state != 0) continue;   // fallen
        if (!SpotModel(spots[i]) || Len(spots[i].pos - g_playerPos) > 1000.0f) continue;
        Vec3 at = spots[i].pos;
        if (i < g_breakerState.size() && g_breakerState[i].ground) at.z = g_breakerState[i].groundZ;
        DrawMwIconFx(kBreakerIconFx, at, right, up);
        static DWORD lastLog = 0;
        if (GetTickCount() - lastLog > 5000) {
            lastLog = GetTickCount();
            Log("NF11 world icon: breaker %d at %.1f %.1f %.1f, %.0f m away, textures %d / %d", int(i + 1), at.x, at.y, at.z,
                Len(at - g_playerPos), mwfe::TextureId("FX_MARKER_BG"), mwfe::TextureId("FX_WORLD_PURSUITBREAKER"));
        }
    }
    if (g_mode == Mode::Cooldown) {
        static std::vector<float> groundZ;   // per spot, from a world ray once (U2: GIcon::SnapToGround)
        const auto& hs = HidingSpots();
        if (groundZ.size() != hs.size()) groundZ.assign(hs.size(), 1e9f);
        for (size_t i = 0; i < hs.size(); ++i) {
            if (Len(hs[i].pos - g_playerPos) > 1000.0f) continue;
            if (groundZ[i] > 1e8f) {
                Vec3 hit;
                const Vec3 p = hs[i].pos;
                groundZ[i] = worldray::Hit({p.x, p.y, p.z + 3.0f}, {p.x, p.y, p.z - 6.0f}, worldray::CAT_PLAIN, &hit) ? hit.z : p.z - 0.5f;
            }
            const Vec3 at{hs[i].pos.x, hs[i].pos.y, groundZ[i]};
            DrawHideRing(at);
            DrawMwIconFx(kHidingIconFx, at, right, up);
        }
    }
}

// NF11 U2 adaptation (MW draws breakers as world geometry, under its HUD and menus; U2 has no MW scenery): the models
// are drawn inside U2's frame, in a world pass at its frame tail 0x5CBADC (after the composite to the back buffer, the
// depth buffer restored and the colour mask reset, just before 0x5DBE80), so U2's later HUD / frontend passes draw
// over them. Until then (live11) they were drawn at Present, over U2's speedometer and pause menu.
DWORD g_origHudPass = 0;
bool g_inScenePass = false;   // the frame-tail hook ran: Present no longer draws the models
bool HudOrderTest() { static const bool on = bgtest::On() && strstr(GetCommandLineA(), "-hudordertest"); return on; }
// -depthtest: the same wall 300 m ahead, 2 km wide; nearer scenery must cover it (the world's depth buffer is bound)
bool DepthTest() { static const bool on = bgtest::On() && strstr(GetCommandLineA(), "-depthtest"); return on; }
void InSceneWorld() {
    if (g_cfg.enabled && (!g_paused || photomode::Active())) DrawBreakerModels();
    if (!HudOrderTest() && !DepthTest()) return;
    const float dist = DepthTest() ? 300.0f : 4.0f, half = DepthTest() ? 1000.0f : 20.0f;
    // test: a grey wall ahead of U2's camera filling the view; U2's HUD must show on top of it
    float view[16];
    __try {
        if (!Read<BYTE>(kView1Active)) return;
        const float* plat = Read<const float*>(kView1PlatInfo);
        if (!plat) return;
        for (int i = 0; i < 16; ++i) view[i] = plat[i];
        overlay::SetWorldView(view, plat + 16);
    } __except (EXCEPTION_EXECUTE_HANDLER) { return; }
    // camera axes from the view matrix (row-vector D3D view: columns 0..2 = right, up, forward)
    const Vec3 r{view[0], view[4], view[8]}, u{view[1], view[5], view[9]}, f{view[2], view[6], view[10]};
    const Vec3 t{view[12], view[13], view[14]};
    const Vec3 eye = (r * -t.x) + (u * -t.y) + (f * -t.z);
    const Vec3 c = eye + f * dist;
    const Vec3 p[4] = {c - r * half - u * half, c + r * half - u * half, c + r * half + u * half, c - r * half + u * half};
    float q[4][3];
    for (int i = 0; i < 4; ++i) { q[i][0] = p[i].x; q[i][1] = p[i].y; q[i][2] = p[i].z; }
    overlay::WorldTri(q[0], q[1], q[2], RGBA(110, 110, 110));
    overlay::WorldTri(q[0], q[2], q[3], RGBA(110, 110, 110));
}

void Draw() {
    LogFlushDue();   // idle frames flush a buffered log line within a second
    ReleaseResultsPause();
    if (photomode::Active()) {   // NF17: the world's own drawing only (breakers, effects), then the photo mode line
        if (g_cfg.enabled && !g_inScenePass) DrawBreakerModels();
        if (g_cfg.enabled) DrawMwParticles();
        photomode::Draw();
        return;
    }
    // NF11 breakers stand in the world (stage 2): drawn first, under the overlay HUD (live5: a model covered the MW
    // speedometer when drawn after it); in U2's frame instead once the frame-tail hook runs (InSceneWorld)
    if (g_cfg.enabled && !g_paused && !g_inScenePass) DrawBreakerModels();
    if (g_cfg.enabled) DrawMwIcons();
    if (g_cfg.enabled) DrawMwParticles();
    DrawGame();
    __try { DrawShopHeatMeter(); } __except (EXCEPTION_EXECUTE_HANDLER) {}   // NF23: MW's heat meter in U2's shops
    photomode::Draw();   // NF17: "not available" note after a refused photo mode key
    DrawTestControls(UiScale() * g_cfg.hudScale);
    if (GetTickCount() < g_entryBlockedUntil)
        Text(Width() * 0.5f, Height() * 0.72f, 2.5f * UiScale(), RGBA(255, 220, 120), CENTER,
            "ENTRY UNAVAILABLE DURING A PURSUIT");
}

bool g_faulted = false;

bool SafeTick(bool logic) {
    __try { Tick(logic); return true; } __except (ExceptionFilter(GetExceptionInformation(), "Tick")) { return false; }
}

}  // namespace

namespace pursuit {

namespace {
unsigned long g_origShopEnter = 0, g_origRaceEnter = 0;

bool EntryRestrictionApplies() {
    return g_cfg.enabled && !g_faulted && g_active && Read<int>(kGameFlowManager) == 6 &&
        Read<int>(kRaceType) == 0 && PlayerCar();
}
void BlockEntry(const char* kind) {
    g_entryBlockedUntil = GetTickCount() + 3000;
    Log("NF12: %s entry blocked during active pursuit (mode=%d pending-introduction=%d)", kind, int(g_mode), int(g_startPending));
}
}
unsigned long* ShopEnterOriginal() { return &g_origShopEnter; }
bool EngageBlocked() {
    __try { return EntryRestrictionApplies() && (g_mode == Mode::Pursuit || g_startPending); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
unsigned long* RaceEnterOriginal() { return &g_origRaceEnter; }

bool __cdecl ShopEnterHook() {
    // Native 0x499640 is the accepted-entry callback (always returns1); cancellation is in0x499690.
    // 0x499470 consumes only the native context/shop globals, so retain and validate that selection
    // until the escape results have closed. No dialog instance or car pointer is used after world exit.
    __try {
        if (EntryRestrictionApplies()) {
            if (g_mode == Mode::Pursuit || g_startPending) { BlockEntry("shop/garage"); return true; }
            if (g_pendingShop.active) return true; // ignore repeated acceptance while results own the flow
            void* context = Read<void*>(0x863444); void* shop = Read<void*>(0x86344C);
            if (g_mode == Mode::Cooldown && context && shop) {
                g_pendingShop.active = true; g_pendingShop.context = context; g_pendingShop.shop = shop;
                g_pendingShop.player = PlayerCar(); g_pendingShop.id = ReadAt<DWORD>(shop, 0x38);
                g_pendingShop.at = GetTickCount();
                Log("NF12: confirmed shop entry during cooldown (shop %p, id %08X); results BEFORE native entry", shop, g_pendingShop.id);
                EndPursuit(false);
                g_pendingShop.mwResults = MwHud() && mwhud::ShowingResults();
                if (!g_pendingShop.mwResults) { g_summary.show = true; g_summary.until = g_now + 9.0; }
                return true;
            }
        }
    } __except (ExceptionFilter(GetExceptionInformation(), "shop entry")) { g_pendingShop = PendingShopEntry{}; return true; }
    const bool entered = reinterpret_cast<bool(__cdecl*)()>(g_origShopEnter)();
    if (entered) music::Stop("shop entry");   // an ending still playing after the pursuit ended
    return entered;
}

void __cdecl RaceEnterHook() {
    __try {
        if (EntryRestrictionApplies() && (g_mode == Mode::Pursuit || g_startPending)) { BlockEntry("race"); return; }
        if (g_pendingShop.active) return;
    } __except (ExceptionFilter(GetExceptionInformation(), "race entry")) { return; }
    reinterpret_cast<void(__cdecl*)()>(g_origRaceEnter)();
}

// NF12 (live50, user: "pressing enter still opens the Enter store? menu"): the engage key is U2's input 0xBF in
// 0x602BD0, which asks 0x5278F0 whether an engage trigger is in range (+0x8724 event, +0x871C race, +0x8728 shop; flag
// +0x7138 clear), then sets +0x7138, saves the triggers (0x500B00) and requests pause state 0x11 (0x5F41E0); that state
// runs 0x606730 case 0x11 -> 0x498D00, which pushes UI_Engage*Dialog, and the dialog resumes the game when it closes.
// Skipping only the dialog left the game paused (live53 soft lock), so U2 adaptation: while a chase blocks entry
// (EngageBlocked, the condition that hides the prompt) 0x5278F0 answers "no trigger in range" and Enter does what it
// does away from a shop.
unsigned long g_origEngageAvailable = 0;
unsigned long* EngageAvailableOriginal() { return &g_origEngageAvailable; }
unsigned long __fastcall EngageAvailableHook(void* self, void*) {
    if (EngageBlocked()) {
        static DWORD loggedAt = 0;
        if (GetTickCount() - loggedAt > 3000) { loggedAt = GetTickCount(); Log("NF12: engage key ignored during the chase (0x5278F0 -> no trigger)"); }
        return 0;
    }
    return reinterpret_cast<unsigned long(__fastcall*)(void*, void*)>(g_origEngageAvailable)(self, nullptr);
}

// NF19 (user 2026-11-30; U2 adaptation): while a chase blocks entry (EngageBlocked), U2's minimap leaves the race
// events out. U2's minimap update 0x4CA840 asks 0x4CA6D0 (element) whether to draw each icon (its one call, 0x4CAD16);
// the element's icon (+0x1C) has its kind at +4, and kinds 0x0C..0x12 are the race event markers (0x4AC1E0 of 0x5002E0's
// race kinds). In cooldown they show again (a race can be entered then).
unsigned long g_origMinimapIconShown = 0;
unsigned long* MinimapIconOriginal() { return &g_origMinimapIconShown; }
bool __fastcall MinimapIconHook(unsigned char* element) {
    __try {
        const BYTE* icon = *reinterpret_cast<BYTE**>(element + 0x1C);
        const unsigned kind = icon ? *reinterpret_cast<const unsigned*>(icon + 4) : 0;
        {   // diagnostic: each icon kind the minimap asks about, once
            static unsigned long seen = 0;
            if (kind < 32 && !(seen & (1ul << kind))) { seen |= 1ul << kind; Log("NF19: minimap asks about icon kind %u", kind); }
        }
        if (kind >= 0x0C && kind <= 0x12) {
            static int hidden = 0, shown = 0;
            static DWORD loggedAt = 0;
            const bool hide = EngageBlocked();
            ++(hide ? hidden : shown);
            if (GetTickCount() - loggedAt > 5000) {
                loggedAt = GetTickCount();
                Log("NF19: race icons on the minimap, last 5 s: %d draws shown, %d hidden (chase %d)", shown, hidden, int(hide));
                hidden = shown = 0;
            }
            if (hide) return false;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
    return reinterpret_cast<bool(__fastcall*)(void*)>(g_origMinimapIconShown)(element);
}

void ServicePendingShopEntry() {
    __try {
    if (!g_pendingShop.active) return;
    if (!EntryRestrictionApplies() || g_mode != Mode::Idle || g_startPending ||
        Read<void*>(0x863444) != g_pendingShop.context || Read<void*>(0x86344C) != g_pendingShop.shop ||
        PlayerCar() != g_pendingShop.player || ReadAt<DWORD>(g_pendingShop.shop, 0x38) != g_pendingShop.id) {
        Log("NF12: deferred entry cancelled (world/player/selection/pursuit changed)");
        g_pendingShop = PendingShopEntry{}; return;
    }
    if (mwhud::ShowingResults() || (!g_pendingShop.mwResults && GetTickCount() - g_pendingShop.at < 9000)) return;
    const DWORD id = g_pendingShop.id;
    g_pendingShop = PendingShopEntry{}; g_summary.show = false;
    Log("NF12: results closed; committing validated native shop entry id=%08X", id);
    music::Stop("shop entry");
    reinterpret_cast<bool(__cdecl*)()>(g_origShopEnter)();
    } __except (ExceptionFilter(GetExceptionInformation(), "deferred shop entry")) {
        g_pendingShop = PendingShopEntry{};
    }
}

void LogDriveStats() { DriveStatsLog(); }
DWORD g_origParkCar = 0;
unsigned long* SetSimModeOriginal() { return &g_origSetSimMode; }

unsigned long g_origPlaceOnRoad = 0;
unsigned long* PlaceOnRoadOriginal() { return &g_origPlaceOnRoad; }
// U2's traffic recovery (car update 0x6012B0, when car+0x96C is set): a traffic car that fell below the ground (0x5ECBA0)
// or left valid road (0x601xxx checks via 0x5E7E80) is put back on its lane (0x409770: PlaceOnRoad + SetSimMode(2)), and
// hidden (0x409960: sim mode 0, AI off, waiting for the recycler) when its old spot isn't valid road. For units that
// froze cops chasing over a pavement (sim 0, dropped) and, with the reset refused, left fallen cops under the map as
// ghosts. MW cops leave the road (AIActionPursuitOffRoad), so units skip both calls; a unit that is really below the
// road leaves the pursuit (MW never moves a live unit), as with the mod's own fell-through check.
// MW ResetCar::ResetTo (nfsmw ResetCar.cpp :266): a manual reset makes the car INVULNERABLE_FROM_MANUAL_RESET for
// Tweak_ResetInvulnerablitiyTime 2.0 s (RBVehicle; DrawCar flashes it), which AIPursuit's bust meter reads (x4 fill
// within 90 m). U2 adaptation: U2's manual reset is the reset button's call to 0x6009A0 (handler 0x602BD0 case 0xA1
// JOY_EVENT_RESET_CAR, call 0x6034AA; U2's pending reset +0x96C at 0x601324 is MW's automatic one, not hooked). U2 has no
// invulnerability, so only MW's 2 s for the bust meter are kept (g_manualResetAt).
DWORD g_origManualReset = 0;
void __fastcall ManualResetHook(void* player) {
    reinterpret_cast<void(__fastcall*)(void*)>(g_origManualReset)(player);
    if (player == Read<void*>(kPlayersByNumber)) {
        g_manualResetAt = g_now;
        Log("manual reset of the player's car (U2 0x6009A0 from the reset button): MW's 2 s INVULNERABLE_FROM_MANUAL_RESET%s",
            g_mode == Mode::Pursuit ? ", bust meter x4 within 90 m" : "");
    }
}
unsigned long* ManualResetOriginal() { return &g_origManualReset; }

DWORD g_origTrafficRecover = 0, g_origTrafficHide = 0;
void __stdcall TrafficRecoverHook(void* car) {
    size_t k;
    if (IsRoadblockCar(car)) return;   // NF6: MW never moves a roadblock car (0x439EE0); only its unspawn removes it
    if (g_mode != Mode::Idle && FindCopIndex(car, &k)) {
        const CarInfo* ci = InfoFor(car);
        float roadZ = 0;
        if (ci && roads::Loaded() && roads::NearestRoadZ(ci->pos.x, ci->pos.y, 30.0f, &roadZ) && roadZ - ci->pos.z > 2.0f) {
            Log("unit %d below the road (U2 reset request, z %.1f, road %.1f, placed %.1f s ago)", g_cops[k].unit, ci->pos.z, roadZ,
                PlacedAgo(car));
            g_cops[k].dropWhy = "fell below the road (MW never moves a live unit)";
        }
        return;
    }
    reinterpret_cast<void(__stdcall*)(void*)>(g_origTrafficRecover)(car);
}
void __stdcall TrafficHideHook(void* car) {
    size_t k;
    if (IsRoadblockCar(car)) return;
    if (g_mode != Mode::Idle && FindCopIndex(car, &k)) return;
    reinterpret_cast<void(__stdcall*)(void*)>(g_origTrafficHide)(car);
}
unsigned long* TrafficRecoverOriginal() { return &g_origTrafficRecover; }

// Test aid: does the route cross a wall or locked-area barrier (worldray, U2's flag-2 polygons, 1 m up) within its
// first maxRun metres? Only the streamed-in sections are known, so the test driver re-checks on every re-plan. (The
// hidden test starts at the airport, next to the barrier closing the highway into a locked area; the road graph
// runs through it.)
bool RouteBlocked(const std::vector<roads::Point>& route, float maxRun) {
    float run = 0.0f;
    for (size_t i = 0; i + 1 < route.size() && run < maxRun; ++i) {
        const Vec3 a{route[i].x, route[i].y, route[i].z + 1.0f}, b{route[i + 1].x, route[i + 1].y, route[i + 1].z + 1.0f};
        if (worldray::Hit(a, b, worldray::CAT_F2)) return true;
        run += Len2D(b - a);
    }
    return false;
}

// Test hook: the hidden test's career free roam starts in a garage facing a wall, where U2's autopilot can't drive off;
// the player car is put on a road 60-300 m away, facing along a long route, so the autopilot drives a moving suspect.
bool TestPutPlayerOnRoad(float minDist, float maxDist) {
    if (!g_playerCar || !roads::Loaded()) return false;
    Vec3 p = CarPos(g_playerCar);
    static bool startAt = true;   // -startat <x> <y>: the first placement near that point instead (busts elsewhere, NF2)
    if (const char* s = startAt ? strstr(GetCommandLineA(), "-startat ") : nullptr) {
        float x = 0, y = 0;
        if (sscanf_s(s + 9, "%f %f", &x, &y) == 2) { p.x = x; p.y = y; minDist = 0.0f; maxDist = 150.0f; }
    }
    startAt = false;
    for (int tries = 0; tries < 200; ++tries) {
        int i = int(Rand01() * roads::NodeCount()) % std::max(roads::NodeCount(), 1);
        roads::Point a = roads::NodePos(i);
        float d = hypotf(a.x - p.x, a.y - p.y);
        if (d < minDist || d > maxDist) continue;
        int j = int(Rand01() * roads::NodeCount()) % std::max(roads::NodeCount(), 1);
        roads::Point b = roads::NodePos(j);
        if (hypotf(b.x - a.x, b.y - a.y) < 600.0f) continue;
        std::vector<roads::Point> route;
        if (!roads::FindPath(i, j, route) || route.size() < 3) continue;
        if (tries < 150 && RouteBlocked(route, 300.0f)) continue;
        float hx = route[1].x - route[0].x, hy = route[1].y - route[0].y, hl = hypotf(hx, hy);
        if (hl < 1.0f) continue;
        float pos[4] = {a.x, a.y, a.z + 0.5f, 1.0f};
        if (PlaceCar(static_cast<BYTE*>(g_playerCar), pos, hx / hl, hy / hl, NF2EngineTest() ? 0.0f : 15.0f)) {
            Vec3 now = CarPos(g_playerCar);
            Log("autotest: player car put on the road at %.0f %.0f %.1f (now at %.0f %.0f %.1f)", a.x, a.y, a.z, now.x, now.y, now.z);
            return true;
        }
    }
    Log("autotest: no road found for the player car");
    return false;
}
// Test hook: the player car (U2's autopilot driving it) is put on another road whenever it has stood still (under
// 2 m/s) for 6 s; returns true when it was moved (the caller turns the autopilot on again).
bool TestKeepPlayerDriving(float dt) {
    static float standing = 6.0f;
    if (!g_playerCar) return false;
    standing = g_speed < 2.0f ? standing + dt : 0.0f;
    if (standing < 6.0f) return false;
    standing = 0.0f;
    Log("autotest: player car standing for 6 s: putting it on another road");
    return TestPutPlayerOnRoad(60.0f, 150.0f);
}
bool TestPursuitActive() { return g_mode != Mode::Idle; }
void TestForceBust() { if (g_mode == Mode::Idle) return; Log("autotest: -bustafter: forced bust"); EndPursuit(true); }
int TestRaceResult() {   // U2's result of the player's racer (0 = not finished, 1 = normal, 2 = arrested)
    BYTE* racer = g_playerCar && InRace() ? ReadAt<BYTE*>(g_playerCar, 0x1C) : nullptr;
    return racer ? ReadAt<short>(racer, 0x10) : 0;
}
void TestForceEscape() { if (g_mode == Mode::Idle) return; Log("autotest: -escapeafter: forced escape (debug menu chase state action 3)"); EndPursuit(false); }
float VtHeat() { return float(g_heat) + g_heatFraction; }
bool VtPursued() { return g_mode != Mode::Idle; }
// Test screenshots (-shots): an active unit or patrol in front of the player's camera (forward dot > 0.85) within
// maxDist m; *name = its model.
bool TestCopInView(float maxDist, const char** name) {
    Vec3 cp, cf;
    if (!CameraPos(&cp, &cf)) return false;
    for (const CarInfo& c : g_cars) {
        // NF6: roadblock cars too, from 4x as far under -rbtest (a roadblock is worth a frame before the car reaches it)
        const bool rb = IsRoadblockCar(c.car);
        // NF8: a Rhino (support unit) too from 4x as far under -supporttest
        const bool rhino = std::any_of(g_cops.begin(), g_cops.end(), [&](const Cop& u) { return u.car == c.car && u.support && !u.leader; });
        // NF10: -supporttest 5: only Cross (he keeps 20 m behind, seldom in view)
        const bool cross = std::any_of(g_cops.begin(), g_cops.end(), [&](const Cop& u) { return u.car == c.car && u.leader; });
        if (SupportTest() == 5 && !cross) continue;
        if (!c.car || !c.inWorld || !(c.cop || c.patrol || rb || IsWreck(c.car))) continue;
        Vec3 d = c.pos - cp;
        float l = sqrtf(d.x * d.x + d.y * d.y + d.z * d.z);
        if (l < 4.0f || l > ((rb && RoadblockTest()) || (rhino && SupportTest()) ? maxDist * 4.0f : maxDist)) continue;
        if ((d.x * cf.x + d.y * cf.y + d.z * cf.z) / l < 0.85f) continue;
        static char buf[40];
        if (rb) { wsprintfA(buf, "RB_%s", c.model); *name = buf; }
        else if (rhino) { wsprintfA(buf, "RHINO_%s", c.model); *name = buf; }
        else if (cross) { wsprintfA(buf, "CROSS_%s", c.model); *name = buf; }
        else if (IsWreck(c.car)) { wsprintfA(buf, "WRECK_%s", c.model); *name = buf; }
        else *name = c.model;
        return true;
    }
    return false;
}

// Test hook (NF5 -copshot): see pursuit.h.
bool TestNearestCar(int kind, float maxDist, const char* done, void** car, float* pos3, float* heading3, char* model24) {
    static const bool breakerKill = strstr(GetCommandLineA(), "-breakerkill") != nullptr;
    const CarInfo* best = nullptr;
    for (const CarInfo& c : g_cars) {
        if (!c.car || !c.inWorld || !c.model[0] || c.dist > maxDist || c.copModel != (kind == 0)) continue;
        if (kind == 0 && breakerKill) {   // -breakerkill: only once the breaker zone wrecked it, 2 s later (at rest)
            const Wreck* w = nullptr;
            for (const auto& x : g_wrecks) if (x.car == c.car) w = &x;
            if (!w || w->destroyedFor < 2.0f) continue;
        }
        char key[32];
        sprintf_s(key, ";%s;", c.model);
        if (strstr(done, key) || (best && best->dist <= c.dist)) continue;
        best = &c;
    }
    if (!best) return false;
    *car = best->car;
    memcpy(pos3, &best->pos, 12);
    memcpy(heading3, &best->heading, 12);
    strcpy_s(model24, 24, best->model);
    return true;
}

// Test hook (-wrecktest): wrecks the nearest unit within maxDist in front of the camera (as a destroy by damage), so
// hidden runs put wrecks in view. Returns true if one was destroyed.
bool TestWreckNearest(float maxDist) {
    Vec3 cp, cf;
    if (!CameraPos(&cp, &cf)) return false;
    for (size_t i = 0; i < g_cops.size(); ++i) {
        const CarInfo* c = InfoFor(g_cops[i].car);
        const bool crossOnly = SupportTest() == 5;   // NF10: -supporttest 5: Cross, wherever he is
        if (!c || !c->inWorld || (crossOnly && !g_cops[i].leader)) continue;
        Vec3 d = c->pos - cp;
        float l = sqrtf(d.x * d.x + d.y * d.y + d.z * d.z);
        if (crossOnly && l <= maxDist) { DestroyCop(i, "test"); return true; }
        if (l < 4.0f || l > maxDist || (d.x * cf.x + d.y * cf.y + d.z * cf.z) / l < 0.7f) continue;
        DestroyCop(i, "test");
        return true;
    }
    return false;
}

// Test hooks (-dmgzonetest, B28/NF1): the nearest unit within maxDist in front of the camera (view cosine minDot);
// then the highest visual level (2) in one damage zone, through copdamage::Impact as MW's OnImpact would (ratio 2 / the
// zone's VisualScale), so hidden runs show MW's damage parts zone by zone. Test tools, not ports.
void* TestZonePick(float maxDist, float minDot) {
    Vec3 cp, cf;
    if (!CameraPos(&cp, &cf)) return nullptr;
    void* best = nullptr;
    float bestL = maxDist;
    for (size_t i = 0; i < g_cops.size(); ++i) {
        const CarInfo* c = InfoFor(g_cops[i].car);
        if (!c || !c->inWorld) continue;
        Vec3 d = c->pos - cp;
        float l = sqrtf(d.x * d.x + d.y * d.y + d.z * d.z);
        if (l < 4.0f || l > bestL || (d.x * cf.x + d.y * cf.y + d.z * cf.z) / l < minDot) continue;
        best = g_cops[i].car;
        bestL = l;
    }
    return best;
}

bool TestZoneDamage(void* car, int zone) {
    for (const Cop& c : g_cops) {
        if (c.car != car) continue;
        const CarInfo* ci = InfoFor(car);
        copdamage::Impact(car, zone, 2.0f, 1.0f, 0, ci ? &ci->vel.x : nullptr);
        Log("dmgzonetest: unit %d (%s, %.0f m) zone %d", c.unit, ci ? ci->model : "?", ci ? ci->dist : 0.0f, zone);
        return true;
    }
    return false;
}

// Test hook: drives the player car itself (instead of U2's autopilot, which often wouldn't move it) along a road route
// to a node 400-1200 m away, a new one on arrival: the cops' look-ahead law (30 m + 0.7 v), MW's PID steering and
// gas/brake (mw_copai.h) at a test pace of up to 130 km/h, slowed for the sharpest route turn within ~2.5 s
// (45+ deg: 45 km/h, 20-45 deg: 80 km/h) and to 40 km/h when the target point is well off the nose; backing up for
// 1.5 s after 3 s stuck; put on another road after 8 s without progress. (Test tool, not a port.)
// ---- L32: the player's car in a breaker moment (MW EBecomeAICar .. EBecomePlayerCar) ----
// MW NISActivity::Load (0x6F51F0) for a moment fires EBecomeAICar (body 0x640120; single player only): IHumanAI::
// SetAiControl(true) (AIVehicleHuman 0x4291C0: ClearGoal, SetGoal("AIGoalRacer"), EEnableAIPhysics(speed, 1)), then
// IVehicle::GetAIVehiclePtr()->ResetDriveToNav(SELECT_CURRENT_LANE) and IRBVehicle::EnableObjectCollisions(false).
// AIGoalRacer = AIActionRace + AIActionGetUnstuck (nfsmw AIGoal.cpp); AIVehicleHuman::Update then runs
// AIVehicleRacecar::Update (the goal) instead of the human nav upkeep, and QuickGame::ShouldPauseInput (0x6EED40: an
// INIS exists) has the driving controller (controller/drive: Pauseable) disabled and cleared for the whole NIS, so the
// AI alone drives. NISActivity::Release (0x6F7520) fires EBecomePlayerCar (body 0x640250): SetAiControl(false),
// EnableObjectCollisions(true), SetInvulnerability(INVULNERABLE_FROM_CONTROL_SWITCH, 1 s).
// AIActionRace for the player's AI (nfsmw AIActionRace.cpp; Update 0x428720): not pursuit mode (bIsPursuitMode needs the
// AI's own target to be its pursuit's target: the suspect has none), no race route (free roam), so: drive-to nav type 2
// (direction), racing lanes, cookie trail on, no wanted direction; the nav kept AiNavLookAheadTable(fSpeedLimit) = 30 +
// 0.7 x clamp(v, 0, 100) m ahead (UpdateNavPos 0x414960 = wroad::RaceNavPoint); speed = GetPotentialSpeed 0x4141D0's
// non-pursuit branch (= mwai::FleeWantedSpeed: cornering speed on CookieTrailCurvature 0x778910 with the cornering
// table at skill, x AiSpeedScaleTable(skill) x TopSpeedMultiplier, x 1.2 when the pursuit is a jerk: the suspect's AI
// holds its pursuit, AICopManager attaches it to the target), skill = AIVehicleHuman::GetSkill = 1.0; fSpeedLimit ramped
// by GetPotentialAcceleration 0x422080 (x AccelerationMultiplier, x 1.5 for a jerk; catch-up table at
// AIVehicleHuman::GetCatchupCheat = 0 -> 1) = mwai::RaceRamp; drive target = the nav's occluded (corner-cut) point;
// no NOS for a player (`!IsPlayer()`), no turn-around (pursuit mode only); DoDriving(7) = AIVehiclePid's steering /
// gas-brake (0x42A390 / 0x42A0B0, mwai::PursuitDriver: the class AIVehicleRacecar and AIVehiclePursuit share) and the
// reverse rule 0x415140. CheckOffPath (0x414780, AIActionRace's "Physics" task every 0.25 s): a nav over 2 m out of
// bounds is re-placed when a fresh nav at the car (not a connector, not in the cookie trail / path) fits better.
// Potentials (ComputePotentials 0x428450): the players' lowest = the player's own (one player): GripTor / SpeedTor /
// AccelTor of the player's car = U2 stand-ins from PlayerPerf (as RacePotentialsNow's player side).
// aivehicle: the player's car has no MW aivehicle collection: "default" (TopSpeedMultiplier 1.0,
// AccelerationMultiplier 1.0, attributes.bin).
// U2 adaptations (named): the chassis override (SuspensionSimple) = U2's AI-car simulator, sim mode 3 (arrest.cpp); the
// controls go through U2's navigator (SetNavControls) as for the cops, with the cops' pedal-rate and brake-gate
// adaptations of the same MW controllers on U2 physics (UpdateCop, B69 / task 1); the actions run on MW's 0.5 s think
// (review 2026-11-20: the per-frame ramp had the L33 single-frame pull-downs). Not ported:
// AIActionGetUnstuck (its 3 s stuck timer, fGetUnstuckTooLong, can only fire in the last 0.33 s of a 3.33 s shot);
// EnableObjectCollisions(false) / the 1 s INVULNERABLE_FROM_CONTROL_SWITCH for U2's own car-car collisions (U2's
// rigid-body pair test isn't identified); the mod's breaker supports, pieces and props skip the player while it is off.
struct MomentAi {
    bool on = false;
    std::unique_ptr<wroad::Nav> nav;
    mwai::PursuitDriver drv;
    float speedLimit = 0, lastSpeed = 0, accF = 0, stepAcc = 0, heldFrac = 0, heldU = 0, pedal = 0;
    bool revGear = false;
    double began = 0, nextCheck = 0, nextLog = 0;
    // MW runs AIVehicleHuman's actions in its think task every 0.5 s (0x43EF70 -> AIVehicleRacecar 0x43D330 ->
    // AIPerpVehicle 0x43CFF0 -> 0x43ADA0(0.5)); the drive step every tick towards the held target and speed. The ramp's
    // actual acceleration spans the think (as the cops' L33 port fix).
    float thinkT = 0, thinkV = 0, heldWant = 0, heldPotential = 0, heldCurv = 0;
    float heldTgt[2] = {};
    bool thought = false;
    bool raceGoal = false;      // B114: driving a path to the race route's point `goal`
    float goal[2] = {};
    int resets = 0;
} g_momentAi;
constexpr float kMomentAiSkill = 1.0f;          // AIVehicleHuman::GetSkill
constexpr float kPlayerTopSpeedMult = 1.0f;     // aivehicle/default TopSpeedMultiplier
constexpr float kPlayerAccelMult = 1.0f;        // aivehicle/default AccelerationMultiplier

// GripTor / SpeedTor of the player's car (U2 stand-ins, as RacePotentialsNow): the players' lowest = its own.
mwai::RacePotentials PlayerRacePotentials() {
    mwai::RacePotentials r(mwai::kCopPlanners[0]);
    const Perf& sp = PlayerPerf();
    if (!sp.ok || sp.staticGrip <= 0.0f) return r;
    const float df = speedbreaker::PlayerDownforcePerMps();
    r.startGrip = sp.staticGrip;
    r.endGrip = sp.staticGrip * (1.0f + df * sp.top / 9.81f);
    r.top = sp.top;
    return r;
}

// B114 (GitHub issue 5): in a race MW's AIActionRace::Update (0x428720) asks for a path (FindPath 0x788F30) from its nav to
// the vehicle's AITarget (position +0x10, direction +0x20: the race's next point) and drives that path (nav type 3); without
// it the AI just follows the road it faces and could leave the race route or turn round. U2 adaptation (named): U2's races
// have no such target, so it is the point of U2's race route kRaceTargetAhead metres past the player's race distance.
// U2's route: [0x88F2BE] race with route distances, [0x88F2BC] circuit, [0x88F2B0] lap length; node +8 = distance along
// the race, flag bit 27 = on the race route; bank +0x70 bit 1 = the bank runs against the race (its node directions
// +0x18 / +0x1A too: checked in the route files); car +0x8FC = its race distance (99999 none). Farther than the nav's
// look-ahead (30 + 0.7 x 100 m) plus a think's travel, near enough that the shortest way there is the race route.
constexpr float kRaceTargetAhead = 200.0f;
bool RaceTarget(void* car, const Vec3& from, Vec3* at, Vec3* dir) {
    __try {
        if (!Read<BYTE>(0x88F2BE)) return false;
        const float mine = ReadAt<float>(car, 0x8FC), lap = Read<float>(0x88F2B0);
        if (!(mine > -1000.0f && mine < 90000.0f)) return false;
        const bool circuit = Read<BYTE>(0x88F2BC) != 0 && lap > 1.0f;
        float bestErr = 1e9f, bestD = 1e9f;
        const int nb = Read<int>(0x88D218);
        for (int b = 0; b < nb && b < 4096; ++b) {
            BYTE* bank = Read<BYTE*>(0x88D21C + b * 4);
            if (!bank) continue;
            const bool against = (ReadAt<DWORD>(bank, 0x70) & 2) != 0;
            const int n = ReadAt<short>(bank, 0x34);
            for (int i = 0; i < n; ++i) {
                const BYTE* nd = bank + 0x8C + i * 0x38;
                if (!(ReadAt<DWORD>(nd, 0xC) & 0x8000000)) continue;
                float ahead = ReadAt<float>(nd, 8) - mine;
                if (circuit) ahead -= lap * floorf(ahead / lap + 0.5f);
                if (ahead <= 0.0f) continue;
                const Vec3 p{ReadAt<float>(nd, 0), ReadAt<float>(nd, 4), ReadAt<short>(nd, 0x12) / 8.0f};
                const float err = std::max(fabsf(ahead - kRaceTargetAhead), 15.0f), d = Len2D(p - from);   // (parallel roads: the nearer)
                if (err > bestErr || (err == bestErr && d >= bestD)) continue;
                const float dx = ReadAt<short>(nd, 0x18), dy = ReadAt<short>(nd, 0x1A), l = hypotf(dx, dy);
                if (l < 1.0f) continue;
                const float sgn = against ? -1.0f : 1.0f;
                bestErr = err; bestD = d; *at = p; *dir = Vec3{dx / l * sgn, dy / l * sgn, 0};
            }
        }
        return bestErr < 1e8f;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

bool MomentAiBegin() {
    MomentAi& m = g_momentAi;
    m = MomentAi{};
    void* car = g_playerCar;
    BYTE* rb = car ? RigidBody(car) : nullptr;
    if (!car || !rb || !wroad::Loaded()) { Log("NF11 moment AI: not started (car %p, body %p, road net %d)", car, rb, int(wroad::Loaded())); return false; }
    const float* pos = reinterpret_cast<const float*>(static_cast<BYTE*>(car) + 0x60);
    const float* row = reinterpret_cast<const float*>(rb + kRbMatrix);
    const float* vel = reinterpret_cast<const float*>(rb + kRbVelocity);
    const float fl = hypotf(row[0], row[1]);
    const float hx = fl > 0.05f ? row[0] / fl : 1.0f, hy = fl > 0.05f ? row[1] / fl : 0.0f;
    const float spd = vel[0] * hx + vel[1] * hy;
    m.nav = std::make_unique<wroad::Nav>();
    wroad::Nav& nav = *m.nav;
    nav.mode = 4;                       // human (0x43A9A0)
    nav.width = CarHalfWidth(car);
    float P[3], F[3];
    ToMWv(pos[0], pos[1], pos[2], P);
    ToMWv(hx, hy, 0.0f, F);
    // AIActionRace::BeginAction (0x42EF90): type 2, racing lanes, cookie trail on and restarted, ResetDriveToNav(2);
    // fSpeedLimit = max(speed, 0), mLastSpeed = speed
    nav.navType = 2;
    nav.laneSel = 0;
    nav.EnableBuffer(true);
    nav.ClearBuffer();
    nav.PushPoint(3.0f);
    nav.ResetDriveTo(P, F, 2);
    // then EBecomeAICar: ResetDriveToNav(SELECT_CURRENT_LANE)
    nav.ResetDriveTo(P, F, 1);
    m.speedLimit = std::max(spd, 0.0f);
    m.lastSpeed = spd;
    m.thinkV = spd;
    m.on = true;
    m.began = g_now;
    m.nextCheck = g_now + 0.25;
    const mwai::RacePotentials pot = PlayerRacePotentials();
    Log("NF11 moment AI: MW EBecomeAICar - AIGoalRacer drives the player's car (nav %s, segment %d, lane offset %+.1f m, %.0f km/h; "
        "potentials grip %.2f -> %.2f, top %.0f km/h%s)", nav.valid ? "on the road" : "NOT on a road", nav.seg, nav.laneOff,
        spd * 3.6f, pot.startGrip, pot.endGrip, pot.top * 3.6f, g_jerk.on ? ", jerk" : "");
    return true;
}

void MomentAiEnd(const char* why) {
    MomentAi& m = g_momentAi;
    if (!m.on) return;
    Log("NF11 moment AI: MW EBecomePlayerCar after %.2f s (%s): AI control off, %d nav re-placements", g_now - m.began, why, m.resets);
    m = MomentAi{};
}

void MomentAiDrive(float dt) {
    MomentAi& m = g_momentAi;
    if (!m.on || !arrest::MomentAiDriving() || dt <= 0.0f || dt > 0.2f) return;
    void* car = g_playerCar;
    BYTE* rb = car ? RigidBody(car) : nullptr;
    if (!rb || !m.nav) return;
    wroad::Nav& nav = *m.nav;
    const float* pos = reinterpret_cast<const float*>(static_cast<BYTE*>(car) + 0x60);
    const float* row = reinterpret_cast<const float*>(rb + kRbMatrix);
    const float* vel = reinterpret_cast<const float*>(rb + kRbVelocity);
    const float fl = hypotf(row[0], row[1]);
    if (fl < 0.05f) return;
    const float hx = row[0] / fl, hy = row[1] / fl;
    const float spd = vel[0] * hx + vel[1] * hy;
    const float speed3d = sqrtf(vel[0] * vel[0] + vel[1] * vel[1] + vel[2] * vel[2]);
    float P[3], V[3], F[3];
    ToMWv(pos[0], pos[1], pos[2], P);
    ToMWv(vel[0], vel[1], vel[2], V);
    ToMWv(hx, hy, 0.0f, F);
    // CheckOffPath (0x414780), every 0.25 s
    if (g_now >= m.nextCheck) {
        m.nextCheck = g_now + 0.25;
        if (nav.valid && nav.margin > 2.0f) {   // fAINavOutOfBounds
            wroad::Nav fresh;
            fresh.navType = 2;
            fresh.mode = nav.mode;
            fresh.laneSel = nav.laneSel;
            fresh.width = nav.width;
            fresh.EnableBuffer(nav.hasBuffer);
            fresh.PlaceAt(P, F, false, 1.0f);
            if (fresh.valid && !(wroad::Seg(fresh.seg).flags & wroad::kSegConnector) && !nav.InBuffer(fresh.seg, false) && !nav.InPath(fresh.seg)) {
                fresh.Update(false, P, V);
                if (fresh.margin < nav.margin) {
                    nav.ResetDriveTo(P, F, 2);
                    nav.navType = 2;
                    nav.Advance(30.0f + 0.7f * Clamp(speed3d, 0.0f, 100.0f), F, 0.0f);
                    nav.Update(true, P, V);
                    ++m.resets;
                }
            }
        }
    }
    // The think (every 0.5 s, see MomentAi): AIActionRace::Update - nav, target, potential speed, the ramp over the
    // think's span (actual acceleration = (speed - speed at the last think) / span) - held for the drive steps between.
    if (g_mode == Mode::Idle) wroad::PathFinderService(1.0f);   // (UpdatePursuit runs it during a pursuit)
    m.thinkT += dt;
    if (!m.thought || m.thinkT >= 0.5f) {
        const float span = m.thinkT;
        if (!nav.valid) nav.ResetDriveTo(P, F, 2);
        // racing lanes, the nav L ahead (UpdateNavPos) with the cars near it avoided (0x776600(1))
        nav.laneSel = 0;
        const float look = 30.0f + 0.7f * Clamp(m.speedLimit, 0.0f, 100.0f);
        wroad::NavCar self{}, nearCars[32];
        const int nearCount = NavCarOf(car, &self) ? NavCarsNear(car, pos, nearCars, 32) : 0;
        nav.self = nearCount > 0 ? &self : nullptr;
        nav.others = nearCars;
        nav.otherCount = nearCount;
        float G[3] = {0, 0, 0};   // desired_direction = kZero without a route
        Vec3 goal{}, goalDir{};
        m.raceGoal = RaceTarget(car, Vec3{pos[0], pos[1], pos[2]}, &goal, &goalDir);
        if (m.raceGoal) {   // B114: MW's race branch, a path to the target
            float GA[3], GD[3];
            ToMWv(goal.x, goal.y, goal.z, GA);
            ToMWv(goalDir.x, goalDir.y, 0.0f, GD);
            m.goal[0] = goal.x; m.goal[1] = goal.y;
            // U2 adaptation: the first search runs at once (0x788FA0, MW's blocking FindPath) instead of over the next
            // ticks: the shot is only 3 s long
            if (!m.thought) wroad::FindPathNow(nav, GA, GD);
            else if (!wroad::PathPending(nav)) wroad::FindPath(nav, GA, GD);
            const float gl = std::max(hypotf(goal.x - pos[0], goal.y - pos[1]), 1e-3f);
            ToMWv((goal.x - pos[0]) / gl, (goal.y - pos[1]) / gl, 0.0f, G);
        }
        wroad::RaceNavPoint(nav, P, V, look, G);
        nav.self = nullptr;
        nav.others = nullptr;
        nav.otherCount = 0;
        const float* aimAt = nav.hasBuffer && (nav.sideL || nav.sideR) ? nav.aim : nav.pos;
        const Vec3 tgt = FromMW(aimAt);
        m.heldTgt[0] = tgt.x; m.heldTgt[1] = tgt.y;
        m.heldCurv = nav.Curvature(P, V);
        const mwai::RacePotentials pot = PlayerRacePotentials();
        m.heldPotential = nav.atEnd ? 0.0f : mwai::FleeWantedSpeed(m.heldCurv, kMomentAiSkill, pot, kPlayerTopSpeedMult, g_jerk.on);
        const Perf& sp = PlayerPerf();
        const float accelV = std::max(spd, m.speedLimit);
        const float accel = std::max((sp.ok ? AccelTor(sp, accelV) : mwai::CopAccelAt(accelV)) * kPlayerAccelMult * (g_jerk.on ? 1.5f : 1.0f) *
                                     mwai::Table2(0.65f, 1.0f, kMomentAiSkill) - 9.81f * row[2], 0.0f);
        if (m.thought && span > 0.0f) {
            float rampAccel = (spd - m.thinkV) / span;
            if (rampAccel < 0.0f && m.pedal < 0.0f) rampAccel = 0.0f;   // U2 adaptation (B69): no pull-down while braking
            mwai::RaceRamp(m.speedLimit, m.heldPotential, spd, rampAccel, accel, kMomentAiSkill, span);
        }
        m.heldWant = m.speedLimit;   // drive speed (need_to_stop false, no turn-around outside pursuit mode)
        m.thinkV = spd;
        m.thinkT = 0.0f;
        m.thought = true;
    }
    m.lastSpeed = spd;
    const float want = m.heldWant;
    // DoDriving(7): reverse rule 0x415140, then AIVehiclePid steering / gas-brake on MW's drive step (DriveStep()), towards the held target
    float dx = m.heldTgt[0] - pos[0], dy = m.heldTgt[1] - pos[1];
    const float dl = hypotf(dx, dy);
    if (dl > 1e-3f) { dx /= dl; dy /= dl; } else { dx = hx; dy = hy; }
    if (m.revGear || spd < 15.0f) {
        const float dot = dx * hx + dy * hy;
        if (m.revGear && dot > 0.0f) m.revGear = false;
        else if (!m.revGear && dot < -0.707f) m.revGear = true;
    }
    const float simNow = float(*reinterpret_cast<int*>(kSimTicks)) / 4000.0f;
    const float kStep = DriveStep();
    m.stepAcc = std::min(m.stepAcc + dt, kDriveBacklog);
    while (m.stepAcc >= kStep) {
        m.stepAcc -= kStep;
        m.heldFrac = m.drv.Steer(hx, hy, dx, dy, speed3d, spd, std::max(want, 0.0f), m.revGear, kStep, simNow);
        m.heldU = m.drv.GasBrake(spd, std::max(want, 0.0f), m.revGear, kStep);
    }
    float frac = m.heldFrac, u = m.heldU;
    if (u < m.pedal && spd < want) { m.pedal = std::max(u, m.pedal - 4.0f * dt); u = m.pedal; }   // U2 adaptation (task 1)
    else m.pedal = u;
    const float gas = std::max(u, 0.0f), brake = std::max(-u, 0.0f);
    SetNavControls(car, gas, brake, 0.0f, frac * 0.7853982f * g_cfg.copSteerSign, m.revGear);
    if (g_now >= m.nextLog) {
        m.nextLog = g_now + 0.25;
        const Vec3 np = FromMW(nav.pos);
        Log("NF11 moment AI: +%.2f s car %.1f %.1f %.0f km/h heading %.0f deg; nav seg %d lane %+.1f %.0f m ahead (%s), curvature %.4f; "
            "potential %.0f km/h, drive speed %.0f km/h; steer %+.2f gas %.2f brake %.2f%s; %s %.0f %.0f, nav type %d", g_now - m.began, pos[0], pos[1],
            spd * 3.6f, atan2f(hy, hx) * 57.29578f, nav.seg, nav.laneOff, hypotf(np.x - pos[0], np.y - pos[1]),
            "held think target", m.heldCurv, m.heldPotential * 3.6f, want * 3.6f, frac, gas, brake,
            m.revGear ? ", reverse" : "", m.raceGoal ? "race target" : "no race target", m.goal[0], m.goal[1], nav.navType);
    }
}

void TestDrivePlayer(float dt) {
    static std::vector<roads::Point> route;
    static int goal = -1;
    static mwai::PursuitDriver drv;
    static float stuck = 0, reverseFor = 0, noProgress = 0;
    static double nextPlan = 0;
    if (photomode::Active()) return;   // NF17: the world is held; the car standing still isn't stuck
    if (!g_playerCar || !roads::Loaded() || dt <= 0 || dt > 0.2f || g_forceStop) return;   // (NF2: bust force stop)
    if (arrest::MomentActive()) return;   // L32: MW's AI drives the car in a breaker moment (MomentAiDrive)
    BYTE* car = static_cast<BYTE*>(g_playerCar);
    // The player's simulator in real play is PhysMov 0x5B5CC0 (mode 1); this tool's placement (0x5F52C0 via the spawn helper) leaves the
    // car in mode 3 (MeloMvr, tyre pass 0x5A38E0). -melomvr keeps the old mode 3 test car.
    static const bool physmov = strstr(GetCommandLineA(), "-melomvr") == nullptr;
    if (physmov && ReadAt<int>(car, kCarSimMode) == SIM_PHYSICS && PhysicsAvailable(car)) SetSimMode(car, 1);
    BYTE* rb = RigidBody(car);
    if (!rb) return;
    const float* pos = reinterpret_cast<const float*>(car + 0x60);
    const float* row = reinterpret_cast<const float*>(rb + kRbMatrix);
    const float* vel = reinterpret_cast<const float*>(rb + kRbVelocity);
    float fl = hypotf(row[0], row[1]);
    if (fl < 0.05f) return;
    float hx = row[0] / fl, hy = row[1] / fl, spd = vel[0] * hx + vel[1] * hy;
    if (route.size() < 2 || g_now > nextPlan) {
        nextPlan = g_now + 3.0;
        int from = roads::Nearest(pos[0], pos[1], 250.0f);
        // a new goal on arrival, or when the route ahead runs into a wall / locked-area barrier (up to 20 tries)
        bool blocked = goal >= 0 && from >= 0 && roads::FindPath(from, goal, route) && RouteBlocked(route, 300.0f);
        if (blocked) Log("autotest: test route runs into a barrier: new goal");
        if (goal < 0 || blocked || hypotf(roads::NodePos(goal).x - pos[0], roads::NodePos(goal).y - pos[1]) < 40.0f) {
            for (int t = 0; t < 100; ++t) {
                int g = int(Rand01() * roads::NodeCount()) % std::max(roads::NodeCount(), 1);
                float d = hypotf(roads::NodePos(g).x - pos[0], roads::NodePos(g).y - pos[1]);
                if (d <= 400.0f || d >= 1200.0f) continue;
                goal = g;
                if (from < 0 || t >= 20 || !roads::FindPath(from, g, route) || !RouteBlocked(route, 300.0f)) break;
            }
        }
        if (from < 0 || goal < 0 || !roads::FindPath(from, goal, route)) route.clear();
    }
    if (route.size() < 2) return;
    size_t seg = 0;
    float bt = 0, bd = 1e9f;
    for (size_t i = 0; i + 1 < route.size() && i < 16; ++i) {
        float ax = route[i].x, ay = route[i].y, sx = route[i + 1].x - ax, sy = route[i + 1].y - ay, l2 = sx * sx + sy * sy;
        float t = l2 > 0.01f ? Clamp(((pos[0] - ax) * sx + (pos[1] - ay) * sy) / l2, 0.0f, 1.0f) : 0.0f;
        float d = hypotf(ax + sx * t - pos[0], ay + sy * t - pos[1]);
        if (d < bd) { bd = d; seg = i; bt = t; }
    }
    float look = 30.0f + 0.7f * Clamp(spd, 0.0f, 100.0f);
    float cx = route[seg].x + (route[seg + 1].x - route[seg].x) * bt, cy = route[seg].y + (route[seg + 1].y - route[seg].y) * bt;
    float tx = cx, ty = cy;
    for (size_t i = seg + 1; i < route.size(); ++i) {
        float bx = route[i].x, by = route[i].y;
        if (hypotf(bx - pos[0], by - pos[1]) >= look) {
            float ddx = bx - cx, ddy = by - cy, ax2 = cx - pos[0], ay2 = cy - pos[1];
            float qa = ddx * ddx + ddy * ddy, qb = 2.0f * (ddx * ax2 + ddy * ay2), qc = ax2 * ax2 + ay2 * ay2 - look * look;
            float disc = qb * qb - 4.0f * qa * qc;
            float t = qa > 1e-4f && disc >= 0.0f ? Clamp((sqrtf(disc) - qb) / (2.0f * qa), 0.0f, 1.0f) : 1.0f;
            tx = cx + ddx * t; ty = cy + ddy * t;
            break;
        }
        cx = bx; cy = by; tx = cx; ty = cy;
    }
    float dx = tx - pos[0], dy = ty - pos[1], dl = hypotf(dx, dy);
    if (dl < 0.5f) return;
    dx /= dl; dy /= dl;
    float cosA = hx * dx + hy * dy;
    float turn = 0.0f;   // the sharpest turn between route segments within ~2.5 s at the current speed
    {
        float reach = 40.0f + 2.5f * Clamp(spd, 0.0f, 60.0f), run = 0.0f;
        for (size_t i = seg + 1; i + 1 < route.size() && run < reach; ++i) {
            float ax = route[i].x - route[i - 1].x, ay = route[i].y - route[i - 1].y;
            float bx = route[i + 1].x - route[i].x, by = route[i + 1].y - route[i].y;
            float la = hypotf(ax, ay), lb = hypotf(bx, by);
            run += la;
            if (la < 0.5f || lb < 0.5f) continue;
            turn = std::max(turn, acosf(Clamp((ax * bx + ay * by) / (la * lb), -1.0f, 1.0f)));
        }
    }
    float want = turn > 0.785f ? 12.5f : turn > 0.35f ? 22.0f : 36.0f;
    if (cosA < 0.85f) want = 11.0f;
    static const bool rbFast = strstr(GetCommandLineA(), "-rbfast") || strstr(GetCommandLineA(), "-fastsuspect");   // keeps the speed above MW's collapse speed (-fastsuspect: the same fast suspect without -rbfast's formations, B69 catch-up test)
    if (rbFast) {
        want = turn > 0.785f ? 20.0f : turn > 0.35f ? 30.0f : 50.0f;
        // Above heat 5's CollapseSpeed through traffic and cop contacts: on a straight, momentum scaled up to 125 km/h (test tool).
        // -noboost (B91, hidden): the same targets without this scaling, so the suspect gains speed only by its own
        // engine (the cops' limiter is fed that car's real acceleration; the scaling's ~2 x speed per s outran it).
        static const bool noBoost = strstr(GetCommandLineA(), "-noboost") != nullptr;
        if (!noBoost && turn < 0.35f && cosA > 0.95f && spd > 15.0f && spd < 34.7f) {
            float* momentum = reinterpret_cast<float*>(rb + kRbMomentum);
            const float k = std::min(1.0f + dt * 2.0f, 34.7f / spd);
            for (int i = 0; i < 3; ++i) momentum[i] *= k;
        }
    }
    if (fabsf(spd) < 1.0f && reverseFor <= 0.0f) stuck += dt; else stuck = 0.0f;
    if (stuck > 3.0f) { stuck = 0.0f; reverseFor = 1.5f; }
    noProgress = fabsf(spd) < 2.0f ? noProgress + dt : 0.0f;
    if (noProgress > 8.0f) {
        noProgress = 0.0f; route.clear(); goal = -1;
        Log("autotest: player car stuck for 8 s: putting it on another road");
        TestPutPlayerOnRoad(60.0f, 150.0f);
        return;
    }
    bool rev = reverseFor > 0.0f;
    if (rev) reverseFor -= dt;
    const float simNow = float(*reinterpret_cast<int*>(kSimTicks)) / 4000.0f;
    float speed3d = sqrtf(vel[0] * vel[0] + vel[1] * vel[1] + vel[2] * vel[2]);
    float frac = drv.Steer(hx, hy, dx, dy, speed3d, spd, want, rev, dt, simNow);
    float u = drv.GasBrake(spd, rev ? 3.0f : want, rev, dt);
    SetNavControls(car, std::max(u, 0.0f), std::max(-u, 0.0f), 0.0f, frac * 0.7853982f * g_cfg.copSteerSign, rev);
}
bool TestCoastReady() {
    if (g_speed < 5.0f) return false;
    for (const auto& c : g_cops)
        if (c.dist < 20.0f && fabsf(c.z - g_playerPos.z) < 1.5f) return true;
    return false;
}
void TestStopPlayer(bool coast) {
    if (!g_playerCar || g_forceStop) return;
    SetNavControls(g_playerCar, 0.0f, coast ? 0.0f : 1.0f, 0.0f, 0.0f, false);
    static double nextCoastLog = 0;
    if (coast && g_now >= nextCoastLog) {
        nextCoastLog = g_now + 1.0;
        float nearest = 9999.0f;
        for (const auto& c : g_cops) nearest = std::min(nearest, c.dist);
        Log("coast test: player gas 0 brake 0 speed %.2f km/h nearest %.1f m bust %.2f heat %d", Kmh(), nearest, g_bustTimer, g_heat);
    }
}
unsigned long* TrafficHideOriginal() { return &g_origTrafficHide; }

void __cdecl HudPassHook() {
    if (IDirect3DDevice9* dev = Read<IDirect3DDevice9*>(kD3DDevice)) {
        g_inScenePass = true;
        // U2's frame tail has no depth surface bound (live12: breakers through walls); U2 keeps the device's depth
        // surface at 0x870854 (GetDepthStencilSurface in 0x5BA780), the one bound at Present, where walls occluded them
        overlay::RenderWorldInScene(dev, &InSceneWorld, Read<IDirect3DSurface9*>(kU2DepthSurface));
        pursuitcam::ReapplyHudHidden();   // B106
        visualtreatment::Render(dev);   // P16 / NF3 / NF14: MW's screen treatment on the finished world, under U2's HUD
    }
    reinterpret_cast<void(__cdecl*)()>(g_origHudPass)();
}
unsigned long* HudPassOriginal() { return &g_origHudPass; }

// B120: U2's race-over message (its HUD update 0x4C7F00, default case 0x4C83B8 -> 0x50C900(text, hash)): a bust (result 2)
// has only the placeholder 0xA074449F there. The player's lost race says MW's word for it (0x532B5186 "BUSTED").
DWORD g_origRaceOverText = 0x50C900;
void __cdecl RaceOverTextHook(void* text, unsigned hash) {
    if (g_raceFailed && text) {
        const char* s = mwhud::Str(0x532B5186);
        if (!*s) s = mwhud::Str(0x9BB9CCC3);
        reinterpret_cast<int(__cdecl*)(void*, const char*, ...)>(0x537BE0)(text, "%s", *s ? s : "BUSTED");
        return;
    }
    reinterpret_cast<void(__cdecl*)(void*, unsigned)>(g_origRaceOverText)(text, hash);
}
unsigned long* RaceOverTextOriginal() { return &g_origRaceOverText; }

// MW's chassis (SuspensionRacer, speed.exe 0x6AA020) sums the tyres' torque on the body and scales its yaw part (about
// the body's up axis) by tires.YAW_SPEED before applying it; driver class 1 (traffic) gets x1.6 (0x8AAD98). MW's
// tires/cops YAW_SPEED is 0.65, so cop cars turn less sharply from tyre forces than U2's own tyres make them (they
// weaved on straights at speed). U2's tyre pass 0x5A38E0 (fastcall, wheel system; +0x14 = rigid body) adds each
// tyre's force through 0x59BB00 into the body's force (+0x110) and torque (+0x120) sums, so the torque it added is
// taken and its yaw part scaled the same way, for the cop cars only. (MW's tires YAW_CONTROL isn't ported: its use
// wasn't found.)
constexpr float kMwCopYawSpeed = 0.65f;   // attributes.bin tires/cops YAW_SPEED
DWORD g_origBodyContact = 0;
void __fastcall BodyContactHook(BYTE* self, void* edx, float* point, float* impulse) {
    __try {
        BYTE* pair = *reinterpret_cast<BYTE**>(self + 0x64);
        BYTE* sideA = *reinterpret_cast<BYTE**>(pair + 0x238);
        BYTE* sideB = *reinterpret_cast<BYTE**>(pair + 0x23C);
        const void* a = sideA ? *reinterpret_cast<void**>(sideA + 0x130) : nullptr;
        const void* b = sideB ? *reinterpret_cast<void**>(sideB + 0x130) : nullptr;
        const float mag = sqrtf(impulse[0] * impulse[0] + impulse[1] * impulse[1] + impulse[2] * impulse[2]);
        if (mag > 0.0f && g_playerCar && (a == g_playerCar || b == g_playerCar)) {
            BodyContact& k = g_contacts[g_contactNext];
            g_contactNext = (g_contactNext + 1) % 16;
            k.a = a; k.b = b; k.mag = mag; k.at = GetTickCount();
            k.point = Vec3{point[0], point[1], point[2]};
            k.impulse = Vec3{impulse[0], impulse[1], impulse[2]};
            static int logs = 0;
            if (logs < 3) { ++logs; Log("B60 contact: cars %p %p (player %p), impulse %.0f", a, b, g_playerCar, mag); }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
    reinterpret_cast<void(__fastcall*)(BYTE*, void*, float*, float*)>(g_origBodyContact)(self, edx, point, impulse);
}
unsigned long* BodyContactOriginal() { return &g_origBodyContact; }

DWORD g_origTyreForces = 0;
void __fastcall TyreForcesHook(BYTE* wheels) {
    BYTE* rb = nullptr;
    float before[3] = {}, forceBefore[3] = {};
    void* car = nullptr;
    const mwdrive::CopDrivetrain* drive = nullptr;
    __try {
        BYTE* body = *reinterpret_cast<BYTE**>(wheels + 0x14);
        for (int i = 0; i < g_copBodyCount; ++i)
            if (g_copBodies[i] == body) {
                rb = body; memcpy(before, rb + 0x120, sizeof(before)); memcpy(forceBefore, rb + 0x110, sizeof(forceBefore));
                car = g_copBodyCars[i]; drive = g_copBodyDrive[i];
                break;
            }
    } __except (EXCEPTION_EXECUTE_HANDLER) { rb = nullptr; }
    if (rb) __try {   // L32: wheels on the ground (see g_copWheelsOn)
        int on = 0;
        for (int w = 0; w < 4; ++w) on += *reinterpret_cast<const int*>(wheels + 0x60 + 4 * w) != 0;
        g_copWheelsOn[rb] = WheelsOn{on, GetTickCount()};
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
    // B91: MW's racer tyres / drivetrain on the cop cars instead of U2's tyre pass (mwchassis.cpp; -u2tyres = U2's pass)
    bool mwTyres = false;
    if (rb && car && drive && mwchassis::On()) __try {
        mwTyres = mwchassis::TyrePass(wheels, ReadAt<BYTE*>(car, 0x30), *drive);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        mwTyres = false;
        static int fails = 0;
        if (fails < 3) { ++fails; Log("B91: MW tyre pass exception on body %p - U2's pass used", rb); }
    }
    if (!mwTyres) {
        speedbreaker::BeforeTyres(wheels);   // NF14: MW's Speedbreaker handling on the player's tyres
        reinterpret_cast<void(__fastcall*)(BYTE*)>(g_origTyreForces)(wheels);
        speedbreaker::AfterTyres(wheels);
    }
    if (rb && g_stepProbeCar && rb == RigidBody(g_stepProbeCar)) __try {
        // -stepprobe: what the tyre pass worked with (wheel system = the physics the navigator copy fills): gas +0x128,
        // brake +0x12C, per wheel roll speed +0x20.., load +0x50.., longitudinal slip velocity +0x90 (stride 8)
        auto F = [&](int off) { return *reinterpret_cast<const float*>(wheels + off); };
        Log("STEPTYRE sim %d gas %.2f brake %.2f | roll %.2f %.2f %.2f %.2f | load %.0f %.0f %.0f %.0f | slip %+.2f %+.2f %+.2f %+.2f",
            *reinterpret_cast<int*>(kSimTicks), F(0x128), F(0x12C), F(0x20), F(0x24), F(0x28), F(0x2C), F(0x50), F(0x54), F(0x58),
            F(0x5C), F(0x90), F(0x98), F(0xA0), F(0xA8));
        // body: inverse mass +0x168, velocity +0xA0, the force the tyre pass added (+0x110 sum, after - before)
        const float* f = reinterpret_cast<const float*>(rb + 0x110);
        const float* v = reinterpret_cast<const float*>(rb + kRbVelocity);
        Log("STEPBODY sim %d invmass %.6f vel %.3f %.3f %.3f | tyre force %.1f %.1f %.1f | force sum %.1f %.1f %.1f",
            *reinterpret_cast<int*>(kSimTicks), *reinterpret_cast<const float*>(rb + kRbInvMass), v[0], v[1], v[2],
            f[0] - forceBefore[0], f[1] - forceBefore[1], f[2] - forceBefore[2], f[0], f[1], f[2]);
        if (mwTyres) mwchassis::ProbeLog(rb);
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
    if (!rb) return;
    __try {
        float* torque = reinterpret_cast<float*>(rb + 0x120);
        const float* up = reinterpret_cast<const float*>(rb + kRbMatrix + 0x20);   // third orientation row
        float yaw = 0;
        for (int k = 0; k < 3; ++k) yaw += (torque[k] - before[k]) * up[k];
        for (int k = 0; k < 3; ++k) torque[k] += (kMwCopYawSpeed - 1.0f) * yaw * up[k];
        static int logged = 0;
        if (logged < 3 && fabsf(yaw) > 1.0f) { ++logged; Log("cop tyre yaw torque %.0f scaled to %.0f (MW YAW_SPEED)", yaw, yaw * kMwCopYawSpeed); }
        if (mwTyres) mwchassis::AfterYaw(rb);
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
}
unsigned long* TyreForcesOriginal() { return &g_origTyreForces; }

// Diagnostic (fix 5, unit 74 moved 180 m in ~1 s): logs U2 code that resets a manager car (Car::Reset 0x5F52C0) with
// its caller; behaviour unchanged.
DWORD g_origCarReset = 0;
unsigned long* CarResetOriginal() { return &g_origCarReset; }
void __fastcall CarResetHook(void* car, void* edx, const float* pos, float speed, int heading) {
    if (!g_modReset && Managed(car)) {
        const CarInfo* ci = InfoFor(car);
        Log("U2 resets manager car %p (caller %p) from %.0f %.0f %.1f to %.0f %.0f %.1f, speed %.1f", car, _ReturnAddress(),
            ci ? ci->pos.x : 0.0f, ci ? ci->pos.y : 0.0f, ci ? ci->pos.z : 0.0f, pos[0], pos[1], pos[2], speed);
    }
    reinterpret_cast<void(__thiscall*)(void*, const float*, float, int)>(g_origCarReset)(car, pos, speed, heading);
}

// MW's police are never teleported by the traffic system: a pursuing unit stays where it is driving.
void __fastcall PlaceOnRoadHook(void* car, void* edx, int a2, int a3, int a4, int a5, float a6, int a7, int a8, int a9) {
    size_t k;
    for (auto& f : g_fleeingCops) if (f.car == car) return;   // driven by the mod like a unit
    if (g_mode != Mode::Idle && FindCopIndex(car, &k)) {
        static void* lastCar = nullptr;
        static double lastLog = -100;
        if (car != lastCar || g_now - lastLog > 5.0) {
            Log("kept unit %d in place: U2 tried to move it onto a road (caller %p)", g_cops[k].unit, _ReturnAddress());
            lastCar = car;
            lastLog = g_now;
        }
        return;
    }
    reinterpret_cast<void(__fastcall*)(void*, void*, int, int, int, int, float, int, int, int)>(g_origPlaceOnRoad)(
        car, edx, a2, a3, a4, a5, a6, a7, a8, a9);
}

void __fastcall SetSimModeHook(void* car, void*, unsigned mode) {
    __try {
        // Which simulator the player's car runs: 0x5F46A0 mode 1 PhysMov 0x5B5CC0 (Engine, per-wheel tyres), 3 MeloMvr
        // 0x5B6D00 (tyre pass 0x5A38E0), 5 NISMvr 0x5B6FC0 (tyre pass 0x5AB540).
        static int playerModeLogs = 0, lastPlayerMode = -1;
        const int was = ReadAt<int>(car, kCarSimMode);
        if (car == g_playerCar && playerModeLogs < 40 && (was != lastPlayerMode || int(mode) != was)) {
            if (int(mode) != lastPlayerMode || was != lastPlayerMode) {
                ++playerModeLogs;
                Log("player sim mode %d -> %u (caller %p, driver %d, player+0x9A8 %d, 0x89008C %d)", was, mode, _ReturnAddress(), CarDriverType(car),
                    int(ReadAt<char>(ReadAt<BYTE*>(car, 0x18), 0x9A8)), Read<int>(0x89008C));
            }
            lastPlayerMode = int(mode);
        }
        // U2 drops traffic to the lane follower (4) or its simple mode 2 away from the action; mode 0 takes a
        // car out of play and is left alone (the unit then drops out of the pursuit)
        // Patrols too: DrivePatrol needs a rigid body, and a patrol left in the lane follower jumped along U2's lanes,
        // got reset by U2's manager and was recruited without a body, then dropped (live test 6, 17:02).
        if ((mode == SIM_LANE || mode == 2) && g_cfg.copDriver) {
            const bool unit = std::any_of(g_cops.begin(), g_cops.end(), [car](const Cop& c) { return c.car == car; });
            // NF6: roadblock cars too (U2 adaptation as for patrols: in the lane follower they'd drive off along the lanes)
            const bool roadblock = IsRoadblockCar(car);
            if (unit || IsPatrol(car) || roadblock) {
                const bool keep = PhysicsAvailable(car);
                if (!unit && !roadblock) {
                    static void* lastCar;
                    static double lastLog;
                    if (car != lastCar || g_now - lastLog > 5.0) {
                        lastCar = car; lastLog = g_now;
                        Log("patrol %p: U2 sets sim mode %u (caller %p), %s", car, mode, _ReturnAddress(),
                            keep ? "kept in physics" : "no collision loaded: left to U2");
                    }
                }
                if (keep) mode = SIM_PHYSICS;
            }
        }
        if (mode == SIM_FROZEN)   // B7 diagnostic: who freezes units
            for (auto& c : g_cops)
                if (c.car == car) {
                    Log("unit %d: U2 sets sim mode 0 (caller %p, %.0f m from the suspect, collision %d)", c.unit,
                        _ReturnAddress(), c.dist, int(static_cast<BYTE*>(car)[kCarPhysicsAllowed]));
                    break;
                }
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
    if (g_engineCut && car == g_playerCar && (mode == 1 || mode == 3)) {
        // NF2 U2 adaptation: AutoPilotOn0x5FAE20 requests mode3 (MeloMvr0x5B6D00),
        // which has no Engine. SetSimMode0x5F4792 creates PhysMov0x5B5CC0 in mode1.
        // Keep that engine-bearing mover for the busted player; bypass the native global
        // mode override during this call only. Scene mode5 and teardown remain untouched.
        const int saved = Read<int>(0x8021AC);
        __try {
            *reinterpret_cast<int*>(0x8021AC) = -1;
            reinterpret_cast<void(__thiscall*)(void*, unsigned)>(g_origSetSimMode)(car, 1);
        } __finally { *reinterpret_cast<int*>(0x8021AC) = saved; }
        return;
    }
    reinterpret_cast<void(__thiscall*)(void*, unsigned)>(g_origSetSimMode)(car, mode);
}
unsigned long* ParkCarOriginal() { return &g_origParkCar; }

// U2's traffic recycler (0x40BFB0) parks every traffic car more than 250 m from the player so it can
// respawn near them; the cop manager's cars (units, fleeing units, patrols, wrecks) are exempt: MW's own unspawn rules
// (UpdateCopManager) take them out.
void __fastcall ParkCarHook(void* car) {
    if (!Managed(car)) reinterpret_cast<void(__thiscall*)(void*)>(g_origParkCar)(car);
}

// U2's traffic respawner (0x42F910) takes each car its check 0x417BB0 passes, tries to place it again near the player
// (0x42F800) and hides it when that fails (driver 0x4020D0: sim mode 0, +0x77C): units 250-350 m out were frozen
// and dropped (B7). The cop manager's cars don't pass the check here: MW's unspawn rules (UpdateCopManager) remove them.
DWORD g_origRespawnCheck = 0;
// Test option -lendtype N: only traffic cars of car type N are lent to the cop pool (diagnostics of one model).
bool LendTypeAllowed(void* car) {
    static int only = -2;
    if (only == -2) { const char* a = strstr(GetCommandLineA(), "-lendtype "); only = a ? atoi(a + 10) : -1; }
    return only < 0 || ReadTypeIndex(car, g_typePtrOffset, g_typeOffset) == only;
}
unsigned long* RespawnCheckOriginal() { return &g_origRespawnCheck; }
bool __fastcall RespawnCheckHook(void* self, void*, void* car) {
    if (Managed(car)) return false;
    // A car with a cop model never drives as traffic (live test 3: a spare police car re-placed into traffic drove as a
    // civilian): cop-pool cars wait hidden until the cop manager takes them or they get their traffic model back.
    if (const CarInfo* ci = InfoFor(car)) if (ci->copModel) return false;
    if (g_lentTraffic.count(car)) return false;   // in the cop pool until given back (UpdateLentTraffic)
    // P11: MW's AITrafficManager spawns and unspawns the traffic in free roam (UpdateTrafficManager); U2's respawner
    // re-places and hides nothing (its preamble, the model streamer 0x412950 and the flush 0x81CBA8, still runs)
    if (TrafficManagerOn()) return false;
    const bool take = reinterpret_cast<bool(__thiscall*)(void*, void*)>(g_origRespawnCheck)(self, car);
    // MW 0x41EC20 = 0 while ICopMgr vt+0x14 (CopsNeedVehicle): AITrafficManager 0x439BB0 spawns no traffic, and the
    // cars it leaves behind go back to the shared pool (0x426380 / 0x41ECD0), where the cop manager takes them. U2
    // adaptation: U2's respawner (re-placing traffic left behind) is held, and a car it would re-place is lent to the
    // pool (hidden next frame) while no pool car is free.
    // (service vehicles aren't lent: MW's pool never makes a cop of a van-sized body; a bus-based cop wrecked in live
    // test 4)
    const char* typeName = TypeName(ReadTypeIndex(car, g_typePtrOffset, g_typeOffset));
    const bool lendable = !typeName || (_stricmp(typeName, "AMBULANCE") && _stricmp(typeName, "FIRETRUCK") &&
                                        _stricmp(typeName, "BUS")) && LendTypeAllowed(car);
    if (take && CopsNeedVehicle()) {
        // NF6 U2 adaptation: MW's roadblock (0x43DD30) takes 2-6 pool cars in one go (0x426610, creating any it lacks);
        // U2 can't create cars, so while one waits the pool is lent cars until it holds that many.
        // (NF8: the same for the HeavySupport cars still to be taken)
        if (lendable && SparePoolCars() + int(g_lendNext.size()) < std::max({1, g_rbCarsWanted, g_supportCarsWanted})) g_lendNext.push_back(car);
        return false;
    }
    // A patrol (0x430D90) gets its vehicle from the pool, which MW creates when it has none (0x41ECD0) without
    // stopping traffic. U2 adaptation (U2 can't create cars): a wanted patrol with no pool car takes the one car the
    // respawner is about to re-place; the others are re-placed as usual.
    if (take && lendable && PatrolNeedsCar() && SparePoolCars() + int(g_lendNext.size()) == 0) {
        g_lendNext.push_back(car);
        return false;
    }
    return take;
}


// Diagnostic (fix 2, empty streets): why U2's re-placement 0x42F800 fails. Its paths: 0x42E790 (tried with chance
// 0.35, 1.0 at player speed >= 20 m/s); player route position (99999 = none) -> fail; [0x89E7D8] || [0x890108] ->
// 0x42E620, else 0x4035A0 -> 0x42E9F0 (fails at once unless the player's 0x5EC0A0 / driver+0xC nodes agree).
// Counts per 10 s: `respawn:` log line.
struct RespawnDiag { int calls, ok, firstTry, firstOk, noPos, pursuitPath, pursuitOk, gateNo, roamPath, roamOk, roamNodes; };
RespawnDiag g_rd = {};
DWORD g_origRespawnPlace = 0, g_origRespawnFirst = 0, g_origRespawnPursuit = 0, g_origRespawnRoam = 0;
float g_rdPos = 0;
unsigned long* RespawnPlaceOriginals(int i) {
    DWORD* p[] = { &g_origRespawnPlace, &g_origRespawnFirst, &g_origRespawnPursuit, &g_origRespawnRoam };
    return p[i];
}
bool __fastcall RespawnPlaceHook(void* self, void*, void* car, float* pos) {
    void* player = game::PlayerCar();
    if (player) {
        DWORD slot = ReadAt<DWORD>(player, 0x14), idx = ReadAt<DWORD>(player, 0x18);
        g_rdPos = (slot && ReadAt<int>((void*)slot, 4) == 1 && idx) ? pos[ReadAt<int>((void*)idx, 0x10)] : pos[2];
        if (fabsf(g_rdPos - 99999.0f) <= 0.001f) {
            g_rd.noPos++;
        }
    }
    g_rd.calls++;
    bool r = reinterpret_cast<bool(__thiscall*)(void*, void*, float*)>(g_origRespawnPlace)(self, car, pos);
    if (r) g_rd.ok++;
    static double s_log = 0;
    if (g_now - s_log > 10.0) {
        s_log = g_now;
        Log("respawn: placements %d ok %d | first try %d ok %d | no player route pos %d (last %.1f) | pursuit path %d ok %d"
            " | gate no %d | free-roam path %d ok %d, player nodes bad %d | flags %d %d",
            g_rd.calls, g_rd.ok, g_rd.firstTry, g_rd.firstOk, g_rd.noPos, g_rdPos, g_rd.pursuitPath, g_rd.pursuitOk,
            g_rd.gateNo, g_rd.roamPath, g_rd.roamOk, g_rd.roamNodes, Read<BYTE>(0x89E7D8), Read<int>(0x890108));
        g_rd = {};
    }
    return r;
}
// U2 0x4112A0 (thiscall, called only by the route position 0x418240 at 0x41826D): true = no route position for the
// player (99999), so the respawner 0x42F910 places no traffic and hides every car it tries (empty streets, fix 2).
// U2: player +0x430 < 30 and a car with +0x430 < 1 (not a hidden traffic car: class 3 with driver +0x77C) within 250 m
// route distance (0x5D5CD0 on +0x8FC). U2 adaptations: the route distance is 0 for every car in free roam, so any
// stopped car anywhere blocked it -> the car must also be within 250 m straight-line; the cop manager's cars (units,
// patrols, wrecks, fleeing units: MW's own rules) don't count.
DWORD g_origStoppedCarNear = 0;
unsigned long* StoppedCarNearOriginal() { return &g_origStoppedCarNear; }
bool __fastcall StoppedCarNearHook(void*, void*, void* player) {
    if (ReadAt<float>(player, 0x430) >= 30.0f) return false;   // 0x783BF4
    BYTE* world = Read<BYTE*>(0x890080);
    const int first = ReadAt<int>(world, 0x18), n = ReadAt<int>(world, 0x10) - first;
    const float px = ReadAt<float>(player, 0x60), py = ReadAt<float>(player, 0x64);
    for (int i = 0; i < n; ++i) {
        void* car = ReadAt<void*>(world, carpool::WorldCarsOffset() + (first + i) * 4);
        if (!car || ReadAt<float>(car, 0x430) >= 1.0f) continue;   // 0x783BF0
        void* drv = ReadAt<void*>(car, 0x2C);
        if (CarClass(car) == 3 && drv && ReadAt<BYTE>(drv, 0x77C)) continue;
        if (Managed(car)) continue;
        float rd = fabsf(reinterpret_cast<float(__thiscall*)(void*, DWORD, DWORD)>(0x5D5CD0)(
            reinterpret_cast<void*>(0x88F298), ReadAt<DWORD>(player, 0x8FC), ReadAt<DWORD>(car, 0x8FC)));
        float d = hypotf(ReadAt<float>(car, 0x60) - px, ReadAt<float>(car, 0x64) - py);
        if (rd >= 250.0f || d >= 250.0f) continue;   // 0x7E9720
        static double s_log = -100;
        if (g_now - s_log > 10.0) {
            s_log = g_now;
            Log("respawn: held by stopped car %p (%s, class %d, sim %d, %.0f m)", car, car == player ? "player" : "traffic",
                CarClass(car), ReadAt<int>(car, kCarSimMode), d);
        }
        return true;
    }
    return false;
}

bool __fastcall RespawnFirstHook(void* self, void*, void* car, void* player) {
    g_rd.firstTry++;
    bool r = reinterpret_cast<bool(__thiscall*)(void*, void*, void*)>(g_origRespawnFirst)(self, car, player);
    if (r) g_rd.firstOk++;
    return r;
}
bool __fastcall RespawnPursuitHook(void* self, void*, void* car, void* player, float pos) {
    g_rd.pursuitPath++;
    bool r = reinterpret_cast<bool(__thiscall*)(void*, void*, void*, float)>(g_origRespawnPursuit)(self, car, player, pos);
    if (r) g_rd.pursuitOk++;
    return r;
}
short __fastcall RespawnRoamHook(void* self, void*, void* car, void* player, float pos) {
    g_rd.roamPath++;
    void* drv = ReadAt<void*>(player, 0x2C);
    void* a = reinterpret_cast<void*(__thiscall*)(void*)>(0x5EC0A0)(player);
    void* b = drv ? ReadAt<void*>(drv, 0xC) : nullptr;
    if (!a || !b || ReadAt<WORD>(a, 10) != (ReadAt<DWORD>(b, 0xC) & 0x7FF)) g_rd.roamNodes++;
    short r = reinterpret_cast<short(__thiscall*)(void*, void*, void*, float)>(g_origRespawnRoam)(self, car, player, pos);
    if (r & 0xFF) g_rd.roamOk++;
    return r;
}

unsigned long* AssignTrafficOriginal() { return &g_origAssignTraffic; }

void __fastcall AssignTrafficHook(void* self, void*, int ctx) {
    reinterpret_cast<void(__thiscall*)(void*, int)>(g_origAssignTraffic)(self, ctx);
    __try {
        if (g_cfg.enabled && g_cfg.copModelOnly) AssignCopSlots(static_cast<BYTE*>(self), ctx);
    } __except (EXCEPTION_EXECUTE_HANDLER) { Log("exception while assigning police traffic slots"); }
}

void Force911() { Arm911(); }   // (the speech controller's callback)
void NativeLine(const char* sequence, const char* text) {
    if (text) Radio("%s", text);
    else Log("radio: (native %s, no transcript)", sequence);
}

// P9: the collision callback 0x71B990's roadblock part: only props of the speech's roadblock (SoundAI::GetRoadblock ->
// IRoadBlock::GetSmackables) count, here the pursuit's roadblock that World.roadblock names.
void RoadblockPropContact(int rb, int type, float speed) {
    if (type == 4) { nativespeech::TireBlown(g_now); return; }
    if (g_mode == Mode::Idle) return;
    PropertyHit(type == 3 ? "spike belt" : "sawhorse");   // B85: MW smackables (spikestrip / sawhorse)
    SmackableHitCost(mw::kRoadblockProps[type == 3 ? 1 : 0].smackable, type == 3 ? "spike belt hit" : "sawhorse hit");   // P12
    for (const auto& r : g_roadblocks)
        if (r.id == rb && r.ofPursuit) { nativespeech::RoadblockPropHit(type == 3, speed, g_now); return; }
}

void LoadTotals() {
    g_totalBounty = GetPrivateProfileIntA("Stats", "TotalBounty", 0, g_statsPath);
    g_unservedFines = GetPrivateProfileIntA("Stats", "UnservedFines", 0, g_statsPath);
    g_unservedCount = GetPrivateProfileIntA("Stats", "UnservedInfractions", 0, g_statsPath);
    g_heat = Clamp(int(GetPrivateProfileIntA("Stats", "Heat", 1, g_statsPath)), 1, 6);
    char frac[32];
    GetPrivateProfileStringA("Stats", "HeatProgress", "0", frac, sizeof frac, g_statsPath);
    g_heatFraction = Clamp(float(atof(frac)), 0.0f, 0.999f);   // P10: MW's float car heat (SaveTotals)
    Log("P10 heat loaded: %d + %.3f", g_heat, g_heatFraction);
}

void Init() {
    rbprops::SetPlayerContact(RoadblockPropContact);
    LoadTotals();
    ResetPatrolSegments();
}

// NF23 loose end (user 2026-12-17, "Correct the loose end"): MW keeps the career's bounty, heat, unpaid fines and each
// car's heat in the career save (FECareerRecord / the player's car records), so a new career starts from nothing; the mod
// kept them in one Stats file per install. U2 adaptation: one Stats file per U2 profile (a U2 profile holds one career;
// U2 has no "new career" inside a profile), NFSU2PursuitStats_<profile>.ini beside the old one, switched to when U2 loads
// that profile (player 1's profile name, 0x83A9E0: what U2's 0x4EA900 prints as PlayerName_P1; loaded when 0x83AA00 is set). The first profile seen
// takes the old file's data (the career it was made with); later profiles start at 0. Not while a pursuit runs (the
// switch waits) or in the DB1 sandbox (its own process-lifetime copy).
void ProfileStats() {
    static char base[MAX_PATH] = {}, profile[40] = {};
    if (!base[0]) strcpy_s(base, g_statsPath);
    if (strstr(g_statsPath, "NFSU2PursuitTests") || g_test.active || g_mode != Mode::Idle) return;
    // U2's profile flag 0x83AA00 (set with the name by 0x502F7B; 0x5124B0 clears it and writes the language string
    // "No Profile" CF4F80C2 into the name; 0x540617 shows the name only when it is set)
    if (!Read<BYTE>(0x83AA00)) return;
    char name[40] = {};
    const char* raw = reinterpret_cast<const char*>(0x83A9E0);
    if (IsBadReadPtr(raw, 32)) return;
    for (int i = 0; i < 31 && raw[i]; ++i) {
        if (static_cast<unsigned char>(raw[i]) < 32) return;   // not a name (no profile loaded yet)
        name[i] = raw[i];
    }
    if (!name[0] || !strcmp(name, profile)) return;
    char path[MAX_PATH], tag[40] = {};
    for (int i = 0; name[i]; ++i) tag[i] = isalnum(static_cast<unsigned char>(name[i])) || name[i] == '-' ? name[i] : '_';
    strcpy_s(path, base);
    if (char* dot = strrchr(path, '.')) *dot = 0;
    strcat_s(path, "_");
    strcat_s(path, tag);
    strcat_s(path, ".ini");
    const char* from = "this profile's own";
    if (GetFileAttributesA(path) == INVALID_FILE_ATTRIBUTES) {
        char owner[40] = {};
        GetPrivateProfileStringA("Profile", "MovedTo", "", owner, sizeof owner, base);
        if (!owner[0] && GetFileAttributesA(base) != INVALID_FILE_ATTRIBUTES && CopyFileA(base, path, TRUE)) {
            WritePrivateProfileStringA("Profile", "MovedTo", name, base);
            from = "the install's (first profile: its career)";
        } else {
            FILE* f = nullptr;
            if (fopen_s(&f, path, "w") == 0 && f) {
                fputs("; NFSU2 Pursuit Mod - this U2 profile's career progress: heat, bounty and unpaid fines.\n[Stats]\n", f);
                fclose(f);
            }
            from = "new (another profile took the install's)";
        }
        WritePrivateProfileStringA("Profile", "Name", name, path);
    }
    strcpy_s(profile, name);
    strcpy_s(g_statsPath, MAX_PATH, path);
    g_carHandle = 0;   // the next free-roam entry reads this profile's car heat (CarHeatOnEnter)
    g_carHeat = 0.0f;
    LoadTotals();
    Log("NF23 profile \"%s\": Stats %s (%s): bounty %lld, heat %d + %.3f, unserved $%d (%d)", name, path, from, g_totalBounty,
        g_heat, g_heatFraction, g_unservedFines, g_unservedCount);
}

void OnFrame() {
    if (g_faulted) return;
    __try {
        static bool firstFrame = true, hooked = false;
        if (firstFrame) { firstFrame = false; Log("first main-loop frame"); watch::SetMainThread(); }
        watch::Tick(g_now);
        ProfileStats();   // NF23: the loaded U2 profile's career Stats
        if (g_cfg.copModelOnly) KeepCopModelLoaded();
        carpool::OnFrame();
        // Checked every frame: the streamer fills its 7 slots during the first in-game frames and
        // only frees one when a model has no cars left on the road, so the slot must be taken early.
        static int f7Arg = -1;   // test aid (-f7): debug view on from the start
        if (f7Arg < 0) { f7Arg = strstr(GetCommandLineA(), "-f7") != nullptr; if (f7Arg) g_debug = true; }
        if (KeyPressed(g_cfg.keyDebug)) { g_debug = !g_debug; if (g_debug) g_logTableNow = true; }
        if (g_cfg.keyAutopilot && KeyPressed(g_cfg.keyAutopilot)) {   // test aid: U2's own autopilot drives the player
            DWORD player = Read<DWORD>(kPlayersByNumber);
            if (player) { reinterpret_cast<void(__thiscall*)(void*)>(0x5FAE20)(reinterpret_cast<void*>(player)); Log("test: autopilot on"); }
        }
        if (KeyPressed(g_cfg.keyToggle)) {
            g_cfg.enabled = !g_cfg.enabled;
            if (!g_cfg.enabled) {
                g_pendingShop = PendingShopEntry{}; g_entryBlockedUntil = 0;
                music::ReleaseArrestEnd("MOD DISABLED FALLBACK");
                chatter::StopPreview(); music::StopPreview();
                g_return.phase = 0;
                g_garageExit.expectReturn = false;
                g_engineCut = g_garageAfterBust = g_engineProbe = g_forceStop = false;
                g_nf2GarageStage = 0;
                arrest::Cancel("MOD DISABLED");
                if (g_test.preview) RestoreDebugPreview();
                g_test.pedals = 0; g_test.holdTimers = g_test.heatLock = g_test.requestCooldown = false;
                g_test.triggerArmed = 0; g_test.cameraPreview = false;
                if (g_active && Read<int>(kGameFlowManager) == 6) DebugDismissAllCops();
                else g_testCops.clear();
                pursuitcam::Cancel();
                g_startPending = false; g_startSpotter = nullptr; g_startInfraction = -1;
                ReleaseAll(); g_mode = Mode::Idle;
            }
            Small(g_cfg.enabled ? "PURSUIT MOD ON" : "PURSUIT MOD OFF", RGBA(255, 255, 255));
            g_small.until = g_now + 2.0;
            Log("mod %s", g_cfg.enabled ? "enabled" : "disabled");
        }
        IDirect3DDevice9* dev = Read<IDirect3DDevice9*>(kD3DDevice);
        if (g_nf2GarageStage == 1) {
            const BYTE* flow = Read<const BYTE*>(0x8900D8);
            if (flow && ReadAt<int>(flow, 0) == 6 &&
                reinterpret_cast<char(__cdecl*)(const char*)>(0x52CF60)("UI_Pause.fng")) {
                // Native pm_QuitToCrib0x4C2730 confirmation0x43DA9FD0 ->0x4C2170 ->0x4A7C70.
                // Selects UI_CareerCrib.fng, saves native career return context and queues flow6.
                g_nf2GarageStage = 2;
                ResolveNativeGarageExit();
                Log("NF2: native pause ready; Quit-to-Crib (0x4A7C70)");
                reinterpret_cast<void(__cdecl*)()>(0x4A7C70)();
                ApplyNativeGarageReturn();
            }
        }
        ServicePendingShopEntry();
        if (dev && overlay::InstallPresentHook(dev, &Draw) && !hooked) { hooked = true; Log("Present hook installed on device %p", dev); }
    } __except (EXCEPTION_EXECUTE_HANDLER) {}

    if (g_cfg.enabled || g_debug) {
        if (!SafeTick(g_cfg.enabled)) {
            g_pendingShop = PendingShopEntry{};
            music::ReleaseArrestEnd("PURSUIT FAULT FALLBACK");
            g_test.pedals = 0; g_test.preview = g_test.holdTimers = g_test.heatLock = false;
            g_engineCut = g_garageAfterBust = g_engineProbe = g_forceStop = false;
            g_nf2GarageStage = 0;
            arrest::Cancel();
            pursuitcam::Cancel();   // a failed update must not leave the world frozen by our camera
            g_faulted = true;
            Log("FATAL: exception inside the pursuit update; the mod has switched itself off for this session.");
            for (int k = 0; k < siren::kVoices; ++k) siren::SetVoice(k, siren::OFF, 0, 0, 0, 0);
            siren::Update(0.02f);   // one module tick publishes the deleted voices (UpdateSiren doesn't run again)
            return;
        }
    }
    __try { DebugTransitions(); DebugControls(); } __except (EXCEPTION_EXECUTE_HANDLER) { Log("DB control exception; action rejected"); }
    UpdateSiren();
}

void ForceStart() {
    if (g_active && g_mode == Mode::Idle) ForceStartNow();
}

void SetMwDir(const char* mwDir) { g_breakerMwDir = mwDir ? mwDir : ""; }   // NF11 breaker textures

void SetHeat(int level) {
    const int old = g_heat;
    g_heat = Clamp(level, 1, g_cfg.maxHeat);
    g_heatFraction = 0;
    if (g_heat > old && g_mode != Mode::Idle) ResetEngagement();   // 0x42EBF0: a heat rise resets the pursuit's pool
}

void LogStatus() {
    Log("status: mode %d heat %d (%.0f/%.0f) pos %.0f %.0f %.0f speed %.0f km/h bust %.1f lose %.1f cool %.1f cops %d pool %d form %d meter %.2f lead %.2f",
        int(g_mode), g_heat, g_heatFraction * EscalationTime(), EscalationTime(), g_playerPos.x, g_playerPos.y, g_playerPos.z, Kmh(), g_bustTimer,
        g_loseSight, g_cooldownLeft, int(g_cops.size()), CopsAvailable(), g_formation, MwPursuitMeter(), g_meterLead);
    for (auto& c : g_cops) {
        const CarInfo* ci = InfoFor(c.car);
        BYTE* rb = RigidBody(c.car);
        const float* v = rb ? reinterpret_cast<const float*>(rb + kRbVelocity) : nullptr;
        Log("   unit %d %-26s %-9s dist %5.0f goal %d sees %d driver %d speed %3.0f km/h", c.unit, c.typeName, UnitState(c),
            c.dist, ci ? ci->goal : -1, ci ? CanSee(*ci) : 0, CarDriverType(c.car), v ? hypotf(v[0], v[1]) * 3.6f : -1.0f);
    }
}

void __fastcall NavBridge(void* self) { NavBridgeHook(static_cast<BYTE*>(self)); }
void __fastcall PhysMovControlsHook(unsigned char* self) { PhysMovControlsBody(self); }
unsigned long* PhysMovControlsOriginal() { return reinterpret_cast<unsigned long*>(&g_origPhysMovControls); }
unsigned long* NavBridgeOriginal() { return &g_origNavBridge; }
void __fastcall EngineTickHook(void* engine) { EngineTickCut(static_cast<BYTE*>(engine)); }
__declspec(naked) void EngineTorqueHook() { __asm { jmp EngineTorqueCut } }
unsigned long* EngineTickOriginal() { return &g_origEngineTick; }
unsigned long* EngineTorqueOriginal() { return &g_origEngineTorque; }
bool TestNF2EngineScenario() { return NF2EngineTest(); }
bool TestNF2Busted() { return g_engineCut; }
bool TestNF2Done() { return g_engineProbeDone; }

void TestDebugControls() {
    if (!bgtest::On() || !strstr(GetCommandLineA(), "-dbtest") || !g_active) return;
    static int step = 0;
    static DWORD at = 0;
    static float progress = 0;
    const DWORD now = GetTickCount();
    if (!at) { at = now; return; }
    if (now - at < 4000) return;
    switch (step) {
        case 0:
            if (testsession::Requested() && !DebugWorldReady()) return;
            g_debug = true;
            DebugDispatch(DB_FORCE_START);  // must reject before session begin
            DebugDispatch(DB_SESSION);
            if (!testsession::Requested()) {
                DebugDispatch(DB_HEAT); // normal launch must still reject
                for (int action : {DB_BUST, DB_SCENE, DB_COOLDOWN, DB_HOLD_TIMERS, DB_SKIP}) DebugDispatch(action);
                DebugDispatch(DB_CAPTURE);
                Log("DBTEST normal: locked=%d mode=%d", int(!g_test.active), int(g_mode));
                step = 99;
                return;
            }
            if (!g_test.active) {
                DebugDispatch(DB_CAPTURE);
                Log("DBTEST FAIL: isolated session could not start: %s", testsession::Reason()); step = 99; return;
            }
            g_test.requestedHeat = 1; DebugDispatch(DB_HEAT);
            Log("DBTEST heat minimum: requested=1 actual=%d pass=%d", g_heat, int(g_heat == 1));
            g_test.requestedHeat = g_cfg.maxHeat; DebugDispatch(DB_HEAT);
            Log("DBTEST heat maximum: requested=%d actual=%d pass=%d", g_cfg.maxHeat, g_heat, int(g_heat == g_cfg.maxHeat));
            g_test.requestedHeat = std::min(3, g_cfg.maxHeat);
            DebugDispatch(DB_HEAT);
            DebugDispatch(DB_LOCK);
            DebugDispatch(DB_FORCE_START);
            DebugDispatch(DB_SESSION); // active pursuit must reject session end
            DebugDispatch(DB_CAPTURE);
            progress = g_heatFraction;
            step = 1; at = now;
            break;
        case 1:
            Log("DBTEST heat lock: requested=%d actual=%d progress-before=%.3f progress-after=%.3f pass=%d",
                g_test.requestedHeat, g_heat, progress, g_heatFraction,
                int(g_heat == g_test.requestedHeat && g_heatFraction == progress));
            // Fixture mutations exercise restoration without invoking any shop/NF12 path.
            *reinterpret_cast<int*>(kCareerCash) -= 123;
            g_totalBounty += 456; g_unservedFines += 78; g_unservedCount += 1;
            SaveTotals();
            DebugResult("DBTEST FIXTURE (FORCED)", "SYNTHETIC CASH/BOUNTY/FINE MUTATIONS; NOT GAMEPLAY EVIDENCE");
            if (g_mode != Mode::Idle) {
                Log("DBTEST forced escape: exercise results and persistence gates; not natural escape evidence");
                EndPursuit(false);
            }
            step = 2; at = now;
            break;
        case 2:
            if (!DebugWorldReady() || g_mode != Mode::Idle) return;
            DebugDispatch(DB_SESSION);
            Log("DBTEST restore: active=%d heat=%d/%d cash=%d/%d bounty=%lld/%lld fines=%d/%d count=%d/%d lock=%d pass=%d",
                int(g_test.active), g_heat, g_test.heat, Read<int>(kCareerCash), g_test.cash, g_totalBounty, g_test.bounty,
                g_unservedFines, g_test.unserved, g_unservedCount, g_test.unservedCount, int(g_test.heatLock),
                int(!g_test.active && !g_test.heatLock && g_heat == g_test.heat && Read<int>(kCareerCash) == g_test.cash &&
                    g_totalBounty == g_test.bounty && g_unservedFines == g_test.unserved && g_unservedCount == g_test.unservedCount));
            DebugDispatch(DB_CAPTURE);
            Log("DBTEST complete (no NF12 interactions)");
            step = 99;
            break;
    }
}

void TestDebugFlowControls() {
    if (!bgtest::On() || !strstr(GetCommandLineA(), "-dbflowtest")) return;
    static int step = 0;
    static DWORD started = 0, at = 0;
    static bool shot = false;
    static int captures = 0;
    static float sinceSeen = 0, search = 0;
    const DWORD now = GetTickCount();
    if (step == 99) return;
    if (!started) { started = at = now; return; }
    if (now - started > 150000) {
        DebugDispatch(DB_CAPTURE); Log("DBFLOW FAIL timeout step=%d", step); step = 99; return;
    }
    if (step < 12 && (!g_active || now - at < 1000)) return;
    const arrest::Status a = arrest::GetStatus();
    switch (step) {
        case 0: {
            if (now - at < 5000 || !DebugWorldReady()) return;
            g_debug = true; g_test.arrestPanel = true; g_test.row = DB_SCENE;
            DebugDispatch(DB_SESSION);
            bool placed = false;
            if (g_test.active) for (int tries = 0; tries < 8 && !placed; ++tries) placed = TestPutPlayerOnRoad(20, 300);
            if (!g_test.active || !placed) {
                Log("DBFLOW FAIL session/player setup"); DebugDispatch(DB_CAPTURE); step = 99; return;
            }
            g_test.requestedHeat = 1; DebugDispatch(DB_HEAT);
            DebugDispatch(DB_BRAKE);
            step = 1; at = now; break;
        }
        case 1:
            if (Kmh() > 1) return;
            if (const BYTE* nav = ReadAt<const BYTE*>(g_playerCar, 0x30))
                Log("DBFLOW brake: speed=%.3f gas=%.2f brake=%.2f", Kmh(), ReadAt<float>(nav, 0x20C), ReadAt<float>(nav, 0x214));
            DebugDispatch(DB_COAST);
            step = 10; at = now; break;
        case 10:
            if (const BYTE* nav = ReadAt<const BYTE*>(g_playerCar, 0x30))
                Log("DBFLOW pedals released: gas=%.2f brake=%.2f pass=%d", ReadAt<float>(nav, 0x20C), ReadAt<float>(nav, 0x214),
                    int(ReadAt<float>(nav, 0x20C) == 0 && ReadAt<float>(nav, 0x214) == 0));
            DebugDispatch(DB_INPUT_RESET);
            g_test.scene = 1; DebugDispatch(DB_SCENE);
            if (!g_test.preview) { Log("DBFLOW FAIL first preview: %s", a.reason); DebugDispatch(DB_CAPTURE); step = 99; return; }
            step = 2; at = now; shot = false; captures = 0; break;
        case 2:
            if (captures < 2 && arrest::Playing() && a.time > 1 + 3 * captures) { ++captures; DebugDispatch(DB_CAPTURE); }
            if (g_test.preview) return;
            Log("DBFLOW preview natural finish: scene=%s load=%d played=%d reason=%s pass=%d", a.scene,
                int(a.loadAccepted), int(a.playbackStarted), a.reason, int(a.playbackStarted && !strcmp(a.reason, "FINISHED")));
            step = 11; at = now; break;
        case 11:
            if (!DebugWorldReady()) return;
            DebugDispatch(DB_SCENE); // repeat the exact selected scene, not another random pick
            if (!g_test.preview) { Log("DBFLOW FAIL repeat preview"); DebugDispatch(DB_CAPTURE); step = 99; return; }
            step = 3; at = now; shot = false; break;
        case 3:
            if (!shot && arrest::Playing() && a.time > 1) { DebugDispatch(DB_SKIP); shot = true; }
            if (g_test.preview) return;
            Log("DBFLOW preview skip: scene=%s reason=%s pass=%d", a.scene, a.reason,
                int(a.playbackStarted && !strcmp(a.reason, "SKIPPED DURING PLAYBACK")));
            step = 9; at = now; break;
        case 9:
            if (!DebugWorldReady()) return;
            g_test.requestedHeat = 2; DebugDispatch(DB_HEAT); DebugDispatch(DB_FORCE_START);
            step = 4; at = now; break;
        case 4:
            if (!DebugWorldReady()) return;
            g_test.stateAction = 0; DebugDispatch(DB_COOLDOWN);
            g_test.stateAction = 1; DebugDispatch(DB_COOLDOWN); DebugDispatch(DB_HOLD_TIMERS);
            sinceSeen = g_sinceSeen; search = g_searchTimer; g_test.row = DB_HOLD_TIMERS;
            DebugDispatch(DB_CAPTURE);
            step = 5; at = now; break;
        case 5:
            if (now - at < 4000) return;
            Log("DBFLOW timer hold: mode=%d seen=%.3f/%.3f search=%.3f/%.3f pass=%d", int(g_mode), sinceSeen,
                g_sinceSeen, search, g_searchTimer, int(g_mode == Mode::Cooldown && sinceSeen == g_sinceSeen && search == g_searchTimer));
            DebugDispatch(DB_HOLD_TIMERS);
            g_test.stateAction = 2; DebugDispatch(DB_COOLDOWN);
            Log("DBFLOW forced resume: mode=%d pass=%d", int(g_mode), int(g_mode == Mode::Pursuit));
            g_test.stateAction = 4; DebugDispatch(DB_COOLDOWN);
            Log("DBFLOW forced reset: mode=%d results=%d pass=%d", int(g_mode), int(mwhud::ShowingResults()),
                int(g_mode == Mode::Idle && !mwhud::ShowingResults()));
            DebugDispatch(DB_FORCE_START);
            step = 6; at = now; break;
        case 6:
            if (!DebugWorldReady()) return;
            g_test.stateAction = 3; DebugDispatch(DB_COOLDOWN);
            Log("DBFLOW forced escape: mode=%d results=%d pass=%d", int(g_mode), int(mwhud::ShowingResults()),
                int(g_mode == Mode::Idle && mwhud::ShowingResults()));
            step = 7; at = now; break;
        case 7:
            if (!DebugWorldReady()) return;
            g_test.requestedHeat = 2; DebugDispatch(DB_HEAT); DebugDispatch(DB_FORCE_START);
            step = 8; at = now; break;
        case 8:
            if (!DebugWorldReady()) return;
            g_test.scene = 9; g_test.row = DB_BUST;
            DebugDispatch(DB_BUST); DebugDispatch(DB_CAPTURE);
            Log("DBFLOW forced bust: engine-cut=%d arrest-pending=%d pass=%d", int(g_engineCut), int(g_arrestPending),
                int(g_engineCut && g_arrestPending));
            step = 12; at = now; shot = false; captures = 0; break;
        case 12:
            if (captures < 3 && arrest::Playing() && a.time > 1 + 3 * captures) { ++captures; DebugDispatch(DB_CAPTURE); }
            if (Read<int>(kGameFlowManager) != 3) return;
            if (!reinterpret_cast<char(__cdecl*)(const char*)>(0x52CF60)("UI_CareerCrib.fng") &&
                !reinterpret_cast<char(__cdecl*)(const char*)>(0x52CF60)("GarageMain.fng")) return;
            Log("DBFLOW integrated return: phase=%s scene=%s played=%d reason=%s pass=%d", a.phase, a.scene,
                int(a.playbackStarted), a.reason, int(a.playbackStarted && !strcmp(a.reason, "FINISHED")));
            DebugDispatch(DB_CAPTURE);
            Log("DBFLOW complete (forced controls; no NF12/shop interactions; No Profile)");
            step = 99;
            break;
    }
}

void TestDebugDetectionControls() {
    if (!bgtest::On() || !strstr(GetCommandLineA(), "-dbdetectiontest")) return;
    static int step = 0, cameraMode = 0, count = 0;
    static DWORD at = GetTickCount(), began = at;
    const DWORD now = GetTickCount();
    if (step == 99) return;
    if (now - began > 100000) { Log("DBDETECT FAIL timeout step=%d", step); DebugDispatch(DB_CAPTURE); step = 99; return; }
    if (!g_active || now - at < 1000) return;
    if (step == 0) {
        if (!DebugWorldReady() || now - at < 5000) return;
        g_debug = true; g_test.row = DB_NATURAL_START;
        DebugDispatch(DB_NATURAL_START); DebugDispatch(DB_CAMERA_ONLY); // locked outside session
        DebugDispatch(DB_SESSION);
        if (!g_test.active) {
            Log("DBDETECT normal locked=%d mode=%d", int(!g_test.active), int(g_mode));
            DebugDispatch(DB_CAPTURE); step = 99; return;
        }
        const int oldHits = g_civiHits;
        const float old911 = g_911Left;
        for (int kind = 1; kind <= 4; ++kind) {
            g_test.triggerChoice = kind; DebugDispatch(DB_NATURAL_START);
            const bool untouched = g_mode == Mode::Idle && g_civiHits == oldHits && g_911Left == old911;
            // Explicit synthetic observer probe, never evidence of a physics/sight/911 event.
            DebugObserveTrigger(kind == 1 ? 2 : 1, nullptr, "HARNESS MISMATCH PROBE");
            const bool mismatch = g_test.triggerArmed == kind;
            DebugObserveTrigger(kind, nullptr, "HARNESS OBSERVER ROUTING ONLY - NOT A NATURAL EVENT");
            Log("DBDETECT request kind=%d untouched=%d mismatch-retained=%d matched-cleared=%d pass=%d", kind,
                int(untouched), int(mismatch), int(g_test.triggerArmed == 0), int(untouched && mismatch && !g_test.triggerArmed));
        }
        g_test.triggerChoice = 0; DebugDispatch(DB_NATURAL_START);
        Log("DBDETECT cancellation pass=%d", int(!g_test.triggerArmed));
        bool placed = false;
        for (int tries = 0; tries < 8 && !placed; ++tries) placed = TestPutPlayerOnRoad(20, 300);
        if (!placed) { Log("DBDETECT FAIL player road fixture"); DebugDispatch(DB_CAPTURE); step = 99; return; }
        DebugDispatch(DB_BRAKE);
        g_test.requestedHeat = 1; DebugDispatch(DB_HEAT); DebugDispatch(DB_FORCE_START);
        DebugDispatch(DB_CAPTURE);
        step = 1; at = now;
    } else if (step == 1) {
        if (!DebugWorldReady()) return;
        at = now; // bounded one-second retries; no render-frame camera allocation loop
        for (int i = 0; i < kMaxCars; ++i) if (g_cars[i].inWorld && g_cars[i].cop) {
            g_test.visionSlot = i; g_test.visionPanel = true;
            cameraMode = int(g_mode); count = int(g_cops.size());
            DebugDispatch(DB_CAMERA_ONLY);
            if (!g_test.cameraPreview) continue;
            g_test.row = DB_CAMERA_ONLY; DebugDispatch(DB_CAPTURE);
            step = 2; at = now; return;
        }
    } else if (step == 2) {
        if (pursuitcam::Active() || !DebugWorldReady()) return;
        Log("DBDETECT camera-only finished: mode=%d/%d cops=%d/%d pending=%d pass=%d", int(g_mode), cameraMode,
            int(g_cops.size()), count, int(g_startPending), int(int(g_mode) == cameraMode && int(g_cops.size()) == count && !g_startPending));
        g_test.row = DB_VISION; DebugDispatch(DB_CAPTURE);
        step = 3; at = now;
    } else if (step == 3) {
        if (!DebugWorldReady() || now - at < 3000) return;
        g_test.stateAction = 4; DebugDispatch(DB_COOLDOWN);
        DebugDispatch(DB_SESSION);
        Log("DBDETECT complete session-restored=%d (synthetic observer routing; real camera; no NF12)", int(!g_test.active));
        step = 99;
    }
}

// NF11 (hidden, U2 test adaptation): -bgtest -debugmenu -shots -dbbreakertest - opens a debug session in the idle world,
// then, once the normal forced pursuit has a unit within 12 m, marks a breaker on the player through the menu (type =
// MW watertowersupport_seq, 20 m), fires its zone (forced; no model/fall exists yet) and checks ApplyBreakerZones: every
// cop within 20 m XY destroyed, the zone gone after 5 s. Spots go to NFSU2Breakers_test.ini (deleted at the end).
void TestDebugBreakers() {
    static int step = 0;
    static DWORD at = GetTickCount(), began = at;
    static int inside = 0, outside = 0, destroyedBefore = 0;
    const DWORD now = GetTickCount();
    if (step == 99) return;
    if (now - began > 240000) { Log("DBBREAKER FAIL timeout step=%d", step); step = 99; return; }
    if (!g_active) return;
    if (step == 0) {
        if (now - at < 5000 || !DebugWorldReady() || g_mode != Mode::Idle) return;
        g_debug = true; g_test.row = DB_BREAKER;
        DebugDispatch(DB_SESSION);
        Log("DBBREAKER session=%d", int(g_test.active));
        if (!g_test.active) { step = 99; return; }
        g_debug = false;
        step = 1; at = now;
    } else if (step == 1) {
        if (g_mode == Mode::Idle || !DebugWorldReady()) return;
        const Cop* close = nullptr;
        for (const auto& c : g_cops) if (c.car && Len2D(CarPos(c.car) - g_playerPos) < 12) close = &c;
        if (!close) return;
        g_debug = true;
        g_breakerRecord = 19; BreakerEditStart(-1, true); BreakerEditEnd(true);   // place at the car
        const mw::BreakerRecord& r = mw::kBreakers[g_breakerRecord];
        inside = outside = 0;
        const Vec3 spot = g_breakerSpots.empty() ? g_playerPos : g_breakerSpots.back().pos;
        for (const auto& c : g_cops) (Len2D(CarPos(c.car) - spot) < r.radius ? inside : outside)++;
        for (void* p : g_patrols) (Len2D(CarPos(p) - spot) < r.radius ? inside : outside)++;
        destroyedBefore = g_stats.copsDestroyed;
        overlay::RequestShot("scripts\\shot_breaker_before.bmp");
        g_breakerAction = 3; DebugDispatch(DB_BREAKER);   // fire nearest (forced)
        Log("DBBREAKER fired: spots=%d zones=%d cops inside=%d outside=%d", int(g_breakerSpots.size()), int(g_breakerZones.size()), inside, outside);
        step = 2; at = now;
    } else if (step == 2) {
        if (now - at < 1000) return;
        overlay::RequestShot("scripts\\shot_breaker_after.bmp");
        int left = 0;
        const Vec3 spot = g_breakerSpots.empty() ? g_playerPos : g_breakerSpots.back().pos;
        for (const auto& c : g_cops) left += Len2D(CarPos(c.car) - spot) < mw::kBreakers[19].radius;
        Log("DBBREAKER after 1 s: destroyed=%d (expected >= %d units/roadblock), units still inside=%d zones=%d",
            g_stats.copsDestroyed - destroyedBefore, inside, left, int(g_breakerZones.size()));
        step = 3; at = now;
    } else if (step == 3) {
        if (now - at < 6000) return;
        Log("DBBREAKER after 7 s: zones=%d (expected 0)", int(g_breakerZones.size()));
        g_breakerAction = 2; DebugDispatch(DB_BREAKER);   // delete the spot again
        char path[MAX_PATH]; BreakerFile(path, sizeof(path));
        Log("DBBREAKER complete: spots=%d test-file-deleted=%d", int(g_breakerSpots.size()), int(DeleteFileA(path) != 0));
        DebugDispatch(DB_SESSION);
        g_debug = false;
        step = 99;
    }
}

// Debug menu (hidden): -bgtest -shots -debugmenu -dbautosession -dbmenutest -nopursuit - the session begins by itself,
// a breaker is placed with the edit mode (moved, turned, type changed, saved), a hiding spot is marked; shots of the
// menu, the placement panel and the props (shot_dbmenu_NN). Test files only (NFSU2Breakers_test / HidingSpots_test).
void TestDebugMenu() {
    static int step = 0;
    static DWORD at = GetTickCount();
    const DWORD now = GetTickCount();
    if (step == 99 || !g_active || now - at < 1500) return;
    auto shot = [](int n) { char p[64]; sprintf_s(p, "scripts\\shot_dbmenu_%02d.bmp", n); overlay::RequestShot(p); };
    switch (step) {
        case 0:
            if (!DebugWorldReady() || g_mode != Mode::Idle || !g_test.active) return;
            g_debug = true; g_test.row = DB_BREAKER;
            Log("DBMENU session active by itself: %d (row %d)", int(g_test.active), g_test.row);
            shot(0); break;
        case 1:
            g_hidingAction = 0; DebugDispatch(DB_HIDING);
            Log("DBMENU hiding spots=%d", int(HidingSpots().size()));
            g_breakerRecord = 6; g_breakerAction = 0; DebugDispatch(DB_BREAKER);
            Log("DBMENU edit on=%d new=%d idx=%d", int(g_bedit.on), int(g_bedit.isNew), g_bedit.idx);
            shot(1); break;
        case 2: {
            const Vec3 p0 = g_breakerSpots[g_bedit.idx].pos; const float h0 = g_breakerSpots[g_bedit.idx].heading;
            BreakerEditMove(6.0f, 3.0f, 45.0f, 0);
            const BreakerSpot& b = g_breakerSpots[g_bedit.idx];
            Log("DBMENU moved %.1f m, turned %.0f deg, z %.2f -> %.2f", Len2D(b.pos - p0), b.heading - h0, p0.z, b.pos.z);
            shot(2); break;
        }
        case 3:
            BreakerEditMove(0, 0, 0, 1);
            Log("DBMENU type -> %s #%d", mw::kBreakers[g_breakerSpots[g_bedit.idx].record].sequencer, mw::kBreakers[g_breakerSpots[g_bedit.idx].record].record);
            BreakerEditEnd(true);
            Log("DBMENU saved: edit on=%d spots=%d", int(g_bedit.on), int(g_breakerSpots.size()));
            g_test.row = DB_HIDING;
            break;
        case 4: shot(3); break;
        case 5: {
            char path[MAX_PATH]; BreakerFile(path, sizeof(path));
            Log("DBMENU complete: breaker test file deleted=%d", int(DeleteFileA(path) != 0));
            HidingFile(path, sizeof(path));
            Log("DBMENU hiding test file deleted=%d", int(DeleteFileA(path) != 0));
            step = 99; return;
        }
    }
    ++step; at = now;
}

// NF11 stage 2 (hidden, U2 test adaptation): -bgtest -shots -nobust -dbbreakerdraw - once the world is up, a temporary
// water tower (not saved) ahead of the driven car with its centre pole (support 4) kept on the car's line until 6 m
// out, so the car hits it; shots every 0.5 s for 8 s (shot_bdraw_NN). Log: NF11 breaker hit / down, zone, destroyed.
// -dbbreakerrec N: place mw::kBreakers[N] instead of the water tower (19); the support nearest the model's centre is
// kept on the car's line (the tower's centre pole, a radio tower leg).
// -dbmoment N (direct override): at the last shot, PlayBreakerMoment for mw::kBreakers[N] at the spot (checks a
// record whose model isn't ported, e.g. 10 = radiotowersupport #2 "unpause" -> amphitheatre).
// -dbbreakercop (B58): the breaker goes on the line of a moving pursuit unit (over 12 m/s) instead of the player's.
// -dbbreakerdist N (B70): the spot N m ahead instead of 45 (a faster hit)
static float PlaceDist() {
    static float d = -1;
    if (d < 0) { const char* a = strstr(GetCommandLineA(), "-dbbreakerdist "); d = a ? float(atof(a + 15)) : 45.0f; if (d < 10) d = 45.0f; }
    return d;
}
void TestBreakerDraw() {
    static int step = 0, shots = 0;
    static DWORD at = GetTickCount();
    const DWORD now = GetTickCount();
    if (step == 99 || !g_active || !g_playerCar) return;
    static int rec = -1;
    if (rec < 0) {
        const char* a = strstr(GetCommandLineA(), "-dbbreakerrec ");
        rec = a ? atoi(a + 14) : 19;
        if (rec >= mw::kBreakerCount) rec = 19;
    }
    // -dbbreakermodel SOLID: that model of the record's script (e.g. XB_CT_TIRESHOPAWNING_1B_00 with record 0)
    static int model = -2;
    if (model == -2) {
        model = -1;
        if (const char* a = strstr(GetCommandLineA(), "-dbbreakermodel ")) {
            char name[64] = {};
            sscanf_s(a + 16, "%63s", name, unsigned(sizeof(name)));
            for (int m = 0; m < mw::kBreakerModelCount; ++m) if (!strcmp(mw::kBreakerModels[m].solid, name)) model = m;
        }
    }
    static const bool copTest = strstr(GetCommandLineA(), "-dbbreakercop") != nullptr;
    static Vec3 refPos, refHead;
    auto pickRef = []() {
        refPos = g_playerPos; refHead = g_heading;
        if (!copTest) return true;
        for (const auto& c : g_cops)
            if (const CarInfo* ci = c.car ? InfoFor(c.car) : nullptr)
                if (ci->speed > 12.0f) { refPos = ci->pos; refHead = ci->heading; return true; }
        return false;
    };
    static Vec3 aim;   // the support on the car's line
    auto place = [](float dist) {
        aim = refPos + refHead * dist;
        const float hd = atan2f(refHead.y, refHead.x), ca = cosf(hd), sa = sinf(hd);
        float sx = 0, sy = 0;
        if (const mw::BreakerModel* md = BreakerModelFor(rec, model)) {
            float best = 1e9f;
            static const bool pole = strstr(GetCommandLineA(), "-dbbreakerpole") != nullptr;   // B116: the tower's centre pole
            for (int k = 0; k < md->supports; ++k) {
                if (pieces::SupportSolid(*md, k) == pole) continue;
                const float* sp = md->support[k];
                if (sp[0] * sp[0] + sp[1] * sp[1] < best) { best = sp[0] * sp[0] + sp[1] * sp[1]; sx = sp[0]; sy = sp[1]; }
            }
        }
        const Vec3 p = refPos + refHead * dist - Vec3{sx * ca - sy * sa, sx * sa + sy * ca, 0};
        g_breakerSpots.back() = {rec, Vec3{p.x, p.y, refPos.z}, hd * 57.29578f, 0, model};
    };
    if (step == 0) {
        static const bool race = strstr(GetCommandLineA(), "-race ") || PlaceDist() > 45.0f;   // under way first: far out a turn takes the car off the line
        if (now - at < 15000 || !pickRef() || (race && g_speed < 25.0f)) return;
        BreakerSpots();
        g_breakerSpots.push_back({rec, g_playerPos, 0, 0, model});
        g_breakerState.resize(g_breakerSpots.size());
        place(copTest ? 30.0f : PlaceDist());
        const Vec3& p = g_breakerSpots.back().pos;
        Log("DBBREAKERDRAW record %d %s, model %s, spot at %.1f %.1f %.1f (player %.1f %.1f %.1f)", rec, mw::kBreakers[rec].sequencer,
            BreakerModelFor(rec, model) ? BreakerModelFor(rec, model)->solid : "none", p.x, p.y, p.z, g_playerPos.x, g_playerPos.y, g_playerPos.z);
        step = 1; at = now;
        return;
    }
    const bool haveRef = pickRef();
    const float d = Len2D(aim - refPos);
    if (haveRef && g_breakerState.back().state == 0 && d > 6.0f && d < PlaceDist() + 40.0f) { place(std::min(d, PlaceDist())); g_breakerState.back().ground = false; }   // keep it on the car's line, its ground looked up again
    if (now - at >= 500) {
        char path[64]; sprintf_s(path, "scripts\\shot_bdraw_%02d.bmp", shots);
        overlay::RequestShot(path);
        Log("DBBREAKERDRAW shot %d, distance %.1f, breaker state %d angle %.2f", shots, d, g_breakerState.back().state, g_breakerState.back().angle);
        at = now;
        if (++shots >= 32 || (shots >= 16 && !arrest::MomentActive())) {   // keeps shooting through a moment scene
            step = 99;
            if (const char* a = strstr(GetCommandLineA(), "-dbmoment ")) {
                const int n = atoi(a + 10);
                if (n >= 0 && n < mw::kBreakerCount) {
                    Log("DBMOMENT forced: record %d %s #%d", n, mw::kBreakers[n].sequencer, mw::kBreakers[n].record);
                    PlayBreakerMoment(mw::kBreakers[n], g_breakerSpots.back().pos);
                }
            }
        }
    }
}

// PIT diagnosis (hidden, U2 test adaptation): -bgtest -shots -nobust -dbpittest [-dbpitu2grip] - with the forced pursuit
// on and the player's car (U2's autopilot) above 12 m/s, every 7 s the nearest unit is put 6 m ahead of it and 1.6 m to
// one side (alternating), facing the same way 4 m/s slower and coasting (DriveCop gives it no gas, brake or steering:
// tyres and the collision reaction only), so the player's front corner meets its rear quarter. Per
// trial over 2.5 s: the reaction (zone, mass scale r3, impulse k; ApplyCollisionReaction), contacts skipped by its 0.5
// m/s gate, the unit's largest heading change and yaw rate, and its speed. -dbpitu2grip: the cops keep the handling
// car's tyre grip instead of MW's (carpool), to compare. 8 trials.
void TestPit() {
    static int trial = 0;
    static double startAt = -100, lastAt = 0;
    static Vec3 h0{}, hPrev{};
    static bool sampled = false;
    static float maxAng = 0, maxRate = 0, minSpeed = 1e9f, minDist = 1e9f;
    static int side = 1;
    if (trial >= 8 || !g_active || !g_playerCar) return;
    auto angle = [](const Vec3& a, const Vec3& b) {
        return fabsf(atan2f(a.x * b.y - a.y * b.x, a.x * b.x + a.y * b.y)) * 57.29578f;
    };
    if (g_pitCar) {
        const CarInfo* ci = InfoFor(g_pitCar);
        if (ci && ci->inWorld && !sampled) { h0 = hPrev = ci->heading; sampled = true; }
        else if (ci && ci->inWorld) {
            const float dt = float(g_now - lastAt);
            const float a = angle(h0, ci->heading);
            maxAng = std::max(maxAng, a);
            if (dt > 1e-3f) maxRate = std::max(maxRate, angle(hPrev, ci->heading) / dt);
            minSpeed = std::min(minSpeed, ci->speed);
            minDist = std::min(minDist, Len(ci->pos - g_playerPos));
            hPrev = ci->heading;
        }
        lastAt = g_now;
        if (g_now - startAt < 2.5) return;
        static const char* kZone[] = {"rear side", "front side", "front", "rear", "none"};
        Log("DBPIT trial %d side %+d: %s; reactions %d, last zone %s r3 %.2f k %.2f, skipped (player dv < 0.5) %d; unit heading change max %.0f deg, yaw rate max %.0f deg/s, min speed %.1f m/s, min distance %.1f m%s",
            trial, side, ci ? ci->model : "gone", g_pitReactions, kZone[g_pitZone < 0 ? 4 : g_pitZone], g_pitR3, g_pitK, g_pitSkipped,
            maxAng, maxRate, minSpeed, minDist, strstr(GetCommandLineA(), "-dbpitu2grip") ? " (U2 grip)" : " (MW grip)");
        g_pitCar = nullptr; ++trial; side = -side;
        return;
    }
    if (g_mode == Mode::Idle || g_speed < 12.0f || g_now - startAt < 7.0) return;
    Cop* best = nullptr; float bd = 1e9f;
    for (auto& c : g_cops) {
        const CarInfo* ci = c.car ? InfoFor(c.car) : nullptr;
        if (ci && ci->inWorld && !c.roadblock && ci->dist < bd) { bd = ci->dist; best = &c; }
    }
    if (!best) return;
    const Vec3 h = g_heading, r{h.y, -h.x, 0};
    const Vec3 p = g_playerPos + h * 6.0f + r * (1.6f * float(side));
    const float pos[4] = {p.x, p.y, g_playerPos.z + 0.5f, 1.0f};
    if (!PlaceCar(static_cast<BYTE*>(best->car), pos, h.x, h.y, std::max(g_speed - 4.0f, 0.0f))) { startAt = g_now - 5.0; return; }
    g_pitCar = best->car; g_pitZone = -1; g_pitSkipped = g_pitReactions = 0; g_pitR3 = g_pitK = 0;
    sampled = false; maxAng = maxRate = 0; minSpeed = minDist = 1e9f;
    startAt = lastAt = g_now;
    Log("DBPIT trial %d: unit %d placed 6 m ahead, %+.1f m to the side, %.1f m/s (player %.1f m/s)", trial, best->unit, 1.6f * side,
        std::max(g_speed - 4.0f, 0.0f), g_speed);
}

void TestDebugCopControls() {
    if (!bgtest::On() || !strstr(GetCommandLineA(), "-dbcoptest")) return;
    static int step = 0, attempts = 0;
    static void* original = nullptr;
    static DWORD at = GetTickCount(), began = at;
    const DWORD now = GetTickCount();
    if (step == 99) return;
    if (now - began > 100000) { Log("DBCOP FAIL timeout step=%d", step); DebugDispatch(DB_CAPTURE); step = 99; return; }
    if (!g_active || now - at < 2000 || !DebugWorldReady()) return;
    if (step == 0) {
        if (now - at < 5000) return;
        g_debug = true; g_test.row = DB_COP;
        DebugDispatch(DB_COP); // rejects before session activation
        DebugDispatch(DB_SESSION);
        if (!g_test.active) { Log("DBCOP normal locked=%d", int(!g_test.active)); DebugDispatch(DB_CAPTURE); step = 99; return; }
        bool placed = false;
        for (int i = 0; i < 8 && !placed; ++i) placed = TestPutPlayerOnRoad(20, 300);
        if (!placed) { Log("DBCOP FAIL player fixture"); DebugDispatch(DB_CAPTURE); step = 99; return; }
        DebugDispatch(DB_BRAKE);
        for (int i = 0; i < kMaxCars; ++i) if (g_cars[i].car && !g_testCops.count(g_cars[i].car)) {
            g_test.visionSlot = i; break;
        }
        const int active = ActiveCopVehicles();
        g_test.copAction = 1; DebugDispatch(DB_COP);
        Log("DBCOP unowned dismissal: active=%d/%d owned=%u pass=%d", ActiveCopVehicles(), active, unsigned(g_testCops.size()),
            int(active == ActiveCopVehicles() && g_testCops.empty()));
        g_test.copAction = 0; g_test.copModel = 0; g_test.copCount = 2;
        step = 1; at = now;
    } else if (step == 1) {
        if (g_testCops.empty()) {
            if (++attempts > 20) { Log("DBCOP FAIL no accepted placement"); DebugDispatch(DB_CAPTURE); step = 99; return; }
            g_test.copSide = (attempts - 1) % 4; g_test.copDistance = 30 + ((attempts - 1) / 4) * 10;
            Log("DBCOP fixture explicit request attempt=%d side=%d distance=%d", attempts, g_test.copSide, g_test.copDistance);
            DebugDispatch(DB_COP); at = now; return;
        }
        original = *g_testCops.begin();
        for (int i = 0; i < kMaxCars; ++i) if (g_cars[i].car == original) g_test.visionSlot = i;
        const CarInfo* ci = InfoFor(original);
        Log("DBCOP accepted placement: owned=%u native-type=%d model=%s pass=%d", unsigned(g_testCops.size()),
            ReadTypeIndex(original, g_typePtrOffset, g_typeOffset), ci ? ci->model : "NONE",
            int(ci && ci->inWorld && ci->patrol && ReadTypeIndex(original, g_typePtrOffset, g_typeOffset) == carpool::CopTypeByName("copmidsize")));
        g_test.visionPanel = true; DebugDispatch(DB_CAPTURE);
        // A model still streaming must retain the old owned car until replacement succeeds.
        g_test.copAction = 2; g_test.copModel = 2; g_test.copSide = 1; g_test.copDistance = 50;
        DebugDispatch(DB_COP);
        Log("DBCOP replacement first request: old-owned=%d new-owned=%u", int(g_testCops.count(original)), unsigned(g_testCops.size()));
        step = 2; at = now; attempts = 0;
    } else if (step == 2) {
        if (g_testCops.count(original) && ++attempts < 8) { DebugDispatch(DB_COP); at = now; return; }
        Log("DBCOP replacement outcome: replaced=%d owned=%u old-retained-on-rejection=%d", int(!g_testCops.count(original)),
            unsigned(g_testCops.size()), int(g_testCops.count(original)));
        if (g_testCops.empty()) { Log("DBCOP FAIL lost owned cop"); DebugDispatch(DB_CAPTURE); step = 99; return; }
        void* selected = *g_testCops.begin();
        for (int i = 0; i < kMaxCars; ++i) if (g_cars[i].car == selected) g_test.visionSlot = i;
        DebugDispatch(DB_CAPTURE);
        const size_t before = g_testCops.size();
        g_test.copAction = 1; DebugDispatch(DB_COP);
        Log("DBCOP dismissal: before=%u after=%u managed=%d pass=%d", unsigned(before), unsigned(g_testCops.size()), int(Managed(selected)),
            int(g_testCops.size() + 1 == before && !Managed(selected)));
        DebugDispatch(DB_SESSION);
        Log("DBCOP complete: session=%d owned=%u pass=%d (placement/ownership controls; no NF12)", int(g_test.active),
            unsigned(g_testCops.size()), int(!g_test.active && g_testCops.empty()));
        step = 99;
    }
}

// B50 fixture (hidden, U2 test adaptation): -bgtest -debugmenu -shots -dbmodeltest MODEL - a debug session, the player
// car stopped on a road, and the debug menu's cop spawn (DB7: one MODEL car 15 m in front) so that pursuitcam's
// -modelinspect view (same MODEL) photographs it from four sides. No pursuit, no gameplay claim.
// MODEL "all" (with -copshot): every cop model in turn, each dismissed once photographed. -breakerkill: a pursuit
// breaker's zone (BreakerStopCops, 5 m, 1 s) falls on the placed cop, so the photos show the full damage.
void TestDebugModelView() {
    const char* arg = strstr(GetCommandLineA(), "-dbmodeltest ");
    if (!bgtest::On() || !arg) return;
    static int step = 0, attempts = 0;
    static bool all = false;
    static const bool breakerKill = strstr(GetCommandLineA(), "-breakerkill") != nullptr;
    static DWORD at = GetTickCount(), began = at;
    const DWORD now = GetTickCount();
    if (step == 99) return;
    if (now - began > (all ? 300000u : 120000u)) { Log("DBMODEL FAIL timeout step=%d", step); step = 99; return; }
    if (!g_active || now - at < 2000 || !DebugWorldReady()) return;
    if (step == 0) {
        if (now - at < 5000) return;
        char model[16] = "";
        if (sscanf_s(arg + 13, "%15s", model, unsigned(sizeof(model))) != 1) { step = 99; return; }
        int idx = -1;
        for (int i = 0; i < 10; ++i) if (!_stricmp(kTestCopModels[i], model)) idx = i;
        if (!_stricmp(model, "all")) { all = true; idx = 0; }
        if (idx < 0) { Log("DBMODEL FAIL unknown model %s", model); step = 99; return; }
        g_debug = true; g_test.row = DB_COP;
        DebugDispatch(DB_SESSION);
        if (!g_test.active) { Log("DBMODEL FAIL no debug session"); step = 99; return; }
        bool placed = false;
        for (int i = 0; i < 8 && !placed; ++i) placed = TestPutPlayerOnRoad(20, 300);
        if (!placed) { Log("DBMODEL FAIL player fixture"); step = 99; return; }
        DebugDispatch(DB_BRAKE);
        g_test.copAction = 0; g_test.copModel = idx; g_test.copCount = 1; g_test.copSide = 0; g_test.copDistance = 15;
        Log("DBMODEL fixture: %s, 1 car, FRONT 15 m", model);
        step = 1; at = now;
    } else if (step == 1) {
        if (!g_testCops.empty()) {
            void* car = *g_testCops.begin();
            Log("DBMODEL placed: %p %s", car, kTestCopModels[g_test.copModel]);
            g_debug = false;   // panel off for the photos
            if (breakerKill) BreakerStopCops(CarPos(car), 5.0f, 1.0f);
            step = all ? 2 : 99; at = now;
            return;
        }
        if (++attempts > 20) { Log("DBMODEL FAIL no placement"); step = 99; return; }
        g_test.copSide = (attempts - 1) % 4; g_test.copDistance = 12 + ((attempts - 1) / 4) * 3;
        DebugDispatch(DB_COP); at = now;
        if (!g_testCops.empty()) g_debug = false;   // panel off before pursuitcam's views start
    } else if (step == 2) {   // "all": the next model once this one is photographed
        const char* model = kTestCopModels[g_test.copModel];
        const bool done = photomode::TestCopShotDone(model);
        if (!done && now - at < 40000) return;
        if (!done) Log("DBMODEL FAIL no photos of %s", model);
        const std::vector<void*> cars(g_testCops.begin(), g_testCops.end());
        for (void* car : cars) DebugDismissCop(car);
        g_testCops.clear();
        if (g_test.copModel == 9) { Log("DBMODEL all done"); step = 99; return; }
        ++g_test.copModel; g_test.copSide = 0; g_test.copDistance = 15; attempts = 0;
        g_debug = true;
        step = 1; at = now;
    }
}

void TestDebugAudioControls() {
    if (!bgtest::On() || !strstr(GetCommandLineA(), "-dbaudiotest")) return;
    static int step = 0, cash = 0;
    static long long bounty = 0;
    static DWORD at = GetTickCount(), began = at;
    const DWORD now = GetTickCount();
    if (step == 99) return;
    if (now - began > 100000) { Log("DBAUDIO FAIL timeout step=%d", step); DebugDispatch(DB_CAPTURE); step = 99; return; }
    if (!g_active || !DebugWorldReady() || now - at < 2000) return;
    if (step == 0) {
        if (now - at < 5000) return;
        g_debug = true; g_test.audioPanel = true; g_test.row = DB_AUDIO;
        DebugDispatch(DB_AUDIO); DebugDispatch(DB_SESSION);
        if (!g_test.active) { Log("DBAUDIO normal locked=%d", int(!g_test.active)); DebugDispatch(DB_CAPTURE); step = 99; return; }
        cash = Read<int>(kCareerCash); bounty = g_totalBounty;
        g_test.audioCue = 0; DebugDispatch(DB_AUDIO);
        step = 1; at = now;
    } else if (step == 1) {
        Log("DBAUDIO radio preview: busy=%d owned=%d mode=%d pass=%d", int(chatter::Busy()), int(chatter::PreviewActive()), int(g_mode),
            int(chatter::Busy() && chatter::PreviewActive() && g_mode == Mode::Idle));
        DebugDispatch(DB_AUDIO); // explicit busy rejection, not a stolen/replaced transmission
        DebugDispatch(DB_CAPTURE);
        DebugDispatch(DB_AUDIO_STOP);
        g_test.audioCue = chatter::EVENT_COUNT; DebugDispatch(DB_AUDIO);
        step = 2; at = now;
    } else if (step >= 2 && step <= 6) {
        const int theme = step <= 3 ? 0 : step - 3;
        Log("DBAUDIO music preview: step=%d theme=%d playing=%d owned=%d mode=%d pass=%d", step, theme,
            int(music::Playing()), int(music::PreviewActive()), int(g_mode), int(g_mode == Mode::Idle && music::PreviewActive()));
        if (step == 2 || step == 6) DebugDispatch(DB_CAPTURE);
        DebugDispatch(DB_AUDIO_STOP);
        if (step < 6) {
            g_test.audioCue = chatter::EVENT_COUNT + (step <= 2 ? 0 : step - 2); DebugDispatch(DB_AUDIO);
            ++step; at = now;
        } else {
            g_test.audioCue = chatter::EVENT_COUNT + 4; DebugDispatch(DB_AUDIO);
            Log("DBAUDIO 911 report: pass=%d", int(strstr(g_test.status, "911 REPORT QUEUED") != nullptr));
            Log("DBAUDIO no outcome: cash=%d/%d bounty=%lld/%lld mode=%d pass=%d", Read<int>(kCareerCash), cash,
                g_totalBounty, bounty, int(g_mode), int(Read<int>(kCareerCash) == cash && g_totalBounty == bounty && g_mode == Mode::Idle));
            DebugDispatch(DB_SESSION);
            step = 7; at = now;
        }
    } else if (step == 7) {
        Log("DBAUDIO cleanup: radio=%d music=%d session=%d pass=%d", int(chatter::PreviewActive()), int(music::PreviewActive()),
            int(g_test.active), int(!chatter::PreviewActive() && !music::PreviewActive() && !g_test.active));
        DebugDispatch(DB_CAPTURE);
        Log("DBAUDIO complete (isolated previews; backend states; muted/No Profile; no NF12)"); step = 99;
    }
}

void TestDebugTransitionControls() {
    if (!bgtest::On() || !strstr(GetCommandLineA(), "-dbtransitiontest")) return;
    static int step = 0, cycles = 0;
    static DWORD at = GetTickCount(), began = at;
    const DWORD now = GetTickCount();
    if (step == 99) return;
    if (now - began > 200000) { Log("DBRETURN FAIL timeout step=%d", step); DebugDispatch(DB_CAPTURE); step = 99; return; }
    if (now - at < 2000) return;
    if (step == 0) {
        if (!DebugWorldReady() || now - at < 5000) return;
        g_debug = true; g_test.row = DB_GARAGE; g_return.panel = true;
        g_return.action = 1; DebugDispatch(DB_GARAGE); DebugDispatch(DB_SESSION);
        if (!g_test.active) { Log("DBRETURN normal locked=%d", int(!g_test.active)); DebugDispatch(DB_CAPTURE); step = 99; return; }
        bool placed = false;
        for (int i = 0; i < 8 && !placed; ++i) placed = TestPutPlayerOnRoad(20, 300);
        if (!placed) { Log("DBRETURN FAIL road fixture"); DebugDispatch(DB_CAPTURE); step = 99; return; }
        DebugDispatch(DB_BRAKE); step = 1; at = now;
    } else if (step == 1) {
        if (!DebugWorldReady() || Kmh() > 1) return;
        g_return.action = 1; DebugDispatch(DB_GARAGE);
        Log("DBRETURN native garage request: cycle=%d phase=%d mode=%d pass=%d", cycles, g_return.phase, int(g_mode), int(g_return.phase == 1 && g_mode == Mode::Idle));
        step = 2; at = now;
    } else if (step == 2) {
        if (!DebugGarageVisible() || g_return.phase) return;
        g_return.action = 0; DebugDispatch(DB_GARAGE);
        Log("DBRETURN native bookmark: cycle=%d valid=%d pass=%d", cycles, int(g_return.bookmark), int(g_return.bookmark));
        DebugDispatch(DB_CAPTURE); step = 3; at = now;
    } else if (step == 3) {
        if (!DebugGarageVisible()) return;
        g_return.action = 2; DebugDispatch(DB_GARAGE);
        Log("DBRETURN native explore request: cycle=%d phase=%d pass=%d", cycles, g_return.phase, int(g_return.phase == 3));
        step = 4; at = now;
    } else if (step == 4) {
        if (!g_return.actual || g_return.phase || !DebugWorldReady()) return;
        Log("DBRETURN observed spawn: cycle=%d error=%.3f clock=%.4f/%.4f pass=%d (measurement, not a garage-exit correctness claim)", cycles,
            Len(g_return.actualPos - g_return.requestedPos), g_return.clockBefore, g_return.clockAfter,
            int(g_return.requested && g_return.actual && g_return.clockAfter >= g_return.clockBefore));
        DebugDispatch(DB_CAPTURE);
        if (++cycles < 2) { DebugDispatch(DB_BRAKE); step = 1; at = now; }
        else {
            DebugDispatch(DB_SESSION);
            Log("DBRETURN complete cycles=%d session=%d pass=%d (native Quit-to-Crib/Explore only; no shop-entry/NF12 test)", cycles,
                int(g_test.active), int(!g_test.active)); step = 99;
        }
    }
}

void TestArrestCatalogue() {
    if (!bgtest::On() || !strstr(GetCommandLineA(), "-dbscenetest")) return;
    static int step = 0, scene = 1, captures = 0;
    static DWORD at = GetTickCount(), began = at;
    const DWORD now = GetTickCount();
    if (step == 99) return;
    if (now - began > 400000) { Log("DBCAT FAIL timeout scene=%d step=%d", scene, step); DebugDispatch(DB_CAPTURE); step = 99; return; }
    if (!g_active) return;
    const arrest::Status a = arrest::GetStatus();
    if (step == 0) {
        if (!DebugWorldReady() || now - at < 5000) return;
        g_debug = true; g_test.row = DB_SCENE; g_test.arrestPanel = true;
        DebugDispatch(DB_SESSION);
        bool placed = false;
        if (g_test.active) for (int i = 0; i < 8 && !placed; ++i) placed = TestPutPlayerOnRoad(20, 300);
        if (!placed) { Log("DBCAT FAIL session/road fixture"); DebugDispatch(DB_CAPTURE); step = 99; return; }
        DebugDispatch(DB_BRAKE); step = 1; at = now;
    } else if (step == 1) {
        if (!DebugWorldReady()) return;
        if (Kmh() > 1) { if (g_test.pedals != 1) DebugDispatch(DB_BRAKE); return; }
        g_test.requestedHeat = scene <= 8 ? 1 : 2; DebugDispatch(DB_HEAT);
        g_test.scene = scene;
        Log("DBCAT explicit catalogue preview: index=%d scene=%s heat=%d; NOT NATURAL BUST/SELECTION EVIDENCE", scene, arrest::SceneName(scene), g_heat);
        DebugDispatch(DB_SCENE); captures = 0;
        if (!g_test.preview) { Log("DBCAT FAIL request scene=%d reason=%s", scene, arrest::GetStatus().reason); DebugDispatch(DB_CAPTURE); step = 99; return; }
        step = 2; at = now;
    } else if (step == 2) {
        if (g_test.preview && arrest::Playing() && captures < 2 && a.time > (captures ? a.length * 0.65f : std::min(1.0f, a.length * 0.25f))) {
            ++captures; DebugDispatch(DB_CAPTURE);
        }
        if (g_test.preview) return;
        Log("DBCAT result: index=%d scene=%s played=%d captures=%d reason=%s mode=%d results=%d pass=%d", scene, a.scene,
            int(a.playbackStarted), captures, a.reason, int(g_mode), int(mwhud::ShowingResults()),
            int(a.playbackStarted && !strcmp(a.reason, "FINISHED") && captures == 2 && g_mode == Mode::Idle && !mwhud::ShowingResults()));
        if (++scene < arrest::SceneCount()) { DebugDispatch(DB_BRAKE); step = 1; at = now; }
        else { step = 3; at = now; }
    } else if (step == 3 && DebugWorldReady()) {
        DebugDispatch(DB_SESSION);
        Log("DBCAT complete scenes=%d session=%d (isolated preview only; no NF12)", scene - 1, int(g_test.active)); step = 99;
    }
}

void TestNaturalBustAndReturn() {
    if (!bgtest::On() || !strstr(GetCommandLineA(), "-dbnaturalbusttest")) return;
    static int step = 0, heat = 1, attempts = 0, captures = 0;
    static DWORD at = GetTickCount(), began = at;
    static bool sawArrest = false;
    const DWORD now = GetTickCount();
    if (step == 99) return;
    if (now - began > 180000) { Log("NF2NAT FAIL timeout step=%d heat=%d", step, heat); DebugDispatch(DB_CAPTURE); step = 99; return; }
    const arrest::Status a = arrest::GetStatus();
    if (step == 0) {
        if (!DebugWorldReady() || now - at < 5000) return;
        g_debug = true; g_test.row = DB_BRAKE; g_test.arrestPanel = true; g_return.panel = true;
        DebugDispatch(DB_SESSION);
        if (!g_test.active) { Log("NF2NAT FAIL isolated session"); step = 99; return; }
        const char* h = strstr(GetCommandLineA(), "-heat "); heat = h ? Clamp(atoi(h + 6), 1, 3) : 1;
        g_test.requestedHeat = heat; DebugDispatch(DB_HEAT); DebugDispatch(DB_LOCK);
        bool placed = false;
        for (int i = 0; i < 8 && !placed; ++i) placed = TestPutPlayerOnRoad(20, 300);
        if (!placed) { Log("NF2NAT FAIL road fixture"); DebugDispatch(DB_CAPTURE); step = 99; return; }
        DebugDispatch(DB_BRAKE); ResolveNativeGarageExit();
        g_test.copCount = 1; g_test.copAction = 0;
        for (int i = 0; i < 10; ++i) if (!_stricmp(kTestCopModels[i], H().cops[0].vehicle)) g_test.copModel = i;
        Log("NF2NAT fixture: heat=%d model=%s heat-lock=1 full-brake=1 natural-bust-eligibility=REQUIRED; pursuit start/placement are forced", heat, kTestCopModels[g_test.copModel]);
        step = 1; at = now;
    } else if (step == 1) {
        if (!DebugWorldReady() || now - at < 2000 || Kmh() > 1) return;
        if (g_testCops.empty()) {
            if (++attempts > 20) { Log("NF2NAT FAIL placement fixture"); DebugDispatch(DB_CAPTURE); step = 99; return; }
            g_test.copSide = (attempts - 1) % 4; g_test.copDistance = 10 + ((attempts - 1) / 8) * 10;
            DebugDispatch(DB_COP); at = now; return;
        }
        g_test.scene = 0; DebugDispatch(DB_FORCE_START);
        Log("NF2NAT wait normal bust: heat=%d scene=MW_RANDOM NoBust=%d mode=%d", heat, int(g_cfg.testNoBust), int(g_mode));
        step = 2; at = now;
    } else if (step == 2) {
        if (g_arrestPending) sawArrest = true;
        // -forcebust: the debug menu's bust 5 s in (tests of BustedScene; the arrest itself isn't under test)
        static bool forced = false, results = false;
        static DWORD bustAt = 0;
        if (!forced && strstr(GetCommandLineA(), "-forcebust") && now - at > 5000 && g_mode != Mode::Idle) {
            forced = true; bustAt = now; DebugDispatch(DB_BUST);
        }
        if (!results && mwhud::ShowingResults()) {
            results = true;
            Log("NF2NAT results page %.1f s after the bust: BustedScene=%d scene played=%d", (now - bustAt) / 1000.0f,
                int(g_cfg.bustedScene), int(a.playbackStarted));
            DebugDispatch(DB_CAPTURE);
        }
        if (arrest::Playing() && captures < 3 && a.time > 1 + captures * 2.5f) { ++captures; DebugDispatch(DB_CAPTURE); }
        if (!DebugGarageVisible()) return;
        Log("NF2NAT integrated outcome: heat=%d actual-heat=%d scene=%s played=%d reason=%s captures=%d pass=%d", heat, a.heat, a.scene,
            int(a.playbackStarted), a.reason, captures, int(sawArrest && a.playbackStarted && a.heat == heat && !strcmp(a.reason, "FINISHED") && captures >= 2));
        DebugReturnLog("POST-NATURAL-BUST GARAGE"); DebugDispatch(DB_CAPTURE);
        g_return.action = 4; DebugDispatch(DB_GARAGE);
        Log("NF2NAT physical bookmark: pass=%d", int(g_return.bookmark && Len(g_return.bookmarkPos - g_garageExit.pos) < 0.001f));
        step = 3; at = now;
    } else if (step == 3) {
        if (now - at < 2000 || !DebugGarageVisible()) return;
        g_return.action = 2; DebugDispatch(DB_GARAGE);
        Log("NF2NAT explore queued: physical-exit=%d phase=%d pass=%d", int(g_garageExit.valid), g_return.phase,
            int(g_garageExit.valid && g_return.phase == 3));
        step = 4; at = now;
    } else if (step == 4) {
        if (!g_return.actual || !DebugWorldReady() || now - g_return.spawnAt < 2500) return;
        Log("NF2NAT garage return: actual=%.3f %.3f %.3f marker=%.3f %.3f %.3f error=%.3f pass=%d", g_return.actualPos.x,
            g_return.actualPos.y, g_return.actualPos.z, g_garageExit.pos.x, g_garageExit.pos.y, g_garageExit.pos.z,
            Len(g_return.actualPos - g_garageExit.pos), int(g_garageExit.valid && Len(g_return.actualPos - g_garageExit.pos) < 2));
        DebugDispatch(DB_CAPTURE); DebugDispatch(DB_SESSION);
        Log("NF2NAT complete heat=%d (natural bust eligibility; forced start/placement; No Profile/muted; no NF12)", heat); step = 99;
    }
}

// B71 hidden test (-bgtest -rbtest -rbcooldown -shots): once the pursuit has a roadblock with cars, the debug menu's
// forced cooldown (ForceCooldownState); then shots every 2 s for 12 s. The log shows the MW release / sight lines.
void TestRoadblockCooldown() {
    static const bool on = bgtest::On() && strstr(GetCommandLineA(), "-rbcooldown");
    static int phase = 0, shots = 0;
    static double at = 0;
    if (!on || phase == 2) return;
    if (phase == 0 && g_mode == Mode::Pursuit && !g_startPending) {
        for (const auto& rb : g_roadblocks) if (rb.ofPursuit && !rb.cars.empty()) {
            Log("RBCOOLDOWN: roadblock %d (%d cars) %.0f m away: forcing cooldown", rb.id, int(rb.cars.size()), Len(rb.pos - g_playerPos));
            ForceCooldownState();
            phase = 1; at = g_now;
            break;
        }
    } else if (phase == 1 && g_now - at >= 2.0 * shots) {
        char path[64]; sprintf_s(path, "scripts\\shot_rbcd_%02d.bmp", shots);
        overlay::RequestShot(path);
        Log("RBCOOLDOWN t=%.1f s: mode %d, unseen %.1f s, units %d, roadblock cars %d", g_now - at, int(g_mode), g_sinceSeen, int(g_cops.size()), RoadblockCars());
        if (++shots > 6) phase = 2;
    }
}

// DB22 hidden test (-bgtest -debugmenu -dbautosession -dbrhinotest -nopursuit -rbfast -shots -nobust): CALL RHINOS is refused without a pursuit;
// then a forced heat 5 (-heat N) pursuit and up to five calls (at 6 Cross comes after 60 s and bars them), the next one 4 s after the last support ended. RHINOTEST lines
// follow each Rhino twice a second (distance to the suspect, speed); shots of the menu and of each charge.
void TestRhinoCall() {
    static const bool on = bgtest::On() && strstr(GetCommandLineA(), "-dbrhinotest");
    static int step = 0, calls = 0, placed = 0, shots = 0;
    static double at = 0, line = 0;
    if (!on || step == 99 || !g_active) return;
    if (step == 0) {
        if (!g_test.active || !DebugWorldReady() || g_mode != Mode::Idle) return;
        g_debug = true; g_test.row = DB_RHINOS;
        DebugDispatch(DB_RHINOS);
        Log("RHINOTEST without a pursuit: refused=%d", int(!g_support.state));
        const char* h = strstr(GetCommandLineA(), "-heat ");
        g_test.requestedHeat = h ? Clamp(atoi(h + 6), 1, 6) : 5; DebugDispatch(DB_HEAT); DebugDispatch(DB_LOCK); DebugDispatch(DB_FORCE_START);
        step = 1; at = g_now;
    } else if (step == 1 || step == 3) {   // wait for the pursuit / between two calls
        if (g_mode != Mode::Pursuit || g_startPending || g_support.state || g_now - at < (step == 1 ? 6.0 : 4.0)) return;
        g_debug = true;
        DebugDispatch(DB_RHINOS);
        ++calls; placed = shots = 0; step = 2; at = g_now;
        Log("RHINOTEST call %d: state %d", calls, g_support.state);
        const float left = g_support.duration;
        DebugDispatch(DB_RHINOS);   // a second call while they are on their way: refused, the request unchanged
        Log("RHINOTEST call %d again: refused=%d", calls, int(g_support.state == 1 && g_support.duration == left && strstr(g_test.status, "ALREADY")));
    } else if (step == 2) {
        int n = 0;
        float nearest = 1e9f;
        const bool say = g_now - line >= 0.5;
        for (const Cop& c : g_cops) {
            if (!c.support || c.leader) continue;
            const CarInfo* ci = InfoFor(c.car);
            if (!ci) continue;
            ++n;
            Vec3 v{}; BodyVelocity(c.car, &v);
            const float d = Len(ci->pos - g_playerPos);
            nearest = std::min(nearest, d);
            if (say) Log("RHINOTEST call %d unit %d: %.0f m from the suspect, %.0f km/h, at %.0f %.0f %.1f, ram %d", calls, c.unit, d,
                         Len(v) * 3.6f, ci->pos.x, ci->pos.y, ci->pos.z, int(c.headOnRam));
        }
        if (say) line = g_now;
        if (n && !placed) { placed = n; Log("RHINOTEST call %d: %d placed after %.1f s", calls, n, g_now - at); }
        if (shots == 0 && g_now - at > 0.5) { char p[64]; sprintf_s(p, "scripts\\shot_rhino_%d_menu.bmp", calls); overlay::RequestShot(p); shots = 1; }
        else if (shots == 1 && n && nearest < 60.0f) { g_debug = false; char p[64]; sprintf_s(p, "scripts\\shot_rhino_%d_near.bmp", calls); overlay::RequestShot(p); shots = 2; }
        if (!g_support.state) {
            Log("RHINOTEST call %d over: %d placed, %.1f s", calls, placed, g_now - at);
            step = calls >= 5 ? 99 : 3; at = g_now;
            if (step == 99) Log("RHINOTEST complete");
        }
    }
}

void TestSearchProgress() {
    if (!bgtest::On() || !strstr(GetCommandLineA(), "-dbsearchtest")) return;
    static int step = 0;
    static DWORD at = GetTickCount(), began = at;
    static float held = 0;
    static bool shotQueued = false;
    const DWORD now = GetTickCount();
    if (step == 99) return;
    if (now - began > 120000) { Log("DBSEARCH FAIL timeout step=%d", step); DebugDispatch(DB_CAPTURE); step = 99; return; }
    if (step == 0) {
        if (!DebugWorldReady() || now - at < 5000) return;
        g_debug = true; DebugDispatch(DB_SESSION);
        if (!g_test.active) { Log("DBSEARCH FAIL isolation"); step = 99; return; }
        g_test.requestedHeat = 1; DebugDispatch(DB_HEAT); DebugDispatch(DB_BRAKE); DebugDispatch(DB_FORCE_START);
        g_heatFraction = 0.9999f;
        Log("DBSEARCH fixture: forced start/heat fraction1.9999; natural fractional advance; NoBust=%d", int(g_cfg.testNoBust));
        step = 1; at = now;
    } else if (step == 1 && g_heat == 2) {
        Log("DBSEARCH overshoot: heat=%d fraction=%.8f pass=%d", g_heat, g_heatFraction, int(g_heatFraction > 0 && g_heatFraction < 0.01f));
        held = g_heatFraction; DebugDispatch(DB_LOCK);
        step = 2; at = now;
    } else if (step == 2 && now - at > 2000) {
        Log("DBSEARCH lock: before=%.8f after=%.8f pass=%d", held, g_heatFraction, int(held == g_heatFraction));
        DebugDispatch(DB_LOCK); g_test.stateAction = 1; DebugDispatch(DB_COOLDOWN); DebugDispatch(DB_HOLD_TIMERS);
        held = g_heatFraction; g_cooldownLeft = g_cooldownTotal;
        Log("DBSEARCH bar fixture: elapsed=0 total=%.3f (timer override only; no shop interaction)", g_cooldownTotal);
        step = 3; at = now;
    } else if (step >= 3 && step <= 5 && now - at > 2000) {
        if (!shotQueued) {
            Log("DBSEARCH search hold: sample=%d heat=%d before=%.8f after=%.8f mode=%d pass=%d", step - 3,
                g_heat, held, g_heatFraction, int(g_mode), int(held == g_heatFraction && g_mode == Mode::Cooldown));
            DebugDispatch(DB_CAPTURE); shotQueued = true; at = now; return;
        }
        shotQueued = false; // leave the requested state intact until Present has saved its frame
        if (step < 5) {
            g_cooldownLeft = step == 3 ? g_cooldownTotal * 0.5f : 0;
            Log("DBSEARCH bar fixture: elapsed=%.3f total=%.3f (timer override only)", g_cooldownTotal - g_cooldownLeft, g_cooldownTotal);
            ++step; at = now;
        } else {
            g_test.stateAction = 4; DebugDispatch(DB_COOLDOWN); DebugDispatch(DB_FORCE_START);
            Log("DBSEARCH restart preservation: before=%.8f after=%.8f pass=%d", held, g_heatFraction, int(held == g_heatFraction));
            step = 6; at = now;
        }
    } else if (step == 6 && DebugWorldReady()) {
        g_test.stateAction = 4; DebugDispatch(DB_COOLDOWN); step = 7;
    } else if (step == 7 && DebugWorldReady() && g_mode == Mode::Idle) {
        DebugDispatch(DB_SESSION);
        if (g_test.active) return;
        Log("DBSEARCH complete session=%d (forced fixtures; no search-removal/NF12/natural-trigger claim)", int(g_test.active)); step = 99;
    }
}

void TestSightSample() {
    if (!bgtest::On() || !strstr(GetCommandLineA(), "-sightcompare")) return;
    static bool done = false;
    static DWORD at = 0;
    if (done || !g_active || g_paused || arrest::Active() || GetTickCount() - at < 1000) return;
    // Rounded endpoints from the baseline's real patrol-eligibility log, already raised0.5m.
    // Query loaded collision only: no player/cop placement, event injection or outcome.
    const Vec3 a{1557, -366, 32}, b{1451, -299, 25};
    if (Len2D(g_playerPos - b) > 250) return;
    at = GetTickCount(); Vec3 h{};
    const bool f2 = worldray::Hit(a, b, worldray::CAT_F2), plain = worldray::Hit(a, b, worldray::CAT_PLAIN, &h);
    if (!plain) return; // wait until the recorded section is loaded
    const bool corrected = MwRayClear({a.x, a.y, a.z - 0.5f}, {b.x, b.y, b.z - 0.5f});
    const bool steep = worldray::Hit(a, b, worldray::CAT_PLAIN | worldray::STEEP_ONLY);
    const Vec3 shortEnd = g_playerPos + g_heading * 0.25f;
    const bool shortClear = MwRayClear(g_playerPos, shortEnd);
    // B23 (2026-11-15): the sample's plain hit is road / ground (the P1 report's dumps), not a wall; MW's barrier-only
    // ray (0x408810) lets it through, so the steep-only sight now passes it: pass = F2 clear, plain (ground) hit, no
    // steep plain hit, sight clear, short line clear.
    Log("P1 replay fixture: rounded-baseline-endpoints F2-blocked=%d plain-blocked=%d steep-plain-blocked=%d sight-clear=%d short-clear=%d hit=%.3f %.3f %.3f pass=%d; NO PHYSICAL PLACEMENT/TRIGGER",
        int(f2), int(plain), int(steep), int(corrected), int(shortClear), h.x, h.y, h.z, int(!f2 && plain && !steep && corrected && shortClear));
    done = true;
}

void TestResultsSequence() {
    if (!bgtest::On() || !strstr(GetCommandLineA(), "-dbresultstest")) return;
    static int step = 0, lastReward = 0, captures = 0;
    static bool captured = false;
    static DWORD at = GetTickCount(), began = at;
    static mwhud::Results replay{};
    static long long awarded = 0;
    static int wallet = 0;
    const DWORD now = GetTickCount();
    if (step == 99) return;
    if (now - began > 140000) { Log("DBRESULTS FAIL timeout step=%d phase=%s", step, mwhud::ResultsPhase()); DebugDispatch(DB_CAPTURE); step = 99; return; }
    if (step == 0) {
        if (!DebugWorldReady() || now - at < 5000) return;
        DebugDispatch(DB_SESSION);
        if (!g_test.active) { Log("DBRESULTS FAIL isolation"); step = 99; return; }
        g_debug = false; g_test.requestedHeat = 1; DebugDispatch(DB_HEAT); DebugDispatch(DB_LOCK);
        DebugDispatch(DB_BRAKE); DebugDispatch(DB_FORCE_START); step = 1; at = now;
    } else if (step == 1 && DebugWorldReady() && g_mode == Mode::Pursuit) {
        g_stats.bounty = 0; g_stats.gains.clear();
        RecordBounty(100, "TEST 10 s PURSUIT TIME", true);
        RecordBounty(250, "TEST CRUISER x1", false);
        RecordBounty(500, "TEST CRUISER x2", false);
        for (int i = 0; i < mw::INFRACTION_COUNT; ++i) AddInfraction(mw::InfractionId(i));
        g_stats.copsDestroyed = 2;
        Log("DBRESULTS fixture:3 gains total850/all8 infractions; FORCED DATA + ESCAPE; no natural rewards/NF12 claim");
        EndPursuit(false); replay = SnapshotResults(false); awarded = g_totalBounty; wallet = Read<int>(kCareerCash);
        step = 2; at = now;
    } else if (step == 2) {
        if (!strcmp(mwhud::ResultsPhase(), "BOUNTY")) {
            if (lastReward != mwhud::RewardStep()) { lastReward = mwhud::RewardStep(); captured = false; at = now; }
            if (!captured && now - at > 800) { DebugDispatch(DB_CAPTURE); captured = true; ++captures; }
            // MW 0x56A5E0: the rewards screen ends on its final state and waits for Continue (PAD_ACCEPT)
            static DWORD finalShot = 0;   // the frame is saved at the next Present: Continue waits for it
            if (mwhud::RewardsFinished() && captured && !finalShot && now - at > 6000) { DebugDispatch(DB_CAPTURE); finalShot = now; }
            if (finalShot && now - finalShot > 700) {   // last item 3.36 s + final 2.0 s (POS2, title 1.64 s), then Continue
                finalShot = 0;
                const bool paid = mwhud::CloseResults();
                Log("DBRESULTS rewards final: items=%d captures=%d continue->%s paid=%d pass=%d", mwhud::RewardStep(), captures,
                    mwhud::ResultsPhase(), int(paid), int(!paid && !strcmp(mwhud::ResultsPhase(), "SUMMARY")));
                step = 3; at = now; captured = false;
            }
        }
    } else if (step == 3) {
        if (!captured && now - at > 700) { DebugDispatch(DB_CAPTURE); captured = true; }
        if (now - at > 2000) {
            const bool changed = mwhud::ToggleResultsInfractions();
            Log("DBRESULTS infractions tab: phase=%s pass=%d", mwhud::ResultsPhase(), int(changed && !strcmp(mwhud::ResultsPhase(), "INFRACTIONS")));
            step = 4; at = now; captured = false;
        }
    } else if (step == 4) {
        if (!captured && now - at > 700) { DebugDispatch(DB_CAPTURE); captured = true; }
        if (now - at > 2000) {
            mwhud::ToggleResultsInfractions();
            Log("DBRESULTS summary tab: pass=%d", int(!strcmp(mwhud::ResultsPhase(), "SUMMARY")));
            mwhud::ShowResults(replay); // UI replay only, no second outcome/reward/payment
            step = 5; at = now; captured = false;
        }
    } else if (step == 5 && !strcmp(mwhud::ResultsPhase(), "BOUNTY")) {
        if (!captured && now - at > 700) { DebugDispatch(DB_CAPTURE); captured = true; }
        if (now - at > 1200) {
            const bool paid = mwhud::CloseResults(); // same API as Enter; should skip, not close the summary
            Log("DBRESULTS skip: phase=%s paid=%d pass=%d", mwhud::ResultsPhase(), int(paid), int(!paid && !strcmp(mwhud::ResultsPhase(), "SUMMARY")));
            step = 6; at = now; captured = false;
        }
    } else if (step == 6) {
        if (!captured && now - at > 700) { DebugDispatch(DB_CAPTURE); captured = true; }
        if (now - at > 2000) {
            mwhud::CloseResults();
            Log("DBRESULTS UI replay accounting: bounty=%lld expected=%lld cash=%d expected=%d pass=%d", g_totalBounty, awarded,
                Read<int>(kCareerCash), wallet, int(g_totalBounty == awarded && Read<int>(kCareerCash) == wallet));
            step = 7;
        }
    } else if (step == 7 && DebugWorldReady() && g_mode == Mode::Idle) {
        DebugDispatch(DB_SESSION);
        if (g_test.active) return;
        Log("DBRESULTS complete session=0 phase=%s paused=%d audio-owned=%d (isolated forced reward fixtures; no NF12)",
            mwhud::ResultsPhase(), Read<int>(kGamePaused), int(g_resultsPausedAudio != nullptr)); step = 99;
    }
}

int CopTypeIndex() { return g_copTypeIndex; }
bool IsCopBody(const unsigned char* body) { return CopBodyIn(body); }
const mwdrive::CopDrivetrain* CopBodyDrivetrain(const unsigned char* body) {
    for (int i = 0; i < g_copBodyCount; ++i) if (g_copBodies[i] == body) return g_copBodyDrive[i];
    return nullptr;
}
bool IsPursuitUnit(void* car) {
    size_t k;
    return g_mode != Mode::Idle && FindCopIndex(car, &k);
}

// B64: cars whose light bar runs: the pursuit's units plus roadblock cars (user: roadblock cars only; units ordered off
// stay dark).
// B66/B56 (user 2026-11-08, live16: wrecks kept flashing): a wreck never gets the bar (user's decision; MW turns a
// unit's bar off when its pursuit ends, 0x409820 vehicle vt+0xA4(0x7000); a destroyed roadblock car's is not traced).
// Wrecks already leave g_cops and RoadBlock::cars, so this only fires if a wreck is somehow back in one: logged.
bool HasLightBar(void* car) {
    if (g_mode == Mode::Idle) return false;
    size_t k;
    // MW AIVehiclePursuit::StartFlee: GlareOff(LIGHT_COPS) before AIGoalFleePursuit, so a unit ordered off drives away
    // dark (until 2026-11-17 it stayed lit while in the unit list)
    if (FindCopIndex(car, &k) && g_cops[k].fleeing) return false;
    const bool lit = FindCopIndex(car, &k) || IsRoadblockCar(car);
    if (lit && IsWreck(car)) {
        static double lastLog = -10.0;
        if (g_now - lastLog > 5.0) {
            lastLog = g_now;
            Log("B66: wreck %p would get the light bar (unit list %d, roadblock car %d): kept dark", car, int(FindCopIndex(car, &k)), int(IsRoadblockCar(car)));
        }
        return false;
    }
    return lit;
}

void LogRacers() { LogRacersImpl(); }

}  // namespace pursuit
