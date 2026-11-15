// Most Wanted's flashing cop light bar, drawn by U2's light flare renderer (see lightbar.cpp).
#pragma once

#include <windows.h>

namespace lightbar {

// Extends U2's flare types with MW's cop lights and hooks the car flare builder/drawer; `detour` is dllmain's Detour.
bool Install(bool (*detour)(DWORD target, void* fn, int len, DWORD* trampoline));

}  // namespace lightbar
