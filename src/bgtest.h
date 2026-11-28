// Unattended background testing (see bgtest.cpp): "-bgtest" on the command line.
#pragma once
#include <windows.h>

namespace bgtest {

bool Init();               // reads the command line; call at startup
bool On();
void OnFrame(HWND game);   // once the game window exists: wraps its activation, hides it, mutes it
void StartCareer();        // presses through the menus into career free roam (virtual keyboard)
void Hold(BYTE dik, DWORD ms);   // virtual keyboard: holds a key from now, for ms
bool Tap(BYTE dik);        // virtual keyboard: one 70 ms press now, once the queue is idle (false: still busy)
bool Probe();              // "-probe" too: find the car's control inputs instead of the pursuit test (autotest.cpp)

}  // namespace bgtest
