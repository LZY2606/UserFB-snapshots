#include "check.h"
#include "core/glyph-mipmap.h"
#include "core/edge-coloring.h"

#include <cmath>
#include <cstddef>
#include <vector>

using namespace msdfgen;

namespace {

constexpr float SENTINEL = -123.0f;
constexpr double DISTANCE_PX = 2.0;

// Right triangle with a sharp 90-degree corner at the origin; the diagonal edge
// is deliberately placed so it never crosses an 8x8 sub-pixel sample center.
Shape makeTriangle() {
    Shape shape;
    Contour &c = shape.addContour();
    c.addEdge(EdgeHolder(Point2(0, 0), Point2(2, 0)));
    c.addEdge(EdgeHolder(Point2(2, 0), Point2(0, 2)));
    c.addEdge(EdgeHolder(Point2(0, 2), Point2(0, 0)));
    shape.normalize();
    edgeColoringSimple(shape, 3.0);
    return shape;
}

// Square ring: outer CCW contour with a clockwise hole, resolved by non-zero winding.
Shape makeRing() {
    Shape shape;
    Contour &outer = shape.addContour();
    outer.addEdge(EdgeHolder(Point2(0, 0), Point2(4, 0)));
    outer.addEdge(EdgeHolder(Point2(4, 0), Point2(4, 4)));
    outer.addEdge(EdgeHolder(Point2(4, 4), Point2(0, 4)));
    outer.addEdge(EdgeHolder(Point2(0, 4), Point2(0, 0)));
    Contour &inner = shape.addContour();
    inner.addEdge(EdgeHolder(Point2(1, 1), Point2(1, 3)));
    inner.addEdge(EdgeHolder(Point2(1, 3), Point2(3, 3)));
    inner.addEdge(EdgeHolder(Point2(3, 3), Point2(3, 1)));
    inner.addEdge(EdgeHolder(Point2(3, 1), Point2(1, 1)));
    shape.normalize();
    edgeColoringSimple(shape, 3.0);
    return shape;
}

// Two rectangles sharing the edge x = 1; overlapping contours must stay uniformly filled.
Shape makeTwoRects() {
    Shape shape;
    Contour &a = shape.addContour();
    a.addEdge(EdgeHolder(Point2(0, 0), Point2(1, 0)));
    a.addEdge(EdgeHolder(Point2(1, 0), Point2(1, 2)));
    a.addEdge(EdgeHolder(Point2(1, 2), Point2(0, 2)));
    a.addEdge(EdgeHolder(Point2(0, 2), Point2(0, 0)));
    Contour &b = shape.addContour();
    b.addEdge(EdgeHolder(Point2(1, 0), Point2(2, 0)));
    b.addEdge(EdgeHolder(Point2(2, 0), Point2(2, 2)));
    b.addEdge(EdgeHolder(Point2(2, 2), Point2(1, 2)));
    b.addEdge(EdgeHolder(Point2(1, 2), Point2(1, 0)));
    shape.normalize();
    edgeColoringSimple(shape, 3.0);
    return shape;
}

struct LevelSet {
    std::vector<std::vector<float> > buffers;
    std::vector<GlyphMipTarget> targets;
};

// Builds a halving chain (width,height) -> ... -> 1x1 with one tightly packed buffer per level.
LevelSet makeChain(int width, int height) {
    LevelSet set;
    int w = width, h = height;
    while (true) {
        set.buffers.emplace_back((size_t) 4*w*h, SENTINEL);
        GlyphMipTarget target = { set.buffers.back().data(), set.buffers.back().size(), (size_t) 4*w, 0, 0, w, h };
        set.targets.push_back(target);
        if (w == 1 && h == 1)
            break;
        w = (w+1)/2, h = (h+1)/2;
    }
    return set;
}

const GlyphMipTarget &lastTarget(const LevelSet &set) {
    return set.targets.back();
}

// Bilinear sample of the coverage channel using the same normalized coordinates as the preview.
float sampleCoverageForCheck(const GlyphMipTarget &t, double u, double v) {
    double fx = u*t.width-.5;
    double fy = v*t.height-.5;
    int rawX = (int) std::floor(fx), rawY = (int) std::floor(fy);
    int x0 = std::max(0, std::min(rawX, t.width-1)), x1 = std::max(0, std::min(rawX+1, t.width-1));
    int y0 = std::max(0, std::min(rawY, t.height-1)), y1 = std::max(0, std::min(rawY+1, t.height-1));
    double tx = fx-rawX, ty = fy-rawY;
    const float *base = t.pixels+(size_t) t.y*t.stride+(size_t) 4*t.x;
    auto a = [&](int px, int py) { return base[(size_t) py*t.stride+(size_t) 4*px+3]; };
    float lo = a(x0, y0)+(float) tx*(a(x1, y0)-a(x0, y0));
    float hi = a(x0, y1)+(float) tx*(a(x1, y1)-a(x0, y1));
    return lo+(float) ty*(hi-lo);
}

bool allFinite(const LevelSet &set) {
    for (size_t level = 0; level < set.targets.size(); ++level) {
        const GlyphMipTarget &t = set.targets[level];
        const float *base = t.pixels+(size_t) t.y*t.stride+(size_t) 4*t.x;
        for (int y = 0; y < t.height; ++y)
            for (int x = 0; x < t.width; ++x)
                for (int c = 0; c < 4; ++c)
                    if (!std::isfinite(base[(size_t) y*t.stride+(size_t) 4*x+c]))
                        return false;
    }
    return true;
}

bool coverageInRange(const LevelSet &set) {    for (size_t level = 0; level < set.targets.size(); ++level) {
        const GlyphMipTarget &t = set.targets[level];
        const float *base = t.pixels+(size_t) t.y*t.stride+(size_t) 4*t.x;
        for (int y = 0; y < t.height; ++y)
            for (int x = 0; x < t.width; ++x) {
                float a = base[(size_t) y*t.stride+(size_t) 4*x+3];
                if (a < 0.f || a > 1.f)
                    return false;
            }
    }
    return true;
}

// ---------------------------------------------------------------------------
// mipCoverage: sharp corner, ring with hole, two adjacent rectangles
// ---------------------------------------------------------------------------

int testTriangleCoverage() {
    Shape shape = makeTriangle();
    LevelSet set = makeChain(8, 4);
    TASK_CHECK(generateGlyphMips(shape, 0, 0, 4, 2, DISTANCE_PX, FILL_NONZERO, set.targets));
    TASK_CHECK(set.targets.size() == 4);
    TASK_CHECK(allFinite(set));
    TASK_CHECK(coverageInRange(set));
    // Triangle area 2 over a region of 8 -> a quarter of the 1x1 texel is covered.
    TASK_CHECK(std::fabs(lastTarget(set).pixels[3]-0.25f) < 0.02f);
    // The MSDF core must produce distinct channels somewhere near the sharp corner.
    const GlyphMipTarget &t0 = set.targets[0];
    bool distinctChannels = false;
    for (int y = 0; y < t0.height && !distinctChannels; ++y)
        for (int x = 0; x < t0.width && !distinctChannels; ++x) {
            const float *p = t0.pixels+(size_t) 4*x+(size_t) y*t0.stride;
            if (p[0] != p[1] || p[1] != p[2])
                distinctChannels = true;
        }
    TASK_CHECK(distinctChannels);
    // A texel fully inside the triangle has unit coverage, and one fully outside is empty.
    TASK_CHECK(std::fabs(t0.pixels[3]-1.f) < 1e-6f);
    TASK_CHECK(t0.pixels[((t0.height-1)*t0.stride)+(t0.width-1)*4+3] == 0.f);
    return 0;
}

int testRingCoverage() {
    Shape shape = makeRing();
    LevelSet set = makeChain(8, 8);
    TASK_CHECK(generateGlyphMips(shape, 0, 0, 4, 4, DISTANCE_PX, FILL_NONZERO, set.targets));
    TASK_CHECK(coverageInRange(set));
    // Center texel of the finest level sits entirely inside the hole.
    const GlyphMipTarget &t0 = set.targets[0];
    TASK_CHECK(t0.pixels[((size_t) 4*t0.stride)+(size_t) 4*4+3] == 0.f);
    // Outer corner texel is fully filled.
    TASK_CHECK(t0.pixels[3] == 1.f);
    // 1x1 coverage equals the ink area ratio: (16 - 4) / 16 = 0.75.
    TASK_CHECK(std::fabs(lastTarget(set).pixels[3]-0.75f) < 0.02f);
    // The same ring under the even-odd rule must keep the identical area average.
    LevelSet odd = makeChain(8, 8);
    TASK_CHECK(generateGlyphMips(shape, 0, 0, 4, 4, DISTANCE_PX, FILL_ODD, odd.targets));
    TASK_CHECK(std::fabs(lastTarget(odd).pixels[3]-lastTarget(set).pixels[3]) < 1e-6f);
    return 0;
}

int testAdjacentRectsCoverage() {
    Shape shape = makeTwoRects();
    LevelSet set = makeChain(8, 8);
    TASK_CHECK(generateGlyphMips(shape, 0, 0, 2, 2, DISTANCE_PX, FILL_NONZERO, set.targets));
    TASK_CHECK(coverageInRange(set));
    const GlyphMipTarget &t0 = set.targets[0];
    // Texels on both sides of the shared edge are fully covered.
    TASK_CHECK(t0.pixels[3*4+3] == 1.f);
    TASK_CHECK(t0.pixels[4*4+3] == 1.f);
    // The union covers the whole region, so the 1x1 texel is fully inked.
    TASK_CHECK(std::fabs(lastTarget(set).pixels[3]-1.f) < 0.02f);
    return 0;
}

// ---------------------------------------------------------------------------
// mipPlacement: rectangle origins, strides, capacities and failure atomicity
// ---------------------------------------------------------------------------

int testOffsetAndStride() {
    Shape shape = makeTwoRects();
    // A padded shared atlas buffer with the 4x4 level inset from the buffer origin.
    std::vector<float> atlas(12*10*4, SENTINEL);
    const size_t stride = 12*4;
    std::vector<float> level2(2*2*4, SENTINEL);
    std::vector<float> level1(1*1*4, SENTINEL);
    std::vector<GlyphMipTarget> targets(3);
    targets[0] = { atlas.data(), atlas.size(), stride, 2, 1, 4, 4 };
    targets[1] = { level2.data(), level2.size(), 2*4, 0, 0, 2, 2 };
    targets[2] = { level1.data(), level1.size(), 4, 0, 0, 1, 1 };
    TASK_CHECK(generateGlyphMips(shape, 0, 0, 2, 2, DISTANCE_PX, FILL_NONZERO, targets));

    // Every float outside the inset 4x4 rectangle must remain untouched.
    bool untouched = true;
    for (int y = 0; y < 10 && untouched; ++y)
        for (int x = 0; x < 12 && untouched; ++x) {
            bool inside = x >= 2 && x < 6 && y >= 1 && y < 5;
            if (!inside && atlas[(size_t) y*stride+(size_t) 4*x] != SENTINEL)
                untouched = false;
        }
    TASK_CHECK(untouched);
    // And every pixel inside the rectangle must have been written.
    bool written = true;
    const float *base = atlas.data()+stride+2*4;
    for (int y = 0; y < 4 && written; ++y)
        for (int x = 0; x < 4 && written; ++x)
            for (int c = 0; c < 4; ++c)
                if (base[(size_t) y*stride+(size_t) 4*x+c] == SENTINEL)
                    written = false;
    TASK_CHECK(written);
    return 0;
}

int testFailuresDoNotWrite() {
    Shape shape = makeTwoRects();

    // Capacity short by one float: validation must fail before the first write.
    {
        std::vector<float> buffer(4*4*4, SENTINEL);
        std::vector<float> small(2*2*4, SENTINEL);
        std::vector<float> one(4, SENTINEL);
        std::vector<GlyphMipTarget> targets = {
            { buffer.data(), buffer.size(), 4*4, 0, 0, 4, 4 },
            { small.data(), small.size(), 2*4, 0, 0, 2, 2 },
            { one.data(), 3, 4, 0, 0, 1, 1 }
        };
        TASK_CHECK(!generateGlyphMips(shape, 0, 0, 2, 2, DISTANCE_PX, FILL_NONZERO, targets));
        TASK_CHECK(one == std::vector<float>(4, SENTINEL));
        TASK_CHECK(buffer == std::vector<float>(4*4*4, SENTINEL));
    }

    // Rectangle reaching past the buffer end.
    {
        std::vector<float> buffer(8*8, SENTINEL);
        std::vector<GlyphMipTarget> targets = {
            { buffer.data(), buffer.size(), 8, 6, 6, 4, 4 }
        };
        TASK_CHECK(!generateGlyphMips(shape, 0, 0, 2, 2, DISTANCE_PX, FILL_NONZERO, targets));
        TASK_CHECK(buffer == std::vector<float>(8*8, SENTINEL));
    }

    // Stride narrower than the rectangle width.
    {
        std::vector<float> buffer(4*4*4, SENTINEL);
        std::vector<GlyphMipTarget> targets = {
            { buffer.data(), buffer.size(), 4*3, 0, 0, 4, 4 }
        };
        TASK_CHECK(!generateGlyphMips(shape, 0, 0, 2, 2, DISTANCE_PX, FILL_NONZERO, targets));
        TASK_CHECK(buffer == std::vector<float>(4*4*4, SENTINEL));
    }

    // Negative origin, null pixels, non-positive distance, degenerate region.
    {
        std::vector<float> buffer(4*4*4, SENTINEL);
        std::vector<GlyphMipTarget> neg = { { buffer.data(), buffer.size(), 4*4, -1, 0, 4, 4 } };
        TASK_CHECK(!generateGlyphMips(shape, 0, 0, 2, 2, DISTANCE_PX, FILL_NONZERO, neg));
        std::vector<GlyphMipTarget> nullTarget = { { NULL, buffer.size(), 4*4, 0, 0, 4, 4 } };
        TASK_CHECK(!generateGlyphMips(shape, 0, 0, 2, 2, DISTANCE_PX, FILL_NONZERO, nullTarget));
        std::vector<GlyphMipTarget> ok = { { buffer.data(), buffer.size(), 4*4, 0, 0, 4, 4 } };
        TASK_CHECK(!generateGlyphMips(shape, 0, 0, 2, 2, 0.0, FILL_NONZERO, ok));
        TASK_CHECK(!generateGlyphMips(shape, 2, 0, 2, 2, DISTANCE_PX, FILL_NONZERO, ok));
        std::vector<GlyphMipTarget> empty;
        TASK_CHECK(!generateGlyphMips(shape, 0, 0, 2, 2, DISTANCE_PX, FILL_NONZERO, empty));
        TASK_CHECK(buffer == std::vector<float>(4*4*4, SENTINEL));
    }

    // Halving-chain violations: wrong next size and a chain not ending at 1x1.
    {
        std::vector<float> a(4*4*4, SENTINEL), b(3*3*4, SENTINEL);
        std::vector<GlyphMipTarget> badHalving = {
            { a.data(), a.size(), 4*4, 0, 0, 4, 4 },
            { b.data(), b.size(), 3*4, 0, 0, 3, 3 }
        };
        TASK_CHECK(!generateGlyphMips(shape, 0, 0, 2, 2, DISTANCE_PX, FILL_NONZERO, badHalving));
        std::vector<float> c(2*2*4, SENTINEL);
        std::vector<GlyphMipTarget> noSingleton = {
            { a.data(), a.size(), 4*4, 0, 0, 4, 4 },
            { c.data(), c.size(), 2*4, 0, 0, 2, 2 }
        };
        TASK_CHECK(!generateGlyphMips(shape, 0, 0, 2, 2, DISTANCE_PX, FILL_NONZERO, noSingleton));
        TASK_CHECK(a == std::vector<float>(4*4*4, SENTINEL));
    }
    return 0;
}

int testTwoIconsIsolation() {
    Shape first = makeTwoRects();
    Shape second = makeRing();
    // Two glyph atlases placed side by side in one row of buffers.
    std::vector<float> atlas(2*4*4*4, SENTINEL);
    std::vector<float> smallA(2*2*4, SENTINEL), smallB(2*2*4, SENTINEL);
    std::vector<float> oneA(4, SENTINEL), oneB(4, SENTINEL);
    std::vector<GlyphMipTarget> iconA = {
        { atlas.data(), atlas.size(), 4*4, 0, 0, 4, 4 },
        { smallA.data(), smallA.size(), 2*4, 0, 0, 2, 2 },
        { oneA.data(), oneA.size(), 4, 0, 0, 1, 1 }
    };
    std::vector<GlyphMipTarget> iconB = {
        { atlas.data()+4*4*4, atlas.size()-4*4*4, 4*4, 0, 0, 4, 4 },
        { smallB.data(), smallB.size(), 2*4, 0, 0, 2, 2 },
        { oneB.data(), oneB.size(), 4, 0, 0, 1, 1 }
    };
    TASK_CHECK(generateGlyphMips(first, 0, 0, 2, 2, DISTANCE_PX, FILL_NONZERO, iconA));
    TASK_CHECK(generateGlyphMips(second, 0, 0, 4, 4, DISTANCE_PX, FILL_NONZERO, iconB));
    const std::vector<float> snapshot = atlas;
    const std::vector<float> smallBSnapshot = smallB, oneBSnapshot = oneB;

    // A failing third call into the same atlas must not disturb either existing icon.
    std::vector<GlyphMipTarget> broken = iconB;
    broken[2].capacity = 1;
    TASK_CHECK(!generateGlyphMips(second, 0, 0, 4, 4, DISTANCE_PX, FILL_NONZERO, broken));
    TASK_CHECK(atlas == snapshot);
    TASK_CHECK(smallB == smallBSnapshot);
    TASK_CHECK(oneB == oneBSnapshot);
    return 0;
}

// ---------------------------------------------------------------------------
// mipPreview: LOD interpolation, continuity and clamping
// ---------------------------------------------------------------------------

int testLodZeroDistanceRoute() {
    Shape shape = makeTriangle();
    LevelSet set = makeChain(8, 4);
    TASK_CHECK(generateGlyphMips(shape, 0, 0, 4, 2, DISTANCE_PX, FILL_NONZERO, set.targets));
    // Deep inside the triangle the distance route reconstructs full coverage.
    TASK_CHECK(previewGlyphMip(set.targets, 0.1, 0.1, 0.0, DISTANCE_PX) > 0.9f);
    // Outside the diagonal edge it reconstructs empty coverage.
    TASK_CHECK(previewGlyphMip(set.targets, 0.9, 0.9, 0.0, DISTANCE_PX) < 0.1f);
    // Negative LOD clamps to the level-0 distance route.
    TASK_CHECK(previewGlyphMip(set.targets, 0.1, 0.1, -3.0, DISTANCE_PX)
        == previewGlyphMip(set.targets, 0.1, 0.1, 0.0, DISTANCE_PX));
    return 0;
}

int testLodBlendingAndContinuity() {
    Shape shape = makeTriangle();
    LevelSet set = makeChain(8, 4);
    TASK_CHECK(generateGlyphMips(shape, 0, 0, 4, 2, DISTANCE_PX, FILL_NONZERO, set.targets));
    const double u = 0.25, v = 0.25;

    // At integer LODs 1..3 the preview equals the area level's own bilinear sample.
    for (int lod = 1; lod < (int) set.targets.size(); ++lod)
        TASK_CHECK(previewGlyphMip(set.targets, u, v, lod, DISTANCE_PX)
            == sampleCoverageForCheck(set.targets[lod], u, v));

    // Crossing LOD 1 must be continuous between the distance route and the area route.
    float belowOne = previewGlyphMip(set.targets, u, v, 1.0-1e-3, DISTANCE_PX);
    float atOne = previewGlyphMip(set.targets, u, v, 1.0, DISTANCE_PX);
    TASK_CHECK(std::fabs(belowOne-atOne) < 0.02f);

    // Crossing an interior LOD must be continuous as well.
    float belowTwo = previewGlyphMip(set.targets, u, v, 2.0-1e-3, DISTANCE_PX);
    float atTwo = previewGlyphMip(set.targets, u, v, 2.0, DISTANCE_PX);
    TASK_CHECK(std::fabs(belowTwo-atTwo) < 0.02f);

    // The midpoint blend is the arithmetic mean of the two neighboring levels.
    float mean = 0.5f*(previewGlyphMip(set.targets, u, v, 1.0, DISTANCE_PX)
        +previewGlyphMip(set.targets, u, v, 2.0, DISTANCE_PX));
    TASK_CHECK(std::fabs(previewGlyphMip(set.targets, u, v, 1.5, DISTANCE_PX)-mean) < 1e-6f);

    // LODs past the last level clamp to the nearest valid (last) level.
    TASK_CHECK(previewGlyphMip(set.targets, u, v, 100.0, DISTANCE_PX)
        == previewGlyphMip(set.targets, u, v, 3.0, DISTANCE_PX));
    return 0;
}

int testRingPreviewHole() {
    Shape shape = makeRing();
    LevelSet set = makeChain(8, 8);
    TASK_CHECK(generateGlyphMips(shape, 0, 0, 4, 4, DISTANCE_PX, FILL_NONZERO, set.targets));
    // At the finest area level the hole center is sampled from fully empty hole texels.
    TASK_CHECK(previewGlyphMip(set.targets, 0.5, 0.5, 1.0, DISTANCE_PX) < 0.05f);
    // The distance route agrees that the hole center is outside the shape.
    TASK_CHECK(previewGlyphMip(set.targets, 0.5, 0.5, 0.0, DISTANCE_PX) < 0.1f);
    // At the coarsest level the hole is averaged into the ring's 0.75 ink-area ratio.
    TASK_CHECK(std::fabs(previewGlyphMip(set.targets, 0.5, 0.5, 3.0, DISTANCE_PX)-0.75f) < 0.02f);
    // A fully inked corner stays full on the distance route and the finest area level.
    TASK_CHECK(previewGlyphMip(set.targets, 0.0625, 0.0625, 0.0, DISTANCE_PX) > 0.9f);
    TASK_CHECK(previewGlyphMip(set.targets, 0.0625, 0.0625, 1.0, DISTANCE_PX) > 0.95f);
    // Coverage stays within [0, 1] for arbitrary fractional LODs.
    for (double lod = 0.0; lod <= 3.0; lod += 0.25) {
        float value = previewGlyphMip(set.targets, 0.5, 0.5, lod, DISTANCE_PX);
        TASK_CHECK(value >= 0.f && value <= 1.f);
    }
    return 0;
}

} // namespace

const struct task_case task_cases[] = {
    { "mipCoverage", "triangleSharpCorner", testTriangleCoverage },
    { "mipCoverage", "ringHole", testRingCoverage },
    { "mipCoverage", "adjacentRectangles", testAdjacentRectsCoverage },
    { "mipPlacement", "offsetAndPaddedStride", testOffsetAndStride },
    { "mipPlacement", "failuresDoNotWrite", testFailuresDoNotWrite },
    { "mipPlacement", "twoIconsIsolation", testTwoIconsIsolation },
    { "mipPreview", "lodZeroDistanceRoute", testLodZeroDistanceRoute },
    { "mipPreview", "lodBlendingAndContinuity", testLodBlendingAndContinuity },
    { "mipPreview", "ringHolePreview", testRingPreviewHole }
};

const size_t task_case_count = sizeof(task_cases)/sizeof(task_cases[0]);
