
#pragma once

#include <cstddef>
#include <vector>

#include "Shape.h"
#include "Scanline.h"
#include "edge-coloring.h"

namespace msdfgen {

/// Destination rectangle of one mip level inside a caller-owned float buffer.
/// Each pixel occupies 4 consecutive floats: the first three are the regenerated
/// MSDF channels (R, G, B) and the fourth is the linear sub-pixel fill coverage.
/// capacity and stride are counted in float items. stride is the pitch between
/// the starts of adjacent buffer rows, while x/y is the pixel-space origin of
/// the rectangle inside the buffer.
struct GlyphMipTarget {
    float *pixels;
    size_t capacity;
    size_t stride;
    int x, y;
    int width, height;
};

/// Generates a complete mip chain for a single vector Shape into the given
/// destination rectangles. Every level covers the same vector region
/// [left, right] x [bottom, top]; level sizes are supplied by the caller and
/// are expected to halve (rounded up) down to 1x1. The RGB channels of every
/// level are freshly sampled with the MSDF generation core - the previous
/// level's colors are never averaged. distancePixels is the positive distance
/// range expressed in pixels along the level's smaller pixel axis; it is
/// converted to vector units with that axis' own scale, while X and Y are
/// always mapped independently through the level's width and height.
/// The fourth channel is the fill-rule-consistent coverage estimated with a
/// fixed 8x8 sub-pixel grid per output pixel.
/// Returns false (and writes nothing at all) if any target is invalid or its
/// rectangle extends past the end of its buffer.
bool generateGlyphMips(const Shape &shape, double left, double bottom, double right, double top, double distancePixels, FillRule fillRule, const std::vector<GlyphMipTarget> &targets);

/// CPU preview of the mip chain at normalized texture coordinates (u, v) and
/// floating-point LOD. LOD 0 is reconstructed from the level-0 MSDF through the
/// existing renderSDF route; between LOD 0 and 1 it is linearly blended with
/// the level-1 coverage channel, and higher intervals blend adjacent coverage
/// levels the same way. Every level is sampled at the same normalized
/// coordinates. LOD outside the available range clamps to the nearest valid
/// level. A single-level chain always uses the level-0 distance preview.
/// distancePixels uses the same per-level smaller-axis convention as
/// generateGlyphMips. Returns the resulting linear coverage in [0, 1].
float previewGlyphMip(const std::vector<GlyphMipTarget> &targets, double u, double v, double lod, double distancePixels);

} // namespace msdfgen
