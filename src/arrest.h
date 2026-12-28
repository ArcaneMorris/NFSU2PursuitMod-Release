// NF2 part 2: MW's arrest cinematic after a bust. MW: the bust meter shows "BUSTED" (0x595A40), the arrest NIS picked
// by heat (0x44D770) plays with BUSTED_OVERLAY.fng over it, then the results page and the ticket. U2 plays the converted
// MW scenes (tools\convert_nis.py) through its own scene player (0x827B88), placed at the suspect's car.
#pragma once
#include <windows.h>
#include "game.h"

namespace arrest {

// Picks and starts loading the arrest scene for this heat (MW 0x44D770). False when no scene can play (scene table
// missing, the picked bundle not converted / installed, U2's loader busy).
// selectedScene is a DB5-only explicit catalogue selection; nullptr keeps MW's random pick.
bool Start(int heat, void* cop = nullptr, const char* selectedScene = nullptr);
int SceneCount();                  // includes index0: normal heat-based random choice
const char* SceneName(int index);  // nullptr for index0 / invalid; other names are stable
struct Status {
    const char* phase;
    const char* scene;
    const char* reason;
    int heat, hash, instance, cameraMode;
    bool loadAccepted, playbackStarted, ownsPause;
    float time, length;
};
Status GetStatus();                // observation only; retains last failure/completion reason
bool NativeBusy();                // includes other U2 scene-player instances / pending load
bool StreamingReady();            // U2 world streamer complete; never waits or pauses
bool OwnsCar(void* car);   // B40: retained traffic-slot actor; cop manager must not recycle it
void Cancel(const char* reason = "CANCELLED BY CALLER"); // disable/failure while the world is still valid
// Every frame while Active(). `hold`: the scene waits to start (the BUSTED message is still up); `skip`: the player
// skips it. Returns true on the frame the scene starts playing (its length in *length).
bool Tick(bool hold, bool skip, float* length);
bool Active();     // loading or playing
bool Playing();
bool Preparing();         // owned pause/fade; must be serviced even without a simulation step
void DrawTransition();    // final full-screen cover, after any HUD drawing

// Helpers shared with the test harness (-nistest).
bool Load(int hash);                               // 0x435BE0(hash, track 0): starts loading the scene's bundle
BYTE* SceneInstance(int id);                       // 0x432490: the scene player's instance (CAnimScene) by id
void PlaceAtCar(BYTE* sc, bool start);             // the scene root on the player car (taken at the start, then held)
int BuildAndStart(int scene, int track, bool cam);  // 0x43B240 + root + 0x43AA40 (+ camera director mode 0x12)
void End(int id);                                  // as U2 0x43B570: stop, destroy, unload the scene files
bool RegisterCamera(const char* name);             // NIS\Scene_<name>_Camera.bin with U2's camera handler, once

// NF11: a breaker's moment scene (MW EPlayRaceNIS "Moment") rooted at the breaker spot; MomentTick every frame.
bool MomentStart(const char* scene, const game::Vec3& at, float headingDeg);
bool MomentActive();
// Ends a playing moment early through its normal release (NF14, user 2026-10-31: the Speedbreaker key ends the camera).
void MomentRequestEnd();
void MomentTick();
// L32: the moment is playing with MW's AI driving the player's car (EBecomeAICar .. EBecomePlayerCar)
bool MomentAiDriving();
// Patched over U2's call 0x4392C5 (0x439240 -> 0x4309D0, the per-frame pose of a scene-bound car)
void __fastcall SceneCarDriveHook(void* scene, void* edx, int slot, void* anim);
unsigned long* SceneCarDriveOriginal();
// B114: a breaker moment takes the player's car only (MW EBecomeAICar). Patched over U2's calls 0x43B135 (0x43B000 ->
// 0x4328B0, binds every race car to the scene) and 0x437A66 (0x437A00 -> 0x5EF090, the racers put back on the route).
void __fastcall SceneBindHook(void* scene);
unsigned long* SceneBindOriginal();
void __fastcall SceneEndRoutesHook(void* self);
unsigned long* SceneEndRoutesOriginal();

}  // namespace arrest
