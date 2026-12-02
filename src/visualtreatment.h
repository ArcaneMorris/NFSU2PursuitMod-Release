// P16 / NF3 / NF14: Most Wanted's screen treatment (IVisualTreatment, nfsmw World/VisualTreatment.cpp) and its PC
// renderer: the UVES look on a pursuit start or heat rise (TriggerUves: look transition, brightness pulse, radial
// blur) and the Speedbreaker's PursuitBreaker blend (radial blur and the vignette term). MW's own effects are loaded
// from the user's speed.exe (IDI_VISUALTREATMENT_FX, IDI_FILTER_FX) through MW's d3dx9_26.dll and run inside U2's
// frame before its HUD (pursuit.cpp HudPassHook, 0x5CBADC). U2 adaptation: U2's image has no MW look, so only MW's
// change from its default look is applied (scene + VT(now) - VT(default)); see TECHNICAL_REFERENCE §7.18b.
// Also NF14's post-crash camera motion: MW ApplyCameraShake (0x64C420) shakes nothing while the sim runs slowed.
#pragma once
#include <d3d9.h>

namespace visualtreatment {

bool Init(const char* mwDir);   // MW's speed.exe effects and GLOBAL\GLOBALB.BUN UVESVIGNETTE; false: feature off
// Every frame (dllmain). `allowed`: mod on and in a world. `nis`: MW INIS::Exists stand-in (the arrest scene).
// heat = MW IPerpetrator::GetHeat (level + fraction), pursued = IsBeingPursued, breaker = IGameState::InGameBreaker.
void Tick(bool allowed, bool nis, float heat, bool pursued, bool breaker, float realDt, bool paused);
void Render(IDirect3DDevice9* dev);   // in U2's frame, after the world, before U2's HUD
// U2's ApplyCameraShake 0x572A50 (calls 0x44BE7B, 0x453B55): MW's 0x64C420 returns while Sim::GetSpeed() < 1.
void __cdecl CameraShakeHook(int view, float* matrix);
unsigned long* CameraShakeOriginal();

}  // namespace visualtreatment
