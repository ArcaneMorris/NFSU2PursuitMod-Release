#include "wroad.h"
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <algorithm>
#include <map>
#include <numeric>
#include <unordered_map>

void Log(const char* fmt, ...);

namespace wroad {

std::vector<Node> g_nodes;
std::vector<Segment> g_segs;
std::vector<Profile> g_profiles;
// 0x9B3830: the profile of a node without one (+0xE < 0); MW's static is zero (no lanes).
const Profile kDefaultProfile = {};

bool Loaded() { return !g_segs.empty(); }
const Profile& ProfileOf(const Node& n) { return n.profile < 0 ? kDefaultProfile : g_profiles[n.profile]; }

// ---- Segment geometry (MW) ------------------------------------------------------------------------------------------

namespace {

// Control vectors: node 0's (0x404390: +0xE length x [0x8EB344] x +0x13..0x15 / 127) and node 1's (0x7647E0: +0xC x
// [0x9B3950] x +0x10..0x12 / 127).
void Ctrl0(const Segment& s, float* c) {
    float k = s.ctrlLen0 * kCtrlUnit * kDir;
    c[0] = s.ctrl0[0] * k; c[1] = s.ctrl0[1] * k; c[2] = s.ctrl0[2] * k;
}
void Ctrl1(const Segment& s, float* c) {
    float k = s.ctrlLen1 * kCtrlUnit * kDir;
    c[0] = s.ctrl1[0] * k; c[1] = s.ctrl1[1] * k; c[2] = s.ctrl1[2] * k;
}

// 0x76E0D0: the segment's cubic (0x5D0BF0 with the Bezier basis 0x8A3180) through p0, p0 + c0, p1 + c1, p1.
void Bezier(const Segment& s, float* P /* [4][3] */) {
    const float* a = g_nodes[s.node[0]].pos;
    const float* b = g_nodes[s.node[1]].pos;
    float c0[3], c1[3];
    Ctrl0(s, c0);
    Ctrl1(s, c1);
    for (int i = 0; i < 3; ++i) {
        P[0 + i] = a[i];
        P[3 + i] = a[i] + c0[i];
        P[6 + i] = b[i] + c1[i];
        P[9 + i] = b[i];
    }
}

}  // namespace

void SegPoint(const Segment& s, float t, float* out) {
    // 0x77B720: t clamped to [0, 1]
    if (t > 1.0f) t = 1.0f;
    else if (t < 0.0f) t = 0.0f;
    const float* a = g_nodes[s.node[0]].pos;
    const float* b = g_nodes[s.node[1]].pos;
    if (s.flags & kSegCurved) {
        float P[12];
        Bezier(s, P);
        // 0x5D0C70: [t^3 t^2 t 1] x basis 0x8A3180 x P
        float u = 1.0f - t, w0 = u * u * u, w1 = 3 * t * u * u, w2 = 3 * t * t * u, w3 = t * t * t;
        for (int i = 0; i < 3; ++i) out[i] = w0 * P[i] + w1 * P[3 + i] + w2 * P[6 + i] + w3 * P[9 + i];
        return;
    }
    for (int i = 0; i < 3; ++i) out[i] = (b[i] - a[i]) * t + a[i];
}

void SegTangent(const Segment& s, float t, float* out) {
    // 0x77B810: curved -> the cubic's derivative normalised (0x5D2D30), else the node-to-node direction (0x76DDA0)
    float d[3];
    if (s.flags & kSegCurved) {
        float P[12];
        Bezier(s, P);
        float u = 1.0f - t;
        for (int i = 0; i < 3; ++i)
            d[i] = 3 * u * u * (P[3 + i] - P[i]) + 6 * u * t * (P[6 + i] - P[3 + i]) + 3 * t * t * (P[9 + i] - P[6 + i]);
    } else {
        const float* a = g_nodes[s.node[0]].pos;
        const float* b = g_nodes[s.node[1]].pos;
        for (int i = 0; i < 3; ++i) d[i] = b[i] - a[i];
    }
    float l = sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
    if (l < 1e-6f) l = 1.0f;
    for (int i = 0; i < 3; ++i) out[i] = d[i] / l;
}

// ---- Conversion from U2's route banks (U2 adaptation: U2 has no WRoadNetwork) ----------------------------------------
//
// U2's RoutesFreeRoam.bin (chunk 0x34121) holds route banks: road polylines of 0x38-byte nodes (+0 x, +4 y, +0x12 height
// x 1/8 m, +0x14 / +0x16 road width either side x 1/256 m (U2 0x401B70: +0x16 on the side where U2's lateral 0x40CC40,
// (p - node) x dir, is positive = right of dir), +0x18 / +0x1A direction x 1/32767 (always along the bank's order)).
// Banks carry no junction records; a bank end joins the nearest node of every other bank within 15 m (as roads.cpp).
// Built in MW's form:
// - Nodes and segments: a bank's consecutive nodes = a road segment, Bezier with MW's straight-line control length
//   (chord / 3, as MW's linear segments store) along U2's node directions (MW's roads are Bezier too).
// - Intersections: MW's are road ends joined by connector segments (+0xA bit 0, Bezier); a node in the middle of a road
//   never branches (0x766680 / 0x774430). U2 joins roads node to node, so every U2 node with 3+ neighbours (and the
//   ones within 20 m of it) becomes an intersection: its edges are cut (at the middle; in thirds between two
//   intersections) and the cut points become road ends, joined pairwise by connectors whose controls point along each
//   road into the intersection. Control length = chord x MW's median for that turn angle (MW's own connectors, L2RA.BUN,
//   15-degree bins; tools/mw_roadnet.py).
// - Lane profiles: U2's lane bytes (+0x22) are route lines without a travel direction, so each node's profile is built
//   from its road widths: per side round(width / 4 m), at least 1 (MW's lanes are 3.99 m), type-1 lanes (MW traffic lane)
//   covering that side: the left side (+0x14, traffic against the node's direction) as the first group, the right
//   side (+0x16) as the second, in MW's order
//   (first group outer to inner, second inner to outer). No one-way or road records (U2 has none known).

namespace {

struct UNode {
    float p[3];      // U2 world
    float wl, wr;    // +0x14 (left of dir) / +0x16 (right of dir), metres
    float dir[2];    // +0x18 / +0x1A
    int bank;
};

// MW connectors' median control length / chord per 15-degree turn bin (0, 15, ... 165+), L2RA.BUN.
const float kConnectorRatio[12] = {0.338f, 0.358f, 0.361f, 0.376f, 0.397f, 0.581f,
                                   0.627f, 0.572f, 0.598f, 0.674f, 0.784f, 0.789f};

float Dist2D(const float* a, const float* b) { return hypotf(a[0] - b[0], a[1] - b[1]); }

int Find(std::vector<int>& p, int x) {
    while (p[x] != x) x = p[x] = p[p[x]];
    return x;
}

// One MW profile (deduplicated) for widths wr (first group) / wl.
int ProfileFor(float wr, float wl, std::map<std::pair<int, int>, int>& cache) {
    int qr = int(wr / kLaneUnit + 0.5f), ql = int(wl / kLaneUnit + 0.5f);
    auto key = std::make_pair(qr, ql);
    auto it = cache.find(key);
    if (it != cache.end()) return it->second;
    Profile pf = {};
    auto lane = [](float off, float w) {
        DWORD o = DWORD(int(off / kLaneUnit + 0.5f)) & 0x3FFF, wd = DWORD(int(w / kLaneUnit + 0.5f)) & 0x3FFF;
        return (o << 18) | (wd << 4) | 1u;   // type 1: MW's traffic lane
    };
    int kr = std::max(1, int(wr / 4.0f + 0.5f)), kl = std::max(1, int(wl / 4.0f + 0.5f));
    kr = std::min(kr, 7);
    kl = std::min(kl, 7);
    float lr = wr / kr, ll = wl / kl;
    int n = 0;
    // MW (0x76E340): the first group carries traffic against the node's orientation (travel heading for node 0 of a
    // segment along it), the second traffic along it; offsets are on the right of each one's travel
    for (int i = 0; i < kl; ++i) pf.lanes[n++] = lane((kl - i - 0.5f) * ll, ll);   // first group, outer to inner
    for (int j = 0; j < kr; ++j) pf.lanes[n++] = lane((j + 0.5f) * lr, lr);        // second group, inner to outer
    pf.count = BYTE(n);
    pf.first = BYTE(kl);
    g_profiles.push_back(pf);
    return cache[key] = int(g_profiles.size()) - 1;
}

void PackDir(const float* d, signed char* c) {
    float l = sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
    for (int i = 0; i < 3; ++i) c[i] = l > 1e-6f ? (signed char)lrintf(d[i] / l * 127.0f) : 0;
}

}  // namespace

bool Build(const char* path) {
    g_nodes.clear();
    g_segs.clear();
    g_profiles.clear();
    FILE* f = nullptr;
    if (fopen_s(&f, path, "rb") || !f) { Log("wroad: cannot open %s", path); return false; }
    fseek(f, 0, SEEK_END);
    std::vector<BYTE> d(size_t(ftell(f)));
    fseek(f, 0, SEEK_SET);
    bool ok = fread(d.data(), 1, d.size(), f) == d.size();
    fclose(f);
    if (!ok || d.size() < 8 || *reinterpret_cast<DWORD*>(&d[0]) != 0x34121) { Log("wroad: %s is not a route file", path); return false; }

    // U2 nodes and road edges
    std::vector<UNode> un;
    std::vector<std::pair<int, int>> bankEnds;
    size_t end = 8 + *reinterpret_cast<DWORD*>(&d[4]), p = 8;
    while (p + 0x8C <= end && p + 0x8C <= d.size()) {
        int n = *reinterpret_cast<WORD*>(&d[p + 0x34]);
        if (n <= 0 || p + 0x8C + size_t(n) * 0x38 > d.size()) break;
        int first = int(un.size());
        for (int k = 0; k < n; ++k) {
            const BYTE* e = &d[p + 0x8C + k * 0x38];
            const float* v = reinterpret_cast<const float*>(e);
            UNode u;
            u.p[0] = v[0]; u.p[1] = v[1]; u.p[2] = *reinterpret_cast<const short*>(e + 0x12) / 8.0f;
            u.wl = *reinterpret_cast<const WORD*>(e + 0x14) / 256.0f;
            u.wr = *reinterpret_cast<const WORD*>(e + 0x16) / 256.0f;
            u.dir[0] = *reinterpret_cast<const short*>(e + 0x18) / 32767.0f;
            u.dir[1] = *reinterpret_cast<const short*>(e + 0x1A) / 32767.0f;
            u.bank = int(bankEnds.size());
            un.push_back(u);
        }
        bankEnds.push_back({first, first + n - 1});
        p += 0x8C + size_t(n) * 0x38;
    }
    std::vector<UNode> orig;     // U2's nodes; un becomes the welded ones
    std::vector<int> welded;     // U2 node -> welded node
    // Weld: U2's banks overlap where one route hands over to the next (nodes of different banks within ~3 m, either
    // direction); MW has one road there. Nodes of different banks within 3.5 m (|dz| < 3 m) become one node.
    {
        const int U = int(un.size());
        std::vector<int> wp(U);
        std::iota(wp.begin(), wp.end(), 0);
        constexpr float kCell = 5.0f;
        std::unordered_map<long long, std::vector<int>> grid;
        auto key = [](int cx, int cy) { return (long long(cx) << 32) ^ unsigned(cy); };
        for (int i = 0; i < U; ++i) grid[key(int(floorf(un[i].p[0] / kCell)), int(floorf(un[i].p[1] / kCell)))].push_back(i);
        for (int i = 0; i < U; ++i) {
            int cx = int(floorf(un[i].p[0] / kCell)), cy = int(floorf(un[i].p[1] / kCell));
            for (int dx = -1; dx <= 1; ++dx)
                for (int dy = -1; dy <= 1; ++dy) {
                    auto it = grid.find(key(cx + dx, cy + dy));
                    if (it == grid.end()) continue;
                    for (int j : it->second)
                        if (j > i && un[j].bank != un[i].bank && Dist2D(un[i].p, un[j].p) < 3.5f &&
                            fabsf(un[i].p[2] - un[j].p[2]) < 3.0f)
                            wp[Find(wp, i)] = Find(wp, j);
                }
        }
        // one node per group: mean position, the first member's direction, the widest widths seen along it
        std::vector<int> gid(U, -1), first;
        std::vector<UNode> merged;
        std::vector<int> cnt;
        for (int i = 0; i < U; ++i) {
            int r = Find(wp, i);
            if (gid[r] < 0) { gid[r] = int(merged.size()); merged.push_back(un[i]); cnt.push_back(1); continue; }
            UNode& m = merged[gid[r]];
            int c = cnt[gid[r]]++;
            for (int k = 0; k < 3; ++k) m.p[k] = (m.p[k] * c + un[i].p[k]) / (c + 1);
            bool along = m.dir[0] * un[i].dir[0] + m.dir[1] * un[i].dir[1] >= 0;
            m.wl = std::max(m.wl, along ? un[i].wl : un[i].wr);
            m.wr = std::max(m.wr, along ? un[i].wr : un[i].wl);
        }
        std::vector<int> to(U);
        for (int i = 0; i < U; ++i) to[i] = gid[Find(wp, i)];
        welded = std::move(to);
        orig.swap(un);
        un.swap(merged);
    }
    const int N = int(un.size());
    std::vector<std::vector<int>> adj(N);
    auto link = [&](int a, int b) {   // (welded node indices)
        if (a == b) return;
        for (int x : adj[a]) if (x == b) return;
        adj[a].push_back(b);
        adj[b].push_back(a);
    };
    std::vector<std::vector<int>> banksOf(N);
    for (size_t i = 0; i < orig.size(); ++i) {
        auto& v = banksOf[welded[i]];
        if (std::find(v.begin(), v.end(), orig[i].bank) == v.end()) v.push_back(orig[i].bank);
    }
    for (auto& be : bankEnds)
        for (int i = be.first; i < be.second; ++i) link(welded[i], welded[i + 1]);
    // junctions (as roads.cpp): a bank end not welded to another bank joins the nearest node of every other bank
    // within 15 m
    int links = 0;
    {
        constexpr float kCell = 50.0f;
        std::unordered_map<long long, std::vector<int>> grid;
        auto key = [](int cx, int cy) { return (long long(cx) << 32) ^ unsigned(cy); };
        for (size_t i = 0; i < orig.size(); ++i)
            grid[key(int(floorf(orig[i].p[0] / kCell)), int(floorf(orig[i].p[1] / kCell)))].push_back(int(i));
        for (auto& be : bankEnds)
            for (int e : {be.first, be.second}) {
                if (banksOf[welded[e]].size() > 1) continue;
                int cx = int(floorf(orig[e].p[0] / kCell)), cy = int(floorf(orig[e].p[1] / kCell));
                std::unordered_map<int, std::pair<float, int>> best;
                for (int dx = -1; dx <= 1; ++dx)
                    for (int dy = -1; dy <= 1; ++dy) {
                        auto it = grid.find(key(cx + dx, cy + dy));
                        if (it == grid.end()) continue;
                        for (int j : it->second) {
                            if (orig[j].bank == orig[e].bank) continue;
                            if (fabsf(orig[j].p[2] - orig[e].p[2]) > 4.0f) continue;   // a road above or below
                            float dd = Dist2D(orig[e].p, orig[j].p);
                            if (dd > 15.0f) continue;
                            auto b = best.find(orig[j].bank);
                            if (b == best.end() || dd < b->second.first) best[orig[j].bank] = {dd, j};
                        }
                    }
                for (auto& kv : best) { link(welded[e], welded[kv.second.second]); ++links; }
            }
    }
    // intersections: nodes with 3+ neighbours, merged with junction neighbours closer than 20 m
    std::vector<int> par(N);
    std::iota(par.begin(), par.end(), 0);
    std::vector<char> junc(N, 0);
    for (int i = 0; i < N; ++i) junc[i] = adj[i].size() >= 3;
    for (int i = 0; i < N; ++i)
        if (junc[i])
            for (int j : adj[i])
                if (junc[j] && Dist2D(un[i].p, un[j].p) < 20.0f) par[Find(par, i)] = Find(par, j);
    auto cluster = [&](int i) { return junc[i] ? Find(par, i) : -1; };

    // MW nodes: kept U2 nodes, then cut points
    std::vector<int> mwOf(N, -1);
    std::vector<float> mwDir;   // per MW node: the profile's orientation (U2 world, 2D)
    std::vector<float> mwW;     // per MW node: its widths left / right of that orientation
    std::map<std::pair<int, int>, int> profCache;
    auto addNode = [&](const float* u, float wl, float wr, const float* dir2) {
        Node n = {};
        ToMW(u, n.pos);
        n.index = short(g_nodes.size());
        n.profile = short(ProfileFor(wr, wl, profCache));
        g_nodes.push_back(n);
        mwDir.push_back(dir2[0]);
        mwDir.push_back(dir2[1]);
        mwW.push_back(wl);
        mwW.push_back(wr);
        return int(g_nodes.size()) - 1;
    };
    for (int i = 0; i < N; ++i)
        if (!junc[i]) mwOf[i] = addNode(un[i].p, un[i].wl, un[i].wr, un[i].dir);

    // road end at an intersection: MW node, the U2 node inside the intersection its cut edge led to, direction in
    struct Arm { int node, inside; float in[2]; };
    std::unordered_map<int, std::vector<Arm>> arms;
    struct Edge { int a, b; float ta[2], tb[2]; };   // MW road segment: nodes and tangents along a -> b (U2 2D)
    std::vector<Edge> roads;
    auto lerpNode = [&](int a, int b, float t) {
        float u[3];
        for (int k = 0; k < 3; ++k) u[k] = un[a].p[k] + (un[b].p[k] - un[a].p[k]) * t;
        float dir[2] = {un[b].p[0] - un[a].p[0], un[b].p[1] - un[a].p[1]};
        float l = hypotf(dir[0], dir[1]);
        if (l > 1e-4f) { dir[0] /= l; dir[1] /= l; }
        // the profile is oriented along a -> b: each end's widths as seen along that way
        auto side = [&](int i, float* wl, float* wr) {
            bool along = un[i].dir[0] * dir[0] + un[i].dir[1] * dir[1] >= 0;
            *wl = along ? un[i].wl : un[i].wr;
            *wr = along ? un[i].wr : un[i].wl;
        };
        float al, ar, bl, br;
        side(a, &al, &ar);
        side(b, &bl, &br);
        return addNode(u, al + (bl - al) * t, ar + (br - ar) * t, dir);
    };
    // node tangent along a -> b: the U2 node direction, turned round when the bank runs the other way
    auto tangent = [&](int i, const float* along, float* t) {
        float s = un[i].dir[0] * along[0] + un[i].dir[1] * along[1] < 0 ? -1.0f : 1.0f;
        t[0] = un[i].dir[0] * s;
        t[1] = un[i].dir[1] * s;
    };
    for (int a = 0; a < N; ++a)
        for (int b : adj[a]) {
            if (b < a) continue;
            int ca = cluster(a), cb = cluster(b);
            if (ca >= 0 && ca == cb) continue;   // inside one intersection
            float ab[2] = {un[b].p[0] - un[a].p[0], un[b].p[1] - un[a].p[1]};
            float l = hypotf(ab[0], ab[1]);
            if (l < 1e-3f) continue;
            float u[2] = {ab[0] / l, ab[1] / l};
            if (ca < 0 && cb < 0) {
                Edge e{mwOf[a], mwOf[b]};
                tangent(a, u, e.ta);
                tangent(b, u, e.tb);
                roads.push_back(e);
            } else if (ca >= 0 && cb >= 0) {   // between two intersections: road piece in the middle third
                int m1 = lerpNode(a, b, 1.0f / 3.0f), m2 = lerpNode(a, b, 2.0f / 3.0f);
                roads.push_back({m1, m2, {u[0], u[1]}, {u[0], u[1]}});
                arms[ca].push_back({m1, a, {-u[0], -u[1]}});
                arms[cb].push_back({m2, b, {u[0], u[1]}});
            } else {   // one end in an intersection: cut at the middle
                int m = lerpNode(a, b, 0.5f);
                if (ca >= 0) {
                    Edge e{m, mwOf[b], {u[0], u[1]}};
                    tangent(b, u, e.tb);
                    roads.push_back(e);
                    arms[ca].push_back({m, a, {-u[0], -u[1]}});
                } else {
                    Edge e{mwOf[a], m, {0, 0}, {u[0], u[1]}};
                    tangent(a, u, e.ta);
                    roads.push_back(e);
                    arms[cb].push_back({m, b, {u[0], u[1]}});
                }
            }
        }

    // segments
    int dropped = 0, connectors = 0;
    // len0 / len1: control lengths at node 0 / 1 in metres (< 0: chord / 3, MW's straight-line value)
    auto addSeg = [&](int a, int b, const float* ta, const float* tb, bool connector, float len0, float len1) -> bool {
        Node &na = g_nodes[a], &nb = g_nodes[b];
        if (na.segCount >= 7 || nb.segCount >= 7) { ++dropped; return false; }
        Segment s = {};
        s.node[0] = WORD(a);
        s.node[1] = WORD(b);
        s.road = -1;
        s.index = short(g_segs.size());
        s.flags = kSegCurved | (connector ? kSegConnector : 0);
        float ua[3], ub[3];
        ToU2(na.pos, ua);
        ToU2(nb.pos, ub);
        float chord = sqrtf((ub[0] - ua[0]) * (ub[0] - ua[0]) + (ub[1] - ua[1]) * (ub[1] - ua[1]) + (ub[2] - ua[2]) * (ub[2] - ua[2]));
        if (len0 < 0) len0 = chord / 3.0f;
        if (len1 < 0) len1 = chord / 3.0f;
        // control at node 0 points along the segment, node 1's back into it; MW's are level (y = 0) on straight pieces
        float c0u[3] = {ta[0], ta[1], 0}, c1u[3] = {-tb[0], -tb[1], 0}, c0[3], c1[3];
        ToMW(c0u, c0);
        ToMW(c1u, c1);
        PackDir(c0, s.ctrl0);
        PackDir(c1, s.ctrl1);
        s.ctrlLen0 = WORD(std::min(65535.0f, len0 / kCtrlUnit + 0.5f));
        s.ctrlLen1 = WORD(std::min(65535.0f, len1 / kCtrlUnit + 0.5f));
        // lane groups: flipped at an end whose profile runs against the segment there
        int ia = a * 2, ib = b * 2;
        if (mwDir[ia] * ta[0] + mwDir[ia + 1] * ta[1] < 0) s.flags |= kSegFlip0;
        if (mwDir[ib] * tb[0] + mwDir[ib + 1] * tb[1] < 0) s.flags |= kSegFlip1;
        // length = arc length (MW's connectors store the curve's, not the chord)
        g_segs.push_back(s);
        float len = 0, prev[3], q[3];
        SegPoint(g_segs.back(), 0, prev);
        for (int k = 1; k <= 32; ++k) {
            SegPoint(g_segs.back(), k / 32.0f, q);
            len += sqrtf((q[0] - prev[0]) * (q[0] - prev[0]) + (q[1] - prev[1]) * (q[1] - prev[1]) + (q[2] - prev[2]) * (q[2] - prev[2]));
            memcpy(prev, q, sizeof q);
        }
        g_segs.back().length = WORD(std::min(65535.0f, len / kLengthUnit + 0.5f));
        na.segs[na.segCount++] = WORD(s.index);
        nb.segs[nb.segCount++] = WORD(s.index);
        return true;
    };
    // Road segments. MW's are long Bezier pieces (L2RA.BUN: median 30 m, p90 76 m) while U2's polylines have a node
    // every ~16 m, which more than doubles the nodes FindPath's A* has to search (its pool holds 0xC00). A run of
    // mid-road edges (nodes with two road edges and no connectors) becomes one segment while the Bezier from its first
    // to its last node (controls along the end tangents, their lengths least-squares fitted to U2's polyline) stays
    // within 0.75 m of the polyline, the widths at the dropped nodes within 1 m of the ends' interpolation, and the run
    // at most 100 m.
    std::vector<std::vector<std::pair<int, bool>>> inc(g_nodes.size());   // node -> (edge, edge starts here)
    for (size_t i = 0; i < roads.size(); ++i) {
        inc[roads[i].a].push_back({int(i), true});
        inc[roads[i].b].push_back({int(i), false});
    }
    std::vector<char> isArm(g_nodes.size(), 0);
    for (auto& kv : arms) for (auto& a : kv.second) isArm[a.node] = 1;
    auto interior = [&](int n) { return inc[n].size() == 2 && !isArm[n]; };
    std::vector<char> edgeDone(roads.size(), 0);
    int merged = 0;
    // fit a run of nodes q with unit tangents t0 (at q[0], along the run) and t1 (at its end, along)
    auto fitRun = [&](const std::vector<int>& q, const float* t0, const float* t1, float* l0, float* l1) -> bool {
        std::vector<float> P(q.size() * 2), cum(q.size(), 0.0f);
        for (size_t k = 0; k < q.size(); ++k) {
            float u[3];
            ToU2(g_nodes[q[k]].pos, u);
            P[2 * k] = u[0];
            P[2 * k + 1] = u[1];
            if (k) cum[k] = cum[k - 1] + hypotf(P[2 * k] - P[2 * k - 2], P[2 * k + 1] - P[2 * k - 1]);
        }
        const float lp = cum.back();
        if (lp > 100.0f || lp < 0.5f) return false;
        const float* pa = &P[0];
        const float* pb = &P[P.size() - 2];
        const float d1[2] = {-t1[0], -t1[1]};
        auto at = [&](float t, float* qq) {
            float sv = t * lp;
            size_t sg = 1;
            while (sg + 1 < q.size() && cum[sg] < sv) ++sg;
            float f = cum[sg] > cum[sg - 1] ? (sv - cum[sg - 1]) / (cum[sg] - cum[sg - 1]) : 0.0f;
            qq[0] = P[2 * (sg - 1)] + (P[2 * sg] - P[2 * (sg - 1)]) * f;
            qq[1] = P[2 * (sg - 1) + 1] + (P[2 * sg + 1] - P[2 * (sg - 1) + 1]) * f;
        };
        double m11 = 0, m12 = 0, m22 = 0, r1 = 0, r2 = 0;
        for (int k = 1; k < 16; ++k) {
            float t = k / 16.0f, qq[2];
            at(t, qq);
            float u = 1 - t, w0 = u * u * u + 3 * u * u * t, w3 = 3 * u * t * t + t * t * t;
            float ka = 3 * u * u * t, kb = 3 * u * t * t;
            float r[2] = {qq[0] - (pa[0] * w0 + pb[0] * w3), qq[1] - (pa[1] * w0 + pb[1] * w3)};
            float A[2] = {ka * t0[0], ka * t0[1]}, B[2] = {kb * d1[0], kb * d1[1]};
            m11 += A[0] * A[0] + A[1] * A[1];
            m12 += A[0] * B[0] + A[1] * B[1];
            m22 += B[0] * B[0] + B[1] * B[1];
            r1 += A[0] * r[0] + A[1] * r[1];
            r2 += B[0] * r[0] + B[1] * r[1];
        }
        double det = m11 * m22 - m12 * m12;
        if (fabs(det) < 1e-6) return false;
        float la = float((r1 * m22 - r2 * m12) / det), lb = float((m11 * r2 - m12 * r1) / det);
        const float chord = hypotf(pb[0] - pa[0], pb[1] - pa[1]);
        if (!(la > 0.05f * chord && lb > 0.05f * chord && la < chord && lb < chord)) return false;
        for (int k = 1; k < 32; ++k) {
            float t = k / 32.0f, qq[2];
            at(t, qq);
            float u = 1 - t, w0 = u * u * u + 3 * u * u * t, w3 = 3 * u * t * t + t * t * t;
            float ka = 3 * u * u * t * la, kb = 3 * u * t * t * lb;
            float bx = pa[0] * w0 + pb[0] * w3 + ka * t0[0] + kb * d1[0];
            float by = pa[1] * w0 + pb[1] * w3 + ka * t0[1] + kb * d1[1];
            if (hypotf(bx - qq[0], by - qq[1]) > 0.75f) return false;
        }
        // widths at the dropped nodes against the ends' (each seen along the run)
        auto widths = [&](int n, const float* along, float* wl, float* wr) {
            bool same = mwDir[2 * n] * along[0] + mwDir[2 * n + 1] * along[1] >= 0;
            *wl = same ? mwW[2 * n] : mwW[2 * n + 1];
            *wr = same ? mwW[2 * n + 1] : mwW[2 * n];
        };
        float al, ar, bl, br;
        widths(q.front(), t0, &al, &ar);
        widths(q.back(), t1, &bl, &br);
        for (size_t k = 1; k + 1 < q.size(); ++k) {
            float f = cum[k] / lp, along[2] = {P[2 * k + 2] - P[2 * k - 2], P[2 * k + 3] - P[2 * k - 1]}, wl, wr;
            widths(q[k], along, &wl, &wr);
            if (fabsf(wl - (al + (bl - al) * f)) > 1.0f || fabsf(wr - (ar + (br - ar) * f)) > 1.0f) return false;
        }
        *l0 = la;
        *l1 = lb;
        return true;
    };
    struct Run { int a, b; float ta[2], tb[2], l0, l1; };
    std::vector<Run> runs;
    // the tangent along travel at the start / end of edge e travelled from node `from`
    auto startTan = [&](int e, int from, float* t) {
        const Edge& E = roads[e];
        bool fwd = E.a == from;
        t[0] = fwd ? E.ta[0] : -E.tb[0];
        t[1] = fwd ? E.ta[1] : -E.tb[1];
    };
    auto endTan = [&](int e, int from, float* t) {
        const Edge& E = roads[e];
        bool fwd = E.a == from;
        t[0] = fwd ? E.tb[0] : -E.ta[0];
        t[1] = fwd ? E.tb[1] : -E.ta[1];
    };
    auto walk = [&](int start, int firstEdge) {
        std::vector<int> q{start};
        int cur = start, e = firstEdge;
        float runT0[2], tEnd[2];
        startTan(e, start, runT0);
        float l0 = -1, l1 = -1;
        for (;;) {
            edgeDone[e] = 1;
            const Edge& E = roads[e];
            const int next = E.a == cur ? E.b : E.a;
            float tNext[2];
            endTan(e, cur, tNext);
            q.push_back(next);
            if (q.size() > 2) {
                float fl0, fl1;
                if (fitRun(q, runT0, tNext, &fl0, &fl1)) {
                    l0 = fl0;
                    l1 = fl1;
                } else {   // close the run at cur, start a new one there with this edge
                    q.pop_back();
                    runs.push_back({q.front(), cur, {runT0[0], runT0[1]}, {tEnd[0], tEnd[1]}, l0, l1});
                    merged += int(q.size()) - 2;
                    q.assign({cur, next});
                    startTan(e, cur, runT0);
                    l0 = l1 = -1;
                }
            }
            tEnd[0] = tNext[0];
            tEnd[1] = tNext[1];
            cur = next;
            if (!interior(cur) || cur == start) break;
            int ne = -1;
            for (auto& ie : inc[cur]) if (ie.first != e && !edgeDone[ie.first]) ne = ie.first;
            if (ne < 0) break;
            e = ne;
        }
        runs.push_back({q.front(), cur, {runT0[0], runT0[1]}, {tEnd[0], tEnd[1]}, l0, l1});
        merged += int(q.size()) - 2;
    };
    for (size_t n = 0; n < inc.size(); ++n)
        if (!interior(int(n)))
            for (auto& ie : inc[n]) if (!edgeDone[ie.first]) walk(int(n), ie.first);
    for (size_t i = 0; i < roads.size(); ++i)   // loops of mid-road nodes only
        if (!edgeDone[i]) walk(roads[i].a, int(i));
    for (auto& r : runs) addSeg(r.a, r.b, r.ta, r.tb, false, r.l0, r.l1);
    // Connectors follow U2's own road through the intersection: for each pair of arms, the shortest path over the U2
    // edges inside the intersection; none (or a detour longer than 1.5 x chord + 10 m) -> no connector. Its Bezier
    // keeps MW's form (controls along each road into the intersection) with the two control lengths least-squares
    // fitted to that path; MW's median ratio for the turn angle (kConnectorRatio) where the fit fails.
    // Gentlest turns first: where an intersection has more arms than MW's 7 segments per node allow, the sharpest
    // turns are the ones left out.
    struct Con { int i, j; float turn, len0, len1; };
    int detours = 0, fitted = 0, unfit = 0;
    std::vector<float> dist(N, 1e30f);
    std::vector<int> prev(N, -1);
    for (auto& kv : arms) {
        auto& v = kv.second;
        const int cl = kv.first;
        std::vector<Con> cs;
        for (size_t i = 0; i < v.size(); ++i)
            for (size_t j = i + 1; j < v.size(); ++j) {
                if (v[i].node == v[j].node) continue;
                // path inside the intersection (Dijkstra over its nodes)
                std::vector<int> touched{v[i].inside};
                dist[v[i].inside] = 0;
                std::vector<std::pair<float, int>> open{{0.0f, v[i].inside}};
                while (!open.empty()) {
                    std::pop_heap(open.begin(), open.end(), std::greater<>());
                    auto [dd, x] = open.back();
                    open.pop_back();
                    if (dd > dist[x] || x == v[j].inside) continue;
                    for (int y : adj[x]) {
                        if (cluster(y) != cl) continue;
                        float nd = dd + Dist2D(un[x].p, un[y].p);
                        if (nd < dist[y]) {
                            if (dist[y] > 1e29f) touched.push_back(y);
                            dist[y] = nd;
                            prev[y] = x;
                            open.push_back({nd, y});
                            std::push_heap(open.begin(), open.end(), std::greater<>());
                        }
                    }
                }
                bool reached = dist[v[j].inside] < 1e29f;
                std::vector<const float*> path;
                if (reached)
                    for (int x = v[j].inside; x >= 0; x = x == v[i].inside ? -1 : prev[x]) path.push_back(un[x].p);
                for (int x : touched) { dist[x] = 1e30f; prev[x] = -1; }
                if (!reached) continue;
                float pa[3], pb[3];
                ToU2(g_nodes[v[i].node].pos, pa);
                ToU2(g_nodes[v[j].node].pos, pb);
                std::reverse(path.begin(), path.end());
                path.insert(path.begin(), pa);
                path.push_back(pb);
                std::vector<float> cum(path.size(), 0.0f);
                for (size_t k = 1; k < path.size(); ++k) cum[k] = cum[k - 1] + Dist2D(path[k - 1], path[k]);
                float chord = Dist2D(pa, pb), lp = cum.back();
                if (chord < 0.5f || lp > 1.5f * chord + 10.0f) { ++detours; continue; }
                // turn from arm i's way in to arm j's way out (= -in of j)
                float c = std::max(-1.0f, std::min(1.0f, -(v[i].in[0] * v[j].in[0] + v[i].in[1] * v[j].in[1])));
                float turn = acosf(c) * 57.29578f;
                // least squares: B(t) = base(t) + a A(t) + b B(t), t = arc-length fraction along the path
                const float *d0 = v[i].in, *d1 = v[j].in;
                double m11 = 0, m12 = 0, m22 = 0, r1 = 0, r2 = 0;
                for (int k = 1; k < 16; ++k) {
                    float t = k / 16.0f, s = t * lp, q[2];
                    size_t seg = 1;
                    while (seg + 1 < path.size() && cum[seg] < s) ++seg;
                    float f = cum[seg] > cum[seg - 1] ? (s - cum[seg - 1]) / (cum[seg] - cum[seg - 1]) : 0.0f;
                    q[0] = path[seg - 1][0] + (path[seg][0] - path[seg - 1][0]) * f;
                    q[1] = path[seg - 1][1] + (path[seg][1] - path[seg - 1][1]) * f;
                    float u = 1 - t, w0 = u * u * u + 3 * u * u * t, w3 = 3 * u * t * t + t * t * t;
                    float ka = 3 * u * u * t, kb = 3 * u * t * t;
                    float r[2] = {q[0] - (pa[0] * w0 + pb[0] * w3), q[1] - (pa[1] * w0 + pb[1] * w3)};
                    float A[2] = {ka * d0[0], ka * d0[1]}, B[2] = {kb * d1[0], kb * d1[1]};
                    m11 += A[0] * A[0] + A[1] * A[1];
                    m12 += A[0] * B[0] + A[1] * B[1];
                    m22 += B[0] * B[0] + B[1] * B[1];
                    r1 += A[0] * r[0] + A[1] * r[1];
                    r2 += B[0] * r[0] + B[1] * r[1];
                }
                double det = m11 * m22 - m12 * m12;
                float la = -1, lb = -1;
                if (fabs(det) > 1e-6) {
                    la = float((r1 * m22 - r2 * m12) / det);
                    lb = float((m11 * r2 - m12 * r1) / det);
                }
                bool fit = la > 0.05f * chord && lb > 0.05f * chord && la < 1.5f * chord && lb < 1.5f * chord;
                if (!fit) la = lb = chord * kConnectorRatio[std::min(11, int(turn / 15.0f))];
                // the curve must stay on U2's road: within max(3 m, 15 % of the chord) of the path
                float worst = 0;
                for (int k = 1; k < 16; ++k) {
                    float t = k / 16.0f, s = t * lp, q[2];
                    size_t seg = 1;
                    while (seg + 1 < path.size() && cum[seg] < s) ++seg;
                    float f = cum[seg] > cum[seg - 1] ? (s - cum[seg - 1]) / (cum[seg] - cum[seg - 1]) : 0.0f;
                    q[0] = path[seg - 1][0] + (path[seg][0] - path[seg - 1][0]) * f;
                    q[1] = path[seg - 1][1] + (path[seg][1] - path[seg - 1][1]) * f;
                    float u = 1 - t, w0 = u * u * u + 3 * u * u * t, w3 = 3 * u * t * t + t * t * t;
                    float ka = 3 * u * u * t * la, kb = 3 * u * t * t * lb;
                    float bx = pa[0] * w0 + pb[0] * w3 + ka * d0[0] + kb * d1[0];
                    float by = pa[1] * w0 + pb[1] * w3 + ka * d0[1] + kb * d1[1];
                    worst = std::max(worst, hypotf(bx - q[0], by - q[1]));
                }
                if (worst > std::max(3.0f, 0.15f * chord)) { ++unfit; continue; }
                fitted += fit;
                cs.push_back({int(i), int(j), turn, la, lb});
            }
        std::sort(cs.begin(), cs.end(), [](const Con& a, const Con& b) { return a.turn < b.turn; });
        for (auto& c : cs) {
            float out[2] = {-v[c.j].in[0], -v[c.j].in[1]};
            if (addSeg(v[c.i].node, v[c.j].node, v[c.i].in, out, true, c.len0, c.len1)) ++connectors;
        }
    }
    // drop the nodes the merge left without segments (indices compacted, segment node references remapped)
    {
        std::vector<int> remap(g_nodes.size(), -1);
        std::vector<Node> kept;
        for (size_t i = 0; i < g_nodes.size(); ++i)
            if (g_nodes[i].segCount) {
                remap[i] = int(kept.size());
                kept.push_back(g_nodes[i]);
                kept.back().index = short(remap[i]);
            }
        for (auto& sg : g_segs) {
            sg.node[0] = WORD(remap[sg.node[0]]);
            sg.node[1] = WORD(remap[sg.node[1]]);
        }
        g_nodes.swap(kept);
    }
    int mids = 0, ends = 0;
    for (auto& n : g_nodes) {
        int r = 0;
        for (int k = 0; k < n.segCount; ++k) r += !(g_segs[n.segs[k]].flags & kSegConnector);
        mids += r == 2;
        ends += r == 1 && n.segCount > 1;
    }
    int armHist[9] = {};
    for (auto& kv : arms) armHist[std::min<size_t>(kv.second.size(), 8)]++;
    Log("wroad: %d U2 nodes on %d roads, %d welded into %d, %d end links -> %d intersections (arms 2:%d 3:%d 4:%d "
        "5:%d 6:%d 7:%d 8+:%d); MW network %d nodes (%d mid-road, %d road ends at intersections), %d segments (%d "
        "connectors: %d fitted to U2's path, %d mid-road nodes merged away, %d detours and %d off U2's road skipped, %d dropped: node full), %d lane profiles",
        int(orig.size()), int(bankEnds.size()), int(orig.size()), N, links, int(arms.size()), armHist[2], armHist[3],
        armHist[4], armHist[5], armHist[6], armHist[7], armHist[8], int(g_nodes.size()), mids, ends,
        int(g_segs.size()), connectors, fitted, merged, detours, unfit, dropped, int(g_profiles.size()));
    return !g_segs.empty();
}

}  // namespace wroad
