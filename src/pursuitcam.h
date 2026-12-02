// NF3: Most Wanted's pursuit-start camera (CDActionTrackCop): when a pursuit starts the view swings round and zooms in
// on the nearest unit chasing the player for 2 s (MW camera director +0x2B4, TrackCar camera mover aimed at the cop).
#pragma once
#include "game.h"
#include <vector>

namespace pursuitcam {
using game::Vec3;

// MW 0x471BF0 -> 0x469EC0: the player became a pursuit's target.
// U2 adaptation (B44): start the paused 2 s shot immediately, with actual initiating units supplied by the caller.
// Returns false when no usable shot is available; the pursuit then starts without waiting.
bool OnPursuitStart(const Vec3& player, const std::vector<Vec3>& units, bool sound = true);
// Each frame (MW camera director 0x479DE0 / 0x479900); shot endpoints were captured at pursuit start.
void Tick(float dt, bool paused);
void Cancel();   // releases only the camera's own pause and mover on world exit/mod disable
bool Active();   // the cop camera is on screen
// Hides U2's HUD while a holder wants it hidden (call every frame with the state), restores it when none does.
// Holders: HUD_HOLD_RESULTS (MW's post-pursuit screens), HUD_HOLD_SPEEDBREAKER (NF14: MW fades its HUD out).
enum { HUD_HOLD_RESULTS = 1, HUD_HOLD_SPEEDBREAKER = 2, HUD_HOLD_PHOTO = 4 };   // 4: NF17 photo mode
void HoldHudHidden(bool on, int holder = HUD_HOLD_RESULTS);
bool HudHeld();
// B106: the hide again at U2's frame tail (0x5CBADC, before its HUD draws): widgets such as the Bank amount and the SMS
// icon show their objects during U2's own update, after the per-frame hold
void ReapplyHudHidden();   // some holder has U2's HUD hidden
bool HudHeldBy(int holder);

}  // namespace pursuitcam
