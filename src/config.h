#pragma once
#include <windows.h>
#include <vector>

struct Config {
    // [General]
    bool enabled = true;
    int debugLog = 1;                  // 0 = no log, 1 = full, 2 = short (each kind of line at most every 10 s)
    std::vector<int> raceTypes = {0};  // race types where pursuits may happen (0 = career free roam)
    // [Hotkeys] (virtual-key codes)
    int keyToggle = VK_F9;
    int keyForcePursuit = VK_F8;
    int keyDebug = VK_F7;
    int keyTestUp = VK_NUMPAD8, keyTestDown = VK_NUMPAD2;
    int keyTestLeft = VK_NUMPAD4, keyTestRight = VK_NUMPAD6, keyTestApply = VK_NUMPAD5;
    int keyIncident = VK_F11;   // B62: F6 is U2's autopilot key
    int keySpeedbreaker = 'G';   // NF14: MW's Speedbreaker key (MW key table 0x8F6E84: DirectInput 0x9D Right Ctrl / 0x22 G;
                                 // G, user 2026-10-31: Right Ctrl shifts down in U2 drags)
    int keyPhotoMode = 'P';      // [Hotkeys] PhotoMode: NF17 photo mode on / off (free camera, world held, HUD hidden)
    int keyPhotoShot = VK_SPACE; // [Hotkeys] PhotoShot: saves a photo while in photo mode (game folder\Photos, PNG)
    int keyAutopilot = VK_F6;   // [Hotkeys] Autopilot: U2's autopilot drives the player car (user 2026-11-15: F6)
    bool watchCops = false;
    bool logModels = false;          // [Test] LogModels: write the model names U2 requests to scripts/models.log
    bool serviceVehicles = true;
    bool carPool = true;             // [Traffic] CarPool: raise U2's 22-car limit and give the police their own cars
    bool mwTraffic = true;           // [Traffic] MWTrafficManager: MW's AITrafficManager replaces U2's respawner in free roam (P11)
    int policeCars = 8;              // [Traffic] PoliceCars: police cars on top of the traffic (MW's cap on units: 8)     // [Traffic] ServiceVehicles: U2's unused ambulance, fire truck and bus join traffic        // [Test] WatchCops: log which game code writes a pursuit car's position          // [Test] AutopilotKey: the game drives your car (for unattended tests)
    // [Pursuit] - heat levels, cop rosters, LOS, bust/evade rules come from MW (mw_tables.h)
    int maxHeat = 6;                 // MW free roam = 5, 6 = MW's last level (its final pursuit; user 2026-12-22)
    int fixedBlacklistRank = 0;      // NF23: 0 = MW's Blacklist rank from the career (stage + bounty); 1-15 = that rank
    float heatEscalationScale = 1.0f;
    bool recruitRacers = false;      // free-roam racers (car class 2) can be pressed into service
    char copModel[32] = "COPMIDSIZE";   // the ported MW cop car: its own car type, CARS\COPMIDSIZE
    char copPhysics[32] = "GTO";        // racer whose handling the cop car type gets (MW cops share one fixed setup)
    int copTrafficCars = 4;          // traffic cars per session that get the cop model
    bool speedbreaker = true;        // NF14: MW's Speedbreaker ([Pursuit] Speedbreaker)
    bool mwCopRadar = true;          // NF3: MW's radar detector at the top (needs PursuitHUD)
    bool mwPursuitCam = true;        // NF3: MW's camera swing / zoom onto a unit when a pursuit starts
    float screenFlash = 1.0f;        // GitHub issue 5 [Pursuit] ScreenFlash: share of MW's flash (UVES) at a pursuit's start / heat rise (mod option)
    bool bustedScene = true;         // GitHub issue 5 [Pursuit] BustedScene: MW's arrest scene; 0 = straight to the results (mod option)
    bool copDriver = true;           // units in a pursuit are driven by the mod along Bayview's roads
    bool copRacerAI = false;         // ...by U2's racer AI instead (driver type 3). Experimental: it builds no action
    bool copPhysicsDriving = true;   // [Pursuit] CopPhysicsDriving: units drive through U2's physics with MW's AI
    bool mwCopPhysics = true;        // [Pursuit] MWCopPhysics (B91): MW's racer tyres / drivetrain / aero on the cop cars
                                     // steering and gas/brake (0 = the old kinematic driver)
    float copSteerSign = 1.0f;       // [Test] CopSteerSign: +1/-1, U2's steering direction for the physics driver
    bool debugMenu = false;          // [Debug] DebugMenu: F7 test menu on an isolated career copy (-debugmenu does the same)
    bool testNoBust = false;         // [Test] NoBust: never bust (long pursuits for background tests)
                                     // for the cop goals, so units stall
    float copTopSpeedKmh = 155.0f;   // units' top speed at heat 1 ...
    float copTopSpeedPerHeat = 18.0f;   // ... plus this per heat level above 1 (km/h), up to 225
    bool sightBlocking = true;       // walls block the cops' line of sight (MW 0x408810 on U2's walls, P8)
    float lowHeatSightScale = 1.0f;  // line of sight at heat 1-2, as a share of MW's (easier to slip away early)
    bool copModelOnly = true;        // only cars of that model act as police (MW: police are police cars)
    bool lightBar = true;            // [Pursuit] LightBar: MW's flashing roof lights on pursuing units
    bool copEngine = true;           // [Pursuit] CopEngine: MW's cop engine sound (CAR_70) through U2's racer engines
    float copMass = 0.0f;            // [Pursuit] CopMass: cop car mass in kg, 0 = MW's (2200); user's gameplay option
    // [Pursuit] CopThinkInterval (hand-added): units' action outputs held this long; 0 = every frame (pre-2026-11-18).
    // MW: AIVehiclePursuit's think task has rate 0.125 = a fraction of a sim step (nfsmw Simulation.cpp SimTask::Run:
    // mUpdate += rate, runs at >= 1, dT = dT_sim / rate), so every 8 sim steps of 1/180 s = 0.0444 s (MW log 2026-12-05:
    // 1531 of 1573 PursuitOffRoad updates dT 0.0444). Read as 0.125 s until 2026-12-05.
    float copThinkInterval = 8.0f / 180.0f;
    float copTorqueScale = 1.0f;     // [Pursuit] CopTorqueScale: x MW's cop engine torque, 1 = MW; user's gameplay option (B69)
    int copEngineTest = 0;           // [Test] CopEngineTemplate: 1 = police engines use U2's CAR_12 records, 2 = log 0x461300 calls
    float copHeadlightFarScale = 0.02f;  // [Pursuit] CopHeadlightFarScale: cop headlight size cap at a distance (U2/MW 0.05)
    // [Rewards]
    bool fines = true;
    int finesPercent = 100;       // GitHub issue 4: size of the fines, 100 = MW's (mod option)
    int bountyCashPercent = 10;   // MW pays bounty as rep, not cash; >0 also pays a share as cash (default: user 2026-11-15)
    // [Audio]
    bool siren = true;
    float sirenVolume = 1.0f;        // [Audio] SirenVolume: MW "SFX" slider stand-in on top of MW's eMM_COPCAR mix (was 0.55 before the mix port, live35)
    bool music = true;               // Most Wanted's interactive pursuit music
    float musicVolume = 0.7f;
    bool chatter = true;             // Most Wanted's police radio chatter (SOUND\SPEECH\copspeech.big)
    float chatterVolume = 0.8f;
    bool radioText = false;          // also print the radio lines on screen
    bool engineRpmFollow = true;     // engine sound / rev needle follow the engine rpm (no U2 rate limit; user)
    char mwPath[260] = "";           // Most Wanted install folder (empty: registry, then a sibling folder)
    // [HUD]
    float hudScale = 1.0f;
    bool radarFlipX = false;
    bool minimapTraffic = false;   // debug: civilian traffic dots on the minimap (MW has none)
    bool mwHud = true;             // Most Wanted's own pursuit HUD (screen, textures and font read from MW)
    bool upscaledUI = true;        // NF22 [HUD] UpscaledUI: AI-upscaled HUD / menu / map textures (scripts\NFSU2UI)
    bool mwHudU2Colours = false;   // GitHub issue 4 [HUD] MostWantedLayoutU2Colours: MW's layout in U2's green (mod option)
    bool mwHudLayout = true;       // NF21 [HUD] MostWantedLayout (was MW_HUD): 1 = MW's pursuit HUD layout, 0 = the mod's custom HUD (user's design)
    bool minimap = true;             // draw units on U2's minimap
    float minimapScale = 0.0002366f; // pixels per metre per pixel of screen height
    // [Test]
    bool autoTest = false;
};

void LoadConfig(Config& c, const char* iniPath);
// Writes the default ini if there is none; otherwise adds the options it lacks (with their defaults and comments, values
// already set are kept) and removes retired ones.
void UpdateConfig(const char* iniPath);
// Career progress lives in its own file: moves an old ini's [Stats] block into statsPath (creating that file if needed).
void MoveStats(const char* iniPath, const char* statsPath);
