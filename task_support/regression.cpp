// Regression cases for the per-shape MSDF mip-chain entry points.
// Registers the three groups expected by task_support/driver.c:
//   mipCoverage  - 8x8 sub-pixel fill coverage for a sharp corner, a ring hole
//                   and two adjacent rectangles (plus the canonical square)
//   mipPlacement  - strided / offset destination rectangles, atomic failure
//                   and isolation of icons sharing one buffer
//   mipPreview    - floating-LOD interpolation between the renderSDF level-0
//                   preview and the area coverage levels
#include "check.h"

#include "core/glyph-mipmap.h"
#include "msdfgen.h"

#include <cmath>
#include <cstdio>
#include <utility>
#include <vector>

using namespace msdfgen;

namespace {

constexpr float SENTINEL = -1234.5f;
constexpr int GRID = 8;
constexpr int CHANNELS_PER_PIXEL = 4;

// ---------------------------------------------------------------------------
// Shape examples
// ---------------------------------------------------------------------------

// Unit square [0,1] x [0,1]; when framed by the region [0,2] x [0,2] it covers
// exactly one quarter of every mip level.
Shape makeUnitSquare() {
    Shape shape;
    Contour &c = shape.addContour();
    c.addEdge(EdgeHolder(Point2(0, 0), Point2(0, 1)));
    c.addEdge(EdgeHolder(Point2(0, 1), Point2(1, 1)));
    c.addEdge(EdgeHolder(Point2(1, 1), Point2(1, 0)));
    c.addEdge(EdgeHolder(Point2(1, 0), Point2(0, 0)));
    edgeColoringSimple(shape, 3.0);
    return shape;
}

// Triangle with an acute tip at (1, 0.5) (about 53 degrees).
Shape makeSharpTriangle() {
    Shape shape;
    Contour &c = shape.addContour();
    c.addEdge(EdgeHolder(Point2(0, 0), Point2(1, 0.5)));
    c.addEdge(EdgeHolder(Point2(1, 0.5), Point2(0, 1)));
    c.addEdge(EdgeHolder(Point2(0, 1), Point2(0, 0)));
    edgeColoringSimple(shape, 3.0);
    return shape;
}

// Outer square [0,2]^2 with a reversed inner square hole [0.75,1.25]^2.
// Opposite winding makes the hole explicit under FILL_NONZERO.
Shape makeRing(bool sameWindingHole = false) {
    Shape shape;
    Contour &outer = shape.addContour();
    outer.addEdge(EdgeHolder(Point2(0, 0), Point2(2, 0)));
    outer.addEdge(EdgeHolder(Point2(2, 0), Point2(2, 2)));
    outer.addEdge(EdgeHolder(Point2(2, 2), Point2(0, 2)));
    outer.addEdge(EdgeHolder(Point2(0, 2), Point2(0, 0)));

    Contour &hole = shape.addContour();
    if (!sameWindingHole) {
        // Clockwise inner contour (opposite of the CCW outer).
        hole.addEdge(EdgeHolder(Point2(0.75, 0.75), Point2(0.75, 1.25)));
        hole.addEdge(EdgeHolder(Point2(0.75, 1.25), Point2(1.25, 1.25)));
        hole.addEdge(EdgeHolder(Point2(1.25, 1.25), Point2(1.25, 0.75)));
        hole.addEdge(EdgeHolder(Point2(1.25, 0.75), Point2(0.75, 0.75)));
    } else {
        // Same winding as the outer; FILL_ODD still cuts the hole.
        hole.addEdge(EdgeHolder(Point2(0.75, 0.75), Point2(1.25, 0.75)));
        hole.addEdge(EdgeHolder(Point2(1.25, 0.75), Point2(1.25, 1.25)));
        hole.addEdge(EdgeHolder(Point2(1.25, 1.25), Point2(0.75, 1.25)));
        hole.addEdge(EdgeHolder(Point2(0.75, 1.25), Point2(0.75, 0.75)));
    }
    edgeColoringSimple(shape, 3.0);
    return shape;
}

// Two adjacent rectangles sharing the edge x = 1, aligned to the 8x8 grid of
// the 1x1 level over [0,2]^2 so the area estimate is exact:
//   A = [0.25,1.0] x [0.25,1.75], B = [1.0,1.75] x [0.25,1.75].
Shape makeAdjacentRects() {
    Shape shape;
    Contour &a = shape.addContour();
    a.addEdge(EdgeHolder(Point2(0.25, 0.25), Point2(1.0, 0.25)));
    a.addEdge(EdgeHolder(Point2(1.0, 0.25), Point2(1.0, 1.75)));
    a.addEdge(EdgeHolder(Point2(1.0, 1.75), Point2(0.25, 1.75)));
    a.addEdge(EdgeHolder(Point2(0.25, 1.75), Point2(0.25, 0.25)));

    Contour &b = shape.addContour();
    b.addEdge(EdgeHolder(Point2(1.0, 0.25), Point2(1.75, 0.25)));
    b.addEdge(EdgeHolder(Point2(1.75, 0.25), Point2(1.75, 1.75)));
    b.addEdge(EdgeHolder(Point2(1.75, 1.75), Point2(1.0, 1.75)));
    b.addEdge(EdgeHolder(Point2(1.0, 1.75), Point2(1.0, 0.25)));
    edgeColoringSimple(shape, 3.0);
    return shape;
}

// ---------------------------------------------------------------------------
// Target / buffer helpers
// ---------------------------------------------------------------------------

struct Chain {
    std::vector<std::vector<float>> buffers;
    std::vector<GlyphMipTarget> targets;
};

// Compact chain: stride = 4*width floats, origin (0,0), sentinel-filled storage.
Chain makeCompactChain(const std::vector<std::pair<int, int>> &sizes, float sentinel = SENTINEL) {
    Chain chain;
    for (const auto &size : sizes) {
        const int w = size.first;
        const int h = size.second;
        chain.buffers.emplace_back(size_t(CHANNELS_PER_PIXEL) * size_t(w) * size_t(h), sentinel);
        std::vector<float> &buffer = chain.buffers.back();
        chain.targets.push_back(GlyphMipTarget{
            buffer.data(), buffer.size(), size_t(CHANNELS_PER_PIXEL) * size_t(w), 0, 0, w, h
        });
    }
    return chain;
}

float channelAt(const GlyphMipTarget &target, int px, int py, int channel) {
    const size_t index = (size_t(target.y) + size_t(py)) * target.stride
                      + (size_t(target.x) + size_t(px)) * CHANNELS_PER_PIXEL + size_t(channel);
    return target.pixels[index];
}

float coverageAt(const GlyphMipTarget &target, int px, int py) {
    return channelAt(target, px, py, 3);
}

// Independent bilinear reader of the stored coverage channel.
float sampleCoverage(const GlyphMipTarget &target, double u, double v) {
    double px = std::max(0.0, std::min(1.0, u)) * target.width - 0.5;
    double py = std::max(0.0, std::min(1.0, v)) * target.height - 0.5;
    int x0 = int(std::floor(px));
    int y0 = int(std::floor(py));
    double fx = px - x0;
    double fy = py - y0;
    int x1 = x0 + 1;
    int y1 = y0 + 1;
    x0 = std::max(0, std::min(x0, target.width - 1));
    x1 = std::max(0, std::min(x1, target.width - 1));
    y0 = std::max(0, std::min(y0, target.height - 1));
    y1 = std::max(0, std::min(y1, target.height - 1));
    auto at = [&](int x, int y) { return coverageAt(target, x, y); };
    float row0 = float(at(x0, y0) + (at(x1, y0) - at(x0, y0)) * fx);
    float row1 = float(at(x0, y1) + (at(x1, y1) - at(x0, y1)) * fx);
    return float(row0 + (row1 - row0) * fy);
}

// Reference LOD-0 reconstruction straight through the existing renderSDF route.
float referenceDistancePreview(const GlyphMipTarget &level0, double u, double v, double distancePixels) {
    Bitmap<float, 3> msdf(level0.width, level0.height);
    for (int y = 0; y < level0.height; ++y)
        for (int x = 0; x < level0.width; ++x) {
            float *dst = msdf(x, y);
            dst[0] = channelAt(level0, x, y, 0);
            dst[1] = channelAt(level0, x, y, 1);
            dst[2] = channelAt(level0, x, y, 2);
        }
    Bitmap<float, 1> preview(level0.width, level0.height);
    renderSDF(preview, msdf, Range(distancePixels));
    const BitmapConstSection<float, 1> section = preview;
    float result = 0.f;
    interpolate(&result, section, Point2(u * level0.width, v * level0.height));
    return result;
}

double meanCoverage(const GlyphMipTarget &target) {
    double sum = 0.0;
    for (int y = 0; y < target.height; ++y)
        for (int x = 0; x < target.width; ++x)
            sum += coverageAt(target, x, y);
    return sum / double(target.width * target.height);
}

bool allFiniteAndBounded(const GlyphMipTarget &target) {
    for (int y = 0; y < target.height; ++y)
        for (int x = 0; x < target.width; ++x)
            for (int c = 0; c < CHANNELS_PER_PIXEL; ++c) {
                float value = channelAt(target, x, y, c);
                if (!std::isfinite(value))
                    return false;
                if (c == 3 && (value < 0.0f || value > 1.0f))
                    return false;
            }
    return true;
}

bool nearFloat(float a, float b, float eps) {
    return std::fabs(double(a) - double(b)) <= eps;
}

// Ceiling-half chain sizes down to 1x1.
std::vector<std::pair<int, int>> halvingChain(int width, int height) {
    std::vector<std::pair<int, int>> sizes;
    int w = width, h = height;
    while (true) {
        sizes.emplace_back(w, h);
        if (w == 1 && h == 1)
            break;
        w = (w + 1) / 2;
        h = (h + 1) / 2;
    }
    return sizes;
}

// ---------------------------------------------------------------------------
// mipCoverage cases
// ---------------------------------------------------------------------------

int caseCoverageSharpCorner() {
    Shape shape = makeSharpTriangle();
    Chain chain = makeCompactChain(halvingChain(8, 8));
    TASK_CHECK(generateGlyphMips(shape, 0, 0, 2, 2, 2.0, FILL_NONZERO, chain.targets));

    for (const GlyphMipTarget &target : chain.targets)
        TASK_CHECK(allFiniteAndBounded(target));

    const GlyphMipTarget &coarsest = chain.targets.back();
    const float coarse = coverageAt(coarsest, 0, 0);
    std::printf("mipCoverage sharpTriangle 1x1=%.4f (analytic .125)\n", coarse);
    TASK_CHECK(nearFloat(coarse, 0.125f, 0.02f));

    // Average ink stays stable across every area level instead of drifting
    // from a 2x2 color average.
    double previousMean = -1.0;
    for (const GlyphMipTarget &target : chain.targets) {
        const double mean = meanCoverage(target);
        std::printf("  level %dx%d meanCoverage=%.4f\n", target.width, target.height, mean);
        TASK_CHECK(std::fabs(mean - 0.125) < 0.05);
        if (previousMean >= 0.0)
            TASK_CHECK(std::fabs(mean - previousMean) < 0.05);
        previousMean = mean;
    }
    return 0;
}

int caseCoverageRingHole() {
    Shape ring = makeRing(false);
    Chain chain = makeCompactChain(halvingChain(8, 8));
    TASK_CHECK(generateGlyphMips(ring, 0, 0, 2, 2, 2.0, FILL_NONZERO, chain.targets));

    for (const GlyphMipTarget &target : chain.targets)
        TASK_CHECK(allFiniteAndBounded(target));

    const GlyphMipTarget &l0 = chain.targets.front();
    TASK_CHECK(coverageAt(l0, 4, 4) < 0.05f);   // sample cell over the hole
    TASK_CHECK(coverageAt(l0, 0, 0) > 0.95f);   // outer frame material
    TASK_CHECK(coverageAt(l0, 7, 7) > 0.95f);

    const float coarse = coverageAt(chain.targets.back(), 0, 0);
    std::printf("mipCoverage ring 1x1=%.4f (analytic .9375)\n", coarse);
    TASK_CHECK(nearFloat(coarse, 0.9375f, 0.005f));
    for (const GlyphMipTarget &target : chain.targets)
        TASK_CHECK(std::fabs(meanCoverage(target) - 0.9375) < 0.03);

    // Even-odd must resolve the same hole for identically wound contours.
    Shape evenOddRing = makeRing(true);
    Chain oddChain = makeCompactChain({{1, 1}});
    TASK_CHECK(generateGlyphMips(evenOddRing, 0, 0, 2, 2, 2.0, FILL_ODD, oddChain.targets));
    TASK_CHECK(nearFloat(coverageAt(oddChain.targets.back(), 0, 0), 0.9375f, 0.005f));

    // Non-zero on identically wound contours counts the overlapping windings
    // as filled, so the hole is closed under that rule.
    Chain nonzeroSameWinding = makeCompactChain({{1, 1}});
    TASK_CHECK(generateGlyphMips(evenOddRing, 0, 0, 2, 2, 2.0, FILL_NONZERO, nonzeroSameWinding.targets));
    TASK_CHECK(coverageAt(nonzeroSameWinding.targets.back(), 0, 0) > 0.99f);
    return 0;
}

int caseCoverageAdjacentRects() {
    Shape rects = makeAdjacentRects();
    Chain chain = makeCompactChain(halvingChain(4, 4));
    TASK_CHECK(generateGlyphMips(rects, 0, 0, 2, 2, 2.0, FILL_NONZERO, chain.targets));

    for (const GlyphMipTarget &target : chain.targets)
        TASK_CHECK(allFiniteAndBounded(target));

    // The grid-aligned pair covers 36 of the 64 sub-pixel samples.
    const float coarse = coverageAt(chain.targets.back(), 0, 0);
    std::printf("mipCoverage adjacentRects 1x1=%.4f (expected .5625)\n", coarse);
    TASK_CHECK(nearFloat(coarse, 0.5625f, 0.005f));
    for (const GlyphMipTarget &target : chain.targets)
        TASK_CHECK(std::fabs(meanCoverage(target) - 0.5625) < 0.04);
    return 0;
}

int caseCoverageCanonicalSquare() {
    Shape square = makeUnitSquare();
    std::vector<float> one(CHANNELS_PER_PIXEL, -17.0f);
    GlyphMipTarget target{one.data(), one.size(), CHANNELS_PER_PIXEL, 0, 0, 1, 1};
    TASK_CHECK(generateGlyphMips(square, 0, 0, 2, 2, 2.0, FILL_NONZERO, {target}));
    TASK_CHECK(std::isfinite(channelAt(target, 0, 0, 0)));
    TASK_CHECK(nearFloat(coverageAt(target, 0, 0), 0.25f, 0.016f));
    return 0;
}

// ---------------------------------------------------------------------------
// mipPlacement cases
// ---------------------------------------------------------------------------

int casePlacementStrideAndOrigin() {
    Shape square = makeUnitSquare();

    // Exact layout used by task_support/fixed-consumer.cpp: the 4x4 rect starts
    // at pixel origin (1,0) inside a 24-float stride row of a 96-float buffer.
    std::vector<float> a(4 * 4 * 6, -17.0f);
    std::vector<float> b(2 * 2 * CHANNELS_PER_PIXEL, -17.0f);
    std::vector<float> c(CHANNELS_PER_PIXEL, -17.0f);
    const std::vector<GlyphMipTarget> levels = {
        {a.data(), a.size(), 24, 1, 0, 4, 4},
        {b.data(), b.size(), 8, 0, 0, 2, 2},
        {c.data(), c.size(), 4, 0, 0, 1, 1},
    };
    TASK_CHECK(generateGlyphMips(square, 0, 0, 2, 2, 2.0, FILL_NONZERO, levels));

    TASK_CHECK(nearFloat(c[3], 0.25f, 0.016f));
    TASK_CHECK(std::isfinite(c[0]) && std::isfinite(c[1]) && std::isfinite(c[2]));

    // Float columns outside the rect's 16-float span per row stay untouched.
    for (int y = 0; y < 4; ++y)
        for (int x = 0; x < 24; ++x)
            if (x < 4 || x >= 20)
                TASK_CHECK(a[24 * y + x] == -17.0f);

    // The written coverage matrix matches the vector layout: the unit square
    // occupies the bottom-left quadrant of the shared [0,2]^2 region.
    const float expectedL0[4][4] = {
        {1.f, 1.f, 0.f, 0.f},
        {1.f, 1.f, 0.f, 0.f},
        {0.f, 0.f, 0.f, 0.f},
        {0.f, 0.f, 0.f, 0.f},
    };
    for (int py = 0; py < 4; ++py)
        for (int px = 0; px < 4; ++px) {
            const float cov = a[py * 24 + (1 + px) * 4 + 3];
            TASK_CHECK(nearFloat(cov, expectedL0[py][px], 0.001f));
            for (int ch = 0; ch < 3; ++ch)
                TASK_CHECK(std::isfinite(a[py * 24 + (1 + px) * 4 + ch]));
        }

    const float expectedL1[2][2] = {{1.f, 0.f}, {0.f, 0.f}};
    for (int py = 0; py < 2; ++py)
        for (int px = 0; px < 2; ++px)
            TASK_CHECK(nearFloat(b[py * 8 + px * 4 + 3], expectedL1[py][px], 0.001f));
    return 0;
}

int casePlacementAtomicFailure() {
    Shape square = makeUnitSquare();

    std::vector<float> a(4 * 4 * 6, SENTINEL);
    std::vector<float> b(2 * 2 * CHANNELS_PER_PIXEL, SENTINEL);
    std::vector<float> c(CHANNELS_PER_PIXEL, SENTINEL);
    std::vector<GlyphMipTarget> levels = {
        {a.data(), a.size(), 24, 1, 0, 4, 4},
        {b.data(), b.size(), 8, 0, 0, 2, 2},
        {c.data(), c.size(), 4, 0, 0, 1, 1},
    };

    const std::vector<float> aBefore = a;
    const std::vector<float> bBefore = b;
    const std::vector<float> cBefore = c;

    // A bad capacity on the last level must fail before ANY level is written.
    std::vector<GlyphMipTarget> invalid = levels;
    invalid[2].capacity = 3;
    TASK_CHECK(!generateGlyphMips(square, 0, 0, 2, 2, 2.0, FILL_NONZERO, invalid));
    TASK_CHECK(a == aBefore);
    TASK_CHECK(b == bBefore);
    TASK_CHECK(c == cBefore);

    // A too-small capacity on a middle level is rejected as well.
    invalid = levels;
    invalid[1].capacity = 15; // last written float index is 15
    TASK_CHECK(!generateGlyphMips(square, 0, 0, 2, 2, 2.0, FILL_NONZERO, invalid));
    TASK_CHECK(a == aBefore && b == bBefore && c == cBefore);

    // One float short of the exact required capacity fails; exact fit succeeds.
    std::vector<float> tiny(CHANNELS_PER_PIXEL, SENTINEL);
    GlyphMipTarget exact{tiny.data(), tiny.size(), CHANNELS_PER_PIXEL, 0, 0, 1, 1};
    TASK_CHECK(generateGlyphMips(square, 0, 0, 2, 2, 2.0, FILL_NONZERO, {exact}));
    TASK_CHECK(nearFloat(tiny[3], 0.25f, 0.016f));
    GlyphMipTarget shortCap{tiny.data(), tiny.size() - 1, CHANNELS_PER_PIXEL, 0, 0, 1, 1};
    TASK_CHECK(!generateGlyphMips(square, 0, 0, 2, 2, 2.0, FILL_NONZERO, {shortCap}));

    // Argument validation failures leave the buffer untouched.
    std::vector<float> scratch(16, SENTINEL);
    const std::vector<float> scratchBefore = scratch;
    GlyphMipTarget good{scratch.data(), scratch.size(), 8, 0, 0, 2, 2};
    TASK_CHECK(!generateGlyphMips(square, 0, 0, 2, 2, 0.0, FILL_NONZERO, {good}));
    TASK_CHECK(!generateGlyphMips(square, 0, 0, 0, 2, 2.0, FILL_NONZERO, {good}));
    TASK_CHECK(!generateGlyphMips(square, 0, 0, 2, 2, 2.0, FILL_NONZERO, {}));
    GlyphMipTarget nullTarget{nullptr, 16, 8, 0, 0, 2, 2};
    TASK_CHECK(!generateGlyphMips(square, 0, 0, 2, 2, 2.0, FILL_NONZERO, {nullTarget}));
    GlyphMipTarget zeroDim{scratch.data(), scratch.size(), 8, 0, 0, 0, 2};
    TASK_CHECK(!generateGlyphMips(square, 0, 0, 2, 2, 2.0, FILL_NONZERO, {zeroDim}));
    GlyphMipTarget negativeOrigin{scratch.data(), scratch.size(), 8, -1, 0, 2, 2};
    TASK_CHECK(!generateGlyphMips(square, 0, 0, 2, 2, 2.0, FILL_NONZERO, {negativeOrigin}));
    GlyphMipTarget zeroStride{scratch.data(), scratch.size(), 0, 0, 0, 2, 2};
    TASK_CHECK(!generateGlyphMips(square, 0, 0, 2, 2, 2.0, FILL_NONZERO, {zeroStride}));
    TASK_CHECK(scratch == scratchBefore);
    return 0;
}

int casePlacementSharedAtlasNoCrossTalk() {
    // Two 2x2 icon rectangles placed at different pixel origins inside one
    // shared float atlas with a real row stride; gap rows/columns are sentinel.
    constexpr size_t STRIDE = 40; // floats per atlas row
    std::vector<float> atlas(128, SENTINEL);

    GlyphMipTarget iconA{atlas.data(), atlas.size(), STRIDE, 0, 0, 2, 2};
    GlyphMipTarget iconB{atlas.data(), atlas.size(), STRIDE, 12, 0, 2, 2};

    Shape square = makeUnitSquare();
    Shape triangle = makeSharpTriangle();
    TASK_CHECK(generateGlyphMips(square, 0, 0, 2, 2, 2.0, FILL_NONZERO, {iconA}));
    TASK_CHECK(generateGlyphMips(triangle, 0, 0, 2, 2, 2.0, FILL_NONZERO, {iconB}));

    // Icon A is the bottom-left quadrant square -> its 2x2 coverage matrix.
    TASK_CHECK(nearFloat(channelAt(iconA, 0, 0, 3), 1.0f, 0.001f));
    TASK_CHECK(nearFloat(channelAt(iconA, 1, 0, 3), 0.0f, 0.001f));
    TASK_CHECK(nearFloat(channelAt(iconA, 0, 1, 3), 0.0f, 0.001f));
    TASK_CHECK(nearFloat(channelAt(iconA, 1, 1, 3), 0.0f, 0.001f));

    // Icon B is the sharp triangle; its 2x2 average ink stays near 1/8.
    double meanB = meanCoverage(iconB);
    std::printf("mipPlacement sharedAtlas triangle 2x2 mean=%.4f\n", meanB);
    TASK_CHECK(std::fabs(meanB - 0.125) < 0.08);
    for (int y = 0; y < 2; ++y)
        for (int x = 0; x < 2; ++x)
            TASK_CHECK(std::isfinite(channelAt(iconB, x, y, 0)));

    // Every float outside the two written rectangles must be the sentinel.
    auto writtenIndex = [&](const GlyphMipTarget &t, int px, int py, int c) {
        return (size_t(t.y) + size_t(py)) * t.stride
             + (size_t(t.x) + size_t(px)) * CHANNELS_PER_PIXEL + size_t(c);
    };
    for (size_t i = 0; i < atlas.size(); ++i) {
        bool written = false;
        const GlyphMipTarget *icons[2] = {&iconA, &iconB};
        for (const GlyphMipTarget *t : icons)
            for (int py = 0; py < t->height; ++py)
                for (int px = 0; px < t->width; ++px)
                    for (int c = 0; c < 4; ++c)
                        if (writtenIndex(*t, px, py, c) == i)
                            written = true;
        if (!written)
            TASK_CHECK(atlas[i] == SENTINEL);
    }
    return 0;
}

// ---------------------------------------------------------------------------
// mipPreview cases
// ---------------------------------------------------------------------------

int casePreviewLodBlend() {
    Shape square = makeUnitSquare();
    Chain chain = makeCompactChain({{4, 4}, {2, 2}, {1, 1}});
    TASK_CHECK(generateGlyphMips(square, 0, 0, 2, 2, 2.0, FILL_NONZERO, chain.targets));

    const double u = 0.5, v = 0.5;
    const float c2 = coverageAt(chain.targets.back(), 0, 0);
    TASK_CHECK(nearFloat(previewGlyphMip(chain.targets, u, v, 2.0, 2.0), c2, 1e-6f));
    TASK_CHECK(nearFloat(previewGlyphMip(chain.targets, u, v, 9.0, 2.0), c2, 1e-6f));

    // LOD 1 lands exactly on the level-1 coverage sample.
    const float c1 = sampleCoverage(chain.targets[1], u, v);
    TASK_CHECK(nearFloat(previewGlyphMip(chain.targets, u, v, 1.0, 2.0), c1, 1e-5f));

    // Midpoint between level 1 and level 2 is the linear coverage blend.
    const float expected15 = float(0.5 * c1 + 0.5 * c2);
    TASK_CHECK(nearFloat(previewGlyphMip(chain.targets, u, v, 1.5, 2.0), expected15, 1e-5f));

    // Midpoint between the renderSDF LOD-0 anchor and level-1 coverage.
    const float d0 = referenceDistancePreview(chain.targets[0], u, v, 2.0);
    const float expected05 = float(0.5 * d0 + 0.5 * c1);
    const float got05 = previewGlyphMip(chain.targets, u, v, 0.5, 2.0);
    std::printf("mipPreview lod0 D0=%.4f C1=%.4f lod.5=%.4f expected=%.4f\n", d0, c1, got05, expected05);
    TASK_CHECK(nearFloat(got05, expected05, 1e-4f));
    TASK_CHECK(nearFloat(previewGlyphMip(chain.targets, u, v, 0.0, 2.0), d0, 1e-5f));

    // Negative LOD clamps to the level-0 distance preview.
    TASK_CHECK(nearFloat(previewGlyphMip(chain.targets, u, v, -2.0, 2.0), d0, 1e-5f));

    // The LOD response is continuous at integer knots and stays in [0,1].
    double previous = -1.0;
    for (int step = 0; step <= 100; ++step) {
        const double lod = 2.0 * step / 100.0;
        const float value = previewGlyphMip(chain.targets, 0.37, 0.63, lod, 2.0);
        TASK_CHECK(value >= 0.0f && value <= 1.0f);
        if (previous >= 0.0)
            TASK_CHECK(std::fabs(double(value) - previous) < 0.06);
        previous = value;
    }
    // Explicit knot continuity around LOD 1.
    const float fBelow = previewGlyphMip(chain.targets, 0.37, 0.63, 0.999, 2.0);
    const float fAt = previewGlyphMip(chain.targets, 0.37, 0.63, 1.0, 2.0);
    const float fAbove = previewGlyphMip(chain.targets, 0.37, 0.63, 1.001, 2.0);
    TASK_CHECK(std::fabs(double(fAt - fBelow)) < 0.01);
    TASK_CHECK(std::fabs(double(fAbove - fAt)) < 0.01);
    return 0;
}

int casePreviewSingleLevelDistance() {
    // Centered square inside [0,1]^2: the LOD-0 renderSDF route must give
    // nearly full coverage at the center and nearly zero at the corner.
    Shape shape;
    Contour &c = shape.addContour();
    c.addEdge(EdgeHolder(Point2(0.25, 0.25), Point2(0.25, 0.75)));
    c.addEdge(EdgeHolder(Point2(0.25, 0.75), Point2(0.75, 0.75)));
    c.addEdge(EdgeHolder(Point2(0.75, 0.75), Point2(0.75, 0.25)));
    c.addEdge(EdgeHolder(Point2(0.75, 0.25), Point2(0.25, 0.25)));
    edgeColoringSimple(shape, 3.0);

    Chain chain = makeCompactChain({{8, 8}});
    TASK_CHECK(generateGlyphMips(shape, 0, 0, 1, 1, 2.0, FILL_NONZERO, chain.targets));

    const float center = previewGlyphMip(chain.targets, 0.5, 0.5, 0.0, 2.0);
    const float corner = previewGlyphMip(chain.targets, 0.0, 0.0, 0.0, 2.0);
    const float farLod = previewGlyphMip(chain.targets, 0.5, 0.5, 12.0, 2.0);
    const float fractional = previewGlyphMip(chain.targets, 0.5, 0.5, 0.5, 2.0);
    std::printf("mipPreview singleLevel center=%.4f corner=%.4f farLod=%.4f\n", center, corner, farLod);
    TASK_CHECK(center > 0.9f);
    TASK_CHECK(corner < 0.1f);
    TASK_CHECK(nearFloat(farLod, center, 1e-6f));
    TASK_CHECK(nearFloat(fractional, center, 1e-6f));
    return 0;
}

int casePreviewRingContinuity() {
    Shape ring = makeRing(false);
    Chain chain = makeCompactChain(halvingChain(8, 8)); // 8,4,2,1
    TASK_CHECK(generateGlyphMips(ring, 0, 0, 2, 2, 2.0, FILL_NONZERO, chain.targets));

    // At the region center (the hole center) the coarsest level is the average
    // ring coverage and any LOD beyond the range clamps to it.
    const float coarsest = coverageAt(chain.targets.back(), 0, 0);
    TASK_CHECK(nearFloat(previewGlyphMip(chain.targets, 0.5, 0.5, 3.0, 2.0), coarsest, 1e-6f));
    TASK_CHECK(nearFloat(previewGlyphMip(chain.targets, 0.5, 0.5, 8.0, 2.0), coarsest, 1e-6f));

    double previous = -1.0;
    for (int step = 0; step <= 60; ++step) {
        const double lod = 3.0 * step / 60.0;
        const float value = previewGlyphMip(chain.targets, 0.5, 0.5, lod, 2.0);
        TASK_CHECK(value >= 0.0f && value <= 1.0f);
        if (previous >= 0.0)
            TASK_CHECK(std::fabs(double(value) - previous) < 0.08);
        previous = value;
    }

    // Same normalized coordinate is used for every level: at LOD 2 the result
    // must equal the independent bilinear sample of the 2x2 coverage level.
    const float expected = sampleCoverage(chain.targets[2], 0.25, 0.75);
    const float got = previewGlyphMip(chain.targets, 0.25, 0.75, 2.0, 2.0);
    TASK_CHECK(nearFloat(got, expected, 1e-5f));
    return 0;
}

} // namespace

// ---------------------------------------------------------------------------
// Registration consumed by task_support/driver.c
// ---------------------------------------------------------------------------

extern const struct task_case task_cases[] = {
    {"mipCoverage", "sharpCorner", caseCoverageSharpCorner},
    {"mipCoverage", "ringHole", caseCoverageRingHole},
    {"mipCoverage", "adjacentRects", caseCoverageAdjacentRects},
    {"mipCoverage", "canonicalSquare", caseCoverageCanonicalSquare},
    {"mipPlacement", "strideAndOrigin", casePlacementStrideAndOrigin},
    {"mipPlacement", "atomicFailure", casePlacementAtomicFailure},
    {"mipPlacement", "sharedAtlasNoCrossTalk", casePlacementSharedAtlasNoCrossTalk},
    {"mipPreview", "lodBlend", casePreviewLodBlend},
    {"mipPreview", "singleLevelDistance", casePreviewSingleLevelDistance},
    {"mipPreview", "ringContinuity", casePreviewRingContinuity},
};

extern const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
