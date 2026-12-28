// NF11 1d/1e: MW's breaker pieces as MW rigid bodies (research: logs/2026-11-01-nf11-pieces-research.md).
//
// Ported from MW (decompilation github dbalatoni13/nfsmw Physics/Behaviors/RigidBody.cpp, PC speed.exe):
// - RigidBody::OnBeginFrame / DoIntegration (PC ~0x697700): integrate, clear force and torque, gravity GRAVITY x mass.
// - RigidBody::OnEndFrame: world collisions, DoDrag (PC 0x6972D0), ShouldSleep (|v| + |w| radius < SLEEP_VELOCITY with
//   more than 2 contacts); a collision response wakes the body.
// - RigidBody::ResolveGroundCollision (PC 0x697CE0): per contact a Plane (point, normal, GROUND_FRICTION), elasticity
//   |normal in body axes x GROUND_ELASTICITY|, inertia scale GROUND_MOMENT_SCALE, Moment::React(plane, 16) (PC
//   0x488830); the first contact that reacts sets the body's velocities.
// - RigidBody::ResolveObjectCollision: friction sqrt(OBJ_FRICTION products), OBJ_ELASTICITY, ModifyCollision
//   (IMMOBILE_OBJECT_COLLISIONS -> immobile, OBJ_MOMENT_SCALE), Separate, Moment::React(other, plane, 32) (PC 0x488F70).
// - Moment helpers: 0x488680 normalise, 0x486E30 lever (point - (CG x orientation + position)), 0x486BD0 inverse world
//   inertia (1/I where I > 1e-6), 0x4886F0 friction (static / dynamic), 0x486DA0 impulse -> dv = J / m,
//   dw = (r x J) x invI.
// MW is y-up; here z is up (gravity on z), the data is in the breaker model frame (tools/mw_pieces.py).
// U2 adaptations (MW's collision detection, WCollider and Dynamics/Geometry, isn't ported):
// - ground contacts: the box corners under the U2 world surface found by a vertical world ray at the body's centre
//   (a horizontal plane, normal up); each frame the body is lifted out by the deepest corner;
// - object contacts (B96, 2026-11-26): MW's box / box FindIntersection (PC 0x4879B0) ported from speed.exe, per box
//   pair as OnObjectOverlap; was the deepest box corner inside the other box, which missed boxes crossing edge-on (a
//   scaffold post through the car's side) and let the car drive through fallen pieces;
// - a car is a Moment of its CarTypeInfo mass, MW's Inertia::Box of a 4.6 x 1.9 x 1.4 m box, rigidbodyspecs default,
//   no angular velocity; only its velocity change on the ground plane goes back to U2, and Separate moves only the piece.
#include <windows.h>
#include "breakerpieces.h"
#include "mw_breakermodels.h"
#include "overlay.h"
#include "worldray.h"
#include "collisionaudio.h"
#include "mw_carfragments.h"
#include <math.h>
#include <algorithm>
#include <map>

void Log(const char* fmt, ...);
using overlay::RGBA;

namespace pieces {
namespace {

Vec3 Cross(const Vec3& a, const Vec3& b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
Vec3 Mul(const Vec3& a, const Vec3& b) { return {a.x * b.x, a.y * b.y, a.z * b.z}; }
Vec3 Neg(const Vec3& a) { return {-a.x, -a.y, -a.z}; }
// row-vector convention as MW's UMath::Rotate: R rows = the body's local axes in the world, world = local x R
Vec3 Row(const Vec3& v, const float* R) {
    return {v.x * R[0] + v.y * R[3] + v.z * R[6], v.x * R[1] + v.y * R[4] + v.z * R[7], v.x * R[2] + v.y * R[5] + v.z * R[8]};
}
Vec3 RowT(const Vec3& v, const float* R) {   // v x R^T (world -> local)
    return {v.x * R[0] + v.y * R[1] + v.z * R[2], v.x * R[3] + v.y * R[4] + v.z * R[5], v.x * R[6] + v.y * R[7] + v.z * R[8]};
}
Vec3 V(const float* f) { return {f[0], f[1], f[2]}; }

// Dynamics::Inertia::Tensor::GetInverseWorldTensor / 0x486BD0: v x (R^T diag(1/I) R), 1/I only where I > 1e-6
Vec3 InvI(const float* R, const Vec3& I, const Vec3& v) {
    Vec3 l = RowT(v, R);
    l.x *= I.x > 1e-6f ? 1.0f / I.x : I.x;
    l.y *= I.y > 1e-6f ? 1.0f / I.y : I.y;
    l.z *= I.z > 1e-6f ? 1.0f / I.z : I.z;
    return Row(l, R);
}

void QuatToRows(const float* q, float* R) {
    const float x = q[0], y = q[1], z = q[2], w = q[3];
    const float c[9] = {1 - 2 * (y * y + z * z), 2 * (x * y - z * w), 2 * (x * z + y * w),
                        2 * (x * y + z * w), 1 - 2 * (x * x + z * z), 2 * (y * z - x * w),
                        2 * (x * z - y * w), 2 * (y * z + x * w), 1 - 2 * (x * x + y * y)};   // column convention
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j) R[3 * i + j] = c[3 * j + i];
}
void RowsToQuat(const float* R, float* q) {
    float c[9];
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j) c[3 * i + j] = R[3 * j + i];
    const float tr = c[0] + c[4] + c[8];
    if (tr > 0) {
        const float s = sqrtf(tr + 1.0f) * 2;
        q[3] = 0.25f * s; q[0] = (c[7] - c[5]) / s; q[1] = (c[2] - c[6]) / s; q[2] = (c[3] - c[1]) / s;
    } else if (c[0] > c[4] && c[0] > c[8]) {
        const float s = sqrtf(1.0f + c[0] - c[4] - c[8]) * 2;
        q[3] = (c[7] - c[5]) / s; q[0] = 0.25f * s; q[1] = (c[1] + c[3]) / s; q[2] = (c[2] + c[6]) / s;
    } else if (c[4] > c[8]) {
        const float s = sqrtf(1.0f + c[4] - c[0] - c[8]) * 2;
        q[3] = (c[2] - c[6]) / s; q[0] = (c[1] + c[3]) / s; q[1] = 0.25f * s; q[2] = (c[5] + c[7]) / s;
    } else {
        const float s = sqrtf(1.0f + c[8] - c[0] - c[4]) * 2;
        q[3] = (c[3] - c[1]) / s; q[0] = (c[2] + c[6]) / s; q[1] = (c[5] + c[7]) / s; q[2] = 0.25f * s;
    }
}

// Dynamics::Collision::Plane / Moment (MW Collision.h layout, the fields React uses)
struct Plane { Vec3 point, normal; float uk, us; };
struct Moment {
    float R[9];
    Vec3 inertia, cg, v, w, pos, scale{1, 1, 1};
    bool immobile = false, fixedCG = false;
    float breaking = 0, mass = 1, oom = 1, elasticity = 0;
    Vec3 force{};
    Vec3 closing{};   // mClosingVelocity: normal x (contact velocity . normal) at the first step (0x488B4E, NF16)
    int frictionState = 0;
    Vec3 Lever(const Vec3& p) const { return p - (Row(cg, R) + pos); }   // 0x486E30
};

// 0x4886F0: friction impulse from the contact momentum (static: cancel the sliding momentum; dynamic: uk x normal)
int Friction(const Plane& pl, const Vec3& mom, float dn, const Vec3& n, Vec3* out) {
    const float p3 = -dn;
    *out = {0, 0, 0};
    if (p3 <= 0) return 0;
    *out = n * p3 + mom;
    const float mag = Len(*out);
    if (mag > 0) {
        if (p3 * pl.us < mag) { *out = *out * -(p3 * pl.uk / mag); return 2; }
        *out = Neg(*out);
    }
    return 1;
}

// Moment::React(const Plane&, int nSteps), PC 0x488830
bool React(Moment& m, const Plane& pl, int steps) {
    Vec3 n = pl.normal;
    const float nl = Len(n);
    if (nl != 0) n = n * (1.0f / nl);
    const Vec3 r = m.Lever(pl.point), I = Mul(m.inertia, m.scale);
    Vec3 v = m.v, w = m.w, dv{}, dw{};
    float acc = 0;
    int k = 0;
    for (; k < steps; ++k) {
        const Vec3 mom = (v + Cross(w, r)) * m.mass;
        const float dn = Dot(mom, n);
        if (dn >= 0) break;
        Vec3 jn = n * -dn, jf;
        const int st = Friction(pl, mom, dn, n, &jf);
        if (k == 0) { m.frictionState = st; m.closing = n * (dn * m.oom); continue; }
        const float f = float(k) / float(steps);
        jn = jn * f; jf = jf * f; acc -= f * dn;
        const Vec3 dvn = jn * m.oom, dwn = InvI(m.R, I, Cross(r, jn)), dvf = jf * m.oom, dwf = InvI(m.R, I, Cross(r, jf));
        v = v + dvn + dvf; w = w + dwn + dwf;
        dv = dv + dvn * (1 + m.elasticity) + dvf;
        dw = dw + dwn * (1 + m.elasticity) + dwf;
    }
    if (k == 0) return false;
    m.force = n * acc;
    m.v = m.v + dv; m.w = m.w + dw;
    return true;
}

// Moment::React(Moment& other, const Plane&, int nSteps), PC 0x488F70 (this = a, other = b; normal from b to a)
bool React(Moment& a, Moment& b, const Plane& pl, int steps) {
    Vec3 n = pl.normal;
    const float nl = Len(n);
    if (nl != 0) n = n * (1.0f / nl);
    bool imA = a.immobile, imB = b.immobile;
    if (imA && imB) imA = imB = false;
    const Vec3 rA = a.Lever(pl.point), rB = b.Lever(pl.point), IA = Mul(a.inertia, a.scale), IB = Mul(b.inertia, b.scale);
    Vec3 vA = a.v, wA = a.w, vB = b.v, wB = b.w, dvA{}, dwA{}, dvB{}, dwB{};
    auto reduced = [&] { return a.mass * b.mass / (a.mass + b.mass); };
    float meff = !imA ? (!imB ? reduced() : a.mass) : b.mass;
    float acc = 0;
    int k = 0;
    for (; k < steps; ++k) {
        const Vec3 rel = (vA + Cross(wA, rA)) - (vB + Cross(wB, rB));
        const Vec3 mom = rel * meff;
        const float dn = Dot(mom, n);
        if (dn >= 0) break;
        Vec3 jn = n * -dn, jf;
        const int st = Friction(pl, mom, dn, n, &jf);
        if (k == 0) {
            a.frictionState = b.frictionState = st;
            a.closing = b.closing = n * Dot(rel, n);   // NF16: as 0x488B4E, the relative contact velocity
            if (a.breaking > 0 && a.breaking < -dn) { a.immobile = false; imA = false; meff = reduced(); }   // breaks free
            if (b.breaking > 0 && b.breaking < -dn) { b.immobile = false; imB = false; meff = reduced(); }
            continue;
        }
        const float f = float(k) / float(steps);
        jn = jn * f; jf = jf * f; acc -= f * dn;
        if (!imA) {
            const Vec3 dvn = jn * a.oom, dwn = InvI(a.R, IA, Cross(rA, jn)), dvf = jf * a.oom, dwf = InvI(a.R, IA, Cross(rA, jf));
            if (!a.fixedCG) { vA = vA + dvn + dvf; dvA = dvA + dvn * (1 + a.elasticity) + dvf; }
            wA = wA + dwn + dwf; dwA = dwA + dwn * (1 + a.elasticity) + dwf;
        }
        if (!imB) {
            jn = Neg(jn); jf = Neg(jf);
            const Vec3 dvn = jn * b.oom, dwn = InvI(b.R, IB, Cross(rB, jn)), dvf = jf * b.oom, dwf = InvI(b.R, IB, Cross(rB, jf));
            if (!b.fixedCG) { vB = vB + dvn + dvf; dvB = dvB + dvn * (1 + b.elasticity) + dvf; }
            wB = wB + dwn + dwf; dwB = dwB + dwn * (1 + b.elasticity) + dwf;
        }
    }
    if (k == 0) return false;
    a.force = n * acc; b.force = n * -acc;
    a.v = a.v + dvA; a.w = a.w + dwA; b.v = b.v + dvB; b.w = b.w + dwB;
    return true;
}

struct Body {
    int breaker;
    uint32_t id = 0;          // NF16: the MW world id stand-in (CollisionEvent actor / actee)
    const mw::BreakerPiece* p;
    Vec3 x{}, v{}, w{}, F{}, T{};
    float q[4] = {0, 0, 0, 1}, R[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};
    Vec3 px{}; float pR[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};   // B96: the pose at OnBeginFrame (Primitive::Prepare, mPrevPosition)
    bool prepared = false;
    int state = 0;            // MW Volatile::state: 0 awake, 1 asleep
    int contacts = 0;
    float groundZ = -1e9f; Vec3 groundAt{1e9f, 0, 0};
    float spotZ = -1e9f;      // the ground under the breaker spot it spawned at (U2 ground fallback, see Ground)
    double seen = 0;          // last time on screen (KILL_OFF_SCREEN)
    void* ignoreCar = nullptr;   // B28/NF1: a car fragment's own car (see SpawnBody)
    Vec3 Inertia() const { return V(p->inertia); }
    Vec3 Cg() const { return V(p->cog); }
    Vec3 CgWorld() const { return Row(Cg(), R) + x; }
    Moment MakeMoment() const {
        Moment m;
        memcpy(m.R, R, sizeof m.R);
        m.inertia = Inertia(); m.cg = Cg(); m.v = v; m.w = w; m.pos = x;
        m.mass = p->mass; m.oom = p->mass > 0 ? 1.0f / p->mass : 0;
        return m;
    }
};
std::vector<Body> g_bodies;
double g_time = 0;

// world boxes of a body: centre, axes (rows), half sizes; delta = the centre's move since OnBeginFrame (B96: MW
// Primitive::SetCollision's dP = position - mPrevPosition, Geometry::mDelta)
// flags: MW BoundFlags of the box (RigidBody::AddCollisionPrimitive: kBounds_PrimVsWorld 0x2 -> walls, PrimVsObjects 0x4
// -> OnObjectOverlap, PrimVsGround 0x8 -> ground, Disabled 0x1 -> primitive flag 8, skipped)
constexpr unsigned char kBoxWorld = 0x2, kBoxObjects = 0x4, kBoxGround = 0x8, kBoxDisabled = 0x1;
struct WBox { Vec3 c, ax[3]; float h[3]; Vec3 delta{}; unsigned char flags = kBoxWorld | kBoxObjects | kBoxGround; };
bool Uses(const WBox& w, unsigned char kind) { return (w.flags & kind) && !(w.flags & kBoxDisabled); }
// ground / walls: U2 adaptation - a body none of whose boxes has the flag collides with MW's ground / world through its
// collision mesh (kBounds_MeshVsGround point clouds, not ported), so all its boxes stand in for that mesh
bool UsesFor(const std::vector<WBox>& all, const WBox& w, unsigned char kind) {
    for (const WBox& o : all) if (Uses(o, kind)) return Uses(w, kind);
    return !(w.flags & kBoxDisabled);
}
void Boxes(const Body& b, std::vector<WBox>& out) {
    out.clear();
    for (int i = 0; i < b.p->boxes; ++i) {
        const float* f = b.p->box + 15 * i;
        WBox w;
        if (b.p->boxFlags) w.flags = b.p->boxFlags[i];
        w.c = Row(V(f), b.R) + b.x;
        for (int k = 0; k < 3; ++k) { w.h[k] = f[3 + k]; w.ax[k] = Row(V(f + 6 + 3 * k), b.R); }
        if (b.prepared) w.delta = w.c - (Row(V(f), b.pR) + b.px);
        out.push_back(w);
    }
}
// ---- MW explosion (ESpawnExplosion; Explosion simable ctor 0x6872D0) ----------------------------------------------
// A sphere from the start radius growing at `speed` (Explosion::OnTaskSimulate 0x670030: dispatch, then radius + dT x
// speed, killed past the maximum radius). Dispatch 0x66FF10 / 0x66FE00: every body its sphere overlaps whose box
// intersects it (Dynamics::Collision::Geometry::FindIntersection box vs sphere) and that is IExplodeable (only Smackable,
// handle 0x6680F0) gets Smackable::OnExplosion (0x677100). Vehicles aren't IExplodeable: never pushed.
struct Explosion { Vec3 pos; float speed, radius, maxRadius; bool smackables; };
std::vector<Explosion> g_explosions;

// attributes.bin smackable ExplosionEffect (default 1)
float ExplosionEffect(const char* smackable) {
    static const struct { const char* n; float e; } kEffect[] = {
        {"bigrollingtorus", 0.75f}, {"radiotowersupport_frag", 0.4f}, {"radiotowersupport", 0.2f}, {"radiotower", 0.1f},
        {"watertower", 0.1f}, {"watertowersupport", 0.1f}, {"watertowersupport_frag", 0.5f}, {"scaffolding", 0.1f},
        {"foundation", 0.0f}};
    if (smackable) for (const auto& k : kEffect) if (!strcmp(k.n, smackable)) return k.e;
    return 1.0f;
}

// Smackable::OnExplosion(normal, point, dT, explosion), PC 0x677100: with ExplosionEffect > 0, S = expansion speed x
// ExplosionEffect; when the body's velocity at the contact point along the normal is under S, ResolveForce(normal x MASS
// x (S - v.n) / dT, point): the point's normal speed is raised to S (linear) plus the matching spin. (Damage and
// causality, the rest of 0x677100, aren't ported: pieces have no damage model.)
void OnExplosion(Body& b, const Vec3& n, const Vec3& pt, const Explosion& e) {
    const float effect = ExplosionEffect(b.p->smackable);
    if (!(effect > 0.0f)) return;
    const float S = e.speed * effect;
    const Vec3 r = pt - b.CgWorld();
    const float vn = Dot(b.v + Cross(b.w, r), n);
    if (!(vn < S)) return;
    const Vec3 J = n * (b.p->mass * (S - vn));   // force x dT
    b.v = b.v + J * (1.0f / b.p->mass);
    b.w = b.w + InvI(b.R, b.Inertia(), Cross(r, J));
    b.state = 0;
}

void StepExplosions(float h) {
    std::vector<WBox> boxes;
    for (size_t i = 0; i < g_explosions.size();) {
        Explosion& e = g_explosions[i];
        if (e.smackables)
            for (Body& b : g_bodies) {
                if (Len(b.CgWorld() - e.pos) > b.p->radius + e.radius) continue;
                Boxes(b, boxes);
                // the box point nearest the centre (U2 stand-in for FindIntersection's contact): normal from the centre
                float best = 1e9f; Vec3 q{};
                for (const WBox& w : boxes) {
                    const Vec3 d = e.pos - w.c;
                    Vec3 p = w.c;
                    for (int k = 0; k < 3; ++k) p = p + w.ax[k] * std::max(-w.h[k], std::min(w.h[k], Dot(d, w.ax[k])));
                    const float dl = Len(p - e.pos);
                    if (dl < best) { best = dl; q = p; }
                }
                if (!(best < e.radius)) continue;
                Vec3 n = best > 1e-3f ? (q - e.pos) * (1.0f / best) : b.CgWorld() - e.pos;
                const float nl = Len(n);
                n = nl > 1e-4f ? n * (1.0f / nl) : Vec3{0, 0, 1};
                OnExplosion(b, n, q, e);
            }
        e.radius += h * e.speed;
        if (e.radius > e.maxRadius) g_explosions.erase(g_explosions.begin() + i);
        else ++i;
    }
}

void Corners(const WBox& w, Vec3* c) {
    for (int i = 0; i < 8; ++i)
        c[i] = w.c + w.ax[0] * (i & 1 ? w.h[0] : -w.h[0]) + w.ax[1] * (i & 2 ? w.h[1] : -w.h[1]) + w.ax[2] * (i & 4 ? w.h[2] : -w.h[2]);
}
// ---- B96: MW Dynamics::Collision::Geometry::FindIntersection, box vs box (PC 0x4879B0, table 0x895408[1*3+1]) ----
// Geometry.cpp isn't in the nfsmw decompilation; ported from speed.exe. Geometry fields: mPosition = c, mNormal[k] =
// ax[k], mExtent[k] = ax[k] x h[k], mDimension = h, mDelta = delta. The result is A (RigidBody::OnObjectOverlap passes
// FindIntersection(&geomA, &geomB, &geomA)): normal from B to A, point, overlap (mOverlap, negative = penetration),
// penetrates (mPenetratesOther: the point is A's, A penetrates B).
struct Hit { Vec3 point, normal; float overlap; bool penetrates; };

// 0x4875B0: the segment from `from` to `to` against the plane through `onPlane` (normal n): t = (onPlane - from).n /
// (to - from).n, |(to - from).n| > 1e-6 (0x8953F4), 0 <= t <= 1 (0x89096C), the point from + (to - from) x t
bool SegmentPlane(const Vec3& from, const Vec3& to, const Vec3& onPlane, const Vec3& n, Vec3* out) {
    const float den = Dot(to - from, n);
    if (!(fabsf(den) > 1e-6f)) return false;
    const float t = Dot(onPlane - from, n) / den;
    if (t < 0 || !(t <= 1.0f)) return false;
    *out = from + (to - from) * t;
    return true;
}

bool BoxBox(const WBox& A, const WBox& B, Hit* out) {
    static const int kOrder[3] = {0, 2, 1};                       // the face axes in MW's order ({0, 2, 1} at esp+0x5C)
    static const int kOthers[3][2] = {{1, 2}, {0, 2}, {0, 1}};    // esp+0xD0
    Hit h{};
    float best = -100000.0f;                                       // 0xC7C35000
    const WBox* P0 = nullptr;
    int iBest = -1;
    Vec3 nBest{};
    // two passes: A's faces against B's vertices, then B's against A's
    for (int pass = 0; pass < 2; ++pass) {
        const WBox& P = pass ? B : A;
        const WBox& Q = pass ? A : B;
        const Vec3 d = P.c - Q.c, dD = P.delta - Q.delta, e = d - dD;   // e: the separation before this step's moves
        for (int k = 0; k < 3; ++k) {
            const int i = kOrder[k];
            Vec3 n = P.ax[i];
            if (Dot(e, n) < 0) n = Neg(n);                         // n from Q towards P
            float s = Dot(d, n) - P.h[i];
            Vec3 c = Q.c;                                          // Q's vertex deepest towards P
            for (int m = 0; m < 3; ++m) {
                const Vec3 ext = Q.ax[m] * Q.h[m];
                const float t = Dot(n, ext);
                s -= fabsf(t);
                if (t < 0) c = c - ext;
                else if (t > 0) c = c + ext;
            }
            if (s > 0) return false;                               // separated on this axis
            const float v = s - Dot(dD, n);                        // the separation on it before this step
            if (v > best) {                                        // the axis they were least into before
                best = v; h.overlap = s; h.point = c; P0 = &P; iBest = i; nBest = n;
                if (&P == &A) { h.normal = n; h.penetrates = false; }
                else { h.normal = Neg(n); h.penetrates = true; }
            }
        }
    }
    if (!P0 || iBest < 0) return false;
    // the vertex inside the face's bounds: that contact; else where one of Q's edges from it crosses P's side face
    const WBox& P = *P0;
    const WBox& Q = P0 == &A ? B : A;
    const Vec3 dD = P.delta - Q.delta, cP = h.point - P.c, cQ = h.point - Q.c;
    int inside = 0;
    for (int j = 0; j < 2; ++j) {
        const int m = kOthers[iBest][j];
        Vec3 u = P.ax[m];
        if (Dot(u, cP + dD) < 0) u = Neg(u);
        if (!(Dot(u, cP) > P.h[m])) { ++inside; continue; }
        const Vec3 onPlane = P.c + u * P.h[m];
        for (int k = 0; k < 3; ++k) {
            const Vec3 other = h.point - Q.ax[k] * (2.0f * Dot(cQ, Q.ax[k]));   // the edge's other vertex
            Vec3 X;
            if (!SegmentPlane(other, h.point, onPlane, u, &X)) continue;
            const Vec3 xP = X - P.c, xPd = xP + dD;
            const float dist = -Dot(nBest, xP), g = dist - P.h[iBest];
            if (!(g < 0)) continue;
            int r = 0;
            for (; r < 2; ++r) {
                const int ax = kOthers[m][r];
                float sv;
                if (ax == iBest) sv = dist;
                else { sv = Dot(xP, P.ax[ax]); if (Dot(xPd, P.ax[ax]) < 0) sv = -sv; }
                if (sv > P.h[ax]) break;
            }
            if (r == 2) { h.overlap = g; h.point = X; *out = h; return true; }
        }
    }
    if (inside != 2) return false;
    *out = h;
    return true;
}

// RigidBody::DoIntegration
void Integrate(Body& b, float dt) {
    if (b.state != 0) { b.v = {0, 0, 0}; b.w = {0, 0, 0}; return; }
    const Vec3 cg0 = Row(b.Cg(), b.R);
    const float oom = b.p->mass > 0 ? 1.0f / b.p->mass : 0;
    b.v = b.v + b.F * (dt * oom);
    Vec3 t = b.T * dt;
    b.x = b.x + b.v * dt;
    t = InvI(b.R, b.Inertia(), t);
    b.w = b.w + t;
    auto bound = [](float x, float m) { return x > m ? m : x < -m ? -m : x; };
    b.v = {bound(b.v.x, 300), bound(b.v.y, 300), bound(b.v.z, 300)};
    b.w = {bound(b.w.x, 30), bound(b.w.y, 30), bound(b.w.z, 30)};
    if (Dot(b.w, b.w) != 0) {
        const float a[4] = {b.w.x * dt, b.w.y * dt, b.w.z * dt, 0};
        const float* q = b.q;
        const float m[4] = {a[3] * q[0] + a[0] * q[3] + a[1] * q[2] - a[2] * q[1],
                            a[3] * q[1] - a[0] * q[2] + a[1] * q[3] + a[2] * q[0],
                            a[3] * q[2] + a[0] * q[1] - a[1] * q[0] + a[2] * q[3],
                            a[3] * q[3] - a[0] * q[0] - a[1] * q[1] - a[2] * q[2]};   // a x q
        float l = 0;
        for (int i = 0; i < 4; ++i) { b.q[i] += 0.5f * m[i]; l += b.q[i] * b.q[i]; }
        l = 1.0f / sqrtf(l);
        for (int i = 0; i < 4; ++i) b.q[i] *= l;
        QuatToRows(b.q, b.R);
    }
    const Vec3 cg1 = Row(b.Cg(), b.R);
    b.x = b.x + (cg0 - cg1);
}

// RigidBody::DoDrag (PC 0x6972D0): 0.5 x 1.225 x |v| x v x DRAG x area, in body axes
void Drag(Body& b) {
    const Vec3 d = V(b.p->half);
    const Vec3 al = RowT(b.w, b.R);
    const Vec3 cs{d.x * 4 * sqrtf(d.y * d.y + d.z * d.z), d.y * 4 * sqrtf(d.x * d.x + d.z * d.z), d.z * 4 * sqrtf(d.x * d.x + d.y * d.y)};
    b.T = b.T + Row(Mul(Mul(al, cs), V(b.p->dragAngular)) * (-0.5f * Len(al) * 1.225f), b.R);
    const Vec3 vl = RowT(b.v, b.R);
    b.F = b.F + Row(Mul(Mul(vl, Mul(d, d) * 4), V(b.p->drag)) * (-0.5f * Len(vl) * 1.225f), b.R);
}

// RigidBody::ResolveGroundCollision with the U2 ground (see the top)
void Ground(Body& b, std::vector<WBox>& boxes) {
    b.contacts = 0;
    if (b.p->noGround) return;
    const Vec3 c = b.CgWorld();
    if (Len2D(c - b.groundAt) > 0.5f || b.groundZ < -1e8f) {
        Vec3 hit;
        if (worldray::Hit({c.x, c.y, c.z + 2.0f}, {c.x, c.y, c.z - 40.0f}, worldray::CAT_ALL, &hit)) b.groundZ = hit.z;
        // U2 adaptation (radio tower leg, live65): no U2 polygon under the centre (the ray starts below the surface once
        // a piece has sunk into it, or none is loaded there) -> the ground of the breaker spot it came from, so it can't
        // fall through the world (MW's WCollider always has its world)
        else if (b.groundZ < -1e8f && b.spotZ > -1e8f) b.groundZ = b.spotZ;
        b.groundAt = c;
    }
    if (b.groundZ < -1e8f) return;
    Boxes(b, boxes);
    struct Pt { Vec3 p; float d; };
    Pt pts[64]; int np = 0;
    float deepest = 0;
    for (const WBox& w : boxes) {
        if (!UsesFor(boxes, w, kBoxGround)) continue;   // ResolveGroundCollision (RigidBody.cpp:813): PrimVsGround primitives
        Vec3 cs[8];
        Corners(w, cs);
        for (const Vec3& p : cs)
            if (p.z < b.groundZ && np < 64) { pts[np++] = {p, b.groundZ - p.z}; deepest = std::max(deepest, b.groundZ - p.z); }
    }
    b.contacts = np;
    if (!np) return;
    std::sort(pts, pts + np, [](const Pt& a, const Pt& c2) { return a.d > c2.d; });
    for (int i = 0; i < np; ++i) {
        Moment m = b.MakeMoment();
        Plane pl{pts[i].p, {0, 0, 1}, std::min(b.p->groundFriction[1], b.p->groundFriction[0]), b.p->groundFriction[0]};
        m.elasticity = Len(Mul(RowT(pl.normal, b.R), V(b.p->groundElasticity)));
        m.scale = V(b.p->groundMomentScale);
        if (React(m, pl, 16)) {
            b.v = m.v; b.w = m.w;
            // ResolveGroundCollision's ECollision (first reacting contact) -> EffectsSmackable::OnCollision (NF16)
            collisionaudio::Hit(b.p->smackable, collisionaudio::HIT_GROUND, b.id, 0, Len(m.force) * m.oom, m.closing, pl.point);
            break;
        }
    }
    b.x.z += deepest;   // U2 adaptation: out of the ground
}

// RigidBody::DoBarrierCollision (nfsmw RigidBody.cpp:1364) -> WCollisionMgr::Collide -> OnWCollide (:1332): per barrier
// contact the body is moved out along the normal by the penetration (fNormal.w) and ResolveWorldCollision (:1227) runs:
// Plane {point, normal, Friction(min(WALL_FRICTION[1], [0]), [0]) x surface WORLD_FRICTION}, elasticity |normal in body
// axes x WALL_ELASTICITY|, ModifyCollision (no-op for these specs), Moment::React(plane, 16), then the velocities; skipped
// for NO_WORLD_COLLISIONS or a sleeping body (CanCollideWithWorld). U2 adaptations: no barrier list, so a corner of a
// box counts as in a wall when the horizontal segment from the box centre to it (at the corner's height, kept 0.3 m over
// the ground) hits U2's world polygons (worldray: horizontal normal facing the centre); only the deepest contact reacts
// (as Ground does); WORLD_FRICTION = 1 (no MW surfaces); world velocity 0.
int g_wallHits = 0;
void Walls(Body& b, std::vector<WBox>& boxes) {
    if (b.p->noWorld || b.state != 0) return;
    Boxes(b, boxes);
    float deepest = 0;
    Vec3 hitP{}, hitN{};
    for (const WBox& w : boxes) {
        if (!UsesFor(boxes, w, kBoxWorld)) continue;   // DoBarrierCollision (RigidBody.cpp:1444): PrimVsWorld primitives
        Vec3 cs[8];
        Corners(w, cs);
        for (const Vec3& p : cs) {
            const float z = b.groundZ > -1e8f ? std::max(p.z, b.groundZ + 0.3f) : p.z;
            Vec3 hit, n;
            if (!worldray::Hit({w.c.x, w.c.y, z}, {p.x, p.y, z}, worldray::CAT_ALL, &hit, &n)) continue;
            const float d = Dot(Vec3{hit.x - p.x, hit.y - p.y, 0}, n);
            if (d > deepest) { deepest = d; hitP = {hit.x, hit.y, p.z}; hitN = n; }
        }
    }
    if (deepest <= 0) return;
    b.x = b.x + hitN * deepest;
    if (Len(b.v) > 30.0f) {   // B96 check: a runaway piece at a wall
        static double lastW = -10;
        if (g_time - lastW > 0.5) {
            lastW = g_time;
            Log("B96 fast piece at a wall: %s v %.1f, wall normal %.2f %.2f %.2f, pushed out %.2f m", b.p->solid, Len(b.v), hitN.x, hitN.y,
                hitN.z, deepest);
        }
    }
    Moment m = b.MakeMoment();
    Plane pl{hitP, hitN, std::min(b.p->wallFriction[1], b.p->wallFriction[0]), b.p->wallFriction[0]};
    m.elasticity = Len(Mul(RowT(pl.normal, b.R), V(b.p->wallElasticity)));
    if (React(m, pl, 16)) {
        b.v = m.v; b.w = m.w; ++g_wallHits;
        // ResolveWorldCollision's COLLISION_INFO (type 2) -> EffectsSmackable::OnCollision (NF16)
        collisionaudio::Hit(b.p->smackable, collisionaudio::HIT_WORLD, b.id, 0, Len(m.force) * m.oom, m.closing, pl.point);
    }
}

}  // namespace

// attributes.bin smackable NO_CAR_EFFECT = true among the breaker / prop / support-part smackables. False (the car feels
// them): bigrollingtorus, glass, greenhouse, heavyconcreteobject, hugemetalbreakable, sailboat, seafoodpatio, spikestrip,
// watertower, woodenscaffolding, woodroof_frag, gazebo, woodroof, radiotower.
bool NoCarEffect(const char* smackable) {
    if (!smackable) return false;
    static const char* const kSet[] = {"gazebosupport_frag", "genericwood_frag", "hinkleybase", "lightwoodenobject",
        "mediumwoodenobject", "radiotowersupport_frag", "sawhorse", "watertowersupport", "watertowersupport_frag",
        "woodroofsupport_frag", "woodroofsupport", "gazeboroofsupport", "scaffolding", "radiotowersupport",
        "door", "hood", "coplights"};   // B28/NF1: MW's cop car fragments
    for (const char* n : kSet) if (!strcmp(n, smackable)) return true;
    // B70 named deviation (user 2026-11-10: "the scaffolds are supposed to be light like the gazebo"): the concrete
    // breaker's beach scaffolds and their fragments (MW woodenscaffolding: NO_CAR_EFFECT false, MASS 10000; a car hitting
    // them kept ~11 % of its speed) leave the car's speed alone like MW's other scaffolds (scaffolding: set).
    return !strcmp(smackable, "woodenscaffolding");
}

namespace {

Moment CarMoment(const Car& c, float* R) {
    Moment m;
    if (c.haveR) {   // B96: the car's own orientation, as MW's car primitive (a flat box lines its up axis up exactly with
                     // upright pieces, where FindIntersection's deepest point stays mid-face and misses the contact)
        memcpy(R, c.R, sizeof c.R);
    } else {
        Vec3 f{c.heading.x, c.heading.y, 0};
        const float fl = Len2D(f);
        f = fl > 1e-3f ? f * (1.0f / fl) : Vec3{1, 0, 0};
        const float rows[9] = {f.x, f.y, 0, -f.y, f.x, 0, 0, 0, 1};
        memcpy(R, rows, sizeof rows);
    }
    memcpy(m.R, R, 9 * sizeof(float));
    const float L = 4.6f, W = 1.9f, H = 1.4f;   // Inertia::Box(mass, ...) on the car's axes
    m.inertia = Vec3{(W * W + H * H) / 12.0f, (L * L + H * H) / 12.0f, (L * L + W * W) / 12.0f} * c.mass;
    m.cg = {0, 0, 0}; m.v = c.vel; m.w = {0, 0, 0}; m.pos = c.pos;
    m.mass = c.mass; m.oom = 1.0f / c.mass;
    return m;
}
constexpr float kCarObjFriction[2] = {0.35f, 0.23f};   // rigidbodyspecs default OBJ_FRICTION
int g_carReacts = 0;   // B96: car contacts that reacted this second (1 s log)

// RigidBody::ResolveObjectCollision for piece a against piece b (car: b == nullptr, c = the car), from
// FindIntersection's result: normal n from b to a, point pt, depth = -mOverlap, aIntoB = PenetratesOther
void Resolve(Body& a, Body* b, Car* c, const Vec3& n, const Vec3& pt0, float depth, bool aIntoB,
             void (*addCarVel)(void*, const Vec3&)) {
    if (depth <= 1e-6f) return;   // Separate: overlap <= Epsilon
    Vec3 pt = pt0;
    Moment ma = a.MakeMoment(), mb;
    float carR[9];
    if (b) mb = b->MakeMoment(); else mb = CarMoment(*c, carR);
    // RBVehicle::ModifyCollision (nfsmw RBVehicle.cpp): a car the moment scene animates is immobile (IsAnimating); against
    // a free smackable with NO_CAR_EFFECT the car is immobile (the piece takes the whole impulse, the car keeps its speed)
    const bool carImmobile = !b && (c->animating || (!a.p->immobile && NoCarEffect(a.p->smackable)));
    if (carImmobile) mb.immobile = true;
    const float* ofA = a.p->objFriction;
    const float* ofB = b ? b->p->objFriction : kCarObjFriction;
    const float ks = sqrtf(ofA[0] * ofB[0]), kd = sqrtf(ofA[1] * ofB[1]);
    Plane pl{pt, n, std::min(ks, kd), ks};
    ma.elasticity = Len(Mul(RowT(n, a.R), V(a.p->objElasticity)));
    if (b) mb.elasticity = Len(Mul(RowT(n, b->R), V(b->p->objElasticity)));
    // ModifyCollision: IMMOBILE_OBJECT_COLLISIONS against a mobile body; OBJ_MOMENT_SCALE
    const bool aImm = a.p->immobile, bImm = b && b->p->immobile;
    if (!bImm && aImm) ma.immobile = true;
    if (!aImm && bImm) mb.immobile = true;
    ma.scale = V(a.p->objMomentScale);
    if (b) mb.scale = V(b->p->objMomentScale);
    // Separate (MW: by closing speeds for two smackables, else by mass; U2: a car isn't moved). B96: MW returns only when
    // both are immobile; an IMMOBILE_OBJECT_COLLISIONS piece against a mobile car (RBVehicle::ModifyCollision leaves the
    // car mobile: NO_CAR_EFFECT counts only for a mobile smackable) reacts on the car, which MW would also move out.
    if (ma.immobile && mb.immobile) return;
    Vec3 dA{}, dB{};
    if (!b) { if (!ma.immobile) dA = n * depth; }
    else if (mb.immobile) dA = n * depth;
    else if (ma.immobile) dB = n * -depth;
    else {
        const float sa = -Dot(a.v, n), sb = Dot(b->v, n), closing = sa + sb;
        float moveA, moveB;
        if (fabsf(closing) > 1e-6f) {
            const float t = depth / closing, xa = sa * t, xb = sb * t;
            if (closing > 0) { moveA = xa / depth; moveB = xb / depth; } else { moveA = xb / depth; moveB = xa / depth; }
            if (moveA > 1) { moveA = 1; moveB = 0; } else if (moveB > 1) { moveB = 1; moveA = 0; }
        } else { moveB = a.p->mass / (a.p->mass + b->p->mass); moveA = 1 - moveB; }
        dA = n * (moveA * depth); dB = n * (-moveB * depth);
    }
    a.x = a.x + dA; ma.pos = a.x;
    if (b) { b->x = b->x + dB; mb.pos = b->x; }
    pl.point = pl.point + (aIntoB ? dA : dB);
    if (!React(ma, mb, pl, 32)) return;
    if (!b) {   // B96 check: the car's contacts (NO_CAR_EFFECT ones included, which the car-hits line below skips)
        ++g_carReacts;
        static DWORD lastC = 0;
        if (GetTickCount() - lastC > 500) {
            lastC = GetTickCount();
            Log("B96 car contact: %s (%s %.0f kg%s%s), depth %.2f m, normal %.2f %.2f %.2f, piece %.1f -> %.1f m/s, car %.1f m/s",
                a.p->solid, a.p->smackable, a.p->mass, ma.immobile ? ", immobile" : "", carImmobile ? ", NO_CAR_EFFECT" : "", depth,
                n.x, n.y, n.z, Len(a.v), Len(ma.v), Len(c->vel));
        }
    }
    {   // ResolveObjectCollision's COLLISION_INFO (type 1): impulseA / impulseB -> each smackable's Effects (NF16)
        const float force = Len(ma.force);
        const bool primary = !b && c->car == game::PlayerCar();
        const uint32_t other = b ? b->id : uint32_t(uintptr_t(c->car));
        collisionaudio::Hit(a.p->smackable, collisionaudio::HIT_OBJECT, a.id, other, force * (ma.immobile ? mb.oom : ma.oom), ma.closing,
                            pl.point, primary);
        if (b) collisionaudio::Hit(b->p->smackable, collisionaudio::HIT_OBJECT, b->id, a.id, force * (mb.immobile ? ma.oom : mb.oom),
                                   ma.closing, pl.point);
    }
    if (!ma.immobile) { a.v = ma.v; a.w = ma.w; a.state = 0; }
    if (b && !mb.immobile) { b->v = mb.v; b->w = mb.w; b->state = 0; }
    if (!b && addCarVel && !carImmobile) {
        const Vec3 dv = mb.v - c->vel;
        addCarVel(c->car, {dv.x, dv.y, 0});
        static DWORD last = 0;
        if (GetTickCount() - last > 1000) {
            last = GetTickCount();
            Log("NF11 pieces: car hits %s (%s %.0f kg%s): car %.1f -> %.1f m/s, piece %.1f m/s, depth %.2f m", a.p->solid, a.p->smackable,
                a.p->mass, ma.immobile ? ", immobile" : "", Len(c->vel), Len(mb.v), Len(a.v), depth);
        }
        // B115: the car leaves this contact with its new velocity, as MW's body does; the next contact of the frame
        // reacts to that. (Until 2026-12-28 every contact saw the frame's first velocity: each one gave the car the full
        // change again, up to boxes x pieces x 4 steps times, and it was thrown back.)
        static const bool stale = strstr(GetCommandLineA(), "-dbstalecarvel") != nullptr;   // hidden tests: the old way
        if (!stale) c->vel = mb.v;
    }
}

int g_pairHits = 0, g_carPairs = 0, g_carHits = 0;   // B96: this second's box hits; car box pairs tested / hit (1 s log)

// The car's collision box (U2 adaptation: one 4.6 x 1.9 x 1.4 m box on the car body's axes); delta = its mDelta
WBox CarBox(const Car& c, const Vec3& delta) {
    float R[9];
    CarMoment(c, R);
    WBox cb;
    cb.c = c.pos; cb.h[0] = 2.3f; cb.h[1] = 0.95f; cb.h[2] = 0.7f;
    cb.ax[0] = V(R); cb.ax[1] = V(R + 3); cb.ax[2] = V(R + 6);
    cb.delta = delta;
    return cb;
}

// RigidBody::OnObjectOverlap: each of a's boxes (set from its pose now: SetCollision) against each of b's (or the car's
// box), FindIntersection(&geomA, &geomB, &geomA) and ResolveObjectCollision per intersecting pair
void Objects(Body& a, Body* b, Car* c, const WBox* carBox, std::vector<WBox>& ba, std::vector<WBox>& bb,
             void (*addCarVel)(void*, const Vec3&)) {
    const int na = a.p->boxes, nb = b ? b->p->boxes : 1;
    for (int i = 0; i < na; ++i) {
        Boxes(a, ba);
        const WBox geomA = ba[i];
        if (!Uses(geomA, kBoxObjects)) continue;   // OnObjectOverlap: only primitives with flag 2 (PrimVsObjects), not 8
        for (int j = 0; j < nb; ++j) {
            WBox geomB;
            if (b) { Boxes(*b, bb); geomB = bb[j]; } else geomB = *carBox;
            if (!Uses(geomB, kBoxObjects)) continue;
            Hit hit;
            if (!b) ++g_carPairs;
            if (!BoxBox(geomA, geomB, &hit)) continue;
            ++g_pairHits;
            if (!b) ++g_carHits;
            Resolve(a, b, c, hit.normal, hit.point, -hit.overlap, hit.penetrates, addCarVel);
        }
    }
}

}  // namespace

void Spawn(int breaker, const mw::BreakerModel& md, const Vec3& spot, float headingDeg, int support) {
    SpawnPieces(breaker, md.pieceFirst, md.pieces, md.lo[2], spot, headingDeg, md.solid);
    // the script's ESpawnExplosion events (mw::kBreakerExplosions), in the same transition as its ESpawnFragment
    const float a = headingDeg * (3.14159265f / 180.0f), ca = cosf(a), sa = sinf(a);
    const float rz[9] = {ca, sa, 0, -sa, ca, 0, 0, 0, 1};
    for (int i = 0; i < mw::kBreakerExplosionCount; ++i) {
        const mw::BreakerExplosion& x = mw::kBreakerExplosions[i];
        if (strcmp(x.solid, md.solid)) continue;
        if (x.support >= 0 && x.support != support) continue;   // another support part's script (MW: not the firing object)
        Explosion e;
        e.pos = Row(Vec3{x.pos[0], x.pos[1], x.pos[2] - md.lo[2]}, rz) + spot;
        e.speed = x.speed; e.maxRadius = x.radius; e.radius = std::max(0.01f, x.start);   // ctor: start radius at least 0.01
        e.smackables = !x.excludeSmackables;
        g_explosions.push_back(e);
        Log("NF11 explosion: breaker %d (%s) at %.1f %.1f %.1f, speed %.1f m/s, radius %.1f -> %.1f m", breaker + 1, md.solid,
            e.pos.x, e.pos.y, e.pos.z, e.speed, e.radius, e.maxRadius);
    }
}

void SpawnPieces(int group, int first, int count, float loZ, const Vec3& spot, float headingDeg, const char* label) {
    const int breaker = group;
    Clear(breaker);
    const float a = headingDeg * (3.14159265f / 180.0f), ca = cosf(a), sa = sinf(a);
    const float rz[9] = {ca, sa, 0, -sa, ca, 0, 0, 0, 1};   // model -> world rows
    for (int i = 0; i < count; ++i) {
        const mw::BreakerPiece& p = mw::kBreakerPieces[first + i];
        Body b;
        b.breaker = breaker; b.p = &p;
        // body -> model (p.frame rows + translation), model -> world (turned, lowest point on the ground)
        for (int r = 0; r < 3; ++r) {
            const Vec3 row = Row(V(p.frame + 3 * r), rz);
            b.R[3 * r] = row.x; b.R[3 * r + 1] = row.y; b.R[3 * r + 2] = row.z;
        }
        RowsToQuat(b.R, b.q);
        QuatToRows(b.q, b.R);
        b.x = Row(Vec3{p.frame[9], p.frame[10], p.frame[11] - loZ}, rz) + spot;
        b.spotZ = spot.z;
        b.seen = g_time;
        static uint32_t nextId = 0x100;
        b.id = ++nextId;
        g_bodies.push_back(b);
    }
    if (group >= kPropGroup) Log("NF6 pieces: group %d (%s) -> %d MW pieces", group, label, count);
    else Log("NF11 pieces: breaker %d (%s) -> %d MW pieces", breaker + 1, label, count);
}

// B105: does the car's box touch one of the model's pieces where they stand intact (the poses SpawnPieces gives them)?
// MW: the support part is a rigid body, so its detach comes out of the car's own collision with it (RigidBody::
// OnObjectOverlap, nfsmw RigidBody.cpp:1274 -> Geometry::FindIntersection PC 0x4879B0 -> ResolveObjectCollision PC
// 0x488F70); the same overlap resolves the contact, so the knocked-out support takes the car's impulse before
// EBecomeAICar (0x640120) turns the player's object collisions off for the moment. U2 adaptation: the intact model is
// no rigid body here, so its pieces' boxes in the intact pose stand in for the support's collision primitives.
bool CarTouches(const mw::BreakerModel& md, const Vec3& spot, float headingDeg, const Car& c, float dt, const char** smackable) {
    if (md.pieces <= 0) return false;
    const float a = headingDeg * (3.14159265f / 180.0f), ca = cosf(a), sa = sinf(a);
    const float rz[9] = {ca, sa, 0, -sa, ca, 0, 0, 0, 1};
    const WBox cb = CarBox(c, c.vel * dt);
    std::vector<WBox> boxes;
    for (int i = 0; i < md.pieces; ++i) {
        const mw::BreakerPiece& p = mw::kBreakerPieces[md.pieceFirst + i];
        Body b;
        b.p = &p;
        for (int r = 0; r < 3; ++r) {
            const Vec3 row = Row(V(p.frame + 3 * r), rz);
            b.R[3 * r] = row.x; b.R[3 * r + 1] = row.y; b.R[3 * r + 2] = row.z;
        }
        RowsToQuat(b.R, b.q);
        QuatToRows(b.q, b.R);
        b.x = Row(Vec3{p.frame[9], p.frame[10], p.frame[11] - md.lo[2]}, rz) + spot;
        if (Len(c.pos - b.CgWorld()) > p.radius + 4.0f) continue;
        Boxes(b, boxes);
        Hit hit;
        for (const WBox& w : boxes)
            if (Uses(w, kBoxObjects) && BoxBox(w, cb, &hit)) { if (smackable) *smackable = p.smackable; return true; }
    }
    return false;
}

// B116 (GitHub issue 5): the mod's support circles come from the intact mesh, whether MW's part collides with cars or not.
// MW's bounds of the water tower (XO_RoseWaterTowerB_1b_DW_00): the legs FRAG01-04 have flags 0x4E (world, objects,
// ground), the centre pole FRAG10-12 0x4A (no objects), so a car drives through the pole. A support counts when one of
// the pieces' object boxes reaches car height (0.3-1.7 m over the base) at its circle; of the 21 breakers' supports only
// that pole has none.
bool SupportSolid(const mw::BreakerModel& md, int support) {
    if (md.pieces <= 0) return true;
    static std::map<const mw::BreakerModel*, unsigned> cache;   // bit k: support k
    auto it = cache.find(&md);
    if (it == cache.end()) {
        unsigned bits = 0;
        std::vector<WBox> boxes;
        for (int i = 0; i < md.pieces; ++i) {
            const mw::BreakerPiece& p = mw::kBreakerPieces[md.pieceFirst + i];
            Body b;
            b.p = &p;
            memcpy(b.R, p.frame, sizeof b.R);
            b.x = Vec3{p.frame[9], p.frame[10], p.frame[11] - md.lo[2]};
            Boxes(b, boxes);
            for (const WBox& w : boxes) {
                if (!Uses(w, kBoxObjects)) continue;
                const Vec3 e{fabsf(w.ax[0].x) * w.h[0] + fabsf(w.ax[1].x) * w.h[1] + fabsf(w.ax[2].x) * w.h[2],
                             fabsf(w.ax[0].y) * w.h[0] + fabsf(w.ax[1].y) * w.h[1] + fabsf(w.ax[2].y) * w.h[2],
                             fabsf(w.ax[0].z) * w.h[0] + fabsf(w.ax[1].z) * w.h[1] + fabsf(w.ax[2].z) * w.h[2]};
                if (w.c.z - e.z > 1.7f || w.c.z + e.z < 0.3f) continue;
                for (int k = 0; k < md.supports && k < 32; ++k) {
                    const float* s = md.support[k];
                    if (fabsf(w.c.x - s[0]) < e.x + s[2] + 0.1f && fabsf(w.c.y - s[1]) < e.y + s[2] + 0.1f) bits |= 1u << k;
                }
            }
        }
        it = cache.emplace(&md, bits).first;
        for (int k = 0; k < md.supports && k < 32; ++k)
            if (!(bits >> k & 1)) Log("B116: %s support %d has no MW box against cars: not solid", md.solid, k);
    }
    return support >= 32 || (it->second >> support & 1);
}

unsigned SpawnBody(int group, const mw::BreakerPiece& p, const float R[9], const Vec3& x, const Vec3& v, const Vec3& w, void* ignoreCar) {
    Body b;
    b.breaker = group; b.p = &p;
    memcpy(b.R, R, sizeof b.R);
    RowsToQuat(b.R, b.q);
    QuatToRows(b.q, b.R);
    b.x = x; b.v = v; b.w = w;
    b.seen = g_time;
    b.ignoreCar = ignoreCar;
    static uint32_t nextId = 0x40000000;
    b.id = ++nextId;
    g_bodies.push_back(b);
    return b.id;
}


// ---- B28/NF1: MW's joint for a car fragment (the door hinges) ----
// MW: ESpawnFragment with a joint name -> 0x6718F0 -> 0x48CDD0 (joint 0x4C, ctor 0x48CB90; flags 2: side A = the car,
// immobile; creating it first removes every joint of both bodies, 0x48CD20); limits 0x48D1A0 -> 0x48D050 -> 0x48B070.
// Each physics step ends with 0x48C910 -> 0x48C5D0 per joint:
//  - target = side A's world anchor (A immobile: weight 1, 0x89096C);
//  - 0x48AF30 (B mobile): B turned about its position so its anchor points at the target (0x48AD40: the shortest arc
//    between the two directions), then moved so the anchor is on the target;
//  - 0x48A910 (B's Moment 0x487160; lever r = target - B's centre of mass; 32 rounds): p = (v + w x r) x mass; round 0
//    only checks it; round i applies J = -p x i / 32 at r (0x486DA0: dv = J / m, dw = I_r^-1 (r x J); I_r = the inertia
//    diagonal + m (|r|^2 - r_k^2) in body axes, 0x486EC0 / 0x486BD0); the velocities reached are written back;
//  - each limit (0x48C270): the fragment-side point (anchor + vec) about the target in the limit frame (car axes); its
//    angle atan2(x, z) (0x5CB5D0) past +-angle -> 0x48B290 (A immobile) -> 0x48B190: B turned by the excess about the
//    frame's y axis through the target, the anchor kept on it; B's spin about that axis zeroed unless it turns back.
//    Type 2 (flag 0x100) first turns the frame about its x and z axes onto the point (0x48C270's realignment), so its
//    angle is the point's angle from the frame's z axis (a cone).
// U2 adaptations (named): the car side is the car's model frame from copdamage (SetCarFrame); MW's quaternion products
// are resolved by their geometry (the turn that points the anchor at the target, the turn that moves the angle onto
// the bound) instead of MW's quaternion library; type 2's two realignment turns as their combined result (the angle
// from z, the turn about z x point).
struct JointLimit { int type; Vec3 ax[3]; Vec3 vec; float angle; };
struct Joint { unsigned body; void* car; Vec3 carAnchor, anchor, origin; int limits; JointLimit lim[2]; };
std::vector<Joint> g_joints;
bool (*g_carFrame)(void* car, float R[9], Vec3* x) = nullptr;
double g_jointLog = 0;

float Len3(const Vec3& v) { return sqrtf(Dot(v, v)); }

// R's rows (world vectors) turned by angle a about the unit world axis k (right-handed), renormalized
void TurnRows(float* R, float* q, const Vec3& k, float a) {
    const float c = cosf(a), s = sinf(a);
    for (int i = 0; i < 3; ++i) {
        const Vec3 r = V(R + 3 * i);
        const Vec3 t = r * c + Cross(k, r) * s + k * (Dot(k, r) * (1 - c));
        R[3 * i] = t.x; R[3 * i + 1] = t.y; R[3 * i + 2] = t.z;
    }
    RowsToQuat(R, q);
    float l = 0;
    for (int i = 0; i < 4; ++i) l += q[i] * q[i];
    l = 1.0f / sqrtf(l);
    for (int i = 0; i < 4; ++i) q[i] *= l;
    QuatToRows(q, R);
}

Vec3 TurnVec(const Vec3& r, const Vec3& k, float a) {
    const float c = cosf(a), s = sinf(a);
    return r * c + Cross(k, r) * s + k * (Dot(k, r) * (1 - c));
}

// the limit's angle of the world offset rel (type 0: about the frame's y; type 2: from its z)
float LimitAngle(const JointLimit& L, const Vec3* ax, const Vec3& rel) {
    const float lx = Dot(rel, ax[0]), ly = Dot(rel, ax[1]), lz = Dot(rel, ax[2]);
    return L.type == 2 ? atan2f(sqrtf(lx * lx + ly * ly), lz) : atan2f(lx, lz);
}

void SolveJoint(Body& b, Joint& j, bool log) {
    float Rc[9];
    Vec3 xc;
    if (!g_carFrame || !g_carFrame(j.car, Rc, &xc)) return;
    const Vec3 target = xc + Row(j.carAnchor, Rc);
    // 0x48AF30: turn about B's position, then place the anchor on the target
    {
        const Vec3 o = b.x + Row(j.origin, b.R);
        const Vec3 aW = Row(j.anchor - j.origin, b.R);
        const Vec3 dW = target - o;
        const float la = Len3(aW), ld = Len3(dW);
        if (la > 0 && ld != 0) {
            const Vec3 a1 = aW * (1.0f / la), d1 = dW * (1.0f / ld);
            const float c = Dot(a1, d1);
            const Vec3 k = Cross(a1, d1);
            const float s = Len3(k);
            if (c < 1.0f && s > 1e-7f) TurnRows(b.R, b.q, k * (1.0f / s), atan2f(s, c));
        }
        b.x = target - Row(j.anchor, b.R);
    }
    // 0x48A910: the anchor point's velocity to zero
    {
        const Vec3 r = target - (b.x + Row(b.Cg(), b.R));
        const float m = b.p->mass, im = m > 0 ? 1.0f / m : 0.0f;
        const Vec3 rl = RowT(r, b.R), I = b.Inertia();
        const Vec3 Ir{I.x + m * (rl.y * rl.y + rl.z * rl.z), I.y + m * (rl.x * rl.x + rl.z * rl.z), I.z + m * (rl.x * rl.x + rl.y * rl.y)};
        Vec3 v = b.v, w = b.w;
        int i = 0;
        for (; i < 32; ++i) {
            const Vec3 p = (Cross(w, r) + v) * m;
            if (Len3(p) == 0.0f) break;
            if (i == 0) continue;
            const Vec3 J = p * (-float(i) / 32.0f);
            v = v + J * im;
            w = w + InvI(b.R, Ir, Cross(r, J));
        }
        if (i) { b.v = v; b.w = w; }
    }
    // 0x48C270 per limit
    for (int n = 0; n < j.limits; ++n) {
        const JointLimit& L = j.lim[n];
        if (L.type != 0 && L.type != 2) continue;
        const Vec3 ax[3] = {Row(L.ax[0], Rc), Row(L.ax[1], Rc), Row(L.ax[2], Rc)};
        const Vec3 rel = b.x + Row(j.anchor + L.vec, b.R) - target;
        const float th = LimitAngle(L, ax, rel), bound = L.angle * 0.017453292f;
        if (log) Log("B28 joint: car %p body %u limit %d (type %d) angle %.1f deg, bound +-%.1f", j.car, j.body, n, L.type,
                     th * 57.29578f, L.angle);
        float dth;
        if (th > bound) dth = bound - th;
        else if (th < -bound) dth = -bound - th;
        else continue;
        Vec3 h = ax[1];
        if (L.type == 2) {
            const Vec3 c = Cross(ax[2], rel);
            const float lc = Len3(c);
            if (lc < 1e-6f) continue;
            h = c * (1.0f / lc);
        }
        const float sgn = LimitAngle(L, ax, TurnVec(rel, h, 1e-3f)) > th ? 1.0f : -1.0f;   // does a turn about +h raise it
        TurnRows(b.R, b.q, h, dth * sgn);
        b.x = target - Row(j.anchor, b.R);
        const float wh = Dot(b.w, h);
        if (sgn * wh * dth < 0) b.w = b.w - h * wh;   // spin further past the bound: zeroed (0x48B290)
    }
}

void SolveJoints() {
    const bool log = g_time - g_jointLog >= 2.0;
    if (log && !g_joints.empty()) g_jointLog = g_time;
    for (size_t k = 0; k < g_joints.size();) {
        Joint& j = g_joints[k];
        Body* b = nullptr;
        for (Body& x : g_bodies) if (x.id == j.body) b = &x;
        if (!b) { g_joints.erase(g_joints.begin() + k); continue; }   // the body is gone: its joint goes with it
        SolveJoint(*b, j, log);
        ++k;
    }
}

bool BodyPose(unsigned id, float R[9], Vec3* x) {
    for (const Body& b : g_bodies)
        if (b.id == id) { memcpy(R, b.R, sizeof b.R); *x = b.x; return true; }
    return false;
}

void Clear(int breaker) {
    g_bodies.erase(std::remove_if(g_bodies.begin(), g_bodies.end(), [&](const Body& b) { return b.breaker == breaker; }), g_bodies.end());
}

void OnErase(int breaker) {
    Clear(breaker);
    for (Body& b : g_bodies)
        if (b.breaker > breaker && b.breaker < kPropGroup) --b.breaker;   // NF6 prop groups keep their ids
}


void SetCarFrame(bool (*fn)(void* car, float R[9], Vec3* x)) { g_carFrame = fn; }

void KillJoints(void* car) {   // 0x48CD20 on the car's body (EKillJoint 0x638C90; a new joint 0x48CDD0)
    g_joints.erase(std::remove_if(g_joints.begin(), g_joints.end(), [&](const Joint& j) { return j.car == car; }), g_joints.end());
}

bool AddJoint(unsigned body, void* car, const mwcarfrag::Fragment& f) {
    if (!f.joint) return false;
    KillJoints(car);
    g_joints.erase(std::remove_if(g_joints.begin(), g_joints.end(), [&](const Joint& j) { return j.body == body; }), g_joints.end());
    Joint j{};
    j.body = body;
    j.car = car;
    j.carAnchor = V(f.carAnchor);
    j.anchor = V(f.fragAnchor);
    j.origin = V(f.origin);
    j.limits = f.limits < 2 ? f.limits : 2;
    for (int n = 0; n < j.limits; ++n) {
        const mwcarfrag::Limit& l = f.limit[n];
        j.lim[n].type = l.type;
        for (int a = 0; a < 3; ++a) j.lim[n].ax[a] = V(l.axes + 3 * a);
        j.lim[n].vec = V(l.vec);
        j.lim[n].angle = l.angle;
    }
    g_joints.push_back(j);
    return true;
}

int JointCount(void* car) {
    return int(std::count_if(g_joints.begin(), g_joints.end(), [&](const Joint& j) { return j.car == car; }));
}

int Count(int breaker) {
    return int(std::count_if(g_bodies.begin(), g_bodies.end(), [&](const Body& b) { return b.breaker == breaker; }));
}

void Update(float dt, std::vector<Car> cars, void (*addCarVel)(void*, const Vec3&)) {   // (cars: a copy, B115)
    if (g_bodies.empty()) g_explosions.clear();
    if (g_bodies.empty() || dt <= 0) return;
    // KILL_OFF_SCREEN 8 (smackable): a piece off screen that long goes
    const size_t before = g_bodies.size();
    g_bodies.erase(std::remove_if(g_bodies.begin(), g_bodies.end(), [](const Body& b) { return g_time - b.seen > 8.0; }), g_bodies.end());
    if (g_bodies.size() != before) Log("NF11 pieces: %d removed off screen (KILL_OFF_SCREEN 8 s), %d left", int(before - g_bodies.size()), int(g_bodies.size()));
    std::vector<WBox> ba, bb;
    const int steps = std::max(1, std::min(4, int(ceilf(dt * 60.0f))));
    const float h = dt / steps;
    std::vector<Vec3> move;   // each car's move this frame
    for (const Car& c : cars) move.push_back(c.vel * dt);
    for (int s = 0; s < steps; ++s) {
        g_time += h;
        // OnBeginFrame
        for (Body& b : g_bodies) {
            b.px = b.x; memcpy(b.pR, b.R, sizeof b.pR); b.prepared = true;   // Primitive::Prepare (mPrevPosition)
            Integrate(b, h);
            b.F = {0, 0, 0}; b.T = {0, 0, 0};
            if (b.state == 0) b.F.z += b.p->gravity * b.p->mass;
        }
        StepExplosions(h);   // Explosion::OnTaskSimulate (0x670030)
        // object overlaps (MW SAP grid + OnObjectOverlap): pieces of a breaker together, pieces and cars
        for (size_t i = 0; i < g_bodies.size(); ++i) {
            Body& a = g_bodies[i];
            const Vec3 ca = a.CgWorld();
            Boxes(a, ba);
            for (size_t j = i + 1; j < g_bodies.size(); ++j) {
                Body& b = g_bodies[j];
                if (a.state && b.state) continue;
                if (Len(b.CgWorld() - ca) > a.p->radius + b.p->radius + 1.0f) continue;
                Objects(a, &b, nullptr, nullptr, ba, bb, addCarVel);
            }
            for (size_t k = 0; k < cars.size(); ++k) {
                Car& c = cars[k];
                if (c.car == a.ignoreCar) continue;
                if (Len(c.pos - ca) > a.p->radius + 4.0f) continue;
                // mDelta: U2 moves the car once a frame, so its move since the last step is the frame's (vel x dt) in the
                // first step and none in the others (U2 adaptation: the car's per-frame position, not MW's per-step)
                const WBox cb = CarBox(c, s == 0 ? move[k] : Vec3{});
                Objects(a, nullptr, &c, &cb, ba, bb, addCarVel);
            }
        }
        // OnEndFrame
        for (Body& b : g_bodies) {
            if (b.state != 0) continue;
            Walls(b, ba);   // DoWorldCollisions (barriers)
            Ground(b, ba);
            Drag(b);
            // ShouldSleep (PC 0x699D60): |v| + |w| radius < SLEEP_VELOCITY ([specs +0xF8]) and the contact count (+0x50
            // vt+0x7C 0x671030 = volatile +0x5C) above 2; that count is written only by the ground gather 0x6BA510 (box
            // corners vs the world ground, at most 16), so a piece resting on other pieces stays awake, as in MW.
            if (Len(b.v) + Len(b.w) * b.p->radius < b.p->sleepVelocity && b.contacts > 2) b.state = 1;
            static double lastFast = -10;   // B96 check: a runaway piece (energy gain)
            if (Len(b.v) > 30.0f && g_time - lastFast > 0.5) {
                lastFast = g_time;
                const Vec3 cw = b.CgWorld();
                Log("B96 fast piece: %s (%s %.0f kg) v %.1f %.1f %.1f w %.1f, centre %.1f m above ground, ground contacts %d, at %.1f %.1f %.1f",
                    b.p->solid, b.p->smackable, b.p->mass, b.v.x, b.v.y, b.v.z, Len(b.w), b.groundZ > -1e8f ? cw.z - b.groundZ : -1.0f,
                    b.contacts, cw.x, cw.y, cw.z);
            }
        }
        if (!g_joints.empty()) SolveJoints();   // 0x48C910: last in the physics step (0x6B93C0)
    }
    static double lastLog = 0;
    if (g_time - lastLog >= 1.0 && !g_bodies.empty()) {
        lastLog = g_time;
        int awake = 0; float vmax = 0, hmax = 0;
        const Body* top = nullptr;
        for (const Body& b : g_bodies) {
            awake += b.state == 0;
            vmax = std::max(vmax, Len(b.v));
            if (b.groundZ > -1e8f && b.CgWorld().z - b.groundZ > hmax) { hmax = b.CgWorld().z - b.groundZ; top = &b; }
        }
        if (top && hmax > 5.0f)   // B105 follow-up check: what holds a high piece up
            Log("NF11 pieces: highest %s (%s), state %d, v %.1f %.1f %.1f, ground %.1f, contacts %d", top->p->solid, top->p->smackable,
                top->state, top->v.x, top->v.y, top->v.z, top->groundZ, top->contacts);
        Log("NF11 pieces: %d bodies, %d awake, fastest %.1f m/s, highest centre %.1f m above ground, wall contacts %d, box hits %d"
            " (car: %d pairs, %d hits, %d reacted)", int(g_bodies.size()), awake, vmax, hmax, g_wallHits, g_pairHits, g_carPairs,
            g_carHits, g_carReacts);
        g_wallHits = g_pairHits = g_carPairs = g_carHits = g_carReacts = 0;
    }
}

void Draw(const int* tex, const float view[16], const float proj[16]) {
    Vec3 light{0.4f, -0.5f, 0.75f};
    light = light * (1.0f / Len(light));
    for (Body& b : g_bodies) {
        // on screen (KILL_OFF_SCREEN): the centre inside the view (D3D row vectors: p x view x proj)
        const Vec3 c = b.CgWorld();
        float e[4], cl[4];
        for (int j = 0; j < 4; ++j) e[j] = c.x * view[j] + c.y * view[4 + j] + c.z * view[8 + j] + view[12 + j];
        for (int j = 0; j < 4; ++j) cl[j] = e[0] * proj[j] + e[1] * proj[4 + j] + e[2] * proj[8 + j] + e[3] * proj[12 + j];
        const float m = b.p->radius;
        if (cl[3] > -m && fabsf(cl[0]) <= cl[3] + m && fabsf(cl[1]) <= cl[3] + m) b.seen = g_time;
        const mw::BreakerPiece& p = *b.p;
        for (int t = 0; t < p.tris; ++t) {
            float w[3][3];
            for (int k = 0; k < 3; ++k) {
                const Vec3 q = Row(V(p.xyz + t * 9 + k * 3), b.R) + b.x;
                w[k][0] = q.x; w[k][1] = q.y; w[k][2] = q.z;
            }
            const Vec3 e1{w[1][0] - w[0][0], w[1][1] - w[0][1], w[1][2] - w[0][2]};
            const Vec3 e2{w[2][0] - w[0][0], w[2][1] - w[0][1], w[2][2] - w[0][2]};
            const Vec3 nn = Cross(e1, e2);
            const float nl = Len(nn);
            const float sh = 0.35f + 0.65f * (nl > 1e-6f ? fabsf(Dot(nn, light)) / nl : 0.5f);
            const int ti = p.tex[t];
            const int tx = ti >= 0 && ti < mw::kBreakerTextureCount ? tex[ti] : 0;
            if (!tx) { overlay::WorldTri(w[0], w[1], w[2], RGBA(int(190 * sh), int(178 * sh), int(155 * sh))); continue; }
            DWORD col[3];   // as DrawBreakerModels: MW's baked vertex light x the fixed light
            for (int k = 0; k < 3; ++k) {
                const DWORD cc = p.bgra[t * 3 + k];
                auto ch = [&](int shift) { return std::min(255, int(((cc >> shift) & 255) * 2.0f * (0.55f + 0.45f * sh))); };
                col[k] = RGBA(ch(16), ch(8), ch(0), 255);
            }
            overlay::WorldTriTex(tx, w[0], w[1], w[2], p.uv + t * 6, col);
        }
    }
}

}  // namespace pieces
