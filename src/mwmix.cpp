// NF3 / NF14: MW's dynamic mixer events on U2's own sounds. Sources: MW decompilation (Dynamic_Mixer/NFSMixShape.cpp,
// NFSMixMap.cpp UpdateEvtMixCtls / UpdateASREvent / UpdateATREvent / Update3DMixCtls / MixMasterChannels,
// sfxctl/SFXCTL_MasterVol.cpp UpdateParams, SFX_Common.cpp MsgPlayMiscSound, SndCamera.cpp) and MW's mixer data
// SOUND\MixMaps\MAPOUTPUT.mxb, parsed with NFSMixMap's layout (tools/mixmap.py; logs/2026-11-10-mw-mixmap-inputs.txt).
//
// MW (MAPOUTPUT.mxb, main state event table; trigger 0x40000041 = SFX_Common input 1, 0x60000008 = SFXCTL_MasterVol
// input 8; stage = (param & 0xFFF) x 16.667 ms, curve = (param >> 12) & 0xF; swing in hundredths of dB):
//   event 3 "Uves"               ASR -21.55 dB, attack 83 ms DWN_LINEAR, hold 2783 ms, release 583 ms DWN_LINEAR (input 1)
//   event 0 "Pursuit Breaker"    ATR -25.11 dB, attack / release 483 ms SHAPE_DWN_ONE_MIN_EQPWR                 (input 8)
//   event 7 "Purs Break Lo Duck" ATR -4.66 dB, attack / release 383 ms DWN_LINEAR                               (input 8)
//   event 2 "Pursuit Breaker Pitch" ATR -999 cents, event 11 "Purs Break Pitch Sml" ATR -629 cents: attack / release
//     483 ms DWN_LINEAR (input 8), on pitch master channels: see InstallPitch
// Volume master channels they reach (sub-channel outputs summed in dB; MixMasterChannels clamps to [-100 dB, 0]):
//   eMM_PLAYERCAR @Engine  = Player Engine sub (Pursuit Breaker) + Engine <- Player Engine Sub (Uves) + Car Pos
//   eMM_PLAYERCAR @Skids   = Car Pos + Tires sub (Uves) + Purs Break Lo Duck
//   eMM_TRAFFIC   @Engine  = Grp_eMM_TRAFFIC (Pursuit Breaker, Uves)   (AI and cop car engines: the same two events)
//   eMM_MUSIC     @In Game = Uves                                       (input 8 only filters music: music.cpp's low-pass)
// The player car's "Car Pos" 3D control (INPUTID 0x810200C0): 2-D distance object -> camera, min 4 m / max 60 m, curve 4,
// silent past 60 m; the listener is the camera, so it matters only while MW's pursuit-start camera is away from the car.
// (2026-10-31 research paired each event name with the next record's values, so "Uves" was read as +4.66 dB: that is
// event 4 "UVES boost", on the MW siren only.)
//
// U2 adaptations: U2 has one volume slider per bus, so each stands in for one MW master channel: Engine Volume
// (AudioSettings +0x14) = @Engine, Tire Volume (+0x18) = @Skids, Sound Effects Volume (+0x10) = eMM_TRAFFIC @Engine,
// Game Music Volume (+0xC) = @In Game (U2 rebuilds its buses from them every frame, 0x4714A0 / 0x45C0D0); the mod's own
// MW sounds use the ini MusicVolume x Master Volume (+0x0), which stays untouched. MW's presets and the channels' other
// controls are not modelled. Input 1 is a pulse (one Uves cycle per MMiscSound(1)): MW's reset of SFX_Common input 1
// wasn't found. Not applied: input 8's filter event (music low-pass is music.cpp's), "Purs Breaker Boost" +6.00 (car wind / skid reverb:
// no U2 slider) and "UVES for Spot Cop stream" -16.66 (the mod's own stinger).
#include "mwmix.h"
#include "mw_mixshape.h"
#include "game.h"
#include "bgtest.h"
#include "carpool.h"
#include <string.h>
#include <windows.h>
#include <math.h>

void Log(const char* fmt, ...);

namespace mwmix {

// NFSMixShape::GetQ15FromHundredthsdB
int Q15FromHundredthsDb(int ndB) {
    if (ndB == 0) return 0x7FFF;
    const int shift = ndB / -0x25A;
    const int rem = -(ndB % 0x25A);
    if (shift > 31 || rem < 0 || rem > 0x259) return 0;
    int r = kDbToQ15[0x259 - rem] >> shift;
    return r < 0x32 ? 0 : r;
}

// NFSMixShape::GetdBFromQ15
int HundredthsDbFromQ15(int q15) {
    if (q15 <= 0) return -10000;
    int n = 0;
    if ((q15 & 0x4000) == 0) {
        bool found = false;
        do {
            ++n;
            if (((0x4000 >> n) & q15) != 0) { found = true; break; }
        } while (n != 0x10);
        if (!found) return -10000;
    }
    int rem = q15 - (0x4000 >> n);
    int db = (n + 1) * -0x25A;
    static const int fillin[12] = {0x0, 0x1, 0x3, 0x7, 0xF, 0x1F, 0x3F, 0x7F, 0x0FF, 0x1FF, 0x3FF, 0x7FF};
    if (n > 4) rem = (rem << (n - 5)) | fillin[n - 5];
    else rem >>= (5 - n);
    if (rem < 0) rem = 0;
    if (rem > 511) rem = 511;
    db += kQ15ToDb[rem];
    return db < -0x2710 ? -10000 : db;
}

// NFSMixShape::GetCurveOutput(SHAPE_DWN_ONE_MIN_EQPWR, ratio, false)
int ShapeDownOneMinEqPwr(int q15Ratio) {
    if (q15Ratio < 0) q15Ratio = 0;
    if (q15Ratio > 0x7FFF) q15Ratio = 0x7FFF;
    const int index = 0x1FF - (q15Ratio >> 6);
    const int out = 0x7FFF - kCos[index];
    const int diff = kCos[index] - kCos[index + 1];
    const int rem = ((q15Ratio & 0x1F) << 9) | 0x3FF;
    return out + ((diff * rem) >> 15);
}

namespace {

// NFSMixShape::GetCurveOutput (Q15 out) for the curves MAPOUTPUT's events and the cop siren's controls use
int Curve(int table, int x) {
    switch (table) {
    case 4: return ShapeDownOneMinEqPwr(x);            // SHAPE_DWN_ONE_MIN_EQPWR
    case 5: return ShapeDownOneMinEqPwr(0x7FFF - x);   // SHAPE_UP_ONE_MIN_EQPWR
    case 6: { const int o = ShapeDownOneMinEqPwr(x); return (o * o) >> 15; }   // SHAPE_DWN_ONE_MIN_EQPWR_SQ
    case 8: return 0x7FFF - x;                         // SHAPE_DWN_LINEAR
    case 9: return x;                                  // SHAPE_UP_LINEAR = DWN_LINEAR(0x7FFF - x)
    default: return 0;
    }
}

enum { ENV_AR = 0, ENV_ASR = 1, ENV_ATR = 2 };
// stMixEvtParams + stEvtMixCtlUniqueData (NFSMixerDefines.hpp)
struct Event {
    const char* name; int env; int swing; unsigned p0, p1, p2; int input;
    float ms = 0, msReset = 0; int reset = 0, resetLevel = -10000, output = 0, qoutput = 0x7FFF;
};
const Event kUves{"Uves", ENV_ASR, -2155, 0x8005, 0x00A7, 0x8023, 1};
const Event kPursuitBreaker{"Pursuit Breaker", ENV_ATR, -2511, 0x401D, 0, 0x401D, 8};
const Event kLoDuck{"Purs Break Lo Duck", ENV_ATR, -466, 0x8017, 0, 0x8017, 8};
// The cop siren's (eMM_COPCAR @Siren volume / pitch, see SirenMix): main state events 4 and 2
const Event kUvesBoost{"UVES boost", ENV_ASR, 466, 0x9005, 0x00B3, 0x9029, 1};
const Event kPbPitch{"Pursuit Breaker Pitch", ENV_ATR, -999, 0x801D, 0, 0x801D, 8};
const Event kPbPitchSml{"Purs Break Pitch Sml", ENV_ATR, -629, 0x801D, 0, 0x801D, 8};   // main state event 11
Event g_uves = kUves, g_pb = kPursuitBreaker, g_loDuck = kLoDuck, g_uvesBoost = kUvesBoost, g_pbPitch = kPbPitch, g_pbPitchSml = kPbPitchSml;
int g_input[16];   // the two objects' mixer inputs (0 / 0x7FFF): [1] SFX_Common, [8] SFXCTL_MasterVol

float Stage(unsigned p) { return float(p & 0xFFF) * 16.66667f; }
int StageCurve(unsigned p) { return int((p >> 12) & 0xF); }
int StageOut(const Event& e, unsigned p, int ndt) {
    return e.swing < 0 ? Curve(StageCurve(p), ndt) : 0x7FFF - Curve(StageCurve(p), ndt);
}

// NFSMixMap::UpdateASREvent
void UpdateAsr(Event& e) {
    const float t0 = Stage(e.p0), t1 = Stage(e.p1), t2 = Stage(e.p2);
    if (e.ms < t0) {
        e.qoutput = StageOut(e, e.p0, int(e.ms * 32767.0f / t0));
    } else if (e.ms - t0 > t1) {
        if (e.ms - (t0 + t1) < t2) e.qoutput = StageOut(e, e.p2, int(32767.0f - (e.ms - (t0 + t1)) * 32767.0f / t2));
        else { e.ms = 0.0f; e.qoutput = 0x7FFF; }
    } else e.qoutput = 0;
    e.output = int((32767.0f - float(e.qoutput)) / 32767.0f * float(e.swing));
}

// NFSMixMap::UpdateATREvent (the trigger compared with 0 and, in one branch, with 1, as MW does; MasterVol writes 0x7FFF)
void UpdateAtr(Event& e, int trig) {
    const float t0 = Stage(e.p0), t2 = Stage(e.p2);
    if (e.ms < t0) {
        if (trig == 0) { e.reset = 1; e.resetLevel = e.output; e.ms = t0; return; }
        e.qoutput = StageOut(e, e.p0, int(e.ms * 32767.0f / t0));
    } else if (trig == 0) {
        if (e.msReset == 0.0f) e.msReset = e.ms;
        if (e.ms - e.msReset > t2) { e.reset = 0; e.resetLevel = 0; e.ms = 0.0f; e.msReset = 0.0f; e.qoutput = 0x7FFF; return; }
        e.qoutput = StageOut(e, e.p2, int(32767.0f - (e.ms - e.msReset) * 32767.0f / t2));
    } else {
        if (trig == 1 && e.msReset != 0.0f) {
            e.reset = 1; e.ms = 0.0f; e.resetLevel = e.output; e.qoutput = 0x7FFF; e.msReset = 0.0f; return;
        }
        e.reset = 0; e.resetLevel = 0; e.msReset = 0.0f; e.ms = t0; e.qoutput = 0;
    }
    const float ratio = (32767.0f - float(e.qoutput)) / 32767.0f;
    if (e.reset) {
        if (trig == 0) { e.output = int(ratio * float(e.resetLevel)); return; }
        e.output = int(ratio * float(e.swing - e.resetLevel)) + e.resetLevel;
        return;
    }
    e.output = int(ratio * float(e.swing));
}

// NFSMixMap::UpdateEvtMixCtls (these events have no scale ratios: count 0 in nUScaleCntSwing)
void UpdateEvent(Event& e, float msDelta) {
    const int trig = g_input[e.input];
    if (e.ms == 0.0f && trig == 0) { e.output = 0; e.qoutput = 0x7FFF; e.reset = 0; e.resetLevel = -10000; return; }
    e.ms += msDelta;
    if (e.env == ENV_ASR) UpdateAsr(e);
    else if (e.env == ENV_ATR) UpdateAtr(e, trig);
}

// Update3DMixCtls for "Car Pos" at distance d (m): GetAzimShapeOutput with the same curve and limits in every
// quadrant reduces to the curve itself; dBRolloff = GetdBFromQ15(q15Rolloff).
int CarPosHundredthsDb(float d) {
    if (d > 60.0f) return -10000;
    const float x = (fminf(fmaxf(d, 4.0f), 60.0f) - 4.0f) / (60.0f - 4.0f);
    return HundredthsDbFromQ15(ShapeDownOneMinEqPwr(int(x * 32767.0f)));
}

// MixMasterChannels: the channel's dB sum clamped to [-10000, 0], to Q15
float Gain(int hundredthsDb) {
    if (hundredthsDb > 0) hundredthsDb = 0;
    if (hundredthsDb < -10000) hundredthsDb = -10000;
    return Q15FromHundredthsDb(hundredthsDb) / 32767.0f;
}

constexpr DWORD kSliders[4] = {game::kMasterVolume + 0xC, game::kMasterVolume + 0x10,    // Game Music, Sound Effects
                               game::kMasterVolume + 0x14, game::kMasterVolume + 0x18};  // Engine, Tire
float g_saved[4] = {1, 1, 1, 1};
bool g_applied = false, g_shot = false;
float g_camToCar = 0.0f;
double g_logAt = 0;
int g_lastInput8 = 0;

// ---- eMM_COPCAR (MAPOUTPUT state 4; CSTATEMGR_CopCar's four states are its four instances) for CARSFX_Siren ----
// st3DStateParams of the default camera state (cam 0; MW's other camera states aren't modelled): distance type 1 =
// input 0 (2-D distance to the player car), azimuth type 0 = input 3 (camera azimuth); quadrant min / max (m) Q0..Q3
// and the curve / doppler word (curves per quadrant in the top nibbles, speed of sound in the low 16 bits).
struct Quads { int min[4], max[4]; int curves; };
const Quads kCopCarPos{{2, 2, 2, 2}, {65, 65, 45, 65}, 0x44440154};          // 3D 0 "Cop Car Pos"          (0x81040070)
const Quads kCopCarPosWide{{8, 8, 8, 8}, {160, 110, 180, 110}, 0x6466014D};  // 3D 1 "Cop Car Pos Wide"     (0x82040070)
const Quads kCopCarPosVNarrow{{4, 4, 4, 4}, {25, 25, 25, 25}, 0x66660154};   // 3D 2 "Cop Car Pos v Narrow" (0x81040070)

// NFSMixShape::GetAzimShapeOutput (etable2 is never read, as in MW)
int AzimShape(int table, int d0, int d1, int mix) {
    const int q0 = Curve(table, d0);
    const int q1 = mix != 0 ? Curve(table, d1) : 0x7FFF;
    const int a = mix << 1;
    return ((q0 * (0x7FFF - a)) >> 15) + ((q1 * a) >> 15);
}

// NFSMixMap::Update3DMixCtls: q15Rolloff of one control (0 past both quadrant limits)
int Rolloff(const Quads& p, float dist, int azim) {
    const int nt = p.curves;
    int table, i0, i1, mix;
    switch ((unsigned(azim) >> 14) & 3) {
    case 0: table = (nt >> 28) & 0xF; i0 = 0; i1 = 1; mix = azim; break;
    case 1: table = (nt >> 16) & 0xF; i0 = 1; i1 = 2; mix = azim - 0x4000; break;
    case 2: table = (nt >> 24) & 0xF; i0 = 2; i1 = 3; mix = azim - 0x8000; break;
    default: table = (nt >> 20) & 0xF; i0 = 3; i1 = 0; mix = azim - 0xC000; break;
    }
    const float mn0 = float(p.min[i0]), mx0 = float(p.max[i0]), mn1 = float(p.min[i1]), mx1 = float(p.max[i1]);
    if (dist > mx0 && dist > mx1) return 0;
    const float f0 = (fminf(fmaxf(dist, mn0), mx0) - mn0) / (mx0 - mn0);
    const float f1 = (fminf(fmaxf(dist, mn1), mx1) - mn1) / (mx1 - mn1);
    return AzimShape(table, int(f0 * 32767.0f), int(f1 * 32767.0f), mix);
}

// NFSMixMap::ProcessMixMap's mix control: curve output -> CmpdBOut (offset / ratio from nUScaleCntSwing as
// NFSMixMapState sets them; scaleby = the scale ratios' product, 0x7FFF with none)
int MixCtlDb(int curveQ15, int swingWord, int scaleby) {
    int offset = 0, ntmp;
    if ((swingWord & 0x8000) == 0) { offset = swingWord & 0x7FFF; ntmp = -offset; }
    else ntmp = int(unsigned(swingWord) | 0xFFFF0000u);
    const int ratio = 0x7FFF - Q15FromHundredthsDb(ntmp);
    const int nout = HundredthsDbFromQ15(0x7FFF - (((0x7FFF - curveQ15) * ratio) >> 15)) + offset;
    return (scaleby * nout) >> 15;
}

// NFSMixShape::GetCentsFromPitchMult
int CentsFromPitchMult(float ratio) {
    if (ratio > 1.0f) return int(float(HundredthsDbFromQ15(int(32767.0f / ratio))) * -1.9931569f);
    return int(float(HundredthsDbFromQ15(int(ratio * 32767.0f))) * 1.9931569f);
}

}  // namespace

// MW eMM_COPCAR for the four cop car states (MAPOUTPUT.mxb, tools/mixmap.py; TECHNICAL_REFERENCE §7.7):
//   @Siren volume (master 8, MixData -7.00 dB, SFXOBJ 0x40040110 = CARSFX_Siren, preset VOL = 3D 1 roll-off + 0):
//     "Cop Car Pos Wide" roll-off + "SFX" (state sub 4) + "Cop Group Siren Ducker" (main sub 4) + "UVES boost" (main
//     event 4) + "Cop Car Siren Expand" (mix ctl 0) + "IG Comp Smler" (music event 4) + "Skids Side mag" (player car
//     mix ctl 21); MixMasterChannels clamps to [-100 dB, 0].
//   "Cop Car Siren Expand" (0x95040002, swing +12.66): UP_ONE_MIN_EQPWR of "Cop Car Pos v Narrow"'s roll-off.
//   "Cop Group Siren Ducker" (main sub 4, +5.00 / -9.99): every instance's "Siren Prox Ducker" (0x98040000, -3.33,
//     DWN_LINEAR of "Cop Car Pos"'s roll-off, scaled by CARSFX_Siren's input 5: 0x7FFF while enabled).
//   @Siren pitch (master 9, preset PITCH = 3D 1 doppler + 0): doppler + "Pursuit Breaker Pitch" (main event 2);
//     cents over +24.00 held there, under -48.00 -> 0; DMX_PITCH = GetIntPitchMultFromCents, PITCH_OFFS = that - 0x1000.
//   Doppler (Update3DMixCtls, camera state < 3): c = 333 m/s (the control's low word), ratio c / (c + v), v = input 13;
//     a sign change of v (input 15 bit 31) skips the new value that update; DopplerCents += (cents - DopplerCents) x 0.2.
// U2 adaptations: "SFX" (MW's SFX slider, sound states, speech duckers) is the mod's SirenVolume x U2 master volume;
// "IG Comp Smler" (MW's interactive music trigger) and "Skids Side mag" (the player's skid SFX) have no U2 source and
// read 0. The azimuth (input 3) also goes to the voice as PAN (siren.cpp: MW's two-speaker stereo table).
void SirenMix(SirenVoice v[4]) {
    int group = 0;
    for (int i = 0; i < 4; ++i) {
        const int r = v[i].attached ? Rolloff(kCopCarPos, v[i].distCar, v[i].azimCam) : 0;   // detached: input 15 bit 0 clear
        const int scaleby = ((v[i].sirenOn ? 0x7FFF : 0) * 0x7FFF) >> 15;
        group += MixCtlDb(Curve(8, r), 0x0001FEB3, scaleby);
    }
    if (group > 500) group = 500;
    if (group < -999) group = -999;
    for (int i = 0; i < 4; ++i) {
        SirenVoice& s = v[i];
        if (!s.attached) { s.dopplerCents = 0; s.db = -10000; s.gain = 0; s.pitch = 1; s.vol = 0; s.pitchOffs = 0; continue; }
        const int wideDb = HundredthsDbFromQ15(Rolloff(kCopCarPosWide, s.distCar, s.azimCam));
        const int expand = MixCtlDb(Curve(5, Rolloff(kCopCarPosVNarrow, s.distCar, s.azimCam)), 0x000004F2, 0x7FFF);
        int db = wideDb + (-700 + group + g_uvesBoost.output + expand);
        if (db < -10000) db = -10000;
        if (db > 0) db = 0;
        s.db = db;
        s.vol = Q15FromHundredthsDb(db);
        s.gain = s.vol / 32767.0f;
        float fcents = 0.0f;
        if (!s.velFlip) {
            float divisor = 333.0f + s.velCar;
            if (divisor <= 0.0f) divisor = 333.0f;
            fcents = float(CentsFromPitchMult(333.0f / divisor));
        }
        s.dopplerCents += int((fcents - float(s.dopplerCents)) * 0.2f);
        int cents = s.dopplerCents + g_pbPitch.output;
        if (cents > 0x960) cents = 0x960;
        if (cents < -0x12C0) cents = 0;
        int offs = int(powf(2.0f, float(cents) / 1200.0f) * 4096.0f) - 0x1000;   // GetPitchMultFromCents' tables = 2^(c/1200)
        if (offs < -0x4000) offs = -0x4000;
        if (offs > 0x4000) offs = 0x4000;
        s.pitchOffs = offs;
        s.pitch = float(0x1000 + offs) / 4096.0f;
    }
}

// ---- NF14: Speedbreaker pitch on U2's own sounds --------------------------------------------------------------------
// MW: each sound class writes GetDMixOutput(n, DMX_PITCH) (= 4096 x 2^(cents / 1200)) into its Csis pitch member and
// commits it. Master pitch channels the two events reach (tools/mixmap.py, trigger 60000008), by SFXOBJ:
//   -999 cents: CARSFX_Nitrous, eMM_COPCAR engines, CARSFX_Siren (SirenMix), CARSFX_TrafficEngine / TrafficHorn /
//               TrafficSkids, SFXObj_WorldObject, helicopter, truck sounds, collision @Crash / @Smackable
//   -629 cents: CARSFX_Skids (player, racers, cops), collision @Scrape, @Drive By
//   none:       the player's and the racers' engines (their pitch channels have no input 8 event)
// The collision and drive-by channels have no effect in MW: cSampleWarpper::Update (PC 0x4CAC10) sends the sample's own
// pitch again every frame, without the mixer's.
// U2 runs the same Csis / AEMS library and its classes have the same members. 0x45E290 (thiscall(3D position, kind, n),
// float) is its doppler multiplier, read where MW reads DMX_PITCH:
//   0x4611C7 CARSFX_AIEngine (0x4610F0: (16000 + offset) x m - 16000, MW CARSFX_AEMSEngine's formula), police only
//   0x462340 CARSFX_TrafficEngine (0x462240), 0x46256F CARSFX_TrafficHorn (0x462550), 0x462DE8 / 0x462EC5 SFXObj_Plane
// Classes that write a fixed pitch are scaled at their commit (Csis::Class::SetMemberData 0x735580, thiscall(&data)):
//   0x460FD0 CARSFX_Skids: data +0x20 / +0x24 / +0x28 (4096 from creation; the three pitches of FX_SKID's programs)
//   0x46325B SFXObj_Train, 0x4638E2 SFXObj_Fountain: data +8
// U2 adaptations: the events run in this module (U2's mixer has no pitch channels), as a multiplier beside U2's doppler
// instead of a sum in cents (the same product). Not portable this way: U2's FX_NITROUS has no pitch member and its
// FX_Scrape program doesn't read the one it has; U2 has no traffic skids. CARSFX_Stereo (cars' music) has no MW class.
enum { P_COP, P_RACER, P_TRAFFIC, P_HORN, P_PLANE, P_SKIDS, P_TRAIN, P_FOUNTAIN, P_COUNT };
unsigned g_pitchHits[P_COUNT];
float PitchMult(const Event& e) { return e.output ? powf(2.0f, float(e.output) / 1200.0f) : 1.0f; }

using PitchFn = float(__thiscall*)(void*, int, int);
using CommitFn = int(__thiscall*)(void*, int*);
constexpr DWORD kPitchFn = 0x45E290, kCommitFn = 0x735580;

template <int P> float __fastcall PitchHook(void* pos, void*, int kind, int n) {
    ++g_pitchHits[P];
    return reinterpret_cast<PitchFn>(kPitchFn)(pos, kind, n) * PitchMult(g_pbPitch);
}
// CARSFX_AIEngine: its engine object (+0x9C) -> car slot (+0x74); racers keep their pitch, as in MW
float __cdecl AiEnginePitch(void* pos, int kind, int n, const BYTE* sfx) {
    const float m = reinterpret_cast<PitchFn>(kPitchFn)(pos, kind, n);
    const BYTE* owner = *reinterpret_cast<const BYTE* const*>(sfx + 0x9C);
    const BYTE* slot = owner ? *reinterpret_cast<const BYTE* const*>(owner + 0x74) : nullptr;
    const bool cop = slot && carpool::IsPoliceSlotId(slot[1]);
    ++g_pitchHits[cop ? P_COP : P_RACER];
    return cop ? m * PitchMult(g_pbPitch) : m;
}
__declspec(naked) void AiEnginePitchHook() {   // ecx = position, esi = the CARSFX_AIEngine, two stack arguments
    __asm {
        push esi
        push dword ptr [esp + 0Ch]
        push dword ptr [esp + 0Ch]
        push ecx
        call AiEnginePitch
        add esp, 10h
        ret 8
    }
}
int CommitScaled(void* inst, int* data, int first, int count, float m) {
    int saved[3];
    for (int i = 0; i < count; ++i) { saved[i] = data[first + i]; data[first + i] = int(float(saved[i]) * m); }
    const int r = reinterpret_cast<CommitFn>(kCommitFn)(inst, data);
    for (int i = 0; i < count; ++i) data[first + i] = saved[i];   // the object keeps U2's value (skids never rewrite theirs)
    return r;
}
template <int P> int __fastcall WorldCommitHook(void* inst, void*, int* data) {
    ++g_pitchHits[P];
    return CommitScaled(inst, data, 2, 1, PitchMult(g_pbPitch));
}
int __fastcall SkidCommitHook(void* inst, void*, int* data) {
    ++g_pitchHits[P_SKIDS];
    return CommitScaled(inst, data, 8, 3, PitchMult(g_pbPitchSml));
}

bool InstallPitch(bool (*patchCall)(DWORD, void*, DWORD*)) {
    const struct { DWORD site, target; void* fn; } hooks[] = {
        {0x4611C7, kPitchFn, reinterpret_cast<void*>(&AiEnginePitchHook)},
        {0x462340, kPitchFn, reinterpret_cast<void*>(&PitchHook<P_TRAFFIC>)},
        {0x46256F, kPitchFn, reinterpret_cast<void*>(&PitchHook<P_HORN>)},
        {0x462DE8, kPitchFn, reinterpret_cast<void*>(&PitchHook<P_PLANE>)},
        {0x462EC5, kPitchFn, reinterpret_cast<void*>(&PitchHook<P_PLANE>)},
        {0x460FD0, kCommitFn, reinterpret_cast<void*>(&SkidCommitHook)},
        {0x46325B, kCommitFn, reinterpret_cast<void*>(&WorldCommitHook<P_TRAIN>)},
        {0x4638E2, kCommitFn, reinterpret_cast<void*>(&WorldCommitHook<P_FOUNTAIN>)},
    };
    for (const auto& h : hooks)
        if (*reinterpret_cast<const BYTE*>(h.site) != 0xE8 || h.site + 5 + *reinterpret_cast<const DWORD*>(h.site + 1) != h.target) {
            Log("NF14 pitch: unexpected code at 0x%06X, U2's sounds keep their pitch in the Speedbreaker", h.site);
            return false;
        }
    bool ok = true;
    DWORD old;
    for (const auto& h : hooks) ok &= patchCall(h.site, h.fn, &old);
    Log("NF14 pitch: MW's Speedbreaker pitch on U2's cop engines, traffic, horns, skids and world objects%s", ok ? "" : ": hooks FAILED");
    return ok;
}

namespace {
void LogPitch() {   // every 0.25 s while an event runs
    static double at = 0;
    if (!g_pbPitch.output && !g_pbPitchSml.output) { memset(g_pitchHits, 0, sizeof g_pitchHits); return; }
    const double now = GetTickCount() / 1000.0;
    if (now < at) return;
    at = now + 0.25;
    Log("NF14 pitch: x%.3f / x%.3f (small); updates: cop engines %u, racers (unchanged) %u, traffic %u, horns %u, skids %u, plane %u, train %u, fountain %u",
        PitchMult(g_pbPitch), PitchMult(g_pbPitchSml), g_pitchHits[P_COP], g_pitchHits[P_RACER], g_pitchHits[P_TRAFFIC],
        g_pitchHits[P_HORN], g_pitchHits[P_SKIDS], g_pitchHits[P_PLANE], g_pitchHits[P_TRAIN], g_pitchHits[P_FOUNTAIN]);
    memset(g_pitchHits, 0, sizeof g_pitchHits);
}
}  // namespace

void TriggerUves() { g_input[1] = 0x7FFF; }

// NF16: the player's own U2 Sound Effects Volume (the saved value while the events scale U2's slider)
float PlayerSfxVolume() {
    const float v = g_applied ? g_saved[1] : game::Read<float>(kSliders[1]);
    return v > 0 ? (v < 1 ? v : 1.0f) : 0.0f;
}   // SFX_Common::MsgPlayMiscSound(1): SetDMIX_Input(1, 0x7FFF)

void SetShot(bool shot, float camToCar) { g_shot = shot; g_camToCar = camToCar; }

void Restore() {
    if (!g_applied) return;
    for (int i = 0; i < 4; ++i) *reinterpret_cast<float*>(kSliders[i]) = g_saved[i];
    g_applied = false;
    Log("NF3/NF14 mix: U2 Game Music / SFX / Engine / Tire Volume restored (%.2f / %.2f / %.2f / %.2f)",
        g_saved[0], g_saved[1], g_saved[2], g_saved[3]);
}

void Reset() {
    Restore();
    g_uves = kUves; g_pb = kPursuitBreaker; g_loDuck = kLoDuck; g_uvesBoost = kUvesBoost; g_pbPitch = kPbPitch; g_pbPitchSml = kPbPitchSml;
    for (int& v : g_input) v = 0;
    g_shot = false;
    g_lastInput8 = 0;
}

void Update(bool inWorld, bool pursuitBreaker, float realDt, bool paused) {
    if (!inWorld) { if (g_applied || g_input[1] || g_uves.ms > 0 || g_pb.ms > 0 || g_loDuck.ms > 0 || g_uvesBoost.ms > 0 || g_pbPitch.ms > 0) Reset(); return; }
    // U2 adaptation (review 2026-11-11): U2's volume sliders are the player's saved audio settings, and U2's pause menu
    // shows and saves them; MW's mixer channels are separate from its options. In a pause (Speedbreaker stays on
    // through it, speedbreaker::Tick) the sliders hold the player's own values and the envelopes stand still, as MW's
    // time manager does in a pause; on resume the sliders are read again (g_applied false), so a change made in the
    // menu is kept. The pursuit-start camera's own hold (pursuitcam g_froze) isn't a pause here: Uves runs through it.
    if (paused) {
        if (g_applied) { Restore(); Log("NF3/NF14 mix: game paused, U2's sliders hold the player's values"); }
        return;
    }
    {   // -dbuves (hidden tests only): the pursuit-start camera's mixer trigger once, 20 s into the world (the hidden
        // start spot gives the camera no unit, so no shot)
        static const bool test = bgtest::On() && strstr(GetCommandLineA(), "-dbuves");
        static float inWorldFor = 0.0f;
        inWorldFor += realDt;
        if (test && inWorldFor >= 20.0f && inWorldFor - realDt < 20.0f) { Log("DBUVES: TriggerUves (test)"); TriggerUves(); }
    }
    g_input[8] = pursuitBreaker ? 0x7FFF : 0;   // SFXCTL_MasterVol::UpdateParams: SND_PURSUITBREAKER -> input 8
    if (g_input[8] != g_lastInput8) {
        Log("NF14 mix: mixer input 8 (SND_PURSUITBREAKER) %s", g_input[8] ? "on" : "off");
        g_lastInput8 = g_input[8];
    }
    const float msDelta = realDt * 1000.0f;   // ProcessMixMap: m_msDeltaTime = dt x 1000
    UpdateEvent(g_uves, msDelta);
    UpdateEvent(g_pb, msDelta);
    UpdateEvent(g_loDuck, msDelta);
    UpdateEvent(g_uvesBoost, msDelta);   // (the cop siren's: SirenMix)
    UpdateEvent(g_pbPitch, msDelta);
    UpdateEvent(g_pbPitchSml, msDelta);
    LogPitch();
    g_input[1] = 0;   // (a pulse: see the header)
    const int carPos = g_shot ? CarPosHundredthsDb(g_camToCar) : 0;
    const int db[4] = {
        g_uves.output,                               // eMM_MUSIC @In Game
        g_pb.output + g_uves.output,                 // eMM_TRAFFIC @Engine
        g_pb.output + g_uves.output + carPos,        // eMM_PLAYERCAR @Engine
        g_loDuck.output + g_uves.output + carPos};   // eMM_PLAYERCAR @Skids
    if (!db[0] && !db[1] && !db[2] && !db[3]) { Restore(); return; }
    if (!g_applied) {
        for (int i = 0; i < 4; ++i) g_saved[i] = game::Read<float>(kSliders[i]);
        g_applied = true;
        g_logAt = 0;
    }
    float gain[4];
    for (int i = 0; i < 4; ++i) {
        gain[i] = Gain(db[i]);
        *reinterpret_cast<float*>(kSliders[i]) = g_saved[i] * gain[i];
    }
    const double now = GetTickCount() / 1000.0;
    if (now >= g_logAt) {
        g_logAt = now + 0.25;
        Log("NF3/NF14 mix: Uves %.2f dB, Pursuit Breaker %.2f dB, Lo Duck %.2f dB, Car Pos %.2f dB%s -> gain music %.3f sfx %.3f engine %.3f tire %.3f",
            g_uves.output / 100.0f, g_pb.output / 100.0f, g_loDuck.output / 100.0f, carPos / 100.0f,
            g_shot ? " (camera shot)" : "", gain[0], gain[1], gain[2], gain[3]);
    }
}

}  // namespace mwmix
