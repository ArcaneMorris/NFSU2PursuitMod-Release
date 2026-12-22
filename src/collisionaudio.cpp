// NF16: MW's collision audio, ported for the mod's smackables (breaker pieces, NF6 props). Sources: MW decompilation
// github dbalatoni13/nfsmw and MW PC speed.exe; data from the MW install (tools/gen_collisionaudio.py ->
// src/mw_collisionaudio.h).
//
// MW chain, in order:
// 1. Physics/Behaviors/Effects.cpp EffectsSmackable::OnCollision -> Effects::OnHitGround / OnHitWorld / OnHitObject (or
//    OnDetached) -> DoHit: |closingVel|^2 > Tweak_MinSpeedForImpacts (1.0); EffectLookup (smackable action list, the
//    "default" surface record) gives the effect and mMinSpeed / mMaxSpeed; intensity = UMath::Ramp(impulse, min, max)
//    (clamp((x - min) / (max - min), 0, 1)), > 0; Sim::Effect::Fire(effect, position, normal x intensity, ...).
//    impulse = COLLISION_INFO impulseA = |Moment force| x 1 / mass (RigidBody.cpp ResolveGroundCollision /
//    ResolveWorldCollision / ResolveObjectCollision).
// 2. The world's one-shot effect, MW PC 0x786C40: distance = the contact point to the view (0x4BA050); audio magnitude
//    = AudioQuadratic(|magnitude|) (0x768980: q0 + q1 x + q2 x^2 + q3 x^3, clamped to 0..1); when > 0 and distance <=
//    AudioCullDist: AudioEventParams {position, magnitude, attributes = AudioFX (0x7689E0: the car-relative AudioFX_* or
//    AudioFX_DEFAULT; smackable effects only have the default), object = owner, other = actee} -> AudioEvent::CreateInstance.
// 3. EAXSound/SoundCollision.cpp CollisionEvent::Play (DistanceToView <= 100 m) -> ctor: Description = DESCRIPTION bits
//    (| 1 when the camera's anchor is the object or the other), Intensity = int(clamp(magnitude) x 127); SMOKABLE + WALL
//    (6) needs Intensity > 9 (THRESHOLD_SMAKEABLE_VS_WORLD); InitAsImpact: levels = leading non-empty STITCH_LEVEL_n,
//    level = clamp(int(magnitude x (levels - 1) + 0.5)), a static counter (++ first) % that level's count picks the
//    stitch, mVolume = Volumes.Vol(level + 1).
// 4. States/Managers/STATEMGR_Collision.cpp: 10 collision states; GetFreeState drops a smackable collision that repeats
//    an attached one (same actor / actee pair, younger than 0.25 s) unless the new one is over intensity 70 and the
//    old one under it; with no free state the lowest GetCollisionPriority state is detached if the new one ranks higher.
// 5. CARSFX/SFXObj_Collision.cpp InitSFX: smackable -> VolSlot eVOL_COLLISION_SMOKABLE_WORLD; new cStichWrapper(stitch)
//    ->Play. ProcessUpdate (PC 0x4EF7F0): impactParams.Vol = (DMix(VolSlot) x mVolume) >> 15; the state detaches when
//    the stitch has stopped.
// 6. STICH_PlayBack.cpp cStichWrapper::Play: SndParams.Vol = (Vol x 0x7FFF) >> 15; one cSampleWarpper per
//    SND_SampleRef, queued; then at most 25 samples per stitch type: Prune queued, then playing, priority <= p for p =
//    0..10. cSampleWarpper::Play (PC 0x4C7A00): localVol = Volume - Random(RND_Vol), vol = (localVol x Params.Vol) >> 15;
//    localPitch = Pitch - Random(|RND_Pitch|), pitch = localPitch x (4096 - DMix pitch) / 4096 (0x4C7AC2);
//    Csis::AEMS_StichCollision(type, SampleIndex, vol, pitch, az, Offset, 0x7FFF, reverb, 25000, 0) (ctor 0x4AD8A0 clamps
//    vol 0..0x7FFF, pitch 0..0x2000, az 0..0x10000, offset 0..4000). Update (PC 0x4CAC10), each frame: vol = (localVol x
//    Params.Vol) >> 15, pitch = localPitch clamped to 0..0x2000: the mixer's pitch only counts in the creation call, so
//    the Speedbreaker doesn't slow these samples in MW. The pitch member is the sample player's rate, 0x1000 = x1.
// The mixer (Dynamic_Mixer/NFSMixMap.cpp, SOUND\MixMaps\MAPOUTPUT.mxb state 7 eMM_COLLISION, read with tools/mixmap.py):
// eVOL_COLLISION_SMOKABLE_WORLD = master channel 4 (MixData -7.00 dB) + its preset -1.77 dB + the 3D control 0x90070001
// (camera distance and azimuth: quadrant 0 min 10 m / max 60 m, quadrants 1-3 10 / 25 m, SHAPE_DWN_ONE_MIN_EQPWR, silent
// past both maxima; GetAzimShapeOutput blends the two quadrants by the angle) + sub channel 0 (main curve control 3 =
// SFXCTL_MasterVol input 3: 1 - MasterVol x SoundEffectsVol, DWN_LINEAR, swing -100 dB) + state 2 curve control 6
// (SFXCTL_Physics input 6: camera POV 0 / 4000 / 0x7FFF, DWN_LINEAR, swing -1.55 dB); sum clamped to -100..0 dB -> Q15.
//
// U2 adaptations (missing information or U2 differences, named):
// - AEMS_StichCollision is a native DSP patch (x86 code in Stich_Collision_MB.abk calling speed.exe's synth library);
//   its offset, azimuth and reverb parameters are not decoded. Samples play at Update's pitch from the start (the
//   creation pitch, 0 in normal play, lasts until the first Update), the Offset is taken as a start delay in ms (the data
//   sits on a 1/30 s grid: 0, 33, 67, 100 ... 400), mono, no reverb; resampled linearly onto one 44.1 kHz waveOut stream.
// - No MW surfaces: only the "default" EffectLinkageRecord is used. The view is U2's player camera (eViews[1]), its
//   forward stands in for SndCamera's averaged camera direction; U2's camera view index ([0x83AA74]: 0 bumper, 1 hood,
//   2+ chase) stands in for MW's POV, unsmoothed.
// - MW's MasterVol / SoundEffectsVol = U2's Master Volume and the player's Sound Effects Volume (mwmix).
// - Mixer events on this channel not modelled: main events 10 Speech_Duck_Sml, 14 Cell-call ducker, 22 SndState-SFX,
//   29 FlowState-Fade Out (the mod's speech and flow states are outside MW's mixer).
// - Random(n) = a uniform integer in [0, n) (EAXSound::Random's generator not ported).
#include "collisionaudio.h"
#include "mw_collisionaudio.h"
#include "introaudio.h"
#include "mwmix.h"
#include <windows.h>
#include <mmsystem.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vector>
#include <algorithm>
#pragma comment(lib, "winmm.lib")

void Log(const char* fmt, ...);

namespace collisionaudio {
using game::Dot;
using game::Len;
namespace {

constexpr DWORD kView1Active = 0x832E58, kView1Camera = 0x832E90;   // as pursuit.cpp CameraPos (MW 0x40B0D0 / 0x40B140)
constexpr DWORD kPlayerView = 0x83AA74;                              // U2 player camera view (0 = bumper)
constexpr int kOutRate = 44100, kBufFrames = 512, kBufs = 8;
constexpr int SD_PRIMARY = 1, SD_SMOKABLE = 2, SD_WALL = 4, SD_TWO_CAR = 8, SD_CAR = 0x10, SD_EVENT = 0x400;

std::vector<std::vector<int16_t>> g_pcm;
std::vector<int> g_rate;
bool g_ready = false;
double g_now = 0;   // WorldTimer stand-in (real time, held in a pause)

struct Event {           // Sound::CollisionEvent + its CSTATE_Collision / SFXObj_Collision
    bool attached = false;
    double time = 0;     // CollisionTime
    Vec3 pos{};          // InitialContactPoint (the 3D object position)
    uint32_t actor = 0, actee = 0, desc = 0;
    int intensity = 0, volume = 0x7FFF, stitch = -1;
    int paramsVol = 0;   // cStichWrapper SndParams.Vol
};
Event g_states[10];

struct Voice {           // cSampleWarpper
    int state = -1, sample = 0, priority = 0, localVol = 0, pitch = 0x1000;
    int status = 0;      // 0 off, 1 queued, 2 playing
    float delay = 0;     // Offset (s) still to wait
    double pos = 0;      // read position in source frames
};
std::vector<Voice> g_voices;
CRITICAL_SECTION g_lock;
bool g_lockInit = false, g_paused = false;
HWAVEOUT g_out = nullptr;
HANDLE g_event = nullptr, g_thread = nullptr;
volatile LONG g_quit = 0;
WAVEHDR g_hdr[kBufs]{};
int16_t g_buf[kBufs][kBufFrames];
unsigned g_rng = 0x1234567u;
unsigned g_started = 0, g_hits = 0;
// log counters: no audio event (AudioQuadratic 0 / past AudioCullDist), intensity <= 9, repeat within 0.25 s, no free state
unsigned g_culled = 0, g_quiet = 0, g_repeat = 0, g_busy = 0, g_played = 0;
double g_logWindow = -1; int g_logged = 0;   // played-stitch lines: at most 8 a second

int Random(int n) {   // EAXSound::Random stand-in
    if (n <= 0) return 0;
    g_rng = g_rng * 1103515245u + 12345u;
    return int((g_rng >> 8) % unsigned(n));
}

bool Camera(Vec3* pos, Vec3* fwd) {
    __try {
        if (!game::Read<BYTE>(kView1Active)) return false;
        const BYTE* cam = game::Read<const BYTE*>(kView1Camera);
        if (!cam) return false;
        const float* p = reinterpret_cast<const float*>(cam + 0x40);
        const float* f = reinterpret_cast<const float*>(cam + 0x50);
        *pos = {p[0], p[1], p[2]};
        *fwd = {f[0], f[1], f[2]};
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

// SFXCTL_3DObjPos::SetCameraAngle: bACos of the 2-D direction camera -> object against the camera direction, the other
// side as ~angle (bAngle, 65536 a turn)
unsigned CameraAngle(const Vec3& obj, const Vec3& cam, const Vec3& fwd) {
    float px = obj.x - cam.x, py = obj.y - cam.y;
    const float pl = sqrtf(px * px + py * py);
    if (pl > 0) { px /= pl; py /= pl; }
    float dx = fwd.x, dy = fwd.y;
    const float dl = sqrtf(dx * dx + dy * dy);
    if (dl > 0) { dx /= dl; dy /= dl; }
    float d = px * dx + py * dy;
    d = d < -1 ? -1 : d > 1 ? 1 : d;
    unsigned a = unsigned(acosf(d) * (32768.0f / 3.14159265f)) & 0xFFFF;
    if (-py * dx + px * dy < 0.0f) a = ~a & 0xFFFF;
    return a;
}

// NFSMixMap::Update3DMixCtls for 3D control 0x90070001 (n3DSTATEINFOID: distance type 0 = DIST_TO_PLYR_CAM, azimuth
// type 0 = AZIM_TO_PLYR_CAM; curves 0x4444: SHAPE_DWN_ONE_MIN_EQPWR; Q0 0x003C000A, Q1-Q3 0x0019000A) -> dBRolloff
int Rolloff(const Vec3& obj, int* azimOut) {
    Vec3 cam, fwd;
    if (!Camera(&cam, &fwd)) { *azimOut = 0; return -10000; }   // no 3D object input (pInputs[15] & 1 clear)
    const float dist = hypotf(obj.x - cam.x, obj.y - cam.y);     // SetDMIX_Input(1, bDistBetween(2-D) x 100) x 0.01
    const unsigned az = CameraAngle(obj, cam, fwd);
    *azimOut = int(az);
    static const float kMin[4] = {10, 10, 10, 10}, kMax[4] = {60, 25, 25, 25};
    const int quad = int(az >> 14) & 3, next = (quad + 1) & 3;
    const int ratio = int(az) - quad * 0x4000;                   // uAverage
    float fd[2] = {dist, dist};
    const float mn[2] = {kMin[quad], kMin[next]}, mx[2] = {kMax[quad], kMax[next]};
    if (fd[0] > mx[0] && fd[0] > mx[1]) return -10000;
    for (int i = 0; i < 2; ++i) {
        fd[i] = std::max(mn[i], std::min(mx[i], fd[i]));
        fd[i] = (fd[i] - mn[i]) / (mx[i] - mn[i]);
    }
    const int q0 = mwmix::ShapeDownOneMinEqPwr(int(fd[0] * 32767.0f));
    const int q1 = ratio != 0 ? mwmix::ShapeDownOneMinEqPwr(int(fd[1] * 32767.0f)) : 0x7FFF;
    const int q15 = ((q0 * (0x7FFF - (ratio << 1))) >> 15) + ((q1 * (ratio << 1)) >> 15);   // GetAzimShapeOutput
    return mwmix::HundredthsDbFromQ15(q15);
}

// ProcessMixMap's curve control: Q15Val = ((0x7FFF - curve) x nRatio) >> 15, out = dB(0x7FFF - Q15Val) + nOffset;
// swing < 0: nOffset 0, nRatio = 0x7FFF - Q15(swing). Curve SHAPE_DWN_LINEAR = 0x7FFF - input.
int CurveCtl(int input, int swing) {
    const int curve = 0x7FFF - std::max(0, std::min(0x7FFF, input));
    const int ratio = 0x7FFF - mwmix::Q15FromHundredthsDb(swing);
    return mwmix::HundredthsDbFromQ15(0x7FFF - (((0x7FFF - curve) * ratio) >> 15));
}

struct Mix { int db3d, dbSfx, dbPov, total, q15, azim; };
// eVOL_COLLISION_SMOKABLE_WORLD (MixMasterChannels, master channel 4 preset 0x2C0BFF4F: 3D index 0, -177)
Mix SmackableWorldVol(const Vec3& pos) {
    Mix m{};
    m.db3d = Rolloff(pos, &m.azim);
    const float sfx = game::MasterVolume() * mwmix::PlayerSfxVolume();
    m.dbSfx = CurveCtl(int((1.0f - sfx) * 32767.0f), -10000);   // SFXCTL_MasterVol input 3 (fvol 1)
    const int view = game::Read<int>(kPlayerView);
    m.dbPov = CurveCtl(view <= 0 ? 0 : view == 1 ? 4000 : 0x7FFF, -155);   // SFXCTL_Physics input 6
    const int output = -700 + m.dbSfx + m.dbPov;   // UpdateMasterChannels: MixData + inputs (sub channel 0, ctl 6)
    m.total = std::max(-10000, std::min(0, m.db3d + output - 177));
    m.q15 = mwmix::Q15FromHundredthsDb(m.total);
    return m;
}

// STATEMGR_Collision.cpp GetCollisionPriority
int Priority(const Event& e) {
    auto is = [&](uint32_t d) { return (e.desc & d) == d; };
    if (is(SD_EVENT)) return 10;
    if (is(SD_PRIMARY)) {
        if (is(SD_WALL) || is(SD_TWO_CAR)) return e.intensity > 100 ? 9 : 8;
        if (is(SD_SMOKABLE)) return e.intensity > 100 ? 7 : 6;
        return 7;
    }
    if (is(SD_CAR)) {
        if (is(SD_WALL) || is(SD_TWO_CAR)) return e.intensity > 100 ? 6 : 5;
        if (is(SD_SMOKABLE) && e.intensity > 100) return 5;
        return 4;
    }
    if (is(SD_SMOKABLE) && is(SD_WALL) && e.intensity > 100) return 4;
    return 3;
}

void Detach(int s) {   // CSTATE_Collision::Detach -> SFXObj_Collision::Destroy (the stitch's samples go)
    g_states[s].attached = false;
    g_voices.erase(std::remove_if(g_voices.begin(), g_voices.end(), [&](const Voice& v) { return v.state == s; }), g_voices.end());
}

// CSTATEMGR_Collision::GetFreeState
int FreeState(const Event& e) {
    if (e.desc & SD_SMOKABLE)
        for (const Event& c : g_states)
            if (c.attached && g_now - c.time <= 0.25 && (c.desc & SD_SMOKABLE) && (e.intensity <= 70 || c.intensity >= 70) &&
                ((e.actor == c.actor && e.actee == c.actee) || (e.actor == c.actee && e.actee == c.actor)))
                return -2;   // a duplicate
    for (int s = 0; s < 10; ++s) if (!g_states[s].attached) return s;
    int low = -1, lowP = 11;
    for (int s = 0; s < 10; ++s) { const int p = Priority(g_states[s]); if (p < lowP) { lowP = p; low = s; } }
    if (Priority(e) > lowP) { Detach(low); return low; }
    return -1;
}

// cSTICH_PlayBack::Prune / cSampleWarpper::Prune: samples of priority <= p, queued first, then playing
void Prune() {
    int n = int(std::count_if(g_voices.begin(), g_voices.end(), [](const Voice& v) { return v.status != 0; })) - 25;
    for (int p = 0; n > 0 && p <= 10; ++p)
        for (int st : {1, 2})
            for (Voice& v : g_voices)
                if (n > 0 && v.status == st && v.priority <= p) { v.status = 0; --n; }
    g_voices.erase(std::remove_if(g_voices.begin(), g_voices.end(), [](const Voice& v) { return v.status == 0; }), g_voices.end());
}

// ---- output: one waveOut stream, voices mixed on its thread
void FillBuffer(int16_t* out) {
    static float acc[kBufFrames];
    memset(acc, 0, sizeof acc);
    EnterCriticalSection(&g_lock);
    if (!g_paused) {
        const float dtFrame = 1.0f / kOutRate;
        for (Voice& v : g_voices) {
            if (v.status == 0 || v.state < 0) continue;
            const std::vector<int16_t>& pcm = g_pcm[v.sample];
            const double step = double(g_rate[v.sample]) / kOutRate * v.pitch / 4096.0;
            const int vol = (v.localVol * g_states[v.state].paramsVol) >> 15;   // cSampleWarpper::Update
            const float gain = std::max(0, std::min(0x7FFF, vol)) / 32767.0f;
            for (int i = 0; i < kBufFrames; ++i) {
                if (v.status == 1) {
                    v.delay -= dtFrame;
                    if (v.delay > 0) continue;
                    v.status = 2; ++g_started;
                }
                const size_t k = size_t(v.pos);
                if (k + 1 >= pcm.size()) { v.status = 0; break; }
                const float f = float(v.pos - double(k));
                acc[i] += (pcm[k] + (pcm[k + 1] - pcm[k]) * f) * gain;
                v.pos += step;
            }
        }
    }
    LeaveCriticalSection(&g_lock);
    for (int i = 0; i < kBufFrames; ++i) out[i] = int16_t(std::max(-32768.0f, std::min(32767.0f, acc[i])));
}

DWORD WINAPI MixThread(void*) {
    while (!g_quit) {
        WaitForSingleObject(g_event, 50);
        for (int b = 0; b < kBufs && !g_quit; ++b) {
            if (!(g_hdr[b].dwFlags & WHDR_DONE)) continue;
            FillBuffer(g_buf[b]);
            g_hdr[b].dwFlags &= ~WHDR_DONE;
            waveOutWrite(g_out, &g_hdr[b], sizeof(WAVEHDR));
        }
    }
    return 0;
}

bool OpenOutput() {
    if (g_out) return true;
    WAVEFORMATEX fmt{};
    fmt.wFormatTag = WAVE_FORMAT_PCM; fmt.nChannels = 1; fmt.nSamplesPerSec = kOutRate;
    fmt.wBitsPerSample = 16; fmt.nBlockAlign = 2; fmt.nAvgBytesPerSec = kOutRate * 2;
    g_event = CreateEventA(nullptr, FALSE, FALSE, nullptr);
    if (waveOutOpen(&g_out, WAVE_MAPPER, &fmt, DWORD_PTR(g_event), 0, CALLBACK_EVENT) != MMSYSERR_NOERROR) {
        g_out = nullptr;
        Log("NF16 collision audio: waveOut open failed");
        return false;
    }
    for (int b = 0; b < kBufs; ++b) {
        memset(g_buf[b], 0, sizeof g_buf[b]);
        g_hdr[b] = {};
        g_hdr[b].lpData = reinterpret_cast<LPSTR>(g_buf[b]);
        g_hdr[b].dwBufferLength = sizeof g_buf[b];
        waveOutPrepareHeader(g_out, &g_hdr[b], sizeof(WAVEHDR));
        waveOutWrite(g_out, &g_hdr[b], sizeof(WAVEHDR));
    }
    g_quit = 0;
    g_thread = CreateThread(nullptr, 0, MixThread, nullptr, 0, nullptr);
    Log("NF16 collision audio: waveOut stream open (%d Hz mono, %d x %d frames)", kOutRate, kBufs, kBufFrames);
    return true;
}

}  // namespace

bool Init(const char* mwDir) {
    if (!g_lockInit) { InitializeCriticalSection(&g_lock); g_lockInit = true; }
    const int n = introaudio::LoadAbkTable(mwDir, "SOUND\\IG_GLOBAL\\Stich_Collision_MB.abk", "AEMS_StichCollision", g_pcm, g_rate);
    int lo = 1 << 30, hi = 0;
    for (size_t i = 0; i < g_rate.size(); ++i) if (g_rate[i]) { lo = std::min(lo, g_rate[i]); hi = std::max(hi, g_rate[i]); }
    int maxSample = 0;
    for (const mw::StitchSample& s : mw::kStitchSamples) maxSample = std::max(maxSample, int(s.sample));
    g_ready = n > 0 && maxSample < int(g_pcm.size());
    Log("NF16 collision audio: AEMS_StichCollision player table %d entries, %d decoded (%d-%d Hz); %d collision stitches, "
        "sample index max %d, %d smackables -> %s", int(g_pcm.size()), n, n ? lo : 0, hi, mw::kStitchCount, maxSample,
        mw::kSmackableAudioCount, g_ready ? "ready" : "unavailable");
    return g_ready;
}

void Hit(const char* smackable, int action, uint32_t actor, uint32_t actee, float impulse, const Vec3& closing, const Vec3& pos,
         bool primary) {
    if (!g_ready || !smackable || action < 0 || action > 3) return;
    const mw::SmackableAudio* sa = nullptr;
    for (int i = 0; i < mw::kSmackableAudioCount && !sa; ++i)
        if (!strcmp(mw::kSmackableAudio[i].smackable, smackable)) sa = &mw::kSmackableAudio[i];
    if (!sa) return;
    const mw::EffectLink& link = sa->link[action];
    if (link.effect < 0) return;
    // Effects::DoHit
    if (!(Dot(closing, closing) > 1.0f)) return;
    const float range = link.hi - link.lo;
    const float intensity = range > 1e-6f ? std::max(0.0f, std::min((impulse - link.lo) / range, 1.0f)) : 0.0f;
    if (intensity <= 0.0f) return;
    // world effect 0x786C40 (audio branch)
    const mw::CollisionEffect& fx = mw::kCollisionEffects[link.effect];
    Vec3 cam, fwd;
    const float dist = Camera(&cam, &fwd) ? Len(pos - cam) : 1e9f;
    float mag = ((intensity * fx.quad[3] + fx.quad[2]) * intensity + fx.quad[1]) * intensity + fx.quad[0];
    mag = std::max(0.0f, std::min(1.0f, mag));
    static const char* const kAct[4] = {"OnHitGround", "OnHitWorld", "OnHitObject", "OnDetached"};
    char what[200];
    sprintf_s(what, "%s %s impulse %.2f (%.0f-%.0f) closing %.2f m/s -> intensity %.2f, %s audio %.2f at %.1f m", smackable,
              kAct[action], impulse, link.lo, link.hi, Len(closing), intensity, fx.name, mag, dist);
    if (!(mag > 0.0f) || dist > fx.cull || fx.impact < 0) { ++g_culled; return; }
    // CollisionEvent::Play / ctor (DistanceToView <= 100 m holds: AudioCullDist is less)
    const mw::AudioImpact& ai = mw::kAudioImpacts[fx.impact];
    Event e;
    e.desc = ai.desc | (primary ? SD_PRIMARY : 0);
    e.intensity = int(mag * 127.0f);
    e.actor = actor; e.actee = actee; e.pos = pos; e.time = g_now;
    if ((e.desc & 6) == 6 && e.intensity <= 9) { ++g_quiet; return; }
    // InitAsImpact
    int levels = 0;
    while (levels < 4 && ai.count[levels]) ++levels;
    if (!levels) return;
    const int level = std::max(0, std::min(int(mag * float(levels - 1) + 0.5f), levels - 1));
    static int counter = 0;
    ++counter;
    const int index = counter % ai.count[level];
    e.stitch = ai.levels[level][index];
    e.volume = ai.vol[level];
    if (e.stitch < 0 || e.stitch >= mw::kStitchCount) return;
    ++g_hits;
    if (!(e.desc & SD_SMOKABLE) || (e.desc & 0x412) == 0x412) {   // SFXObj_Collision::InitSFX: only the smackable-world slot is ported
        Log("NF16 hit: %s: %s description 0x%X uses a mixer slot not ported", what, ai.name, e.desc);
        return;
    }
    EnterCriticalSection(&g_lock);
    const int s = FreeState(e);
    if (s < 0) {
        LeaveCriticalSection(&g_lock);
        ++(s == -2 ? g_repeat : g_busy);
        return;
    }
    e.attached = true;
    const Mix m = SmackableWorldVol(pos);
    const int impactVol = (m.q15 * e.volume) >> 15;   // ProcessUpdate impactParams.Vol
    e.paramsVol = (impactVol * 0x7FFF) >> 15;          // cStichWrapper::Play StitchSpecificVol
    g_states[s] = e;
    // cStichWrapper::Play: a cSampleWarpper per sample ref, queued
    const mw::Stitch& st = mw::kStitches[e.stitch];
    char list[400]; int at = 0; list[0] = 0;
    for (int i = 0; i < st.count; ++i) {
        const mw::StitchSample& r = mw::kStitchSamples[st.first + i];
        Voice v;
        v.state = s; v.sample = r.sample; v.priority = r.priority; v.status = 1;
        v.localVol = r.rndVol ? int(r.vol) - Random(r.rndVol) : int(r.vol);
        const int localPitch = r.rndPitch ? int(r.pitch) - Random(abs(r.rndPitch)) : int(r.pitch);
        v.pitch = std::max(0, std::min(0x2000, localPitch));   // cSampleWarpper::Update
        v.delay = std::min(4000, int(r.offset)) * 0.001f;
        if (g_pcm[v.sample].size() < 2) continue;
        g_voices.push_back(v);
        if (at < 360) at += sprintf_s(list + at, sizeof list - at, " %d@%dms/v%d/p%d", r.sample, int(r.offset), (v.localVol * e.paramsVol) >> 15, v.pitch);
    }
    Prune();
    LeaveCriticalSection(&g_lock);
    ++g_played;
    if (g_now - g_logWindow >= 1.0) { g_logWindow = g_now; g_logged = 0; }
    if (++g_logged <= 8) Log("NF16 hit: %s: %s level %d/%d stitch %d (0x%08X) mVolume %d, state %d; mix 3D %.2f SFX %.2f POV %.2f base -7.00 preset "
        "-1.77 = %.2f dB (Q15 %d) -> stitch vol %d; samples (index@offset/vol/pitch):%s", what, ai.name, level, levels, e.stitch, st.hash,
        e.volume, s, m.db3d / 100.0f, m.dbSfx / 100.0f, m.dbPov / 100.0f, m.total / 100.0f, m.q15, e.paramsVol, list);
    OpenOutput();
}

void Update(bool inWorld, bool paused, float realDt) {
    if (!g_ready || !g_lockInit) return;
    if (!inWorld) { Reset(); return; }
    EnterCriticalSection(&g_lock);
    g_paused = paused;
    if (!paused) g_now += realDt;
    for (int s = 0; s < 10; ++s) {
        Event& e = g_states[s];
        if (!e.attached) continue;
        // SFXObj_Collision::UpdateParams: the stitch has stopped -> Detach
        const bool playing = std::any_of(g_voices.begin(), g_voices.end(), [&](const Voice& v) { return v.state == s && v.status != 0; });
        if (!playing) { Detach(s); continue; }
        // ProcessUpdate: the mixer output for the 3D position now
        const Mix m = SmackableWorldVol(e.pos);
        e.paramsVol = (m.q15 * e.volume) >> 15;
    }
    g_voices.erase(std::remove_if(g_voices.begin(), g_voices.end(), [](const Voice& v) { return v.status == 0; }), g_voices.end());
    LeaveCriticalSection(&g_lock);
    static double logAt = 0;
    static unsigned lastStarted = 0;
    if (g_now >= logAt && g_started != lastStarted) {
        logAt = g_now + 1.0;
        int att = 0;
        for (const Event& e : g_states) att += e.attached;
        Log("NF16 collision audio: %u stitches played (%u impacts: %u repeats within 0.25 s, %u with all states busy), %u samples "
            "started, %d collisions attached, %d voices; not events: %u culled (AudioCullDist / magnitude 0), %u at intensity <= 9",
            g_played, g_hits, g_repeat, g_busy, g_started, att, int(g_voices.size()), g_culled, g_quiet);
        lastStarted = g_started;
    }
}

void Reset() {
    if (!g_lockInit) return;
    EnterCriticalSection(&g_lock);
    for (int s = 0; s < 10; ++s) g_states[s].attached = false;
    g_voices.clear();
    LeaveCriticalSection(&g_lock);
}

}  // namespace collisionaudio
