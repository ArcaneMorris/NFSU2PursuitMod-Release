// B28 / NF1: MW's visible damage on the cop cars (see copdamage.cpp).
#pragma once
#include <windows.h>

namespace copdamage {

// Hooks U2's CarRenderInfo::UpdateCarParts (0x634800).
bool Install(bool (*detour)(DWORD target, void* fn, int len, DWORD* trampoline));
// B93: hooks U2's light material loader (0x48E070) so DRIVER gets MW's values (the cop driver); before GLOBALB loads.
bool InstallLightMaterials(bool (*detour)(DWORD target, void* fn, int len, DWORD* trampoline));
// MW DamageVehicle::OnImpact's visual part (0x69C030): the zone's sequencer stimuli and its new level = min(2, ratio x
// VisualScale). other: what was hit (IMPACT_* bits).
enum { IMPACT_VEHICLE = 1, IMPACT_COP = 2, IMPACT_PLAYER = 4 };
void Impact(void* car, int zone, float ratio, float visualScale, int other, const float vel[3]);   // vel: the car's (m/s)
// The car is destroyed (IsDestroyed). totaled: by its impact damage (EVehicleDestroyed from OnImpact, zones kept);
// otherwise MW's DamageVehicle::Destroy: every zone to 6.
void Destroy(void* car, bool totaled);
// MW DamageVehicle::IsLightDamaged bits (VehicleFX::ID): EDamageLights from the sequencer; all once destroyed.
DWORD BrokenLights(void* car);
// MW DamageVehicle::ResetDamage (a new vehicle): zones cleared.
void Reset(void* car);
// MW CarRenderConn::Update -> CarRenderInfo::SetDamageInfo, every frame.
void Update();
DWORD Zones(void* car);   // DamageZone::Info value (3 bits per zone), 0 if none

// B100: MW's arrest-scene cop car doors (nfsmw Animation/AnimPlayer.cpp, World/CarRender.cpp). The COPMIDSIZEINT car
// type draws its four DAMAGE_*_DOOR parts at a blend of the body's closed / open door markers (mw_arrestdoors.h).
constexpr const char* kNisCopCar = "COPMIDSIZEINT";
void NisDoorsReset();                                                  // CarRenderInfo ctor: NISCopCarDoorOpenAmount = 0
void NisDoorStart(int door, float start, float seconds, float end);    // StartCopDoorAnim
void NisDoorsUpdate(float dt);                                         // UpdateCopDoorPositions
float NisDoorAmount(int door);

}  // namespace copdamage
