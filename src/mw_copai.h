// Most Wanted's pursuit vehicle controllers (speed.exe), ported for the mod's cop driver.
//
// MW's pursuit AI class (vtable around 0x8923C0, update 0x4293D0; ctor base 0x43ADA0) does not use the generic
// AIVehicle::DoSteering 0x415290 / DoGasBrake 0x408430: its slots hold 0x42A390 (PID steering with an adaptive gain
// tuner) and 0x42A0B0 (integrating gas/brake on a PID of the speed error). Objects, as built by 0x43ADA0:
//   +0x73C  heading PID      0x403E50(5, 5, 30)
//   +0x740  velocity PID     0x403E50(5, 5, 30)   (weighted by 0.0 in 0x42A390: no effect, not ported)
//   +0x744  speed PID        0x403E50(4, 4, 30)
//   +0x748  steering output  0x4099E0(0, 0.1) / vt 0x890DF4: 3 inputs (+0xAC), gains (+0x58), gain limits
//           (+0x24 + 8i), tuner rates 1e-5 (+0x48), thresholds 0.01 (+0x3C), period 0.1 s (+0x20)
//   +0x750  gas/brake state (-1 brake .. +1 gas)
#pragma once
#include <math.h>
#include "mw_copphysics.h"
#include "wroad.h"

namespace mwai {

// 0x653B10: running mean of the last `cap` values (ring buffer; +5 cap, +6 count, +7 index, +8 sum, +0xC mean).
struct Avg {
    int cap = 5, count = 0, idx = 0;
    float sum = 0, mean = 0, buf[8] = {};
    void Add(float v) {
        if (count < cap) ++count;
        sum += v;
        sum -= buf[idx];
        buf[idx] = v;
        mean = sum / float(count);
        if (++idx >= cap) idx = 0;
    }
};

// 0x653D10 (built by 0x65C5A0(window, 45): cap = window * 45 + 0.5): mean of the values from the last `window`
// seconds.
struct TimeAvg {
    int cap = 5, count = 0, idx = 0, tail = 0;
    float sum = 0, mean = 0, window = 0.1f, vals[8] = {}, times[8] = {};
    void Add(float v, float t) {
        if (vals[idx] == 0.0f && times[idx] == 0.0f) ++count;
        else sum -= vals[idx];
        sum += v;
        vals[idx] = v;
        times[idx] = t;
        while (t - times[tail] > window) {
            if (times[tail] > 0.0f) { sum -= vals[tail]; vals[tail] = 0; times[tail] = 0; --count; }
            if (++tail >= cap) tail = 0;
        }
        mean = count ? sum / float(count) : 0.0f;
        if (++idx >= cap) idx = 0;
    }
};

// PID error tracker (ctor 0x403E50(n, n, 30), update 0x653E20(error, dt, 0, 0)): +0x00 dt, +0x28 integral and
// +0x50 derivative samples, +0x78 scale, +0x7C error, +0x80 previous error.
struct Pid {
    Avg dt, in, de;
    float scale = 30.0f, e = 0, prev = 0;
    void Init(int n) { dt.cap = in.cap = de.cap = n; }
    void Update(float err, float step) {
        prev = e;
        float d = err - prev;
        e = err;
        dt.Add(step);
        in.Add((0.5f * d + prev) * step);   // 0x8933D4
        de.Add(d / step);
    }
    float Integral() const {   // 0x403F40
        return in.count ? float(in.count) * in.sum / (scale * dt.sum) : 0.0f;
    }
};

// 0x6533B0: table over speed (0x8EB5A8/BC/D0: 10 values, x0 0, 1 / step 0.05625).
inline float SpeedTable(const float* v, float x) {
    float f = (x - 0.0f) * 0.05625f;
    int i = int(f);   // 0x7C4B80 truncates
    if (i < 0 || !(f >= 0.0f)) return v[0];
    if (i >= 9) return v[9];
    float fi = float(i);
    if (f < fi) fi -= 1.0f;
    float a = f - fi;
    return (1.0f - a) * v[i] + a * v[i + 1];
}
constexpr float kGainP[10] = {0.328f, 0.22f, 0.148f, 0.115f, 0.09f, 0.074f, 0.057f, 0.049f, 0.043f, 0.04f};    // 0x8EB5A8
constexpr float kGainD[10] = {0.0f, 0.0758f, 0.0758f, 0.0738f, 0.0604f, 0.047f, 0.047f, 0.0403f, 0.0403f, 0.0403f};   // 0x8EB5BC
constexpr float kGainI[10] = {0.21f, 0.244f, 0.267f, 0.29f, 0.305f, 0.321f, 0.328f, 0.336f, 0.341f, 0.344f};   // 0x8EB5D0

// 0x653790 on the graph at 0x90D840 (static ctor at 0x8842E8: 10 points from 0x8EB510): the heading error's wanted
// rate of change (deg/s) for a heading error (deg).
inline float WantedErrorRate(float deg) {
    static const float pts[10][2] = {{0, 0}, {3, -1}, {6, -2.05f}, {9, -3.5f}, {12, -4.94f}, {15, -6.14f}, {18, -7.35f},
                                     {21, -8.55f}, {24, -9.4f}, {27, -10.0f}};
    if (deg <= pts[0][0]) return pts[0][1];
    if (deg >= pts[9][0]) return pts[9][1];
    for (int i = 0; i < 9; ++i)
        if (deg >= pts[i][0] && deg < pts[i + 1][0])
            return (deg - pts[i][0]) / (pts[i + 1][0] - pts[i][0]) * (pts[i + 1][1] - pts[i][1]) + pts[i][1];
    return pts[0][1];
}

// Steering output object (+0x748): 0x409B40 output, 0x423580 tuner.
struct SteerOut {
    float in[3] = {}, gain[3] = {};
    // gain limits for a non-traffic driver (0x43ADA0: Kp 0.4..1, Ki 0.01..0.1, Kd 0.1..0.4)
    float lo[3] = {0.4f, 0.01f, 0.1f}, hi[3] = {1.0f, 0.1f, 0.4f};
    TimeAvg tuneAvg[3], errRate;
    float lastErr = 0;   // +0x70
    float Output() const {   // 0x409B40 (input bounds +-99999)
        float s = 0;
        for (int i = 0; i < 3; ++i) s += fminf(fmaxf(in[i], -99999.0f), 99999.0f) * gain[i];
        return s;
    }
    // 0x423580(err, dt): every 0.1 s (+0x20) the next of the three gains steps along the measured gradient of the
    // error's rate (+0x80 = errRate mean) over that gain's recent steps, rate 1e-5 (+0x48), when its input is at
    // least 0.01 (+0x3C); clamped to its limits.
    void Tune(float err, float dt, float now) {
        int i = int(now / 0.1f) % 3;
        float r = 0;
        if (fabsf(in[i]) >= 0.01f) {
            float m = tuneAvg[i].mean, v = errRate.mean, sens;   // 0x409C40
            if (fabsf(m) > 1e-9f) sens = fminf(fmaxf(v / m, -1000.0f), 1000.0f);
            else sens = fabsf(v) <= 0.001f ? 0.0f : v > 0.0f ? 1.0f : -1.0f;
            r = -(sens * 1e-5f * err);   // 0x417EE0 mode 0
            gain[i] = fminf(fmaxf(gain[i] + r * dt, lo[i]), hi[i]);
        }
        tuneAvg[i].Add(r, now);
        for (int k = 0; k < 3; ++k) if (k != i) tuneAvg[k].Add(0.0f, now);
        errRate.Add((err - lastErr) / fmaxf(dt, 0.001f), now);
        lastErr = err;
    }
};

struct PursuitDriver {
    Pid head, speed;
    SteerOut out;
    float gasState = 0;   // +0x750
    float lastI = 0, lastD = 0, lastP = 0;   // test log (-gaslog): the last GasBrake terms
    bool init = false;
    void Init() { head.Init(5); speed.Init(4); init = true; }

    // 0x42A390. heading (hx, hy) and direction to the seek point (dx, dy) flat and normalised; speed3d = rigid body
    // speed, fwdSpeed = speed along the heading, want = wanted speed (+0x84), now = sim clock (s). Returns the wheel
    // fraction (-1..1; + = towards a target on the left).
    float Steer(float hx, float hy, float dx, float dy, float speed3d, float fwdSpeed, float want, bool reversing,
                float dt, float now) {
        if (!init) Init();
        if (want == 0.0f && speed3d < 1.0f) return 0.0f;
        float e = asinf(fminf(fmaxf(hx * dy - hy * dx, -1.0f), 1.0f));
        head.Update(e, dt);
        float p = head.e;
        float in = fminf(fmaxf(head.Integral(), -0.5f), 0.5f);
        float d = fminf(fmaxf(head.de.mean, -10.0f), 10.0f);
        float dSigned = p * d < 0.0f ? -fabsf(d) : fabsf(d);
        out.in[0] = p; out.in[1] = in; out.in[2] = d;
        float g = WantedErrorRate(fabsf(p * 57.29578f));
        out.Tune(dSigned * 57.29578f - g, dt, now);
        if (speed3d < 10.0f) {   // 0x890BF8
            out.gain[0] = SpeedTable(kGainP, speed3d);
            out.gain[1] = SpeedTable(kGainI, speed3d);
            out.gain[2] = SpeedTable(kGainD, speed3d);
        }
        float frac = out.Output() / (45.0f / 360.0f * 6.2831855f);   // chassis max steering (STEERING 1.0 x 45 deg)
        if (reversing) frac = fwdSpeed >= 0.0f ? 0.0f : frac >= 0.0f ? -1.0f : 1.0f;
        return fminf(fmaxf(frac, -1.0f), 1.0f);
    }

    // 0x42A0B0: gas/brake state integrated from the speed error PID. Returns -1 (full brake) .. +1 (full gas).
    float GasBrake(float fwdSpeed, float want, bool reversing, float dt) {
        if (!init) Init();
        float err = fwdSpeed - want;
        speed.Update(err, dt);
        if (want < 0.5f) gasState = -1.0f;                           // 0x890634
        else if (reversing) gasState = fwdSpeed > 1.0f ? -1.0f : 1.0f;
        else if (fwdSpeed < -1.0f) gasState = -1.0f;                // 0x890DA8
        else {
            lastI = fminf(fmaxf(speed.Integral(), -5.0f), 5.0f) * -0.01f;   // 0x890810
            lastD = fminf(fmaxf(speed.de.mean, -10.0f), 10.0f) * -0.1f;    // 0x891698
            lastP = err * -0.4f;                                          // 0x890808
            gasState += lastI + lastD + lastP;
        }
        gasState = fminf(fmaxf(gasState, -1.0f), 1.0f);
        return gasState;
    }
};

// AIActionPursuitOffRoad's record of the target's speed (action +0x60: 16 samples 0.125 s apart (0x890F14), +0xA4 last
// value, +0xA8 time since the last sample, +0xAC index). Add = 0x41CF40, Get = 0x41D130 (the speed `t` seconds ago).
struct SpeedHistory {
    float buf[16] = {}, last = 0, acc = 0;
    unsigned idx = 0;
    void Reset(float v) {   // AIActionPursuitOffRoad begin (0x412200)
        for (float& b : buf) b = v;
        last = v; acc = 0; idx = 0;
    }
    void Add(float v, float dt) {
        int n = int((acc + dt) / 0.125f);
        for (int k = 1; k <= n; ++k) {
            idx = (idx + 1) & 15;
            buf[idx] = (v - last) * (float(k) * 0.125f - acc) * (1.0f / dt) + last;
        }
        last = v;
        acc = (dt - float(n) * 0.125f) + acc;
    }
    float Get(float t) const {
        if (t <= acc) {
            if (acc < 1e-4f) return last;   // 0x891218
            float b = buf[idx & 15];
            return (last - b) * ((acc - t) / acc) + b;
        }
        unsigned m = unsigned(int((t - acc) / 0.125f)) + 1;
        if (m > 15) return buf[(idx + 1) & 15];
        unsigned j = idx - m;
        float v0 = buf[j & 15], v1 = buf[(j + 1) & 15];
        return ((float(m) * 0.125f - t) + acc) * (v1 - v0) * 8.0f + v0;   // 0x890DBC
    }
};

// pursuitlevels SpeedReactionTime, heat_01..heat_10 (attributes.bin)
constexpr float kSpeedReactionTime[10] = {1.75f, 1.5f, 0.75f, 0.5f, 0.1f, 0.1f, 0.5f, 0.0f, 0.0f, 0.0f};

struct V3 { float x, y, z; };
inline V3 operator+(V3 a, V3 b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
inline V3 operator-(V3 a, V3 b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
inline V3 operator*(V3 a, float k) { return {a.x * k, a.y * k, a.z * k}; }
inline float Dot(V3 a, V3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
inline float Len(V3 a) { return sqrtf(Dot(a, a)); }

// 0x420400, the off-road action's wanted travel (a velocity, m/s) for a suspect without a valid road navigator (the
// branch MW takes when the target's two navigators (AIVehicle vt+0xB4/+0xB8, +0x50) aren't valid): the cop's slot
// (suspect + formation offset along/across the suspect's direction) as the suspect is now and 1 s on, the suspect's
// velocity scaled to its speed SpeedReactionTime ago (`reacted`), the gap to the slot along that velocity scaled up
// (1.8, 0x891074) when the slot is ahead and down (max(0.2 reacted, 5.56 m/s) / gap, 0x890864/0x891334) when behind.
// The 0xB8211FAF blend (aivehicle layout +0, 0.0 for the cops) drops out. Coordinates: z up (MW's y).
inline V3 OffRoadTravel(V3 car, V3 suspect, V3 suspectVel, V3 suspectFacing, float offsetSide, float offsetAlong, float reacted) {
    float vl = Len(suspectVel);
    V3 f = vl >= 1.0f ? suspectVel * (1.0f / vl) : suspectFacing;   // 0x89096C
    float fl = Len(f);
    if (fl > 1e-5f) f = f * (1.0f / fl);
    V3 r = {f.y, -f.x, 0};
    float rl = Len(r);
    if (rl > 1e-5f) r = r * (1.0f / rl);
    V3 off = f * offsetAlong + r * offsetSide;
    V3 q = suspect + off, e = suspect + suspectVel + off;
    V3 w = e - q;
    float wl = Len(w);
    if (wl > 1e-5f) { w = w * (reacted / wl); wl = reacted; }   // 0x8910CC
    V3 rel = q - car;
    float d = Len(rel);
    if (d > 1e-5f) {
        float proj = Dot(rel, f) / d;
        float k = fminf(fmaxf(reacted * 0.2f, 5.5555558f) / d, 1.0f);
        float a = fminf(fmaxf(proj * 10.0f, -1.0f), 1.0f);   // 0x890BF8
        a = (a + 1.0f) * 0.5f;
        float blend = a * 1.8f + (1.0f - a) * k;
        if (wl >= 1e-5f) {
            float t = Dot(rel, w) / (wl * wl);
            V3 along = w * t;
            rel = along * blend + (rel - along);
        }
    }
    return rel + w;
}

// ---- AIActionRace's speed model (execute 0x428720) for a pursuing cop ----------------------------------------------
// The cop's own figures are its MW car's (mw_copphysics.h kCopPlanners, generated per cop model).

// 0x6533B0 on a table of n values from x0, 1/step `inv`.
inline float Table(const float* v, int n, float x0, float inv, float x) {
    float f = (x - x0) * inv;
    int i = int(f);
    if (i < 0 || !(f >= 0.0f)) return v[0];
    if (i >= n - 1) return v[n - 1];
    float fi = float(i);
    if (f < fi) fi -= 1.0f;
    float a = f - fi;
    return (1.0f - a) * v[i] + a * v[i + 1];
}
inline float Table2(float v0, float v1, float x) { float v[2] = {v0, v1}; return Table(v, 2, 0.0f, 1.0f, x); }

// IVehicleAI vt+0x78 (0x4223E0): the car's acceleration at speed v (0x673810's table, 10 values over 0..top speed).
inline float CopAccelAt(const CopPlanner& c, float v) { return Table(c.accel, 10, 0.0f, 9.0f / c.top, fabsf(v)); }
inline float CopAccelAt(float v) { return CopAccelAt(kCopPlanners[0], v); }   // copmidsize

// AIActionRace::ComputePotentials (0x428450; nfsmw AI/Actions/AIActionRace.cpp): mStartGrip / mEndGrip / mTopSpeed =
// Lerp(lowest over the players starting from the cop's own (GripTor / SpeedTor min), the cop's own, mPerformanceBias).
// The bias is Default() = 0 outside career races (pursuits in free roam), so each is min(cop, player). GripTor:
// StartGrip = min(tires STATIC_GRIP front, rear), EndGrip = StartGrip x (1 + AerodynamicDownforce(top speed) / MASS / g).
// The player's side is filled by pursuit.cpp RacePotentialsNow (U2 stand-ins named there).
struct RacePotentials {
    const CopPlanner* cop = &kCopPlanners[0];   // the unit's own MW car (mw_copphysics.h kCopPlanners)
    float startGrip = kCopGripA, endGrip = kCopGripB, top = kCopTopSpeed;
    explicit RacePotentials(const CopPlanner& c) : cop(&c), startGrip(c.gripA), endGrip(c.gripB), top(c.top) {}
};

// 0x407940: cornering speed for curvature k with grip a + slope*v (in g), at most vmax.
inline float CornerSpeed(float k, float a, float slope, float vmax) {
    float f = slope * 9.8f;   // 0x890D58
    k = fabsf(k);
    float s = sqrtf(k * a * 39.2f + f * f) + f;   // 0x890D5C
    float den = s / fmaxf(vmax, 0.1f);           // 0x890CD4
    if (den <= k + k) den = k + k;
    return s / den;
}

// 0x778910: the navigator path's curvature - the length-weighted mean of its points' signed curvature, each clamped to
// +-wroad::kCurvatureClamp, from the current point to the end; absolute value. (MW's lane-change term isn't ported: no
// lanes.) curv[i] is point i's curvature, len[i] the length of the stretch ending at point i.
inline float PathCurvature(const float* curv, const float* len, int n) {
    float sum = 0, total = 0, prev = 0;
    for (int i = 0; i < n; ++i) {
        float c = fminf(fmaxf(curv[i], -wroad::kCurvatureClamp), wroad::kCurvatureClamp);
        if (i > 0) { sum += (c + prev) * 0.5f * len[i]; total += len[i]; }
        prev = c;
    }
    return total > 0.0f ? fabsf(sum / total) : 0.0f;
}

// 0x4141D0, the branch of a cop chasing its pursuit target (Race +0x64 set, +0x66 clear, not traffic): the speed that
// keeps it on the suspect's line ahead (`target` = the suspect's predicted point, IVehicleAI vt+0xA8), blended towards
// MAXIMUM_AI_SPEED when far or off the suspect's road direction, capped by the road's cornering speed.
// skill = IVehicleAI vt+0xCC (AIVehicleCopCar: 1.0, 0x4334E0), corner input curvature = 0x778910.
// jerk = IPursuit::GetIsAJerk (nfsmw AIActionRace.cpp GetDesiredSpeed): distant_cop_speed x 1.1, TopSpeedMultiplier x 1.2.
// maxAiKmh / topMult = the unit's own aivehicle MAXIMUM_AI_SPEED (km/h, [[vt+0x94]+8]+8 x 0x89098C) and TopSpeedMultiplier
// (0xEC57E16B), read from its vehicle's attributes (L32, 2026-11-17: were copmidsize's 280 / 1.6 for every unit).
inline float RaceWantedSpeed(V3 car, V3 carFwd, V3 navPoint, V3 suspect, float suspectSpeed, V3 target, V3 suspectRoadDir,
                             float curvature, float skill, const RacePotentials& pot, float maxAiKmh, float topMult,
                             bool jerk = false) {
    auto norm = [](V3 v) { float l = Len(v); return l > 1e-6f ? v * (1.0f / l) : v; };
    const float maxSpeed = maxAiKmh * 0.27777779f * (jerk ? 1.1f : 1.0f);   // aivehicle MAXIMUM_AI_SPEED x 0x89098C (x 0x8910C4)
    V3 d = norm(target - suspect), toNav = norm(navPoint - car), tdir = norm(suspectRoadDir);
    V3 rel = car - suspect;
    float along = Dot(rel, d);
    float catchUp = suspectSpeed - along * (along > 0.0f ? 0.27777779f : 0.5555556f);   // 0x89098C / 0x8910C8
    catchUp = fminf(fmaxf(catchUp, 2.7777779f), maxSpeed);
    float brake = along > 0.0f ? along * 0.1388889f - suspectSpeed : maxSpeed;          // 0x8910C0
    brake = fminf(fmaxf(brake, 11.111112f), maxSpeed);
    float w = fminf(fmaxf(Dot(carFwd, d) + 0.5f, 0.0f), 1.0f);
    float blend = brake + (catchUp - brake) * w;
    float lat = Len(rel - d * along) * 2.5f;                                              // 0x890D34
    float al = along > 0.0f ? along * 0.5f : along;
    float close = fminf(fmaxf(1.0f - (sqrtf(al * al + lat * lat) - 150.0f) * 0.0066666668f, 0.0f), 1.0f);   // 0x8910BC/B8
    float align = fminf(fmaxf(fabsf(Dot(tdir, toNav)) + 0.2f, 0.0f), 1.0f);
    float m = align * close;
    float speed = fminf(fmaxf((1.0f - m) * maxSpeed + m * blend, 0.0f), maxSpeed);
    float corner = CornerSpeed(curvature, pot.startGrip, (pot.endGrip - pot.startGrip) / pot.top, pot.top);
    float v = fminf(speed, corner);
    float result = Table2(0.85f, 1.0f, skill) * topMult * (jerk ? 1.2f : 1.0f) * v;   // 0x8EB3BC x aivehicle TopSpeedMultiplier
    if (speed > 0.0f && speed < result) result = speed;
    return result;
}

// AIActionRam (vt 0x8913EC, the formation goals' first action) travel: 0x4135F0 places the goal's offset B in the
// suspect's frame - along its velocity when it moves at 1.39 m/s or more (0x891080, rigid body vt+0x30), else its facing
// (+0x20); right = the horizontal perpendicular - and 0x413AB0 leads it: when the suspect moves over 0.01 m/s
// (0x890DC4), by 0.7 (0x89107C) x the time the suspect needs to cover the gap along its velocity, then 1 s of its
// velocity on top; travel = that point - the unit.
// 0x767400: segment/circle intersection (horizontal U2 x/y replaces MW x/z). PullOver uses only the hit flag.
inline bool PullOverCircleHit(V3 a, V3 b, float radius) {
    const float rr = radius * radius;
    if (a.x * a.x + a.y * a.y < rr && b.x * b.x + b.y * b.y < rr) return true;
    const float dx = b.x - a.x, dy = b.y - a.y, aa = dx * dx + dy * dy;
    if (aa == 0.0f) return true;
    const float bb = 2.0f * (dx * a.x + dy * a.y);
    const float disc = bb * bb - 4.0f * aa * (a.x * a.x + a.y * a.y - rr);
    if (disc < 0.0f) return false;
    const float root = sqrtf(disc), scale = 1.0f / (aa + aa);
    const float t0 = (-bb - root) * scale, t1 = (root - bb) * scale;
    return (t0 >= 0.0f && t0 <= 1.0f) || (t1 >= 0.0f && t1 <= 1.0f);
}

inline V3 RamTravel(V3 car, V3 suspect, V3 suspectVel, V3 suspectFacing, float bSide, float bAlong,
                    bool pullOver = false, bool* redirected = nullptr) {
    if (redirected) *redirected = false;
    float vl = Len(suspectVel);
    V3 f = vl >= 1.3888889f ? suspectVel : suspectFacing;
    float fl = Len(f);
    if (fl > 1e-6f) f = f * (1.0f / fl);
    V3 r = {f.y, -f.x, 0};
    float rl = Len(r);
    if (rl > 1e-6f) r = r * (1.0f / rl);
    const V3 offset = r * bSide + f * bAlong;
    V3 g = suspect + offset;
    // B5 editor: Codex. MW 0x4137CA..0x413A7D: PullOver must not aim straight across the suspect's
    // inner circle. This is a geometric circle test, not a world raycast. PIT/Ram keep their original target.
    if (pullOver) {
        const V3 d = suspect - car, original = d + offset;
        const float offsetLen = hypotf(offset.x, offset.y), gap = hypotf(d.x, d.y);
        const float radius = fminf(offsetLen, gap) - 0.2f; // 0x890864
        if (radius > 0.1f && PullOverCircleHit(d * -1.0f, offset, radius)) { // 0x890CD4
            V3 side = {-d.y, d.x, 0.0f};
            side = side * (offsetLen * 2.1f / Len(side)); // 0x891084; radius > .1 guarantees nonzero gap
            V3 a = d + side, b = d - side;
            const float reach = hypotf(original.x, original.y);
            a = a * (reach / Len(a));
            b = b * (reach / Len(b));
            // 0x4100A0 = 3D distance; choose the candidate nearer the original car-to-slot displacement.
            g = suspect + (Len(b - original) < Len(a - original) ? b : a);
            if (redirected) *redirected = true;
        }
    }
    if (vl > 0.01f) g = g + suspectVel * (0.7f * Dot(suspectVel, g - car) / (vl * vl));
    return g + suspectVel - car;
}

// 0x4141D0, the branch of a unit on AIGoalFleePursuit (AIActionRace +0x66 set, begin 0x42EF90): the road's cornering
// speed 0x407940 with the grip's speed slope scaled by table 0x8EB420 {0.36, 0.9} at skill, then x 0x8EB3BC (skill) x
// TopSpeedMultiplier (x 1.2 behind GetIsAJerk: a fleeing unit keeps its pursuit, StartFlee only swaps the goal).
// (No catch-up and no clamp: the branch leaves its speed at -1, 0x4141E5.)
inline float FleeWantedSpeed(float curvature, float skill, const RacePotentials& pot, float topMult, bool jerk = false) {
    float slope = (pot.endGrip - pot.startGrip) * Table2(0.36f, 0.9f, skill) / pot.top;
    return Table2(0.85f, 1.0f, skill) * topMult * (jerk ? 1.2f : 1.0f) * CornerSpeed(curvature, pot.startGrip, slope, pot.top);
}

// AIActionRace 0x428844..0x428A0B, the route goal of a fleeing unit: suspect + u x -500 (0x891650), u = the unit
// direction from the unit to the suspect when they are over 50 m (0x890DD0) apart, else the suspect's linear velocity
// (simable vt+0x68; its rigid body's forward vt+0x34 when that is under 1e-5, 0x8910CC) - unnormalised, so up close the
// goal lies speed x 500 m back along the suspect's way. (vt+0x68 = linear velocity: the same code's fallback without a
// player, 0x409EF0, reads the target's rigid-body velocity vt+0x24.) The previous goal is kept while the new one lies
// within 60 m (0x8905F8) of it and it is still over 450 m (0x89164C) from the suspect.
inline V3 FleeGoal(V3 unit, V3 suspect, V3 suspectVel, V3 suspectFwd, const V3* prev) {
    V3 d = suspect - unit;
    float l = Len(d);
    V3 u = l > 50.0f ? d * (1.0f / l) : Len(suspectVel) < 1e-5f ? suspectFwd : suspectVel;
    V3 g = suspect + u * -500.0f;
    if (prev && Len(g - *prev) <= 60.0f && Len(suspect - *prev) > 450.0f) g = *prev;
    return g;
}

// 0x422080 (AIActionRace::GetPotentialAcceleration) for a cop (no NOS, not traffic): Lerp(lowest acceleration at v
// over the players starting from the cop's own (AccelTor min), the cop's own, mPerformanceBias 0 in free roam) =
// min(cop, player) x table 0x8EB3E4 (skill) x the unit's AccelerationMultiplier (x1.5 behind GetIsAJerk: the caller's accelMult)
// + the slope term -9.81 x forward up (simulated cars). In free roam MW's result is the cop's own figure (live76 note in
// pursuit.cpp): the caller passes playerAccel -1. (The x table 0x8EB40C factor behind the unidentified interface
// 0x405240, mCheater's catch-up, is 1 at rest.) playerAccel < 0: no player figures, the cop's own alone.
inline float RaceAccel(const CopPlanner& cop, float v, float skill, float playerAccel, float accelMult, float fwdUp) {
    float a = CopAccelAt(cop, v);
    if (playerAccel >= 0.0f) a = fminf(a, playerAccel);
    return fmaxf(a * accelMult * Table2(0.65f, 1.0f, skill) - 9.81f * fwdUp, 0.0f);
}

// Race's speed ramp (+0x58) towards the wanted speed (+0x5C), 0x428D14..0x428E96: speed is the car's forward speed,
// accelNow its change since the last update (+0x78), accel = RaceAccel(max(ramp, speed)).
inline void RaceRamp(float& ramp, float wanted, float speed, float accelNow, float accel, float skill, float dt) {
    if (accelNow < 0.0f && ramp < wanted && ramp > speed) ramp += fminf(accelNow + accel, 0.0f) * dt;
    if (ramp < wanted) {
        float t = wanted > 1e-6f ? fminf(fmaxf(ramp / wanted, 0.0f), 1.0f) : 0.0f;   // 0x401AE0(ramp, 0, wanted)
        float x = accel - powf(t, skill * 0.5f + 1.5f) * accelNow;                   // 0x890D44, pow 0x7C45F0
        x = fmaxf(fminf(x, accel), 0.0f);
        ramp += x * dt;
    }
    ramp = fmaxf(fminf(ramp, wanted), 0.0f);
}

// 0x40A5E0: the off-road action's speed ramp (+0xB0): follows the car's own speed, rising by `accel` per second at
// most, capped at `cap`.
inline void SpeedRamp(float& ramp, float speed, float cap, float accel, float dt) {
    float v;
    if (speed <= 0.0f) {
        if (ramp < speed) {
            float k = 0.72f * (ramp - speed);   // 0x890E0C
            k = k * k * dt;
            if (k < -1.0f) k = -1.0f;
            ramp = (ramp - speed) * k + ramp;
        }
        v = fminf(ramp, speed) - accel * dt;
        ramp = v;
        v = -v;
    } else {
        if (speed < ramp) {
            float k = 0.72f * (ramp - speed);
            k = k * k * dt;
            if (k > 1.0f) k = 1.0f;
            ramp = ramp - (ramp - speed) * k;
        }
        v = fmaxf(ramp, speed) + accel * dt;
        ramp = v;
    }
    ramp = fminf(v, cap);
}

// ---- avoidance (AIActionPursuitOffRoad 0x427040, AIActionRam 0x427C40) ----

// 0x40A430: a vehicle as a capsule from its half-extents (vehicle vt+0x10) and matrix (vt+4): the segment runs along
// the longer of its length and width axes, half-length a - b^2/a (a = the longer, b = the shorter half-extent), radius
// sqrt((b^2/a)^2 + b^2), centred on the vehicle's position.
struct Capsule { V3 a, b; float r; };
inline Capsule MakeCapsule(V3 pos, V3 fwd, V3 side, float halfLen, float halfWid) {
    V3 axis = halfLen > halfWid ? fwd : side;
    float a = fmaxf(halfLen, halfWid), b = fminf(halfLen, halfWid);
    float k = b * b / a, h = a - k;
    return {pos + axis * h, pos - axis * h, sqrtf(k * k + b * b)};
}

// 0x409F90: the vector between the closest points of two segments (from q's to p's). A generic geometry routine;
// written here as the standard clamped segment-segment closest-point solution.
inline V3 SegmentGap(V3 p0, V3 p1, V3 q0, V3 q1) {
    V3 d1 = p1 - p0, d2 = q1 - q0, r = p0 - q0;
    float a = Dot(d1, d1), e = Dot(d2, d2), f = Dot(d2, r), s = 0, t = 0;
    if (a <= 1e-8f && e <= 1e-8f) return r;
    if (a <= 1e-8f) t = fminf(fmaxf(f / e, 0.0f), 1.0f);
    else {
        float c = Dot(d1, r);
        if (e <= 1e-8f) s = fminf(fmaxf(-c / a, 0.0f), 1.0f);
        else {
            float b = Dot(d1, d2), den = a * e - b * b;
            s = den > 1e-8f ? fminf(fmaxf((b * f - c * e) / den, 0.0f), 1.0f) : 0.0f;
            t = (b * s + f) / e;
            if (t < 0.0f) { t = 0.0f; s = fminf(fmaxf(-c / a, 0.0f), 1.0f); }
            else if (t > 1.0f) { t = 1.0f; s = fminf(fmaxf((b - c) / a, 0.0f), 1.0f); }
        }
    }
    return (p0 + d1 * s) - (q0 + d2 * t);
}

// 0x418A50: one vehicle's push on the unit. Static part (0x40A390): gap x (rA + rB)^2 / max(|gap|^3, 0.1). Scale M =
// p4, or when the two centres come closest more than 0.05 s from now (0x890EA8; t = -(dp . dv) / |dv|^2, |dv|^2 not
// within 1e-5), p4 + p5 / (|gap at t|^2 x 0.5 + t)^2. The push is then scaled by min(M, 44.44 / |push|) (0x891104),
// none when |push| <= 1e-5.
inline V3 CarPush(const Capsule& self, V3 selfVel, const Capsule& other, V3 otherVel, float p4, float p5) {
    V3 gap = SegmentGap(self.a, self.b, other.a, other.b);
    float g2 = Dot(gap, gap), g3 = sqrtf(g2) * g2;
    if (g3 <= 0.1f) g3 = 0.1f;   // 0x890CD4
    float rr = (self.r + other.r) * (self.r + other.r);
    V3 F = gap * (rr / g3);
    float M = p4;
    V3 cs = (self.a + self.b) * 0.5f, co = (other.a + other.b) * 0.5f;
    V3 dv = selfVel - otherVel;
    float dv2 = Dot(dv, dv);
    if (dv2 > 1e-5f || dv2 < -1e-5f) {   // 0x8910CC / 0x891108
        float t = -Dot(cs - co, dv) / dv2;
        if (t > 0.05f) {
            V3 at = (cs + selfVel * t) - (co + otherVel * t);
            float sd = Dot(at, at) * 0.5f + t;
            M = p5 / (sd * sd) + p4;
        }
    }
    float fl = Len(F);
    if (fl <= 1e-5f) return {0, 0, 0};
    float k = 44.444447f / fl;   // 0x891104
    if (M < k) k = M;
    return F * k;
}

// 0x412310: wall push. Speed under 2 m/s (0x890D3C): none. A ray along the velocity, min(speed + 10, 80) m long
// (0x890BF8, 0x891040); on a hit whose normal faces the car (n . v / speed < 0): n x (n.v/speed)^2 x 2.7778
// (0x89103C) x speed^2 / distance^2. The ray test is the caller's (MW's world raycast 0x7854B0).
inline float WallRayLength(float speed) { return fminf(speed + 10.0f, 80.0f); }
inline V3 WallPush(V3 vel, float dist, V3 normal) {
    float sp = Len(vel);
    if (sp < 2.0f || dist <= 1e-3f) return {0, 0, 0};
    float nd = Dot(normal, vel) / sp;
    if (!(nd < 0.0f)) return {0, 0, 0};
    float q = dist / sp;
    return normal * (nd * nd * 2.7777779f / (q * q));
}

// 0x406B70: road-edge push from the unit's road navigator: lateral unit L (from the left edge to the right), its
// distance from the left edge along L + 1 and from the right edge + 1 (each at least 0.1, 0x890CD4); towards each
// edge a = max(-v.L, 0), b = max(v.L, 0); pushes 2(a/dl)^2 + 0.5/dl^2 and 2(b/dr)^2 + 0.5/dr^2, each at most
// 27.78 (0x890D40); result L x (left push - right push).
inline V3 RoadEdgePush(V3 vel, V3 lateral, float fromLeft, float fromRight) {
    float dl = fromLeft + 1.0f, dr = fromRight + 1.0f;
    if (dl < 0.1f) dl = 0.1f;
    if (dr < 0.1f) dr = 0.1f;
    float vl = Dot(vel, lateral);
    float a = fmaxf(-vl, 0.0f), b = fmaxf(vl, 0.0f);
    float fl = (a / dl) * (a / dl) * 2.0f + 0.5f / (dl * dl);
    float fr = (b / dr) * (b / dr) * 2.0f + 0.5f / (dr * dr);
    if (fl > 27.777779f) fl = 27.777779f;
    if (fr > 27.777779f) fr = 27.777779f;
    return lateral * (fl - fr);
}

// The blend both actions use: when the avoidance A works against the travel T (f = -(A.T)/|T| > 1e-4, 0x891218), T's
// component along A is kept only by k = clamp((c0 - f) x c1, 0, 1); result A + T. PursuitOffRoad: c0 9.7222, c1 0.144
// (0x891604/0x891600); Ram: c0 15.2778, c1 0.06545 (0x891624/0x891620).
inline V3 BlendAvoidance(V3 T, V3 A, float c0, float c1) {
    float tl = Len(T);
    if (tl > 1e-6f) {
        float at = Dot(A, T), f = -at / tl;
        if (f > 1e-4f) {
            float k = fminf(fmaxf((c0 - f) * c1, 0.0f), 1.0f);
            V3 P = A * (at / Dot(A, A));
            T = (T - P) + P * k;
        }
    }
    return A + T;
}

}  // namespace mwai
