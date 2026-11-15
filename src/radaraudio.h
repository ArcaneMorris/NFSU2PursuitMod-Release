#pragma once
namespace radaraudio {
bool Init(const char* mwDir,float volume);
void Ping();
void Tick(bool available);
void Stop();
}
