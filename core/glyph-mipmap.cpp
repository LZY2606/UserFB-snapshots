
#include "glyph-mipmap.h"

#include <cmath>
#include <limits>
#include "arithmetics.hpp"
#include "Bitmap.h"
#include "bitmap-interpolation.hpp"
#include "DistanceMapping.h"
#include "Projection.h"
#include "SDFTransformation.h"
#include "render-sdf.h"
#include "../msdfgen.h"

namespace msdfgen {

/// Number of subpixel samples per axis used to estimate the linear coverage channel.
static const int COVERAGE_SUBSAMPLES = 8;

/// Validates a destination rectangle against its buffer. capacity and stride are in floats.
static bool validateTarget(const GlyphMipTarget &target) {
    if (!target.pixels || target.width <= 0 || target.height <= 0 || target.x < 0 || target.y < 0)
        return false;
    if (target.stride < 4 || target.stride > (size_t) std::numeric_limits<int>::max())
        return false;
    // Guard every multiplication against overflow of size_t before trusting the result.
    size_t x = (size_t) target.x, y = (size_t) target.y;
    size_t w = (size_t) target.width, h = (size_t) target.height;
    size_t max = std::numeric_limits<size_t>::max();
    if (x > max/4-w || (x+w)*4 > target.stride)
        return false;
    size_t rowEnd = (x+w)*4;
    if (y > max/target.stride || h-1 > max/target.stride-y)
        return false;
    size_t lastRow = (y+h-1)*target.stride;
    if (lastRow > target.capacity || rowEnd > target.capacity-lastRow)
        return false;
    return true;
}

/// Returns the destination rectangle as a section with four floats per pixel.
static BitmapSection<float, 4> targetSection(const GlyphMipTarget &target) {
    return BitmapSection<float, 4>(target.pixels+target.y*target.stride+4*(size_t) target.x, target.width, target.height, (int) target.stride);
}

static BitmapConstSection<float, 4> targetConstSection(const GlyphMipTarget &target) {
    return BitmapConstSection<float, 4>(target.pixels+target.y*target.stride+4*(size_t) target.x, target.width, target.height, (int) target.stride);
}

/**
 * Rasterizes the shape into a single-channel coverage bitmap by averaging an 8x8 grid of
 * subpixel fill tests per output pixel. All contours of the shape participate in every
 * scanline, so holes and overlapping contours are resolved consistently by fillRule.
 */
static void generateCoverage(BitmapSection<float, 1> output, const Shape &shape, const Projection &projection, FillRule fillRule) {
    output.reorient(shape.getYAxisOrientation());
    for (int y = 0; y < output.height; ++y)
        for (int x = 0; x < output.width; ++x)
            *output(x, y) = 0;
    Scanline scanline;
    for (int y = 0; y < output.height; ++y) {
        for (int sy = 0; sy < COVERAGE_SUBSAMPLES; ++sy) {
            double sampleY = y+(sy+.5)/COVERAGE_SUBSAMPLES;
            shape.scanline(scanline, projection.unprojectY(sampleY));
            for (int x = 0; x < output.width; ++x) {
                int filled = 0;
                for (int sx = 0; sx < COVERAGE_SUBSAMPLES; ++sx) {
                    double sampleX = x+(sx+.5)/COVERAGE_SUBSAMPLES;
                    if (scanline.filled(projection.unprojectX(sampleX), fillRule))
                        ++filled;
                }
                *output(x, y) += float(filled)/float(COVERAGE_SUBSAMPLES*COVERAGE_SUBSAMPLES);
            }
        }
    }
}

/// Returns the smaller-axis pixel size of a level covering the same vector region.
static double levelPixelSize(int width, int height, double regionWidth, double regionHeight) {
    // distancePixels is based on the axis with fewer pixels, i.e. the larger pixel extent.
    if (width <= height)
        return regionWidth/width;
    return regionHeight/height;
}

bool generateGlyphMips(const Shape &shape, double left, double bottom, double right, double top, double distancePixels, FillRule fillRule, const std::vector<GlyphMipTarget> &levels) {
    if (levels.empty())
        return false;
    if (!(right > left) || !(top > bottom) || !(distancePixels > 0))
        return false;
    // Validate every destination and the level size chain before writing anything, so that a
    // failed call leaves all icons' pixels untouched.
    for (size_t i = 0; i < levels.size(); ++i)
        if (!validateTarget(levels[i]))
            return false;
    for (size_t i = 1; i < levels.size(); ++i) {
        int prevWidth = levels[i-1].width, prevHeight = levels[i-1].height;
        if (prevWidth == 1 && prevHeight == 1)
            return false; // no levels beyond 1x1
        if (levels[i].width != (prevWidth+1)/2 || levels[i].height != (prevHeight+1)/2)
            return false;
    }

    double regionWidth = right-left, regionHeight = top-bottom;
    const Vector2 translate(-left, -bottom);
    for (size_t i = 0; i < levels.size(); ++i) {
        const GlyphMipTarget &target = levels[i];
        int width = target.width, height = target.height;
        Projection projection(Vector2(width/regionWidth, height/regionHeight), translate);
        double distance = distancePixels*levelPixelSize(width, height, regionWidth, regionHeight);
        SDFTransformation transformation(projection, Range(2*distance));

        Bitmap<float, 3> msdf(width, height);
        Bitmap<float, 1> coverage(width, height);
        generateMSDF(BitmapSection<float, 3>(msdf), shape, transformation);
        generateCoverage(BitmapSection<float, 1>(coverage), shape, projection, fillRule);

        BitmapSection<float, 4> dest = targetSection(target);
        for (int y = 0; y < height; ++y) {
            for (int x = 0; x < width; ++x) {
                const float *rgb = msdf(x, y);
                float *pixel = dest(x, y);
                pixel[0] = rgb[0];
                pixel[1] = rgb[1];
                pixel[2] = rgb[2];
                pixel[3] = *coverage(x, y);
            }
        }
    }
    return true;
}

/// Samples the coverage stored in the alpha slot of a level with bilinear interpolation.
static float sampleCoverage(const GlyphMipTarget &target, double u, double v) {
    float sample[4];
    interpolate(sample, targetConstSection(target), Point2(u*target.width, v*target.height));
    return sample[3];
}

/// Reconstructs level-0 coverage through the regular renderSDF path.
static float previewLevel0(const GlyphMipTarget &target, double u, double v, double distancePixels) {
    int width = target.width, height = target.height;
    Bitmap<float, 3> sdf(width, height);
    BitmapConstSection<float, 4> src = targetConstSection(target);
    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
            const float *srcPixel = src(x, y);
            float *dstPixel = sdf(x, y);
            dstPixel[0] = srcPixel[0];
            dstPixel[1] = srcPixel[1];
            dstPixel[2] = srcPixel[2];
        }
    }
    Bitmap<float, 1> coverage(width, height);
    renderSDF(BitmapSection<float, 1>(coverage), BitmapConstSection<float, 3>(sdf), distancePixels > 0 ? Range(2*distancePixels) : Range(0));
    float sample;
    interpolate(&sample, BitmapConstSection<float, 1>(coverage), Point2(u*width, v*height));
    return sample;
}

float previewGlyphMip(const std::vector<GlyphMipTarget> &levels, double u, double v, double lod, double distancePixels) {
    if (levels.empty())
        return 0;
    for (size_t i = 0; i < levels.size(); ++i)
        if (!validateTarget(levels[i]))
            return 0;
    if (levels.size() == 1)
        return previewLevel0(levels[0], u, v, distancePixels);
    // Clamp the LOD to the available level range, treating NaN as zero.
    double maxLod = double(levels.size()-1);
    if (!(lod > 0))
        lod = 0;
    else if (lod > maxLod)
        lod = maxLod;
    int lower = (int) std::floor(lod);
    if (lower >= (int) levels.size())
        lower = (int) levels.size()-1;
    double fraction = lod-lower;
    float coverage = lower == 0 ? previewLevel0(levels[0], u, v, distancePixels) : sampleCoverage(levels[lower], u, v);
    int upper = lower+1;
    if (upper >= (int) levels.size() || fraction <= 0)
        return coverage;
    float upperCoverage = sampleCoverage(levels[upper], u, v);
    return float((1-fraction)*coverage+fraction*upperCoverage);
}

}
