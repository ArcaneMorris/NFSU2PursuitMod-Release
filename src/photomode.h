// NF17 photo mode (user 2026-11-22: "a photo mode for the game that is independent of DebugMenu").
// [Hotkeys] PhotoMode (P) holds the world (U2's pause flag, as the pursuit-start shot), hides the HUD and puts U2's own
// free camera, DebugWorldCameraMover (0x455B10, update 0x44D420, director case 2 of 0x5F1FD0), on the player view.
// U2 reads that camera's controls from debug pad actions 0x56-0x69 (handler 0x451310) that no retail key reaches;
// the mod writes the same fields from the keyboard (named U2 adaptation). [Hotkeys] PhotoShot (Space) saves a PNG
// to the game's Photos folder.
#pragma once

namespace photomode {

void Tick();      // each frame from the frame hook: keys, entry / exit, the -phototest script
bool Active();
bool TestCopShotDone(const char* model);   // NF5 -copshot: this model has been photographed
    // the photo camera is on screen
void Draw();      // inside the overlay draw callback while Active(): the help line and the "saved" note
void Cancel();    // leaves photo mode (world exit, mod shutdown)
void InstallKeyFilter();   // hide the photo-mode key from U2's keyboard (action-mapped) in gameplay: U2 binds P to its pause
// U2's HUD mask call 0x600595 (0x600590 -> 0x600090): returns 0 while photo mode is on (U2 hides its whole HUD)
unsigned __int64 __fastcall HudMaskHook(void* player);
unsigned long* HudMaskOriginal();
void HudMaskHooked();   // the call was patched

}  // namespace photomode
