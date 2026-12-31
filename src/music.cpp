#include "music.h"
#include "game.h"
#include "testsession.h"
#include "mw_music.h"
#include <windows.h>
#include <mmsystem.h>
#include <stdio.h>
#include <string.h>
#include <algorithm>
#include <vector>
#pragma comment(lib, "winmm.lib")

void Log(const char* fmt, ...);

namespace music {
namespace {

constexpr int kRate = 36000;           // MW_Music.mus: 36 kHz EA-XA v2, stereo (a few 4-channel segments)
constexpr int kBufFrames = 4096;
constexpr int kNumBufs = 4;

// ---- PathFinder v5 graph (layout from xan1242's MPFmaster, see tools/mpf.py) -------------------
struct Branch { int lo, hi, dst; };
struct Node {
    int sample;        // index into the sample table; -1 = end of playback, -3 = fires event `extra`, other negatives = logic-only
    int section, part, repeat;
    int router;        // 1-based index into the router table (0 = none): PathFinder's transitions out of this node
    unsigned extra;    // event id when sample == -3
    bool header;       // a part's header (notes 0): every audio node's part is such a node; followed, not played
    std::vector<Branch> branches;
};
// An event's 12-byte actions (tools/mpf.py): CONDITION 1, BRANCHTO 4, SETVALUE 8, CALLBACK 13 are the ones MW's pursuit
// events (0, 28..33, 45, 49..54) use. Value types: 1 = special (3 CURRENTPART, 4 CURRENTSECTION), 2 = variable, else
// constant.
struct Action { int type, lt, rt, assess, cmp; DWORD act; };
struct Event { unsigned id; std::vector<Action> actions; };
std::vector<Node> g_nodes;
std::vector<Event> g_events;
std::vector<int> g_vars;               // the .mpf's named variables (rapsheet, pursuitid, partnode, newnode, ambstate)
int g_pursuitIdVar = -1;
std::vector<DWORD> g_sampleOffset;     // byte offset of each segment's SCHl stream in the .mus
// Routers (header 0x10 count, 0x28 offset): count + 1 dwords, each a file offset / 4; router r's entries are the dwords
// from table[r - 1] to table[r], each (target node << 16 | replacement node). Read by PathFinder's 0x82FF00.
std::vector<DWORD> g_routerTable;
std::vector<DWORD> g_routerWords;      // the file from table[0] x 4 on, as dwords (indices relative to table[0])
FILE* g_mus = nullptr;

DWORD U32(const BYTE* p) { return p[0] | p[1] << 8 | p[2] << 16 | DWORD(p[3]) << 24; }
WORD U16(const BYTE* p) { return WORD(p[0] | p[1] << 8); }
DWORD BE32(const BYTE* p) { return DWORD(p[0]) << 24 | p[1] << 16 | p[2] << 8 | p[3]; }

bool LoadGraph(const char* path) {
    FILE* f = nullptr;
    if (fopen_s(&f, path, "rb") || !f) return false;
    fseek(f, 0, SEEK_END);
    std::vector<BYTE> d(size_t(ftell(f)));
    fseek(f, 0, SEEK_SET);
    bool ok = fread(d.data(), 1, d.size(), f) == d.size();
    fclose(f);
    if (!ok || d.size() < 0x48 || memcmp(d.data(), "xDFP", 4) || d[4] != 5) return false;
    int numNodes = U16(&d[0x12]), numEvents = d[0x0F], numVars = d[0x11];
    DWORD nodeOffsets = U32(&d[0x14]), eventOffsets = U32(&d[0x1C]), varsAt = U32(&d[0x24]);
    DWORD sampleOffsets = U32(&d[0x34]), fileLen = U32(&d[0x38]);
    if (fileLen > d.size() || sampleOffsets > fileLen) return false;
    for (DWORD o = sampleOffsets; o + 8 <= fileLen; o += 8) g_sampleOffset.push_back(U32(&d[o]) * 0x80);
    g_nodes.resize(numNodes);
    for (int i = 0; i < numNodes; ++i) {
        DWORD o = DWORD(U16(&d[nodeOffsets + 2 * i])) * 4;
        if (o + 16 > d.size()) return false;
        DWORD w0 = U32(&d[o]), w1 = U32(&d[o + 4]);
        Node& n = g_nodes[i];
        n.sample = short(w0 & 0xFFFF);
        n.section = (w0 >> 21) & 0x3F;
        n.repeat = int(w0) >> 27;
        n.part = U32(&d[o + 8]) & 0xFFFF;
        n.extra = U32(&d[o + 12]);
        n.header = ((U32(&d[o + 8]) >> 24) & 0xF) == 0 && n.sample >= 0;
        n.router = int(w1 & 0xFFF);
        int nb = (w1 >> 12) & 0x1F;
        for (int k = 0; k < nb && o + 16 + 4 * k + 4 <= d.size(); ++k) {
            const BYTE* b = &d[o + 16 + 4 * k];
            n.branches.push_back({signed char(b[0]), signed char(b[1]), U16(b + 2)});
        }
    }
    g_events.resize(numEvents);
    for (int i = 0; i < numEvents; ++i) {
        DWORD o = DWORD(U16(&d[eventOffsets + 2 * i])) * 4;
        if (o + 0x14 > d.size()) return false;
        const DWORD w3 = U32(&d[o + 12]);
        Event& e = g_events[i];
        e.id = w3 & 0xFFFFFF;
        for (DWORD k = 0, na = w3 >> 24; k < na && o + 0x14 + 12 * k + 12 <= d.size(); ++k) {
            const DWORD w1 = U32(&d[o + 0x14 + 12 * k + 4]);
            e.actions.push_back({int((w1 >> 8) & 0x7F), int((w1 >> 16) & 3), int((w1 >> 18) & 3), int((w1 >> 20) & 7),
                                 int((w1 >> 23) & 7), U32(&d[o + 0x14 + 12 * k + 8])});
        }
    }
    const int numRouters = d[0x10];
    const DWORD routersAt = U32(&d[0x28]);
    if (numRouters && routersAt + 4 * (numRouters + 1) <= d.size()) {
        for (int i = 0; i <= numRouters; ++i) g_routerTable.push_back(U32(&d[routersAt + 4 * i]));
        const DWORD first = g_routerTable.front(), last = g_routerTable.back();
        bool ok = first <= last && size_t(last) * 4 <= d.size();
        for (DWORD v : g_routerTable) ok = ok && v >= first && v <= last;
        if (ok) for (DWORD k = first; k < last; ++k) g_routerWords.push_back(U32(&d[k * 4]));
        else g_routerTable.clear();
    }
    for (int i = 0; i < numVars && varsAt + 0x14 * i + 0x14 <= d.size(); ++i) {
        const char* name = reinterpret_cast<const char*>(&d[varsAt + 0x14 * i]);
        if (!_strnicmp(name, "pursuitid", 16)) g_pursuitIdVar = i;
        g_vars.push_back(int(U32(&d[varsAt + 0x14 * i + 16])));
    }
    return g_pursuitIdVar >= 0;
}

// ---- EA SCHl stream with EA-XA v2 ADPCM ------------------------------------------------------
const int kCoef[4][2] = {{0, 0}, {240, 0}, {460, -208}, {392, -220}};

void DecodeChannel(const BYTE* p, const BYTE* end, int& h1, int& h2, std::vector<short>& out) {
    while (p < end) {
        if (*p == 0xEE) {
            if (p + 0x3D > end) break;
            h1 = short(p[1] << 8 | p[2]);
            h2 = short(p[3] << 8 | p[4]);
            for (int i = 0; i < 28; ++i) out.push_back(short(p[5 + 2 * i] << 8 | p[6 + 2 * i]));
            p += 0x3D;
            continue;
        }
        if (p + 0x0F > end) break;
        int c1 = kCoef[(*p >> 4) & 3][0], c2 = kCoef[(*p >> 4) & 3][1], shift = (*p & 0x0F) + 8;
        for (int i = 0; i < 28; ++i) {
            int nib = (i & 1) ? (p[1 + i / 2] & 0x0F) : (p[1 + i / 2] >> 4);
            int s = (int(DWORD(nib) << 28) >> shift) + c1 * h1 + c2 * h2;
            s >>= 8;
            s = s > 32767 ? 32767 : s < -32768 ? -32768 : s;
            out.push_back(short(s));
            h2 = h1;
            h1 = s;
        }
        p += 0x0F;
    }
}

// Decodes one segment into interleaved stereo 16-bit.
bool DecodeSegment(DWORD offset, std::vector<short>& stereo) {
    stereo.clear();
    BYTE hdr[256];
    if (_fseeki64(g_mus, offset, SEEK_SET) || fread(hdr, 1, 8, g_mus) != 8 || memcmp(hdr, "SCHl", 4)) return false;
    DWORD hsize = U32(hdr + 4);
    if (hsize < 12 || hsize > sizeof(hdr) || fread(hdr + 8, 1, hsize - 8, g_mus) != hsize - 8) return false;
    DWORD p = memcmp(hdr + 8, "GSTR", 4) ? 12 : 16;
    int channels = 1;
    DWORD total = 0;
    while (p < hsize) {
        BYTE tag = hdr[p++];
        if (tag == 0xFF) break;
        if (tag >= 0xFC) continue;
        BYTE n = hdr[p++];
        DWORD v = 0;
        for (BYTE k = 0; k < n && p < hsize; ++k) v = v << 8 | hdr[p++];
        if (tag == 0x82) channels = int(v);
        else if (tag == 0x85) total = v;
    }
    if (channels < 1 || channels > 8) return false;
    std::vector<short> ch[2];
    int hist[8][2] = {};
    std::vector<BYTE> block;
    DWORD pos = offset + hsize;
    for (int guard = 0; guard < 100000; ++guard) {
        BYTE bh[8];
        if (_fseeki64(g_mus, pos, SEEK_SET) || fread(bh, 1, 8, g_mus) != 8) break;
        DWORD size = U32(bh + 4);
        if (size < 8) break;
        if (!memcmp(bh, "SCEl", 4)) break;
        if (!memcmp(bh, "SCDl", 4)) {
            block.resize(size);
            memcpy(block.data(), bh, 8);
            if (fread(block.data() + 8, 1, size - 8, g_mus) != size - 8) break;
            DWORD hdrLen = 12 + 4 * channels;
            if (size < hdrLen) break;
            DWORD n = BE32(&block[8]);
            for (int c = 0; c < channels && c < 2; ++c) {
                DWORD a = hdrLen + BE32(&block[12 + 4 * c]);
                DWORD b = c + 1 < channels ? hdrLen + BE32(&block[16 + 4 * c]) : size;
                if (a > size || b > size || a > b) return false;
                std::vector<short> tmp;
                DecodeChannel(&block[a], &block[b], hist[c][0], hist[c][1], tmp);
                if (tmp.size() > n) tmp.resize(n);
                ch[c].insert(ch[c].end(), tmp.begin(), tmp.end());
            }
        }
        pos += size;
    }
    if (channels == 1) ch[1] = ch[0];
    size_t frames = std::min(ch[0].size(), ch[1].size());
    if (total && total < frames) frames = total;
    stereo.resize(frames * 2);
    for (size_t i = 0; i < frames; ++i) { stereo[2 * i] = ch[0][i]; stereo[2 * i + 1] = ch[1][i]; }
    return frames > 0;
}

// ---- player ----------------------------------------------------------------------------------
HWAVEOUT g_out = nullptr;
HANDLE g_thread = nullptr, g_event = nullptr;
volatile LONG g_running = 0;
CRITICAL_SECTION g_lock;
short g_bufs[kNumBufs][kBufFrames * 2];
WAVEHDR g_hdrs[kNumBufs];
float g_volume = 0.7f;

// Shared state (under g_lock; the critical section is re-entrant, so events fired by the graph may post codes)
constexpr int kStop = -2;  // g_pending: an immediate branch to node -1 (stop now)
int g_theme = -1;          // >= 0 while the backend plays (the PFEATrax theme, or a preview's)
int g_pfTheme = 0;         // PFEATrax +0x144 = [0x9121E8]: the theme, PursuitID - 1
unsigned g_seed = 0;       // MW's bDefaultSeed
unsigned MwRandom(unsigned range) {   // bRandom
    const unsigned result = g_seed, next = result ^ 0x1d872b41u, temp = next ^ (next >> 5);
    g_seed = temp ^ (next ^ (temp << 0x1b));
    return result % range;
}
bool g_interactive = false;   // PFEATrax +0x148 == 1 (0x4DF1F2: interactive pursuit music)
unsigned g_lastValue = 0;  // PFEATrax +0x128: the last posted table value (0x4F0770 acts on a change only)
bool g_advanceTheme = false;  // PFEATrax +0x114 bit 0x10 (codes 19 / 20)
int g_node = -1;           // node currently playing
int g_pending = -1;        // node queued for when the current segment ends (kStop: stop)
bool g_cutNow = false;     // jump immediately instead of at the segment boundary
// B59: after the pursuit's outcome (mood frozen, 0x721560 skips the mood's Update) MW cuts the music where the part
// that resets the mood begins: PathFinder's part callback 0x4B6360 -> PartUpdate 0x704A20 (index 0 or 8 -> 999) ->
// 0x700ED0 (999 and not an ending part 5-7 -> -1) -> PFEATrax 0x4E7570 posts the area's ambient event, whose MPF
// branch is to node -1 immediate at VOLUME 0: all in the same millisecond (logs/2026-12-09-mw-states.log: sting node
// 1471 / 1469 part, mood -1 and post 0x0134209F at 22:53:45.160 / 22:58:58.442), so MW's sting is never heard.
// U2 adaptation: the mod's mood runs on the game thread, which stops while U2 holds the results page (live76 escape:
// sting played in full) and reads parts up to 0.1 s late (live76 bust: 62 ms + Stop's 150 ms fade audible); the cut is
// made here on the audio thread at the part's start instead. MW's ambient beds aren't played (EA Trax resumes).
bool g_outcomeCut = false;
int g_intensity = 40;      // the PathFinder controller ("Control", 0x4DFB80)
bool g_preview = false, g_cancelPreview = false;
unsigned g_generation = 0;
bool g_arrestPending = false;
int g_lastBranch = -1;     // the last node an event branched to (logs)
float g_gainTarget = 0.0f;
bool g_stopping = false;   // Stop(): fading out, then the graph is dropped
volatile LONG g_muted = 0;
// Pause menu: MW's SetSoundControlState 0x4B9080 ("PauseMenu", state 1, mask 0x3F at 0x8EE574) sets submixes 0-2 to
// rate 0 (0x4B24F0 -> SNDSYS 0x81D0A3, +0xF8 pitch, 0x1000 = 1.0), so the stream stops where it is and resumes there
// (0x4B2510, rate 0x1000). Frozen: silence out, nothing advances.
volatile LONG g_frozen = 0;
// PathFinder callbacks to the game (0x8294E0 registers 0x4B6360 / 0x4B6440): the playing part (PartUpdate) and
// InteractiveDone; read by the mood machine (nativespeech) on the game thread.
volatile LONG g_partReport = -1, g_partSeq = 0, g_interactiveDone = 0;
int g_lastPart = -1;

// Audio-thread state
std::vector<short> g_pcm;
size_t g_pos = 0;
int g_repeatLeft = 0;
float g_gain = 0.0f;

int PickBranch(const Node& n, int c) {
    for (const Branch& b : n.branches) if (c >= b.lo && c <= b.hi) return b.dst;
    return n.branches.empty() ? -1 : n.branches.back().dst;
}

// PathFinder's router lookup 0x82FF00(from, target): the router of the node the move starts from replaces a target
// node by its transition node (every entry is checked in order, so the last match wins and entries can chain). No
// router or from < 0: the target itself.
int Route(int from, int target) {
    if (from < 0 || from >= int(g_nodes.size()) || g_routerTable.empty()) return target;
    const int r = g_nodes[from].router;
    if (r <= 0 || r >= int(g_routerTable.size())) return target;
    const DWORD base = g_routerTable.front();
    for (DWORD k = g_routerTable[r - 1]; k < g_routerTable[r]; ++k) {
        const DWORD v = g_routerWords[k - base];
        if (target == int(v >> 16)) target = int(v & 0xFFFF);
    }
    return target;
}

void Queue(int node, bool now) {
    g_pending = node;
    g_cutNow = now;
}
void PostCodeLocked(int code);

// PathFinder's part callback (0x4B6360): the playing part changed. U2 adaptation: PathFinder's own callback timing
// isn't traced; the mod reports when a segment of another part (or the graph's end, part -1) starts.
void ReportPart(int part) {
    if (part == g_lastPart) return;
    g_lastPart = part;
    InterlockedExchange(&g_partReport, part);
    InterlockedIncrement(&g_partSeq);
}

// PathFinder CALLBACK actions (0x4B6440(track, id, value)): 0 sets PursuitID = [0x9121E8]; 1 nothing; 2 posts
// InteractiveDone; 3 posts PFEATrax Event code 0x13 (value 0) / 0x14 (value 1).
void Callback(int id, int value) {
    if (id == 0 && g_pursuitIdVar >= 0) g_vars[g_pursuitIdVar] = g_pfTheme;
    else if (id == 2) InterlockedExchange(&g_interactiveDone, 1);
    else if (id == 3) PostCodeLocked(value == 0 ? 0x13 : value == 1 ? 0x14 : -1);
}

int Special(int which) {   // CURRENTPART / CURRENTSECTION of the playing node
    if (g_node < 0 || g_node >= int(g_nodes.size())) return -1;
    return which == 3 ? g_nodes[g_node].part : which == 4 ? g_nodes[g_node].section : 0;
}
int Value(int type, int v) {
    if (type == 1) return Special(v);
    if (type == 2) return v >= 0 && v < int(g_vars.size()) ? g_vars[v] : 0;
    return v;
}
bool Compare(int a, int cmp, int b) {
    switch (cmp) { case 1: return a == b; case 2: return a != b; case 3: return a > b; case 4: return a < b;
                   case 5: return a >= b; case 6: return a <= b; default: return false; }
}

// Runs one MPF event (PathFinder: FUN_0082c490(handle, 0x01000000 | id) at 0x4F06B6). if / elif / else / endif nest;
// BRANCHTO queues its node for the next segment boundary, immediate ones now (node -1 = stop); SETVALUE sets a
// variable. U2 adaptation: WAITTIME / FADE / the other action types aren't run (no pursuit event 0..54 uses them).
void RunEvent(const Event& e) {
    struct Level { bool parent, taken, active; };
    std::vector<Level> stack;
    auto active = [&]() { return stack.empty() || stack.back().active; };
    for (const Action& a : e.actions) {
        if (a.type == 1) {
            const bool cond = Compare(Value(a.lt, short(a.act & 0xFFFF)), a.cmp, Value(a.rt, short(a.act >> 16)));
            if (a.assess == 1) { const bool p = active(); stack.push_back({p, p && cond, p && cond}); }
            else if (a.assess == 2 && !stack.empty()) { Level& l = stack.back(); l.active = l.parent && !l.taken && cond; l.taken |= l.active; }
            else if (a.assess == 3 && !stack.empty()) { Level& l = stack.back(); l.active = l.parent && !l.taken; l.taken = true; }
            else if (a.assess == 4 && !stack.empty()) stack.pop_back();
            continue;
        }
        if (!active()) continue;
        if (a.type == 4) {
            const int node = Value(a.rt, short(a.act & 0xFFFF));
            const bool now = (a.act >> 24) & 1;
            if (node < 0) { if (now) Queue(kStop, true); }
            else { Queue(node, now || (g_cutNow && g_pending == kStop) || g_node < 0); g_lastBranch = node; }
        } else if (a.type == 8) {
            const int var = (a.act >> 16) & 0xFF;
            if (a.lt == 2 && var < int(g_vars.size())) g_vars[var] = Value(a.rt, short(a.act & 0xFFFF));
        } else if (a.type == 13) {
            Callback(int(a.act >> 16), int(a.act & 0xFFFF));
        }
    }
}
const Event* EventById(unsigned id) {
    for (const Event& e : g_events) if (e.id == id) return &e;
    return nullptr;
}

// PFEATrax "Event" (0x4F0770, code = message +0x14): interactive (+0x148 == 1) -> the table value [0x8EE7E8 + (theme x
// 21 + code) x 8], else only codes 9 / 16; on a change of +0x128 the value is posted (0x01000000 | id = MPF event id).
// Codes 19 / 20 also set +0x114 bit 0x10: the theme advances (+0x144 = (+0x144 + 1) & 3, PursuitID = +0x144 + 1,
// 0x4E79A0). U2 adaptation: 0x4E79A0's call timing isn't traced; the theme advances at the post.
void PostCodeLocked(int code) {
    if (code < 0 || code > 20) return;
    if (!g_interactive && code != 9 && code != 16) return;
    const unsigned v = mwmusic::kCodes[g_pfTheme][code];
    if (v == g_lastValue) return;
    g_lastValue = v;
    if (code == 19 || code == 20) g_advanceTheme = true;
    if ((v >> 24) == 1) {
        if (const Event* e = EventById(v & 0xFFFFFF)) RunEvent(*e);
    }
    if (g_advanceTheme) {
        g_advanceTheme = false;
        g_pfTheme = (g_pfTheme + 1) & 3;
        if (g_pursuitIdVar >= 0) g_vars[g_pursuitIdVar] = g_pfTheme + 1;
        Log("music: theme advances to %d (PursuitID %d)", g_pfTheme, g_pfTheme + 1);
    }
}

// Advances the graph to the next node with audio; returns false when nothing (more) plays.
bool NextSegment() {
    EnterCriticalSection(&g_lock);
    int node = -1;
    const bool stop = g_pending == kStop;
    if (stop) { g_pending = -1; g_cutNow = false; }
    else if (g_pending >= 0) { node = g_pending; g_pending = -1; g_cutNow = false; g_repeatLeft = 0; }
    else if (g_node >= 0 && g_repeatLeft > 0) { node = g_node; --g_repeatLeft; }
    else if (g_node >= 0) node = PickBranch(g_nodes[g_node], g_intensity);
    else { LeaveCriticalSection(&g_lock); return false; }   // waiting for an event (e.g. 28 after Init)
    if (stop) {   // an immediate branch to -1 with nothing queued after it
        g_node = -1;
        LeaveCriticalSection(&g_lock);
        g_pcm.clear();
        testsession::AudioEvent("MUSIC", "GRAPH END", -1, "EVENT BRANCH TO -1; SOFTWARE PLAYBACK STOPPED");
        EnterCriticalSection(&g_lock); ReportPart(-1); LeaveCriticalSection(&g_lock);
        return false;
    }
    const unsigned generation = g_generation;
    // PathFinder resolves every move (an event's BRANCHTO, 0x82EFB0, and the next node at a segment's end, 0x830440)
    // through 0x830260(from = the track's current node, target): the target and each logic node walked after it go
    // through the current node's router (0x82FF00), so a cue from a pursuit part plays its transition piece first
    // (MW run 7: busted in part 106 -> event 54 -> node 409, routed to node 385, a 9.3 s ending, then 409's sting).
    const int from = g_node;
    const int asked = node;
    node = Route(from, node);
    if (node != asked) Log("music: router of node %d sends node %d to %d", from, asked, node);
    LeaveCriticalSection(&g_lock);
    for (int hops = 0; node >= 0 && node < int(g_nodes.size()) && hops < 64; ++hops) {
        const Node& n = g_nodes[node];
        if (n.sample >= 0 && n.sample < int(g_sampleOffset.size()) && !n.header) {
            if (!DecodeSegment(g_sampleOffset[n.sample], g_pcm)) {
                Log("music: could not decode segment %d", n.sample);
                testsession::AudioEvent("MUSIC", "REJECTED", node, "SEGMENT DECODE FAILED"); return false;
            }
            g_pos = 0;
            if (g_node != node) g_repeatLeft = n.repeat > 0 ? n.repeat : 0;
            EnterCriticalSection(&g_lock);
            if (generation != g_generation) { LeaveCriticalSection(&g_lock); return false; }
            if (g_outcomeCut && !g_preview && n.part != g_lastPart) {
                int index = -1;   // (0x4B6310: the part's index in the theme's codes)
                for (int i = 0; i < 9; ++i) if (n.part >= 0 && mwmusic::kCodes[g_pfTheme][i] == unsigned(n.part)) { index = i; break; }
                if (index == 0 || index == 8) {
                    Log("music: outcome cut at node %d (part %d, index %d): 0x704A20 999 -> 0x700ED0 -1 -> 0x4E7570 ambient event (branch to -1 immediate, volume 0)", node, n.part, index);
                    g_outcomeCut = false;
                    g_node = g_theme = g_pending = -1; g_cutNow = false; g_interactive = false; g_gainTarget = 0; ++g_generation;
                    ReportPart(-1);
                    LeaveCriticalSection(&g_lock);
                    g_gain = 0.0f; g_pcm.clear(); g_pos = 0;
                    testsession::AudioEvent("MUSIC", "STOP", node, "OUTCOME: MOOD ENDED AT THE STING PART; IMMEDIATE, VOLUME 0");
                    return false;
                }
            }
            if (g_node != node && !g_preview) Log("music node: %d started, controller %d (part %d)", node, g_intensity, n.part);   // as MWPursuitLog's `MW music node:`
            g_node = node;
            if (!g_preview) ReportPart(n.part);
            const bool preview = g_preview;
            LeaveCriticalSection(&g_lock);
            testsession::AudioEvent("MUSIC", "BACKEND PCM", node, preview ? "ISOLATED ARREST CUE DECODED; WAVEOUT BUFFER FILL" : "GAMEPLAY SEGMENT DECODED; WAVEOUT BUFFER FILL");
            return true;
        }
        // sample -1 is not an end marker in 0x830260: it only sets the track's channel set (repeat bits, when set, on
        // a node change) and is followed like any logic node; playback ends where a node has no branch (0x82FE00 < 0).
        // 46 of MW's 89 such nodes branch on (e.g. 1079 -> 1110, the bust sting after part 1078's ending piece).
        // U2 adaptation: the channel set isn't ported (the mod mixes a segment's first two channels).
        if (n.sample == -3) {                      // event node: PathFinder runs event `extra`, then its branch
            EnterCriticalSection(&g_lock);
            if (generation != g_generation) { LeaveCriticalSection(&g_lock); return false; }
            if (const Event* e = EventById(n.extra)) RunEvent(*e);
            int next = -1;
            const bool stopNow = g_pending == kStop;
            if (stopNow) { g_pending = -1; g_cutNow = false; }
            else if (g_pending >= 0) { next = g_pending; g_pending = -1; g_cutNow = false; }
            LeaveCriticalSection(&g_lock);
            if (stopNow) break;
            if (next >= 0) { node = Route(from, next); continue; }
        }
        node = Route(from, PickBranch(n, g_intensity));   // logic-only node: follow it (routed, as 0x830260)
    }
    EnterCriticalSection(&g_lock);
    if (generation != g_generation) { LeaveCriticalSection(&g_lock); return false; }
    g_node = -1;
    g_theme = -1;
    g_gainTarget = 0;
    if (!g_preview) ReportPart(-1);
    g_preview = false;
    g_interactive = false;   // U2 adaptation: nothing plays; MW's switch back to EA Trax (+0x148 = 0) isn't traced
    LeaveCriticalSection(&g_lock);
    testsession::AudioEvent("MUSIC", "GRAPH END", node, "NO NEXT AUDIO NODE; SOFTWARE PLAYBACK ENDED");
    g_pcm.clear();
    return false;
}

// NF14 Speedbreaker sweep (MW SNDSTRM_lowpass on the music stream with the PFEATrax filter frequency). U2 adaptation:
// MW's stream low-pass filter type isn't traced; a 2-pole Butterworth low-pass (RBJ biquad, Q 0.707) stands in.
volatile float g_lowPassHz = 65535.0f;
float g_lpz[2][2] = {};


void Fill(short* out) {
    const float master = game::MasterVolume();
    const float hz = g_lowPassHz;
    const bool filter = hz < 0.45f * kRate;
    float b0 = 1, b1 = 0, b2 = 0, a1 = 0, a2 = 0;
    if (filter) {
        const float w = 6.2831855f * hz / kRate, cw = cosf(w), alpha = sinf(w) / (2.0f * 0.70710678f), a0 = 1.0f + alpha;
        b0 = (1.0f - cw) * 0.5f / a0; b1 = (1.0f - cw) / a0; b2 = b0; a1 = -2.0f * cw / a0; a2 = (1.0f - alpha) / a0;
    } else {
        g_lpz[0][0] = g_lpz[0][1] = g_lpz[1][0] = g_lpz[1][1] = 0.0f;
    }
    for (int i = 0; i < kBufFrames; ++i) {
        if (g_frozen) { out[2 * i] = out[2 * i + 1] = 0; continue; }
        EnterCriticalSection(&g_lock);
        if (g_cancelPreview) { g_pcm.clear(); g_pos = 0; g_cancelPreview = false; }
        bool cut = g_cutNow && g_pending != -1;
        float target = g_muted ? 0.0f : g_gainTarget * g_volume * master;
        bool active = g_theme >= 0 || g_node >= 0;
        LeaveCriticalSection(&g_lock);
        g_gain += (target - g_gain) * 0.0002f;      // ~150 ms fades
        if (g_stopping && g_gain < 0.001f) {         // Stop()'s fade is done: drop the graph
            EnterCriticalSection(&g_lock);
            g_stopping = false; g_theme = g_node = g_pending = -1; g_cutNow = false; g_interactive = false; ++g_generation;
            ReportPart(-1);
            LeaveCriticalSection(&g_lock);
            g_pcm.clear(); g_pos = 0; cut = active = false;
        }
        if (cut || (active && g_pos >= g_pcm.size())) {
            if (!NextSegment()) { g_pcm.clear(); g_pos = 0; }
        }
        if (g_pos + 1 < g_pcm.size()) {
            out[2 * i] = short(g_pcm[g_pos] * g_gain);
            out[2 * i + 1] = short(g_pcm[g_pos + 1] * g_gain);
            g_pos += 2;
            if (filter)
                for (int c = 0; c < 2; ++c) {   // transposed direct form II
                    float x = out[2 * i + c], y = b0 * x + g_lpz[c][0];
                    g_lpz[c][0] = b1 * x - a1 * y + g_lpz[c][1];
                    g_lpz[c][1] = b2 * x - a2 * y;
                    out[2 * i + c] = short(fmaxf(-32768.0f, fminf(32767.0f, y)));
                }
        } else {
            out[2 * i] = out[2 * i + 1] = 0;
        }
    }
}

DWORD WINAPI AudioThread(LPVOID) {
    for (int i = 0; i < kNumBufs; ++i) { Fill(g_bufs[i]); waveOutWrite(g_out, &g_hdrs[i], sizeof(WAVEHDR)); }
    while (g_running) {
        WaitForSingleObject(g_event, 100);
        for (int i = 0; i < kNumBufs; ++i) {
            if (g_running && (g_hdrs[i].dwFlags & WHDR_DONE)) { Fill(g_bufs[i]); waveOutWrite(g_out, &g_hdrs[i], sizeof(WAVEHDR)); }
        }
    }
    return 0;
}

}  // namespace

bool Init(const char* pfdataDir, float volume) {
    if (g_out) return true;
    g_volume = volume;
    char path[MAX_PATH];
    sprintf_s(path, "%sMW_Music.mpf", pfdataDir);
    if (!LoadGraph(path)) { Log("music: could not read %s - set MWPath in the ini to enable MW's pursuit music", path); return false; }
    sprintf_s(path, "%sMW_Music.mus", pfdataDir);
    if (fopen_s(&g_mus, path, "rb") || !g_mus) { Log("music: could not open %s", path); return false; }
    InitializeCriticalSection(&g_lock);
    WAVEFORMATEX fmt = {};
    fmt.wFormatTag = WAVE_FORMAT_PCM;
    fmt.nChannels = 2;
    fmt.nSamplesPerSec = kRate;
    fmt.wBitsPerSample = 16;
    fmt.nBlockAlign = 4;
    fmt.nAvgBytesPerSec = kRate * 4;
    g_event = CreateEventA(nullptr, FALSE, FALSE, nullptr);
    if (waveOutOpen(&g_out, WAVE_MAPPER, &fmt, DWORD_PTR(g_event), 0, CALLBACK_EVENT) != MMSYSERR_NOERROR) {
        g_out = nullptr;
        Log("music: waveOut unavailable");
        return false;
    }
    for (int i = 0; i < kNumBufs; ++i) {
        g_hdrs[i] = {};
        g_hdrs[i].lpData = reinterpret_cast<LPSTR>(g_bufs[i]);
        g_hdrs[i].dwBufferLength = sizeof(g_bufs[i]);
        waveOutPrepareHeader(g_out, &g_hdrs[i], sizeof(WAVEHDR));
    }
    g_running = 1;
    g_thread = CreateThread(nullptr, 0, AudioThread, nullptr, 0, nullptr);
    // PFEATrax ctor 0x4F8830 (the draw 0x4F8A13): (bRandom(4) + 1) & 3. MW's bRandom (nfsmw bWare/Src/bMath.cpp) on bDefaultSeed, which
    // Main.cpp seeds at boot with bGetTicker() + 0x12345678 (bSetRandomSeed draws once). U2 adaptation: the ticker is
    // QueryPerformanceCounter's low word, and the seed starts fresh here (MW's earlier draws on it aren't replayed).
    // Until 2026-11-10 this was the unseeded CRT rand(): its first value 41 gave theme 2 on every boot (live20).
    {
        LARGE_INTEGER ticker{};
        QueryPerformanceCounter(&ticker);
        g_seed = unsigned(ticker.LowPart) + 0x12345678u;
        MwRandom(1);   // bSetRandomSeed
        g_pfTheme = int((MwRandom(4) + 1) & 3);
    }
    Log("music: Most Wanted pursuit music ready (%d nodes, %d segments, %d events, theme %d)", int(g_nodes.size()),
        int(g_sampleOffset.size()), int(g_events.size()), g_pfTheme);
    return g_thread != nullptr;
}

// B125: MW makes SFXObj_PFEATrax anew with each world it loads, and its ctor draws the theme again. Until 2026-12-31 the mod
// drew it once per launch, so a session with several races kept one theme (live86: theme 2 for all five chases). Chases
// within one world still share a theme, as in MW, unless codes 19 / 20 move it on.
void NewWorld() {
    if (!g_out) return;
    EnterCriticalSection(&g_lock);
    const bool free = g_theme < 0;   // never under a running theme
    if (free) g_pfTheme = int((MwRandom(4) + 1) & 3);
    LeaveCriticalSection(&g_lock);
    if (free) Log("music: world loaded, pursuit theme %d", g_pfTheme);
}

void Shutdown() {
    if (!g_out) return;
    g_running = 0;
    SetEvent(g_event);
    if (g_thread) { WaitForSingleObject(g_thread, 1000); CloseHandle(g_thread); g_thread = nullptr; }
    waveOutReset(g_out);
    for (int i = 0; i < kNumBufs; ++i) waveOutUnprepareHeader(g_out, &g_hdrs[i], sizeof(WAVEHDR));
    waveOutClose(g_out);
    g_out = nullptr;
    CloseHandle(g_event);
    if (g_mus) fclose(g_mus);
    g_mus = nullptr;
}

// PFEATrax switching to interactive pursuit music (0x4DF1F2..0x4DF2AA): PursuitID = theme + 1, +0x148 = 1, then the
// mood's "Init" message (the caller: nativespeech::MusicInit). MW's theme (+0x144) is (bRandom(4) + 1) & 3 once, in
// the PFEATrax ctor (0x4F8830); it advances only with codes 19 / 20.
void Begin() {
    testsession::AudioEvent("MUSIC", "REQUEST", g_pfTheme, "GAMEPLAY PURSUIT START (PFEATRAX INTERACTIVE)");
    if (!g_out) { testsession::AudioEvent("MUSIC", "REJECTED", g_pfTheme, "BACKEND UNAVAILABLE"); return; }
    EnterCriticalSection(&g_lock);
    if (g_preview) {
        testsession::AudioEvent("MUSIC", "STOP", g_pfTheme, "GAMEPLAY START RECLAIMED PREVIEW BACKEND");
        g_preview = false; g_node = -1; g_pending = -1; g_cancelPreview = true; ++g_generation;
    }
    g_arrestPending = false;
    g_outcomeCut = false;
    g_vars[g_pursuitIdVar] = g_pfTheme + 1;
    g_interactive = true;
    g_lastValue = 0;
    g_theme = g_pfTheme;
    g_gainTarget = 1.0f;
    g_stopping = false;
    InterlockedExchange(&g_interactiveDone, 0);
    testsession::AudioEvent("MUSIC", "QUEUED", g_pfTheme, "GAMEPLAY PURSUIT START ACCEPTED; EVENT 28 FROM THE MOOD");
    LeaveCriticalSection(&g_lock);
}

void PostCode(int code) {
    if (!g_out) return;
    EnterCriticalSection(&g_lock);
    const int before = g_lastBranch;
    PostCodeLocked(code);
    if (g_lastBranch != before) testsession::AudioEvent("MUSIC", "EVENT", g_lastBranch, "PFEATRAX EVENT CODE POSTED; MPF BRANCH QUEUED");
    LeaveCriticalSection(&g_lock);
}
// PFEATrax "Swap" (0x4DFC40): the table's code 18 (MPF event 30), the 600 s theme swap.
void Swap() { PostCode(18); }

void SetIntensity(int value) {
    if (!g_out) return;
    EnterCriticalSection(&g_lock);
    g_intensity = value < 0 ? 0 : value > 127 ? 127 : value;
    LeaveCriticalSection(&g_lock);
}

// PartUpdate (0x4B6360): the part's index in the theme's codes 0..20 (0x4B6310; -1 = none).
bool TakePart(int& index) {
    static LONG seen = 0;
    const LONG seq = g_partSeq;
    if (!g_out || seq == seen) return false;
    seen = seq;
    const int part = int(g_partReport);
    index = -1;
    for (int i = 0; i < 21; ++i) if (part >= 0 && mwmusic::kCodes[g_pfTheme][i] == unsigned(part)) { index = i; break; }
    return true;
}
bool TakeInteractiveDone() { return g_out && InterlockedExchange(&g_interactiveDone, 0) != 0; }
bool Audible() { return g_out && g_volume * game::MasterVolume() > 0.0f; }

// Outcome endings: 0x60AC20 posts code 0xE (escape, event 53) / 0xF (busted, event 54) while the music plays.
void End(bool busted, bool deferArrest) {
    testsession::AudioEvent("MUSIC", "REQUEST", busted ? 54 : 53, "GAMEPLAY OUTCOME ENDING");
    if (!g_out) { testsession::AudioEvent("MUSIC", "REJECTED", busted ? 54 : 53, "BACKEND UNAVAILABLE"); return; }
    EnterCriticalSection(&g_lock);
    if (g_interactive && busted && deferArrest) {
        // U2 adaptation: post MW's code 0xF when U2's arrest NIS starts playing, not during U2's preparation.
        g_arrestPending = true;
        testsession::AudioEvent("MUSIC", "DEFERRED", 15, "EVENT54 CODE 0xF; WAITING FOR U2 NIS PLAYBACK START");
    } else if (g_interactive) {
        const int before = g_lastBranch;
        PostCodeLocked(busted ? 0xF : 0xE);
        testsession::AudioEvent("MUSIC", "QUEUED", g_lastBranch != before ? g_lastBranch : -1, "GAMEPLAY OUTCOME ACCEPTED; MPF BRANCH AT THE SEGMENT BOUNDARY");
    } else testsession::AudioEvent("MUSIC", "REJECTED", busted ? 54 : 53, "NO INTERACTIVE MUSIC");
    LeaveCriticalSection(&g_lock);
}

void ReleaseArrestEnd(const char* reason) {
    if (!g_out) return;
    EnterCriticalSection(&g_lock);
    if (g_arrestPending) {
        g_arrestPending = false;
        const int before = g_lastBranch;
        PostCodeLocked(0xF);
        testsession::AudioEvent("MUSIC", "ARREST RELEASE", g_lastBranch != before ? g_lastBranch : -1, reason);
    }
    LeaveCriticalSection(&g_lock);
}
bool ArrestEndPending() {
    if (!g_out) return false;
    EnterCriticalSection(&g_lock); const bool pending = g_arrestPending; LeaveCriticalSection(&g_lock);
    return pending;
}
void Mute(bool muted) { g_muted = muted ? 1 : 0; }
void Freeze(bool frozen) {
    if ((g_frozen != 0) != frozen)
        Log("music: %s (MW PauseMenu submix rate %s) at node %d, sample %u of %u", frozen ? "frozen" : "resumed",
            frozen ? "0" : "0x1000", g_node, unsigned(g_pos), unsigned(g_pcm.size()));
    g_frozen = frozen ? 1 : 0;
}
void SetLowPass(float hz) { g_lowPassHz = hz; }

void ArmOutcomeCut() {   // B59: the pursuit's outcome froze the mood (nativespeech::PursuitEnded)
    if (!g_out) return;
    EnterCriticalSection(&g_lock); g_outcomeCut = g_interactive; LeaveCriticalSection(&g_lock);
}

bool Playing() {
    if (!g_out) return false;
    EnterCriticalSection(&g_lock); const bool active = g_theme >= 0 || g_node >= 0; LeaveCriticalSection(&g_lock);
    return active;
}
bool PreviewBusted(int theme) {
    testsession::AudioEvent("MUSIC", "REQUEST", theme, "ISOLATED ARREST PREVIEW; NO GAMEPLAY TRIGGER/OUTCOME");
    if (!g_out || theme < 0 || theme >= 4) { testsession::AudioEvent("MUSIC", "REJECTED", theme, "BACKEND UNAVAILABLE / THEME OUT OF RANGE"); return false; }
    EnterCriticalSection(&g_lock);
    if (g_theme >= 0 || g_node >= 0 || g_pending >= 0 || g_preview) {
        LeaveCriticalSection(&g_lock); testsession::AudioEvent("MUSIC", "REJECTED", theme, "ISOLATED PREVIEW REQUIRES IDLE MUSIC BACKEND"); return false;
    }
    g_theme = theme; g_preview = true; ++g_generation;
    Queue(mwmusic::kThemes[theme].bustedFrom, true); g_gainTarget = 1;
    const int target = mwmusic::kThemes[theme].bustedFrom;
    LeaveCriticalSection(&g_lock);
    testsession::AudioEvent("MUSIC", "QUEUED", target, "ISOLATED EVENT54 FROM-PART NODE; NOT NATURAL ARREST MUSIC EVIDENCE");
    return true;
}
// The player left gameplay for U2's front end (garage / shop entry): the MW music fades out (~150 ms) and stops.
// U2 adaptation: MW's own switch from PathFinder to the front-end music on a safehouse entry isn't traced; U2's
// garage plays its own music, so the pursuit graph (an ending piece, a sting) must not carry on inside it.
void Stop(const char* why) {
    if (!g_out) return;
    EnterCriticalSection(&g_lock);
    if (!g_preview && (g_theme >= 0 || g_node >= 0 || g_pending >= 0)) {
        g_stopping = true; g_gainTarget = 0;
        Log("music: stop (%s) at node %d", why, g_node);
        testsession::AudioEvent("MUSIC", "STOP", g_node, "LEFT GAMEPLAY FOR THE FRONT END; FADE OUT");
    }
    LeaveCriticalSection(&g_lock);
}
void StopPreview() {
    if (!g_out) return;
    EnterCriticalSection(&g_lock);
    if (g_preview) {
        g_preview = false; g_theme = g_node = g_pending = -1; g_gainTarget = 0; g_cutNow = false;
        g_cancelPreview = true; ++g_generation;
        testsession::AudioEvent("MUSIC", "STOP", -1, "ISOLATED PREVIEW CANCELLED; DEVICE TAIL <=455MS");
    }
    LeaveCriticalSection(&g_lock);
}
bool PreviewActive() {
    if (!g_out) return false;
    EnterCriticalSection(&g_lock); const bool active = g_preview; LeaveCriticalSection(&g_lock); return active;
}

}  // namespace music
