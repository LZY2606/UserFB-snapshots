/*
CPU 8x8 screen-block visible depth intervals for the compact sparse voxel
octree, plus the single exact leaf-hit entry shared by the hinted and
hint-off ray paths.

Coordinate convention (new CPU path, independent of the legacy raymarch
[1,2]^3 mapping):
  - The compact octree root covers the voxel-index cube [0, rootSide)^3,
    where rootSide is the power-of-two side length the tree was built with
    (VoxelData::sideLength()). Occupied leaves are the unit voxel cubes
    [i, i+1) x [j, j+1) x [k, k+1) carrying their compact-tree payload.
  - A camera is given by an orthonormal basis (right, up, forward) in this
    space; camera-forward z (the requested depth) of a point P is
    dot(P - eye, forward).
  - Pixel (px, py) denotes the unit screen square [px, px+1) x [py, py+1)
    with py growing downwards; its center is (px+0.5, py+0.5). NDC x runs
    left(-1)..right(+1), NDC y runs bottom(-1)..top(+1).

For the camera rays produced by cameraPixelRay the ray parameter t along
(origin, dir) equals camera-forward depth: pinhole rays use
dir = sx*right + sy*up + forward (so dot(dir, forward) == 1) and orthographic
rays use dir = forward with the per-pixel offset perpendicular to forward.
The exact leaf entry itself is camera agnostic: it is a closed-interval
ray-vs-compact-SVO search in ray-parameter space, so callers may also pass
hand-built rays (e.g. exact zero / tiny signed components) directly.
*/

#ifndef SVO_BLOCK_HINT_HPP_
#define SVO_BLOCK_HINT_HPP_

#include "math/Vec3.hpp"
#include "IntTypes.hpp"

#include <vector>

class VoxelOctree;

namespace svo {

static const int BlockPixels = 8;
static const int MaxPathLength = 24;

// A closed camera-forward depth interval [lo, hi].
struct DepthInterval {
    float lo;
    float hi;
};

enum CameraModel {
    CameraPinhole = 0, // perspective pinhole
    CameraOrthographic = 1
};

struct BlockCamera {
    int model;                 // CameraPinhole or CameraOrthographic
    Vec3 eye;                  // camera center in voxel-index space
    Vec3 forward;              // unit camera +Z (depth increases along it)
    Vec3 right;                // unit camera +X (screen right)
    Vec3 up;                   // unit camera +Y (screen up)
    float nearDepth;           // finite near plane depth (closed)
    float farDepth;            // finite far plane depth (closed)
    int screenWidth;           // full screen width in pixels
    int screenHeight;          // full screen height in pixels
    float tanHalfFovY;         // pinhole: tan(vertical half field of view)
    float orthoHalfHeight;     // orthographic: half view height in scene units
};

// Result of the exact compact-tree leaf search.
struct LeafHit {
    bool hit;                  // a leaf was found inside the closed window
    float depth;               // foremost contact depth (ray parameter)
    uint32 payload;            // payload word of the winning leaf
    int pathLength;            // number of child-index choices
    int path[MaxPathLength];   // compact-tree child octant path, root -> leaf
};

// Build the camera ray through the center of pixel (px, py).
void cameraPixelRay(const BlockCamera &cam, int px, int py, Vec3 &origin, Vec3 &dir);

// Pinhole camera factory; the basis is derived from forward and normalized.
BlockCamera makePinholeCamera(const Vec3 &eye, const Vec3 &forward,
                              float tanHalfFovY, int screenWidth, int screenHeight,
                              float nearDepth, float farDepth);

// Orthographic camera factory; the basis is derived from forward and normalized.
BlockCamera makeOrthoCamera(const Vec3 &eye, const Vec3 &forward,
                            float orthoHalfHeight, int screenWidth, int screenHeight,
                            float nearDepth, float farDepth);

// Project every occupied leaf reachable through the compact tree and collect
// the capped, merged depth intervals covering the 8x8 block whose top-left
// pixel is (bx, by). The returned union is a sound superset of every depth at
// which a primary ray of the block can meet an occupied leaf.
std::vector<DepthInterval> buildBlockIntervals(const VoxelOctree &tree, int rootSide,
                                               const BlockCamera &cam, int bx, int by,
                                               int maxIntervals);

// The single exact leaf-hit entry: walks the existing compact tree (no dense
// voxel expansion), searches the closed window [tNear, tFar] and returns the
// foremost actual leaf. Equal-depth ties resolve by lexicographic order of
// the layer-by-layer compact child-index path. Zero direction components use
// the parallel-slab rule; nonzero components keep their real value and sign.
bool exactFirstLeaf(const VoxelOctree &tree, int rootSide,
                    const Vec3 &origin, const Vec3 &dir,
                    float tNear, float tFar, LeafHit &out);

// Hint-driven counterpart of exactFirstLeaf: each hint interval is searched
// with the same exact entry and the global foremost (depth, path) winner is
// returned. An empty hint list falls back to one full-window exact search.
bool rayWithIntervals(const VoxelOctree &tree, int rootSide,
                      const Vec3 &origin, const Vec3 &dir,
                      float nearDepth, float farDepth,
                      const std::vector<DepthInterval> &hints, LeafHit &out);

// ---- interval policy (exercised directly by regression tests) ----

// Clip every interval to [near, far]; drop empty results (closed tangent
// intervals with lo == hi are kept).
std::vector<DepthInterval> clipIntervals(const std::vector<DepthInterval> &intervals,
                                        float nearDepth, float farDepth);

// Sort by lo/hi and merge overlapping or touching (closed) intervals.
std::vector<DepthInterval> mergeTouching(std::vector<DepthInterval> intervals);

// Reduce a sorted, pairwise disjoint (strict gaps) list to at most maxCount
// intervals by repeatedly merging the adjacent pair with the smallest gap
// (gap = next.lo - cur.hi); equal gaps merge the pair with the smaller near
// endpoint first.
std::vector<DepthInterval> capByGapMerge(const std::vector<DepthInterval> sortedDisjoint,
                                         int maxCount);

// Full pipeline: clip -> merge overlap/touch -> cap with the gap rule.
std::vector<DepthInterval> buildCappedIntervals(std::vector<DepthInterval> raw,
                                                float nearDepth, float farDepth,
                                                int maxCount);

// Lexicographic comparison of equal-length child paths; returns true if a < b.
bool pathLexLess(const int *a, int lenA, const int *b, int lenB);

} // namespace svo

#endif /* SVO_BLOCK_HINT_HPP_ */
