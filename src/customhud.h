// NF21: the mod's own pursuit HUD layout ([HUD] MostWantedLayout = 0), drawn instead of MW's pursuit widgets.
//
// User's design request (2026-12-01): a cleaner, night-friendly layout loosely inspired by NFS Carbon's pursuit HUD
// (not Carbon's design), in Underground 2's colours. A named exception to "port MW directly": the layout and look are
// the user's, not MW's. Everything it shows comes from the mod's MW-ported state (mwhud::State and MW's widgets in
// mwhud.cpp, which keep running underneath): pursuit timer, bounty, units, the busted / evade meter, cooldown, backup,
// heat, Cost to State (B104), MW's messages and infraction names.
#pragma once
#include "mwhud.h"
#include <string>
#include <vector>

namespace customhud {

void Draw(const mwhud::State& s);
// The Speedbreaker meter alone, for MW's layout too (user 2026-12-24: "like the prettier version in the U2 Hud").
void DrawSpeedbreaker(float charge, float alpha, unsigned long colour);
// NF23 (user 2026-12-14, "A, HUD text"; live81: U2 terms, two pages): the career status under U2's Bank box in career
// free roam; the last line shows `need` for 5 s, then `progress` for 5 s.
struct CareerStatus { int stage = 0, heatCap = 2; long long bounty = 0; char need[112] = {}, progress[112] = {}; };
void DrawCareerStatus(const CareerStatus& b, float alpha, float age);

// NF25: stand-ins for MW's screens on a PC without Most Wanted (this HUD's palette and font).
struct PageRow { std::string label, value; int mark = -1; };   // mark: -1 = value, 0 / 1 = empty / ticked box
void DrawPage(const char* title, bool alert, const std::vector<PageRow>& rows, const char* footer);
void DrawBusted();
void DrawShopHeat(int stage, const int leds[10], float x, float y);   // leds: 0 off, 1 taken off by the part, 2 on

}  // namespace customhud
