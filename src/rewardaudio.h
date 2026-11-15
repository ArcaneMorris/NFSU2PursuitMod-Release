#pragma once
// MW front-end sounds of the post-pursuit screens (see rewardaudio.cpp).
namespace rewardaudio {
bool Init(const char* mwDir, float volume);
bool PlayIndex(int mwSoundIndex);   // a sound index from MW 0x5724D0, routed as MW 0x4AE8F0
bool Play();                        // index 17: the reward icon's APPEAR
void Tick(bool paused);
void Stop();
bool Playing();
unsigned Starts();
}
