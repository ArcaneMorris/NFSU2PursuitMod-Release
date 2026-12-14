// B91: Most Wanted's racer physics on the U2 cop cars (user 2026-11-21: "A+, always go for the better options, not patch
// solutions"). Why: U2's tyre pass 0x5A38E0 makes the longitudinal force only from slip velocity with wheel spin as state,
// so a cop answers gas / brake ~10 frames late (hidden -stepprobe, STEPTYRE), while MW's tyre gives the wheel torque /
// radius at once while it grips; MW's speed controller 0x42A0B0 swings between gas and brake on the late car.
//
// 2026-11-23: MW's cop cars use SuspensionSimple, not SuspensionRacer (attributes.bin pvehicle BEHAVIOR_MECHANIC_SUSPENSION
// for all ten cop models; MWPursuitLog run 7: no SuspensionRacer wheel pass for the recorded cops). Default now:
// SuspensionSimple::Tire / OnTaskSimulate / DoDriveForces / DoSteering / DoWheelForces (PC 0x69F020, 0x690050, 0x6B2870,
// 0x69FC00, 0x69FB20, 0x6AC480; nfsmw SuspensionSimple.cpp) with EngineRacer and the aerodynamics below; the
// SuspensionRacer port stays behind -racersusp (A/B). Not ported for SuspensionSimple either: wall steer, DoSleep /
// DoJumpStabilizer, the landing angular-velocity halving, road surfaces (1).
// Ported (nfsmw Physics/Behaviors, checked against PC speed.exe where noted):
//  - SuspensionRacer::Tire (UpdateLoaded / UpdateFree / CheckForBrakeLock / CheckSign / GetPilotFactor /
//    ComputeLateralForce = PC 0x68E090 incl. its load-sensitivity tables 0x8F8A70 and the int multiplier [[0x8F8AA8]+8]),
//    WheelMomentOfInertia 10, RollingFriction 2, BrakingTorque 4, EBrakingTorque 10, TireForceEllipseRatio 1.5.
//  - SuspensionRacer::OnTaskSimulate's per-frame tyre set-up (BeginFrame with Chassis ComputeMaxSlip /
//    ComputeLateralGripScale / ComputeTractionScale, steer-drag reduction 0.15), DoDriveForces (centre / axle
//    differentials, cornering traction control), DoWheelForces' tyre part (DoSteering = DoAISteering + ComputeAckerman,
//    TuneWheelParams with YawFrictionBoost / CalcYawControlLimit / Burnout / DoDrifting, the lateral clamp
//    |xspeed / dT x 0.25 mass|, drive force along the ground), and Chassis::DoAerodynamics.
//  - EngineRacer::OnTaskSimulate (clutch, torque converter, induction, engine braking, auto shift with
//    Physics::Info::ShiftPoints, rev limiter, LimitFreeWheels / SetDifferentialAngularVelocity, Engine_SmoothRPM).
// U2 adaptations (named): U2's rigid body, collisions and suspension stay: each wheel's load is U2's (wheel system
// +0x50.., kN -> N) and so is the vertical support force the tyre pass adds; contact geometry from U2's wheel arms
// (+0x18 -> +0x10 + 0x30 i) and centre of gravity (+0x1F0); the controls come from the navigator the mod writes (gas
// +0x20C, brake +0x214, handbrake +0x210, steering +0x1E0 / 45 deg, reverse request +0x1E4 == 0); the step is U2's
// cop substep ([0x865154] / 2). NOS: EngineRacer::DoNos (P13, below), requested by the unit's AI (SetNosRequest). Not
// ported: ICheater catch-up torque (and its NOS discharge / recharge factors), perfect launch,
// staging, wall steer (MW collision listener), the landing angular-velocity halving, DoSleep / DoJumpStabilizer, road
// surfaces (grip factors 1), tyre heat (no use for AI). U2's effects fields are filled from MW's tyres (roll speed +0x20,
// slip +0x90 / +0x94, skid flag +0xB0) so U2's skid marks / smoke keep working.
#include "mwchassis.h"
#include "mw_copdrivetrain.h"
#include "game.h"
#include "config.h"
#include <windows.h>
#include <math.h>
#include <string.h>
#include <algorithm>
#include <map>
#include <vector>

void Log(const char* fmt, ...);
extern Config g_cfg;

namespace mwchassis {
namespace {

using mwdrive::CopDrivetrain;

// ---- MW helpers (UMath, ConversionUtil, Table, tGraph) ----------------------------------------------------------------
constexpr float kEps = 0.000001f;                       // SuspensionRacer EPSILON
constexpr float kTwoPi = 6.2831855f;
float Ramp(float a, float lo, float hi) { const float r = hi - lo; return r > 1e-6f ? std::max(0.0f, std::min((a - lo) / r, 1.0f)) : 0.0f; }
float Clamp(float a, float lo, float hi) { return std::max(lo, std::min(a, hi)); }
float Lerp(float a, float b, float t) { return a + (b - a) * t; }
float Limit(float a, float l) { if (a * l <= 0.0f) return a; return a > 0.0f ? std::min(a, l) : std::max(a, l); }
float FtLb2Nm(float x) { return x * 1.3558f; }
float Mph2Mps(float x) { return x * 0.44703001f; }
float Mps2Mph(float x) { return x * 2.23699f; }
float Rpm2Rps(float x) { return x / 9.5492958f; }
float Rps2Rpm(float x) { return x * 9.549296f; }
float Atan2a(float o, float a) { return atan2f(o, a) / kTwoPi; }   // VU0_Atan2: revolutions
float Sina(float a) { return sinf(a * kTwoPi); }
// Table (PC 0x6533B0): n points over [lo, hi], clamped, linear
float TableValue(const float* t, int n, float lo, float hi, float x) {
    const float f = (x - lo) * float(n - 1) / (hi - lo);
    if (f < 0.0f) return t[0];
    const int i = int(f);
    if (i >= n - 1) return t[n - 1];
    const float r = f - float(i);
    return t[i] + (t[i + 1] - t[i]) * r;
}
struct GraphPt { float x, y; };
float GraphValue(const GraphPt* p, int n, float x) {   // tGraph: piecewise linear, clamped at the ends
    if (x <= p[0].x) return p[0].y;
    for (int i = 0; i + 1 < n; ++i)
        if (x < p[i + 1].x) return p[i].y + (p[i + 1].y - p[i].y) * (x - p[i].x) / (p[i + 1].x - p[i].x);
    return p[n - 1].y;
}

// ---- Chassis tables ---------------------------------------------------------------------------------------------------
const float kTractionVsSpeed[10] = {0.909f, 1.045f, 1.09f, 1.09f, 1.09f, 1.09f, 1.09f, 1.045f, 1.0f, 1.0f};
const float kGripVsSpeed[10] = {0.833f, 0.958f, 1.008f, 1.0167f, 1.033f, 1.033f, 1.033f, 1.0167f, 1.0f, 1.0f};
// SuspensionRacer load-sensitivity tables (Table(data, 6, 0, 10)); PC copies at 0x8F89xx, array 0x8F8A70
const float kLoadSens[7][6] = {{0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f},      {0.0f, 1.2f, 2.3f, 3.0f, 3.0f, 2.8f},
                               {0.0f, 1.7f, 3.2f, 4.3f, 5.1f, 5.2f},      {0.0f, 1.8f, 3.5f, 4.9f, 5.8f, 6.1f},
                               {0.0f, 1.83f, 3.6f, 5.0f, 5.96f, 6.4f},    {0.0f, 1.86f, 3.7f, 5.1f, 6.13f, 6.7f},
                               {0.0f, 1.9f, 3.8f, 5.2f, 6.3f, 7.1f}};
const GraphPt kBurnoutFriction[6] = {{0.0f, 1.0f}, {5.0f, 0.8f}, {9.0f, 0.9f}, {12.6f, 0.833f}, {17.1f, 0.72f}, {25.0f, 0.65f}};
const GraphPt kDriftStabilizer[7] = {{0.0f, 0.0f}, {0.2617994f, 0.1f}, {0.52359879f, 0.45f}, {0.78539819f, 0.85f},
                                     {1.0471976f, 0.95f}, {1.5533431f, 1.15f}, {1.5707964f, 0.0f}};
const float kDriftRearFriction[10] = {1.1f, 0.95f, 0.87f, 0.77f, 0.67f, 0.6f, 0.51f, 0.43f, 0.37f, 0.34f};
const GraphPt kClutchPlay[5] = {{-10.0f, 1.0f}, {-7.5f, 0.96f}, {-3.5f, 0.925f}, {-0.3f, 0.875f}, {-0.05f, 0.0f}};

// PC ComputeLateralForce's DRM multiplier: [[0x8F8AA8] + 8] (int). The file holds -2 there (filled at run time by the
// protection); MWPursuitLog logs MW's live value. Until it is read in MW: 1.
int LatForceMultiplier() { return 1; }

enum Gear { G_REVERSE = 0, G_NEUTRAL = 1, G_FIRST = 2 };

// ---- SuspensionRacer::Tire --------------------------------------------------------------------------------------------
struct Tire {
    int index = 0, axle = 0;
    float radius = 0.33f;
    float brake = 0, ebrake = 0, av = 0, load = 0, latForce = 0, longForce = 0, driveTorque = 0, brakeTorque = 0;
    float lateralBoost = 1, tractionBoost = 1, slip = 0, lastTorque = 0, roadSpeed = 0, angularAcc = 0, traction = 1;
    float slipAngle = 0, circleX = 1, circleY = 1, maxSlip = 0.5f, gripBoost = 1, driftFriction = 1, lateralSpeed = 0;
    float dragReduction = 0;
    bool brakeLocked = false, onGround = false;
    bool allowSlip = false;   // SuspensionSimple::Tire mAllowSlip (+0x10D)
    int lastSign = 1;   // WAS_POSITIVE 0, WAS_ZERO 1, WAS_NEGATIVE 2
    const CopDrivetrain* d = nullptr;

    float TotalTorque() const { return driveTorque + brakeTorque; }
    void ApplyDriveTorque(float t) { if (!brakeLocked) driveTorque += t; }
    void ApplyBrakeTorque(float t) { if (!brakeLocked) brakeTorque += t; }
    bool IsSteeringWheel() const { return index < 2; }
    bool IsSlipping() const { return traction >= 1.0f; }   // (MW's name: true while gripping)
    void BeginFrame(float max_slip, float grip_boost, float traction_boost, float drag_reduction) {
        maxSlip = max_slip; driveTorque = 0; brakeTorque = 0; latForce = 0; longForce = 0;
        circleX = circleY = 1; tractionBoost = traction_boost; gripBoost = grip_boost; driftFriction = 1;
        dragReduction = drag_reduction;
    }
    float ComputeLateralForce(float ld, float slip_angle) {   // PC 0x68E090
        const float norm = slip_angle * 360.0f * 0.5f;
        const int table = int(norm);
        const float x = ld * 0.001f * 0.8f;
        const float scale = float(LatForceMultiplier()) * gripBoost * d->gripScale[axle] * 2500.0f;
        if (table > 5) return TableValue(kLoadSens[6], 6, 0.0f, 10.0f, x) * scale;
        const float low = TableValue(kLoadSens[table], 6, 0.0f, 10.0f, x), high = TableValue(kLoadSens[table + 1], 6, 0.0f, 10.0f, x);
        return ((high - low) * (norm - float(table)) + low) * scale;
    }
    float PilotFactor(float speed) const {
        if (brakeLocked || av < 0.0f || IsSteeringWheel()) return 1.0f;
        const float v = Clamp((speed - Mph2Mps(30.0f)) / Mph2Mps(20.0f), 0.0f, 1.0f);
        return v * (1.0f - 0.85f) + 0.85f;
    }
    void CheckForBrakeLock(float ground_force) {
        const float brake_spec = d->brakeLock[axle] * FtLb2Nm(d->brakes[axle]) * 4.0f;
        const float ebrake_spec = FtLb2Nm(d->ebrake) * 10.0f;
        const float available = (brake * brake_spec + ebrake * ebrake_spec) * 1.2f;
        if (available > ground_force * radius + fabsf(av) * 100.0f) {
            brakeLocked = available > 1.0f;
            av = 0.0f;
        } else brakeLocked = false;
    }
    void CheckSign() {
        if (lastSign == 0) { if (av < 0.0f) av = 0.0f; }
        else if (lastSign == 2 && av > 0.0f) av = 0.0f;
        lastSign = av > kEps ? 0 : av < -kEps ? 2 : 1;
    }
    void UpdateFree(float dT) {
        load = 0; slip = 0; traction = 0; slipAngle = 0;
        CheckForBrakeLock(0.0f);
        if (brakeLocked) { angularAcc = 0; av = 0; }
        else {
            const float bt = brake * FtLb2Nm(d->brakes[axle]) * 4.0f, ebt = ebrake * FtLb2Nm(d->ebrake) * 10.0f;
            ApplyBrakeTorque(av > 0.0f ? -bt : bt);
            ApplyBrakeTorque(av > 0.0f ? -ebt : ebt);
            angularAcc = TotalTorque() / 10.0f;
            av += angularAcc * dT;
        }
        CheckSign();
        latForce = 0; longForce = 0;
    }
    float UpdateLoaded(float lat_vel, float fwd_vel, float body_speed, float ld, float dT) {
        const float brake_spec = FtLb2Nm(d->brakes[axle]) * 4.0f, ebrake_spec = FtLb2Nm(d->ebrake) * 10.0f;
        const float dyn = d->dynamicGrip[axle], stat = d->staticGrip[axle];
        if (load <= 0.0f && !brakeLocked) av = fwd_vel / radius;
        const float fwd_acc = (fwd_vel - roadSpeed) / dT;
        roadSpeed = fwd_vel;
        load = std::max(ld, 0.0f);
        lateralSpeed = lat_vel;
        float bt = brake * brake_spec, ebt = ebrake * ebrake_spec;
        const float abs_fwd = fabsf(fwd_vel);
        if (abs_fwd < 1.0f) {
            bt = -brake * ld * fwd_vel / radius;
            ebt = -ebrake * ld * fwd_vel / radius;
            ApplyDriveTorque(-driveTorque * ebrake);
            ApplyBrakeTorque(bt);
            ApplyBrakeTorque(ebt);
        } else {
            ApplyBrakeTorque(av > 0.0f ? -bt : bt);
            ApplyBrakeTorque(av > 0.0f ? -ebt : ebt);
        }
        slipAngle = Atan2a(lat_vel, abs_fwd);
        float groundfriction = 0.0f, dynamicfriction = 1.0f;
        const float slip_speed = av * radius - fwd_vel;
        slip = slip_speed;
        const float skid = sqrtf(slip_speed * slip_speed + lat_vel * lat_vel);
        const float pilot = PilotFactor(body_speed);
        if (skid > kEps && (lat_vel != 0.0f || fwd_vel != 0.0f)) {
            dynamicfriction = dyn * tractionBoost * pilot;
            groundfriction = load * dynamicfriction / skid;
            const float slipground = load * dynamicfriction / sqrtf(fwd_vel * fwd_vel + lat_vel * lat_vel);
            CheckForBrakeLock(abs_fwd * slipground);
        }
        if (traction < 1.0f || brakeLocked) {
            longForce = groundfriction * slip_speed;
            latForce = -groundfriction * lat_vel;
            if (body_speed < Mph2Mps(1.0f) && dynamicfriction > 0.1f) { latForce /= dynamicfriction; longForce /= dynamicfriction; }
            longForce = Limit(longForce, TotalTorque() / radius);
        } else {
            brakeLocked = false;
            longForce = TotalTorque() / radius;
            latForce = ComputeLateralForce(load, fabsf(slipAngle));
            if (lat_vel > 0.0f) latForce = -latForce;
        }
        latForce *= lateralBoost;
        if (traction >= 1.0f && !brakeLocked) longForce += (angularAcc * radius - fwd_acc) * 10.0f / radius;
        bool ellipse = false;
        if (TotalTorque() * fwd_vel > 0.0f && !brakeLocked) { ellipse = true; longForce *= 1.5f; }
        latForce *= circleX;
        longForce *= circleY;
        const float len = sqrtf(latForce * latForce + longForce * longForce);
        const float max_force = load * stat * tractionBoost * driftFriction * pilot;
        traction = 1.0f;
        float max_slip = maxSlip;
        if (len > max_force && len > 0.001f) {
            const float ratio = max_force / len;
            traction = ratio; latForce *= ratio; longForce *= ratio;
            max_slip = ratio * ratio * max_slip;
        } else if (ellipse) longForce /= 1.5f;
        if (fabsf(slip_speed) > max_slip) traction *= max_slip / fabsf(slip_speed);
        // (surface LATERAL_GRIP / DRIVE_GRIP: 1)
        if (fwd_vel > 1.0f) longForce -= Sina(slipAngle) * latForce * dragReduction / d->gripScale[axle];
        else latForce *= std::min(fabsf(lat_vel), 1.0f);
        if (brakeLocked) angularAcc = 0.0f;
        else {
            if (traction < 1.0f) {
                const float torque = (TotalTorque() - longForce * radius + lastTorque) * 0.5f;
                lastTorque = torque;
                const float effective = torque - av * 2.0f;   // RollingFriction x surface ROLLING_RESISTANCE (1)
                angularAcc = effective / 10.0f - traction * slip / (radius * dT);
            }
            angularAcc = Lerp(angularAcc, fwd_acc / radius, traction);
        }
        av += angularAcc * dT;
        CheckSign();
        return latForce;
    }

    // ---- SuspensionSimple::Tire: what MW's cop cars use (attributes.bin pvehicle BEHAVIOR_MECHANIC_SUSPENSION =
    // SuspensionSimple for all ten cop models; racers use SuspensionRacer). nfsmw SuspensionSimple.cpp, checked against PC
    // speed.exe: UpdateLoaded 0x69F020, UpdateFree 0x690050 (constants 0x8AAC84 10, 0x8AAC20 -1, 0x8AADA8 1.54, 12 deg,
    // 0x8AB22C / 0x8AB230 pilot 0.85 / 0.15, 0x8AAC78 1.5, 0x8AB69C -1.5, 0x8AACEC 2.5, 0x890CD4 0.1, 0x8F8AB0 10).
    // One applied torque (drive + brake: driveTorque here); no wheel spin state unless AllowSlip (DoDriveForces: gear < 4 and
    // gas > 0.5); under brake the force cap is load x STATIC_GRIP x (brake x 2.5 + 1).
    void SimpleBeginFrame(float max_slip, float grip_scale, float traction_boost) {
        maxSlip = max_slip; driveTorque = 0; brakeTorque = 0; latForce = 0; longForce = 0;
        tractionBoost = traction_boost; gripBoost = grip_scale; allowSlip = false;
    }
    void SimpleApplyTorque(float t) { if (!brakeLocked) driveTorque += t; }
    void SimpleMatchSpeed(float speed) {
        av = speed / radius; roadSpeed = speed; traction = 1.0f; brakeLocked = false; slip = 0;
        angularAcc = 0; lastTorque = 0; brake = 0; ebrake = 0;
    }
    void SimpleUpdateFree(float dT) {   // PC 0x690050
        traction = 0; load = 0; slip = 0; slipAngle = 0;
        brakeLocked = ebrake > 0.0f && axle == 1;
        if (brakeLocked) av = 0.0f;
        else av += driveTorque / 10.0f * dT;   // WheelMomentOfInertia [0x8F8AB0]
        latForce = 0; longForce = 0; lastTorque = 0; angularAcc = 0;
    }
    float SimpleUpdateLoaded(float lat_vel, float fwd_vel, float body_speed, float ld, float dT, float drag_reduction) {   // PC 0x69F020
        if (load <= 0.0f && !brakeLocked) av = fwd_vel / radius;
        const float fwd_acc = (fwd_vel - roadSpeed) / dT;
        roadSpeed = fwd_vel;
        lateralSpeed = lat_vel;
        load = std::max(ld, 0.0f);
        traction = 1.0f;
        brakeLocked = ebrake > 0.0f && axle == 1;
        const bool braking = brake + ebrake > 0.0f;
        if (braking) {
            float t;
            if (fabsf(fwd_vel) >= 1.0f) {
                t = FtLb2Nm(d->ebrake) * ebrake * 10.0f + FtLb2Nm(d->brakes[axle]) * brake * 10.0f;
                if (av > 0.0f) t = -t;
            } else {
                const float k = -1.0f / radius;
                t = k * brake * fwd_vel * ld + k * ebrake * fwd_vel * ld;
            }
            driveTorque += t;
        }
        slipAngle = Atan2a(lat_vel, fabsf(fwd_vel));
        slip = (brakeLocked || allowSlip) ? av * radius - fwd_vel : 0.0f;
        bool slipping = false;
        float slip_ratio = 1.0f;
        if (allowSlip && fabsf(slip) > maxSlip) {
            slipping = true;
            slip_ratio = maxSlip / fabsf(slip);
            traction *= slip_ratio;
        }
        const float skid = sqrtf(lat_vel * lat_vel + slip * slip);
        latForce = Ramp(fabsf(slipAngle), 0.0f, 0.033333335f) * d->gripScale[axle] * gripBoost * tractionBoost * load * 1.54f;
        if (slipAngle > 0.0f) latForce = -latForce;
        if (!brakeLocked || skid <= 1.0f) {
            longForce = driveTorque / radius;
            if (slipping) {
                const float pilot = Ramp(body_speed, 13.4109f, 22.3515f) * 0.15f + 0.85f;   // MPH2MPS(30 / 50)
                const float dynamicfriction = pilot * d->dynamicGrip[axle] * tractionBoost / skid * load * slip;
                longForce = Limit(dynamicfriction, longForce);
            }
        } else {
            const float dyn = d->dynamicGrip[axle];
            longForce = dyn * tractionBoost * slip * load / (skid * 1.5f);
            latForce = tractionBoost / skid * dyn * lat_vel * load * -1.5f;
        }
        if (allowSlip && !slipping && !brakeLocked) longForce += (angularAcc * radius - fwd_acc) / radius * 10.0f;
        const float len2 = latForce * latForce + longForce * longForce;
        const float max_force = (brake * 2.5f + 1.0f) * d->staticGrip[axle] * tractionBoost * load;
        if (max_force * max_force < len2 && len2 > kEps) {
            const float r = max_force / sqrtf(len2);
            traction *= r; latForce *= r; longForce *= r;
            slip_ratio *= r * r;
        }
        if (fabsf(fwd_vel) <= 1.0f) latForce *= std::min(fabsf(lat_vel), 1.0f);
        else longForce -= Sina(slipAngle) / d->gripScale[axle] * latForce * drag_reduction;
        // (rear wheels off the brake: surface DRIVE_GRIP / LATERAL_GRIP, 1)
        if (brakeLocked) { angularAcc = 0.0f; av = 0.0f; }
        else if (allowSlip && slip_ratio < 1.0f) {
            lastTorque = (driveTorque - longForce * radius + lastTorque) * 0.5f;
            angularAcc = (lastTorque - av * 1.5f) * 0.1f - slip_ratio * slip / (dT * radius);   // x surface ROLLING_RESISTANCE (1)
            angularAcc = (fwd_acc / radius - angularAcc) * slip_ratio + angularAcc;
            av += angularAcc * dT;
        } else av = roadSpeed / radius;
        return latForce;
    }
};

// ---- EngineRacer --------------------------------------------------------------------------------------------------------
struct Clutch {
    enum State { ENGAGED, ENGAGING, DISENGAGED };
    State state = ENGAGED;
    float time = 0, engageTime = 0;
    void Disengage() { if (state == ENGAGED) state = DISENGAGED; }
    void Engage(float t) { if (state == DISENGAGED) { state = t > 0.0f ? ENGAGING : ENGAGED; time = t; engageTime = t; } }
    float Update(float dT) {
        if (time > 0.0f) { time -= dT; if (time <= 0.0f && state == ENGAGING) state = ENGAGED; }
        return state == DISENGAGED ? 0.25f : state == ENGAGING ? 1.0f - Ramp(time, 0.0f, engageTime) * 0.75f : 1.0f;
    }
};

struct Body;
struct Engine {
    const CopDrivetrain* d = nullptr;
    float driveTorque = 0, gearShiftTimer = 0, throttle = 0, spool = 0, psi = 0, inductionBoost = 0;
    float angularVelocity = 0, angularAcceleration = 0, transmissionVelocity = 0, clutchRPMDiff = 0, rpm = 0;
    int gear = G_FIRST, shiftPotential = 0;   // 0 none, 1 up, 2 down
    bool engineBraking = false;
    Clutch clutch;
    // EngineRacer mNOSCapacity (+0xFC, bottle fraction; ctor: 1 when NOS_CAPACITY > 0, else 0), mNOSBoost (+0x100, torque
    // scale), mNOSEngaged (+0x104); Reset clears the last two, not the bottle.
    float nosCapacity = 0, nosBoost = 1, nosEngaged = 0;
    bool HasNOS() const { return d->nosCapacity > 0.0f && d->nosTorqueBoost > 0.0f; }
    bool IsNOSEngaged() const { return nosEngaged >= 1.0f; }
    float DoNos(float dT, bool engaged, float absSpeed);
    void Reset() {
        nosEngaged = 0; nosBoost = 1;
        driveTorque = 0; angularVelocity = Rpm2Rps(d->idle); angularAcceleration = 0; rpm = d->idle; transmissionVelocity = 0;
        clutch = Clutch(); gearShiftTimer = 0; spool = 0; psi = 0; inductionBoost = 0; shiftPotential = 0; gear = G_FIRST;
        clutchRPMDiff = 0; throttle = 0;
    }
    int NumGears() const { return d->numGears; }
    int TopGear() const { return d->numGears - 1; }
    float Ratio(int g) const { return g >= 0 && g < d->numGears ? d->gearRatio[g] : 0.0f; }
    bool Rwd() const { return d->torqueSplit < 1.0f; }
    bool Fwd() const { return d->torqueSplit > 0.0f; }
    bool IsGearChanging() const { return gearShiftTimer > 0.0f; }
    float Torque(float r) const {   // Physics::Info::Torque
        const int n = d->numTorque;
        if (n <= 1) return 0.0f;
        r = Clamp(r, d->idle, d->redLine);
        float ratio = float(n - 1) * (r - d->idle) / (d->maxRpm - d->idle);
        const int i = int(ratio);
        ratio -= float(i);
        const int j = std::min(n - 1, i + 1);
        return Lerp(d->torque[i], d->torque[j], ratio);
    }
    // GetEngineTorque: x mNOSBoost (not for DRIVER_REMOTE; the cops are AI)
    float EngineTorque(float r) const { return FtLb2Nm(Torque(r)) * (1.0f + inductionBoost) * nosBoost; }
    float BrakingTorque(float engine_torque, float r) const {
        const int n = d->numEngineBraking;
        if (n > 1) {
            float ratio = float(n - 1) * (Clamp(r, d->idle, d->redLine) - d->idle) / (d->maxRpm - d->idle);
            const int i = int(ratio);
            ratio -= float(i);
            const float base = d->engineBraking[i], step = d->engineBraking[std::min(n - 1, i + 1)];
            return -engine_torque * Clamp(base + (step - base) * ratio, 0.0f, 1.0f);
        }
        return -engine_torque * d->engineBraking[0];
    }
    float RatioChange(int from, int to) const {
        const float r1 = Ratio(from), r2 = Ratio(to);
        return r1 > 0.0f && r2 > kEps ? r1 / r2 : 0.0f;
    }
    float ShiftDelay(int g) const { return d->shiftSpeed * Ratio(g); }
    float Speedometer(float r, int g) const {   // Physics::Info::Speedometer
        float gr = fabsf(Ratio(g) * d->finalGear);
        const float range = d->redLine - d->idle;
        float speed = 0.0f;
        if (gr > 0.0f && range > 0.0f) {
            const float avg = (d->radius[0] + d->radius[1]) * 0.5f;
            speed = Rpm2Rps((r - d->idle) / gr / range * d->redLine) * avg;
        }
        if (d->numSpeedLimiter > 0 && d->speedLimiter[0] > 0.0f) speed = std::min(speed, Mph2Mps(d->speedLimiter[0]));
        return speed;
    }
    float MaxSpeedometer() const {
        if (NumGears() <= 0) return 0.0f;
        const float top = Speedometer(d->redLine, NumGears() - 1);
        const float lim = d->numSpeedLimiter > 0 ? Mph2Mps(d->speedLimiter[0]) : 0.0f;
        return lim > 0.0f ? std::min(top, lim) : top;
    }
    int FindShiftPotential(int g, float r) const {
        if (g <= G_NEUTRAL) return 0;
        const float up = d->shiftUp[g];
        float down = d->shiftDown[g];
        const float lower = Ratio(g - 1);
        if (g != G_FIRST && lower > 0.0f) {
            const float lower_up = d->shiftUp[g - 1] * Ratio(g) / lower - 200.0f;
            const float off = Lerp(d->idle, down, 0.65f);
            down = std::min(Lerp(off, down, throttle), lower_up);
        }
        if (r >= up && g < TopGear()) return 1;
        if (r <= down && g > G_FIRST) return 2;
        return 0;
    }
    bool DoGearChange(int g) {
        if (g > TopGear() || g < G_REVERSE || g >= NumGears()) return false;
        if (g == gear) return false;
        gearShiftTimer = g < gear ? ShiftDelay(g) * 0.25f : ShiftDelay(g);
        gear = g;
        clutch.Disengage();
        shiftPotential = 0;
        return true;
    }
    void MatchSpeed(float speed) {   // EngineRacer::MatchSpeed (GuessGear / GuessRPM)
        Reset();
        int g = G_FIRST;
        auto guessRpm = [&](int gg) {
            const float avg = (d->radius[0] + d->radius[1]) * 0.5f;
            const float w = fabsf(speed) / avg, maxw = Rpm2Rps(d->redLine), minw = Rpm2Rps(d->idle);
            return Clamp(Rps2Rpm(minw + w * d->finalGear * Ratio(gg) * (maxw - minw) / maxw), d->idle, d->redLine);
        };
        if (speed < 0.0f) g = G_REVERSE;
        else for (int i = G_FIRST; i < TopGear(); ++i) { if (guessRpm(i) <= d->shiftUp[i]) break; g = i + 1; }
        gear = g;
        rpm = guessRpm(g);
        angularVelocity = Rpm2Rps(rpm);
        transmissionVelocity = angularVelocity;
        clutch.Engage(0.0f);
    }
    void Simulate(Body& b, float dT, float gas, bool reverseWanted);
};

// ---- one cop body -------------------------------------------------------------------------------------------------------
struct Body {
    const CopDrivetrain* d = nullptr;
    Tire tires[4];
    Engine engine;
    int numWheelsOnGround = 0;
    float yawControl = 1.0f;
    int driftState = 0; float driftValue = 0.0f;   // D_OUT 0, D_ENTER 1, D_IN 2, D_EXIT 3
    int burnState = 0; float burnTime = 0, burnTraction = 1, burnAllow = 0;
    std::vector<std::pair<double, float>> steerHist;   // mSteering.InputAverage (STEERING_INPUT_WINDOW 0.55 s)
    int lastSim = 0;
    double simTime = 0;
    bool matched = false;
    double lastLog = 0;
    float stallTime = 0; int stallPasses = 0; bool stallProbed = false;   // -stallprobe
    bool nosRequest = false;   // IInput controls fNOS, written by the unit's AI (SetNosRequest)
    int nosLogged = -1;
    DWORD seen = 0;
    // last pass, for the probe log
    float gas = 0, brakeIn = 0, speed = 0, steer = 0;
    float driftTorque[3] = {};   // DoDrifting's ResolveTorque, applied after the YAW_SPEED counter-yaw (AfterYaw)
    bool simple = true;   // SuspensionSimple (MW's cops); false = SuspensionRacer (-racersusp)

    float WheelAV(int i) const {   // SuspensionRacer / SuspensionSimple::GetWheelAngularVelocity
        const Tire& t = tires[i];
        if (simple) return t.av;
        if (t.brakeLocked) return 0.0f;
        if (!t.onGround || !t.IsSlipping()) return t.av;
        return t.roadSpeed / t.radius;
    }
};
std::map<const BYTE*, Body> g_bodies;

// EngineRacer::GetDifferentialAngularVelocity / SetDifferentialAngularVelocity / LimitFreeWheels / GetDriveWheelSlippage
float DiffAV(const Body& b, bool locked) {
    float into = 0.0f;
    const bool rev = b.engine.gear == G_REVERSE;
    if (b.engine.Fwd()) {
        const float w = (b.WheelAV(0) + b.WheelAV(1)) * 0.5f;
        if (!locked) { if (fabsf(w) > 0.0f) into = w; }
        else into = rev ? std::min(w, 0.0f) : std::max(w, 0.0f);
    }
    if (b.engine.Rwd()) {
        const float w = (b.WheelAV(2) + b.WheelAV(3)) * 0.5f;
        if (!locked) { if (fabsf(w) > fabsf(into)) into = w; }
        else into = rev ? std::min(w, into) : std::max(w, into);
    }
    return into;
}
void SetDiffAV(Body& b, float w) {
    const float diff = w - DiffAV(b, false);
    if (b.engine.Rwd()) {
        bool lock = Mps2Mph(b.speed) < 40.0f;
        if (!b.tires[2].onGround && !b.tires[3].onGround) lock = true;
        float w1 = b.WheelAV(2), w2 = b.WheelAV(3);
        if (lock) w1 = w2 = (w1 + w2) * 0.5f;
        b.tires[2].av = w1 + diff; b.tires[3].av = w2 + diff;
    }
    if (b.engine.Fwd()) {
        bool lock = Mps2Mph(b.speed) < 40.0f;
        if (!b.tires[0].onGround && !b.tires[1].onGround) lock = true;
        float w1 = b.WheelAV(0), w2 = b.WheelAV(1);
        if (lock) w1 = w2 = (w1 + w2) * 0.5f;
        b.tires[0].av = w1 + diff; b.tires[1].av = w2 + diff;
    }
}
void LimitFreeWheels(Body& b, float w) {
    for (int i = 0; i < 4; ++i) {
        if (b.tires[i].onGround) continue;
        if (i < 2 ? !b.engine.Fwd() : !b.engine.Rwd()) continue;
        float ww = b.WheelAV(i);
        if (ww * w < 0.0f) ww = 0.0f;
        else if (ww > 0.0f) ww = std::min(ww, w);
        else if (ww < 0.0f) ww = std::max(ww, w);
        b.tires[i].av = ww;
    }
}
float DriveWheelSlippage(const Body& b) {
    float r = 0.0f; int n = 0;
    if (b.engine.Rwd()) { n += 2; r += b.tires[2].slip + b.tires[3].slip; }
    if (b.engine.Fwd()) { n += 2; r += b.tires[0].slip + b.tires[1].slip; }
    return n ? r / float(n) : 0.0f;
}

// EngineRacer::DoNos (nfsmw EngineRacer.cpp; Physics::Info::NosBoost / NosCapacity with no tunings: TORQUE_BOOST + 1,
// NOS_CAPACITY s of firing). Tweak_MinSpeedForNosMPH 10 (5 once engaged). Recharge needs no player (an AI car: always),
// speed >= RECHARGE_MIN_SPEED mph and a forward gear, dT / Lerp(RECHARGE_MIN, RECHARGE_MAX, Ramp(mph, MIN_SPEED,
// MAX_SPEED)) per step, only after NOS_DISENGAGE s of disengage. Not blown (U2: never). No ICheater (not ported).
float Engine::DoNos(float dT, bool engaged, float absSpeed) {
    if (!HasNOS()) return 1.0f;
    const float speed_mph = Mps2Mph(absSpeed);
    float recharge_rate = 0.0f;
    if (speed_mph >= d->nosRechargeMinSpeed && gear >= G_FIRST)
        recharge_rate = Lerp(d->nosRechargeMin, d->nosRechargeMax, Ramp(speed_mph, d->nosRechargeMinSpeed, d->nosRechargeMaxSpeed));
    if (gear < G_FIRST || throttle <= 0.0f) engaged = false;
    if ((speed_mph < 10.0f && !IsNOSEngaged()) || (speed_mph < 5.0f && IsNOSEngaged())) engaged = false;
    const float nos_discharge = d->nosCapacity;
    float nos_torque_scale = 1.0f;
    if (nos_discharge > 0.0f) {
        const float nos_disengage = d->nosDisengage;
        if (engaged && nosCapacity > 0.0f) {
            nosCapacity = std::max(nosCapacity - dT / nos_discharge, 0.0f);
            nos_torque_scale = d->nosTorqueBoost + 1.0f;
            nosEngaged = 1.0f;
        } else if (nosEngaged > 0.0f && nos_disengage > 0.0f) {
            nosEngaged = std::max(nosEngaged - dT / nos_disengage, 0.0f);
        } else if (nosCapacity < 1.0f && recharge_rate > 0.0f) {
            nosCapacity = std::min(nosCapacity + dT / recharge_rate, 1.0f);
            nosEngaged = 0.0f;
        } else nosEngaged = 0.0f;
    } else { nosCapacity = 0.0f; nosEngaged = 0.0f; }
    return nos_torque_scale;
}

void Engine::Simulate(Body& b, float dT, float gas, bool reverseWanted) {
    // (the AI's transmission request: MW's AI shifts to reverse and back through ITransmission::Shift)
    if (reverseWanted && gear != G_REVERSE) DoGearChange(G_REVERSE);
    else if (!reverseWanted && gear == G_REVERSE) DoGearChange(G_FIRST);
    throttle = gas;   // DoThrottle: fGas (not blown)
    nosBoost = DoNos(dT, b.nosRequest, b.speed);   // OnTaskSimulate: after DoThrottle, before DoECU
    // DoECU
    if (gear > G_NEUTRAL && d->numSpeedLimiter > 1 && d->speedLimiter[0] > 0.0f && d->speedLimiter[1] > 0.0f) {
        const float sp = Speedometer(Rps2Rpm(transmissionVelocity), gear), lim = Mph2Mps(d->speedLimiter[0]);
        if (sp > lim) throttle *= 1.0f - Clamp((sp - lim) / Mph2Mps(d->speedLimiter[1]), 0.0f, 1.0f);
    }
    // DoInduction (supercharger / turbo, no tunings)
    {
        const bool any = d->highBoost > 0.0f || d->lowBoost > 0.0f;
        if (!any) { spool = 0; inductionBoost = 0; psi = 0; }
        else {
            const bool turbo = d->spool > 0.0f;
            float desired = Ramp(throttle, 0.0f, 0.5f);
            const float r = Rps2Rpm(angularVelocity);
            const float spoolRpm = d->spool * (d->redLine - d->idle) + d->idle;
            if (IsGearChanging()) desired = 0.0f;
            if (turbo && r < spoolRpm) desired = 0.0f;
            if (spool > desired) { if (d->spoolDown > 1e-6f) spool = std::max(spool - dT / d->spoolDown, desired); else spool = desired; }
            else if (spool < desired) { if (d->spoolUp > 1e-6f) spool = std::min(spool + dT / d->spoolUp, desired); else spool = desired; }
            spool = Clamp(spool, 0.0f, 1.0f);
            float boost = 0.0f, target = 0.0f;
            if (r >= spoolRpm) {
                const float t = Ramp(r, spoolRpm, d->redLine);
                boost = t * d->highBoost + (1.0f - t) * d->lowBoost;
                target = spool * d->psi * Ramp(boost, 0.0f, std::max(d->highBoost, d->lowBoost));
            } else if (d->vacuum < 0.0f) {
                const float t = Ramp(r, d->idle, spoolRpm);
                boost = t * d->vacuum;
                target = t * -d->psi * Ramp(-boost, 0.0f, std::max(d->highBoost, d->lowBoost));
            }
            inductionBoost = boost * spool;
            psi = psi > target ? std::max(psi - dT * 20.0f, target) : std::min(psi + dT * 20.0f, target);
        }
    }
    // DoShifting (automatic): AutoShift
    if (gear != G_REVERSE && gearShiftTimer <= 0.0f) {
        if (gear == G_NEUTRAL) gear = G_FIRST;
        else if (shiftPotential == 2) {
            int next = gear - 1;
            if (next > G_FIRST) {
                const float cur = Rps2Rpm(transmissionVelocity);
                float r = cur * RatioChange(next, gear);
                while (next > G_FIRST && FindShiftPotential(next, r) == 2) r = cur * RatioChange(--next, gear);
            }
            DoGearChange(next);
        } else if (shiftPotential == 1) {
            bool traction = true;
            for (int i = 0; i < 4; ++i) traction = traction && b.tires[i].onGround && b.tires[i].slip < 4.0f;
            if (traction) DoGearChange(gear + 1);
        }
    }
    if (gearShiftTimer > 0.0f) { gearShiftTimer -= dT; if (gearShiftTimer <= 0.0f) gearShiftTimer = 0.0f; }

    const float max_w = Rpm2Rps(d->redLine);   // UseRevLimiter
    const float min_w = Rpm2Rps(d->idle);
    const float inertia = (gear != G_NEUTRAL ? 1.0f : 0.35f) * (d->flywheelMass * 0.025f + 0.25f);
    const float axle_w = DiffAV(b, false), differential_w = DiffAV(b, true);
    const int onground = b.numWheelsOnGround;
    const float wheel_ratio = std::max(0.25f, float(onground) * 0.25f);
    const float clutch_ratio = clutch.Update(dT);
    const float dir = gear == G_REVERSE ? -1.0f : 1.0f;
    float total_ratio = Ratio(gear) * d->finalGear * dir;
    float r = Rps2Rpm(angularVelocity);
    if (d->torqueConverter > 0.0f) {
        float conv = d->torqueConverter * throttle * (1.0f - Ramp(r, d->idle, d->peakTorqueRpm));
        if (IsGearChanging()) conv *= clutch_ratio;
        total_ratio *= 1.0f + conv;
    }
    if (total_ratio == 0.0f && gear != G_NEUTRAL) return;
    if (gear == G_REVERSE || gear == G_FIRST) {
        float idle_limit = 800.0f;
        if (gear == G_REVERSE) idle_limit *= 3.0f;
        const float idle_w = Rpm2Rps(idle_limit) + min_w;
        if (angularVelocity > idle_w || transmissionVelocity > idle_w || throttle >= 0.1f) clutch.Engage(0.05f);
        else clutch.Disengage();
    } else if (gear == G_NEUTRAL) clutch.Disengage();
    else clutch.Engage(0.25f);

    const float engine_torque = EngineTorque(r);
    float braking_torque = BrakingTorque(engine_torque, r);
    const float old_clutchv = transmissionVelocity;
    transmissionVelocity = min_w + differential_w * total_ratio * (max_w - min_w) / max_w;
    const float trans_acc = (transmissionVelocity - old_clutchv) / dT;
    const float overrev = 0.0f;
    if (gear != G_NEUTRAL && clutch.state == Clutch::ENGAGED && braking_torque * axle_w * dir > overrev) braking_torque = -braking_torque;
    const float total_engine = engine_torque * throttle + braking_torque * (1.0f - throttle);
    float drive = 0.0f, road = overrev;
    engineBraking = total_engine < 0.0f;
    if (gear != G_NEUTRAL) {
        if (clutch.state == Clutch::ENGAGED) { clutchRPMDiff = 0; drive = total_engine; road -= total_engine * wheel_ratio; }
        else if (clutch.state == Clutch::ENGAGING) {
            const float diff = Clamp(angularVelocity - transmissionVelocity, -300.0f, 300.0f);   // ClutchLimiter
            float stiff = 20.0f;   // ClutchStiffness
            const float rpmdiff = Rps2Rpm(transmissionVelocity - angularVelocity);
            if (clutchRPMDiff != 0.0f && rpmdiff * clutchRPMDiff < 0.0f && fabsf(rpmdiff) > 2000.0f && fabsf(clutchRPMDiff) > 2000.0f) stiff *= 0.5f;
            clutchRPMDiff = rpmdiff;
            const float ct = diff * stiff * clutch_ratio;
            drive += ct; road -= ct * wheel_ratio;
        } else clutchRPMDiff = 0;
    }
    if (gear != G_NEUTRAL && clutch.state == Clutch::ENGAGED) {
        const float ae = (total_engine + road) / inertia;
        const float diff = ae - trans_acc;
        float response = 1.0f / inertia;
        const float split = 1.0f - d->torqueSplit;
        if (Fwd()) { const float g = fabsf(total_ratio); response += (1.0f - split) * 0.1f * g * g * 0.5f; }
        if (Rwd()) { const float g = fabsf(total_ratio); response += split * 0.1f * g * g * 0.5f; }
        const float r1 = diff / response;
        drive += std::min(r1, 0.0f);
        road -= r1 * wheel_ratio;
    }
    if (gear != G_NEUTRAL) {
        if (clutch.state == Clutch::ENGAGED && onground > 0) {
            const float slip = DriveWheelSlippage(b);
            const float delta = transmissionVelocity - angularVelocity;
            if (throttle > 0.2f && slip * dir > 0.1f && gear <= G_FIRST && delta < 0.0f) {
                transmissionVelocity = angularVelocity;
                SetDiffAV(b, angularVelocity / total_ratio);
            } else {
                const float mx = fabsf(total_engine);
                road += Clamp(delta * 20.0f, -mx, mx);
            }
        }
        if (gear == G_FIRST || gear == G_REVERSE) {
            const float td = total_engine + road;
            if (road < total_engine && td < 0.0f) road += GraphValue(kClutchPlay, 5, td * 1000.0f) * td * d->clutchSlip;
        }
    }
    if (gear != G_NEUTRAL && throttle > 0.0f && gear <= G_FIRST && clutch.state == Clutch::ENGAGED && road * total_engine < 0.0f) {
        float cs = d->clutchSlip * throttle;
        cs *= 1.0f - throttle * Ramp(r, d->idle, d->peakTorqueRpm);
        const float allowed = 1.0f - cs;
        road *= allowed * allowed;
    }
    angularAcceleration = (total_engine + road) / inertia;
    angularVelocity = Clamp(angularVelocity + angularAcceleration * dT, min_w, max_w);
    if (total_ratio != 0.0f) LimitFreeWheels(b, max_w / total_ratio);
    if (transmissionVelocity > max_w && total_ratio != 0.0f) {
        if (drive * total_ratio > 0.0f) drive = 0.0f;
        transmissionVelocity = max_w;
        SetDiffAV(b, max_w / total_ratio);
    }
    // (ICheater catch-up torque: not for cops)
    driveTorque = drive * total_ratio * (gear >= 0 && gear < 10 ? d->gearEff[gear] : 1.0f);
    {   // Engine_SmoothRPM
        const bool fast = (IsGearChanging() || clutch.state == Clutch::DISENGAGED) && gear > G_FIRST || gear == G_NEUTRAL;
        float nr = Rps2Rpm(angularVelocity);
        const float maxDecel = -(fast ? 15.0f : 2.5f) * 1000.0f / inertia;
        if (dT > 0.0f && (nr - rpm) / dT < maxDecel) nr = std::max(maxDecel * dT + rpm, nr);
        rpm = nr * 0.55f + rpm * 0.45f;
    }
    shiftPotential = clutch.state != Clutch::ENGAGED ? 0 : FindShiftPotential(gear, Rps2Rpm(transmissionVelocity));
}

// ---- SuspensionRacer pieces -------------------------------------------------------------------------------------------
struct State {   // Chassis::State, the parts used
    float dT, speed, slipangle, gas, brake, ebrake, steer, mass;
    float localVelX, localVelZ, localAngVelY, fwdY;
    int gear;
};

void DoDriveForces(Body& b, const State& s) {
    const float drive = b.engine.driveTorque;
    if (drive == 0.0f) return;
    float split[2];
    const float cfactor = b.d->diff[2];
    if (cfactor > 0.0f) {   // Differential::CalcSplit(false), centre
        const float bias = b.d->torqueSplit;
        const float av0 = (b.tires[0].av + b.tires[1].av) * (1.0f - bias), av1 = (b.tires[2].av + b.tires[3].av) * bias;
        const float comb = fabsf(av0 + av1);
        if (comb > kEps) {
            split[0] = (1.0f - cfactor) * bias + cfactor * fabsf(av1) / comb;
            split[1] = (1.0f - cfactor) * (1.0f - bias) + cfactor * fabsf(av0) / comb;
        } else { split[0] = bias; split[1] = 1.0f - bias; }
        split[0] = Clamp(split[0], 0.0f, 1.0f); split[1] = Clamp(split[1], 0.0f, 1.0f);
    } else { split[0] = b.d->torqueSplit; split[1] = 1.0f - split[0]; }
    for (int axle = 0; axle < 2; ++axle) {
        const float axle_torque = drive * split[axle];
        if (fabsf(axle_torque) <= kEps) continue;
        float bias = 0.5f, fwd_slip = 0.0f, lat_slip = 0.0f;
        float tc[2] = {1.0f, 1.0f}, boost[2] = {1.0f, 1.0f};
        const float factor = b.d->diff[axle];
        float av[2];
        for (int i = 0; i < 2; ++i) {
            const Tire& t = b.tires[axle * 2 + i];
            av[i] = t.av;
            fwd_slip += split[axle] * t.slip * 0.5f;
            lat_slip += split[axle] * t.lateralSpeed * 0.5f;
        }
        bool locked = false;
        if (b.burnState & 1) { boost[1] = b.burnTraction; bias = b.burnTraction * 0.5f; locked = true; }
        else if (b.burnState & 2) { boost[0] = b.burnTraction; bias = 1.0f - b.burnTraction * 0.5f; locked = true; }
        else {
            const float dlat = lat_slip - s.localVelX;
            if (dlat * s.steer > 0.0f && axle_torque * fwd_slip > 0.0f) {
                const float dfwd = fwd_slip - s.localVelZ;
                float lim = Ramp(dfwd, 1.0f, 20.0f);   // Tweak_TractionFowardSlip
                if (lim > 0.0f) {
                    const float ang = fabsf(s.steer * atan2f(dlat, fabsf(dfwd)) * 57.29578f);
                    lim *= Ramp(ang, 1.0f, 16.0f);   // Tweak_TractionControlMaxAngle
                    if (lim > 0.0f) {
                        if (dlat > 0.0f) { tc[1] = 1.0f - lim; tc[0] = 1.0f - lim * 0.5f; boost[0] = lim + 1.0f; }
                        else { tc[0] = 1.0f - lim; tc[1] = 1.0f - lim * 0.5f; boost[1] = lim + 1.0f; }
                    }
                }
            }
        }
        float ts[2];
        if (locked) { ts[0] = bias; ts[1] = 1.0f - bias; }
        else {   // CalcSplit(false), axle
            const float a0 = av[0] * (1.0f - bias), a1 = av[1] * bias, comb = fabsf(a0 + a1);
            if (comb > kEps) {
                ts[0] = (1.0f - factor) * bias + factor * fabsf(a1) / comb;
                ts[1] = (1.0f - factor) * (1.0f - bias) + factor * fabsf(a0) / comb;
            } else { ts[0] = bias; ts[1] = 1.0f - bias; }
            ts[0] = Clamp(ts[0], 0.0f, 1.0f); ts[1] = Clamp(ts[1], 0.0f, 1.0f);
        }
        for (int i = 0; i < 2; ++i) {
            Tire& t = b.tires[axle * 2 + i];
            if (t.onGround) { t.ApplyDriveTorque(axle_torque * ts[i] * tc[i]); t.tractionBoost *= boost[i]; }
        }
    }
}

// SuspensionSimple::DoDriveForces (PC 0x69FC00): TORQUE_SPLIT, half per wheel on the ground (not while brake-locked),
// AllowSlip while gear < 4 (reverse .. second) and gas > 0.5; traction boost nos x shift (1: no NOS, no drag gearbox).
void SimpleDoDriveForces(Body& b, const State& s) {
    const float drive = b.engine.driveTorque;
    if (fabsf(drive) <= kEps) return;
    const float split = b.d->torqueSplit;
    const bool slip_tires = s.gear < 4 && s.gas > 0.5f;
    const float axle[2] = {drive * split, (1.0f - split) * drive};
    for (int a = 0; a < 2; ++a) {
        if (axle[a] == 0.0f) continue;
        for (int i = a * 2; i < a * 2 + 2; ++i) {
            Tire& t = b.tires[i];
            if (!t.onGround) continue;
            t.SimpleApplyTorque(axle[a] * 0.5f);
            t.allowSlip = slip_tires;
            t.tractionBoost *= b.engine.nosBoost;   // traction_boost = state.nos_boost (GetNOSBoost) x shift_boost 1
        }
    }
}

float YawFrictionBoost(float yaw, float ebrake, float speed, float yawcontrol, float grade) {
    yaw = fabsf(yaw);
    float ret = 1.0f + fabsf(grade);
    if (ebrake > 0.5f && yaw < 20.0f * 0.017453292f) return ret;
    const float boost = 0.0f + (1.0f - 0.0f) * (speed - 0.0f) / (30.0f - 0.0f);
    const float bonus = std::min(yaw * yawcontrol * boost, 0.35f);
    return ret + bonus;
}
float CalcYawControlLimit(const Body& b, float speed) {
    const float maxspeed = b.engine.MaxSpeedometer();
    if (maxspeed <= 0.0f) return 0.0f;
    const float pct = std::min(fabsf(speed) / maxspeed, 1.0f);
    const int n = b.d->numYawControl;
    if (n > 1) {
        float ratio = float(n - 1) * pct;
        const int i1 = int(ratio);
        ratio -= float(i1);
        const int i2 = std::min(n - 1, i1 + 1);
        return b.d->yawControl[i1] + (b.d->yawControl[i2] - b.d->yawControl[i1]) * ratio;
    }
    return b.d->yawControl[0];
}

void BurnoutUpdate(Body& b, float dT, float speedmph, float max_slip, int max_slip_wheel, float yaw) {
    if (b.burnState) {
        if (speedmph > 5.0f && fabsf(yaw * kTwoPi) > 0.5f) { b.burnState = 0; b.burnTime = 0; b.burnTraction = 1; b.burnAllow = 0; }
        else if (max_slip < 0.5f) { b.burnAllow += dT; if (b.burnAllow > 1.0f) { b.burnState = 0; b.burnTime = 0; b.burnTraction = 1; b.burnAllow = 0; } }
        else { b.burnAllow = 0; b.burnTime -= dT; if (b.burnTime < 0.0f) { --b.burnState; b.burnTime = 2.0f; } }
    } else if (speedmph < 20.0f && max_slip > 0.5f) {
        const float coeff = GraphValue(kBurnoutFriction, 6, max_slip);
        b.burnTraction = coeff / 1.4f;
        b.burnState = int(6.0f * (1.5f - coeff) + float(max_slip_wheel & 1));
        b.burnTime = 2.0f; b.burnAllow = 0;
    }
}

// inertiaUp: the body's moment of inertia about its up axis (U2 t m^2, so the torque is in kNm), MW state.inertia.y
void DoDrifting(Body& b, const State& s, BYTE* rb, float inertiaUp) {
    float change = (b.driftState == 2 || b.driftState == 1) ? 8.0f : -2.0f;
    b.driftValue += change * s.dT;
    if (b.driftValue <= 0.0f) { b.driftState = 0; b.driftValue = 0.0f; }
    else if (b.driftValue >= 1.0f) { b.driftState = 2; b.driftValue = 1.0f; }
    const float slip12 = 12.0f / 360.0f, minSpeed = Mph2Mps(30.0f);
    if (b.driftState > 1) {
        float avg = 0.0f;
        for (auto& h : b.steerHist) avg += h.second;
        if (!b.steerHist.empty()) avg /= float(b.steerHist.size());
        if (s.localAngVelY * s.slipangle < 0.0f && fabsf(s.slipangle) <= 0.25f && s.speed > minSpeed && avg * s.slipangle <= 0.0f &&
            fabsf(s.slipangle) > slip12) b.driftState = 2;
        else if (s.gas * s.steer * s.slipangle > slip12 && s.speed > minSpeed) b.driftState = 2;
        else if (s.gas * fabsf(s.slipangle) > slip12) b.driftState = 1;
        else b.driftState = 3;
    } else if (s.speed > Mph2Mps(30.0f) && (s.ebrake > 0.5f || fabsf(s.slipangle) > slip12)) b.driftState = 1;
    if (b.driftValue <= 0.0f) return;
    const float yaw = s.slipangle * kTwoPi, ang = s.localAngVelY;
    if (yaw * ang < 0.0f && b.numWheelsOnGround >= 2 && rb) {
        // yaw damping torque about the body's up axis (MW mRB->ResolveTorque into U2's torque sum +0x120)
        const float coef = GraphValue(kDriftStabilizer, 7, fabsf(yaw)) * 4.0f;
        const float m = b.driftValue * -ang * coef * inertiaUp;
        const float* up = reinterpret_cast<const float*>(rb + game::kRbMatrix + 0x20);
        // MW's local yaw rate is rightward positive (left-handed); a positive U2 turn about up is leftward: negate.
        // MW resolves it on its own (DoDrifting runs in TuneWheelParams, apart from DoWheelForces' wheel torque sum that
        // YAW_SPEED scales): kept for AfterYaw.
        for (int k = 0; k < 3; ++k) b.driftTorque[k] += -m * up[k];
    }
    float counter = 0.0f;
    if (s.steer * yaw > 0.0f) counter = fabsf(s.steer);
    const float coeff = fabsf(yaw) * 0.5f + counter * 4.0f + fabsf(ang) * 0.5f;
    const float rear = TableValue(kDriftRearFriction, 10, 0.0f, 1.0f, coeff * b.driftValue);
    b.tires[2].driftFriction = rear;
    b.tires[3].driftFriction = rear;
}

void TuneWheelParams(Body& b, const State& s, BYTE* rb, float inertiaUp) {
    const float speedmph = Mps2Mph(s.localVelZ), car_yaw = s.slipangle * kTwoPi;
    if (s.ebrake >= 0.5f) b.yawControl = std::max(b.yawControl - 20.0f * s.dT, 0.5f);
    else b.yawControl = std::min(b.yawControl + 1.0f * s.dT, 1.0f);
    float yc = b.yawControl * (1.0f - b.driftValue);
    const float limit = CalcYawControlLimit(b, s.speed);
    float max_slip = 0.0f;
    int max_wheel = 0;
    for (int i = 0; i < 4; ++i) {
        Tire& t = b.tires[i];
        const bool drive = (i >= 2 && b.engine.Rwd()) || (i < 2 && b.engine.Fwd());
        if (s.gas > 0.8f && s.brake > 0.5f && fabsf(speedmph) < 10.0f && drive) t.brake = fabsf(speedmph) * 0.05f;
        else t.brake = s.brake;
        if (i >= 2) {
            float e = s.ebrake;
            if (s.ebrake > 0.2f && car_yaw > 0.3f && speedmph < 80.0f) e += 0.5f;
            t.ebrake = e;
        } else t.ebrake = 0.0f;
        float fb = 1.0f;
        if (i >= 2) fb = yc * (YawFrictionBoost(car_yaw, t.ebrake, s.speed, limit, s.fwdY) - 1.0f) + 1.0f;
        t.tractionBoost *= fb;
        t.tractionBoost *= b.engine.nosBoost;   // ScaleTractionBoost(state.nos_boost x shift_boost 1)
        t.lateralBoost = 1.0f;
        if (t.slip > max_slip) { max_slip = t.slip; max_wheel = i; }
    }
    if (s.gear == G_FIRST && s.gas >= 1.0f) BurnoutUpdate(b, s.dT, Mps2Mph(s.localVelZ), max_slip, max_wheel, s.slipangle);
    else { b.burnState = 0; b.burnTime = 0; b.burnTraction = 1; b.burnAllow = 0; }
    DoDrifting(b, s, rb, inertiaUp);
}

// U2 pieces
constexpr DWORD kApplyForce = 0x59BB00;   // thiscall(body, float* force, float* arm): force / torque sums
constexpr DWORD kRotate = 0x441000;       // cdecl(out, matrix, in): local -> world (rows of +0x30)
struct V3 { float x, y, z; };
V3 Add(V3 a, V3 b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
V3 Sub(V3 a, V3 b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
V3 Mul(V3 a, float s) { return {a.x * s, a.y * s, a.z * s}; }
float Dot(V3 a, V3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
V3 Cross(V3 a, V3 b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
V3 Unit(V3 a) { const float l = sqrtf(Dot(a, a)); return l > 1e-6f ? Mul(a, 1.0f / l) : a; }
V3 Row(const BYTE* rb, int r) { const float* m = reinterpret_cast<const float*>(rb + game::kRbMatrix + 0x10 * r); return {m[0], m[1], m[2]}; }

}  // namespace

bool On() {   // [Pursuit] MWCopPhysics = 0 or -u2tyres: U2's own tyre pass and aerodynamics on the cops
    static const bool u2 = strstr(GetCommandLineA(), "-u2tyres") != nullptr;
    return g_cfg.mwCopPhysics && !u2;
}

void Forget(const unsigned char* body) { g_bodies.erase(body); }
void SetNosRequest(const unsigned char* body, bool on) {
    auto it = g_bodies.find(body);
    if (it == g_bodies.end()) return;
    Body& b = it->second;
    if (b.d && b.engine.HasNOS() && int(on) != b.nosLogged) {
        b.nosLogged = on;
        Log("P13 cop NOS: body %p (%s) %s, bottle %.3f%s", body, b.d->name, on ? "requested" : "released", b.engine.nosCapacity, b.engine.IsNOSEngaged() ? ", firing" : "");
    }
    b.nosRequest = on;
}
bool NosState(const unsigned char* body, float* capacity, bool* engaged) {
    auto it = g_bodies.find(body);
    if (it == g_bodies.end() || !it->second.d || !it->second.engine.HasNOS()) return false;
    if (capacity) *capacity = it->second.engine.nosCapacity;
    if (engaged) *engaged = it->second.engine.IsNOSEngaged();
    return true;
}
bool NosAttributes(const unsigned char* body, float* capacitySecs, float* torqueBoost) {
    auto it = g_bodies.find(body);
    if (it == g_bodies.end() || !it->second.d) return false;
    if (capacitySecs) *capacitySecs = it->second.d->nosCapacity;
    if (torqueBoost) *torqueBoost = it->second.d->nosTorqueBoost;
    return true;
}

void Aerodynamics(unsigned char* rbp, const CopDrivetrain& d) {
    // Chassis::DoAerodynamics(drag_pct 1, aero_pct 1) without tunings; U2 forces in kN. The ground effect (wheels on the
    // ground / 4) and gas input come from the body's last tyre pass.
    BYTE* rb = rbp;
    auto it = g_bodies.find(rb);
    const float ground = it != g_bodies.end() ? float(it->second.numWheelsOnGround) * 0.25f : 1.0f;
    const float gas = it != g_bodies.end() ? it->second.gas : 0.0f;
    const float* v = reinterpret_cast<const float*>(rb + game::kRbVelocity);
    const V3 vel{v[0], v[1], v[2]};
    const float speed = sqrtf(Dot(vel, vel));
    const V3 f = Row(rb, 0), up = Row(rb, 2);
    float cog[3];
    memcpy(cog, rb + 0x1F0, sizeof(cog));
    if (d.dragCoef > 0.0f) {
        float drag = speed * d.dragCoef;
        drag += drag * (2.0f - 1.0f) * (1.0f - gas);   // OffThrottleDragFactor
        V3 force = Mul(vel, -drag * 0.001f);
        float local[3] = {cog[0], cog[1], cog[2]};
        if (ground >= 0.5f) local[2] += -0.1f * (1.0f - gas);   // OffThrottleDragCenterHeight (U2 z up)
        float centre[3] = {local[0] - cog[0], local[1] - cog[1], local[2] - cog[2]}, arm[3];
        reinterpret_cast<void(__cdecl*)(float*, const BYTE*, const float*)>(kRotate)(arm, rb + game::kRbMatrix, centre);
        float fv[3] = {force.x, force.y, force.z};
        reinterpret_cast<void(__thiscall*)(BYTE*, float*, float*)>(kApplyForce)(rb, fv, arm);
    }
    if (d.aeroCoef > 0.0f) {
        float upness = std::max(up.z, 0.0f);   // (world up = U2 z)
        if (ground >= 0.5f) upness = 1.0f;
        V3 dir = f;
        if (speed > 0.0001f) dir = Mul(vel, 1.0f / speed);
        float fwdness = std::max(Dot(dir, f), 0.0f);
        fwdness = std::max(0.4f, powf(fwdness, 0.5f));   // AeroDropOffMin, AeroDropOff
        float df = upness * fwdness * speed * 2.0f * d.aeroCoef * 1000.0f;   // Physics::Info::AerodynamicDownforce
        if (ground == 0.0f) df *= 0.8f;
        if (df > 0.0f) {
            // aero centre along the body: between the axles at AERO_CG % (front axle FRONT_AXLE, rear FRONT_AXLE - WHEEL_BASE,
            // MW wheel arms; U2's own arms give the same span for the cop cars)
            float along = 0.0f;
            if (ground != 0.0f) {
                const float front = d.frontAxle, rear = d.frontAxle - d.wheelBase;
                along = (front - rear) * (d.aeroCG * 0.01f) + rear;
                // MW measures from the body origin; relative to the centre of gravity (MW SetCOG: FRONT_WEIGHT_BIAS)
                along -= (front - rear) * (d.frontWeightBias * 0.01f) + rear;
            }
            float local[3] = {along, 0.0f, 0.0f}, arm[3];   // U2 local x = forward
            reinterpret_cast<void(__cdecl*)(float*, const BYTE*, const float*)>(kRotate)(arm, rb + game::kRbMatrix, local);
            float fv[3] = {-up.x * df * 0.001f, -up.y * df * 0.001f, -up.z * df * 0.001f};
            reinterpret_cast<void(__thiscall*)(BYTE*, float*, float*)>(kApplyForce)(rb, fv, arm);
        }
    }
}

bool TyrePass(unsigned char* wheels, unsigned char* nav, const CopDrivetrain& d) {
    BYTE* rb = *reinterpret_cast<BYTE**>(wheels + 0x14);
    if (!rb || !nav) return false;
    const float invMass = *reinterpret_cast<const float*>(rb + game::kRbInvMass);
    if (invMass <= 0.0f) return false;
    Body& b = g_bodies[rb];
    const int sim = *reinterpret_cast<const int*>(game::kSimTicks);
    const BYTE* arms = *reinterpret_cast<BYTE* const*>(wheels + 0x18);
    if (!arms) return false;
    static const bool racerSusp = strstr(GetCommandLineA(), "-racersusp") != nullptr;   // A/B: the earlier SuspensionRacer port
    if (!b.d || b.d != &d) {
        b = Body();
        b.d = &d;
        b.simple = !racerSusp;
        for (int i = 0; i < 4; ++i) {
            Tire& t = b.tires[i];
            t.index = i; t.axle = i >> 1; t.d = &d; t.radius = std::max(d.radius[t.axle], 0.1f);
        }
        b.engine.d = &d;
        b.engine.Reset();
        b.engine.nosCapacity = d.nosCapacity > 0.0f ? 1.0f : 0.0f;   // EngineRacer ctor: a full bottle
        b.lastSim = sim;
    }
    b.seen = GetTickCount();
    for (float& t : b.driftTorque) t = 0.0f;
    static DWORD s_prune = 0;   // bodies no longer in a tyre pass (freed / out of the cop list)
    if (b.seen - s_prune > 1000) {
        s_prune = b.seen;
        for (auto it = g_bodies.begin(); it != g_bodies.end();) it = b.seen - it->second.seen > 2000 ? g_bodies.erase(it) : std::next(it);
    }
    int ticks = sim - b.lastSim;
    b.lastSim = sim;
    // The step is the one U2 integrates this pass with: the cop simulator (MeloMvr, substep 0x5AB130 = tyre pass, aero,
    // integration) runs two substeps per sim step [0x865154] (1/60 s), the sim clock moving on only once (hidden audit
    // 2026-11-24: half the passes see 0 clock ticks). The clock difference gave 0.0167 / 0.0055 s on alternate passes:
    // EngineRacer ran ~1.33x fast and SuspensionSimple's fwd_acc / inertia term flipped every pass (90a3bee, restored
    // 2026-12-04 with SuspensionSimple: cops stalled at full gas in contact without it).
    const float simStep = *reinterpret_cast<const float*>(0x865154);
    const float dT = simStep > 0.0f ? std::min(simStep * 0.5f, 0.05f) : std::min(std::max(ticks, 1) / 4000.0f, 0.05f);
    b.simTime += dT;

    // body state
    const float mass = 1000.0f / invMass;   // U2 mass in tonnes
    const float* vp = reinterpret_cast<const float*>(rb + game::kRbVelocity);
    const float* wp = reinterpret_cast<const float*>(rb + 0xC0);   // angular velocity (U2's tyre pass reads +0xC8 = yaw)
    const V3 vel{vp[0], vp[1], vp[2]}, omega{wp[0], wp[1], wp[2]};
    const V3 f = Unit(Row(rb, 0)), up = Unit(Row(rb, 2));
    const V3 right = Unit(Cross(f, up)), left = Mul(right, -1.0f);
    const float speed = sqrtf(Dot(vel, vel));
    State s{};
    s.dT = dT; s.speed = speed; s.mass = mass;
    s.localVelX = Dot(vel, right); s.localVelZ = Dot(vel, f);
    s.slipangle = s.localVelZ < 1.0f ? 0.0f : Atan2a(s.localVelX, s.localVelZ);
    s.localAngVelY = -Dot(omega, up);   // MW rightward-positive yaw rate
    s.fwdY = f.z;
    // The controls U2's physics got this tick (0x5A2A60's copy from the navigator: gas +0x128, brake +0x12C, wheel angle
    // +0x130, gear request +0x134 from the driver's vt+0x20: -1 automatic, 0 reverse), as for U2's own gearbox and tyres;
    // the mod's units write the navigator in that copy (NavBridgeHook). Handbrake: the navigator's +0x210.
    s.gas = Clamp(*reinterpret_cast<const float*>(wheels + 0x128), 0.0f, 1.0f);
    s.brake = Clamp(*reinterpret_cast<const float*>(wheels + 0x12C), 0.0f, 1.0f);
    s.ebrake = *reinterpret_cast<const float*>(nav + 0x210);
    s.steer = -Clamp(float(*reinterpret_cast<const short*>(wheels + 0x130)) / (0.7853982f * 10430.378f), -1.0f, 1.0f);
    const bool reverseWanted = *reinterpret_cast<const int*>(wheels + 0x134) == 0;
    b.gas = s.gas; b.brakeIn = s.brake; b.speed = speed; b.steer = s.steer;
    b.steerHist.push_back({b.simTime, s.steer});
    while (!b.steerHist.empty() && b.steerHist.front().first < b.simTime - 0.55) b.steerHist.erase(b.steerHist.begin());
    for (int i = 0; i < 4; ++i) b.tires[i].onGround = *reinterpret_cast<const int*>(wheels + 0x60 + 4 * i) != 0;
    // U2's own tyre pass gives no horizontal tyre force while +0x138 is set (a held car) or while its reset grace runs
    // ((+0x1E4 - sim clock) / 4000 > 0 after Car::Reset): kept, with the wheels and engine matched to the body's speed
    // again afterwards (MW ResetCar -> MatchSpeed).
    const bool held = wheels[0x138] != 0 || (*reinterpret_cast<const int*>(wheels + 0x1E4) - sim) > 0;
    if (held) b.matched = false;
    if (!b.matched) {   // MW Reset / MatchSpeed when a car is put in play: wheels and engine at the body's speed
        for (auto& t : b.tires) {
            if (b.simple) { t.SimpleMatchSpeed(s.localVelZ); continue; }
            t.av = s.localVelZ / t.radius; t.roadSpeed = s.localVelZ; t.traction = 1.0f; t.brakeLocked = false; t.slip = 0;
        }
        b.engine.MatchSpeed(s.localVelZ);
        b.matched = true;
    }

    // EngineRacer::OnTaskSimulate (before the suspension: its drive torque feeds DoDriveForces)
    b.engine.Simulate(b, dT, s.gas, reverseWanted);
    s.gear = b.engine.gear;

    // SuspensionRacer::OnTaskSimulate: BeginFrame (ComputeMaxSlip, ComputeLateralGripScale, ComputeTractionScale)
    float max_slip = Ramp(speed, 10.0f, 71.0f) + 0.5f;
    if (s.gear == G_REVERSE) max_slip = 71.0f;
    const float ratio = Ramp(speed, 0.0f, Mph2Mps(85.0f));
    const float grip_scale = TableValue(kGripVsSpeed, 10, 0.0f, 1.0f, ratio) * 1.2f;
    float traction_scale = TableValue(kTractionVsSpeed, 10, 0.0f, 1.0f, ratio) * 1.1f;
    if (s.gear == G_REVERSE) traction_scale = 2.0f;
    if (b.simple) {
        // SuspensionSimple::OnTaskSimulate (PC 0x6B2870): same Chassis BeginFrame values (0x68D420 / 0x68D5F0 / 0x68D640),
        // then the rear tyres' traction boost = 1 + oversteer grip: Ramp(|slip angle - ang vel y x 0.25 / 2 pi|, 0, 35 deg)
        // x Ramp(speed, 0, 20) x 0.15 (0x8AACDC). U2 stand-in: IVehicle::GetSlipAngle (PVehicle IVehicle +0x80, writer
        // not traced) = the body slip angle (Chassis::State slipangle).
        for (auto& t : b.tires) t.SimpleBeginFrame(max_slip, grip_scale, traction_scale);
        const float oversteer = fabsf(s.slipangle - s.localAngVelY * 0.25f * 0.15915494f);
        const float gf = Ramp(oversteer, 0.0f, 0.097222224f) * Ramp(speed, 0.0f, 20.0f) * 0.15f;
        b.tires[2].tractionBoost = gf + 1.0f;
        b.tires[3].tractionBoost = gf + 1.0f;
        SimpleDoDriveForces(b, s);   // (its ScaleTractionBoost(nos_boost x shift_boost) is inside)
    } else {
        for (auto& t : b.tires) t.BeginFrame(max_slip, grip_scale, traction_scale, 0.15f);   // Lerp(0.15, 1, gamebreaker 0)
        // (DoAerodynamics runs in U2's aerodynamics call, Aerodynamics above)
        DoDriveForces(b, s);
    }

    // DoWheelForces: DoSteering (DoAISteering + ComputeAckerman), TuneWheelParams, the tyres.
    // SuspensionSimple::DoSteering (PC 0x69FB20): max steering = 45 + 15 x max(brake, ebrake, 1 - gas) (0x8A0DBC / 0x890DAC)
    // x tires STEERING; the racer: ABSOLUTE_MAX_STEERING 45 x STEERING.
    const float maximum = b.simple ? (45.0f + 15.0f * std::max(std::max(s.brake, s.ebrake), 1.0f - s.gas)) * d.steering
                                   : d.steering * 45.0f;
    float steerAngle = maximum * s.steer / 360.0f;   // DEG2ANGLE
    float inside = steerAngle * kTwoPi;
    if (inside > 3.14159265f) inside -= kTwoPi;
    const bool goingRight = inside >= 0.0f;
    inside = fabsf(inside);
    const float outside = d.wheelBase * inside / (d.trackWidth[0] * inside + d.wheelBase);
    float steerR, steerL;   // MW wheel angles, rightward positive (wheel 1 right, wheel 0 left)
    if (goingRight) { steerR = inside; steerL = outside; } else { steerL = -inside; steerR = -outside; }
    // moment of inertia about up from U2's world inverse inertia (+0x1B0, 4x4 rows): 1 / (up . Iinv up)
    float inertiaUp = 0.0f;
    {
        const float* m = reinterpret_cast<const float*>(rb + 0x1B0);
        const float u[3] = {up.x, up.y, up.z};
        float q = 0.0f;
        for (int r = 0; r < 3; ++r) for (int c = 0; c < 3; ++c) q += u[r] * m[4 * r + c] * u[c];
        if (q > 1e-9f) inertiaUp = 1.0f / q;
    }
    if (b.simple) {
        // SuspensionSimple::DoWheelForces (PC 0x6AC480): every tyre gets the brake, the rear pair the e-brake; no
        // TuneWheelParams (no drifting, burnout or yaw friction boost)
        for (int i = 0; i < 4; ++i) { b.tires[i].brake = s.brake; if (i >= 2) b.tires[i].ebrake = s.ebrake; }
    } else TuneWheelParams(b, s, rb, inertiaUp);

    float cog[3];
    memcpy(cog, rb + 0x1F0, sizeof(cog));
    const float skidThreshold = *reinterpret_cast<const float*>(0x7A1994);   // U2's skid-flag threshold (0x5A38E0)
    int onGround = 0;
    for (int i = 0; i < 4; ++i) {
        Tire& t = b.tires[i];
        const float* arm = reinterpret_cast<const float*>(arms + 0x10 + 0x30 * i);
        float local[3] = {arm[0] - cog[0], arm[1] - cog[1], arm[2] - cog[2]}, w[3];
        reinterpret_cast<void(__cdecl*)(float*, const BYTE*, const float*)>(kRotate)(w, rb + game::kRbMatrix, local);
        const V3 r{w[0], w[1], w[2]};
        // U2 wheel order: front pair first; which of the two is left comes from the arm
        const bool isLeft = Dot(r, left) > 0.0f;
        float mwAngle = 0.0f;
        if (i < 2) mwAngle = isLeft ? steerL : steerR;
        // wheel forward: the body's forward turned by the wheel angle about up (MW right-positive = U2 left-negative)
        const float a = -mwAngle;
        const V3 fwdW = Unit(Add(Mul(f, cosf(a)), Mul(Cross(up, f), sinf(a))));
        const V3 latW = Unit(Cross(fwdW, up));   // MW lateralNormal (rightward): forward x up in U2's right-handed axes
        const V3 pv = Add(vel, Cross(omega, r));
        float* u2 = reinterpret_cast<float*>(wheels);
        const float load = u2[(0x50 >> 2) + i] * 1000.0f;   // kN -> N
        if (held) {
            if (load > 0.0f) {
                float fv[3] = {up.x * load * 0.001f, up.y * load * 0.001f, up.z * load * 0.001f}, av[3] = {r.x, r.y, r.z};
                reinterpret_cast<void(__thiscall*)(BYTE*, float*, float*)>(kApplyForce)(rb, fv, av);
                ++onGround;
            }
            u2[(0x70 >> 2) + 2 * i] = 0; u2[(0x74 >> 2) + 2 * i] = 0;
            wheels[0xB0 + i] = 0;
        } else if (t.onGround && load > 0.0f) {
            ++onGround;
            const float xspeed = Dot(pv, latW), zspeed = Dot(pv, fwdW);
            // SuspensionSimple on PC (0x6ACBC5..0x6ACBE8 pushes): forward and body speed = the body's local forward speed
            // (State +0x48), steer-drag reduction 0.5 (driver class 3 only: Lerp(0.23, 0.5, catch-up))
            const float traction_force = b.simple ? t.SimpleUpdateLoaded(xspeed, s.localVelZ, s.localVelZ, load, dT, 0.5f)
                                                  : t.UpdateLoaded(xspeed, zspeed, speed, load, dT);
            const float max_traction = fabsf(xspeed / dT * (0.25f * mass));
            const float lat = Clamp(traction_force, -max_traction, max_traction);
            // MW driveForce = UnitCross(lateralNormal, groundNormal) = forward in MW's left-handed axes (x right, y up, z
            // forward); in U2's right-handed axes (z up) the same direction is up x right
            const V3 driveDir = Unit(Cross(up, latW));
            V3 force = Add(Mul(latW, lat), Mul(driveDir, t.longForce));
            force = Mul(force, 0.001f);   // N -> kN
            force = Add(force, Mul(up, load * 0.001f));   // U2's suspension support (U2's pass adds the load along body up)
            float fv[3] = {force.x, force.y, force.z}, av[3] = {r.x, r.y, r.z};
            reinterpret_cast<void(__thiscall*)(BYTE*, float*, float*)>(kApplyForce)(rb, fv, av);
            // U2 effects fields: forces in the wheel frame (kN), slip velocities, skid flag
            u2[(0x70 >> 2) + 2 * i] = t.longForce * 0.001f;
            u2[(0x74 >> 2) + 2 * i] = lat * 0.001f;
            u2[(0x90 >> 2) + 2 * i] = -t.slip;
            u2[(0x94 >> 2) + 2 * i] = xspeed;
            wheels[0xB0 + i] = sqrtf(t.slip * t.slip + xspeed * xspeed) > skidThreshold ? 1 : 0;
        } else {
            if (b.simple) t.SimpleUpdateFree(dT);
            else t.UpdateFree(dT);
            u2[(0x70 >> 2) + 2 * i] = 0; u2[(0x74 >> 2) + 2 * i] = 0;
            wheels[0xB0 + i] = 0;
        }
        u2[(0x20 >> 2) + i] = t.av;   // roll speed (rad/s): U2's engine sound / wheel spin read it
    }
    b.numWheelsOnGround = onGround;
    // -stallprobe (hidden-test diagnostic, B91 live69: cops stalled at full gas, speed flipping 0.0-0.4 m/s): once a body
    // has held gas >= 0.9 under 0.6 m/s for 0.5 s, every pass for 48 passes (8 probes per run)
    static const bool stallProbe = strstr(GetCommandLineA(), "-stallprobe") != nullptr;
    if (stallProbe) {
        static int s_probes = 0;
        b.stallTime = (s.gas >= 0.9f && fabsf(s.localVelZ) < 0.6f && !held) ? b.stallTime + dT : 0.0f;
        if (b.stallPasses == 0 && b.stallTime > 0.5f && !b.stallProbed && s_probes < 8) {   // one probe per body
            b.stallPasses = 48; b.stallProbed = true; ++s_probes;
            const float* bp = reinterpret_cast<const float*>(rb + 0x20);
            Log("STALLPROBE %d body %p start at %.1f %.1f %.1f heading %.2f %.2f, car %p", s_probes, rb, bp[0], bp[1], bp[2], f.x, f.y,
                *reinterpret_cast<void* const*>(nav + 0x34));
        }
        if (b.stallPasses > 0) {
            --b.stallPasses;
            Log("STALL %p sim %d ticks %d dT %.4f vz %+.3f vx %+.3f vup %+.3f | gas %.2f brake %.2f eb %.2f steer %+.2f rev %d | gear %d rpm %.0f "
                "clutch %d shift %.3f drive %.0f | gnd %d%d%d%d load %.0f %.0f %.0f %.0f | torque %.0f %.0f %.0f %.0f | long %.0f %.0f %.0f %.0f "
                "| lat %.0f %.0f %.0f %.0f | slip %+.2f %+.2f %+.2f %+.2f | av %.2f %.2f %.2f %.2f | allow %d%d%d%d lock %d%d%d%d",
                rb, sim, ticks, dT, s.localVelZ, s.localVelX, Dot(vel, up), s.gas, s.brake, s.ebrake, s.steer, int(reverseWanted),
                b.engine.gear - 1, b.engine.rpm, int(b.engine.clutch.state), b.engine.gearShiftTimer, b.engine.driveTorque,
                int(b.tires[0].onGround), int(b.tires[1].onGround), int(b.tires[2].onGround), int(b.tires[3].onGround),
                b.tires[0].load, b.tires[1].load, b.tires[2].load, b.tires[3].load, b.tires[0].driveTorque, b.tires[1].driveTorque,
                b.tires[2].driveTorque, b.tires[3].driveTorque, b.tires[0].longForce, b.tires[1].longForce, b.tires[2].longForce,
                b.tires[3].longForce, b.tires[0].latForce, b.tires[1].latForce, b.tires[2].latForce, b.tires[3].latForce,
                b.tires[0].slip, b.tires[1].slip, b.tires[2].slip, b.tires[3].slip, b.tires[0].av, b.tires[1].av, b.tires[2].av,
                b.tires[3].av, int(b.tires[0].allowSlip), int(b.tires[1].allowSlip), int(b.tires[2].allowSlip), int(b.tires[3].allowSlip),
                int(b.tires[0].brakeLocked), int(b.tires[1].brakeLocked), int(b.tires[2].brakeLocked), int(b.tires[3].brakeLocked));
        }
    }
    // -mwchassislog (hidden-test diagnostic): every cop body twice a second
    static const bool periodic = strstr(GetCommandLineA(), "-mwchassislog") != nullptr;
    if (periodic && b.simTime - b.lastLog >= 0.5) {
        b.lastLog = b.simTime;
        float lsum = 0, fsum = 0;
        for (auto& t : b.tires) { lsum += t.load; fsum += t.longForce; }
        Log("MWCH %p speed %.1f km/h fwd %.1f gas %.2f brake %.2f steer %+.2f held %d | gear %d rpm %.0f shift %.2f clutch %d boost %.2f "
            "drive %.0f Nm | traction %.2f %.2f %.2f %.2f slip %+.1f %+.1f %+.1f %+.1f | long sum %.0f N (%.1f m/s2), load sum %.0f N, "
            "max slip %.2f, onground %d", rb, speed * 3.6f, s.localVelZ, s.gas, s.brake, s.steer, int(held), b.engine.gear - 1, b.engine.rpm,
            b.engine.gearShiftTimer, int(b.engine.clutch.state), b.engine.inductionBoost, b.engine.driveTorque, b.tires[0].traction,
            b.tires[1].traction, b.tires[2].traction, b.tires[3].traction, b.tires[0].slip, b.tires[1].slip, b.tires[2].slip,
            b.tires[3].slip, fsum, fsum / mass, lsum, max_slip, onGround);
    }
    return true;
}

void AfterYaw(unsigned char* body) {
    auto it = g_bodies.find(body);
    if (it == g_bodies.end()) return;
    float* torque = reinterpret_cast<float*>(body + 0x120);
    for (int k = 0; k < 3; ++k) torque[k] += it->second.driftTorque[k];
}

void ProbeLog(const unsigned char* body) {
    auto it = g_bodies.find(body);
    if (it == g_bodies.end()) return;
    const Body& b = it->second;
    Log("STEPMW gear %d rpm %.0f clutch %d shift %.3f drive %.0f Nm | av %.1f %.1f %.1f %.1f | traction %.2f %.2f %.2f %.2f | "
        "long %.0f %.0f %.0f %.0f N | slip %+.2f %+.2f %+.2f %+.2f | locked %d%d%d%d", b.engine.gear - 1, b.engine.rpm,
        int(b.engine.clutch.state), b.engine.gearShiftTimer, b.engine.driveTorque, b.tires[0].av, b.tires[1].av, b.tires[2].av,
        b.tires[3].av, b.tires[0].traction, b.tires[1].traction, b.tires[2].traction, b.tires[3].traction, b.tires[0].longForce,
        b.tires[1].longForce, b.tires[2].longForce, b.tires[3].longForce, b.tires[0].slip, b.tires[1].slip, b.tires[2].slip,
        b.tires[3].slip, int(b.tires[0].brakeLocked), int(b.tires[1].brakeLocked), int(b.tires[2].brakeLocked),
        int(b.tires[3].brakeLocked));
}

}  // namespace mwchassis
