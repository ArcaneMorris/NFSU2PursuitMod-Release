// NF21: the mod's own pursuit HUD layout (see customhud.h). User's design, not a port: a named exception to "port MW
// directly" (user 2026-12-01: "make the HUD look a bit more like NFS Carbon, not the exact design ... keeping the U2
// color scheme ... MW_HUD = 1 -> keep MW, 0 use custom HUD").
//
// Only the pursuit elements change; U2's own HUD (minimap, speedometer, N2O, Bank box) is left as it is (user
// 2026-12-01: "change only the pursuit elements and not U2 HUD").
// Layout (U2 HUD units, placed on U2's own elements with u2hud so it follows NFSUnderground2.WidescreenFix):
//  * top right, under U2's Bank box: backup timer tag and pursuit time; units crashed / available / destroyed (MW's
//    order and icons); a slim BUSTED / EVADE bar (cooldown bar and HIDING in cooldown); the bounty under it
//  * top centre: MW's message (title / second line); no heat emblem (Carbon's is territory heat)
//  * right, above U2's N2O arc: COST TO STATE, shown and hidden by MW's Hud_CostToState (B104)
//  * beside U2's minimap (bottom left): bordered heat gauge, MW's flame icon and the "x<heat>" multiplier
//  * top left, under U2's info panel: the infractions MW's list adds, each for a few seconds
// Colours are U2's own HUD colours (U2 GLOBAL\InGameFreeRoam.bun HUD_SingleRace.fng text objects): lime 202,244,138
// (values, "Bank Cash", timers), silver 192,192,192 (labels), orange 207,128,48 (the "x3" multiplier), light blue
// 130,190,230, backing black at alpha 120.
#include "customhud.h"
#include "overlay.h"
#include "u2hud.h"
#include "mwfe.h"
#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <string>
#include <windows.h>

void Log(const char* fmt, ...);

namespace customhud {
namespace {

using overlay::RGBA;
using overlay::WithAlpha;

// U2's HUD palette
const DWORD kLime = RGBA(202, 244, 138), kSilver = RGBA(192, 192, 192), kOrange = RGBA(207, 128, 48),
            kBlue = RGBA(130, 190, 230), kWhite = RGBA(255, 255, 255);
const float kPi = 3.14159265f;

float g_a = 1.0f;   // overall opacity (MW's Speedbreaker fade)
float g_k = 1.0f;   // pixels per layout unit: U2 HUD units x kSize
// Layout units are 1.35 U2 HUD units (hidden test 2026-12-01: at 1 U2 unit the text read too small at 1080p)
const float kSize = 1.35f;

DWORD A(DWORD c, float a) { return WithAlpha(c, a * g_a * (((c >> 24) & 255) / 255.0f)); }
// Text with its capitals `cap` units tall, top at y.
void T(float x, float y, float cap, DWORD c, overlay::Align al, const char* s) {
    overlay::Text(x, y, cap * g_k / 7.0f, c, al, s);
}
float TW(const char* s, float cap) { return overlay::TextWidth(s, cap * g_k / 7.0f); }

// A parallelogram slanted to the right (top edge shifted by `slant` px).
void Slant(float x, float y, float w, float h, float slant, DWORD c) {
    overlay::Tri(x + slant, y, x + w + slant, y, x + w, y + h, c);
    overlay::Tri(x + slant, y, x + w, y + h, x, y + h, c);
}

// A ring band between radii r0..r1 from angle a0 to a1 (radians, screen y down).
void Arc(float cx, float cy, float r0, float r1, float a0, float a1, DWORD c) {
    const int n = int(fmaxf(2.0f, fabsf(a1 - a0) * 24.0f));
    for (int i = 0; i < n; ++i) {
        const float t0 = a0 + (a1 - a0) * i / n, t1 = a0 + (a1 - a0) * (i + 1) / n;
        const float c0 = cosf(t0), s0 = sinf(t0), c1 = cosf(t1), s1 = sinf(t1);
        overlay::Tri(cx + r0 * c0, cy + r0 * s0, cx + r1 * c0, cy + r1 * s0, cx + r1 * c1, cy + r1 * s1, c);
        overlay::Tri(cx + r0 * c0, cy + r0 * s0, cx + r1 * c1, cy + r1 * s1, cx + r0 * c1, cy + r0 * s1, c);
    }
}

void Clock(char* b, size_t n, float sec) {
    if (sec < 0) sec = 0;
    const int cs = int(sec * 100.0f);
    sprintf_s(b, n, "%d:%02d.%02d", cs / 6000, (cs / 100) % 60, cs % 100);
}

void Thousands(char* b, size_t n, int v) {
    char raw[32];
    sprintf_s(raw, "%d", v < 0 ? -v : v);
    size_t len = strlen(raw), o = 0;
    if (v < 0) b[o++] = '-';
    for (size_t i = 0; i < len && o + 2 < n; ++i) {
        b[o++] = raw[i];
        if ((len - i - 1) % 3 == 0 && i + 1 < len) b[o++] = ',';
    }
    b[o] = 0;
}

void ThousandsLL(char* b, size_t n, long long v) {
    char raw[32];
    sprintf_s(raw, "%lld", v < 0 ? -v : v);
    size_t len = strlen(raw), o = 0;
    if (v < 0) b[o++] = '-';
    for (size_t i = 0; i < len && o + 2 < n; ++i) {
        b[o++] = raw[i];
        if ((len - i - 1) % 3 == 0 && i + 1 < len) b[o++] = ',';
    }
    b[o] = 0;
}

// An MW icon tinted (MW's own art, from the user's MW install or, without one, scripts\NFSU2Pursuit\MWIcons.bin: NF25).
void Icon(const char* tex, float cx, float cy, float size, DWORD c) {
    const int id = mwfe::TextureId(tex);
    const float h = size * 0.5f;
    if (!id) return;
    const float xs[4] = {cx - h, cx + h, cx + h, cx - h}, ys[4] = {cy - h, cy - h, cy + h, cy + h};
    const overlay::QuadUV uv[4] = {{0, 0}, {1, 0}, {1, 1}, {0, 1}};
    overlay::TexQuad(id, xs, ys, uv, c);
}

// Top right (user's notes on the reference, 2026-12-01): backup timer tag (only while backup is coming) and the pursuit
// time; units crashed / available / destroyed in MW's order with MW's icons (HUD_SingleRace counts group E0B1430B:
// Cops_Damaged_Icon + count left, Cops_Icon over the count in the middle, count + Cops_TakenOut_Icon right); the slim
// BUSTED / EVADE bar (cooldown bar in cooldown) with the bounty under it.
void Board(const mwhud::State& s) {
    const float k = g_k;
    const float right = u2hud::X(u2hud::kBankRight, u2hud::BANK), w = 150 * k, left = right - w, mid = left + w * 0.5f;
    float y = u2hud::Y(u2hud::kBankBottom + 8.0f, u2hud::BANK);
    overlay::Rect(left - 6 * k, y - 4 * k, w + 10 * k, 74 * k, A(RGBA(0, 0, 0, 120), 1));   // one quiet backing
    char b[32];
    // row 1: MW's backup timer (board BACKUP group; ALERT under 10 s) in the orange tag, the pursuit time at the right
    if (s.backupLeft > 0.0f) {
        Clock(b, sizeof(b), s.backupLeft);
        const float a = s.backupLeft <= 10.0f ? 0.55f + 0.45f * sinf(float(GetTickCount() % 100000) * 0.012f) : 1.0f;
        // between the PURSUIT TIMER label (left edge) and the time
        const float tagW = 56 * k, tagH = 15 * k, tx = left + 50 * k;
        Slant(tx, y, tagW, tagH, 4 * k, A(RGBA(207, 128, 48, 225), a));
        overlay::Ring(tx + 9 * k, y + tagH * 0.5f, 4.2f * k, 1.3f * k, A(kWhite, a), 20);
        overlay::Rect(tx + 8.4f * k, y + tagH * 0.5f - 3.2f * k, 1.2f * k, 3.2f * k, A(kWhite, a));
        T(tx + tagW - 4 * k, y + 3.5f * k, 8.0f, A(kWhite, a), overlay::RIGHT, b);
    }
    Clock(b, sizeof(b), s.pursuitTime);
    T(right, y + 2.5f * k, 9.0f, A(kLime, 1), overlay::RIGHT, b);   // user (live63): 12 was oversized
    // labels in one column at the left edge: "PURSUIT TIMER" for the time at the right, "BOUNTY" under it with its
    // number at the right (user, live63: bounty below the timer, above the cop icons)
    const float lx = left;   // at the frame's left edge (user, live63)
    T(lx, y + 4.5f * k, 5.0f, A(kSilver, 1), overlay::LEFT, "PURSUIT TIMER");
    y += 15 * k;
    Thousands(b, sizeof(b), s.bounty);
    T(right, y + 2.5f * k, 9.0f, A(kLime, 1), overlay::RIGHT, b);
    T(lx, y + 4.5f * k, 5.0f, A(kSilver, 1), overlay::LEFT, "BOUNTY");
    // row 3: crashed (damaged) | available | destroyed
    y += 20 * k;
    Icon("Cops_Damaged_Icon", left + 7 * k, y + 5 * k, 15 * k, A(kSilver, 1));
    sprintf_s(b, "%d", s.copsDamaged);
    T(left + 17 * k, y, 10.0f, A(kLime, 1), overlay::LEFT, b);
    sprintf_s(b, "%d", s.copsEngaged);
    Icon("Cops_Icon", mid - TW(b, 10.0f) * 0.5f - 9 * k, y + 5 * k, 14 * k, A(kSilver, 1));
    T(mid, y, 10.0f, A(kLime, 1), overlay::CENTER, b);
    sprintf_s(b, "%d", s.copsDestroyed);
    T(right - 17 * k, y, 10.0f, A(kLime, 1), overlay::RIGHT, b);
    Icon("Cops_TakenOut_Icon", right - 7 * k, y + 5 * k, 15 * k, A(kSilver, 1));
    // row 3: the slim bar; busted fills orange to the left of the centre, evade lime to the right; cooldown: blue
    y += 17 * k;
    const float bh = 4 * k, half = w * 0.5f;
    // framed like the heat gauge (live62, user: "the bust meter is missing the frame")
    const float edge = 1.6f * k;
    overlay::Rect(left - edge, y - edge, w + 2 * edge, bh + 2 * edge, A(RGBA(0, 0, 0, 220), 1));
    overlay::Rect(left, y, w, bh, A(RGBA(40, 40, 40, 200), 1));
    // Carbon-like: the meter's own colours dimmed under the fill (user, live63: not a plain grey bar)
    if (s.meter <= -1.0f) overlay::Rect(left, y, w, bh, A(kBlue, 0.25f));
    else { overlay::Rect(left, y, half, bh, A(kOrange, 0.25f)); overlay::Rect(mid, y, half, bh, A(kLime, 0.25f)); }
    if (s.meter <= -1.0f) {
        const float f = s.cooldownTotal > 0 ? fminf(1.0f, fmaxf(0.0f, s.cooldownElapsed / s.cooldownTotal)) : 0.0f;
        overlay::Rect(left, y, w * f, bh, A(kBlue, 1));
        T(left, y + 7 * k, 5.5f, A(kBlue, 1), overlay::LEFT, "COOLDOWN");
        if (s.howHidden > 0.0f) {
            const float pulse = 0.65f + 0.35f * sinf(float(GetTickCount() % 100000) * 0.006f);
            T(right, y + 7 * k, 5.5f, A(kLime, pulse), overlay::RIGHT, "HIDING");
        }
    } else {
        const float v = s.meter;
        const float bust = v > 0 ? fminf(1.0f, v) : 0.0f, evade = v < 0 ? fminf(1.0f, -v) : 0.0f;
        const float blink = v > 0.5f ? 0.6f + 0.4f * sinf(float(GetTickCount() % 100000) * 0.012f) : 1.0f;
        if (bust > 0) overlay::Rect(mid - half * bust, y, half * bust, bh, A(kOrange, blink));
        if (evade > 0) overlay::Rect(mid, y, half * evade, bh, A(kLime, 1));
        overlay::Rect(mid - 0.75f * k, y - 2 * k, 1.5f * k, bh + 4 * k, A(kWhite, 0.9f));
        T(left, y + 7 * k, 5.5f, A(kOrange, 1), overlay::LEFT, "BUSTED");
        T(right, y + 7 * k, 5.5f, A(kLime, 1), overlay::RIGHT, "EVADE");
    }
}

// Top centre: MW's message, under MW's radar detector strip. No heat emblem (user's notes: Carbon's emblem is its
// territory heat, which U2 has no counterpart for).
// With the rear-view mirror up (NF9) the message goes under the mirror's frame (user 2026-12-14, live79: PURSUIT /
// ESCAPED / BUSTED overlapped the mirror). MW's Mirror_Backing_Radar frame ends at 236 px on the live79 1080p frame
// (FEng y -135); the title's top is 8 units under it.
const float kMirrorBottom = -135.0f;
float g_msgEnd = -1;   // MessageAge when the message stopped showing (for its fade-out)
void Centre(const mwhud::State&) {
    const float k = g_k, cx = overlay::Width() * 0.5f;
    const float top = mwhud::MirrorOnScreen() ? kMirrorBottom + 8.0f : -184.0f;
    const float under = u2hud::Y(top, u2hud::CENTRE) - 8 * k;
    // MW's generic message: first line = title, the rest (after '^') under it in orange
    const float age = mwhud::MessageAge();
    float a = 0.0f;
    if (mwhud::MessageShowing()) { a = fminf(1.0f, age / 0.15f); g_msgEnd = -1; }
    else {
        if (g_msgEnd < 0 || g_msgEnd > age) g_msgEnd = age;
        a = fmaxf(0.0f, 1.0f - (age - g_msgEnd) / 0.4f);
    }
    const char* text = mwhud::MessageText();
    if (mwhud::MessageIsCopDestroyed()) return;   // MW's animated widget draws it (mwhud), in this HUD's font
    if (a <= 0.0f || !text || !*text) return;
    std::string t(text), sub;
    const size_t caret = t.find('^');
    if (caret != std::string::npos) { sub = t.substr(caret + 1); t.resize(caret); }
    for (char& c : sub) if (c == '^') c = ' ';
    for (char& c : t) c = char(toupper(uint8_t(c)));
    for (char& c : sub) c = char(toupper(uint8_t(c)));
    T(cx, under + 8 * k, 14.0f, A(kLime, a), overlay::CENTER, t.c_str());
    if (!sub.empty()) T(cx, under + 27 * k, 8.0f, A(kOrange, a), overlay::CENTER, sub.c_str());
}

// Right, above U2's N2O arc: Cost to State, while MW's Hud_CostToState shows it (B104: 2 s after each rise).
void CostToState() {
    int value = 0;
    float since = 0;
    const bool on = mwhud::CostToStateShown(value, since);
    const float a = on ? fminf(1.0f, since / 0.25f) : fmaxf(0.0f, 1.0f - since / 0.4f);
    if (a <= 0.0f) return;
    // left of the Speedbreaker stopwatch and above its bar (NF14), which sit over U2's N2O arc; above U2's own centre-right
    // popups ("AVOIDED ACCIDENT", live62: at -18 they overlapped); -52, not -64: the label sat against the board's
    // BUSTED / EVADE row (user 2026-12-14, live79)
    const float k = g_k, x = u2hud::X(u2hud::kTachX + 50.0f, u2hud::TACH), y = u2hud::Y(-52.0f, u2hud::TACH);
    char b[32];
    Thousands(b, sizeof(b), value);
    // label and value centred on each other, value the size of the board's numbers (user, live63: oversized, not centred)
    const float c = x - 30 * k;
    T(c, y, 5.0f, A(kSilver, a), overlay::CENTER, "COST TO STATE");
    T(c, y + 9 * k, 9.0f, A(kLime, a), overlay::CENTER, b);
    overlay::Rect(c - 25 * k, y + 21 * k, 50 * k, 1.2f * k, A(kOrange, a));
}

// Bottom left, beside U2's minimap (user's notes: "heat gauge cleanly defined by black borders and to the side of the
// radar"): a bordered arc on the radar's left filling upwards towards the next heat level, MW's flame icon at its top
// end and the "x<heat>" multiplier above it.
// Heat gauge and Speedbreaker meter in U2's lime green, as the rest of U2's HUD and menus (user 2026-12-01: the orange
// didn't fit).
void Minimap(const mwhud::State& s) {
    if (s.heat < 1.0f || s.minimapR <= 0) return;
    const float k = g_k, cx = s.minimapX, cy = s.minimapY, R = s.minimapR;
    // outside U2's minimap arrow on the ring (live62: at 1.18..1.30 x the radius the gauge covered it)
    const float r0 = R * 1.28f, r1 = R * 1.40f, rm = (r0 + r1) * 0.5f, edge = 1.6f * k;
    const float a0 = kPi * 0.70f, a1 = kPi * 1.18f;   // from lower left (sin > 0 = down) up to the upper left
    // the arrow tip at the upper end, pointing the way the gauge fills, as the Speedbreaker bar's (live63: it pointed
    // backwards at the lower end)
    const float tipA = (r1 - r0) * 0.9f / rm;
    const int level = int(s.heat);
    const float frac = s.heat - float(level);
    auto P = [&](float r, float a, float& x, float& y) { x = cx + r * cosf(a); y = cy + r * sinf(a); };
    float ax, ay, bx, by, tx, ty;
    Arc(cx, cy, r0 - edge, r1 + edge, a0 - edge / rm, a1, A(RGBA(0, 0, 0, 220), 1));   // black border
    P(r0 - edge, a1, ax, ay); P(r1 + edge, a1, bx, by); P(rm, a1 + tipA + 1.6f * edge / rm, tx, ty);
    overlay::Tri(ax, ay, bx, by, tx, ty, A(RGBA(0, 0, 0, 220), 1));
    Arc(cx, cy, r0, r1, a0, a1, A(RGBA(40, 40, 40, 200), 1));
    P(r0, a1, ax, ay); P(r1, a1, bx, by); P(rm, a1 + tipA, tx, ty);
    overlay::Tri(ax, ay, bx, by, tx, ty, A(RGBA(40, 40, 40, 200), 1));
    if (frac > 0.0f) Arc(cx, cy, r0, r1, a0, a0 + (a1 - a0) * frac, A(kLime, 1));
    // MW's flame past the tip, clear of the gauge (live63: it overlapped it), and the multiplier above it
    const float fr = 12 * k;
    float fx, fy;
    P(rm, a1 + tipA, fx, fy);   // straight above the arrow tip (user, live63)
    fy -= fr + 4 * k;
    Icon("Heat_Icon", fx, fy, 2 * fr, A(kLime, 1));
    Icon("Heat_Icon", fx, fy, 2 * fr, A(kLime, 1));
    char b[8];
    sprintf_s(b, "x%d", level);
    T(fx, fy - fr - 13 * k, 10.0f, A(kLime, 1), overlay::CENTER, b);
}

// Speedbreaker meter (NF14 charge), in place of the mod's bar over U2's N2O arc (user, live62: Carbon-like, black bars,
// like the heat gauge in its colours, an arrow tip; MW's stopwatch at a higher resolution): framed bar filling from the
// stopwatch towards its pointed left end. The stopwatch is MW's Persuit_Icon (32x32), upscaled (user, live63: "increase
// resolution" = upscale, not a redrawn icon); MW's Shift_Up_Icon arrow beside it is left out (user). Hidden while the Speedbreaker runs, as MW fades its HUD (g_a); MW's centred meter then shows as before.
void SpeedbreakerMeter(float charge, DWORD colour) {
    if (charge < 0.0f) return;
    const float k = g_k, edge = 1.6f * k;
    const float x0 = u2hud::X(u2hud::kTachX - 56.0f, u2hud::TACH), x1 = u2hud::X(u2hud::kTachX + 60.0f, u2hud::TACH);
    const float y1 = u2hud::Y(u2hud::kN2OTop - 7.5f, u2hud::TACH), y0 = y1 - 6.0f * k, ym = (y0 + y1) * 0.5f;
    const float tipW = 6.0f * k, hh = (y1 - y0) * 0.5f;
    const DWORD black = A(RGBA(0, 0, 0, 220), 1), dark = A(RGBA(40, 40, 40, 200), 1), fillc = A(colour, 1);
    overlay::Rect(x0, y0 - edge, x1 - x0 + edge, y1 - y0 + 2 * edge, black);
    overlay::Tri(x0, y0 - edge, x0, y1 + edge, x0 - tipW - 1.6f * edge, ym, black);
    overlay::Rect(x0, y0, x1 - x0, y1 - y0, dark);
    overlay::Tri(x0, y0, x0, y1, x0 - tipW, ym, dark);
    const float fill = fminf(1.0f, fmaxf(0.0f, charge));
    const float fx = x1 - (x1 - x0 + tipW) * fill;   // the tip is the last part to fill
    if (fill > 0.0f) {
        if (fx >= x0) overlay::Rect(fx, y0, x1 - fx, y1 - y0, fillc);
        else {
            overlay::Rect(x0, y0, x1 - x0, y1 - y0, fillc);
            const float h = hh * (fx - (x0 - tipW)) / tipW;
            overlay::Tri(fx, ym - h, x0, y0, x0, y1, fillc);
            overlay::Tri(fx, ym - h, x0, y1, fx, ym + h, fillc);
        }
    }
    // MW's watch: its own Persuit_Icon art, upscaled x8 at load (mwfe::LoadTextureUpscaled), in the meter's colour
    const float cx = x1 + 13 * k, cy = ym - 1.0f * k;
    Icon("Persuit_Icon_UPSCALED", cx, cy, 24 * k, fillc);
}

// Top left, under U2's info panel: MW's infraction names as they are added, 6 s each.
void Infractions() {
    const auto lines = mwhud::RecentInfractions(6.0f);
    if (lines.empty()) return;
    const float k = g_k, x = u2hud::X(-298.0f, u2hud::INFO);
    float y = u2hud::Y(u2hud::kInfoBottom + 14.0f, u2hud::INFO);
    float newest = 1e9f;
    for (const auto& l : lines) newest = fminf(newest, l.age);
    T(x, y, 5.5f, A(kOrange, fminf(1.0f, (6.0f - newest) / 0.5f)), overlay::LEFT, "INFRACTIONS");
    y += 10 * k;
    for (const auto& l : lines) {
        const float a = fminf(fminf(1.0f, l.age / 0.2f), fminf(1.0f, (6.0f - l.age) / 0.5f));
        overlay::Rect(x, y + 1.5f * k, 3 * k, 3 * k, A(kOrange, a));
        std::string t = l.text;
        for (char& c : t) c = char(toupper(uint8_t(c)));
        T(x + 7 * k, y, 6.0f, A(kSilver, a), overlay::LEFT, t.c_str());
        y += 10 * k;
    }
}

}  // namespace

// NF23 (user 2026-12-14, option A "HUD text"; live81 2026-12-15: U2 terms, no Blacklist, two pages of 5 s): the career
// stage, the total bounty, the heat limit and a line that shows what the next stage needs for 5 s, then the progress
// towards it for 5 s (MW's Milestone board swaps its goal every 5 s), in this HUD's palette and font under U2's Bank box.
void DrawCareerStatus(const CareerStatus& b, float alpha, float age) {
    g_a = alpha;
    g_k = u2hud::ScaleY() * kSize;
    if (g_a <= 0.0f) return;
    const float k = g_k;
    const float right = u2hud::X(u2hud::kBankRight, u2hud::BANK);
    const float w = fmaxf(150 * k, fmaxf(TW(b.need, 5.5f), TW(b.progress, 5.5f)) + 4 * k), left = right - w;
    float y = u2hud::Y(u2hud::kBankBottom + 8.0f, u2hud::BANK);
    overlay::Rect(left - 6 * k, y - 4 * k, w + 10 * k, 60 * k, A(RGBA(0, 0, 0, 120), 1));
    char v[40];
    T(left, y + 4.5f * k, 5.0f, A(kSilver, 1), overlay::LEFT, "STAGE");
    if (b.stage <= 0) strcpy_s(v, "OPENING");
    else if (b.stage > 5) strcpy_s(v, "COMPLETE");
    else sprintf_s(v, "%d", b.stage);
    T(right, y + 2.5f * k, 9.0f, A(kLime, 1), overlay::RIGHT, v);
    y += 15 * k;
    T(left, y + 2.0f * k, 5.0f, A(kSilver, 1), overlay::LEFT, "BOUNTY");
    ThousandsLL(v, sizeof(v), b.bounty);
    T(right, y + 1.0f * k, 6.5f, A(kWhite, 1), overlay::RIGHT, v);
    y += 12 * k;
    T(left, y + 2.0f * k, 5.0f, A(kSilver, 1), overlay::LEFT, "HEAT LIMIT");
    sprintf_s(v, "%d", b.heatCap);
    T(right, y + 1.0f * k, 6.5f, A(kLime, 1), overlay::RIGHT, v);
    y += 14 * k;
    const bool second = age >= 5.0f;
    const float edge = second ? age - 5.0f : 5.0f - age;   // 0.25 s fade on each side of the swap
    const float fade = fminf(1.0f, fmaxf(0.0f, edge / 0.25f));
    T(left, y, 5.5f, A(kOrange, fade), overlay::LEFT,
      second ? b.progress : b.need);
    // -bgtest -shots: one frame of each page (2 s and 7 s after it appears)
    static int shots = 0;
    static float lastAge = 99.0f;
    for (float at : {2.0f, 7.0f}) {
        if (shots < 4 && lastAge < at && age >= at && strstr(GetCommandLineA(), "-bgtest") && strstr(GetCommandLineA(), "-shots")) {
            char path[48];
            sprintf_s(path, "scripts\\shot_career_%02d.bmp", shots++);
            overlay::RequestShot(path);
            Log("NF23 career status shot %s: stage %d heat limit %d bounty %lld, %s", path, b.stage, b.heatCap, b.bounty,
                second ? b.progress : b.need);
        }
    }
    lastAge = age;
}

void Draw(const mwhud::State& s) {
    g_a = mwhud::HudAlpha();
    g_k = u2hud::ScaleY() * kSize;
    if (g_a <= 0.0f) return;
    Minimap(s);
    if (s.pursuit && !s.race) Board(s);   // B118: a U2 race keeps its own HUD
    if (!s.race || s.raceMessage) Centre(s);
    if (!s.race) CostToState();
    SpeedbreakerMeter(s.speedbreaker, kLime);
    if (!s.race) Infractions();
    // -bgtest -shots: frames of the custom HUD 6 s and 20 s into each of the first pursuits
    static float lastTime = 0;
    static int shots = 0;
    if (s.pursuit && shots < 6 && strstr(GetCommandLineA(), "-bgtest") && strstr(GetCommandLineA(), "-shots")) {
        for (float at : {6.0f, 20.0f})
            if (lastTime < at && s.pursuitTime >= at) {
                char path[48];
                sprintf_s(path, "scripts\\shot_chud_%02d.bmp", shots++);
                overlay::RequestShot(path);
                Log("NF21 custom HUD shot %s: time %.1f heat %.2f meter %.2f units %d bounty %d", path, s.pursuitTime, s.heat,
                    s.meter, s.copsEngaged, s.bounty);
            }
    }
    lastTime = s.pursuit ? s.pursuitTime : 0.0f;
    // -bgtest -shots: MW's message and Cost to State 0.5 s after they appear (with -rearview: under the mirror)
    static int msgShots = 0, ctsShots = 0;
    static float msgPrev = 0, ctsPrev = 0;
    if (strstr(GetCommandLineA(), "-bgtest") && strstr(GetCommandLineA(), "-shots")) {
        const float age = mwhud::MessageAge();
        if (msgShots < 6 && mwhud::MessageShowing() && !mwhud::MessageIsCopDestroyed() && msgPrev < 0.5f && age >= 0.5f) {
            char path[48];
            sprintf_s(path, "scripts\\shot_chudmsg_%02d.bmp", msgShots++);
            overlay::RequestShot(path);
            Log("custom HUD message shot %s: \"%s\", mirror %d", path, mwhud::MessageText(), int(mwhud::MirrorOnScreen()));
        }
        msgPrev = age;
        int v = 0;
        float since = 0;
        const bool on = mwhud::CostToStateShown(v, since);
        if (ctsShots < 3 && on && ctsPrev < 0.5f && since >= 0.5f) {
            char path[48];
            sprintf_s(path, "scripts\\shot_chudcts_%02d.bmp", ctsShots++);
            overlay::RequestShot(path);
            Log("custom HUD cost to state shot %s: %d", path, v);
        }
        ctsPrev = on ? since : 0.0f;
    }
}

// NF25: the pages MW's PostRace_Pursuit / Infractions screens show, drawn by the mod when MW isn't installed.
void DrawPage(const char* title, bool alert, const std::vector<PageRow>& rows, const char* footer) {
    g_a = 1.0f;
    g_k = u2hud::ScaleY() * kSize;
    const float k = g_k, W = overlay::Width(), H = overlay::Height(), w = 230 * k, rowH = 16 * k;
    const float h = 44 * k + rowH * float(rows.size()) + 24 * k, x = (W - w) * 0.5f, y = (H - h) * 0.5f;
    const DWORD accent = alert ? kOrange : kLime;
    overlay::Rect(x, y, w, h, RGBA(0, 0, 0, 190));
    overlay::Rect(x, y, w, 2 * k, accent);
    overlay::Rect(x, y + h - 2 * k, w, 2 * k, accent);
    T(x + 12 * k, y + 13 * k, 13.0f, accent, overlay::LEFT, title);
    float ry = y + 40 * k;
    for (size_t i = 0; i < rows.size(); ++i, ry += rowH) {
        if (i % 2 == 0) overlay::Rect(x + 6 * k, ry - 3.5f * k, w - 12 * k, rowH, RGBA(255, 255, 255, 14));
        T(x + 12 * k, ry + 1 * k, 7.0f, kSilver, overlay::LEFT, rows[i].label.c_str());
        if (rows[i].mark < 0) { T(x + w - 12 * k, ry + 0.5f * k, 8.0f, kLime, overlay::RIGHT, rows[i].value.c_str()); continue; }
        const float b = 8 * k, bx = x + w - 12 * k - b, e = 1.0f * k;
        const DWORD c = rows[i].mark ? kOrange : RGBA(120, 120, 120);
        overlay::Rect(bx, ry, b, e, c); overlay::Rect(bx, ry + b - e, b, e, c);
        overlay::Rect(bx, ry, e, b, c); overlay::Rect(bx + b - e, ry, e, b, c);
        if (rows[i].mark) overlay::Rect(bx + 2 * k, ry + 2 * k, b - 4 * k, b - 4 * k, c);
    }
    T(x + w - 12 * k, y + h - 15 * k, 6.0f, kWhite, overlay::RIGHT, footer);
}
void DrawBusted() {
    g_a = 1.0f;
    g_k = u2hud::ScaleY() * kSize;
    const float W = overlay::Width(), H = overlay::Height(), h = 34 * g_k, y = H * 0.80f;
    overlay::Rect(0, y, W, h, RGBA(0, 0, 0, 130));
    T(W * 0.5f, y + 8 * g_k, 18.0f, kOrange, overlay::CENTER, "BUSTED");
}
void DrawSpeedbreaker(float charge, float alpha, unsigned long colour) {
    g_a = alpha;
    g_k = u2hud::ScaleY() * kSize;
    SpeedbreakerMeter(charge, colour);
}

void DrawShopHeat(int stage, const int leds[10], float x, float y) {
    g_a = 1.0f;
    g_k = u2hud::ScaleY() * kSize;
    const float k = g_k, sw = 5 * k, sh = 10 * k, gap = 1.6f * k, w = 10 * sw + 9 * gap, x0 = x - w * 0.5f;
    overlay::Rect(x0 - 6 * k, y - 17 * k, w + 12 * k, 34 * k, RGBA(0, 0, 0, 150));
    char b[8];
    sprintf_s(b, "x%d", stage);
    T(x0, y - 12 * k, 6.0f, kSilver, overlay::LEFT, "HEAT");
    T(x0 + w, y - 13 * k, 8.0f, kLime, overlay::RIGHT, b);
    for (int i = 0; i < 10; ++i)
        overlay::Rect(x0 + i * (sw + gap), y + 1 * k, sw, sh, leds[i] == 2 ? kLime : leds[i] == 1 ? kBlue : RGBA(60, 60, 60));
}

}  // namespace customhud
