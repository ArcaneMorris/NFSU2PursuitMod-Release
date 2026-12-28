// NF6 stage 2/3: MW's roadblock props and spiked tyres (see rbprops.h for the MW sources).
//
// U2 adaptations (each named):
// - placement: flat on the piece position (MW tilts the matrix to the ground normal from WCollisionMgr
//   GetWorldHeightAtPointRigorous; U2's ray gives no ground normal). Facing kept on the ground plane. Height: MW's
//   Place(snap_to_ground) 0x6776C0 + the smackable's rest (see Place).
// - sawhorse: an intact placed smackable until a car hits it as the breakers' supports are hit (B58 contact: the car's
//   points 0.9 m around its axis inside the root collision box, hit = car mass x speed into it, detaches when hit > 0
//   and >= DETACH_FORCE 0); then its EventSequencer script 'genericsmackable' spawns its pieces (ESpawnFragment
//   FRAG01..04, genericwood_frag, hide parent) on breakerpieces' MW rigid bodies, and the car loses the B58 share
//   m / (m + MASS) of its speed into it. The script's ESpawnExplosion (speed 1, radius 2) isn't ported (NF11: MW's
//   explosion response is PC-only and untraced), nor its EPlayObjectEffect dust / sparks.
// - spike belt: SpikeStrip runs only while its body has a collision (SimCollisionMap::CollisionWithAny); here every
//   frame against the player's car within 10 m. The tyre box sweep (Geometry dP) is sampled at 4 points along it.
//   Tyres: U2 PhysMov wheel i = mover (car +0x34) +0x38 + 4i; centre = wheel +0x140 (where 0x5B0520 applies the wheel
//   force), radius = [[wheel +0x14] +0x10] (0x5A8280's slip radius), on the ground = load +0x164 > 0. Only the
//   player (MW's ISpikeable is DamageRacer; free roam has no racers). Not ported: ETirePunctured / ETireBlown (their
//   effects), Physics::Info::HasRunflatTires (U2 has no runflats: always 0.5 s), AIPursuit::SpikesHit (caller not
//   found).
// - reset (DamageRacer::ResetDamage; MW calls it on car resets, PC-only): when the world goes or the player's car changes.
#include <windows.h>
#include "rbprops.h"
#include "breakerpieces.h"
#include "mw_breakermodels.h"
#include "overlay.h"
#include "cue.h"
#include "introaudio.h"
#include "worldray.h"
#include "mwfx.h"
#include <math.h>
#include <algorithm>

void Log(const char* fmt, ...);
using overlay::RGBA;

namespace rbprops {
namespace {

struct Prop {
    int rb, type;
    Vec3 pos, fwd;           // model origin; model +x (the facing) on the ground plane
    float heading;           // degrees, for breakerpieces
};
std::vector<Prop> g_props;
int g_pieceSerial = 0;

const mw::RoadblockProp& Data(int type) { return mw::kRoadblockProps[type == 3 ? 1 : 0]; }

// model -> world: x along fwd, y = up x fwd (left), z up
Vec3 ToWorld(const Prop& p, const float* m) {
    const Vec3 left{-p.fwd.y, p.fwd.x, 0};
    return p.pos + p.fwd * m[0] + left * m[1] + Vec3{0, 0, m[2]};
}

// ---- tyres (DamageRacer) ----
enum { TIRE_DAMAGE_NONE = 0, TIRE_DAMAGE_PUNCTURED = 1, TIRE_DAMAGE_BLOWN = 2 };
int g_damage[4] = {};
float g_blowOut[4] = {};
void* g_tyreCar = nullptr;
constexpr float kSpikedTireBlowTime = 0.5f;   // Tweak_SpikedTireBlowTime

struct Obb { Vec3 c, ax[3]; float h[3]; };
// separating axis test of two boxes (MW Dynamics::Collision::Geometry::FindIntersection, box vs box)
bool Overlap(const Obb& a, const Obb& b) {
    const Vec3 d = b.c - a.c;
    auto cross = [](const Vec3& u, const Vec3& v) { return Vec3{u.y * v.z - u.z * v.y, u.z * v.x - u.x * v.z, u.x * v.y - u.y * v.x}; };
    auto sep = [&](const Vec3& L) {
        const float l2 = Dot(L, L);
        if (l2 < 1e-8f) return false;
        float ra = 0, rb = 0;
        for (int i = 0; i < 3; ++i) { ra += a.h[i] * fabsf(Dot(a.ax[i], L)); rb += b.h[i] * fabsf(Dot(b.ax[i], L)); }
        return fabsf(Dot(d, L)) > ra + rb;
    };
    for (int i = 0; i < 3; ++i) if (sep(a.ax[i]) || sep(b.ax[i])) return false;
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j) if (sep(cross(a.ax[i], b.ax[j]))) return false;
    return true;
}

// ---- tyre sounds: MW SoundRacer::OnServiceTire passes GetTireDamage to the sound side; CARSFX_RoadNoise::ProcessUpdate,
// per side (0: tyres 0 / 3, 1: tyres 1 / 2), DidTireJustPucture -> PlayTransition(FXROADNOISE_TRANSITION_SPIKESTRIP = 2),
// DidTireJustBlow -> PlayTransition(BLOWN = 3) (PC 0x4ED4C0: IDs from its mixer slots +0x18 high / +0x1C low).
// PlayTransition: Csis::FX_ROADNOISE_TRANS(ID, ...) replaces the side's previous transition; volume =
// GetRoadNoiseTransitionVol (0x4B0B70: 2 -> 0x5FB4, 3 -> 0x7FFF) x the mixer's eVOL_ROADNOISE_SPIKE / BLOWN output;
// pitch = RoadNoiseTransitionPitchSlope(speed mph) = 3600 at 12 mph .. 4400 at 60 mph (4096 = as recorded).
// Clips: SOUND\IG_GLOBAL\ROADNOISE_00_MB.abk module FX_ROADNOISE_TRANS, player table entries 2 / 3. U2 adaptations:
// the mixer output is taken as full (MW's road-noise mix isn't ported), no azimuth (mono), the mod's music volume.
OwnedCue g_side[2];
std::vector<int16_t> g_clip[2];   // [0] spike strip, [1] blown
int g_clipRate[2] = {};
float g_sfxVolume = 1.0f;
bool g_justPunctured[4] = {}, g_justBlown[4] = {};

void PlayTransition(int id, int side) {
    const int k = id == 2 ? 0 : 1;
    if (g_clip[k].empty()) return;
    void* car = game::PlayerCar();
    Vec3 v{};
    const float mph = car && game::BodyVelocity(car, &v) ? Len(v) * 2.2369363f : 0.0f;
    const float t = std::max(0.0f, std::min(1.0f, (mph - 12.0f) / 48.0f));
    const float pitch = 3600.0f + 800.0f * t;
    const float vol = (id == 2 ? 0x5FB4 : 0x7FFF) / 32767.0f;
    OwnedCue& c = g_side[side];
    c.Stop();
    c.pcm = g_clip[k]; c.channels = 1;
    c.rate = int(g_clipRate[k] * pitch / 4096.0f);
    const bool ok = c.Play(vol * g_sfxVolume);
    Log("NF6 spikes: FX_ROADNOISE_TRANS %s side %d, %.0f mph, pitch %.0f, volume %.2f, %s", id == 2 ? "SPIKESTRIP" : "BLOWN", side, mph,
        pitch, vol, ok ? "started" : "waveOut failed");
}

void (*g_playerContact)(int rb, int type, float speed) = nullptr;
void Puncture(int i, const char* why) {   // DamageRacer::Puncture
    if (i < 0 || i > 3 || g_damage[i] != TIRE_DAMAGE_NONE) return;
    g_damage[i] = TIRE_DAMAGE_PUNCTURED;
    g_blowOut[i] = kSpikedTireBlowTime;
    g_justPunctured[i] = true;   // ETirePunctured
    Log("NF6 spikes: tyre %d punctured (%s), blows in %.1f s", i, why, kSpikedTireBlowTime);
}

// MW pvehicle OnTireBlow = effects/carblowtire (every car class), played on ETireBlown at the blown wheel: smoke and
// rubber debris (mwfx.cpp). The effect frame = the car's axes at the wheel centre (wheel +0x140), inherit = its velocity.
void TireBurst(void* car, int i) {
    __try {
        BYTE* mover = game::ReadAt<BYTE*>(car, game::kCarPhysics);
        BYTE* rb = game::RigidBody(car);
        if (!mover || !rb) return;
        BYTE* w = *reinterpret_cast<BYTE**>(mover + 0x38 + 4 * i);
        if (!w) return;
        const Vec3 wc = *reinterpret_cast<const Vec3*>(w + 0x140);
        const float* M = reinterpret_cast<const float*>(rb + game::kRbMatrix);
        mwfx::TireBlow(wc, Vec3{M[0], M[1], M[2]}, Vec3{M[4], M[5], M[6]}, Vec3{M[8], M[9], M[10]},
                       *reinterpret_cast<const Vec3*>(rb + game::kRbVelocity));
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
}

void SpikeTyres(float dt) {
    void* car = game::PlayerCar();
    if (car != g_tyreCar) { if (g_tyreCar) ResetTyres(); g_tyreCar = car; }
    if (!car) return;
    // DamageRacer::OnTaskSimulate: punctured -> blown when the blow-out time runs out
    for (int i = 0; i < 4; ++i)
        if (g_damage[i] == TIRE_DAMAGE_PUNCTURED && g_blowOut[i] > 0 && (g_blowOut[i] -= dt) < 0) {
            g_damage[i] = TIRE_DAMAGE_BLOWN; g_blowOut[i] = 0;
            g_justBlown[i] = true;   // ETireBlown
            Log("NF6 spikes: tyre %d blown (brake 1, e-brake 0, traction x 0.3)", i);
            TireBurst(car, i);
            if (g_playerContact) g_playerContact(-1, 4, 0.0f);   // MW's "TireBlown" moment (SoundAI::MessageTireBlown)
        }
    {   // evidence: the car's speed while tyres are blown (one line a second, the first 8)
        static DWORD lastSpeedLog = 0;
        static int speedLogs = 0;
        Vec3 v{};
        if (speedLogs < 8 && (g_damage[0] | g_damage[1] | g_damage[2] | g_damage[3]) && GetTickCount() - lastSpeedLog > 1000 &&
            game::BodyVelocity(car, &v)) {
            lastSpeedLog = GetTickCount(); ++speedLogs;
            Log("NF6 spikes: tyres %d %d %d %d, car %.0f km/h", g_damage[0], g_damage[1], g_damage[2], g_damage[3], Len(v) * 3.6f);
        }
    }
    const Vec3 cp = game::CarPos(car);
    bool beltNear = false;
    for (const Prop& p : g_props) if (p.type == 3 && Len(p.pos - cp) < 10.0f) beltNear = true;
    if (!beltNear) return;
    __try {
        if (game::ReadAt<int>(car, game::kCarSimMode) != 1) return;   // PhysMov (the human player's simulator)
        BYTE* mover = game::ReadAt<BYTE*>(car, game::kCarPhysics);
        BYTE* rb = game::RigidBody(car);
        if (!mover || !rb) return;
        const float* M = reinterpret_cast<const float*>(rb + game::kRbMatrix);
        const Vec3 rowF{M[0], M[1], M[2]}, rowS{M[4], M[5], M[6]}, rowU{M[8], M[9], M[10]};
        const Vec3 vel = *reinterpret_cast<const Vec3*>(rb + game::kRbVelocity);
        const Vec3 dP = vel * dt;   // UMath::Scale(irb->GetLinearVelocity(), dT, dP)
        static int geoLogs = 0;
        for (int i = 0; i < 4; ++i) {
            BYTE* w = *reinterpret_cast<BYTE**>(mover + 0x38 + 4 * i);
            if (!w) continue;
            const Vec3 wc = *reinterpret_cast<const Vec3*>(w + 0x140);
            const float load = *reinterpret_cast<const float*>(w + 0x164);
            BYTE* spec = *reinterpret_cast<BYTE**>(w + 0x14);
            const float r = spec ? *reinterpret_cast<const float*>(spec + 0x10) : 0.33f;
            if (geoLogs < 4) {   // evidence for the wheel fields: offsets in the body axes, radius, load
                ++geoLogs;
                const Vec3 bp = *reinterpret_cast<const Vec3*>(rb + 0x20), o = wc - bp;
                Log("NF6 spikes: wheel %d at body %+.2f fwd %+.2f side %+.2f up, radius %.3f, load %.0f", i, Dot(o, rowF),
                    Dot(o, rowS), Dot(o, rowU), r, load);
            }
            if (load <= 0 || g_damage[i] != TIRE_DAMAGE_NONE) continue;   // IsWheelOnGround, GetTireDamage == NONE
            Obb tyre;
            tyre.ax[0] = rowS; tyre.ax[1] = rowU; tyre.ax[2] = rowF;   // MW dim x = 0.15 (side), y = z = the radius
            tyre.h[0] = 0.15f; tyre.h[1] = r; tyre.h[2] = r;
            for (const Prop& p : g_props) {
                if (p.type != 3 || Len(p.pos - wc) > 5.0f) continue;
                const mw::RoadblockProp& d = Data(3);
                Obb belt;
                belt.c = p.pos;   // SpikeStrip: the model transform's position, the bounds' half dims
                belt.ax[0] = p.fwd; belt.ax[1] = Vec3{-p.fwd.y, p.fwd.x, 0}; belt.ax[2] = Vec3{0, 0, 1};
                for (int k = 0; k < 3; ++k) belt.h[k] = d.boxH[k];
                bool hit = false;
                for (int s = 0; s < 4 && !hit; ++s) { tyre.c = wc - dP * (s / 3.0f); hit = Overlap(belt, tyre); }
                if (hit) {
                    if (g_playerContact) g_playerContact(p.rb, 3, Len(vel));
                    char why[64];
                    sprintf_s(why, "belt of roadblock %d, %.0f km/h", p.rb, Len(vel) * 3.6f);
                    Puncture(i, why);
                    break;
                }
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
}

}  // namespace

void Place(int rb, int type, const Vec3& pos, const Vec3& facing) {
    if (type != 2 && type != 3) return;
    Prop p;
    p.rb = rb; p.type = type; p.pos = pos;
    // IPlaceableScenery::Place(matrix, snap_to_ground = true) (PC 0x6776C0, from CreateRoadBlock 0x43DD30): ground height
    // under the origin (WCollisionMgr(0, 3) GetWorldHeightAtPointRigorous 0x789870), then origin up = height + the root
    // collision bounds' up half dimension (0x672630: short +0x12 x 0.001). The smackable's gravity then rests the bounds
    // on the ground. U2 adaptations: ground = world ray 3 m up -> 6 m down; the intact prop isn't simulated, so it is put
    // straight at that rest (bounds' bottom on the ground: height + half - centre; belt +0.241, sawhorse +0.139).
    {
        const mw::RoadblockProp& d = Data(type);
        Vec3 hit{};
        const bool ground = worldray::Hit(pos + Vec3{0, 0, 3.0f}, pos - Vec3{0, 0, 6.0f}, worldray::CAT_ALL, &hit);
        if (ground) p.pos.z = hit.z + d.boxH[2] - d.boxC[2];
        Log("NF6 props: %s of roadblock %d at %.0f %.0f, ground %s, origin z %.2f (piece z %.2f)", type == 3 ? "spike belt" : "sawhorse",
            rb, pos.x, pos.y, ground ? "hit" : "missed", p.pos.z, pos.z);
    }
    const float l = Len2D(facing);
    p.fwd = l > 1e-4f ? Vec3{facing.x / l, facing.y / l, 0} : Vec3{1, 0, 0};
    p.heading = atan2f(p.fwd.y, p.fwd.x) * 57.29578f;
    g_props.push_back(p);
}

void Release(int rb) {
    const size_t before = g_props.size();
    g_props.erase(std::remove_if(g_props.begin(), g_props.end(), [&](const Prop& p) { return p.rb == rb; }), g_props.end());
    if (g_props.size() != before) Log("NF6 props: roadblock %d released %d props", rb, int(before - g_props.size()));
}

void Clear() {
    g_props.clear();
    ResetTyres();
    g_tyreCar = nullptr;
}

int Count() { return int(g_props.size()); }
int SpikeBelts(int rb) {
    return int(std::count_if(g_props.begin(), g_props.end(), [&](const Prop& p) { return p.rb == rb && p.type == 3; }));
}

void Init(const char* mwDir, float volume) {
    g_sfxVolume = std::max(0.0f, std::min(1.0f, volume));
    for (int k = 0; k < 2; ++k) {
        uint32_t sample = 0;
        const bool ok = introaudio::LoadAbk(mwDir, "SOUND\\IG_GLOBAL\\ROADNOISE_00_MB.abk", "FX_ROADNOISE_TRANS", k + 2, g_clip[k],
                                            g_clipRate[k], &sample);
        Log("NF6 sound: FX_ROADNOISE_TRANS %d (%s) BNK%u, %u samples at %d Hz, %s", k + 2, k ? "BLOWN" : "SPIKESTRIP", sample,
            unsigned(g_clip[k].size()), g_clipRate[k], ok ? "decoded" : "unavailable");
    }
}

void Update(float dt, std::vector<Hitter>& hitters, void (*addCarVel)(void*, const Vec3&)) {
    if (dt > 0) SpikeTyres(dt);
    // CARSFX_RoadNoise::ProcessUpdate: side 0 = tyres 0 / 3, side 1 = tyres 1 / 2; the blown transition follows the spike one
    for (int n = 0; n < 2; ++n) {
        const int a = n == 0 ? 0 : 1, b = n == 0 ? 3 : 2;
        if (g_justPunctured[a] || g_justPunctured[b]) PlayTransition(2, n);
        if (g_justBlown[a] || g_justBlown[b]) PlayTransition(3, n);
        g_side[n].Tick(game::Read<int>(game::kGamePaused) != 0);
    }
    for (int i = 0; i < 4; ++i) g_justPunctured[i] = g_justBlown[i] = false;
    for (size_t i = 0; i < g_props.size();) {
        const Prop& p = g_props[i];
        bool broke = false;
        if (p.type == 2) {
            const mw::RoadblockProp& d = Data(2);
            const Vec3 left{-p.fwd.y, p.fwd.x, 0};
            for (Hitter& h : hitters) {
                if (fabsf(h.pos.z - p.pos.z) > 4.0f || Len2D(h.pos - p.pos) > 8.0f) continue;
                const Vec3 ahead = h.heading * 1.9f;
                const Vec3 pts[3] = {h.pos, h.pos + ahead, h.pos - ahead};
                float bestPen = 0; Vec3 bestN{};
                for (const Vec3& q : pts) {
                    const Vec3 o = q - p.pos;
                    const float lx = Dot2D(o, p.fwd) - d.boxC[0], ly = Dot2D(o, left) - d.boxC[1];
                    const float px = d.boxH[0] + 0.9f - fabsf(lx), py = d.boxH[1] + 0.9f - fabsf(ly);
                    if (px <= 0 || py <= 0) continue;
                    const float pen = std::min(px, py);
                    const Vec3 n = px < py ? p.fwd * (lx < 0 ? -1.0f : 1.0f) : left * (ly < 0 ? -1.0f : 1.0f);
                    if (pen > bestPen) { bestPen = pen; bestN = n; }
                }
                if (bestPen <= 0) continue;
                const float closing = -Dot(h.vel, bestN);
                const float hit = h.mass * (closing > 0 ? closing : 0.0f);
                if (!(hit > 0 && hit >= d.detach)) continue;
                // B70: MW RBVehicle::ModifyCollision: sawhorse has NO_CAR_EFFECT, so the car is immobile in that collision
                const float keep = pieces::NoCarEffect(d.smackable) ? 1.0f : h.mass / (h.mass + d.mass);
                if (addCarVel) addCarVel(h.car, bestN * (closing * (1.0f - keep)));
                pieces::SpawnPieces(pieces::kPropGroup + (++g_pieceSerial % 100000), d.pieceFirst, d.pieces, 0.0f, p.pos, p.heading, d.solid);
                if (h.player && g_playerContact) g_playerContact(p.rb, 2, closing);
                Log("NF6 sawhorse of roadblock %d hit by %s: %.0f km/h, %.0f into it -> %.0f (car %.0f kg, sawhorse %.0f kg) -> %d pieces",
                    p.rb, h.player ? "the player" : "a cop", Len(h.vel) * 3.6f, closing * 3.6f, closing * keep * 3.6f, h.mass, d.mass, d.pieces);
                h.vel = h.vel + bestN * (closing * (1.0f - keep));   // B115: the next contact of the frame meets the new speed
                broke = true;
                break;
            }
        }
        if (broke) g_props.erase(g_props.begin() + i);   // hide parent
        else ++i;
    }
}

void Draw(const int* tex) {
    void* car = game::PlayerCar();
    const Vec3 cp = car ? game::CarPos(car) : Vec3{};
    Vec3 light{0.4f, -0.5f, 0.75f};
    light = light * (1.0f / Len(light));
    for (const Prop& p : g_props) {
        if (car && Len(p.pos - cp) > 400.0f) continue;
        const mw::RoadblockProp& d = Data(p.type);
        for (int t = 0; t < d.tris; ++t) {
            float w[3][3];
            for (int k = 0; k < 3; ++k) {
                const Vec3 q = ToWorld(p, d.xyz + t * 9 + k * 3);
                w[k][0] = q.x; w[k][1] = q.y; w[k][2] = q.z;
            }
            const Vec3 e1{w[1][0] - w[0][0], w[1][1] - w[0][1], w[1][2] - w[0][2]};
            const Vec3 e2{w[2][0] - w[0][0], w[2][1] - w[0][1], w[2][2] - w[0][2]};
            const Vec3 n{e1.y * e2.z - e1.z * e2.y, e1.z * e2.x - e1.x * e2.z, e1.x * e2.y - e1.y * e2.x};
            const float nl = Len(n);
            const float sh = 0.35f + 0.65f * (nl > 1e-6f ? fabsf(Dot(n, light)) / nl : 0.5f);
            const int ti = d.tex[t];
            const int tx = ti >= 0 && ti < mw::kBreakerTextureCount ? tex[ti] : 0;
            if (!tx) { overlay::WorldTri(w[0], w[1], w[2], RGBA(int(190 * sh), int(178 * sh), int(155 * sh))); continue; }
            DWORD col[3];   // as the breaker models: MW's baked vertex light x the fixed light
            for (int k = 0; k < 3; ++k) {
                const DWORD c = d.bgra[t * 3 + k];
                auto ch = [&](int shift) { return std::min(255, int(((c >> shift) & 255) * 2.0f * (0.55f + 0.45f * sh))); };
                col[k] = RGBA(ch(16), ch(8), ch(0), 255);
            }
            overlay::WorldTriTex(tx, w[0], w[1], w[2], d.uv + t * 6, col);
        }
    }
}

float TyreTraction(int wheel) { return wheel >= 0 && wheel < 4 && g_damage[wheel] == TIRE_DAMAGE_BLOWN ? 0.3f : 1.0f; }
bool TyreBlown(int wheel) { return wheel >= 0 && wheel < 4 && g_damage[wheel] == TIRE_DAMAGE_BLOWN; }

void ResetTyres() {
    bool any = false;
    for (int i = 0; i < 4; ++i) { any |= g_damage[i] != TIRE_DAMAGE_NONE; g_damage[i] = TIRE_DAMAGE_NONE; g_blowOut[i] = 0; }
    if (any) Log("NF6 spikes: tyres reset (DamageRacer::ResetDamage)");
}
void SetPlayerContact(void (*cb)(int rb, int type, float speed)) { g_playerContact = cb; }


}  // namespace rbprops
