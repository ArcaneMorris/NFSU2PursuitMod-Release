#include "config.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>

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
    c.debugLog = I("General", "DebugLog", c.debugLog);
    if (c.debugLog < 0 || c.debugLog > 2) c.debugLog = 1;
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
    c.keyAutopilot = I("Hotkeys", "Autopilot", c.keyAutopilot);
    c.keyPhotoMode = I("Hotkeys", "PhotoMode", c.keyPhotoMode);
    c.keyPhotoShot = I("Hotkeys", "PhotoShot", c.keyPhotoShot);

    c.maxHeat = I("Pursuit", "MaxHeat", c.maxHeat);
    if (c.maxHeat < 1) c.maxHeat = 1;
    if (c.maxHeat > 10) c.maxHeat = 10;
    c.fixedBlacklistRank = I("Pursuit", "FixedBlacklistRank", c.fixedBlacklistRank);
    if (c.fixedBlacklistRank < 0 || c.fixedBlacklistRank > 15) c.fixedBlacklistRank = 0;
    c.heatEscalationScale = F("Pursuit", "HeatEscalationScale", c.heatEscalationScale);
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
    c.copThinkInterval = F("Pursuit", "CopThinkInterval", c.copThinkInterval);
    if (c.copThinkInterval < 0.0f) c.copThinkInterval = 0.0f;
    c.copTorqueScale = F("Pursuit", "CopTorqueScale", c.copTorqueScale);
    if (c.copTorqueScale <= 0.0f) c.copTorqueScale = 1.0f;
    c.copEngineTest = I("Test", "CopEngineTemplate", c.copEngineTest);
    c.copHeadlightFarScale = F("Pursuit", "CopHeadlightFarScale", c.copHeadlightFarScale);
    c.copDriver = B("Pursuit", "CopDriver", c.copDriver);
    c.mwCopRadar = B("Pursuit", "MwCopRadar", c.mwCopRadar);
    c.speedbreaker = B("Pursuit", "Speedbreaker", c.speedbreaker);
    c.mwPursuitCam = B("Pursuit", "MwPursuitCamera", c.mwPursuitCam);
    c.screenFlash = F("Pursuit", "ScreenFlash", c.screenFlash * 100.0f) / 100.0f;
    c.bustedScene = B("Pursuit", "BustedScene", c.bustedScene);
    if (strstr(GetCommandLineA(), "-bgtest")) {   // hidden tests, without touching the ini
        if (const char* t = strstr(GetCommandLineA(), "-screenflash ")) c.screenFlash = float(atof(t + 13)) / 100.0f;
        if (strstr(GetCommandLineA(), "-skipbustscene")) c.bustedScene = false;
        if (strstr(GetCommandLineA(), "-shortlog")) c.debugLog = 2;
    }
    c.screenFlash = c.screenFlash < 0.0f ? 0.0f : c.screenFlash > 1.0f ? 1.0f : c.screenFlash;
    c.copRacerAI = B("Pursuit", "CopRacerAI", c.copRacerAI);
    c.copPhysicsDriving = B("Pursuit", "CopPhysicsDriving", c.copPhysicsDriving);
    c.mwCopPhysics = B("Pursuit", "MWCopPhysics", c.mwCopPhysics);
    c.copSteerSign = F("Test", "CopSteerSign", c.copSteerSign);
    c.testNoBust = B("Test", "NoBust", c.testNoBust) || strstr(GetCommandLineA(), "-nobust") != nullptr;
    c.copTopSpeedKmh = F("Pursuit", "CopTopSpeedKmh", c.copTopSpeedKmh);
    c.copTopSpeedPerHeat = F("Pursuit", "CopTopSpeedPerHeat", c.copTopSpeedPerHeat);
    c.lowHeatSightScale = F("Pursuit", "LowHeatSightScale", c.lowHeatSightScale);
    c.sightBlocking = B("Pursuit", "SightBlockedByBuildings", c.sightBlocking);
    c.copTrafficCars = I("Pursuit", "CopTrafficCars", c.copTrafficCars);

    c.fines = B("Rewards", "Fines", c.fines);
    c.finesPercent = I("Rewards", "FinesPercent", c.finesPercent);
    if (const char* t = strstr(GetCommandLineA(), "-finespercent "))   // hidden tests, without touching the ini
        if (strstr(GetCommandLineA(), "-bgtest")) c.finesPercent = atoi(t + 14);
    c.finesPercent = c.finesPercent < 0 ? 0 : c.finesPercent > 10000 ? 10000 : c.finesPercent;
    if (!c.finesPercent) c.fines = false;   // nothing to pay: no ticket, as Fines = 0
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
    // renamed for the player (GitHub issue 4, user 2026-12-24); the old names still count when the new ones are missing
    c.mwHud = B("HUD", "PursuitHUD", B("HUD", "MostWantedHUD", c.mwHud));
    c.mwHudLayout = B("HUD", "MostWantedLayout", B("HUD", "MW_HUD", c.mwHudLayout));
    c.mwHudU2Colours = B("HUD", "MostWantedLayoutU2Colours", c.mwHudU2Colours);
    c.upscaledUI = B("HUD", "UpscaledUI", c.upscaledUI);
    c.minimap = B("HUD", "Minimap", c.minimap);
    c.minimapScale = F("HUD", "MinimapScale", c.minimapScale);
    c.autoTest = B("Test", "AutoTest", c.autoTest);
    c.watchCops = B("Test", "WatchCops", c.watchCops);
    c.logModels = B("Test", "LogModels", c.logModels);
    c.serviceVehicles = B("Traffic", "ServiceVehicles", c.serviceVehicles);
    c.carPool = B("Traffic", "CarPool", c.carPool);
    c.policeCars = I("Traffic", "PoliceCars", c.policeCars);
    c.mwTraffic = B("Traffic", "MWTrafficManager", c.mwTraffic);
}

// The ini a player sees (B86, user 2026-11-15): options only. Developer and experimental switches (CopModel, CopPhysics,
// CopRacerAI, UseRacersAsCops, CopModelOnly, CopDriver, CopPhysicsDriving, MWCopPhysics, CopThinkInterval, CopTorqueScale,
// CopHeadlightFarScale,
// [HUD] Scale / RadarFlipX / MinimapTraffic and the whole [Test] section) are still read by LoadConfig when added by
// hand, but are not written here.
const char kDefaultIni[] =
    "; NFSU2 Pursuit Mod - Need for Speed Most Wanted's pursuit system in Underground 2 v1.2\n"
    "; Edit with the game closed. Key codes: https://learn.microsoft.com/windows/win32/inputdev/virtual-key-codes (decimal)\n"
    "; Career progress (heat, bounty, unpaid fines) is kept in NFSU2PursuitStats.ini.\n"
    "\n[General]\n"
    "Enabled = 1\n"
    "DebugLog = 1                 ; NFSU2Pursuit.log next to this file: 1 = full (attach it to bug reports), 2 = short, 0 = none\n"
    "RaceTypes = 0                ; 0 = career free roam (Bayview). The F7 overlay shows the current race type\n"
    "\n[Hotkeys]\n"
    "ToggleMod = 120              ; F9 - mod on / off\n"
    "Speedbreaker = 71            ; G - Most Wanted's Speedbreaker (MW's own key). If G is also your headlights key, try 75 (K)\n"
    "Autopilot = 117              ; F6 - U2's autopilot drives your car\n"
    "PhotoMode = 80               ; P - photo mode: free camera, world held, HUD hidden (WASD, Q/E, arrows, Z/X zoom)\n"
    "PhotoShot = 32               ; Space - in photo mode, saves a PNG to the game's Photos folder\n"
    "IncidentCapture = 122        ; F11 - screenshot + recent diagnostics\n"
    "StartPursuit = 119           ; F8 - forced start / next heat (debug menu session only)\n"
    "DebugOverlay = 118           ; F7 - debug menu (needs DebugMenu = 1)\n"
    "TestMenuUp = 104             ; numpad 8, Num Lock on (debug menu)\n"
    "TestMenuDown = 98            ; numpad 2\n"
    "TestMenuLeft = 100           ; numpad 4\n"
    "TestMenuRight = 102          ; numpad 6\n"
    "TestMenuApply = 101          ; numpad 5\n"
    "\n[Pursuit]\n"
    "; Heat levels, cop rosters, line of sight, bust and evade rules are Most Wanted's own,\n"
    "; extracted from MW's GLOBAL\\attributes.bin.\n"
    "MaxHeat = 6                  ; highest heat, 1-6 (6 = Most Wanted's final pursuit); your career stage caps it lower: stage 1 = 2 ... stage 5 = 6\n"
    "FixedBlacklistRank = 0       ; 0 = MW's Blacklist rank follows your career (U2 stage + bounty): heat cap and heat rise; 1-15 = always that rank\n"
    "HeatEscalationScale = 1.0    ; multiplies MW's time per heat level\n"
    "LightBar = 1                 ; MW's flashing roof lights on the units of a pursuit\n"
    "CopEngine = 1                ; MW's cop engine sound (copied from Most Wanted's SOUND\\ENGINE)\n"
    "CopMass = 0                  ; cop car mass in kg. 0 = MW's 2200. U2's cars are lighter than MW's (average 1333 against about 1498),\n"
    "                             ; so cops hit harder here; 1958 gives the same weight difference as in MW\n"
    "MwCopRadar = 1               ; MW's radar detector at the top: pings when a unit is ahead within 300 m (MW HUD)\n"
    "Speedbreaker = 1             ; MW's Speedbreaker: the world slows to 1/4 while its charge lasts (recharges above 100 mph)\n"
    "MwPursuitCamera = 1          ; MW's camera swing and zoom onto a unit for 2 s when a pursuit starts\n"
    "ScreenFlash = 100            ; strength of MW's screen flash when a pursuit starts or the heat rises: 0-100, 0 = off\n"
    "BustedScene = 1              ; MW's arrest scene when you are busted; 0 = straight to the results\n"
    "CopTrafficCars = 4           ; how many of the ~16 traffic cars are police cruisers\n"
    "CopTopSpeedKmh = 155         ; police top speed at heat 1 (km/h)\n"
    "CopTopSpeedPerHeat = 18      ; extra km/h per heat level above 1 (capped at 225)\n"
    "LowHeatSightScale = 1.0      ; police line of sight at heat 1-2, as a share of Most Wanted's\n"
    "SightBlockedByBuildings = 1  ; buildings between the roads block the cops' view (MW line of sight)\n"
    "\n[Rewards]\n"
    "Fines = 1                    ; when busted you pay MW's fine for every infraction committed\n"
    "FinesPercent = 100           ; size of those fines: 50 = half, 200 = double, 0 = none\n"
    "BountyCashPercent = 10       ; MW bounty is rep only; e.g. 10 also pays 10% of it as cash on escape\n"
    "\n[Audio]\n"
    "Siren = 1\n"
    "SirenVolume = 100            ; 0-100\n"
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
    "PursuitHUD = 1               ; 1 = the full pursuit HUD (heat meter, pursuit board, results pages), 0 = only a small plain panel\n"
    "MostWantedLayout = 1         ; look of the pursuit HUD: 1 = Most Wanted's, 0 = the mod's own (like Carbon's, in U2's colours)\n"
    "MostWantedLayoutU2Colours = 0 ; 1 = Most Wanted's look in U2's green instead of orange (only with MostWantedLayout = 1)\n"
    "UpscaledUI = 1               ; sharper HUD, menu and map art (AI-upscaled copies in scripts\\NFSU2UI); 0 = U2's own\n"
    "Minimap = 1                  ; draw police on U2's own minimap (bottom left)\n"
    "MinimapScale = 0.0002366     ; map pixels per metre, per pixel of screen height\n"
    "\n[Debug]\n"
    "DebugMenu = 0                ; 1 = F7 debug menu. The game then runs on a disposable COPY of your career (that launch is not saved)\n";

// Options no longer read (B86): removed from existing inis. [Stats] moves to its own file (MoveStats).
const char* const kRetired[][2] = {
    {"Pursuit", "SpeedLimitKmh"},   // B85: speeding is MW's speed sensor; nothing read it any more
    {"Pursuit", "HeatChangeWait"},  // B75 reverted to MW
    {"HUD", "ShowCivilians"},
    {"Test", "AutopilotKey"},       // now [Hotkeys] Autopilot (F6)
    {"Pursuit", "BlacklistRank"},   // NF23: the rank follows the career; FixedBlacklistRank overrides
};

// Options renamed for the player (GitHub issue 4, user 2026-12-24): an existing ini's line takes the new name and comment
// and keeps its value.
const char* const kRenamed[][3] = {
    {"HUD", "MostWantedHUD", "PursuitHUD"},
    {"HUD", "MW_HUD", "MostWantedLayout"},
};

// Options whose comment changed (GitHub issue 5): a line that still has the old default comment gets the new one, its value kept.
const char* const kRecommented[][2] = {   // key, a piece of the old comment
    {"DebugLog", "; writes NFSU2Pursuit.log next to this file"},
    {"Speedbreaker", "(one of MW's two keys; Right Ctrl shifts down in drags)"},
};

namespace {
std::string Trim(const std::string& s) {
    size_t a = s.find_first_not_of(" \t"), b = s.find_last_not_of(" \t\r");
    return a == std::string::npos ? std::string() : s.substr(a, b - a + 1);
}
// "[Name]" -> Name, else empty.
std::string SectionOf(const std::string& line) {
    std::string t = Trim(line);
    return t.size() > 2 && t[0] == '[' && t.back() == ']' ? t.substr(1, t.size() - 2) : std::string();
}
// "Key = value ; comment" -> Key, else empty (comments, blank lines, headers).
std::string KeyOf(const std::string& line) {
    std::string t = Trim(line);
    if (t.empty() || t[0] == ';' || t[0] == '[') return std::string();
    size_t eq = t.find('=');
    return eq == std::string::npos ? std::string() : Trim(t.substr(0, eq));
}
}  // namespace

void UpdateConfig(const char* iniPath) {
    FILE* f = nullptr;
    if (fopen_s(&f, iniPath, "rb") != 0 || !f) {
        if (fopen_s(&f, iniPath, "w") != 0 || !f) return;
        fputs(kDefaultIni, f);
        fclose(f);
        return;
    }
    std::string text;
    char chunk[4096];
    for (size_t n; (n = fread(chunk, 1, sizeof chunk, f)) > 0;) text.append(chunk, n);
    fclose(f);
    const bool crlf = text.find("\r\n") != std::string::npos;
    std::vector<std::string> lines;
    for (size_t at = 0; at <= text.size();) {
        size_t nl = text.find('\n', at);
        std::string line = text.substr(at, nl == std::string::npos ? std::string::npos : nl - at);
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (nl == std::string::npos) { if (!line.empty()) lines.push_back(line); break; }
        lines.push_back(line);
        at = nl + 1;
    }
    bool changed = false;
    // retired options
    std::string sec;
    for (size_t i = 0; i < lines.size();) {
        std::string s = SectionOf(lines[i]);
        if (!s.empty()) sec = s;
        std::string k = KeyOf(lines[i]);
        bool retired = false;
        for (const auto& r : kRetired) retired |= !k.empty() && !_stricmp(sec.c_str(), r[0]) && !_stricmp(k.c_str(), r[1]);
        if (retired) { lines.erase(lines.begin() + i); changed = true; } else ++i;
    }
    // renamed options
    sec.clear();
    for (std::string& line : lines) {
        std::string s = SectionOf(line);
        if (!s.empty()) sec = s;
        const std::string k = KeyOf(line);
        for (const auto& r : kRenamed) {
            if (k.empty() || _stricmp(sec.c_str(), r[0]) || _stricmp(k.c_str(), r[1])) continue;
            bool have = false;   // the new name is there already: it wins, the old line goes
            for (const std::string& other : lines) have |= !_stricmp(KeyOf(other).c_str(), r[2]);
            const std::string value = Trim(line.substr(line.find('=') + 1, line.find(';') == std::string::npos ? std::string::npos
                                                                                   : line.find(';') - line.find('=') - 1));
            const char* def = strstr(kDefaultIni, (std::string(r[2]) + " = ").c_str());
            line.assign(def, strcspn(def, "\n"));
            const size_t v = line.find('=') + 2;
            line.replace(v, line.find_first_of(" ;", v) - v, value);
            if (have) line = "\1";
            changed = true;
            break;
        }
    }
    for (size_t i = 0; i < lines.size();) if (lines[i] == "\1") lines.erase(lines.begin() + i); else ++i;
    // NF10 (user 2026-12-22: heat 6 joins the career): MaxHeat's old default line (5, with the old default's comment) is
    // replaced once by the new one; a line the user sets afterwards has the new comment and stays.
    for (std::string& line : lines)
        if (!_stricmp(KeyOf(line).c_str(), "MaxHeat") && line.find("5 = Most Wanted, 6 = Black Edition") != std::string::npos &&
            atoi(line.c_str() + line.find('=') + 1) == 5) {
            const char* def = strstr(kDefaultIni, "MaxHeat = ");
            line.assign(def, strcspn(def, "\n"));
            changed = true;
        }
    for (std::string& line : lines)
        for (const auto& r : kRecommented) {
            if (_stricmp(KeyOf(line).c_str(), r[0]) || line.find(r[1]) == std::string::npos) continue;
            const std::string value = Trim(line.substr(line.find('=') + 1, line.find(';') - line.find('=') - 1));
            const char* def = strstr(kDefaultIni, (std::string("\n") + r[0] + " = ").c_str()) + 1;
            line.assign(def, strcspn(def, "\n"));
            const size_t v = line.find('=') + 2;
            line.replace(v, line.find_first_of(" ;", v) - v, value);
            changed = true;
        }
    // missing options: inserted after the last option line of their section (a missing section goes at the end)
    auto find = [&](const std::string& section, const std::string& key, size_t& insertAt) {
        bool inSec = false;
        insertAt = std::string::npos;
        for (size_t i = 0; i < lines.size(); ++i) {
            std::string s = SectionOf(lines[i]);
            if (!s.empty()) { inSec = !_stricmp(s.c_str(), section.c_str()); if (inSec) insertAt = i + 1; continue; }
            if (!inSec) continue;
            std::string k = KeyOf(lines[i]);
            if (!k.empty() && !_stricmp(k.c_str(), key.c_str())) return true;
            if (!Trim(lines[i]).empty()) insertAt = i + 1;
        }
        return false;
    };
    std::string defSec;
    const char* p = kDefaultIni;
    while (*p) {
        const char* e = strchr(p, '\n');
        std::string line(p, e ? size_t(e - p) : strlen(p));
        p = e ? e + 1 : p + line.size();
        std::string s = SectionOf(line);
        if (!s.empty()) { defSec = s; continue; }
        std::string k = KeyOf(line);
        if (k.empty() || defSec.empty()) continue;
        size_t at;
        if (find(defSec, k, at)) continue;
        if (at == std::string::npos) {
            if (!lines.empty() && !Trim(lines.back()).empty()) lines.push_back("");
            lines.push_back("[" + defSec + "]");
            at = lines.size();
        }
        lines.insert(lines.begin() + at, line);
        changed = true;
    }
    if (!changed) return;
    std::string out;
    for (const auto& l : lines) out += l + (crlf ? "\r\n" : "\n");
    if (fopen_s(&f, iniPath, "wb") != 0 || !f) return;
    fwrite(out.data(), 1, out.size(), f);
    fclose(f);
}

void MoveStats(const char* iniPath, const char* statsPath) {
    static const char* const kKeys[] = {"TotalBounty", "Heat", "HeatProgress", "UnservedFines", "UnservedInfractions"};
    if (GetFileAttributesA(statsPath) == INVALID_FILE_ATTRIBUTES) {
        FILE* f = nullptr;
        if (fopen_s(&f, statsPath, "w") != 0 || !f) return;
        fputs("; NFSU2 Pursuit Mod - career progress: heat, bounty and unpaid fines. Delete this file to start over.\n"
              "[Stats]\n", f);
        fclose(f);
    }
    char buf[64];
    bool inIni = false, inStats = false;
    for (const char* k : kKeys) {
        inIni |= GetPrivateProfileStringA("Stats", k, "", buf, sizeof buf, iniPath) > 0;
        inStats |= GetPrivateProfileStringA("Stats", k, "", buf, sizeof buf, statsPath) > 0;
    }
    if (!inIni) return;
    bool ok = true;
    if (!inStats)   // an older version kept them in the settings ini: move them (the stats file wins if both have them)
        for (const char* k : kKeys)
            if (GetPrivateProfileStringA("Stats", k, "", buf, sizeof buf, iniPath) > 0)
                ok &= WritePrivateProfileStringA("Stats", k, buf, statsPath) != FALSE;
    if (ok) WritePrivateProfileStringA("Stats", nullptr, nullptr, iniPath);
}
