// Ports of Most Wanted's HUD widgets onto MW's own HUD_SingleRace screen (mwfe.cpp). Object and script hashes
// and the update logic are taken from speed.exe:
//  * Hud_HeatMeter (constructor 0x59CEC0, update 0x5666A0): group C46A80A9, "x%d" heat label 7F91DA62, flame
//    icon group 6F85ED55, and two half-ring masks 862824C9 / 4B2CBE1B rotated 175..0 degrees for the progress
//    towards the next heat level (first half, then second half).
//  * Hud_PursuitBoard (constructor 0x59FC80, update 0x57AEE0): pursuit timer, bounty, cop counters, the
//    busted/evade bar (one value, >0 busted, <0 evade, -1 cooldown), the cooldown bar and the backup timer.
//  * Hud_CostToState (B104; nfsmw FeCostToState.cpp, PC ctor before 0x59D1F0, update 0x5668F0, ICostToState vt
//    0x8A1F58: +4 SetCostToState 0x566980, +8 SetInPursuit 0x59D1D0): CTS_GROUP with the title 64247241 and the value
//    3FF5F33C, shown for 0x78 HUD updates whenever the pursuit's cost to state rises.
// Script names: APPEAR, LEAVE, HIDE, INIT, ALERT, SHOW, PULSE, WARNING; two are unnamed (the bar group
// hand-over between pursuit and cooldown, which MW completes through FEng events; done directly here).
#include "simtick.h"
#include "mwhud.h"
#include "customhud.h"   // NF25: its pages stand in for MW's screens without MW
#include "mwfe.h"
#include "radaraudio.h"
#include "rewardaudio.h"
#include "overlay.h"
#include "u2hud.h"
#include <stdio.h>
#include <math.h>
#include <string.h>
#include <initializer_list>
#include <string>
#include <initializer_list>

void Log(const char* fmt, ...);

namespace mwhud {
namespace {

using mwfe::Obj;
constexpr uint32_t APPEAR = 0x5079C8F8, LEAVE = 0x033113AC, HIDE = 0x0016A259, INIT = 0x001744B3, ALERT = 0x026DED57,
                   SHOW = 0x001CA7C0, PULSE = 0x03826A28, WARNING = 0xDA600155;
constexpr uint32_t BAR_OUT = 0x92975065, BAR_IN = 0x13F51124;   // unnamed hand-over scripts
constexpr uint32_t HEAT_LABEL_NORMAL = 0x41E1FEDC, HEAT_ICON_NORMAL = 0x77031C70;
// FEngHud::FadeAll messages (nfsmw FEPkg_Hud.cpp:725, PC 0x569570 = IFengHud vt 0x8A2538 +0x10): FADE_IN / FADE_OUT and
// the package messages "ACTIVATE" / "DEACTIVATE" (FEHashUpper; PC strings 0x8A0510 / 0x8A05B8)
constexpr uint32_t FADE_IN = 0xBCC00F05, FADE_OUT = 0x54C20A66, ACTIVATE = 0x77031C70, DEACTIVATE = 0xDE7BDA39;
constexpr uint32_t SB_BAR_MODE = 0x5B0D9106, SB_BAR_FULL = 0x620E4851;   // Hud_SpeedBreakerMeter bar branch scripts

bool g_ready = false;
bool g_noArt = false;   // NF25: no Most Wanted install (InitWithoutArt): no MW package is loaded, all Obj are null
int g_hud = -1;   // HUD_SingleRace package

// heat meter
Obj *hRoot, *hMasks, *hLabel, *hIcon, *hHalf1, *hHalf2;
// pursuit board
Obj *bTop, *bBar, *bCounts, *bBounty, *bCool, *bBackup;            // groups (MW +0x70 .. +0x84)
Obj *tTime, *tBackup, *tEngaged, *tDestroyed, *tDamaged, *tBounty;  // strings (board, MW draw 0x57AEE0: tEngaged = middle,
                                                                    // tDestroyed = IPursuit vt+0x98, tDamaged = vt+0x94 "trade paint")
Obj *barA0, *barA4, *pulseA8, *barAC, *barB0, *barCool, *backupGrp, *hideGrp;
// radar detector (Hud_RadarDetector, constructor 0x59CC30, update 0x566170): group 062743F5 (MW +0x38), the two
// wave multi-images 69AA01E7 / 9F59065A (+0x3C / +0x40), RADAR_DIRECTIONARROW (+0x44), RADAR_ICON (+0x48), the
// backing strip 839E7D77 (+0x4C) and the two-view group 9EE06631 (+0x50)
Obj *rGroup, *rWaveL, *rWaveR, *rArrow, *rIcon, *rBack, *rAlt;
float g_rWave = 0.3f;   // +0x60 (0x3E99999A)
double g_rLast = 0;     // +0x68: time of the last ping (0 = none)
double g_infrShotAt = -1;   // -shots: when to save a frame of the infractions list
double g_hudShotAt = -1;    // -hudtest -shots: when to save the frame with all four test lines
double g_clock = 0;     // stands in for MW's ticker 0x925AE8 (x 0.00025 = seconds)
double g_ctsShotAt = -1;   // -bgtest -shots: a frame with the Cost to State notification up
char g_ctsShotPath[48] = {};
// infractions (Hud_Infractions, 0x5A1380 / 0x569A50 / 0x569AC0)
Obj *iHeader, *iIcons, *iTotal, *iLines[4];
// the shield's backing group 3345911D (MW 3,-189): its APPEAR / LEAVE come from GENERIC_ICONS' script events
// 53C12BA2 / CBE69F20; Hud_Infractions doesn't hold it, MW draws it with the rest of the package
Obj* iShieldFx;
// generic message (Hud_GenericMessage, 0x59DEE0 / 0x568030 / 0x567F80)
Obj *mRoot, *mText, *mIcon, *mGlow;
// NF14 Speedbreaker meter (Hud_SpeedBreakerMeter, constructor 0x59E420 / update 0x568460): the arc multi-image
// SPEEDBREAKER_METER_MULTI_IMAGE (MW +0x44), SPEEDBREAKER_METER_ICON_GROUP (+0x40) in Speedbreaker_Meter_Group
Obj *sbMulti, *sbIcon, *sbGroup;
// NF14 centred meter (user 2026-11-08, MW screenshot: in Speedbreaker the HUD goes and the meter sits mid-screen):
// HUD_SingleRace group 82D60021 (Hud_SpeedBreakerMeter +0x48 mpSpeedBreakerGroup, ctor 0x59E420; MW position -72,173,
// bottom centre; INIT = invisible, ACTIVATE -> 5B0D9106 = fades in over 600 ms, DEACTIVATE -> BCBFCC87 = fades out) with
// the bar 1FDAF669 (+0x4C mpSpeedBreakerBar), the stopwatch, '-' / '+' and five ticks. MW's other HUD groups
// (0F365871, 157C5B37, AB9C1D4D, 5C7A5C8A, 7FAC287B, 00A1A862) fade out on FADE_OUT (BCBFCC87) and back on FADE_IN.
Obj *sbCentre, *sbBar;
float g_sbBarW0 = 0, g_sbBarLeft = 0;   // MW +0x50 mSpeedBreakerBarOriginalWidth; the bar's laid-out left edge
bool g_sbFaded = false;                 // FadeAll(false) sent (Speedbreaker on)
float g_sbFadeT = 0;                    // seconds since the last fade message (the mod's own meter follows MW's 600 ms)
float g_sbShown = -1.0f;   // MW +0x38: the value last set (the setter 0x5685C0 marks the widget dirty only on a change)
bool g_messageOn = false;
std::string g_msgText;      // NF21: the generic message's text, for the custom HUD
bool g_msgCop = false;      // NF21: it is MW's unit-destroyed message
double g_msgAt = -100;      // NF21: g_clock when it was requested
// B104 Hud_CostToState (MW object +0x30 ICostToState: +0x38 mCostToStateOn, +0x3C mCostToState, +0x40 mInPursuit,
// +0x44 mNumFramesLeftToShow, +0x48 the value string 3FF5F33C, +0x4C the title 64247241)
Obj *ctsGroup, *ctsData, *ctsTitle;
bool g_ctsOn = false, g_ctsInPursuit = false;
int g_cts = 0, g_ctsFrames = 0;
int g_ctsLastPursuit = -1;     // LocalPlayer +0x88: the pursuit record's +8 last seen
double g_ctsChangeAt = -100;   // NF21: g_clock of the last APPEAR / LEAVE
// NF21: the infraction lines added (MW's names) with their time, for the custom HUD
struct InfrLog { std::string text; double at; };
std::vector<InfrLog> g_infrLog;
Obj* BarAt(int i) { Obj* b[6] = {barA0, barA4, pulseA8, barAC, barB0, barCool}; return i >= 0 && i < 6 ? b[i] : nullptr; }
// bust camera and results page
int g_bustPkg = -1, g_resPkg = -1, g_ticketPkg = -1, g_rewardPkg = -1;
int g_shopPkg = -1;   // NF23: MW's CustomizeParts.fng (its heat meter only)
bool g_rewardsOn = false, g_resInfractions = false;
int g_rewardItem = -1, g_rewardSum = 0, g_timeBounty = 0, g_copsBounty = 0;
uint32_t g_rewardPos = 0;   // the flying icon's POS script for the current item
bool g_rewardCopsShown = false, g_rewardsDone = false;
Ticket g_ticket{};
bool g_ticketPending = false, g_ticketOn = false;
float g_bustLeft = 0, g_resLeft = 0, g_resDelay = 0;
Results g_res{};
float w0[6];   // initial widths of a0, a4, a8, ac, b0, cooldown bar (MW +0xC0 .. +0xD4)
float g_leftEdge[6], g_rightEdge[6];   // their edges as laid out (a bar grows from one of them)

float g_msgSeconds = 3.2f;   // NF25: length of MW's message scripts (A19BB14C / 9D73BC15 3200 ms, 8AB83EDB 2400 ms)
void Ensure(Obj* o, uint32_t script) { if (o && !mwfe::IsScript(o, script)) mwfe::SetScript(o, script); }

Obj* BarAt(int i);
// Resizes bar i to `width` growing from its laid-out left (anchorLeft) or right edge (MW 0x514FD0/0x515140 +
// 0x5155E0 + 0x524CC0/0x524E20). Runs after the scripts each frame, so a looping script can't recentre it.
void SetBarWidth(int i, float width, bool anchorLeft) {
    Obj* o = BarAt(i);
    if (!o) return;
    float x, y, w, h;
    mwfe::GetPos(o, x, y);
    mwfe::GetSize(o, w, h);
    mwfe::SetSize(o, width, h);
    mwfe::SetPos(o, anchorLeft ? g_leftEdge[i] + width * 0.5f : g_rightEdge[i] - width * 0.5f, y);
}

void FormatTime(char* buf, size_t n, float seconds) {
    if (seconds < 0) seconds = 0;
    int cs = int(seconds * 100.0f);
    sprintf_s(buf, n, "%02d:%02d.%02d", cs / 6000, (cs / 100) % 60, cs % 100);
}

void FormatThousands(char* buf, size_t n, int v) {
    char raw[32];
    sprintf_s(raw, "%d", v < 0 ? -v : v);
    size_t len = strlen(raw), o = 0;
    if (v < 0 && o + 1 < n) buf[o++] = '-';
    for (size_t i = 0; i < len && o + 2 < n; ++i) {
        buf[o++] = raw[i];
        if ((len - i - 1) % 3 == 0 && i + 1 < len) buf[o++] = ',';
    }
    buf[o] = 0;
}

// Hud_HeatMeter::Update (0x5666A0)
void UpdateHeat(float heat) {
    int level = int(heat);
    float frac = heat - float(level);
    mwfe::SetMaskRotation(hHalf1, 175.0f - 2.0f * fminf(frac, 0.5f) * 175.0f);
    mwfe::SetMaskRotation(hHalf2, 175.0f - 2.0f * (frac > 0.5f ? frac - 0.5f : 0.0f) * 175.0f);
    if (heat < 1.0f) {
        mwfe::Hide(hLabel);
    } else {
        Ensure(hLabel, frac >= 0.5f ? INIT : HEAT_LABEL_NORMAL);
        mwfe::Printf(hLabel, "x%d", level);
        mwfe::Show(hLabel);
    }
    if (heat <= 0.0f) Ensure(hIcon, INIT);
    else if (frac <= 0.75f) Ensure(hIcon, HEAT_ICON_NORMAL);
    else Ensure(hIcon, WARNING);
}

// Hud_Infractions::Update (0x569A50): when every line has gone, the icon leaves too.
void UpdateInfractions() {
    for (Obj* l : iLines) if (l && !mwfe::IsScript(l, HIDE)) return;
    if (mwfe::IsScript(iIcons, APPEAR) || mwfe::IsScript(iIcons, PULSE)) mwfe::SetScript(iIcons, LEAVE);
}

// Hud_SpeedBreakerMeter::Update (0x568460), its non-drag branch: the arc's mask turns 175 x (1 - charge) degrees
// (0x514FB0); the icon group plays 77031C70 while there is charge, INIT when empty, restarted on every change
// (0x514D10 with restart 1). The bar branch (+0x4C 1FDAF669) belongs to the outrun group 82D60021, not shown here.
void UpdateSpeedbreaker(float charge) {
    if (charge == g_sbShown) return;
    g_sbShown = charge;
    if (sbMulti) mwfe::SetMaskRotation(sbMulti, 175.0f + -175.0f * charge);
    if (sbIcon) mwfe::SetScript(sbIcon, charge > 0.0f ? HEAT_ICON_NORMAL : INIT);
    // The bar branch (0x568460 / nfsmw FESpeedBreakerMeter.cpp:44): only while the group plays 5B0D9106, the bar's width
    // is the original x charge from its unchanged left edge; script 026DED57 (ALERT) at <= 0.3, else 620E4851.
    if (sbCentre && sbBar && mwfe::IsScript(sbCentre, SB_BAR_MODE)) {
        float x, y, w, h;
        mwfe::GetPos(sbBar, x, y);
        mwfe::GetSize(sbBar, w, h);
        const float width = g_sbBarW0 * charge;
        mwfe::SetSize(sbBar, width, h);
        mwfe::SetPos(sbBar, g_sbBarLeft + width * 0.5f, y);
        Ensure(sbBar, charge <= 0.3f ? ALERT : SB_BAR_FULL);
    }
}

// MW FEngHud::FadeAll: Speedbreaker on -> FadeAll(false) (FADE_OUT + ACTIVATE), off -> FadeAll(true) (FADE_IN +
// DEACTIVATE). The PC caller of FadeAll for the Speedbreaker is not located (it is reached only through the vtable);
// the trigger is the user's MW screenshot (2026-11-08).
void UpdateSpeedbreakerFade(bool on, float dt) {
    g_sbFadeT += dt;
    if (on == g_sbFaded) return;
    g_sbFaded = on;
    g_sbFadeT = 0;
    mwfe::Send(g_hud, on ? FADE_OUT : FADE_IN);
    mwfe::Send(g_hud, on ? ACTIVATE : DEACTIVATE);
    g_sbShown = -1.0f;   // the bar branch runs on the next update
    Log("NF14 HUD: Speedbreaker %s, FadeAll(%s): MW HUD %s, centred meter %s", on ? "on" : "off", on ? "false" : "true",
        on ? "fading out" : "fading in", on ? "in" : "out");
}

// Hud_GenericMessage::Update (0x567F80): the message is hidden once its animation has played.
void UpdateMessage() {
    // NF25: without MW's animation the message stays for the time it takes (g_msgSeconds)
    if (!g_messageOn || (g_noArt ? g_clock - g_msgAt < g_msgSeconds : !mwfe::ScriptDone(mText))) return;
    Ensure(mText, HIDE);
    Ensure(mIcon, HIDE);
    g_messageOn = false;
}

// B104 ICostToState::SetCostToState (0x566980): ignored outside a pursuit; a higher cost is kept and shown for 0x78
// updates; 0 clears it; a lower non-zero cost changes nothing.
void SetCostToState(int cts) {
    if (!g_ctsInPursuit) return;
    if (cts > g_cts) { g_cts = cts; g_ctsFrames = 0x78; return; }
    if (cts == 0) g_cts = 0;
}

// B104: MW's LocalPlayer HUD update 0x6F13F0 feeds the widget (0x6F205D..0x6F20CA), then FEngHud::Update runs
// CostToState::Update (0x5668F0): while frames are left, one is used, the title gets language hash 3DD874C5, the value
// is printed with "%$d" (0x89C2D0) and CTS_GROUP plays APPEAR once; when they run out it plays LEAVE once. Both run in
// MW's HUD task at 60 updates a second (simtick.h), so the 0x78 updates are 2 s.
// U2 adaptations: "not bailed" = the mod's pursuit or cooldown (the mod has no bailed state); the pursuit record's id
// (+8 of interface 0x4028F0) = the mod's pursuit serial. MW creates the widget only with hud feature 0x1000
// (FEPkg_Hud.cpp:982: the player's ScoreOn option, default true, in a career race context); U2 career free roam is the
// mod's only context, so it is always on.
void UpdateCostToState(const State& s) {
    static SimTick s_ctsTick;
    if (!s_ctsTick.Step(60.0)) return;
    g_ctsInPursuit = s.ctsPursuit;   // vt+8 SetInPursuit (0x59D1D0)
    if (s.ctsPursuit) {
        if (s.ctsPursuitId != g_ctsLastPursuit) { SetCostToState(0); g_ctsLastPursuit = s.ctsPursuitId; }
        SetCostToState(s.costToState);
    }
    if (!ctsData && !g_noArt) return;
    if (g_ctsFrames >= 1) {
        --g_ctsFrames;
        mwfe::Printf(ctsTitle, "%s", mwfe::Str(0x3DD874C5, "COST TO STATE:"));
        char buf[32];
        FormatThousands(buf, sizeof(buf), g_cts);
        mwfe::Printf(ctsData, "%s", buf);
        if (!g_ctsOn) {
            g_ctsOn = true;
            g_ctsChangeAt = g_clock;
            mwfe::SetScript(ctsGroup, APPEAR);
            Log("B104 cost to state: '%s' %d (CTS_GROUP APPEAR)", mwfe::Str(0x3DD874C5, "COST TO STATE:"), g_cts);
            static int shots = 0;
            if (shots < 6 && strstr(GetCommandLineA(), "-bgtest") && strstr(GetCommandLineA(), "-shots")) {
                sprintf_s(g_ctsShotPath, "scripts\\shot_cts_%02d.bmp", shots++);
                g_ctsShotAt = g_clock + 0.6;
            }
        }
    } else if (g_ctsOn) {
        g_ctsOn = false;
        g_ctsChangeAt = g_clock;
        mwfe::SetScript(ctsGroup, LEAVE);
    }
}

// NF9: MW's rear-view mirror in U2's. Both games draw the mirror the same way: the RVM view renders into a 256x256
// target, then the "RVM" texture (frame) and "RVM_MASK" (alpha, colour write 8) are drawn into it (U2 0x5CAF3D..0x5CAFAF,
// MW 0x6DEA48.., same blend arguments 6,5 and 2,1), and the target is put on screen as a quad in 640x480 HUD space
// (U2 0x5CBF40: x 200..440, y 15..95; MW 0x6E6E40: x 190..450, y 19..89). The port hands U2's two draws MW's own
// textures (GLOBAL\InGameA.bun: RVM 32x32 fully clear, so no U2 frame; RVM_MASK 256x64, MW's curved mirror) by
// pointing the loads at 0x5CAF60 / 0x5CAF95 (U2's texture refs [[0x8707E8]] / [[0x8707EC]], D3D texture at +0x18) at
// the mod's own refs, and gives the quad MW's corners. The widescreen fix moves U2's quad x by half the extra width
// (16:9: +106.7, x 306.7..546.7; HUD space height-scaled, as the mod draws MW's HUD), so MW's x keep that offset and stay
// under MW's frame (Mirror_Backing_Radar, drawn by the radar below).
namespace {
int g_rvmTex = 0, g_rvmMaskTex = 0;
void* g_rvmInfo[8] = {};   void* g_rvmRef = g_rvmInfo;   void* g_rvmVar = nullptr;
void* g_maskInfo[8] = {};  void* g_maskRef = g_maskInfo; void* g_maskVar = nullptr;
bool g_rvmPatched = false;
constexpr DWORD kQuadX[] = {0x5CC0F9, 0x5CC129, 0x5CC109, 0x5CC119};   // right, right, left, left
constexpr DWORD kQuadY[] = {0x5CC101, 0x5CC111, 0x5CC121, 0x5CC131};   // top, top, bottom, bottom

template <class T> T ReadAt(DWORD a) { return *reinterpret_cast<const T*>(a); }

void PatchMirror() {
    static bool tried = false;
    if (tried) return;
    tried = true;
    const BYTE* a = reinterpret_cast<const BYTE*>(0x5CAF60);
    const BYTE* b = reinterpret_cast<const BYTE*>(0x5CAF95);
    const bool okLoads = a[0] == 0x8B && a[1] == 0x15 && ReadAt<DWORD>(0x5CAF62) == 0x8707E8 && b[0] == 0xA1 &&
                         ReadAt<DWORD>(0x5CAF96) == 0x8707EC;
    // U2's corners (x 200..440 plus the widescreen fix's offset, y 15..95)
    const float r = ReadAt<float>(kQuadX[0]), l = ReadAt<float>(kQuadX[2]);
    const bool okQuad = r == ReadAt<float>(kQuadX[1]) && l == ReadAt<float>(kQuadX[3]) && fabsf(r - l - 240.0f) < 0.01f &&
                        ReadAt<float>(kQuadY[0]) == 15.0f && ReadAt<float>(kQuadY[1]) == 15.0f &&
                        ReadAt<float>(kQuadY[2]) == 95.0f && ReadAt<float>(kQuadY[3]) == 95.0f;
    const float off = (r + l) * 0.5f - 320.0f;
    if (!okLoads || !okQuad || !g_rvmTex || !g_rvmMaskTex) {
        Log("NF9 mirror: not patched (loads %d, quad %d: x %.1f %.1f %.1f %.1f y %.1f %.1f %.1f %.1f, MW textures %d %d)", okLoads,
            okQuad, ReadAt<float>(kQuadX[0]), ReadAt<float>(kQuadX[1]), ReadAt<float>(kQuadX[2]), ReadAt<float>(kQuadX[3]),
            ReadAt<float>(kQuadY[0]), ReadAt<float>(kQuadY[1]), ReadAt<float>(kQuadY[2]), ReadAt<float>(kQuadY[3]), g_rvmTex, g_rvmMaskTex);
        return;
    }
    g_rvmVar = ReadAt<void*>(0x8707E8);
    g_maskVar = ReadAt<void*>(0x8707EC);
    DWORD old;
    VirtualProtect(reinterpret_cast<void*>(0x5CAF60), 0x40, PAGE_EXECUTE_READWRITE, &old);
    *reinterpret_cast<void***>(0x5CAF62) = &g_rvmVar;
    *reinterpret_cast<void***>(0x5CAF96) = &g_maskVar;
    VirtualProtect(reinterpret_cast<void*>(0x5CAF60), 0x40, old, &old);
    FlushInstructionCache(GetCurrentProcess(), reinterpret_cast<void*>(0x5CAF60), 0x40);
    VirtualProtect(reinterpret_cast<void*>(0x5CC0F0), 0x48, PAGE_EXECUTE_READWRITE, &old);
    for (int i = 0; i < 2; ++i) *reinterpret_cast<float*>(kQuadX[i]) = 450.0f + off;   // MW 0x43E10000
    for (int i = 2; i < 4; ++i) *reinterpret_cast<float*>(kQuadX[i]) = 190.0f + off;   // MW 0x433E0000
    for (int i = 0; i < 2; ++i) *reinterpret_cast<float*>(kQuadY[i]) = 19.0f;          // MW 0x41980000
    for (int i = 2; i < 4; ++i) *reinterpret_cast<float*>(kQuadY[i]) = 89.0f;          // MW 0x42B20000
    VirtualProtect(reinterpret_cast<void*>(0x5CC0F0), 0x48, old, &old);
    g_rvmPatched = true;
    Log("NF9 mirror: U2's RVM / RVM_MASK draws take MW's textures, mirror quad x %.1f..%.1f y 19..89 (MW 190..450, offset %.1f)",
        190.0f + off, 450.0f + off, off);
}

// Every frame: the refs follow the MW textures once they exist on the device (U2's own until then).
void UpdateMirror() {
    PatchMirror();
    if (!g_rvmPatched) return;
    IDirect3DTexture9* rvm = overlay::GameTexture(g_rvmTex);
    IDirect3DTexture9* mask = overlay::GameTexture(g_rvmMaskTex);
    g_rvmInfo[6] = rvm;
    g_maskInfo[6] = mask;
    g_rvmVar = rvm ? static_cast<void*>(&g_rvmRef) : ReadAt<void*>(0x8707E8);
    g_maskVar = mask ? static_cast<void*>(&g_maskRef) : ReadAt<void*>(0x8707EC);
}
}  // namespace

// U2's mirror is on screen this frame: the condition of its quad draw in 0x5CBF40 ([0x7FEE40] set, view 3 = the RVM
// view, 0x48B1E0(3) +8, active). U2's stand-in for MW's eGetCurrentViewMode() == EVIEWMODE_ONE_RVM && RearviewOn.
bool MirrorShown() {
    return ReadAt<int>(0x7FEE40) != 0 && ReadAt<char>(0x832DE0 + 3 * 0x70 + 8) != 0;
}

// Hud_RadarDetector::Update (0x566170; nfsmw FeRadarDetector.cpp RadarDetector::Update). NF9: with the mirror up
// (0x982B3C == 2 = EVIEWMODE_ONE_RVM, option +0x39 = RearviewOn; U2: MirrorShown) MW hides the backing 839E7D77, shows
// the mirror's frame 9EE06631 (Mirror_Backing_Radar, the radar strip under the mirror) and puts the detector group in
// it (INIT while there is no pursuit or it is searching, else HIDE); otherwise the frame hides and the backing and
// group show while there is no pursuit or it is searching. Pings faster the nearer the unit is.
// MW's Snd0 ping (0x566170 ->0x65FAF0) uses the mapped native FX_Radar sample.
void UpdateRadar(const State& s) {
    const bool on = s.radarOn, search = s.radarSearch;
    const bool mirror = MirrorShown();
    if (mirror) {
        Ensure(rBack, HIDE);
        Ensure(rGroup, !on || search ? INIT : HIDE);
        Ensure(rAlt, APPEAR);
    } else {
        Ensure(rAlt, HIDE);
        if (!on || search) {
            Ensure(rBack, APPEAR);
            Ensure(rGroup, APPEAR);
        } else {
            if (mwfe::IsScript(rBack, INIT)) mwfe::SetScript(rBack, HIDE);
            else if (!mwfe::IsScript(rBack, LEAVE) && !mwfe::IsScript(rBack, HIDE)) mwfe::SetScript(rBack, LEAVE);
            if (mwfe::IsScript(rGroup, INIT)) mwfe::SetScript(rGroup, HIDE);
            else if (!mwfe::IsScript(rGroup, LEAVE) && !mwfe::IsScript(rBack, HIDE)) mwfe::SetScript(rGroup, LEAVE);
        }
    }
    if (s.radarDist <= 0.0f || (on && !search)) {
        g_rLast = 0;
        mwfe::SetMaskBR(rWaveL, 0.0f, 1.0f);
        mwfe::SetMaskBR(rWaveR, 0.0f, 1.0f);
        Ensure(rArrow, HIDE);
        Ensure(rIcon, INIT);
        return;
    }
    const float d = s.radarDist > 0.1f ? s.radarDist : 0.1f;   // 0x8F3AA8
    if (g_rLast == 0) g_rLast = g_clock;
    // 0x89F24C, per update: MW's HUD task (LocalPlayer, 60 a second; simtick.h), the mod's update runs every frame
    static SimTick s_hudTick;
    if (s_hudTick.Step(60.0)) g_rWave += 0.1f;
    if (g_rWave > 1.0f) g_rWave = 1.0f;
    if (d * 1.5f < float(g_clock - g_rLast)) {                  // 0x89F250
        g_rLast = g_clock;
        g_rWave = 0.3f;
        radaraudio::Ping();
    }
    mwfe::SetMaskBR(rWaveL, g_rWave, 1.0f);
    mwfe::SetMaskBR(rWaveR, g_rWave, 1.0f);
    mwfe::SetRotationZ(rArrow, s.radarAngle * 57.2957764f);   // 0x890974
    const uint32_t script = s.radarType == 2 ? 0xFA44E387 : INIT;
    for (Obj* o : {rArrow, rIcon, rWaveL, rWaveR}) Ensure(o, script);
}

// Hud_PursuitBoard::Update (0x57AEE0)
void UpdateBoard(const State& s) {
    if (!s.pursuit) {
        if (mwfe::IsScript(bTop, APPEAR)) mwfe::SetScript(bTop, LEAVE);
        if (!mwfe::IsScript(bBar, LEAVE) && !mwfe::IsScript(bBar, HIDE)) mwfe::SetScript(bBar, LEAVE);
        if (mwfe::IsScript(bCool, APPEAR) || mwfe::IsScript(bCool, BAR_IN)) mwfe::SetScript(bCool, LEAVE);
        if (mwfe::IsScript(bCounts, APPEAR)) mwfe::SetScript(bCounts, LEAVE);
        return;
    }
    Ensure(bTop, APPEAR);
    // The counts group (board +0x78, 0xE0B1430B: engaged / damaged / destroyed icons) is never made to appear by MW's
    // board (0x57AEE0 only plays LEAVE on it outside a pursuit; 0x57B780 / 0x57BAF0 / 0x5A0100.. don't touch it), so
    // it stays out (live54, user: the icons "shouldn't be there in the first place"; HIDING overlapped them).
    char buf[32];
    FormatTime(buf, sizeof(buf), s.pursuitTime);
    mwfe::Printf(tTime, "%s", buf);
    FormatThousands(buf, sizeof(buf), s.bounty);
    mwfe::Printf(tBounty, "%s", buf);
    Ensure(bBounty, APPEAR);
    float v = s.meter;
    if (v <= -1.0f) {   // cooldown: the busted/evade bar hands over to the cooldown bar
        if (!mwfe::IsScript(bCool, BAR_IN)) {
            mwfe::SetScript(bBar, BAR_OUT);
            mwfe::SetScript(bCool, BAR_IN);
        }
        // B49 user correction: elapsed progress grows rightwards from the original left edge.
        float filled = s.cooldownTotal > 0 ? s.cooldownElapsed / s.cooldownTotal : 0.0f;
        SetBarWidth(5, fminf(1.0f, fmaxf(0.0f, filled)) * w0[5], true);
        static float lastProbe = -1;
        if (strstr(GetCommandLineA(), "-dbsearchtest") && fabsf(filled - lastProbe) > 0.01f) {
            float x, y, w, h; mwfe::GetPos(BarAt(5), x, y); mwfe::GetSize(BarAt(5), w, h);
            Log("B49 rendered bar: fraction=%.3f width=%.3f full=%.3f left=%.3f expected-left=%.3f", filled, w, w0[5], x - w * 0.5f, g_leftEdge[5]);
            lastProbe = filled;
        }
        // MW 0x57AEE0 (cooldown branch): the HIDING group (board +0xBC, 0x5C2A4F20) appears while board +0x3C > 0
        // (IsPartiallyHidden's amount) and leaves once it is 0 (user, live50: "missing the HIDING indicator")
        if (s.howHidden > 0.0f) { if (!mwfe::IsScript(hideGrp, APPEAR)) mwfe::SetScript(hideGrp, APPEAR); }
        else if (mwfe::IsScript(hideGrp, APPEAR)) mwfe::SetScript(hideGrp, LEAVE);
        return;
    }
    if (!mwfe::IsScript(bCool, BAR_IN)) {
        if (mwfe::IsScript(bBar, HIDE) || mwfe::IsScript(bBar, LEAVE)) mwfe::SetScript(bBar, APPEAR);
    } else {
        mwfe::SetScript(bCool, BAR_OUT);
        mwfe::SetScript(bBar, BAR_IN);
    }
    if (mwfe::IsScript(hideGrp, APPEAR)) mwfe::SetScript(hideGrp, LEAVE);
    mwfe::Printf(tEngaged, "%d", s.copsEngaged);
    mwfe::Printf(tDestroyed, "%d", s.copsDestroyed);
    mwfe::Printf(tDamaged, "%d", s.copsDamaged);
    if (s.backupLeft <= 0.0f) {
        Ensure(backupGrp, LEAVE);
        if (mwfe::IsScript(bBackup, APPEAR)) mwfe::SetScript(bBackup, LEAVE);
    } else {
        Ensure(bBackup, APPEAR);   // the "BACKUP:" label (shown by MW when the call goes out)
        Ensure(backupGrp, s.backupLeft <= 10.0f ? ALERT : APPEAR);
        FormatTime(buf, sizeof(buf), s.backupLeft);
        mwfe::Printf(tBackup, "%s", buf);
    }
    // busted side (left, anchored at its right edge)
    float f = v > 0.5f ? (v - 0.5f) * 2.0f : 0.0f;
    SetBarWidth(0, f * w0[0], false);
    Ensure(barA0, v <= 0.5f ? INIT : ALERT);
    f = 1.0f;   // MW uses 0.9 here, which leaves a gap before the red segment; full, like the evade side
    if (v <= 0.5f) f = v > 0.1f ? 2.0f * v - 0.1f : 0.0f;
    SetBarWidth(1, f * w0[1], false);
    Ensure(pulseA8, (v >= 0.1f || v <= -0.1f) ? SHOW : PULSE);
    // evade side (right, anchored at its left edge)
    f = 1.0f;
    if (v >= -0.5f) f = v < -0.1f ? v * -2.0f - 0.1f : 0.0f;
    SetBarWidth(3, f * w0[3], true);
    f = v < -0.5f ? (v + 0.5f) * -2.0f : 0.0f;
    SetBarWidth(4, f * w0[4], true);
    Ensure(barB0, v >= -0.5f ? INIT : ALERT);
}

}  // namespace
bool MirrorOnScreen() { return MirrorShown(); }
void OnScreenEvent(int pkg, uint32_t msg, uint32_t target);   // the screens' events for the game (defined with the results pages)

bool Init(const char* mwDir) {
    if (g_ready) return true;
    g_hud = mwfe::Load(mwDir, "HUD_SingleRace.fng");
    if (g_hud < 0) return false;
    auto Find = [](uint32_t h) { return mwfe::Find(g_hud, h); };
    hRoot = Find(0xC46A80A9); hMasks = Find(0xB0F63386); hLabel = Find(0x7F91DA62); hIcon = Find(0x6F85ED55);
    hHalf1 = Find(0x862824C9); hHalf2 = Find(0x4B2CBE1B);
    bTop = Find(0xDE89E070); bBar = Find(0x7B422BA3); bCounts = Find(0xE0B1430B); bBounty = Find(0x8674E6D4);
    bCool = Find(0x84A226EC); bBackup = Find(0x6A144066);
    tTime = Find(0xFC39CB0A); tBackup = Find(0xBEE44775); tEngaged = Find(0x814918CA); tDestroyed = Find(0xA16F9F1E);
    tDamaged = Find(0x5FA70D4C); tBounty = Find(0x875E92EB);
    barA0 = Find(0xE0E0169B); barA4 = Find(0x8EEEBD33); pulseA8 = Find(0x47A4E2A9); barAC = Find(0x8E3653A6);
    barB0 = Find(0x30F39A6F); barCool = Find(0xCF817638); backupGrp = Find(0x8C20A763); hideGrp = Find(0x5C2A4F20);
    Obj* bars[6] = {barA0, barA4, pulseA8, barAC, barB0, barCool};
    for (int i = 0; i < 6; ++i) {
        float h, x, y;
        mwfe::GetSize(bars[i], w0[i], h);
        mwfe::GetPos(bars[i], x, y);
        g_leftEdge[i] = x - w0[i] * 0.5f;
        g_rightEdge[i] = x + w0[i] * 0.5f;
    }
    iHeader = Find(mwfe::Hash("INFRACTIONS_HEADER_GROUP"));
    iShieldFx = Find(0x3345911D);
    iIcons = Find(mwfe::Hash("GENERIC_ICONS"));
    iTotal = Find(mwfe::Hash("TOTAL_INFRACTIONS_TEXT"));
    for (int i = 0; i < 4; ++i) {
        char n[32];
        sprintf_s(n, "INFRACTION_GROUP_%d", i + 1);
        iLines[i] = Find(mwfe::Hash(n));
    }
    rGroup = Find(0x062743F5); rWaveL = Find(0x69AA01E7); rWaveR = Find(0x9F59065A); rBack = Find(0x839E7D77);
    rAlt = Find(0x9EE06631); rArrow = Find(mwfe::Hash("RADAR_DIRECTIONARROW")); rIcon = Find(mwfe::Hash("RADAR_ICON"));
    sbMulti = Find(mwfe::Hash("SPEEDBREAKER_METER_MULTI_IMAGE")); sbIcon = Find(mwfe::Hash("SPEEDBREAKER_METER_ICON_GROUP"));
    sbGroup = Find(mwfe::Hash("SPEEDBREAKER_METER_GROUP"));
    sbCentre = Find(0x82D60021); sbBar = Find(0x1FDAF669);
    if (sbBar) {
        float x, y, h;
        mwfe::GetSize(sbBar, g_sbBarW0, h);
        mwfe::GetPos(sbBar, x, y);
        g_sbBarLeft = x - g_sbBarW0 * 0.5f;
    }
    mRoot = Find(0xE0BA07EC); mText = Find(0x32A7A521); mIcon = Find(0x6DD754EC); mGlow = Find(0xCAEC9D04);
    // B104 CostToState ctor: RegisterGroup(CTS_GROUP), CTS_GROUP plays HIDE, the two strings found
    ctsGroup = Find(mwfe::Hash("CTS_GROUP")); ctsData = Find(0x3FF5F33C); ctsTitle = Find(0x64247241);
    mwfe::SetScript(ctsGroup, HIDE);
    mwfe::LoadStrings(mwDir, "English");
    mwfe::LoadTexture(mwDir, "MINIMAP_ICON_COPCAR");   // MW's minimap cop arrow
    mwfe::LoadTextureUpscaled(mwDir, "Persuit_Icon", 8);   // NF21: MW's Speedbreaker watch, upscaled for the custom HUD
    mwfe::LoadTexture(mwDir, "MINIMAP_ICON_ROADBLOCK");   // NF6: MW's roadblock icon (0x51F940, type 0x20)
    mwfe::LoadTexture(mwDir, "MINIMAP_ICON_PURSUIT_BREAKER");   // NF11: MW's breaker icon (GIcon type 12, InGameB.bun)
    mwfe::LoadTexture(mwDir, "MINIMAP_ICON_HIDING_SPOT");   // NF13: MW's hiding spot icon (GIcon type 11, InGameB.bun)
    for (const char* t : {"FX_WORLD_PURSUITBREAKER", "FX_HIDE_CAR_ICON", "FX_MARKER_BG", "OBJ_CHECKPOINT_SCROLL",   // GIcon effects
                          "FX_SMK03_BLEND", "FX_DEBRIS01_BLEND_ANIM"})   // NF6 tyre burst (fxcar_tireblow, mwfx.cpp)
        mwfe::LoadTexture(mwDir, t);
    g_bustPkg = mwfe::Load(mwDir, "BUSTED_OVERLAY.fng");
    g_resPkg = mwfe::Load(mwDir, "PostRace_Pursuit.fng");
    g_rewardPkg = mwfe::Load(mwDir, "PostRace_MilestoneRewards.fng");
    mwfe::SetEventSink(OnScreenEvent);
    g_ticketPkg = mwfe::Load(mwDir, "Infractions.fng");
    for (int pk : {g_bustPkg, g_resPkg, g_rewardPkg, g_ticketPkg}) mwfe::SetActive(pk, false);   // until shown
    // NF23: MW's customize heat meter (DrawShopHeat); its "HEAT_X%.0f" textures (MW swaps them at runtime)
    g_shopPkg = mwfe::Load(mwDir, "CustomizeParts.fng");
    if (g_shopPkg >= 0) {
        mwfe::SetActive(g_shopPkg, false);   // runs only while U2's shop screen is up
        for (int i = 1; i <= 5; ++i) {
            char t[16];
            sprintf_s(t, "HEAT_X%d", i);
            mwfe::LoadTexture(mwDir, t);
        }
    }
    mwfe::LoadTexture(mwDir, "BUSTED_ENG");   // the ticket's stamp, which MW swaps in at runtime (GLOBAL\DYNTEX.BIN)
    g_rvmTex = mwfe::LoadTexture(mwDir, "RVM");            // NF9 MW mirror (GLOBAL\InGameA.bun)
    g_rvmMaskTex = mwfe::LoadTexture(mwDir, "RVM_MASK");
    int missing = 0;
    for (Obj* o : {iHeader, iShieldFx, iIcons, iTotal, iLines[0], iLines[1], iLines[2], iLines[3], mRoot, mText, mIcon}) if (!o) ++missing;
    for (Obj* o : {rGroup, rWaveL, rWaveR, rArrow, rIcon, rBack, rAlt}) if (!o) ++missing;
    for (Obj* o : {sbMulti, sbIcon, sbGroup, sbCentre, sbBar}) if (!o) ++missing;
    for (Obj* o : {ctsGroup, ctsData, ctsTitle}) if (!o) ++missing;
    for (Obj* o : {hRoot, hMasks, hLabel, hIcon, hHalf1, hHalf2, bTop, bBar, bCounts, bBounty, bCool, bBackup, tTime, tBackup,
                   tEngaged, tDestroyed, tDamaged, tBounty, barA0, barA4, pulseA8, barAC, barB0, barCool, backupGrp, hideGrp})
        if (!o) ++missing;
    if (missing) Log("mw hud: %d widget objects not found", missing);
    // Research aid (hidden runs): -fngprobe <package> logs every object of an MW screen (hash, colour, size), e.g. to
    // read an icon's colour from WorldMapMain.fng. Not used in play.
    if (const char* arg = strstr(GetCommandLineA(), "-fngprobe ")) {
        char pkg[64] = {};
        sscanf_s(arg + 10, "%63s", pkg, unsigned(sizeof(pkg)));
        const int id = mwfe::Load(mwDir, pkg);
        Log("fng probe: %s -> package %d", pkg, id);
        for (const char* n : {"PURSUIT_BREAKER_0", "MMICON_ROADBLOCK_0", "MMICON_ROADBLOCK", "MMICON_COPCAR_0", "MMICON_COPCAR",
                              "HIDING_SPOT_0", "SAFEHOUSEINDICATOR_0"}) {
            char buf[200];
            mwfe::Describe(mwfe::Find(id, mwfe::Hash(n)), buf, sizeof(buf));
            Log("fng probe: %s = %s", n, buf);
        }
    }
    g_ready = true;
    return true;
}

// NF23 (user live81 2026-12-15, "The heat reduction does not display in the garage like in MW"): MW's
// CustomizeMeter::Draw (nfsmw CarCustomize.cpp:252, speed.exe 0x7A5AA0) on MW's own meter objects: the heat icon shows
// "HEAT_X%.0f" of the stage holding the preview heat (stage size 1 from MW's Min 1, at most x5), the zoom copy plays
// 0x209C24 when the preview changes, and the ten HEAT_BASE_LED_n cover the preview's stage in tenths: OFF (0xCCFA) at or
// above the current heat, COOL (0x13FF6C) between the preview and the current heat (what the part takes off), ON (0x63C)
// below the preview. MW sets the scripts on each Draw (called when the values change); here when a LED's state changes.
void SyncActive();
void InitWithoutArt(const char* iconPack) {
    if (g_ready) return;
    mwfe::LoadIconPack(iconPack);
    g_ready = g_noArt = true;
    Log("NF25: no Most Wanted screens: the mod's own HUD, results and ticket pages are used");
}
bool HasArt() { return g_ready && !g_noArt; }
bool ShopHeatReady() { return g_noArt || g_ready && g_shopPkg >= 0 && mwfe::Find(g_shopPkg, 0xF2492598); }
void DrawShopHeat(float current, float preview, float pivotX, float pivotY, float x, float y, float scale, float dt) {
    if (!ShopHeatReady()) return;
    static Obj *group = nullptr, *multiplier = nullptr, *zoom = nullptr, *leds[10] = {};
    static float previousPreview = -1.0f;
    if (!group && !g_noArt) {
        group = mwfe::Find(g_shopPkg, 0xF2492598);
        multiplier = mwfe::Find(g_shopPkg, 0x5FFEE1D8);   // FEObj_HeatX
        zoom = mwfe::Find(g_shopPkg, 0xE637955C);         // FEObj_HeatXZOOM
        int found = 0;
        for (int i = 0; i < 10; ++i) {
            char n[32];
            sprintf_s(n, "HEAT_BASE_LED_%d", i + 1);
            leds[i] = mwfe::Find(g_shopPkg, mwfe::Hash(n));
            found += leds[i] != nullptr;
        }
        Log("NF23 shop heat meter: MW CustomizeParts.fng group %p, HEAT_X %p / zoom %p, %d of 10 LEDs", static_cast<void*>(group),
            static_cast<void*>(multiplier), static_cast<void*>(zoom), found);
    }
    current = fminf(fmaxf(current, 1.0f), 5.0f);   // MW: SetCurrent / SetPreview clamp to [Min, Max]
    preview = fminf(fmaxf(preview, 1.0f), 5.0f);
    float stageBottom = 1.0f, stage = 1.0f;
    while (preview - stageBottom >= 1.0f) { stage += 1.0f; stageBottom += 1.0f; }
    stage = fminf(stage, 5.0f);
    if (g_noArt) {
        int state[10];
        for (int i = 0; i < 10; ++i) {
            const float segment = stageBottom + 0.1f * float(i);
            state[i] = segment + 0.0005f >= current ? 0 : segment + 0.0005f >= preview ? 1 : 2;
        }
        customhud::DrawShopHeat(int(stage), state, x, y);
        return;
    }
    char tex[16];
    sprintf_s(tex, "HEAT_X%.0f", stage);
    mwfe::SetTexture(multiplier, tex);
    mwfe::SetTexture(zoom, tex);
    if (preview != previousPreview && previousPreview >= 0.0f) mwfe::SetScript(zoom, 0x209C24);
    previousPreview = preview;
    for (int i = 0; i < 10; ++i) {
        const float segment = stageBottom + 0.1f * float(i);
        const uint32_t script = segment + 0.0005f >= current ? 0xCCFAu : segment + 0.0005f >= preview ? 0x13FF6Cu : 0x63Cu;
        if (leds[i] && !mwfe::IsScript(leds[i], script)) mwfe::SetScript(leds[i], script);
    }
    // only this screen runs: the in-game ones keep their state while a shop is up
    mwfe::SetActive(g_hud, false);
    for (int pk : {g_bustPkg, g_resPkg, g_rewardPkg, g_ticketPkg}) mwfe::SetActive(pk, false);
    mwfe::SetActive(g_shopPkg, true);
    mwfe::Update(dt);
    mwfe::SetActive(g_shopPkg, false);
    mwfe::SetActive(g_hud, true);
    SyncActive();
    Obj* roots[] = {group};
    mwfe::DrawPlaced(roots, 1, pivotX, pivotY, x, y, scale);
}

bool Ready() { return g_ready; }

// MW Timer::PrintToString (0x6547A0 -> 0x654710 -> 0x6541B0), English layout, no flags: the time in MW ticks
// (1/4000 s, value x 4000 + 0.5) split into h, m, s, hundredths; "h:mm:ss" from an hour, "mm:ss.hh" from a minute,
// "ss.hh" from a second, else "0.hh"; the first number's leading zero is a space.
void MwTime(char* out, size_t n, float seconds) {
    const int ticks = int(seconds * 4000.0f + 0.5f);
    int h = 0, m = 0, sec = 0, hh = 0;
    if (ticks != 0 && ticks != 0x7FFFFFFF) {
        const int t = ticks < 0 ? -ticks : ticks, whole = t / 4000;
        h = whole / 3600; m = whole % 3600 / 60; sec = whole % 60; hh = t % 4000 * 1000 / 4000 / 10;
    }
    auto lead = [](int v) { return v < 10 ? ' ' : char('0' + v / 10 % 10); };
    if (h) sprintf_s(out, n, "%c%d:%02d:%02d", lead(h), h % 10, m, sec);
    else if (m) sprintf_s(out, n, "%c%d:%02d.%02d", lead(m), m % 10, sec, hh);
    else if (sec) sprintf_s(out, n, "%c%d.%02d", lead(sec), sec % 10, hh);
    else sprintf_s(out, n, "0.%02d", hh);
}

// PostRace_Pursuit (MW screen 0x5A9430): 9 row slots LINE%d_GROUP / COLUMN1_DATA%d (label) / COLUMN2_DATA%d (value) /
// CHECK%d / EMPTY%d, the header 2D691760 and the tab button C6BE1C1F. A row item (MW 0x58E210) is a type, a label
// string, a value and a mark state.
struct StatRow { int type; uint32_t label; const char* fallback; float value; int state; };

// MW 0x5A1C90: prints one item into slot i (0-based). Type 0 = "%$d" of the value, 1 = Timer string, 5 = no value;
// state 1 plays 001CA7C0 on CHECK, 2 plays 00163C76 on CHECK, else type 5 plays 001CA7C0 on EMPTY.
void PrintRow(int i, const StatRow* r) {
    auto F = [](const char* fmt, int k) { char n[32]; sprintf_s(n, fmt, k); return mwfe::Find(g_resPkg, mwfe::Hash(n)); };
    Obj *line = F("LINE%d_GROUP", i + 1), *label = F("COLUMN1_DATA%d", i + 1), *value = F("COLUMN2_DATA%d", i + 1);
    Obj *check = F("CHECK%d", i + 1), *empty = F("EMPTY%d", i + 1);
    if (!r) { mwfe::SetScript(line, HIDE); return; }   // a slot past the end of the list stays hidden
    mwfe::SetScript(check, HIDE);
    mwfe::SetScript(empty, HIDE);
    mwfe::SetScript(line, INIT);
    mwfe::SetScript(label, INIT);
    mwfe::Printf(label, "%s", mwfe::Str(r->label, r->fallback));
    char v[32];
    if (r->type == 5) {
        mwfe::SetScript(value, HIDE);
        if (r->state == 1) mwfe::SetScript(check, 0x001CA7C0);
        else if (r->state == 2) mwfe::SetScript(check, 0x00163C76);
        else mwfe::SetScript(empty, 0x001CA7C0);
        return;
    }
    if (r->type == 1) MwTime(v, sizeof(v), r->value);
    else FormatThousands(v, sizeof(v), int(r->value));
    mwfe::Printf(value, "%s", v);
    mwfe::SetScript(value, INIT);
    if (r->state == 1) mwfe::SetScript(check, 0x001CA7C0);
    else if (r->state == 2) mwfe::SetScript(check, 0x00163C76);
}

// MW SetupPage (0x5A7910): page 0 "PURSUIT" with the stats (0x5A2610), page 1 "INFRACTIONS" with the eight
// infractions marked from the pursuit's infraction bits (0x5A2050, test 0x5DE350). The tab button names the next page.
// U2 adaptation: MW's page 2 lists the career's Blacklist pursuit milestones (0x5A2390), which U2 doesn't have, so the
// pages cycle as in MW's game mode 3 ([0x925E90] == 3, PAD_BUTTON4 handler 0x5A7AE0): PURSUIT <-> INFRACTIONS, the
// infractions page's button reading "Pursuit" (7448870B).
// "Spike Strips Dodged": the spike belts of the roadblocks dodged (NF6, IPursuit NotifySpikeStripsDodged).
std::vector<StatRow> ResultRows() {
    int unserved = 0;
    for (unsigned b = g_res.infractionBits; b; b >>= 1) unserved += b & 1;   // MW 0x5DE330
    const std::vector<StatRow> pursuit = {
        {1, 0x4D64888D, "Pursuit Duration", g_res.length, 0},
        {0, 0xA999F6E2, "Damaged Police Vehicles", float(g_res.copsDamaged), 0},
        {0, 0x23F6E732, "Immobilized Police Vehicles", float(g_res.copsDestroyed), 0},
        {0, 0x0291C816, "Spike Strips Dodged", float(g_res.spikesDodged), 0},
        {0, 0x29DABA15, "Roadblocks Dodged", float(g_res.roadblocks), 0},
        {0, 0xD9BB7D2D, "Cost to State", float(g_res.costToState), 0},
        {0, 0xB7DFFF96, "Unserved Infractions", float(unserved), 0},
    };
    const unsigned bits = g_res.infractionBits;
    const std::vector<StatRow> infractions = {
        {5, 0x4B0FF103, "Speeding", 0, (bits & INF_SPEEDING) != 0},
        {5, 0x8EC1A6EC, "Excessive Speeding", 0, (bits & INF_EXCESSIVE_SPEEDING) != 0},
        {5, 0x370F331D, "Reckless Driving", 0, (bits & INF_RECKLESS) != 0},
        {5, 0x8462A784, "Ramming a Police Vehicle", 0, (bits & INF_RAMMING) != 0},
        {5, 0xDFF254BA, "Hit & Run", 0, (bits & INF_HIT_AND_RUN) != 0},
        {5, 0x7DBD5B34, "Damage to Property", 0, (bits & INF_DAMAGE) != 0},
        {5, 0x2B1DE2A9, "Resisting Arrest", 0, (bits & INF_RESISTING) != 0},
        {5, 0xB0EF5C12, "Driving off Roadway", 0, (bits & INF_OFF_ROAD) != 0},
    };
    return g_resInfractions ? infractions : pursuit;
}
void FillResults() {
    auto F = [](uint32_t h) { return mwfe::Find(g_resPkg, h); };
    const std::vector<StatRow> rows = ResultRows();
    const int count = int(rows.size());
    for (int i = 0; i < 9; ++i) PrintRow(i, i < count ? &rows[i] : nullptr);
    mwfe::Printf(F(0x2D691760), "%s", g_resInfractions ? mwfe::Str(0xFB415E78, "INFRACTIONS") : mwfe::Str(0xFEA872D4, "PURSUIT"));
    mwfe::Printf(F(0xC6BE1C1F), "%s", g_resInfractions ? mwfe::Str(0x7448870B, "Pursuit") : mwfe::Str(0xAEAEB62F, "Infractions"));
    for (uint32_t h : {0x3FC72F9Du, 0x6BF65436u, 0x05D85A9Fu, 0x6408FBF4u, 0x545570C6u, 0x47FF4E7Cu})   // console tabs, debug text
        mwfe::Hide(F(h));
    mwfe::Show(F(0x3FC72F9D));
}

void StaticResults(const char* reason) {
    rewardaudio::Stop();
    g_rewardsOn = false; g_resInfractions = false;
    mwfe::Restart(g_resPkg); FillResults(); g_resLeft = 1;
    Log("NF15 summary: %s; reward items=%d sum=%d bounty=%d infraction bits=%02X", reason, g_rewardItem + 1, g_rewardSum,
        g_res.bounty, g_res.infractionBits);
}

// PostRace_MilestoneRewards (MW screen 0x58E490, notifications 0x5A7D20). Its "EVENT HANDLER" object opens the screen
// (13C37B: BDFD2DF9 shows the blocks, 35F8620B at 500 ms starts the first item); each item (MW 0x57D750) sets the
// flying icon's texture and POS script (0x56A670 by icon type), the description, "%s: %$0.0f" bounty (29B1B96A; hidden
// when <= 0) and running total (5CCF949A "Total Bounty"), then plays the icon's APPEAR; when APPEAR has played
// (C98356BA) the icon plays its POS script, which lights its slot and, at 360 ms, sends 0D3C3DE7 for the next item.
// MW's items: the pursuit time bounty ([0x91D3F4], icon type 033FA23A, POS0, "Pursuit Duration"), then, when above 0,
// the immobilized-cops bounty ([0x91D3F8], type 4FC942CA, POS00, "Immobilized Police Vehicles: %$d" with [0x91D3E4]),
// then the Blacklist milestones achieved (0x5A28E0), then 0x56A5E0 ends: icon HIDE, texts LEAVE, blocks POS2.
// U2 adaptations: the two bounties are the mod's audited gain ledger summed by kind (time / cops); U2 has no Blacklist
// milestones, so none follow.
void RewardItem(int k) {
    auto F = [](uint32_t h) { return mwfe::Find(g_rewardPkg, h); };
    g_rewardItem = k;
    const int amount = k == 0 ? g_timeBounty : g_copsBounty;
    g_rewardSum += amount;
    char a[40], total[40], desc[96];
    FormatThousands(a, sizeof(a), amount); FormatThousands(total, sizeof(total), g_rewardSum);
    if (k == 0) sprintf_s(desc, "%s", mwfe::Str(0x4D64888D, "Pursuit Duration"));
    else { char c[16]; FormatThousands(c, sizeof(c), g_res.copsDestroyed); sprintf_s(desc, "%s: %s", mwfe::Str(0x23F6E732, "Immobilized Police Vehicles"), c); }
    g_rewardPos = mwfe::Hash(k == 0 ? "POS0" : "POS00");
    mwfe::SetTexture(F(0x14564FB9), k == 0 ? "Milestone_Pursuit_Duration" : "Cops_TakenOut_Icon");   // 0x56DEA0: 8C76CD0F / 0FE608E6
    mwfe::Printf(F(0xE526D0D2), "%s", desc);
    if (amount <= 0) mwfe::Hide(F(0xE1045A4F)); else mwfe::Show(F(0xE1045A4F));
    mwfe::Printf(F(0xE1045A4F), "%s: %s", mwfe::Str(0x29B1B96A, "Bounty"), a);
    mwfe::Printf(F(0x324F7792), "%s: %s", mwfe::Str(0x5CCF949A, "Total Bounty"), total);
    mwfe::SetScript(F(0x14564FB9), APPEAR);
    Log("NF15 reward: item=%d amount=%d running=%d description=%s; MW APPEAR then POS%s", k, amount, g_rewardSum, desc, k ? "00" : "0");
}

void EndRewards() {   // MW 0x56A5E0
    auto F = [](uint32_t h) { return mwfe::Find(g_rewardPkg, h); };
    mwfe::SetScript(F(0x14564FB9), HIDE);
    mwfe::SetScript(F(0xE526D0D2), LEAVE);
    mwfe::SetScript(F(0xE1045A4F), LEAVE);
    mwfe::SetScript(F(0x962B9C62), mwfe::Hash("POS2"));
    mwfe::SetScript(F(0xEC85C7E4), mwfe::Hash("POS2"));
    g_rewardsDone = true;
    Log("NF15 rewards: final screen (items=%d total=%d), waits for Continue", g_rewardItem + 1, g_rewardSum);
}

// The screens' events for the game. FFFFFFFB: the sound handler, MW 0x5724D0's event -> sound index entries these
// screens send (rewards: C989909F in 10, 65A03426 icon 17, 4E7CCC80 to its slot 18, FABBBF40 out 11; results:
// 6BC1CD5D in 10, 8F7385AB per row 110, E3FB93BE out 11), played as MW 0x4AE8F0 routes them (rewardaudio).
// FFFFFFFF: the screen's NotificationMessage (rewards 0x5A7D20).
void OnScreenEvent(int pkg, uint32_t msg, uint32_t target) {
    if (pkg != g_rewardPkg && pkg != g_resPkg) return;
    if (target == 0xFFFFFFFB) {
        static const struct { uint32_t msg; int index; } kSounds[] = {{0xC989909F, 10}, {0x6BC1CD5D, 10}, {0x65A03426, 17},
            {0x4E7CCC80, 18}, {0xFABBBF40, 11}, {0xE3FB93BE, 11}, {0x8F7385AB, 110}};
        int index = -1;
        for (const auto& s : kSounds) if (s.msg == msg) index = s.index;
        Log("NF15 sound event %08X from %s -> index %d", msg, pkg == g_rewardPkg ? "rewards" : "results", index);
        if (index >= 0) rewardaudio::PlayIndex(index);
        return;
    }
    if (pkg != g_rewardPkg || !g_rewardsOn) return;
    if (msg == 0x35F8620B && g_rewardItem < 0) RewardItem(0);                     // 0x5A7D20 -> 0x58E520(0)
    else if (msg == 0x0D3C3DE7 && !g_rewardsDone) {                               // 0x5A7D20
        if (!g_rewardCopsShown) { g_rewardCopsShown = true; if (g_copsBounty > 0) { RewardItem(1); return; } }
        EndRewards();                                                             // 0x5A28E0: no milestones -> 0x56A5E0
    }
}

void BeginResults() {
    long long sum = 0; for (const auto& gain : g_res.gains) sum += gain.amount;
    if (g_rewardPkg < 0 || !mwfe::HasScript(mwfe::Find(g_rewardPkg, 0x14564FB9), APPEAR) ||
        !mwfe::Find(g_rewardPkg, 0xE526D0D2) || !mwfe::Find(g_rewardPkg, 0xE1045A4F) ||
        g_res.gains.empty() || sum != g_res.bounty) {
        if (sum != g_res.bounty) Log("NF15 animation unavailable: ledger sum=%lld outcome=%d (NO FABRICATED GAIN)", sum, g_res.bounty);
        StaticResults("NO REWARDS / ANIMATION UNAVAILABLE"); return;
    }
    g_timeBounty = g_copsBounty = 0;
    for (const auto& gain : g_res.gains) (gain.time ? g_timeBounty : g_copsBounty) += gain.amount;
    g_rewardItem = -1; g_rewardSum = 0; g_rewardCopsShown = g_rewardsDone = false;
    mwfe::Restart(g_rewardPkg); g_rewardsOn = true; g_resLeft = 1;   // INIT; the EVENT HANDLER chains into the opening
    mwfe::Hide(mwfe::Find(g_rewardPkg, 0x6408FFD2)); mwfe::Hide(mwfe::Find(g_rewardPkg, 0x545570C6));   // debug text
}

// Infractions.fng, set up as MW's ticket screen does (speed.exe 0x58CEF0):
//  - the stamp 2347122A shows BUSTED_<language> (0x57D380: BUSTED_ENG for English);
//  - "%$d" (thousands, no currency sign) into this pursuit's fines BD66334A, the unserved fines A4C79522, the total
//    854AF1F4 and the cash 1930B057; "%d" into the counts B967F64D / 5344F2A6 and the impound markers 5B875870 /
//    EA8AECD9 (U2 has none: 0);
//  - no markers: GREY on "Pay with Marker" F9363F30, its icon 6B6973C1 and row 39F11E5C, and the marker button
//    B8A7C6CC disabled, so FEng's focus goes to the cash button B8A7C6CD.
// Texts come from MW's language table by the objects' own string IDs. Opening the screen plays APPEAR; the focused
// button gets FEng's focus message (ABC08912), whose responders highlight it and its label.
void FillTicket() {
    int pk = g_ticketPkg;
    auto F = [pk](uint32_t h) { return mwfe::Find(pk, h); };
    auto Money = [&](uint32_t h, int v) {   // MW "%$d"
        char b[32];
        FormatThousands(b, sizeof(b), v);
        mwfe::Printf(F(h), "%s", b);
    };
    constexpr uint32_t GREY = 0x00163C76, FOCUS = 0xABC08912;
    constexpr int markers = 0;
    mwfe::PlayAll(pk, APPEAR);
    mwfe::SetTexture(F(0x2347122A), "BUSTED_ENG");
    Money(0xBD66334A, g_ticket.cost);
    mwfe::Printf(F(0xB967F64D), "%d", g_ticket.count);
    Money(0xA4C79522, g_ticket.unservedCost);
    mwfe::Printf(F(0x5344F2A6), "%d", g_ticket.unservedCount);
    mwfe::Printf(F(0x5B875870), "%d", markers);
    mwfe::Printf(F(0xEA8AECD9), "%d", markers);
    for (uint32_t h : {0xF9363F30u, 0x6B6973C1u, 0x39F11E5Cu}) mwfe::SetScript(F(h), GREY);
    Money(0x854AF1F4, g_ticket.cost + g_ticket.unservedCost);
    Money(0x1930B057, g_ticket.cash);
    mwfe::Send(pk, FOCUS, F(0xB8A7C6CD));   // the cash button has the focus
}

// NF25: the results and ticket pages without MW's screens (same rows, values and flow; U2 adaptation for missing data).
void DrawOwnPage() {
    std::vector<customhud::PageRow> out;
    char v[32];
    if (g_ticketOn) {
        auto row = [&](const char* label, int value) { FormatThousands(v, sizeof(v), value); out.push_back({label, v}); };
        row("Infractions", g_ticket.count);
        row("Fines", g_ticket.cost);
        row("Unserved infractions", g_ticket.unservedCount);
        row("Unserved fines", g_ticket.unservedCost);
        row("Total", g_ticket.cost + g_ticket.unservedCost);
        row("Your cash", g_ticket.cash);
        customhud::DrawPage("TICKET", true, out, "ENTER: PAY WITH CASH");
        return;
    }
    for (const StatRow& r : ResultRows()) {
        if (r.type == 5) { out.push_back({r.fallback, "", r.state == 1}); continue; }
        if (r.type == 1) MwTime(v, sizeof(v), r.value);
        else FormatThousands(v, sizeof(v), int(r.value));
        out.push_back({r.fallback, v});
    }
    if (!g_resInfractions) { FormatThousands(v, sizeof(v), g_res.bounty); out.push_back({"Bounty", v}); }
    customhud::DrawPage(g_resInfractions ? "INFRACTIONS" : g_res.busted ? "BUSTED" : "ESCAPED", g_res.busted, out,
                        g_resInfractions ? "2: PURSUIT    ENTER: CONTINUE" : "2: INFRACTIONS    ENTER: CONTINUE");
}

// Which MW screen is up (only that one runs its scripts and gets events, as in MW).
void SyncActive() {
    const bool page = g_resLeft > 0 && g_resDelay <= 0;
    mwfe::SetActive(g_bustPkg, g_bustLeft > 0);
    mwfe::SetActive(g_rewardPkg, page && g_rewardsOn);
    mwfe::SetActive(g_resPkg, page && !g_rewardsOn);
    mwfe::SetActive(g_ticketPkg, g_ticketOn);
}

void Draw(const State& s, float dt) {
    if (!g_ready) return;
    UpdateMirror();
    if (g_ticketOn) {
        SyncActive();
        mwfe::Update(dt);
        if (g_noArt) { overlay::Rect(0, 0, overlay::Width(), overlay::Height(), overlay::RGBA(0, 0, 0, 150)); DrawOwnPage(); }
        mwfe::SetU2Colours(s.custom || s.u2Colours);   // the summary pages follow the HUD's colours (user 2026-12-24)
        mwfe::DrawPackage(g_ticketPkg, 0);   // the screen has its own dark backing
        mwfe::SetU2Colours(false);
        return;
    }
    if (g_bustLeft > 0 || g_resLeft > 0 || g_resDelay > 0) {   // end of pursuit screens take over
        SyncActive();
        mwfe::Update(dt);
        if (g_bustLeft > 0) {
            g_bustLeft -= dt;
            if (g_noArt) customhud::DrawBusted();
            mwfe::DrawPackage(g_bustPkg, 0);
        }
        if (g_resDelay > 0) {
            g_resDelay -= dt;
            if (g_resDelay <= 0 && (g_resPkg >= 0 || g_noArt)) { BeginResults(); Log("mw hud: results page shown"); }
        } else if (g_resLeft > 0) {   // stays until Continue
            overlay::Rect(0, 0, overlay::Width(), overlay::Height(), overlay::RGBA(0, 0, 0, 150));   // MW dims the game
            if (g_rewardsOn) {   // MW 0x5A7D20 on C98356BA: the icon's APPEAR has played -> its POS script
                Obj* icon = mwfe::Find(g_rewardPkg, 0x14564FB9);
                if (mwfe::IsScript(icon, APPEAR) && mwfe::ScriptDone(icon)) mwfe::SetScript(icon, g_rewardPos);
            }
            if (g_noArt) DrawOwnPage();
            mwfe::SetU2Colours(s.custom || s.u2Colours);   // as the ticket
            mwfe::DrawPackage(g_rewardsOn ? g_rewardPkg : g_resPkg, 0);
            mwfe::SetU2Colours(false);
        }
        return;
    }
    if (!s.show) return;
    SyncActive();
    mwfe::Update(dt);   // scripts first; the widgets' sizes and positions then have the last word, as in MW
    g_clock += dt;
    // -bgtest -hudtest: fills the four infraction lines 4 s into a pursuit (MW's strings), so -shots catches the full list
    static int hudTest = strstr(GetCommandLineA(), "-bgtest") && strstr(GetCommandLineA(), "-hudtest") ? 0 : 4;
    if (hudTest < 4 && s.pursuitTime > 4.0f + 0.25f * hudTest) {
        const int ids[] = {INF_SPEEDING, INF_RESISTING, INF_HIT_AND_RUN, INF_DAMAGE};
        AddInfraction(ids[hudTest], "Infraction", hudTest + 1);
        Log("hudtest: infraction line %d added", ++hudTest);
        if (hudTest == 4) g_hudShotAt = g_clock + 1.0;   // the full list, scripts\shot_hud.bmp
    }
    if (s.copRadar) UpdateRadar(s);
    UpdateHeat(s.heat);
    UpdateBoard(s);
    UpdateInfractions();
    UpdateMessage();
    UpdateCostToState(s);
    UpdateSpeedbreakerFade(s.speedbreaker >= 0.0f && s.speedbreakerOn, dt);
    if (s.speedbreaker >= 0.0f) UpdateSpeedbreaker(s.speedbreaker);
    // the heat meter hugs the minimap at the left edge (MW and U2 put it in the same place); the board is centred,
    // its timer and bounty sit at the right
    // MW's heat meter rings MW's minimap (its arcs' centre -221.1,139.3 on its 640x480 screen, ring radius ~75); here it is centred
    // on U2's minimap and sized to sit just outside U2's own ring (NF4, user 2026-10-27: as in MW, outside the map's outer
    // ring; measured at 1080p U2's ring band spans 1.01..1.15 x MinimapRadius, the arcs were drawn on it at 1.03..1.10 and
    // covered the blips pinned at the rim: x1.16 put them at 1.20..1.28, where the tip of U2's orange direction arrow, 1.26 x,
    // still reached into them; since B113 1.28..1.37, as the custom HUD's gauge)
    mwfe::SetU2Colours(s.u2Colours && !s.custom);   // GitHub issue 4: the widgets below, not the results / ticket pages
    // NF21 ([HUD] MostWantedLayout = 0): MW's heat meter, board, Cost to State, infractions and message have run above (their
    // state feeds the custom HUD) but are not drawn; the custom HUD (customhud.cpp) draws them instead. The radar
    // detector and the Speedbreaker meters stay MW's.
    if (!s.custom) {
        Obj* heat[] = {hMasks, hRoot};
        float scale = s.minimapR > 0 ? s.minimapR * 1.43f / (75.5f * overlay::Height() / 480.0f) : 1.0f;
        mwfe::DrawPlaced(heat, 2, -221.1f, 139.27f, s.minimapX, s.minimapY, scale);
    }
    if (!s.custom && !s.race) {   // B118: not over U2's position / laps / times board
        Obj* roots[] = {bBar, bCool, bCounts, bTop};
        int anchors[] = {0, 0, 0, 1};
        float down[] = {0, 0, 0, 72.0f};   // the timer/bounty panel goes below U2's Bank box, which holds MW's spot
        mwfe::SetU2Colours(s.u2Colours, true);   // the BUSTED / EVADE bar: amber -> U2's lime, evade green -> blue (user 2026-12-24)
        mwfe::Draw(roots, anchors, down, 1);
        mwfe::SetU2Colours(s.u2Colours);
        mwfe::Draw(roots + 1, anchors + 1, down + 1, 3);
        // B104: MW's Cost to State box in MW's right-hand group (5D0101F1 / 5C7A5C8A: MW 221,38 on the 640x480 screen,
        // right anchor). U2 adaptation: 30 units higher than MW's place, because the mod's Speedbreaker bar (NF14, above
        // U2's N2O arc, where MW has no gauge) covered its value there (hidden test 2026-12-01)
        if (ctsGroup && !mwfe::IsScript(ctsGroup, HIDE) && !mwfe::IsScript(ctsGroup, INIT)) {
            Obj* cts[] = {ctsGroup};
            int ca[] = {1};
            float cd[] = {-30.0f};
            mwfe::Draw(cts, ca, cd, 1);
        }
    }
    // infractions at the top left (header only while the list is up), the message in the middle. U2 adaptation (user
    // 2026-11-02, drawn on a 1080p screenshot; then: the shield must not overlap U2's panel): MW's spot is taken by U2's
    // top-left info panel (SMS / radar icons), so MW's whole block (shield with its backing and count, INFRACTIONS header,
    // four lines; MW y -201..-75) goes 123 units lower, keeping MW's own spacing: at 1080p the shield's top is 15 px under
    // the panel's lobe (y 350), the header at ~471 where the user wrote "Infractions", the fourth line ends 21 px above
    // the heat meter's label (y 670). MW and U2 both scale height by H/480 and the block moves with U2's panel (mwfe
    // anchor -1 = u2hud::INFO), so this holds at any resolution.
    bool listUp = iIcons && !mwfe::IsScript(iIcons, HIDE) && !mwfe::IsScript(iIcons, INIT);
    Obj* left[] = {listUp ? iHeader : nullptr, iShieldFx, iIcons, iTotal, iLines[0], iLines[1], iLines[2], iLines[3]};
    int la[] = {-1, -1, -1, -1, -1, -1, -1, -1};
    float ld[] = {123.0f, 123.0f, 123.0f, 123.0f, 123.0f, 123.0f, 123.0f, 123.0f};
    if (!s.custom && !s.race) mwfe::Draw(left, la, ld, 8);
    if (s.copRadar) {   // top centre, where MW has it (the board takes the place during a pursuit)
        Obj* radar[] = {rBack, rAlt, rGroup};   // NF9: rAlt = the mirror's frame, under the detector group
        int ra[] = {0, 0, 0};
        float rd[] = {0, 0, 0};
        mwfe::Draw(radar, ra, rd, 3);
    }
    // NF14: the mod's meter stands in for MW's arc in the gauge group, so it fades with MW's FADE_OUT / FADE_IN (600 ms,
    // the length of BCBFCC87 / 5B0D9106)
    const float sbAlpha = g_sbFaded ? fmaxf(0.0f, 1.0f - g_sbFadeT / 0.6f) : fminf(1.0f, g_sbFadeT / 0.6f);
    if (s.speedbreaker >= 0.0f && sbAlpha > 0.0f && !s.custom) {   // NF21: the custom HUD draws its own meter
        // NF14: MW has it round its tach (bottom right). U2 adaptation: a straight bar just above U2's N2O arc (user
        // 2026-11-02), since 2026-12-24 the custom HUD's framed meter with its pointed end and MW's watch upscaled (user: "make
        // the speedbreaker in the MW Hud look like the prettier version in the U2 Hud"), in MW's multi-image colour
        customhud::DrawSpeedbreaker(s.speedbreaker, sbAlpha, mwfe::U2Colour(overlay::RGBA(255, 195, 115)));
    }
    if (sbCentre && !mwfe::IsScript(sbCentre, INIT)) {   // MW's centred meter, at MW's own place (screen centre anchor)
        Obj* c[] = {sbCentre};
        int ca[] = {0};
        float cd[] = {0};
        mwfe::Draw(c, ca, cd, 1);
    }
    Obj* mid[] = {mRoot};
    int ma[] = {0};
    float md[] = {0};
    // NF21 (user 2026-12-01): a destroyed unit keeps MW's animated message in the custom HUD, only its text in U2's
    // font and the custom HUD's colours (lime name, orange bounty line); other messages are the custom HUD's own
    mwfe::SetGameFont(mText, s.custom ? overlay::RGBA(202, 244, 138) : 0, s.custom ? overlay::RGBA(207, 128, 48) : 0);
    if ((!s.custom || g_msgCop) && (!s.race || s.raceMessage)) mwfe::Draw(mid, ma, md, 1);
    mwfe::SetU2Colours(false);
    if (g_ctsShotAt > 0 && g_clock >= g_ctsShotAt) { g_ctsShotAt = -1; overlay::RequestShot(g_ctsShotPath); }
    // -bgtest -shots: a frame 1 s after an infraction is added, the list up (up to 4, scripts\shot_infr_NN.bmp)
    if (g_infrShotAt > 0 && g_clock >= g_infrShotAt) {
        static int shots = 0;
        g_infrShotAt = -1;
        if (shots < 4 && strstr(GetCommandLineA(), "-bgtest") && strstr(GetCommandLineA(), "-shots")) {
            char path[64];
            sprintf_s(path, "scripts\\shot_infr_%02d.bmp", shots++);
            overlay::RequestShot(path);
        }
    }
    if (g_hudShotAt > 0 && g_clock >= g_hudShotAt && strstr(GetCommandLineA(), "-shots")) {
        g_hudShotAt = -1;
        overlay::RequestShot("scripts\\shot_hud.bmp");
        const char* names[] = {"header", "icons", "total", "line1"};
        Obj* objs[] = {iHeader, iIcons, iTotal, iLines[0]};
        for (int i = 0; i < 4; ++i)
            for (Obj* o = objs[i]; o; o = mwfe::Parent(o)) {
                char buf[200];
                mwfe::Describe(o, buf, sizeof(buf));
                Log("hudtest: %s %s %s", names[i], o == objs[i] ? "=" : "  parent", buf);
            }
    }
}

void AddInfraction(int mwInfraction, const char* fallback, int total) {
    if (!g_ready) return;
    uint32_t h = 0;
    switch (mwInfraction) {   // speed.exe 0x6460xx: infraction bit -> string
        case INF_EXCESSIVE_SPEEDING: h = 0x1F87313A; break;
        case INF_SPEEDING: h = 0x6DF08AFF; break;
        case INF_RECKLESS: h = 0x21857819; break;
        case INF_RAMMING: h = 0x66432B02; break;
        case INF_HIT_AND_RUN: h = 0x3E1B41F3; break;
        case INF_DAMAGE: h = 0x98AC2BAE; break;
        case INF_RESISTING: h = 0xC03AA693; break;
        case INF_OFF_ROAD: h = 0x50F83C6C; break;
    }
    const char* text = h ? mwfe::Str(h, fallback) : fallback;
    for (Obj* l : iLines) {   // Hud_Infractions::Add (0x569AC0): the first free line
        if (!l || !(mwfe::IsScript(l, HIDE) || mwfe::IsScript(l, INIT))) continue;
        mwfe::SetScript(l, APPEAR);
        mwfe::Printf(l, "%s", text);
        break;
    }
    mwfe::SetScript(iIcons, APPEAR);
    g_infrLog.push_back({text, g_clock});
    if (g_infrLog.size() > 8) g_infrLog.erase(g_infrLog.begin());
    g_infrShotAt = g_clock + 1.0;
    mwfe::Printf(iTotal, "%d", total);
}

void Message(const char* text, uint32_t script) {
    if (!g_ready) return;
    Ensure(mRoot, INIT);   // Hud_GenericMessage::Request (0x568030)
    if (script && !mwfe::HasScript(mText, script)) {   // not in the loaded HUD package: MW's standard animation
        Log("mw hud: message script %08X not in the HUD package, standard one used", script);
        script = 0;
    }
    mwfe::SetScript(mText, script ? script : 0xA19BB14C);
    mwfe::Printf(mText, "%s", text);
    g_msgText = text ? text : "";
    g_msgAt = g_clock;
    g_msgCop = false;
    g_msgSeconds = 3.2f;
    Ensure(mIcon, HIDE);
    g_messageOn = true;
}

void CopDestroyed(const char* vehicle, int bounty) {
    if (!g_ready) return;
    // speed.exe 0x595B70: each cop car's name and "Combo Bounty: %$d" line, shown with the taken-out icon
    static const struct { const char* vehicle; uint32_t text; } kCars[] = {
        {"copmidsize", 0xF49A550A}, {"copghost", 0x902311DA}, {"copgto", 0x9BFD379F}, {"copgtoghost", 0x65E97524},
        {"copsporthench", 0x4EE07213}, {"copsportghost", 0x4ED00512}, {"copsuv", 0x9BFD6AD3}, {"copsuvpatrol", 0x9BFD6AD3},
        {"copsuvl", 0x1BAAC57F}, {"copcross", 0x8FE02B9F}};
    uint32_t h = 0xF49A550A;
    for (auto& c : kCars) if (vehicle && !_stricmp(vehicle, c.vehicle)) h = c.text;
    std::string fmt = mwfe::Str(h, "Cop Destroyed^Combo Bounty: %$d");
    size_t p = fmt.find("%$d");
    char num[32];
    FormatThousands(num, sizeof(num), bounty);
    if (p != std::string::npos) fmt.replace(p, 3, num);
    Ensure(mRoot, INIT);
    mwfe::SetScript(mText, 0x8AB83EDB);
    mwfe::Printf(mText, "%s", fmt.c_str());
    g_msgText = fmt;
    g_msgAt = g_clock;
    g_msgSeconds = 2.4f;
    g_msgCop = !g_noArt;   // NF25: without MW's widget the custom HUD draws this message too
    static int copShots = 0;   // -bgtest -shots: the message mid-animation (NF21 font check)
    if (copShots < 3 && strstr(GetCommandLineA(), "-bgtest") && strstr(GetCommandLineA(), "-shots")) {
        sprintf_s(g_ctsShotPath, "scripts\\shot_copmsg_%02d.bmp", copShots++);
        g_ctsShotAt = g_clock + 0.8;
    }
    mwfe::SetTexture(mIcon, "COPS_TAKENOUT_ICON");
    mwfe::SetScript(mIcon, 0x0013FF94);
    g_messageOn = true;
}

const char* Str(uint32_t hash) { return mwfe::Str(hash, ""); }

// MW's arrest scenes create BUSTED_OVERLAY.fng from their global action at the start (event script 0x3B811:
// ActionGlobal "create" BUSTED_OVERLAY.fng, FLASHTRIGGER); it stays up for the scene.
void ShowBusted(float seconds) {
    if (!g_ready || (g_bustPkg < 0 && !g_noArt)) return;
    mwfe::Restart(g_bustPkg);
    mwfe::SetScript(mwfe::Find(g_bustPkg, 0x4BF13DF1), 0x02C856ED);   // FLASH
    g_bustLeft = seconds;
}

void EndBusted() {
    g_bustLeft = 0;
    if (g_resDelay > 0) g_resDelay = 0.01f;
}

bool MessageShowing() { return g_messageOn; }
const char* MessageText() { return g_msgText.c_str(); }
bool MessageIsCopDestroyed() { return g_msgCop; }
float MessageAge() { return float(g_clock - g_msgAt); }
bool CostToStateShown(int& value, float& sinceChange) {
    value = g_cts;
    sinceChange = float(g_clock - g_ctsChangeAt);
    return g_ctsOn;
}
float HudAlpha() {
    if (g_noArt) return 1.0f;   // NF25: MW's centred Speedbreaker meter isn't there, so this HUD (with its meter) stays
    return g_sbFaded ? fmaxf(0.0f, 1.0f - g_sbFadeT / 0.6f) : fminf(1.0f, g_sbFadeT / 0.6f);
}
std::vector<InfractionLine> RecentInfractions(float maxAge) {
    std::vector<InfractionLine> out;
    for (const InfrLog& l : g_infrLog)
        if (g_clock - l.at <= maxAge) out.push_back({l.text, float(g_clock - l.at)});
    return out;
}

void ShowResults(const Results& r) {
    if (!g_ready || (g_resPkg < 0 && !g_noArt)) return;
    g_res = r;
    g_rewardsOn = g_resInfractions = false; g_rewardItem = -1; g_rewardSum = 0; g_rewardsDone = false;
    g_resDelay = g_bustLeft > 0 ? g_bustLeft : 0.01f;   // after the bust camera
}

bool ShowingResults() { return g_bustLeft > 0 || g_resLeft > 0 || g_resDelay > 0 || g_ticketOn; }
bool ResultsWaiting() { return (g_resLeft > 0 && g_resDelay <= 0) || g_ticketOn; }
const char* ResultsPhase() { return g_ticketOn ? "TICKET" : g_resDelay > 0 ? "WAITING" : g_resLeft <= 0 ? "NONE"
    : g_rewardsOn ? "BOUNTY" : g_resInfractions ? "INFRACTIONS" : "SUMMARY"; }
int RewardStep() { return g_rewardItem + 1; }
bool RewardsFinished() { return g_rewardsOn && g_rewardsDone; }
bool ToggleResultsInfractions() {
    if (!ResultsWaiting() || g_rewardsOn || g_ticketOn) return false;
    g_resInfractions = !g_resInfractions; FillResults();   // MW PAD_BUTTON4 (0x5A7AE0, game mode 3) -> SetupPage 0x5A7910
    Log("NF15 tab: phase=%s infraction bits=%02X", ResultsPhase(), g_res.infractionBits); return true;
}

void SetTicket(const Ticket& t) {
    g_ticket = t;
    g_ticketPending = g_ready && (g_ticketPkg >= 0 || g_noArt);
}

bool CloseResults() {
    rewardaudio::Stop();
    if (g_rewardsOn) { StaticResults(g_rewardsDone ? "CONTINUE ON THE FINAL REWARD SCREEN" : "PLAYER SKIPPED ANIMATION"); return false; }   // MW 0x5A7D20 PAD_ACCEPT -> 0x642140
    if (g_ticketOn) { g_ticketOn = false; return true; }   // Pay with Cash
    g_resLeft = 0; g_resDelay = 0; g_bustLeft = 0;
    if (g_ticketPending) {   // MW: the ticket follows the results page after a bust
        g_ticketPending = false;
        mwfe::Restart(g_ticketPkg);
        FillTicket();
        g_ticketOn = true;
    }
    return false;
}

}  // namespace mwhud
