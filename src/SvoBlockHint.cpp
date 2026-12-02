/*
CPU block depth-hint path for the compact sparse voxel octree.

See SvoBlockHint.hpp for the coordinate and semantics contract. The tree walk
below interprets the exact compact-word layout produced by
VoxelOctree::buildOctree (descriptor bits, reverse-order payload/slot placement
and the optional >14-bit offset insertion) without ever materializing a dense
voxel grid.
*/

#include "SvoBlockHint.hpp"

#include "VoxelOctree.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>

namespace svo {

namespace {

const float kScreenEps = 1.0e-6f;

inline float dot3(const Vec3 &p, const Vec3 &a) {
    return p.x * a.x + p.y * a.y + p.z * a.z;
}

// Reconstruct a descriptor's child-block offset, including the optional high
// word inserted right after a 0x20000-marked descriptor (mirrors the proven
// addressing in VoxelOctree::raymarch).
uint64 childBlockOffset(const uint32 *words, uint64 descriptorIndex) {
    uint32 word = words[descriptorIndex];
    uint64 offset = uint64(word >> 18);
    if (word & 0x20000u)
        offset = (offset << 32) | uint64(words[descriptorIndex + 1]);
    return offset;
}

// Closed slab test for ray o + t*d against the axis-aligned box
// [bmin,bmax]^3, restricted to the closed parameter window [tLo,tHi].
//
// A zero direction component uses the parallel-to-slab rule: if the origin
// coordinate lies in the closed slab range the axis imposes no t constraint;
// otherwise the ray is parallel and outside the slab and cannot intersect.
// Nonzero components keep their actual float value and sign (no epsilon
// clamping, unlike the legacy rayScale DDA).
bool slabIntersect(const Vec3 &o, const Vec3 &d,
                   const float bmin[3], const float bmax[3],
                   float tLo, float tHi,
                   float &tEnter, float &tExit) {
    float t0 = tLo;
    float t1 = tHi;
    const float origin[3] = { o.x, o.y, o.z };
    const float dir[3]    = { d.x, d.y, d.z };

    for (int axis = 0; axis < 3; ++axis) {
        if (dir[axis] == 0.0f) {
            if (origin[axis] < bmin[axis] || origin[axis] > bmax[axis])
                return false;
            continue;
        }

        float invDir = 1.0f / dir[axis];
        float ta = (bmin[axis] - origin[axis]) * invDir;
        float tb = (bmax[axis] - origin[axis]) * invDir;
        if (ta > tb) {
            float tmp = ta;
            ta = tb;
            tb = tmp;
        }
        t0 = std::max(t0, ta);
        t1 = std::min(t1, tb);
        if (t0 > t1)
            return false;
    }

    tEnter = t0;
    tExit = t1;
    return true;
}

struct Candidate {
    bool valid = false;
    float depth = 0.0f;
    uint32 payload = 0;
    int pathLength = 0;
    int path[MaxPathLength] = {};
};

bool candidateBetter(const Candidate &a, const Candidate &b) {
    if (a.depth != b.depth)
        return a.depth < b.depth;
    return pathLexLess(a.path, a.pathLength, b.path, b.pathLength);
}

// Octant index -> child box origin within a node box of `size` (mirrors the
// posX/posY/posZ tables in VoxelOctree::buildOctree). Octant axis bit 0
// selects the upper half of the node on that axis.
inline void octantOrigin(int ox, int oy, int oz, int size, int octant,
                         int &cx, int &cy, int &cz) {
    int half = size >> 1;
    cx = ox + ((octant & 1) == 0 ? half : 0);
    cy = oy + ((octant & 2) == 0 ? half : 0);
    cz = oz + ((octant & 4) == 0 ? half : 0);
}

void visitTree(const uint32 *words, uint64 wordCount,
               uint64 descriptorIndex, uint32 word,
               int ox, int oy, int oz, int size,
               const int *path, int pathLength,
               const Vec3 &origin, const Vec3 &dir,
               float tNear, float tFar, Candidate &best) {
    float nodeMin[3] = { float(ox), float(oy), float(oz) };
    float nodeMax[3] = { float(ox + size), float(oy + size), float(oz + size) };

    float nodeEnter, nodeExit;
    if (!slabIntersect(origin, dir, nodeMin, nodeMax, tNear, tFar,
                       nodeEnter, nodeExit))
        return;

    uint32 childMask = (word >> 8) & 0xFFu;
    int existing[8];
    int count = 0;
    for (int octant = 0; octant < 8; ++octant) {
        if (childMask & (0x80u >> octant))
            existing[count++] = octant;
    }
    if (count == 0)
        return;

    // Child block base in the final compact array.
    uint64 blockBase = descriptorIndex + childBlockOffset(words, descriptorIndex);

    if (size == 2) {
        // Terminal node: its block holds one payload word per occupied voxel,
        // pushed in reverse octant order (highest octant first).
        for (int rank = 0; rank < count; ++rank) {
            int octant = existing[rank];
            int slot = count - 1 - rank;
            uint32 payload = words[blockBase + uint64(slot)];

            int lx, ly, lz;
            octantOrigin(ox, oy, oz, size, octant, lx, ly, lz);
            float leafMin[3] = { float(lx), float(ly), float(lz) };
            float leafMax[3] = { float(lx + 1), float(ly + 1), float(lz + 1) };

            float leafEnter, leafExit;
            if (!slabIntersect(origin, dir, leafMin, leafMax, tNear, tFar,
                               leafEnter, leafExit))
                continue;

            Candidate candidate;
            candidate.valid = true;
            candidate.depth = leafEnter;
            candidate.payload = payload;
            candidate.pathLength = pathLength + 1;
            for (int i = 0; i < pathLength; ++i)
                candidate.path[i] = path[i];
            candidate.path[pathLength] = octant;

            if (!best.valid || candidateBetter(candidate, best))
                best = candidate;
        }
        return;
    }

    // Internal node: child entries are descriptors. With the large-offset
    // encoding (0x10000 on this node) each descriptor is followed by its high
    // offset word, so entries are strided by two.
    int stride = (word & 0x10000u) ? 2 : 1;
    int half = size >> 1;

    for (int rank = 0; rank < count; ++rank) {
        int octant = existing[rank];
        int slot = count - 1 - rank;
        uint64 childIndex = blockBase + uint64(slot) * uint64(stride);
        if (childIndex >= wordCount)
            continue;

        uint32 childWord = words[childIndex];
        int cx, cy, cz;
        octantOrigin(ox, oy, oz, size, octant, cx, cy, cz);

        int childPath[MaxPathLength];
        for (int i = 0; i < pathLength; ++i)
            childPath[i] = path[i];
        childPath[pathLength] = octant;

        visitTree(words, wordCount, childIndex, childWord,
                  cx, cy, cz, half, childPath, pathLength + 1,
                  origin, dir, tNear, tFar, best);
    }
}

// Camera-space depth range of an axis-aligned box (linear dot products reach
// their extrema at the eight corners).
void boxDepthRange(const BlockCamera &cam,
                   int x0, int y0, int z0, int x1, int y1, int z1,
                   float &zMin, float &zMax) {
    zMin = std::numeric_limits<float>::infinity();
    zMax = -std::numeric_limits<float>::infinity();
    for (int iz = 0; iz < 2; ++iz)
    for (int iy = 0; iy < 2; ++iy)
    for (int ix = 0; ix < 2; ++ix) {
        Vec3 p(float(ix ? x1 : x0), float(iy ? y1 : y0), float(iz ? z1 : z0));
        float zc = dot3(p - cam.eye, cam.forward);
        zMin = std::min(zMin, zc);
        zMax = std::max(zMax, zc);
    }
}

// Conservative closed overlap test between a box's screen projection and the
// block NDC rectangle. A false result guarantees no block ray can meet the
// box; a true result may over-approximate (allowed).
bool boxProjectsToBlock(const BlockCamera &cam,
                       int x0, int y0, int z0, int x1, int y1, int z1,
                       float qx0, float qx1, float qy0, float qy1) {
    float nxMin = std::numeric_limits<float>::infinity();
    float nxMax = -std::numeric_limits<float>::infinity();
    float nyMin = std::numeric_limits<float>::infinity();
    float nyMax = -std::numeric_limits<float>::infinity();

    float tanX = cam.tanHalfFovY * float(cam.screenWidth) / float(cam.screenHeight);
    float orthoWidth = cam.orthoHalfHeight * float(cam.screenWidth) / float(cam.screenHeight);

    for (int iz = 0; iz < 2; ++iz)
    for (int iy = 0; iy < 2; ++iy)
    for (int ix = 0; ix < 2; ++ix) {
        Vec3 p(float(ix ? x1 : x0), float(iy ? y1 : y0), float(iz ? z1 : z0));
        Vec3 rel = p - cam.eye;
        float zc = dot3(rel, cam.forward);
        float xc = dot3(rel, cam.right);
        float yc = dot3(rel, cam.up);

        float nx, ny;
        if (cam.model == CameraOrthographic) {
            nx = xc / orthoWidth;
            ny = yc / cam.orthoHalfHeight;
        } else {
            // A box crossing the camera plane has an ill-conditioned
            // perspective projection; conservatively assume overlap.
            if (zc <= 0.0f)
                return true;
            nx = xc / (zc * tanX);
            ny = yc / (zc * cam.tanHalfFovY);
        }
        nxMin = std::min(nxMin, nx);
        nxMax = std::max(nxMax, nx);
        nyMin = std::min(nyMin, ny);
        nyMax = std::max(nyMax, ny);
    }

    return !(nxMax + kScreenEps < qx0 ||
             nxMin - kScreenEps > qx1 ||
             nyMax + kScreenEps < qy0 ||
             nyMin - kScreenEps > qy1);
}

void collectBlockIntervals(const uint32 *words, uint64 wordCount,
                           uint64 descriptorIndex, uint32 word,
                           int ox, int oy, int oz, int size,
                           const BlockCamera &cam,
                           float qx0, float qx1, float qy0, float qy1,
                           std::vector<DepthInterval> &raw) {
    int x1 = ox + size, y1 = oy + size, z1 = oz + size;

    float zMin, zMax;
    boxDepthRange(cam, ox, oy, oz, x1, y1, z1, zMin, zMax);
    float clippedLo = std::max(zMin, cam.nearDepth);
    float clippedHi = std::min(zMax, cam.farDepth);
    if (clippedLo > clippedHi)
        return;

    if (!boxProjectsToBlock(cam, ox, oy, oz, x1, y1, z1, qx0, qx1, qy0, qy1))
        return;

    uint32 childMask = (word >> 8) & 0xFFu;
    int existing[8];
    int count = 0;
    for (int octant = 0; octant < 8; ++octant) {
        if (childMask & (0x80u >> octant))
            existing[count++] = octant;
    }
    if (count == 0)
        return;

    uint64 blockBase = descriptorIndex + childBlockOffset(words, descriptorIndex);

    if (size == 2) {
        for (int rank = 0; rank < count; ++rank) {
            int octant = existing[rank];
            int slot = count - 1 - rank;
            // Payload existence implies an occupied unit voxel; read the word
            // only to stay faithful to the compact layout.
            (void)words[blockBase + uint64(slot)];

            int lx, ly, lz;
            octantOrigin(ox, oy, oz, size, octant, lx, ly, lz);
            if (!boxProjectsToBlock(cam, lx, ly, lz, lx + 1, ly + 1, lz + 1,
                                    qx0, qx1, qy0, qy1))
                continue;

            float lzMin, lzMax;
            boxDepthRange(cam, lx, ly, lz, lx + 1, ly + 1, lz + 1, lzMin, lzMax);
            raw.push_back(DepthInterval{ lzMin, lzMax });
        }
        return;
    }

    int stride = (word & 0x10000u) ? 2 : 1;
    int half = size >> 1;
    for (int rank = 0; rank < count; ++rank) {
        int octant = existing[rank];
        int slot = count - 1 - rank;
        uint64 childIndex = blockBase + uint64(slot) * uint64(stride);
        if (childIndex >= wordCount)
            continue;

        uint32 childWord = words[childIndex];
        int cx, cy, cz;
        octantOrigin(ox, oy, oz, size, octant, cx, cy, cz);
        collectBlockIntervals(words, wordCount, childIndex, childWord,
                              cx, cy, cz, half, cam,
                              qx0, qx1, qy0, qy1, raw);
    }
}

} // anonymous namespace

bool pathLexLess(const int *a, int lenA, const int *b, int lenB) {
    int common = std::min(lenA, lenB);
    for (int i = 0; i < common; ++i) {
        if (a[i] != b[i])
            return a[i] < b[i];
    }
    return lenA < lenB;
}

void cameraPixelRay(const BlockCamera &cam, int px, int py,
                    Vec3 &origin, Vec3 &dir) {
    // Pixel (px,py) is the unit square [px,px+1) x [py,py+1); ray through its
    // center at pixel coordinate (px+0.5, py+0.5).
    float nx = 2.0f * (float(px) + 0.5f) / float(cam.screenWidth) - 1.0f;
    float ny = 1.0f - 2.0f * (float(py) + 0.5f) / float(cam.screenHeight);

    if (cam.model == CameraOrthographic) {
        float halfWidth = cam.orthoHalfHeight *
                          float(cam.screenWidth) / float(cam.screenHeight);
        origin = cam.eye + cam.right * (nx * halfWidth) + cam.up * (ny * cam.orthoHalfHeight);
        dir = cam.forward;
    } else {
        float tanX = cam.tanHalfFovY * float(cam.screenWidth) / float(cam.screenHeight);
        origin = cam.eye;
        dir = cam.right * (nx * tanX) + cam.up * (ny * cam.tanHalfFovY) + cam.forward;
    }
}

BlockCamera makePinholeCamera(const Vec3 &eye, const Vec3 &forward,
                              float tanHalfFovY, int screenWidth, int screenHeight,
                              float nearDepth, float farDepth) {
    BlockCamera cam;
    cam.model = CameraPinhole;
    cam.eye = eye;
    cam.forward = forward.normalize();

    Vec3 reference(0.0f, 1.0f, 0.0f);
    if (std::fabs(cam.forward.y) > 0.95f)
        reference = Vec3(0.0f, 0.0f, 1.0f);

    cam.right = cam.forward.cross(reference).normalize();
    cam.up = cam.right.cross(cam.forward).normalize();

    cam.nearDepth = nearDepth;
    cam.farDepth = farDepth;
    cam.screenWidth = screenWidth;
    cam.screenHeight = screenHeight;
    cam.tanHalfFovY = tanHalfFovY;
    cam.orthoHalfHeight = 0.0f;
    return cam;
}

BlockCamera makeOrthoCamera(const Vec3 &eye, const Vec3 &forward,
                            float orthoHalfHeight, int screenWidth, int screenHeight,
                            float nearDepth, float farDepth) {
    BlockCamera cam;
    cam.model = CameraOrthographic;
    cam.eye = eye;
    cam.forward = forward.normalize();

    Vec3 reference(0.0f, 1.0f, 0.0f);
    if (std::fabs(cam.forward.y) > 0.95f)
        reference = Vec3(0.0f, 0.0f, 1.0f);

    cam.right = cam.forward.cross(reference).normalize();
    cam.up = cam.right.cross(cam.forward).normalize();

    cam.nearDepth = nearDepth;
    cam.farDepth = farDepth;
    cam.screenWidth = screenWidth;
    cam.screenHeight = screenHeight;
    cam.tanHalfFovY = 0.0f;
    cam.orthoHalfHeight = orthoHalfHeight;
    return cam;
}

std::vector<DepthInterval> clipIntervals(const std::vector<DepthInterval> &intervals,
                                         float nearDepth, float farDepth) {
    std::vector<DepthInterval> result;
    result.reserve(intervals.size());
    for (size_t i = 0; i < intervals.size(); ++i) {
        float lo = std::max(intervals[i].lo, nearDepth);
        float hi = std::min(intervals[i].hi, farDepth);
        if (lo <= hi)
            result.push_back(DepthInterval{ lo, hi });
    }
    return result;
}

std::vector<DepthInterval> mergeTouching(std::vector<DepthInterval> intervals) {
    std::sort(intervals.begin(), intervals.end(),
              [](const DepthInterval &a, const DepthInterval &b) {
                  if (a.lo != b.lo) return a.lo < b.lo;
                  return a.hi < b.hi;
              });

    std::vector<DepthInterval> merged;
    merged.reserve(intervals.size());
    for (size_t i = 0; i < intervals.size(); ++i) {
        if (merged.empty() || intervals[i].lo > merged.back().hi) {
            merged.push_back(intervals[i]);
        } else {
            merged.back().hi = std::max(merged.back().hi, intervals[i].hi);
        }
    }
    return merged;
}

std::vector<DepthInterval> capByGapMerge(const std::vector<DepthInterval> sortedDisjoint,
                                         int maxCount) {
    std::vector<DepthInterval> result = sortedDisjoint;
    if (maxCount < 1)
        maxCount = 1;

    while (int(result.size()) > maxCount && result.size() >= 2) {
        int bestPair = 0;
        float bestGap = result[1].lo - result[0].hi;
        for (int i = 1; i + 1 < int(result.size()); ++i) {
            float gap = result[i + 1].lo - result[i].hi;
            // Strict comparison keeps the earlier (nearer) pair on equal gaps.
            if (gap < bestGap) {
                bestGap = gap;
                bestPair = i;
            }
        }

        DepthInterval merged;
        merged.lo = result[bestPair].lo;
        merged.hi = std::max(result[bestPair].hi, result[bestPair + 1].hi);
        result.erase(result.begin() + bestPair + 1);
        result[bestPair] = merged;
    }
    return result;
}

std::vector<DepthInterval> buildCappedIntervals(std::vector<DepthInterval> raw,
                                                float nearDepth, float farDepth,
                                                int maxCount) {
    std::vector<DepthInterval> clipped = clipIntervals(raw, nearDepth, farDepth);
    std::vector<DepthInterval> merged = mergeTouching(std::move(clipped));
    return capByGapMerge(merged, maxCount);
}

std::vector<DepthInterval> buildBlockIntervals(const VoxelOctree &tree, int rootSide,
                                              const BlockCamera &cam, int bx, int by,
                                              int maxIntervals) {
    std::vector<DepthInterval> raw;

    const uint32 *words = tree.octreeWords();
    uint64 wordCount = tree.octreeWordCount();
    if (words && wordCount > 0 && rootSide > 0) {
        // NDC rectangle of the 8x8 pixel square [bx,bx+8) x [by,by+8).
        float qx0 = 2.0f * float(bx) / float(cam.screenWidth) - 1.0f;
        float qx1 = 2.0f * float(bx + BlockPixels) / float(cam.screenWidth) - 1.0f;
        float qy1 = 1.0f - 2.0f * float(by) / float(cam.screenHeight);
        float qy0 = 1.0f - 2.0f * float(by + BlockPixels) / float(cam.screenHeight);

        collectBlockIntervals(words, wordCount, 0, words[0],
                              0, 0, 0, rootSide, cam,
                              qx0, qx1, qy0, qy1, raw);
    }

    return buildCappedIntervals(std::move(raw), cam.nearDepth, cam.farDepth, maxIntervals);
}

bool exactFirstLeaf(const VoxelOctree &tree, int rootSide,
                    const Vec3 &origin, const Vec3 &dir,
                    float tNear, float tFar, LeafHit &out) {
    out.hit = false;
    if (tNear > tFar)
        return false;

    const uint32 *words = tree.octreeWords();
    uint64 wordCount = tree.octreeWordCount();
    if (!words || wordCount == 0 || rootSide <= 0)
        return false;

    Candidate best;
    int rootPath[MaxPathLength] = {};
    visitTree(words, wordCount, 0, words[0],
              0, 0, 0, rootSide, rootPath, 0,
              origin, dir, tNear, tFar, best);

    if (!best.valid)
        return false;

    out.hit = true;
    out.depth = best.depth;
    out.payload = best.payload;
    out.pathLength = best.pathLength;
    for (int i = 0; i < best.pathLength && i < MaxPathLength; ++i)
        out.path[i] = best.path[i];
    return true;
}

bool rayWithIntervals(const VoxelOctree &tree, int rootSide,
                      const Vec3 &origin, const Vec3 &dir,
                      float nearDepth, float farDepth,
                      const std::vector<DepthInterval> &hints, LeafHit &out) {
    out.hit = false;

    if (hints.empty())
        return exactFirstLeaf(tree, rootSide, origin, dir, nearDepth, farDepth, out);

    Candidate best;
    for (size_t i = 0; i < hints.size(); ++i) {
        float t0 = std::max(nearDepth, hints[i].lo);
        float t1 = std::min(farDepth, hints[i].hi);
        if (t0 > t1)
            continue;

        LeafHit windowHit;
        if (!exactFirstLeaf(tree, rootSide, origin, dir, t0, t1, windowHit))
            continue;

        Candidate candidate;
        candidate.valid = true;
        candidate.depth = windowHit.depth;
        candidate.payload = windowHit.payload;
        candidate.pathLength = windowHit.pathLength;
        for (int p = 0; p < windowHit.pathLength && p < MaxPathLength; ++p)
            candidate.path[p] = windowHit.path[p];

        if (!best.valid || candidateBetter(candidate, best))
            best = candidate;
    }

    if (!best.valid)
        return false;

    out.hit = true;
    out.depth = best.depth;
    out.payload = best.payload;
    out.pathLength = best.pathLength;
    for (int i = 0; i < best.pathLength && i < MaxPathLength; ++i)
        out.path[i] = best.path[i];
    return true;
}

} // namespace svo
