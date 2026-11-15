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
// wasn't found. Not applied: input 8's pitch events ("Pursuit Breaker Pitch" -9.99, "Purs Break Pitch Sml" -6.29: U2 has
// no bus pitch), its filter event (music low-pass is music.cpp's), "Purs Breaker Boost" +6.00 (car wind / skid reverb:
// no U2 slider), "UVES boost" +4.66 (MW siren) and "UVES for Spot Cop stream" -16.66 (the mod's own stinger).
#include "mwmix.h"
#include "mw_mixshape.h"
#include "game.h"
#include "bgtest.h"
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

// NFSMixShape::GetCurveOutput (Q15 out) for the curves MAPOUTPUT's events use
int Curve(int table, int x) {
    switch (table) {
    case 4: return ShapeDownOneMinEqPwr(x);            // SHAPE_DWN_ONE_MIN_EQPWR
    case 5: return ShapeDownOneMinEqPwr(0x7FFF - x);   // SHAPE_UP_ONE_MIN_EQPWR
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
Event g_uves = kUves, g_pb = kPursuitBreaker, g_loDuck = kLoDuck;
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
    g_uves = kUves; g_pb = kPursuitBreaker; g_loDuck = kLoDuck;
    for (int& v : g_input) v = 0;
    g_shot = false;
    g_lastInput8 = 0;
}

void Update(bool inWorld, bool pursuitBreaker, float realDt, bool paused) {
    if (!inWorld) { if (g_applied || g_input[1] || g_uves.ms > 0 || g_pb.ms > 0 || g_loDuck.ms > 0) Reset(); return; }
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
