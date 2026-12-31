// U2 stand-in for MW's world raycast WCollisionMgr::CheckHitWorld (0x7854B0): U2 has no ray query, so the segment is
// tested against U2's own world collision polygons (the per-section packs of chunk 0x80034130, the ones its ground
// lookup 0x5E72E0 and the car collision gather 0x5E0D30 read).
#pragma once
#include "game.h"

namespace worldray {
using game::Vec3;

// U2 polygon categories (pack record byte +3, sorted by 0x5E0D30): 0 = the rest, 2 and 8 = the two flagged kinds.
enum { CAT_PLAIN = 1, CAT_F2 = 2, CAT_F8 = 4, CAT_ALL = 7 };
// Flag (not a category): only steep polygons (|normal z| < 0.5), the stand-in for MW's barrier strips (0x7732B0: vertical).
enum { STEEP_ONLY = 8 };

// First hit of the segment a -> b against the polygons of the given categories; false when the line is clear.
// normal: as MW's barrier test 0x7732B0 gives it (out +0x10): horizontal, unit length, flipped to face a.
bool Hit(const Vec3& a, const Vec3& b, int cats, Vec3* hit = nullptr, Vec3* normal = nullptr);
// The same, with the hit polygon's own unit normal (z up) instead of the barrier-style horizontal one.
bool HitSurface(const Vec3& a, const Vec3& b, int cats, Vec3* hit, Vec3* surfaceNormal);
// Logs (and resets) the rays cast since the last call and their time (with the 30 s "frames:" line).
void LogStats();
// Test aid (-raytest): logs the polygons around p per category and 8 horizontal rays from p, the first along fwd
// (then every 45 deg to the left).
void Dump(const Vec3& p, const Vec3& fwd);
// B126 diagnostic: the nearest steep polygons within r of p, those of switched-off barrier groups too, and the barrier
// groups U2 collides `car` with (car +0x5C4 pack: count +0x2F0, group records +0x2F4).
void LogAround(const char* what, void* car, const Vec3& p, float r);

}  // namespace worldray
