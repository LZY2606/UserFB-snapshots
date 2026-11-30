#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace mapbox {

// One triangulated shell. `ring` is the index of the outer ring in the input vector, and
// [firstTriangle, firstTriangle + triangleCount) is the shell's slice of the flat triangle list
// (counted in triangles, three indices each) written to `indices`.
struct ForestShell {
    std::size_t ring;
    std::size_t firstTriangle;
    std::size_t triangleCount;
};

// Triangulate a flat collection of closed contours whose filled area is defined by even-odd nesting
// parity rather than by a caller-supplied outer-first grouping.
//
// Contours may be listed in any order and with either winding. A ring's containment depth (the
// number of other rings that contain it) decides its role: even depth is filled and becomes a shell,
// odd depth is a hole. Each shell is triangulated by earcut against its direct child holes; a ring
// nested inside a hole (an island) therefore starts its own shell. Shells are reported in ascending
// input-ring order, and the returned indices are positions into the input vertices concatenated
// ring after ring in the order they were supplied (a repeated closing point at the end of a ring is
// allowed and still occupies its original input position).
//
// Every ring must bound a positive area and be simple, and distinct rings must be strictly
// separated: intersections, touching (a vertex or edge contact), overlapping collinear edges, and
// zero-area rings are rejected. On any such error the function returns false, writes the offending
// original ring index to `badRing`, and leaves `indices` and `shells` untouched.
bool triangulate_forest(const std::vector<std::vector<std::array<double, 2>>>& rings,
                        std::vector<uint32_t>& indices,
                        std::vector<ForestShell>& shells,
                        std::size_t& badRing);

} // namespace mapbox
