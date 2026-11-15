#pragma once
#include <stdint.h>
#include <vector>
namespace introaudio {
bool Init(const char* mwDir, float volume);
bool Play();
void Tick(bool paused);
void Stop();
bool Playing();
unsigned Starts();
// A NISAudio.big moment stream as MW's Csis::SoundFX_Select(aud_moment_strm stream, param) picks it: the bit ordinals of
// the two vault masks select the NISAudio.idx row. Stereo 16-bit PCM, interleaved.
bool LoadMoment(const char* mwDir, int typeBit, int paramBit, std::vector<int16_t>& pcm, int& rate, uint32_t* offset = nullptr);
// MW Csis::FX_UVES(arg, ...): SOUND\IG_GLOBAL\FX_Misc_MB.abk module FX_UVES, player table entry `arg` (0/1/2 -> bank
// samples 2/3/4). Mono 16-bit PCM.
bool LoadUves(const char* mwDir, int arg, std::vector<int16_t>& pcm, int& rate, uint32_t* sample = nullptr);
// The same for any MW .abk (`file` relative to the MW folder) and Csis module name: player table entry `arg`.
bool LoadAbk(const char* mwDir, const char* file, const char* module, int arg, std::vector<int16_t>& pcm, int& rate,
             uint32_t* sample = nullptr);
// NF16: every player table entry of the module (the file read once); returns how many decoded.
int LoadAbkTable(const char* mwDir, const char* file, const char* module, std::vector<std::vector<int16_t>>& pcm,
                 std::vector<int>& rate);
}
