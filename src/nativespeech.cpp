// P9 / B26 / NF6: MW's native speech director, ported from speed.exe (MW 1.3). Research map:
// logs/2026-10-31-p9-speech-director-map.md; flows: logs/2026-11-02-p9-flows-map.md. Sentences: speechseq (EVT/IDX selector, 0x833169 ...); attributes:
// mw_speechmeta.h (class 0xC593DD47 + speechtune 0xBC683501, tools/speech/gen_speechmeta.py).
//
// U2 adaptations (named; each is missing information or a U2 difference, not a design choice):
// - Controller fields come from the mod's pursuit (World): a pursuit (+0x138 2) or its search mode (0x29A, the mod's
//   cooldown), +0x108 = the suspect's speed in mph (units taken from 0x707760's m/s x 2.23699 [0x8967E0]; +0x108's writer
//   untraced). +0x1D4 mode: 0x720850 (search, the pursuit's 7 s in-sight flag, units seeing; no helicopter in U2). +0x118 (0x720DC0's "ahead" direction, writer untraced) is the suspect's heading.
// - bRandom (0x45DA30 / 0x45DA70) draws from this file's generator, not MW's shared one.
// - Speakers are released (0x7159D0) when their vehicle leaves the World (MW: a vehicle gone, or out of the pursuit while
//   0x9922BC is set). Speaker vt+0x1A0 (0x707A70) returns 0 in MW: no speaker is locked. Speaker lists MW sorts by
//   pointer (0x70FEB0) take the oldest speaker. The class mask of cars other than the SUVs / sport cars is MW's
//   bRandom fallback (0x766130's vehicle table isn't in U2).
// - Strategy flow: no helicopter (+0xE0 null), no AI racers (+0x54 bit 11 clear); the third message (0x700940) taken as
//   a line starting.
// - Pursuit flow (0x71E370) and the suspect update 0x71D080: +0x158 counts the mod's player pursuits since the game
//   started (0x704E70 counts +0x130 changes); +0x1E8 is the MW bit of the mod's last infraction this pursuit (MW's
//   "Infraction" message, 0x700FD0); a unit's last hit on the suspect (speaker vt+0x1CC, from 0x71B990's collision
//   message) is the mod's player-cop contact; the heat jump reads the mod's car heat (g_heat + fraction). No MW
//   location (+0x1A4 / +0x1A8), race (0x91E000) or another pursuit (mode 3): the lines needing them aren't requested.
//   The car record (+0x230 colour / flags) and pvehicle VerbalType (+0x170, 0x7050D0's +0x168) are World.car* from the
//   player's U2 RideInfo (pursuit.cpp PlayerCarWords, src/mw_carspeech.h: U2 paints mapped to MW's colour words).
//   +0x54 bit 8 (writer untraced) taken as clear; the message (0x71A420) taken as a line starting.
// - The per-sequence play table 0x992718 starts every sequence at count 0 (its creator is untraced) and is never reset.
// - EnforceDeadAir of the line that ended is the silence before the next native line (its reader is untraced).
// - Clips play through chatter's stream with its squelch; MW's RadioChirp attribute and the stream loading wait
//   (0x711950 +0x38/+0x39) are not ported. One queue (MW keeps five lists at 0x993398; 0x711950 serves 0x9933C0).
// - Not ported (writers untraced): controller +0x54 (roadblock request bits -> 0x71AFF0 DispRBReply), +0x15C (taken as
//   0: DispRBUpdate heat word 1), IRoadBlock +0x2E / +0x30 (vt+0x28 / +0x2C counters, taken as 0), flow +0x14 (0),
//   flag 0x80, the RecallList/BackTime gate (0x70C600 bit 0x20), OnScreenOnly (no sequence here uses it), interruption.
#include "nativespeech.h"
#include "chatter.h"
#include "music.h"
#include "mw_speechmeta.h"
#include "speechseq.h"

#include <windows.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <algorithm>
#include <deque>
#include <fstream>
#include <iterator>
#include <map>
#include <string>

void Log(const char* fmt, ...);

namespace nativespeech {
void ControllerReset(bool keepState);   // 0x71CB10
namespace {

speechseq::Database g_db;
speechseq::Random g_seqRng;
bool g_ready = false;
LineCallback g_onLine = nullptr;
unsigned g_rng = 0x6C8E9CF5u;
float Rand01() { g_rng = g_rng * 1664525u + 1013904223u; return float(g_rng >> 8) / 16777216.0f; }   // 0x45DA70(1.0)
unsigned RandN(unsigned n) { return n ? unsigned(Rand01() * n) % n : 0; }                           // 0x45DA30(n)

// Diagnostics only: a line with the same key is logged at most once per 5 s, with the number skipped meanwhile (the
// strategy flow re-requests every update while MW's messages repeat, e.g. "ReqDenied" from 0x43E770).
double g_logNow = 0;
void LogLimited(const std::string& key, const char* fmt, ...) {
    static std::map<std::string, std::pair<double, int>> seen;
    auto it = seen.find(key);
    if (it != seen.end() && g_logNow - it->second.first < 5.0) { ++it->second.second; return; }
    char buf[400];
    va_list a;
    va_start(a, fmt);
    vsnprintf(buf, sizeof(buf), fmt, a);
    va_end(a);
    const int skipped = it != seen.end() ? it->second.second : 0;
    if (skipped) Log("%s (+%d like it in 5 s)", buf, skipped);
    else Log("%s", buf);
    seen[key] = {g_logNow, 0};
}

const mwspeech::SequenceMeta* Meta(const char* name) {
    for (const auto& m : mwspeech::kSequences) if (!strcmp(m.name, name)) return &m;
    return nullptr;
}

// ---- speakers (vt 0x8B1FA0, ctor 0x707900) and the voice pool (controller +0x68) ----
struct Speaker {
    int voice;           // +0xC
    void* car;           // vt+0x28
    float dist = 1e9f;   // +0x2C
    bool inPursuit = false, sees = false, roadblockCar = false;
    uint32_t classWord = 0;   // +0x14 (vt+0x34): the ctor's class mask (0x71FA90)
    uint32_t callsign = 0;    // +0x18 (vt+0x38): the ctor's callsign word (0x71D730)
    bool inFormation = false, inPosition = false;   // +0x3C / +0x3D (vt+0x1AC / vt+0x1B4, set by 0x707BF0)
    float slotSide = 0, slotAlong = 0;              // +0x68 / +0x70 (vt+0x1B8)
    float speedMph = 0;       // +0x28 (vt+0x68)
    int hits = 0;             // +0x50 (vt+0x1D0): hits on the suspect (vt+0x1CC 0x707B30, from the collision callback)
    double hitAt = 0;         // +0x54 (vt+0x1DC = now - +0x54)
    double closedAt = 0;      // +0x5C (vt+0x1E0 = now - +0x5C): last update it saw the suspect and wasn't farther (0x707BF0)
    int seenUpTo = 0;         // +0x3E (vt+0x1E4 / +0x1E8): in-pursuit units seeing, counted up to this one by 0x720DC0
    bool destroyed = false;   // +0x34 (vt+0x6C): the vehicle's damage iface 0x405000 vt+0x18 (0x707BF0)
    float health = 1;         // +0x30: its vt+0x14
    int worldHits = 0;        // +0x48 (vt+0x1C8, from the collision callback 0x71B990)
    double leftAt = -1e9;     // +0x58: the last time it left the pursuit (vt+0x64)
    int serial = 0;           // creation order: the mod's handle for MW's speaker pointers
};
std::vector<Speaker> g_speakers;   // controller +0x5C (pairs vehicle, speaker), in creation order
std::vector<void*> g_known;        // vehicles 0x71FA90 has seen join (it runs once per joining vehicle)
std::vector<int> g_pool;           // ids 3..9 pushed by 0x7200C0, shuffled with bRandom
int g_serial = 0;
int g_primary = 0;                 // +0xDC: the primary speaker (serial, 0 = none)
std::vector<int> g_formationList;  // +0xEC..+0xF0 (0x715820): speakers whose car is on a formation slot
void FillPool() {
    g_pool.clear();
    for (int v = 3; v < 10; ++v) g_pool.push_back(v);
    for (size_t i = 0; i < g_pool.size(); ++i) std::swap(g_pool[i], g_pool[RandN(unsigned(g_pool.size()))]);
}
// 0x70DB50(kind): takes the first pooled voice of the kind (1: 3-5, 2: 6-8, 3: 9, else 3-8), -1 if none.
int TakeVoice(int kind) {
    for (size_t i = 0; i < g_pool.size(); ++i) {
        const int v = g_pool[i];
        const bool ok = kind == 1 ? (v >= 3 && v <= 5) : kind == 2 ? (v >= 6 && v <= 8) : kind == 3 ? v == 9 : (v >= 3 && v <= 8);
        if (ok) { g_pool.erase(g_pool.begin() + i); return v; }
    }
    return -1;
}
bool PursuitVoice(const Speaker& s) { return s.voice == 2 || (s.voice >= 3 && s.voice <= 5) || s.voice == 9; }   // vt+0x19C 0x700440
Speaker* FindSpeaker(void* car) {
    for (auto& s : g_speakers) if (s.car == car) return &s;
    return nullptr;
}
Speaker* BySerial(int n) {
    for (auto& s : g_speakers) if (s.serial == n) return &s;
    return nullptr;
}
Speaker* Primary() { return g_primary ? BySerial(g_primary) : nullptr; }
// 0x7159D0: a speaker is released: out of +0xEC, +0xDC cleared if it was primary, its voice back to the pool (0x713670).
void Release(int serial, const char* why) {
    for (size_t i = 0; i < g_speakers.size(); ++i) {
        if (g_speakers[i].serial != serial) continue;
        Log("speech: voice %d released (%p %s)", g_speakers[i].voice, g_speakers[i].car, why);
        g_formationList.erase(std::remove(g_formationList.begin(), g_formationList.end(), serial), g_formationList.end());
        if (g_primary == serial) g_primary = 0;
        g_pool.push_back(g_speakers[i].voice);
        g_speakers.erase(g_speakers.begin() + i);
        return;
    }
}
// 0x71FA90's class mask from the vehicle's key (vt+0x50, as 0x701190): copsuv / copsuvl / copsuvpatrol 0x20; copsport /
// copsportghost / copsporthench / copcross 0x10; else 0x705060(0x766130 of the vehicle's render info) and, when that gives
// none, 1 << bRandom(4). U2 adaptation: 0x766130 reads MW's vehicle table (0x9B38C0), which U2 doesn't have: the others
// always take the bRandom branch.
uint32_t ClassWord(const char* model) {
    static const char* const k20[] = {"copsuv", "copsuvl", "copsuvpatrol"};
    static const char* const k10[] = {"copsport", "copsportghost", "copsporthench", "copcross"};
    if (model) {
        for (const char* n : k20) if (!_stricmp(model, n)) return 0x20;
        for (const char* n : k10) if (!_stricmp(model, n)) return 0x10;
    }
    return 1u << RandN(4);
}
// 0x71D730(class): pops the first word of the class's callsign list (controller +0x78 0x20, +0x88 0x10, +0x98 4, +0xA8 2,
// +0xB8 1, +0xC8 8); an empty list is refilled by 0x715B00(list, 1, top) with 1, 2, 4 .. top, shuffled with bRandom
// (tops: 0x20 -> 0x20, 0x10 -> 0x10, 4 -> 0x80000, 1 / 2 / 8 -> 0x200). Another class: 0xFFFFFFFF.
uint32_t Callsign(uint32_t cls) {
    static std::map<uint32_t, std::vector<uint32_t>> lists;
    uint32_t top;
    switch (cls) {
        case 1: case 2: case 8: top = 0x200; break;
        case 4: top = 0x80000; break;
        case 0x10: top = 0x10; break;
        case 0x20: top = 0x20; break;
        default: return 0xFFFFFFFFu;
    }
    auto& l = lists[cls];
    if (l.empty()) {
        for (uint32_t b = 1; b <= top; b *= 2) l.push_back(b);
        for (size_t i = 0; i < l.size(); ++i) std::swap(l[i], l[RandN(unsigned(l.size()))]);
    }
    const uint32_t w = l.front();
    l.erase(l.begin());
    return w;
}
// 0x715610(role): 0 any; 1 pursuit voices (vt+0x19C); 2 the others (roadblock voices 6-8); a random one of them.
Speaker* Role(int role) {
    std::vector<Speaker*> c;
    for (auto& s : g_speakers)
        if (role == 0 || (role == 1) == PursuitVoice(s)) c.push_back(&s);
    return c.empty() ? nullptr : c[RandN(unsigned(c.size()))];
}
// 0x7153B0(1, losToo): a random speaker whose vehicle is in the pursuit (vt+0x60, +0x35) and, with losToo, vt+0x70.
Speaker* Active(bool losToo) {
    std::vector<Speaker*> c;
    for (auto& s : g_speakers) if (s.inPursuit && (!losToo || s.sees)) c.push_back(&s);
    return c.empty() ? nullptr : c[RandN(unsigned(c.size()))];
}

// ---- request queue (0x713B20) and scheduler (0x711950 / 0x70C600) ----
struct Request {
    const mwspeech::SequenceMeta* m;
    std::vector<uint32_t> words;   // the request's parameter words (params[1..] for speechseq)
    void* speaker;                 // the speaker's vehicle (0 = none)
    int voice;
    double time;                   // +0x10
    int priority;                  // +0x3B
    bool initDelay;                // +0x3E bit 2
};
std::deque<Request> g_queue;
struct Played { int count = 0; double last = -1e9; };
std::map<int, Played> g_played;    // 0x992718 by native event id
int g_playingId = -1;              // the playing sequence (0x992230 +0x88 -> +8)
int g_completedId = -1;            // the native line whose end the Observer's 0x71EA00 waits for (Update)
std::vector<uint32_t> g_completedWords;
std::vector<uint32_t> g_playingWords;   // its parameter words (0x4B1D60(0) of the playing request)
int g_lastVoice = 0;               // [0x992264] (GameSpeech +0x34, short): the voice of the last native line played by a
                                   // speaker with a voice above 1 (writer 0x712BF0)
float g_deadAirAfter = 0;          // EnforceDeadAir of the last native line
double g_now = 0;
World g_world;

void Request_(const char* name, const std::vector<uint32_t>& words, const Speaker* spk) {
    const mwspeech::SequenceMeta* m = Meta(name);
    if (!m || !g_ready) return;
    void* car = spk ? spk->car : nullptr;
    for (auto& r : g_queue) {
        if (r.m->id != m->id) continue;
        if (!car) { if (r.speaker) return; }
        else if (!r.speaker || r.speaker == car) return;
        r.time = g_now; r.speaker = car; r.voice = spk ? spk->voice : 0; r.words = words;   // refresh
        return;
    }
    if (!m->doNotDropout && g_played[m->id].count != 0) {   // 0x704490: count 0 (the random branch never passes)
        LogLimited(std::string("drop ") + name, "speech: %s dropped (played before, not DoNotDropout)", name);
        return;
    }
    g_queue.push_back({m, words, car, spk ? spk->voice : 0, g_now, m->priority + (m->interrupt ? 100 : 0), m->initDelay > 0});
    LogLimited("req " + std::string(name) + std::to_string(spk ? spk->voice : 0), "speech: request %s%s voice %d", name, car ? "" : " (no speaker)",
               spk ? spk->voice : 0);
}

// 0x70C600(r, -1): 0 play, 2 drop, 4 wait.
int GateWhy(Request& r, const char** why) {
    const auto& m = *r.m;
    if (r.initDelay) {
        if (g_now - r.time < m.initDelay) { *why = "init delay"; return 4; }
        r.time = g_now; r.initDelay = false;
    }
    if (g_now - r.time > m.expiry) return 2;
    const Played& p = g_played[m.id];
    if (m.maxPlayback >= 0 && p.count > m.maxPlayback) return 2;
    const double silence = (GetTickCount() - chatter::LastEndTick()) / 1000.0;
    if (m.deadAir > 0 && silence < m.deadAir) { *why = "dead air"; return 4; }
    if (p.count != 0 && g_now - p.last < m.interval) { *why = "interval"; return 4; }
    const Speaker* s = r.speaker ? FindSpeaker(r.speaker) : nullptr;
    if (s && s->dist > m.cullingRange) { *why = "culling range"; return 4; }
    if (m.reqLOS && s && !s->sees) { *why = "speaker LOS"; return 4; }
    if (g_world.heat > m.maxHeat || g_world.heat < m.minHeat) { *why = "heat"; return 4; }
    if (g_world.speedMph < m.minSpeed || g_world.speedMph > m.maxSpeed) { *why = "speed"; return 4; }
    return 0;
}
int Gate(Request& r) {
    const char* why = "";
    const int g = GateWhy(r, &why);
    // B88 diagnostic (live34: ExtraCops_QuadrentMoving queued 60 s in a search): a request waiting over 5 s says why
    if (g == 4 && g_now - r.time > 5.0)
        LogLimited("wait " + std::string(r.m->name), "speech: %s waiting %.1f s (%s, heat %d, %.0f mph)", r.m->name, g_now - r.time, why,
                   g_world.heat, g_world.speedMph);
    return g;
}

const char* ClipText(int bank, int sample) {
    for (const auto& t : mwspeech::kClipText) if (t.bank == bank && t.sample == sample) return t.text;
    return nullptr;
}

void LinePlayed(const Request& r);
void Schedule() {
    if (g_queue.empty()) return;
    if (chatter::Busy()) return;
    if ((GetTickCount() - chatter::LastEndTick()) / 1000.0 < g_deadAirAfter) return;
    g_playingId = -1;
    std::stable_sort(g_queue.begin(), g_queue.end(), [](const Request& a, const Request& b) { return a.priority > b.priority; });
    for (size_t i = 0; i < g_queue.size(); ++i) {
        Request& r = g_queue[i];
        const int g = Gate(r);
        if (g == 4) continue;
        Request q = r;
        g_queue.erase(g_queue.begin() + i);
        if (g == 2) { Log("speech: %s expired", q.m->name); return; }
        std::vector<uint32_t> params{uint32_t(q.m->id)};
        params.insert(params.end(), q.words.begin(), q.words.end());
        std::vector<speechseq::Clip> clips;
        std::string err;
        // B26: Disp911Report without its place group (the groups selected by params 6 location / 7 region)
        const uint32_t skip = q.m->id == 102 ? (1u << 6) | (1u << 7) : 0u;
        if (!g_db.Resolve(q.m->name, params, g_seqRng, clips, err, skip)) {
            LogLimited("res " + std::string(q.m->name) + std::to_string(q.voice), "speech: %s voice %d not resolved: %s", q.m->name, q.voice, err.c_str());
            return;
        }
        std::vector<std::pair<int, int>> play;
        std::string text;
        char ids[160] = "";
        for (const auto& c : clips) {
            play.emplace_back(c.bankIndex, c.sample);
            if (const char* t = ClipText(c.bankIndex, c.sample)) { if (!text.empty()) text += ' '; text += t; }
            size_t n = strlen(ids);
            _snprintf_s(ids + n, sizeof(ids) - n, _TRUNCATE, " %d/%d", c.bankIndex, c.sample);
        }
        if (!chatter::SayNative(play)) { g_queue.push_front(q); return; }
        Played& p = g_played[q.m->id];   // 0x4CB500
        ++p.count; p.last = g_now;
        g_playingId = q.m->id;
        g_playingWords = q.words;
        g_deadAirAfter = q.m->enforceDeadAir;
        // MW 0x712BF0 (a sequence starting): [0x992264] = the speaker's voice (vt+0x30) only when it is above 1, so
        // dispatch (voice 1) and speaker-less lines never replace it. B88 (2026-11-20): the mod stored every voice, so after
        // a dispatch line search mode's LostSuspect went to voice 1 and failed ("native bank/speaker unavailable").
        if (q.voice > 1) g_lastVoice = q.voice;
        Log("speech: play %s voice %d clips%s", q.m->name, q.voice, ids);
        LinePlayed(q);
        g_completedId = q.m->id; g_completedWords = q.words;   // 0x71EA00 runs when it ends (Update)
        if (g_onLine) g_onLine(q.m->name, text.empty() ? nullptr : text.c_str());
        return;
    }
}

// ---- "SpeechFlow: Roadblock" (0x708180, vt 0x8B1F28) ----
struct RoadblockFlow {
    unsigned flags = 0;          // +0x24
    double t10 = 0, t14 = 0, t18 = 0, t1c = 0;   // t14: NailedSomethingInRB (0x700B50); t18: Dodged (0x700B90)
    float dist = 32767.0f;       // +0x20
    int position = 0;            // +0x28
    const void* current = nullptr;   // +0x2C
    int count = 0;               // +0x30
    bool rblosLogged = false;    // diagnostic only
} g_rb;

// 0x700C80 (vt+0x14): flags, distance, position and the remembered roadblock cleared (count and times kept).
void ResetFlow() { g_rb.flags = 0; g_rb.dist = 32767.0f; g_rb.position = 0; g_rb.current = nullptr; }

// Speaker requests (vt 0x8B1FA0) and the dispatch / generic ones.
void RBApproach(const Speaker* s) { Request_("StaticRoadblock_RBApproach", {uint32_t(s->voice), uint32_t(g_world.roadblockSpikes > 0 ? 2 : 1)}, s); }   // vt+0x164 0x7197D0
void RBEngage(const Speaker* s, bool f) { Request_("StaticRoadblock_RBEngage", {uint32_t(s->voice), uint32_t(f ? 2 : 1)}, s); }   // vt+0x168 0x719830
void RBAverted(const Speaker* s) { Request_("StaticRoadblock_RBAverted", {uint32_t(s->voice)}, s); }   // vt+0x170 0x719890
void CallForRBSub(const Speaker* s) { Request_("StaticRoadblock_CallForRB_sub", {uint32_t(s->voice)}, s); }   // vt+0x174 0x719720
// Controller +0x54 bit 11, set by 0x720DC0 (0x720E94..0x720ED6): the nearest AI racer (list [0x92CE3C]) is within
// AIRacerProximity (speechtune +0x44, 145 m) of the suspect. 1 + it is the "suspects" word of the lines below (2 = the
// street-race clips). U2: the race's opponents (World.racerDist; free-roam rivals aren't racing, so they don't count).
bool g_racerNear = false;
uint32_t Suspects() { return g_racerNear ? 2u : 1u; }
// vt+0x16C 0x7198C0.
void PursuitApproaching(const Speaker* s) { Request_("StaticRoadblock_PursuitApproaching", {uint32_t(s->voice), Suspects()}, s); }
// 0x7176D0(speaker, 1): {voice, vt+0x78 (2), (1 < 1) + 1, heat word: +0x15C < 2 ? 1 : 8 (+0x15C not traced: 1)}.
void DispRBUpdate(const Speaker* s) { Request_("StaticRoadblock_DispRBUpdate", {uint32_t(s->voice), 2u, 1u, 1u}, s); }
// 0x717AE0 on the dispatch speaker (+0xD8): voice 1.
void DispSubRB() { Speaker d{1, nullptr}; Request_("StaticRoadblock_DispSubRB", {1u}, &d); }
void ExtraRBAverted() { Request_("ExtraCops_ExtraRBAverted", {uint32_t(g_world.roadblockSpikes > 0 ? 2 : 1)}, nullptr); }   // 0x71DB50
void ExtraRBEngage(bool f) { Request_("ExtraCops_ExtraRBEngage", {uint32_t(f ? 2 : 1)}, nullptr); }   // 0x71DB00
void RBWarning() { Request_("ExtraCops_RBWarning", {}, nullptr); }   // 0x71DAA0 (one uninitialised byte: no word used)
// 0x71DAC0 (MiscSpeech::RBPosition): the spike belt's layout offset x -> word 1 (< -3), 4 (> 4), else 2.
void RBPosition(int offset) { Request_("ExtraCops_RBPosition", {uint32_t(offset < -3 ? 1 : offset > 4 ? 4 : 2)}, nullptr); }
// 0x708270 (SoundAI::GetCopInRB): the first speaker (creation order) whose vehicle is in the pursuit (vt+0x60), isn't
// a pursuit voice (vt+0x19C) and is part of the pursuit's roadblock (IRoadBlock vt+0x58 IsComprisedOf).
Speaker* CopInRB() {
    if (!g_world.roadblock) return nullptr;
    for (auto& s : g_speakers) if (s.inPursuit && !PursuitVoice(s) && s.roadblockCar) return &s;
    return nullptr;
}

// 0x71ED00: track the pursuit's roadblock: new -> 0x10000001; a roadblock car sees the suspect -> 0x10000002 ("RBLOS").
void TrackRoadblock() {
    const void* rb = g_world.roadblock;
    const unsigned f = g_rb.flags;
    if ((f & 0x20000) && g_rb.current != rb && mwspeech::kRBPostOutcomeResetTime <= g_now - g_rb.t1c) {
        g_rb.current = rb;
        g_rb.flags = f & ~0x20000u;
        if (f & 1) g_rb.flags |= 0x10000000;
        g_rb.flags &= 0xFFFFFE00u;
        ++g_rb.count;
    }
    if (rb && !(g_rb.flags & 0x20000)) {
        g_rb.dist = g_world.roadblockDist;
        if (!(g_rb.flags & 1)) {
            g_rb.flags |= 0x10000001;
            g_rb.t10 = g_now;
            g_rb.rblosLogged = false;
            Log("speech flow: roadblock %p tracked (%d before)", rb, g_rb.count);
        }
        // its cars: cop iface vt+0x74 > 0 (AIVehiclePursuit +0x798, 0x42AC90: the car didn't see the suspect at its
        // last sight check) or 0x404FF0 vt+4 (not ported). Flag 2 is set one update and cleared the next while a car
        // qualifies (0x71EF14 -> 0x71EE9D -> 0x71EEA1), as in MW.
        for (const auto& u : g_world.units) {
            if (!u.roadblockCar || u.sees) continue;
            if (!(g_rb.flags & 2)) {
                g_rb.flags |= 0x10000002;
                if (!g_rb.rblosLogged) { Log("speech flow: RBLOS"); g_rb.rblosLogged = true; }
                return;   // LAB_0071EEA5 (the controller +0x54 part, 0x71AFF0, is not ported)
            }
            break;
        }
        g_rb.flags &= ~2u;
    }
}

// 0x71EF50 (a new roadblock to announce; flag 1 is set when 0x71F410 calls it). Positioned (0x100, a spike belt's
// "Position" message): with more than one spike belt (IRoadBlock vt+0x48) the cop in the roadblock (0x708270, else a
// roadblock voice 0x715610(2)) says RBApproach (vt+0x164), none -> RBWarning; else RBPosition(+0x28).
void AnnounceRoadblock() {
    if (g_rb.flags & 0x100) {
        if (g_world.roadblock && g_world.roadblockSpikes > 1) {
            Speaker* s = CopInRB();
            if (!s) s = Role(2);
            if (s) RBApproach(s);
            else RBWarning();
        } else {
            RBPosition(g_rb.position);
        }
        g_rb.flags &= 0xEFFFFFFFu;
        return;
    }
    const bool busy = g_playingId == 77 || g_playingId == 78;   // DispRBReply / DispRBUpdate playing
    if (Rand01() > 0.5f && !busy) {
        Speaker* s = Active(false);
        if (!s) return;   // pending kept
        DispRBUpdate(s);
        PursuitApproaching(s);
    } else {
        RBWarning();
    }
    g_rb.flags &= 0xEFFFFFFFu;
}

// 0x71F1B0: the outcome after a dodge (0x40000), RBOutcomeTimer (speechtune +0x6C) after it.
void Outcome() {
    if (!(g_rb.flags & 0x40000)) return;
    const double f3 = g_now - g_rb.t18, f2 = g_now - g_rb.t14;   // since the dodge (+0x18) / the nail (+0x14, 0x700B50)
    const float T = mwspeech::kRBOutcomeTimer;
    unsigned& fl = g_rb.flags;
    if ((fl & 8) && (fl & 0x80) && T <= f3 && T <= f2) fl &= ~0x40000u;
    if ((fl & 8) && !(fl & 0x80) && T <= f3) fl &= ~0x40000u;
    if (fl & 0x40000) return;
    if (g_world.roadblock) {
        Speaker* s2 = Role(2);
        Speaker* s0 = Role(0);
        const int hits = g_world.roadblockDamaged, destroyed = g_world.roadblockDestroyed;   // IRoadBlock vt+0x28 / +0x2C (RoadblockFlow.cpp:308)
        if (hits < 1 && destroyed < 1 && !(fl & 0x80)) {
            bool sub = true;
            if (g_world.roadblockSpikes < 1) {
                if (Rand01() > 0.5f) {
                    DispSubRB();
                } else {
                    if (s2 && Rand01() > 0.5f) RBAverted(s2);
                    else ExtraRBAverted();
                    if (s0 && PursuitVoice(*s0)) { CallForRBSub(s0); sub = false; }
                }
            } else {
                ExtraRBAverted();
                if (s0 && PursuitVoice(*s0)) { CallForRBSub(s0); sub = false; }
            }
            if (sub) DispSubRB();
        } else if (!s2 || Rand01() <= 0.5f) {
            ExtraRBEngage((fl >> 4) & 1);
        } else {
            RBEngage(s2, (fl >> 4) & 1);
        }
        fl &= 0xEFFFFFFFu;
    }
    if ((fl & 0x88) && !(fl & 0x10000000)) { fl |= 0x20000; g_rb.t1c = g_now; }
}

// 0x71F410 (the flow's update after 0x71ED00).
void RunFlow() {
    if (!g_world.pursuit) return;   // state 999 (0x71F410: +0x138 is neither 2 nor 0x29A)
    const unsigned f = g_rb.flags;
    if ((f & 0x10000000) && !(f & 0x88)) {
        if (f & 2) {   // 0x71B170: a roadblock voice says it sees the suspect coming
            if (Speaker* s = Role(2)) { RBApproach(s); g_rb.flags &= 0xEFFFFFFFu; }
        } else if (f & 1) {
            AnnounceRoadblock();
        }
    }
    if (g_rb.flags & 0x40000) Outcome();
}

// ---- controller fields the strategy flow reads (0x993CC8; update 0x7215xx: 0x720850, 0x720DC0, 0x715820, 0x71CC80,
// 0x701090) ----
int g_mode = 2;               // +0x1D4
int g_state138 = 999;         // +0x138: 1 pursuit starting (Pursuit flow), 2 pursuit, 0x29A search, 999 off
int g_unitsLOS = 0;           // +0x148 (short): units in the pursuit that see the suspect
int g_unitsIn = 0;            // +0x1F0: units in the pursuit
float g_nearest = 65535.0f;   // +0x13C: the nearest unit in the pursuit
bool g_allAhead = false;      // +0x54 bit 5: every unit in the pursuit is ahead of the suspect (none counts too)
double g_engagedAt = 0;       // +0x218: the last update in mode 0
float g_sinceEngaged = 0;     // 0x720850's fVar5: seconds since +0x218 as the update began
int g_pursuits = 0;           // +0x158: player pursuits so far (0x704E70: +1 when +0x130 changes; only the ctor zeroes it)
double g_movedAt = 0;         // +0x214: when the suspect last went at MinSpeedConsideredStopped (0x71D080)
bool g_stopped = false;       // +0x54 bit 3: below it since +0x214
float g_blowDist = 0, g_blowDiff = 0;   // +0x1DC / +0x1E0: the last unit the suspect blew by (0x720DC0): its distance,
double g_blowAt = 0;                    // the speed difference, +0x1E4 when
float g_lastHeat = 1.0f;      // [0x9020A0]: the heat the last heat jump was said at (never reset in MW)
double g_lastNonMode0At = 0;  // +0x21C: the last update out of mode 0 (0x720850)
double g_lastMode0At = 0;     // +0x22C: the last update in mode 0 (or when the player pursuit went away)
float g_gap164 = 0;           // +0x164: seconds out of mode 0 before mode 0 came back (0x720850)
bool g_hitStarted = false;   // controller +0x54 bit 9: a hit already started this pursuit's lines
int g_stage1D8 = 5;           // +0x1D8: the search lines said (0x720850: 0..4; 5 none)
bool g_timeExpired = false;   // +0x54 bit 12: DispTimeExpired said

// 0x720850 (before the vehicle loop, so +0x148 is the last update's): no player pursuit -> 2; the suspect not in sight
// (IPursuit vt+0x34 0x433940 = not in sight and +0xE8 / +0xE9 clear; vt+0x28 0x433910 = in sight (seen within 7 s);
// vt+0x114 == 2 search) or no unit sees it (+0x148 == 0 and no helicopter +0xE0 vt+0x60 / vt+0x70) -> 1; units seeing,
// the helicopter or the pursuit's roadblock (0x704E00 = vt+0x3C 0x433980, +0x84) -> 0; else unchanged. With vt+0x28
// set, vt+0x34 is 0, so in U2 (no helicopter) mode 0 = in sight, not searching, a unit seeing. +0x138: the pursuit (re)starting from off or search is 1 until the Pursuit flow is idle (0x701090).
// U2 adaptation: the mod's pursuit end is 0x71CB10 (+0x138 = 1 in MW) and leaves +0x138 at 999, so a new pursuit (+0x130
// set) takes it to 1 and counts in +0x158. Mode 0 coming back sets +0x164 = the time since +0x22C. The search-mode part of
// 0x720850 is UpdateSearch (it needs the flows).
void UpdateMode() {
    if (!g_world.pursuit) g_state138 = 999;
    else if (g_state138 == 999) {
        ++g_pursuits;   // a new player pursuit (+0x130 changed, 0x704E70)
        g_state138 = 1;
    }
    double engagedAt = g_engagedAt;
    if (!g_world.pursuit) {
        if (g_mode != 2) { g_lastMode0At = g_now; g_mode = 2; }
    } else if (g_world.searching || !g_world.inSight || g_unitsLOS == 0) {   // 0x720850 (no helicopter in U2)
        g_mode = 1;
    } else {
        if (g_mode != 0) g_gap164 = float(g_now - g_lastMode0At);
        g_mode = 0;
    }
    {   // the same line as MWPursuitLog's `MW pursuit mode:` (flip-rate comparison, B87)
        static int lastMode = -12345, lastSeeing = -12345;
        if (g_mode != lastMode || g_unitsLOS != lastSeeing) {
            Log("speech: pursuit mode %d%s, units seeing %d, in sight %d, search %d", g_mode, g_mode != lastMode ? " (changed)" : "",
                g_unitsLOS, int(g_world.inSight), int(g_world.searching));
            lastMode = g_mode; lastSeeing = g_unitsLOS;
        }
    }
    if (g_mode == 0) { g_lastMode0At = g_now; g_engagedAt = g_now; }
    else g_lastNonMode0At = g_now;
    g_sinceEngaged = float(g_now - engagedAt);
}
// +0x140: seconds since +0x228 in mode 0 / 1 with a player pursuit, else -1 ([0x890DA8]).
float PursuitSeconds() { return (g_mode == 0 || g_mode == 1) ? g_world.pursuitTime : -1.0f; }
// 0x701510 (and the "intensity" word of 0x718850 / 0x718950 / 0x7189C0 / 0x718A30 / 0x718BE0 / 0x718D50 / 0x718F80):
// heat at HighIntensityMark (speechtune +0xB0) or the pursuit at PursuitDurationHighIntensity (+0x94).
bool HighIntensity() { return g_world.heat >= mwspeech::kHighIntensityMark || PursuitSeconds() >= mwspeech::kPursuitDurationHighIntensity; }
uint32_t Intensity() { return HighIntensity() ? 2u : 1u; }
// 0x7040C0: a native line is playing (GameSpeech 0x992230 +0x28 bit 3, or its stream 0x4BAC70 not idle).
bool SpeechBusy() { return chatter::Busy(); }

// 0x720DC0's counts (after the units' speakers are updated): +0x148, +0x1F0, +0x13C, +0x54 bit 5.
void CountUnits() {
    int los = 0, in = 0, ahead = 0;
    float nearest = 65535.0f;
    for (const auto& u : g_world.units) {
        if (!u.inPursuit) continue;
        if (u.sees) ++los;   // (cop iface vt+0x74 < 0.05: it saw the suspect at its last check)
        ++in;
        nearest = std::min(nearest, u.dist);
        if (u.ahead) ++ahead;
    }
    g_unitsLOS = los; g_unitsIn = in; g_nearest = nearest; g_allAhead = in == ahead;
}

// 0x715820: a speaker whose car is on a formation slot (vt+0x1AC, unlocked) joins +0xEC; one that isn't leaves it.
void UpdateFormationList() {
    for (const auto& s : g_speakers) {
        auto it = std::find(g_formationList.begin(), g_formationList.end(), s.serial);
        if (!s.inFormation) { if (it != g_formationList.end()) g_formationList.erase(it); }
        else if (it == g_formationList.end()) g_formationList.push_back(s.serial);
    }
}

// ---- speaker requests of the strategy flow and the vehicle join (vt 0x8B1FA0) and the dispatch ones (+0xD8) ----
void PrimaryEngage(const Speaker* s) { Request_("Setup_PrimaryEngage", {uint32_t(s->voice), s->classWord, s->callsign}, s); }   // vt+0x128 0x718720
// vt+0x90 0x718450 (mode 0 only): PIT bRandom(4) -> 0x20 / 0x40 / 0x10 / 8; BOX_IN / ROLLING_BLOCK / HERD bRandom <= 0.5 ->
// 4, else 2; other types none.
void SelfStrategy(const Speaker* s, int type) {
    if (g_mode != 0) return;
    uint32_t w;
    if (type == 1) { const unsigned r = RandN(4); w = r == 0 ? 0x20 : r == 1 ? 0x40 : r == 2 ? 0x10 : 8; }
    else if (type == 2 || type == 3 || type == 6) w = Rand01() <= 0.5f ? 4 : 2;
    else return;
    Request_("Setup_SelfStrategy", {uint32_t(s->voice), 2u, w}, s);
}
// vt+0xA0 0x7187C0: PIT 0x20, BOX_IN 4, ROLLING_BLOCK 2, HERD 0x10; other types none.
void InitStrategy(const Speaker* s, int type) {
    const uint32_t w = type == 1 ? 0x20 : type == 2 ? 4 : type == 3 ? 2 : type == 6 ? 0x10 : 0;
    if (w) Request_("RollingStrategy_InitStrategy", {uint32_t(s->voice), 2u, w}, s);
}
// vt+0xA4 0x718850 (this = the primary): direction from the primary's own slot offset (+0x68 x, +0x70 z): |z| >= |x| ->
// z > 0 ? 4 : 8, else x > 0 ? 1 : 2; then the unit's class mask and callsign.
void CallToPosition(const Speaker* p, const Speaker* unit) {
    const uint32_t dir = fabsf(p->slotAlong) >= fabsf(p->slotSide) ? (p->slotAlong > 0 ? 4u : 8u) : (p->slotSide > 0 ? 1u : 2u);
    Request_("RollingStrategy_CallToPosition", {uint32_t(p->voice), Intensity(), dir, unit->classWord, unit->callsign}, p);
}
void CallToPositionRem(const Speaker* s) { Request_("RollingStrategy_CallToPositionRem", {uint32_t(s->voice), Intensity()}, s); }   // vt+0xA8 0x718950
void StrategyExecute(const Speaker* s) { Request_("RollingStrategy_StrategyExecute", {uint32_t(s->voice), Intensity()}, s); }   // vt+0xAC 0x7189C0
void AnticipateSuccess(const Speaker* s) { Request_("Outcome_AnticipateSuccess", {uint32_t(s->voice)}, s); }   // vt+0xB4 0x718AA0
void AnticipateFail(const Speaker* s) { Request_("Outcome_AnticipateFail", {uint32_t(s->voice)}, s); }   // vt+0xB8 0x718AD0
void StrategyReset(const Speaker* s, bool f) { Request_("Outcome_StrategyReset", {uint32_t(s->voice), f ? 2u : 1u, Intensity()}, s); }   // vt+0xC0 0x718D50
void SuspectOutrun(const Speaker* s) { Request_("AnytimeEvents_SuspectOutrun", {uint32_t(s->voice), Intensity()}, s); }   // vt+0xC8 0x718F80
void LostVisual(const Speaker* s) { Request_("AnytimeEvents_LostVisual", {uint32_t(s->voice), Intensity()}, s); }   // vt+0xD4 0x718BE0
void IntentToRam(const Speaker* s) { Request_("AnytimeEvents_IntentToRam", {uint32_t(s->voice), Intensity()}, s); }   // vt+0xF8 0x718A30
// 0x7050D0 (MiscSpeech::IsVehicleTypeOK): the player's pvehicle (+0x168) VerbalType isn't 0 or Pagani (0x800000) and
// none of its parents is traffic / cops / tractors (0xDF9C02AC / 0xA9811B93 / 0x230EB710); U2: World.carTypeOK.
bool VehicleTypeOK() { return g_world.carTypeOK; }
// vt+0x12C 0x718DF0: only when 0x7050D0 passes.
void Bullhorn(const Speaker* s) { if (VehicleTypeOK()) Request_("Setup_Bullhorn", {uint32_t(s->voice)}, s); }
// vt+4 0x716E80: {voice, 1, speaker +0x34 + 1} (+0x34's writer isn't traced: taken as 0).
void Acknowledge(const Speaker* s) { Request_("Acknowledge", {uint32_t(s->voice), 1u, 1u}, s); }
// vt+0x94 0x7185D0: Setup_InitialCallForBU_MS {voice} with controller +0x54 bit 11 (an AI racer within AIRacerProximity,
// 0x720DC0: g_racerNear), else Setup_InitialCallForBU {voice, vt+0x78 (2)}.
void InitialCallForBU(const Speaker* s) {
    if (g_racerNear) Request_("Setup_InitialCallForBU_MS", {uint32_t(s->voice)}, s);
    else Request_("Setup_InitialCallForBU", {uint32_t(s->voice), 2u}, s);
}
// 0x7005B0: 1 / 2 / 4 / 0x20 / 0x40 -> 1, 8 -> 2, 0x10 -> 4, else 0.
uint32_t BackupWord(int p) { return (p == 1 || p == 2 || p == 4 || p == 0x20 || p == 0x40) ? 1u : p == 8 ? 2u : p == 0x10 ? 4u : 0u; }
void CallForBU(const Speaker* s, int p) { Request_("Backup_CallForBU", {uint32_t(s->voice), 2u, BackupWord(p)}, s); }   // vt+0x98 0x718640
void UnitBUReply(const Speaker* s) { Request_("Backup_UnitBUReply", {uint32_t(s->voice)}, s); }   // vt+0x9C 0x718760
// vt+0xEC 0x718790: a 16-byte block with only the voice set (no word used for the other three).
void NegativeBUReply(const Speaker* s) { Request_("Backup_NegativeBUReply", {uint32_t(s->voice)}, s); }
void BUReminder(const Speaker* s, int p) { Request_("Backup_BUReminder", {uint32_t(s->voice), 2u, BackupWord(p)}, s); }   // vt+0xF0 0x718690
void BUArrives(const Speaker* s) { Request_("Backup_BUArrives", {uint32_t(s->voice), s->classWord, s->callsign}, s); }   // vt+0xF4 0x7186E0
void CallForSwarming(const Speaker* s) { Request_("Backup_CallForSwarming", {uint32_t(s->voice)}, s); }   // vt+0x148 0x719A60
// 0x717090 on the dispatch speaker (+0xD8, voice 1): {1, granted ? 1 : 2, unit class mask, unit callsign, 2, param}.
void DispBackupReply(const Speaker* unit, bool granted, int p) {
    Speaker d{1, nullptr};
    Request_("Backup_DispBackupReply", {1u, granted ? 1u : 2u, unit->classWord, unit->callsign, 2u, uint32_t(p)}, &d);
}
// 0x7173E0 on +0xD8: {1, granted ? 1 : 2}.
void DispBackupUpdate(bool granted) { Speaker d{1, nullptr}; Request_("Backup_DispBackupUpdate", {1u, granted ? 1u : 2u}, &d); }
// 0x717860 on +0xD8: the backup ETA (IPursuit vt+0x120) in (10, 20) -> 1, (20, 40) -> 2, (40, 75) -> 4, (75, 100) -> 8,
// (100, 140) -> 0x10, over 140 -> 0x20; else no request.
void DispBUETA() {
    const float e = g_world.backupEta;
    const uint32_t b = (e > 10 && e < 20) ? 1 : (e > 20 && e < 40) ? 2 : (e > 40 && e < 75) ? 4 : (e > 75 && e < 100) ? 8 :
                       (e > 100 && e < 140) ? 0x10 : e > 140 ? 0x20 : 0;
    if (!b) return;
    Speaker d{1, nullptr};
    Request_("Backup_DispBUETA", {1u, b}, &d);
}
void SwarmingReply() { Request_("ExtraCops_SwarmingReply", {}, nullptr); }               // 0x71DBA0 (one uninitialised byte)
void SwarmingReplyFollow() { Request_("ExtraCops_SwarmingReplyFollow", {}, nullptr); }   // 0x71DBE0

// 0x71FA90 (a vehicle joins): class mask, kind 2 for the pursuit roadblock's car, else 0 (helicopters, kind 3, aren't
// ported). A non-roadblock car first takes over an unlocked speaker that is farther from the suspect (its class mask and
// callsign stay: that branch reads the new ones only for its early returns); else a new speaker 0x707900(voice, vehicle,
// class mask, 0x71D730(class mask)) (its vt+0x1C0 call speaks only with a count at +0x38, 0 in a new speaker). Then
// (0x71FE2A) in mode 0 / 1 with +0x138 == 2, for a car that isn't the roadblock's: bRandom > 0.5 -> BUArrives (vt+0xF4),
// else UnitBUReply (vt+0x9C).
void Join(const Unit& u) {
    const uint32_t cls = ClassWord(u.model);
    // NF10, 0x71FA90 (nfsmw SoundAI::AddNewCop): copcross takes no other unit's speaker while the pool has a voice; he gets
    // his own, 9 (Speech::Cross, voice kind 3). Every line of the flows is then his in that voice (it can be primary:
    // 0x700440). MW requests none of the seven Cross_* events of its bank (no code refers to them but their init 0x6FDF52..).
    const bool cross = u.model && !_stricmp(u.model, "copcross");
    Speaker* s = nullptr;
    if (!u.roadblockCar && (g_pool.empty() || !cross))
        for (auto& o : g_speakers)
            if (o.dist > u.dist && !FindSpeaker(u.car)) {
                Log("speech: voice %d moves from %p to %p (nearer)", o.voice, o.car, u.car);
                o.car = u.car; o.dist = u.dist; o.roadblockCar = false;
                s = &o;
                break;
            }
    if (!s) {
        const int v = TakeVoice(cross ? 3 : u.roadblockCar ? 2 : 0);
        if (v < 1) return;
        Speaker n{v, u.car, u.dist, false, u.sees, u.roadblockCar};   // (+0x35 0: vt+0x64(1) on the next update)
        n.speedMph = u.speedMph;
        n.classWord = cls;
        n.callsign = Callsign(cls);
        n.serial = ++g_serial;
        g_speakers.push_back(n);
        s = &g_speakers.back();
        Log("speech: speaker voice %d for %p%s (%s, class 0x%X, callsign 0x%X)", v, u.car, u.roadblockCar ? " (roadblock)" : "",
            u.model ? u.model : "?", s->classWord, s->callsign);
    }
    if ((g_mode == 0 || g_mode == 1) && !u.roadblockCar && g_state138 == 2) {
        if (Rand01() > 0.5f) BUArrives(s);
        else UnitBUReply(s);
    }
}

// 0x713310(speaker): a speaker in the pursuit with a pursuit voice (5, 4, 3, 2, 9) becomes primary; else it swaps voices
// with the first speaker holding 5 / 4 / 3 / 9, or with none takes bRandom(3) -> 3 / 4 / 5 (out of the pool). On a
// change while +0x138 == 2 the new primary says Setup_PrimaryEngage (vt+0x128). (0x712B70, the voice's add to a list at
// +4 after a re-roll, isn't ported: that list's reader isn't traced.) Returns 1 (0 only when the speaker's vehicle is
// gone, 0x4CCA50: the mod releases such speakers first).
bool SetPrimary(Speaker* p) {
    const Speaker* cur = Primary();
    if (cur && cur->voice == p->voice) return true;
    const auto become = [](Speaker* q) {
        if (g_primary == q->serial) return;
        g_primary = q->serial;
        Log("speech: primary speaker voice %d (%p)", q->voice, q->car);
        if (g_state138 == 2) PrimaryEngage(q);
    };
    if (p->inPursuit && PursuitVoice(*p)) { become(p); return true; }
    for (auto& o : g_speakers)
        if (o.voice == 5 || o.voice == 4 || o.voice == 3 || o.voice == 9) {
            std::swap(p->voice, o.voice);
            become(p);
            return true;
        }
    const unsigned r = RandN(3);
    p->voice = r == 0 ? 3 : r == 1 ? 4 : 5;
    g_pool.erase(std::remove(g_pool.begin(), g_pool.end(), p->voice), g_pool.end());
    become(p);
    return true;
}

// 0x71CC80 (after 0x715820): a speaker out of the pursuit with the voice of one in it is released; of two in the pursuit
// with one voice and different cars the farther is released; with no primary, or one out of the pursuit (or locked), the
// first speaker in the pursuit with a pursuit voice that sees the suspect (vt+0x70) becomes primary (Setup_PrimaryEngage
// while +0x138 == 2); a primary still out of the pursuit then goes through 0x713310.
void UpdatePrimary() {
    if (g_speakers.empty()) return;
    std::vector<int> in, out;
    for (const auto& s : g_speakers) (s.inPursuit ? in : out).push_back(s.serial);
    for (int n : out) {
        const Speaker* s = BySerial(n);
        for (int m : in)
            if (BySerial(m)->voice == s->voice) { Release(n, "voice taken by a unit in the pursuit"); break; }
    }
    for (size_t i = 0; i + 1 < in.size(); ++i)
        for (size_t j = i + 1; j < in.size(); ++j) {
            const Speaker* a = BySerial(in[i]);
            const Speaker* b = BySerial(in[j]);
            if (a->voice != b->voice || a->car == b->car) continue;
            if (b->dist <= a->dist) { Release(in[i], "same voice, farther"); in.erase(in.begin() + i); }
            else { Release(in[j], "same voice, farther"); in.erase(in.begin() + j); }
            j = in.size();   // (the outer pass looks at this position again)
            --i;
        }
    if (in.empty()) return;
    const Speaker* p = Primary();
    if (!p || !p->inPursuit)
        for (int n : in) {
            Speaker* s = BySerial(n);
            if (!PursuitVoice(*s) || !s->sees) continue;
            g_primary = n;
            Log("speech: primary speaker voice %d (%p)", s->voice, s->car);
            if (g_state138 == 2) PrimaryEngage(s);
            break;
        }
    if (Speaker* q = Primary()) if (!q->inPursuit) SetPrimary(q);
}

// 0x708390(0, 0): the speaker nearest to the suspect (vt+0x58), locked ones skipped (none are).
Speaker* Nearest() {
    Speaker* b = nullptr;
    for (auto& s : g_speakers) if (!b || s.dist < b->dist) b = &s;
    return b;
}
// The flow's lists of speakers (0x712180 / 0x713750): in the pursuit (vt+0x60), and with losToo seeing (vt+0x70). U2
// adaptation: MW sorts them by pointer (0x70FEB0 / 0x711930 compare the addresses) and takes the first; here the oldest.
std::vector<Speaker*> InPursuit(bool losToo) {
    std::vector<Speaker*> c;
    for (auto& s : g_speakers) if (s.inPursuit && (!losToo || s.sees)) c.push_back(&s);
    return c;
}
bool Queued(int id) {   // 0x709D00(id, 4): in one of the request lists
    for (const auto& r : g_queue) if (r.m->id == id) return true;
    return false;
}

// ---- "Strategy" speech flow (0x707EB0, vt 0x8B1EE0; update 0x704800 switches on +4) ----
struct StrategyFlow {
    int state = 0, prev = -1;            // +4 / +8 (0x707EB0: 0 / -1)
    int count = 0;                       // +0xC: lines said in state 4
    unsigned flags = 0;                  // +0x10: 1 one unit (self strategy), 2 backup denied
    float nearStart = 0, nearNow = 0;    // +0x14 / +0x18 (controller +0x13C)
    float speedStart = 0, speedNow = 0;  // +0x1C / +0x20 (+0x108)
    int formationCount = 0;              // +0x28 (+0xEC count)
    int type = 0;                        // +0x2C: the strategy type at the start (IPursuit vt+0x68)
    int backup = 0;                      // +0x30: the backup request's param
    double reminderAt = 0;               // +0x34: CallForBU / BUReminder last started (0x700940)
    uint32_t reminderWord = 0;           // +0x38: its third word
} g_st;

void SetState(int s) {   // vt+0xC 0x700680
    if (s == g_st.state) return;
    LogLimited("st " + std::to_string(g_st.state) + ">" + std::to_string(s), "speech flow: strategy %d -> %d (mode %d, units %d/%d, formation %d)",
               g_st.state, s, g_mode, g_unitsLOS, g_unitsIn, g_world.formation);
    g_st.prev = g_st.state;
    g_st.state = s;
}
void StrategyReset999() {   // vt+0x30 0x7008E0
    g_st.count = 0;
    SetState(-1);
    g_st.nearNow = g_st.nearStart = g_st.speedNow = g_st.speedStart = 0;
    g_st.formationCount = g_st.backup = g_st.type = 0;
    g_st.flags = 0;
    g_st.reminderAt = 0;
}

void StrategyState5();
// state 0, vt+0x24 0x704880
void StrategyState0() { if (g_mode == 0 || g_mode == 1) SetState(1); }
// state 1, vt+0x28 0x71A4B0: the strategy call. One unit in the pursuit (or none seeing) -> backup (param 0x20, state 4);
// under two seeing or two on formation slots -> the primary's SelfStrategy (flag 1); else its InitStrategy; then 0x14D.
void StrategyState1() {
    g_st.nearStart = g_nearest;
    g_st.speedStart = g_world.speedMph;
    if (g_mode == 2 || g_state138 != 2) { SetState(999); return; }
    Speaker* p = Primary();
    if (!p || SpeechBusy()) return;
    const auto list = InPursuit(false);
    if (list.size() == 1 || g_unitsLOS == 0) { g_st.backup = 0x20; SetState(4); return; }
    g_st.type = g_world.formation;
    if (g_unitsLOS < 2 || g_formationList.size() < 2) {
        if (p->inPursuit) SelfStrategy(p, g_st.type);   // (the helicopter branch: no +0xE0)
        g_st.flags |= 1;
    } else if (p->inPursuit) {
        InitStrategy(p, g_st.type);
        g_st.flags &= ~1u;
    }
    g_st.nearStart = g_nearest;
    SetState(0x14D);
}
// state 2, vt+0x38 0x714EE0: the suspect slipping away. Two or more units seeing -> 0x14D; one -> SuspectOutrun when it
// isn't ahead of the suspect and the nearest unit is at SuspectOutrunRange; none -> LostVisual from the first unit in the
// pursuit once NoLOSCommentaryTime has passed since the last mode-0 update (state 3).
void StrategyState2() {
    if (g_mode != 0 && g_mode != 1) { SetState(999); return; }
    if (!Primary() || SpeechBusy()) return;
    const auto seeing = InPursuit(true);
    if (seeing.size() > 1) { SetState(0x14D); return; }
    if (seeing.size() == 1) {
        if (!g_allAhead && g_nearest >= mwspeech::kSuspectOutrunRange) SuspectOutrun(seeing[0]);
        SetState(0x14D);
        return;
    }
    if (g_now - g_engagedAt < mwspeech::kNoLOSCommentaryTime) { SetState(0x14D); return; }
    const auto list = InPursuit(false);
    if (!list.empty()) LostVisual(list[0]);   // (unlocked; the helicopter's Spotter / LocationReport: no +0xE0)
    SetState(3);
}
// state 3, vt+0x3C 0x7048A0
void StrategyState3() { if (g_mode != 2) SetState(999); }
// state 4, vt+0x40 0x71E480: the backup call, once per entry (+0xC), then back to the previous state.
void StrategyState4() {
    if (g_mode == 2 || g_state138 != 2) { SetState(999); return; }
    if (!g_world.pursuit) return;
    if (!SpeechBusy() && g_st.count == 0) {
        const auto list = InPursuit(false);
        if (list.empty()) return;
        Speaker* s = list[0];
        const float eta = g_world.backupEta;
        const bool window = eta > 10.0f && eta < 200.0f;   // [0x8B0E78] / [0x8970CC]
        const bool denied = (g_st.flags & 2) != 0;
        if (g_played[161].count == 0 && !HighIntensity()) {   // 0x4CB460(0xA1): Setup_InitialCallForBU never played
            InitialCallForBU(s);
            if (!window || Rand01() <= 0.5f || denied) {
                DispBackupReply(s, !denied, g_st.backup);
                if (denied) NegativeBUReply(s);
            } else {
                DispBUETA();
            }
        } else if (g_played[67].count == 0 || g_unitsIn > 1) {   // 0x43 Backup_CallForBU
            CallForBU(s, g_st.backup);
            if (window && Rand01() > 0.5f && !denied) DispBUETA();
            else {
                DispBackupReply(s, !denied, g_st.backup);
                if (denied) NegativeBUReply(s);
            }
        } else if (g_played[73].count == 0 && !HighIntensity()) {   // 0x49 Backup_BUReminder
            if (g_now - g_st.reminderAt < mwspeech::kBURemindTime || int(g_st.reminderWord) != g_st.backup) CallForBU(s, g_st.backup);
            else BUReminder(s, int(g_st.reminderWord));
            if (window && Rand01() > 0.5f && !denied) DispBUETA();
            else DispBackupUpdate(!denied);
        } else {
            CallForSwarming(s);
            if (!denied) {
                DispBUETA();
                SwarmingReply();        // (no helicopter: its +0x210 line never)
                SwarmingReplyFollow();
            } else {
                DispBackupUpdate(!denied);
            }
        }
        ++g_st.count;
        return;
    }
    if (g_st.count == 0 || SpeechBusy()) return;
    g_st.count = 0;
    SetState(g_st.prev);
}
// state 5, vt+0x44 0x70D750: the primary calls each unit on a formation slot and not in position to it (CallToPosition,
// or CallToPositionRem while CallToPosition plays); the unit acknowledges while either plays (Acknowledge not queued).
void StrategyState5() {
    if (g_mode == 2 || g_state138 != 2) { SetState(999); return; }
    Speaker* p = Primary();
    if (!p) return;
    if (p->inPursuit) {
        for (auto& s : g_speakers) {
            if (!s.inFormation || !s.inPursuit || s.inPosition) continue;
            if (g_playingId == 84) CallToPositionRem(p);   // 0x709C80(0x54)
            else CallToPosition(p, &s);
            const int playing = g_playingId < 0 ? 0x108 : g_playingId;   // 0x70C420
            if ((playing == 84 || playing == 86) && !Queued(57)) Acknowledge(&s);
        }
        SetState(0x14D);
    }
}
// state 0x14D, vt+0x2C 0x714AA0: the monitor. Search -> 2; the strategy changed -> StrategyReset and 1; no collapse or goal
// phase yet -> a CallToPosition round (5) when a strategy has nobody on slots, Bullhorn from the units on slots, the
// suspect away (2), or backup (4) when units on slots dropped, the evade meter passes 0.25 or one unit is left; in the
// collapse / goal phase -> StrategyExecute / IntentToRam / state 5 and the outcome (1000), else a Bullhorn.
void StrategyState14D() {
    if (g_mode == 2) { SetState(999); return; }
    Speaker* p = Primary();
    if (!p || SpeechBusy()) return;
    if (g_mode == 1) { SetState(2); return; }
    const auto list = InPursuit(false);
    const size_t n = list.size();
    if (n == 0) { SetState(999); return; }
    if (n == 1) g_st.flags |= 1;
    const int type = g_world.formation;
    if (g_st.type == type || type == 4 || type == 7 || n < 2) {
        if (!g_world.collapsed && !g_world.goalPhase) {
            if (g_mode == 0) {
                if ((type == 1 || type == 2 || type == 3 || type == 6) && g_formationList.empty() && n > 1) { SetState(5); return; }
                for (const auto& s : g_speakers) if (s.inFormation) Bullhorn(&s);
                if (mwspeech::kSuspectOutrunRange < g_nearest) { SetState(2); return; }
            }
            const int fc = int(g_formationList.size());
            if (fc < g_st.formationCount || g_world.evadeMeter > 0.25f || n == 1) {   // [0x8910F0]
                g_st.formationCount = fc;
                g_st.backup = 0x20;
                SetState(4);
            } else {
                g_st.formationCount = fc;   // 0x702300 (+0xE8 vector)
            }
        } else {
            switch (type) {
                case 1:
                    if (n > 1) {
                        if (Rand01() <= 0.5f) StrategyExecute(p);
                        else if (Speaker* s = Nearest()) IntentToRam(s);
                        SetState(1000);
                    }
                    break;
                case 2:
                case 3:
                    if (n > 1) {
                        if (Rand01() <= 0.5f) StrategyState5();
                        else StrategyExecute(p);
                        SetState(1000);
                    }
                    break;
                case 5:
                    break;   // (the helicopter's SelfStrategy: no +0xE0)
                default:
                    if (Speaker* s = Nearest()) Bullhorn(s);
                    break;
            }
        }
    } else {
        StrategyReset(p, true);
        SetState(1);
    }
}
// state 1000, vt+0x34 0x70A4B0: the outcome. The nearest unit farther or the suspect faster than at the start -> close,
// seeing and every unit ahead -> StrategyReset (type changed?) else AnticipateFail; else (not a self strategy)
// AnticipateSuccess. Then 0x14D.
void StrategyState1000() {
    Speaker* p = Primary();
    if (!g_world.pursuit || !p || SpeechBusy()) return;
    g_st.nearNow = g_nearest;
    g_st.speedNow = g_world.speedMph;
    if (g_st.nearNow - g_st.nearStart > 0.0f || g_st.speedNow - g_st.speedStart > 0.0f) {
        if (g_nearest <= 50.0f && g_unitsLOS != 0 && g_allAhead) {   // [0x890DD0]
            StrategyReset(p, g_st.type != g_world.formation);
            SetState(0x14D);
            return;
        }
        AnticipateFail(p);   // (unlocked primary)
    } else if (!(g_st.flags & 1)) {
        AnticipateSuccess(p);
    }
    SetState(0x14D);
}

void RunStrategy() {   // 0x704800
    switch (g_st.state) {
        case -1: return;
        case 0: StrategyState0(); return;
        case 1: StrategyState1(); return;
        case 2: StrategyState2(); return;
        case 3: StrategyState3(); return;
        case 4: StrategyState4(); return;
        case 5: StrategyState5(); return;
        case 0x14D: StrategyState14D(); return;
        case 999: StrategyReset999(); return;
        case 1000: StrategyState1000(); return;
        default: SetState(0); return;
    }
}

// ---- speaker / dispatch requests of the Pursuit flow (vt 0x8B1FA0; dispatch +0xD8, vt 0x8B1E18 shares its first slots)
// and the heat jump ----
// 0x715B90: the least time since a speaker's last hit on the suspect (speakers with vt+0x1D0 > 0), else 65535.
float SinceLastHit() {
    float t = 65535.0f;   // [0x898864]
    for (const auto& s : g_speakers) if (s.hits > 0 && float(g_now - s.hitAt) < t) t = float(g_now - s.hitAt);
    return t;
}
// vt+0x80 0x717DC0: {voice, word, 1 + controller +0x54 bit 11 (Suspects), class mask, callsign}. Word: a hit
// within 5 s ([0x8B0E5C]) -> 0x10; no infraction (+0x1E8 < 1): high intensity -> 2; else bRandom > 0.5 with +0x14C > 0 ->
// 4 or +0x150 > 1000 -> 8 (both zeroed by 0x720850 in modes 0 / 1: never); else AttmptVehStp (0x9A), Spotter (0x3A) and
// 0xB2 never played -> 1, else 2. Infraction 1 / 2 -> intensity, 4 / 0x80 -> 8, 8 -> 0x10, 0x10 / 0x20 -> 4, 0x40 -> 2.
void AttmptVehStp(const Speaker* s) {
    uint32_t w = 0;   // (another infraction value leaves MW's word uninitialised)
    const int inf = g_world.infraction;
    if (SinceLastHit() < 5.0f) w = 0x10;
    else if (inf < 1) {
        if (HighIntensity()) w = 2;
        else {
            Rand01();   // (> 0.5: +0x14C / +0x150 are 0 here)
            w = (g_played[154].count < 1 && g_played[58].count < 1 && g_played[178].count < 1) ? 1 : 2;
        }
    } else if (inf == 1 || inf == 2) w = Intensity();
    else if (inf == 4 || inf == 0x80) w = 8;
    else if (inf == 8) w = 0x10;
    else if (inf == 0x10 || inf == 0x20) w = 4;
    else if (inf == 0x40) w = 2;
    Request_("Setup_AttmptVehStp", {uint32_t(s->voice), w, Suspects(), s->classWord, s->callsign}, s);
}
void DispGoAhead() { Speaker d{1, nullptr}; Request_("Setup_DispGoAhead", {1u}, &d); }   // 0x717500 on +0xD8
void SuspectConfirmed(const Speaker* s) { Request_("Setup_SuspectConfirmed", {uint32_t(s->voice), Suspects()}, s); }   // vt+0x138 0x718F30
void DriverHistory(const Speaker* s) { Request_("AnytimeEvents_DriverHistory", {uint32_t(s->voice), 2u}, s); }   // vt+0x20 0x717020
void InitPursuit(const Speaker* s) { Request_("Setup_InitPursuit", {uint32_t(s->voice), Suspects()}, s); }   // vt+0x88 0x718340
void SpotterWanted(const Speaker* s) { Request_("Setup_SpotterWanted", {uint32_t(s->voice)}, s); }   // vt+0x14C 0x719A90
void Spotter(const Speaker* s) { Request_("Setup_Spotter", {uint32_t(s->voice), Suspects()}, s); }   // vt+0x118 0x717FC0
void Unit911Reply(const Speaker* s) { Request_("AnytimeEvents_Unit911Reply", {uint32_t(s->voice)}, s); }   // vt+0x120 0x718060
void SpotterReply(const Speaker* s) { Request_("Setup_SpotterReply", {uint32_t(s->voice), Suspects()}, s); }   // vt+0x11C 0x718010
// vt+0x140 0x7199D0: its own speed (vt+0x68) over 80 ([0x891040]) -> 2, else 1.
void Spotted(const Speaker* s) { Request_("AnytimeEvents_Spotted", {uint32_t(s->voice), s->speedMph <= 80.0f ? 1u : 2u}, s); }
void Interrupt(const Speaker* s) { Request_("Interrupts_Interrupt", {uint32_t(s->voice), 1u}, s); }   // vt+0x18 0x716FC0
// vt+0x104 / +0x108 / +0x10C / +0x110 / +0x114 (0x719500 / 0x719580 / 0x7195D0 / 0x719670 / 0x719620): words 8 / 1 / 0x10 /
// 2 / 4, only once the pursuit (+0x140) is at MinPursuitDurationForBailouts (speechtune +0x58).
void Bailout(const Speaker* s, uint32_t w = 1) {
    if (mwspeech::kMinPursuitDurationForBailouts <= PursuitSeconds()) Request_("AnytimeEvents_Bailout", {uint32_t(s->voice), w}, s);
}
void FocusChange(const Speaker* s) { Request_("AnytimeEvents_FocusChange", {uint32_t(s->voice), Intensity()}, s); }   // vt+0x13C 0x719060
void HeatJump(const Speaker* s, uint32_t w) { Request_("AnytimeEvents_HeatJump", {uint32_t(s->voice), w}, s); }   // vt+0x24 0x717050
void DispJurisShift(uint32_t w) { Speaker d{1, nullptr}; Request_("AnytimeEvents_DispJurisShift", {1u, w}, &d); }   // 0x717820 on +0xD8
// 0x717190 on +0xD8: {1, 1 + controller +0x54 bit 11}.
void DispPursEscGen() { Speaker d{1, nullptr}; Request_("AnytimeEvents_DispPursEscGen", {1u, Suspects()}, &d); }
// 0x701170: the suspect's MW location is known (+0x1A8 zone 1..0x50 from 0x766130, +0x1A4 street from 0x7011E0, written
// by 0x71D080). U2 adaptation: those read MW's map tables, which U2 doesn't have: never known.
bool KnownLocation() { return false; }
// 0x7171E0 (DispPursuitEscalation {1, car class, observer word, racers, location x2, street}): with no known location it
// requests DispPursEscGen (0x717190) instead.
void DispPursuitEscalation() { if (!KnownLocation()) DispPursEscGen(); }
// vt+0x84 0x718150 (nfsmw EAXCop::VehicleReport): with a colour in the record (+0x230 +0) and 0x7050D0 passing:
// {voice, colour, VerbalType (+0x170 +0x40), speed, measurement}. Speed = +0x108 mph (x 1.60931 [0x8A0298] with km/h
// units, measurement 4, else 2) against 100 .. 300 step 20 (0x8B2660): under 100 -> 1 (over the speed limit) with
// measurement 1, else 2 << (bands passed - 1) and bRandom > 0.5 ([0x8B0E70]) makes the measurement 1 (generic).
void VehicleReport(const Speaker* s) {
    if (g_world.carColour == 0 || !g_world.carTypeOK) return;
    static const float kBands[11] = {100, 120, 140, 160, 180, 200, 220, 240, 260, 280, 300};
    float v = g_world.speedMph;
    uint32_t measurement = 2;
    if (g_world.kph) { measurement = 4; v *= 1.60931003f; }
    int n = 0;
    while (n < 11 && v >= kBands[n]) ++n;
    uint32_t speed = 1;
    if (n == 0) measurement = 1;
    else {
        if (Rand01() > 0.5f) measurement = 1;
        speed = 2u << (n - 1);
    }
    Request_("Setup_VehicleReport", {uint32_t(s->voice), g_world.carColour, g_world.carType, speed, measurement}, s);
}
// 0x7179B0 on +0xD8 (EAXDispatch::VehicleDescription): with a colour: {1, colour, VerbalType}. 0x717A10
// (NoVehicleDescription): {1}. The vinyl / custom paint lines (0x717A40 DispVehDescripVinyls {1, colour, type}, 0x717AA0
// DispCustPaint {1, type}) have no caller on PC; Setup_VehicleReportTag has no request function (only 0x83196B's
// registration).
void DispVehDescrip() {
    if (g_world.carColour == 0) return;
    Speaker d{1, nullptr};
    Request_("Setup_DispVehDescrip", {1u, g_world.carColour, g_world.carType}, &d);
}
void DispNoVehDescrip() { Speaker d{1, nullptr}; Request_("Setup_DispNoVehDescrip", {1u}, &d); }

// ---- B26 (2026-12-01): the civilian-hit 911 call (nfsmw SoundAI.cpp / EAXDispatch.cpp, PC addresses below) ----
bool g_disp911 = false;          // +0x54 bit 8 DISP911_ACTIVE (zeroed with +0x54 by 0x71CB10, ControllerReset)
int g_911Speaker = 0;            // [0x993F5C]: the MoreDetails speaker, answered by Unit911Reply
float g_smFw[3] = {0, 0, 0};     // +0x124 / +0x128 / +0x12C mSmoothedFWRoad (MW frame)
uint32_t g_playerDir = 0;        // mPlayerCurrent[0].direction (+0x1A4)
void (*g_onForce911)() = nullptr;
bool g_911Preview = false;       // debug preview (DB10): the report's completion does nothing
// SoundAI::CalcPlayerDirection(false) (nfsmw SoundAI.cpp:2356; from SyncPlayers): the larger of |x| / |z| of the
// smoothed forward picks east 4 / west 8 (x) or south 2 / north 1 (z); 0 until the same direction has held over 3 s.
// U2 adaptation: SyncPlayers' rate isn't traced; it runs on the 0.1 s task with 0x71D080.
uint32_t CalcPlayerDirection() {
    static uint32_t tracking = 0;
    static double since = 0;
    const float zmag = fabsf(g_smFw[2]), xmag = fabsf(g_smFw[0]);
    const uint32_t dir = xmag > zmag ? (g_smFw[0] > 0.0f ? 4u : 8u) : (g_smFw[2] > 0.0f ? 2u : 1u);
    if (dir != tracking) { tracking = dir; since = g_now; }
    return g_now - since > 3.0 ? dir : 0u;
}
// EAXDispatch::Report911 (0x717560) on +0xD8: {dispatch speaker, infraction, num_suspects 1 + +0x54 bit 11
// (Suspects), encounter 1, direction, location, region, address group}. Location / region from MiscSpeech::
// GetLocation (0x7018C0) of the last known road (+0x1C8), then the player's (+0x1A8, +0x1B0): U2 roads have no MW speech
// road id, so none (0); direction = last known (+0x1C4, set only with a road id: 0), the player's (+0x1A4 =
// CalcPlayerDirection), +0x1AC (road id only), else 1 << bRandom(4). Address group: region 1 college town -> 1, 2 / 4
// coastal -> 4, 8 city -> 2, other (here 0) -> 0x10 generic; bRandom(3) == 2 -> 0x10.
// U2 adaptation (named, user 2026-12-01): the sentence's place group (bank 339 / IDX 239, selected by the location and
// region words) names a Rockport street; Schedule leaves it out (speechseq skipParams), so the report runs "... last seen
// heading <direction>." straight into the respond clip.
void Report911(uint32_t infraction) {
    uint32_t dir = g_playerDir;
    if (dir == 0) dir = 1u << RandN(4);
    uint32_t group = 0x10;            // region 0: the switch's default
    if (RandN(3) == 2) group = 0x10;  // MW's draw, kept for the generator's sequence
    Speaker d{1, nullptr};
    Request_("AnytimeEvents_Disp911Report", {1u, infraction, Suspects(), 1u, dir, 0u, 0u, group}, &d);
}
// 0x71DA50: Setup_MoreDetails by the given speaker, else 3 + bRandom(4.0) ([0x8959E4] = 3, ftol 0x7C4B80); returns it.
int MoreDetails(int speaker) {
    if (speaker < 1) speaker = int(Rand01() * 4.0f + 3.0f);
    Speaker s{speaker, nullptr};
    Request_("Setup_MoreDetails", {uint32_t(speaker)}, &s);
    return speaker;
}
// 0x71DA00: AnytimeEvents_Unit911Reply by the given speaker, else 3 + bRandom(6.0).
void Unit911ReplyBy(int speaker) {
    if (speaker < 1) speaker = int(Rand01() * 6.0f + 3.0f);
    Speaker s{speaker, nullptr};
    Unit911Reply(&s);
}
// SoundAI::Force911State (0x70AD40): with the cop manager, cops enabled and the perp: +0x54 |= 0x100, perp vt+0x58
// Set911CallTime(Lifetime911), cop manager vt+0x2C LockoutCops(false) (the last two: g_onForce911, pursuit.cpp).
void Force911State() {
    if (!g_world.copsEnabled) return;
    g_disp911 = true;
    Log("speech: 911 report said -> Force911State (DISP911_ACTIVE)");
    if (g_onForce911) g_onForce911();
}
// 0x71D080's 911 part (0x71D5F0..0x71D6A1) and its tail (0x71D6A6..0x71D725): no pursuit (+0x138 kInactive), DISP911_ACTIVE
// clear, cops enabled and either free roam (is_Roaming) with the 911 requirement, or a race (not roaming; U2's races have
// none of MW's no-911 / D-Day flags 0x5FBD20 / 0x5FBE70) whose cop lockout (ICopMgr vt+0x38) has between 0 and 20 s
// ([0x890968], [0x894B64]) left: somebody reports the street race 40 s in ->
// Report911(IsHighIntensity 0x701510 ? Possible_Wanted 2 : Generic_Speeder 1), every update while it holds (the queued
// request is refreshed). Then mSmoothedFWRoad = 0.9 x it + 0.1 x the unit linear velocity ([0x899124], [0x890CD4]).
// U2: the velocity goes to MW's frame as wroad::ToMW (MW x = -y, y = z, z = x).
void Update911() {
    const World& w = g_world;
    const bool wanted = w.racing ? w.lockout > 0.0f && w.lockout < 20.0f : w.req911;
    static bool raceSaid = false;
    if (!w.racing || w.lockout <= 0.0f) raceSaid = false;
    else if (wanted && !raceSaid && !w.pursuit && !g_disp911 && w.copsEnabled) {
        raceSaid = true;
        Log("speech: the race is reported (cop lockout %.1f s left, nearest opponent %.0f m, suspects %u)", w.lockout, w.racerDist, Suspects());
    }
    if (!w.pursuit && !g_disp911 && w.copsEnabled && wanted) { g_911Preview = false; Report911(HighIntensity() ? 2u : 1u); }
    float v[3] = {-w.playerVel[1], w.playerVel[2], w.playerVel[0]};
    const float L = sqrtf(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
    for (int i = 0; i < 3; ++i) g_smFw[i] = g_smFw[i] * 0.9f + (L > 0.0f ? v[i] / L : 0.0f) * 0.1f;
    g_playerDir = CalcPlayerDirection();
}
// Not ported (all return before requesting in U2): vt+0x8C LocationReport (0x718390) needs a known location; vt+0xC4
// SuspectBehaviour needs +0x150 at MinHavocForSuspectBehavior (0x720850 zeroes +0x150 in modes 0 / 1, the only modes
// this flow speaks in).

// 0x71D080 (the controller's suspect update): +0x214 / +0x54 bit 3 (the suspect stopped) and the heat jump: once the
// pursuit (+0x140) is past 5 s ([0x8B0E5C]) and +0x138 isn't 1, heat (MW car heat) passing a mark of 0x8B0E80 above the
// last one said ([0x9020A0]: 2 -> 1, 3 -> 2, 4 -> 4, 5 -> 8) is said in mode 0 / 1: bRandom <= 0.5 by a random unit in the
// pursuit (0x7153B0; no helicopter), else by dispatch; then bRandom > 0.5 adds DispJurisShift (heat in [3, 4) -> 1, at 5
// -> 2).
void UpdateSuspect() {
    if (mwspeech::kMinSpeedConsideredStopped <= g_world.speedMph) { g_stopped = false; g_movedAt = g_now; }   // speechtune +0x8C
    else if (!g_stopped) { g_movedAt = g_now; g_stopped = true; }
    const float heat = g_world.heatF;
    if (g_state138 == 1 || !(5.0f < PursuitSeconds()) || !(g_lastHeat < heat)) return;
    static const float kMark[4] = {2.0f, 3.0f, 4.0f, 5.0f};
    static const uint32_t kWord[4] = {1u, 2u, 4u, 8u};
    for (int i = 3; i >= 0; --i) {
        if (!(g_lastHeat < kMark[i] && kMark[i] <= heat)) continue;
        Log("speech: heat jump %.2f (mark %.0f, last %.2f)", heat, kMark[i], g_lastHeat);
        g_lastHeat = heat;
        if (g_mode != 0 && g_mode != 1) break;
        if (Rand01() <= 0.5f) { if (Speaker* u = Active(false)) HeatJump(u, kWord[i]); }
        else { Speaker d{1, nullptr}; HeatJump(&d, kWord[i]); }
        if (Rand01() <= 0.5f) break;
        if (heat >= 3.0f && heat < 4.0f) DispJurisShift(1);   // [0x8959E4] / [0x890E98]
        else if (heat >= 5.0f) DispJurisShift(2);
        break;
    }
}
// 0x720DC0 for each speaker: a unit behind the suspect (not ahead, as 0x720DC0's own test) and slower is remembered as
// a blow-by once BlowbyInterval (speechtune +0x38) has passed since the last; a nearer one that is slower by more than
// 0.75 of the suspect's speed ([0x891050]) replaces it at once.
void TrackBlowby(const Speaker& s, bool ahead) {
    const float v = g_world.speedMph;
    if (mwspeech::kBlowbyInterval < g_now - g_blowAt && s.speedMph < v && !ahead) {
        g_blowDist = s.dist; g_blowDiff = v - s.speedMph; g_blowAt = g_now;
    }
    if (s.dist < g_blowDist && s.speedMph < v && !ahead && v * 0.75f < v - s.speedMph) {
        g_blowDist = s.dist; g_blowDiff = v - s.speedMph; g_blowAt = g_now;
    }
}
float StoppedFor() { return float(g_now - g_movedAt); }   // (now - +0x214)

// ---- "Pursuit" speech flow (0x71E370, vt 0x8B1EBC; update 0x71E3F0 switches on +4, message handler 0x71A420) ----
struct PursuitFlow {
    int state = 0, prev = -1;   // +4 / +8 (0x71E370: 0 / -1)
    int count = 0;              // +0xC
    int how = 6;                // +0x10: how the pursuit began (1 a unit hit, 2 blow-by, 4 race, 6 the rest; 0 / 3 / 5)
    int spotter = 0;            // +0x14: the speaker that made the spotter call (serial)
    bool restoreVoice = false;  // +0x18: set by 0x7007B0 (a hit starting the pursuit): state 2 gives the speaker back +0x1A
    bool lineSet = false;       // +0x19: AttmptVehStp with word 0x10 requested (0x71A420) or playing (0x7007B0)
    int attemptVoice = 0;       // +0x1A (short): the voice that said AttmptVehStp
} g_pf;

void PSetState(int s) {   // vt+0xC 0x700680
    if (s == g_pf.state) return;
    Log("speech flow: pursuit %d -> %d (mode %d, how %d, units %d/%d, pursuits %d)", g_pf.state, s, g_mode, g_pf.how,
        g_unitsLOS, g_unitsIn, g_pursuits);
    g_pf.prev = g_pf.state;
    g_pf.state = s;
}
// vt+0x14 0x700780: +0x14 cleared, state -1 then 0, +0xC 0, +0x10 6.
void PursuitFlowReset() {
    g_pf.spotter = 0;
    PSetState(-1);
    g_pf.state = 0;
    g_pf.count = 0;
    g_pf.how = 6;
}
// 0x708390(1, 1): the speaker nearest the suspect among those that see it.
Speaker* NearestSeeing() {
    Speaker* b = nullptr;
    for (auto& s : g_speakers) if (s.sees && (!b || s.dist < b->dist)) b = &s;
    return b;
}
// The +0x14 speaker (its voice: vt+0x30).
Speaker* SpotterSpeaker() { return g_pf.spotter ? BySerial(g_pf.spotter) : nullptr; }
// 0x709C80 / 0x6FF320(id): the sequence is the one playing.
bool PlayingId(int id) { return g_playingId == id; }
// The test 0x71E3F0 repeats after its first lines: the suspect stopped for MinTimeConsideredStopped (speechtune +0x90)
// and the pursuit didn't begin with a hit (1) or 5 -> state 7.
bool StoppedBranch() {
    if (mwspeech::kMinTimeConsideredStopped <= StoppedFor() && g_pf.how != 1 && g_pf.how != 5) {
        g_pf.count = 0;
        PSetState(7);
        return true;
    }
    return false;
}

void ReInitPursuit(const Speaker* s);
// state 1, 0x719B30: once the pursuit is PursuitInitDelay (speechtune +0x74) old, how it began: a blow-by (a unit within
// RangeForSpotterBranch, passed SpeedDiffForBlowby faster within BlowbyInterval, the suspect at 35 mph [0x89105C], not
// every unit ahead) -> 2; controller +0x54 bit 8 -> 0 (writer untraced: never); a race ([0x91E000] +0x1968 and
// 0x5FBE70; U2 pursuits aren't MW races: never) -> 4; a unit's hit within 10 s ([0x8B0E78]) -> 1. Then 0 -> 5, 1 / 5 / 6
// -> 2, 2 -> 3, else 4. No speakers (or mode 2) -> reset (vt+0x14).
void PursuitState1() {
    if (g_mode == 2 || g_speakers.empty()) { PursuitFlowReset(); return; }
    if (!g_world.pursuit || !(mwspeech::kPursuitInitDelay <= PursuitSeconds())) return;
    if (g_blowDist < mwspeech::kRangeForSpotterBranch && mwspeech::kSpeedDiffForBlowby <= g_blowDiff &&
        g_now - g_blowAt < mwspeech::kBlowbyInterval && 35.0f <= g_world.speedMph && !g_allAhead)
        g_pf.how = 2;
    if (SinceLastHit() < 10.0f && g_pf.how != 4) g_pf.how = 1;
    switch (g_pf.how) {
        case 0: PSetState(5); return;
        case 1: case 5: case 6: PSetState(2); return;
        case 2: PSetState(3); return;
        default: PSetState(4); return;
    }
}
// state 2: the stop attempt. The nearest speaker with a pursuit voice (or made primary by 0x713310) says AttmptVehStp,
// becomes primary if there is none, dispatch says DispGoAhead; not after a hit (1 / 5) its VehicleReport; not 5:
// the second pursuit -> SuspectConfirmed, a later one -> DriverHistory from a random unit in the pursuit (from dispatch when
// that is the same car) and +0x10 = 3. With +0x10 3 on entry (the suspect found again, 0x720850) the speaker says
// ReInitPursuit (vt+0xE8) instead. With +0x18 (0x7007B0) a speaker other than the one holding +0x1A's voice swaps voice,
// class mask and callsign with it (vt+0x198 0x7003E0). After them: stopped -> 7, else silence -> 999.
void PursuitState2() {
    if (g_mode == 2) { PSetState(8); return; }
    if (g_mode == 3) { PSetState(9); return; }
    if (g_pf.count == 0) {
        Speaker* p = Nearest();
        if (!p || !(PursuitVoice(*p) || SetPrimary(p))) { PSetState(0); return; }   // (vt+0x1A0: no speaker is locked)
        if (g_pf.how == 3) { ReInitPursuit(p); ++g_pf.count; return; }
        if (g_pf.restoreVoice) {
            if (g_pf.attemptVoice > 0 && p->voice != g_pf.attemptVoice)
                for (auto& q : g_speakers)
                    if (q.voice == g_pf.attemptVoice) {
                        std::swap(p->voice, q.voice); std::swap(p->classWord, q.classWord); std::swap(p->callsign, q.callsign);
                        break;
                    }
            g_pf.restoreVoice = false;
        }
        AttmptVehStp(p);
        g_pf.attemptVoice = p->voice;
        if (!g_primary) SetPrimary(p);
        DispGoAhead();
        if (g_pf.how != 1 && g_pf.how != 5) VehicleReport(p);   // 0x719DE2 vt+0x84
        if (g_pf.how == 5) { PSetState(999); return; }
        if (g_pursuits > 1) {
            if (g_pursuits < 3) SuspectConfirmed(p);
            else if (Speaker* q = Active(false)) {
                if (q->car == p->car) { Speaker d{1, nullptr}; DriverHistory(&d); }
                else DriverHistory(q);
            }
            g_pf.how = 3;
        }
        ++g_pf.count;
        return;
    }
    if (StoppedBranch()) return;
    if (!SpeechBusy() && g_pf.count != 0) { PSetState(999); g_pf.count = 0; }
}
// state 3: the spotter call after a blow-by. High intensity or the infraction 0x40 -> the nearest speaker says
// SpotterWanted, else Spotter; bRandom > 0.5 its VehicleReport (0x719FFD vt+0x84); dispatch Acknowledge (bRandom <= 0.5) or
// DispGoAhead; the nearest speaker answers Unit911Reply when there is no spotter or it has another voice. After them:
// stopped -> 7; silence -> units seeing -> 5, else the spotter's LostVisual and 6.
void PursuitState3() {
    if (g_mode == 2) { PSetState(8); return; }
    if (g_mode == 3) { PSetState(9); return; }
    if (g_mode != 0 && g_mode != 1) return;
    if (g_pf.count == 0) {
        Speaker* s = Nearest();
        if (!s) return;
        g_pf.spotter = s->serial;
        if (g_world.heat >= mwspeech::kHighIntensityMark || mwspeech::kPursuitDurationHighIntensity <= PursuitSeconds() ||
            g_world.infraction == 0x40)
            SpotterWanted(s);
        else
            Spotter(s);
        if (Rand01() > 0.5f) VehicleReport(s);
        if (Rand01() <= 0.5f) { Speaker d{1, nullptr}; Acknowledge(&d); }   // +0xD8 vt+4 0x716E80
        else DispGoAhead();
        Speaker* q = Nearest();
        const Speaker* sp = SpotterSpeaker();
        if (q && (!sp || q->voice != sp->voice)) Unit911Reply(q);
        ++g_pf.count;
        return;
    }
    if (StoppedBranch()) return;
    if (SpeechBusy()) return;
    if (g_unitsLOS > 0) { PSetState(5); g_pf.count = 0; return; }
    if (Speaker* sp = SpotterSpeaker()) LostVisual(sp);
    PSetState(6);
    g_pf.count = 0;
}
// state 4: DispPursuitEscalation (a known location) or DispPursEscGen; with a colour and 0x7050D0 passing DispVehDescrip
// (0x71A1A0). Then silence -> 999.
void PursuitState4() {
    if (g_pf.count != 0) {
        if (!SpeechBusy()) { PSetState(999); g_pf.count = 0; }
        return;
    }
    if (KnownLocation()) DispPursuitEscalation();
    else DispPursEscGen();
    if (g_world.carColour > 0 && VehicleTypeOK()) DispVehDescrip();
    ++g_pf.count;
}
// state 5: engaged (mode 0, else 6). The nearest speaker that sees the suspect, made primary (0x713310) unless +0x10 is
// 4, speaks when +0x10 is 0 or the spotter has another voice: SpotterReply (not every unit ahead, a pursuit voice) or
// Spotted; with +0x10 not 0, dispatch then says DispPursuitEscalation (bRandom > 0.5 and a known location) or
// DispPursEscGen. After them: stopped -> 7, else silence -> 999.
void PursuitState5() {
    if (g_pf.count != 0) {
        if (StoppedBranch()) return;
        if (!SpeechBusy()) { PSetState(999); g_pf.count = 0; }
        return;
    }
    if (g_mode != 0) { PSetState(6); return; }
    Speaker* p = NearestSeeing();
    if (p && SetPrimary(p) && g_pf.how != 4) {
        const Speaker* sp = SpotterSpeaker();
        if (g_pf.how == 0 || (sp && sp->voice != p->voice)) {
            if (!g_allAhead && PursuitVoice(*p)) SpotterReply(p);
            else Spotted(p);
        }
        if (g_pf.how != 0) {
            if (Rand01() > 0.5f && KnownLocation()) DispPursuitEscalation();
            else DispPursEscGen();
        }
    }
    ++g_pf.count;
}
// state 6, 0x704740: the units lost the suspect. Mode 2 -> 8, 3 -> 9; units seeing -> 5; after a line, silence -> reset
// (vt+0x14) and 0.
void PursuitState6() {
    if (g_pf.count == 0) {
        if (g_mode == 2) { PSetState(8); return; }
        if (g_mode == 3) { PSetState(9); return; }
        if (g_unitsLOS > 0) { PSetState(5); g_pf.count = 0; return; }
    }
    if (SpeechBusy() || g_pf.count == 0) return;
    PursuitFlowReset();
    PSetState(0);
    g_pf.count = 0;
}
// state 7, 0x70A200: the suspect stopped. While AttmptVehStp / Spotter / SpotterReply / DispGoAhead plays and the suspect
// has been stopped over 1 s ([0x89096C]) or is under 10 mph ([0x8B0E78]) the primary says Interrupt; once stopped for
// MinTimeConsideredStopped it says Interrupt again and the flow goes to 999; nothing to say -> -1.
void PursuitState7() {
    if (g_mode == 2) { PSetState(8); return; }
    if (g_mode == 3) { PSetState(9); return; }
    Speaker* p = Primary();
    if (g_pf.count == 0) {
        if ((PlayingId(154) || PlayingId(58) || PlayingId(59) || PlayingId(174)) &&
            (1.0f < StoppedFor() || g_world.speedMph < 10.0f) && p) {
            Interrupt(p);
            ++g_pf.count;
        }
    } else if (mwspeech::kMinTimeConsideredStopped <= StoppedFor() && p) {
        Interrupt(p);
        PSetState(999);
        g_pf.count = 0;
        return;
    }
    if (g_pf.count == 0) { PSetState(-1); g_pf.count = 0; }
}
// state 8, 0x71A390: no player pursuit: a random unit says Bailout; -1, then reset (vt+0x14).
void PursuitState8() {
    if (Speaker* s = Active(false)) Bailout(s);
    PSetState(-1);
    PursuitFlowReset();
}
// state 9, 0x71A3D0: another pursuit (mode 3; U2 has one): the nearest unit's FocusChange, DispPursuitEscalation, reset.
void PursuitState9() {
    if (Speaker* s = Nearest()) FocusChange(s);
    DispPursuitEscalation();
    PSetState(-1);
    PursuitFlowReset();
}
// state 999, 0x70A380: the closing lines. At 60 mph ([0x894ED8]) with +0x10 6 the primary says InitPursuit; below high
// intensity, not after a hit, LocationReport (not ported: no location); SuspectBehaviour (+0x150 is 0 here). After them,
// silence -> -1 (idle) and +0x14 cleared.
void PursuitState999() {
    if (g_pf.count == 0) {
        Speaker* p = Primary();
        const int h = g_pf.how;
        if (60.0f <= g_world.speedMph && p && h != 2 && h != 0 && h != 4 && h != 3 && h != 5 && h != 1) InitPursuit(p);
        ++g_pf.count;
        return;
    }
    if (SpeechBusy()) return;
    PSetState(-1);
    g_pf.count = 0;
    g_pf.spotter = 0;
}

void RunPursuitFlow();
// ---- search mode (0x720850's +0x138 0x29A part, 0x71F6E0) ----
void LostSuspect(int voice) {   // 0x71D960: {voice (< 1: bRandom(6.0) truncated), intensity}, no speaker
    if (voice < 1) voice = int(Rand01() * 6.0f);
    Speaker v{voice, nullptr};
    Request_("AnytimeEvents_LostSuspect", {uint32_t(voice), Intensity()}, &v);
}
// 0x717420 on +0xD8: {1, location x2 (0x7018C0 of +0x1C8 / +0x1A8 / +0x1B0), street (+0x1C4 / +0x1A4 / +0x1AC, else 1 <<
// bRandom(4))}. U2 adaptation: no MW location: the location words stay 0 (MW leaves them uninitialised) and MW's data has
// no sample for them, so the request doesn't resolve.
void DispBreakAway() {
    Speaker d{1, nullptr};
    Request_("AnytimeEvents_DispBreakAway", {1u, 0u, 0u, 1u << RandN(4)}, &d);
}
void DispTimeExpired() { Speaker d{1, nullptr}; Request_("AnytimeEvents_DispTimeExpired", {1u}, &d); }   // 0x717530 on +0xD8
// 0x71DC00 .. 0x71DCA0: one uninitialised byte, no word used.
void ExtraCops(const char* name) { Request_(name, {}, nullptr); }
// vt+0xD8 0x718C50 / vt+0xE8 0x718090.
void RegainVisual(const Speaker* s) { Request_("AnytimeEvents_RegainVisual", {uint32_t(s->voice), Intensity()}, s); }
// 0x718090: out of mode 0 under TimeConsideredLostNoLOS (speechtune +0x7C) -> Spotted when vt+0x1E4 (+0x3E, units seeing
// up to this one in 0x720DC0's loop) is not 0, else RegainVisual; longer -> ReInitPursuit {voice, +0x164 at 30 s
// [0x894D58] ? 2 : 1, 1 + controller +0x54 bit 11}.
void ReInitPursuit(const Speaker* s) {
    if (g_gap164 < mwspeech::kTimeConsideredLostNoLOS) {
        if (s->seenUpTo != 0) Spotted(s);
        else RegainVisual(s);
        return;
    }
    Request_("Setup_ReInitPursuit", {uint32_t(s->voice), 30.0f <= g_gap164 ? 2u : 1u, Suspects()}, s);
}
// 0x70E570: every request list cleared.
void ClearRequests() { g_queue.clear(); }
// 0x71F6E0(0): the units lost the suspect: requests cleared; no unit seeing it (0x404FF0 vt+4, taken as the unit's
// sight) -> LostSuspect from [0x992264]'s voice; dispatch DispBreakAway; +0x138 = 0x29A, +0x1D8 = 0, +0x54 bit 9 cleared.
void EnterSearch() {
    ClearRequests();
    const bool sees = std::any_of(g_world.units.begin(), g_world.units.end(), [](const Unit& u) { return u.sees; });
    if (!sees) LostSuspect(g_lastVoice);
    DispBreakAway();
    Log("speech: search mode (+0x138 0x29A)");
    g_state138 = 0x29A;
    g_stage1D8 = 0;
    g_hitStarted = false;   // +0x54 bit 9
}
// 0x720850 after the mode: limits f2 = TimeConsideredLostNoLOS + PursuitInactivityTimer[0] (5 s) and f3 = ... + [1]
// (153 s), against the time since +0x218 as the update began.
//  - +0x138 0x29A, mode 0 again with +0x164 < f3: +0x138 = 1, +0x1D8 = 5, +0x54 bits 9 / 12 cleared, requests cleared,
//    the Pursuit flow to state 2 with +0x10 = 3 (unless +0x54 bit 8, taken as clear), then 0x704AD0 on the +0x20C flow
//    (not ported: that flow isn't).
//  - +0x138 2, mode 1 / 2 over f2 and the pursuit in search (IPursuit vt+0x114 == 2, the mod's search mode) with units
//    joined (vt+0x20 = AIPursuit +0x148) -> 0x71F6E0(0).
//  - +0x138 0x29A, mode 1 / 2 within (f2, f3), no line playing, the same search test -> the search lines by +0x1D8: 0
//    QuadrentForming (1); 1: bRandom <= 0.5 -> 2 and bRandom(3) SuspectPossiblyGone / QuadrentMoving / OtherLead, else 3
//    and PossibleSuspect; 3 WrongSuspect (4); else 4. Otherwise, with no player pursuit or one in search with no unit
//    joined: +0x1D8 4 and no player pursuit -> requests cleared, DispTimeExpired, 5 (once, +0x54 bit 12); over f3 ->
//    0x71CB10(0).
void MoodSpottedAgain();
void UpdateSearch() {
    const float f2 = mwspeech::kTimeConsideredLostNoLOS + mwspeech::kPursuitInactivityTimer0;
    const float f3 = mwspeech::kTimeConsideredLostNoLOS + mwspeech::kPursuitInactivityTimer1;
    const float t = g_sinceEngaged;
    if (g_state138 == 0x29A && g_mode == 0 && g_gap164 < f3) {
        Log("speech: suspect found again after %.1f s (+0x164)", g_gap164);
        g_state138 = 1;
        g_stage1D8 = 5;
        g_timeExpired = false;
        g_hitStarted = false;
        ClearRequests();
        g_pf.how = 3;
        PSetState(2);
        MoodSpottedAgain();   // (0x704AD0)
    }
    const bool p = g_world.pursuit;
    const bool search = p && g_world.searching;
    const bool lost = g_mode == 1 || g_mode == 2;
    if (g_state138 == 2 && lost && f2 < t && (!p || (search && g_world.unitsJoined > 0))) { EnterSearch(); return; }
    if (g_state138 != 0x29A) return;
    if (lost && f2 < t && t < f3 && !SpeechBusy() && (!p || (search && g_world.unitsJoined > 0))) {
        switch (g_stage1D8) {
            case 0: ExtraCops("ExtraCops_QuadrentForming"); g_stage1D8 = 1; break;
            case 1:
                if (Rand01() <= 0.5f) {
                    g_stage1D8 = 2;
                    const unsigned r = RandN(3);
                    ExtraCops(r == 0 ? "ExtraCops_SuspectPossiblyGone" : r == 1 ? "ExtraCops_QuadrentMoving" : "ExtraCops_OtherLead");
                } else {
                    g_stage1D8 = 3;
                    ExtraCops("ExtraCops_PossibleSuspect");
                }
                break;
            case 3: ExtraCops("ExtraCops_WrongSuspect"); g_stage1D8 = 4; break;
            default: g_stage1D8 = 4; break;
        }
        return;
    }
    if (lost && (!p || (search && g_world.unitsJoined == 0))) {
        if (g_stage1D8 == 4 && !p && !g_timeExpired) {
            ClearRequests();
            DispTimeExpired();
            g_stage1D8 = 5;
            g_timeExpired = true;
        } else if (f3 < t) {
            ControllerReset(true);
        }
    }
}

// ---- B59: the pursuit music mood machine (MW perp +0x20C, vtable 0x8B1F4C; Update 0x71F4A0) ----
// States 0 (0x71B1A0), 1 (0x71B4E0: units close / collapsed), 2 (0x71B740: fast), 3 (0x704B30: unseen / slow), 333
// (0x14D: waiting for PathFinder's part, 0x700E10), 999 (ending, 0x700ED0), -1 off. SetState (0x704C00) posts the
// PFEATrax code of the state's part (10..13, 14) unless that part plays; the state is adopted from PartUpdate (0x704A20:
// part index 4 -> 0, 1 -> 1, 3 -> 2, 2 -> 3, else 999). I (+0x28) is the PathFinder controller ("Control" = ftol(I x 127)).
// U2 adaptations: times are the mod's seconds (MW: 4000 Hz ticks x 0.00025); +0x220 (the suspect's own hard crash, the
// collision callback 0x71B990's non-unit case) isn't ported (no U2 event: taken as long ago, kNever); +0x138 == 999
// (0x700F70, busted) is the mod's bust flag (the mod's +0x138 goes to 999 at every pursuit end); the mood needs this
// controller, so it runs only with CopChatter on (pursuit.cpp posts the start code 0x11 itself otherwise).
struct Mood {
    int state = -1, prev = -1;     // +0x04 / +0x08
    int locked = 0;                // +0x0C: 1 from SetState until the state's minimum time has passed
    bool first = true;             // +0x10: Init's first start (code 0x11 after 0.5 s)
    double stateAt = 0;            // +0x18
    double boostAt = 0;            // +0x1C: state 2's last x 1.15
    double swapAt = 0;             // +0x20
    float secs = 0;                // +0x24: seconds since +0x18
    float I = 0;                   // +0x28
    float cops = 0, seeing = 0, speed = 0, dist = 0;   // +0x2C..+0x38 (moving averages)
    int part = -1;                 // +0x3C: the last PartUpdate index
    bool intro = true;             // +0x40
    float top = 160.0f;            // +0x44: the suspect's top speed in mph
    float sinceSwap = 0;           // +0x48
    bool swapping = false;         // +0x4C
};
Mood g_mood;
bool g_moodBusted = false;   // (+0x138 = 999 by 0x700F70)
// The mood stops updating at the outcome: the 0.1 s task 0x721560 skips everything (0x701090 and its mood Update
// included) once +0x54 bit 7 is set (busted, 0x700F70), and after an escape the pursuit's controller is gone (MW logs
// 2026-12-09: the mood holds state 1 / 333 with its elapsed time frozen until the sting part begins). Only the part
// callback (0x704A20: part index 0 -> 999) and the ending state's reset (0x700ED0 -> 0x700F00, state -1) still run:
// MW's mood reached -1 within 12 ms of the sting part (22:53:45.160 / 22:58:58.442).
bool g_moodFrozen = false;
constexpr float kNever = 65535.0f;

void MoodSmooth(float x) { g_mood.I = std::min(std::max(g_mood.I * 0.99f + x * 0.01f, 0.0f), 1.0f); }   // 0x700DB0
// 0x715B90: seconds since a unit last hit the suspect (speakers with hits > 0: min of now - +0x54), 65535 without.
float SinceUnitHit() {
    float best = kNever;
    for (const auto& s : g_speakers) if (s.hits > 0) best = std::min(best, float(g_now - s.hitAt));
    return best;
}
float SinceEngaged() { return float(g_now - g_engagedAt); }   // +0x218
bool MoodSearch() { return g_world.pursuit && g_world.searching; }   // IPursuit vt+0x114 == 2

void MoodReset() {   // 0x700F00
    g_mood.stateAt = 0; g_mood.secs = g_mood.I = g_mood.cops = g_mood.seeing = g_mood.speed = g_mood.dist = 0;
    g_mood.swapping = false; g_mood.intro = true; g_mood.state = -1;
}
void MoodSetState(int n) {   // 0x704C00
    Mood& m = g_mood;
    if (n == m.state) return;
    if (m.state != 333) m.prev = m.state;
    m.state = 333; m.stateAt = g_now; m.locked = 1;
    int code = -1;
    if (n == 0) { if (m.part != 4) code = 0xA; }
    else if (n == 1) { if (m.part != 1) code = 0xB; }
    else if (n == 2) { if (m.part != 3) code = 0xC; }
    else if (n == 3) { m.speed = 0; if (m.part != 2) code = 0xD; }
    else if (n == 999) { if (m.part != 5 && m.part != 6 && m.part != 7 && !g_moodBusted) code = 0xE; }
    Log("music mood: %d -> %d (code %d, part %d, I %.2f)", m.prev, n, code, m.part, m.I);
    if (code >= 0) music::PostCode(code);
}
void MoodPartUpdate(int part) {   // 0x704A20
    Mood& m = g_mood;
    m.part = part;
    static const int kState[10] = {999, 999, 1, 3, 2, 0, 999, 999, 999, 999};   // jump table 0x704AA4 (part + 1)
    if (part + 1 < 0 || part + 1 > 9) return;
    const int s = kState[part + 1];
    if (m.state != s) m.prev = m.state;
    m.state = s;
    Log("music mood: PartUpdate %d -> state %d", part, s);
}
void MoodSwap() {   // 0x700E80
    music::Swap();
    g_mood.swapAt = g_now; g_mood.swapping = true;
    MoodSetState(333);
}
void MoodState0() {   // 0x71B1A0
    Mood& m = g_mood;
    const bool search = MoodSearch();
    if (search || !(m.secs < 30.0f || m.intro)) m.locked = 0;
    if (m.sinceSwap > 600.0f) { MoodSwap(); return; }
    MoodSmooth(m.dist < 32.0f ? 1.0f : 0.0f);
    MoodSmooth(kNever < 2.5f ? 1.0f : m.I);   // (+0x220)
    MoodSmooth(SinceUnitHit() < 2.5f ? 1.0f : m.I);
    if (m.intro) m.I = m.I > 0.0f ? std::min(m.I, 0.5f) : 0.0f;
    if (g_mode == 2) { MoodSetState(999); return; }
    if (m.intro && !search) {
        if (m.secs <= 30.0f && g_state138 != 2) return;
        m.intro = false; m.I = 1.0f; m.stateAt = g_now;
    }
    const float v = g_world.speedMph;
    if (v < m.top * 0.125f && g_world.collapsed) { m.I = 0.86f; MoodSetState(1); return; }
    if (v < m.top * 0.125f && g_mode == 1 && SinceEngaged() > 4.0f && kNever > 4.0f) { MoodSetState(3); return; }
    if (m.locked == 0 && g_mode != 2) {
        if (search) { MoodSetState(v < m.top * 0.35f ? 3 : 2); return; }
        if (m.speed < m.top * 0.125f && g_mode == 1) { MoodSetState(3); return; }
        if (m.speed > m.top * 0.5f) { MoodSetState(2); return; }
        if (m.dist < 32.0f) { MoodSetState(1); m.I = 0.35f; }
    }
}
void MoodState1() {   // 0x71B4E0
    Mood& m = g_mood;
    if (m.secs >= 45.0f) m.locked = 0;
    if (g_mode == 2) { MoodSetState(999); return; }
    const float v = g_world.speedMph;
    if (v < m.top * 0.125f && g_world.pursuitMeter > 0.5f && HighIntensity()) m.I = 1.0f;
    else {
        if (m.I >= 0.93f) m.I = 0.8f;
        MoodSmooth(v < m.top * 0.375f ? 0.86f : 0.0f);
        MoodSmooth(kNever < 2.5f ? 0.86f : m.I);   // (+0x220)
        MoodSmooth(SinceUnitHit() < 2.5f ? 0.86f : m.I);
    }
    if ((g_mode == 1 || MoodSearch()) && SinceEngaged() > 4.0f) { MoodSetState(v < m.top * 0.35f ? 3 : 2); m.I = 1.0f; return; }
    if (m.locked == 0 && (m.speed > m.top * 0.5f || SinceEngaged() > 5.0f || m.secs > 90.0f)) { MoodSetState(0); m.I = 0.65f; }
}
void MoodState2() {   // 0x71B740
    Mood& m = g_mood;
    if (m.secs >= 45.0f) m.locked = 0;
    if (m.sinceSwap > 600.0f) { MoodSwap(); return; }
    MoodSmooth(m.speed > m.top * 0.5f ? 1.0f : 0.0f);
    const float hit = SinceUnitHit();
    if (!(kNever >= 2.0f && hit >= 2.0f)) m.I = 0.25f;   // (+0x220 first)
    if (kNever > 10.0f && hit > 10.0f && g_world.speedMph > m.top * 0.8f && g_now - m.boostAt > 10.0) { m.I *= 1.15f; m.boostAt = g_now; }
    if (g_mode == 2) { MoodSetState(999); return; }
    if (g_world.speedMph < m.top * 0.125f && g_world.collapsed) { MoodSetState(1); return; }
    if (m.speed < m.top * 0.125f && (g_mode == 1 || MoodSearch())) { MoodSetState(3); return; }
    if (m.locked == 0 && m.secs > 90.0f) MoodSetState(0);
}
void MoodState3() {   // 0x704B30
    Mood& m = g_mood;
    if (m.secs >= 5.0f) m.locked = 0;
    if (g_mode == 2) { MoodSetState(999); return; }
    MoodSmooth(m.speed > 10.0f ? 1.0f : 0.0f);
    if (g_mode == 0) {
        if (g_nearest <= 50.0f) MoodSetState(1);
        else { MoodSetState(0); m.I = 0.8f; }
        return;
    }
    if (m.speed > m.top * 0.45f) MoodSetState(2);
}
// 0x704AD0, from 0x720850 when the search ends (+0x138 0x29A -> 1): states 2 / 3 -> 1 (I 0.5) within 50 m of a unit,
// else 0 (I 0.8); state 0 -> I 1.
void MoodSpottedAgain() {
    Mood& m = g_mood;
    if (m.state == 2 || m.state == 3) {
        if (g_nearest <= 50.0f) { MoodSetState(1); m.I = 0.5f; }
        else { MoodSetState(0); m.I = 0.8f; }
    } else if (m.state == 0) m.I = 1.0f;
}
void MoodUpdate() {   // 0x71F4A0
    Mood& m = g_mood;
    int part;
    // (PartUpdate messages: 0x4B6360 sends the mood's PartUpdate (0x4AE340, +0x10 = index) only for a part in the theme's
    // table, `cmp esi,-1; je 0x4B63A3`; the other message it sends is the 0x20-byte kind, not the mood's)
    while (music::TakePart(part)) if (part != -1) MoodPartUpdate(part);
    if (music::TakeInteractiveDone()) MoodReset();       // (InteractiveDone 0x700D80 -> Reset)
    if (!music::Audible()) { if (m.state != -1) MoodReset(); return; }
    if (g_moodFrozen) {   // (0x721560: +0x54 bit 7 / controller gone)
        if (m.state == 999 && !(m.part > 4 && m.part < 8)) { MoodReset(); Log("music mood: 999 -> -1 (part %d, after the outcome)", m.part); }
        return;
    }
    if (m.state != -1) {
        m.secs = float(g_now - m.stateAt);
        m.sinceSwap = float(g_now - m.swapAt);
        m.cops = m.cops * 0.97f + float(g_formationList.size()) * 0.03f;
        m.seeing = m.seeing * 0.97f + float(g_unitsLOS) * 0.03f;
        m.speed = m.speed * 0.95f + g_world.speedMph * 0.05f;
        m.dist = m.dist * 0.97f + (g_nearest > 0.0f ? g_nearest : m.dist) * 0.03f;
    }
    if (m.state == 333) {   // 0x700E10
        if (m.first && m.secs > 0.5f) { m.first = false; music::PostCode(0x11); m.swapAt = g_now; }
        if (m.swapping) m.swapAt = g_now;
    } else if (m.state == 0) MoodState0();
    else if (m.state == 1) MoodState1();
    else if (m.state == 2) MoodState2();
    else if (m.state == 3) MoodState3();
    else if (m.state == 999) { if (!(m.part > 4 && m.part < 8)) MoodReset(); }   // 0x700ED0
    if (m.swapping && m.state != 333 && m.state != 999 && m.state != -1) m.swapping = false;
    if (m.state != -1) music::SetIntensity(int(m.I * 127.0f));   // "Control" (ftol)
}

// ---- a unit's speaker joining / leaving the pursuit (vt+0x64 0x709FE0), the status lines (0x71C930), the arrest ----
// vt+0x100 0x719450: {voice, other ? 2 : 1, intensity}.
void UnitDisabled(const Speaker* s, bool other) {
    Request_("AnytimeEvents_UnitDisabled", {uint32_t(s->voice), other ? 2u : 1u, Intensity()}, s);
}
void BailoutDeny(const Speaker* s) { Request_("AnytimeEvents_BailoutDeny", {uint32_t(s->voice)}, s); }   // vt+0x124 0x719550
// 0x708470(speaker): a speaker on a formation slot (vt+0x1AC) bailing out, with other speakers and mode not 2: every
// other pursuit voice says BailoutDeny.
void BailoutDenials(const Speaker& b) {
    if (!b.inFormation || g_speakers.size() < 2 || g_mode == 2) return;
    for (const auto& o : g_speakers) if (PursuitVoice(o) && o.voice != b.voice) BailoutDeny(&o);
}
// 0x709D80(speaker): its requests lose their speaker (+0xC cleared).
void DropSpeakerRequests(void* car) {
    for (auto& r : g_queue) if (r.speaker == car) r.speaker = nullptr;
}
// vt+0x64 0x709FE0 (+0x35). Leaving: 2 s ([0x890D3C]) after its last leave, its requests dropped (0x709D80), only when it
// was on a formation slot or in position (+0x3C / +0x3D): fewer than 2 world hits -> destroyed: the nearest speaker that
// sees the suspect says UnitDisabled (other = its voice differs; none: this one, other 0); health under
// MinHealthForCommentary (speechtune +0x9C) -> Bailout 0x10; else Bailout 1; 2 or more -> Bailout 2 and +0x48 = 0; then
// in mode 0 / 1 0x708470. (Locked speakers, vt+0x104 Bailout 8: none are.) Joining while +0x138 is 0x29A / 2: seeing
// the suspect -> RegainVisual (bRandom <= 0.5) or Spotted; else with +0x138 2, mode not 2 and a pursuit roadblock that
// isn't its car -> BUArrives (bRandom <= 0.5) or UnitBUReply.
void SetInPursuit(Speaker& s, bool in) {
    if (s.inPursuit == in) return;
    s.inPursuit = in;
    if (!in) {
        if (g_now - s.leftAt < 2.0) return;
        DropSpeakerRequests(s.car);
        if (!s.inFormation && !s.inPosition) return;
        s.leftAt = g_now;
        if (s.worldHits < 2) {
            if (s.destroyed) {
                Speaker* p = NearestSeeing();
                if (!p) UnitDisabled(&s, false);
                else UnitDisabled(p, p->voice != s.voice);
                return;
            }
            if (s.health < mwspeech::kMinHealthForCommentary) { Bailout(&s, 0x10); return; }
            Bailout(&s, 1);
        } else {
            Bailout(&s, 2);
            s.worldHits = 0;
        }
        if (g_mode == 0 || g_mode == 1) BailoutDenials(s);
        return;
    }
    if (g_state138 != 0x29A && g_state138 != 2) return;
    if (s.sees) {
        if (Rand01() <= 0.5f) RegainVisual(&s);
        else Spotted(&s);
        return;
    }
    if (g_state138 == 2 && g_mode != 2 && g_world.roadblock && !s.roadblockCar) {
        if (Rand01() <= 0.5f) BUArrives(&s);
        else UnitBUReply(&s);
    }
}
// vt+0xE4 0x7194D0 / 0x717140 on +0xD8: {1, the primary's class mask, callsign}.
void PursuitUpdateRep(const Speaker* s) { Request_("AnytimeEvents_PursuitUpdateRep", {uint32_t(s->voice)}, s); }
void DispPursuitUpdate(const Speaker* p) {
    Speaker d{1, nullptr};
    Request_("AnytimeEvents_DispPursuitUpdate", {1u, p->classWord, p->callsign}, &d);
}
// 0x71C930 (the controller update after 0x701090, while no line plays: +0xF8, the time since GameSpeech +0x40, over 0):
// in mode 0 with a primary and +0x138 not 1: DispPursuitUpdate (0x63) when not queued and the pursuit past 60 s
// ([0x894ED8]); within NoLOSCommentaryTime of mode 0, PursuitUpdateRep (0x64) when it and LocationReport (0x9E) aren't
// queued and past 60 s (LocationReport instead with a known location, +0x1F4 >= 0 and bRandom <= 0.5); else LostVisual
// (no helicopter); LocationReport queued while DispPursuitUpdate plays -> PursuitUpdateRep.
void PursuitStatus() {
    Speaker* p = Primary();
    if (g_mode != 0 || !p || g_state138 == 1) return;
    if (!Queued(99) && 60.0f < PursuitSeconds()) DispPursuitUpdate(p);
    if (g_now - g_engagedAt < mwspeech::kNoLOSCommentaryTime) {
        if (!Queued(100) && !Queued(158) && 60.0f < PursuitSeconds()) PursuitUpdateRep(p);   // (!KnownLocation())
    } else {
        LostVisual(p);
    }
    if (Queued(158) && PlayingId(99)) PursuitUpdateRep(p);
}

// ---- the collision callback 0x71B990 (controller +0x48, vt 0x8B24A8): a unit's contact with the suspect ----
void InterruptRam(const Speaker* s) { Request_("Interrupts_InterruptRam", {uint32_t(s->voice)}, s); }           // vt+0x10 0x716F60
void InterruptRamHigh(const Speaker* s) { Request_("Interrupts_InterruptRamHigh", {uint32_t(s->voice)}, s); }   // vt+0x14 0x716F90
// vt+0x178 RE 0x7199A0, +0x17C HO 0x719910, +0x180 SS 0x719970, +0x184 TB 0x719940: {voice, word}.
void InterruptRamType(const Speaker* s, int type, uint32_t w) {
    const char* n = type == 1 ? "Interrupts_InterruptRam_RE" : type == 3 ? "Interrupts_InterruptRam_TB" :
                    type == 5 ? "Interrupts_InterruptRam_HO" : "Interrupts_InterruptRam_SS";
    Request_(n, {uint32_t(s->voice), w}, s);
}
// 0x7007B0 (Pursuit flow): AttmptVehStp playing with word 0x10 -> +0x10 = 1, +0x19; with +0x19 -> 0; else +0x18 set,
// +0xC = 0 -> 1.
bool PursuitFlowHit() {
    if (g_playingId == 154 && g_playingWords.size() > 1 && g_playingWords[1] == 0x10) { g_pf.how = 1; g_pf.lineSet = true; }
    if (g_pf.lineSet) return false;
    g_pf.restoreVoice = true;
    g_pf.count = 0;
    return true;
}
float Dot3(const float* a, const float* b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
float Len3(const float* a) { return sqrtf(Dot3(a, a)); }
}  // namespace

// 0x71B990, the unit-suspect part (0x71BEF0 .. 0x71C910). The pursuit not engaged yet (+0x138 1, +0x54 bit 9 clear, the
// Pursuit flow's +0x10 not 4 / 1 / 5, 0x7007B0): requests cleared, the playing line stopped, the unit's hit counted
// (vt+0x1CC), +0x10 = 1 and the Pursuit flow run in state 2, bit 9. Then the ram type from both bodies' forward (vt+0x34)
// and half extents (vt+0x4C) and the contact point relative to each (x side, z forward): headings within 0.7 ([0x89107C])
// of each other: side by side (|x| over 0.75 [0x891050] of both half widths) -> SS (7) when the unit's speed along the
// normal isn't above the suspect's; else the suspect's front (z >= 0.75 half length) on the unit's rear (z <= -0.75
// [0x8ABABC]) with the suspect faster -> RE (1); crossing (within -0.7 [0x8B21E8] .. 0.7): the suspect's front (z >= 0.7)
// -> TB (3), the unit's front -> 2 (no own line); opposite: the suspect faster along the normal -> HO (5). Then (the
// unit's speaker, not a roadblock car hit, no prop (0x38B38226 / 0x54B10E38 / 0x2E149EAC), suspect not airborne, +0x54
// bit 10 clear): the hit counted (vt+0x1CC); +0x138 not 1 / 999, the unit not destroyed and in the pursuit: intensity I
// = the closing speed in PlayerSmashSpeedRange (speechtune +8 / +0xC, mph x 0.44703 [0x890958]) clamped to 0..1: 0.15
// ([0x8910EC]) < I < 0.5 -> the type's line (word 1); 0.5 < I < 0.75 -> bRandom >= 0.67 ([0x8B1D84]) InterruptRam, else
// the type's line (word 2, InterruptRam for 2 / 8); over 0.75 InterruptRamHigh.
// U2 adaptations: U2 has no contact event: the mod's impact detection supplies the unit, the contact point = the middle
// of the two cars, the normal = the direction between them and the closing speed = both closing speeds along it (MW's
// +0x5C / +0x6C, untraced); bodies from the CarTypeInfo half extents and the body rows. Props, airborne and +0x54 bit 10
// (the Observer flow's 0x71EA00 case 0x71, not ported) taken as clear; the 0x7131C0 Observer events aren't ported.
void UnitContact(const Contact& c) {
    if (!g_ready) return;
    Speaker* s = FindSpeaker(c.unit);
    if (!s) return;
    if (g_state138 == 1 && !g_hitStarted && g_pf.how != 4 && g_pf.how != 1 && g_pf.how != 5 && PursuitFlowHit()) {
        ClearRequests();
        chatter::StopAll();   // (GameSpeech vt+0x48)
        s->hits++; s->hitAt = g_now;
        g_pf.how = g_pf.how == 4 ? 5 : 1;
        PSetState(2);
        RunPursuitFlow();
        g_hitStarted = true;
        Log("speech: a hit starts the pursuit's lines (0x71B990)");
    }
    float cp[3], ra[3], rb[3], n[3];
    for (int i = 0; i < 3; ++i) { cp[i] = (c.unitPos[i] + c.suspectPos[i]) * 0.5f; n[i] = c.unitPos[i] - c.suspectPos[i]; }
    const float nl = Len3(n);
    if (nl < 1e-3f) return;
    for (float& v : n) v /= nl;
    for (int i = 0; i < 3; ++i) { ra[i] = cp[i] - c.unitPos[i]; rb[i] = cp[i] - c.suspectPos[i]; }
    const float ax = Dot3(ra, c.unitSide), az = Dot3(ra, c.unitFwd), bx = Dot3(rb, c.suspectSide), bz = Dot3(rb, c.suspectFwd);
    const float nA = fabsf(Dot3(n, c.unitVel)), nB = fabsf(Dot3(c.suspectVel, n));
    const float d = Dot3(c.unitFwd, c.suspectFwd);
    int type = 8;
    if (d >= 0.7f) {
        if (fabsf(ax) > c.unitHalf[0] * 0.75f && fabsf(bx) > c.suspectHalf[0] * 0.75f) {
            if (nA > nB) return;
            type = 7;
        } else {
            if (bz < c.suspectHalf[1] * 0.75f) return;
            if (az > c.unitHalf[1] * -0.75f) return;
            if (!(Len3(c.unitVel) < Len3(c.suspectVel))) return;
            type = 1;
        }
    } else if (d > -0.7f) {
        bool cl = false;
        if (bz >= c.suspectHalf[1] * 0.7f) { cl = true; type = 3; }
        if (az >= c.unitHalf[1] * 0.7f) type = 2;
        if (!cl) return;
    } else {
        if (nB <= nA) return;
        type = 5;
    }
    if (c.roadblockCar) return;
    s->hits++; s->hitAt = g_now;   // vt+0x1CC
    if (g_state138 == 1 || g_state138 == 999 || s->destroyed || !s->inPursuit) return;
    const float k = 0.44703f;   // [0x890958]
    const float lo = mwspeech::kPlayerSmashSpeedRange0 * k, hi = mwspeech::kPlayerSmashSpeedRange1 * k;
    const float I = std::min(1.0f, std::max(0.0f, (c.closing - lo) / (hi - lo)));
    Log("speech: unit %p rammed: type %d, intensity %.2f", c.unit, type, I);
    if (0.15f < I && I < 0.5f) {
        if (type == 1 || type == 3 || type == 5 || type == 7) InterruptRamType(s, type, 1);
    } else if (0.5f < I && I < 0.75f) {
        if (Rand01() >= 0.67f) InterruptRam(s);
        else if (type == 1 || type == 3 || type == 5 || type == 7) InterruptRamType(s, type, 2);
        else InterruptRam(s);
    } else if (0.75f < I) {
        InterruptRamHigh(s);
    }
}
namespace {

// ---- "Observer" flow (+0x204, ctor 0x71FEC0, vt 0x8B259C): its update 0x71E8A0, parts ported ----
unsigned g_obsFlags = 0;   // +0x4C: 0x20 LostVisual / LostSuspect said, 0x40 BullhornArrest requested this update
// vt+0x134 0x718E60: only when 0x7050D0 passes.
void BullhornArrest(const Speaker* s) { if (VehicleTypeOK()) Request_("Arrest_BullhornArrest", {uint32_t(s->voice), Intensity()}, s); }
void SuspectOutrunLine(const Speaker* s) { SuspectOutrun(s); }   // vt+0xC8 0x718F80
// EAXCop::SuspectRollover (PC 0x70A760): CollWorld_Flip {voice, intensity}; EAXCop::SuspectUTurn (PC 0x70A840):
// SuspectUTurn {voice, IsHighIntensity ? High : Normal}.
// EAXCop vt+0x18C: CollWorld_Air {voice, intensity}.
void SuspectAir(const Speaker* s, uint32_t intensity) { Request_("AnytimeEvents_CollWorld_Air", {uint32_t(s->voice), intensity}, s); }
void SuspectRollover(const Speaker* s, uint32_t intensity) { Request_("AnytimeEvents_CollWorld_Flip", {uint32_t(s->voice), intensity}, s); }
void SuspectUTurn(const Speaker* s) { Request_("AnytimeEvents_SuspectUTurn", {uint32_t(s->voice), Intensity()}, s); }
// nfsmw Observer::AssessFlippage: with units seeing (NumCopsWithLOS), the suspect upside down (rigid body up vector
// below the horizontal) for FlipTimeForCommentary (speechtune 1 s) -> the closest speaker with LOS (FindClosestCop(true,
// true) = 0x708390(1, 1)) says CollWorld_Flip, High above SpeedThreshFlyFlipIntensity (100 mph), else Normal. (Asked on
// each Observer update while it lasts, as MW; the sequence's Interval / expiry gates repeat it.)
double g_tFlipped = 0;   // Observer mT_flipped
// Observer::NotifyAirborne (0x70A6E0): with units seeing (+0x148), the predicted height at MinHeightAirborne (speechtune
// +0x84, 0.5 m) or more and the air time at HangTimeForCommentary (+0x3C, 0.9 s) or more -> the closest speaker with LOS
// (0x708390(1, 1)) says CollWorld_Air (vt+0x18C), High (2) from SpeedThreshFlyFlipIntensity (+0x70, 100 mph) up, else 1.
// MW calls it from the jump trigger 0x479F80 while an Observer exists ([0x993CC8] +0x204): the mod's pursuit speech.
void AirborneNotice(float maxHeight, float airTime) {
    Log("speech: Observer airborne: height %.2f m, air time %.2f s, %d units seeing, %.0f mph", maxHeight, airTime, g_unitsLOS,
        g_world.speedMph);
    if (g_unitsLOS <= 0 || maxHeight < mwspeech::kMinHeightAirborne || airTime < mwspeech::kHangTimeForCommentary) return;
    if (Speaker* c = NearestSeeing()) SuspectAir(c, g_world.speedMph < mwspeech::kSpeedThreshFlyFlipIntensity ? 1u : 2u);
}
void AssessFlippage() {
    if (g_unitsLOS <= 0) return;
    const bool flipped = g_world.playerUpZ < 0.0f;   // (MW: upVec.y < 0, y up)
    static bool s_wasFlipped = false;   // (diagnostic, live23: the user's flips gave no line)
    if (flipped != s_wasFlipped) {
        s_wasFlipped = flipped;
        Log("speech: Observer flip %s (up.z %.2f, %d units seeing, %.0f mph)", flipped ? "started" : "ended", g_world.playerUpZ, g_unitsLOS, g_world.speedMph);
    }
    if (!flipped) g_tFlipped = g_now;
    if (flipped && g_now - g_tFlipped >= mwspeech::kFlipTimeForCommentary)
        if (Speaker* c = NearestSeeing()) SuspectRollover(c, g_world.speedMph > mwspeech::kSpeedThreshFlyFlipIntensity ? 2u : 1u);
}
// nfsmw Observer::Assess180 with CalcFWVec_Road_Car (dot of the car's forward with its drive-to nav's forward): under
// 0.7 starts tracking (UTurn: the dot, the road direction fw0, the start position); each update the dot falls counts a
// data point, a rise ends the tracking; at -0.7 or less with MinContigFramesFor180 (12) points within MaxRangeFor180
// (50 m) of the start -> UTurnResult; then, the car still turned (forward . fw0 <= -0.7) for MaxTimeFor180 (5 s) since,
// the closest speaker with LOS says SuspectUTurn. Without units seeing the tracking clears. U2 adaptation: with no road
// under the car (the nav invalid) the update is skipped (MW's player always has a drive-to nav).
enum { kTrackUTurn = 1, kTrackUTurnResult = 2 };
unsigned g_tracking = 0;            // Observer mTracking (UTurn bits)
double g_tUnstable = 0;             // mT_unstable
float g_dotTrack = 0;               // mDotTrack
float g_fw0[3] = {0, 0, 0}, g_start180[3] = {0, 0, 0};
int g_dataPts = 0;
void Assess180() {
    if (g_unitsLOS <= 0) { g_tracking &= ~unsigned(kTrackUTurn | kTrackUTurnResult); g_tUnstable = g_now; return; }
    if (!g_world.roadValid) return;
    const float* car = g_world.playerFwd;
    const float* road = g_world.roadFwd;
    const float fwDot = car[0] * road[0] + car[1] * road[1] + car[2] * road[2];
    if (fwDot >= 0.7f && !(g_tracking & kTrackUTurnResult)) g_tUnstable = g_now;
    if (fwDot < 0.7f && !(g_tracking & kTrackUTurn) && !(g_tracking & kTrackUTurnResult)) {
        g_dotTrack = fwDot;
        for (int i = 0; i < 3; ++i) { g_fw0[i] = road[i]; g_start180[i] = g_world.playerPos[i]; }
        g_tracking |= kTrackUTurn;
        g_dataPts = 0;
        Log("speech: Observer U-turn tracked (forward . road %.2f)", fwDot);
    }
    if (!(g_tracking & kTrackUTurn)) return;
    if (fwDot > -0.7f && !(g_tracking & kTrackUTurnResult)) {
        if (fwDot > g_dotTrack) {
            if (g_dataPts > 0) Log("speech: Observer U-turn dropped: turned back (%.2f > %.2f) after %d of %d points", fwDot, g_dotTrack, g_dataPts, mwspeech::kMinContigFramesFor180);
            g_tracking &= ~unsigned(kTrackUTurn); g_tUnstable = g_now; g_dataPts = 0;
        }
        else { g_dotTrack = fwDot; ++g_dataPts; }
    }
    if (fwDot <= -0.7f && g_dataPts > 0 && g_dataPts < mwspeech::kMinContigFramesFor180 && !(g_tracking & kTrackUTurnResult)) {
        static double s_fastLog = 0;
        if (g_now - s_fastLog > 3.0) { s_fastLog = g_now; Log("speech: Observer U-turn reversed after only %d of %d points (turned too fast)", g_dataPts, mwspeech::kMinContigFramesFor180); }
    }
    if (fwDot <= -0.7f && g_dataPts >= mwspeech::kMinContigFramesFor180 && !(g_tracking & kTrackUTurnResult)) {
        const float* p = g_world.playerPos;
        const float d = sqrtf((p[0] - g_start180[0]) * (p[0] - g_start180[0]) + (p[1] - g_start180[1]) * (p[1] - g_start180[1]) +
                              (p[2] - g_start180[2]) * (p[2] - g_start180[2]));
        if (d > mwspeech::kMaxRangeFor180) {
            Log("speech: Observer U-turn dropped: %.0f m from its start (MaxRangeFor180 %.0f m)", d, mwspeech::kMaxRangeFor180);
            g_tracking &= ~unsigned(kTrackUTurn); g_tUnstable = g_now; g_dataPts = 0;
        } else { g_tracking |= kTrackUTurnResult; g_tUnstable = g_now; Log("speech: Observer U-turn result after %d points; holding %.0f s", g_dataPts, mwspeech::kMaxTimeFor180); }
    }
    if (g_tracking & kTrackUTurnResult) {
        const float delta = car[0] * g_fw0[0] + car[1] * g_fw0[1] + car[2] * g_fw0[2];
        if (delta > -0.7f) {
            Log("speech: Observer U-turn dropped: turned off the reverse direction after %.1f of %.0f s", g_now - g_tUnstable, mwspeech::kMaxTimeFor180);
            g_tracking &= ~unsigned(kTrackUTurn | kTrackUTurnResult); g_tUnstable = g_now; g_dataPts = 0;
        }
        else if (g_now - g_tUnstable > mwspeech::kMaxTimeFor180) {
            if (Speaker* c = NearestSeeing()) {
                SuspectUTurn(c);
                g_tracking &= ~unsigned(kTrackUTurn | kTrackUTurnResult);
                g_tUnstable = g_now;
                g_dataPts = 0;
            }
        }
    }
}
// nfsmw SoundAI mT_lastCrashed (reset by ResetPursuit: Timer(0)) and GetTimeLastNailedCop (SoundAI.cpp:2504): the
// smallest time since a speaker was last rammed (vt+0x1DC) among those rammed at all (vt+0x1D0), else 65535.
double g_lastCrashedAt = -1e9;
float TimeLastCrashed() { return float(g_now - g_lastCrashedAt); }
float TimeLastNailedCop() {
    float t = 65535.0f;
    bool any = false;
    for (const Speaker& s : g_speakers)
        if (s.hits > 0) { const float ts = float(g_now - s.hitAt); t = any ? std::min(t, ts) : ts; any = true; }
    return t;
}
// EAXCop::SuspectBrake (nfsmw EAXCop.cpp:984): AnytimeEvents_SuspectBrake {speaker_id}.
void SuspectBrake(const Speaker* s) { Request_("AnytimeEvents_SuspectBrake", {uint32_t(s->voice)}, s); }
// nfsmw Observer::AssessBraking (Observer.cpp:499): with units seeing, the car along its road (CalcFWVec_Road_Car >= 0.7),
// full brake or handbrake, over 60 mph and no crash / rammed cop for 5 s -> Braking tracked from that speed (speed0);
// it ends when the car turns off the road direction (< 0.7), both pedals drop under half or a crash / ram comes within
// 5 s; while tracked, the speed under speed0 x (1 - CrashSlowdownPct 0.66) -> the closest speaker with LOS
// (FindClosestCop(true, true)) says SuspectBrake and the tracking ends. U2 adaptation: as in Assess180, with no road
// under the car (nav invalid) the update is skipped.
enum { kTrackBraking = 4 };
float g_brakeSpeed0 = 0;   // (MW: a function static)
void AssessBraking() {
    if (g_unitsLOS <= 0 || !g_world.roadValid) return;
    const float* car = g_world.playerFwd;
    const float* road = g_world.roadFwd;
    const float steer = car[0] * road[0] + car[1] * road[1] + car[2] * road[2];
    const float brake = std::min(1.0f, std::max(0.0f, g_world.playerBrake));
    const float ebrake = std::min(1.0f, std::max(0.0f, g_world.playerEBrake));
    const float tCrashed = std::min(TimeLastCrashed(), TimeLastNailedCop());
    if (!(g_tracking & kTrackBraking)) {
        if (steer >= 0.7f && (brake >= 1.0f || ebrake >= 1.0f) && g_world.speedMph > 60.0f && tCrashed > 5.0f) {
            g_tracking |= kTrackBraking;
            g_brakeSpeed0 = g_world.speedMph;
            Log("speech: Observer braking tracked from %.0f mph", g_brakeSpeed0);
        }
        if (!(g_tracking & kTrackBraking)) return;
    }
    if (steer < 0.7f || (brake < 0.5f && ebrake < 0.5f) || tCrashed < 5.0f) {
        Log("speech: Observer braking dropped at %.0f mph (needed under %.0f): %s", g_world.speedMph, g_brakeSpeed0 * (1.0f - mwspeech::kCrashSlowdownPct),
            steer < 0.7f ? "turned off the road direction" : tCrashed < 5.0f ? "a crash or ram within 5 s" : "brake released");
        g_tracking &= ~unsigned(kTrackBraking);
    } else if (g_world.speedMph / g_brakeSpeed0 < 1.0f - mwspeech::kCrashSlowdownPct) {
        if (Speaker* c = NearestSeeing()) {
            Log("speech: Observer braking: %.0f -> %.0f mph", g_brakeSpeed0, g_world.speedMph);
            SuspectBrake(c);
            g_tracking &= ~unsigned(kTrackBraking);
        }
    }
}
// 0x71A770: the bust meter (IPursuit vt+0x60) over 0.8 ([0x89119C]) with BullhornArrest (0xDE) and HeliBullhornArrest
// (0x103) neither queued nor playing (and no MW race) -> flag 0x40, a random unit in the pursuit that sees the suspect:
// the playing line stopped, requests cleared, its BullhornArrest (vt+0x134: gated by 0x7050D0); else flag 0x40 cleared.
// (GameSpeech +0x44's mix from the meter is audio, not a request: not ported.)
void BustMeterLines() {
    const float meter = g_world.pursuit ? g_world.pursuitMeter : 0.0f;
    if (meter <= 0.8f || Queued(259) || PlayingId(259) || Queued(222) || PlayingId(222)) { g_obsFlags &= ~0x40u; return; }
    g_obsFlags |= 0x40;
    if (Speaker* u = Active(true)) {
        chatter::StopAll();
        ClearRequests();
        BullhornArrest(u);
    }
}
// 0x715250: flag 0x20 is cleared in +0x138 1 / 0x29A; with it, once out of mode 0 is over (now - +0x21C > 0), the first
// unit in the pursuit that sees the suspect (MW sorts by pointer, 0x70FEB0: the oldest here) says RegainVisual (vt+0xD8).
void RegainVisualEvent() {
    if ((g_state138 == 1 || g_state138 == 0x29A) && (g_obsFlags & 0x20)) g_obsFlags &= ~0x20u;
    if (!(g_obsFlags & 0x20) || g_mode != 0) return;
    const auto seeing = InPursuit(true);
    if (seeing.empty()) return;
    RegainVisual(seeing[0]);
    g_obsFlags &= ~0x20u;
}
// 0x71AE40: units seeing, 2 s ([0x890D3C]) out of non-zero modes: every unit in the pursuit that sees the suspect hasn't
// closed in for over 8 s ([0x890DBC], vt+0x1E0) and not every unit is ahead -> a random unit in the pursuit (0x7153B0)
// says SuspectOutrun.
void OutrunEvent() {
    if (g_unitsLOS <= 0 || g_mode != 0 || g_now - g_lastNonMode0At < 2.0) return;
    const auto seeing = InPursuit(true);
    if (seeing.empty()) return;
    for (const Speaker* s : seeing) if (!(g_now - s->closedAt > 8.0)) return;
    if (g_allAhead) return;
    if (Speaker* u = Active(false)) SuspectOutrunLine(u);
}
// 0x71E8A0 (+0x130 set, +0x138 not 1 unless the meter is at 0.5, not 999): the event list (0x7131C0 events -> speaker
// vt+0xB0, ported 2026-11-12); 0x71A770; without flag 0x40: 0x715250, CollWorld_Flip (nfsmw Observer::AssessFlippage),
// SuspectUTurn (Assess180), 0x71AE40 ported in the decompilation's order (AssessLOS, AssessFlippage, Assess180,
// AssessOutcome, AssessBraking, AssessOutrun, AssessOffroad); SuspectBrake (AssessBraking, 2026-11-11); the outcome lines
// 0x71A940 with 0x71EA00's outcome flags (2026-11-12); CollWorld_Air (NotifyAirborne, 2026-12-13, TECHNICAL §7.29). Not
// ported: OffroadMoment 0x70AB30
// (MW's offroad zone ids, GetPlayerOffroadID / GetSPAMLocation: MW map data U2 lacks), CallForEV 0x707F90 (gas station explosions, none in U2).
// ---- the Observer's event list (Observer +0x18, entries {type +8, time +0xC, force +0x10, speaker id +0x14}) ----
// 0x7131C0 (Observer::Observe, posted by the collision callback 0x71B990): with a pursuit (+0x130) and +0x138 not 1 /
// 999, an entry of the same type is refreshed (time, speaker, force = the larger) else one is appended; +0x24 = the type.
// 0x71E8A0 (after its gate) runs each: the speaker with that id (0x708430, vt+0x30) -> vt+0xB0 0x7004D0 (EAXCop::
// Collision: intensity High when the force is over 0.75 [0x891050], else Normal; by type: 5 suspect / world vt+0x1EC,
// 7 suspect / traffic vt+0x204, 10 guardrail +0x1F8, 11 train +0x1F4, 12 semi +0x1F0, 13 gas station +0x1FC, 14 spike
// belt +0x200, 15 spin-out +0x190, 16 airborne +0x18C, 17 rollover +0x188 (jump table 0x700570), the rest silent), then
// the entry is erased (id -1: no speaker, just erased). Posted on PC: 2 / 3 (unit contacts, no speaker), 5, 6, 7, 12, 14
// (0x71B990) and 14 (0x7132A0); 10, 11, 13, 15-17 are never posted.
struct Observation { int type; double time; float force; int speaker; };
std::vector<Observation> g_observations;
int g_lastObservation = 0;   // +0x24
void Observe(int type, int speaker, float force) {
    if (!g_world.pursuit || g_state138 == 1 || g_state138 == 999) return;
    bool found = false;
    for (auto& o : g_observations)
        if (o.type == type) { o.time = g_now; o.speaker = speaker; o.force = std::max(force, o.force); found = true; }
    if (!found) g_observations.push_back({type, g_now, force, speaker});
    g_lastObservation = type;
    Log("speech: observation %d (speaker voice %d, force %.2f)", type, speaker, force);
}
Speaker* SpeakerById(int voice) {   // 0x708430
    if (voice < 0) return nullptr;
    for (auto& s : g_speakers) if (s.voice == voice) return &s;
    return nullptr;
}
// vt+0x1EC 0x7190D0 (Impact_Suspect_World): CollisionWorld {voice, world object, units}: generic (1) once a CollisionWorld
// has played (0x4CB460(0x62) > 0) or at high intensity (+0x104 >= HighIntensityMark or +0x140 >= PursuitDurationHigh-
// Intensity), else low heat collision (0x40); units 2 with a pursuit and over one unit seeing (+0x148 > 1), else 1.
// vt+0x200 0x7192E0 (Impact_Suspect_Spikebelt): the playing line stopped (0x992230 vt+0x48), requests cleared
// (0x70E570), CollisionWorld {voice, spike belt 0x20, units}. vt+0x204 0x719360: CollWorld_Civi {voice, intensity}.
// vt+0x1F0 (semi, 8) as the world line with object 8.
uint32_t UnitsWord() { return g_world.pursuit && g_unitsLOS > 1 ? 2u : 1u; }
void ImpactWorld(const Speaker* s, uint32_t object) {
    Request_("AnytimeEvents_CollisionWorld", {uint32_t(s->voice), object, UnitsWord()}, s);
}
void SpeakerCollision(Speaker* s, int type, float force) {   // 0x7004D0
    const uint32_t intensity = force > 0.75f ? 2u : 1u;
    switch (type) {
        case 5: ImpactWorld(s, (g_played[98].count > 0 || HighIntensity()) ? 1u : 0x40u); break;
        case 7: Request_("AnytimeEvents_CollWorld_Civi", {uint32_t(s->voice), intensity}, s); break;
        case 12: ImpactWorld(s, 8u); break;
        case 14: chatter::StopAll(); ClearRequests(); ImpactWorld(s, 0x20u); break;
        case 15: Request_("AnytimeEvents_CollWorld_Spin", {uint32_t(s->voice), intensity}, s); break;   // vt+0x190
        case 16: SuspectAir(s, intensity); break;                                                      // vt+0x18C
        case 17: SuspectRollover(s, intensity); break;                                                 // vt+0x188
        default: break;
    }
}
void ProcessObservations() {   // 0x71E8EE..0x71E971
    std::vector<Observation> list;
    list.swap(g_observations);
    for (const auto& o : list)
        if (Speaker* s = SpeakerById(o.speaker)) SpeakerCollision(s, o.type, o.force);
}

// 0x71A940 (Observer::AssessOutcome), with +0x138 2 and mode 0 (+0x1D4): the bust meter (IPursuit vt+0x60) in (0, 1) or
// a collapse (vt+0x30) -> a random unit in the pursuit (0x7153B0(1, 0)), not a helicopter, with AnticipateSuccess (0x5A)
// not queued -> AnticipateSuccess. With outcome tracking (+0x4C bit 4, set by 0x71EA00), the meter under 1 and
// OutcomeTrackTime (speechtune +0x64) since +0x3C: the first of the pursuit voices (vt+0x19C) in the pursuit that see the
// suspect (none: kept tracking) says it: with a ram tracked (bit 8): the ram unit (+0x60) says AnticipateSuccess when its
// last ram (vt+0x1DC) is no later than the tracking time, else AnticipateFail; bit 8 and the cops' immunity (+0x54 bit
// 10) cleared; otherwise the suspect at OutcomeFailSpeed (+0x2C, 20 mph) or faster -> OutcomeFail {voice, IsHigh-
// Intensity}, else AnticipateSuccess. Then bit 4 cleared.
double g_outcomeAt = 0;          // +0x3C
const void* g_ramCop = nullptr;  // +0x60 (its car)
uint32_t g_outcomeIntensity = 2; // +0x5C
void OutcomeFail(const Speaker* s) { Request_("Outcome_OutcomeFail", {uint32_t(s->voice), Intensity()}, s); }   // vt+0xBC 0x718CC0
void AssessOutcome() {
    if (g_state138 != 2 || g_mode != 0) return;
    const float t = g_world.pursuitMeter;
    if ((t > 0.0f && t < 1.0f) || g_world.collapsed)
        if (Speaker* u = Active(false)) if (!Queued(90)) AnticipateSuccess(u);
    if (!(g_obsFlags & 4) || !(t < 1.0f)) return;
    const float tracking = float(g_now - g_outcomeAt);
    if (tracking < mwspeech::kOutcomeTrackTime) return;
    std::vector<Speaker*> prim;
    for (auto& s : g_speakers) if (s.inPursuit && s.sees && PursuitVoice(s)) prim.push_back(&s);
    if (prim.empty()) return;
    Speaker* cop = prim.front();
    bool say = true;
    if (g_obsFlags & 8) {
        if (Speaker* r = g_ramCop ? FindSpeaker(const_cast<void*>(g_ramCop)) : nullptr) {
            say = false;
            const float lastRam = float(g_now - r->hitAt);   // vt+0x1DC = now - +0x54
            if (lastRam <= tracking) AnticipateSuccess(r); else AnticipateFail(r);
        }
        g_obsFlags &= ~8u;
    }
    if (say) {
        if (g_world.speedMph >= mwspeech::kOutcomeFailSpeed) OutcomeFail(cop);
        else AnticipateSuccess(cop);
    }
    g_obsFlags &= ~4u;
    Log("speech: outcome after %.1f s (%s)", tracking, say ? (g_world.speedMph >= mwspeech::kOutcomeFailSpeed ? "OutcomeFail" : "AnticipateSuccess") : "ram unit");
}

void RunObserver() {
    if (!g_world.pursuit || (g_state138 == 1 && !(0.5f <= g_world.pursuitMeter)) || g_state138 == 999) return;
    ProcessObservations();
    BustMeterLines();
    if (g_obsFlags & 0x40) return;
    RegainVisualEvent();
    AssessFlippage();
    Assess180();
    AssessOutcome();
    AssessBraking();
    OutrunEvent();
}

void RunPursuitFlow() {   // 0x71E3F0
    switch (g_pf.state) {
        case -1: return;
        case 0: if (g_mode == 0) PSetState(1); return;   // 0x7046F0
        case 1: PursuitState1(); return;
        case 2: PursuitState2(); return;
        case 3: PursuitState3(); return;
        case 4: PursuitState4(); return;
        case 5: PursuitState5(); return;
        case 6: PursuitState6(); return;
        case 7: PursuitState7(); return;
        case 8: PursuitState8(); return;
        case 9: PursuitState9(); return;
        case 999: PursuitState999(); return;
        default: PSetState(0); return;
    }
}

// 0x701090 (the flows' dispatcher, after 0x71CC80): +0x138 == 1 runs the Pursuit flow (vt+4) and, once it is idle (vt+8
// 0x700820: state -1), 2 and the strategy flow to state 0; 2 (or 5) wakes an idle strategy flow (-1 / 0x14D, vt+8
// 0x700920) to 0x14D and updates it; search with mode 1 holds it in state 3.
void DispatchFlows() {
    if (g_state138 == 1) {
        RunPursuitFlow();
        if (g_pf.state == -1) { g_state138 = 2; SetState(0); }
        return;
    }
    if (g_state138 == 2) {
        if (g_st.state == -1 || g_st.state == 0x14D) SetState(0x14D);
        RunStrategy();
    } else if (g_state138 == 0x29A && g_mode == 1) {
        if (g_st.state != 3) SetState(3);
        RunStrategy();
    }
}

// The Pursuit flow's message (0x71E370 subscribes 0x71A420 through 0x7060B0): a request for AttmptVehStp (0x9A) with
// second word 0x10 -> +0x19; for ReInitPursuit (0xA0, said when the suspect is found again) with +0x158 > 2 ->
// DispPursuitEscalation (bRandom > 0.5 and a known location) or DispPursEscGen. The strategy flow's third message
// (0x707EB0 subscribes 0x700940 through 0x7061D0): a request for Backup_CallForBU (0x43) or Backup_BUReminder (0x49) ->
// +0x38 = its third word (request +0x40 + 8, 0x4B1D60), +0x34 = now. U2 adaptation: the message types aren't traced;
// taken as the line starting.
void LinePlayed(const Request& r) {
    // the Observer flow's message 0x71EA00 (subscribed by 0x71FEC0 through 0x7062F0): LostVisual (0x6A), LostSuspect (0x6C)
    // or HeliLostVisual (0xA9) -> flag 0x20; ReInitPursuit (0xA0) clears it (and drops a queued RegainVisual, 0x70C520)
    if (r.m->id == 106 || r.m->id == 108 || r.m->id == 169) g_obsFlags |= 0x20;
    if (r.m->id == 160) {
        g_obsFlags &= ~0x20u;
        g_queue.erase(std::remove_if(g_queue.begin(), g_queue.end(), [](const Request& q) { return q.m->id == 107; }), g_queue.end());
    }
    if (r.m->id == 154) { if (r.words.size() > 1 && r.words[1] == 0x10) g_pf.lineSet = true; return; }
    if (r.m->id == 160) {
        if (g_pursuits > 2) {
            if (Rand01() > 0.5f && KnownLocation()) DispPursuitEscalation();
            else DispPursEscGen();
        }
        return;
    }
    if (r.m->id != 67 && r.m->id != 73) return;
    g_st.reminderWord = r.words.size() > 2 ? r.words[2] : 0;
    g_st.reminderAt = g_now;
}

std::vector<uint8_t> ReadAll(const std::string& p) {
    std::ifstream f(p, std::ios::binary);
    return std::vector<uint8_t>(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
}

}  // namespace

bool Init(const char* mwDir, LineCallback onLine) {
    g_onLine = onLine;
    std::string err;
    const std::string d = std::string(mwDir) + "SOUND\\SPEECH\\";
    g_ready = g_db.Load(ReadAll(d + "copspeech.idx"), ReadAll(d + "copspeech.evt"), err);
    g_seqRng.Seed(GetTickCount());
    g_rng ^= GetTickCount();
    FillPool();
    int missing = 0;
    for (const auto& m : mwspeech::kSequences) {
        const speechseq::Event* e = g_db.Find(m.name);
        if (!e || e->id != m.id) ++missing;
    }
    Log("speech: native director %s (%zu sequences, %zu banks, %d of %zu requested sequences missing)%s%s", g_ready ? "ready" : "unavailable",
        g_db.Events().size(), g_db.Banks().size(), missing, sizeof(mwspeech::kSequences) / sizeof(mwspeech::kSequences[0]),
        err.empty() ? "" : ": ", err.c_str());
    return g_ready;
}

bool Ready() { return g_ready; }
void SetForce911Callback(void (*cb)()) { g_onForce911 = cb; }
bool Preview911() {
    if (!g_ready || chatter::Busy()) return false;
    g_911Preview = true;
    Report911(1u);
    return true;
}

// MReqRoadBlock "Position" (0x700BC0): flags |= 0x10000100, +0x28 = the message's data.
void RoadblockPosition(int offset) {
    g_rb.flags |= 0x10000100;
    g_rb.position = offset;
    Log("speech flow: Position %d", offset);
}

// 0x700B50 (RoadblockFlow::NailedSomethingInRB, from the collision callback 0x71B990 when the suspect hits a prop of the
// pursuit's roadblock: 0x10 the spike belt (smackable 0xCA89EF8F), else 0x20): no outcome timer yet (0x40000) and neither
// dodged nor engaged (0x88) -> +0x14 = now, 0x40000; then flags |= what | 0x80 (engaged).
void NailedInRB(unsigned what) {
    if (!(g_rb.flags & 0x40000) && !(g_rb.flags & 0x88)) { g_rb.t14 = g_now; g_rb.flags |= 0x40000; }
    g_rb.flags |= what | 0x80;
    Log("speech flow: nailed something in the roadblock (0x%X)", what);
}
void RoadblockDodged(double now) {   // 0x700B90
    if (!(g_rb.flags & 0x40000) && !(g_rb.flags & 0x88)) { g_rb.t18 = now; g_rb.flags |= 0x40000; }
    g_rb.flags |= 8;
    Log("speech flow: Dodged");
}

// MReqBackup "Request" (0x7048C0) / "ReqDenied" (0x704900): +0x30 = the message's param, flag 2 cleared / set; in mode 0
// with +0x138 == 2 the flow goes to the backup call (state 4).
void BackupRequest(int param) {
    if (!g_ready) return;
    g_st.backup = param;
    g_st.flags &= ~2u;
    if (g_mode == 0 && g_state138 == 2) SetState(4);
}
void BackupDenied(int param) {
    if (!g_ready) return;
    g_st.backup = param;
    g_st.flags |= 2;
    if (g_mode == 0 && g_state138 == 2) SetState(4);
}

// 0x71CB10: the flows reset (vt+0x14: strategy 0x7008C0 = 0x7008E0 + state -1; roadblock 0x700C80), every speaker
// released (0x7159D0), +0xDC / +0xEC cleared, +0x1D4 = 2; and the request queue cleared.
// 0x71CB10(param): the flows reset (vt+0x14), every speaker released, +0xDC / +0xEC cleared, +0x138 = 1, +0x1D8 = 5,
// +0x214 / +0x218 / +0x1E8 / +0x54 / +0x14C / +0x150 zeroed, +0x1D4 = 2. keepState: called by 0x720850 with the player
// pursuit still there; else (the mod's pursuit end) +0x138 goes to 999 (adaptation, UpdateMode) and the requests are
// cleared (0x43A200's 0x70E570).
void ControllerReset(bool keepState) {
    PursuitFlowReset();
    StrategyReset999();
    SetState(-1);
    ResetFlow();
    while (!g_speakers.empty()) Release(g_speakers.front().serial, "pursuit ended");
    g_known.clear();
    g_primary = 0;
    g_formationList.clear();
    g_mode = 2;
    g_state138 = keepState ? 1 : 999;
    g_stage1D8 = 5;
    g_hitStarted = false;   // (+0x54 = 0)
    g_disp911 = false;      // (+0x54 bit 8, DISP911_ACTIVE)
    g_obsFlags = 0;         // (the Observer flow's vt+0x14)
    g_observations.clear(); g_ramCop = nullptr; g_completedId = -1;
    g_tracking = 0; g_dataPts = 0;   // (Observer::Reset: mTracking 0)
    g_lastCrashedAt = -1e9;          // (SoundAI::ResetPursuit: mT_lastCrashed = Timer(0))
    g_timeExpired = false;
    g_unitsLOS = g_unitsIn = 0;
    g_movedAt = 0;      // +0x214
    g_engagedAt = 0;    // +0x218
    g_stopped = false;  // +0x54
    if (!keepState) g_queue.clear();
    Log("speech: controller reset (0x71CB10%s)", keepState ? ", search over" : "");
}
void PursuitEnded() { ControllerReset(false); g_moodFrozen = true; }
int MoodState() { return g_mood.state; }
// nfsmw SoundAI collision callback (SoundAI.cpp:614-630, :705-719): the suspect's speed after the impact over its speed
// before it (1 when it stood still) under 1 - CrashSlowdownPct -> mT_lastCrashed = now. U2 adaptation: U2 has no contact
// event; the mod's impact detection (pursuit.cpp UpdatePlayer) supplies the world and non-cop hits with the frame's speeds.
// 0x71B990's intensity: the collision speed (impulses A + B) in PlayerSmashSpeedRange (speechtune +8 / +0xC, mph x 0.44703).
float SmashIntensity(float speed) {
    const float lo = mwspeech::kPlayerSmashSpeedRange0 * 0.44703f, hi = mwspeech::kPlayerSmashSpeedRange1 * 0.44703f;
    return std::min(1.0f, std::max(0.0f, (speed - lo) / (hi - lo)));
}
void PlayerCrash(float speedBefore, float speedAfter, double now, int other, float collisionSpeed) {
    if (!g_ready) return;
    g_now = now;
    const float pct = speedBefore > 0.0f ? speedAfter / speedBefore : 1.0f;
    const bool crashed = pct < 1.0f - mwspeech::kCrashSlowdownPct;
    if (crashed) {
        g_lastCrashedAt = now;
        Log("speech: suspect crashed (%.1f -> %.1f m/s, %.2f of its speed)", speedBefore, speedAfter, pct);
    }
    const float I = SmashIntensity(collisionSpeed);
    if (other == 0) {
        // 0x71BD36..0x71BDDE: the suspect against the world: crashed, mode 0 (+0x1D4) and a pursuit (+0x138 2) -> a random
        // unit in the pursuit that sees it (0x7153B0(0, 1)) observes 5 (suspect / world)
        if (crashed && g_mode == 0 && g_state138 == 2)
            if (Speaker* s = Active(true)) Observe(5, s->voice, I);
    } else if (other == 1) {
        // 0x71C862..0x71C8FA: a traffic car (driver class 1 / 4): observe 7 with no speaker, then for the nearest unit
        // seeing the suspect (0x708390(1, 1)) 7, or 12 (semi) for a tractor / trailer (0x92C4F0 / 0x92C504) at
        // MinIntensityTrafficSmash (+0x54) or more. U2 adaptation: U2 traffic carries no MW vehicle class: no semi.
        Observe(7, -1, I);
        const Speaker* s = NearestSeeing();
        Observe(7, s ? s->voice : -1, I);
    }
}
// 0x7132A0 (SoundAI::MessageTireBlown, the "TireBlown" game-play moment): the roadblock flow's 0x700B50(0x10) inline and
// the nearest unit seeing the suspect (0x708390(1, 1)) observes 14 with force 1.
void NotifyAirborne(float maxHeight, float airTime) {
    if (!g_ready) return;
    AirborneNotice(maxHeight, airTime);
}

void TireBlown(double now) {
    if (!g_ready) return;
    g_now = now;
    NailedInRB(0x10);
    if (const Speaker* s = NearestSeeing()) Observe(14, s->voice, 1.0f);
}
// 0x71C7C0..0x71C83A: the suspect hit a prop of the speech's roadblock (IRoadBlock::GetSmackables): the spike belt
// (0xCA89EF8F) -> 0x700B50(0x10) and the nearest unit (0x708390(0, 1)) observes 14; another prop -> 0x700B50(0x20).
void RoadblockPropHit(bool spikeBelt, float collisionSpeed, double now) {
    if (!g_ready) return;
    g_now = now;
    if (!spikeBelt) { NailedInRB(0x20); return; }
    NailedInRB(0x10);
    const Speaker* s = Nearest();
    Observe(14, s ? s->voice : -1, SmashIntensity(collisionSpeed));
}
// The arrest NIS (0x6F7300, +0x2FC == 1 "NIS Play Arrest"): requests cleared, dispatch DispArrestReply (0x717110 {1}).
// U2 adaptation: said at the mod's bust (EndPursuit), after its 0x71CB10.
void Busted() {
    if (!g_ready) return;
    g_moodBusted = true;   // B59: 0x700F70 (+0x138 = 999; its code 0xF is music::End's)
    ClearRequests();
    Speaker d{1, nullptr};
    Request_("Arrest_DispArrestReply", {1u}, &d);
}
// B59: the controller's two tasks (ctor 0x7200C0 -> 0x6EE9B0: perp +0x4C every 0.1 s, +0x50 every 0.25 s; handler
// 0x721560). The 0.1 s task runs 0x720850, 0x720DC0, 0x71D080, 0x715820, 0x71CC80, 0x701090 (which ends in the music
// mood's Update, tail jump 0x701163), then 0x71C930; the 0.25 s task runs [+0x204] vt+4 (the Observer, 0x71FEC0 ->
// 0x71E8A0), [+0x208] vt+4 (the Roadblock flow 0x708180: 0x7200B0 -> 0x71ED00, 0x71F410) and 0x714410. U2 adaptations:
// the tasks run on the mod's sim time, at most once per frame (a pause or long frame restarts the period); the request
// scheduler (0x711950, from 0x716E30 <- 0x71DFF0, rate untraced) and the queue upkeep (0x714410's share of it is in
// Schedule) stay per frame.
double g_task100At = -1.0, g_task250At = -1.0;
bool TaskDue(double& at, double period) {
    if (at >= 0.0 && g_now < at + period) return false;
    at = (at >= 0.0 && g_now < at + 2.0 * period) ? at + period : g_now;
    return true;
}
void ControllerTask();
// The Observer flow's speech status message 0x71EA00 for a line that finished (MW: MNotifySpeechStatus on completion;
// U2 adaptation: the chatter device going idle after the native line). +0x5C = 2 (High); outcome tracking (+0x4C bit 4,
// +0x3C = now) for: CollisionWorld (0x62; object 0x40 -> +0x5C 1), CollWorld_Flip (0xD5), StrategyExecute (0x59) /
// BullhornArrest (0xDE) / Arrest (0x5F) (+0x5C = their intensity word), IntentToRam (0x71: speaker id 2 -> bit 8 cleared,
// else bit 8, +0x60 = the speaker with that id (0x708430) and the cops' immunity +0x54 bit 10; +0x5C = its intensity),
// RBEngage (0x50) / ExtraRBEngage (0xF5) / HeliBullhornArrest (0x103) unless the roadblock flow nailed spikes (+0x24 bit 4).
// MoreDetails (0xE8, 0x71EB8F): out of mode 0 (+0x1D4), a colour, 0x7050D0 and bRandom > 0.5 -> dispatch DispVehDescrip
// (0x7179B0), else DispNoVehDescrip (0x717A10); then, when [0x993F5C] > 0, Unit911Reply (0x71DA00) by that speaker.
// Disp911Report (0x66, 0x71EB68): MoreDetails (0x71DA50(0)) -> [0x993F5C], then Force911State (0x70AD40) (B26).
void LineCompleted(int id, const std::vector<uint32_t>& w) {
    bool outcome = false;
    g_outcomeIntensity = 2;
    const uint32_t w1 = w.size() > 1 ? w[1] : 0;
    switch (id) {
        case 0x50: case 0xF5: case 0x103: outcome = !(g_rb.flags & 0x10); break;
        case 0x59: case 0xDE: case 0x5F: case 0xD5: outcome = true; g_outcomeIntensity = w1; break;
        case 0x62: outcome = true; if (w1 == 0x40) g_outcomeIntensity = 1; break;
        case 0x66:
            if (g_911Preview) { g_911Preview = false; Log("speech: 911 report preview done (no MoreDetails / Force911State)"); break; }
            g_911Speaker = MoreDetails(0);
            Force911State();
            break;
        case 0xE8:
            if (g_mode != 0) {
                if (g_world.carColour != 0 && VehicleTypeOK() && Rand01() > 0.5f) DispVehDescrip();
                else DispNoVehDescrip();
                if (g_911Speaker > 0) Unit911ReplyBy(g_911Speaker);
            }
            break;
        case 0x71:
            if (!w.empty() && w[0] == 2) g_obsFlags &= ~8u;
            else { g_obsFlags |= 8; const Speaker* r = SpeakerById(w.empty() ? -1 : int(w[0])); g_ramCop = r ? r->car : nullptr; }
            outcome = true; g_outcomeIntensity = w1;
            break;
        default: break;
    }
    if (outcome) { g_obsFlags |= 4; g_outcomeAt = g_now; Log("speech: outcome tracking from event %d", id); }
}
void Update(const World& w, double now) {
    if (!g_ready) return;
    g_now = g_logNow = now;
    g_world = w;
    if (g_completedId >= 0 && !chatter::Busy()) { const int id = g_completedId; g_completedId = -1; LineCompleted(id, g_completedWords); }
    {   // -dbvehdesc (hidden tests only): the dispatch description lines whose PC callers U2 never reaches (the race branch
        // 0x71A1A0, MoreDetails after the Disp911Report U2 doesn't request): DispVehDescrip 10 s into a pursuit (with a
        // colour and 0x7050D0 passing, as 0x71A1A0), DispNoVehDescrip at 20 s.
        static const bool test = strstr(GetCommandLineA(), "-bgtest") && strstr(GetCommandLineA(), "-dbvehdesc");
        static int step = 0;
        if (test && !w.pursuit) step = 0;
        else if (test && step == 0 && w.pursuitTime >= 10.0f) {
            step = 1;
            Log("dbvehdesc: DispVehDescrip (colour 0x%X, VerbalType 0x%X, type ok %d)", w.carColour, w.carType, int(w.carTypeOK));
            if (w.carColour > 0 && VehicleTypeOK()) DispVehDescrip();
        } else if (test && step == 1 && w.pursuitTime >= 20.0f) {
            step = 2;
            Log("dbvehdesc: DispNoVehDescrip");
            DispNoVehDescrip();
        }
    }
    if (TaskDue(g_task100At, 0.1)) ControllerTask();
    if (TaskDue(g_task250At, 0.25)) {
        RunObserver();       // [+0x204] vt+4: 0x71E8A0
        TrackRoadblock();    // [+0x208] vt+4: 0x71ED00
        RunFlow();           //                0x71F410
    }
    Schedule();
}
void ControllerTask() {   // the 0.1 s task (0x721560)
    const World& w = g_world;
    UpdateMode();      // 0x720850
    UpdateSearch();
    // 0x720DC0: speakers follow their vehicles (0x707760 / 0x707BF0: in-pursuit cars only carry the cop iface's slot
    // flags and offset); vehicles that left release their speaker (U2 adaptation: MW releases one whose vehicle is gone
    // or out of the pursuit while 0x9922BC is set, 0x7159D0)
    for (size_t i = 0; i < g_speakers.size();) {
        Speaker& s = g_speakers[i];
        auto it = std::find_if(w.units.begin(), w.units.end(), [&](const Unit& u) { return u.car == s.car; });
        if (it == w.units.end()) { SetInPursuit(s, false); Release(s.serial, "left"); continue; }   // (0x707BF0: vt+0x64(0))
        s.sees = it->sees; s.roadblockCar = it->roadblockCar;
        s.destroyed = it->destroyed; s.health = it->health;
        SetInPursuit(s, it->inPursuit);   // (before 0x707BF0 refreshes +0x3C / +0x3D)
        s.inFormation = it->inPursuit && it->inFormation;
        s.inPosition = it->inPursuit && it->inPosition;
        s.slotSide = it->inPursuit ? it->slotSide : 0.0f;
        s.slotAlong = it->inPursuit ? it->slotAlong : 0.0f;
        s.speedMph = it->speedMph;
        if (it->inPursuit && it->sees && it->dist <= s.dist) s.closedAt = g_now;   // (0x707BF0: against +0x2C before 0x707760)
        s.dist = it->dist;
        TrackBlowby(s, it->ahead);
        ++i;
    }
    // 0x720E94..0x720ED6: the racer bit; when it clears a random unit in the pursuit (0x7153B0(0, 0)) says vt+0x13C
    const bool racerNear = w.racerDist <= mwspeech::kAIRacerProximity;
    if (g_racerNear && !racerNear) if (Speaker* u = Active(false)) FocusChange(u);
    if (g_racerNear != racerNear) Log("speech: opponents %s (nearest %.0f m)", racerNear ? "near: several suspects" : "gone: one suspect", w.racerDist);
    g_racerNear = racerNear;
    int seenSoFar = 0;
    for (const auto& u : w.units) {   // +0x3E (0x720DC0's running count, in the mod's unit order)
        int& n = seenSoFar;
        if (u.inPursuit && u.sees) ++n;
        if (Speaker* s = FindSpeaker(u.car)) s->seenUpTo = n;
    }
    CountUnits();
    g_known.erase(std::remove_if(g_known.begin(), g_known.end(), [&](void* c) {
        return std::none_of(w.units.begin(), w.units.end(), [&](const Unit& u) { return u.car == c; });
    }), g_known.end());
    for (const auto& u : w.units)
        if (std::find(g_known.begin(), g_known.end(), u.car) == g_known.end()) { g_known.push_back(u.car); Join(u); }
    UpdateSuspect();         // 0x71D080
    Update911();             // 0x71D080's 911 part and mSmoothedFWRoad (B26)
    UpdateFormationList();   // 0x715820
    UpdatePrimary();         // 0x71CC80
    DispatchFlows();         // 0x701090 (pursuit and strategy flows)
    MoodUpdate();            // B59: 0x701090's tail jump to the music mood's Update ([+0x20C] vt+4, 0x701163)
    if (!SpeechBusy()) PursuitStatus();   // 0x71C930
}
// B59: the mood's "Init" (0x70ACA0, sent by PFEATrax's switch to interactive music 0x4DF287): SetState(333), +0x44 = the
// suspect's top speed (IVehicleAI vt+0x74 = AIVehicle +0x738) x 2.23699 [0x8967E0], 160 without, +0x18 = now, +0x10 = 1.
bool MusicInit(float topSpeedMps) {
    if (!g_ready) return false;
    g_moodBusted = false;
    g_moodFrozen = false;
    MoodSetState(333);
    g_mood.top = topSpeedMps > 0.0f ? topSpeedMps * 2.236989974975586f : 160.0f;
    g_mood.stateAt = g_now;
    g_mood.first = true;
    Log("music mood: Init (top speed %.0f mph)", g_mood.top);
    return true;
}

// MW AIVehiclePursuit::UpdateSiren's SoundAI reads: GetFocus = +0x138 (1 kPursuitFlow, 2 kStrategyFlow, 0x29A kLost,
// 999 none), GetPursuitDuration = +0x140, IsHighIntensity = 0x701510, Speech::Manager::IsCopSpeechPlaying = the
// playing native event. Without this controller (no copspeech files) SoundAI's own state: kPursuitFlow (its ctor
// value), the pursuit time, intensity from the heat and that time, nothing playing.
SirenView ForSiren(bool pursuit, int heat, float pursuitTime) {
    SirenView v;
    if (g_ready) {
        v.focus = g_state138;
        v.duration = PursuitSeconds();
        v.highIntensity = HighIntensity();
        v.playingId = chatter::Busy() ? g_playingId : -1;
    } else {
        v.focus = pursuit ? 1 : 999;
        v.duration = pursuit ? pursuitTime : -1.0f;
        v.highIntensity = heat >= mwspeech::kHighIntensityMark || v.duration >= mwspeech::kPursuitDurationHighIntensity;
        v.playingId = -1;
    }
    return v;
}

}  // namespace nativespeech
