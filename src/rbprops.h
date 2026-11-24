// NF6 stage 2/3: MW's roadblock props - sawhorses (layout type 2) and spike belts (type 3) - and MW's spiked tyres.
//
// MW (PC 0x43DD30 / nfsmw AICopManager::CreateRoadBlock): each prop is IPlaceableScenery::CreateInstance(solid, smackable
// key) placed at the piece's position, facing the road direction turned by the piece angle (Util_GenerateMatrix(facing,
// ground normal)), then IRoadBlock::AddSmackable(prop, is spike belt) (+0x32 counts spike belts) and
// IPursuit::NotifySpikeStripDeployed. AIRoadBlock::ReleaseAllSmackables destroys them when the roadblock goes.
// Spike belt: behaviour SpikeStrip (nfsmw Physics/Behaviors/SpikeStrip.cpp) punctures each tyre on the ground whose box
// (car axes, wheel centre, half dims 0.15 x radius x radius, swept by velocity x dt) meets the belt's (model axes,
// model origin, the collision bounds' half dims) - only on an ISpikeable car (DamageRacer: racers, not cops).
// DamageRacer: punctured -> blown after Tweak_SpikedTireBlowTime 0.5 s; SuspensionRacer::TuneWheelParams: a blown tyre
// brakes 1.0, e-brake 0, traction x 0.3 (Tweak_BlownTireBrake / Ebrake / Traction).
#pragma once
#include "game.h"
#include <vector>

namespace rbprops {
using game::Vec3;

struct Hitter { void* car; Vec3 pos, vel, heading; float mass; bool player; };

// A prop of roadblock `rb` (type 2 sawhorse / 3 spike belt) at `pos` facing `facing` (U2 world, ground plane).
void Place(int rb, int type, const Vec3& pos, const Vec3& facing);
void Release(int rb);       // AIRoadBlock::ReleaseAllSmackables (the pieces of a broken sawhorse stay)
void Clear();               // the world is gone
int SpikeBelts(int rb);     // IRoadBlock +0x32
int Count();                // props in the world (all roadblocks)
// Sawhorse contacts (any hitter) and the spike belts against the player's tyres.
void Update(float dt, const std::vector<Hitter>& hitters, void (*addCarVel)(void* car, const Vec3& dv));
// Draws the intact props (overlay world view already set); tex = overlay ids per mw::kBreakerTextures entry.
void Draw(const int* tex);

// The player's spiked tyres for U2's PhysMov wheel pass (mover +0x38.. wheel i): MW's blown-tyre traction scale
// (1 or 0.3) and whether it's blown (brake 1, e-brake 0).
float TyreTraction(int wheel);
bool TyreBlown(int wheel);
void ResetTyres();          // DamageRacer::ResetDamage
// The player touched a prop of roadblock `rb` (MW's collision callback on its smackable): type 3 spike belt, 2 sawhorse;
// type 4 (rb -1): one of the player's tyres blew (MW's "TireBlown" game-play moment).
void SetPlayerContact(void (*cb)(int rb, int type, float speed));
// MW's puncture / blow-out sounds (CARSFX_RoadNoise transitions SPIKESTRIP / BLOWN) from the MW install.
void Init(const char* mwDir, float volume);

}  // namespace rbprops
