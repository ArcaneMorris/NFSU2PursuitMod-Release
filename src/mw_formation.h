// Most Wanted's pursuit formations (speed.exe), ported for the mod.
//
// AIPursuit picks a formation type (+0x100 in its update 0x443BA0) and builds it (factory 0x440330): a list of
// 32-byte slot records added by 0x4393F0 {A: offset from the suspect, B: second offset for the formation's goal,
// group, goal}, plus the formation's slot count (+4), cops needed in position (+8) and whether it has a goal phase
// (+0xC). Every formation update (0x443300) the cops that see the suspect nearby are placed on slots: records chosen
// by 0x4404F0, cops matched to them by 0x4407E0 (offset A -> IPursuitAI vt+0x40, the offset AIActionPursuitOffRoad
// steers to); the remaining cops get the default spread of 0x4414E0 through the same matching. Offsets are in the
// suspect's frame: x = side (+ right), z = along (+ ahead), metres.
#pragma once
#include <math.h>

namespace mwai {

enum FormationGoal { GOAL_NONE = 0, GOAL_PIT = 1, GOAL_RAM = 2, GOAL_COLLAPSE = 3 };   // "AIGoalPit" / "AIGoalRam" /
// AIGoalPullOver (collapse ring; [0x90D6F0], initialised 0x8847A0) / DAT_0091DDBC. All three goals run the same actions (ctors 0x43B9B0 /
// 0x43BAB0 / 0x43BC10: AIActionRam, AIActionPursuitOffRoad, AIActionRace, ...; vtables differ only in the dtor).

struct FormationSlot { float ax, az, bx, bz; int group; int goal; };
struct FormationDef { int count = 0, required = 1; bool goalPhase = false; int n = 0; FormationSlot s[6]; };

// MW formation types (CopFormationRecord): 1 PIT, 2 BOX_IN, 3 ROLLING_BLOCK, 4 FOLLOW, 5 (heli: FOLLOW's layout),
// 6 HERD, 7 STAGGER. boxTight = pursuitlevels attribute 0x67A15750 (BoxinTightness), rollTight = RollingBlockTightness
// (both 0.5 when the suspect has no attributes).
inline FormationDef MakeFormation(int type, float boxTight, float rollTight) {
    FormationDef f;
    auto add = [&f](float ax, float az, float bx, float bz, int group, int goal) {
        if (f.n < 6) f.s[f.n++] = {ax, az, bx, bz, group, goal};
    };
    switch (type) {
        case 1:   // PIT, 0x43FE90
            add(4.0f, -2.7f, -10.0f, -2.7f, 1, GOAL_PIT);
            add(-4.0f, -2.7f, 10.0f, -2.7f, 1, GOAL_PIT);
            f.count = 1; f.goalPhase = true;
            break;
        case 2: {   // BOX_IN, 0x43F1A0 (B: 0.7 - 0.5 t (0x89107C), 2 - 5 t)
            float b3 = 2.0f - boxTight * 5.0f, b1 = 0.7f - boxTight * 0.5f;
            add(0.0f, 14.0f, 0.0f, b3, 1, GOAL_RAM);
            add(-3.5f, 0.0f, b3, 0.0f, 2, GOAL_RAM);
            add(3.5f, 0.0f, b3, 0.0f, 2, GOAL_RAM);
            add(0.0f, -7.5f, 0.0f, b1, 4, GOAL_RAM);
            f.count = 4; f.required = 2; f.goalPhase = true;
            break;
        }
        case 3: {   // ROLLING_BLOCK, 0x43F520 (A table 0x890E58..0x890E98: 5 records, groups 0x892F20; B = (A.x (1 - 0.8 t), 2 - 5 t))
            static const float a[5][2] = {{0.0f, 14.0f}, {-2.5f, 14.0f}, {2.5f, 14.0f}, {-5.0f, 14.0f}, {5.0f, 14.0f}};
            static const int g[5] = {1, 2, 2, 3, 3};
            float k = 1.0f - rollTight * 0.8f, bz = 2.0f - rollTight * 5.0f;
            for (int i = 0; i < 5; ++i) add(a[i][0], a[i][1], a[i][0] * k, bz, g[i], GOAL_RAM);
            f.count = 4; f.required = 2; f.goalPhase = true;
            break;
        }
        case 4: case 5:   // FOLLOW, 0x43F770
            add(0.0f, -13.0f, 0, 0, 1, GOAL_NONE);
            add(3.5f, -13.0f, 0, 0, 2, GOAL_NONE);
            add(-3.5f, -13.0f, 0, 0, 2, GOAL_NONE);
            add(0.0f, -17.0f, 0, 0, 3, GOAL_NONE);
            add(3.5f, -17.0f, 0, 0, 4, GOAL_NONE);
            add(-3.5f, -17.0f, 0, 0, 4, GOAL_NONE);
            f.count = 6;
            break;
        case 6:   // HERD, 0x440050
            add(-3.0f, 0.0f, 0, 0, 1, GOAL_NONE);
            add(-3.0f, 5.0f, 0, 0, 2, GOAL_NONE);
            add(-3.0f, -5.0f, 0, 0, 3, GOAL_NONE);
            f.count = 3;
            break;
        case 7:   // STAGGER, 0x43FB00
            add(0.0f, -13.0f, 0, 0, 1, GOAL_NONE);
            add(0.0f, 13.0f, 0, 0, 1, GOAL_NONE);
            add(3.5f, -13.0f, 0, 0, 2, GOAL_NONE);
            add(-3.5f, 13.0f, 0, 0, 2, GOAL_NONE);
            add(-3.5f, -13.0f, 0, 0, 3, GOAL_NONE);
            add(3.5f, 13.0f, 0, 0, 3, GOAL_NONE);
            f.count = 6;
            break;
        default: break;
    }
    return f;
}

struct LocalPos { float x, y, z; };   // a cop relative to the suspect, suspect's frame (y = height)

// 0x4404F0: records for `np` cops, at most the formation's count. Each pass takes the first unused record, then any later
// one whose group is no higher than the pick's and whose summed distance to all the cops is no larger.
inline int SelectSlots(const FormationDef& f, const LocalPos* p, int np, int* out) {
    bool used[6] = {};
    int n = 0;
    while (n < np && n < f.count) {
        int best = -1, bestGroup = 0;
        float bestSum = 0;
        for (int r = 0; r < f.n; ++r) {
            if (used[r] || !(best < 0 || f.s[r].group <= bestGroup)) continue;
            float sum = 0;
            for (int i = 0; i < np; ++i) {
                float dx = f.s[r].ax - p[i].x, dy = 0.0f - p[i].y, dz = f.s[r].az - p[i].z;
                sum += sqrtf(dx * dx + dy * dy + dz * dz);
            }
            if (best < 0 || sum <= bestSum) { bestSum = sum; bestGroup = f.s[r].group; best = r; }
        }
        if (best < 0) break;
        used[best] = true;
        out[n++] = best;
    }
    return n;
}

// 0x4407E0: matches cops to slots. Distances use the along axis at a quarter (0x8910F0). Each round: the cop whose
// farthest free slot is farthest picks that slot's turn; the slot goes to the free cop nearest to it (below 100000,
// 0x892FA4); the slot is then struck off and the cops' farthest distances recomputed. One round per slot.
// slotOf[i] = index into `sx/sz` or -1.
inline void MatchSlots(const LocalPos* p, int np, const float* sx, const float* sz, int ns, int* slotOf) {
    float d[16][16], worst[16];
    for (int i = 0; i < np; ++i) {
        slotOf[i] = -1;
        worst[i] = 0.0f;
        for (int j = 0; j < ns; ++j) {
            float dx = p[i].x - sx[j], dz = p[i].z * 0.25f - sz[j] * 0.25f;
            d[i][j] = sqrtf(dx * dx + dz * dz);
            if (worst[i] < d[i][j]) worst[i] = d[i][j];
        }
    }
    for (int round = ns; round >= 1; --round) {
        int ci = -1;
        float w = 0.0f;
        for (int i = 0; i < np; ++i)
            if (worst[i] != -1.0f && w < worst[i]) { ci = i; w = worst[i]; }
        if (ci < 0) continue;
        for (int j = 0; j < ns; ++j) {
            if (d[ci][j] == -1.0f || d[ci][j] != w) continue;
            int bestCop = -1;
            float bd = 100000.0f;
            for (int k = 0; k < np; ++k)
                if (d[k][j] != -1.0f && worst[k] != -1.0f && d[k][j] < bd) { bestCop = k; bd = d[k][j]; }
            if (bestCop >= 0) {
                slotOf[bestCop] = j;
                worst[bestCop] = -1.0f;
                for (int i = 0; i < np; ++i) {
                    d[i][j] = -1.0f;
                    if (worst[i] >= 0.0f) {
                        float m = 0.0f;
                        for (int jj = 0; jj < ns; ++jj) if (m < d[i][jj]) m = d[i][jj];
                        worst[i] = m;
                    }
                }
            }
            break;
        }
    }
}

// 0x4414E0: the k-th default position for a cop outside the formation: side ((k/2 + 1) mod 3 - 1) x 3.5 m (0x8908E8),
// along (k/6 x 5 + 25) m (0x890DA4 / 0x890DC0), ahead for even k, behind for odd k.
inline void DefaultSpot(int k, float& side, float& along) {
    side = float((k / 2 + 1) % 3 - 1) * 3.5f;
    along = (float(k / 6) * 5.0f + 25.0f) * float(1 - 2 * (k % 2));
}

// Formation vtables (0x892F0C BOX_IN, 0x892F34 ROLLING_BLOCK, 0x892F48 FOLLOW, 0x892F5C STAGGER, 0x892F70 PIT,
// 0x892F90 HERD): vt+8 the in-position radius scale (0x438240: 1; PIT 0x440000: 0.5, 0x890634), vt+0xC the goal phase's
// length (0x438250: 2 s, 0x890D3C; BOX_IN / ROLLING_BLOCK 0x43F4D0 / 0x43F720: +0x24 = pursuitlevels BoxinDuration /
// RollingBlockDuration, 2 s without attributes) and vt+0x10 the time in position before it starts (0x438260: 4 s,
// 0x890E98; PIT 0x43FFF0: 1.2 s, 0x890E04).
inline float FormationRadiusScale(int type) { return type == 1 ? 0.5f : 1.0f; }
inline float FormationGoalTime(int type, float boxinDuration, float rollingBlockDuration) {
    return type == 2 ? boxinDuration : type == 3 ? rollingBlockDuration : 2.0f;
}
inline float FormationBuildTime(int type) { return type == 1 ? 1.2f : 4.0f; }

// Formation vt+4, run by 0x443300 before the placement: BOX_IN 0x42F630 and ROLLING_BLOCK 0x42F730 rescale their slot
// offsets A by k = (1 - t) + q t, q = IPursuit vt+0x5C (0x40AEA0: formation build time vt+0x10 - the goal build-up
// +0xF4, i.e. the build time left) / build time, t = (BoxinTightness + 1) x 0.2 (0x890864) for BOX_IN and
// RollingBlockTightness x 0.4 (0x891054) for ROLLING_BLOCK: the slots start at the table offsets and close in to k = 1 - t
// as the units settle. (HERD's vt+4, 0x42B130: wroad::HerdSideOffset. The rest: 0x438230, none.)
inline void UpdateFormationSlots(FormationDef& f, int type, float boxTight, float rollTight, float buildLeft) {
    if (type != 2 && type != 3) return;
    const float q = buildLeft / FormationBuildTime(type);
    const float t = type == 2 ? (boxTight + 1.0f) * 0.2f : rollTight * 0.4f;
    const float k = (1.0f - t) + q * t;
    if (type == 2) {
        static const float a[4][2] = {{0.0f, 14.0f}, {-3.5f, 0.0f}, {3.5f, 0.0f}, {0.0f, -7.5f}};   // 0x8918D0/CC, 0x8908E8, 0x8918C8
        for (int i = 0; i < 4 && i < f.n; ++i) { f.s[i].ax = a[i][0] * k; f.s[i].az = a[i][1] * k; }
    } else {
        static const float a[5] = {0.0f, -2.5f, 2.5f, -5.0f, 5.0f};   // 0x890968, 0x8918D4, 0x890D34, 0x890DB8, 0x890DA4; along 14 (0x8918D0)
        for (int i = 0; i < 5 && i < f.n; ++i) { f.s[i].ax = a[i] * k; f.s[i].az = 14.0f * k; }
    }
}

// 0x40AAA0: a pseudo-angle of (along, side) around the suspect's direction, monotonic in the true angle: side/along
// within +-45 deg ahead, 2 - along/side (0x890D3C) / -2 - along/side (0x890E94) to the sides, side/along +-4 (0x890E98)
// behind.
inline float PseudoAngle(float along, float side) {
    if (along > 0.0f) {
        if (side <= 0.0f) { if (along <= -side) return -2.0f - along / side; }
        else if (along <= side) return 2.0f - along / side;
        return side / along;
    }
    if (side <= 0.0f) {
        if (-side < -along) return side / along - 4.0f;
        return -2.0f - along / side;
    }
    if (side < -along) return side / along + 4.0f;
    return 2.0f - along / side;
}

}  // namespace mwai
