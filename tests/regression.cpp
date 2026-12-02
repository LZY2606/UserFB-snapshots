/*
Regression coverage for the CPU 8x8 block depth-hint path
(src/SvoBlockHint.*) and the shared exact compact-tree leaf entry.

Every pixel ray is compared three ways:
  1. hint-off:  svo::exactFirstLeaf over the full [near, far] window;
  2. hint-on:   svo::rayWithIntervals over the block interval union;
  3. independent brute force over the small source voxel field with an
     explicit closed slab test and the same compact child-path lex tie rule.

The file is driven by task_support/driver.c (no main here) and registers the
three required groups: covered_intervals, rays, compatibility.
*/

#include "task_support/check.h"

#include "SvoBlockHint.hpp"
#include "VoxelData.hpp"
#include "VoxelOctree.hpp"
#include "thread/ThreadUtils.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <memory>
#include <string>
#include <vector>

using namespace svo;

namespace {

const float kDepthEps = 1.0e-3f;

// ---------------------------------------------------------------------------
// Scene construction (small raw voxel fields -> existing compact SVO path)
// ---------------------------------------------------------------------------

bool g_threadsStarted = false;

void ensureThreads() {
    if (!g_threadsStarted) {
        ThreadUtils::startThreads(2);
        g_threadsStarted = true;
    }
}

struct Field {
    int n = 8;
    std::vector<uint32> vox; // x + n*(y + n*z), 0 == empty
    std::string rawPath;
    std::string octPath;
    std::unique_ptr<VoxelData> data;
    std::unique_ptr<VoxelOctree> tree;
};

std::string artifactPath(const char *tag, const char *ext) {
    return std::string(".task-build/reg_") + tag + "_" + ext;
}

Field makeField(const char *tag, int n, const std::vector<uint32> &vox,
                bool saveOct = false) {
    ensureThreads();
    Field f;
    f.n = n;
    f.vox = vox;
    f.rawPath = artifactPath(tag, "raw");
    f.octPath = artifactPath(tag, "oct");

    {
        std::ofstream out(f.rawPath, std::ios::binary);
        int32_t dims[3] = { n, n, n };
        out.write(reinterpret_cast<const char *>(dims), sizeof(dims));
        out.write(reinterpret_cast<const char *>(vox.data()),
                  static_cast<std::streamsize>(vox.size() * sizeof(uint32)));
    }

    f.data.reset(new VoxelData(f.rawPath.c_str(), 4u * 1024u * 1024u));
    f.tree.reset(new VoxelOctree(f.data.get()));
    if (saveOct)
        f.tree->save(f.octPath.c_str());
    return f;
}

std::vector<uint32> emptyVoxels(int n) {
    return std::vector<uint32>(static_cast<size_t>(n) * n * n, 0u);
}

void putVoxel(std::vector<uint32> &vox, int n, int x, int y, int z, uint32 payload) {
    vox[static_cast<size_t>(x) + static_cast<size_t>(n) *
         (y + static_cast<size_t>(n) * z)] = payload;
}

uint32 getVoxel(const std::vector<uint32> &vox, int n, int x, int y, int z) {
    return vox[static_cast<size_t>(x) + static_cast<size_t>(n) *
               (y + static_cast<size_t>(n) * z)];
}

int log2Int(int n) {
    int l = 0;
    while (n > 1) { n >>= 1; ++l; }
    return l;
}

// Compact-tree child path of a unit voxel index (mirrors the builder's
// octant numbering: octant axis bit 0 selects the upper half, hence the
// inversion between coordinate bits and octant bits).
void voxelChildPath(int n, int i, int j, int k, int *path) {
    int levels = log2Int(n);
    for (int level = 0; level < levels; ++level) {
        int bitPos = levels - 1 - level;
        int bx = (i >> bitPos) & 1;
        int by = (j >> bitPos) & 1;
        int bz = (k >> bitPos) & 1;
        path[level] = (bx ? 0 : 1) | ((by ? 0 : 1) << 1) | ((bz ? 0 : 1) << 2);
    }
}

// ---------------------------------------------------------------------------
// Independent brute-force oracle: explicit closed slab enumeration of every
// occupied unit voxel, lex child-path tie break.
// ---------------------------------------------------------------------------

struct OracleHit {
    bool hit = false;
    float depth = 0.0f;
    uint32 payload = 0;
    int pathLength = 0;
    int path[MaxPathLength] = {};
};

bool oracleSlab(const Vec3 &o, const Vec3 &d,
               float bmin0, float bmin1, float bmin2,
               float bmax0, float bmax1, float bmax2,
               float tLo, float tHi, float &enter) {
    float t0 = tLo, t1 = tHi;
    const float org[3] = { o.x, o.y, o.z };
    const float dir[3] = { d.x, d.y, d.z };
    const float lo[3] = { bmin0, bmin1, bmin2 };
    const float hi[3] = { bmax0, bmax1, bmax2 };

    for (int a = 0; a < 3; ++a) {
        if (dir[a] == 0.0f) {
            if (org[a] < lo[a] || org[a] > hi[a])
                return false;
            continue;
        }
        float inv = 1.0f / dir[a];
        float ta = (lo[a] - org[a]) * inv;
        float tb = (hi[a] - org[a]) * inv;
        if (ta > tb) { float tmp = ta; ta = tb; tb = tmp; }
        t0 = std::max(t0, ta);
        t1 = std::min(t1, tb);
        if (t0 > t1)
            return false;
    }
    enter = t0;
    return true;
}

OracleHit bruteRay(const std::vector<uint32> &vox, int n,
                    const Vec3 &o, const Vec3 &d, float tNear, float tFar) {
    OracleHit best;
    for (int z = 0; z < n; ++z) {
        for (int y = 0; y < n; ++y) {
            for (int x = 0; x < n; ++x) {
                uint32 payload = getVoxel(vox, n, x, y, z);
                if (payload == 0)
                    continue;
                float enter = 0.0f;
                if (!oracleSlab(o, d,
                                float(x), float(y), float(z),
                                float(x + 1), float(y + 1), float(z + 1),
                                tNear, tFar, enter))
                    continue;

                OracleHit cand;
                cand.hit = true;
                cand.depth = enter;
                cand.payload = payload;
                cand.pathLength = log2Int(n);
                voxelChildPath(n, x, y, z, cand.path);

                bool take = !best.hit;
                if (best.hit) {
                    if (cand.depth != best.depth)
                        take = cand.depth < best.depth;
                    else
                        take = pathLexLess(cand.path, cand.pathLength,
                                           best.path, best.pathLength);
                }
                if (take)
                    best = cand;
            }
        }
    }
    return best;
}

bool leafPathEqualsOracle(const LeafHit &h, const OracleHit &o) {
    if (!h.hit || !o.hit || h.pathLength != o.pathLength)
        return false;
    for (int i = 0; i < h.pathLength; ++i) {
        if (h.path[i] != o.path[i])
            return false;
    }
    return true;
}

bool leafPathEqual(const LeafHit &a, const LeafHit &b) {
    if (!a.hit || !b.hit || a.pathLength != b.pathLength)
        return false;
    for (int i = 0; i < a.pathLength; ++i) {
        if (a.path[i] != b.path[i])
            return false;
    }
    return true;
}

// Runs the three-way comparison for one ray. Uses task_check directly so the
// per-case check counter (driver.c) stays accurate inside loop helpers.
int compareRayThreeWay(const VoxelOctree &tree, int n,
                       const std::vector<uint32> &vox,
                       const std::vector<DepthInterval> &hints,
                       const Vec3 &o, const Vec3 &d,
                       float nearDepth, float farDepth) {
    LeafHit offHit, onHit;
    bool off = exactFirstLeaf(tree, n, o, d, nearDepth, farDepth, offHit);
    bool on = rayWithIntervals(tree, n, o, d, nearDepth, farDepth, hints, onHit);
    OracleHit oracle = bruteRay(vox, n, o, d, nearDepth, farDepth);

    if (!task_check(off == oracle.hit, "hint-off exact entry hit matches brute force",
                    __FILE__, __LINE__)) return 1;
    if (!task_check(on == oracle.hit, "hint-on traversal hit matches brute force",
                    __FILE__, __LINE__)) return 1;
    if (!task_check(on == off, "hint-on and hint-off agree on hit presence",
                    __FILE__, __LINE__)) return 1;

    if (oracle.hit) {
        if (!task_check(offHit.payload == oracle.payload,
                        "hint-off payload matches independent geometry",
                        __FILE__, __LINE__)) return 1;
        if (!task_check(onHit.payload == oracle.payload,
                        "hint-on payload matches independent geometry",
                        __FILE__, __LINE__)) return 1;
        if (!task_check(leafPathEqualsOracle(offHit, oracle),
                        "hint-off lex child path matches brute force",
                        __FILE__, __LINE__)) return 1;
        if (!task_check(leafPathEqualsOracle(onHit, oracle),
                        "hint-on lex child path matches brute force",
                        __FILE__, __LINE__)) return 1;
        if (!task_check(std::fabs(offHit.depth - oracle.depth) <= kDepthEps,
                        "hint-off depth matches brute force",
                        __FILE__, __LINE__)) return 1;
        if (!task_check(std::fabs(onHit.depth - oracle.depth) <= kDepthEps,
                        "hint-on depth matches brute force",
                        __FILE__, __LINE__)) return 1;
        if (!task_check(onHit.payload == offHit.payload &&
                        leafPathEqual(onHit, offHit) &&
                        std::fabs(onHit.depth - offHit.depth) <= kDepthEps,
                        "hint-on winner equals hint-off winner",
                        __FILE__, __LINE__)) return 1;

        bool covered = false;
        for (size_t i = 0; i < hints.size(); ++i) {
            if (oracle.depth >= hints[i].lo - kDepthEps &&
                oracle.depth <= hints[i].hi + kDepthEps) {
                covered = true;
                break;
            }
        }
        if (!task_check(covered, "returned interval union covers the brute-force hit depth",
                        __FILE__, __LINE__)) return 1;
    }
    return 0;
}

int checkBlockGrid(const VoxelOctree &tree, int n,
                   const std::vector<uint32> &vox,
                   const BlockCamera &cam, int bx, int by, int maxIntervals) {
    std::vector<DepthInterval> hints =
        buildBlockIntervals(tree, n, cam, bx, by, maxIntervals);
    for (int py = by; py < by + BlockPixels; ++py) {
        for (int px = bx; px < bx + BlockPixels; ++px) {
            Vec3 o, d;
            cameraPixelRay(cam, px, py, o, d);
            if (compareRayThreeWay(tree, n, vox, hints, o, d,
                                   cam.nearDepth, cam.farDepth) != 0)
                return 1;
        }
    }
    return 0;
}

// Camera ray (slope convention: t == camera-forward depth) through a point.
void rayThroughPoint(const BlockCamera &cam, const Vec3 &p, Vec3 &o, Vec3 &d) {
    Vec3 rel = p - cam.eye;
    float zc = rel.dot(cam.forward);
    float xc = rel.dot(cam.right);
    float yc = rel.dot(cam.up);
    if (cam.model == CameraOrthographic) {
        d = cam.forward;
        o = p - d * zc;
    } else {
        // A point with camera coords (xc,yc,zc) sits at screen slope
        // (xc/zc, yc/zc); the tan factors only convert NDC to slope.
        o = cam.eye;
        d = cam.right * (xc / zc) + cam.up * (yc / zc) + cam.forward;
    }
}

// Explicit axis-aligned cameras (bases chosen so pixel +x maps to scene +x and
// the top of the screen maps to scene +y).
BlockCamera axisPinhole(float eyeX, float eyeY, float eyeZ,
                        float tanHalfFovY, int w, int h,
                        float nearDepth, float farDepth) {
    BlockCamera cam;
    cam.model = CameraPinhole;
    cam.eye = Vec3(eyeX, eyeY, eyeZ);
    cam.forward = Vec3(0.0f, 0.0f, 1.0f);
    cam.right = Vec3(1.0f, 0.0f, 0.0f);
    cam.up = Vec3(0.0f, 1.0f, 0.0f);
    cam.nearDepth = nearDepth;
    cam.farDepth = farDepth;
    cam.screenWidth = w;
    cam.screenHeight = h;
    cam.tanHalfFovY = tanHalfFovY;
    cam.orthoHalfHeight = 0.0f;
    return cam;
}

BlockCamera axisOrtho(float eyeX, float eyeY, float eyeZ,
                      float orthoHalfHeight, int w, int h,
                      float nearDepth, float farDepth) {
    BlockCamera cam;
    cam.model = CameraOrthographic;
    cam.eye = Vec3(eyeX, eyeY, eyeZ);
    cam.forward = Vec3(0.0f, 0.0f, 1.0f);
    cam.right = Vec3(1.0f, 0.0f, 0.0f);
    cam.up = Vec3(0.0f, 1.0f, 0.0f);
    cam.nearDepth = nearDepth;
    cam.farDepth = farDepth;
    cam.screenWidth = w;
    cam.screenHeight = h;
    cam.tanHalfFovY = 0.0f;
    cam.orthoHalfHeight = orthoHalfHeight;
    return cam;
}

std::vector<uint32> mixedDepthVoxels(int n) {
    std::vector<uint32> v = emptyVoxels(n);
    putVoxel(v, n, 3, 3, 2, 0x11111111u); // depth band ~[6,7]
    putVoxel(v, n, 3, 3, 4, 0x22222222u); // depth band ~[8,9]
    putVoxel(v, n, 3, 3, 6, 0x33333333u); // depth band ~[10,11]
    return v;
}

// Convert an index-space ray to the legacy raymarch coordinate space
// (root cube [1,2]^3 maps voxel index [0,n] via c = 1 + i/n). The ray
// parameter t is invariant under the uniform scale.
void toLegacyRay(int n, const Vec3 &o, const Vec3 &d, Vec3 &ot, Vec3 &dt) {
    ot = Vec3(1.0f + o.x / n, 1.0f + o.y / n, 1.0f + o.z / n);
    dt = Vec3(d.x / n, d.y / n, d.z / n);
}

int compareLegacyRay(VoxelOctree &tree, int n,
                     const Vec3 &o, const Vec3 &d) {
    LeafHit mine;
    bool newHit = exactFirstLeaf(tree, n, o, d, 0.0f, 1.0e9f, mine);

    Vec3 ot, dt;
    toLegacyRay(n, o, d, ot, dt);
    uint32 legacyPayload = 0;
    float legacyT = 0.0f;
    bool legacyHit = tree.raymarch(ot, dt, 0.0f, legacyPayload, legacyT);

    if (!task_check(newHit == legacyHit,
                    "new exact entry and legacy raymarch agree on hit presence",
                    __FILE__, __LINE__))
        return 1;
    if (newHit) {
        if (!task_check(mine.payload == legacyPayload,
                        "new exact payload agrees with legacy raymarch",
                        __FILE__, __LINE__))
            return 1;
        if (!task_check(std::fabs(mine.depth - legacyT) <= 2.0e-3f,
                        "new exact depth agrees with legacy raymarch",
                        __FILE__, __LINE__))
            return 1;
    }
    return 0;
}

} // anonymous namespace

// ===========================================================================
// Group covered_intervals
// ===========================================================================

static int case_interval_policy() {
    // Clipping, including closed tangents and fully outside intervals.
    std::vector<DepthInterval> raw;
    raw.push_back(DepthInterval{ -5.0f, 2.0f });
    raw.push_back(DepthInterval{ 3.0f, 9.0f });
    raw.push_back(DepthInterval{ 4.0f, 6.0f }); // tangent to near=4 after clip
    raw.push_back(DepthInterval{ 5.0f, 6.0f }); // entirely past far=4
    std::vector<DepthInterval> clipped = clipIntervals(raw, 0.0f, 4.0f);
    TASK_CHECK(clipped.size() == 3);
    TASK_CHECK(clipped[0].lo == 0.0f && clipped[0].hi == 2.0f);
    TASK_CHECK(clipped[1].lo == 3.0f && clipped[1].hi == 4.0f);
    TASK_CHECK(clipped[2].lo == 4.0f && clipped[2].hi == 4.0f);

    // Overlap and contact merging; the positive gap (2,3) survives.
    std::vector<DepthInterval> touching;
    touching.push_back(DepthInterval{ 0.0f, 1.0f });
    touching.push_back(DepthInterval{ 1.0f, 2.0f }); // contacts at 1
    touching.push_back(DepthInterval{ 3.0f, 4.0f }); // gap (2,3)
    std::vector<DepthInterval> merged = mergeTouching(touching);
    TASK_CHECK(merged.size() == 2);
    TASK_CHECK(merged[0].lo == 0.0f && merged[0].hi == 2.0f);
    TASK_CHECK(merged[1].lo == 3.0f && merged[1].hi == 4.0f);

    std::vector<DepthInterval> overlapping;
    overlapping.push_back(DepthInterval{ 0.0f, 5.0f });
    overlapping.push_back(DepthInterval{ 4.0f, 6.0f });
    std::vector<DepthInterval> mergedOverlap = mergeTouching(overlapping);
    TASK_CHECK(mergedOverlap.size() == 1);
    TASK_CHECK(mergedOverlap[0].lo == 0.0f && mergedOverlap[0].hi == 6.0f);

    // Cap rule: equal gaps -> nearest pair first, recomputed each merge.
    std::vector<DepthInterval> evenlyGapped;
    evenlyGapped.push_back(DepthInterval{ 0.0f, 1.0f });
    evenlyGapped.push_back(DepthInterval{ 2.0f, 3.0f });
    evenlyGapped.push_back(DepthInterval{ 4.0f, 5.0f });
    evenlyGapped.push_back(DepthInterval{ 6.0f, 7.0f });
    std::vector<DepthInterval> capped2 = capByGapMerge(mergeTouching(evenlyGapped), 2);
    TASK_CHECK(capped2.size() == 2);
    TASK_CHECK(capped2[0].lo == 0.0f && capped2[0].hi == 5.0f);
    TASK_CHECK(capped2[1].lo == 6.0f && capped2[1].hi == 7.0f);

    // Smallest gap wins; equal gaps across non-adjacent pairs -> nearer first.
    std::vector<DepthInterval> mixedGaps;
    mixedGaps.push_back(DepthInterval{ 0.0f, 10.0f });
    mixedGaps.push_back(DepthInterval{ 11.0f, 12.0f }); // gap 1 (near pair lo=0)
    mixedGaps.push_back(DepthInterval{ 20.0f, 30.0f }); // gap 8
    mixedGaps.push_back(DepthInterval{ 31.0f, 32.0f }); // gap 1 (far pair lo=20)
    std::vector<DepthInterval> capped3 = capByGapMerge(mixedGaps, 3);
    TASK_CHECK(capped3.size() == 3);
    TASK_CHECK(capped3[0].lo == 0.0f && capped3[0].hi == 12.0f); // near tie won
    TASK_CHECK(capped3[1].lo == 20.0f && capped3[1].hi == 30.0f);
    TASK_CHECK(capped3[2].lo == 31.0f && capped3[2].hi == 32.0f);

    std::vector<DepthInterval> capped2b = capByGapMerge(mixedGaps, 2);
    TASK_CHECK(capped2b.size() == 2);
    TASK_CHECK(capped2b[0].lo == 0.0f && capped2b[0].hi == 12.0f);
    TASK_CHECK(capped2b[1].lo == 20.0f && capped2b[1].hi == 32.0f); // then gap 1 pair

    // Full pipeline clips before merging/capping and never exceeds the cap.
    std::vector<DepthInterval> rawPipeline;
    for (int i = 0; i < 6; ++i)
        rawPipeline.push_back(DepthInterval{ float(i * 3), float(i * 3 + 1) });
    std::vector<DepthInterval> piped = buildCappedIntervals(rawPipeline, 0.0f, 20.0f, 2);
    TASK_CHECK(piped.size() == 2);
    for (size_t i = 0; i < piped.size(); ++i) {
        TASK_CHECK(piped[i].lo >= 0.0f && piped[i].hi <= 20.0f);
        TASK_CHECK(piped[i].lo <= piped[i].hi);
    }
    return 0;
}

static int case_empty_field() {
    Field f = makeField("empty", 8, emptyVoxels(8));
    BlockCamera cam = axisPinhole(4.0f, 4.0f, -4.0f, 0.5f, 8, 8, 1.0f, 30.0f);

    std::vector<DepthInterval> hints = buildBlockIntervals(*f.tree, f.n, cam, 0, 0, 4);
    TASK_CHECK(hints.empty());

    LeafHit h;
    TASK_CHECK(!exactFirstLeaf(*f.tree, f.n, Vec3(0.0f, 4.0f, 0.0f),
                               Vec3(1.0f, 0.0f, 0.0f), 1.0f, 30.0f, h));
    TASK_CHECK(!rayWithIntervals(*f.tree, f.n, Vec3(0.0f, 4.0f, 0.0f),
                                 Vec3(1.0f, 0.0f, 0.0f), 1.0f, 30.0f, hints, h));

    TASK_CHECK(checkBlockGrid(*f.tree, f.n, f.vox, cam, 0, 0, 4) == 0);
    return 0;
}

static int case_corner_projection_and_near_touch() {
    // Single voxel (7,7,0) whose perspective projection touches the block
    // rectangle only at the (NDC +1,+1) corner and whose near face sits
    // exactly on the near plane depth 4 (camera eye z=-4, forward +z).
    std::vector<uint32> vox = emptyVoxels(8);
    const uint32 kCorner = 0xC0000001u;
    putVoxel(vox, 8, 7, 7, 0, kCorner);
    Field f = makeField("corner", 8, vox);

    BlockCamera cam = axisPinhole(4.0f, 4.0f, -4.0f, 1.0f, 8, 8, 4.0f, 20.0f);
    std::vector<DepthInterval> hints = buildBlockIntervals(*f.tree, f.n, cam, 0, 0, 8);
    TASK_CHECK(hints.size() == 1);
    TASK_CHECK(std::fabs(hints[0].lo - 4.0f) < 1.0e-6f); // clipped to near (tangent)
    TASK_CHECK(std::fabs(hints[0].hi - 5.0f) < 1.0e-6f); // voxel z[0,1] -> depth [4,5]

    // The top-right pixel center ray (px=7,py=0, NDC 0.875,0.875) grazes into
    // the corner voxel and first meets it exactly at the near plane depth 4.
    Vec3 o, d;
    cameraPixelRay(cam, 7, 0, o, d);
    TASK_CHECK(std::fabs(o.x - 4.0f) < 1e-6f && std::fabs(o.z - (-4.0f)) < 1e-6f);
    if (compareRayThreeWay(*f.tree, f.n, f.vox, hints, o, d, 4.0f, 20.0f) != 0)
        return 1;

    LeafHit h;
    TASK_CHECK(exactFirstLeaf(*f.tree, 8, o, d, 4.0f, 20.0f, h));
    TASK_CHECK(h.payload == kCorner);
    TASK_CHECK(std::fabs(h.depth - 4.0f) < 1.0e-5f);
    TASK_CHECK(h.pathLength == 3 && h.path[0] == 4 && h.path[1] == 4 && h.path[2] == 4);

    // Whole block grid stays exactly equivalent to brute force.
    TASK_CHECK(checkBlockGrid(*f.tree, f.n, f.vox, cam, 0, 0, 8) == 0);
    return 0;
}

static int case_depth_layers_and_cap() {
    Field f = makeField("layers", 8, mixedDepthVoxels(8));
    BlockCamera cam = axisPinhole(4.0f, 4.0f, -4.0f, 0.25f, 8, 8, 1.0f, 30.0f);

    // Generous cap: three depth bands survive untouched (gaps of 1).
    std::vector<DepthInterval> wide = buildBlockIntervals(*f.tree, f.n, cam, 0, 0, 16);
    TASK_CHECK(wide.size() == 3);
    TASK_CHECK(std::fabs(wide[0].lo - 6.0f) < 1e-5f && std::fabs(wide[0].hi - 7.0f) < 1e-5f);
    TASK_CHECK(std::fabs(wide[1].lo - 8.0f) < 1e-5f && std::fabs(wide[1].hi - 9.0f) < 1e-5f);
    TASK_CHECK(std::fabs(wide[2].lo - 10.0f) < 1e-5f && std::fabs(wide[2].hi - 11.0f) < 1e-5f);

    // Cap 2: equal gaps -> nearest pair merged first -> [6,9] and [10,11].
    std::vector<DepthInterval> capped = buildBlockIntervals(*f.tree, f.n, cam, 0, 0, 2);
    TASK_CHECK(capped.size() == 2);
    TASK_CHECK(std::fabs(capped[0].lo - 6.0f) < 1e-5f &&
               std::fabs(capped[0].hi - 9.0f) < 1e-5f);
    TASK_CHECK(std::fabs(capped[1].lo - 10.0f) < 1e-5f &&
               std::fabs(capped[1].hi - 11.0f) < 1e-5f);

    // Both cap settings keep every pixel ray exactly consistent with brute force.
    TASK_CHECK(checkBlockGrid(*f.tree, f.n, f.vox, cam, 0, 0, 16) == 0);
    TASK_CHECK(checkBlockGrid(*f.tree, f.n, f.vox, cam, 0, 0, 2) == 0);

    // Rays aimed through each depth-layer leaf center: the full hint union
    // must agree with the brute-force foremost result for that ray, while
    // searching each band's own closed window must return exactly that band's
    // leaf (the interval jump-hint mechanism in action).
    const uint32_t expectPayload[3] = { 0x11111111u, 0x22222222u, 0x33333333u };
    const Vec3 centers[3] = { Vec3(3.5f, 3.5f, 2.5f), Vec3(3.5f, 3.5f, 4.5f),
                              Vec3(3.5f, 3.5f, 6.5f) };
    for (int i = 0; i < 3; ++i) {
        Vec3 o, d;
        rayThroughPoint(cam, centers[i], o, d);
        if (compareRayThreeWay(*f.tree, f.n, f.vox, wide, o, d, 1.0f, 30.0f) != 0)
            return 1;

        LeafHit bandHit;
        TASK_CHECK(exactFirstLeaf(*f.tree, f.n, o, d, wide[i].lo, wide[i].hi, bandHit));
        TASK_CHECK(bandHit.payload == expectPayload[i]);
        TASK_CHECK(std::fabs(bandHit.depth - float(6 + 2 * i)) < 1.0e-3f);
    }

    // A ray threading the whole column has its global foremost at the first
    // band even when all three intervals are offered as hints.
    Vec3 columnO(4.0f, 4.0f, -4.0f);
    Vec3 columnD(-0.03125f, -0.03125f, 1.0f); // pixel (3,4)-style gentle drift
    LeafHit columnHit;
    TASK_CHECK(rayWithIntervals(*f.tree, f.n, columnO, columnD, 1.0f, 30.0f,
                                wide, columnHit));
    TASK_CHECK(columnHit.payload == 0x11111111u);
    return 0;
}

// ===========================================================================
// Group rays
// ===========================================================================

static int case_pinhole_mixed_depth_three_way() {
    Field f = makeField("pinhole", 8, mixedDepthVoxels(8));
    BlockCamera cam = axisPinhole(4.0f, 4.0f, -4.0f, 0.25f, 8, 8, 1.0f, 30.0f);

    std::vector<DepthInterval> hints = buildBlockIntervals(*f.tree, f.n, cam, 0, 0, 4);
    TASK_CHECK(!hints.empty() && hints.size() <= 4);

    // All 64 primary rays of the single 8x8 block.
    TASK_CHECK(checkBlockGrid(*f.tree, f.n, f.vox, cam, 0, 0, 4) == 0);

    // Pixel (px=3,py=4) has NDC (-0.125,-0.125); with the narrow fov its
    // ray drifts gently through the x=y=3 column and threads all three depth
    // layers, so the exact entry must return the foremost layer payload.
    Vec3 o, d;
    cameraPixelRay(cam, 3, 4, o, d);
    LeafHit h;
    TASK_CHECK(exactFirstLeaf(*f.tree, 8, o, d, 1.0f, 30.0f, h));
    TASK_CHECK(h.payload == 0x11111111u);
    TASK_CHECK(std::fabs(h.depth - 6.0f) < 1.0e-3f);
    TASK_CHECK(rayWithIntervals(*f.tree, 8, o, d, 1.0f, 30.0f, hints, h));
    TASK_CHECK(h.payload == 0x11111111u);
    return 0;
}

static int case_ortho_boundary_adjacent_leaves_lex() {
    // Four distinct adjacent voxels sharing the ray line (x=3,y=3) at z=4;
    // the orthographic pixel grid with half-height 8 maps every pixel center
    // to an odd integer (x,y) grid boundary, so rays hug leaf borders.
    std::vector<uint32> vox = emptyVoxels(8);
    const uint32 p22 = 0xA1000001u; // (2,2,4) path [3,4,7]
    const uint32 p32 = 0xA2000002u; // (3,2,4) path [3,4,6]
    const uint32 p23 = 0xA3000003u; // (2,3,4) path [3,4,5]
    const uint32 p33 = 0xA4000004u; // (3,3,4) path [3,4,4] lex first
    putVoxel(vox, 8, 2, 2, 4, p22);
    putVoxel(vox, 8, 3, 2, 4, p32);
    putVoxel(vox, 8, 2, 3, 4, p23);
    putVoxel(vox, 8, 3, 3, 4, p33);
    // A face-sharing pair on another boundary line for extra coverage.
    putVoxel(vox, 8, 1, 1, 5, 0xA5000005u);
    putVoxel(vox, 8, 2, 1, 5, 0xA6000006u);
    Field f = makeField("orthobound", 8, vox);

    BlockCamera cam = axisOrtho(0.0f, 0.0f, -10.0f, 8.0f, 8, 8, 0.0f, 100.0f);

    // Pixel (px=5,py=2) center is exactly (x=3,y=3): the four-leaf corner.
    Vec3 o, d;
    cameraPixelRay(cam, 5, 2, o, d);
    TASK_CHECK(std::fabs(o.x - 3.0f) < 1e-6f && std::fabs(o.y - 3.0f) < 1e-6f);
    TASK_CHECK(d.x == 0.0f && d.y == 0.0f && d.z == 1.0f);

    std::vector<DepthInterval> hints = buildBlockIntervals(*f.tree, f.n, cam, 0, 0, 16);
    TASK_CHECK(compareRayThreeWay(*f.tree, f.n, f.vox, hints, o, d, 0.0f, 100.0f) == 0);

    LeafHit hOff, hOn;
    TASK_CHECK(exactFirstLeaf(*f.tree, 8, o, d, 0.0f, 100.0f, hOff));
    TASK_CHECK(rayWithIntervals(*f.tree, 8, o, d, 0.0f, 100.0f, hints, hOn));
    TASK_CHECK(hOff.hit && hOn.hit);
    TASK_CHECK(hOff.payload == p33 && hOn.payload == p33); // lex path [3,4,4]
    TASK_CHECK(hOff.pathLength == 3);
    TASK_CHECK(hOff.path[0] == 3 && hOff.path[1] == 4 && hOff.path[2] == 4);
    TASK_CHECK(std::fabs(hOff.depth - 14.0f) < 1.0e-5f); // z entry 4 + eye z -10

    // The whole boundary-aligned 8x8 grid, with generous and heavily capped
    // interval lists, must match the brute-force lex oracle everywhere.
    TASK_CHECK(checkBlockGrid(*f.tree, f.n, f.vox, cam, 0, 0, 16) == 0);
    TASK_CHECK(checkBlockGrid(*f.tree, f.n, f.vox, cam, 0, 0, 1) == 0);
    TASK_CHECK(checkBlockGrid(*f.tree, f.n, f.vox, cam, 0, 0, 3) == 0);
    return 0;
}

static int case_cross_near_big_leaf_and_far_cull() {
    std::vector<uint32> vox = emptyVoxels(8);
    const uint32 big = 0xDEADBEEFu;
    const uint32 preNear = 0x11110001u;
    const uint32 farAway = 0x22220002u;

    // Big solid 4x4x4 leaf mass crossing the near plane (z indices 1..4,
    // i.e. boxes z[1,5); camera eye z=-2, near depth 3.5 -> plane z=1.5).
    for (int z = 1; z <= 4; ++z)
        for (int y = 2; y <= 5; ++y)
            for (int x = 2; x <= 5; ++x)
                putVoxel(vox, 8, x, y, z, big);
    putVoxel(vox, 8, 4, 4, 0, preNear); // depth [2,3], before near 3.5
    putVoxel(vox, 8, 0, 0, 7, farAway); // depth [9,10], beyond far 8
    Field f = makeField("nearfar", 8, vox);

    BlockCamera cam = axisPinhole(4.0f, 4.0f, -2.0f, 0.8f, 8, 8, 3.5f, 8.0f);
    std::vector<DepthInterval> hints = buildBlockIntervals(*f.tree, f.n, cam, 0, 0, 4);
    TASK_CHECK(!hints.empty());
    for (size_t i = 0; i < hints.size(); ++i) {
        TASK_CHECK(hints[i].lo >= 3.5f - 1e-6f && hints[i].hi <= 8.0f + 1e-6f);
    }

    // Central forward ray cuts the big mass through the near plane: the
    // windowed foremost contact is at the near depth 3.5 with the big payload.
    Vec3 centerRayO(4.0f, 4.0f, -2.0f);
    Vec3 centerRayD(0.0f, 0.0f, 1.0f);
    TASK_CHECK(compareRayThreeWay(*f.tree, 8, f.vox, hints,
                                  centerRayO, centerRayD, 3.5f, 8.0f) == 0);
    LeafHit h;
    TASK_CHECK(exactFirstLeaf(*f.tree, 8, centerRayO, centerRayD, 3.5f, 8.0f, h));
    TASK_CHECK(h.hit && h.payload == big);
    TASK_CHECK(std::fabs(h.depth - 3.5f) < 1.0e-5f);

    // With the near window opened to 0 the pre-near voxel is the first hit,
    // proving the near clipping (not missing geometry) explains the result.
    TASK_CHECK(exactFirstLeaf(*f.tree, 8, centerRayO, centerRayD, 0.0f, 8.0f, h));
    TASK_CHECK(h.hit && h.payload == preNear);
    TASK_CHECK(std::fabs(h.depth - 2.0f) < 1.0e-5f);

    // Ray at the root corner line reaches only the far voxel: culled by far=8.
    Vec3 farRayO(0.0f, 0.0f, -2.0f);
    Vec3 farRayD(0.0f, 0.0f, 1.0f);
    TASK_CHECK(compareRayThreeWay(*f.tree, 8, f.vox, hints,
                                  farRayO, farRayD, 3.5f, 8.0f) == 0);
    TASK_CHECK(!exactFirstLeaf(*f.tree, 8, farRayO, farRayD, 3.5f, 8.0f, h));
    // The same leaf is real and reported once the far window is extended.
    TASK_CHECK(exactFirstLeaf(*f.tree, 8, farRayO, farRayD, 0.0f, 20.0f, h));
    TASK_CHECK(h.hit && h.payload == farAway);
    TASK_CHECK(std::fabs(h.depth - 9.0f) < 1.0e-5f);
    return 0;
}

static int case_zero_and_tiny_negative_directions() {
    std::vector<uint32> vox = emptyVoxels(8);
    const uint32 kLeaf = 0x77777777u;
    putVoxel(vox, 8, 2, 2, 2, kLeaf); // box [2,3]^3
    Field f = makeField("dirrules", 8, vox);

    LeafHit h;
    OracleHit o;

    // Two exact zero components, origin inside both parallel slabs.
    TASK_CHECK(exactFirstLeaf(*f.tree, 8, Vec3(2.5f, 2.5f, 0.0f),
                             Vec3(0.0f, 0.0f, 1.0f), 0.0f, 100.0f, h));
    TASK_CHECK(h.payload == kLeaf && std::fabs(h.depth - 2.0f) < 1e-6f);
    o = bruteRay(f.vox, 8, Vec3(2.5f, 2.5f, 0.0f), Vec3(0.0f, 0.0f, 1.0f), 0.0f, 100.0f);
    TASK_CHECK(o.hit && o.payload == kLeaf && std::fabs(o.depth - 2.0f) < 1e-6f);

    // Zero component parallel to its slab with origin outside -> no intersection.
    TASK_CHECK(!exactFirstLeaf(*f.tree, 8, Vec3(5.0f, 2.5f, 0.0f),
                               Vec3(0.0f, 0.0f, 1.0f), 0.0f, 100.0f, h));
    o = bruteRay(f.vox, 8, Vec3(5.0f, 2.5f, 0.0f), Vec3(0.0f, 0.0f, 1.0f), 0.0f, 100.0f);
    TASK_CHECK(!o.hit);

    // Zero component with origin exactly on the closed slab boundary -> hit.
    TASK_CHECK(exactFirstLeaf(*f.tree, 8, Vec3(2.0f, 2.5f, 0.0f),
                             Vec3(0.0f, 0.0f, 1.0f), 0.0f, 100.0f, h));
    TASK_CHECK(h.payload == kLeaf && std::fabs(h.depth - 2.0f) < 1e-6f);

    // One exact zero component on x/y while the nonzero axis is +x.
    TASK_CHECK(exactFirstLeaf(*f.tree, 8, Vec3(0.0f, 2.5f, 2.5f),
                             Vec3(1.0f, 0.0f, 0.0f), 0.0f, 100.0f, h));
    TASK_CHECK(h.payload == kLeaf && std::fabs(h.depth - 2.0f) < 1e-6f);

    // Tiny NEGATIVE x component keeps its real sign and magnitude (the legacy
    // raymarch epsilon clamp replaces |d|<1e-4 with a positive 1e-4, which
    // would reverse this ray). Use a power-of-two step so the contact depth is
    // exactly 1 in float arithmetic.
    const float tinyEps = 1.0f / 16384.0f; // 2^-14 ~ 6.1e-5, below the legacy clamp
    Vec3 tinyNegO(3.0f + tinyEps, 2.5f, 2.5f);
    Vec3 tinyNegD(-tinyEps, 0.0f, 0.0f);
    TASK_CHECK(exactFirstLeaf(*f.tree, 8, tinyNegO, tinyNegD, 0.0f, 1.0e6f, h));
    TASK_CHECK(h.payload == kLeaf && std::fabs(h.depth - 1.0f) < 1.0e-6f);
    o = bruteRay(f.vox, 8, tinyNegO, tinyNegD, 0.0f, 1.0e6f);
    TASK_CHECK(o.hit && o.payload == kLeaf && std::fabs(o.depth - 1.0f) < 1.0e-6f);

    // Tiny negative z drift toward the top face of the same leaf.
    const float tinyZEps = 1.0f / 131072.0f; // 2^-17 ~ 7.6e-6
    Vec3 tinyZNegO(2.5f, 2.5f, 3.0f + tinyZEps);
    Vec3 tinyZNegD(0.0f, 0.0f, -tinyZEps);
    TASK_CHECK(exactFirstLeaf(*f.tree, 8, tinyZNegO, tinyZNegD, 0.0f, 1.0e6f, h));
    TASK_CHECK(h.payload == kLeaf && std::fabs(h.depth - 1.0f) < 1.0e-6f);
    o = bruteRay(f.vox, 8, tinyZNegO, tinyZNegD, 0.0f, 1.0e6f);
    TASK_CHECK(o.hit && o.payload == kLeaf && std::fabs(o.depth - 1.0f) < 1.0e-6f);
    return 0;
}

static int case_both_cameras_bruteforce_grid() {
    const int n = 16;
    std::vector<uint32> vox = emptyVoxels(n);
    // Solid 4x4x2 cluster at different depths.
    for (int z = 2; z <= 3; ++z)
        for (int y = 2; y <= 5; ++y)
            for (int x = 2; x <= 5; ++x)
                putVoxel(vox, n, x, y, z, 0x1001u);
    // Thin wall at z=10.
    for (int y = 3; y <= 4; ++y)
        for (int x = 8; x <= 13; ++x)
            putVoxel(vox, n, x, y, 10, 0x1002u);
    // Isolated leaves and an adjacent pair.
    putVoxel(vox, n, 12, 12, 3, 0x1003u);
    putVoxel(vox, n, 3, 12, 13, 0x1004u);
    putVoxel(vox, n, 13, 4, 14, 0x1005u);
    putVoxel(vox, n, 7, 7, 7, 0x1006u);
    putVoxel(vox, n, 8, 7, 7, 0x1007u);

    Field f = makeField("bothcam", n, vox);

    BlockCamera pin = axisPinhole(8.0f, 8.0f, -6.0f, 0.5f, 16, 16, 1.0f, 40.0f);
    BlockCamera ortho = axisOrtho(8.0f, 8.0f, -6.0f, 9.0f, 16, 16, 1.0f, 40.0f);

    const int caps[3] = { 1, 2, 6 };
    const BlockCamera *cams[2] = { &pin, &ortho };
    for (int c = 0; c < 2; ++c) {
        for (int by = 0; by < 16; by += BlockPixels) {
            for (int bx = 0; bx < 16; bx += BlockPixels) {
                for (int k = 0; k < 3; ++k) {
                    if (checkBlockGrid(*f.tree, n, f.vox, *cams[c],
                                       bx, by, caps[k]) != 0)
                        return 1;
                }
            }
        }
    }
    return 0;
}

// ===========================================================================
// Group compatibility
// ===========================================================================

static int case_legacy_raymarch_agreement() {
    std::vector<uint32> vox = mixedDepthVoxels(8);
    // Add the baseline-style solid cube so the agreement set covers a mass.
    for (int z = 2; z < 6; ++z)
        for (int y = 2; y < 6; ++y)
            for (int x = 2; x < 6; ++x)
                putVoxel(vox, 8, x, y, z, 0x3456789Au);
    Field f = makeField("legacy", 8, vox);

    // Clean deterministic rays with all components nonzero and non-integer
    // phases, so the legacy epsilon clamp is inactive and boundary ties do not
    // perturb the comparison.
    for (int k = 0; k < 24; ++k) {
        float ox = -2.3f + 0.37f * float((k * 13) % 11);
        float oy = 0.7f + 0.53f * float((k * 17) % 13);
        float oz = -1.9f + 0.41f * float((k * 19) % 12);
        float dx = 0.31f + 0.07f * float((k * 7) % 5);
        float dy = 0.29f + 0.06f * float((k * 11) % 5);
        float dz = 0.33f + 0.08f * float((k * 13) % 5);
        if (k % 3 == 0) dx = -dx;
        if (k % 5 == 0) dy = -dy;
        if (k % 7 == 0) dz = -dz;
        if (compareLegacyRay(*f.tree, 8, Vec3(ox, oy, oz),
                             Vec3(dx, dy, dz)) != 0)
            return 1;
    }

    // The exact baseline probes (index-space equivalents).
    if (compareLegacyRay(*f.tree, 8, Vec3(-8.0f, 3.44f, 4.48f),
                         Vec3(8.0f, 0.0f, 0.0f)) != 0)
        return 1;
    return 0;
}

static int case_save_reload_roundtrip() {
    Field f = makeField("reload8", 8, mixedDepthVoxels(8), true);
    TASK_CHECK(!f.octPath.empty());

    VoxelOctree reloaded(f.octPath.c_str());
    BlockCamera cam = axisPinhole(4.0f, 4.0f, -4.0f, 0.25f, 8, 8, 1.0f, 30.0f);

    std::vector<DepthInterval> hints =
        buildBlockIntervals(reloaded, 8, cam, 0, 0, 4);
    TASK_CHECK(!hints.empty() && hints.size() <= 4);
    TASK_CHECK(checkBlockGrid(reloaded, 8, f.vox, cam, 0, 0, 4) == 0);

    // The reloaded compact words also drive the original raymarch path; use
    // pixel (3,4), whose gentle drift threads the depth-layer column.
    Vec3 pixO, pixD, ot, dt;
    cameraPixelRay(cam, 3, 4, pixO, pixD);
    toLegacyRay(8, pixO, pixD, ot, dt);
    uint32 payload = 0;
    float t = 0.0f;
    TASK_CHECK(reloaded.raymarch(ot, dt, 0.0f, payload, t));
    TASK_CHECK(payload == 0x11111111u);
    return 0;
}

static int case_large_offset_tree_and_coarse_rayscale() {
    const int n = 32;
    std::vector<uint32> vox(static_cast<size_t>(n) * n * n, 0u);
    for (int z = 0; z < n; ++z)
        for (int y = 0; y < n; ++y)
            for (int x = 0; x < n; ++x)
                putVoxel(vox, n, x, y, z,
                         1u + uint32(x + n * y + n * n * z));
    Field f = makeField("n32large", n, vox, true);

    // The dense 32^3 tree forces the >14-bit offset insertion encoding.
    const uint32 *words = f.tree->octreeWords();
    uint64 count = f.tree->octreeWordCount();
    TASK_CHECK(words != nullptr && count > 16384);
    bool hasLargeFlag = false;
    for (uint64 i = 0; i < count; ++i) {
        if (words[i] & 0x10000u) { hasLargeFlag = true; break; }
    }
    TASK_CHECK(hasLargeFlag);

    // New exact entry on the in-memory large-offset tree vs brute force.
    for (int k = 0; k < 10; ++k) {
        Vec3 o(-4.0f + 0.9f * float((k * 13) % 37),
               1.3f + 0.7f * float((k * 17) % 31),
               -3.0f + 1.1f * float((k * 19) % 33));
        Vec3 d(0.83f + 0.05f * float(k % 4),
               0.71f + 0.06f * float((k + 1) % 4),
               0.91f + 0.04f * float((k + 2) % 4));
        if (k % 2 == 0) d.x = -d.x;
        OracleHit oracle = bruteRay(vox, n, o, d, 0.0f, 1.0e9f);
        LeafHit h;
        bool newHit = exactFirstLeaf(*f.tree, n, o, d, 0.0f, 1.0e9f, h);
        TASK_CHECK(newHit == oracle.hit);
        TASK_CHECK(h.hit == oracle.hit);
        if (oracle.hit) {
            TASK_CHECK(h.payload == oracle.payload);
            TASK_CHECK(leafPathEqualsOracle(h, oracle));
        }
    }

    // File roundtrip of the large tree and the legacy rayScale paths.
    VoxelOctree loaded(f.octPath.c_str());
    LeafHit h;
    TASK_CHECK(exactFirstLeaf(loaded, n, Vec3(0.37f, 16.7f, 16.3f),
                              Vec3(1.0f, 0.13f, -0.21f), 0.0f, 1.0e9f, h));
    TASK_CHECK(h.hit);

    Vec3 ot(1.0f + 0.37f / n, 1.0f + 16.7f / n, 1.0f + 16.3f / n);
    Vec3 dt(1.0f / n, 0.13f / n, -0.21f / n);
    uint32 normal = 0;
    float t = 0.0f;
    TASK_CHECK(loaded.raymarch(ot, dt, 0.0f, normal, t)); // exact legacy path
    TASK_CHECK(loaded.raymarch(ot, dt, 0.5f, normal, t));  // coarse rayScale path
    TASK_CHECK(loaded.raymarch(ot, dt, 2.0f, normal, t));  // aggressive coarse scale
    return 0;
}

// ===========================================================================
// Registration (driven by task_support/driver.c; no main in this file)
// ===========================================================================

const struct task_case task_cases[] = {
    { "covered_intervals", "policy_clip_merge_contact_cap_tie", case_interval_policy },
    { "covered_intervals", "empty_field_block_is_empty", case_empty_field },
    { "covered_intervals", "corner_projection_and_near_touch", case_corner_projection_and_near_touch },
    { "covered_intervals", "depth_layers_same_block_and_cap", case_depth_layers_and_cap },

    { "rays", "pinhole_mixed_depth_three_way", case_pinhole_mixed_depth_three_way },
    { "rays", "ortho_boundary_adjacent_leaves_lex_tie", case_ortho_boundary_adjacent_leaves_lex },
    { "rays", "cross_near_big_leaf_and_far_cull", case_cross_near_big_leaf_and_far_cull },
    { "rays", "zero_and_tiny_negative_directions", case_zero_and_tiny_negative_directions },
    { "rays", "both_cameras_bruteforce_grid", case_both_cameras_bruteforce_grid },

    { "compatibility", "legacy_raymarch_agreement", case_legacy_raymarch_agreement },
    { "compatibility", "octree_save_reload_roundtrip", case_save_reload_roundtrip },
    { "compatibility", "n32_large_offset_and_coarse_rayscale", case_large_offset_tree_and_coarse_rayscale },
};

const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
