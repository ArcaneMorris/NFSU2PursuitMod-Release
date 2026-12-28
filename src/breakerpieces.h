// NF11 1d/1e: MW's breaker pieces. When a breaker fires, MW's script spawns the model's pieces (ESpawnFragment, hide
// parent) as rigid bodies; this module ports MW's RigidBody (integration, drag, sleep, ground / object collision
// response with Dynamics::Collision::Moment::React) for them, with U2 contact detection (breakerpieces.cpp).
#pragma once
#include "game.h"
#include <vector>

namespace mw { struct BreakerModel; struct BreakerPiece; }
namespace mwcarfrag { struct Fragment; }

namespace pieces {
using game::Vec3;

// A car the pieces collide with (MW: every awake rigid body). U2 adaptation: the cars the mod tracks.
// animating: a moment scene drives it. R (haveR): the body's axes in the world (rows forward, side, up: U2's rigid body
// matrix, kRbMatrix); without it the box is flat on the heading.
struct Car { void* car; Vec3 pos, vel, heading; float mass; bool animating = false; float R[9] = {}; bool haveR = false; };

// MW smackable NO_CAR_EFFECT (attributes.bin): RBVehicle::ModifyCollision (nfsmw RBVehicle.cpp) makes the car immobile
// in a collision with a free smackable that has it, so the car keeps its speed and the object takes the whole impulse.
// B70 named deviation (user 2026-11-10): woodenscaffolding counts as set (MW: false, MASS 10000).
bool NoCarEffect(const char* smackable);

// The pieces of breaker `breaker` (spot index) at rest where the intact model stands: the breaker model's frame at
// `spot` (z = the ground under it, the model's lowest point on it) turned by `headingDeg`. support: the hit support
// circle (-1 none): explosions tied to another support part's script don't fire (kBreakerExplosions support).
void Spawn(int breaker, const mw::BreakerModel& md, const Vec3& spot, float headingDeg, int support = -1);
// NF6: pieces `first`..+`count` of kBreakerPieces in group `group` (>= kPropGroup: a roadblock prop's, never shifted by
// OnErase), lowest model point `loZ` on `spot`'s z.
constexpr int kPropGroup = 100000;
void SpawnPieces(int group, int first, int count, float loZ, const Vec3& spot, float headingDeg, const char* label);
// B105: true when car c's box (moved by its velocity x dt) touches one of md's pieces in the intact pose Spawn gives them:
// MW detaches a support out of the car's own rigid-body contact with it (see breakerpieces.cpp). smackable (optional):
// the touched piece's MW smackable (P12: its COST_TO_STATE on the player's direct hit).
bool CarTouches(const mw::BreakerModel& md, const Vec3& spot, float headingDeg, const Car& c, float dt,
                const char** smackable = nullptr);
// B116: false for a support MW gives no box against cars (BoundFlags without 0x4): the water tower's centre pole.
bool SupportSolid(const mw::BreakerModel& md, int support);
void Clear(int breaker);
// B28/NF1: one MW smackable car fragment (ESpawnFragment handler 0x63B320): body rows R / position x (the car model frame in
// the world), velocity v, spin w. ignoreCar: the car it came off (U2 adaptation: the piece code's car is one 4.6 x 1.9 x 1.4 m
// box, which holds the part itself, so the fragment doesn't collide with its own car). Returns the body id (0: none).
constexpr int kCarFragGroup = 200000;
unsigned SpawnBody(int group, const mw::BreakerPiece& p, const float R[9], const Vec3& x, const Vec3& v, const Vec3& w, void* ignoreCar);
bool BodyPose(unsigned id, float R[9], Vec3* x);   // false once the body is gone (KILL_OFF_SCREEN, Clear)
// B28/NF1: MW's joint (0x48CDD0 / 0x48C5D0) between a car and one of its fragments (the doors); see breakerpieces.cpp.
// SetCarFrame: the car's model frame in the world now (rows, origin), false when the car is gone.
void SetCarFrame(bool (*fn)(void* car, float R[9], Vec3* x));
bool AddJoint(unsigned body, void* car, const mwcarfrag::Fragment& f);   // removes the car's other joints first (0x48CD20)
void KillJoints(void* car);   // EKillJoint (0x638C90 -> 0x48CD20)
int JointCount(void* car);
void OnErase(int breaker);   // a spot was deleted: later spots move down one index
int Count(int breaker);
// One simulation step for all pieces; `addCarVel` changes a car's velocity on the ground plane.
void Update(float dt, std::vector<Car> cars, void (*addCarVel)(void* car, const Vec3& dv));
// Draws the pieces (overlay world view already set); tex = overlay ids per mw::kBreakerTextures entry.
void Draw(const int* tex, const float view[16], const float proj[16]);

}  // namespace pieces
