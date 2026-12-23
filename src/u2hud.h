// U2's in-game HUD layout, so the MW HUD drawn on top follows U2's own elements at any resolution.
//
// U2 lays its HUD out on a 640x480 FEng screen (origin at the centre). With NFSUnderground2.WidescreenFix (installed
// with the game, scripts\NFSUnderground2.WidescreenFix.ini/.dat) the screen is scaled by height (FixHUD = 1, else
// stretched to the width) and, with HUDWidescreenMode = 1, each element listed in the .dat is moved by its own offset
// (shipped: X -109 on the left, +119 on the right, Y 0, the same at every aspect ratio; the user edits them for other
// ratios). Newer versions and its successor FusionFix scale the offsets with the screen's shape (u2hud.cpp OffsetX).
// Without the fix, U2 stretches its HUD to the screen.
#pragma once

namespace u2hud {

// The U2 element a point belongs to: it moves with that element's .dat row.
enum Elem {
    CENTRE,    // not moved by the fix (top/bottom centre pieces)
    MINIMAP,   // MiniMap_Pos_1 (bottom left)
    TACH,      // Tachometer_Pos_1 (speedometer and N2O arc, bottom right)
    INFO,      // SMS_Bar_Pos (top-left info panel)
    BANK,      // Bank_Bar_Pos (Bank box, top right)
};

// Screen pixel of a point on U2's HUD screen (U2 FEng units, origin at the centre, y down) belonging to element `e`.
float X(float fengX, Elem e);
float Y(float fengY, Elem e);
// Pixels per U2 HUD unit (horizontal / vertical).
float ScaleX();
float ScaleY();

// U2 HUD elements the MW HUD lines up with, in U2 FEng units (measured at 1920x1080 with the fix's 16:9 offsets
// taken out; see TECHNICAL_REFERENCE 7.22).
// MINIMAP: centre = the fix's .dat position of U2's map (MiniMap_Pos_2), as measured at 1080p and 854x480 (B112: was -223.7,
// 141.3, read off one frame: the rings around the map sat about 1 unit up and left of it); ring radius
constexpr float kMinimapX = -223.0f, kMinimapY = 142.0f, kMinimapR = 63.1f;
constexpr float kTachX = 216.9f, kTachY = 151.2f, kTachR = 69.1f;            // TACH: speedometer centre, dial radius
constexpr float kN2OTop = 66.7f;      // TACH: top of U2's N2O arc over the speedometer (y)
constexpr float kInfoBottom = -86.7f; // INFO: bottom of U2's top-left info panel (SMS/radar icons; y)
constexpr float kBankRight = 290.0f, kBankBottom = -167.0f;   // BANK: Bank box right edge and bottom

}  // namespace u2hud
