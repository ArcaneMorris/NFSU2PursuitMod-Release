// U2's in-game HUD layout as NFSUnderground2.WidescreenFix places it (see u2hud.h).
#include "u2hud.h"
#include "overlay.h"
#include <windows.h>
#include <stdio.h>
#include <string.h>

void Log(const char* fmt, ...);

namespace u2hud {
namespace {

bool g_read = false, g_fix = false, g_fixHud = false, g_wide = false;
// per element: the .dat row it follows and its offset (default: the fix's shipped values)
struct Row { const char* name; float x, y; };
Row g_rows[] = {{"", 0, 0}, {"MiniMap_Pos_1", -109, 0}, {"Tachometer_Pos_1", 119, 0}, {"SMS_Bar_Pos", -109, 0},
                {"Bank_Bar_Pos", 119, 0}};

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
    g_fix = GetFileAttributesA(ini) != INVALID_FILE_ATTRIBUTES;
    if (g_fix) {
        g_fixHud = GetPrivateProfileIntA("MAIN", "FixHUD", 1, ini) != 0;
        g_wide = GetPrivateProfileIntA("MAIN", "HUDWidescreenMode", 1, ini) != 0;
    }
    // .dat rows: name, position X/Y (which U2 element), offset X/Y
    if (FILE* f = g_fix ? fopen(dat, "r") : nullptr) {
        char line[256], name[96];
        float px, py, ox, oy;
        while (fgets(line, sizeof(line), f)) {
            if (line[0] == '#' || sscanf_s(line, "%95s %f %f %f %f", name, unsigned(sizeof(name)), &px, &py, &ox, &oy) != 5) continue;
            for (Row& r : g_rows) if (*r.name && !strcmp(name, r.name)) { r.x = ox; r.y = oy; }
        }
        fclose(f);
    }
    Log("U2 HUD layout: widescreen fix %s, FixHUD %d, HUDWidescreenMode %d; offsets minimap %.0f,%.0f tach %.0f,%.0f "
        "info %.0f,%.0f bank %.0f,%.0f", g_fix ? "found" : "absent (U2 stretches its HUD)", int(g_fixHud), int(g_wide),
        g_rows[MINIMAP].x, g_rows[MINIMAP].y, g_rows[TACH].x, g_rows[TACH].y, g_rows[INFO].x, g_rows[INFO].y,
        g_rows[BANK].x, g_rows[BANK].y);
}

bool Moved(Elem e) {
    if (!g_read) Read();
    return g_fix && g_wide && e != CENTRE;
}

}  // namespace

float ScaleY() { return overlay::Height() / 480.0f; }
float ScaleX() {
    if (!g_read) Read();
    return g_fix && g_fixHud ? ScaleY() : overlay::Width() / 640.0f;
}
float X(float fengX, Elem e) { return overlay::Width() * 0.5f + (fengX + (Moved(e) ? g_rows[e].x : 0.0f)) * ScaleX(); }
float Y(float fengY, Elem e) { return overlay::Height() * 0.5f + (fengY + (Moved(e) ? g_rows[e].y : 0.0f)) * ScaleY(); }

}  // namespace u2hud
