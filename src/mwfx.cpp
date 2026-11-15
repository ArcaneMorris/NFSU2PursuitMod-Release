// MW particle effects (see mwfx.h). Ported from nfsmw Ecstasy/EmitterSystem.cpp:
// - spawn (Emitter::SpawnParticles): one-shot with OnCycle -> NumParticles per second for OnCycle seconds; position =
//   VolumeCenter + random(VolumeExtent) - VolumeExtent / 2 in the effect frame; with Speed 0 and not
//   EliminateUnnecessaryRandomness, velocity = sum over the frame axes of (VelocityStart - VelocityDelta + 2 random(delta)),
//   acceleration = AccelStart - AccelDelta + 2 random(delta) (not rotated); + clamp(MotionInherit -
//   MotionInheritVariance x it + random(variance x it), 0, 1) x the inherit velocity; life Life (+- variance, <= 60 s);
//   initial angle -range / 2 + random(InitialAngleRange); animated texture: frame grid AnimType x AnimType, a random
//   start frame int(bRandom(frames - 1)) (RandomStartFrame), FPS 0 holds it. Count per update: int(dt x NumParticles);
//   when that is 0 the fraction accumulates and one particle comes once the sum passes 1.
// - update (EmitterSystem::Update): drag v += v x max(-1, -dt x Drag x |v|); Gravity != 0: v.z -= Gravity x dt, else
//   v += acc x dt; pos += v x dt; size, colour and the RelativeAngle spin = the cubic through the four keys
//   (KeyPositions / 3, Size / 2, Color1-4 RGBA, RelativeAngle x 182.04 bAngle) at the age fraction (hermite_basis /
//   hermite_parameter, bWare bMatrix.cpp); angle = InitialAngle x 257 +- spin x (1 + mRotOffset / 255) (+ when that base
//   is even; mRotOffset = clamp(bRandom(RotationVariance), 0, 1) x 255); killed at the end of life or, unless
//   NoKillAtAlpha, once the alpha is at or under AlphaToKillAt.
// U2 adaptations: camera-facing quads (side = 2 x size). Until 2026-11-11 the spin, the alpha kill, MW's spawn count and
// the start frame's truncation weren't ported (review).
// Shading = MW's particle shader (speed.exe IDI_PARTICLES_FX): texture x vertex colour x 2, colour and alpha (overlay
// blend 3). Until live20 (2026-11-10) the alpha wasn't doubled and the smoke drew at half MW's opacity.
#include <windows.h>
#include "mwfx.h"
#include "mwfe.h"
#include "overlay.h"
#include "bgtest.h"
#include <stdio.h>
#include <string.h>
#include <math.h>
#include <vector>
#include <algorithm>

void Log(const char* fmt, ...);

namespace mwfx {
namespace {

struct EmitterData {   // attributes.bin emitterdata
    const char* texture;
    float life, numParticles, onCycle, motionInherit, motionInheritVar, drag, gravity, initialAngleRange;
    float volCenter[3], volExtent[3], velStart[3], velDelta[3], accStart[3], accDelta[3];
    float keys[4], size[4];
    DWORD color[4];   // RGBA
    int animType;     // ParticleAnimationInfo.AnimType (frames = AnimType^2), 0 none
    float relAngle[4], rotationVariance;   // RelativeAngle (0xCD0D867F, degrees), RotationVariance
    bool noKillAtAlpha; int alphaToKillAt; // NoKillAtAlpha (0x27A9A451), AlphaToKillAt (0x9EC0561B)
};
// emittergroup fxcar_tireblow (FarClip 150): emcar_tireblow_smoke, emcar_tire_debris
const EmitterData kTireBlow[2] = {
    {"FX_SMK03_BLEND", 3.0f, 50.0f, 0.5f, 0.5f, 0.1f, 1.0f, 0.0f, 359.0f,
     {0.75f, 0, 0}, {1.5f, 1.0f, 0.25f}, {0, 0, 0}, {1.0f, 5.0f, 2.0f}, {0, 0, 0.35f}, {0, 0, 0.125f},
     {0, 1, 2, 3}, {1, 2, 4, 8}, {0x66666600u, 0x7F7F7FA5u, 0x99999966u, 0xA5A5A500u}, 0,
     {60.0f, 30.0f, 15.0f, 7.5f}, 0.0f, false, 0},
    {"FX_DEBRIS01_BLEND_ANIM", 1.0f, 65.0f, 0.125f, 0.8f, 0.25f, 0.125f, 15.0f, 360.0f,
     {0, 0, 0.4f}, {2.0f, 2.0f, 2.0f}, {0, 0, 1.0f}, {1.0f, 1.0f, 1.0f}, {0, 0, 0}, {0, 0, 0},
     {0, 1, 2, 3}, {0.25f, 0.25f, 0.25f, 0}, {0x7F7F7FFFu, 0x7F7F7FFFu, 0x7F7F7FFFu, 0xBFBFBF00u}, 4,
     {0.0f, 90.0f, 180.0f, 270.0f}, 360.0f, false, 0}};

// base: InitialAngle x 257 (bAngle, 65536 a turn); spin: 1 + mRotOffset / 255
struct Particle { const EmitterData* e; Vec3 p, v, a; float age, life, spin; unsigned short base; int frame; };
struct Emitter { const EmitterData* e; Vec3 pos, ax[3], inherit; float time, carry; };
std::vector<Particle> g_particles;
std::vector<Emitter> g_emitters;
unsigned g_seed = 0x2545F491u;
DWORD g_burstTick = 0;   // hidden-test shots after a burst

float Rand(float range) {   // bRandom(range): [0, range)
    g_seed = g_seed * 1664525u + 1013904223u;
    return float(g_seed >> 8) / 16777216.0f * range;
}

// the cubic through (key_k / 3, value_k), k = 0..3 (hermite_basis with Mf x iMf = identity: U^-1 p)
float Curve(const float keys[4], const float v[4], float t) {
    float u[4];
    for (int k = 0; k < 4; ++k) u[k] = keys[k] / 3.0f;
    float r = 0;
    for (int i = 0; i < 4; ++i) {
        float l = 1;
        for (int j = 0; j < 4; ++j)
            if (j != i) { const float d = u[i] - u[j]; l *= fabsf(d) > 1e-6f ? (t - u[j]) / d : 0.0f; }
        r += l * v[i];
    }
    return r;
}

void Spawn(const Emitter& m) {
    const EmitterData& e = *m.e;
    Particle q;
    q.e = &e;
    Vec3 lp{e.volCenter[0] + Rand(e.volExtent[0]) - e.volExtent[0] * 0.5f, e.volCenter[1] + Rand(e.volExtent[1]) - e.volExtent[1] * 0.5f,
            e.volCenter[2] + Rand(e.volExtent[2]) - e.volExtent[2] * 0.5f};
    q.p = m.pos + m.ax[0] * lp.x + m.ax[1] * lp.y + m.ax[2] * lp.z;
    q.v = Vec3{0, 0, 0};
    for (int k = 0; k < 3; ++k) q.v = q.v + m.ax[k] * (e.velStart[k] - e.velDelta[k] + 2.0f * Rand(e.velDelta[k]));
    q.a = Vec3{e.accStart[0] - e.accDelta[0] + 2.0f * Rand(e.accDelta[0]), e.accStart[1] - e.accDelta[1] + 2.0f * Rand(e.accDelta[1]),
               e.accStart[2] - e.accDelta[2] + 2.0f * Rand(e.accDelta[2])};
    const float varI = e.motionInheritVar * e.motionInherit;
    float inherit = e.motionInherit - varI + Rand(varI);
    inherit = std::max(0.0f, std::min(1.0f, inherit));
    q.v = q.v + m.inherit * inherit;
    q.life = std::min(e.life, 60.0f);
    q.age = 0;
    // fangle = -range / 2 + bRandom(range) (bAngle); angle16 = int(fangle) & 0xFFFE; mInitialAngle = angle16 / 256 (byte)
    const float range = e.initialAngleRange * 182.04445f;
    const unsigned angle16 = unsigned(int(-range * 0.5f + Rand(range))) & 0xFFFEu;
    q.base = static_cast<unsigned short>((angle16 >> 8) * 257u);
    q.spin = 1.0f + float(int(std::max(0.0f, std::min(1.0f, Rand(e.rotationVariance))) * 255.0f)) / 255.0f;
    q.frame = e.animType > 0 ? int(Rand(float(e.animType * e.animType) - 1.0f)) : 0;
    if (g_particles.size() < 1024) g_particles.push_back(q);   // MW: 0x400 particles at most
}

}  // namespace

void TireBlow(const Vec3& pos, const Vec3& fwd, const Vec3& side, const Vec3& up, const Vec3& vel) {
    for (const EmitterData& e : kTireBlow) {
        Emitter m;
        m.e = &e; m.pos = pos; m.ax[0] = fwd; m.ax[1] = side; m.ax[2] = up; m.inherit = vel;
        m.time = e.onCycle; m.carry = 0;
        g_emitters.push_back(m);
    }
    g_burstTick = GetTickCount();
    Log("NF6 tyre burst: effects/carblowtire at %.1f %.1f %.1f (car %.0f km/h)", pos.x, pos.y, pos.z,
        sqrtf(vel.x * vel.x + vel.y * vel.y + vel.z * vel.z) * 3.6f);
}

int Count() { return int(g_particles.size()); }

void UpdateAndDraw(float dt, const float right[3], const float up[3]) {
    if (dt > 0.0f) {
        // emitters: NumParticles per second while their OnCycle lasts (Emitter::SpawnParticles' count, see the header)
        for (size_t i = 0; i < g_emitters.size();) {
            Emitter& m = g_emitters[i];
            const float step = std::min(dt, m.time);
            const float f = step * m.e->numParticles;
            int n = int(f);
            if (n == 0) {
                m.carry += f;
                if (m.carry > 1.0f) { n = 1; m.carry -= 1.0f; }
            }
            for (int k = 0; k < n; ++k) Spawn(m);
            m.time -= dt;
            if (m.time <= 0) g_emitters.erase(g_emitters.begin() + i); else ++i;
        }
        for (size_t i = 0; i < g_particles.size();) {
            Particle& q = g_particles[i];
            q.age += dt;
            if (q.age >= q.life) { g_particles.erase(g_particles.begin() + i); continue; }
            const EmitterData& e = *q.e;
            if (e.drag > 0) q.v = q.v + q.v * std::max(-1.0f, -dt * e.drag * sqrtf(q.v.x * q.v.x + q.v.y * q.v.y + q.v.z * q.v.z));
            if (e.gravity != 0.0f) q.v.z -= e.gravity * dt; else q.v = q.v + q.a * dt;
            q.p = q.p + q.v * dt;
            if (!e.noKillAtAlpha) {   // the colour's alpha (bClamp(int(col.w x 255), 0, 255)) at or under AlphaToKillAt
                float al[4];
                for (int k = 0; k < 4; ++k) al[k] = float(e.color[k] & 255) / 255.0f;
                const int a = std::max(0, std::min(255, int(Curve(e.keys, al, q.age / q.life) * 255.0f)));
                if (a <= e.alphaToKillAt) { g_particles.erase(g_particles.begin() + i); continue; }
            }
            ++i;
        }
    }
    if (!right || !up) return;   // update only (nothing visible yet)
    {   // hidden test evidence (-bgtest -shots): frames 0.15 / 0.5 / 1.2 s after a burst
        static const bool shots = bgtest::On() && strstr(GetCommandLineA(), "-shots");
        static int taken = 0;
        static DWORD forTick = 0;
        if (shots && g_burstTick) {
            if (forTick != g_burstTick) { forTick = g_burstTick; taken = 0; }
            const DWORD at[3] = {150, 500, 1200};
            if (taken < 3 && GetTickCount() - g_burstTick >= at[taken]) {
                char path[64]; sprintf_s(path, "scripts\\shot_burst_%d.bmp", taken);
                overlay::RequestShot(path);
                int smoke = 0; const Particle* first = nullptr;
                for (const Particle& q : g_particles) if (q.e == &kTireBlow[0]) { ++smoke; if (!first) first = &q; }
                if (first) {
                    float half[4], al[4];
                    for (int k = 0; k < 4; ++k) { half[k] = first->e->size[k] * 0.5f; al[k] = float(first->e->color[k] & 255) / 255.0f; }
                    const float t = first->age / first->life;
                    float ra[4];
                    for (int k = 0; k < 4; ++k) ra[k] = first->e->relAngle[k];
                    int debris = 0;
                    for (const Particle& q : g_particles) debris += q.e == &kTireBlow[1];
                    Log("NF6 tyre burst: shot %d, %d particles (%d smoke, %d debris; first smoke at %.1f %.1f %.1f, v %.1f %.1f %.1f, half size %.2f, alpha %.2f, spin %+.1f deg, tex %d)",
                        taken, int(g_particles.size()), smoke, debris, first->p.x, first->p.y, first->p.z, first->v.x, first->v.y, first->v.z,
                        Curve(first->e->keys, half, t), Curve(first->e->keys, al, t),
                        (first->base % 2 == 0 ? 1.0f : -1.0f) * Curve(first->e->keys, ra, t) * first->spin, mwfe::TextureId(first->e->texture));
                } else Log("NF6 tyre burst: shot %d, %d particles (no smoke)", taken, int(g_particles.size()));
                ++taken;
            }
        }
    }
    for (const Particle& q : g_particles) {
        const EmitterData& e = *q.e;
        const int tex = mwfe::TextureId(e.texture);
        if (!tex) continue;
        const float t = q.age / q.life;
        float half[4], c[4][4];
        for (int k = 0; k < 4; ++k) {
            half[k] = e.size[k] * 0.5f;
            c[0][k] = float(e.color[k] >> 24) / 255.0f; c[1][k] = float((e.color[k] >> 16) & 255) / 255.0f;
            c[2][k] = float((e.color[k] >> 8) & 255) / 255.0f; c[3][k] = float(e.color[k] & 255) / 255.0f;
        }
        const float s = Curve(e.keys, half, t);
        if (!(s > 0.0f)) continue;
        int ch[4];
        for (int k = 0; k < 4; ++k) ch[k] = std::max(0, std::min(255, int(Curve(e.keys, c[k], t) * 255.0f)));
        if (ch[3] <= 0) continue;
        const DWORD col = overlay::RGBA(ch[0], ch[1], ch[2], ch[3]);
        float ra[4];
        for (int k = 0; k < 4; ++k) ra[k] = e.relAngle[k] * 182.04445f;
        const float delta = Curve(e.keys, ra, t) * q.spin;
        const float ang = (float(q.base) + (q.base % 2 == 0 ? delta : -delta)) * (6.2831853f / 65536.0f);
        const float ca = cosf(ang), sa = sinf(ang);
        float rr[3], uu[3];
        for (int k = 0; k < 3; ++k) { rr[k] = (right[k] * ca + up[k] * sa) * s; uu[k] = (up[k] * ca - right[k] * sa) * s; }
        float p[4][3];
        const float sx[4] = {-1, 1, 1, -1}, sy[4] = {1, 1, -1, -1};
        const float pc[3] = {q.p.x, q.p.y, q.p.z};
        for (int v = 0; v < 4; ++v)
            for (int k = 0; k < 3; ++k) p[v][k] = pc[k] + rr[k] * sx[v] + uu[k] * sy[v];
        // UVs: the whole texture, or frame (i, j) of the AnimType x AnimType grid (GetAnimatedUVs); V 1 at the top
        float u0 = 0, v0 = 0, w = 1;
        if (e.animType > 0) { w = 1.0f / e.animType; u0 = (q.frame % e.animType) * w; v0 = (q.frame / e.animType) * w; }
        const float uv1[6] = {u0, v0 + w, u0 + w, v0 + w, u0 + w, v0}, uv2[6] = {u0, v0 + w, u0 + w, v0, u0, v0};
        const DWORD cols[3] = {col, col, col};
        static const bool opaqueTest = bgtest::On() && strstr(GetCommandLineA(), "-dbfxopaque");   // hidden diagnostic
        if (opaqueTest && &e == &kTireBlow[0]) {
            const DWORD solid[3] = {0xFFFF00FF, 0xFFFF00FF, 0xFFFF00FF};
            overlay::WorldTriTex(0, p[0], p[1], p[2], uv1, solid);
            overlay::WorldTriTex(0, p[0], p[2], p[3], uv2, solid);
            continue;
        }
        overlay::WorldTriBlend(tex, p[0], p[1], p[2], uv1, cols, 3);   // MW's particle shader: texture x colour x 2
        overlay::WorldTriBlend(tex, p[0], p[2], p[3], uv2, cols, 3);
    }
}

}  // namespace mwfx
