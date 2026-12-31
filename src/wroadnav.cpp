// WRoadNav: MW's road navigator (speed.exe 0x764000-0x77C000), ported on the network wroad.cpp builds from U2's roads.
// Every function names its MW original; formulas, constants and conditions are MW's. MW frame throughout (index 1 up,
// (x, z) the ground plane). Not ported: 0x777770's lane snap for nav type 1, shortcuts
// and race-route records (+0x51..0x53 filters, 0x76FF00 / 0x76FDE0: U2 has none), the lane change to a side road
// (0x77BF60, traffic). The vehicles near the nav's vehicle (0x775A20's list) are given by the caller (Nav::self / others).
#include "wroad.h"
#include <math.h>
#include <string.h>
#include <algorithm>
#include <unordered_map>

void Log(const char* fmt, ...);

namespace wroad {

int g_dbgUTurns = 0;   // test counter: junction U-turns (0x774430)

namespace {

// lane type masks by nav +0x80 (0x8B5AA0: lanes a span may cross; 0x8B5AC0: lanes a nav may pick)
const DWORD kLaneSpan[8] = {0xFFFFDF7F, 2, 0xFFFFDF7F, 0xFFFFDF7B, 0xFFFFDF7F, 0x402, 0xFFFFDF7F, 0xFFFFFFFF};
const DWORD kLanePick[8] = {0x402, 2, 0xFFFFDF5B, 0x472, 0xFFFFDF7F, 0x402, 0x402, 0xFFFFFFFF};

inline int LaneType(DWORD l) { return int(l & 0xF); }
inline float Len3(const float* v) { return sqrtf(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]); }
inline float Dist3(const float* a, const float* b) {
    float d[3] = {a[0] - b[0], a[1] - b[1], a[2] - b[2]};
    return Len3(d);
}
inline void Copy3(float* d, const float* s) { d[0] = s[0]; d[1] = s[1]; d[2] = s[2]; }
// 0x40FE20: normalised copy (0 when the length^2 <= 1e-6)
inline void Norm3(const float* v, float* out) {
    float l2 = v[0] * v[0] + v[1] * v[1] + v[2] * v[2], k = 0;
    if (l2 > 1e-6f) { float l = sqrtf(l2); k = l == 0 ? 0 : 1.0f / l; }
    out[0] = v[0] * k; out[1] = v[1] * k; out[2] = v[2] * k;
}
// 0x410220: normalise in place, returns the length
inline float Normalize3(float* v) {
    float l = Len3(v);
    if (l != 0) { float k = 1.0f / l; v[0] *= k; v[1] *= k; v[2] *= k; }
    return l;
}
// 0x45F3C0: 2D unit vector ((1, 0) for zero)
inline void Norm2(const float* v, float* out) {
    float l = sqrtf(v[0] * v[0] + v[1] * v[1]);
    if (l != 0) { float k = 1.0f / l; out[0] = k * v[0]; out[1] = k * v[1]; }
    else { out[0] = 1.0f; out[1] = 0.0f; }
}
// 0x401AE0: (x - lo) / (hi - lo) clamped to [0, 1] (0 when hi - lo <= 1e-6)
inline float Ramp01(float x, float lo, float hi) {
    if (hi - lo <= 1e-6f) return 0.0f;
    float f = (x - lo) / (hi - lo);
    return f >= 1.0f ? 1.0f : f < 0.0f ? 0.0f : f;
}

const Node& NodeOf(const Segment& s, int end) { return g_nodes[s.node[end]]; }
// 0x765410: the profile of the segment's node `end`
const Profile& EndProfile(const Segment& s, int end) { return ProfileOf(NodeOf(s, end)); }
// 0x76DDA0: unit node-0 -> node-1 direction
void SegDir(const Segment& s, float* out) {
    const float *a = NodeOf(s, 0).pos, *b = NodeOf(s, 1).pos;
    float d[3] = {b[0] - a[0], b[1] - a[1], b[2] - a[2]};
    Norm3(d, out);
}
// 0x765730 / 0x76DED0: the segment's other node
int OtherNode(const Segment& s, int node) { return s.node[0] == node ? s.node[1] : s.node[0]; }
// 0x766680: the first non-connector segment at a node other than `except`
const Segment* RoadSegmentAt(int node, int except) {
    const Node& n = g_nodes[node];
    for (int k = 0; k < n.segCount; ++k) {
        const Segment& s = g_segs[n.segs[k]];
        if (s.index != except && !(s.flags & kSegConnector)) return &s;
    }
    return nullptr;
}
// control vectors: node 0's (0x404390) / node 1's (0x7647E0)
void CtrlAt(const Segment& s, int end, float* c) {
    if (end == 0) {
        float k = s.ctrlLen0 * kCtrlUnit * kDir;
        c[0] = s.ctrl0[0] * k; c[1] = s.ctrl0[1] * k; c[2] = s.ctrl0[2] * k;
    } else {
        float k = s.ctrlLen1 * kCtrlUnit * kDir;
        c[0] = s.ctrl1[0] * k; c[1] = s.ctrl1[1] * k; c[2] = s.ctrl1[2] * k;
    }
}

// Cubic Bezier (basis 0x8A3180) and its first / second derivatives (0x8A3200 / 0x8A3280).
void BezPoint(const float* p0, const float* p1, const float* p2, const float* p3, float t, float* out) {
    float u = 1 - t, w0 = u * u * u, w1 = 3 * t * u * u, w2 = 3 * t * t * u, w3 = t * t * t;
    for (int i = 0; i < 3; ++i) out[i] = w0 * p0[i] + w1 * p1[i] + w2 * p2[i] + w3 * p3[i];
}
void BezD1(const float* p0, const float* p1, const float* p2, const float* p3, float t, float* out) {
    float u = 1 - t;
    for (int i = 0; i < 3; ++i) out[i] = 3 * u * u * (p1[i] - p0[i]) + 6 * u * t * (p2[i] - p1[i]) + 3 * t * t * (p3[i] - p2[i]);
}
void BezD2(const float* p0, const float* p1, const float* p2, const float* p3, float t, float* out) {
    float u = 1 - t;
    for (int i = 0; i < 3; ++i) out[i] = 6 * u * (p2[i] - 2 * p1[i] + p0[i]) + 6 * t * (p3[i] - 2 * p2[i] + p1[i]);
}
// 0x5D2E60: signed ground-plane curvature of a cubic at t (1000 when it has no speed there)
float BezCurvature(const float* p0, const float* p1, const float* p2, const float* p3, float t) {
    float d1[3], d2[3];
    BezD1(p0, p1, p2, p3, t, d1);
    BezD2(p0, p1, p2, p3, t, d2);
    float s = sqrtf(d1[2] * d1[2] + d1[0] * d1[0]);
    float s3 = s * s * s;
    float c = s3 >= 1e-4f ? 1e-4f : (s3 < -1e-4f ? -1e-4f : s3);
    if (s3 == c) return 1000.0f;
    return (d2[2] * d1[0] - d2[0] * d1[2]) / s3;
}

// 0x76DF10: nearest point of the line a-b to p (clamped to the ends when `clamp`), returns t
float ClosestOnLine(const float* a, const float* b, const float* p, float* out, bool clamp) {
    float d[3] = {b[0] - a[0], b[1] - a[1], b[2] - a[2]};
    Norm3(d, d);
    float v[3] = {p[0] - a[0], p[1] - a[1], p[2] - a[2]};
    float proj = v[0] * d[0] + v[1] * d[1] + v[2] * d[2];
    float len = Dist3(a, b);
    if (clamp) {
        if (len <= proj) { Copy3(out, b); return 1.0f; }
        if (proj <= 0.0f) { Copy3(out, a); return 0.0f; }
    }
    for (int i = 0; i < 3; ++i) out[i] = d[i] * proj + a[i];
    return proj / len;
}

// 0x77BCD0: walk t along a curved segment in steps of `step` metres towards p while the distance shrinks; returns it
float RefineOnCurve(const float* p, float* pt, float* t, float step, const Segment& s) {
    float l = SegLength(s);
    if (l < 1.0f) l = 1.0f;
    float dt = step / l;
    float to[3] = {pt[0] - p[0], pt[1] - p[1], pt[2] - p[2]}, dir[3];
    SegDir(s, dir);
    if (dir[1] * to[1] + dir[0] * to[0] + dir[2] * to[2] > 0.0f) dt = -dt;
    float best = Dist3(pt, p);
    float tt = dt + *t;
    if (tt > 0.0f) {
        while (tt < 1.0f) {
            float q[3];
            SegPoint(s, tt, q);
            float d = Dist3(q, p);
            if (best < d) break;
            best = d;
            Copy3(pt, q);
            *t = tt;
            tt += dt;
            if (tt <= 0.0f) return best;
        }
    }
    return best;
}

// Segment grid for 0x785A00's candidates (MW's WGrid [0x9B38A8] by 0x7736E0; U2 adaptation: a 32 m grid of
// sampled segment bounds).
constexpr float kGridCell = 32.0f;
std::unordered_map<long long, std::vector<int>> g_grid;
size_t g_gridSegs = 0;
long long GridKey(int cx, int cz) { return (long long(cx) << 32) ^ unsigned(cz); }
void BuildGrid() {
    g_grid.clear();
    for (const Segment& s : g_segs) {
        float lo[2] = {1e30f, 1e30f}, hi[2] = {-1e30f, -1e30f};
        for (int k = 0; k <= 8; ++k) {
            float q[3];
            SegPoint(s, k / 8.0f, q);
            lo[0] = std::min(lo[0], q[0]); hi[0] = std::max(hi[0], q[0]);
            lo[1] = std::min(lo[1], q[2]); hi[1] = std::max(hi[1], q[2]);
        }
        for (int cx = int(floorf(lo[0] / kGridCell)); cx <= int(floorf(hi[0] / kGridCell)); ++cx)
            for (int cz = int(floorf(lo[1] / kGridCell)); cz <= int(floorf(hi[1] / kGridCell)); ++cz)
                g_grid[GridKey(cx, cz)].push_back(s.index);
    }
    g_gridSegs = g_segs.size();
}

}  // namespace

// ---- 0x785A00 ------------------------------------------------------------------------------------------------------

int FindClosestSegment(const float* pos, const float* dir, float weight, bool skipConnectors, float* outPos, float* outT) {
    if (g_gridSegs != g_segs.size()) BuildGrid();
    // candidates in the box pos +- 32 m (0x8B5A9C)
    std::vector<int> cand;
    for (int cx = int(floorf((pos[0] - 32.0f) / kGridCell)); cx <= int(floorf((pos[0] + 32.0f) / kGridCell)); ++cx)
        for (int cz = int(floorf((pos[2] - 32.0f) / kGridCell)); cz <= int(floorf((pos[2] + 32.0f) / kGridCell)); ++cz) {
            auto it = g_grid.find(GridKey(cx, cz));
            if (it != g_grid.end()) cand.insert(cand.end(), it->second.begin(), it->second.end());
        }
    std::sort(cand.begin(), cand.end());
    cand.erase(std::unique(cand.begin(), cand.end()), cand.end());
    float want[3] = {dir[0], dir[1], dir[2]};
    Normalize3(want);
    int bestSeg = -1;
    float bestScore = 20000.0f;
    bool found = false;
    for (int si : cand) {
        const Segment& s = g_segs[si];
        if (skipConnectors && (s.flags & kSegConnector)) continue;
        float pt[3];
        float t = ClosestOnLine(NodeOf(s, 0).pos, NodeOf(s, 1).pos, pos, pt, true);
        float score;
        if (!(s.flags & kSegCurved)) {
            score = Dist3(pos, pt);
        } else {
            SegPoint(s, t, pt);
            RefineOnCurve(pos, pt, &t, 1.0f, s);
            score = RefineOnCurve(pos, pt, &t, 0.25f, s);
        }
        if (weight > 0.0f) {
            // lateral position against the span of the profiles' outer lanes, interpolated along the segment
            float tan[3], perp[3];
            SegTangent(s, t, tan);
            perp[0] = tan[2]; perp[1] = 0; perp[2] = -tan[0];
            Normalize3(perp);
            float e[3] = {pos[0] - pt[0], pos[1] - pt[1], pos[2] - pt[2]};
            float lat = perp[1] * e[1] + perp[2] * e[2] + perp[0] * e[0];
            float lo[2], hi[2];
            for (int end = 0; end < 2; ++end) {
                bool flip = ((s.flags >> 8) >> (end == 0 ? 2 : 1)) & 1;
                const Profile& pf = EndProfile(s, end);
                int n = pf.count, n1 = pf.first;
                int i0 = flip ? n - 1 : 0;
                int bound = flip ? n - n1 : n1;
                float o = n ? LaneOffset(pf.lanes[i0]) : 0.0f;
                if (0 < bound) o = -o;
                lo[end] = o - (n ? LaneWidth(pf.lanes[i0]) : 0.0f) * 0.5f;
                int last = n - 1, i1 = last;
                int bound2 = n1;
                if (flip) { bound2 = n - n1; i1 = n - last - 1; }
                float o2 = n ? LaneOffset(pf.lanes[i1]) : 0.0f;
                if (last < bound2) o2 = -o2;
                hi[end] = (n ? LaneWidth(pf.lanes[i1]) : 0.0f) * 0.5f + o2;
            }
            float h = (hi[1] - hi[0]) * t + hi[0], l = (lo[1] - lo[0]) * t + lo[0];
            float f;
            if (lat <= h) { f = 0.0f; if (lat < l) f = lat - l; }
            else f = lat - h;
            f -= lat;
            float v[3] = {perp[0] * f + e[0], perp[1] * f + e[1], perp[2] * f + e[2]};
            float d = Len3(v);
            float sd[3];
            SegDir(s, sd);
            float c = want[0] * sd[0] + want[1] * sd[1] + want[2] * sd[2];
            if (!(s.flags & 0x40) && c < 0.0f) c = -c;
            score = (1.0f - c) * 10.0f * weight + d;   // 0x890BF8
        }
        if (!found || score < bestScore) {
            bestScore = score;
            Copy3(outPos, pt);
            *outT = t;
            found = true;
            bestSeg = si;
        }
    }
    return bestSeg;
}

// ---- Nav ------------------------------------------------------------------------------------------------------------

Nav::Nav() { Reset(); }
Nav::~Nav() {   // 0x76E220: its path search goes too
    CancelPath(*this);
    delete buf;
}

void Nav::Reset() {   // 0x774260
    valid = false;
    ClearBuffer();
    width = 1.0f;     // 0x76F3D0 (the vehicle's own width is set by the caller)
    memset(pos, 0, sizeof pos);
    memset(fwd, 0, sizeof fwd);
    memset(start, 0, sizeof start);
    memset(end, 0, sizeof end);
    memset(endC, 0, sizeof endC);
    memset(startC, 0, sizeof startC);
    navType = 0;
    mode = 1;
    laneSel = 0;
    pathCount = 0;
    dir = 0;
    seg = 0;
    t = 0;
    curv = 0;
    atEnd = false;
    lane = lane2 = lane3 = 0;
    laneOff = laneFrom = laneTo = laneDist = laneDone = 0;
    margin = 0;
}

void Nav::EnableBuffer(bool on) {   // 0x76E2D0
    if (on && !buf) buf = new NavBuffer();
    hasBuffer = on;
}

void Nav::ClearBuffer() {   // 0x76E320
    if (buf) { buf->count = 0; buf->head = -1; }
    bufIndex = 0;
}

int Nav::ProfileIndex(int e) const { return g_nodes[g_segs[seg].node[e]].profile; }

// 0x76E340: the lane offset to keep on segment `si` entered heading for node `dirc`: the allowed lane (0x8B5AC0) nearest
// `off`, travel lanes first; for lane mask 0 (cops) / 3 / 4 the offset itself, clamped to that lane and to the span of
// the contiguous drivable lanes (0x8B5AA0) less the vehicle's half width + 1.5 m.
// The lane count PickLane walks for segment `si` entered heading for node `dirc` (0 = no lane in that direction: a
// one-way carriageway driven against its traffic; PickLane then falls back to the other direction's lanes).
int Nav::TravelLaneCount(int si, int dirc) const {
    const Segment& s = g_segs[si];
    const Profile& pf = EndProfile(s, dirc);
    BYTE flipB = BYTE(s.flags >> 8);
    flipB = dirc == 0 ? flipB >> 2 : flipB >> 1;
    const bool rev = (dirc > 0) ^ (flipB & 1);
    return rev ? pf.count - pf.first : pf.first;
}

float Nav::PickLane(float off, int si, int dirc) const {
    const int sel = laneSel;
    const bool special = sel == 3 || sel == 4;
    const Segment& s = g_segs[si];
    const Profile& pf = EndProfile(s, dirc);
    BYTE flipB = BYTE(s.flags >> 8);
    flipB = dirc == 0 ? flipB >> 2 : flipB >> 1;
    float result = 0.0f;
    const int n = pf.count, n1 = pf.first;
    const bool rev = (dirc > 0) ^ (flipB & 1);
    int pick = -1;
    bool fromTravel = false, fromOther = false;
    int cnt = rev ? n - n1 : n1;
    float best = 1000.0f;   // 0x894200
    {
        int down = n1, up = n1;
        for (int k = 0; k < cnt; ++k) {
            --down;
            int idx = !rev ? (down < 0 ? 0 : down) : (n <= up ? n - 1 : up);
            if (kLanePick[sel] & (1u << LaneType(pf.lanes[idx]))) {
                float o = LaneOffset(pf.lanes[idx]);
                float d = o - off, c = std::min(std::max(d, -best), best);
                if (d == c) { fromTravel = true; result = o; best = fabsf(d); pick = idx; }
            }
            ++up;
        }
    }
    const bool rev2 = (dirc <= 0) ^ (flipB & 1);
    int cnt2 = rev2 ? n - n1 : n1;
    if (special || sel == 6 || sel == 0 || sel == 2 || !fromTravel) {
        int down = n1, up = n1;
        for (int k = 0; k < cnt2; ++k) {
            --down;
            int idx = !rev2 ? (down < 0 ? 0 : down) : (n <= up ? n - 1 : up);
            if (kLanePick[sel] & (1u << LaneType(pf.lanes[idx]))) {
                float o = -LaneOffset(pf.lanes[idx]);
                float d = o - off, c = std::min(std::max(d, -best), best);
                if (d == c) { fromOther = true; result = o; best = fabsf(d); pick = idx; }
            }
            ++up;
        }
        if ((special || sel == 0) && pick >= 0) {
            float centre = LaneOffset(pf.lanes[pick]);
            if (fromOther) centre = -centre;
            float w = LaneWidth(pf.lanes[pick]);
            float half = 0.5f * w, r = w * -0.5f;   // 0x891068
            if (r < off - centre) r = off - centre;
            if (half < r) r = half;
            int lo = pick, hi = pick;
            if (rev2) lo = hi = n - pick - 1;
            int low = lo;
            // walk to the outer ends of the contiguous drivable lanes (0x8B5AA0) in the second ordering
            for (int k = low; k > 0;) {
                int phys = rev2 ? n - k : k - 1;
                if (!(kLaneSpan[sel] & (1u << LaneType(pf.lanes[phys])))) break;
                --k;
                low = k;
            }
            int high = hi;
            while (high < n - 1) {
                int phys = rev2 ? n - high - 2 : high + 1;
                if (!(kLaneSpan[sel] & (1u << LaneType(pf.lanes[phys])))) break;
                ++high;
            }
            int boundH = n1, physH = high;
            if (rev2) { physH = n - high - 1; boundH = n - n1; }
            float offH = LaneOffset(pf.lanes[physH]);
            if (high < boundH) offH = -offH;
            int boundL = n1, physL = low;
            if (rev2) { boundL = n - n1; physL = n - low - 1; }
            float offL = LaneOffset(pf.lanes[physL]);
            if (low < boundL) offL = -offL;
            int physH2 = rev2 ? n - high - 1 : high, physL2 = rev2 ? n - low - 1 : low;
            float m = width + 1.5f;   // 0x8B5A78
            float hiLim = LaneWidth(pf.lanes[physH2]) * 0.5f + offH - m;
            float loLim = (offL - LaneWidth(pf.lanes[physL2]) * 0.5f) + m;
            result = r + centre;
            if (result <= loLim) result = loLim;
            if (hiLim < result) return hiLim;
        }
    }
    return result;
}

// 0x76F4A0: the lane point (offset `off`, + = right of travel) at the segment end `which` (0: the node the nav heads
// for -> end, 1: the one it came from -> start); with the path buffer also the drivable span's edges there (contiguous
// 0x8B5AA0 lanes around the lane nearest `off`, less the half width + 1.5 m, at least 2 x that wide), `off` clamped
// into it (0.1 m in).
void Nav::LaneEnd(const Segment& s, float off, int which) {
    const bool d = dir != 0;
    const int nodeEnd = int(d ^ (which != 0));
    const float* np = NodeOf(s, nodeEnd).pos;
    const float sign = d ? 1.0f : -1.0f;   // 0x89096C / 0x890DA8
    float px, pz;   // perpendicular from the end's control direction
    if (nodeEnd == 0) { px = s.ctrl0[2] * kDir; pz = s.ctrl0[0] * -kDir; }
    else { px = s.ctrl1[2] * -kDir; pz = s.ctrl1[0] * kDir; }
    float lo = 0, hi = 0;
    if (hasBuffer) {
        float w = width;
        lo = off - w * 0.5f;
        hi = w * 0.5f + off;
        if (navType != 1) {
            lo = off - 2.0f;   // 0x890D3C
            hi = off + 2.0f;
            const Profile& pf = EndProfile(s, nodeEnd);
            const int n = pf.count;
            if (n > 0) {
                BYTE flipB = BYTE(s.flags >> 8);
                flipB = d ? flipB >> 1 : flipB >> 2;
                const bool rev = (!d) ^ (flipB & 1);
                const int n1 = pf.first;
                const int bound = rev ? n - n1 : n1;
                const DWORD mask = kLaneSpan[laneSel];
                auto phys = [&](int k) { return rev ? n - 1 - k : k; };
                auto signedOff = [&](int k) {
                    float o = LaneOffset(pf.lanes[phys(k)]);
                    return k < bound ? -o : o;
                };
                int best = -1;
                float bestD = 0;
                for (int k = 0; k < n; ++k) {
                    if (!(mask & (1u << LaneType(pf.lanes[phys(k)])))) continue;
                    float dd = fabsf(off - signedOff(k));
                    if (best < 0 || dd < bestD) { best = k; bestD = dd; }
                }
                if (best >= 0) {
                    int low = best, high = best;
                    while (low > 0 && (mask & (1u << LaneType(pf.lanes[phys(low - 1)])))) --low;
                    while (high < n - 1 && (mask & (1u << LaneType(pf.lanes[phys(high + 1)])))) ++high;
                    float m = width + 1.5f;   // 0x8B5A78
                    lo = (signedOff(low) - LaneWidth(pf.lanes[phys(low)]) * 0.5f) + m;
                    hi = LaneWidth(pf.lanes[phys(high)]) * 0.5f + signedOff(high) - m;
                    float deficit = (m + m) - (hi - lo);
                    if (deficit < 0) deficit = 0;
                    hi += deficit * 0.5f;
                    lo -= deficit * 0.5f;
                }
                float c = std::max(off, lo + 0.1f);   // 0x890CD4
                off = std::min(c, hi - 0.1f);
            }
        }
        float* L = which ? startL : endL;
        float* R = which ? startR : endR;
        L[0] = px * (lo * sign) + np[0]; L[1] = np[1]; L[2] = pz * (lo * sign) + np[2];
        R[0] = px * (hi * sign) + np[0]; R[1] = np[1]; R[2] = pz * (hi * sign) + np[2];
    }
    float* P = which ? start : end;
    P[0] = px * (sign * off) + np[0];
    P[1] = np[1];
    P[2] = pz * (sign * off) + np[2];
}

// 0x76F140: Bezier controls of the lane (and span edges) at end `which`, the segment's control scaled by the lane's
// chord over the segment's (curved segments only)
void Nav::LaneCtrl(const Segment& s, int which) {
    if (!(s.flags & kSegCurved)) return;
    const int e = int((dir != 0) ^ (which != 0));
    float c[3];
    CtrlAt(s, e, c);
    float segChord = Dist3(NodeOf(s, e).pos, NodeOf(s, e ^ 1).pos);
    if (segChord < 0.01f) segChord = 0.01f;   // 0x890DC4
    float laneChord = Dist3(end, start);
    if (laneChord < 0.01f) laneChord = 0.01f;
    float inv = 1.0f / segChord, k = inv * laneChord;
    const float* base = which ? start : end;
    float* out = which ? startC : endC;
    for (int i = 0; i < 3; ++i) out[i] = c[i] * k + base[i];
    if (hasBuffer) {
        float kl = std::max(Dist3(startL, endL), 0.01f) * inv;
        float kr = std::max(Dist3(startR, endR), 0.01f) * inv;
        const float* bl = which ? startL : endL;
        const float* br = which ? startR : endR;
        float* ol = which ? startLC : endLC;
        float* orr = which ? startRC : endRC;
        for (int i = 0; i < 3; ++i) {
            ol[i] = c[i] * kl + bl[i];
            orr[i] = c[i] * kr + br[i];
        }
    }
}

// 0x7753E0 (+ the splines 0x765C30 builds): position, direction of travel, curvature and span edges at t
void Nav::PositionUpdate(const Segment& s) {
    if (!(s.flags & kSegCurved)) {
        curv = 0;
        for (int i = 0; i < 3; ++i) fwd[i] = end[i] - start[i];
        for (int i = 0; i < 3; ++i) pos[i] = (end[i] - start[i]) * t + start[i];
        if (hasBuffer)
            for (int i = 0; i < 3; ++i) {
                posL[i] = (endL[i] - startL[i]) * t + startL[i];
                posR[i] = (endR[i] - startR[i]) * t + startR[i];
            }
        return;
    }
    BezPoint(start, startC, endC, end, t, pos);
    float d[3];
    BezD1(start, startC, endC, end, t, d);
    Norm3(d, fwd);   // 0x5D2D30
    curv = BezCurvature(start, startC, endC, end, t);
    if (hasBuffer) {
        BezPoint(startL, startLC, endLC, endL, t, posL);
        BezPoint(startR, startRC, endRC, endR, t, posR);
    }
}

// 0x7660A0: a lane change in progress (+0x2D0 metres) moves the offset on by `dist`; true while it changes
bool Nav::LaneChangeStep(float dist) {
    if (laneDist <= 0.0f) return false;
    laneDone += dist;
    float f = laneDone / laneDist;
    if (f < 1.0f) {
        laneOff = (laneTo - laneFrom) * f + laneFrom;
        return true;
    }
    laneDist = 0;
    laneOff = laneTo;
    laneDone = 0;
    laneFrom = laneTo;
    return true;
}

// 0x778250: change lane to `off`, over `over` metres (0: now)
void Nav::SetLaneOffset(float off, float over) {
    if (over > 0.0f) {
        laneOff = laneTo;
        laneFrom = laneTo;
        laneTo = off;
        laneDist = over;
        laneDone = 0;
        return;
    }
    if (laneOff == off) return;
    const Segment& s = g_segs[seg];
    laneOff = laneTo = laneFrom = off;
    laneDist = 0;
    if (!(s.flags & kSegConnector) || laneSel == 6) {
        LaneEnd(s, off, 0);
        LaneEnd(s, off, 1);
        LaneCtrl(s, 1);
        LaneCtrl(s, 0);
    } else {
        LaneEnd(s, off, 0);
        LaneCtrl(s, 0);
    }
    PositionUpdate(s);
}

// 0x774430: the segment to continue on at the node the nav heads for. Type 3: the path's next segment (a U-turn when
// it doesn't leave from here; type 2 once the path is used up). Type 2: a road segment going on from here; else (a
// road ending at an intersection) of its connectors the one whose road over the next 100 m / 20 segments deviates
// least from `wantDir` (max |dir . seg - 1| < 2); none -> U-turn. *laneOut = the lane offset there (0x76E340).
int Nav::NextSegment(const float* wantDir, float* laneOut, char* dirIo, bool* keepLane) {
    *keepLane = true;
    const int cur = seg;
    int next = cur;
    const Segment& cs = g_segs[cur];
    const int node = cs.node[int(dir)];
    bool pathDone = false;
    bool decided = false;
    if (navType == 3) {
        if (!path.empty()) {
            int i = 0;
            for (; i < pathCount; ++i)
                if (path[i] == cur) break;
            if (i + 1 < pathCount) {
                int ns = path[i + 1];
                const Segment& n = g_segs[ns];
                bool at0 = node == n.node[0];
                if (at0 || node == n.node[1]) {
                    *dirIo = char(at0);
                    next = ns;
                } else {
                    *dirIo ^= 1;
                    *keepLane = false;
                    ++g_dbgUTurns;
                }
                decided = true;
            } else {
                pathDone = true;
            }
        }
        if (!decided) {
            if (mode == 3) return cur;
            navType = 2;
        }
    }
    if (!decided && navType == 2) {
        float want[3];
        Norm3(wantDir, want);
        const Node& nd = g_nodes[node];
        const Segment* road = RoadSegmentAt(node, cur);
        if (nd.segCount > 1 && road) {
            next = road->index;
            *dirIo = char(node == road->node[0]);
        } else if (nd.segCount > 1 && !(cs.flags & kSegConnector)) {
            float bestDev = 2.0f;
            const float straight = 1.0f;   // [0x9B3900] off: no random wander
            for (int k = 0; k < nd.segCount; ++k) {
                int cand = nd.segs[k];
                if (cand == cur) continue;
                const bool exclude = !(mode == 0 || mode == 5);
                const bool racer = mode == 2 || mode == 4 || mode == 3 || mode == 6;
                bool along = racer;
                float dev = 0.0f, budget = 100.0f;
                int steps = 0;
                const Segment* p = &g_segs[cand];
                int from = node;
                bool accept = false, skip = false;
                for (;;) {
                    if (exclude || along) {
                        BYTE hb = BYTE(p->flags >> 8);
                        BYTE no = (hb >> 4) & 1;
                        if (along) no |= (hb >> 5) & 1;
                        if (no) { skip = true; break; }
                    }
                    along = from == p->node[0];
                    // (+0x51..0x53 and road-record filters: traffic only, U2 has none)
                    float sd[3];
                    SegDir(*p, sd);
                    if (!along) { sd[0] = -sd[0]; sd[1] = -sd[1]; sd[2] = -sd[2]; }
                    Norm3(sd, sd);
                    float f = fabsf((want[2] * sd[2] + want[0] * sd[0] + want[1] * sd[1]) - straight);
                    if (dev < f) dev = f;
                    if (bestDev <= dev) { skip = true; break; }
                    budget -= SegLength(*p);
                    if (steps > 0 && budget <= 0.0f) { accept = true; break; }
                    from = OtherNode(*p, from);
                    const Segment* q = RoadSegmentAt(from, p->index);
                    if (!q) {
                        if (steps == 0) skip = true;
                        else accept = true;
                        break;
                    }
                    if (from != q->node[0] && (q->flags & 0x40)) { skip = true; break; }
                    if (pathDone) { accept = true; break; }
                    ++steps;
                    p = q;
                    along = racer;
                    if (steps > 19) { accept = true; break; }
                }
                if (!skip && accept && dev < bestDev) {
                    next = cand;
                    bestDev = dev;
                    *dirIo = char(node == g_segs[cand].node[0]);
                }
            }
            if (next == cur) {
                *dirIo ^= 1;
                *keepLane = false;
            }
        } else {
            *dirIo ^= 1;
            *keepLane = false;
        }
    }
    *laneOut = PickLane(laneOff, next, *dirIo);
    return next;
}

namespace {
// 0x45DA30: MW's random index below n (xorshift; state 0x8EC4E0, initial 0x12345678)
DWORD g_mwRand = 0x12345678;
int MwRandBelow(int n) {
    if (n == 0) return 0;
    int r = int(g_mwRand % DWORD(n));
    DWORD a = g_mwRand ^ 0x1D872B41, b = (a >> 5) ^ a;
    g_mwRand = (b << 27) ^ b ^ a;
    return r;
}
const Profile& NodeProfile(int node) { return ProfileOf(g_nodes[node]); }   // 0x765410 / 0x765450 per node
// 0x7647B0: the segment's lane-group flip bit at an end (end 0: flags >> 10, end 1: >> 9)
int FlipBit(const Segment& s, int end) { return (s.flags >> (end == 0 ? 10 : 9)) & 1; }
// 0x76E890 (this = profile): type-1 (traffic) lanes on a side (0: the first group's `first` lanes, 1: the rest)
int TrafficLanes(const Profile& p, int side) {
    int n = side == 0 ? p.first : p.count - p.first, c = 0;
    for (int i = 0; i < n; ++i) {
        int idx = side == 0 ? p.count - i - 1 : i;
        if (LaneType(p.lanes[idx]) == 1) ++c;
    }
    return c;
}
// 0x76E8E0 (this = profile): the n-th type-1 lane of a side from the inside (side 0: from first - 1 down, side 1: from
// first up); fewer -> the last one met
int InnerTrafficLane(const Profile& p, int n, int side) {
    const int first = p.first, count = p.count;
    int found = 0, res = side == 0 ? count - first : first;
    const int scan = side == 0 ? first : count - first;
    int u = first;
    for (int i = 0; i < scan; ++i) {
        --u;
        int idx = side == 0 ? (u < 0 ? 0 : u) : (first + i >= count ? count - 1 : first + i);
        if (LaneType(p.lanes[idx]) == 1) {
            res = idx;
            if (n == found++) break;
        }
    }
    return res;
}
// 0x76E980 (this = profile): the n-th type-1 lane of a side from the outside
int OuterTrafficLane(const Profile& p, int n, int side) {
    const int count = p.count, first = p.first;
    int found = 0, res = side == 0 ? count - first : first;
    int i = (side == 0 ? first : count - first) - 1;
    for (int u = first - i - 1; i >= 0; --i, ++u) {
        int idx = side == 0 ? (u < 0 ? 0 : u) : (first + i >= count ? count - 1 : first + i);
        if (LaneType(p.lanes[idx]) == 1) {
            res = idx;
            if (n == found++) return idx;
        }
    }
    return res;
}
// 0x7749C0: at a node with 3+ segments, the outermost turn off `segIdx` (the segment whose far node lies furthest to
// one side of segIdx's end direction, 0x764AD0) among those with traffic lanes; -1 none. (0x76E890's profile here =
// the node's: hidden ECX not traced; every converted lane is type 1, so only the side's lane count matters.)
int OutermostTurn(int node, int segIdx) {
    const Node& nd = g_nodes[node];
    int best = -1;
    if (nd.segCount <= 2) return best;
    const Segment& s = g_segs[segIdx];
    const bool at1 = node != s.node[0];
    const int flip = (s.flags >> 8 >> (at1 ? 1 : 2)) & 1;
    if (TrafficLanes(NodeProfile(node), int(!at1) ^ flip) <= 0) return best;
    float d0[2];
    if (!at1) { d0[0] = s.ctrl0[0] * kDir; d0[1] = s.ctrl0[2] * kDir; }   // 0x764AD0
    else { d0[0] = s.ctrl1[0] * -kDir; d0[1] = s.ctrl1[2] * -kDir; }
    if (at1) { d0[0] = -d0[0]; d0[1] = -d0[1]; }   // 0x890DA8
    bool first = true;
    float bestCross = 0, bx = 0, bz = 0;
    for (int k = 0; k < nd.segCount; ++k) {
        const int ci = nd.segs[k];
        if (ci == segIdx) continue;
        const Segment& c = g_segs[ci];
        const int other = c.node[0] != node ? c.node[0] : c.node[1];
        const bool cAt1 = node != c.node[1];
        if (TrafficLanes(NodeProfile(node), int(!cAt1) ^ ((s.flags >> (cAt1 ? 9 : 10)) & 1)) == 0) continue;
        const float* op = g_nodes[other].pos;
        const float* np = nd.pos;
        float dx = op[0] - np[0], dz = op[2] - np[2];
        float cross = dx * d0[1] - dz * d0[0];
        if (!first) {
            if (bestCross >= 0.0f) { if (cross < 0.0f) continue; }
            else if (cross >= 0.0f) goto take;
            if (dz * bx - bz * dx < 0.0f) continue;
        }
    take:
        first = false;
        best = ci;
        bestCross = cross;
        bx = dx;
        bz = dz;
    }
    return best;
}
}  // namespace

// 0x774C50: the segment to continue on for nav type 1 (traffic lane following). The nav's lane rank among the type-1
// lanes of its side (+0x2C1) is carried across: a node with one segment -> stay (the caller stops the nav); a road going
// on -> that road, same rank (0x76E8E0 on its far node's profile); only connectors -> with a wanted direction the one
// whose road beyond leads closest to it, else a random one (0x45DA30) of those with traffic lanes towards a road that
// may be entered, the next one when the pick is flagged (it would take an outer lane). *laneOut = the lane's offset
// on the new segment's far node profile; +0x2C1 / +0x2C3 = the lane.
int Nav::NextSegmentTraffic(const float* wantDir, float* laneOut, char* dirIo, bool* keepLane) {
    const int cur = seg;
    const Segment& cs = g_segs[cur];
    const int d = int(dir);
    const int node = cs.node[d];
    const Profile& pf = NodeProfile(node);
    int side = ((cs.flags >> (d == 0 ? 10 : 9)) & 1) ^ int(d == 1);
    int rank = 0, count = 0;
    {
        int n = side ? pf.count - pf.first : pf.first;
        int u = pf.first, up = pf.first;
        for (int i = 0; i < n; ++i) {
            --u;
            int idx = side == 0 ? (u < 0 ? 0 : u) : (up >= pf.count ? pf.count - 1 : up);
            if (LaneType(pf.lanes[idx]) == 1) {
                if (int(lane) == idx) rank = count;
                ++count;
            }
            ++up;
        }
    }
    const Node& nd = g_nodes[node];
    const Segment* road = RoadSegmentAt(node, cur);
    int next = cur;
    int newLane = int(lane);
    if (nd.segCount >= 2) {
        if (road) {   // plain road
            next = road->index;
            const bool at0 = node == road->node[0];
            *dirIo = char(at0);
            const int flip = (road->flags >> 8 >> (at0 ? 1 : 2)) & 1;
            newLane = InnerTrafficLane(NodeProfile(road->node[at0 ? 1 : 0]), rank, flip ^ int(at0));
        } else if (wantDir && wantDir[0] * wantDir[0] + wantDir[1] * wantDir[1] + wantDir[2] * wantDir[2] > 0.01f) {
            float bestDot = -1.0f;
            int nextRoad = -1;
            for (int k = 0; k < nd.segCount; ++k) {
                const Segment& c = g_segs[nd.segs[k]];
                if (c.index == cs.index || (c.flags & 2)) continue;
                const int farN = c.node[0] != node ? c.node[0] : c.node[1];
                const Segment* r = RoadSegmentAt(farN, -1);
                if (!r || (r->flags & 2)) continue;
                float rd[3];
                SegDir(*r, rd);
                if (farN != r->node[0]) { rd[0] = -rd[0]; rd[1] = -rd[1]; rd[2] = -rd[2]; }
                Norm3(rd, rd);
                float dot = rd[2] * wantDir[2] + rd[1] * wantDir[1] + rd[0] * wantDir[0];
                if (bestDot <= dot) {
                    next = c.index;
                    nextRoad = r->index;
                    *dirIo = char(node == c.node[0]);
                    bestDot = dot;
                }
            }
            if (nextRoad != -1) {
                const Segment& n = g_segs[next];
                const int e = int(*dirIo);
                const int farNode = n.node[e];
                const int flip = (n.flags >> 8 >> (e == 0 ? 2 : 1)) & 1;
                const Profile& fp = NodeProfile(farNode);
                if (OutermostTurn(farNode, nextRoad) == next)
                    newLane = OuterTrafficLane(fp, count - rank - 1, flip ^ int(e == 1));
                else
                    newLane = InnerTrafficLane(fp, rank, flip ^ int(e == 1));
            }
        } else {
            struct Cand { int lane, dir, seg; bool outer; };
            Cand cands[7];
            int n = 0;
            for (int k = 0; k < nd.segCount; ++k) {
                const Segment& c = g_segs[nd.segs[k]];
                if (c.index == cur || (c.flags & 2)) continue;
                const int farN = c.node[0] != node ? c.node[0] : c.node[1];
                const Segment* r = RoadSegmentAt(farN, -1);
                if (!r || (r->flags & 2) || (farN != r->node[0] && (r->flags & 0x40))) continue;
                const int e = int(node != c.node[1]);   // 1: the nav enters at node 0, heading for node 1
                const int fb = FlipBit(c, e);
                const Profile& fp = NodeProfile(c.node[e]);
                const int lanesThere = TrafficLanes(fp, fb ^ int(e == 1));
                if (lanesThere == 0) continue;
                Cand& cd = cands[n++];
                if (OutermostTurn(farN, r->index) == c.index) {
                    int k2 = lanesThere - rank - 1;
                    cd.outer = k2 > 0;
                    cd.lane = OuterTrafficLane(fp, k2, int(e == 1) ^ fb);
                } else {
                    cd.outer = false;
                    cd.lane = InnerTrafficLane(fp, rank, int(e == 1) ^ fb);
                }
                cd.dir = e;
                cd.seg = c.index;
            }
            if (n > 0) {
                int pick = 0;
                if (n > 1) {
                    pick = MwRandBelow(n);
                    if (cands[pick].outer) pick = (pick + 1) % n;
                }
                newLane = cands[pick].lane;
                *dirIo = char(cands[pick].dir);
                next = cands[pick].seg;
            }
        }
    }
    *keepLane = true;
    if (next == cur) return next;
    if (newLane < 0) newLane = 0;
    lane3 = lane = char(newLane);
    const Segment& ns = g_segs[next];
    const int farNode = node == ns.node[0] ? ns.node[1] : ns.node[0];
    *laneOut = LaneOffset(NodeProfile(farNode).lanes[newLane]);
    return next;
}

// 0x7755A0: move `dist` along the lane; at the segment's end take the next segment (0x774430 for types 2/3)
void Nav::Step(float dist, const float* wantDir) {
    for (int guard = 0; guard < 256; ++guard) {
        const Segment* s = &g_segs[seg];
        float len = Dist3(start, end);
        if (len < 0.01f) len = 0.01f;   // 0x890DC4
        float dt = dist / len;
        float wl = Len3(wantDir);
        float nt = dt + t;
        if (nt <= 1.0f) {
            float tt = nt;
            t = tt > 0.0f ? (tt < 1.0f ? tt : 1.0f) : 0.0f;
            if (LaneChangeStep(dist)) {
                float o = laneOff;
                LaneEnd(*s, o, 0);
                LaneEnd(*s, o, 1);
                LaneCtrl(*s, 1);
                LaneCtrl(*s, 0);
            }
            PositionUpdate(*s);
            return;
        }
        LaneChangeStep((1.0f - t) * len);
        float laneNext = laneOff;
        const char oldDir = dir;
        bool keep = true;
        int next = seg;
        float autoDir[3];
        const float* wd = wantDir;
        if (navType == 2 && wl == 0.0f) {
            // no wanted direction: straight on along the segment's end control
            if (oldDir == 0) {
                autoDir[0] = -s->ctrl0[0] * kDir; autoDir[1] = -s->ctrl0[1] * kDir; autoDir[2] = -s->ctrl0[2] * kDir;
            } else {
                autoDir[0] = s->ctrl1[0] * -kDir; autoDir[1] = s->ctrl1[1] * -kDir; autoDir[2] = s->ctrl1[2] * -kDir;
            }
            wd = autoDir;
        }
        if (navType == 2 || navType == 3) next = NextSegment(wd, &laneNext, &dir, &keep);
        else if (navType == 1) next = NextSegmentTraffic(wantDir, &laneNext, &dir, &keep);   // 0x774C50
        if (seg == next && dir == oldDir) {
            atEnd = true;
            if (navType == 1) return;
        }
        seg = short(next);
        s = &g_segs[seg];
        if (!keep) {
            float o = laneOff;
            LaneEnd(*s, o, 0);
            LaneEnd(*s, o, 1);
        } else {
            Copy3(start, end);
            if (hasBuffer) {
                Copy3(startL, endL);
                Copy3(startR, endR);
            }
            LaneEnd(*s, laneNext, 0);
            laneOff = laneTo = laneFrom = laneNext;
        }
        LaneCtrl(*s, 1);
        LaneCtrl(*s, 0);
        float rest = 1.0f - t;
        Copy3(pos, start);
        dist = (dt - rest) * len;
        t = 0;
    }
}

// 0x77BBA0 (IncNavPosition): advance `dist` metres; with the path buffer in steps of clamp(speed / 26, 1, 3) x 1.1 m,
// a buffer point after each
void Nav::Advance(float dist, const float* wantDir, float speed) {
    if (!valid) return;
    float step = 3.0f;   // 0x8B5A90
    if (speed > 0.0f) {
        float s = speed * 0.03846154f;   // 0x8B5D50
        if (s < 3.0f) { step = s; if (s < 1.0f) step = 1.0f; }
    }
    if (!hasBuffer || !buf) { Step(dist, wantDir); return; }
    if (dist > 0.0f) {
        float chunk = step * 1.1f;   // 0x8910C4
        do {
            // B126, U2 adaptation: the trail holds 32 points (~1.3 x the look-ahead). Where the road doubles back beside a
            // median the nav ran round the bend and down the other side, the points at the car were overwritten and the car
            // steered at the nav through the median. While a permanent wall hides the nav from the car, it waits before it
            // would drop the point the car is at.
            if (leash && buf->count == buf->cap && bufIndex == 0) {
                float a[3], b[3];
                ToU2(leash, a);
                ToU2(pos, b);
                b[2] = a[2];
                if (WallAlong(a, b) <= 1.0f) return;
            }
            float d = dist <= chunk ? dist : chunk;
            Step(d, wantDir);
            PushPoint(step);
            dist -= d;
        } while (dist > 0.0f);
    }
}

// B126, U2 adaptation (no MW counterpart): MW's network was authored with its spans inside its walls; the mod's are U2's
// road widths, which reach across medians and ramp dividers, so the corner cut (0x776600) aimed cars through them. A
// permanent wall between the nav position and a span edge moves that edge to MW's own margin from the wall (half width +
// 1.5 m, 0x8B5A78), never past the nav position.
void Nav::SpanToWalls(const float* edge, float* out) const {
    Copy3(out, edge);
    if (!(g_b126 & 1)) return;
    const float d[3] = {edge[0] - pos[0], edge[1] - pos[1], edge[2] - pos[2]};
    const float l = Len3(d), m = width + 1.5f;
    if (l < 0.01f) return;
    const float k = (l + m) / l, beyond[3] = {pos[0] + d[0] * k, pos[1] + d[1] * k, pos[2] + d[2] * k};
    float a[3], b[3];
    ToU2(pos, a);
    ToU2(beyond, b);
    const float t = WallAlong(a, b);
    if (t > 1.0f) return;
    const float keep = std::max(t * (l + m) - m, 0.05f) / l;
    if (keep >= 1.0f) return;
    for (int i = 0; i < 3; ++i) out[i] = pos[i] + d[i] * keep;
}

// 0x76EC70: append the nav position to the path buffer once it is `minDist` from the last entry (a step back over
// 0.99 of a turn clears the buffer)
void Nav::PushPoint(float minDist) {
    if (!valid || !hasBuffer || !buf) return;
    float d = 0;
    if (buf->count != 0) {
        const NavPoint& last = buf->e[buf->head];
        float v[3] = {pos[0] - last.pos[0], pos[1] - last.pos[1], pos[2] - last.pos[2]};
        d = Len3(v);
        if (d < minDist) return;
        if (v[0] * last.dir[0] + v[2] * last.dir[1] < -0.99f) ClearBuffer();   // 0x895C44
    }
    NavPoint e{};
    e.dist = d;
    e.pos[0] = pos[0]; e.pos[1] = pos[1]; e.pos[2] = pos[2];
    e.segDir = WORD((int(dir) << 15) | (seg & 0x7FFF));
    e.curv = curv;
    e.pad[0] = 0;
    float tt = t > 0.0f ? (t < 1.0f ? t : 1.0f) : 0.0f;   // 0x764C20
    e.t = WORD(lrintf(tt * 65535.0f));
    float eL[3], eR[3];
    SpanToWalls(posL, eL);
    SpanToWalls(posR, eR);
    e.a[0] = eL[0]; e.a[1] = eL[2];
    e.b[0] = eR[0]; e.b[1] = eR[2];
    float ax = e.a[0] - pos[0], az = e.a[1] - pos[2], bx = e.b[0] - pos[0], bz = e.b[1] - pos[2];
    float across[2] = {-(bz - az), bx - ax};
    Norm2(across, e.dir);
    e.latA = e.dir[1] * ax - az * e.dir[0];
    e.latB = e.dir[1] * bx - bz * e.dir[0];
    if (buf->count == 0) cur = e;
    if (buf->count == buf->cap) {
        int b = bufIndex - 1;
        bufIndex = b < 0 ? 0 : b;
    }
    buf->head = (buf->head + 1) % buf->cap;   // 0x769900
    if (buf->count < buf->cap) ++buf->count;
    buf->e[buf->head] = e;
}

// 0x777D30: onto segment `si` at t, heading along `want` (node 1 when the segment points that way), on the centre line;
// then (unless `centre`) at the lateral offset of `p` (0x777770)
void Nav::SetOnSegment(int si, float tt, const float* p, const float* want, bool centre) {
    seg = short(si);
    valid = true;
    atEnd = false;
    const Segment& s = g_segs[si];
    float d[3];
    SegDir(s, d);
    bool back = d[0] * want[0] + d[1] * want[1] + d[2] * want[2] < 0.0f;
    // (+0x51 one-way choice: traffic only)
    if (!back) {
        dir = 1;
        Copy3(fwd, d);
        t = tt;
        Copy3(start, NodeOf(s, 0).pos);
        Copy3(end, NodeOf(s, 1).pos);
    } else {
        dir = 0;
        fwd[0] = -d[0]; fwd[1] = -d[1]; fwd[2] = -d[2];
        float u = 1.0f - tt;
        t = u < 0.0f ? -u : u;
        Copy3(start, NodeOf(s, 1).pos);
        Copy3(end, NodeOf(s, 0).pos);
    }
    laneOff = laneTo = laneFrom = 0;
    LaneEnd(s, 0, 0);
    LaneEnd(s, 0, 1);
    LaneCtrl(s, 1);
    LaneCtrl(s, 0);
    PositionUpdate(s);
    if (!centre) SetLateral(p);
    ClearBuffer();
    PushPoint(3.0f);
}

// 0x765450: the lane profiles at a segment's two nodes (both the default one when either node has none)
static void SegProfiles(const Segment& s, const Profile** p0, const Profile** p1) {
    const Node &a = g_nodes[s.node[0]], &b = g_nodes[s.node[1]];
    if (a.profile < 0 || b.profile < 0) { *p0 = *p1 = &kDefaultProfile; return; }
    *p0 = &g_profiles[a.profile];
    *p1 = &g_profiles[b.profile];
}

// 0x76DD30: the larger count of type-1 (traffic) lanes of the segment's two end profiles
int TrafficLaneCount(int si) {
    const Profile *p0, *p1;
    SegProfiles(g_segs[si], &p0, &p1);
    int a = 0, b = 0;
    for (int i = 0; i < p0->count; ++i) a += LaneType(p0->lanes[i]) == 1;
    for (int i = 0; i < p1->count; ++i) b += LaneType(p1->lanes[i]) == 1;
    return a > b ? a : b;
}

// 0x76DCD0: index (in node 0's profile) of the n-th type-1 lane; 0 when there are fewer
int NthTrafficLane(int si, int n) {
    const Profile *p0, *p1;
    SegProfiles(g_segs[si], &p0, &p1);
    for (int i = 0; i < p0->count; ++i) {
        if (LaneType(p0->lanes[i]) != 1) continue;
        if (n < 1) return i;
        --n;
    }
    return 0;
}

// 0x777AB0: onto segment `si` in lane `ln` at t (from node 0): a lane of node 0's first group (not on a 0x40 segment)
// travels towards node 0, else towards node 1; the lane offset blends the two end profiles' offsets of that lane
void Nav::PlaceInLane(int si, int ln, float tt) {
    seg = short(si);
    valid = true;
    atEnd = false;
    const Segment& s = g_segs[si];
    float d[3];
    SegDir(s, d);   // 0x76DDA0
    const Profile *p0, *p1;
    SegProfiles(s, &p0, &p1);
    if (ln < p0->first && !(s.flags & 0x40)) {
        dir = 0;
        fwd[0] = -d[0]; fwd[1] = -d[1]; fwd[2] = -d[2];
        t = fabsf(1.0f - tt);
    } else {
        Copy3(fwd, d);
        dir = 1;
        t = tt;
    }
    Copy3(start, g_nodes[s.node[dir == 0 ? 1 : 0]].pos);
    Copy3(end, g_nodes[s.node[int(dir)]].pos);
    lane3 = lane = char(ln);
    const Profile& ps = ProfileOf(g_nodes[s.node[dir == 0 ? 1 : 0]]);
    const Profile& pe = ProfileOf(g_nodes[s.node[int(dir)]]);
    const float offS = LaneOffset(ps.lanes[ln]), offE = LaneOffset(pe.lanes[ln]);
    laneOff = laneTo = laneFrom = (offE - offS) * t + offS;
    LaneEnd(s, offE, 0);
    LaneEnd(s, offS, 1);
    LaneCtrl(s, 1);
    LaneCtrl(s, 0);
    PositionUpdate(s);   // (0x765C30's splines are built inside PositionUpdate here)
    ClearBuffer();
    PushPoint(3.0f);
}

// 0x777770: lane offset = the lateral position of p (+ = right of travel); nav type 1's lane snap not ported
void Nav::SetLateral(const float* p) {
    const Segment& s = g_segs[seg];
    float f[3];
    Norm3(fwd, f);
    float dx = p[0] - pos[0], dz = p[2] - pos[2];
    float lat = f[2] * dx - dz * f[0];
    LaneEnd(s, lat, 0);
    LaneEnd(s, lat, 1);
    laneFrom = laneOff = laneTo = lat;
    LaneCtrl(s, 1);
    LaneCtrl(s, 0);
    PositionUpdate(s);
}

// 0x7862D0
bool Nav::PlaceAt(const float* p, const float* want, bool centre, float weight) {
    float at[3], tt = 0;
    int si = FindClosestSegment(p, want, weight, skipConnectors, at, &tt);
    if (si == -1) {
        seg = 0;
        valid = false;
        return false;
    }
    Copy3(pos, at);
    SetOnSegment(si, tt, p, want, centre);
    return true;
}

// 0x777660: copy another nav's place (optionally turned round)
void Nav::CopyFrom(const Nav& o, bool flip) {
    if (&o == this) return;
    seg = o.seg;
    dir = o.dir;
    t = o.t;
    lane3 = lane = o.lane;
    laneOff = laneTo = laneFrom = o.laneOff;
    valid = o.valid;
    if (flip) {
        float u = 1.0f - t;
        dir ^= 1;
        t = u;
    }
    const Segment& s = g_segs[seg];
    float off = laneOff;
    LaneEnd(s, off, 0);
    LaneEnd(s, off, 1);
    LaneCtrl(s, 1);
    LaneCtrl(s, 0);
    PositionUpdate(s);
    ClearBuffer();
    PushPoint(3.0f);
}

// 0x77BAC0: turn round on the segment (shortcut checks of 0x765FD0 not ported: U2 has none)
void Nav::Flip() {
    ++flips;
    t = 1.0f - t;
    dir ^= 1;
    const Segment& s = g_segs[seg];
    float off = laneOff;
    LaneEnd(s, off, 0);
    LaneEnd(s, off, 1);
    LaneCtrl(s, 1);
    LaneCtrl(s, 0);
    PositionUpdate(s);
    ClearBuffer();
    PushPoint(3.0f);
}

namespace {

// 0x76EED0 on an entry array: the entry whose along-road side of p flips (the first if p is behind it), nearest p
int NearestEntry(const float* p, const NavPoint* e, int n) {
    int best = -1;
    float bestD = -1.0f, prev = 0.0f;
    for (int i = 0; i < n; ++i) {
        float ex = p[0] - e[i].pos[0], ez = p[2] - e[i].pos[2];
        float a = ex * e[i].dir[0] + ez * e[i].dir[1];
        float d2 = ez * ez + ex * ex;
        if (i == 0) {
            if (a < 0.0f) { best = 0; bestD = d2; }
        } else if (!(0.0f <= a * prev) && !(best >= 0 && bestD <= d2)) {
            best = i;
            bestD = d2;
        }
        prev = a;
    }
    return best;
}

// 0x765CC0: when p's lateral lies within the entry's edges widened by w, move one edge past it (side 0: the a edge to
// lat + w, at most b - m; side 1: the b edge to lat - w, at least a + m; m = 0.1 for nav type 1 else 1) and flag it
bool NarrowEdge(NavPoint& e, const float* p, float w, bool side, DWORD flags, int navType) {
    float lat = (p[0] - e.pos[0]) * e.dir[1] - (p[2] - e.pos[2]) * e.dir[0];
    float hi = e.latB + w, c = e.latA - w;
    if (c < lat) c = lat;
    if (hi < c) c = hi;
    if (lat != c) return false;
    const float perp[2] = {e.dir[1], -e.dir[0]};
    const float base[2] = {e.pos[0], e.pos[2]};
    DWORD& fl = *reinterpret_cast<DWORD*>(&e.pad[0]);
    fl |= flags | 1;
    const float m = navType == 1 ? 0.1f : 1.0f;   // 0x890CD4 / 0x89096C
    if (!side) {
        float v = lat + w, lim = e.latB - m;
        if (lim < v) v = lim;
        e.a[0] = perp[0] * v + base[0];   // 0x45F610
        e.a[1] = perp[1] * v + base[1];
        e.latA = v;
        return true;
    }
    float v = lat - w, lim = m + e.latA;
    if (v < lim) v = lim;
    e.b[0] = perp[0] * v + base[0];
    e.b[1] = perp[1] * v + base[1];
    e.latB = v;
    return true;
}

// 0x765E40: a narrowed entry's centre moves between its edges
void Recentre(NavPoint* e, int n) {
    for (int i = 0; i < n; ++i) {
        if (!(*reinterpret_cast<const DWORD*>(&e[i].pad[0]) & 1)) continue;
        e[i].pos[0] = (e[i].a[0] + e[i].b[0]) * 0.5f;
        e[i].pos[2] = (e[i].a[1] + e[i].b[1]) * 0.5f;
        float h = (e[i].latB - e[i].latA) * 0.5f;
        e[i].latB = h;
        e[i].latA = -h;
    }
}

// 0x76F010: time to closest approach of b (velocity vb) to a (velocity va); *closing = the closing speed along a -> b
// (3 s when they move alike)
float ClosingTime(const float* a, const float* b, const float* va, const float* vb, float* closing) {
    float rp[3] = {b[0] - a[0], b[1] - a[1], b[2] - a[2]};
    float rv[3] = {vb[0] - va[0], vb[1] - va[1], vb[2] - va[2]};
    float n[3];
    Norm3(rp, n);
    *closing = -(rv[0] * n[0] + rv[1] * n[1] + rv[2] * n[2]);
    float v2 = rv[0] * rv[0] + rv[1] * rv[1] + rv[2] * rv[2];
    if (v2 < 1e-4f) return 3.0f;   // 0x891218, 0x8B5A90
    return (-1.0f / v2) * (rv[0] * rp[0] + rv[1] * rp[1] + rv[2] * rp[2]);
}

}  // namespace

// 0x775BE0 (from the disassembly). For each car near the vehicle within 5 m of the road's height at the vehicle's entry:
// both cars' footprints along / across the road, whether it is close ahead (flag 2), the time and point of closest
// approach; a car the vehicle will meet (ahead within reach, closing within 3 s or flagged) narrows the road edges from
// the entry it will be at onwards by its half width across the road (+ its lateral speed's drift) + the vehicle's half
// width (0x765CC0), passing on the side with room (else the side its offset gives); then narrowed entries re-centre
// (0x765E40). Not ported: the human / racer branch (mode 2 / 4: traffic of one car class counted 1.8 m wide, 6 m back).
void Nav::AvoidCars(NavPoint* e, int n, float lat, float latVel) {
    cutMask = 0;
    if (n <= 0 || !self || !others || otherCount <= 0) return;
    const NavCar& me = *self;
    int k0 = NearestEntry(me.pos, e, n);
    if (k0 < 0) return;
    const NavPoint& ent = e[k0];
    float navDir[2];
    {
        float f[2] = {fwd[0], fwd[2]};
        Norm2(f, navDir);
    }
    const bool lane1 = navType == 1;
    int minIdx = n;
    for (int i = 0; i < otherCount; ++i) {
        const NavCar& o = others[i];
        float dy = o.pos[1] - ent.pos[1];
        float cdy = dy <= -5.0f ? -5.0f : (5.0f < dy ? 5.0f : dy);   // 0x890DB8 / 0x890DA4
        if (dy != cdy) continue;
        // the other car's footprint along the road, the vehicle's, and across the vehicle's side axis
        float ax = fabsf(o.fwd[0] * ent.dir[0] + o.fwd[2] * ent.dir[1]);
        float rx = fabsf(o.right[0] * ent.dir[0] + o.right[2] * ent.dir[1]);
        float ext = (rx + 1.0f) * o.dims[0] + ax * o.dims[2] + 0.5f;   // 0x8933D4
        const float meExt = me.dims[2] + me.dims[0] + 0.5f;
        float d[3] = {o.pos[0] - me.pos[0], o.pos[1] - me.pos[1], o.pos[2] - me.pos[2]};
        float along = d[2] * ent.dir[1] + d[0] * ent.dir[0];
        float sa = fabsf(o.fwd[2] * me.right[2] + o.fwd[1] * me.right[1] + o.fwd[0] * me.right[0]);
        float sr = fabsf(o.right[1] * me.right[1] + o.right[2] * me.right[2] + o.right[0] * me.right[0]);
        float latExt = sa * o.dims[2] + sr * o.dims[0] + me.dims[0];
        float latDist = fabsf(me.right[2] * d[2] + me.right[0] * d[0] + me.right[1] * d[1]);
        DWORD flags = 0;
        bool close;
        if (lane1 || me.speed < 20.0f) close = along + ext < meExt;   // 0x8B5A98
        else close = along - ext <= meExt;
        if (close) flags = 2;
        const float sum = meExt + ext;
        if (along < -sum) continue;
        if (along + ext < 0.0f && latDist < latExt) continue;   // alongside / behind and overlapping across
        // closest approach
        float t = along - sum;
        if (t <= 0.0f) t = 0.0f;
        float a[3] = {me.pos[0], me.pos[1], me.pos[2]};
        float v = meExt < t ? meExt : t;
        a[0] = v * ent.dir[0] + a[0];
        a[2] = v * ent.dir[1] + a[2];
        float b[3] = {o.pos[0], o.pos[1], o.pos[2]};
        float v2 = ext < t ? ext : t;
        b[0] = b[0] - v2 * ent.dir[0];
        b[2] = b[2] - v2 * ent.dir[1];
        float closing = 0;
        float tca = ClosingTime(a, b, me.vel, o.vel, &closing);
        if (!(flags & 2)) {
            if (closing <= 0.0f) {   // drawing apart
                float lim = sum;
                if (lane1) lim = meExt + meExt + me.speed * 0.5f + sum;
                if (along > lim) continue;
                if (lane1) {
                    if (latExt + 1.0f < latDist) continue;
                } else if (!(tca < 3.0f)) {
                    continue;
                }
            } else if (!lane1 && !(tca < 3.0f)) {
                continue;
            }
        } else if (!(tca < 3.0f)) {
            continue;
        }
        // where the other car will be: its along-road speed x the time, back by the footprints
        float f = o.vel[0] * ent.dir[0] + o.vel[2] * ent.dir[1];
        float q[3] = {o.pos[0], o.pos[1], o.pos[2]};
        float s = f * tca - sum;
        q[0] = s * ent.dir[0] + q[0];
        q[2] = s * ent.dir[1] + q[2];
        int k = NearestEntry(q, e, n);
        if (k <= -1) continue;
        NavPoint& ek = e[k];
        float X[3] = {o.right[0] * o.dims[0], o.right[1] * o.dims[0], o.right[2] * o.dims[0]};   // 0x401B80
        float Z[3] = {o.fwd[0] * o.dims[2], o.fwd[1] * o.dims[2], o.fwd[2] * o.dims[2]};
        float diff[2] = {Z[0] - X[0], Z[2] - X[2]}, sumv[2] = {X[0] + Z[0], X[2] + Z[2]};
        float latv = o.vel[0] * ek.dir[1] - o.vel[2] * ek.dir[0];
        if (k < minIdx && sum < along) {
            minIdx = k;
            f64 = f;   // +0x64: the speed along the road of the car ahead
        }
        float sc = std::min(std::max(tca, 0.0f), 1.0f);   // 0x402060
        latv *= sc;
        float r[3] = {latv * ek.dir[1] * 0.8f + q[0], o.pos[1], q[2] - latv * ek.dir[0] * 0.8f};   // 0x8B5A4C
        float rx2 = r[0] - ek.pos[0], rz2 = r[2] - ek.pos[2];
        float alongR = rx2 * ek.dir[0] + rz2 * ek.dir[1];
        float alongMe = (me.pos[0] - ek.pos[0]) * ek.dir[0] + (me.pos[2] - ek.pos[2]) * ek.dir[1];
        float rr = Ramp01(alongR - alongMe, -6.0f, 6.0f);
        float rLat = rx2 * ek.dir[1] - rz2 * ek.dir[0];
        float m = std::max(fabsf(diff[0] * ek.dir[1] - diff[1] * ek.dir[0]), fabsf(sumv[0] * ek.dir[1] - sumv[1] * ek.dir[0]));
        float w = latv * 0.2f * rr + m;   // 0x8B5C90
        float navLat = navDir[0] * ek.dir[1] - navDir[1] * ek.dir[0];
        float T = rr * sc * latVel * 0.2f + lat + (navLat + navLat);   // 0x895074
        float u = 1.0f * rr + width;   // (x 0.8 in MW's race mode 2, 0x8B5A4C)
        bool rightRoom = u < ek.latB - rLat - w;
        bool leftRoom = u < rLat - w - ek.latA;
        bool side = T < rLat;
        if (leftRoom != rightRoom) side = leftRoom;
        float narrow = w + u;
        for (int j = k; j < n; ++j) {
            bool done = NarrowEdge(e[j], r, narrow, side, flags, navType);
            if (done && i < 32) cutMask |= 1u << i;
            if (!done && j == k) break;
            // (MW 0x7765A9 tests the other car's height here, not z: (q - pos) x dir with q.y; ported as is)
            float test = (q[0] - e[j].pos[0]) * e[j].dir[0] + (q[1] - e[j].pos[1]) * e[j].dir[1] + (sum + sum);
            if (test < 0.0f) break;
        }
    }
    Recentre(e, n);
}

// 0x776600: from the path buffer and the vehicle (position p, velocity v, MW frame): the entry the vehicle is at
// (+0x04, interpolated into +0x0C), how far it is outside the span (+0x4C), and the farthest buffered road visible
// from it within the span edges: the occluding edge point (+0x158), which side occludes (+0x58 / +0x5C) and the
// corner-cut target (+0x164) beside it.
void Nav::Update(bool avoid, const float* p, const float* v) {
    cutMask = 0;   // (P14 diagnostic: nothing narrowed unless AvoidCars runs below)
    if (!hasBuffer) return;
    sideL = sideR = 0;
    f60 = false;
    f64 = 0;
    if (!buf || buf->count <= 0) return;
    const int count = buf->count;
    const float px = p[0] + v[0] * 0.0f, h = p[1], pz = p[2] + v[2] * 0.0f;   // (look-ahead time 0, 0x890968)
    float limit, room;
    if (navType == 1) { limit = 4.0f; room = 1.5f; }
    else { limit = 8.0f; room = 1.0f; }
    // (A) the first entry not yet passed
    float tol = 2.0f;   // 0x890D3C
    float along = 0.0f;
    int k = bufIndex;
    for (; k < count; ++k) {
        NavPoint& e = buf->At(k);
        float a = (px - e.pos[0]) * e.dir[0] + (pz - e.pos[2]) * e.dir[1];
        if (a >= 0.0f) {
            bufIndex = k;
            float lat = (px - e.pos[0]) * e.dir[1] - (pz - e.pos[2]) * e.dir[0];
            float out = std::max(e.latA - lat, lat - e.latB);
            float r = out + room;
            if (r < 0.0f) r = 0.0f;
            tol = r + r + tol;
            along = a;
            if (limit < tol) tol = limit;
        }
        if (a < -tol) break;
    }
    // (B) the vehicle's interpolated entry
    NavPoint& e0 = buf->At(bufIndex);
    if (bufIndex + 1 < count) {
        NavPoint& e1 = buf->At(bufIndex + 1);
        float f = fabsf((px - e1.pos[0]) * e0.dir[0] + (pz - e1.pos[2]) * e0.dir[1]) + along;
        if (f <= 0.001f) f = 1.0f;   // 0x890D60
        else f = 1.0f - along / f;
        float g = 1.0f - f;
        cur.a[0] = g * e1.a[0] + f * e0.a[0];
        cur.a[1] = f * e0.a[1] + g * e1.a[1];
        cur.b[0] = f * e0.b[0] + g * e1.b[0];
        cur.b[1] = g * e1.b[1] + f * e0.b[1];
        cur.dir[0] = g * e1.dir[0] + f * e0.dir[0];
        cur.dir[1] = g * e1.dir[1] + f * e0.dir[1];
        Norm2(cur.dir, cur.dir);   // 0x762300
        cur.pos[0] = g * e1.pos[0] + f * e0.pos[0];
        cur.pos[1] = f * e0.pos[1] + g * e1.pos[1];
        cur.pos[2] = g * e1.pos[2] + f * e0.pos[2];
        cur.latA = (e1.latA - e0.latA) * f + e0.latA;
        cur.latB = (e1.latB - e0.latB) * f + e0.latB;
        int s1 = e1.segDir & 0x7FFF, s0 = e0.segDir & 0x7FFF;
        if (s0 == s1) {
            cur.segDir = e0.segDir;
            float tt = ((e1.t / 65535.0f) - (e0.t / 65535.0f)) * f + e0.t / 65535.0f;
            cur.t = WORD(lrintf(std::min(std::max(tt, 0.0f), 1.0f) * 65535.0f));
        } else {
            float l1 = SegLength(g_segs[s1]), l0 = SegLength(g_segs[s0]);
            float x = ((e0.t / 65535.0f) - 1.0f) * l0;
            x = ((e1.t / 65535.0f) * l1 - x) * f + x;
            if (x >= 0.0f) {
                cur.segDir = e1.segDir;
                cur.t = WORD(lrintf(std::min(std::max(x / l1, 0.0f), 1.0f) * 65535.0f));
            } else {
                cur.segDir = e0.segDir;
                cur.t = WORD(lrintf(std::min(std::max((x + l0) / l0, 0.0f), 1.0f) * 65535.0f));
            }
        }
    } else {
        cur.dir[0] = e0.dir[0];
        cur.dir[1] = e0.dir[1];
        cur.latA = e0.latA;
        cur.latB = e0.latB;
        cur.segDir = e0.segDir;
        cur.a[0] = along * e0.dir[0] + e0.a[0];
        cur.a[1] = along * e0.dir[1] + e0.a[1];
        cur.b[0] = along * e0.dir[0] + e0.b[0];
        cur.b[1] = along * e0.dir[1] + e0.b[1];
        cur.pos[0] = along * e0.dir[0] + e0.pos[0];
        cur.pos[2] = along * e0.dir[1] + e0.pos[2];
        cur.pos[1] = e0.pos[1];
    }
    // (C) how far the vehicle is outside the span, plus its half width
    float latV = (px - cur.pos[0]) * cur.dir[1] - (pz - cur.pos[2]) * cur.dir[0];
    float out = std::max(cur.latA - latV, latV - cur.latB);
    margin = out + width;
    if (k >= count) return;
    // (D) entries from the first one well ahead of the vehicle (where (A) stopped) on, plus the nav itself; with `avoid`
    // their edges are narrowed around the cars the vehicle will meet (0x775BE0)
    std::vector<NavPoint> L;
    for (int i = k; i < count; ++i) L.push_back(buf->At(i));
    if (avoid) AvoidCars(L.data(), int(L.size()), latV, v[0] * cur.dir[1] - v[2] * cur.dir[0]);
    bbMin[0] = bbMin[1] = 3.4028235e38f;
    bbMax[0] = bbMax[1] = -3.4028235e38f;
    const int n = int(L.size());
    float lx = 0, lz = 0, rx = 0, rz = 0;   // rays to the left / right edge points
    int lastVisible = 0, occl = 0, leftIdx = 0, rightIdx = 0;
    const float* occRay = nullptr;
    bool fromLeft = false;
    for (int i = 0; i <= n; ++i) {
        float ax = 0, az = 0, bx = 0, bz = 0;
        if (i < n) {
            ax = L[i].a[0] - px; az = L[i].a[1] - pz;
            bx = L[i].b[0] - px; bz = L[i].b[1] - pz;
            bbMin[0] = std::min(bbMin[0], L[i].a[0]); bbMin[1] = std::min(bbMin[1], L[i].a[1]);
            bbMax[0] = std::max(bbMax[0], L[i].a[0]); bbMax[1] = std::max(bbMax[1], L[i].a[1]);
            bbMin[0] = std::min(bbMin[0], L[i].b[0]); bbMin[1] = std::min(bbMin[1], L[i].b[1]);
            bbMax[0] = std::max(bbMax[0], L[i].b[0]); bbMax[1] = std::max(bbMax[1], L[i].b[1]);
        }
        int vis = lastVisible;
        if (i != 0) {
            const float* tgt = i == n ? pos : L[i].pos;
            float X = tgt[0] - px, Z = tgt[2] - pz;
            if (i != n) {
                if (az * lx - lz * ax < 0.0f) { leftIdx = i; lx = ax; lz = az; }
                if (bz * rx - rz * bx > 0.0f) { rx = bx; rz = bz; rightIdx = i; }
            }
            if (lz * X - Z * lx >= 0.0f) {
                vis = i;
                if (rz * X - Z * rx > 0.0f) {
                    occRay = &rx;
                    fromLeft = false;
                    occl = rightIdx;
                    vis = lastVisible;
                }
            } else {
                occRay = &lx;
                fromLeft = true;
                occl = leftIdx;
            }
        } else {
            lx = ax; lz = az; rx = bx; rz = bz;
        }
        lastVisible = vis;
        if (rz * lx - lz * rx > 0.0f) break;
    }
    if (lastVisible < n && occRay) {
        const float ox = occRay == &rx ? rx : lx, oz = occRay == &rx ? rz : lz;
        const NavPoint& oe = L[occl];
        apex[0] = ox + px;
        apex[1] = (oe.pos[1] - h) + h;
        apex[2] = oz + pz;
        WORD fl = WORD(*reinterpret_cast<const DWORD*>(&oe.pad[0]));
        int sL = 0, sR = 0;
        if (!(fl & 1)) sL = fromLeft ? -1 : 1;
        else sR = fromLeft ? -1 : 1;
        sideL = sL;
        sideR = sR;
        f60 = sR != 0 && (fl & 2);
        if (!hasBuffer || (sL == 0 && sR == 0)) {
            Copy3(aim, pos);
        } else {
            float wspan = fabsf(oe.latB - oe.latA);
            float d1[2] = {apex[0] - px, apex[2] - pz}, u1[2];
            Norm2(d1, u1);
            float d2[2] = {apex[0] - pos[0], apex[2] - pos[2]}, u2[2];
            Norm2(d2, u2);
            float dist1 = sqrtf(d1[1] * d1[1] + d1[0] * d1[0]);
            float bis[2] = {u1[0] + u2[0], u1[1] + u2[1]};
            Norm2(bis, bis);
            float q[2] = {u2[0] * dist1 + apex[0], apex[2] + u2[1] * dist1};
            float proj = (q[0] - apex[0]) * bis[0] + (q[1] - apex[2]) * bis[1];
            float len = proj < wspan ? proj : wspan;
            if (sideR != 0) {
                float fv = u1[1] * v[2] + u1[0] * v[0];
                float r = Ramp01(fv - f64, 0.0f, fv + fv);
                r = (r + r) * len;
                len = wspan <= r ? wspan : r;
            }
            aim[1] = apex[1];
            aim[0] = bis[0] * len + apex[0];
            aim[2] = bis[1] * len + apex[2];
        }
    }
    if (sideR == 0) {
        f64 = 0;
        f60 = false;
    }
}

// 0x778910: the curvature ahead: the distance-weighted mean of the buffer's (+-0.01/m clamped, U2: kCurvatureClamp) curvatures from the
// vehicle on, or the corner-cut turn to +0x164 if larger
float Nav::Curvature(const float* carPos, const float* carVel) {
    if (!buf) return 0.0f;
    float corner = 0.0f;
    if (buf->count > 2 && hasBuffer && (sideL != 0 || sideR != 0) && !(hasBuffer && sideR != 0 && f60)) {
        float d[3] = {aim[0] - carPos[0], 0.0f, aim[2] - carPos[2]};
        float dist = Normalize3(d);
        // 0x775A00: the buffer entry at the occluding point (0x76EED0)
        int idx = -1;
        {
            float bestD = -1.0f, prevAlong = 0.0f;
            for (int i = 0; i < buf->count; ++i) {
                NavPoint& e = buf->At(i);
                float ex = apex[0] - e.pos[0], ez = apex[2] - e.pos[2];
                float a = ex * e.dir[0] + ez * e.dir[1];
                float d2 = ez * ez + ex * ex;
                if (i == 0) {
                    if (a < 0.0f) { idx = 0; bestD = d2; }
                } else if (!(0.0f <= a * prevAlong) && !(idx >= 0 && bestD <= d2)) {
                    idx = i;
                    bestD = d2;
                }
                prevAlong = a;
            }
        }
        if (1.0f < dist && idx >= 0) {
            NavPoint& e = buf->At(idx);
            float w = std::max(dist, fabsf(e.latB - e.latA));
            float c[3] = {pos[0] - apex[0], 0.0f, pos[2] - apex[2]};
            Normalize3(c);
            float s = std::min(std::max(d[2] * c[0] - c[2] * d[0], -1.0f), 1.0f);
            float ang = fabsf(asinf(s) * 1.0f);
            if (d[0] * c[0] + c[2] * d[2] < 0.0f) ang = 3.1415927f - ang;   // 0x8B5A10
            w = std::max(w, 1.0f);
            float a2 = std::min(ang, 1.5707964f);
            corner = sinf(a2 * 1.0f) * ang;
            if (sideR != 0) {
                float fv = d[0] * carVel[0] + d[1] * carVel[1] + d[2] * carVel[2];
                float r = Ramp01(fv - f64, 0.0f, fv);
                corner = r * r * corner;
            }
            corner = std::min(std::max(corner, 0.0f), 3.1415927f) / w;   // [0x9B3A18] = pi
        }
    }
    float sum = 0.0f, total = 0.0f, prev = 0.0f;
    for (int i = bufIndex; i < buf->count; ++i) {
        NavPoint& e = buf->At(i);
        float c = std::min(std::max(e.curv, -kCurvatureClamp), kCurvatureClamp);   // 0x8B5C94 / 0x890DC4 (B3)
        if (bufIndex < i) {
            sum += (c + prev) * 0.5f * e.dist;
            total += e.dist;
        }
        prev = c;
    }
    float mean = total > 0.0f ? fabsf(sum / total) : 0.0f;
    return mean <= corner ? corner : mean;
}

bool Nav::InBuffer(int s, bool all) const {   // 0x7700B0
    if (!buf) return false;
    for (int i = all ? 0 : bufIndex; i < buf->count; ++i)
        if ((buf->At(i).segDir & 0x7FFF) == s) return true;
    return false;
}

bool Nav::InPath(int s) const {   // 0x766640
    if (navType != 3) return false;
    for (int i = 0; i < pathCount; ++i)
        if (path[i] == s) return true;
    return false;
}

void Nav::ClearPath() {   // 0x770060: the search goes, a path nav falls back to type 2
    CancelPath(*this);
    if (navType == 3) navType = 2;
}

void Nav::ResetDriveTo(const float* p, const float* d, int laneMode) {   // 0x422610
    PlaceAt(p, d, laneMode == 0, 1.0f);
    ClearPath();
    if (laneMode == 2 && valid) SetLaneOffset(PickLane(laneOff, seg, dir), 0.0f);   // 0x77BA80
}

void KeepNavAhead(Nav& nav, const float* pos, const float* dir, const float* vel, float L) {   // 0x42F140
    bool reset = false;
    if (nav.navType != 0) {
        float d = Dist3(nav.pos, pos);   // 0x4100A0
        if (d < L) {
            if (!nav.atEnd) nav.Advance(L - d, dir, L);
        } else if (70.0f < d) {   // 0x8906CC
            reset = true;
        }
        nav.Update(nav.mode != 1, pos, vel);
        if (!reset) {
            const float m = nav.margin;
            if (m <= 2.0f) return;   // 0x890D3C
            Nav fresh;
            fresh.navType = 2;
            fresh.mode = nav.mode;
            fresh.laneSel = nav.laneSel;
            fresh.width = nav.width;
            fresh.skipConnectors = nav.skipConnectors;
            fresh.EnableBuffer(nav.hasBuffer);
            fresh.PlaceAt(pos, dir, false, 1.0f);
            bool better = false;
            if (fresh.valid && !(g_segs[fresh.seg].flags & kSegConnector) && !nav.InBuffer(fresh.seg, false) &&
                !nav.InPath(fresh.seg)) {
                fresh.Update(false, pos, vel);
                better = fresh.margin < m;
            }
            if (!better) return;
        }
    }
    nav.ResetDriveTo(pos, dir, 2);
    nav.navType = 2;
    nav.Advance(L, dir, 0.0f);
    nav.Update(true, pos, vel);
}

// B126, U2 adaptation: a police car whose way to its aim a permanent wall blocks gets MW's own cure for AI racers (the end
// of 0x42F140, unchanged): over 2 m outside its road span, a fresh nav at the car on a road (not a connector) that is
// neither in the trail nor on the path, and that fits the car better, puts the drive-to nav back on the car's road. MW's
// police action (0x428720) has no such check: 0x414960 runs the nav on past the car when the road bends back towards it,
// onto the road beyond the median, and the car then steers at the wall between the two.
bool RejoinRoad(Nav& nav, const float* pos, const float* dir, const float* vel, float L, const float* wantDir) {
    const float m = nav.margin;
    if (!(g_b126 & 2) || !nav.valid || m <= 2.0f) return false;   // 0x890D3C
    float a[3], b[3];
    ToU2(pos, a);
    ToU2(nav.hasBuffer && (nav.sideL || nav.sideR) ? nav.aim : nav.pos, b);
    b[2] = a[2];
    if (WallAlong(a, b) > 1.0f) return false;
    Nav fresh;
    fresh.navType = 2;
    fresh.mode = nav.mode;
    fresh.laneSel = nav.laneSel;
    fresh.width = nav.width;
    fresh.skipConnectors = nav.skipConnectors;
    fresh.EnableBuffer(nav.hasBuffer);
    fresh.PlaceAt(pos, dir, false, 1.0f);
    if (!fresh.valid) return false;
    if ((g_segs[fresh.seg].flags & kSegConnector) || nav.InBuffer(fresh.seg, false) || nav.InPath(fresh.seg)) return false;
    fresh.Update(false, pos, vel);
    if (!(fresh.margin < m)) return false;
    nav.ResetDriveTo(pos, dir, 2);
    nav.navType = 2;
    nav.Advance(L, wantDir, 0.0f);
    nav.Update(true, pos, vel);
    return true;
}

float RaceNavPoint(Nav& nav, const float* carPos, const float* carVel, float L, const float* wantDir) {
    if (nav.atEnd) return 0.0f;
    float d[3] = {nav.pos[0] - carPos[0], nav.pos[1] - carPos[1], nav.pos[2] - carPos[2]};
    float dist = Len3(d);
    float f[3] = {nav.fwd[0], nav.fwd[1], nav.fwd[2]};
    Normalize3(f);
    float a = f[2] * f[2] + f[0] * f[0];
    float b = f[0] * d[0] + f[2] * d[2];
    b = b + b;
    float disc = b * b - ((d[0] * d[0] + d[2] * d[2]) - L * L) * a * 4.0f;   // 0x890E98
    if (0.0f <= disc && 1e-5f < a + a) {   // 0x8910CC
        float s = (sqrtf(disc) - b) / (a + a);
        if (0.0f < s) {
            nav.leash = (g_b126 & 4) ? carPos : nullptr;   // B126
            nav.Advance(s, wantDir, L);
            nav.leash = nullptr;
        }
    }
    nav.Update(true, carPos, carVel);
    return dist;
}

// ---- the road matcher (0x441C80 with the walk 0x422D50 and its scoring 0x415F60) and 0x442420 ----------------------

namespace {

RoadState StateOf(const Nav& n) { return {n.seg, int(n.dir), n.t, n.laneOff}; }

// 0x408B00 / 0x408BC0: a nav (mode 0, lane mask 3, type 2) at a stored place. Without `toward` it takes the stored
// lateral offset; with it the offset comes from that point (0x777770) snapped to the nearest lane (0x7749A0).
void SetFromState(Nav& n, const RoadState& st, const float* toward) {
    float t = st.t, d[3];
    SegDir(g_segs[st.seg], d);   // 0x76DDA0
    if (st.dir == 0) { t = 1.0f - t; d[0] = -d[0]; d[1] = -d[1]; d[2] = -d[2]; }
    n.mode = 0;
    n.laneSel = 3;
    n.navType = 2;
    if (toward) {
        n.SetOnSegment(st.seg, t, toward, d, false);
        n.SetLaneOffset(n.PickLane(n.laneOff, n.seg, n.dir), 0.0f);
    } else {
        n.SetOnSegment(st.seg, t, d, d, true);
        n.SetLaneOffset(st.lane, 0.0f);
    }
}

// 1 - (the horizontal unit vector from a to b) . dir (0x410220 leaves a zero vector zero)
float HeadingError(const float* a, const float* b, const float* dir) {
    float v[3] = {b[0] - a[0], 0.0f, b[2] - a[2]};
    Normalize3(v);
    return 1.0f - (v[0] * dir[0] + v[1] * dir[1] + v[2] * dir[2]);
}

// 0x441C80's working object (its fields' offsets in comments)
struct Matcher {
    bool raceRoads = false;   // +0x00 only segments flagged 0x8000 (a racing vehicle on MW's race roads; U2 has none)
    float best = 3.4028235e38f;   // +0x04 (0x890CD8)
    RoadState start, nearSt, farSt;   // +0x08 / +0x18 / +0x28 the best match: the place now, ~1 s and ~2 s ahead
    float dir[3]{};           // +0x38 unit direction of travel
    float nearPt[3]{}, farPt[3]{};   // +0x44 / +0x50 the vehicle's straight-line positions then
    short lastSeg = -1, nextSeg = -1;   // +0x5C the last match's segment, +0x5E the road after its end (0x766680)
    float ratio = 0;          // +0x60 near / far
    RoadState walkNear;       // +0x64 the walk's place at the near distance
    RoadState cand;           // +0x74 the candidate being walked
    float candPos[3]{};       // +0x84
    float candCost = 0;       // +0x90
    int walks = 0, records = 0;   // +0x94 / +0x98

    // 0x415F60: a walk reached the far distance at `st`; score it against the straight-line prediction
    void Record(const RoadState& st, bool flag) {
        ++records;
        float c = candCost;
        if (flag) c += 5.0f;   // 0x890DA4
        if (!(c < best)) return;
        Nav nf;
        SetFromState(nf, st, farPt);
        c += HeadingError(candPos, nf.pos, dir) * 16.0f;   // 0x8910F8
        if (!(c < best)) return;
        float q[3];
        for (int i = 0; i < 3; ++i) {
            const float a = (nf.pos[i] - candPos[i]) * ratio + candPos[i];
            q[i] = (a - nearPt[i]) * ratio + nearPt[i];
        }
        Nav nn;
        SetFromState(nn, walkNear, q);
        const float t1 = HeadingError(candPos, nn.pos, dir) * 24.0f;   // 0x8910F4
        float f[3] = {nf.fwd[0], 0.0f, nf.fwd[2]};
        Normalize3(f);
        float total = (1.0f - (f[0] * dir[0] + f[1] * dir[1] + f[2] * dir[2])) * 2.0f + (t1 + c);
        if (nn.seg != lastSeg && nn.seg != nextSeg) total += 2.0f;   // 0x890D3C
        if (total < best) {
            best = total;
            start = cand;
            nearSt = StateOf(nn);
            farSt = StateOf(nf);
        }
    }

    // 0x422D50: follow the road from `st` (a junction: every way out but 0x1000 / 0x2000 segments, at most 32 walks and
    // 10 recorded ends); remember the place at nearD, record the place at farD
    void Walk(RoadState st, float nearD, float farD, bool flag) {
        ++walks;
        int si = st.seg, dir = st.dir;
        float t = st.t;
        for (;;) {
            const Segment& s = g_segs[si];
            const BYTE lo = BYTE(s.flags);
            if ((lo >> 6 & 1) && dir == 0) return;   // no entry this way
            const float len = SegLength(s);   // 0x8EB34C
            if (!flag) flag = ((~(lo >> 5) ^ (lo >> 1)) & 1) == 0;
            if (nearD > 0.0f) {
                const float u = nearD / len + t;
                if (u <= 1.0f) walkNear = {short(si), dir, u, 0.0f};
            }
            const float v = farD / len;
            if (v + t <= 1.0f) {
                Record({short(si), dir, t + v, 0.0f}, flag);
                return;
            }
            const float rem = (1.0f - t) * len;
            nearD -= rem;
            farD -= rem;
            const int node = s.node[dir];
            if (const Segment* nx = RoadSegmentAt(node, si)) {   // 0x766680: the road goes on
                dir = nx->node[0] == node ? 1 : 0;
                si = nx->index;
                t = 0.0f;
                continue;
            }
            if (records >= 10) return;
            const Node& n = g_nodes[node];
            for (int k = 0; walks < 32 && k < n.segCount; ++k) {
                const int s2 = n.segs[k];
                if (s2 == si) continue;
                const Segment& o = g_segs[s2];
                if (o.flags & 0x3000) continue;
                if (raceRoads && !(o.flags & 0x8000)) continue;
                Walk({short(s2), o.node[0] == node ? 1 : 0, 0.0f, 0.0f}, nearD, farD, flag);
                if (records >= 10) break;
            }
            return;
        }
    }

    // 0x441C80: every segment within 25 m (x / z box, 0x77AE20) with a nav put on it at its nearest point (0x77BEB0),
    // turned round on a no-entry way (0x40), on its nearest lane; cost = distance beyond 2 m + 3 x height beyond 2 m +
    // 2 x heading error; cheapest first, each walked ahead and scored. True when one was scored.
    bool Match(const float* p, const float* d, float nearD, float farD, short last, int lastDirc) {
        Copy3(dir, d);
        lastSeg = last;
        nextSeg = -1;
        ratio = nearD / farD;
        if (last >= 0 && last < short(g_segs.size()))
            if (const Segment* nx = RoadSegmentAt(g_segs[last].node[lastDirc], last)) nextSeg = nx->index;
        Normalize3(dir);
        for (int i = 0; i < 3; ++i) { nearPt[i] = nearD * dir[i] + p[i]; farPt[i] = farD * dir[i] + p[i]; }
        if (g_gridSegs != g_segs.size()) BuildGrid();
        std::vector<int> segs;   // (MW: an ordered set filled from WGrid; U2 adaptation: the 32 m grid, see BuildGrid)
        for (int cx = int(floorf((p[0] - 25.0f) / kGridCell)); cx <= int(floorf((p[0] + 25.0f) / kGridCell)); ++cx)
            for (int cz = int(floorf((p[2] - 25.0f) / kGridCell)); cz <= int(floorf((p[2] + 25.0f) / kGridCell)); ++cz) {
                auto it = g_grid.find(GridKey(cx, cz));
                if (it != g_grid.end()) segs.insert(segs.end(), it->second.begin(), it->second.end());
            }
        std::sort(segs.begin(), segs.end());
        segs.erase(std::unique(segs.begin(), segs.end()), segs.end());
        struct Cand { float cost; RoadState st; float pos[3]; };
        std::vector<Cand> cands;
        for (int si : segs) {
            const Segment& s = g_segs[si];
            if (raceRoads && !(s.flags & 0x8000)) continue;
            Nav n;
            n.mode = 0;
            n.laneSel = 3;
            n.navType = 2;
            float pt[3];   // 0x77BEB0: the nearest point (0x774150, curves refined by 0x77BCD0), lateral offset kept
            float t = ClosestOnLine(NodeOf(s, 0).pos, NodeOf(s, 1).pos, p, pt, true);
            if (s.flags & kSegCurved) {
                SegPoint(s, t, pt);
                RefineOnCurve(p, pt, &t, 1.0f, s);
                RefineOnCurve(p, pt, &t, 0.25f, s);
            }
            n.SetOnSegment(si, t, p, dir, false);
            if ((g_segs[n.seg].flags >> 6 & 1) && n.dir == 0) n.Flip();
            const float lane = n.PickLane(n.laneOff, n.seg, n.dir);
            if (lane != n.laneOff) n.SetLaneOffset(lane, 0.0f);
            const float dh = std::max(0.0f, hypotf(p[2] - n.pos[2], p[0] - n.pos[0]) - 2.0f);   // 0x890D3C
            const float dv = std::max(0.0f, fabsf(p[1] - n.pos[1]) - 2.0f);
            float f[3] = {n.fwd[0], 0.0f, n.fwd[2]};
            Normalize3(f);
            const float he = 1.0f - (f[0] * dir[0] + f[1] * dir[1] + f[2] * dir[2]);
            Cand c{he + he + (dv * 3.0f + dh), StateOf(n), {n.pos[0], n.pos[1], n.pos[2]}};   // 0x890604
            cands.push_back(c);
        }
        if (cands.empty()) return false;
        std::sort(cands.begin(), cands.end(), [](const Cand& a, const Cand& b) { return a.cost < b.cost; });   // 0x434EE0
        walks = records = 0;
        best = 3.4028235e38f;
        for (const Cand& c : cands) {
            if (walks > 31) break;
            candCost = c.cost;
            if (best <= candCost) break;
            cand = c.st;
            Copy3(candPos, c.pos);
            Walk(cand, nearD, farD, false);
            if (records >= 10) break;
        }
        return best < 3.4028235e38f;
    }
};

}  // namespace

void RoadTrack::Update(double now, const float* P, const float* vel, const float* facing) {
    float dp[3] = {P[0] - nav.pos[0], P[1] - nav.pos[1], P[2] - nav.pos[2]};
    const bool close = Len3(dp) < 20.0f && nav.valid && ahead.valid;   // 0x890560
    if (close && now - tStep < 0.02) return;                            // 0x892B64
    float v[3];
    Copy3(v, vel);
    float speed = Len3(v);
    if (!close || now - tMatch >= 0.33) {   // 0x890694
        tMatch = now;
        if (speed < 1.0f) {   // slower than 1 m/s: the vehicle's facing (vt+0x98)
            Copy3(v, facing);
            speed = Len3(v);
            if (speed <= 0.0f) return;
        }
        const float inv = 1.0f / speed;
        const float d[3] = {v[0] * inv, v[1] * inv, v[2] * inv};
        const float nearD = std::max(inv + inv, 1.0f) * speed;    // 1 s ahead, at least 2 m
        const float farD = std::max(inv * 90.0f, 2.0f) * speed;   // 2 s ahead, at least 90 m (0x892FA8)
        Matcher m;   // (+0x00: a racing vehicle on race roads only; the suspect in a free-roam pursuit isn't one)
        if (!m.Match(P, d, nearD, farD, lastSeg, lastDir)) { ++misses; return; }
        // (+0x51..0x53 / +0x479..0x47B: road-type filters, 0 here and unused by this port)
        SetFromState(nav, m.start, nullptr);
        SetFromState(ahead, m.nearSt, nullptr);
        lastSeg = ahead.seg;
        lastDir = ahead.dir;
        Nav farNav;
        SetFromState(farNav, m.farSt, nullptr);
        Copy3(farPos, farNav.pos);
        Norm3(farNav.fwd, farDir);
        ++matches;
        return;
    }
    tStep = now;
    // the vehicle's movement since: along its road (nav advanced) and across it (lane picked)
    float f[3];
    Norm3(nav.fwd, f);
    float s[3] = {f[2], 0.0f, -f[0]};
    Normalize3(s);
    const float along = f[0] * dp[0] + f[1] * dp[1] + f[2] * dp[2];
    if (along > 0.05f) {   // 0x890EA8
        const float lat = s[0] * dp[0] + s[1] * dp[1] + s[2] * dp[2];
        nav.SetLaneOffset(nav.PickLane(lat + nav.laneOff, nav.seg, nav.dir), 0.0f);
        nav.Advance(along, nav.fwd, 0.0f);
    }
    // the ahead nav kept `speed` metres (1 s) on from it, towards the far point, drifting sideways with the vehicle
    const float x = speed - Dist3(ahead.pos, nav.pos);
    if (x > 0.05f) {
        float u[3] = {farPos[0] - ahead.pos[0], farPos[1] - ahead.pos[1], farPos[2] - ahead.pos[2]};
        Normalize3(u);
        float g[3];
        Norm3(ahead.fwd, g);
        const float w[3] = {g[2], 0.0f, -g[0]};
        const float lat = (w[0] * vel[0] + w[1] * vel[1] + w[2] * vel[2]) / speed * x;
        ahead.SetLaneOffset(ahead.PickLane(ahead.laneOff + lat, ahead.seg, ahead.dir), 0.0f);
        ahead.Advance((u[0] * g[0] + u[1] * g[1] + u[2] * g[2]) * x, u, 0.0f);
    }
}

// MW 0x42B130 (HERD formation vt+4): a nav on the road at the suspect (0x7862D0, centred, along its velocity); the suspect's lateral
// offset from it, minus the outermost driving lane (type 1) on its side of travel (profile of the nav's node 0x765410, side from the
// velocity against the segment direction 0x76DDA0, count 0x4042A0, offset 0x410670), + 2, clamped to 1..3 (0x890D3C, 0x89096C,
// 0x890604); every slot's side offset is minus that.
bool HerdSideOffset(const float* pos, const float* vel, float* out) {
    Nav n;
    n.navType = 2;
    n.mode = 0;
    if (!n.PlaceAt(pos, vel, true, 0.0f)) return false;
    float d[3];
    Norm3(n.fwd, d);
    const float lateral = (pos[0] - n.pos[0]) * d[2] + (pos[1] - n.pos[1]) * d[1] - (pos[2] - n.pos[2]) * d[0];
    const Segment& s = g_segs[n.seg];
    const Profile& pf = EndProfile(s, n.dir);
    float sd[3];
    SegDir(s, sd);
    const bool rev = vel[0] * sd[0] + vel[1] * sd[1] + vel[2] * sd[2] < 0.0f;
    const int count = rev ? pf.first : pf.count - pf.first;
    float outer = 0.0f;
    for (int i = 0; i < count; ++i) {
        const int idx = rev ? pf.count - i - 1 : i;
        if ((pf.lanes[idx] & 0xF) == 1) outer = std::max(outer, LaneOffset(pf.lanes[idx]));
    }
    *out = -std::min(3.0f, std::max(1.0f, lateral - outer + 2.0f));
    return true;
}
}  // namespace wroad
