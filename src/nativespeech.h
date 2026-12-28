// P9 / B26 / NF6: Most Wanted's native speech director (controller 0x993CC8): the request queue (0x713B20), its
// scheduler (0x711950 -> gates 0x70C600), the unit speakers and their voice pool (0x7200C0 / 0x70DB50 / 0x71FA90) and
// the pursuit, roadblock and strategy speech flows (Pursuit 0x71E370, "SpeechFlow: Roadblock" 0x708180, Strategy 0x707EB0)
// and the controller's heat jump (0x71D080). Sentences are picked by speechseq from MW's EVT/IDX
// and played through chatter. Addresses and U2 adaptations: nativespeech.cpp, TECHNICAL_REFERENCE 7.10a.
#pragma once
#include <vector>

namespace nativespeech {

// One AI vehicle the speech controller follows (0x720DC0 loops the AI vehicle list 0x92CE9C).
struct Unit {
    void* car;
    float dist;          // to the suspect (speaker +0x2C, 0x707760)
    bool inPursuit;      // vehicle vt+0x88 -> speaker vt+0x64 (+0x35)
    bool sees;           // its AI saw the suspect at its last sight check (reqLOS gate 0x70C600 bit 0x40; 0x71ED00)
    bool roadblockCar;   // a car of the pursuit's roadblock (0x71FA90: voice kind 2)
    const char* model = nullptr;   // MW vehicle name (vehicle vt+0x50 key: 0x71FA90's class mask)
    bool inFormation = false;      // cop iface 0x4038E0 vt+0x34 (IPursuitAI +0x20) -> speaker +0x3C (0x707BF0)
    bool inPosition = false;       // vt+0x3C (IPursuitAI +0x21: within 4 m of its slot) -> speaker +0x3D
    float slotSide = 0, slotAlong = 0;   // vt+0x44 (IPursuitAI +0x24 slot offset: x side, z along) -> speaker +0x68/+0x70
    bool ahead = false;            // 0x720DC0: dot(normalised unit - suspect, controller +0x118) > 0
    float speedMph = 0;            // speaker +0x28 (vt+0x68): the vehicle's speed x 2.23699 (0x707760)
    bool destroyed = false;        // speaker +0x34: damage iface 0x405000 vt+0x18 (0x707BF0)
    float health = 1;              // speaker +0x30: damage iface vt+0x14
};

// Controller state the flows and gates read, filled by pursuit.cpp every frame.
struct World {
    bool pursuit = false;        // +0x138 == 2 or 0x29A (a pursuit or its search mode)
    int heat = 0;                // +0x104
    float speedMph = 0;          // |+0x108|
    const void* roadblock = nullptr;   // 0x704E00: the pursuit's roadblock
    float roadblockDist = 0;     // suspect to roadblock (0x71ED00 -> flow +0x20)
    int roadblockSpikes = 0;     // IRoadBlock vt+0x48 (+0x32)
    int roadblockDamaged = 0;    // IRoadBlock vt+0x28 (+0x2E): GetNumCopsDamaged
    int roadblockDestroyed = 0;  // IRoadBlock vt+0x2C (+0x30): GetNumCopsDestroyed
    std::vector<Unit> units;
    // Strategy flow (0x707EB0): +0x138 0x29A = search mode; the player's IPursuit (+0x130, AIPursuit +0x48)
    bool searching = false;      // +0x138 == 0x29A (the mod's cooldown = MW search mode)
    bool inSight = true;         // IPursuit vt+0x28 (0x433910: IPursuit +0x114 byte): the suspect seen within 7 s
    float pursuitTime = 0;       // seconds since +0x228 (0x71CB10 / pursuit start): +0x140
    int formation = 0;           // IPursuit vt+0x68 (+0xC0 = AIPursuit +0x108, 0x443BA0's this(+8) +0x100)
    bool collapsed = false;      // vt+0x30 (+0xB8 = AIPursuit +0x100, 0x443300)
    bool goalPhase = false;      // vt+0x58 (+0xB0 = AIPursuit +0xF8 > 0, 0x443300)
    float evadeMeter = 0;        // vt+0x1C (+0xFC = AIPursuit +0x144)
    float backupEta = 0;         // vt+0x120 (+0x21C = AIPursuit +0x264, backup timer)
    // Pursuit flow (0x71E370) and the suspect update 0x71D080
    float heatF = 1;             // the player's heat (0x71D080's heat iface vt+4: MW car heat, integer part = +0x104)
    int infraction = 0;          // +0x1E8: the last "Infraction" message's MW bit (0x700FD0), 0 after a pursuit
    int unitsJoined = 0;         // IPursuit vt+0x20 (+0x100 = AIPursuit +0x148): units that joined the pursuit
    float pursuitMeter = 0;      // IPursuit vt+0x60 (0x40AEC0): the pursuit board's bust / evade value, -1 in search
    // P9 Observer (nfsmw Observer.cpp AssessFlippage / Assess180): the suspect's car, world frame (z up)
    float playerPos[3] = {0, 0, 0};
    float playerFwd[3] = {1, 0, 0};   // rigid body forward vector
    float playerUpZ = 1;              // rigid body up vector, vertical part
    float roadFwd[3] = {1, 0, 0};     // the player's drive-to nav forward (WRoadNav::GetForwardVector)
    bool roadValid = false;           // that nav is on a road
    float playerBrake = 0, playerEBrake = 0;   // the player's controls (IInput fBrake / fHandBrake; U2: navigator +0x214 / +0x210)
    // P9 car description: the player's pvehicle (+0x170) VerbalType and its customisation record (+0x230, 0x7012E0)
    unsigned carType = 0;        // pvehicle VerbalType (nfsmw COPSPEECH.hpp Type_car_type), 0 = none
    bool carTypeOK = false;      // MiscSpeech::IsVehicleTypeOK (0x7050D0)
    unsigned carColour = 0;      // record +0: Type_car_color (Red 1 .. Beige 0x1000), 0 = none (GetPlayerCarColor)
    unsigned carCustom = 0;      // record +4: VINYLS 1 / PAINT 2 / RACING_NUMS 4 / DECALS 8 (no PC reader)
    bool kph = false;            // FEDatabase gameplay settings SpeedoUnits == 1 ([0x91CF90] +0x10 -> +0x3B)
    // B26 911 call (0x71D080's tail): the player's velocity (world frame, m/s) for mSmoothedFWRoad (+0x124);
    // copsEnabled = ICopMgr::AreCopsEnabled (cops allowed here); req911 = the mod's hit count reached NumCiviHitsFor911
    // (MW: +0x14C traffic hits >= NumCiviHitsFor911 or +0x150 cost to state >= CTSFor911, counted out of a pursuit)
    float playerVel[3] = {0, 0, 0};
    bool copsEnabled = false;
    bool req911 = false;
    bool racing = false;         // a U2 race (MW: not roaming, [0x91E000] +0x1960 != 0)
    float lockout = 0.0f;        // seconds left of the cop lockout (ICopMgr +0x58, vt+0x38)
    float racerDist = 65535.0f;  // the race's nearest opponent (0x720DC0 starts at [0x477FFF00])
};

// A unit's contact with the suspect (the collision callback 0x71B990's unit-suspect case). Vectors in the world frame;
// half = {half width, half length} (rigid body vt+0x4C x / z).
struct Contact {
    void* unit;
    float unitPos[3], unitFwd[3], unitSide[3], unitHalf[2], unitVel[3];
    float suspectPos[3], suspectFwd[3], suspectSide[3], suspectHalf[2], suspectVel[3];
    float closing;               // m/s
    bool roadblockCar;           // a car of the pursuit's roadblock (0x704E00 vt+0x58)
};

typedef void (*LineCallback)(const char* sequence, const char* text);
// mwDir ends with a backslash; false when copspeech.idx/.evt can't be loaded.
bool Init(const char* mwDir, LineCallback onLine);
bool Ready();
void Update(const World& w, double now);
void RoadblockDodged(double now);
void RoadblockPosition(int offset);   // MReqRoadBlock "Position" (0x43DD30, a spike belt -> flow handler 0x700BC0)   // MReqRoadBlock "Dodged" (0x439EE0 -> flow handler 0x700B90)
// MReqBackup from the support dispatcher 0x43E770 ("Request" -> 0x7048C0, "ReqDenied" -> 0x704900); param = +0x10.
void BackupRequest(int param);
void BackupDenied(int param);
void PursuitEnded();                // 0x71CB10: flows reset (vt+0x14), speakers released, the queue cleared
int MoodState();                    // B59: the music mood's state (+0x20C vt+0x10; -1 = none)
void Busted();                      // the arrest NIS (0x6F7300): requests cleared, DispArrestReply
void UnitContact(const Contact& c); // 0x71B990: a unit hit by / hitting the suspect
// nfsmw SoundAI collision callback, the suspect hitting the world or a non-cop object: speed after / before the impact
// under 1 - CrashSlowdownPct -> mT_lastCrashed (read by Observer::AssessBraking).
// other: 0 the world, 1 a traffic car; collisionSpeed: MW's impulses A + B (m/s) for 0x71B990's intensity
void PlayerCrash(float speedBefore, float speedAfter, double now, int other, float collisionSpeed);
void RoadblockPropHit(bool spikeBelt, float collisionSpeed, double now);   // the suspect hit a prop of the pursuit's roadblock
void TireBlown(double now);
// P9 Observer::NotifyAirborne (0x70A6E0), from MW's jump trigger 0x479F80: predicted max height and air time (s).
void NotifyAirborne(float maxHeight, float airTime);   // SoundAI::MessageTireBlown (0x7132A0): one of the suspect's tyres blew
// B26: SoundAI::Force911State (0x70AD40), run when the 911 report has been said: the perp's 911 timer
// (Set911CallTime(Lifetime911)) and the cops unlocked are the pursuit side's.
void SetForce911Callback(void (*cb)());
// B26 debug preview (DB10 isolated audio): dispatch's 911 report alone; its completion runs no MoreDetails / Force911State.
bool Preview911();
bool MusicInit(float topSpeedMps);  // B59: the music mood's Init (0x70ACA0); false without this controller
// MW SoundAI as AIVehiclePursuit::UpdateSiren reads it (nativespeech.cpp ForSiren)
struct SirenView { int focus = 999; float duration = -1.0f; bool highIntensity = false; int playingId = -1; };
SirenView ForSiren(bool pursuit, int heat, float pursuitTime);

}  // namespace nativespeech
