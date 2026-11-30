#include "check.h"
#include "mapbox/earcut_forest.hpp"

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <vector>

using P = std::array<double, 2>;
using Rings = std::vector<std::vector<P>>;

namespace {

std::vector<P> flatten(const Rings& rings) {
    std::vector<P> flat;
    for (const auto& r : rings) flat.insert(flat.end(), r.begin(), r.end());
    return flat;
}

double triangleArea(const P& a, const P& b, const P& c) {
    return std::abs((b[0] - a[0]) * (c[1] - a[1]) - (b[1] - a[1]) * (c[0] - a[0])) * 0.5;
}

double totalArea(const std::vector<P>& flat, const std::vector<uint32_t>& indices) {
    double area = 0.0;
    for (std::size_t i = 0; i + 2 < indices.size(); i += 3) {
        area += triangleArea(flat[indices[i]], flat[indices[i + 1]], flat[indices[i + 2]]);
    }
    return area;
}

bool close(double a, double b, double tol = 1e-9) { return std::abs(a - b) <= tol; }

bool indicesInRange(const std::vector<uint32_t>& indices, std::size_t vertexCount) {
    for (uint32_t i : indices) {
        if (static_cast<std::size_t>(i) >= vertexCount) return false;
    }
    return true;
}

bool allTrianglesNonzero(const std::vector<P>& flat, const std::vector<uint32_t>& indices) {
    if (indices.size() % 3 != 0) return false;
    for (std::size_t i = 0; i < indices.size(); i += 3) {
        if (triangleArea(flat[indices[i]], flat[indices[i + 1]], flat[indices[i + 2]]) <= 0.0) return false;
    }
    return true;
}

// Every shell's range must start where the previous one ended, in triangle units, and together
// they must account for exactly the triangles emitted.
bool rangesPartition(const std::vector<mapbox::ForestShell>& shells, std::size_t triangleCount) {
    std::size_t next = 0;
    for (const auto& s : shells) {
        if (s.firstTriangle != next) return false;
        next += s.triangleCount;
    }
    return next == triangleCount;
}

bool shellsAscending(const std::vector<mapbox::ForestShell>& shells) {
    for (std::size_t i = 1; i < shells.size(); ++i) {
        if (shells[i].ring <= shells[i - 1].ring) return false;
    }
    return true;
}

const mapbox::ForestShell* findShell(const std::vector<mapbox::ForestShell>& shells, std::size_t ring) {
    for (const auto& s : shells) {
        if (s.ring == ring) return &s;
    }
    return nullptr;
}

// Every index used by a shell must be one of the input positions belonging to that shell's outer
// ring or one of its direct holes; this is what lets a downstream per-corner array line up.
bool shellUsesOnly(const std::vector<uint32_t>& indices, const mapbox::ForestShell& s,
                   const std::vector<std::pair<std::size_t, std::size_t>>& spans) {
    for (std::size_t t = s.firstTriangle; t < s.firstTriangle + s.triangleCount; ++t) {
        for (std::size_t k = 0; k < 3; ++k) {
            const std::size_t v = indices[3 * t + k];
            bool ok = false;
            for (const auto& span : spans) {
                if (v >= span.first && v < span.second) ok = true;
            }
            if (!ok) return false;
        }
    }
    return true;
}

bool invalidPreserved(const Rings& rings, std::size_t badLo, std::size_t badHi) {
    std::vector<uint32_t> indices = {111u, 222u, 333u};
    std::vector<mapbox::ForestShell> shells = {{99, 7, 5}};
    std::size_t bad = 12345;

    const bool ok = mapbox::triangulate_forest(rings, indices, shells, bad);
    if (ok) return false;
    if (bad < badLo || bad > badHi) return false;
    if (indices.size() != 3 || indices[0] != 111u || indices[1] != 222u || indices[2] != 333u) return false;
    if (shells.size() != 1) return false;
    if (shells[0].ring != 99 || shells[0].firstTriangle != 7 || shells[0].triangleCount != 5) return false;
    return true;
}

} // namespace

// ---------------------------------------------------------------------------------------------
// forestTopology: even-odd nesting decides shells and holes, independent of ring order/winding.
// ---------------------------------------------------------------------------------------------

int test_inner_ring_first() {
    // The hole is listed before the ring that contains it.
    const Rings rings = {
        {{2, 2}, {6, 2}, {6, 6}, {2, 6}}, // area 16, depth 1 -> hole
        {{0, 0}, {8, 0}, {8, 8}, {0, 8}}, // area 64, depth 0 -> shell
    };
    std::vector<uint32_t> indices;
    std::vector<mapbox::ForestShell> shells;
    std::size_t bad = 999;
    TASK_CHECK(mapbox::triangulate_forest(rings, indices, shells, bad));
    TASK_CHECK(shells.size() == 1 && shells[0].ring == 1 && shells[0].triangleCount > 0);
    TASK_CHECK(indices.size() % 3 == 0 && !indices.empty());
    TASK_CHECK(rangesPartition(shells, indices.size() / 3));

    const std::vector<P> flat = flatten(rings);
    TASK_CHECK(indicesInRange(indices, flat.size()));
    TASK_CHECK(allTrianglesNonzero(flat, indices));
    TASK_CHECK(close(totalArea(flat, indices), 64.0 - 16.0));
    return 0;
}

int test_four_level_nesting() {
    const Rings rings = {
        {{0, 0}, {12, 0}, {12, 12}, {0, 12}}, // 144, depth 0 -> shell
        {{1, 1}, {11, 1}, {11, 11}, {1, 11}}, // 100, depth 1 -> hole
        {{2, 2}, {10, 2}, {10, 10}, {2, 10}}, // 64,  depth 2 -> island shell
        {{3, 3}, {9, 3}, {9, 9}, {3, 9}},     // 36,  depth 3 -> hole of the island
    };
    std::vector<uint32_t> indices;
    std::vector<mapbox::ForestShell> shells;
    std::size_t bad = 999;
    TASK_CHECK(mapbox::triangulate_forest(rings, indices, shells, bad));
    TASK_CHECK(shells.size() == 2);
    TASK_CHECK(shellsAscending(shells));
    TASK_CHECK(shells[0].ring == 0 && shells[1].ring == 2);
    TASK_CHECK(shells[0].triangleCount > 0 && shells[1].triangleCount > 0);
    TASK_CHECK(rangesPartition(shells, indices.size() / 3));

    const std::vector<P> flat = flatten(rings);
    TASK_CHECK(indicesInRange(indices, flat.size()));
    TASK_CHECK(allTrianglesNonzero(flat, indices));
    TASK_CHECK(close(totalArea(flat, indices), (144.0 - 100.0) + (64.0 - 36.0)));
    return 0;
}

int test_containers_listed_after_children() {
    // Deepest ring first: parent selection must see every ring's depth, not just those already
    // visited while computing depths.
    const Rings rings = {
        {{2, 2}, {10, 2}, {10, 10}, {2, 10}}, // depth 2 -> island shell
        {{1, 1}, {11, 1}, {11, 11}, {1, 11}}, // depth 1 -> hole
        {{0, 0}, {12, 0}, {12, 12}, {0, 12}}, // depth 0 -> shell
    };
    std::vector<uint32_t> indices;
    std::vector<mapbox::ForestShell> shells;
    std::size_t bad = 999;
    TASK_CHECK(mapbox::triangulate_forest(rings, indices, shells, bad));
    TASK_CHECK(shells.size() == 2 && shellsAscending(shells));
    TASK_CHECK(shells[0].ring == 0 && shells[1].ring == 2);
    TASK_CHECK(rangesPartition(shells, indices.size() / 3));

    const std::vector<P> flat = flatten(rings);
    TASK_CHECK(allTrianglesNonzero(flat, indices));
    TASK_CHECK(close(totalArea(flat, indices), 144.0 - 100.0 + 64.0));
    return 0;
}

int test_bbox_overlap_rings_separate() {
    // The two bounding boxes overlap, but the L-shape and the triangle are strictly disjoint.
    const Rings rings = {
        {{0, 0}, {6, 0}, {6, 2}, {2, 2}, {2, 6}, {0, 6}}, // L-shape, area 20
        {{3, 6}, {6, 6}, {6, 3}},                          // right triangle, area 4.5
    };
    std::vector<uint32_t> indices;
    std::vector<mapbox::ForestShell> shells;
    std::size_t bad = 999;
    TASK_CHECK(mapbox::triangulate_forest(rings, indices, shells, bad));
    TASK_CHECK(shells.size() == 2 && shellsAscending(shells));
    TASK_CHECK(shells[0].ring == 0 && shells[1].ring == 1);

    const std::vector<P> flat = flatten(rings);
    TASK_CHECK(rangesPartition(shells, indices.size() / 3));
    TASK_CHECK(indicesInRange(indices, flat.size()));
    TASK_CHECK(allTrianglesNonzero(flat, indices));
    TASK_CHECK(close(totalArea(flat, indices), 20.0 + 4.5));
    return 0;
}

int test_near_touching_separated() {
    // A hole sits very close to its outer ring but never contacts it: still valid.
    const Rings rings = {
        {{0, 0}, {10, 0}, {10, 10}, {0, 10}},       // area 100
        {{0.01, 0.01}, {9.99, 0.01}, {9.99, 9.99}, {0.01, 9.99}}, // area 99.6004
    };
    std::vector<uint32_t> indices;
    std::vector<mapbox::ForestShell> shells;
    std::size_t bad = 999;
    TASK_CHECK(mapbox::triangulate_forest(rings, indices, shells, bad));
    TASK_CHECK(shells.size() == 1 && shells[0].ring == 0 && shells[0].triangleCount > 0);
    TASK_CHECK(rangesPartition(shells, indices.size() / 3));

    const std::vector<P> flat = flatten(rings);
    TASK_CHECK(allTrianglesNonzero(flat, indices));
    TASK_CHECK(close(totalArea(flat, indices), 100.0 - 9.98 * 9.98, 1e-6));
    return 0;
}

int test_winding_independent() {
    const Rings ccw = {
        {{2, 2}, {6, 2}, {6, 6}, {2, 6}},
        {{0, 0}, {8, 0}, {8, 8}, {0, 8}},
    };
    const Rings cw = {
        {{2, 2}, {2, 6}, {6, 6}, {6, 2}},
        {{0, 0}, {0, 8}, {8, 8}, {8, 0}},
    };
    std::vector<uint32_t> a;
    std::vector<uint32_t> b;
    std::vector<mapbox::ForestShell> sa;
    std::vector<mapbox::ForestShell> sb;
    std::size_t bad = 999;
    TASK_CHECK(mapbox::triangulate_forest(ccw, a, sa, bad));
    TASK_CHECK(mapbox::triangulate_forest(cw, b, sb, bad));
    TASK_CHECK(sa.size() == 1 && sb.size() == 1);
    TASK_CHECK(sa[0].ring == 1 && sb[0].ring == 1);
    const std::vector<P> flat = flatten(cw);
    TASK_CHECK(close(totalArea(flat, b), 48.0));
    return 0;
}

// ---------------------------------------------------------------------------------------------
// forestIndex: indices follow the caller's raw concatenation (duplicate closing point included).
// ---------------------------------------------------------------------------------------------

int test_concat_order_with_closing_duplicate() {
    // Ring 0 repeats its first point at the end; that position still offsets every later ring.
    const Rings rings = {
        {{0, 0}, {8, 0}, {8, 8}, {0, 8}, {0, 0}}, // positions 0..4 (4 is the repeated closing point)
        {{2, 2}, {6, 2}, {6, 6}, {2, 6}},          // positions 5..8, hole
        {{3, 3}, {5, 3}, {5, 5}, {3, 5}},          // positions 9..12, island
        {{10, 0}, {12, 0}, {12, 2}, {10, 2}},      // positions 13..16, separate shell
    };
    std::vector<uint32_t> indices;
    std::vector<mapbox::ForestShell> shells;
    std::size_t bad = 999;
    TASK_CHECK(mapbox::triangulate_forest(rings, indices, shells, bad));
    TASK_CHECK(shells.size() == 3 && shellsAscending(shells));
    TASK_CHECK(shells[0].ring == 0 && shells[1].ring == 2 && shells[2].ring == 3);
    TASK_CHECK(rangesPartition(shells, indices.size() / 3));

    const std::vector<P> flat = flatten(rings);
    TASK_CHECK(flat.size() == 17);
    TASK_CHECK(indicesInRange(indices, flat.size()));
    TASK_CHECK(allTrianglesNonzero(flat, indices));
    TASK_CHECK(close(totalArea(flat, indices), (64.0 - 16.0) + 4.0 + 4.0));

    // The repeated closing point occupies position 4 but is never used as a distinct vertex.
    TASK_CHECK(flat[4] == flat[0]);
    const mapbox::ForestShell* outer = findShell(shells, 0);
    TASK_CHECK(outer != nullptr);
    if (outer) {
        TASK_CHECK(shellUsesOnly(indices, *outer, {{0, 4}, {5, 9}}));
    }
    const mapbox::ForestShell* island = findShell(shells, 2);
    TASK_CHECK(island != nullptr);
    if (island) TASK_CHECK(shellUsesOnly(indices, *island, {{9, 13}}));
    const mapbox::ForestShell* separate = findShell(shells, 3);
    TASK_CHECK(separate != nullptr);
    if (separate) TASK_CHECK(shellUsesOnly(indices, *separate, {{13, 17}}));
    return 0;
}

int test_ranges_counted_in_triangles() {
    const Rings rings = {
        {{0, 0}, {12, 0}, {12, 12}, {0, 12}},
        {{1, 1}, {11, 1}, {11, 11}, {1, 11}},
        {{2, 2}, {10, 2}, {10, 10}, {2, 10}},
        {{3, 3}, {9, 3}, {9, 9}, {3, 9}},
    };
    std::vector<uint32_t> indices;
    std::vector<mapbox::ForestShell> shells;
    std::size_t bad = 999;
    TASK_CHECK(mapbox::triangulate_forest(rings, indices, shells, bad));
    TASK_CHECK(shells.size() == 2);
    TASK_CHECK(rangesPartition(shells, indices.size() / 3));
    TASK_CHECK(indices.size() == 3 * (shells[0].triangleCount + shells[1].triangleCount));
    // A triangle-unit offset, not an index offset: the second shell starts right after the first
    // shell's last triangle.
    TASK_CHECK(shells[1].firstTriangle == shells[0].triangleCount);
    return 0;
}

int test_shell_scope() {
    const Rings rings = {
        {{0, 0}, {10, 0}, {10, 10}, {0, 10}},          // 0: shell A outer, positions 0..3
        {{2, 2}, {8, 2}, {8, 8}, {2, 8}},              // 1: hole of A, positions 4..7
        {{20, 0}, {30, 0}, {30, 10}, {20, 10}},        // 2: shell B outer, positions 8..11
        {{22, 2}, {28, 2}, {28, 8}, {22, 8}},          // 3: hole of B, positions 12..15
        {{4, 4}, {6, 4}, {6, 6}, {4, 6}},              // 4: island in A's hole, positions 16..19
    };
    std::vector<uint32_t> indices;
    std::vector<mapbox::ForestShell> shells;
    std::size_t bad = 999;
    TASK_CHECK(mapbox::triangulate_forest(rings, indices, shells, bad));
    TASK_CHECK(shells.size() == 3 && shellsAscending(shells));
    TASK_CHECK(shells[0].ring == 0 && shells[1].ring == 2 && shells[2].ring == 4);
    TASK_CHECK(rangesPartition(shells, indices.size() / 3));

    const std::vector<P> flat = flatten(rings);
    TASK_CHECK(indicesInRange(indices, flat.size()));
    TASK_CHECK(allTrianglesNonzero(flat, indices));
    TASK_CHECK(close(totalArea(flat, indices), (100.0 - 36.0) + (100.0 - 36.0) + 4.0));

    // Each shell may only reach into its own outer ring and its own direct holes.
    TASK_CHECK(shellUsesOnly(indices, shells[0], {{0, 8}}));   // outer 0..3 + hole 4..7
    TASK_CHECK(shellUsesOnly(indices, shells[1], {{8, 16}}));  // outer 8..11 + hole 12..15
    TASK_CHECK(shellUsesOnly(indices, shells[2], {{16, 20}})); // island only
    return 0;
}

// ---------------------------------------------------------------------------------------------
// forestInvalid: reject non-simple/zero-area/contacting input, naming the offending ring, with
// no partial output.
// ---------------------------------------------------------------------------------------------

int test_self_intersection() {
    const Rings rings = {
        {{0, 0}, {4, 0}, {4, 4}, {0, 4}},           // valid
        {{10, 10}, {14, 14}, {14, 10}, {10, 14}},   // bow-tie, self-intersecting
    };
    TASK_CHECK(invalidPreserved(rings, 1, 1));
    return 0;
}

int test_crossing_rings() {
    const Rings rings = {
        {{0, 0}, {4, 0}, {4, 4}, {0, 4}},
        {{2, 2}, {6, 2}, {6, 6}, {2, 6}},
    };
    TASK_CHECK(invalidPreserved(rings, 0, 1));
    return 0;
}

int test_vertex_touch() {
    const Rings rings = {
        {{0, 0}, {2, 0}, {2, 2}, {0, 2}},
        {{2, 2}, {4, 2}, {4, 4}, {2, 4}}, // shares only the corner (2, 2)
    };
    TASK_CHECK(invalidPreserved(rings, 0, 1));
    return 0;
}

int test_edge_overlap() {
    const Rings rings = {
        {{0, 0}, {2, 0}, {2, 2}, {0, 2}},
        {{2, 0}, {4, 0}, {4, 2}, {2, 2}}, // shares the whole edge x = 2
    };
    TASK_CHECK(invalidPreserved(rings, 0, 1));
    return 0;
}

int test_hole_touches_outer_without_crossing() {
    const Rings rings = {
        {{0, 0}, {8, 0}, {8, 8}, {0, 8}},             // outer
        {{0, 2}, {4, 2}, {4, 6}, {0, 6}},             // hole abuts the outer edge x = 0
    };
    TASK_CHECK(invalidPreserved(rings, 0, 1));
    return 0;
}

int test_zero_area_ring() {
    const Rings rings = {
        {{0, 0}, {4, 0}, {4, 4}, {0, 4}},             // valid
        {{10, 10}, {11, 11}, {12, 12}},               // collinear, zero area
    };
    TASK_CHECK(invalidPreserved(rings, 1, 1));
    return 0;
}

int test_zero_area_single_ring() {
    const Rings rings = {
        {{0, 0}, {1, 0}, {2, 0}},
    };
    TASK_CHECK(invalidPreserved(rings, 0, 0));
    return 0;
}

int test_overlapping_spike() {
    const Rings rings = {
        {{0, 0}, {4, 0}, {4, 4}, {0, 4}},
        {{10, 0}, {14, 0}, {14, 4}, {12, 4}, {14, 4}, {10, 4}}, // retraces an edge
    };
    TASK_CHECK(invalidPreserved(rings, 1, 1));
    return 0;
}

extern const struct task_case task_cases[] = {
    {"forestTopology", "inner_ring_first", test_inner_ring_first},
    {"forestTopology", "four_level_nesting", test_four_level_nesting},
    {"forestTopology", "containers_listed_after_children", test_containers_listed_after_children},
    {"forestTopology", "bbox_overlap_rings_separate", test_bbox_overlap_rings_separate},
    {"forestTopology", "near_touching_separated", test_near_touching_separated},
    {"forestTopology", "winding_independent", test_winding_independent},
    {"forestIndex", "concat_order_with_closing_duplicate", test_concat_order_with_closing_duplicate},
    {"forestIndex", "ranges_counted_in_triangles", test_ranges_counted_in_triangles},
    {"forestIndex", "shell_scope", test_shell_scope},
    {"forestInvalid", "self_intersection", test_self_intersection},
    {"forestInvalid", "crossing_rings", test_crossing_rings},
    {"forestInvalid", "vertex_touch", test_vertex_touch},
    {"forestInvalid", "edge_overlap", test_edge_overlap},
    {"forestInvalid", "hole_touches_outer_without_crossing", test_hole_touches_outer_without_crossing},
    {"forestInvalid", "zero_area_ring", test_zero_area_ring},
    {"forestInvalid", "zero_area_single_ring", test_zero_area_single_ring},
    {"forestInvalid", "overlapping_spike", test_overlapping_spike},
};

extern const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
