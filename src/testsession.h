// Player testing tools are U2 adaptations, not MW gameplay ports.
#pragma once
#include <windows.h>

namespace testsession {
// Opt-in via [Debug] DebugMenu = 1 or -debugmenu (legacy alias -pursuittest); runs before U2 initializes its profile filesystem.
bool Init(char* statsIni, bool iniRequested);
void AfterAsis();   // B123: once every ASI is loaded: chains a mod that moves the save folder
void OnFrame();
bool Requested();
bool Ready();
bool VerifyStorage();
const char* Reason();
const char* Directory();
void LogReady();
void Record(const char* line);
// DB17 thread-safe bounded history; backend states never assert user audibility.
void AudioEvent(const char* backend, const char* state, int cue, const char* reason);
int AudioHistory(char out[][256], int maximum);
bool Capture(const char* iniPath, const char* label);
}  // namespace testsession
