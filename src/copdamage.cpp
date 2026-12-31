// B28 / NF1: Most Wanted's visible damage on the cop cars, ported from MW (dbalatoni13/nfsmw):
//  - DamageVehicle::OnImpact (Physics/Behaviors/DamageVehicle.cpp, speed.exe 0x69C030): each zone keeps a level (3 bits
//    in DamageZone::Info): new level = min(2, int(ratio x the zone's VisualScale)), stored only when it is higher than the
//    current one and the current one is <= 5. Destroy() sets every zone to 6; ResetDamage() clears them.
//  - CarRenderConn::Update -> CarRenderInfo::SetDamageInfo (World/CarRender.cpp): when the value changes, a cop car type's
//    VehiclePartDamageBehaviour (World/VehiclePartDamage.cpp; created only for MW's cop types) runs DamageVehicle (value
//    != 0) or Reset (0): for every zone, each slot in the zone's list (mSlotZoneMapList) takes part level
//    min(MaximumDamageLevel 1, max(zone level, its level)) and the ride gets that level's part (DAMAGE0 intact,
//    DAMAGE1 damaged); then ApplyDamage rebuilds the car's part models (UpdateCarParts).
// U2 adaptations (named):
//  - U2's cop rides have no MW damage parts (their CarPart entries are copies of the traffic sedan's). convert_cop.py
//    writes each MW part as its own solids <TYPE>_DMG<level>_<MW CARSLOTID>_<LOD>; the intact body stays the body solid
//    <TYPE>_BODY_<LOD> (with the driver, as before). Instead of RideInfo::SetPart, the part's solids go straight into the
//    car's CarRenderInfo model table (+0x17A8: 63 slots x 2 rows x 4 LODs), after U2's own UpdateCarParts (0x634800)
//    has filled it, the way MW's UpdateCarParts loads a part (model per LOD, none where the solid is missing).
//  - U2's slot numbers differ from MW's: MW's damage slots take free U2 slots that U2's car renderer (0x620AE0) draws
//    with no special case (14, 15, 23, 24, 47..51; two rows each), in MW slot order; the damaged body replaces U2's
//    body slot (5) models. Each model gets the car's master replacement texture table (+0x638, as 0x634800 gives slot 5).
//  - ManageGlassDamage: WINDOW_DAMAGE0 (MW GLOBALB, added to U2's CARS/TEXTURES.BIN and requested for cop rides) in
//    U2's matching replacement table entries.
//  - The zone's EventSequencer engine (mw_damageseq.h, from MW's data): DAMAGE_n stimuli run its systems; EDamageLights
//    LIGHT_COPS breaks the light bar flares (lightbar.cpp); ESpawnFragment (handler 0x63B320) throws the hood, trunk,
//    rear bumper, light bar and doors off as NF11 piece bodies drawn with the car's part model (SpawnFragment), the doors
//    on MW's joint (0x6718F0, solver 0x48C5D0, pieces::AddJoint) until EKillJoint. EPlayObjectEffect (handler 0x63AA10):
//    PlayObjectEffect; MW's cop cars have none of its markers, so it plays nothing, as in MW. The hood / trunk swing
//    (VehiclePartDamageBehaviour::Update) is ported (Swing).
//  - ApplyDamage rebuilds only the damage slots: U2's UpdateCarParts cannot run twice on a live CarRenderInfo (ApplyDamage).
#include "copdamage.h"

#include <algorithm>
#include <map>
#include <array>
#include <vector>
#include <stdio.h>
#include <string.h>
#include <intrin.h>

#include "carpool.h"
#include "mw_damageseq.h"
#include "mw_carfragments.h"
#include "mw_lightmats.h"
#include "mw_arrestdoors.h"
#include <math.h>
#include "breakerpieces.h"
#include "overlay.h"

void Log(const char* fmt, ...);

namespace copdamage {
namespace {

// MW World/DamageZones.h
enum { DZ_FRONT, DZ_REAR, DZ_LEFT, DZ_RIGHT, DZ_LFRONT, DZ_RFRONT, DZ_LREAR, DZ_RREAR, DZ_TOP, DZ_BOTTOM, DZ_MAX };
// MW World/CarPartID.h CARSLOTID_DAMAGE_*
enum {
    S_FRONT_WINDOW = 1, S_BODY = 2, S_COP_LIGHTS = 3, S_COP_SPOILER = 4, S_FRONT_WHEEL = 5, S_LEFT_BRAKELIGHT = 6,
    S_RIGHT_BRAKELIGHT = 7, S_LEFT_HEADLIGHT = 8, S_RIGHT_HEADLIGHT = 9, S_HOOD = 10, S_BUSHGUARD = 11, S_FRONT_BUMPER = 12,
    S_RIGHT_DOOR = 13, S_RIGHT_REAR_DOOR = 14, S_TRUNK = 15, S_REAR_BUMPER = 16, S_REAR_LEFT_WINDOW = 17,
    S_FRONT_LEFT_WINDOW = 18, S_FRONT_RIGHT_WINDOW = 19, S_REAR_RIGHT_WINDOW = 20, S_LEFT_DOOR = 21, S_LEFT_REAR_DOOR = 22,
    kMwSlots = 23,   // CARSLOTID_DAMAGE_MODEL_NUM (VehiclePartDamageBehaviour::mDamagePartList)
};
constexpr int kMaximumDamageLevel = 1;   // VehiclePartDamage.cpp MaximumDamageLevel

// VehiclePartDamageBehaviour::mSlotZoneMapList (VehiclePartDamage.cpp), verbatim (duplicates included).
const int kSlotZoneMap[][2] = {
    {DZ_FRONT, S_FRONT_BUMPER}, {DZ_FRONT, S_BUSHGUARD}, {DZ_FRONT, S_BODY}, {DZ_FRONT, S_HOOD}, {DZ_FRONT, S_COP_LIGHTS},
    {DZ_FRONT, S_BODY}, {DZ_FRONT, S_LEFT_BRAKELIGHT}, {DZ_FRONT, S_RIGHT_BRAKELIGHT}, {DZ_FRONT, S_LEFT_HEADLIGHT},
    {DZ_FRONT, S_RIGHT_HEADLIGHT}, {DZ_FRONT, S_FRONT_WINDOW}, {DZ_FRONT, S_REAR_LEFT_WINDOW}, {DZ_FRONT, S_FRONT_LEFT_WINDOW},
    {DZ_FRONT, S_FRONT_RIGHT_WINDOW}, {DZ_FRONT, S_REAR_RIGHT_WINDOW},
    {DZ_REAR, S_TRUNK}, {DZ_REAR, S_REAR_BUMPER}, {DZ_REAR, S_BODY}, {DZ_REAR, S_LEFT_BRAKELIGHT}, {DZ_REAR, S_RIGHT_BRAKELIGHT},
    {DZ_REAR, S_LEFT_HEADLIGHT}, {DZ_REAR, S_RIGHT_HEADLIGHT}, {DZ_REAR, S_FRONT_WINDOW}, {DZ_REAR, S_REAR_LEFT_WINDOW},
    {DZ_REAR, S_FRONT_LEFT_WINDOW}, {DZ_REAR, S_FRONT_RIGHT_WINDOW}, {DZ_REAR, S_REAR_RIGHT_WINDOW},
    {DZ_LEFT, S_LEFT_DOOR}, {DZ_LEFT, S_LEFT_REAR_DOOR}, {DZ_LEFT, S_FRONT_LEFT_WINDOW}, {DZ_LEFT, S_REAR_LEFT_WINDOW},
    {DZ_LEFT, S_COP_LIGHTS}, {DZ_LEFT, S_BODY}, {DZ_LEFT, S_LEFT_BRAKELIGHT}, {DZ_LEFT, S_RIGHT_BRAKELIGHT},
    {DZ_LEFT, S_LEFT_HEADLIGHT}, {DZ_LEFT, S_RIGHT_HEADLIGHT}, {DZ_LEFT, S_FRONT_WINDOW}, {DZ_LEFT, S_REAR_LEFT_WINDOW},
    {DZ_LEFT, S_FRONT_LEFT_WINDOW}, {DZ_LEFT, S_FRONT_RIGHT_WINDOW}, {DZ_LEFT, S_REAR_RIGHT_WINDOW},
    {DZ_RIGHT, S_RIGHT_DOOR}, {DZ_RIGHT, S_RIGHT_REAR_DOOR}, {DZ_RIGHT, S_BODY}, {DZ_RIGHT, S_COP_LIGHTS},
    {DZ_RIGHT, S_LEFT_BRAKELIGHT}, {DZ_RIGHT, S_RIGHT_BRAKELIGHT}, {DZ_RIGHT, S_LEFT_HEADLIGHT}, {DZ_RIGHT, S_RIGHT_HEADLIGHT},
    {DZ_RIGHT, S_FRONT_WINDOW}, {DZ_RIGHT, S_REAR_LEFT_WINDOW}, {DZ_RIGHT, S_FRONT_LEFT_WINDOW},
    {DZ_RIGHT, S_FRONT_RIGHT_WINDOW}, {DZ_RIGHT, S_REAR_RIGHT_WINDOW},
    {DZ_LFRONT, S_HOOD}, {DZ_LFRONT, S_BODY}, {DZ_LFRONT, S_LEFT_BRAKELIGHT}, {DZ_LFRONT, S_RIGHT_BRAKELIGHT},
    {DZ_LFRONT, S_LEFT_HEADLIGHT}, {DZ_LFRONT, S_RIGHT_HEADLIGHT}, {DZ_LFRONT, S_FRONT_LEFT_WINDOW}, {DZ_LFRONT, S_FRONT_WINDOW},
    {DZ_LFRONT, S_REAR_LEFT_WINDOW}, {DZ_LFRONT, S_FRONT_LEFT_WINDOW}, {DZ_LFRONT, S_FRONT_RIGHT_WINDOW},
    {DZ_LFRONT, S_REAR_RIGHT_WINDOW},
    {DZ_LREAR, S_TRUNK}, {DZ_LREAR, S_BODY}, {DZ_LREAR, S_LEFT_BRAKELIGHT}, {DZ_LREAR, S_RIGHT_BRAKELIGHT},
    {DZ_LREAR, S_LEFT_HEADLIGHT}, {DZ_LREAR, S_RIGHT_HEADLIGHT}, {DZ_LREAR, S_REAR_LEFT_WINDOW}, {DZ_LREAR, S_FRONT_WINDOW},
    {DZ_LREAR, S_REAR_LEFT_WINDOW}, {DZ_LREAR, S_FRONT_LEFT_WINDOW}, {DZ_LREAR, S_FRONT_RIGHT_WINDOW},
    {DZ_LREAR, S_REAR_RIGHT_WINDOW},
    {DZ_RFRONT, S_HOOD}, {DZ_RFRONT, S_BODY}, {DZ_RFRONT, S_LEFT_BRAKELIGHT}, {DZ_RFRONT, S_RIGHT_BRAKELIGHT},
    {DZ_RFRONT, S_LEFT_HEADLIGHT}, {DZ_RFRONT, S_RIGHT_HEADLIGHT}, {DZ_RFRONT, S_FRONT_WINDOW}, {DZ_RFRONT, S_REAR_LEFT_WINDOW},
    {DZ_RFRONT, S_FRONT_LEFT_WINDOW}, {DZ_RFRONT, S_FRONT_RIGHT_WINDOW}, {DZ_RFRONT, S_REAR_RIGHT_WINDOW},
    {DZ_RREAR, S_TRUNK}, {DZ_RREAR, S_BODY}, {DZ_RREAR, S_LEFT_BRAKELIGHT}, {DZ_RREAR, S_RIGHT_BRAKELIGHT},
    {DZ_RREAR, S_LEFT_HEADLIGHT}, {DZ_RREAR, S_RIGHT_HEADLIGHT}, {DZ_RREAR, S_FRONT_WINDOW}, {DZ_RREAR, S_REAR_LEFT_WINDOW},
    {DZ_RREAR, S_FRONT_LEFT_WINDOW}, {DZ_RREAR, S_FRONT_RIGHT_WINDOW}, {DZ_RREAR, S_REAR_RIGHT_WINDOW},
    {DZ_TOP, S_BUSHGUARD}, {DZ_TOP, S_COP_LIGHTS}, {DZ_TOP, S_HOOD}, {DZ_TOP, S_BODY}, {DZ_TOP, S_TRUNK},
    {DZ_TOP, S_RIGHT_DOOR}, {DZ_TOP, S_RIGHT_REAR_DOOR}, {DZ_TOP, S_LEFT_DOOR}, {DZ_TOP, S_LEFT_REAR_DOOR},
    {DZ_TOP, S_LEFT_BRAKELIGHT}, {DZ_TOP, S_RIGHT_BRAKELIGHT}, {DZ_TOP, S_LEFT_HEADLIGHT}, {DZ_TOP, S_RIGHT_HEADLIGHT},
    {DZ_TOP, S_FRONT_WINDOW}, {DZ_TOP, S_REAR_LEFT_WINDOW}, {DZ_TOP, S_FRONT_LEFT_WINDOW}, {DZ_TOP, S_FRONT_RIGHT_WINDOW},
    {DZ_TOP, S_REAR_RIGHT_WINDOW},
};

// U2 (SPEED2.EXE v1.2)
constexpr DWORD kUpdateCarParts = 0x634800;   // CarRenderInfo::UpdateCarParts (fastcall this)
constexpr DWORD kModelPool = 0x8A1BE4;        // eModel slot pool (0x634A4F)
constexpr DWORD kPoolAlloc = 0x440D40, kPoolFree = 0x43CDF0;    // thiscall pool [, model]
constexpr DWORD kModelInit = 0x493600, kModelUninit = 0x4903B0; // thiscall model (hash) / model
constexpr DWORD kAttachTable = 0x488E20;      // thiscall model (table, count, 0)
constexpr DWORD kFindSolid = 0x48DF90;        // cdecl (hash, 0): solid or 0 (0x4908E0)
constexpr int kRiCar = 0x0, kRiRide = 0x4, kRiMasterTable = 0x638, kRiModels = 0x17A8;
constexpr int kCarRenderInfo = 0x554;
constexpr DWORD kSimClock = 0x86518C;         // U2 sim clock, 4000 per second         // car +0x554 (0x63A5A0)
constexpr int kU2BodySlot = 5;                // CARSLOTID_BODY (NFSU2Unlimiter CarSlotID.h)
// Free U2 slots drawn by 0x620AE0's default case: HEADLIGHT, BRAKELIGHT, FENDER, QUARTER, DAMAGE_FRONT..DAMAGE_TOP.
const int kU2Slots[] = {14, 15, 23, 24, 47, 48, 49, 50, 51};
constexpr int kPositions = 2 * int(sizeof(kU2Slots) / sizeof(kU2Slots[0]));
// MW slots that get a position (MW order); the body has U2's body slot, COP_SPOILER / FRONT_WHEEL are not zoned.
const int kMwOrder[] = {S_FRONT_WINDOW, S_COP_LIGHTS, S_LEFT_BRAKELIGHT, S_RIGHT_BRAKELIGHT, S_LEFT_HEADLIGHT,
                        S_RIGHT_HEADLIGHT, S_HOOD, S_BUSHGUARD, S_FRONT_BUMPER, S_RIGHT_DOOR, S_RIGHT_REAR_DOOR, S_TRUNK,
                        S_REAR_BUMPER, S_REAR_LEFT_WINDOW, S_FRONT_LEFT_WINDOW, S_FRONT_RIGHT_WINDOW, S_REAR_RIGHT_WINDOW,
                        S_LEFT_DOOR, S_LEFT_REAR_DOOR};

// CarRenderInfo::MasterReplacementTextureTable (U2: +0x638, 73 entries of 0x10 bytes: +0 old name hash, +4 new name hash,
// +8 texture, -1 = look it up again (applied per model by 0x4905A0, undone by 0x488E40)); MW's REPLACETEX_* order, which
// U2's constructor 0x638190 shares (old hashes CARBONSKIN 0xA7366AE6 at 3, DRIVER 0x5799E60B at 11, WINDOW_FRONT at 13).
enum { REPLACETEX_WINDOW_FRONT = 13, REPLACETEX_WINDOW_REAR = 14, REPLACETEX_WINDOW_REAR_DEFOST = 19 };
constexpr DWORD kWindowFront = 0x7B220DDF, kWindowDamage0 = 0x0A155545;   // bStringHash("WINDOW_FRONT"), STRINGHASH_WINDOW_DAMAGE0
// VehiclePartDamageBehaviour::mBreakableWindowInfoList: part slot, original texture, replacement entry (mReplaceTexId2 unused).
const struct { int slot; DWORD original; int entry; } kBreakableWindows[5] = {
    {S_FRONT_WINDOW, kWindowFront, 13}, {S_FRONT_LEFT_WINDOW, 0xE7E4EF49 /* WINDOW_LEFT_FRONT */, 15},
    {S_REAR_LEFT_WINDOW, 0x4CDEBFCA /* WINDOW_LEFT_REAR */, 16}, {S_FRONT_RIGHT_WINDOW, 0x60F8B13C /* WINDOW_RIGHT_FRONT */, 17},
    {S_REAR_RIGHT_WINDOW, 0x0AB88F5D /* WINDOW_RIGHT_REAR */, 18},
};

void SetNewNameHash(BYTE* ri, int entry, DWORD hash) {   // eReplacementTextureTable::SetNewNameHash
    DWORD* e = reinterpret_cast<DWORD*>(ri + 0x638 + entry * 0x10);
    if (e[1] != hash) { e[1] = hash; e[2] = DWORD(-1); }
}

// The glass entries' undamaged new names (B81). MW's constructor sets every window entry to WINDOW_FRONT (REAR_DEFROSTER
// for the defroster, CarRender.cpp SetCarGlassDamageState(false, ...)) and tints the glass with a light material
// (LightMaterial_WindowTint); ManageGlassDamage sets a repaired window back to that. U2 tints through the table instead:
// its constructor maps WINDOW_FRONT to its tint texture (entry 13 -> 834B8017 on the cops, live log 2026-11-15). U2
// adaptation: the undamaged names are U2's own entries 13..19 as the mod first finds them on a CarRenderInfo (before it
// changes any), and WINDOW_REAR (entry 14, MW: WINDOW_FRONT's undamaged name) takes entry 13's.
std::map<BYTE*, std::array<DWORD, 7>> g_glassBase;
const DWORD* GlassBase(BYTE* ri) {
    auto it = g_glassBase.find(ri);
    if (it == g_glassBase.end()) {
        std::array<DWORD, 7> a{};
        const DWORD* e = reinterpret_cast<const DWORD*>(ri + 0x638);
        for (int k = 0; k < 7; ++k) a[k] = e[(13 + k) * 4 + 1];
        it = g_glassBase.emplace(ri, a).first;
    }
    return it->second.data();
}

// EventSequencer::System (Main/EventSequencer.h) of the car's damage engine (mw_damageseq.h).
constexpr int kSystems = int(sizeof(mwdamageseq::kSystems) / sizeof(mwdamageseq::kSystems[0]));
struct SeqSystem {
    unsigned current = 0;     // mCurrentState
    int action = -1;          // mAction (index in kActions), -1 = not in action
    unsigned endState = 0;    // mEndState
    float time = 0.0f;        // mActionTime
    unsigned queue[4] = {};   // mQueuedStimuli
    unsigned queueEnd = 0;    // mQueueEndState
};

struct State {
    DWORD zones = 0;          // DamageVehicle::mZoneDamage
    BYTE* ri = nullptr;       // the render info the part levels belong to
    DWORD applied = 0;        // CarRenderInfo::mDamageZoneInfo
    unsigned short part[kMwSlots] = {};   // VehicleDamagePart::mDamageLevel
    bool resetPending = false;
    bool destroyed = false;   // DamageVehicle::IsDestroyed (mDamageTotal >= 1)
    DWORD lightDamage = 0;    // DamageVehicle::mLightDamage (VehicleFX::ID bits)
    bool seqInit = false;
    // fragments (ESpawnFragment): the car's child models and the parts they hid (IModel::HidePart)
    struct Frag { int event; int slot; int level; unsigned body; BYTE* model; };
    std::vector<Frag> frags;
    bool hidden[kMwSlots] = {};
    float carM[16] = {};      // the car model frame in the world, from its last drawn frame (U2: render matrix 0x624499)
    bool haveM = false;
    float impactVel[3] = {};  // DamageVehicle::mLastImpactSpeed (SetDynamicData: the event's fVelocity)
    int group = 0;            // pieces group of its fragments
    // hood / trunk swing (VehiclePartDamageBehaviour mTrunkVel +0xC0 / mTrunkAngle +0xC4, one pair for both parts)
    float trunkVel = 0.0f, trunkAngle = 0.0f;
    int swingPos[2] = {-1, -1};   // model table position (U2 slot pair index) of the hood (MW slot 10) / trunk (15)
    float prevM[16] = {};     // the car frame and body velocity at its previous drawn frame (U2 adaptation, see Swing)
    float prevVel[3] = {};
    bool havePrev = false;
    int swingClock = 0;
    float swingMax = 0.0f;    // largest angle since the last log (degrees; test evidence)
    SeqSystem seq[kSystems];  // the car's EventSequencer engine
};
std::map<void*, State> g_state;   // by car
DWORD g_trampoline = 0;
int g_applied = 0;

// ---- EventSequencer (nfsmw Main/Common/EventSequencer.cpp; speed.exe System::ProcessStimulus 0x645A40) ----------------
enum { QUEUE_DISABLE, QUEUE_SHALLOW, QUEUE_ALLOW };

void SeqInit(State& s) {   // System::InternalReset: the initial state
    if (s.seqInit) return;
    for (int k = 0; k < kSystems; ++k) s.seq[k] = SeqSystem{}, s.seq[k].current = mwdamageseq::kSystems[k].initial;
    s.seqInit = true;
}

int FindSystem(unsigned id) {   // IEngine::FindSystem
    for (int k = 0; k < kSystems; ++k) if (mwdamageseq::kSystems[k].id == id) return k;
    return -1;
}

const mwdamageseq::State* FindState(int sys, unsigned id) {   // EventSeqSystem::FindState
    const auto& y = mwdamageseq::kSystems[sys];
    for (int k = 0; k < y.numStates; ++k) if (mwdamageseq::kStates[y.states[k]].id == id) return &mwdamageseq::kStates[y.states[k]];
    return nullptr;
}

const mwdamageseq::Response* FindResponse(const mwdamageseq::State* st, unsigned stimulus) {   // EventSeqState::FindResponse
    if (!st) return nullptr;
    for (int k = 0; k < st->count; ++k)
        if (mwdamageseq::kResponses[st->first + k].stimulus == stimulus) return &mwdamageseq::kResponses[st->first + k];
    return nullptr;
}

bool SeqProcess(void* car, State& s, int sys, unsigned stimulus, int mode);
void SeqTerminate(void* car, State& s, int sys);
void SpawnFragment(void* car, State& s, int ev);
void PlayObjectEffect(void* car, State& s, int ev);

// EventManager::FireEventList for the events this engine uses. EProcessStimulus: the named system of the same engine
// (fQueueMode 0 in all of MW's entries: its handler was not located; the targets' end states answer no stimulus, so a
// queued or dropped repeat ends the same). EDamageLights: IDamageable::DamageLight(VehicleFX::LookupID(fName), true)
// (DamageVehicle::DamageLight while CanDamageVisuals; MW's handler address was not located). ESpawnFragment:
// SpawnFragment (the doors on MW's joint). EKillJoint: pieces::KillJoints. EPlayObjectEffect: PlayObjectEffect.
void FireList(void* car, State& s, int list) {
    if (list < 0) return;
    const auto& l = mwdamageseq::kLists[list];
    for (int k = 0; k < l.count; ++k) {
        const auto& e = mwdamageseq::kEvents[l.first + k];
        switch (e.type) {
        case mwdamageseq::EV_PROCESS_STIMULUS: {
            const int target = FindSystem(e.a);
            if (target >= 0) SeqProcess(car, s, target, e.b, QUEUE_ALLOW);
            break;
        }
        case mwdamageseq::EV_DAMAGE_LIGHTS:
            s.lightDamage |= e.a;
            Log("B28: car %p EDamageLights 0x%X: broken lights 0x%X", car, e.a, s.lightDamage);
            break;
        case mwdamageseq::EV_SPAWN_FRAGMENT:
            SpawnFragment(car, s, int(e.a));
            break;
        case mwdamageseq::EV_PLAY_OBJECT_EFFECT:
            PlayObjectEffect(car, s, int(e.a));
            break;
        case mwdamageseq::EV_KILL_JOINT:   // EKillJoint (0x638C90): every joint on the vehicle (0x48CD20)
            if (pieces::JointCount(car)) Log("B28: car %p EKillJoint: %d joint(s) released", car, pieces::JointCount(car));
            pieces::KillJoints(car);
            break;
        case mwdamageseq::EV_FIRE_EVENT_LIST:
            FireList(car, s, int(e.a));
            break;
        default:
            Log("B28: car %p sequencer event %d (part 0x%08X) not ported", car, e.type, e.a);
            break;
        }
    }
}

bool SeqInvoke(void* car, State& s, int sys, unsigned stimulus) {   // System::InvokeStimulus (0x644C80)
    SeqSystem& y = s.seq[sys];
    const mwdamageseq::Response* r = FindResponse(FindState(sys, y.current), stimulus);
    if (!r) return false;
    y.endState = r->endState;
    y.action = r->action;
    y.time = 0.0f;
    FireList(car, s, mwdamageseq::kActions[r->action].start);   // FireEventTag(gStartAction)
    const float duration = mwdamageseq::kActions[r->action].duration;
    if (duration >= 0.0f && y.time >= duration) SeqTerminate(car, s, sys);   // Update at once (a 0 s action)
    return true;
}

void SeqTerminate(void* car, State& s, int sys) {   // System::TerminateAction(gEndAction)
    SeqSystem& y = s.seq[sys];
    if (y.action >= 0) {
        FireList(car, s, mwdamageseq::kActions[y.action].end);   // FireEventTag(gEndAction), still in action
        y.action = -1;
        y.current = y.endState;   // SetState(mEndState)
    }
    if (y.queue[0]) {
        const unsigned next = y.queue[0];
        for (int k = 0; k < 3; ++k) y.queue[k] = y.queue[k + 1];
        y.queue[3] = 0;
        SeqInvoke(car, s, sys, next);
    }
}

// System::ProcessStimulus (0x645A40): not in action -> InvokeStimulus; in action -> QUEUE_SHALLOW queues into an empty
// queue, QUEUE_ALLOW while there is room, against the state the running action (or the queue) ends in.
bool SeqProcess(void* car, State& s, int sys, unsigned stimulus, int mode) {
    SeqSystem& y = s.seq[sys];
    if (y.action < 0) return SeqInvoke(car, s, sys, stimulus);
    if (mode == QUEUE_DISABLE || (mode == QUEUE_SHALLOW && y.queue[0]) || (mode == QUEUE_ALLOW && y.queue[3])) return false;
    int n = 0;
    while (y.queue[n]) ++n;
    const mwdamageseq::State* end = FindState(sys, n ? y.queueEnd : y.endState);
    if (!end) end = FindState(sys, mwdamageseq::kSystems[sys].defaultState);
    const mwdamageseq::Response* r = FindResponse(end, stimulus);
    if (!r) return false;
    y.queue[n] = stimulus;
    y.queueEnd = r->endState;
    return true;
}

void SeqUpdate(void* car, State& s, float dt) {   // System::Update: action time runs on; past mDuration -> end
    if (!s.seqInit || dt <= 0.0f) return;
    for (int k = 0; k < kSystems; ++k) {
        SeqSystem& y = s.seq[k];
        if (y.action < 0) continue;
        y.time += dt;
        const float duration = mwdamageseq::kActions[y.action].duration;
        if (duration >= 0.0f && y.time >= duration) SeqTerminate(car, s, k);
    }
}

DWORD NameHash(const char* s) {   // U2's string hash (as carpool.cpp)
    DWORD h = 0xFFFFFFFF;
    while (*s) h = h * 33 + BYTE(*s++);
    return h;
}

unsigned Get(DWORD v, int zone) { return (v >> (zone * 3)) & 7; }
void Set(DWORD& v, int zone, unsigned level) { v &= ~(7u << (zone * 3)); v |= (level & 7) << (zone * 3); }

// VehiclePartDamageBehaviour::DamageZone (without the ride part: the hook below loads it).
void DamageZone(State& s, int zone, int level) {
    for (const auto& e : kSlotZoneMap) {
        if (e[0] != zone) continue;
        const int slot = e[1];
        const int lv = level > s.part[slot] ? level : s.part[slot];
        s.part[slot] = (unsigned short)(lv < kMaximumDamageLevel ? lv : kMaximumDamageLevel);
    }
}

// VehiclePartDamageBehaviour::ManageGlassDamage (MW runs it after every slot of DamageZone; once after all zones is the
// same result): a damaged window slot's entry and the rear defroster's show WINDOW_DAMAGE0, an intact one its own
// texture. As in MW the rear defroster is never set back. MW's cop glass is all WINDOW_FRONT + REAR_DEFROSTER, so only
// the front window part's level shows on the cops; the side window slots (no cop part) still crack the defroster.
void ManageGlassDamage(BYTE* ri, const State& s) {
    for (const auto& w : kBreakableWindows) {
        const int level = s.part[w.slot] < kMaximumDamageLevel ? s.part[w.slot] : kMaximumDamageLevel;
        if (level > 0) {
            SetNewNameHash(ri, w.entry, kWindowDamage0);
            SetNewNameHash(ri, REPLACETEX_WINDOW_REAR_DEFOST, kWindowDamage0);
        } else {
            SetNewNameHash(ri, w.entry, GlassBase(ri)[w.entry - 13]);   // MW: windowInfo.mOriginalHash (U2's undamaged name)
        }
    }
}

void LoadDamageParts(BYTE* ri, bool rebuild);
// VehiclePartDamageBehaviour::ApplyDamage -> CarRenderInfo::UpdateCarParts. U2 adaptation: U2's UpdateCarParts (0x634800)
// cannot run again on a live CarRenderInfo: it re-inits the six AUDIO_COMP_EMPTY_* models embedded in it (ri+0x2B74..,
// init 0x493600 links a model into the unresolved-model list 0x82DBC0 without unlinking it), which corrupts that list and
// hangs the next solid pack load in 0x490650 (B28 hang, 2026-11-14). Only the damage slots are rebuilt, the body included.
void ApplyDamage(BYTE* ri) { LoadDamageParts(ri, true); }

void FreeModel(BYTE* model) {
    void* pool = *reinterpret_cast<void**>(kModelPool);
    reinterpret_cast<void(__thiscall*)(BYTE*)>(kModelUninit)(model);
    reinterpret_cast<void(__thiscall*)(void*, BYTE*)>(kPoolFree)(pool, model);
}

// One part's models (MW CarRenderInfo::UpdateCarParts: a model per LOD whose solid exists, else none).
void LoadPart(BYTE* ri, int u2Slot, int row, const char* type, int level, int mwSlot) {
    BYTE** models = reinterpret_cast<BYTE**>(ri + kRiModels) + (u2Slot * 2 + row) * 4;
    void* pool = *reinterpret_cast<void**>(kModelPool);
    for (int lod = 0; lod < 4; ++lod) {   // release what is there (0x634800's own release, +8 name hash set); U2 shares
        BYTE* old = models[lod];          // one model between LODs where a LOD's solid was missing: free it once
        bool shared = false;
        for (int k = 0; k < lod; ++k) shared |= models[k] == old;
        if (old && !shared && *reinterpret_cast<DWORD*>(old + 8)) FreeModel(old);
    }
    for (int lod = 0; lod < 4; ++lod) {
        models[lod] = nullptr;
        char name[64];
        sprintf_s(name, "%s_DMG%d_%d_%c", type, level, mwSlot, 'A' + lod);
        if (mwSlot == S_BODY && level == 0) sprintf_s(name, "%s_BODY_%c", type, 'A' + lod);
        const DWORD hash = NameHash(name);
        if (level < 0 || !reinterpret_cast<void*(__cdecl*)(DWORD, int)>(kFindSolid)(hash, 0)) continue;
        BYTE* m = reinterpret_cast<BYTE*(__thiscall*)(void*)>(kPoolAlloc)(pool);
        if (!m) continue;
        reinterpret_cast<void(__thiscall*)(BYTE*, DWORD)>(kModelInit)(m, hash);
        if (!*reinterpret_cast<void**>(m + 0xC)) { FreeModel(m); continue; }
        reinterpret_cast<void(__thiscall*)(BYTE*, void*, int, int)>(kAttachTable)(m, ri + kRiMasterTable, 0x49, 0);
        models[lod] = m;
    }
}

// The MW car a cop type's model was converted from (COPSUVPATROL drives MW's COPSUV: carpool / convert_cop.py).
const char* MwCar(const char* type) { return !_stricmp(type, "COPSUVPATROL") ? "COPSUV" : type; }

bool HasPart(const char* type, int slot) {   // the car has the part (its intact solid)
    char probe[64];
    sprintf_s(probe, "%s_DMG0_%d_A", type, slot);
    return reinterpret_cast<void*(__cdecl*)(DWORD, int)>(kFindSolid)(NameHash(probe), 0) != nullptr;
}

// EPlayObjectEffect's handler (speed.exe 0x63AA10, the event's destructor; vt 0x8A71A8; fields nfsmw Generated/Events/
// EPlayObjectEffect.hpp: fEffect +8, fPosition +0xC, fIntensity +0x10, fID +0x14, fTracking +0x18, fAllowHiddenSpawn +0x1C,
// fhModel +0x20):
//  - fEffect: the "effects" collection of that name (Attrib::FindCollection(0xEBCEE74C, key), 0x455FD0), else nothing;
//  - the model of fhModel (0x5D51F0), else nothing; !fAllowHiddenSpawn and the model hidden (vt +0x24): nothing;
//  - intensity = clamp(fIntensity, 0, 1) (0x401D70); the model's transform (vt +0x3C);
//  - fPosition != null: the model's collision geometry (vt +0x40), else nothing; the marker = the child of the bounds root
//    named fPosition (0x620C60 -> 0x66A6A0), ELSE NOTHING; position = the marker's (0x620B40) through the transform,
//    direction = the marker's y axis (0x5CA7B0) rotated by it x intensity;
//  - fID null: Sim::Effect::Fire (0x6F4430: Pkt_Effect_Send to the world service 0x998C21C0 -> World_OneShotEffect, nfsmw
//    World/WorldConn.cpp: the effect's emittergroup as a forced one-shot); else the model's PlayEffect (vt +0x74).
// MW's damage engine fires it four times (mw_damageseq.h kObjectEffects): "carglass" at LFDOOR_GLASS / RFDOOR_GLASS /
// LRDOOR_GLASS / RRDOOR_GLASS when a door comes off. None of MW's cop cars has a node of those names in its bounds (GLOBAL/
// GLOBALB.BUN; the hashes occur nowhere in GLOBAL or CARS/COP*: mw_carfragments.h kEffectMarkerCount = 0), so 0x66A6A0
// finds no marker and the handler plays nothing. The port follows the handler to that point with MW's data. Not ported
// (unreachable with MW's data): Sim::Effect::Fire / World_OneShotEffect.
// U2 adaptations: the effects collection and the markers are generated data (gen_damageseq.py); a cop car's model is
// never hidden (its parts are: HidePart), so the hidden test passes.
void PlayObjectEffect(void* car, State& s, int ev) {
    const auto& oe = mwdamageseq::kObjectEffects[ev];
    if (!oe.effect || !*oe.effect) return;   // no effects collection
    const BYTE* ride = *reinterpret_cast<BYTE* const*>(static_cast<BYTE*>(car) + 0x10);
    const int type = ride ? *reinterpret_cast<const int*>(ride) : -1;
    if (!carpool::IsCopType(type)) return;   // no model
    const char* name = MwCar(carpool::CopTypeName(type));
    float intensity = oe.intensity < 0.0f ? 0.0f : oe.intensity > 1.0f ? 1.0f : oe.intensity;
    const mwcarfrag::EffectMarker* marker = nullptr;
    if (oe.position)
        for (const auto& m : mwcarfrag::kEffectMarkers)
            if (m.car && m.position == oe.position && !strcmp(m.car, name)) marker = &m;
    if (oe.position && !marker) {   // 0x63AB68: no marker node, the event ends
        Log("B28: car %p EPlayObjectEffect \"%s\" at %s (intensity %.1f): MW's %s bounds have no such marker (0x66A6A0): nothing "
            "plays, as in MW", car, oe.effect, oe.positionName, intensity, name);
        return;
    }
    // reachable only with a marker MW's data does not have
    Log("B28: car %p EPlayObjectEffect \"%s\" at %s: marker found, Sim::Effect::Fire (0x6F4430) not ported", car, oe.effect,
        oe.positionName);
}

int g_fragSerial = 0;
bool ModelFrame(const State& s, void* car, float m[16]);
DWORD g_fragShotAt = 0;   // -dmgzonetest -shots: shot_frag_NN_a / _b 0.3 s / 1.5 s after a fragment spawned
int g_fragShots = 0, g_fragShotSerial = 0;

// ESpawnFragment's handler (speed.exe 0x63B320, the event's destructor; nfsmw IModel vt indices):
//  !fAllowHiddenSpawn: IsPartVisible(part) (vt+0x70) or nothing; !fAllowDupes: GetChildModel(part) (vt+0x4C) must be none;
//  child = SpawnModel(part, collision, attribute) (vt+0x5C), released when it has no collision geometry (vt+0x40);
//  !fNoPhysics: a "Smackable" at the car's transform (vt+0x3C); fHidePart: HidePart(part) (vt+0x68); fInheritVelocity > 0:
//  the event's velocity / spin x it (the event's dynamic data: DamageVehicle::SetDynamicData = mLastImpactSpeed, spin 0).
// U2 adaptations: the smackable is a NF11 piece body (pieces::SpawnBody, mwcarfrag data: the car's bounds / smackable), placed
// at the car's model frame (ModelFrame); a fragment with a joint (the doors) hangs on MW's joint (pieces::AddJoint).
void SpawnFragment(void* car, State& s, int ev) {
    const auto& fe = mwdamageseq::kFragmentEvents[ev];
    const BYTE* ride = *reinterpret_cast<BYTE* const*>(static_cast<BYTE*>(car) + 0x10);
    const int type = ride ? *reinterpret_cast<const int*>(ride) : -1;
    if (!carpool::IsCopType(type)) return;
    const char* name = carpool::CopTypeName(type);
    const mwcarfrag::Fragment* f = nullptr;
    for (const auto& x : mwcarfrag::kFragments) if (x.event == ev && !strcmp(x.car, MwCar(name))) f = &x;
    if (!f || f->mwSlot < 0) return;   // no collision bound: SpawnModel's child is released
    const int slot = f->mwSlot;
    if (!fe.allowHiddenSpawn && (!HasPart(name, slot) || s.hidden[slot])) return;   // IsPartVisible
    if (!fe.allowDupes) for (const auto& x : s.frags) if (x.slot == slot) return;   // GetChildModel
    float cm[16];
    if (fe.noPhysics || !ModelFrame(s, car, cm)) { Log("B28: car %p fragment %s not spawned (%s)", car, f->piece.solid, fe.noPhysics ? "no physics" : "no car frame"); return; }
    const float R[9] = {cm[0], cm[1], cm[2], cm[4], cm[5], cm[6], cm[8], cm[9], cm[10]};
    const game::Vec3 x{cm[12], cm[13], cm[14]};
    game::Vec3 v{0, 0, 0};
    if (fe.inheritVelocity > 0.0f) v = game::Vec3{s.impactVel[0], s.impactVel[1], s.impactVel[2]} * fe.inheritVelocity;
    if (!s.group) s.group = pieces::kCarFragGroup + (++g_fragSerial % 100000);
    const unsigned body = pieces::SpawnBody(s.group, f->piece, R, x, v, game::Vec3{0, 0, 0}, car);
    // fJoint != 0 and the parent is a vehicle: 0x6718F0(car, joint, fragment, joint, 0, 0, 2) (pieces::AddJoint)
    if (f->joint && pieces::AddJoint(body, car, *f)) Log("B28: car %p fragment %s hinged (joint %08X, %d limits)", car, f->piece.solid, fe.joint, f->limits);
    // VehicleFragmentConn::UpdateModel: the car's part model (its current damage level), the car's replacement table; LOD A
    BYTE* model = nullptr;
    char nm[64];
    sprintf_s(nm, "%s_DMG%d_%d_A", name, s.part[slot], slot);
    const DWORD hash = NameHash(nm);
    if (s.ri && reinterpret_cast<void*(__cdecl*)(DWORD, int)>(kFindSolid)(hash, 0)) {
        model = reinterpret_cast<BYTE*(__thiscall*)(void*)>(kPoolAlloc)(*reinterpret_cast<void**>(kModelPool));
        if (model) {
            reinterpret_cast<void(__thiscall*)(BYTE*, DWORD)>(kModelInit)(model, hash);
            if (*reinterpret_cast<void**>(model + 0xC)) {
                reinterpret_cast<void(__thiscall*)(BYTE*, void*, int, int)>(kAttachTable)(model, s.ri + kRiMasterTable, 0x49, 0);
            } else {
                FreeModel(model);
                model = nullptr;
            }
        }
    }
    s.frags.push_back({ev, slot, s.part[slot], body, model});
    if (strstr(GetCommandLineA(), "-dmgzonetest") && strstr(GetCommandLineA(), "-shots")) g_fragShotAt = GetTickCount(), g_fragShots = 0;
    Log("B28: car %p fragment %s (slot %d, level %d) spawned, %.0f kg, velocity %.1f m/s", car, f->piece.solid, slot, s.part[slot],
        f->piece.mass, sqrtf(v.x * v.x + v.y * v.y + v.z * v.z));
    if (fe.hidePart && !s.hidden[slot]) {
        s.hidden[slot] = true;
        if (s.ri) ApplyDamage(s.ri);   // the part's models go (HidePart)
    }
}

// The car's live model frame. U2: the per-view car pass 0x6316D0 hands the car renderers the car's matrix (Car +0xD0) and
// position (Car +0x50) (or +0x560 / +0x5A0 for a view whose bit is set in +0x5B0); the renderer copies the matrix and puts
// the position in its last row (0x6162E0: 0x4012B0, rows [12..14]), which is the frame its parts are drawn at.
constexpr int kCarDrawMatrix = 0xD0, kCarDrawPos = 0x50;
bool LiveFrame(void* car, float m[16]) {
    __try {
        const float* r = reinterpret_cast<const float*>(static_cast<BYTE*>(car) + kCarDrawMatrix);
        const float* p = reinterpret_cast<const float*>(static_cast<BYTE*>(car) + kCarDrawPos);
        const float len = r[0] * r[0] + r[1] * r[1] + r[2] * r[2];
        if (!(len > 0.5f && len < 2.0f)) return false;   // not a rotation yet (the car was never placed)
        memcpy(m, r, 16 * sizeof(float));
        m[3] = m[7] = m[11] = 0.0f;
        m[12] = p[0]; m[13] = p[1]; m[14] = p[2]; m[15] = 1.0f;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
    return false;
}

// The car's model frame now (MW: the vehicle's transform; ESpawnFragment 0x63B320 spawns at it, the joint 0x48C5D0 reads
// its body). U2 adaptation: while the car is being drawn, its last drawn frame (render matrix 0x5C5930) moved on by the car
// body's velocity (car +0x3C, +0xC0) for the sim time since that draw; once it has not been drawn for kFrameStale (culled,
// out of view) or was never drawn, the frame U2 would draw it at (LiveFrame), so a hinged door stays on a unit nobody sees.
constexpr float kFrameStale = 0.1f;   // seconds of sim time without a draw
int g_liveFrames = 0;                 // live frames handed out since the last log (evidence)
bool ModelFrame(const State& s, void* car, float m[16]) {
    const int clock = *reinterpret_cast<int*>(kSimClock);
    const float t = s.swingClock && clock >= s.swingClock ? (clock - s.swingClock) / 4000.0f : 1e9f;
    if (s.haveM && t < kFrameStale) {
        memcpy(m, s.carM, 16 * sizeof(float));
        for (int k = 0; k < 3; ++k) m[12 + k] += s.prevVel[k] * t;
        return true;
    }
    if (LiveFrame(car, m)) { ++g_liveFrames; return true; }
    if (!s.haveM) return false;
    memcpy(m, s.carM, 16 * sizeof(float));
    return true;
}

// pieces::SetCarFrame: the joint's car side.
bool CarFrame(void* car, float R[9], game::Vec3* x) {
    auto it = g_state.find(car);
    if (it == g_state.end()) return false;
    float m[16];
    if (!ModelFrame(it->second, car, m)) return false;
    const float r[9] = {m[0], m[1], m[2], m[4], m[5], m[6], m[8], m[9], m[10]};
    memcpy(R, r, sizeof(r));
    *x = game::Vec3{m[12], m[13], m[14]};
    return true;
}

void FreeFragments(State& s) {   // DamageVehicle::ResetParts: IModel::ReleaseChildModels
    for (auto& fr : s.frags) if (fr.model) FreeModel(fr.model);
    s.frags.clear();
    if (s.group) pieces::Clear(s.group);
    memset(s.hidden, 0, sizeof(s.hidden));
}

// ---- drawing: U2's car renderer 0x620AE0 draws every part through 0x5C5930 (call 0x624499: this, model, matrix, light
// context, flags, 0; matrices from the frame pool 0x401E30). MW draws a fragment as the car's part model at its body's matrix
// (VehicleFragmentConn::UpdateModel: WorldModel of FindPart(slot), the car's replacement table), whether or not the car is
// drawn. U2 adaptation: U2 has no world-model list for car parts, so the fragments are drawn after U2's per-view car pass
// (0x6316D0), each with its own light context, LOD A (DrawFragmentsInView).
// U2 has two car renderers: 0x620AE0 (the player's car; part draw 0x624499) and 0x6162E0 (traffic cars, the cops among them;
// part loop draw 0x6174ED); both thiscall on the CarRenderInfo, same 6-byte prologue.
constexpr DWORD kCarRender = 0x620AE0, kDrawCall = 0x624499, kTrafficRender = 0x6162E0, kTrafficDrawCall = 0x6174ED;
constexpr DWORD kFrameAlloc = 0x401E30;
DWORD g_renderTramp = 0, g_trafficTramp = 0, g_drawOrig = 0x5C5930;
BYTE* g_curRi = nullptr;
bool g_fragPending = false;

__declspec(naked) void CarRenderHook() {
    __asm {
        mov g_curRi, ecx
        mov byte ptr g_fragPending, 1
        jmp g_renderTramp
    }
}

// B101: MW's CarRenderInfo::UpdateLightStateTextures (nfsmw World/CarRender.cpp ~2110), which MW's renderer runs for every
// car. U2 runs its own version (0x60C940, the same function in U2's table order: headlight 26 / 27, brake 28..30, headlight
// glass 31 / 32, brake glass 33..35, the OLD_ copies 36..45) only in the player's renderer (call 0x621079); the cops go
// through the traffic renderer, which never calls it. Port: for a cop, 0x60C940 (headlights always on, brake lights from
// the car's brake light flag +0x944 or ForceBrakelightsOn 0x8A1BF4), then MW's two differences: a broken brake light
// (IsLightBroken, VehicleFX LIGHT_LBRAKE 8 / RBRAKE 16 / CBRAKE 32) is off, the centre one has its own state (U2: always
// state 0), and the headlight glass shows WINDOW_FRONT's current name (entry 13), not the glass texture. Names from
// carpool's CopTextureUsage (MW's).
constexpr int RT_HEAD_GLASS_L = 31, RT_HEAD_GLASS_R = 32, RT_OLD = 10;
void __fastcall CopLightStates(BYTE* ri) {
    __try {
        const BYTE* ride = *reinterpret_cast<BYTE* const*>(ri + kRiRide);
        if (!ride || !carpool::IsCopType(*reinterpret_cast<const int*>(ride))) return;
        reinterpret_cast<void(__fastcall*)(BYTE*)>(0x60C940)(ri);
        BYTE* car = *reinterpret_cast<BYTE**>(ri + kRiCar);
        const bool on = car && car[0x944];
        const DWORD broken = car ? BrokenLights(car) : 0;
        int state[3] = {!(broken & 8) && on, !(broken & 16) && on, !(broken & 32) && on};   // left, right, centre
        if (*reinterpret_cast<const int*>(0x8A1BF4)) state[0] = state[1] = 1;               // ForceBrakelightsOn: not the centre
        const DWORD* usage = reinterpret_cast<const DWORD*>(ri + 0x40);                    // 0x631E20's struct at ri +0x40
        const int light[3] = {0xB2, 0xB2, 0xB8}, glass[3] = {0xB5, 0xB5, 0xBB};
        for (int i = 0; i < 3; ++i) {
            for (int e : {28 + i, 28 + i + RT_OLD}) SetNewNameHash(ri, e, usage[light[i] + state[i]]);
            for (int e : {33 + i, 33 + i + RT_OLD}) SetNewNameHash(ri, e, usage[glass[i] + state[i]]);
        }
        const DWORD windscreen = reinterpret_cast<const DWORD*>(ri + kRiMasterTable)[REPLACETEX_WINDOW_FRONT * 4 + 1];
        for (int e : {RT_HEAD_GLASS_L, RT_HEAD_GLASS_R, RT_HEAD_GLASS_L + RT_OLD, RT_HEAD_GLASS_R + RT_OLD})
            SetNewNameHash(ri, e, windscreen);
        static std::vector<int> logged, loggedOn;   // evidence: each type's first draw, and its first with the brake lights on
        const int type = *reinterpret_cast<const int*>(ride);
        std::vector<int>& list = on ? loggedOn : logged;
        if (std::find(list.begin(), list.end(), type) == list.end()) {
            list.push_back(type);
            const DWORD* t = reinterpret_cast<const DWORD*>(ri + kRiMasterTable);
            auto find = reinterpret_cast<void*(__cdecl*)(DWORD, int, int)>(0x4901D0);   // FindTextureInfo
            Log("B101: %s lamps: head %08X->%08X (loaded %p, entry tex %08X), brake %08X->%08X (loaded %p, entry tex %08X) "
                "(brake flag %d), head glass ->%08X", carpool::CopTypeName(type), t[26 * 4], t[26 * 4 + 1],
                find(t[26 * 4 + 1], 0, 0), t[26 * 4 + 2], t[28 * 4], t[28 * 4 + 1], find(t[28 * 4 + 1], 0, 0), t[28 * 4 + 2],
                int(on), t[31 * 4 + 1]);
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
}

__declspec(naked) void TrafficRenderHook() {
    __asm {
        mov g_curRi, ecx
        mov byte ptr g_fragPending, 1
        push ecx
        call CopLightStates
        pop ecx
        jmp g_trafficTramp
    }
}

// ---- hood / trunk swing: VehiclePartDamageBehaviour::Update (speed.exe 0x74C430, nfsmw World/VehiclePartDamage.cpp) ----
// CalcPartRotation (0x73E620): one spring for the car (mTrunkAngle / mTrunkVel, turns) toward -min(up.z x 0.25, 0), pushed
// by the car's acceleration x, velocity z and angular velocity y (MW multiplies them by worldMatrix x its inverse, i.e.
// leaves them in the world frame), clamped to [0, maxAngle] with -0.2 / -0.5 bounces. spring / damper / inertia are
// function statics: the first call's values (any car's) stay.
float CalcPartRotation(State& s, const float* W, float maxAngle, float spring, float damper, float inertia, float dt,
                       const float acc[3], const float vel[3], const float angVel[3]) {
    if (!(maxAngle > 0.0f)) { s.trunkAngle = 0.0f; return s.trunkAngle; }
    const float angY = angVel[1] * 0.15915494f;   // _DAT_00890964 (1 / 2 pi)
    float up = W[10] * 0.25f;                      // worldMatrix v2.z x 0.25
    if (up >= 0.0f) up = 0.0f;
    static const float tCs = spring, tCd = damper, tI = inertia;
    float a = (-up - s.trunkAngle) * tCs - tCd * s.trunkVel;
    if (fabsf(acc[0]) > 0.1f) a -= acc[0] / tI;
    if (fabsf(vel[2]) > 0.35f) a -= vel[2] / tI * 3.0f;
    if (fabsf(-angY) > 0.01f) a -= angY * 36.0f;
    s.trunkVel = a * dt + s.trunkVel;
    s.trunkAngle = dt * s.trunkVel + s.trunkAngle;
    if (s.trunkAngle >= 0.0f) {
        if (maxAngle < s.trunkAngle) { s.trunkVel *= -0.5f; s.trunkAngle = maxAngle; }
        return s.trunkAngle;
    }
    s.trunkVel *= -0.2f;
    s.trunkAngle = 0.0f;
    return s.trunkAngle;
}

// VehiclePartDamageBehaviour::Update: trunk (slot 15) level 1 -> angle x 360 about y; hood (10) -> -(angle x 360); rear
// bumper (16) level 1 -> CalcPartRotation too (its result unused). Run once per car per drawn frame on U2's sim clock (MW:
// CarRenderInfo::GetDeltaTime; a second render in the same frame has dt 0). U2 adaptation: U2's CarRenderInfo keeps no
// mVelocity / mAngularVelocity / mAcceleration, so velocity = the car body's (car +0x3C, +0xC0), acceleration = its change
// per frame, angular velocity = the drawn frame's rotation per frame (sum of row_prev x row_now / 2 dt).
void Swing(State& s, void* car, const float* W) {
    const int clock = *reinterpret_cast<int*>(kSimClock);
    const float dt = s.havePrev && clock > s.swingClock ? (clock - s.swingClock) / 4000.0f : 0.0f;
    float vel[3] = {};
    __try {
        const BYTE* body = *reinterpret_cast<BYTE* const*>(static_cast<BYTE*>(car) + 0x3C);
        if (body) memcpy(vel, body + 0xC0, sizeof(vel));
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
    if (dt > 0.0f) {
        float acc[3], ang[3] = {};
        for (int k = 0; k < 3; ++k) acc[k] = (vel[k] - s.prevVel[k]) / dt;
        for (int r = 0; r < 3; ++r) {
            const float* a = s.prevM + r * 4;
            const float* b = W + r * 4;
            ang[0] += a[1] * b[2] - a[2] * b[1];
            ang[1] += a[2] * b[0] - a[0] * b[2];
            ang[2] += a[0] * b[1] - a[1] * b[0];
        }
        for (int k = 0; k < 3; ++k) ang[k] /= 2.0f * dt;
        if (s.part[S_TRUNK] == 1) CalcPartRotation(s, W, 10.0f / 360.0f, 2.4f, 0.2f, 80.0f, dt, acc, vel, ang);
        if (s.part[S_HOOD] == 1) CalcPartRotation(s, W, 10.0f / 360.0f, 2.4f, 0.2f, 130.0f, dt, acc, vel, ang);
        if (s.part[S_REAR_BUMPER] == 1) CalcPartRotation(s, W, 10.0f / 360.0f, 2.4f, 0.2f, 80.0f, dt, acc, vel, ang);
        if (s.trunkAngle * 360.0f > s.swingMax) s.swingMax = s.trunkAngle * 360.0f;
    }
    if (dt > 0.0f || !s.havePrev) {
        memcpy(s.prevM, W, sizeof(s.prevM));
        memcpy(s.prevVel, vel, sizeof(vel));
        s.swingClock = clock;
        s.havePrev = true;
    }
}

// AnimatePart (0x73E920): part matrix = translate(pivot), rotate y, translate(-pivot), x worldMatrix: a rotation about
// -pivot in the model frame (trunk pivot (1.73, -0.96, 0) -> hinge line x = -1.73, hood (-1.13, -0.86, 0) -> x = 1.13, at
// z 0; MW Init). Positive trunk / negative hood angles both lift the free edge. Returns m when the model is not a
// swinging part of the car drawn now, else a frame-pool matrix (0x401E30).
float* SwingMatrix(const State& s, BYTE* ri, BYTE* model, float* m) {
    static const int kSlots[2] = {S_HOOD, S_TRUNK};
    static const float kPivotX[2] = {-1.13f, 1.73f};
    for (int j = 0; j < 2; ++j) {
        if (s.swingPos[j] < 0 || s.part[kSlots[j]] != 1 || s.hidden[kSlots[j]]) continue;
        const float deg = j ? s.trunkAngle * 360.0f : -(s.trunkAngle * 360.0f);
        if (deg == 0.0f) continue;
        BYTE** models = reinterpret_cast<BYTE**>(ri + kRiModels) + (kU2Slots[s.swingPos[j] / 2] * 2 + s.swingPos[j] % 2) * 4;
        bool mine = false;
        for (int lod = 0; lod < 4; ++lod) mine |= models[lod] == model;
        if (!mine) continue;
        float* out = reinterpret_cast<float*(__cdecl*)(int)>(kFrameAlloc)(0x40);
        if (!out) return m;
        const float a = deg * 0.017453292f, c = cosf(a), sn = sinf(a);
        const float cx = -kPivotX[j];   // the hinge line in the model frame
        // L (row vectors): rows (c, 0, -s), (0, 1, 0), (s, 0, c); translation (cx, 0, 0) - (cx, 0, 0) x rot
        const float L[4][3] = {{c, 0, -sn}, {0, 1, 0}, {sn, 0, c}, {cx - cx * c, 0, cx * sn}};
        for (int i = 0; i < 4; ++i) {
            for (int k = 0; k < 3; ++k)
                out[i * 4 + k] = L[i][0] * m[k] + L[i][1] * m[4 + k] + L[i][2] * m[8 + k] + (i == 3 ? m[12 + k] : 0.0f);
            out[i * 4 + 3] = m[i * 4 + 3];
        }
        return out;
    }
    return m;
}

// ---- B100: the arrest-scene cop car's doors (nfsmw World/CarRender.cpp, Animation/AnimPlayer.cpp) ----------------------
// MW: IsNISCopCar(type) = CARTYPE_COPMIDSIZEINT. Its CarRenderInfo reads FRONT_LEFT_DOOR / FRONT_RIGHT_DOOR /
// REAR_RIGHT_DOOR / REAR_LEFT_DOOR and the _OPEN twins from the body model (doors 0..3), and its renderer draws
// CARSLOTID_DAMAGE_LEFT_DOOR (0) / RIGHT_DOOR (1) / RIGHT_REAR_DOOR (2) / LEFT_REAR_DOOR (3) with
// finalmat = blend * world: the closed marker at amount 0, the open one at 1, else closed.Slerp(open, amount) with the
// translations mixed linearly. The door parts are modelled about their hinge (their geometry is hinge-local), so the
// markers place them. U2 adaptation: the parts sit in the free U2 slots LoadDamageParts gives them; the blend goes on
// the matrix of their draw (DrawPartHook). Markers from MW's data (mw_arrestdoors.h).
float g_nisDoorAmount[4] = {};                                   // NISCopCarDoorOpenAmount
float g_doorAnimTime[4] = {}, g_doorAnimLength[4] = {}, g_doorAnimStart[4] = {}, g_doorAnimDelta[4] = {};
std::map<BYTE*, std::array<int, 4>> g_nisDoorPos;               // NIS car render info -> model table position per door
int g_nisDoorDraws = 0;                                          // door draws with a marker matrix (evidence)
constexpr int kNisDoorSlot[4] = {S_LEFT_DOOR, S_RIGHT_DOOR, S_RIGHT_REAR_DOOR, S_LEFT_REAR_DOOR};

void MatToQuat(const float* m, float q[4]) {   // m: the 3x3 of a 4x4 (any consistent convention; QuatToMat inverts it)
    const float tr = m[0] + m[5] + m[10];
    if (tr > 0.0f) {
        const float s = sqrtf(tr + 1.0f) * 2.0f;
        q[3] = 0.25f * s; q[0] = (m[6] - m[9]) / s; q[1] = (m[8] - m[2]) / s; q[2] = (m[1] - m[4]) / s;
    } else if (m[0] > m[5] && m[0] > m[10]) {
        const float s = sqrtf(1.0f + m[0] - m[5] - m[10]) * 2.0f;
        q[3] = (m[6] - m[9]) / s; q[0] = 0.25f * s; q[1] = (m[4] + m[1]) / s; q[2] = (m[8] + m[2]) / s;
    } else if (m[5] > m[10]) {
        const float s = sqrtf(1.0f + m[5] - m[0] - m[10]) * 2.0f;
        q[3] = (m[8] - m[2]) / s; q[0] = (m[4] + m[1]) / s; q[1] = 0.25f * s; q[2] = (m[9] + m[6]) / s;
    } else {
        const float s = sqrtf(1.0f + m[10] - m[0] - m[5]) * 2.0f;
        q[3] = (m[1] - m[4]) / s; q[0] = (m[8] + m[2]) / s; q[1] = (m[9] + m[6]) / s; q[2] = 0.25f * s;
    }
}

void QuatToMat(const float q[4], float* m) {
    const float x = q[0], y = q[1], z = q[2], w = q[3];
    m[0] = 1 - 2 * (y * y + z * z); m[1] = 2 * (x * y + z * w);     m[2] = 2 * (x * z - y * w);
    m[4] = 2 * (x * y - z * w);     m[5] = 1 - 2 * (x * x + z * z); m[6] = 2 * (y * z + x * w);
    m[8] = 2 * (x * z + y * w);     m[9] = 2 * (y * z - x * w);     m[10] = 1 - 2 * (x * x + y * y);
}

void DoorBlend(int door, float* b) {   // CarRender.cpp: closed / open / slerp, translation mixed
    const float a = g_nisDoorAmount[door];
    const float* c = mwarrestdoors::kClosed[door];
    const float* o = mwarrestdoors::kOpen[door];
    if (a == 0.0f) { memcpy(b, c, 64); return; }
    if (a == 1.0f) { memcpy(b, o, 64); return; }
    float qc[4], qo[4], q[4];
    MatToQuat(c, qc);
    MatToQuat(o, qo);
    float dot = qc[0] * qo[0] + qc[1] * qo[1] + qc[2] * qo[2] + qc[3] * qo[3];
    if (dot < 0.0f) { for (float& v : qo) v = -v; dot = -dot; }
    float k0 = 1.0f - a, k1 = a;
    if (dot < 0.9995f) {
        const float th = acosf(dot), s = sinf(th);
        k0 = sinf((1.0f - a) * th) / s; k1 = sinf(a * th) / s;
    }
    float n = 0.0f;
    for (int i = 0; i < 4; ++i) { q[i] = k0 * qc[i] + k1 * qo[i]; n += q[i] * q[i]; }
    n = sqrtf(n);
    for (float& v : q) v /= n;
    memset(b, 0, 64);
    QuatToMat(q, b);
    for (int k = 0; k < 3; ++k) b[12 + k] = o[12 + k] * a + c[12 + k] * (1.0f - a);
    b[15] = 1.0f;
}

// The door matrix for a model of the NIS car drawn now, or m.
float* NisDoorMatrix(BYTE* ri, BYTE* model, float* m) {
    auto it = g_nisDoorPos.find(ri);
    if (it == g_nisDoorPos.end()) return m;
    for (int door = 0; door < 4; ++door) {
        const int pos = it->second[door];
        if (pos < 0) continue;
        BYTE** models = reinterpret_cast<BYTE**>(ri + kRiModels) + (kU2Slots[pos / 2] * 2 + pos % 2) * 4;
        bool mine = false;
        for (int lod = 0; lod < 4; ++lod) mine |= models[lod] == model;
        if (!mine) continue;
        float* out = reinterpret_cast<float*(__cdecl*)(int)>(kFrameAlloc)(0x40);
        if (!out) return m;
        float b[16];
        DoorBlend(door, b);
        for (int i = 0; i < 4; ++i)        // out = b x m (row vectors: the part frame, then the car's)
            for (int k = 0; k < 4; ++k)
                out[i * 4 + k] = b[i * 4] * m[k] + b[i * 4 + 1] * m[4 + k] + b[i * 4 + 2] * m[8 + k] + b[i * 4 + 3] * m[12 + k];
        ++g_nisDoorDraws;
        return out;
    }
    return m;
}

// The car's drawn frame (its first part's matrix) and the swing, once per car render.
void CarDrawn(BYTE* ri, const float* m) {
    void* car = *reinterpret_cast<void**>(ri + kRiCar);
    if (!car) return;
    auto it = g_state.find(car);
    if (it == g_state.end()) return;
    State& s = it->second;
    if (strstr(GetCommandLineA(), "-dmgzonetest")) {   // evidence: the drawn frame against LiveFrame
        static DWORD at = 0;
        float lm[16];
        if (GetTickCount() - at > 5000 && LiveFrame(car, lm)) {
            at = GetTickCount();
            float dr = 0.0f, dp = 0.0f;
            for (int k = 0; k < 12; ++k) if (k % 4 != 3 && fabsf(lm[k] - m[k]) > dr) dr = fabsf(lm[k] - m[k]);
            for (int k = 12; k < 15; ++k) if (fabsf(lm[k] - m[k]) > dp) dp = fabsf(lm[k] - m[k]);
            Log("B28: car %p drawn frame vs live frame (car +0xD0 / +0x50): rotation differs by %.4f, position by %.3f m", car, dr, dp);
        }
    }
    memcpy(s.carM, m, sizeof(s.carM));
    s.haveM = true;
    Swing(s, car, m);
}

// A fragment's draw in one view, as U2's traffic car renderer 0x6162E0 prepares a car's (0x616303..0x61663F):
//  - 0x48ACB0 (thiscall view: position, radius 3.0) = its size on screen; under 4 the renderer draws nothing; the flag 1
//    when [0x7FEE4C] is 0 or the size is under [0x7A66FC]; every part is drawn with flags | 0x8000;
//  - a light context (0x1C0 bytes) and the matrix from the frame pool (0x401E30); the car's light node (ri +0x1F88) leaves
//    U2's list while the lights are gathered (0x48E3B0 / 0x48E380, in game flow 6);
//  - dynamic lights 0x48AB10(set), 0x48ED60(set, 0x7F3F00, position, 0, 0x871B50, view); the context 0x48F660(context,
//    matrix, 0x871B50, eye = [view +0x40] +0x40 with w 1, view, set);
//  - 0x5C5930 (thiscall view: model, matrix, context, flags, 0).
// U2 adaptations: the fragment's own body frame and position in place of the car's; no bounding-box cull (0x5BC300); the
// renderer's 0x440FD0 (context +0x120 stored in the CarRenderInfo +0x3E0) is left out: that value is the car's own.
constexpr DWORD kCarPass = 0x6316D0;   // cdecl (view): every car's render for one view
constexpr DWORD kScreenSize = 0x48ACB0, kDynInit = 0x48AB10, kDynGather = 0x48ED60, kLightContext = 0x48F660;
constexpr DWORD kLightUnlink = 0x48E3B0, kLightLink = 0x48E380;
constexpr DWORD kShaperLights = 0x7F3F00, kLightRig = 0x871B50, kGameFlow = 0x8654A4;
constexpr int kRiLightNode = 0x1F88;
DWORD g_carPassTramp = 0;
int g_fragDraws = 0;      // fragment model draws since the last log (evidence)
int g_fragAlone = 0;      // of those, with the fragment's car not drawn in the last kFrameStale

void DrawFragment(BYTE* view, BYTE* ri, BYTE* model, const float R[9], const game::Vec3& x) {
    __declspec(align(16)) float pos[4] = {x.x, x.y, x.z, 1.0f};
    const int size = reinterpret_cast<int(__thiscall*)(BYTE*, float*, float)>(kScreenSize)(view, pos, 3.0f);
    if (size < 4) return;
    unsigned flags = 0x8000;
    if (*reinterpret_cast<int*>(0x7FEE4C) == 0 || float(size) < *reinterpret_cast<float*>(0x7A66FC)) flags |= 1;
    const BYTE* cam = *reinterpret_cast<BYTE* const*>(view + 0x40);
    if (!cam) return;
    float* ctx = reinterpret_cast<float*(__cdecl*)(int)>(kFrameAlloc)(0x1C0);
    float* mat = reinterpret_cast<float*(__cdecl*)(int)>(kFrameAlloc)(0x40);
    if (!ctx || !mat) return;
    const float rows[16] = {R[0], R[1], R[2], 0, R[3], R[4], R[5], 0, R[6], R[7], R[8], 0, x.x, x.y, x.z, 1};
    memcpy(mat, rows, sizeof(rows));
    __declspec(align(16)) float eye[4];
    memcpy(eye, cam + 0x40, 12);
    eye[3] = 1.0f;
    __declspec(align(16)) BYTE dyn[0x200];
    const bool inGame = *reinterpret_cast<int*>(kGameFlow) == 6;
    if (inGame) reinterpret_cast<int(__cdecl*)(BYTE*)>(kLightUnlink)(ri + kRiLightNode);
    reinterpret_cast<void(__cdecl*)(BYTE*)>(kDynInit)(dyn);
    reinterpret_cast<void(__cdecl*)(BYTE*, DWORD, float*, int, DWORD, BYTE*)>(kDynGather)(dyn, kShaperLights, pos, 0, kLightRig, view);
    reinterpret_cast<void(__cdecl*)(float*, float*, DWORD, float*, BYTE*, BYTE*)>(kLightContext)(ctx, mat, kLightRig, eye, view, dyn);
    if (inGame) reinterpret_cast<int(__cdecl*)(BYTE*)>(kLightLink)(ri + kRiLightNode);
    reinterpret_cast<void(__thiscall*)(void*, BYTE*, float*, void*, unsigned, int)>(g_drawOrig)(view, model, mat, ctx, flags, 0);
    ++g_fragDraws;
}

void DrawFragmentsInView(BYTE* view) {
    if (!view || !*reinterpret_cast<int*>(0x8026C8)) return;   // 0x6316D0's own gate
    const int clock = *reinterpret_cast<int*>(kSimClock);
    for (auto& e : g_state) {
        State& s = e.second;
        if (!s.ri || s.frags.empty()) continue;
        const bool alone = !s.swingClock || (clock - s.swingClock) / 4000.0f >= kFrameStale;
        for (const auto& fr : s.frags) {
            float R[9];
            game::Vec3 x;
            if (!fr.model || !pieces::BodyPose(fr.body, R, &x)) continue;
            const int before = g_fragDraws;
            DrawFragment(view, s.ri, fr.model, R, x);
            if (alone) g_fragAlone += g_fragDraws - before;
        }
    }
}

void __cdecl CarPassHook(BYTE* view) {
    reinterpret_cast<void(__cdecl*)(BYTE*)>(g_carPassTramp)(view);
    __try { DrawFragmentsInView(view); } __except (EXCEPTION_EXECUTE_HANDLER) {}
}

State* g_curState = nullptr;   // the damage state of the car being drawn (set at its first part)
int g_row1Draws = 0;           // second-row damage parts drawn by DrawPartHook (evidence, logged with the fragments)

// U2's traffic renderer 0x6162E0 (it draws the cops) draws one model row per slot: its part loop (draw call 0x6174ED,
// slots 0..0x3E, rows 0..1, the LOD's model at +0x17A8 + (slot * 2 + row) * 0x10) leaves the row loop after the first row
// with a model, so a slot's row 1 is drawn only while row 0 has none. MW draws every part (CarRender.cpp); the damage
// parts fill both rows of the free slots (LoadDamageParts). U2 adaptation: right after a damage slot's row-0 model, its
// row-1 model of the same LOD is drawn with the same matrix (or its swing), light context and flags, as the row loop would.
BYTE* Row1Model(BYTE* ri, BYTE* model) {
    BYTE** models = reinterpret_cast<BYTE**>(ri + kRiModels);
    for (int slot : kU2Slots)
        for (int lod = 0; lod < 4; ++lod)
            if (models[slot * 8 + lod] == model) {
                BYTE* r = models[slot * 8 + 4 + lod];
                return r != model ? r : nullptr;
            }
    return nullptr;
}

void __fastcall DrawPartHook(void* self, void* edx, BYTE* model, float* m, void* light, unsigned flags, int z) {
    const bool traffic = DWORD(_ReturnAddress()) == kTrafficDrawCall + 5;
    const bool first = g_fragPending;   // once per car render: its first part's matrix is the car's model frame
    if (first) {
        g_fragPending = false;
        g_curState = nullptr;
        __try {
            void* car = g_curRi ? *reinterpret_cast<void**>(g_curRi + kRiCar) : nullptr;
            auto it = car ? g_state.find(car) : g_state.end();
            if (it != g_state.end() && it->second.ri == g_curRi) g_curState = &it->second;
        } __except (EXCEPTION_EXECUTE_HANDLER) {}
    }
    float* use = m;
    if (g_curState && !first) {
        __try { use = SwingMatrix(*g_curState, g_curRi, model, m); } __except (EXCEPTION_EXECUTE_HANDLER) { use = m; }
    }
    if (g_curRi && !g_nisDoorPos.empty()) {   // B100: the arrest car's doors on their markers
        __try { use = NisDoorMatrix(g_curRi, model, use); } __except (EXCEPTION_EXECUTE_HANDLER) {}
    }
    reinterpret_cast<void(__thiscall*)(void*, BYTE*, float*, void*, unsigned, int)>(g_drawOrig)(self, model, use, light, flags, z);
    if (first) {
        __try { if (g_curRi) CarDrawn(g_curRi, m); } __except (EXCEPTION_EXECUTE_HANDLER) {}
    }
    if (traffic && g_curRi) {
        BYTE* row1 = nullptr;
        float* use1 = m;
        __try {
            const BYTE* ride = *reinterpret_cast<BYTE* const*>(g_curRi + kRiRide);
            if (ride && carpool::IsCopType(*reinterpret_cast<const int*>(ride))) row1 = Row1Model(g_curRi, model);   // only cops carry damage parts
            if (row1 && g_curState) use1 = SwingMatrix(*g_curState, g_curRi, row1, m);
            if (row1 && !g_nisDoorPos.empty()) use1 = NisDoorMatrix(g_curRi, row1, use1);   // B100
        } __except (EXCEPTION_EXECUTE_HANDLER) { row1 = nullptr; }
        if (row1) {
            reinterpret_cast<void(__thiscall*)(void*, BYTE*, float*, void*, unsigned, int)>(g_drawOrig)(self, row1, use1, light, flags, z);
            ++g_row1Draws;
        }
    }
}

// The damage slots' models: after U2's UpdateCarParts (rebuild false: U2 just loaded the intact body) or for ApplyDamage
// (rebuild true: the body slot too, intact or damaged).
void LoadDamageParts(BYTE* ri, bool rebuild) {
    __try {
        BYTE* ride = *reinterpret_cast<BYTE**>(ri + kRiRide);
        if (!ride) return;
        const int type = *reinterpret_cast<int*>(ride);
        if (!carpool::IsCopType(type)) return;   // MW: VehiclePartDamageBehaviour only for the cop car types
        const char* name = carpool::CopTypeName(type);
        void* car = *reinterpret_cast<void**>(ri + kRiCar);
        static const unsigned short kIntact[kMwSlots] = {};
        static const bool kShown[kMwSlots] = {};
        const unsigned short* part = kIntact;
        const bool* hidden = kShown;
        int* swingPos = nullptr;
        if (car) {
            auto it = g_state.find(car);
            if (it != g_state.end() && it->second.ri == ri) part = it->second.part, swingPos = it->second.swingPos;
            if (it != g_state.end()) hidden = it->second.hidden;
        }
        char probe[64];
        g_nisDoorPos.erase(ri);   // (render infos are reused: only the NIS car's keeps an entry)
        sprintf_s(probe, "%s_DMG0_%d_A", name, S_FRONT_BUMPER);
        if (!reinterpret_cast<void*(__cdecl*)(DWORD, int)>(kFindSolid)(NameHash(probe), 0)) return;   // old merged asset
        const bool nisCar = !_stricmp(name, kNisCopCar);
        std::array<int, 4> doorPos = {-1, -1, -1, -1};
        // MW's constructor: SetCarGlassDamageState(false, REPLACETEX_WINDOW_REAR, WINDOW_FRONT, ...) (CarRender.cpp): WINDOW_REAR
        // draws as WINDOW_FRONT and no damage swaps it (COPSPORTHENCH / COPSPORTGHOST glass; B101: the lamp lenses keep MW's
        // names now, CopLightStates)
        SetNewNameHash(ri, REPLACETEX_WINDOW_REAR, GlassBase(ri)[0]);   // B81: as the windscreen draws undamaged (U2's tint)
        if (part[S_BODY] || rebuild) LoadPart(ri, kU2BodySlot, 0, name, part[S_BODY], S_BODY);
        int pos = 0;
        for (int mwSlot : kMwOrder) {
            sprintf_s(probe, "%s_DMG0_%d_A", name, mwSlot);
            if (!reinterpret_cast<void*(__cdecl*)(DWORD, int)>(kFindSolid)(NameHash(probe), 0)) continue;
            if (pos >= kPositions) break;
            // IModel::HidePart (a fragment took the part): MW's renderer skips a hidden part (IsPartHidden, CarRender.cpp
            // ~3199); here the slot keeps no model
            LoadPart(ri, kU2Slots[pos / 2], pos % 2, name, hidden[mwSlot] ? -1 : part[mwSlot], mwSlot);
            if (swingPos && (mwSlot == S_HOOD || mwSlot == S_TRUNK)) swingPos[mwSlot == S_TRUNK] = pos;
            for (int d = 0; d < 4; ++d) if (nisCar && mwSlot == kNisDoorSlot[d]) doorPos[d] = pos;
            ++pos;
        }
        if (nisCar) {
            g_nisDoorPos[ri] = doorPos;
            Log("B100: %s parts loaded, door positions %d %d %d %d (render info %p)", name, doorPos[0], doorPos[1], doorPos[2], doorPos[3], ri);
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
}

// B81 evidence: once per cop type, the glass replacement entries and the front window part's textures
void LogGlassTextures(BYTE* ri) {
    static std::vector<int> logged;
    const BYTE* ride = *reinterpret_cast<BYTE* const*>(ri + kRiRide);
    if (!ride) return;
    const int type = *reinterpret_cast<const int*>(ride);
    if (!carpool::IsCopType(type)) return;
    for (int t : logged) if (t == type) return;
    logged.push_back(type);
    const DWORD* e = reinterpret_cast<const DWORD*>(ri + 0x638);
    Log("B81 glass: %s entry 13 %08X->%08X tex %08X / %08X, entry 14 %08X->%08X tex %08X / %08X, 19 %08X->%08X tex %08X",
        carpool::CopTypeName(type), e[52], e[53], e[54], e[55], e[56], e[57], e[58], e[59], e[76], e[77], e[78]);
    BYTE** models = reinterpret_cast<BYTE**>(ri + kRiModels) + kU2Slots[0] * 8;   // position 0 = FRONT_WINDOW, LOD A
    BYTE* m = models[0];
    const BYTE* solid = m ? *reinterpret_cast<BYTE* const*>(m + 0xC) : nullptr;
    if (!solid) { Log("B81 glass: %s no front window model", carpool::CopTypeName(type)); return; }
    const int n = *reinterpret_cast<const signed char*>(solid + 0x19);
    const DWORD* list = *reinterpret_cast<const DWORD* const*>(solid + 0x2C);
    char buf[512] = "";
    for (int i = 0; i < n && i < 24 && list; ++i) {
        char one[40];
        sprintf_s(one, " %08X:%08X", list[i * 2], list[i * 2 + 1]);
        strcat_s(buf, one);
    }
    Log("B81 glass: %s front window model %p table %p/%d, %d textures:%s", carpool::CopTypeName(type), m,
        *reinterpret_cast<void**>(m + 0x10), *reinterpret_cast<int*>(m + 0x14), n, buf);
}

void __fastcall UpdateCarPartsHook(BYTE* ri) {
    reinterpret_cast<void(__fastcall*)(BYTE*)>(g_trampoline)(ri);
    LoadDamageParts(ri, false);
    __try { LogGlassTextures(ri); } __except (EXCEPTION_EXECUTE_HANDLER) {}
}

// B93 driver (2026-11-25, live49: "the cop is full black"): MW's cop driver mesh uses the DRIVER light material. U2 has
// one of that name, but blank (PLAINNOTHING's values; U2's own drivers use PLAINNOTHING and no U2 car uses DRIVER), so
// it drew MW's driver black. U2's light material chunk loader 0x48E070 (MW 0x501A10, same record layout up to U2's
// 0xA0) gets MW's values (mw_lightmats.h) before it runs its own setup.
constexpr DWORD kLightMaterialLoader = 0x48E070;
DWORD g_lightMaterialTrampoline = 0;

// B101 head lamps (live59): U2's HEADLIGHTREFLECTOR / HEADLIGHTGLASS share MW's names, not their values, and U2's own cars
// use them. U2 adaptation: the cops' lamps name copies (MW_<name>, convert_cop.py) that this hook registers with MW's
// values. The loader 0x48E070 scales record +0x80 / +0x90, runs the setup 0x5BB590 / 0x5BB5B0 and links the record in
// place (record +4 into the list at 0x8358C0), so each copy is a static chunk that stays loaded (GLOBALB never unloads).
struct alignas(16) CopyChunk { DWORD id, size; BYTE rec[0xA0]; };
CopyChunk g_copyChunks[sizeof(mwlightmats::kCopMaterials) / sizeof(mwlightmats::kCopMaterials[0])];
bool g_copyLoaded[sizeof(g_copyChunks) / sizeof(g_copyChunks[0])];

int __cdecl LightMaterialLoaderHook(DWORD* chunk) {
    int copyIndex = -1;
    if (chunk[0] == 0x135200 && chunk[1] == 0xA0) {
        const BYTE* rec = reinterpret_cast<const BYTE*>(chunk + 2);
        const DWORD hash = *reinterpret_cast<const DWORD*>(rec + 0x0C);
        for (int i = 0; i < int(sizeof(g_copyChunks) / sizeof(g_copyChunks[0])); ++i) {
            const auto& m = mwlightmats::kCopMaterials[i];
            if (m.sourceHash != hash || g_copyLoaded[i] || *reinterpret_cast<const int*>(rec + 0x10) != 3) continue;
            CopyChunk& c = g_copyChunks[i];   // U2's record as loaded from the file (before the loader changes it)
            c.id = 0x135200; c.size = 0xA0;
            memcpy(c.rec, rec, sizeof(c.rec));
            *reinterpret_cast<DWORD*>(c.rec + 0x0C) = m.copyHash;
            memset(c.rec + 0x14, 0, 0x1C);   // name[28]; eLightMaterialData from +0x30 (nfsmw eLight.hpp)
            strcpy_s(reinterpret_cast<char*>(c.rec + 0x14), 0x1C, m.copy);
            memcpy(c.rec + 0x30, m.values, sizeof(m.values));
            copyIndex = i;
        }
    }
    if (chunk[0] == 0x135200 && chunk[1] >= 0xA0) {
        BYTE* rec = reinterpret_cast<BYTE*>(chunk + 2);
        const DWORD hash = *reinterpret_cast<const DWORD*>(rec + 0x0C);
        for (const auto& m : mwlightmats::kLightMaterials) {
            if (m.hash != hash || *reinterpret_cast<const int*>(rec + 0x10) != 3) continue;
            memcpy(rec + 0x30, m.values, sizeof(m.values));   // B101 fix: from +0x30 (was +0x34, DiffuseMinScale missed)
            Log("B93: light material %s takes MW's values (cop driver)", m.name);
        }
    }
    const int result = reinterpret_cast<int(__cdecl*)(DWORD*)>(g_lightMaterialTrampoline)(chunk);
    if (copyIndex >= 0) {
        reinterpret_cast<int(__cdecl*)(DWORD*)>(g_lightMaterialTrampoline)(reinterpret_cast<DWORD*>(&g_copyChunks[copyIndex]));
        g_copyLoaded[copyIndex] = true;
        Log("B101: light material %s registered (MW's %s values, cop models)", mwlightmats::kCopMaterials[copyIndex].copy,
            mwlightmats::kCopMaterials[copyIndex].source);
    }
    return result;
}

}  // namespace

bool InstallLightMaterials(bool (*detour)(DWORD, void*, int, DWORD*)) {
    // 0x48E070: mov eax, [esp+4]; mov ecx, [eax] (6 bytes)
    const BYTE expect[] = {0x8B, 0x44, 0x24, 0x04, 0x8B, 0x08};
    if (memcmp(reinterpret_cast<void*>(kLightMaterialLoader), expect, sizeof(expect))) {
        Log("B93: light material loader 0x48E070 differs from U2 v1.2; cop drivers keep U2's DRIVER light material");
        return false;
    }
    if (!detour(kLightMaterialLoader, reinterpret_cast<void*>(&LightMaterialLoaderHook), 6, &g_lightMaterialTrampoline)) return false;
    Log("B93: light material loader hooked (MW's DRIVER values for the cop driver)");
    return true;
}

bool Install(bool (*detour)(DWORD, void*, int, DWORD*)) {
    pieces::SetCarFrame(&CarFrame);
    // 0x634800: push ebp; mov ebp, esp; and esp, 0xFFFFFFF0 (6 bytes)
    const BYTE expect[] = {0x55, 0x8B, 0xEC, 0x83, 0xE4, 0xF0};
    if (memcmp(reinterpret_cast<void*>(kUpdateCarParts), expect, sizeof(expect))) {
        Log("B28: UpdateCarParts 0x634800 differs from U2 v1.2; visible cop damage off");
        return false;
    }
    if (!detour(kUpdateCarParts, reinterpret_cast<void*>(&UpdateCarPartsHook), 6, &g_trampoline)) return false;
    Log("B28: CarRenderInfo::UpdateCarParts hooked (MW cop damage parts)");
    // fragments: the car renderer (same 6-byte prologue) and its part draw call 0x624499 (E8 -> 0x5C5930)
    auto callsDraw = [](DWORD site) {
        const BYTE* c = reinterpret_cast<const BYTE*>(site);
        return c[0] == 0xE8 && site + 5 + *reinterpret_cast<const int*>(c + 1) == 0x5C5930;
    };
    if (memcmp(reinterpret_cast<void*>(kCarRender), expect, sizeof(expect)) || memcmp(reinterpret_cast<void*>(kTrafficRender), expect, sizeof(expect)) ||
        !callsDraw(kDrawCall) || !callsDraw(kTrafficDrawCall)) {
        Log("B28: car renderers differ from U2 v1.2; fragments not drawn");
        return true;
    }
    auto patchCall = [](DWORD site) {
        DWORD prot;
        if (!VirtualProtect(reinterpret_cast<void*>(site), 5, PAGE_EXECUTE_READWRITE, &prot)) return false;
        *reinterpret_cast<int*>(site + 1) = int(DWORD(&DrawPartHook) - (site + 5));
        VirtualProtect(reinterpret_cast<void*>(site), 5, prot, &prot);
        FlushInstructionCache(GetCurrentProcess(), reinterpret_cast<void*>(site), 5);
        return true;
    };
    if (!detour(kCarRender, reinterpret_cast<void*>(&CarRenderHook), 6, &g_renderTramp) ||
        !detour(kTrafficRender, reinterpret_cast<void*>(&TrafficRenderHook), 6, &g_trafficTramp) || !patchCall(kDrawCall) ||
        !patchCall(kTrafficDrawCall))
        return true;
    Log("B28: car renderers 0x620AE0 / 0x6162E0 and their part draws 0x624499 / 0x6174ED hooked (MW swing, car frame)");
    if (memcmp(reinterpret_cast<void*>(kCarPass), expect, sizeof(expect)) ||
        !detour(kCarPass, reinterpret_cast<void*>(&CarPassHook), 6, &g_carPassTramp)) {
        Log("B28: car pass 0x6316D0 differs from U2 v1.2; fragments not drawn");
        return true;
    }
    Log("B28: per-view car pass 0x6316D0 hooked (MW fragments drawn on their own)");
    return true;
}

void Impact(void* car, int zone, float ratio, float visualScale, int other, const float vel[3]) {
    if (!car || zone < 0 || zone >= DZ_MAX) return;
    State& s = g_state[car];
    s.resetPending = false;
    SeqInit(s);
    if (vel) memcpy(s.impactVel, vel, sizeof(s.impactVel));   // OnCollision: mLastImpactSpeed = the car's velocity
    // DamageVehicle::OnImpact (0x69C030), after the zone: the zone's sequencer system takes COLLISION (+ _VEHICLE / _COP /
    // _PLAYER for those) and IMPACT_1..newimpact_level, then DAMAGE_<level+1>..DAMAGE_<new level> when the visual level
    // rises (QUEUE_ALLOW); newimpact_level = min(6, ratio x VisualScale), newdamage_level = min(2, ...).
    const int sys = FindSystem(mwdamageseq::kZoneSystem[zone]);
    const int scaled = int(ratio * visualScale);
    const int impact = scaled < 6 ? scaled : 6, level = scaled < 2 ? scaled : 2;
    if (sys >= 0) {
        SeqProcess(car, s, sys, mwdamageseq::kCollision, QUEUE_ALLOW);
        if (other & IMPACT_VEHICLE) {
            SeqProcess(car, s, sys, mwdamageseq::kCollisionVehicle, QUEUE_ALLOW);
            if (other & IMPACT_COP) SeqProcess(car, s, sys, mwdamageseq::kCollisionCop, QUEUE_ALLOW);
            if (other & IMPACT_PLAYER) SeqProcess(car, s, sys, mwdamageseq::kCollisionPlayer, QUEUE_ALLOW);
        }
        for (int j = 0; j < impact; ++j) SeqProcess(car, s, sys, mwdamageseq::kImpactStimulus[j], QUEUE_ALLOW);
    }
    if (level <= 0) return;   // CanDamageVisuals() is true
    const int cur = int(Get(s.zones, zone));
    if (cur <= 5 && level > cur) {
        if (sys >= 0)
            for (int j = cur; j < level; ++j) SeqProcess(car, s, sys, mwdamageseq::kDamageStimulus[j], QUEUE_ALLOW);
        Set(s.zones, zone, unsigned(level));
        Log("B28: car %p zone %d visual level %d -> %d (ratio %.2f x visual %.2f)", car, zone, cur, level, ratio, visualScale);
    }
}

void Destroy(void* car, bool totaled) {
    if (!car) return;
    State& s = g_state[car];
    s.resetPending = false;
    s.destroyed = true;   // IsDestroyed: mDamageTotal >= 1
    if (totaled) return;   // EVehicleDestroyed from OnImpact: the zones its hits made stay
    for (int z = 0; z < DZ_MAX; ++z) Set(s.zones, z, 6);   // DamageVehicle::Destroy
    Log("B28: car %p destroyed: every zone level 6", car);
}

DWORD BrokenLights(void* car) {   // DamageVehicle::IsLightDamaged: every light once destroyed, else mLightDamage
    auto it = g_state.find(car);
    if (it == g_state.end()) return 0;
    return it->second.destroyed ? 0xFFFFFFFF : it->second.lightDamage;
}

void Reset(void* car) {
    auto it = g_state.find(car);
    if (it == g_state.end()) return;
    State& s = it->second;   // DamageVehicle::ResetDamage (+ RESET_DAMAGE -> EResetSequencer: the engine's systems restart)
    s.zones = 0;
    s.lightDamage = 0;
    s.destroyed = false;
    s.seqInit = false;
    FreeFragments(s);
    // B81: a reset car is another vehicle (carpool re-ride, roadblock, unspawn, wreck), and MW gives a new vehicle a new
    // CarRenderInfo, whose constructor sets the rear defroster back (ManageGlassDamage never does). U2 keeps the car's
    // CarRenderInfo: U2 adaptation, the defroster entry goes back to U2's own name here (the windows follow at zones 0).
    if (s.ri) {
        __try { SetNewNameHash(s.ri, REPLACETEX_WINDOW_REAR_DEFOST, GlassBase(s.ri)[REPLACETEX_WINDOW_REAR_DEFOST - 13]); }
        __except (EXCEPTION_EXECUTE_HANDLER) {}
    }
    s.resetPending = true;
}

DWORD Zones(void* car) {
    auto it = g_state.find(car);
    return it == g_state.end() ? 0 : it->second.zones;
}

// B100: nfsmw Animation/AnimPlayer.cpp StartCopDoorAnim / UpdateCopDoorPositions, verbatim; CarRender's constructor
// zeroes the amounts for a new NIS car.
void NisDoorsReset() {
    for (int d = 0; d < 4; ++d) g_nisDoorAmount[d] = g_doorAnimTime[d] = g_doorAnimLength[d] = g_doorAnimStart[d] = g_doorAnimDelta[d] = 0.0f;
}

void NisDoorStart(int door, float start, float seconds, float end) {
    if (door < 0 || 3 < door) return;
    g_doorAnimTime[door] = 0.0f;
    if (seconds > 0.0f) {
        g_doorAnimLength[door] = seconds;
        g_doorAnimStart[door] = start;
        g_doorAnimDelta[door] = end - start;
    } else {
        g_doorAnimLength[door] = 0.0f;
    }
    g_nisDoorAmount[door] = start;
}

void NisDoorsUpdate(float dt) {
    for (int door = 0; door < 4; ++door) {
        if (g_doorAnimLength[door] == 0.0f) continue;
        g_doorAnimTime[door] += dt;
        if (g_doorAnimTime[door] <= 0.0f) {
            g_nisDoorAmount[door] = g_doorAnimStart[door];
        } else if (g_doorAnimTime[door] < g_doorAnimLength[door]) {
            g_nisDoorAmount[door] = g_doorAnimStart[door] + g_doorAnimTime[door] / g_doorAnimLength[door] * g_doorAnimDelta[door];
        } else {
            g_doorAnimLength[door] = 0.0f;
            g_nisDoorAmount[door] = g_doorAnimStart[door] + g_doorAnimDelta[door];
        }
    }
    static DWORD logAt = 0;
    if (g_nisDoorDraws && GetTickCount() - logAt > 1000) {
        logAt = GetTickCount();
        Log("B100: NIS car doors %.2f %.2f %.2f %.2f, %d door part draws on the markers in the last second",
            g_nisDoorAmount[0], g_nisDoorAmount[1], g_nisDoorAmount[2], g_nisDoorAmount[3], g_nisDoorDraws);
        g_nisDoorDraws = 0;
    }
}

float NisDoorAmount(int door) { return door >= 0 && door < 4 ? g_nisDoorAmount[door] : 0.0f; }

void Update() {
    if (g_fragShotAt && g_fragShots < 2 && GetTickCount() - g_fragShotAt >= (g_fragShots ? 1500u : 300u)) {
        char path[64];
        sprintf_s(path, "scripts\\shot_frag_%02d_%c.bmp", g_fragShotSerial, 'a' + g_fragShots);
        Log("dmgzonetest: %s", path);
        overlay::RequestShot(path);
        if (++g_fragShots == 2) g_fragShotAt = 0, ++g_fragShotSerial;
    }
    // EventSequencer::Update runs on Sim time: U2's sim clock (4000 per second; stops with the game's pause)
    static int lastClock = 0;
    const int clock = *reinterpret_cast<int*>(kSimClock);
    const float dt = lastClock && clock > lastClock ? (clock - lastClock) / 4000.0f : 0.0f;
    lastClock = clock;
    static DWORD fragLogAt = 0;
    if (g_fragDraws && GetTickCount() - fragLogAt > 2000) {
        fragLogAt = GetTickCount();
        Log("B28: %d fragment draws in 2 s, %d of them with their car not drawn; %d joint / spawn frames from the car's live frame",
            g_fragDraws, g_fragAlone, g_liveFrames);
        g_fragDraws = g_fragAlone = g_liveFrames = 0;
    }
    static DWORD row1LogAt = 0;
    if (g_row1Draws && GetTickCount() - row1LogAt > 10000) {
        row1LogAt = GetTickCount();
        Log("B28: %d second-row damage part draws (traffic renderer 0x6162E0 draws one row per slot)", g_row1Draws);
        g_row1Draws = 0;
    }
    for (auto it = g_state.begin(); it != g_state.end();) {
        State& s = it->second;
        SeqUpdate(it->first, s, dt);
        static DWORD swingLogAt = 0;
        if (s.swingMax > 0.0f && GetTickCount() - swingLogAt > 2000) {
            swingLogAt = GetTickCount();
            Log("B28: car %p hood / trunk swing up to %.1f deg (hood %d, trunk %d, now %.1f)", it->first, s.swingMax,
                s.part[S_HOOD] == 1 && !s.hidden[S_HOOD], s.part[S_TRUNK] == 1 && !s.hidden[S_TRUNK], s.trunkAngle * 360.0f);
            s.swingMax = 0.0f;
        }
        for (size_t k = 0; k < s.frags.size();) {   // KILL_OFF_SCREEN: the smackable is gone -> its model goes
            float R[9];
            game::Vec3 x;
            if (pieces::BodyPose(s.frags[k].body, R, &x)) { ++k; continue; }
            if (s.frags[k].model) FreeModel(s.frags[k].model);
            Log("B28: car %p fragment slot %d removed", it->first, s.frags[k].slot);
            s.frags.erase(s.frags.begin() + k);
        }
        BYTE* ri = nullptr;
        __try { ri = *reinterpret_cast<BYTE**>(static_cast<BYTE*>(it->first) + kCarRenderInfo); } __except (EXCEPTION_EXECUTE_HANDLER) {}
        if (ri != s.ri) {   // a new CarRenderInfo: its VehiclePartDamageBehaviour starts intact, mDamageZoneInfo 0
            s.ri = ri;
            s.applied = 0;
            memset(s.part, 0, sizeof(s.part));
            FreeFragments(s);   // their models carry the old render info's replacement table
            s.haveM = false;
        }
        if (ri && s.zones != s.applied) {   // CarRenderInfo::SetDamageInfo
            s.applied = s.zones;
            if (s.zones == 0) {
                memset(s.part, 0, sizeof(s.part));   // VehiclePartDamageBehaviour::Reset: parts reset, zones to 0
                for (int z = 0; z < DZ_MAX; ++z) DamageZone(s, z, 0);
            } else {
                for (int z = 0; z < DZ_MAX; ++z) DamageZone(s, z, int(Get(s.zones, z)));   // DamageVehicle
            }
            ManageGlassDamage(ri, s);
            ApplyDamage(ri);
            ++g_applied;
            int damaged = 0;
            for (int k = 0; k < kMwSlots; ++k) damaged += s.part[k];
            const DWORD* t = reinterpret_cast<const DWORD*>(ri + 0x638);
            // FindTextureInfo 0x4901D0(hash, 0, 0) (as B43 proved TREAD resident): is the cracked glass loaded?
            const void* glass = reinterpret_cast<void*(__cdecl*)(DWORD, int, int)>(0x4901D0)(kWindowDamage0, 0, 0);
            Log("B28: car %p WINDOW_DAMAGE0 texture %p, broken lights 0x%X", it->first, glass, BrokenLights(it->first));
            Log("B28: car %p damage zones 0x%08X applied: %d of MW's part slots damaged; glass entries 13 %08X->%08X, 14 "
                "%08X->%08X, 19 %08X->%08X", it->first, s.zones, damaged, t[13 * 4], t[13 * 4 + 1], t[14 * 4], t[14 * 4 + 1],
                t[19 * 4], t[19 * 4 + 1]);
        }
        if (s.resetPending && s.zones == 0 && s.applied == 0) { it = g_state.erase(it); continue; }
        ++it;
    }
}

}  // namespace copdamage
