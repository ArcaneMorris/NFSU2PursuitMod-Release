// NF16: MW's collision audio for the mod's smackables (breaker pieces, NF6 props): Effects::DoHit -> the world's effect
// audio (AudioQuadratic / AudioCullDist) -> Sound::CollisionEvent (audioimpact stitch levels) -> CSTATEMGR_Collision ->
// SFXObj_Collision -> cStichWrapper / cSampleWarpper (AEMS_StichCollision samples). Details in collisionaudio.cpp.
#pragma once
#include "game.h"
#include <stdint.h>

namespace collisionaudio {
using game::Vec3;

// Sim::Collision::Info types as Effects::OnCollision sends them to the smackable's actions
enum Action { HIT_GROUND = 0, HIT_WORLD = 1, HIT_OBJECT = 2, DETACHED = 3 };

// Stitch table (InGameB.bun) and AEMS_StichCollision samples (Stich_Collision_MB.abk) from the MW install.
bool Init(const char* mwDir);
// EffectsSmackable::OnCollision -> Effects::DoHit for smackable `smackable` (attributes.bin name): `impulse` =
// COLLISION_INFO impulseA (|Moment force| x 1 / mass), `closing` = the Moment's closing velocity, `pos` = contact point,
// `actor` / `actee` = MW world ids (0 = none), `primary` = the camera's anchor (player car) is involved.
void Hit(const char* smackable, int action, uint32_t actor, uint32_t actee, float impulse, const Vec3& closing, const Vec3& pos,
         bool primary = false);
// Every frame (real time): SFXObj_Collision::ProcessUpdate for each attached collision, cSTICH_PlayBack::Update.
void Update(bool inWorld, bool paused, float realDt);
void Reset();   // every collision detached, voices stopped (world exit)

}  // namespace collisionaudio
