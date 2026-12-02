// NF21: the mod's own pursuit HUD layout ([HUD] MW_HUD = 0), drawn instead of MW's pursuit widgets.
//
// User's design request (2026-12-01): a cleaner, night-friendly layout loosely inspired by NFS Carbon's pursuit HUD
// (not Carbon's design), in Underground 2's colours. A named exception to "port MW directly": the layout and look are
// the user's, not MW's. Everything it shows comes from the mod's MW-ported state (mwhud::State and MW's widgets in
// mwhud.cpp, which keep running underneath): pursuit timer, bounty, units, the busted / evade meter, cooldown, backup,
// heat, Cost to State (B104), MW's messages and infraction names.
#pragma once
#include "mwhud.h"

namespace customhud {

void Draw(const mwhud::State& s);

}  // namespace customhud
