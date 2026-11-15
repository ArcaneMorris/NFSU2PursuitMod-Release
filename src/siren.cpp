#include "siren.h"
#include "game.h"
#include <windows.h>
#include <mmsystem.h>
#include <math.h>
#include <stdio.h>
#include <vector>
#pragma comment(lib, "winmm.lib")

void Log(const char* fmt, ...);

namespace siren {
namespace {

constexpr int kRate = 32000;          // Most Wanted's siren samples are 32 kHz mono
constexpr int kBufSamples = 1024;
constexpr int kNumBufs = 4;

HWAVEOUT g_out = nullptr;
HANDLE g_thread = nullptr;
HANDLE g_event = nullptr;
volatile LONG g_running = 0;
volatile float g_targetLoud = 0.0f;
volatile LONG g_yelp = 0;
float g_master = 0.6f;

short g_bufs[kNumBufs][kBufSamples];
WAVEHDR g_hdrs[kNumBufs];

// MW's siren loops (tools/ea_audio.py extracts them from SOUND/IG_GLOBAL/SIREN_MB.abk):
// wail and yelp, each with a close and a distant recording.
struct Loop {
    std::vector<short> pcm;
    size_t pos = 0;
    float Next() {
        float v = pcm[pos] / 32768.0f;
        if (++pos >= pcm.size()) pos = 0;
        return v;
    }
};
Loop g_wail, g_wailFar, g_yelp_, g_yelpFar;
bool g_haveSamples = false;

// State touched only by the audio thread.
float g_loud = 0.0f, g_yelpMix = 0.0f;
double g_phase = 0.0, g_sweep = 0.0;   // fallback synth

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

float Synth(bool yelp) {
    const double sweepRate = yelp ? 1.0 / 0.32 : 1.0 / 4.2;
    g_sweep += sweepRate / kRate;
    if (g_sweep >= 1.0) g_sweep -= 1.0;
    double s = yelp ? (g_sweep < 0.5 ? g_sweep * 2 : 2 - g_sweep * 2)
                    : (g_sweep < 0.7 ? g_sweep / 0.7 : (1.0 - g_sweep) / 0.3);
    g_phase += (650.0 + 850.0 * s) / kRate;
    if (g_phase >= 1.0) g_phase -= 1.0;
    double p = g_phase * 6.283185307;
    return float((sin(p) + 0.35 * sin(3 * p) + 0.15 * sin(5 * p)) * 0.37);
}

void Fill(short* out) {
    const float target = g_targetLoud * g_master * game::MasterVolume();
    const float yelpTarget = g_yelp ? 1.0f : 0.0f;
    for (int i = 0; i < kBufSamples; ++i) {
        g_loud += (target - g_loud) * 0.0006f;          // ~50 ms smoothing
        g_yelpMix += (yelpTarget - g_yelpMix) * 0.0003f; // ~100 ms crossfade between wail and yelp
        float v;
        if (g_haveSamples) {
            // Close recording up front, distant one as the unit falls back (loudness is distance-driven).
            float close = g_loud * 2.0f > 1.0f ? 1.0f : g_loud * 2.0f;
            float wail = close * g_wail.Next() + (1 - close) * g_wailFar.Next();
            float yelp = close * g_yelp_.Next() + (1 - close) * g_yelpFar.Next();
            v = wail * (1 - g_yelpMix) + yelp * g_yelpMix;
        } else {
            v = Synth(g_yelpMix > 0.5f);
        }
        float s = v * g_loud * 32767.0f;
        out[i] = short(s > 32767 ? 32767 : s < -32768 ? -32768 : s);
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

}  // namespace

bool Start(float masterVolume, const char* soundDir) {
    if (g_out) return true;
    g_master = masterVolume;
    char p[MAX_PATH];
    auto load = [&](const char* name, Loop& l) {
        sprintf_s(p, "%s%s", soundDir, name);
        return LoadWav(p, l.pcm);
    };
    g_haveSamples = load("siren_wail.wav", g_wail) && load("siren_wail_far.wav", g_wailFar) &&
                    load("siren_yelp.wav", g_yelp_) && load("siren_yelp_far.wav", g_yelpFar);
    Log(g_haveSamples ? "siren: Most Wanted siren samples loaded from %s"
                      : "siren: MW samples not found in %s (run tools/ea_audio.py siren), using the synthesized siren",
        soundDir);
    WAVEFORMATEX fmt = {};
    fmt.wFormatTag = WAVE_FORMAT_PCM;
    fmt.nChannels = 1;
    fmt.nSamplesPerSec = kRate;
    fmt.wBitsPerSample = 16;
    fmt.nBlockAlign = 2;
    fmt.nAvgBytesPerSec = kRate * 2;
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

void Set(float loudness, bool yelp) {
    g_targetLoud = loudness < 0 ? 0 : loudness > 1 ? 1 : loudness;
    g_yelp = yelp ? 1 : 0;
}

}  // namespace siren
