#pragma once
// B47: MW's arrest scene audio stream (NISAudio NIS_Select_End, Section_Complete), played under the arrest scene.
namespace arrestaudio {
void Init(const char* mwDir, float volume);   // mwDir ends with a backslash; empty = no MW install
bool Load(const char* sceneName);             // "ArrestF02" / "ArrestF02b"; decodes the scene's stream
bool Play();                                  // the scene starts playing (MW StartNIS)
void Stop(const char* why);                   // the scene ended / was skipped / cancelled (MW NISActivityDone)
void Tick(bool paused);
bool Playing();
}
