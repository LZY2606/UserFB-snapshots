
#include "glyph-mipmap.h"

#include "../msdfgen.h"
#include "arithmetics.hpp"

namespace msdfgen {

/// Number of sub-pixel coverage samples along each pixel axis.
#define MSDFGEN_GLYPH_MIPMAP_COVERAGE_GRID 8

static bool validateTarget(const GlyphMipTarget &target, int expectedWidth, int expectedHeight) {
    if (!target.pixels)
        return false;
    if (target.width != expectedWidth || target.height != expectedHeight || target.width <= 0 || target.height <= 0)
        return false;
    if (target.x < 0 || target.y < 0)
        return false;
    // Every pixel occupies four consecutive floats, and rows may be padded through stride.
    if (target.stride < (size_t) 4*target.width)
        return false;
    size_t origin = (size_t) target.y*target.stride+(size_t) 4*target.x;
    size_t needed = origin+(size_t) (target.height-1)*target.stride+(size_t) 4*target.width;
    if (needed < origin || needed > target.capacity)
        return false;
    return true;
}

static float pixelCoverage(const Shape &shape, const Projection &projection, int px, int py, FillRule fillRule) {
    Scanline scanline;
    int filledSamples = 0;
    for (int sy = 0; sy < MSDFGEN_GLYPH_MIPMAP_COVERAGE_GRID; ++sy) {
        double shapeY = projection.unprojectY(py+(sy+.5)/MSDFGEN_GLYPH_MIPMAP_COVERAGE_GRID);
        shape.scanline(scanline, shapeY);
        for (int sx = 0; sx < MSDFGEN_GLYPH_MIPMAP_COVERAGE_GRID; ++sx) {
            double shapeX = projection.unprojectX(px+(sx+.5)/MSDFGEN_GLYPH_MIPMAP_COVERAGE_GRID);
            // The same fill rule resolves both holes and overlapping contours for every sample.
            if (scanline.filled(shapeX, fillRule))
                ++filledSamples;
        }
    }
    return (float) filledSamples/(MSDFGEN_GLYPH_MIPMAP_COVERAGE_GRID*MSDFGEN_GLYPH_MIPMAP_COVERAGE_GRID);
}

bool generateGlyphMips(const Shape &shape, double left, double bottom, double right, double top,
    double distancePixels, FillRule fillRule, const std::vector<GlyphMipTarget> &targets) {
    if (!(distancePixels > 0) || !(right > left) || !(top > bottom) || targets.empty())
        return false;

    // Validate every destination and the halving chain before any pixel is touched,
    // so a failure never leaves another icon's pixels partially written.
    int prevWidth = 0, prevHeight = 0;
    for (size_t level = 0; level < targets.size(); ++level) {
        int expectedWidth, expectedHeight;
        if (level == 0) {
            expectedWidth = targets[0].width;
            expectedHeight = targets[0].height;
            if (expectedWidth <= 0 || expectedHeight <= 0)
                return false;
        } else {
            expectedWidth = (prevWidth+1)/2;
            expectedHeight = (prevHeight+1)/2;
        }
        if (!validateTarget(targets[level], expectedWidth, expectedHeight))
            return false;
        prevWidth = expectedWidth;
        prevHeight = expectedHeight;
    }
    if (prevWidth != 1 || prevHeight != 1)
        return false;

    const double regionWidth = right-left;
    const double regionHeight = top-bottom;

    for (size_t level = 0; level < targets.size(); ++level) {
        const GlyphMipTarget &target = targets[level];
        int width = target.width, height = target.height;

        // Both axes map the whole shared vector region onto their own layer dimensions.
        Vector2 scale((double) width/regionWidth, (double) height/regionHeight);
        Projection projection(scale, Vector2(-left, -bottom));

        // The pixel distance range is defined along the level's least-populated axis,
        // and converted to vector units through that axis' scale.
        double minScale = min(scale.x, scale.y);
        Range distanceRange(distancePixels/minScale);
        SDFTransformation transformation(projection, DistanceMapping(distanceRange));

        float *origin = target.pixels+(size_t) target.y*target.stride+(size_t) 4*target.x;
        // The MSDF core produces three tightly packed floats per pixel, which cannot be
        // indexed directly inside a four-float RGBA target, so generate into a temporary
        // layer first and then scatter its channels into the destination rectangle.
        // The temporary section adopts the shape's Y orientation, matching rasterize(),
        // while the RGBA target itself always keeps upward physical row order.
        std::vector<float> msdfBuffer((size_t) 3*width*height);
        BitmapSection<float, 3> msdfSection(msdfBuffer.data(), width, height);
        msdfSection.reorient(shape.getYAxisOrientation());
        generateMSDF(msdfSection, shape, transformation, MSDFGeneratorConfig(true));
        // The renderSDF convention places positive distance inside the filled region.
        // Resolve the sign from the same fill rule that drives the coverage, so holes
        // and overlapping contours keep the MSDF polarity consistent across levels.
        distanceSignCorrection(msdfSection, shape, projection, .5f, fillRule);
        bool yDownward = shape.getYAxisOrientation() == Y_DOWNWARD;
        for (int py = 0; py < height; ++py) {
            int physicalY = yDownward ? height-1-py : py;
            for (int px = 0; px < width; ++px) {
                const float *src = msdfSection(px, py);
                float *dst = origin+(size_t) physicalY*target.stride+(size_t) 4*px;
                dst[0] = src[0];
                dst[1] = src[1];
                dst[2] = src[2];
            }
        }

        // Linear coverage from sub-pixel fill area, independent of the distance colors.
        // Row py is sampled in shape coordinates exactly like rasterize() and stored
        // in the same physical row as the corresponding RGB triplet.
        for (int py = 0; py < height; ++py) {
            int physicalY = yDownward ? height-1-py : py;
            for (int px = 0; px < width; ++px)
                origin[(size_t) physicalY*target.stride+(size_t) 4*px+3]
                    = pixelCoverage(shape, projection, px, py, fillRule);
        }
    }
    return true;
}

static float sampleCoverage(const GlyphMipTarget &target, double u, double v) {
    u = clamp(u, 0.0, 1.0);
    v = clamp(v, 0.0, 1.0);
    double fx = u*target.width-.5;
    double fy = v*target.height-.5;
    int fx0 = (int) floor(fx), fy0 = (int) floor(fy);
    // Clamp both neighbor indices independently, matching bitmap-interpolation.hpp,
    // so coordinates past the outer texel centers hold on the edge texel.
    int x0 = clamp(fx0, 0, target.width-1), x1 = clamp(fx0+1, 0, target.width-1);
    int y0 = clamp(fy0, 0, target.height-1), y1 = clamp(fy0+1, 0, target.height-1);
    double tx = clamp(fx-fx0, 0.0, 1.0);
    double ty = clamp(fy-fy0, 0.0, 1.0);
    const float *base = target.pixels+(size_t) target.y*target.stride+(size_t) 4*target.x;
    auto alpha = [&](int px, int py) -> float {
        return base[(size_t) py*target.stride+(size_t) 4*px+3];
    };
    float bottom = mix(alpha(x0, y0), alpha(x1, y0), tx);
    float top = mix(alpha(x0, y1), alpha(x1, y1), tx);
    return mix(bottom, top, ty);
}

static float level0DistancePreview(const GlyphMipTarget &target, double u, double v, double distancePixels) {
    // Same reconstruction as renderSDF for an MSDF sampled at 1:1 output scale:
    // median of the three channels, remapped from the pixel distance range.
    double fx = clamp(u, 0.0, 1.0)*target.width-.5;
    double fy = clamp(v, 0.0, 1.0)*target.height-.5;
    int fx0 = (int) floor(fx), fy0 = (int) floor(fy);
    int x0 = clamp(fx0, 0, target.width-1), x1 = clamp(fx0+1, 0, target.width-1);
    int y0 = clamp(fy0, 0, target.height-1), y1 = clamp(fy0+1, 0, target.height-1);
    double tx = clamp(fx-fx0, 0.0, 1.0);
    double ty = clamp(fy-fy0, 0.0, 1.0);
    const float *base = target.pixels+(size_t) target.y*target.stride+(size_t) 4*target.x;
    auto channel = [&](int px, int py, int c) -> float {
        return base[(size_t) py*target.stride+(size_t) 4*px+c];
    };
    float sd[3];
    for (int c = 0; c < 3; ++c) {
        float bottom = mix(mix(channel(x0, y0, c), channel(x1, y0, c), tx),
            mix(channel(x0, y1, c), channel(x1, y1, c), tx), ty);
        sd[c] = bottom;
    }
    DistanceMapping mapping = DistanceMapping::inverse(Range(distancePixels));
    return (float) clamp(mapping(median(sd[0], sd[1], sd[2]))+.5);
}

float previewGlyphMip(const std::vector<GlyphMipTarget> &targets,
    double u, double v, double lod, double distancePixels) {
    if (targets.empty())
        return 0.f;

    if (!(lod > 0))
        return level0DistancePreview(targets[0], u, v, distancePixels);

    // A chain that ends at level 0 has no area level to blend with.
    if (targets.size() < 2)
        return level0DistancePreview(targets[0], u, v, distancePixels);

    if (lod < 1) {
        // Between level 0 and level 1, the distance-based preview hands over
        // linearly to the first analytic coverage level.
        float level0 = level0DistancePreview(targets[0], u, v, distancePixels);
        float level1 = sampleCoverage(targets[1], u, v);
        return mix(level0, level1, (float) lod);
    }

    // Beyond level 1, adjacent area-coverage levels are blended linearly.
    double maxLod = (double) targets.size()-1;
    if (lod >= maxLod)
        return sampleCoverage(targets.back(), u, v);
    int lower = (int) floor(lod);
    int upper = lower+1;
    float fraction = (float) (lod-lower);
    return mix(sampleCoverage(targets[lower], u, v), sampleCoverage(targets[upper], u, v), fraction);
}

}
