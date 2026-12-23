// U2's in-game HUD layout as the installed widescreen mod places it: NFSUnderground2.WidescreenFix or its successor
// NFSUnderground2.FusionFix (see u2hud.h).
#include "u2hud.h"
#include "overlay.h"
#include <windows.h>
#include <algorithm>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>

void Log(const char* fmt, ...);

namespace u2hud {
namespace {

bool g_read = false, g_fix = false, g_fixHud = false, g_wide = false;
// The fix scales the .dat offsets with the screen's shape: FusionFix, and WidescreenFix since it has HudAspectRatioConstraint
// (ThirteenAG/WidescreenFixesPack: NFSUnderground2.FusionFix/Frontend.ixx UpdateWidescreenHudOffset + WidescreenHud; .WidescreenFix
// the same formula). Older WidescreenFix versions (2023) add the .dat offsets as they are.
bool g_scaled = false, g_fusion = false;
std::string g_constraint = "Auto";
constexpr float kBaseOffset = (480.0f * (16.0f / 9.0f) - 640.0f) / 2.0f;   // the .dat is made for 16:9
// per element: the .dat row it follows and its offset (default: the fix's shipped values)
struct Row { const char* name; float x, y; };
Row g_rows[] = {{"", 0, 0}, {"MiniMap_Pos_1", -109, 0}, {"Tachometer_Pos_1", 119, 0}, {"SMS_Bar_Pos", -109, 0},
                {"Bank_Bar_Pos", 119, 0}};

// The fix's ParseWidescreenHudOffset (includes/stdafx.cpp): "Auto" / empty / unreadable = none.
bool ParseConstraint(const char* text, float* value) {
    while (*text == ' ' || *text == '\t' || *text == '"') ++text;
    if (!*text || !_strnicmp(text, "auto", 4)) return false;
    float a = 0, b = 0;
    int w = 0, h = 0;
    if ((sscanf_s(text, "%f:%f", &a, &b) == 2 || sscanf_s(text, "%f/%f", &a, &b) == 2) && a > 0 && b > 0) { *value = a / b; return true; }
    if (sscanf_s(text, "%dx%d", &w, &h) == 2 && w > 0) { *value = float(w); return true; }
    char* end = nullptr;
    a = strtof(text, &end);
    if (end == text) return false;
    *value = a;
    return true;
}

// FusionFix's live setting through its exported settings interface (FusionFixUtils asi_settings.h 1.0: size, version, pluginId,
// Get(id, value, size)); it can change while the game runs.
void ReadFusionConstraint() {
    struct Api { unsigned size, version; const char* pluginId; int(__cdecl* Get)(const char*, char*, unsigned); };
    static const Api* api = nullptr;
    static bool tried = false;
    if (!tried) {
        tried = true;
        HMODULE m = GetModuleHandleA("NFSUnderground2.FusionFix.asi");
        auto get = m ? reinterpret_cast<const Api*(__cdecl*)(unsigned)>(GetProcAddress(m, "AsiSettings_GetApi")) : nullptr;
        api = get ? get(1000) : nullptr;
        if (api && (api->size < sizeof(Api) || api->version >= 2000 || !api->Get)) api = nullptr;
        if (!api) Log("U2 HUD layout: FusionFix's settings can't be read, HUD aspect ratio taken as Auto");
    }
    char value[64] = {};
    if (api && api->Get("MAIN.HudAspectRatioConstraint", value, sizeof(value)) > 0 && g_constraint != value) {
        g_constraint = value;
        Log("U2 HUD layout: FusionFix HudAspectRatioConstraint = %s", value);
    }
}

// Does the installed WidescreenFix scale the offsets? Only its newer versions know the option.
bool FileHas(const char* path, const char* text) {
    FILE* f = nullptr;
    if (fopen_s(&f, path, "rb") || !f) return false;
    std::string all;
    char buf[65536];
    for (size_t n; (n = fread(buf, 1, sizeof(buf), f)) > 0;) all.append(buf, n);
    fclose(f);
    return all.find(text) != std::string::npos;
}

// Horizontal offset of a .dat element on this screen.
float OffsetX(float dat) {
    if (!g_scaled) return dat;
    const float screen = overlay::Width() / overlay::Height();
    float aspect = screen, value;
    if (ParseConstraint(g_constraint.c_str(), &value)) {
        if (!g_fusion && (value < 0.0f || value > 32.0f / 9.0f)) {   // WidescreenFix: the offset itself
            return dat >= 0.0f ? value + (dat - kBaseOffset) : -(value - (dat + kBaseOffset));
        }
        aspect = std::min(std::clamp(value, 4.0f / 3.0f, 32.0f / 9.0f), screen);
    }
    const float side = 240.0f * aspect - 320.0f;   // CalculateWidescreenOffset: half the width beyond 640
    return dat >= 0.0f ? side + (dat - kBaseOffset) : -(side - (dat + kBaseOffset));
}

void Read() {
    g_read = true;
    char dir[MAX_PATH] = {};
    HMODULE self = nullptr;
    GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                       reinterpret_cast<LPCSTR>(&Read), &self);
    GetModuleFileNameA(self, dir, MAX_PATH);   // <U2>\scripts\NFSU2Pursuit.asi
    if (char* s = strrchr(dir, '\\')) s[1] = 0;
    char ini[MAX_PATH], dat[MAX_PATH];
    sprintf_s(ini, "%sNFSUnderground2.WidescreenFix.ini", dir);
    sprintf_s(dat, "%sNFSUnderground2.WidescreenFix.dat", dir);
    // FusionFix stays off while WidescreenFix's .asi is installed (its WidescreenFixConflict); left-over .ini / .dat files don't count.
    g_fusion = GetModuleHandleA("NFSUnderground2.FusionFix.asi") && !GetModuleHandleA("NFSUnderground2.WidescreenFix.asi");
    g_fix = g_fusion || GetFileAttributesA(ini) != INVALID_FILE_ATTRIBUTES;
    if (g_fusion) {
        g_fixHud = g_wide = g_scaled = true;   // always on there; its built-in layout table has the .dat's shipped values
        ReadFusionConstraint();
    } else if (g_fix) {
        g_fixHud = GetPrivateProfileIntA("MAIN", "FixHUD", 1, ini) != 0;
        g_wide = GetPrivateProfileIntA("MAIN", "HUDWidescreenMode", 1, ini) != 0;
        char asi[MAX_PATH], value[64] = {};
        sprintf_s(asi, "%sNFSUnderground2.WidescreenFix.asi", dir);
        if (FileHas(asi, "HudAspectRatioConstraint")) {
            g_wide = g_scaled = true;   // (HUDWidescreenMode is gone there)
            GetPrivateProfileStringA("MAIN", "HudAspectRatioConstraint", "Auto", value, sizeof(value), ini);
            g_constraint = value;
        }
    }
    // .dat rows: name, position X/Y (which U2 element), offset X/Y
    if (FILE* f = g_fix && !g_fusion ? fopen(dat, "r") : nullptr) {
        char line[256], name[96];
        float px, py, ox, oy;
        while (fgets(line, sizeof(line), f)) {
            if (line[0] == '#' || sscanf_s(line, "%95s %f %f %f %f", name, unsigned(sizeof(name)), &px, &py, &ox, &oy) != 5) continue;
            for (Row& r : g_rows) if (*r.name && !strcmp(name, r.name)) { r.x = ox; r.y = oy; }
        }
        fclose(f);
    }
    Log("U2 HUD layout: %s, FixHUD %d, HUDWidescreenMode %d, offsets %s (HudAspectRatioConstraint %s); at %.0fx%.0f minimap %.1f,%.0f tach %.1f,%.0f "
        "info %.1f,%.0f bank %.1f,%.0f", g_fusion ? "FusionFix" : g_fix ? "widescreen fix found" : "widescreen fix absent (U2 stretches its HUD)",
        int(g_fixHud), int(g_wide), g_scaled ? "scaled with the screen" : "fixed", g_constraint.c_str(), overlay::Width(), overlay::Height(),
        OffsetX(g_rows[MINIMAP].x), g_rows[MINIMAP].y, OffsetX(g_rows[TACH].x), g_rows[TACH].y, OffsetX(g_rows[INFO].x), g_rows[INFO].y,
        OffsetX(g_rows[BANK].x), g_rows[BANK].y);
}

bool Moved(Elem e) {
    if (!g_read) Read();
    if (g_fusion) {   // its option can change in the game's menu
        static DWORD next = 0;
        const DWORD now = GetTickCount();
        if (int(now - next) >= 0) { next = now + 1000; ReadFusionConstraint(); }
    }
    return g_fix && g_wide && e != CENTRE;
}

}  // namespace

float ScaleY() { return overlay::Height() / 480.0f; }
float ScaleX() {
    if (!g_read) Read();
    return g_fix && g_fixHud ? ScaleY() : overlay::Width() / 640.0f;
}
// U2 draws its map half a pixel right and down of its FEng position (Direct3D 9 pixel centres; measured at 1080p and 480p).
float HalfPixel(Elem e) { return e == MINIMAP ? 0.5f : 0.0f; }
float X(float fengX, Elem e) { return HalfPixel(e) + overlay::Width() * 0.5f + (fengX + (Moved(e) ? OffsetX(g_rows[e].x) : 0.0f)) * ScaleX(); }
float Y(float fengY, Elem e) { return HalfPixel(e) + overlay::Height() * 0.5f + (fengY + (Moved(e) ? g_rows[e].y : 0.0f)) * ScaleY(); }

}  // namespace u2hud
