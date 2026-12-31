// MW's road network (WRoadNetwork) and road navigator (WRoadNav), ported from NFS Most Wanted's speed.exe and run on
// Underground 2's free-roam roads. MW loads its network from the resource 'RNgp' (TRACKS\L2RA.BUN; loader 0x789980):
// nodes (RNnd, 0x20 bytes, [0x9B38BC]), segments (RNsg, 0x16 bytes, [0x9B38C0]), lane profiles (RNpf, 0x40 bytes,
// [0x9B38B8]) and road records (RNrd, 8 bytes, [0x9B38C8]). U2 has no such network: Build() converts U2's route banks
// (TRACKS\ROUTESL4RA\RoutesFreeRoam.bin) into these tables, in MW's layout and MW's frame (see wroad.cpp).
#pragma once
#include <windows.h>
#include <vector>

namespace wroad {

// 0x778910's per-point curvature clamp: MW +-0.01 /m (0x890DC4 / 0x8B5C94, 100 m radius). (B3: widening it to 0.05
// made units brake hard and overshoot turns in live test 4; back to MW's value.)
constexpr float kCurvatureClamp = 0.01f;


#pragma pack(push, 1)
// RNnd (0x20): MW frame position (x, y = up, z), own index +0xC, profile +0xE (-1: the default profile 0x9B3830),
// segment count +0x10, segments +0x12.
struct Node {
    float pos[3];
    short index;
    short profile;
    BYTE segCount;
    BYTE pad;
    WORD segs[7];
};
// RNsg (0x16): nodes +0/+2, length +4 (x 1000/65535 m, [0x9B3A14]), road record +6 (-1 none), own index +8, flags
// +0xA, Bezier control lengths +0xC (node 1's) / +0xE (node 0's) (x 500/65535 m), control directions +0x10..0x12
// (node 1's) / +0x13..0x15 (node 0's) (s8 / 127). Curve = Bezier(p0, p0 + c0, p1 + c1, p1) (0x76E0D0).
struct Segment {
    WORD node[2];
    WORD length;
    short road;
    short index;
    WORD flags;
    WORD ctrlLen1, ctrlLen0;
    signed char ctrl1[3], ctrl0[3];
};
// RNpf (0x40): lane count +0, lanes of the first group +1, lanes +4: bits 0-3 type, 4-17 width, 18-31 offset
// (signed 14 bits x 100/8191 m, [0x9B3A68]).
struct Profile {
    BYTE count;
    BYTE first;
    BYTE pad[2];
    DWORD lanes[15];
};
#pragma pack(pop)
static_assert(sizeof(Node) == 0x20 && sizeof(Segment) == 0x16 && sizeof(Profile) == 0x40, "MW layouts");

// Segment flags (+0xA) used by the ported code.
enum : WORD {
    kSegConnector = 0x0001,  // intersection connector (0x766680, 0x774430)
    kSegCurved = 0x0100,     // Bezier (+0xB bit 0: 0x77B720, 0x7753E0)
    kSegFlip1 = 0x0200,      // lane groups reversed at node 1 (0x76E340: (flags >> 8 >> 1) & 1)
    kSegFlip0 = 0x0400,      // lane groups reversed at node 0 ((flags >> 8 >> 2) & 1)
};

constexpr float kLengthUnit = 1000.0f / 65535.0f;   // [0x9B3A14] (set 0x88D560)
constexpr float kCtrlUnit = 500.0f / 65535.0f;      // [0x9B3950] / [0x8EB344]
constexpr float kLaneUnit = 100.0f / 8191.0f;       // [0x9B3A68] (set 0x88D520)
constexpr float kDir = 1.0f / 127.0f;               // 0x890BF0 (0x8B5B30 = -1/127)

extern std::vector<Node> g_nodes;        // [0x9B38BC]
extern std::vector<Segment> g_segs;      // [0x9B38C0]
extern std::vector<Profile> g_profiles;  // [0x9B38B8]
extern const Profile kDefaultProfile;    // 0x9B3830

bool Build(const char* routesPath);
// B126, wwalls.cpp: U2's permanent walls (free-roam track stream), loaded before Build. WallAlong: the first wall on
// a -> b (U2 frame) as a fraction of the way, 2 when none (or no walls loaded).
bool LoadWalls(const char* streamPath);
float WallAlong(const float* a, const float* b);
extern int g_b126;   // hidden-test A/B (-b126 N): 1 spans end at walls, 2 RejoinRoad, 4 the nav doesn't outrun its trail; all on
bool Loaded();

// U2 world (x, y, z up) <-> MW's simulation frame (index 1 up), MW's own swizzle of its world: sim = (-y, z, x). A
// reflection, as in MW, so MW's lane code puts positive lane offsets on the right of travel.
inline void ToMW(const float* u, float* m) { m[0] = -u[1]; m[1] = u[2]; m[2] = u[0]; }
inline void ToU2(const float* m, float* u) { u[0] = m[2]; u[1] = -m[0]; u[2] = m[1]; }

inline const Node& NodeAt(int i) { return g_nodes[i]; }
inline const Segment& Seg(int i) { return g_segs[i]; }
inline float SegLength(const Segment& s) { return s.length * kLengthUnit; }   // 0x765710
const Profile& ProfileOf(const Node& n);
inline float LaneOffset(DWORD lane) { return float(int(lane) >> 18) * kLaneUnit; }
inline float LaneWidth(DWORD lane) { return float(int(lane << 14) >> 18) * kLaneUnit; }

// Segment position at t (0x77B720: Bezier when curved, else linear between the nodes) and unit tangent (0x77B810).
void SegPoint(const Segment& s, float t, float* out);
void SegTangent(const Segment& s, float t, float* out);

// ---- WRoadNav (wroadnav.cpp) ----------------------------------------------------------------------------------------
// MW's road navigator: a point that travels along the network segment by segment in a lane, with a trail of sampled
// road points (the path buffer) used to cut corners. Field comments give MW's WRoadNav offsets (0x2E8 bytes, ctor
// 0x77B9E0, reset 0x774260). Positions and directions are in MW's frame (ToMW / ToU2).

// One path buffer entry (0x40 bytes, pushed by 0x76EC70): the drivable span's two edge points at the nav position (x, z),
// the road direction (x, z), distance from the previous entry, curvature, the edges' lateral offsets from the
// position, the position, and the segment / t / direction it was taken on.
struct NavPoint {
    float a[2], b[2];   // +0x00 left / right span edge (x, z) (nav +0xA4 / +0xB0)
    float dir[2];       // +0x10 unit road direction (x, z)
    float dist;         // +0x18 distance from the previous entry
    float curv;         // +0x1C curvature (nav +0x94)
    float latA, latB;   // +0x20 / +0x24 lateral of a / b from pos along dir's perpendicular
    float pad[2];       // +0x28 (0, unused)
    float pos[3];       // +0x30 nav position (+0x98)
    WORD t;             // +0x3C t x 65535 (0x764C20)
    WORD segDir;        // +0x3E direction << 15 | segment
};
static_assert(sizeof(NavPoint) == 0x40, "MW nav buffer entry");

struct NavBuffer {      // 0x810 bytes (0x76E2D0): count, head, capacity 32, entries
    int count = 0, head = -1, cap = 32, pad = 0;
    NavPoint e[32];
    NavPoint& At(int i) {   // 0x7698A0: i-th oldest entry
        return count < cap ? e[i % count] : e[(head + 1 + i) % cap];
    }
};

// A vehicle as 0x775BE0 sees it through its interfaces (MW frame): position (rigid body vt+0x20 / matrix row 3),
// velocity (vt+8 / vt+0x24), matrix rows right / up / forward (vt+4; the nav's own: right vector vt+0x38), half extents
// width / height / length (vt+0x10 / vt+0x4C), speed (vt+0x2C).
struct NavCar {
    float pos[3], vel[3], right[3], up[3], fwd[3], dims[3];
    float speed;
};

struct Nav {
    // 0x77B9E0 / 0x774260 state
    int bufIndex = 0;            // +0x04 first buffer entry the vehicle hasn't passed
    NavBuffer* buf = nullptr;    // +0x08 path buffer (cops: 0x76E2D0(1))
    NavPoint cur{};              // +0x0C the vehicle's interpolated buffer entry (0x776600)
    float margin = 0;            // +0x4C room left beside the vehicle (0x776600)
    bool valid = false;          // +0x50
    bool f51 = false, f52 = false, f53 = false;   // +0x51..0x53 shortcut / road-type filters (traffic; 0 for cops)
    bool skipConnectors = false; // +0x54 (0x785A00: no connectors when set)
    bool hasBuffer = false;      // +0x55
    int sideL = 0, sideR = 0;    // +0x58 / +0x5C corner occlusion sides (0x776600)
    bool f60 = false;            // +0x60
    float f64 = 0;               // +0x64
    float bbMin[2]{}, bbMax[2]{};// +0x68 / +0x70 buffer bounds
    int navType = 0;             // +0x78 1 lane follow, 2 direction, 3 path
    int mode = 1;                // +0x7C driver class mode (0x43A9A0: cop 0, traffic 1, racer 2, human 4)
    int laneSel = 0;             // +0x80 lane type mask index (0x8B5AA0 / 0x8B5AC0)
    float width = 1.0f;          // +0x88 vehicle half width (0x76F3D0)
    char dir = 0;                // +0x8C index of the node the nav heads for
    short seg = 0;               // +0x8E
    float t = 0;                 // +0x90 0..1 from the start node
    float curv = 0;              // +0x94
    float pos[3]{};              // +0x98
    float posL[3]{}, posR[3]{};  // +0xA4 / +0xB0 drivable span edges at pos
    float fwd[3]{};              // +0xBC direction of travel
    float end[3]{}, start[3]{};  // +0xC8 / +0xD4 lane points at the heading / start node
    float endC[3]{}, startC[3]{};// +0xE0 / +0xEC their Bezier controls
    float endL[3]{}, startL[3]{}, endLC[3]{}, startLC[3]{};   // +0xF8.. span edge (left)
    float endR[3]{}, startR[3]{}, endRC[3]{}, startRC[3]{};   // +0x128.. span edge (right)
    float apex[3]{};             // +0x158 occluding corner
    float aim[3]{};              // +0x164 corner-cut target (0x776600)
    bool atEnd = false;          // +0x2C0 no segment to go on to
    char lane = 0, lane2 = 0, lane3 = 0;   // +0x2C1..0x2C3
    float laneOff = 0;           // +0x2C4 lateral offset (+ = right of travel)
    float laneFrom = 0, laneTo = 0;        // +0x2C8 / +0x2CC lane change
    float laneDist = 0, laneDone = 0;      // +0x2D0 / +0x2D4
    int pathCount = 0;           // +0x2E0
    std::vector<WORD> path;      // +0x2E4 (0x3FC bytes)
    int flips = 0;               // (telemetry: turnarounds by 0x77BAC0)

    Nav();
    ~Nav();
    Nav(const Nav&) = delete;
    Nav& operator=(const Nav&) = delete;

    void Reset();                                           // 0x774260
    void EnableBuffer(bool on);                             // 0x76E2D0
    void ClearBuffer();                                     // 0x76E320
    // 0x7862D0: onto the segment nearest pos (scored with dir, weight), heading along dir; lateral offset kept unless
    // centre. False (valid = 0) when no segment is near.
    bool PlaceAt(const float* pos, const float* dir, bool centre, float weight);
    void SetOnSegment(int seg, float t, const float* pos, const float* dir, bool centre);   // 0x777D30
    void PlaceInLane(int seg, int lane, float t);           // 0x777AB0 (lane index of node 0's profile, t from node 0)
    void CopyFrom(const Nav& o, bool flip);                 // 0x777660
    void Advance(float dist, const float* wantDir, float speed);   // 0x77BBA0 (IncNavPosition)
    void Update(bool avoid, const float* carPos, const float* carVel);   // 0x776600 (MW frame)
    // The vehicle and the cars near it for 0x776600's car avoidance (0x775BE0); null: none (no avoidance)
    const NavCar* self = nullptr;
    const NavCar* others = nullptr;
    int otherCount = 0;
    DWORD cutMask = 0;   // P14 diagnostic: bit i = others[i] narrowed the road in the last AvoidCars
    // 0x775BE0: narrow the buffered road edges (copy e[0..n)) around the cars ahead that the vehicle will meet
    void AvoidCars(NavPoint* e, int n, float lat, float latVel);
    void Flip();                                            // 0x77BAC0
    void SetLaneOffset(float off, float over);              // 0x778250
    float Curvature(const float* carPos, const float* carVel);    // 0x778910
    int ProfileIndex(int end) const;                        // node[end]'s profile index or -1
    bool InBuffer(int seg, bool all) const;                 // 0x7700B0 (from +0x04 on, or all entries)
    bool InPath(int seg) const;                             // 0x766640 (type 3 path)
    void ClearPath();                                       // 0x770060 (type 3 -> 2; the search is FindPath's, step 4)
    // IVehicleAI vt+0x50 ResetDriveToNav (0x422610): onto the road at the vehicle (centre line for lane mode 0); lane
    // mode 2 also takes the lane 0x76E340 gives (0x77BA80)
    void ResetDriveTo(const float* pos, const float* dir, int laneMode);

    // internals (MW names in wroadnav.cpp)
    void Step(float dist, const float* wantDir);            // 0x7755A0
    int NextSegment(const float* wantDir, float* laneOut, char* dirIo, bool* keepLane);   // 0x774430
    int NextSegmentTraffic(const float* wantDir, float* laneOut, char* dirIo, bool* keepLane);   // 0x774C50 (type 1)
    float PickLane(float off, int seg, int dirc) const;     // 0x76E340
    int TravelLaneCount(int seg, int dirc) const;           // lanes PickLane walks in that direction (0 = none)
    void LaneEnd(const Segment& s, float off, int which);   // 0x76F4A0
    void LaneCtrl(const Segment& s, int which);             // 0x76F140
    void PositionUpdate(const Segment& s);                  // 0x7753E0
    bool LaneChangeStep(float dist);                        // 0x7660A0
    void PushPoint(float minDist);                          // 0x76EC70
    const float* leash = nullptr;   // B126: the car (MW frame) while RaceNavPoint advances the nav
    void SpanToWalls(const float* edge, float* out) const;  // B126 (U2 walls)
    void SetLateral(const float* carPos);                   // 0x777770
};

// ---- FindPath: MW's PathFinder (singleton [0x9B38FC], ctor 0x773D00) and AStarSearch (0x787C90 / 0x788040) ----------
// WRoadNav::FindPath (0x788F30): ask for a path from the nav to `goal` (MW frame; goalDir may be null); false when the
// pools are full. Searches run in PathFinderService; a finished one gives the nav its path (type 3, +0x2E0 / +0x2E4)
// and turns it round when the path starts behind it (0x77BAC0).
bool FindPath(Nav& nav, const float* goal, const float* goalDir);
bool PathPending(const Nav& nav);          // 0x770090 (a search for this nav exists)
void CancelPath(const Nav& nav);           // 0x76D320
void PathFinderService(float budgetMs);    // 0x7886F0 (the PathFinder task 0x7887A0 runs it with 1 ms a tick)
void FindPathNow(Nav& nav, const float* goal, const float* goalDir);   // 0x788FA0 (blocking: services up to 1000 ms)

// 0x414960 (AIActionRace's navigation point): advance the vehicle's nav so it lies a straight-line L ahead of the vehicle
// (circle / nav-direction intersection, IncNavPosition with speed L), then 0x776600(1). Returns the vehicle's distance to
// the nav before. MW frame.
float RaceNavPoint(Nav& nav, const float* carPos, const float* carVel, float L, const float* wantDir);

// The nav upkeep of MW's AI racer update (0x42F140, after its pursuit update): a nav closer than L is advanced to L,
// one over 70 m away is re-placed (ResetDriveToNav(2), type 2, advance L, 0x776600(1)), as is one the vehicle is over
// 2 m outside of when a fresh nav at the vehicle fits it better. MW frame; dir = the vehicle's heading.
void KeepNavAhead(Nav& nav, const float* pos, const float* dir, const float* vel, float L);
// B126: the last step of KeepNavAhead alone, for a car with a permanent wall between it and its aim; true when re-placed.
bool RejoinRoad(Nav& nav, const float* pos, const float* dir, const float* vel, float L, const float* wantDir);

// ---- A vehicle's road tracking (every AIVehicle: +0x140 / +0x428 navs kept by 0x442420; IVehicleAI vt+0xA8..0xB8) ----
// A stored road place (0x10 bytes): segment, travel direction (index of the node it heads for), t along the travel
// direction, lateral offset.
struct RoadState { short seg = -1; int dir = 0; float t = 0; float lane = 0; };
struct RoadTrack {
    Nav nav;          // +0x140 where the vehicle is on the road (vt+0xB4, 0x442A70)
    Nav ahead;        // +0x428 about 1 s of travel ahead of it (vt+0xB8, 0x442A90)
    float farPos[3]{}, farDir[3]{};   // +0x130 / +0x124 the matched point 2 s (at least 90 m) ahead (vt+0xAC / +0xB0)
    short lastSeg = -1;               // +0x13C / +0x13E the ahead nav's segment and direction after the last match
    int lastDir = 0;
    double tStep = -1e9, tMatch = -1e9;   // +0x110 / +0x10C
    int matches = 0, misses = 0;      // telemetry
    // 0x442420 (MW frame; facing = the vehicle's forward, used below 1 m/s): every 0.33 s (0x890694), or when the
    // vehicle is 20 m (0x890560) from its nav, the road matcher 0x441C80 picks the road; in between (at most every
    // 0.02 s, 0x892B64) both navs follow the vehicle's movement.
    void Update(double now, const float* pos, const float* vel, const float* facing);
};

int TrafficLaneCount(int seg);             // 0x76DD30
bool HerdSideOffset(const float* pos, const float* vel, float* out);   // HERD vt+4 0x42B130, the slots' side offset
int NthTrafficLane(int seg, int n);        // 0x76DCD0

// 0x785A00: the segment nearest pos (MW frame) for a heading dir and weight (0: distance only); -1 when none within the
// 32 m search box. outPos = the nearest centre-line point, outT its t.
int FindClosestSegment(const float* pos, const float* dir, float weight, bool skipConnectors, float* outPos, float* outT);

}  // namespace wroad
