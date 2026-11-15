#include "roads.h"
#include <windows.h>
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <algorithm>
#include <queue>
#include <unordered_map>

void Log(const char* fmt, ...);

namespace roads {
namespace {

std::vector<Point> g_pos;
// node +0x14 / +0x16: the road's width either side of the centreline (U2 0x401B70: (w << 8) / 65536 m; +0x16 on the side
// where U2's lateral 0x40CC40, (p - node) x dir, is positive, +0x14 on the other; dir = node +0x18/+0x1A)
std::vector<std::pair<float, float>> g_w;
std::vector<std::vector<int>> g_adj;
constexpr float kCell = 50.0f;
std::unordered_map<long long, std::vector<int>> g_grid;
// road segments (node pairs) by 25 m cell, for distance-to-road queries
constexpr float kSegCell = 25.0f;
std::vector<std::pair<int, int>> g_segs;
std::unordered_map<long long, std::vector<int>> g_segGrid;

long long Key(int cx, int cy) { return (long long(cx) << 32) ^ (unsigned)cy; }
long long CellOf(float x, float y) { return Key(int(floorf(x / kCell)), int(floorf(y / kCell))); }

float Dist(int a, int b) { return hypotf(g_pos[a].x - g_pos[b].x, g_pos[a].y - g_pos[b].y); }

void Link(int a, int b) {
    if (a == b) return;
    for (int n : g_adj[a]) if (n == b) return;
    g_adj[a].push_back(b);
    g_adj[b].push_back(a);
}

}  // namespace

bool Load(const char* path) {
    FILE* f = nullptr;
    if (fopen_s(&f, path, "rb") || !f) { Log("roads: cannot open %s", path); return false; }
    fseek(f, 0, SEEK_END);
    std::vector<BYTE> d(size_t(ftell(f)));
    fseek(f, 0, SEEK_SET);
    bool ok = fread(d.data(), 1, d.size(), f) == d.size();
    fclose(f);
    if (!ok || d.size() < 8 || *reinterpret_cast<DWORD*>(&d[0]) != 0x34121) { Log("roads: %s is not a route file", path); return false; }
    size_t end = 8 + *reinterpret_cast<DWORD*>(&d[4]), p = 8;
    std::vector<std::pair<int, int>> bankEnds;   // first/last node of each road
    while (p + 0x8C <= end && p + 0x8C <= d.size()) {
        int n = *reinterpret_cast<WORD*>(&d[p + 0x34]);
        if (n <= 0 || p + 0x8C + size_t(n) * 0x38 > d.size()) break;
        int first = int(g_pos.size());
        for (int k = 0; k < n; ++k) {
            const BYTE* e = &d[p + 0x8C + k * 0x38];
            const float* v = reinterpret_cast<const float*>(e);
            g_pos.push_back({v[0], v[1], *reinterpret_cast<const short*>(e + 0x12) / 8.0f});
            g_w.push_back({*reinterpret_cast<const WORD*>(e + 0x14) / 256.0f, *reinterpret_cast<const WORD*>(e + 0x16) / 256.0f});
        }
        bankEnds.push_back({first, first + n - 1});
        p += 0x8C + size_t(n) * 0x38;
    }
    g_adj.assign(g_pos.size(), {});
    for (int i = 0; i < int(g_pos.size()); ++i) g_grid[CellOf(g_pos[i].x, g_pos[i].y)].push_back(i);
    // roads: consecutive nodes of a bank
    std::vector<int> bankOf(g_pos.size());
    for (size_t b = 0; b < bankEnds.size(); ++b)
        for (int i = bankEnds[b].first; i <= bankEnds[b].second; ++i) {
            bankOf[i] = int(b);
            if (i > bankEnds[b].first) Link(i - 1, i);
        }
    // junctions: each road end joins the nearest node of every other road within 15 m
    int links = 0;
    for (auto& be : bankEnds) {
        for (int e : {be.first, be.second}) {
            int cx = int(floorf(g_pos[e].x / kCell)), cy = int(floorf(g_pos[e].y / kCell));
            std::unordered_map<int, std::pair<float, int>> best;   // other bank -> (dist, node)
            for (int dx = -1; dx <= 1; ++dx)
                for (int dy = -1; dy <= 1; ++dy) {
                    auto it = g_grid.find(Key(cx + dx, cy + dy));
                    if (it == g_grid.end()) continue;
                    for (int j : it->second) {
                        if (bankOf[j] == bankOf[e]) continue;
                        float dd = Dist(e, j);
                        if (dd > 15.0f) continue;
                        auto b = best.find(bankOf[j]);
                        if (b == best.end() || dd < b->second.first) best[bankOf[j]] = {dd, j};
                    }
                }
            for (auto& kv : best) if (kv.second.second >= 0) { Link(e, kv.second.second); ++links; }
        }
    }
    for (int i = 0; i < int(g_pos.size()); ++i)
        for (int j : g_adj[i]) {
            if (j < i || Dist(i, j) > 200.0f) continue;   // the odd bogus link would cut across blocks
            int s = int(g_segs.size());
            g_segs.emplace_back(i, j);
            int x0 = int(floorf(std::min(g_pos[i].x, g_pos[j].x) / kSegCell)), x1 = int(floorf(std::max(g_pos[i].x, g_pos[j].x) / kSegCell));
            int y0 = int(floorf(std::min(g_pos[i].y, g_pos[j].y) / kSegCell)), y1 = int(floorf(std::max(g_pos[i].y, g_pos[j].y) / kSegCell));
            for (int cx = x0; cx <= x1; ++cx)
                for (int cy = y0; cy <= y1; ++cy) g_segGrid[Key(cx, cy)].push_back(s);
        }
    Log("roads: %d nodes on %d roads, %d junction links, %d segments (%s)", int(g_pos.size()), int(bankEnds.size()), links,
        int(g_segs.size()), path);
    return !g_pos.empty();
}

bool Loaded() { return !g_pos.empty(); }
int NodeCount() { return int(g_pos.size()); }
Point NodePos(int i) { return g_pos[i]; }

int NearestAny(float x, float y) {
    int best = -1;
    float bd = 1e30f;
    for (int j = 0; j < int(g_pos.size()); ++j) {
        float dd = hypotf(g_pos[j].x - x, g_pos[j].y - y);
        if (dd < bd) { bd = dd; best = j; }
    }
    return best;
}

int Nearest(float x, float y, float maxDist) {
    int cx = int(floorf(x / kCell)), cy = int(floorf(y / kCell)), best = -1;
    float bd = maxDist;
    int r = int(ceilf(maxDist / kCell));
    for (int dx = -r; dx <= r; ++dx)
        for (int dy = -r; dy <= r; ++dy) {
            auto it = g_grid.find(Key(cx + dx, cy + dy));
            if (it == g_grid.end()) continue;
            for (int j : it->second) {
                float dd = hypotf(g_pos[j].x - x, g_pos[j].y - y);
                if (dd < bd) { bd = dd; best = j; }
            }
        }
    return best;
}

float DistanceToRoad(float x, float y, float z, float maxDist) {
    float best = maxDist;
    int r = int(ceilf(maxDist / kSegCell));
    int cx = int(floorf(x / kSegCell)), cy = int(floorf(y / kSegCell));
    for (int dx = -r; dx <= r; ++dx)
        for (int dy = -r; dy <= r; ++dy) {
            auto it = g_segGrid.find(Key(cx + dx, cy + dy));
            if (it == g_segGrid.end()) continue;
            for (int s : it->second) {
                const Point &a = g_pos[g_segs[s].first], &b = g_pos[g_segs[s].second];
                float ex = b.x - a.x, ey = b.y - a.y, len2 = ex * ex + ey * ey;
                float t = len2 > 0 ? ((x - a.x) * ex + (y - a.y) * ey) / len2 : 0.0f;
                t = t < 0 ? 0 : t > 1 ? 1 : t;
                float px = a.x + ex * t, py = a.y + ey * t, pz = a.z + (b.z - a.z) * t;
                if (fabsf(pz - z) > 7.0f) continue;   // a road above or below (overpass, tunnel) doesn't open the view
                float d = hypotf(x - px, y - py);
                if (d < best) best = d;
            }
        }
    return best;
}

bool NearestRoadZ(float x, float y, float maxDist, float* z) {
    float best = maxDist;
    bool found = false;
    int r = int(ceilf(maxDist / kSegCell));
    int cx = int(floorf(x / kSegCell)), cy = int(floorf(y / kSegCell));
    for (int dx = -r; dx <= r; ++dx)
        for (int dy = -r; dy <= r; ++dy) {
            auto it = g_segGrid.find(Key(cx + dx, cy + dy));
            if (it == g_segGrid.end()) continue;
            for (int s : it->second) {
                const Point &a = g_pos[g_segs[s].first], &b = g_pos[g_segs[s].second];
                float ex = b.x - a.x, ey = b.y - a.y, len2 = ex * ex + ey * ey;
                float t = len2 > 0 ? ((x - a.x) * ex + (y - a.y) * ey) / len2 : 0.0f;
                t = t < 0 ? 0 : t > 1 ? 1 : t;
                float d = hypotf(x - (a.x + ex * t), y - (a.y + ey * t));
                if (d < best) { best = d; *z = a.z + (b.z - a.z) * t; found = true; }
            }
        }
    return found;
}

bool LineClear(const Point& a, const Point& b, float halfWidth, float tolerance) {
    if (g_pos.empty()) return true;
    float len = hypotf(b.x - a.x, b.y - a.y);
    int n = int(len / 3.0f) + 1;
    float off = 0;   // metres off-road in a row
    for (int i = 1; i < n; ++i) {
        float t = float(i) / n;
        if (t * len < 15.0f || (1 - t) * len < 15.0f) { off = 0; continue; }   // the ground right around each car is open
        float d = DistanceToRoad(a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t, a.z + (b.z - a.z) * t, halfWidth + 1.0f);
        if (d > halfWidth) {
            off += len / n;
            if (off > tolerance) return false;
        } else {
            off = 0;
        }
    }
    return true;
}

// Stand-in for WRoadNav's advance (speed.exe 0x77BBA0), which U2's road data can't run: from the road point nearest
// (x, y, z) (same height band as DistanceToRoad), leaves along the segment in the direction closest to (hx, hy) and
// walks `dist` metres node to node, taking the straightest continuation at every junction (WRoadNav's own junction
// choice isn't ported). Returns false off the network.
bool Advance(float x, float y, float z, float hx, float hy, float dist, Point* out, float* dirX, float* dirY) {
    int bestSeg = -1;
    float best = 40.0f, bt = 0;
    int r = int(ceilf(40.0f / kSegCell));
    int cx = int(floorf(x / kSegCell)), cy = int(floorf(y / kSegCell));
    for (int dx = -r; dx <= r; ++dx)
        for (int dy = -r; dy <= r; ++dy) {
            auto it = g_segGrid.find(Key(cx + dx, cy + dy));
            if (it == g_segGrid.end()) continue;
            for (int sg : it->second) {
                const Point &a = g_pos[g_segs[sg].first], &b = g_pos[g_segs[sg].second];
                float ex = b.x - a.x, ey = b.y - a.y, len2 = ex * ex + ey * ey;
                float t = len2 > 0 ? ((x - a.x) * ex + (y - a.y) * ey) / len2 : 0.0f;
                t = t < 0 ? 0 : t > 1 ? 1 : t;
                float px = a.x + ex * t, py = a.y + ey * t, pz = a.z + (b.z - a.z) * t;
                if (fabsf(pz - z) > 7.0f) continue;
                float d = sqrtf((x - px) * (x - px) + (y - py) * (y - py) + (z - pz) * (z - pz));   // 3D: the street, not the overpass above it
                if (d < best) { best = d; bestSeg = sg; bt = t; }
            }
        }
    if (bestSeg < 0) return false;
    int from = g_segs[bestSeg].first, to = g_segs[bestSeg].second;
    float ex = g_pos[to].x - g_pos[from].x, ey = g_pos[to].y - g_pos[from].y;
    if (ex * hx + ey * hy < 0) { std::swap(from, to); bt = 1.0f - bt; }
    float px = g_pos[from].x + (g_pos[to].x - g_pos[from].x) * bt, py = g_pos[from].y + (g_pos[to].y - g_pos[from].y) * bt;
    float pz = g_pos[from].z + (g_pos[to].z - g_pos[from].z) * bt;
    float left = dist;
    for (int guard = 0; guard < 512; ++guard) {
        float sx = g_pos[to].x - px, sy = g_pos[to].y - py, sz = g_pos[to].z - pz, l = hypotf(sx, sy);
        if (l >= left) {
            float k = l > 1e-4f ? left / l : 0.0f;
            *out = {px + sx * k, py + sy * k, pz + sz * k};
            if (dirX) { *dirX = l > 1e-4f ? sx / l : hx; *dirY = l > 1e-4f ? sy / l : hy; }
            return true;
        }
        left -= l;
        float inX = l > 1e-4f ? sx / l : hx, inY = l > 1e-4f ? sy / l : hy;
        px = g_pos[to].x; py = g_pos[to].y; pz = g_pos[to].z;
        int next = -1;
        float bestDot = -2.0f;
        for (int n : g_adj[to]) {
            if (n == from) continue;
            float nx = g_pos[n].x - px, ny = g_pos[n].y - py, nl = hypotf(nx, ny);
            if (nl < 1e-4f) continue;
            float d = (nx * inX + ny * inY) / nl;
            if (d > bestDot) { bestDot = d; next = n; }
        }
        if (next < 0) {   // dead end: stop there
            *out = {px, py, pz};
            if (dirX) { *dirX = inX; *dirY = inY; }
            return true;
        }
        from = to; to = next;
    }
    *out = {px, py, pz};
    return true;
}

bool FindPath(int from, int to, std::vector<Point>& out) {
    out.clear();
    if (from < 0 || to < 0) return false;
    size_t n = g_pos.size();
    std::vector<float> g(n, 1e30f);
    std::vector<int> prev(n, -1);
    using Item = std::pair<float, int>;
    std::priority_queue<Item, std::vector<Item>, std::greater<Item>> open;
    g[from] = 0;
    open.push({Dist(from, to), from});
    int expanded = 0;
    while (!open.empty() && expanded < 20000) {
        auto [f, u] = open.top();
        open.pop();
        if (u == to) break;
        if (f - Dist(u, to) > g[u] + 0.01f) continue;   // stale entry
        ++expanded;
        for (int v : g_adj[u]) {
            float ng = g[u] + Dist(u, v);
            if (ng < g[v]) { g[v] = ng; prev[v] = u; open.push({ng + Dist(v, to), v}); }
        }
    }
    if (prev[to] < 0 && from != to) return false;
    for (int v = to; v >= 0; v = prev[v]) { out.push_back(g_pos[v]); if (v == from) break; }
    std::reverse(out.begin(), out.end());
    return true;
}

// Nearest road centreline point within maxDist at a similar height (|dz| <= 7 m, as DistanceToRoad) and the road's
// direction there; returns the 2D distance, or maxDist with *out untouched when there is none.
float NearestRoadPoint(float x, float y, float z, float maxDist, Point* out, float* dirX, float* dirY, float* w14, float* w16) {
    float best = maxDist;
    int r = int(ceilf(maxDist / kSegCell));
    int cx = int(floorf(x / kSegCell)), cy = int(floorf(y / kSegCell));
    for (int dx = -r; dx <= r; ++dx)
        for (int dy = -r; dy <= r; ++dy) {
            auto it = g_segGrid.find(Key(cx + dx, cy + dy));
            if (it == g_segGrid.end()) continue;
            for (int s : it->second) {
                const Point &a = g_pos[g_segs[s].first], &b = g_pos[g_segs[s].second];
                float ex = b.x - a.x, ey = b.y - a.y, len2 = ex * ex + ey * ey;
                float t = len2 > 0 ? ((x - a.x) * ex + (y - a.y) * ey) / len2 : 0.0f;
                t = t < 0 ? 0 : t > 1 ? 1 : t;
                float px = a.x + ex * t, py = a.y + ey * t, pz = a.z + (b.z - a.z) * t;
                if (fabsf(pz - z) > 7.0f) continue;
                float d = hypotf(x - px, y - py);
                if (d < best) {
                    best = d;
                    *out = {px, py, pz};
                    float l = sqrtf(len2);
                    if (dirX && l > 1e-4f) { *dirX = ex / l; *dirY = ey / l; }
                    if (w14) {
                        const auto &wa = g_w[g_segs[s].first], &wb = g_w[g_segs[s].second];
                        *w14 = wa.first + (wb.first - wa.first) * t;
                        *w16 = wa.second + (wb.second - wa.second) * t;
                    }
                }
            }
        }
    return best;
}

float OffRoadBy(float x, float y, float z, float maxDist) {
    float best = maxDist;
    int r = int(ceilf(maxDist / kSegCell));
    int cx = int(floorf(x / kSegCell)), cy = int(floorf(y / kSegCell));
    for (int dx = -r; dx <= r; ++dx)
        for (int dy = -r; dy <= r; ++dy) {
            auto it = g_segGrid.find(Key(cx + dx, cy + dy));
            if (it == g_segGrid.end()) continue;
            for (int s : it->second) {
                const Point &a = g_pos[g_segs[s].first], &b = g_pos[g_segs[s].second];
                float ex = b.x - a.x, ey = b.y - a.y, len2 = ex * ex + ey * ey;
                float t = len2 > 0 ? ((x - a.x) * ex + (y - a.y) * ey) / len2 : 0.0f;
                t = t < 0 ? 0 : t > 1 ? 1 : t;
                float px = a.x + ex * t, py = a.y + ey * t, pz = a.z + (b.z - a.z) * t;
                if (fabsf(pz - z) > 7.0f) continue;
                // U2 0x401B70: beyond the edge on the lateral's side (+0x16 where (p - c) x dir > 0, else +0x14)
                const auto &wa = g_w[g_segs[s].first], &wb = g_w[g_segs[s].second];
                float lat = (x - px) * ey - (y - py) * ex;
                float w = lat > 0 ? wa.second + (wb.second - wa.second) * t : wa.first + (wb.first - wa.first) * t;
                float d = hypotf(x - px, y - py) - w;
                if (d < best) best = d;
            }
        }
    return best;
}

bool LineClearWidths(const Point& a, const Point& b, float tolerance) {
    if (g_pos.empty()) return true;
    float len = hypotf(b.x - a.x, b.y - a.y);
    int n = int(len / 3.0f) + 1;
    float off = 0;   // metres off-road in a row
    for (int i = 1; i < n; ++i) {
        float t = float(i) / n;
        if (t * len < 15.0f || (1 - t) * len < 15.0f) { off = 0; continue; }   // the ground right around each car is open
        if (OffRoadBy(a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t, a.z + (b.z - a.z) * t, 40.0f) > 0.0f) {
            off += len / n;
            if (off > tolerance) return false;
        } else {
            off = 0;
        }
    }
    return true;
}

int SegmentCount() { return int(g_segs.size()); }
void Segment(int i, Point* a, Point* b) { *a = g_pos[g_segs[i].first]; *b = g_pos[g_segs[i].second]; }

}  // namespace roads
