#include "config.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

namespace {

const char* g_ini = nullptr;

// GetPrivateProfileString keeps inline "; comments", so cut them off.
DWORD Str(const char* sec, const char* key, const char* def, char* buf, DWORD n) {
    DWORD len = GetPrivateProfileStringA(sec, key, def, buf, n, g_ini);
    if (char* semi = strchr(buf, ';')) { *semi = 0; len = DWORD(semi - buf); }
    return len;
}

float F(const char* sec, const char* key, float def) {
    char buf[64], d[64];
    sprintf_s(d, "%g", def);
    Str(sec, key, d, buf, sizeof(buf));
    return float(atof(buf));
}
int I(const char* sec, const char* key, int def) { return GetPrivateProfileIntA(sec, key, def, g_ini); }
bool B(const char* sec, const char* key, bool def) { return I(sec, key, def ? 1 : 0) != 0; }

}  // namespace

void LoadConfig(Config& c, const char* iniPath) {
    g_ini = iniPath;
    c.enabled = B("General", "Enabled", c.enabled);
    c.debugLog = B("General", "DebugLog", c.debugLog);
    c.debugMenu = B("Debug", "DebugMenu", c.debugMenu);
    char buf[128];
    if (Str("General", "RaceTypes", "", buf, sizeof(buf)) && strspn(buf, " ") < strlen(buf)) {
        c.raceTypes.clear();
        char* ctx = nullptr;
        for (char* t = strtok_s(buf, ", ", &ctx); t; t = strtok_s(nullptr, ", ", &ctx)) c.raceTypes.push_back(atoi(t));
    }
    c.keyToggle = I("Hotkeys", "ToggleMod", c.keyToggle);
    c.keyForcePursuit = I("Hotkeys", "StartPursuit", c.keyForcePursuit);
    c.keyDebug = I("Hotkeys", "DebugOverlay", c.keyDebug);
    c.keyTestUp = I("Hotkeys", "TestMenuUp", c.keyTestUp);
    c.keyTestDown = I("Hotkeys", "TestMenuDown", c.keyTestDown);
    c.keyTestLeft = I("Hotkeys", "TestMenuLeft", c.keyTestLeft);
    c.keyTestRight = I("Hotkeys", "TestMenuRight", c.keyTestRight);
    c.keyTestApply = I("Hotkeys", "TestMenuApply", c.keyTestApply);
    c.keyIncident = I("Hotkeys", "IncidentCapture", c.keyIncident);
    c.keySpeedbreaker = I("Hotkeys", "Speedbreaker", c.keySpeedbreaker);

    c.maxHeat = I("Pursuit", "MaxHeat", c.maxHeat);
    if (c.maxHeat < 1) c.maxHeat = 1;
    if (c.maxHeat > 10) c.maxHeat = 10;
    c.blacklistRank = I("Pursuit", "BlacklistRank", c.blacklistRank);
    c.heatEscalationScale = F("Pursuit", "HeatEscalationScale", c.heatEscalationScale);
    c.speedLimitKmh = F("Pursuit", "SpeedLimitKmh", c.speedLimitKmh);
    c.recruitRacers = B("Pursuit", "UseRacersAsCops", c.recruitRacers);
    if (Str("Pursuit", "CopModel", c.copModel, buf, sizeof(buf))) {
        char* e = buf + strlen(buf);
        while (e > buf && (e[-1] == ' ' || e[-1] == '\t')) *--e = 0;
        if (buf[0]) strcpy_s(c.copModel, buf);
    }
    if (Str("Pursuit", "CopPhysics", c.copPhysics, buf, sizeof(buf))) {
        char* e = buf + strlen(buf);
        while (e > buf && (e[-1] == ' ' || e[-1] == '\t')) *--e = 0;
        strcpy_s(c.copPhysics, buf);
    }
    c.copModelOnly = B("Pursuit", "CopModelOnly", c.copModelOnly);
    c.lightBar = B("Pursuit", "LightBar", c.lightBar);
    c.copEngine = B("Pursuit", "CopEngine", c.copEngine);
    c.copMass = F("Pursuit", "CopMass", c.copMass);
    c.copTorqueScale = F("Pursuit", "CopTorqueScale", c.copTorqueScale);
    if (c.copTorqueScale <= 0.0f) c.copTorqueScale = 1.0f;
    c.copEngineTest = I("Test", "CopEngineTemplate", c.copEngineTest);
    c.copHeadlightFarScale = F("Pursuit", "CopHeadlightFarScale", c.copHeadlightFarScale);
    c.copDriver = B("Pursuit", "CopDriver", c.copDriver);
    c.mwCopRadar = B("Pursuit", "MwCopRadar", c.mwCopRadar);
    c.speedbreaker = B("Pursuit", "Speedbreaker", c.speedbreaker);
    c.mwPursuitCam = B("Pursuit", "MwPursuitCamera", c.mwPursuitCam);
    c.copRacerAI = B("Pursuit", "CopRacerAI", c.copRacerAI);
    c.copPhysicsDriving = B("Pursuit", "CopPhysicsDriving", c.copPhysicsDriving);
    c.copSteerSign = F("Test", "CopSteerSign", c.copSteerSign);
    c.testNoBust = B("Test", "NoBust", c.testNoBust) || strstr(GetCommandLineA(), "-nobust") != nullptr;
    c.copTopSpeedKmh = F("Pursuit", "CopTopSpeedKmh", c.copTopSpeedKmh);
    c.copTopSpeedPerHeat = F("Pursuit", "CopTopSpeedPerHeat", c.copTopSpeedPerHeat);
    c.lowHeatSightScale = F("Pursuit", "LowHeatSightScale", c.lowHeatSightScale);
    c.sightBlocking = B("Pursuit", "SightBlockedByBuildings", c.sightBlocking);
    c.copTrafficCars = I("Pursuit", "CopTrafficCars", c.copTrafficCars);

    c.fines = B("Rewards", "Fines", c.fines);
    c.bountyCashPercent = I("Rewards", "BountyCashPercent", c.bountyCashPercent);

    c.siren = B("Audio", "Siren", c.siren);
    c.sirenVolume = F("Audio", "SirenVolume", c.sirenVolume * 100.0f) / 100.0f;
    c.music = B("Audio", "Music", c.music);
    c.musicVolume = F("Audio", "MusicVolume", c.musicVolume * 100.0f) / 100.0f;
    c.chatter = B("Audio", "CopChatter", c.chatter);
    c.chatterVolume = F("Audio", "CopChatterVolume", c.chatterVolume * 100.0f) / 100.0f;
    c.radioText = B("Audio", "RadioText", c.radioText);
    c.engineRpmFollow = B("Audio", "EngineRpmFollow", c.engineRpmFollow);
    if (Str("Audio", "MWPath", "", buf, sizeof(buf))) {
        char* e = buf + strlen(buf);
        while (e > buf && (e[-1] == ' ' || e[-1] == '\t')) *--e = 0;
        strcpy_s(c.mwPath, buf);
    }

    c.hudScale = F("HUD", "Scale", c.hudScale);
    c.radarFlipX = B("HUD", "RadarFlipX", c.radarFlipX);
    c.minimapTraffic = B("HUD", "MinimapTraffic", c.minimapTraffic);
    c.mwHud = B("HUD", "MostWantedHUD", c.mwHud);
    c.minimap = B("HUD", "Minimap", c.minimap);
    c.minimapScale = F("HUD", "MinimapScale", c.minimapScale);
    c.autoTest = B("Test", "AutoTest", c.autoTest);
    c.keyAutopilot = I("Test", "AutopilotKey", c.keyAutopilot);
    c.watchCops = B("Test", "WatchCops", c.watchCops);
    c.logModels = B("Test", "LogModels", c.logModels);
    c.serviceVehicles = B("Traffic", "ServiceVehicles", c.serviceVehicles);
    c.carPool = B("Traffic", "CarPool", c.carPool);
    c.policeCars = I("Traffic", "PoliceCars", c.policeCars);
    c.mwTraffic = B("Traffic", "MWTrafficManager", c.mwTraffic);
}

const char kDefaultIni[] =
    "; NFSU2 Pursuit Mod - Need for Speed Most Wanted's pursuit system in Underground 2 v1.2\n"
    "; Key codes: https://learn.microsoft.com/windows/win32/inputdev/virtual-key-codes (decimal)\n"
    "\n[General]\n"
    "Enabled = 1\n"
    "DebugLog = 1                 ; writes NFSU2Pursuit.log next to this file\n"
    "RaceTypes = 0                ; 0 = career free roam (Bayview). The F7 overlay shows the current race type\n"
    "\n[Hotkeys]\n"
    "ToggleMod = 120              ; F9\n"
    "StartPursuit = 119           ; F8 - forced start / next heat (debug menu session only)\n"
    "DebugOverlay = 118           ; F7 - debug menu (needs DebugMenu = 1)\n"
    "TestMenuUp = 104             ; numpad 8, Num Lock on\n"
    "TestMenuDown = 98            ; numpad 2\n"
    "TestMenuLeft = 100           ; numpad 4\n"
    "TestMenuRight = 102          ; numpad 6\n"
    "TestMenuApply = 101          ; numpad 5\n"
    "IncidentCapture = 122        ; F11 - screenshot + recent diagnostics\n"
    "Speedbreaker = 71            ; G - Most Wanted's Speedbreaker (one of MW's two keys; Right Ctrl shifts down in drags)\n"
    "\n[Pursuit]\n"
    "; Heat levels, cop rosters, line of sight, bust and evade rules are Most Wanted's own,\n"
    "; extracted from MW's GLOBAL\\attributes.bin.\n"
    "MaxHeat = 5                  ; 5 = Most Wanted, 6 = Black Edition\n"
    "BlacklistRank = 10           ; MW heat escalation bin: 15 = start of career (slow), 1 = endgame (fast)\n"
    "HeatEscalationScale = 1.0    ; multiplies MW's time per heat level\n"
    "SpeedLimitKmh = 115          ; patrol units start a pursuit when they see you above this\n"
    "UseRacersAsCops = 0\n"
    "CopModel = COPMIDSIZE        ; the Most Wanted cop car, added as a car type of its own (CARS/COPMIDSIZE)\n"
    "CopPhysics = GTO             ; racer whose handling the cop car uses (closest to MW's cop stats); empty = its own\n"
    "CopRacerAI = 0               ; 1 = U2's racer AI drives units (experimental: they stall), 0 = the mod steers them\n"
    "CopModelOnly = 1             ; 1 = only that model acts as police, 0 = any traffic car can be drafted\n"
    "LightBar = 1                 ; MW's flashing roof lights on the units of a pursuit\n"
    "CopEngine = 1                ; MW's cop engine sound (copied from Most Wanted's SOUND\\ENGINE)\n"
    "CopMass = 0                  ; cop car mass in kg (0 = MW's 2200; U2's racing cars average 1333)\n"
    "CopTorqueScale = 1.0         ; x the cop engines' torque (1 = Most Wanted's; lower = weaker acceleration and pushing)\n"
    "CopHeadlightFarScale = 0.02  ; cop headlight size cap at a distance (U2/MW: 0.05); lower = light bar stands out more\n"
    "MwCopRadar = 1               ; MW's radar detector at the top: pings when a unit is ahead within 300 m (MW HUD)\n"
    "Speedbreaker = 1             ; MW's Speedbreaker: the world slows to 1/4 while its charge lasts (recharges above 100 mph)\n"
    "MwPursuitCamera = 1          ; MW's camera swing and zoom onto a unit for 2 s when a pursuit starts\n"
    "CopTrafficCars = 4           ; how many of the ~16 traffic cars are police cruisers\n"
    "CopTopSpeedKmh = 155         ; police top speed at heat 1 (km/h)\n"
    "CopTopSpeedPerHeat = 18      ; extra km/h per heat level above 1 (capped at 225)\n"
    "LowHeatSightScale = 1.0      ; police line of sight at heat 1-2, as a share of Most Wanted's\n"
    "SightBlockedByBuildings = 1  ; buildings between the roads block the cops' view (MW line of sight)\n"
    "CopDriver = 1                ; units are driven by the mod along Bayview's roads\n"
    "CopPhysicsDriving = 1        ; units drive through U2's physics with MW's AI\n"
    "\n[Rewards]\n"
    "Fines = 1                    ; when busted you pay MW's fine for every infraction committed\n"
    "BountyCashPercent = 0        ; MW bounty is rep only; e.g. 10 also pays 10% of it as cash on escape\n"
    "\n[Audio]\n"
    "Siren = 1\n"
    "SirenVolume = 55             ; 0-100\n"
    "Music = 1                    ; Most Wanted's interactive pursuit music (read from your MW install)\n"
    "MusicVolume = 70             ; 0-100\n"
    "CopChatter = 1               ; Most Wanted's police radio chatter (read from your MW install)\n"
    "CopChatterVolume = 80        ; 0-100\n"
    "RadioText = 0                ; also print radio lines on screen (always on without CopChatter)\n"
    "EngineRpmFollow = 1          ; engine sound and rev needle follow the engine rpm (0 = U2's slow rate limit)\n"
    "MWPath =                     ; Most Wanted folder; empty = found automatically\n"
    "\n[Traffic]\n"
    "ServiceVehicles = 1          ; U2's unused ambulance, fire truck and bus join traffic\n"
    "CarPool = 1                  ; raise U2's 22-car limit: the police get their own cars on top of the traffic\n"
    "PoliceCars = 8               ; police cars in the world (MW's cap on pursuit units is 8)\n"
    "MWTrafficManager = 1         ; MW's traffic manager in free roam (density, spawn spots, cop car sharing); 0 = U2's respawner\n"
    "\n[HUD]\n"
    "Scale = 1.0\n"
    "RadarFlipX = 0               ; set to 1 if cops show on the wrong side of the radar\n"
    "MinimapTraffic = 0           ; debug: civilian traffic as grey dots on the minimap (MW has none)\n"
    "MostWantedHUD = 1            ; Most Wanted's own heat meter and pursuit board (read from MW's files)\n"
    "Minimap = 1                  ; draw police on U2's own minimap (bottom left)\n"
    "MinimapScale = 0.0002366     ; map pixels per metre, per pixel of screen height\n"
    "\n[Debug]\n"
    "DebugMenu = 0               ; 1 = F7 debug menu. The game then runs on a disposable COPY of your career (that launch is not saved)\n"
    "\n[Test]\n"
    "AutoTest = 0                 ; developer self-test, leave off\n"
    "AutopilotKey = 0             ; developer test aid: virtual-key code, 0 = none\n"
    "WatchCops = 0                ; developer diagnostics\n"
    "LogModels = 0                ; developer diagnostics (scripts\\models.log)\n"
    "NoBust = 0                   ; never bust (long pursuits for background tests)\n"
    "CopEngineTemplate = 0        ; developer: 1 = police engines use U2 CAR_12 records, 2 = log 0x461300 calls\n"
    "CopSteerSign = 1.0           ; developer: +1/-1, steering direction for the physics driver\n";

void WriteDefaultConfig(const char* iniPath) {
    FILE* f = nullptr;
    if (fopen_s(&f, iniPath, "r") == 0 && f) { fclose(f); return; }
    if (fopen_s(&f, iniPath, "w") != 0 || !f) return;
    fputs(kDefaultIni, f);
    fclose(f);
}
