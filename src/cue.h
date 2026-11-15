// A one-shot MW sound on its own waveOut handle (U2 adaptation shared by NF3 / NF14: MW's Csis players and NIS stream
// channel are outside U2's mixer). Gain = the caller's volume x U2 Master Volume, taken when it starts.
#pragma once
#include <windows.h>
#include <mmsystem.h>
#include <stdint.h>
#include <vector>
#include "game.h"
#pragma comment(lib, "winmm.lib")

struct OwnedCue {
    std::vector<int16_t> pcm;   // interleaved
    int rate = 0, channels = 1;
    std::vector<int16_t> play;
    HWAVEOUT out = nullptr;
    WAVEHDR hdr{};
    bool prepared = false, paused = false;

    bool Ready() const { return !pcm.empty() && rate > 0; }
    bool Playing() const { return out != nullptr; }
    void Stop() {
        if (!out) return;
        waveOutReset(out);
        if (prepared) waveOutUnprepareHeader(out, &hdr, sizeof(hdr));
        waveOutClose(out);
        out = nullptr; prepared = false; paused = false;
    }
    bool Play(float volume) {
        Stop();
        if (!Ready()) return false;
        WAVEFORMATEX fmt{};
        fmt.wFormatTag = WAVE_FORMAT_PCM; fmt.nChannels = WORD(channels); fmt.nSamplesPerSec = DWORD(rate);
        fmt.wBitsPerSample = 16; fmt.nBlockAlign = WORD(2 * channels); fmt.nAvgBytesPerSec = DWORD(rate * 2 * channels);
        if (waveOutOpen(&out, WAVE_MAPPER, &fmt, 0, 0, CALLBACK_NULL) != MMSYSERR_NOERROR) { out = nullptr; return false; }
        play = pcm;
        const float gain = volume * game::MasterVolume();
        for (auto& v : play) v = int16_t(v * gain);
        hdr = {}; hdr.lpData = reinterpret_cast<LPSTR>(play.data()); hdr.dwBufferLength = DWORD(play.size() * 2);
        prepared = waveOutPrepareHeader(out, &hdr, sizeof(hdr)) == MMSYSERR_NOERROR;
        if (!prepared || waveOutWrite(out, &hdr, sizeof(hdr)) != MMSYSERR_NOERROR) { Stop(); return false; }
        return true;
    }
    // Each frame: closes the handle once the sound has played out; holds it while `pause` (game paused / not in front).
    void Tick(bool pause) {
        if (!out) return;
        if (hdr.dwFlags & WHDR_DONE) { Stop(); return; }
        if (pause != paused) { if (pause) waveOutPause(out); else waveOutRestart(out); paused = pause; }
    }
};
