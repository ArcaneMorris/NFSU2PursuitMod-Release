// MW particle effects (Ecstasy EmitterSystem, nfsmw Ecstasy/EmitterSystem.cpp) for the effects the mod plays: the tyre
// burst (pvehicle OnTireBlow = effects/carblowtire -> emittergroup fxcar_tireblow). U2 adaptation: drawn as camera-facing
// textured quads through the overlay's world pass (MW's particle renderer isn't ported).
#pragma once
#include "game.h"

namespace mwfx {
using game::Vec3;

// effects/carblowtire at a wheel: `pos` the wheel centre, fwd / side / up the car's axes (the effect's frame), `vel` the
// car's velocity (MotionInherit).
void TireBlow(const Vec3& pos, const Vec3& fwd, const Vec3& side, const Vec3& up, const Vec3& vel);
// Advance the particles by dt seconds, then draw them (overlay world view set by the caller; camera right / up axes).
void UpdateAndDraw(float dt, const float right[3], const float up[3]);
int Count();
// NF18, VehicleRenderConn::Effect at a car's engine position (CarRenderConn::UpdateEffects): key 2 = ecar DeathEffect
// (fxcar_cop_death1), 1 = DamageEffect (fxcar_cop_damage1), 0 = stopped; not `visible` = stopped (controls held). Call
// once a frame per cop car before UpdateAndDraw; a car not called in a frame loses its effect and particles. cam / camFwd
// = the camera (EmitterSystem::IsCloseEnough).
void EngineEffect(const void* car, int key, bool visible, const Vec3& pos, const Vec3& fwd, const Vec3& side, const Vec3& up,
                  const Vec3& vel, float dt, const Vec3& cam, const Vec3& camFwd);

}  // namespace mwfx
