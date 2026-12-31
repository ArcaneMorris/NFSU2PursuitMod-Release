#pragma once
namespace mwdrive { struct CopDrivetrain; }

namespace pursuit {

// P9: a native MW speech line started (sequence name, its transcript or null): radio text.
void NativeLine(const char* sequence, const char* text);
void Force911();   // B26: nativespeech Force911State (0x70AD40)
// Called once per main-loop iteration on the game thread.
void OnFrame();
// Reads persisted heat / total bounty; call once after the config is loaded.
void Init();
// U2 accepted shop/race callbacks: NF12 active-chase restrictions and results-before-entry adaptation.
bool __cdecl ShopEnterHook();
// NF12: an active chase (not cooldown) in career free roam, when shop / garage entry is blocked: U2's engage prompt
// widget is hidden through its HUD mask bit (photomode::HudMaskHook)
bool EngageBlocked();
bool __fastcall MinimapIconHook(unsigned char* element);   // NF19: no race icons on the minimap in a chase
unsigned long* MinimapIconOriginal();
unsigned long __fastcall EngageAvailableHook(void* self, void*);
unsigned long* EngageAvailableOriginal();
unsigned long* ShopEnterOriginal();
void __cdecl RaceEnterHook();
unsigned long* RaceEnterOriginal();
// Wraps the game's traffic model assignment (call at 0x57F996) so some traffic cars are police.
void __fastcall AssignTrafficHook(void* self, void* edx, int ctx);
unsigned long* AssignTrafficOriginal();
// Wraps the traffic recycler's "park far car" call (0x40C002) so pursuing units are not recycled.
void __fastcall ParkCarHook(void* car);
unsigned long* ParkCarOriginal();
// Wraps the traffic respawner's eligibility check (call at 0x42FA8D to 0x417BB0): the cop manager's cars are skipped.
bool __fastcall RespawnCheckHook(void* self, void* edx, void* car);
unsigned long* RespawnCheckOriginal();
// Diagnostic wrappers of the respawner's placement (call 0x42FA9D to 0x42F800) and its paths (calls 0x42F86A,
// 0x42F8D7, 0x42F8F7); originals 0..3 in that order.
bool __fastcall RespawnPlaceHook(void* self, void* edx, void* car, float* pos);
bool __fastcall RespawnFirstHook(void* self, void* edx, void* car, void* player);
bool __fastcall RespawnPursuitHook(void* self, void* edx, void* car, void* player, float pos);
short __fastcall RespawnRoamHook(void* self, void* edx, void* car, void* player, float pos);
unsigned long* RespawnPlaceOriginals(int i);
// Replaces U2 0x4112A0 (call at 0x41826D): a stopped car near the player holds the traffic respawner (fix 2).
bool __fastcall StoppedCarNearHook(void* self, void* edx, void* player);
unsigned long* StoppedCarNearOriginal();
// Wraps Car::SetSimMode (detour at 0x5F46A0) so pursuing units keep full physics instead of the lane follower.
void __fastcall SetSimModeHook(void* car, void* edx, unsigned mode);
unsigned long* SetSimModeOriginal();
// Diagnostic: logs U2's Car::Reset (detour at 0x5F52C0) on the cop manager's cars.
void __fastcall CarResetHook(void* car, void* edx, const float* pos, float speed, int heading);
unsigned long* CarResetOriginal();
// U2 moving a car onto a road (traffic teleports): refused for the units in a pursuit.
void __fastcall PlaceOnRoadHook(void* car, void* edx, int a2, int a3, int a4, int a5, float a6, int a7, int a8, int a9);
unsigned long* PlaceOnRoadOriginal();
// U2's traffic recovery calls in the car update (0x601369 -> 0x409770 back onto the lane, 0x601383 -> 0x409960 hide):
// skipped for pursuit units (a unit really below the road leaves the pursuit).
// U2's tyre force pass (detour at 0x5A38E0): cop cars get MW's tires/cops YAW_SPEED on the tyres' yaw torque.
// B60: U2's contact event 0x59FB70 (contact point + impulse for MW's reaction zone)
void __fastcall BodyContactHook(unsigned char* self, void* edx, float* point, float* impulse);
unsigned long* BodyContactOriginal();
void __fastcall TyreForcesHook(unsigned char* wheels);
unsigned long* TyreForcesOriginal();
bool IsCopBody(const unsigned char* body);   // a MW cop car's rigid body (refreshed every frame)
const mwdrive::CopDrivetrain* CopBodyDrivetrain(const unsigned char* body);   // B91: its MW attributes, or null
void __fastcall ManualResetHook(void* player);
unsigned long* ManualResetOriginal();
void __stdcall TrafficRecoverHook(void* car);
unsigned long* TrafficRecoverOriginal();
void __stdcall TrafficHideHook(void* car);
unsigned long* TrafficHideOriginal();
void __cdecl HudPassHook();   // NF11: breakers drawn in U2's frame before its HUD (0x5CBADC)
unsigned long* HudPassOriginal();
void __cdecl RaceOverTextHook(void* text, unsigned hash);   // B120: U2's race-over message (0x4C83B8)
unsigned long* RaceOverTextOriginal();

// U2's navigator -> physics copy (detour at 0x5A2A60): pursuit units get MW's AI controls written in first.
void __fastcall NavBridge(void* self);
void __fastcall PhysMovControlsHook(unsigned char* self);   // 0x5AB990
unsigned long* PhysMovControlsOriginal();
unsigned long* NavBridgeOriginal();

// For the light bar (lightbar.cpp): the cop's car type, and whether a car is a unit of the current pursuit (MW turns
// a cop's lights on when its AIVehiclePursuit starts, 0x42AB80, and off when it ends, 0x409820).
int CopTypeIndex();
bool IsPursuitUnit(void* car);
bool HasLightBar(void* car);   // B64: units and roadblock cars

// Test hooks (used by the optional autotest in autotest.cpp)
void ForceStart();
bool TestPutPlayerOnRoad(float minDist, float maxDist);
bool TestPursuitActive();
int TestRaceResult();     // B120: U2's result of the player's race (0 = not finished)
void TestForceBust();     // a bust now, whatever the bust rules say
void TestForceEscape();   // the debug menu's forced escape (DB_COOLDOWN, chase state action 3)
float VtHeat();      // P16 / NF3: MW IPerpetrator::GetHeat (heat level + fraction)
bool VtPursued();    // MW IsBeingPursued
bool TestCopInView(float maxDist, const char** name);
bool TestWreckNearest(float maxDist);
// NF5 -copshot: the nearest car of a kind (0 cop, 1 traffic) within maxDist of the player whose model isn't in `done`
// (";MODEL;" list).
bool TestNearestCar(int kind, float maxDist, const char* done, void** car, float* pos3, float* heading3, char* model24);
void* TestZonePick(float maxDist, float minDot);   // B28/NF1 -dmgzonetest: nearest unit in view
bool TestZoneDamage(void* car, int zone);           // B28/NF1 -dmgzonetest
// L32: MW EBecomeAICar / EBecomePlayerCar for a breaker moment (arrest.cpp) and the AI drive each frame
bool MomentAiBegin();   // false: not started (no body / road net)
void MomentAiEnd(const char* why);
void MomentAiDrive(float dt);
void TestDrivePlayer(float dt);
// -bustme: the player car brakes to a halt (gas 0, brake 1) so the cops can bust it.
bool TestCoastReady(); // hidden harness: moving player with a nearby cop on the same level
void TestStopPlayer(bool coast = false);
bool TestKeepPlayerDriving(float dt);
void SetHeat(int level);
void SetMwDir(const char* mwDir);   // MW install folder (NF11 reads breaker textures from it)
void LogStatus();
void LogDriveStats();   // with the 30 s "frames:" line
// NF2: engine-off hooks and hidden stationary-start -> post-bust native autodrive probe.
void __fastcall EngineTickHook(void* engine);
void EngineTorqueHook();
unsigned long* EngineTickOriginal();
unsigned long* EngineTorqueOriginal();
bool TestNF2EngineScenario();
bool TestNF2Busted();
bool TestNF2Done();
// Hidden-only DB1/DB2/DB14 integration probe; exercises the same guarded dispatcher.
void TestDebugControls();
void TestDebugFlowControls();
void TestDebugDetectionControls();
void TestDebugCopControls();
void TestDebugBreakers();
void TestBreakerDraw();
void TestPit();
void TestDebugMenu();   // -dbmenutest
void TestDebugModelView();
void TestDebugAudioControls();
void TestDebugTransitionControls();
void TestArrestCatalogue();
void TestNaturalBustAndReturn();
void TestSearchProgress();
void TestRoadblockCooldown();   // B71 hidden test -rbcooldown
void TestRhinoCall();          // DB22 hidden test -dbrhinotest
void TestSightSample();
void TestResultsSequence();

void LogRacers();   // B11 diagnostic (dllmain 30 s log)
}  // namespace pursuit
