// Most Wanted's flashing cop light bar, drawn by U2's light flare renderer (see lightbar.cpp).
#pragma once

#include <windows.h>

namespace lightbar {

// Extends U2's flare types with MW's cop lights and hooks the car flare builder/drawer; `detour` is dllmain's Detour.
bool Install(bool (*detour)(DWORD target, void* fn, int len, DWORD* trampoline));

// NF18 (MW CarRenderConn::TestVisibility / Ecstasy renderModifier, for the cop smoke): a cop car U2 drew in view this
// frame or the last; how many were drawn with the light bar on. EndFrame once a frame, after the per-car smoke update.
bool Drawn(const void* car);
int CherryCount();
void EndFrame();

}  // namespace lightbar
