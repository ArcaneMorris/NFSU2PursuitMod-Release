// NF14: MW's Speedbreaker. Sources: MW PC speed.exe (QuickGame::OnManageTime 0x6F4D10, the HUD feed 0x6F13F0 ->
// SpeedBreakerMeter 0x5685C0/0x568460, key table 0x8F6E84) and the MW decompilation's LocalPlayer.cpp for the player
// side (same constants as PC: Tweak_GameBreakerRechargeTime 25, RechargeSpeed 100 mph, drain 0.1 / real second,
// minimum speed 30 mph, initial charge 1).
//
// Handling while it runs (SuspensionRacer::OnTaskSimulate / DoWheelForces / steering, mGameBreaker): -2 g extra
// downforce, aero drag x (1 - 0.75), front tyres x (1 + 0.75 |steer input|), steering to 60 deg x input; drift recharge
// (DoDrifting); sound: SFX_Common misc sounds 3 / 4 = Csis FX_UVES(2) / FX_UVES(1) (FX_Misc_MB.abk) and the music
// low-pass sweep (SFXObj_PFEATrax::UpdatePursuitBreaker); the start moment stream purs_break_start_fx
// (SFXObj_MomentStrm::ReceivePursuitBreaker).
// Not ported (HANDOVER NF14): the screen treatment (VisualTreatment radial blur), MW's mixer inputs (DMIX 8), MW's
// steering-drag reduction (no matching U2 tyre term found). U2's
// own audio keeps its speed.
#include <windows.h>
#include "speedbreaker.h"
#include "rbprops.h"
#include "cue.h"
#include "introaudio.h"
#include "music.h"
#include "arrest.h"
#include <vector>
#include <stdio.h>
#include "game.h"
#include "mwchassis.h"
#include "pursuit.h"
#include "bgtest.h"
#include "config.h"
#include "overlay.h"
#include <windows.h>
#include <math.h>
#include <string.h>

void Log(const char* fmt, ...);
extern Config g_cfg;

namespace speedbreaker {
namespace {

// A down transition while the game has focus (as pursuit.cpp's KeyPressed: a press made in another window never counts)
bool KeyPressedSb(int vk) {
    static bool wasDown = false, wasFocused = false;
    HWND hwnd = game::Read<HWND>(game::kGameHwnd);
    bool focus = hwnd && GetForegroundWindow() == hwnd;
    bool down = (GetAsyncKeyState(vk) & 0x8000) != 0;
    bool pressed = focus && wasFocused && down && !wasDown;
    wasDown = down; wasFocused = focus;
    return pressed;
}

constexpr DWORD kU2SimSpeed = 0x7A5730;   // float 1.0, read only by 0x601A65: sim dt = [0x7A5730] x real dt
constexpr float kMps2Mph = 2.2369363f;

float g_charge = 1.0f;     // LocalPlayer ctor: mGameBreakerCharge(1.0f)
bool g_in = false;         // mInGameBreaker
bool g_wasIn = false;      // QuickGame +0x25 (OnManageTime: ramping back out of the Speedbreaker)
float g_speed = 1.0f;      // SimSystem mSpeed
DWORD g_last = 0;
bool g_written = false;

void SetU2Speed(float s) {
    float* p = reinterpret_cast<float*>(kU2SimSpeed);
    if (*p == s) return;
    DWORD old;
    if (!VirtualProtect(p, 4, PAGE_READWRITE, &old)) return;
    *p = s;
    VirtualProtect(p, 4, old, &old);
    g_written = s != 1.0f;
}

// ---- sound: MW SFX_Common::MsgPlayMiscSound 3 -> Csis::FX_UVES(2, ...), 4 -> FX_UVES(1, ...) (introaudio::LoadUves:
// FX_Misc_MB.abk samples 4 / 3); MW deletes the previous one before making a new one.
// Start stream: ReceivePursuitBreaker(start) sends MGamePlayMoment purs_break_start_fx (aud_moment_strm 0x14D32C41:
// stream 0x01 = bit 0, param 0x00040000 = bit 18 -> NISAudio.big, 17.4 s) when the music type isn't interactive, else
// purs_break_start_music (no vault entry: MW's default record, stream 0, selects nothing); on end it stops the stream
// channel if one of the two is the current moment. U2 adaptations: interactive music = the mod's MW pursuit music
// playing (music::Playing); MW's IsWorldDataStreaming(0) gate is not checked; owned waveOut handles at the mod's music
// volume x U2 Master Volume (cue.h).
OwnedCue g_cueStart, g_cueEnd, g_startStream;   // FX_UVES(2), FX_UVES(1), purs_break_start_fx
float g_cueVolume = 1.0f;

void PlayCue(OwnedCue& c, const char* name) {
    if (c.Play(g_cueVolume)) Log("NF14 sound: %s started (%u samples)", name, unsigned(c.pcm.size()));
}

// ---- music low-pass (SFXObj_PFEATrax::UpdatePursuitBreaker, cPathLine "PATH5: Pursuit breaker sound filter fader"):
// on: 65535 -> 630 Hz in 1000 ms, then 1800 Hz in 1000 ms (held); off: current -> 65535 Hz in 1000 ms. Applied to the
// mod's MW music (music::SetLowPass); U2's own licensed music isn't reachable.
int g_filterPhase = 0;   // 0 none, 1 entering, 2 leaving
float g_filterFrom = 65535.0f, g_filterHz = 65535.0f, g_filterT = 0.0f;

// MW's fader: cPathLine::Update 0x4B0120 with curve 5 = table curve 3 (0x4E42A0 / table 0x8F1550) = sin^2 of the progress
float Curve(float t) { const float s = sinf(t * 1.5707963f); return s * s; }

void UpdateFilter(float realDt) {
    if (!g_filterPhase) return;
    g_filterT += realDt * 1000.0f;
    if (g_filterPhase == 1)
        g_filterHz = g_filterT < 1000.0f ? 65535.0f + (630.0f - 65535.0f) * Curve(g_filterT / 1000.0f)
                   : g_filterT < 2000.0f ? 630.0f + (1800.0f - 630.0f) * Curve((g_filterT - 1000.0f) / 1000.0f) : 1800.0f;
    else if (g_filterT < 1000.0f) g_filterHz = g_filterFrom + (65535.0f - g_filterFrom) * Curve(g_filterT / 1000.0f);
    else { g_filterHz = 65535.0f; g_filterPhase = 0; }
    music::SetLowPass(g_filterHz);
}

// LocalPlayer::SetGameBreaker: MW posts EPursuitBreaker(on); the sound (MPursuitBreaker) answers it
void Set(bool on, const char* why) {
    if (on == g_in) return;
    g_in = on;
    Log("NF14 speedbreaker %s (%s), charge %.2f", on ? "on" : "off", why, g_charge);
    if (on) {
        if (!music::Playing()) PlayCue(g_startStream, "purs_break_start_fx");
        else Log("NF14 sound: MW pursuit music playing: purs_break_start_music (no vault entry, nothing in MW)");
        PlayCue(g_cueStart, "FX_UVES(2)");
        g_filterPhase = 1; g_filterT = 0;
    } else {
        if (g_startStream.Playing()) { g_startStream.Stop(); Log("NF14 sound: purs_break_start_fx stopped (Speedbreaker off)"); }
        PlayCue(g_cueEnd, "FX_UVES(1)");
        g_filterPhase = 2; g_filterT = 0; g_filterFrom = g_filterHz;
    }
}

float PlayerMph() {
    void* car = game::PlayerCar();
    game::Vec3 v;
    if (!car || !game::BodyVelocity(car, &v)) return 0.0f;
    return game::Len(v) * kMps2Mph;   // MW IVehicle::GetSpeedometer (U2 adaptation: body speed)
}

// LocalPlayer::CanDoGameBreaker: single player, a vehicle, no NIS, speedometer >= 30 mph, not animating / staging /
// loading (U2 adaptation: the caller's `nis` stands in for INIS::Exists and the vehicle's animating state)
bool CanDo(bool nis, float mph) {
    // -sbforce (hidden runs only, FORCED): no 30 mph condition, for checks of other features while it runs
    static const bool force = bgtest::On() && strstr(GetCommandLineA(), "-sbforce");
    return game::PlayerCar() && !nis && (mph >= 30.0f || force);
}

// QuickGame::OnManageTime (0x6F4D10): 0.25 while the Speedbreaker runs, reached at 2 / real second; back to 1 at
// 0.5 / real second; during an NIS ([0x9885C8]) at once 1. (Not ported: MW's debug override [0x901B1C], the
// camera's own time [[0x919690]+0xCC] - U2's cameras have no slow motion - and mode [0x988E04] == 1.)
float ManageTime(float realDt, float simSpeed, bool nis) {
    float target, delta;
    if (nis) { target = 1.0f; delta = 0.0f; g_wasIn = false; }
    else if (g_in) { delta = 2.0f; g_wasIn = true; target = 0.25f; }
    else if (g_wasIn && simSpeed < 1.0f) { delta = 0.5f; target = 1.0f; }
    else { target = 1.0f; delta = 0.0f; g_wasIn = false; }
    if (simSpeed == target) return simSpeed;
    if (delta <= 0.0f) return target;
    float step = delta * realDt;
    return simSpeed < target ? fminf(simSpeed + step, target) : fmaxf(simSpeed - step, target);
}

// ---- drift recharge: SuspensionRacer::DoDrifting. Angles in revolutions (MW DEG2ANGLE = deg / 360). MW's signs are
// rightward-positive (left-handed, x right), so U2's left-positive yaw and steering are negated. U2 adaptations: steer
// input = navigator steering (+0x1E0) / 45 deg (U2's wheel limit 0x78449C; the raw pad value wasn't traced), yaw rate
// from the heading change per sim step, gas / handbrake from the navigator (+0x20C / +0x210).
enum { D_OUT, D_ENTER, D_IN, D_EXIT };
int g_driftState = D_OUT;
float g_driftValue = 0.0f;
struct SteerSample { double t; float v; };
std::vector<SteerSample> g_steerHist;   // mSteering.InputAverage: STEERING_INPUT_WINDOW 0.55 s
float g_lastHeading = 0.0f;
bool g_haveHeading = false;

void DoDrifting(float simDt) {
    void* car = game::PlayerCar();
    BYTE* rb = car ? game::RigidBody(car) : nullptr;
    BYTE* nav = car ? game::ReadAt<BYTE*>(car, 0x30) : nullptr;
    if (!rb || !nav || simDt <= 0.0f) return;
    const float* f = reinterpret_cast<const float*>(rb + game::kRbMatrix);   // forward row
    const float* v = reinterpret_cast<const float*>(rb + game::kRbVelocity);
    float fl = sqrtf(f[0] * f[0] + f[1] * f[1]);
    if (fl < 1e-3f) return;
    const float fx = f[0] / fl, fy = f[1] / fl, rx = fy, ry = -fx;   // right = forward x up (z up)
    const float localFwd = v[0] * fx + v[1] * fy, localRight = v[0] * rx + v[1] * ry;
    const float speed = sqrtf(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
    // Chassis::ComputeState: slip = Atan2a(local x, local z), 0 below 1 m/s forward
    const float slip = localFwd < 1.0f ? 0.0f : atan2f(localRight, localFwd) / 6.2831855f;
    const float heading = atan2f(fy, fx);
    float yawRate = 0.0f;   // state.local_angular_vel.y, rightward positive
    if (g_haveHeading) {
        float dh = heading - g_lastHeading;
        if (dh > 3.14159265f) dh -= 6.2831855f;
        if (dh < -3.14159265f) dh += 6.2831855f;
        yawRate = -dh / simDt;
    }
    g_lastHeading = heading; g_haveHeading = true;
    const float steerInput = -fmaxf(-1.0f, fminf(1.0f, game::ReadAt<short>(nav, 0x1E0) / (0.7853982f * 10430.378f)));
    const float gas = fmaxf(0.0f, fminf(1.0f, game::ReadAt<float>(nav, 0x20C)));
    const float ebrake = game::ReadAt<float>(nav, 0x210);
    const double now = game::SimSeconds();
    g_steerHist.push_back({now, steerInput});
    while (!g_steerHist.empty() && g_steerHist.front().t < now - 0.55) g_steerHist.erase(g_steerHist.begin());
    float avgSteer = 0.0f;
    for (auto& h : g_steerHist) avgSteer += h.v;
    avgSteer /= float(g_steerHist.size());

    const float kMinDrift = 30.0f / kMps2Mph, kSlip = 12.0f / 360.0f;   // Tweak_MinDriftSpeedMPH, Tweak_DriftSlipAngle
    // (flags & 1 = IS_STAGING and STYLE_DRAG reset the drift: no staging in U2's free roam)
    float change = (g_driftState == D_IN || g_driftState == D_ENTER) ? 8.0f : -2.0f;
    g_driftValue += change * simDt;
    if (g_driftValue <= 0.0f) { g_driftState = D_OUT; g_driftValue = 0.0f; }
    else if (g_driftValue >= 1.0f) { g_driftState = D_IN; g_driftValue = 1.0f; }
    if (g_driftState > D_ENTER) {
        if (yawRate * slip < 0.0f && fabsf(slip) <= 0.25f && speed > kMinDrift && avgSteer * slip <= 0.0f && fabsf(slip) > kSlip)
            g_driftState = D_IN;
        else if (gas * steerInput * slip > kSlip && speed > kMinDrift) g_driftState = D_IN;
        else if (gas * fabsf(slip) > kSlip) g_driftState = D_ENTER;
        else g_driftState = D_EXIT;
    } else if (speed > 30.0f / kMps2Mph && (ebrake > 0.5f || fabsf(slip) > kSlip)) {   // Tweak_DriftEnterSpeed
        g_driftState = D_ENTER;
    }
    if (g_driftValue <= 0.0f) return;
    // charge while not in the Speedbreaker: > 35 mph and |yaw| > 30 deg, 0.5 / s x drift value
    if (!g_in && speed > 35.0f / kMps2Mph && fabsf(slip * 6.2831855f) > 30.0f * 0.017453f) {
        float before = g_charge;
        g_charge = fminf(fmaxf(g_charge + simDt * 0.5f * g_driftValue, 0.0f), 1.0f);   // ChargeGameBreaker clamps 0..1
        static double logged = 0;
        if (g_charge > before && now - logged > 2.0) {
            logged = now;
            Log("NF14 drift recharge: slip %.0f deg, drift %.2f, charge %.2f", slip * 360.0f, g_driftValue, g_charge);
        }
    }
}

// ---- physics. mGameBreaker = 1 while in the Speedbreaker (MW sets it to 0 then 1 each step, so its ramp-out branch
// never runs). Values changed for U2's tyre pass are restored after it.
BYTE* g_tyreWheels = nullptr;
float g_savedLoad[2];
unsigned short g_savedWheelAngle;
int g_tyreCalls = 0, g_aeroCalls = 0;

bool PlayerBodyIs(const BYTE* body) {
    void* car = game::PlayerCar();
    return car && body && game::RigidBody(car) == body;
}

}  // namespace

// ---- collision mass. MW's EPursuitBreaker ctor 0x641670 gives the player IRBVehicle::SetCollisionMass(body mass x
// [0x901AEC] = Tweak_GameBreakerCollisionMass 2) while the Speedbreaker is on; RBVehicle::ModifyCollision(RigidBody)
// (PC 0x69AE30) then uses that mass, and the inertia scaled the same, for every collision with another body (not the
// world), without changing the car's driving. U2 adaptation: U2's collision has no per-contact copy of the mass, so
// the player's rigid body (mass +0x164, inverse +0x168, inverse inertia +0x170 / +0x1B0, momenta +0x70 / +0x80) is
// scaled for U2's pair solver only (0x5AF0E0; this: sides +0xC / +0x10, side type +0x11 with 0 = car, its Car at
// +0x130, inverse mass = vt+0x5C) and restored after it; both momentum scalings leave the velocity as it was.
// U2 shrinks the impulse a light car takes (its car side, vt 0x7A2470, vt+0x50 0x5A0B00: linear and angular x
// mass / 1.85 t [0x7A1884] below that mass), which the doubled mass would lift: the player's momentum change is put
// back on U2's factor for its own mass, so MW's doubling comes on top of U2's rule (logs/2026-11-30-bg-sb-mass).
namespace {
constexpr float kCollisionMass = 2.0f;
constexpr DWORD kU2CarSideVtable = 0x7A2470;
// 0x5A0B00's factor on a car's impulse
float U2LightCarFactor(float invMass) {
    const float floorInv = 1.0f / *reinterpret_cast<const float*>(0x7A1884);   // 1.85
    return invMass > floorInv ? floorInv / invMass : 1.0f;
}
unsigned long g_origPairSolve = 0;
struct ScaledBody { BYTE* rb; float mass, invMass, tensor[32], momentum[3], angular[3], factor; };

void ScaleMomenta(BYTE* rb, float f) {
    float* p = reinterpret_cast<float*>(rb + game::kRbMomentum);
    float* l = reinterpret_cast<float*>(rb + game::kRbAngMomentum);
    for (int k = 0; k < 3; ++k) { p[k] *= f; l[k] *= f; }
}

float MomentumChange(const BYTE* rb, const float* before) {
    const float* p = reinterpret_cast<const float*>(rb + game::kRbMomentum);
    const float d[3] = {p[0] - before[0], p[1] - before[1], p[2] - before[2]};
    return sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
}
}  // namespace

float CollisionMassScale() { return g_in ? kCollisionMass : 1.0f; }
unsigned long* PairSolveOriginal() { return &g_origPairSolve; }

void __fastcall PairSolveHook(unsigned char* pair) {
    ScaledBody s{};
    BYTE* rb = nullptr;       // the player's body, when the player is in this pair
    BYTE* otherRb = nullptr;  // the other side's body, when it is a car (log)
    float before[3] = {}, otherBefore[3] = {}, otherInv = 0.0f;
    int otherType = -1;
    __try {
        void* car = game::PlayerCar();
        BYTE* side[2] = {*reinterpret_cast<BYTE**>(pair + 0xC), *reinterpret_cast<BYTE**>(pair + 0x10)};
        for (int i = 0; car && i < 2; ++i) {
            if (side[i][0x11] != 0 || *reinterpret_cast<void**>(side[i] + 0x130) != car) continue;
            BYTE* o = side[1 - i];
            typedef float(__thiscall * InvMassFn)(void*);
            otherInv = (*reinterpret_cast<InvMassFn**>(o))[0x5C / 4](o);
            otherType = o[0x11];
            rb = game::RigidBody(car);
            if (otherType == 0) otherRb = game::RigidBody(*reinterpret_cast<void**>(o + 0x130));
            if (rb) memcpy(before, rb + game::kRbMomentum, sizeof before);
            if (otherRb) memcpy(otherBefore, otherRb + game::kRbMomentum, sizeof otherBefore);
            if (rb && g_in && otherInv > 0.0f) {   // an immovable other side = MW's world: no collision mass
                s.mass = *reinterpret_cast<float*>(rb + 0x164);
                s.invMass = *reinterpret_cast<float*>(rb + game::kRbInvMass);
                memcpy(s.tensor, rb + 0x170, 64);
                memcpy(s.tensor + 16, rb + 0x1B0, 64);
                memcpy(s.momentum, rb + game::kRbMomentum, sizeof s.momentum);
                memcpy(s.angular, rb + game::kRbAngMomentum, sizeof s.angular);
                s.factor = *reinterpret_cast<const DWORD*>(side[i]) == kU2CarSideVtable
                               ? U2LightCarFactor(s.invMass) / U2LightCarFactor(s.invMass / kCollisionMass) : 1.0f;
                s.rb = rb;
                *reinterpret_cast<float*>(rb + 0x164) = s.mass * kCollisionMass;
                *reinterpret_cast<float*>(rb + game::kRbInvMass) = s.invMass / kCollisionMass;
                for (int k = 0; k < 16; ++k) {
                    reinterpret_cast<float*>(rb + 0x170)[k] = s.tensor[k] / kCollisionMass;
                    reinterpret_cast<float*>(rb + 0x1B0)[k] = s.tensor[16 + k] / kCollisionMass;
                }
                ScaleMomenta(rb, kCollisionMass);
            }
            break;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) { if (!s.rb) rb = nullptr; }
    reinterpret_cast<void(__fastcall*)(unsigned char*)>(g_origPairSolve)(pair);
    if (!rb) return;
    __try {
        if (s.rb) {
            *reinterpret_cast<float*>(s.rb + 0x164) = s.mass;
            *reinterpret_cast<float*>(s.rb + game::kRbInvMass) = s.invMass;
            memcpy(s.rb + 0x170, s.tensor, 64);
            memcpy(s.rb + 0x1B0, s.tensor + 16, 64);
            ScaleMomenta(s.rb, 1.0f / kCollisionMass);
            float* p = reinterpret_cast<float*>(s.rb + game::kRbMomentum);
            float* l = reinterpret_cast<float*>(s.rb + game::kRbAngMomentum);
            for (int k = 0; k < 3; ++k) {
                p[k] = s.momentum[k] + (p[k] - s.momentum[k]) * s.factor;
                l[k] = s.angular[k] + (l[k] - s.angular[k]) * s.factor;
            }
        }
        // evidence: the momentum each car took from this solve (U2 alone: player / other = the player's factor over
        // the other's, 0.67 against a car of 1.85 t or more; with MW's mass half that)
        const float dp = MomentumChange(rb, before);
        const float dpo = otherRb ? MomentumChange(otherRb, otherBefore) : 0.0f;
        static int logs[2] = {};
        int& n = logs[s.rb ? 1 : 0];
        if (otherRb && n < 30 && dp > 0.3f) {
            ++n;
            const float* p = reinterpret_cast<const float*>(rb + game::kRbMomentum);
            const float* v = reinterpret_cast<const float*>(rb + game::kRbVelocity);
            Log("NF14 collision: player mass x%.0f (mass %.3f, inverse %.3f, momentum %.2f, speed %.2f), other type %d inverse %.3f, "
                "momentum change player %.3f other %.3f (ratio %.2f, U2 factor %.2f)", s.rb ? kCollisionMass : 1.0f,
                *reinterpret_cast<const float*>(rb + 0x164), *reinterpret_cast<const float*>(rb + game::kRbInvMass),
                sqrtf(p[0] * p[0] + p[1] * p[1] + p[2] * p[2]), sqrtf(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]), otherType, otherInv,
                dp, dpo, dpo > 0.01f ? dp / dpo : -1.0f, s.rb ? s.factor : 1.0f);
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
}

bool Init(const char* mwDir, float volume) {
    g_cueVolume = fmaxf(0.0f, fminf(1.0f, volume));
    uint32_t sStart = 0, sEnd = 0, offset = 0;
    bool ok = introaudio::LoadUves(mwDir, 2, g_cueStart.pcm, g_cueStart.rate, &sStart) &&
              introaudio::LoadUves(mwDir, 1, g_cueEnd.pcm, g_cueEnd.rate, &sEnd);
    Log("NF14 sound: FX_UVES start BNK%u (%u samples), end BNK%u (%u samples), %s", sStart, unsigned(g_cueStart.pcm.size()),
        sEnd, unsigned(g_cueEnd.pcm.size()), ok ? "decoded" : "decode failed");
    g_startStream.channels = 2;
    if (introaudio::LoadMoment(mwDir, 0, 18, g_startStream.pcm, g_startStream.rate, &offset))
        Log("NF14 sound: purs_break_start_fx offset %08X decoded, %u frames at %d Hz", offset,
            unsigned(g_startStream.pcm.size() / 2), g_startStream.rate);
    else ok = false;
    return ok;
}

// U2's tyre pass 0x5A38E0 (wheel system: +0x14 rigid body, +0x50.. wheel loads, +0x130 front wheel angle). The loads
// set both each tyre's force and its grip limit there, so x boost on the front two = MW's ScaleTractionBoost x
// SetLateralBoost (DoWheelForces: over_boost = 1 + 0.75 |steer input|). Steering: MW lerps to steer input x 60 deg
// (Tweak_GameBreakerMaxSteer) after the visual angle, so the wheel angle is changed for the pass only.
static bool SteerInput(float* out, float* rawOut, bool* humanOut, short* navOut) {
        BYTE* nav = game::ReadAt<BYTE*>(game::PlayerCar(), 0x30);
        if (!nav) return false;
        const short navSteer = game::ReadAt<short>(nav, 0x1E0);
        // MW takes state.steer_input raw (PInput: right - left, no smoothing; "this change is instant"). U2's wheel angle
        // +0x1E0 is that input after its own filter 0x41DFC0 (reduced with speed), so with a human driver (navigator +0x2F8,
        // tested at 0x41E33D) the input is +0x2C8 (-1..1, input handlers 0x8F / 0x90 at 0x407750). U2 adaptation: the sign
        // comes from U2's wheel angle.
        const float navInput = fmaxf(-1.0f, fminf(1.0f, navSteer / (0.7853982f * 10430.378f)));   // left positive
        const bool human = game::ReadAt<char>(nav, 0x2F8) != 0;
        const float raw = game::ReadAt<float>(nav, 0x2C8);
        // never below U2's own value: a driver that writes the angle directly (hidden runs) leaves +0x2C8 at 0
        *out = !human ? navInput : copysignf(fmaxf(fminf(fabsf(raw), 1.0f), fabsf(navInput)), navInput);
        *rawOut = raw; *humanOut = human; *navOut = navSteer;
        return true;
}
void BeforeTyres(unsigned char* wheels) {
    g_tyreWheels = nullptr;
    if (!g_in) return;
    __try {
        if (!PlayerBodyIs(*reinterpret_cast<BYTE**>(wheels + 0x14))) return;
        float input = 0.0f, raw = 0.0f;
        bool human = false;
        short navSteer = 0;
        if (!SteerInput(&input, &raw, &human, &navSteer)) return;
        float* load = reinterpret_cast<float*>(wheels + 0x50);
        const float boost = 1.0f + fabsf(input) * 0.75f;
        g_savedLoad[0] = load[0]; g_savedLoad[1] = load[1];
        load[0] *= boost; load[1] *= boost;
        unsigned short* angle = reinterpret_cast<unsigned short*>(wheels + 0x130);
        g_savedWheelAngle = *angle;
        *angle = static_cast<unsigned short>(short(input * 60.0f * 0.017453292f * 10430.378f));
        static int steerLogs = 0;   // evidence that U2's wheel angle follows the navigator's sign and scale
        if (steerLogs < 3 && abs(navSteer) > 1000) {
            ++steerLogs;
            Log("NF14 steer: %s, raw %.2f, navigator %d, U2 wheel angle %d -> %d, front load %.0f -> %.0f", human ? "human" : "test driver",
                raw, navSteer, short(g_savedWheelAngle), short(*angle), g_savedLoad[0], load[0]);
        }
        g_tyreWheels = wheels;
        ++g_tyreCalls;
    } __except (EXCEPTION_EXECUTE_HANDLER) { g_tyreWheels = nullptr; }
}

// After the pass: restore, then MW's extra downforce, up x (-2 x mass x 9.81), into the body's force sum (+0x110, where
// 0x59BB00 adds forces; MW mRB->ResolveForce).
void AfterTyres(unsigned char* wheels) {
    if (!g_tyreWheels || g_tyreWheels != wheels) return;
    g_tyreWheels = nullptr;
    __try {
        float* load = reinterpret_cast<float*>(wheels + 0x50);
        load[0] = g_savedLoad[0]; load[1] = g_savedLoad[1];
        *reinterpret_cast<unsigned short*>(wheels + 0x130) = g_savedWheelAngle;
        BYTE* rb = *reinterpret_cast<BYTE**>(wheels + 0x14);
        const float invMass = game::ReadAt<float>(rb, game::kRbInvMass);
        if (invMass <= 0.0f) return;
        const float* up = reinterpret_cast<const float*>(rb + game::kRbMatrix + 0x20);
        float* force = reinterpret_cast<float*>(rb + 0x110);
        const float df = -2.0f * (1.0f / invMass) * 9.81f;   // Tweak_GameBreakerExtraGs
        for (int k = 0; k < 3; ++k) force[k] += up[k] * df;
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
}

// U2's aerodynamics 0x59E620 (thiscall; [this+4] rigid body; drag = -(... x [this+0x34] ...) x |v| x v, then the front /
// rear downforce): MW DoAerodynamics(drag_pct = 1 - 0.75 x mGameBreaker) scales only the drag, so the drag coefficient
// [this+0x34] is scaled for the call.
unsigned long g_origAero = 0;
unsigned long* AeroOriginal() { return &g_origAero; }

// U2's simulators (Car::SetSimMode 0x5F46A0): a human player runs mode 1, PhysMov 0x5B5CC0 (0x5F6DCE -> 0x5F4400 returns 1), whose
// wheels are separate objects; 0x5A38E0 is the tyre pass of mode 3 MeloMvr 0x5B6D00 only and 0x5AB540 of mode 5 NISMvr 0x5B6FC0 only.
// Live15: 0 tyre passes on 0x5A38E0 with 197 aero calls per second (from PhysMov's 0x5B0520), so this handling never applied in play.
// U2 adaptations of the same MW code to PhysMov's layout:
// - steering: 0x59DEF0 (thiscall, mover+0x24 object, vt+4, called by 0x5ABBF0 with the navigator's angle +0x1E0, units 65536 = 360 deg).
// - tyres: 0x5ABDF0 (fastcall mover: +0x20 body, +0x38/+0x3C front Wheels; Wheel+0x164 = load set by 0x59D160 just before, read by
//   0x5A8280 for both force and grip limit), so x boost on the front two for the pass; downforce into the force sum after it.
static unsigned long g_origPhysSteer = 0, g_origPhysWheels = 0;
static int g_physWheelCalls = 0;
unsigned long* PhysSteerOriginal() { return &g_origPhysSteer; }
unsigned long* PhysWheelsOriginal() { return &g_origPhysWheels; }
static int g_physSteerCalls = 0, g_physSteerAngle = 0;
void __fastcall PhysSteerHook(unsigned char* self, void*, unsigned angle) {
    ++g_physSteerCalls;
    g_physSteerAngle = short(angle);
    __try {
        BYTE* car = g_in ? static_cast<BYTE*>(game::PlayerCar()) : nullptr;
        BYTE* mover = car ? game::ReadAt<BYTE*>(car, game::kCarPhysics) : nullptr;
        if (mover && game::ReadAt<int>(car, game::kCarSimMode) == 1 && *reinterpret_cast<BYTE**>(mover + 0x24) == self) {
            float input = 0.0f, raw = 0.0f;
            bool human = false;
            short navSteer = 0;
            if (SteerInput(&input, &raw, &human, &navSteer)) {
                const short was = short(angle);
                angle = static_cast<unsigned short>(short(input * 60.0f * 0.017453292f * 10430.378f));
                static int steerLogs = 0;
                if (steerLogs < 3 && abs(navSteer) > 1000) {
                    ++steerLogs;
                    Log("NF14 steer: %s, raw %.2f, navigator %d, PhysMov angle %d -> %d", human ? "human" : "test driver", raw, navSteer, was, short(angle));
                }
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
    reinterpret_cast<void(__thiscall*)(unsigned char*, unsigned)>(g_origPhysSteer)(self, angle);
}
// NF6: MW SuspensionRacer::TuneWheelParams, a blown tyre (DamageRacer, rbprops): SetEBrake(0), SetBrake(1.0),
// ScaleTractionBoost(0.3) on that tyre. U2 adaptation in the same pass: the load (force and grip limit, as above) x 0.3;
// brake: U2's brake pass 0x5A4D80 writes wheel +0x178 = 2 x bias x brake input (front 1 - bias, rear bias; bias =
// [[mover +0x54] +0x27C], input [[mover +4] +0x214]) and the e-brake +0x17C; so +0x178 = that at input 1, +0x17C = 0
// (its low-speed rear branch, speed x constant, isn't used here).
// NF14 steering drag: MW SuspensionRacer::OnTaskSimulate steerdrag_reduction = Lerp(Tweak_SteerDragReduction 0.15, 1.0,
// mGameBreaker) -> Tire::UpdateLoaded: above 1 m/s forward, longitudinal force -= sin(slip angle) x lateral force x it /
// GRIP_SCALE. U2's PhysMov wheel finish 0x59D600 (called only by this pass, 0x5ABDF0's last loop) has the same term
// after its friction circle: |forward velocity| > 1 -> +0x124 -= sin(slip angle) x +0x128 x [0x7844F0] = 0.15 (fmul at
// 0x59D884; U2's lateral force has no GRIP_SCALE). The fmul is pointed at g_steerDrag (dllmain): 0.15, and 1.0 for the
// player's pass while the Speedbreaker is on (user 2026-12-13: only the Speedbreaker's extra, U2's base 0.15 already is MW's).
float g_steerDrag = 0.15f;
float* SteerDragAddr() { return &g_steerDrag; }
static int g_steerDragPasses = 0;
void __fastcall PhysWheelsHook(unsigned char* self) {
    float* load[4] = {};
    float saved[4] = {};
    bool sb = false;
    __try {
        if (PlayerBodyIs(*reinterpret_cast<BYTE**>(self + 0x20))) {
            if (g_in) { g_steerDrag = 1.0f; ++g_steerDragPasses; }
            float boost[4] = {1, 1, 1, 1};
            if (g_in) {
                float input = 0.0f, raw = 0.0f;
                bool human = false;
                short navSteer = 0;
                if (SteerInput(&input, &raw, &human, &navSteer)) {
                    boost[0] = boost[1] = 1.0f + fabsf(input) * 0.75f;
                    sb = true;
                    ++g_physWheelCalls;
                    static int loadLogs = 0;
                    if (loadLogs < 3 && fabsf(input) > 0.1f) {
                        ++loadLogs;
                        Log("NF14 tyres: input %.2f, front load x %.2f", input, boost[0]);
                    }
                }
            }
            BYTE* brakes = *reinterpret_cast<BYTE**>(self + 0x54);
            const float bias = brakes ? *reinterpret_cast<const float*>(brakes + 0x27C) : 0.5f;
            for (int i = 0; i < 4; ++i) {
                BYTE* w = *reinterpret_cast<BYTE**>(self + 0x38 + 4 * i);
                if (!w) continue;
                const float scale = boost[i] * rbprops::TyreTraction(i);
                if (rbprops::TyreBlown(i)) {
                    float* brake = reinterpret_cast<float*>(w + 0x178);
                    const float full = 2.0f * (i < 2 ? 1.0f - bias : bias);
                    static int blownLogs = 0;
                    if (blownLogs < 4) { ++blownLogs; Log("NF6 spikes: blown tyre %d in the wheel pass: brake %.2f -> %.2f (bias %.2f), e-brake %.2f -> 0, load x 0.3", i, *brake, full, bias, *reinterpret_cast<float*>(w + 0x17C)); }
                    *brake = full;
                    *reinterpret_cast<float*>(w + 0x17C) = 0.0f;
                }
                if (scale != 1.0f) {
                    load[i] = reinterpret_cast<float*>(w + 0x164);
                    saved[i] = *load[i];
                    *load[i] *= scale;
                }
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) { for (auto& l : load) l = nullptr; sb = false; }
    reinterpret_cast<void(__fastcall*)(unsigned char*)>(g_origPhysWheels)(self);
    g_steerDrag = 0.15f;
    __try {
        for (int i = 0; i < 4; ++i) if (load[i]) *load[i] = saved[i];
        if (!sb) return;
        BYTE* rb = *reinterpret_cast<BYTE**>(self + 0x20);
        const float invMass = game::ReadAt<float>(rb, game::kRbInvMass);
        if (invMass > 0.0f) {
            const float* up = reinterpret_cast<const float*>(rb + game::kRbMatrix + 0x20);
            float* force = reinterpret_cast<float*>(rb + 0x110);
            const float df = -2.0f * (1.0f / invMass) * 9.81f;   // Tweak_GameBreakerExtraGs
            for (int k = 0; k < 3; ++k) force[k] += up[k] * df;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
}
// B69: the player car's downforce per m/s, for MW's GripTor (AIActionRace's planner, pursuit.cpp RacePotentialsNow).
// U2's 0x59E620 makes downforce linear in speed like MW's AerodynamicDownforce (v x 2 x AERO_COEFFICIENT x 1000): total
// (front + rear, the *out value) x the scale [this+0x30], x cos^2 of the velocity to the body's forward and x the body's
// +0x58 factor. Kept: the largest (downforce x inverse mass / |v|) seen above 15 m/s, m/s^2 per m/s (straight, on the
// ground); reset when the player's rigid body changes.
float g_dfPerMps = 0.0f;
const BYTE* g_dfBody = nullptr;
bool CopDragOn() { static const bool on = strstr(GetCommandLineA(), "-copdragon") != nullptr; return on; }   // test A/B: U2's drag kept on cops
void __fastcall AeroHook(int* self, void*, float* out) {
    float saved = 0.0f, local = 0.0f;
    bool scaled = false, player = false;
    // B91: a cop body runs MW's Chassis::DoAerodynamics (mwchassis.cpp: cops' DRAG_COEFFICIENT 0, AERO_COEFFICIENT
    // downforce) instead of U2's drag and downforce, with MW's tyres (-u2tyres = U2's own on both).
    if (mwchassis::On()) {
        const mwdrive::CopDrivetrain* d = nullptr;
        __try { d = pursuit::CopBodyDrivetrain(reinterpret_cast<BYTE*>(self[1])); } __except (EXCEPTION_EXECUTE_HANDLER) { d = nullptr; }
        if (d) {
            __try { mwchassis::Aerodynamics(reinterpret_cast<BYTE*>(self[1]), *d); } __except (EXCEPTION_EXECUTE_HANDLER) {}
            if (out) *out = 0.0f;
            return;
        }
    }
    __try {
        player = PlayerBodyIs(reinterpret_cast<BYTE*>(self[1]));
        if (g_in && player) {
            saved = *reinterpret_cast<float*>(&self[0xD]);
            *reinterpret_cast<float*>(&self[0xD]) = saved * 0.25f;
            scaled = true;
            ++g_aeroCalls;
        } else if (!player && !CopDragOn() && pursuit::IsCopBody(reinterpret_cast<BYTE*>(self[1]))) {
            // live29 (2026-11-15): MW's cop chassis (attributes.bin chassis/cops and chassis/copsuv) have DRAG_COEFFICIENT
            // 0: a MW cop has no aerodynamic drag (its speed is held by MAXIMUM_AI_SPEED and its planner). The cop types
            // kept the U2 template's drag, which [this+0x34] scales here: full-gas units topped out at ~170-185 km/h.
            // Downforce (the second half of 0x59E620) doesn't read +0x34.
            saved = *reinterpret_cast<float*>(&self[0xD]);
            *reinterpret_cast<float*>(&self[0xD]) = 0.0f;
            scaled = true;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) { scaled = false; player = false; }
    float* o = out ? out : &local;
    reinterpret_cast<void(__thiscall*)(int*, float*)>(g_origAero)(self, o);
    if (scaled) *reinterpret_cast<float*>(&self[0xD]) = saved;
    if (player) {
        __try {
            const BYTE* rb = reinterpret_cast<const BYTE*>(self[1]);
            if (rb != g_dfBody) { g_dfBody = rb; g_dfPerMps = 0.0f; }
            const float* v = reinterpret_cast<const float*>(rb + game::kRbVelocity);
            const float speed = sqrtf(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
            const float invMass = game::ReadAt<float>(rb, game::kRbInvMass);
            if (speed > 15.0f && invMass > 0.0f) {
                const float k = *o * *reinterpret_cast<const float*>(&self[0xC]) * invMass / speed;
                if (k > g_dfPerMps && k < 1.0f) g_dfPerMps = k;
            }
        } __except (EXCEPTION_EXECUTE_HANDLER) {}
    }
}
float PlayerDownforcePerMps() { return g_dfPerMps; }

float Charge() { return g_charge; }
bool Active() { return g_in; }

// U2's crash camera (gate 0x5F1EE0 asked by the body collision 0x59FB70 at 0x5A00E2 -> 0x6022E0(6) and by the collision
// handler 0x604740 at 0x604BA6; then slow motion 0x5EA280 and camera mover
// 0xF via 0x5F1FD0; mover 0x10 follows only from the state 6 that sets). MW keeps its roadblock crash camera out of the
// Speedbreaker (user, 2026-11-03: no crash camera while it runs). U2 adaptation: the gate answers no while it's on,
// clearing +0x644 / +0x648 the way its own no does.
static unsigned long g_crashCamOriginal = 0;
unsigned long* CrashCamOriginal() { return &g_crashCamOriginal; }
int __fastcall CrashCamGate(int carState) {
    if (g_in) {
        *reinterpret_cast<int*>(carState + 0x644) = -1;
        *reinterpret_cast<int*>(carState + 0x648) = -1;
        static int logs = 0;
        if (logs++ < 5) Log("NF14 crash camera skipped: Speedbreaker on");
        return 0;
    }
    return reinterpret_cast<int(__fastcall*)(int)>(g_crashCamOriginal)(carState);
}
float SimSpeed() { return g_speed; }

void Reset(bool full) {   // LocalPlayer::ResetGameBreaker
    g_charge = full ? 1.0f : 0.0f;
    Set(false, "reset");
}

void Restore() {
    g_in = g_wasIn = false;
    g_speed = 1.0f;
    if (g_written) SetU2Speed(1.0f);
}

void Tick(bool allowed, bool nis) {
    DWORD now = GetTickCount();
    float realDt = g_last ? (now - g_last) / 1000.0f : 0.0f;
    g_last = now;
    if (realDt > 0.1f) realDt = 0.1f;
    if (!allowed) {
        if (g_in || g_written) { Set(false, "not in a world"); Restore(); }
        return;
    }
    if (game::Read<int>(game::kGamePaused)) {   // MW: the HUD task and the time manager stand still in a pause
        for (OwnedCue* c : {&g_cueStart, &g_cueEnd, &g_startStream}) c->Tick(true);
        return;
    }
    const float mph = PlayerMph();

    // PInput GAMEACTION_GAMEBREAKER -> LocalPlayer::ToggleGameBreaker. -sbtest (hidden runs): pressed once 20 s after
    // the car first reaches 30 mph, and again 4 s after that (the toggle off).
    bool press = g_cfg.keySpeedbreaker && KeyPressedSb(g_cfg.keySpeedbreaker);
    static int testState = -1;
    static DWORD testAt = 0;
    if (testState < 0) testState = bgtest::On() && strstr(GetCommandLineA(), "-sbtest") ? 0 : 3;
    static double testSim = 0;
    static DWORD testReal = 0;
    const bool shots = strstr(GetCommandLineA(), "-shots") != nullptr;
    if (testState == 0 && mph >= 30.0f) {   // -sbat N: the first press N s after 30 mph instead of 20 (NF11 moment check)
        const char* at = strstr(GetCommandLineA(), "-sbat ");
        testState = 1; testAt = now + (at ? DWORD(atoi(at + 6)) * 1000 : 20000);
        if (shots) overlay::RequestShot("scripts\\shot_sb_full.bmp");
    }
    else if (testState == 1 && now >= testAt && mph >= 35.0f) {   // (a speed CanDoGameBreaker accepts)
        press = true; testState = 2; testAt = now + (strstr(GetCommandLineA(), "-sblong") ? 600000 : 8000); Log("NF14 test: toggle (on)");
    }
    else if (testState == 2 && now >= testAt - 2000 && !testReal) {   // 2 s in: measure the clocks for 1 s
        testReal = now; testSim = game::SimSeconds();
        if (shots) overlay::RequestShot("scripts\\shot_sb_on.bmp");
    } else if (testState == 2 && testReal && now >= testReal + 1000 && now < testAt) {
        Log("NF14 test: %.3f sim s in %.3f real s (speed %.2f)", game::SimSeconds() - testSim, (now - testReal) / 1000.0, g_speed);
        testReal = now + 100000;
    } else if (testState == 2 && now >= testAt) { press = true; testState = 3; Log("NF14 test: toggle (off)"); }
    // -sbinmoment (hidden runs): the key 1 s into a breaker's moment camera
    static DWORD momentSeen = 0;
    if (bgtest::On() && strstr(GetCommandLineA(), "-sbinmoment") && arrest::MomentActive()) {
        if (!momentSeen) momentSeen = now;
        else if (now - momentSeen > 1000 && momentSeen != 1) { press = true; momentSeen = 1; Log("NF14 test: key during the moment camera"); }
    }
    // User 2026-10-31 (deviation from MW, whose CanDoGameBreaker refuses during any NIS): the key during a breaker's moment
    // camera ends the camera and the Speedbreaker starts once it has let go of the car.
    static bool afterMoment = false;
    if (press && !g_in && arrest::MomentActive()) {
        arrest::MomentRequestEnd();
        afterMoment = true; press = false;
        Log("NF14 speedbreaker key during the moment camera: camera ended, Speedbreaker follows");
    }
    if (afterMoment && !arrest::MomentActive() && !nis) { afterMoment = false; press = !g_in; }
    if (press) {
        if (!CanDo(nis, mph) && !g_in) Log("NF14 speedbreaker refused (%.0f mph%s)", mph, nis ? ", cinematic" : "");
        else if (g_in) Set(false, "key");
        else if (g_charge > 0.0f) Set(true, "key");
        else Log("NF14 speedbreaker refused (no charge)");
    }

    // LocalPlayer::DoGameBreaker(dT, dT_real): drain by real time, recharge by simulation time above 100 mph
    const float simDt = realDt * g_speed;
    const bool testHold = testState == 2 && strstr(GetCommandLineA(), "-sblong");   // test: on at any speed, never empties
    if (!CanDo(nis, mph) && !testHold) Set(false, nis ? "cinematic" : "under 30 mph");
    else if (g_in && testHold) g_charge = 1.0f;
    else if (g_in) g_charge = fmaxf(g_charge - realDt * 0.1f, 0.0f);
    else if (mph > 100.0f) g_charge = fminf(g_charge + simDt / 25.0f, 1.0f);
    if (g_charge <= 0.0f) Set(false, "empty");
    DoDrifting(simDt);
    UpdateFilter(realDt);
    const HWND hwnd = game::Read<HWND>(game::kGameHwnd);
    const bool hold = hwnd && GetForegroundWindow() != hwnd && !bgtest::On();   // as the NF3 cue: held while not in front
    for (OwnedCue* c : {&g_cueStart, &g_cueEnd, &g_startStream}) c->Tick(hold);
    if (g_in) {
        static DWORD statAt = 0;
        if (now - statAt > 1000) {
            statAt = now;
            Log("NF14 physics: %d mode 3 tyre passes, %d mode 1 wheel passes (%d with steering drag 1.0), %d aero calls in the last second (player sim mode %d, steer calls %d, last angle in %d)", g_tyreCalls, g_physWheelCalls, g_steerDragPasses, g_aeroCalls, game::ReadAt<int>(game::PlayerCar(), game::kCarSimMode), g_physSteerCalls, g_physSteerAngle);
            g_physSteerCalls = 0;
            g_tyreCalls = g_physWheelCalls = g_aeroCalls = g_steerDragPasses = 0;
        }
    }

    float s = ManageTime(realDt, g_speed, nis);
    if (s != g_speed) {
        static float logged = 1.0f;
        if ((s == 0.25f || s == 1.0f) && s != logged) { Log("NF14 sim speed %.2f", s); logged = s; }
        g_speed = s;
    }
    SetU2Speed(g_speed);
}

}  // namespace speedbreaker
