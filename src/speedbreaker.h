// NF14: Most Wanted's Speedbreaker (MW code name GameBreaker). The player toggles it with G (MW key table 0x8F6E84:
// DirectInput 0x9D Right Ctrl or 0x22 G; Right Ctrl is U2's drag shift-down); the world slows to a quarter of its speed while the charge drains, and the
// charge refills above 100 mph. Ported from MW's LocalPlayer (DoGameBreaker / ToggleGameBreaker / CanDoGameBreaker)
// and QuickGame::OnManageTime (speed.exe 0x6F4D10); U2's simulation speed is the float [0x7A5730] that U2's frame
// step (0x601A60) multiplies the real frame time by (read nowhere else).
#pragma once

namespace speedbreaker {

// Every frame. `allowed`: the mod and the feature are on and U2 is in a world. `nis`: a cinematic is on screen (MW
// INIS::Exists / [0x9885C8]): arrest scene, pursuit-start camera or U2 hiding its HUD for a scene.
void Tick(bool allowed, bool nis);
float Charge();          // 0..1 (MW LocalPlayer +0x84, the HUD meter's value)
bool Active();           // MW InGameBreaker
float CollisionMassScale();   // the player's mass factor in body-body collisions: MW's 2 while Active, else 1
// U2's body pair solver 0x5AF0E0 (its one call, 0x5B2784): MW's Speedbreaker collision mass
void __fastcall PairSolveHook(unsigned char* pair);
unsigned long* PairSolveOriginal();
float SimSpeed();        // the speed written to U2 (1 = normal)
void Reset(bool full);   // MW ResetGameBreaker: charge full or empty, Speedbreaker off
void Restore();          // normal speed back in U2 (mod off / unload)
bool Init(const char* mwDir, float volume);   // MW's FX_UVES start / end sounds from FX_Misc_MB.abk
// Handling while it runs: around U2's tyre pass 0x5A38E0 (called by pursuit.cpp's hook) and on its aerodynamics 0x59E620
void BeforeTyres(unsigned char* wheels);
void AfterTyres(unsigned char* wheels);
void __fastcall AeroHook(int* self, void* edx, float* out);
unsigned long* AeroOriginal();
float PlayerDownforcePerMps();   // B69: the player car's downforce / mass per m/s (m/s^2 per m/s), 0 until measured above 15 m/s
void __fastcall PhysSteerHook(unsigned char* self, void*, unsigned angle);   // 0x59DEF0, steering of PhysMov (mode 1, the player in real play)
void __fastcall PhysWheelsHook(unsigned char* self);   // 0x5ABDF0, wheel pass of PhysMov
unsigned long* PhysSteerOriginal();
unsigned long* PhysWheelsOriginal();
float* SteerDragAddr();   // the steering-drag factor U2's wheel finish 0x59D600 reads (fmul at 0x59D884)
// U2's traffic-crash camera gate 0x5F1EE0, called at 0x604BA6 (0x604740) and 0x5A00E2 (0x59FB70)
int __fastcall CrashCamGate(int carState);
unsigned long* CrashCamOriginal();

}  // namespace speedbreaker
