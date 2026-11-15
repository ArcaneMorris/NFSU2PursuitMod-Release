// Most Wanted's cop engine sound through U2's AI racer engine audio (see copengine.cpp).
#pragma once

#include <windows.h>

namespace copengine {

// Tables + hooks at startup; `detour` is dllmain's Detour.
bool Install(bool (*detour)(DWORD target, void* fn, int len, DWORD* trampoline));
// U2 high-frame-rate fix: audio objects step by real time (engine sound / rev needle shift glide); [Audio]
// EngineRpmFollow also lifts U2's per-tick rate limit on the engine sound's rpm.
void InstallRpmFollow(bool (*detour)(DWORD target, void* fn, int len, DWORD* trampoline));
// Copies MW's CAR_70 banks and GIN files into U2's SOUND\ENGINE when missing (both dirs end with a backslash).
void CopyAssets(const char* mwDir, const char* u2Dir);
// Car audio registration (0x4690E0): a police car goes to the AI racer engines; true if it was one.
bool AddCar(void* audio, void* car);

}  // namespace copengine
