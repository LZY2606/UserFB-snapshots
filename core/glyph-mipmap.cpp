
#include "glyph-mipmap.h"

#include <algorithm>
#include <cmath>
#include <vector>

#include "../msdfgen.h"

namespace msdfgen {

namespace {

/// Side length of the fixed sub-pixel grid used for the linear coverage channel.
constexpr int COVERAGE_GRID = 8;
constexpr int CHANNELS_PER_PIXEL = 4;

inline float bilinearFloat(float a, float b, double weight) {
    return float(a + (b - a) * weight);
}

/// Float index of channel c of rect-local pixel (px, py) inside a target buffer.
inline size_t targetChannelIndex(const GlyphMipTarget &target, int px, int py, int channel) {
    return (size_t(target.y) + size_t(py)) * target.stride
         + (size_t(target.x) + size_t(px)) * CHANNELS_PER_PIXEL
         + size_t(channel);
}

/// Bilinear sample of the stored coverage channel (channel 3) at normalized
/// texture coordinates, using the same texel-center convention as
/// bitmap-interpolation.hpp and clamping at the rectangle edges.
float sampleCoverageChannel(const GlyphMipTarget &target, double u, double v) {
    double px = clamp(u, 0.0, 1.0) * double(target.width);
    double py = clamp(v, 0.0, 1.0) * double(target.height);
    px -= 0.5;
    py -= 0.5;

    int x0 = int(std::floor(px));
    int y0 = int(std::floor(py));
    double fx = px - x0;
    double fy = py - y0;
    int x1 = x0 + 1;
    int y1 = y0 + 1;
    x0 = clamp(x0, 0, target.width - 1);
    x1 = clamp(x1, 0, target.width - 1);
    y0 = clamp(y0, 0, target.height - 1);
    y1 = clamp(y1, 0, target.height - 1);

    auto coverageAt = [&](int x, int y) -> float {
        return target.pixels[targetChannelIndex(target, x, y, 3)];
    };

    float row0 = bilinearFloat(coverageAt(x0, y0), coverageAt(x1, y0), fx);
    float row1 = bilinearFloat(coverageAt(x0, y1), coverageAt(x1, y1), fx);
    return bilinearFloat(row0, row1, fy);
}

/// LOD-0 preview: de-interleave the level-0 MSDF into a compact 3-channel
/// bitmap and reconstruct coverage through the existing renderSDF route.
float sampleLevelZeroDistancePreview(const GlyphMipTarget &level0, double u, double v, double distancePixels) {
    const int width = level0.width;
    const int height = level0.height;

    Bitmap<float, 3> msdf(width, height);
    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
            const float *source = level0.pixels + targetChannelIndex(level0, x, y, 0);
            float *destination = msdf(x, y);
            destination[0] = source[0];
            destination[1] = source[1];
            destination[2] = source[2];
        }
    }

    Bitmap<float, 1> preview(width, height);
    renderSDF(preview, msdf, Range(distancePixels));

    const BitmapConstSection<float, 1> previewSection = preview;
    float result = 0.f;
    interpolate(&result, previewSection, Point2(u * double(width), v * double(height)));
    return result;
}

/// Validates that the rectangle's 4-float pixels all lie inside its buffer.
bool validateTarget(const GlyphMipTarget &target) {
    if (target.pixels == NULL)
        return false;
    if (target.width <= 0 || target.height <= 0 || target.x < 0 || target.y < 0)
        return false;
    if (target.stride == 0)
        return false;

    // Highest float index written: last channel of the last pixel of the last row.
    const size_t lastRow = size_t(target.y) + size_t(target.height) - 1;
    const size_t lastPixelColumn = size_t(target.x) + size_t(target.width) - 1;
    const size_t highestIndex = lastRow * target.stride
                              + lastPixelColumn * CHANNELS_PER_PIXEL + CHANNELS_PER_PIXEL - 1;
    return highestIndex < target.capacity;
}

/// Renders one mip level: fresh MSDF core sampling plus 8x8 fill-rule coverage.
bool generateLevel(const Shape &shape, double left, double bottom, double right, double top,
                   double distancePixels, FillRule fillRule, const GlyphMipTarget &target) {
    const int width = target.width;
    const int height = target.height;
    const double spanX = right - left;
    const double spanY = top - bottom;

    // Each axis maps its own level size onto the shared vector region.
    const double scaleX = double(width) / spanX;
    const double scaleY = double(height) / spanY;

    // The distance range is expressed in pixels along the level's smaller
    // pixel axis; convert that pixel width to vector units with that axis scale.
    const int lesserPixels = (width <= height ? width : height);
    const double lesserSpan = (width <= height ? spanX : spanY);
    const double rangeWidthVector = distancePixels * lesserSpan / double(lesserPixels);

    // Pixel coordinate (x + .5, y + .5) unprojects to
    // left + (x + .5) * spanX / width (and likewise for Y), so the pixel grid
    // [0, width] x [0, height] covers exactly [left, right] x [bottom, top].
    Projection projection(Vector2(scaleX, scaleY), Vector2(-left, -bottom));

    Bitmap<float, 3> msdf(width, height);
    generateMSDF(msdf, shape, projection, Range(rangeWidthVector));

    // Fixed 8x8 sub-pixel fill-area approximation. One scanline is built per
    // sub-row and the selected FillRule is applied uniformly to every sample,
    // so holes and overlapping contours are resolved exactly as rasterization.
    std::vector<int> filledCount(size_t(width) * size_t(height), 0);
    for (int py = 0; py < height; ++py) {
        for (int subY = 0; subY < COVERAGE_GRID; ++subY) {
            const double fy = (double(subY) + 0.5) / double(COVERAGE_GRID);
            const double y = bottom + (double(py) + fy) * spanY / double(height);

            Scanline scanline;
            shape.scanline(scanline, y);

            for (int px = 0; px < width; ++px) {
                for (int subX = 0; subX < COVERAGE_GRID; ++subX) {
                    const double fx = (double(subX) + 0.5) / double(COVERAGE_GRID);
                    const double x = left + (double(px) + fx) * spanX / double(width);
                    if (scanline.filled(x, fillRule))
                        ++filledCount[size_t(py) * size_t(width) + size_t(px)];
                }
            }
        }
    }

    // Commit the MSDF RGB and the linear coverage into the caller's layout.
    // For Y-downward shapes the MSDF core stores rows reversed relative to
    // the region's bottom-to-top convention used by the coverage grid.
    const bool yDownward = shape.getYAxisOrientation() == Y_DOWNWARD;
    const double coverageScale = 1.0 / double(COVERAGE_GRID * COVERAGE_GRID);
    for (int py = 0; py < height; ++py) {
        const int msdfY = yDownward ? height - 1 - py : py;
        for (int px = 0; px < width; ++px) {
            float *destination = target.pixels + targetChannelIndex(target, px, py, 0);
            const float *source = msdf(px, msdfY);
            destination[0] = source[0];
            destination[1] = source[1];
            destination[2] = source[2];
            destination[3] = float(filledCount[size_t(py) * size_t(width) + size_t(px)]) * float(coverageScale);
        }
    }

    return true;
}

} // namespace

bool generateGlyphMips(const Shape &shape, double left, double bottom, double right, double top,
                      double distancePixels, FillRule fillRule, const std::vector<GlyphMipTarget> &targets) {
    if (!std::isfinite(left) || !std::isfinite(bottom) || !std::isfinite(right) || !std::isfinite(top)
        || !std::isfinite(distancePixels))
        return false;
    if (!(right > left) || !(top > bottom) || !(distancePixels > 0.0))
        return false;
    if (targets.empty())
        return false;

    // Validate the whole chain first: an out-of-bounds destination fails the
    // call without writing any level, leaving all buffers (including neighboring
    // icons placed in the same atlases) untouched.
    for (const GlyphMipTarget &target : targets) {
        if (!validateTarget(target))
            return false;
    }

    for (const GlyphMipTarget &target : targets) {
        if (!generateLevel(shape, left, bottom, right, top, distancePixels, fillRule, target))
            return false;
    }
    return true;
}

float previewGlyphMip(const std::vector<GlyphMipTarget> &targets, double u, double v, double lod, double distancePixels) {
    if (targets.empty())
        return 0.0f;

    const int levelCount = int(targets.size());
    if (!std::isfinite(lod))
        lod = 0.0;
    lod = clamp(lod, 0.0, double(levelCount - 1));
    u = clamp(u, 0.0, 1.0);
    v = clamp(v, 0.0, 1.0);

    // A single level always uses the level-0 distance preview.
    if (levelCount == 1 || lod <= 0.0)
        return sampleLevelZeroDistancePreview(targets[0], u, v, distancePixels);

    const int lowerLevel = int(std::floor(lod));
    if (lowerLevel >= levelCount - 1)
        return sampleCoverageChannel(targets[levelCount - 1], u, v);

    const double blend = lod - double(lowerLevel);
    if (lowerLevel == 0) {
        // LOD 0 anchor comes from the renderSDF distance route; the interval
        // toward LOD 1 blends into the first area coverage level.
        const float distancePreview = sampleLevelZeroDistancePreview(targets[0], u, v, distancePixels);
        const float levelOneCoverage = sampleCoverageChannel(targets[1], u, v);
        return bilinearFloat(distancePreview, levelOneCoverage, blend);
    }

    const float lowerCoverage = sampleCoverageChannel(targets[lowerLevel], u, v);
    const float upperCoverage = sampleCoverageChannel(targets[lowerLevel + 1], u, v);
    return bilinearFloat(lowerCoverage, upperCoverage, blend);
}

} // namespace msdfgen
