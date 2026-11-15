// FindPath: MW's PathFinder and AStarSearch (speed.exe 0x773D00, 0x7886F0..0x788FA0, 0x787C90, 0x788040), ported on
// the network wroad.cpp builds. Costs in 1/4 m (u16, 0x905CE4); nodes from one pool of 0xC00, at most 16 searches.
// Adaptations: the open / closed list look-ups (0x76D280 / 0x76D2D0, linear in MW) use a hash map - the same entries,
// found faster; time from QueryPerformanceCounter (MW: 0x45CE40 / 0x462430). Not ported: shortcut / race-route parts
// (nav mode 6, 0x76FDE0: U2 has none).
#include "wroad.h"
#include <math.h>
#include <algorithm>
#include <list>
#include <memory>
#include <unordered_map>

void Log(const char* fmt, ...);

namespace wroad {

int g_dbgPathFlips = 0, g_dbgPathsDone = 0, g_dbgMaxUsed = 0, g_dbgOutOfNodes = 0;   // test counters
bool g_dbgVerbose = false;

namespace {

// AStarNode (0x14 bytes in MW's AStarNodeSlotPool): parent (pool index, -1 root), segment, node, g / h in 1/4 m
struct AStarNode {
    int parent;
    short seg;
    short node;
    WORD g, h;
    bool used;
};
// MW's pool (0xC00) is sized for MW's network; U2's converted one has more segments (junctions modelled with more
// connectors), so the pool scales with the segment count against MW's L2RA.BUN (6538 segments), at least 0xC00.
int kNodePool = 0xC00;
int PoolSize() { return std::max(0xC00, int(0xC00 * double(g_segs.size()) / 6538.0 + 0.5)); }   // "AStarNodeSlotPool" (0x773D00)
constexpr int kSearchPool = 0x10;  // "AStarSearchSlotPool"
// Never destroyed, like g_searches below: ~Search frees its nodes here, and a search can outlive this file's statics at
// exit (live15 dump: g_fleeingCops -> ~Nav -> CancelPath -> ~Search read the freed g_pool at 0x807C).
std::vector<AStarNode>& g_pool = *new std::vector<AStarNode>;
std::vector<int>& g_free = *new std::vector<int>;
bool g_poolInit = false;

bool g_poolScaled = false;
void PoolInit() {
    if (!g_poolScaled && !g_segs.empty()) { kNodePool = PoolSize(); g_poolScaled = true; g_poolInit = false; }
    if (g_poolInit) return;
    g_pool.assign(kNodePool, AStarNode{});
    g_free.clear();
    for (int i = kNodePool - 1; i >= 0; --i) g_free.push_back(i);
    g_poolInit = true;
}
int PoolAlloc() {   // 0x463C70
    PoolInit();
    if (g_free.empty()) return -1;
    int i = g_free.back();
    g_free.pop_back();
    g_pool[i].used = true;
    return i;
}
void PoolFree(int i) {   // 0x463CA0
    if (i < 0 || !g_pool[i].used) return;
    g_pool[i].used = false;
    g_free.push_back(i);
}
int PoolFreeCount() { PoolInit(); return int(g_free.size()); }   // 0x45F150
}  // namespace
void SetNodePool(int n) { kNodePool = n; g_poolInit = false; g_poolScaled = true; }   // test aid
namespace {

// 0x76D1E0: g / h as u16 quarter metres, rounded
WORD Quarter(float m) {
    float v = m / 0.25f + 0.5f;
    if (v < 0.0f) v = 0.0f;
    if (v > 65535.0f) v = 65535.0f;
    return WORD(v);
}
float Dist3(const float* a, const float* b) {   // 0x4100A0
    float d[3] = {a[0] - b[0], a[1] - b[1], a[2] - b[2]};
    return sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
}
long long Key(int node, int seg) { return (long long(node) << 32) | unsigned(seg); }

double NowMs() {
    static LARGE_INTEGER f{};
    if (!f.QuadPart) QueryPerformanceFrequency(&f);
    LARGE_INTEGER c;
    QueryPerformanceCounter(&c);
    return double(c.QuadPart) * 1000.0 / double(f.QuadPart);
}

// 0x773B60: may the search enter segment s (entered at its node 0 when `atNode0`) for a nav of mode `mode`
bool SegmentAllowed(const Segment& s, bool atNode0, int mode) {
    const WORD fl = s.flags;
    const bool noEntry = (fl & 0x40) && !atNode0;
    switch (mode) {
    case 0:
        if (noEntry) return false;
        break;
    case 2:
    case 3:
        // (case 2's race-route check of flagged road records, 0x76FF00: U2 has none)
        if (noEntry) return false;
        if ((fl & 0x1000) || (fl & 0x2000)) return false;
        break;
    case 4:
        if (noEntry) return false;
        if ((fl & 0x1000) || (fl & 0x2000)) return false;
        break;
    case 6:
        if ((fl & 0x1000) || (fl & 0x2000)) return false;
        if (noEntry) return false;
        break;
    }
    return true;
}

struct Search {
    Nav* owner;
    int state = 0;       // +0x0C: 0 searching, 1 found, 2 out of nodes (best so far), 3 failed
    int result = -1;     // +0x10
    int calls = 0;       // +0x14
    int expanded = 0;    // +0x18
    double time = 0;     // +0x1C
    int goalNode = -1;   // +0x30 (-1: any end of the goal segment)
    int goalSeg = -1;    // +0x34
    float goal[3];       // +0x38
    // open list +0x44: sorted by f = g + h, largest first; the last is taken next (0x772350 with 0x764F80)
    std::vector<int> open;
    std::unordered_map<long long, int> openAt, closedAt;
    std::vector<int> closed;   // +0x4C

    ~Search() {
        for (int i : open) PoolFree(i);
        for (int i : closed) PoolFree(i);
    }
    float F(int i) const { return g_pool[i].h * 0.25f + g_pool[i].g * 0.25f; }
    // 0x772350: insert before the first entry whose f is below the new one's (0x764F80 returns 1 while f >= new f)
    void OpenInsert(int i) {
        const float f = F(i);
        size_t at = 0;
        while (at < open.size() && F(open[at]) >= f) ++at;
        open.insert(open.begin() + at, i);
        openAt[Key(g_pool[i].node, g_pool[i].seg)] = i;
    }
    void OpenAppend(int i) {   // the first root goes in as the list's tail
        open.push_back(i);
        openAt[Key(g_pool[i].node, g_pool[i].seg)] = i;
    }
    void Unlink(std::vector<int>& v, std::unordered_map<long long, int>& at, int i) {
        auto it = std::find(v.begin(), v.end(), i);
        if (it != v.end()) v.erase(it);
        at.erase(Key(g_pool[i].node, g_pool[i].seg));
    }
    float Step(float budget);
};

// PathFinder list (+0x48). Never destroyed: Navs in other files' statics (pursuit.cpp g_suspectTrack) cancel their
// search from their destructors at exit, which may run after this file's statics are gone (live test 6 crash dump).
std::list<std::unique_ptr<Search>>& g_searches = *new std::list<std::unique_ptr<Search>>;

int NewNode(int parent, int node, int seg, float g, float h) {   // 0x76D1E0
    int i = PoolAlloc();
    if (i < 0) return -1;
    AStarNode& n = g_pool[i];
    n.parent = parent;
    n.seg = short(seg);
    n.node = short(node);
    n.g = Quarter(g);
    n.h = Quarter(h);
    return i;
}

// 0x787C90: the search's goal is the segment nearest `goal` (a temporary nav placed there, 0x7862D0 with no direction
// weight); it starts from both ends of the nav's segment at no cost (the one it heads for first): the nav may turn round.
// Goal already on the nav's buffered road ahead (0x7700B0) -> found at once.
std::unique_ptr<Search> NewSearch(Nav& nav, const float* goal, const float* goalDir) {
    auto s = std::make_unique<Search>();
    s->owner = &nav;
    s->goal[0] = goal[0]; s->goal[1] = goal[1]; s->goal[2] = goal[2];
    Nav temp;
    temp.mode = nav.mode;
    temp.navType = 2;
    temp.f52 = nav.f52;
    temp.f53 = nav.f53;
    temp.skipConnectors = nav.skipConnectors;
    const float defDir[3] = {1.0f, 0.0f, 0.0f};
    temp.PlaceAt(goal, goalDir ? goalDir : defDir, false, 0.0f);
    if (!temp.valid) {
        s->state = 3;
        return s;
    }
    s->goalSeg = temp.seg;
    if (nav.InBuffer(s->goalSeg, false)) {
        s->state = 1;
        return s;
    }
    s->goalNode = goalDir ? g_segs[temp.seg].node[int(temp.dir)] : -1;
    const Segment& cs = g_segs[nav.seg];
    const int head = cs.node[int(nav.dir)];
    int r = NewNode(-1, head, nav.seg, 0.0f, Dist3(g_nodes[head].pos, s->goal));
    if (r >= 0) s->OpenAppend(r);
    if (nav.mode != 6) {
        const int other = cs.node[0] == head ? cs.node[1] : cs.node[0];   // 0x76DED0
        int r2 = NewNode(-1, other, nav.seg, 0.0f, Dist3(g_nodes[other].pos, s->goal));
        if (r2 >= 0) s->OpenInsert(r2);
    }
    return s;
}

// 0x788040: expand the cheapest open node until found, out of nodes, out of the open list or out of `budget` ms; then
// hand the path (at most 0x1FE segments, the goal end cut) to the nav. Returns the time used.
float Search::Step(float budget) {
    ++calls;
    const double t0 = NowMs();
    const int mode = owner->mode;
    const bool mode6 = mode == 6;
    if (state == 0) {
        while (state == 0) {
            if (open.empty()) break;
            if (budget < NowMs() - t0) break;
            const int ni = open.back();
            ++expanded;
            open.pop_back();
            const AStarNode n = g_pool[ni];
            openAt.erase(Key(n.node, n.seg));
            if (goalSeg == n.seg && (goalNode < 0 || goalNode == n.node)) {
                state = 1;
                result = ni;
                closed.push_back(ni);   // (MW keeps it unlinked; here it stays owned for freeing)
                closedAt[Key(n.node, n.seg)] = ni;
                break;
            }
            const Node& N = g_nodes[n.node];
            const int cnt = N.segCount;
            if (kNodePool - PoolFreeCount() > g_dbgMaxUsed) g_dbgMaxUsed = kNodePool - PoolFreeCount();
            if (PoolFreeCount() < cnt - 1) {
                ++g_dbgOutOfNodes;
                state = mode6 ? 3 : 2;   // bVar19 + 2: 2 = out of nodes, keep the best so far
                result = mode6 ? -1 : ni;
                closed.push_back(ni);
                closedAt[Key(n.node, n.seg)] = ni;
                break;
            }
            const bool curConnector = g_segs[n.seg].flags & kSegConnector;
            for (int k = 0; k < cnt; ++k) {
                const int si = N.segs[k];
                if (si == n.seg) continue;
                const Segment& s = g_segs[si];
                if (!(!curConnector || !(s.flags & kSegConnector) || mode == 0)) continue;
                if (!SegmentAllowed(s, N.index == s.node[0], mode)) continue;
                const int other = N.index == s.node[0] ? s.node[1] : s.node[0];
                const float g = n.g * 0.25f + SegLength(s);
                auto oi = openAt.find(Key(other, si));
                auto ci = closedAt.find(Key(other, si));
                const int om = oi == openAt.end() ? -1 : oi->second, cm = ci == closedAt.end() ? -1 : ci->second;
                if ((om < 0 || g < g_pool[om].g * 0.25f) && (cm < 0 || g < g_pool[cm].g * 0.25f)) {
                    if (om >= 0) { Unlink(open, openAt, om); PoolFree(om); }
                    if (cm >= 0) { Unlink(closed, closedAt, cm); PoolFree(cm); }
                    const float h = Dist3(g_nodes[other].pos, goal);
                    int nn = NewNode(ni, other, si, g, h);
                    if (nn >= 0) OpenInsert(nn);
                }
            }
            closed.push_back(ni);
            closedAt[Key(n.node, n.seg)] = ni;
        }
        if (state == 0 && open.empty()) {
            state = 3;
            result = -1;
        }
    }
    if (state > 0) {
        Nav& nav = *owner;
        bool giveUp = mode6;
        int count = 0;
        for (int i = result; i >= 0; i = g_pool[i].parent) {
            ++count;
            if (g_pool[i].parent < 0) break;
        }
        int node = result;
        while (node >= 0 && count >= 0x1FF) {
            --count;
            if (g_pool[node].parent < 0) { node = -1; break; }
            node = g_pool[node].parent;
        }
        if (count > 0) {
            nav.navType = 3;
            giveUp = false;
            if (nav.seg == goalSeg) {
                float d = (goal[0] - nav.pos[0]) * nav.fwd[0] + (goal[1] - nav.pos[1]) * nav.fwd[1] +
                          (goal[2] - nav.pos[2]) * nav.fwd[2];
                if (d < 0.0f) { nav.Flip(); giveUp = mode6; ++g_dbgPathFlips; }
            }
        }
        nav.pathCount = count;
        ++g_dbgPathsDone;
        if (int(nav.path.size()) < 0x1FE) nav.path.resize(0x1FE);
        while (node >= 0 && count > 0) {
            const AStarNode& a = g_pool[node];
            --count;
            nav.path[count] = WORD(a.seg);
            if (a.seg == nav.seg && a.node != g_segs[nav.seg].node[int(nav.dir)]) {
                if (g_dbgVerbose) {
                    const Segment& cs = g_segs[nav.seg];
                    Log("flip: nav seg %d (conn %d, len %.1f, t %.2f) dir %d, root node %d, path count %d, goal seg %d, state %d, "
                        "path %d %d %d %d", nav.seg, cs.flags & 1, SegLength(cs), nav.t, nav.dir, a.node, nav.pathCount, goalSeg,
                        state, nav.path[0], nav.pathCount > 1 ? nav.path[1] : -1, nav.pathCount > 2 ? nav.path[2] : -1,
                        nav.pathCount > 3 ? nav.path[3] : -1);
                }
                nav.Flip();
                giveUp = mode6;
                ++g_dbgPathFlips;
            }
            if (a.parent < 0) break;
            node = a.parent;
        }
        if (nav.mode == 3 && state != 1) nav.pathCount = 0;
        if (giveUp) {
            nav.navType = 2;
            nav.pathCount = 0;
            state = 3;
            result = -1;
        }
    }
    const double used = NowMs() - t0;
    time += used;
    return float(used);
}

}  // namespace

bool PathPending(const Nav& nav) {   // 0x770090 / 0x76D380
    for (auto& s : g_searches)
        if (s->owner == &nav) return true;
    return false;
}

void CancelPath(const Nav& nav) {   // 0x76D320
    g_searches.remove_if([&](const std::unique_ptr<Search>& s) { return s->owner == &nav; });
}

bool FindPath(Nav& nav, const float* goal, const float* goalDir) {   // 0x788F30 -> 0x7887C0
    if (!Loaded() || !nav.valid) return false;
    if (nav.path.size() < 0x1FE) nav.path.resize(0x1FE);   // +0x2E4 = malloc(0x3FC)
    if (PathPending(nav)) return true;
    CancelPath(nav);
    if (int(g_searches.size()) >= kSearchPool) return false;   // 0x45F140
    if (PoolFreeCount() <= 1) return false;
    g_searches.push_back(NewSearch(nav, goal, goalDir));
    return true;
}

void PathFinderService(float budget) {   // 0x7886F0
    float used = 0.0f;
    while (!g_searches.empty() && used < budget) {
        Search& s = *g_searches.front();
        used += s.Step(budget - used);
        if (s.state > 0) g_searches.pop_front();
        else break;   // (MW steps the same search again with what is left, which returns at once)
    }
}

void FindPathNow(Nav& nav, const float* goal, const float* goalDir) {   // 0x788FA0
    if (!FindPath(nav, goal, goalDir)) return;
    while (!g_searches.empty()) PathFinderService(1000.0f);   // 0x788770 with 0x447A0000
}

}  // namespace wroad
