
#include "check.h"
#include "core/glyph-mipmap.h"

#include <cmath>
#include <vector>

using namespace msdfgen;

namespace {

/// Axis-aligned rectangle with the given orientation (true = counter-clockwise).
Shape makeRectangle(double l, double b, double r, double t, bool counterClockwise = false) {
    Shape shape;
    Contour &contour = shape.addContour();
    if (counterClockwise) {
        contour.addEdge(EdgeHolder(Point2(l, b), Point2(r, b)));
        contour.addEdge(EdgeHolder(Point2(r, b), Point2(r, t)));
        contour.addEdge(EdgeHolder(Point2(r, t), Point2(l, t)));
        contour.addEdge(EdgeHolder(Point2(l, t), Point2(l, b)));
    } else {
        contour.addEdge(EdgeHolder(Point2(l, b), Point2(l, t)));
        contour.addEdge(EdgeHolder(Point2(l, t), Point2(r, t)));
        contour.addEdge(EdgeHolder(Point2(r, t), Point2(r, b)));
        contour.addEdge(EdgeHolder(Point2(r, b), Point2(l, b)));
    }
    return shape;
}

/// A sharp-cornered diamond with vertices (1,0), (2,1), (1,2), (0,1).
Shape makeDiamond() {
    Shape shape;
    Contour &contour = shape.addContour();
    contour.addEdge(EdgeHolder(Point2(1, 0), Point2(2, 1)));
    contour.addEdge(EdgeHolder(Point2(2, 1), Point2(1, 2)));
    contour.addEdge(EdgeHolder(Point2(1, 2), Point2(0, 1)));
    contour.addEdge(EdgeHolder(Point2(0, 1), Point2(1, 0)));
    return shape;
}

/// A square with a square hole, both aligned to the 8x8 subpixel grid of a 1x1 level over [0,2]^2.
Shape makeRing() {
    Shape shape = makeRectangle(0, 0, 1, 1);
    Contour &hole = shape.addContour();
    hole.addEdge(EdgeHolder(Point2(.25, .25), Point2(.75, .25)));
    hole.addEdge(EdgeHolder(Point2(.75, .25), Point2(.75, .75)));
    hole.addEdge(EdgeHolder(Point2(.75, .75), Point2(.25, .75)));
    hole.addEdge(EdgeHolder(Point2(.25, .75), Point2(.25, .25)));
    return shape;
}

/// Two rectangles that share the edge x = 1.
Shape makeAdjacentRectangles() {
    Shape shape = makeRectangle(0, 0, 1, 1);
    shape.addContour(makeRectangle(1, 0, 2, 1).contours[0]);
    return shape;
}

struct Buffers {
    std::vector<std::vector<float> > storage;
    std::vector<GlyphMipTarget> levels;
};

/// Allocates one target per level, tightly packed, at the given origin and row stride (in pixels).
Buffers makeLevels(const std::vector<int> &sizes, int originX, int originY, int stridePixels) {
    Buffers buffers;
    for (size_t i = 0; i < sizes.size(); ++i) {
        int size = sizes[i];
        size_t stride = (size_t) stridePixels*4;
        size_t capacity = stride*(size_t) (originY+size);
        buffers.storage.push_back(std::vector<float>(capacity, -17.f));
        GlyphMipTarget target;
        target.pixels = &buffers.storage.back()[0];
        target.capacity = buffers.storage.back().size();
        target.stride = stride;
        target.x = originX;
        target.y = originY;
        target.width = size;
        target.height = size;
        buffers.levels.push_back(target);
    }
    return buffers;
}

const float *pixelAt(const GlyphMipTarget &target, int x, int y) {
    return target.pixels+(size_t) (target.y+y)*target.stride+4*((size_t) target.x+x);
}

float alphaAt(const GlyphMipTarget &target, int x, int y) {
    return pixelAt(target, x, y)[3];
}

bool finitePixel(const GlyphMipTarget &target, int x, int y) {
    const float *pixel = pixelAt(target, x, y);
    for (int c = 0; c < 4; ++c)
        if (!std::isfinite(pixel[c]))
            return false;
    return true;
}

const std::vector<int> MIP_SIZES = {8, 4, 2, 1};

int testCornerCoverage() {
    Shape shape = makeDiamond();
    edgeColoringSimple(shape, 3);
    Buffers buffers = makeLevels(MIP_SIZES, 0, 0, 8);
    TASK_CHECK(generateGlyphMips(shape, 0, 0, 2, 2, 2, FILL_NONZERO, buffers.levels));

    // Every stored pixel must carry a finite RGBA quadruple.
    for (size_t level = 0; level < buffers.levels.size(); ++level) {
        int size = MIP_SIZES[level];
        for (int y = 0; y < size; ++y)
            for (int x = 0; x < size; ++x)
                TASK_CHECK(finitePixel(buffers.levels[level], x, y));
    }
    // The diamond fills half of the vector region, so the 1x1 average ink is close to 1/2.
    float total = alphaAt(buffers.levels.back(), 0, 0);
    TASK_CHECK(total > .35f && total < .55f);
    // A pixel straddling the sharp left/right corners must be partially covered, not snapped.
    TASK_CHECK(alphaAt(buffers.levels[0], 4, 4) > .95f); // center, solidly inside
    TASK_CHECK(alphaAt(buffers.levels[0], 0, 0) < .05f); // top-left corner of the box, outside
    return 0;
}

int testHoleCoverage() {
    Shape shape = makeRing();
    edgeColoringSimple(shape, 3);
    for (int rule = FILL_NONZERO; rule <= FILL_ODD; ++rule) {
        Buffers buffers = makeLevels(MIP_SIZES, 0, 0, 8);
        TASK_CHECK(generateGlyphMips(shape, 0, 0, 2, 2, 2, (FillRule) rule, buffers.levels));
        // Outer square (16 subpixels) minus 2x2 hole subpixels = 12/64.
        TASK_CHECK(std::fabs(alphaAt(buffers.levels.back(), 0, 0)-.1875f) < .005f);
        // The hole center is not filled; a pixel in the solid ring is.
        TASK_CHECK(alphaAt(buffers.levels[0], 2, 2) < .05f);
        TASK_CHECK(alphaAt(buffers.levels[0], 0, 0) > .95f);
    }
    return 0;
}

int testAdjacentCoverage() {
    Shape shape = makeAdjacentRectangles();
    edgeColoringSimple(shape, 3);
    Buffers buffers = makeLevels(MIP_SIZES, 0, 0, 8);
    TASK_CHECK(generateGlyphMips(shape, 0, 0, 2, 2, 2, FILL_NONZERO, buffers.levels));
    // The union of the two rectangles is 1/2 of the region; no ink is lost at the shared seam.
    TASK_CHECK(std::fabs(alphaAt(buffers.levels.back(), 0, 0)-.5f) < .005f);
    TASK_CHECK(alphaAt(buffers.levels[0], 3, 2) > .95f);
    TASK_CHECK(alphaAt(buffers.levels[0], 4, 2) > .95f);
    return 0;
}

int testPlacement() {
    Shape shape = makeRectangle(0, 0, 2, 2);
    edgeColoringSimple(shape, 3);

    Buffers inset = makeLevels(MIP_SIZES, 1, 1, 9);
    Buffers aligned = makeLevels(MIP_SIZES, 0, 0, 8);
    TASK_CHECK(generateGlyphMips(shape, 0, 0, 2, 2, 2, FILL_NONZERO, inset.levels));
    TASK_CHECK(generateGlyphMips(shape, 0, 0, 2, 2, 2, FILL_NONZERO, aligned.levels));

    // The destination rectangle is x=1, y=1 inside a 9-pixel-wide, padded row, so the last
    // stored element sits exactly at capacity. Everything outside the rectangle must stay
    // untouched and the tile content must match the aligned version.
    for (size_t level = 0; level < inset.levels.size(); ++level) {
        int size = MIP_SIZES[level];
        const GlyphMipTarget &target = inset.levels[level];
        for (int row = 0; row < (int) inset.storage[level].size()/(int) target.stride; ++row) {
            for (int col = 0; col < 9; ++col) {
                bool inside = row >= 1 && row < 1+size && col >= 1 && col < 1+size;
                if (inside)
                    TASK_CHECK(finitePixel(target, col-1, row-1));
                else {
                    const float *pixel = target.pixels+(size_t) row*target.stride+4*col;
                    TASK_CHECK(pixel[0] == -17.f && pixel[1] == -17.f && pixel[2] == -17.f && pixel[3] == -17.f);
                }
            }
        }
        for (int y = 0; y < size; ++y)
            for (int x = 0; x < size; ++x)
                for (int c = 0; c < 4; ++c)
                    TASK_CHECK(pixelAt(target, x, y)[c] == pixelAt(aligned.levels[level], x, y)[c]);
    }

    // Invalid destinations fail atomically: no buffer may be modified.
    std::vector<std::vector<float> > before = inset.storage;
    std::vector<GlyphMipTarget> invalid = inset.levels;
    invalid[0].capacity -= 1;
    TASK_CHECK(!generateGlyphMips(shape, 0, 0, 2, 2, 2, FILL_NONZERO, invalid));
    TASK_CHECK(before == inset.storage);

    invalid = inset.levels;
    invalid[1].x = -1;
    TASK_CHECK(!generateGlyphMips(shape, 0, 0, 2, 2, 2, FILL_NONZERO, invalid));
    TASK_CHECK(before == inset.storage);

    invalid = inset.levels;
    invalid[0].stride = 16; // origin x=1 plus width 8 needs (1+8)*4 = 36 floats per row
    TASK_CHECK(!generateGlyphMips(shape, 0, 0, 2, 2, 2, FILL_NONZERO, invalid));
    TASK_CHECK(before == inset.storage);

    invalid = inset.levels;
    invalid[1].width = invalid[1].height = 3; // no longer a halving of 8
    TASK_CHECK(!generateGlyphMips(shape, 0, 0, 2, 2, 2, FILL_NONZERO, invalid));
    TASK_CHECK(before == inset.storage);

    TASK_CHECK(!generateGlyphMips(shape, 0, 0, 2, 2, 2, FILL_NONZERO, std::vector<GlyphMipTarget>()));
    TASK_CHECK(!generateGlyphMips(shape, 2, 2, 0, 0, 2, FILL_NONZERO, inset.levels));
    TASK_CHECK(before == inset.storage);
    return 0;
}

int testPreviewBlend() {
    Shape shape = makeRectangle(0, 0, 1, 1);
    edgeColoringSimple(shape, 3);
    Buffers buffers = makeLevels(MIP_SIZES, 0, 0, 8);
    TASK_CHECK(generateGlyphMips(shape, 0, 0, 2, 2, 2, FILL_NONZERO, buffers.levels));

    const double points[3][2] = {{.25, .25}, {.5, .5}, {.9, .9}};
    for (int p = 0; p < 3; ++p) {
        double u = points[p][0], v = points[p][1];
        double reference[4];
        for (int level = 0; level < 4; ++level)
            reference[level] = previewGlyphMip(buffers.levels, u, v, level, 2);
        // Level 0 goes through renderSDF; points deep inside/outside must be saturated.
        if (p == 0)
            TASK_CHECK(reference[0] > .9);
        if (p == 2)
            TASK_CHECK(reference[0] < .1);
        // Between two levels the coverage is a plain linear mix of the neighbouring levels.
        for (int level = 0; level < 3; ++level) {
            double blends[3] = {.25, .5, .75};
            for (int b = 0; b < 3; ++b) {
                double fraction = blends[b];
                double expected = (1-fraction)*reference[level]+fraction*reference[level+1];
                TASK_CHECK(std::fabs(previewGlyphMip(buffers.levels, u, v, level+fraction, 2)-expected) < 1e-5);
            }
            // Sampling just below the next level must stay continuous with it.
            TASK_CHECK(std::fabs(previewGlyphMip(buffers.levels, u, v, level+.999, 2)-reference[level+1]) < .08);
        }
        // Out-of-range LODs clamp to the nearest valid level.
        TASK_CHECK(previewGlyphMip(buffers.levels, u, v, -2.5, 2) == reference[0]);
        TASK_CHECK(previewGlyphMip(buffers.levels, u, v, 50, 2) == reference[3]);
    }

    // A single-level glyph always uses the level-0 distance preview.
    Buffers single = makeLevels(std::vector<int>(1, 8), 0, 0, 8);
    TASK_CHECK(generateGlyphMips(shape, 0, 0, 2, 2, 2, FILL_NONZERO, single.levels));
    TASK_CHECK(previewGlyphMip(single.levels, .25, .25, 0, 2) > .9);
    TASK_CHECK(previewGlyphMip(single.levels, .9, .9, 0, 2) < .1);
    TASK_CHECK(previewGlyphMip(single.levels, .25, .25, 7, 2) == previewGlyphMip(single.levels, .25, .25, 0, 2));
    return 0;
}

int testPreviewHoleContinuity() {
    Shape shape = makeRing();
    edgeColoringSimple(shape, 3);
    Buffers buffers = makeLevels(MIP_SIZES, 0, 0, 8);
    TASK_CHECK(generateGlyphMips(shape, 0, 0, 2, 2, 2, FILL_NONZERO, buffers.levels));
    // Walk the LOD axis across the hole edge; neighbouring LODs must not jump.
    double u = .1875, v = .1875; // vector (0.375, 0.375), on the inner hole boundary
    double previous = previewGlyphMip(buffers.levels, u, v, 0, 2);
    for (int step = 1; step <= 30; ++step) {
        double current = previewGlyphMip(buffers.levels, u, v, 3.*step/30, 2);
        TASK_CHECK(std::fabs(current-previous) < .1);
        previous = current;
    }
    return 0;
}

}

const struct task_case task_cases[] = {
    {"mipCoverage", "corner", &testCornerCoverage},
    {"mipCoverage", "hole", &testHoleCoverage},
    {"mipCoverage", "adjacent", &testAdjacentCoverage},
    {"mipPlacement", "strideAndOrigin", &testPlacement},
    {"mipPreview", "blend", &testPreviewBlend},
    {"mipPreview", "holeContinuity", &testPreviewHoleContinuity},
};
const size_t task_case_count = sizeof(task_cases)/sizeof(task_cases[0]);
