// U2's permanent walls for the road network (B126). MW's drivable spans (WRoadNav +0xA4 / +0xB0) end where its walls
// stand because its network was authored so; the mod's spans come from U2's road widths, which reach across medians,
// ramp dividers and corners. The walls are read once from the free-roam track stream, chunk 0x80034130 (parse 0x5D8140):
//   0x34134: 0x20 B records: +0 barrier group, +1 bounds corners, +3 flags (2 wall, 4 unlimited height, 0x10 four
//   corners), +4 base height (s16, m), +8 / +0x10 / +0x18 four x / y / z (s16; x, y in 1/8 m, z in 1/256 m)
//   (0x5D2CC0, 0x5D7F10).
// Kept: flag-2 polygons steeper than |nz| 0.5 in group 0. Groups above 0 are the race barriers (0x88FF94), which U2 only
// makes solid for racers (0x5F54A0, 0x5E5890), never for police cars.
#include "wroad.h"
#include <limits.h>
#include <math.h>
#include <string.h>
#include <algorithm>

void Log(const char* fmt, ...);

namespace wroad {

int g_b126 = 7;

namespace {
struct Wall { float ax, ay, bx, by, z0, z1; };
std::vector<Wall> g_walls;
constexpr float kWallCell = 32.0f;
int g_cx = 0, g_cy = 0, g_nx = 0, g_ny = 0;   // grid origin (cells) and size
std::vector<int> g_cellStart, g_cellItem;

int CellOf(float v) { return int(floorf(v / kWallCell)); }

void ParsePack(const BYTE* p, const BYTE* e) {
    while (p + 8 <= e) {
        const DWORD id = *reinterpret_cast<const DWORD*>(p), n = *reinterpret_cast<const DWORD*>(p + 4);
        if (n > DWORD(e - p - 8)) return;
        if (id == 0x34134)
            for (DWORD i = 0; i + 0x20 <= n; i += 0x20) {
                const BYTE* r = p + 8 + i;
                if (r[0] != 0 || !(r[3] & 2)) continue;
                const short* sx = reinterpret_cast<const short*>(r + 8);
                const float base = *reinterpret_cast<const short*>(r + 4);
                float x[4], y[4], z[4];
                for (int k = 0; k < 4; ++k) {
                    x[k] = sx[k] / 8.0f;
                    y[k] = sx[k + 4] / 8.0f;
                    z[k] = base + sx[k + 8] / 256.0f;
                }
                const int nv = (r[3] & 0x10) ? 4 : 3;
                Wall w{};
                if (r[3] & 4) {   // 0x5D7F10
                    w.z0 = -2048.0f;
                    w.z1 = 2048.0f;
                } else {
                    const float ux = x[1] - x[0], uy = y[1] - y[0], uz = z[1] - z[0];
                    const float vx = x[2] - x[0], vy = y[2] - y[0], vz = z[2] - z[0];
                    const float nx = uy * vz - uz * vy, ny = uz * vx - ux * vz, nz = ux * vy - uy * vx;
                    const float l = sqrtf(nx * nx + ny * ny + nz * nz);
                    if (l < 1e-6f || fabsf(nz) >= 0.5f * l) continue;   // ground
                    w.z0 = *std::min_element(z, z + nv);
                    w.z1 = *std::max_element(z, z + nv);
                }
                float best = -1.0f;   // the wall seen from above: its longest side or diagonal
                for (int a = 0; a < nv; ++a)
                    for (int b = a + 1; b < nv; ++b) {
                        const float d = hypotf(x[b] - x[a], y[b] - y[a]);
                        if (d > best) { best = d; w.ax = x[a]; w.ay = y[a]; w.bx = x[b]; w.by = y[b]; }
                    }
                if (best > 0.01f) g_walls.push_back(w);
            }
        p += 8 + n;
    }
}
}  // namespace

bool LoadWalls(const char* streamPath) {
    g_walls.clear();
    g_cellStart.clear();
    g_cellItem.clear();
    HANDLE f = CreateFileA(streamPath, GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE) { Log("wwalls: cannot open %s", streamPath); return false; }
    const DWORD size = GetFileSize(f, nullptr);
    std::vector<BYTE> pack;
    int packs = 0;
    for (DWORD at = 0; at + 8 <= size;) {   // the stream is a plain run of chunks; only the collision packs are read
        DWORD h[2], got = 0;
        SetFilePointer(f, LONG(at), nullptr, FILE_BEGIN);
        if (!ReadFile(f, h, 8, &got, nullptr) || got != 8 || h[1] > size - at - 8) break;
        if (h[0] == 0x80034130 && h[1]) {
            pack.resize(h[1]);
            if (ReadFile(f, pack.data(), h[1], &got, nullptr) && got == h[1]) {
                ParsePack(pack.data(), pack.data() + h[1]);
                ++packs;
            }
        }
        at += 8 + h[1];
    }
    CloseHandle(f);
    // neighbouring sections repeat the walls on their border
    std::sort(g_walls.begin(), g_walls.end(), [](const Wall& a, const Wall& b) { return memcmp(&a, &b, sizeof a) < 0; });
    g_walls.erase(std::unique(g_walls.begin(), g_walls.end(),
                              [](const Wall& a, const Wall& b) { return !memcmp(&a, &b, sizeof a); }), g_walls.end());
    if (g_walls.empty()) { Log("wwalls: no walls in %s (%d packs)", streamPath, packs); return false; }
    int x0 = INT_MAX, y0 = INT_MAX, x1 = INT_MIN, y1 = INT_MIN;
    for (const Wall& w : g_walls) {
        x0 = std::min(x0, CellOf(std::min(w.ax, w.bx)));
        x1 = std::max(x1, CellOf(std::max(w.ax, w.bx)));
        y0 = std::min(y0, CellOf(std::min(w.ay, w.by)));
        y1 = std::max(y1, CellOf(std::max(w.ay, w.by)));
    }
    g_cx = x0; g_cy = y0; g_nx = x1 - x0 + 1; g_ny = y1 - y0 + 1;
    g_cellStart.assign(size_t(g_nx) * g_ny + 1, 0);
    auto cells = [&](const Wall& w, auto fn) {
        for (int cy = CellOf(std::min(w.ay, w.by)); cy <= CellOf(std::max(w.ay, w.by)); ++cy)
            for (int cx = CellOf(std::min(w.ax, w.bx)); cx <= CellOf(std::max(w.ax, w.bx)); ++cx)
                fn(size_t(cy - g_cy) * g_nx + (cx - g_cx));
    };
    for (const Wall& w : g_walls) cells(w, [&](size_t c) { ++g_cellStart[c + 1]; });
    for (size_t c = 1; c < g_cellStart.size(); ++c) g_cellStart[c] += g_cellStart[c - 1];
    g_cellItem.resize(g_cellStart.back());
    std::vector<int> fill(g_cellStart.begin(), g_cellStart.end() - 1);
    for (size_t i = 0; i < g_walls.size(); ++i) cells(g_walls[i], [&](size_t c) { g_cellItem[fill[c]++] = int(i); });
    Log("wwalls: %d permanent walls from %d collision packs", int(g_walls.size()), packs);
    return true;
}

float WallAlong(const float* a, const float* b) {
    if (g_walls.empty()) return 2.0f;
    float best = 2.0f;
    const float dx = b[0] - a[0], dy = b[1] - a[1];
    const int cx0 = std::max(CellOf(std::min(a[0], b[0])) - g_cx, 0), cx1 = std::min(CellOf(std::max(a[0], b[0])) - g_cx, g_nx - 1);
    const int cy0 = std::max(CellOf(std::min(a[1], b[1])) - g_cy, 0), cy1 = std::min(CellOf(std::max(a[1], b[1])) - g_cy, g_ny - 1);
    for (int cy = cy0; cy <= cy1; ++cy)
        for (int cx = cx0; cx <= cx1; ++cx) {
            const size_t c = size_t(cy) * g_nx + cx;
            for (int k = g_cellStart[c]; k < g_cellStart[c + 1]; ++k) {
                const Wall& w = g_walls[g_cellItem[k]];
                const float ex = w.bx - w.ax, ey = w.by - w.ay, den = dx * ey - dy * ex;
                if (fabsf(den) < 1e-6f) continue;
                const float t = ((w.ax - a[0]) * ey - (w.ay - a[1]) * ex) / den;
                const float u = ((w.ax - a[0]) * dy - (w.ay - a[1]) * dx) / den;
                if (t < 0.0f || t > 1.0f || u < 0.0f || u > 1.0f || t >= best) continue;
                const float z = a[2] + (b[2] - a[2]) * t;   // a car's body stands 0.2 .. 1.2 m over the road
                if (w.z1 < z + 0.2f || w.z0 > z + 1.2f) continue;
                best = t;
            }
        }
    return best;
}

}  // namespace wroad
