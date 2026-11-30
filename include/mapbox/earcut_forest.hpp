#pragma once

// triangulate_forest: build an even-odd fill of a flat, unordered list of closed
// contour rings.
//
// Each input ring is one closed contour. Rings may arrive in editing order with
// either winding and with holes appearing before their outer ring; the nesting
// forest is recovered geometrically. Rings at even depth (outer shells and solid
// islands) are triangulated together with their direct child holes via earcut;
// each such ring becomes one ForestShell. Rings nested four levels deep and
// beyond keep alternating between hole and fill.
//
// The returned indices address the input vertices in their original concatenated
// order (ring 0's vertices first, then ring 1's, and so on), including any
// repeated closing vertex, so a single per-corner color array stays valid.

#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace mapbox {

// One triangulated filled ring (an outer boundary or a solid island).
struct ForestShell {
    std::size_t ring = 0;           // index of the shell's ring in the input list
    std::size_t firstTriangle = 0;  // first triangle belonging to this shell
    std::size_t triangleCount = 0;  // number of triangles in this shell
};

// Triangulate an even-odd fill of the given rings.
//
// Rings must be simple (no self-intersections, no repeated non-closing vertices,
// non-zero area) and pairwise strictly separated (no crossings, no touching
// points, no shared or overlapping edges). A ring may repeat its first vertex at
// the end as a closing point; that position still occupies its input index.
//
// On success returns true, appends all triangle indices (three per triangle, in
// original-vertex order) to `indices`, appends one ForestShell per filled ring
// to `shells` (ordered by ascending ring index) and leaves `badRing` untouched.
// On failure returns false, sets `badRing` to the index of a ring involved in
// the violation, and leaves both `indices` and `shells` unchanged.
bool triangulate_forest(const std::vector<std::vector<std::array<double, 2>>>& rings,
                        std::vector<uint32_t>& indices,
                        std::vector<ForestShell>& shells,
                        std::size_t& badRing);

} // namespace mapbox
