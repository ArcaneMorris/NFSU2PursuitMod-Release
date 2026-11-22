#include "siren.h"
#include "game.h"
#include "mw_siren.h"
#include <windows.h>
#include <mmsystem.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <vector>
#pragma comment(lib, "winmm.lib")

void Log(const char* fmt, ...);

// MW's COP_SIREN AEMS module, SIREN class (SIREN_MB.abk: entry +0x28 program 0x1AC, +0x2C instance template 0x71C,
// size 0x688), ported from its compiled program and the engine's node functions (speed.exe import table 0x90BC40,
// loader 0x81AB36; TECHNICAL_REFERENCE §7.7 MW cop sirens). The program runs once per engine tick (0x9C1B54: 20 ms
// default, clamped 10..100). Per instance, per tick:
//   close = F1D 100 ms (DISTANCE table (F0F, 200 entries) x VOL / 32767), far = F1D 100 ms ((0x7FFF - table) x VOL
//   / 32767); group levels from the TYPE edge triggers (F0A / F0C): wail 32767 on WAIL, yelp on YELP and DIE, phaser
//   on SCREAM; player targets = level x close|far x (0x7FFF - DIE volume envelope) / 32767^2 (F15), phaser = level x
//   (VOL x 8000 / 32767) x 0x7FFF / 32767^2; each player's volume = F1D 120 ms of its target; a wail / yelp pair plays
//   while either volume gates on (F0F over the 50-entry 0/1 table: above ~334) and restarts its sample when it gates
//   on again; the phaser always runs. Pitch (all players) = min(3950 + PITCH_OFFS + random 0..300 drawn on the
//   instance's first tick (F07), 0x2000) - DIE pitch envelope; the engine plays a sample at its rate x pitch / 4096
//   (0x81EFB2). DIE: pitch / volume envelopes (F0E) and the instance kills itself 1.5 s in (F0B -> F0D -> F04).
// Sample players: 0 yelp far (bank 2), 1 yelp close (1), 2 wail close (3), 3 wail far (4), 4 phaser (5).
// Volume param = linear x / 32767 (0x81A02F). Pan: MW's stereo table (0x81FB87 / 0x81FE64: speakers at 90 and 270
// degrees, equal-power sin / cos between them, 256 steps of PAN >> 8, gains in 1/255).
namespace siren {
namespace {

constexpr int kRate = 32000;          // Most Wanted's siren samples are 32 kHz mono
constexpr int kBufFrames = 1024;
constexpr int kNumBufs = 4;
constexpr float kTickMs = 20.0f;      // the AEMS engine tick (default)

HWAVEOUT g_out = nullptr;
HANDLE g_thread = nullptr;
HANDLE g_event = nullptr;
volatile LONG g_running = 0;
volatile LONG g_mute = 0;
float g_master = 0.6f;

short g_bufs[kNumBufs][kBufFrames * 2];
WAVEHDR g_hdrs[kNumBufs];

enum { P_YELP_FAR, P_YELP, P_WAIL, P_WAIL_FAR, P_PHASER, P_COUNT };
std::vector<short> g_pcm[P_COUNT];
bool g_haveSamples = false, g_havePhaser = false;
unsigned char g_panL[256], g_panR[256];

// ---- engine nodes ----
// F1D: glide to the target over `time` ms (rate recomputed when the target or time changes), x mult / 4096
struct Glide {
    float cur = 0, rate = 0;
    int lastTarget = 0, lastTime = 0;
    int Step(int target, int time) {
        if (float(target) == cur) return target;
        if (target != lastTarget || time != lastTime) {
            lastTarget = target; lastTime = time;
            if (time <= 0) { cur = float(target); return target; }
            rate = float(target - cur) / float(time) * kTickMs * (1.0f / 4096.0f);
        }
        cur = 4096.0f * rate + cur;
        if ((rate >= 0 && cur > target) || (rate < 0 && cur < target)) cur = float(target);
        return int(lrintf(cur));
    }
};

// F0F over the module's DISTANCE table (type int, 200 entries, 0..0x400, scale 0.1943359375)
int DistanceTable(int d) {
    if (d < 0) d = 0;
    if (d > 0x400) d = 0x400;
    const float f = float(d) * 0.1943359375f;
    const int i = int(lrintf(f - 0.5f));
    const float fr = f - float(i);
    const int j = i + 1 < 200 ? i + 1 : 199;
    const int a = mwsiren::kDistanceTable[i], b = mwsiren::kDistanceTable[j];
    return int(lrintf(float(a) + float(b - a) * fr));
}

// F0F over the 50-entry s8 table at +0x1114 (0, then 1: 0..0x7FFF, scale 49 / 32767): the players' on gate
int Gate(int v) {
    if (v < 0) v = 0;
    if (v > 0x7FFF) v = 0x7FFF;
    const float f = float(v) * 0.00149540696f;
    const int i = int(lrintf(f - 0.5f));
    if (i >= 1) return 1;
    return int(lrintf(f - float(i)));   // i == 0: 0 + (1 - 0) x frac
}

// F0E: breakpoint envelope (segments of ms / value), started by state 1
struct Envelope {
    const float (*seg)[2]; int count;
    int idx = 0; float left = 0, step = 0, cur = 0; int prevState = 0;
    void Begin() { left = seg[idx][0]; step = (seg[idx][1] - cur) / seg[idx][0] * kTickMs; }
    int Step(int state) {
        if (state == 1 && prevState == 0) { idx = 0; cur = 0.0f; Begin(); }
        else if ((state == 1 || state == 3) && idx < count) {
            left -= kTickMs;
            if (left > 0) cur += step;
            else { cur = seg[idx][1]; ++idx; if (idx < count) Begin(); else cur = 0.0f; }
        } else if (state != 2) cur = 0.0f;
        prevState = state;
        return int(lrintf(cur));
    }
};
// F0E @+0x150 (pitch drop) and @+0x1D4 (volume fall) of the SIREN template
const float kDiePitch[8][2] = {{1, 0}, {90, 282}, {320, 1147}, {127, 980}, {198, 1700}, {118, 1595}, {396, 2002}, {250, 2200}};
const float kDieVolume[4][2] = {{1, 0}, {1273, 32767}, {226, 32767}, {4.2949673e10f, 32767}};

// One Csis::SIREN instance (the module state) and what the game thread set
struct Voice {
    // member data (game thread)
    int type = OFF, vol = 0, pitchOffs = 0, distance = 0, pan = 0;
    // module state (game thread)
    bool alive = false, killed = false;
    int group = -1, rnd = 0;
    bool dieStarted = false; float dieMs = 0;
    Glide close, far_, player[P_COUNT];
    Envelope diePitch{kDiePitch, 8}, dieVolume{kDieVolume, 4};
    int pv[P_COUNT] = {};   // players' volumes
    bool pairOn[2] = {false, false};
    int pitch = 4096;
};
Voice g_voice[kVoices];
float g_tickAcc = 0.0f;

// What the audio thread reads (written by the game thread after each tick)
struct Out { volatile float gain[P_COUNT]; volatile float rate; volatile float panL, panR; volatile LONG restart[2]; volatile LONG on[2]; };
Out g_outv[kVoices];

// Audio thread state
struct Play { double pos[P_COUNT] = {}; float gain[P_COUNT] = {}; float panL = 0, panR = 0; double phase = 0, sweep = 0; LONG restartSeen[2] = {0, 0}; };
Play g_play[kVoices];

void Tick(Voice& v) {
    if (v.type == OFF) {   // CARSFX_Siren deleted its Csis::SIREN
        if (v.alive) { const Voice keep = v; v = Voice{}; v.type = keep.type; }
        return;
    }
    if (!v.alive) { v.alive = true; v.rnd = rand() % 301; }   // F07 on the instance's first tick (base 0, range 0x12D)
    if (v.killed) return;
    if (v.type >= WAIL && v.type <= DIE) v.group = v.type;   // F0A edge triggers -> F0C level selectors
    const int table = DistanceTable(v.distance);
    const int closeT = int(lrintf(float(table) * float(v.vol) * (1.0f / 32767.0f)));
    const int farT = int(lrintf(float(table < 0x7FFF ? 0x7FFF - table : 0) * float(v.vol) * (1.0f / 32767.0f)));
    const int c = v.close.Step(closeT, 100), f = v.far_.Step(farT, 100);
    const int dieState = v.dieStarted || v.group == DIE ? 1 : 0;
    if (v.group == DIE) v.dieStarted = true;
    const int dieVol = v.dieVolume.Step(dieState), diePitch = v.diePitch.Step(dieState);
    const float keep = float(dieVol < 0x7FFF ? 0x7FFF - dieVol : 0);
    const float kScale = 1.0f / (32767.0f * 32767.0f);
    const float lw = v.group == WAIL ? 32767.0f : 0.0f, ly = (v.group == YELP || v.group == DIE) ? 32767.0f : 0.0f;
    const float lp = v.group == SCREAM ? 32767.0f : 0.0f;
    const int tgt[P_COUNT] = {
        int(lrintf(ly * float(f) * keep * kScale)), int(lrintf(ly * float(c) * keep * kScale)),
        int(lrintf(lw * float(c) * keep * kScale)), int(lrintf(lw * float(f) * keep * kScale)),
        int(lrintf(lp * float(int(lrintf(float(v.vol) * 8000.0f * (1.0f / 32767.0f)))) * 32767.0f * kScale))};
    for (int p = 0; p < P_COUNT; ++p) v.pv[p] = v.player[p].Step(tgt[p], 120);
    v.pairOn[0] = (Gate(v.pv[P_YELP]) + Gate(v.pv[P_YELP_FAR])) > 0;
    v.pairOn[1] = (Gate(v.pv[P_WAIL]) + Gate(v.pv[P_WAIL_FAR])) > 0;
    int pitch = 3950 + v.pitchOffs + v.rnd;
    if (pitch > 0x2000) pitch = 0x2000;
    pitch -= diePitch;
    v.pitch = pitch < 0 ? 0 : pitch;
    if (v.dieStarted) { v.dieMs += kTickMs; if (v.dieMs > 1500.0f) v.killed = true; }   // F0B 1500 ms -> F04
}

void Publish(int k) {
    Voice& v = g_voice[k];
    Out& o = g_outv[k];
    const bool sounding = v.alive && !v.killed;
    for (int p = 0; p < P_COUNT; ++p) {
        int x = sounding ? v.pv[p] : 0;
        if (x > 0x7FFF) x = 0x7FFF;
        if (x < 0) x = 0;
        const bool on = p == P_PHASER ? sounding : (sounding && v.pairOn[p <= P_YELP ? 0 : 1]);
        o.gain[p] = on ? float(x) / 32767.0f : 0.0f;
    }
    for (int q = 0; q < 2; ++q) {
        const LONG on = sounding && v.pairOn[q] ? 1 : 0;
        if (on && !o.on[q]) o.restart[q] = o.restart[q] + 1;   // a pair starting again plays its sample from the top
        o.on[q] = on;
    }
    o.rate = float(v.pitch) / 4096.0f;
    const int i = (v.pan >> 8) & 0xFF;
    o.panL = g_panL[i] / 255.0f;
    o.panR = g_panR[i] / 255.0f;
}

// MW 0x81FB87 for two output channels: speaker A = 90 degrees (channel 0), B = 270 (channel 1)
void BuildPan() {
    for (int idx = 0; idx < 256; ++idx) {
        const float x = float(idx << 8) * 0.0054931640625f;
        float a, b, xx;
        if (x > 90.0f) {
            if (x >= 270.0f) { a = 90.0f; b = -90.0f; xx = x - 360.0f; }
            else { a = 90.0f; b = 270.0f; xx = x; }
        } else { a = 90.0f; b = -90.0f; xx = x; }
        const float t = ((xx * 0.0174532942f - b * 0.0174532942f) / (a * 0.0174532942f - b * 0.0174532942f)) * 1.57079637f;
        g_panL[idx] = (unsigned char)lrintf(sinf(t) * 255.0f);
        g_panR[idx] = (unsigned char)lrintf(cosf(t) * 255.0f);
    }
}

bool LoadWav(const char* path, std::vector<short>& out) {
    FILE* f = nullptr;
    if (fopen_s(&f, path, "rb") || !f) return false;
    char riff[12];
    bool ok = fread(riff, 1, 12, f) == 12 && !memcmp(riff, "RIFF", 4) && !memcmp(riff + 8, "WAVE", 4);
    int channels = 0, rate = 0, bits = 0;
    while (ok) {
        char id[4];
        DWORD size;
        if (fread(id, 1, 4, f) != 4 || fread(&size, 4, 1, f) != 1) { ok = false; break; }
        if (!memcmp(id, "fmt ", 4)) {
            WORD tag, ch, align, bps;
            DWORD sr, avg;
            ok = fread(&tag, 2, 1, f) && fread(&ch, 2, 1, f) && fread(&sr, 4, 1, f) && fread(&avg, 4, 1, f) &&
                 fread(&align, 2, 1, f) && fread(&bps, 2, 1, f);
            channels = ch; rate = int(sr); bits = bps;
            fseek(f, long(size) - 16, SEEK_CUR);
        } else if (!memcmp(id, "data", 4)) {
            if (channels != 1 || rate != kRate || bits != 16) { ok = false; break; }
            out.resize(size / 2);
            ok = fread(out.data(), 2, out.size(), f) == out.size() && !out.empty();
            break;
        } else {
            fseek(f, long(size + (size & 1)), SEEK_CUR);
        }
    }
    fclose(f);
    return ok;
}

float Next(int p, double& pos, float rate) {
    const std::vector<short>& s = g_pcm[p];
    const size_t n = s.size();
    if (pos >= double(n)) pos = fmod(pos, double(n));
    const size_t i = size_t(pos);
    const float fr = float(pos - double(i));
    const float v = (s[i] * (1.0f - fr) + s[i + 1 < n ? i + 1 : 0] * fr) / 32768.0f;
    pos += rate;
    return v;
}

float Synth(Play& v, bool yelp, float rate) {
    const double sweepRate = yelp ? 1.0 / 0.32 : 1.0 / 4.2;
    v.sweep += sweepRate * rate / kRate;
    if (v.sweep >= 1.0) v.sweep -= 1.0;
    double s = yelp ? (v.sweep < 0.5 ? v.sweep * 2 : 2 - v.sweep * 2)
                    : (v.sweep < 0.7 ? v.sweep / 0.7 : (1.0 - v.sweep) / 0.3);
    v.phase += (650.0 + 850.0 * s) * rate / kRate;
    if (v.phase >= 1.0) v.phase -= 1.0;
    double ph = v.phase * 6.283185307;
    return float((sin(ph) + 0.35 * sin(3 * ph) + 0.15 * sin(5 * ph)) * 0.37);
}

void Fill(short* out) {
    const float master = g_mute ? 0.0f : g_master * game::MasterVolume();
    float tg[kVoices][P_COUNT], rate[kVoices], pl[kVoices], pr[kVoices];
    for (int k = 0; k < kVoices; ++k) {
        Play& v = g_play[k];
        for (int q = 0; q < 2; ++q)
            if (g_outv[k].restart[q] != v.restartSeen[q]) {
                v.restartSeen[q] = g_outv[k].restart[q];
                const int a = q == 0 ? P_YELP_FAR : P_WAIL, b = q == 0 ? P_YELP : P_WAIL_FAR;
                v.pos[a] = v.pos[b] = 0.0;
            }
        for (int p = 0; p < P_COUNT; ++p) tg[k][p] = g_outv[k].gain[p];
        rate[k] = g_outv[k].rate;
        pl[k] = g_outv[k].panL; pr[k] = g_outv[k].panR;
    }
    for (int i = 0; i < kBufFrames; ++i) {
        float L = 0.0f, R = 0.0f;
        for (int k = 0; k < kVoices; ++k) {
            Play& v = g_play[k];
            // per-sample interpolation of the 20 ms parameter steps (~5 ms)
            v.panL += (pl[k] - v.panL) * 0.006f;
            v.panR += (pr[k] - v.panR) * 0.006f;
            float s = 0.0f;
            bool any = false;
            for (int p = 0; p < P_COUNT; ++p) {
                v.gain[p] += (tg[k][p] - v.gain[p]) * 0.006f;
                if (v.gain[p] > 1e-5f) any = true;
            }
            if (!any) continue;
            if (g_haveSamples) {
                for (int p = 0; p < P_COUNT; ++p) {
                    if (v.gain[p] <= 1e-5f) continue;
                    if (p == P_PHASER && !g_havePhaser) continue;
                    s += v.gain[p] * Next(p, v.pos[p], rate[k]);
                }
            } else {
                const float w = v.gain[P_WAIL] + v.gain[P_WAIL_FAR], y = v.gain[P_YELP] + v.gain[P_YELP_FAR] + v.gain[P_PHASER];
                s = Synth(v, y > w, rate[k]) * (w + y);
            }
            L += s * v.panL;
            R += s * v.panR;
        }
        const float l = L * master * 32767.0f, r = R * master * 32767.0f;
        out[2 * i] = short(l > 32767 ? 32767 : l < -32768 ? -32768 : l);
        out[2 * i + 1] = short(r > 32767 ? 32767 : r < -32768 ? -32768 : r);
    }
}

DWORD WINAPI AudioThread(LPVOID) {
    for (int i = 0; i < kNumBufs; ++i) {
        Fill(g_bufs[i]);
        waveOutWrite(g_out, &g_hdrs[i], sizeof(WAVEHDR));
    }
    while (g_running) {
        WaitForSingleObject(g_event, 100);
        for (int i = 0; i < kNumBufs; ++i) {
            if (g_running && (g_hdrs[i].dwFlags & WHDR_DONE)) {
                Fill(g_bufs[i]);
                waveOutWrite(g_out, &g_hdrs[i], sizeof(WAVEHDR));
            }
        }
    }
    return 0;
}

// -sirenmodtest (test switch): the module alone on a fixed sequence (DISTANCE 300, VOL 0x7FFF: WAIL 40 ticks, YELP
// 15, WAIL 15, SCREAM 15, YELP 15, WAIL 15), logged per tick, to compare with the emulation of MW's own program
// (scratchpad aems_emu.py run5).
void SelfTest() {
    Voice v;
    v.vol = 0x7FFF; v.distance = 300;
    const int seq[6][2] = {{WAIL, 40}, {YELP, 15}, {WAIL, 15}, {SCREAM, 15}, {YELP, 15}, {WAIL, 15}};
    int t = 0;
    for (const auto& st : seq)
        for (int i = 0; i < st[1]; ++i, ++t) {
            v.type = st[0];
            Tick(v);
            if (i < 8 || i == st[1] - 1)
                Log("sirenmodtest %4d ms T%d Wc %d%c Wf %d Yc %d%c Yf %d Ph %d pitch %d", t * 20, st[0], v.pv[P_WAIL],
                    v.pairOn[1] ? 'P' : '-', v.pv[P_WAIL_FAR], v.pv[P_YELP], v.pairOn[0] ? 'P' : '-', v.pv[P_YELP_FAR],
                    v.pv[P_PHASER], v.pitch);
        }
}

}  // namespace

bool Start(float masterVolume, const char* soundDir) {
    if (g_out) return true;
    g_master = masterVolume;
    if (strstr(GetCommandLineA(), "-sirenmodtest")) SelfTest();
    BuildPan();
    char p[MAX_PATH];
    auto load = [&](const char* name, int player) {
        sprintf_s(p, "%s%s", soundDir, name);
        return LoadWav(p, g_pcm[player]);
    };
    g_haveSamples = load("siren_wail.wav", P_WAIL) && load("siren_wail_far.wav", P_WAIL_FAR) &&
                    load("siren_yelp.wav", P_YELP) && load("siren_yelp_far.wav", P_YELP_FAR);
    g_havePhaser = g_haveSamples && load("siren_scream.wav", P_PHASER);
    if (g_haveSamples)
        Log(g_havePhaser ? "siren: Most Wanted siren samples loaded from %s (4 voices, MW SIREN module)"
                         : "siren: Most Wanted siren samples loaded from %s (4 voices; no siren_scream.wav: the scream is silent)",
            soundDir);
    else
        Log("siren: MW samples not found in %s (run tools/ea_audio.py siren), using the synthesized siren", soundDir);
    WAVEFORMATEX fmt = {};
    fmt.wFormatTag = WAVE_FORMAT_PCM;
    fmt.nChannels = 2;
    fmt.nSamplesPerSec = kRate;
    fmt.wBitsPerSample = 16;
    fmt.nBlockAlign = 4;
    fmt.nAvgBytesPerSec = kRate * 4;
    g_event = CreateEventA(nullptr, FALSE, FALSE, nullptr);
    if (waveOutOpen(&g_out, WAVE_MAPPER, &fmt, DWORD_PTR(g_event), 0, CALLBACK_EVENT) != MMSYSERR_NOERROR) {
        g_out = nullptr;
        return false;
    }
    for (int i = 0; i < kNumBufs; ++i) {
        g_hdrs[i] = {};
        g_hdrs[i].lpData = reinterpret_cast<LPSTR>(g_bufs[i]);
        g_hdrs[i].dwBufferLength = sizeof(g_bufs[i]);
        waveOutPrepareHeader(g_out, &g_hdrs[i], sizeof(WAVEHDR));
    }
    g_running = 1;
    g_thread = CreateThread(nullptr, 0, AudioThread, nullptr, 0, nullptr);
    return g_thread != nullptr;
}

void Stop() {
    if (!g_out) return;
    g_running = 0;
    SetEvent(g_event);
    if (g_thread) { WaitForSingleObject(g_thread, 1000); CloseHandle(g_thread); g_thread = nullptr; }
    waveOutReset(g_out);
    for (int i = 0; i < kNumBufs; ++i) waveOutUnprepareHeader(g_out, &g_hdrs[i], sizeof(WAVEHDR));
    waveOutClose(g_out);
    g_out = nullptr;
    CloseHandle(g_event);
}

void SetVoice(int i, int type, int vol, int pitchOffs, int distance, int pan) {
    if (i < 0 || i >= kVoices) return;
    Voice& v = g_voice[i];
    v.type = type;
    v.vol = vol < 0 ? 0 : vol > 0x7FFF ? 0x7FFF : vol;                          // SetVOL
    v.pitchOffs = pitchOffs < -0x4000 ? -0x4000 : pitchOffs > 0x4000 ? 0x4000 : pitchOffs;   // SetPITCH_OFFS
    v.distance = distance < 0 ? 0 : distance > 0x400 ? 0x400 : distance;      // SetDISTANCE
    v.pan = pan < 0 ? 0 : pan > 0xFFFF ? 0xFFFF : pan;                         // SetPAN
}

void Update(float dtSeconds) {
    g_tickAcc += dtSeconds * 1000.0f;
    if (g_tickAcc > 200.0f) g_tickAcc = 200.0f;   // (a long frame: at most 10 ticks)
    bool ticked = false;
    while (g_tickAcc >= kTickMs) {
        g_tickAcc -= kTickMs;
        for (auto& v : g_voice) Tick(v);
        ticked = true;
    }
    if (ticked) for (int k = 0; k < kVoices; ++k) Publish(k);
}

void Mute(bool mute) { g_mute = mute ? 1 : 0; }

}  // namespace siren
