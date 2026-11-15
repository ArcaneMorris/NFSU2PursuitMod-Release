// Bayview's road network for police navigation, read from U2's own TRACKS\ROUTESL4RA\RoutesFreeRoam.bin
// (chunk 0x34121: route banks = road polylines of 0x38-byte nodes, position first). Roads are joined
// where one road's end meets another road (99% of ends lie within 15 m of another road's node).
#pragma once
#include <vector>

namespace roads {

struct Point { float x, y, z; };   // z from the node's elevation (+0x12, 1/8 m)

bool Load(const char* path);
bool Loaded();
int Nearest(float x, float y, float maxDist = 60.0f);     // node index or -1
int NearestAny(float x, float y);                         // nearest node at any distance (all nodes scanned)
// A* over the road graph; returns node positions from start to goal (empty if unreachable).
bool FindPath(int from, int to, std::vector<Point>& out);
Point NodePos(int i);
int NodeCount();

// Line of sight over Bayview's streets: the city blocks between roads are buildings, so a sight line is clear
// only while it stays over the road corridor (within halfWidth of a road centreline at a similar height).
// Returns false once the line has been off-road for more than `tolerance` metres in a row; the first and last
// 15 m count as open (the cars stand there, even off the road).
float DistanceToRoad(float x, float y, float z, float maxDist = 40.0f);
bool LineClear(const Point& a, const Point& b, float halfWidth, float tolerance);
// Height of the nearest road within maxDist (any height); false if there is none.
bool NearestRoadZ(float x, float y, float maxDist, float* z);
// Stand-in for WRoadNav's advance (0x77BBA0): `dist` metres along the roads from (x, y, z), leaving towards (hx, hy),
// straightest continuation at junctions; out = the point reached, dir = the road's direction there.
bool Advance(float x, float y, float z, float hx, float hy, float dist, Point* out, float* dirX, float* dirY);
// Nearest centreline point within maxDist at a similar height and the road's direction there (2D distance returned,
// maxDist when none).
// w14/w16: the road's widths (node +0x14/+0x16, 1/256 m) interpolated along the segment: w14 on the side of
// (-dirY, dirX), w16 on the other (dir = lower node index to higher).
float NearestRoadPoint(float x, float y, float z, float maxDist, Point* out, float* dirX, float* dirY,
                       float* w14 = nullptr, float* w16 = nullptr);
// How far (x, y, z) lies outside the nearest road's edge (U2 0x401B70 on the node widths, interpolated along the
// segment); <= 0 on the road. maxDist when no road at a similar height is near.
float OffRoadBy(float x, float y, float z, float maxDist = 40.0f);
// LineClear on the real road edges (OffRoadBy) instead of a fixed half-width.
bool LineClearWidths(const Point& a, const Point& b, float tolerance);
// Road segments (node to node): stand-in for MW's WRoadNetwork segment table (0x9B38C0, 0x16 bytes each).
int SegmentCount();
void Segment(int i, Point* a, Point* b);

}  // namespace roads
