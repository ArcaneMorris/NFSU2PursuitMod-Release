// Most Wanted's pursuit HUD (heat meter and pursuit board) drawn with MW's own screen, textures and font.
#pragma once
#include <stdint.h>
#include <string>
#include <vector>

namespace mwhud {

struct State {
    bool show;              // in gameplay with the mod's HUD on
    bool pursuit;           // a pursuit (or its cooldown) is on
    float heat;             // heat level plus progress towards the next one (2.4 = heat 2, 40% to heat 3)
    float meter;            // MW pursuit meter: >0 busted progress, <0 evade progress, -1 cooldown
    float cooldownElapsed, cooldownTotal;
    float backupLeft;       // seconds until backup arrives, 0 = none called
    float howHidden = 0.0f; // MW board vt+0x0C (+0x3C): IPerpetrator::IsPartiallyHidden amount 0..1, > 0 shows HIDING
    int copsEngaged, copsDamaged, copsDestroyed;
    int bounty;
    float pursuitTime;      // seconds
    float minimapX, minimapY, minimapR;   // U2's minimap centre and ring radius, in back-buffer pixels
    // NF3 Hud_RadarDetector (MW 0x59CC30), fed as MW's 0x6EDE30 does: on / search = its +0x64 / +0x65 flags, type 1 =
    // unit (2 = speed trap, none in U2), distance 0..1 (of 300 m), angle in radians (signed)
    bool copRadar;          // ini [Pursuit] MwCopRadar
    bool radarOn, radarSearch;
    int radarType;
    float radarDist, radarAngle;
    float speedbreaker = -1.0f;   // NF14 Speedbreaker charge 0..1 (MW 0x6F13F0 -> meter vt+4), < 0 = meter not shown
    bool speedbreakerOn = false;  // NF14 Speedbreaker running: MW's HUD fades out and the centred meter comes in
    // B104 Hud_CostToState, fed as MW's LocalPlayer HUD update 0x6F13F0 does (0x6F205D..0x6F20CA): with a pursuit that
    // isn't bailed (IPursuit vt+0x2C) SetInPursuit(true), SetCostToState(0) when the pursuit is a new one (its record +8
    // differs from LocalPlayer +0x88), then SetCostToState(IPursuit vt+0xE0 = CalcTotalCostToState 0x40AA00); else
    // SetInPursuit(false)
    bool ctsPursuit = false;     // a pursuit (or its cooldown) that isn't bailed
    int ctsPursuitId = 0;        // changes with every new pursuit
    int costToState = 0;         // CalcTotalCostToState
    bool u2Colours = false;      // GitHub issue 4: MW's widgets in U2's green (mwfe::SetU2Colours)
    bool race = false;           // B118: a U2 race: no board, infractions, Cost to State or messages over U2's race HUD
    bool raceMessage = false;    // B118: the message shows all the same (BUSTED)
    bool custom = false;         // NF21: [HUD] MostWantedLayout = 0: MW's widgets keep running but the mod's custom HUD draws them
};

bool Init(const char* mwDir);   // loads HUD_SingleRace.fng from MW; false if MW's files are not there
// NF23 (user live81 2026-12-15): MW's customize heat meter for U2's shops (CustomizeMeter, nfsmw CarCustomize.cpp:212-300;
// group F2492598 of MW's CustomizeParts.fng). current / preview: MW's GetActualHeat / GetCartHeat (MW's Init(1, 5) range).
// MW's point (pivotX, pivotY) of its 640x480 screen goes to (x, y) in back-buffer pixels; scale 1 = MW's size at H / 480.
void DrawShopHeat(float current, float preview, float pivotX, float pivotY, float x, float y, float scale, float dt);
bool ShopHeatReady();
bool Ready();
// NF25 (user 2026-12-24, "Make it optional"): no Most Wanted install. The HUD state runs as ever, without MW's screens:
// the custom HUD (customhud.cpp) draws it, with MW's icons (shipped) and its own results and ticket pages (missing-data adaptation).
void InitWithoutArt(const char* iconPack);   // iconPack: MW's icons shipped with the mod (mwfe::LoadIconPack)
bool HasArt();   // MW's own screens and icons are loaded
void Draw(const State& s, float dt);

// MW's infraction bits (speed.exe 0x6460xx): the line shown is MW's own name for it.
enum Infraction { INF_EXCESSIVE_SPEEDING = 1, INF_SPEEDING = 2, INF_RECKLESS = 4, INF_RAMMING = 8, INF_HIT_AND_RUN = 0x10,
                  INF_DAMAGE = 0x20, INF_RESISTING = 0x40, INF_OFF_ROAD = 0x80 };
// Hud_Infractions: a new line in the infractions list (top left); `fallback` when MW has no name for it.
void AddInfraction(int mwInfraction, const char* fallback, int total);
// Hud_GenericMessage: a message in the middle of the screen, with MW's animation `script` (0 = the standard one).
void Message(const char* text, uint32_t script = 0);
// The message MW shows when a unit is destroyed: "<car name>^Combo Bounty: n" with the taken-out icon.
void CopDestroyed(const char* mwCopVehicle, int bounty);
struct BountyGain { std::string description; int amount = 0; bool time = false; };
struct Results {
    bool busted;
    float length;            // seconds
    int heat, copsInvolved, copsDamaged, copsDestroyed, roadblocks, infractions;
    int bounty, costToState;
    std::vector<BountyGain> gains;
    std::vector<std::string> infractionNames;
    unsigned infractionBits = 0;   // MW's infraction bits (Infraction below) of this pursuit
    int spikesDodged = 0;          // NF6: IPursuit NotifySpikeStripsDodged
};
// MW's bust camera (BUSTED_OVERLAY.fng, over the arrest scene for `seconds`), then the pursuit results page
// (PostRace_Pursuit.fng). EndBusted: the scene ended early (skipped): the overlay goes, the results page follows.
void ShowBusted(float seconds);
void EndBusted();
bool MessageShowing();   // the generic message (Message / CopDestroyed) is still playing its animation
// NF21 (custom HUD): the generic message's text ('^' = line break) and seconds since it was requested.
const char* MessageText();
// NF21: the message is MW's unit-destroyed one (CopDestroyed): the custom HUD keeps MW's animated widget for it.
bool MessageIsCopDestroyed();
bool MirrorOnScreen();   // NF9: U2's rear-view mirror is on screen this frame
float MessageAge();
// NF21: B104's Cost to State notification as MW's widget has it: shown (CTS_GROUP between APPEAR and LEAVE), the value,
// and seconds since it appeared / left.
bool CostToStateShown(int& value, float& sinceChange);
// NF21: the HUD's opacity under MW's Speedbreaker fade (FEngHud::FadeAll, 600 ms), 1 = fully shown.
float HudAlpha();
// NF21: the last infraction lines added (MW's names), newest last, with seconds since each was added.
struct InfractionLine { std::string text; float age; };
std::vector<InfractionLine> RecentInfractions(float maxAge);
void ShowResults(const Results& r);
bool ShowingResults();   // bust camera or results page on screen
bool ResultsWaiting();   // the results page (or the ticket) is up and waits for Continue (MW pauses the game meanwhile)
bool ToggleResultsInfractions();
const char* ResultsPhase();
int RewardStep();
bool RewardsFinished();   // the rewards screen reached its final state (MW 0x56A5E0) and waits for Continue
// MW's post-bust ticket (Infractions.fng from FRONTEND\FrontB.lzc), shown after the results page.
struct Ticket {
    int count, cost;                   // this pursuit's infractions and their fines
    int unservedCount, unservedCost;   // earlier fines still unpaid
    int cash;
};
void SetTicket(const Ticket& t);
// Continue (Enter). Returns true when it dismissed the ticket ("Pay with Cash"): the caller takes the money.
bool CloseResults();

// MW's localised string for a name hash (empty if unknown).
const char* Str(uint32_t hash);

}  // namespace mwhud
