#include "worldray.h"
#include <windows.h>
#include <math.h>
#include <algorithm>
#include <cstddef>
#include <stdio.h>
#include <string>
#include <vector>

void Log(const char* fmt, ...);

namespace worldray {

// U2 world collision (SPEED2.EXE v1.2):
// - pack manager 0x88F768 (static): +0 / +4 doubly linked list of the loaded section packs (sentinel = the manager),
//   +8 table by section index (0x591380 / 0x5D3C10); a pack comes from chunk 0x80034130 (loader 0x5E78A0, parse
//   0x5D8140), +0xC set while it holds data, grid origin +0x38 / +0x3C, 32 m cells (+0x34 / +0x36 columns / rows,
//   4 x 4 sub-cells of 8 m), records of 0x20 B (2D bounds in shorts of 1/8 m).
// - gather 0x5E0D30 (thiscall pack, out, min xy, max xy): every enabled polygon whose bounds overlap the box (at
//   most 160), decoded (0x5E0C90: an 0x80 B record, its lock byte +8 raised by one) into out +0x3C in the order
//   plain / byte-3 flag 2 / flag 8; counts out +0x2E0 (all), +0x2E4 (plain), +0x2E8 (flag 2), +0x2EC (flag 8).
//   The ground lookup 0x5E72E0 and the car collision trackers (0x5E5890) use it the same way and lower the lock
//   byte again afterwards.
// - decoded polygon: +9 vertex count (3 / 4), +0xA flags, +0xB surface, vertices +0x30 + 0x10 i (x y z), plane
//   normal +0x70 (x y z), +0x7C d (n . p = d).
constexpr DWORD kPackMgr = 0x88F768, kGather = 0x5E0D30, kPolyPool = 0x883D90;
constexpr float kCell = 32.0f;
constexpr int kMaxPolys = 160;

struct Gathered { BYTE pad[0x3C]; BYTE* poly[kMaxPolys]; BYTE pad2[0x2E0 - 0x3C - 4 * kMaxPolys]; int all, plain, f2, f8; BYTE tail[0x20]; };
static_assert(offsetof(Gathered, all) == 0x2E0, "gather layout");

using GatherFn = int(__thiscall*)(void* pack, void* out, const float* mn, const float* mx);

template <class F> void ForPacks(float x0, float y0, float x1, float y1, F f) {
    if (!*reinterpret_cast<void**>(kPolyPool)) return;
    BYTE* const sentinel = reinterpret_cast<BYTE*>(kPackMgr);
    BYTE* p = *reinterpret_cast<BYTE**>(sentinel);
    for (int n = 0; p && p != sentinel && n < 1024; p = *reinterpret_cast<BYTE**>(p), ++n) {
        if (!*reinterpret_cast<DWORD*>(p + 0xC)) continue;
        const float ox = *reinterpret_cast<float*>(p + 0x38), oy = *reinterpret_cast<float*>(p + 0x3C);
        const float ex = ox + kCell * *reinterpret_cast<short*>(p + 0x34), ey = oy + kCell * *reinterpret_cast<short*>(p + 0x36);
        if (x1 < ox || x0 > ex || y1 < oy || y0 > ey) continue;
        f(p);
    }
}

// Gathers the polygons of one pack in a box, calls f(poly, category) for each, then lowers their lock bytes.
template <class F> void Gather(BYTE* pack, float x0, float y0, float x1, float y1, F f) {
    static Gathered g;
    const float mn[2] = {x0, y0}, mx[2] = {x1, y1};
    int n = 0;
    __try { n = reinterpret_cast<GatherFn>(kGather)(pack, &g, mn, mx); } __except (EXCEPTION_EXECUTE_HANDLER) { n = 0; }
    n = std::min(n, kMaxPolys);
    for (int i = 0; i < n; ++i) {
        BYTE* poly = g.poly[i];
        if (!poly) continue;
        const int cat = i < g.plain ? CAT_PLAIN : i < g.plain + g.f2 ? CAT_F2 : CAT_F8;
        f(poly, cat);
        --*reinterpret_cast<char*>(poly + 8);
    }
}

// Segment a + t (b - a), t in [0, 1], against one decoded polygon: the plane, then inside every edge.
bool HitPoly(const BYTE* poly, const Vec3& a, const Vec3& d, float* t) {
    const int nv = *reinterpret_cast<const char*>(poly + 9);
    if (nv < 3 || nv > 4) return false;
    const float* n = reinterpret_cast<const float*>(poly + 0x70);
    const float pd = *reinterpret_cast<const float*>(poly + 0x7C);
    const float den = n[0] * d.x + n[1] * d.y + n[2] * d.z;
    if (fabsf(den) < 1e-6f) return false;
    const float tt = (pd - (n[0] * a.x + n[1] * a.y + n[2] * a.z)) / den;
    if (tt < 0.0f || tt > 1.0f) return false;
    const Vec3 p = a + d * tt;
    float sign = 0.0f;
    for (int i = 0; i < nv; ++i) {
        const float* v0 = reinterpret_cast<const float*>(poly + 0x30 + 0x10 * i);
        const float* v1 = reinterpret_cast<const float*>(poly + 0x30 + 0x10 * ((i + 1) % nv));
        const float ex = v1[0] - v0[0], ey = v1[1] - v0[1], ez = v1[2] - v0[2];
        const float px = p.x - v0[0], py = p.y - v0[1], pz = p.z - v0[2];
        const float s = n[0] * (ey * pz - ez * py) + n[1] * (ez * px - ex * pz) + n[2] * (ex * py - ey * px);
        if (fabsf(s) < 1e-5f) continue;
        if (sign == 0.0f) sign = s;
        else if ((s > 0.0f) != (sign > 0.0f)) return false;
    }
    *t = tt;
    return true;
}

static int s_rays = 0, s_hits = 0;
static LONGLONG s_ticks = 0;

void LogStats() {
    LARGE_INTEGER f;
    QueryPerformanceFrequency(&f);
    Log("worldray: %d rays (%d hit), %.1f ms in all, %.1f us each", s_rays, s_hits, s_ticks * 1000.0 / f.QuadPart,
        s_rays ? s_ticks * 1e6 / f.QuadPart / s_rays : 0.0);
    s_rays = s_hits = 0;
    s_ticks = 0;
}

bool HitTimed(const Vec3& a, const Vec3& b, int cats, Vec3* hit, Vec3* normal, Vec3* surface = nullptr);
bool Hit(const Vec3& a, const Vec3& b, int cats, Vec3* hit, Vec3* normal) {
    LARGE_INTEGER t0, t1;
    QueryPerformanceCounter(&t0);
    const bool r = HitTimed(a, b, cats, hit, normal);
    QueryPerformanceCounter(&t1);
    ++s_rays;
    s_hits += r;
    s_ticks += t1.QuadPart - t0.QuadPart;
    return r;
}

bool HitSurface(const Vec3& a, const Vec3& b, int cats, Vec3* hit, Vec3* surfaceNormal) {
    LARGE_INTEGER t0, t1;
    QueryPerformanceCounter(&t0);
    const bool r = HitTimed(a, b, cats, hit, nullptr, surfaceNormal);
    QueryPerformanceCounter(&t1);
    ++s_rays;
    s_hits += r;
    s_ticks += t1.QuadPart - t0.QuadPart;
    return r;
}

bool HitTimed(const Vec3& a, const Vec3& b, int cats, Vec3* hit, Vec3* normal, Vec3* surface) {
    const Vec3 d = b - a;
    const float len = Len2D(d);
    const int pieces = std::max(1, int(ceilf(len / 10.0f)));   // short boxes: the gather keeps at most 160 polygons
    float best = 2.0f, bnx = 0.0f, bny = 0.0f, bnz = 0.0f;
    for (int k = 0; k < pieces; ++k) {
        const Vec3 p0 = a + d * (float(k) / pieces), p1 = a + d * (float(k + 1) / pieces);
        const float x0 = std::min(p0.x, p1.x) - 0.5f, x1 = std::max(p0.x, p1.x) + 0.5f;
        const float y0 = std::min(p0.y, p1.y) - 0.5f, y1 = std::max(p0.y, p1.y) + 0.5f;
        ForPacks(x0, y0, x1, y1, [&](BYTE* pack) {
            Gather(pack, x0, y0, x1, y1, [&](const BYTE* poly, int cat) {
                float t;
                if ((cat & cats) && !((cats & STEEP_ONLY) && fabsf(reinterpret_cast<const float*>(poly + 0x70)[2]) >= 0.5f) &&
                    HitPoly(poly, a, d, &t) && t < best) {
                    best = t;
                    bnx = reinterpret_cast<const float*>(poly + 0x70)[0];
                    bny = reinterpret_cast<const float*>(poly + 0x70)[1];
                    bnz = reinterpret_cast<const float*>(poly + 0x70)[2];
                }
            });
        });
        if (best <= float(k + 1) / pieces) break;   // nothing later can be nearer
    }
    if (best > 1.0f) return false;
    const Vec3 h = a + d * best;
    if (hit) *hit = h;
    if (surface) {
        const float l = sqrtf(bnx * bnx + bny * bny + bnz * bnz);
        *surface = l > 1e-6f ? Vec3{bnx / l, bny / l, bnz / l} : Vec3{0.0f, 0.0f, 1.0f};
        if (surface->z < 0.0f) *surface = *surface * -1.0f;   // facing up (a ground query)
    }
    if (normal) {
        const float l = sqrtf(bnx * bnx + bny * bny);
        Vec3 n = l > 1e-6f ? Vec3{bnx / l, bny / l, 0.0f} : Vec3{0.0f, 0.0f, 0.0f};
        if ((a.x - h.x) * n.x + (a.y - h.y) * n.y < 0.0f) n = n * -1.0f;   // 0x7732B0: towards the ray's start
        *normal = n;
    }
    return true;
}

void Dump(const Vec3& p, const Vec3& fwd) {
    struct Stat { int n = 0, steep = 0, tri = 0; float zmin = 1e9f, zmax = -1e9f; int flags[8] = {}; } st[3];
    int packs = 0;
    const float r = 20.0f;
    ForPacks(p.x - r, p.y - r, p.x + r, p.y + r, [&](BYTE* pack) {
        ++packs;
        Gather(pack, p.x - r, p.y - r, p.x + r, p.y + r, [&](const BYTE* poly, int cat) {
            Stat& s = st[cat == CAT_PLAIN ? 0 : cat == CAT_F2 ? 1 : 2];
            ++s.n;
            const float* n = reinterpret_cast<const float*>(poly + 0x70);
            if (fabsf(n[2]) < 0.5f) ++s.steep;
            if (*reinterpret_cast<const char*>(poly + 9) == 3) ++s.tri;
            for (int i = 0; i < *reinterpret_cast<const char*>(poly + 9) && i < 4; ++i) {
                const float z = *reinterpret_cast<const float*>(poly + 0x38 + 0x10 * i);
                s.zmin = std::min(s.zmin, z);
                s.zmax = std::max(s.zmax, z);
            }
            const BYTE fl = poly[0xA];
            for (int b = 0; b < 8; ++b) if (fl & (1 << b)) ++s.flags[b];
        });
    });
    Log("raytest at %.0f %.0f %.0f: %d packs", p.x, p.y, p.z, packs);
    const char* names[3] = {"plain", "flag2", "flag8"};
    for (int i = 0; i < 3; ++i)
        Log("raytest   %s: %d polys, %d steep (|nz| < 0.5), %d triangles, z %.1f..%.1f, +0xA bits %d %d %d %d %d %d %d %d",
            names[i], st[i].n, st[i].steep, st[i].tri, st[i].zmin, st[i].zmax, st[i].flags[0], st[i].flags[1],
            st[i].flags[2], st[i].flags[3], st[i].flags[4], st[i].flags[5], st[i].flags[6], st[i].flags[7]);
    const Vec3 a = {p.x, p.y, p.z + 1.0f};
    const float a0 = atan2f(fwd.y, fwd.x);
    for (int k = 0; k < 8; ++k) {
        const float ang = a0 + k * 0.785398f;
        const Vec3 b = {a.x + 60.0f * cosf(ang), a.y + 60.0f * sinf(ang), a.z};
        float dist[3];
        for (int c = 0; c < 3; ++c) {
            Vec3 h;
            dist[c] = Hit(a, b, 1 << c, &h) ? Len2D(h - a) : -1.0f;
        }
        Log("raytest   ray %3d deg left of forward: plain %.1f flag2 %.1f flag8 %.1f m", k * 45, dist[0], dist[1], dist[2]);
    }
}

// U2 barrier groups: count [0x88FF90], 0x20 B records [0x88FF94] (+0 name hash, +8 enabled), index 0 = no group. U2 raises
// +8 only while it gathers for a car that lists the group (0x5E5890; list filled by 0x5F54A0 for driver types 1 / 2).
void LogAround(const char* what, void* car, const Vec3& p, float r) {
    struct Near { float d; int group, cat; float nx, ny, nz, z0, z1; };
    std::vector<Near> best;
    auto take = [&](int group) {
        ForPacks(p.x - r, p.y - r, p.x + r, p.y + r, [&](BYTE* pack) {
            Gather(pack, p.x - r, p.y - r, p.x + r, p.y + r, [&](const BYTE* poly, int cat) {
                const float* nn = reinterpret_cast<const float*>(poly + 0x70);
                if (fabsf(nn[2]) >= 0.5f) return;
                Near q{fabsf(nn[0] * p.x + nn[1] * p.y + nn[2] * p.z - *reinterpret_cast<const float*>(poly + 0x7C)), group, cat,
                       nn[0], nn[1], nn[2], 1e9f, -1e9f};
                for (int i = 0; i < *reinterpret_cast<const char*>(poly + 9) && i < 4; ++i) {
                    const float z = *reinterpret_cast<const float*>(poly + 0x38 + 0x10 * i);
                    q.z0 = std::min(q.z0, z); q.z1 = std::max(q.z1, z);
                }
                if (q.d > r || q.z1 < p.z - 1.0f || q.z0 > p.z + 2.0f) return;
                for (const Near& o : best)   // a group pass sees the ungrouped polygons again
                    if (fabsf(o.d - q.d) < 1e-3f && fabsf(o.nx - q.nx) < 1e-3f && fabsf(o.z0 - q.z0) < 1e-3f) return;
                best.push_back(q);
            });
        });
    };
    take(0);
    const int groups = *reinterpret_cast<int*>(0x88FF90);
    BYTE* const table = *reinterpret_cast<BYTE**>(0x88FF94);
    int on = 0;
    for (int g = 1; table && g < groups && g < 256; ++g) {
        BYTE* rec = table + 0x20 * g;
        const BYTE was = rec[8];
        if (was) { ++on; continue; }
        rec[8] = 1; take(g); rec[8] = was;
    }
    std::sort(best.begin(), best.end(), [](const Near& a, const Near& c) { return a.d < c.d; });
    const int n = std::min<int>(6, int(best.size()));
    char b[700]; int len = 0; b[0] = 0;
    for (int i = 0; i < n && len < 600; ++i)
        len += sprintf_s(b + len, sizeof b - len, " | %.1f m %s%s n %.2f %.2f %.2f z %.1f..%.1f", best[i].d,
                         best[i].group ? "OFF group " : "solid", best[i].group ? std::to_string(best[i].group).c_str() : best[i].cat == CAT_F2 ? " f2" : best[i].cat == CAT_F8 ? " f8" : " plain",
                         best[i].nx, best[i].ny, best[i].nz, best[i].z0, best[i].z1);
    char lst[120]; int ll = 0; lst[0] = 0;
    const int cnt = car ? *reinterpret_cast<int*>(static_cast<BYTE*>(car) + 0x8B4) : -1;
    for (int i = 0; i < cnt && i < 6; ++i) {
        BYTE* rec = *reinterpret_cast<BYTE**>(static_cast<BYTE*>(car) + 0x8B8 + 4 * i);
        ll += sprintf_s(lst + ll, sizeof lst - ll, " %d", int((rec - table) / 0x20));
    }
    Log("B126 %s at %.1f %.1f %.1f: car lists %d groups%s, %d of %d on; walls%s", what, p.x, p.y, p.z, cnt, lst, on, groups, n ? b : " none");
}

}  // namespace worldray
