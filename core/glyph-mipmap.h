
#pragma once

/*
 * GLYPH MULTILEVEL DISTANCE TEXTURES
 * ----------------------------------
 * Instead of downsampling an already generated distance field, every mip
 * level is re-sampled directly from the same vector Shape through the
 * existing MSDF generation core. All levels therefore cover the exact same
 * vector region, and sharp corners are preserved by the multi-channel
 * distance field at every resolution. A separate linear coverage channel is
 * computed from sub-pixel fill area inside the same vector region, so that
 * thin strokes and small holes keep a stable average ink amount when the
 * glyph is minified.
 *
 */

#include <cstddef>
#include <vector>
#include "base.h"
#include "Shape.h"
#include "Scanline.h"
#include "edge-coloring.h"

namespace msdfgen {

/// Destination rectangle of a single mip level inside a caller-owned pixel buffer.
/// All sizes and strides are counted in float elements; every pixel stores four consecutive floats.
struct GlyphMipTarget {

    /// Start of the pixel buffer (not necessarily the destination rectangle itself).
    float *pixels;
    /// Total number of float elements the buffer can hold.
    size_t capacity;
    /// Number of float elements between the beginnings of adjacent pixel rows.
    size_t stride;
    /// Pixel coordinate of the rectangle's origin inside the buffer.
    int x, y;
    /// Size of the rectangle in pixels.
    int width, height;

};

/// Generates the full mipmap chain for one vector Shape into the supplied destination rectangles.
/// left, bottom, right, top define the single vector region shared by every level.
/// distancePixels is the positive signed-distance range in the pixels of each level's
/// least-populated axis; it is converted to vector units independently for every level.
/// RGB are re-sampled through the MSDF generation core at each level, and alpha stores
/// the linear sub-pixel coverage (8x8 analytic scanline sampling, unified by fillRule).
/// Returns false (without writing any pixel) if any target is invalid or out of buffer bounds.
bool generateGlyphMips(const Shape &shape, double left, double bottom, double right, double top,
    double distancePixels, FillRule fillRule, const std::vector<GlyphMipTarget> &targets);

/// CPU preview of the coverage stored by generateGlyphMips. u, v are normalized texture
/// coordinates over the shared vector region. lod is a floating-point level index:
/// level 0 is evaluated through the renderSDF distance route, level 1 blends it with the
/// level 1 coverage, and higher LODs blend adjacent area levels linearly. LODs outside the
/// available level range clamp to the nearest valid level.
float previewGlyphMip(const std::vector<GlyphMipTarget> &targets,
    double u, double v, double lod, double distancePixels);

}
