#include "mapbox/earcut_forest.hpp"
#include "check.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace {

using P = std::array<double, 2>;
using Rings = std::vector<std::vector<P>>;

double cross2(const P& a, const P& b, const P& c) {
    return (b[0] - a[0]) * (c[1] - a[1]) - (b[1] - a[1]) * (c[0] - a[0]);
}

double triangleArea(const P& a, const P& b, const P& c) {
    return std::fabs(cross2(a, b, c)) * 0.5;
}

std::vector<P> flatten(const Rings& rings) {
    std::vector<P> flat;
    for (const auto& ring : rings) flat.insert(flat.end(), ring.begin(), ring.end());
    return flat;
}

std::vector<std::size_t> ringOffsets(const Rings& rings) {
    std::vector<std::size_t> offsets(rings.size(), 0);
    std::size_t total = 0;
    for (std::size_t r = 0; r < rings.size(); ++r) {
        offsets[r] = total;
        total += rings[r].size();
    }
    return offsets;
}

std::size_t ringOfIndex(const std::vector<std::size_t>& offsets,
                        const Rings& rings,
                        std::size_t index) {
    for (std::size_t r = 0; r < rings.size(); ++r) {
        const std::size_t begin = offsets[r];
        const std::size_t end = begin + rings[r].size();
        if (index >= begin && index < end) return r;
    }
    return rings.size();
}

// Full success checker: shell ordering, contiguous triangle ranges, index bounds,
// non-degenerate triangles, total filled area, and per-shell index ownership.
int checkForest(const Rings& rings,
                const std::vector<std::size_t>& expectedShells,
                const std::vector<std::vector<std::size_t>>& expectedOwners,
                double expectedArea,
                const std::vector<uint32_t>& preIndices = {},
                const std::vector<mapbox::ForestShell>& preShells = {}) {
    std::vector<uint32_t> indices = preIndices;
    std::vector<mapbox::ForestShell> shells = preShells;
    std::size_t bad = 999;
    TASK_CHECK(mapbox::triangulate_forest(rings, indices, shells, bad));
    TASK_CHECK(bad == 999); // success leaves badRing untouched
    TASK_CHECK(indices.size() % 3 == 0 && !indices.empty());

    const std::vector<P> flat = flatten(rings);
    const std::vector<std::size_t> offsets = ringOffsets(rings);
    const std::size_t preTriangles = preIndices.size() / 3;

    TASK_CHECK(shells.size() == preShells.size() + expectedShells.size());

    std::vector<std::size_t> actualShellRings;
    for (std::size_t s = preShells.size(); s < shells.size(); ++s) {
        actualShellRings.push_back(shells[s].ring);
    }
    TASK_CHECK(actualShellRings == expectedShells);

    // Ranges must be contiguous, ordered, and cover every produced triangle.
    std::size_t expectedFirst = preTriangles;
    std::size_t triangleTotal = preTriangles;
    for (std::size_t s = preShells.size(); s < shells.size(); ++s) {
        TASK_CHECK(shells[s].firstTriangle == expectedFirst);
        TASK_CHECK(shells[s].triangleCount > 0);
        expectedFirst += shells[s].triangleCount;
        triangleTotal += shells[s].triangleCount;
    }
    TASK_CHECK(triangleTotal == indices.size() / 3);

    // Prefix content (if any) must survive the append untouched.
    for (std::size_t i = 0; i < preIndices.size(); ++i) {
        TASK_CHECK(indices[i] == preIndices[i]);
    }
    for (std::size_t s = 0; s < preShells.size(); ++s) {
        TASK_CHECK(shells[s].ring == preShells[s].ring);
        TASK_CHECK(shells[s].firstTriangle == preShells[s].firstTriangle);
        TASK_CHECK(shells[s].triangleCount == preShells[s].triangleCount);
    }

    double area = 0.0;
    for (std::size_t t = preIndices.size(); t < indices.size(); t += 3) {
        for (std::size_t k = 0; k < 3; ++k) TASK_CHECK(indices[t + k] < flat.size());
        const P& a = flat[indices[t]];
        const P& b = flat[indices[t + 1]];
        const P& c = flat[indices[t + 2]];
        const double ar = triangleArea(a, b, c);
        TASK_CHECK(ar > 0.0);
        area += ar;
    }
    TASK_CHECK(std::fabs(area - expectedArea) < 1e-9 * std::max(1.0, expectedArea));

    // Every triangle of a shell must address vertices of that shell ring or its
    // direct child holes, never another shell's vertices.
    for (std::size_t s = preShells.size(), e = 0; s < shells.size(); ++s, ++e) {
        std::vector<std::size_t> touched;
        const std::size_t begin = shells[s].firstTriangle * 3;
        const std::size_t end = begin + shells[s].triangleCount * 3;
        for (std::size_t i = begin; i < end; ++i) {
            touched.push_back(ringOfIndex(offsets, rings, indices[i]));
        }
        std::sort(touched.begin(), touched.end());
        touched.erase(std::unique(touched.begin(), touched.end()), touched.end());
        std::vector<std::size_t> want = expectedOwners[e];
        std::sort(want.begin(), want.end());
        TASK_CHECK(touched == want);
    }
    return 0;
}

// Failure checker: false return, badRing names an involved ring, and the output
// vectors are left exactly as the caller had them.
int checkFailure(const Rings& rings, const std::vector<std::size_t>& candidates) {
    const std::vector<uint32_t> savedIndices = {42u, 43u, 44u};
    const std::vector<mapbox::ForestShell> savedShells = {{7, 8, 9}};
    std::vector<uint32_t> indices = savedIndices;
    std::vector<mapbox::ForestShell> shells = savedShells;
    std::size_t bad = 999;
    TASK_CHECK(!mapbox::triangulate_forest(rings, indices, shells, bad));
    bool badNamesRing = false;
    for (std::size_t r : candidates) badNamesRing = badNamesRing || bad == r;
    TASK_CHECK(badNamesRing);
    TASK_CHECK(indices == savedIndices);
    TASK_CHECK(shells.size() == savedShells.size());
    TASK_CHECK(shells[0].ring == 7 && shells[0].firstTriangle == 8 &&
               shells[0].triangleCount == 9);
    return 0;
}

// ---- forestTopology -------------------------------------------------------

int topoHoleFirst() {
    // Hole (r0) and island (r2) are listed around their outer ring (r1), with a
    // second detached root shell r3. r1 is given clockwise on purpose.
    Rings rings = {
        {{10, 10}, {14, 10}, {14, 14}, {10, 14}},          // r0 hole in r1, area 16
        {{8, 8}, {8, 20}, {20, 20}, {20, 8}},              // r1 outer, CW, area 144
        {{11, 11}, {13, 11}, {13, 13}, {11, 13}},          // r2 island, area 4
        {{30, 30}, {34, 30}, {34, 34}, {30, 34}},          // r3 detached shell, area 16
    };
    // (144 - 16) + 4 + 16
    return checkForest(rings, {1, 2, 3}, {{1, 0}, {2}, {3}}, 148.0);
}

int topoFourLevels() {
    // Input order deliberately scrambled: level-3 hole, outer, level-2 island,
    // level-1 hole. Filled rings are r1 and r2.
    Rings rings = {
        {{6, 6}, {14, 6}, {14, 14}, {6, 14}},              // r0 level-3 hole, area 64
        {{0, 0}, {20, 0}, {20, 20}, {0, 20}},              // r1 outer shell, area 400
        {{4, 4}, {16, 4}, {16, 16}, {4, 16}},              // r2 level-2 island, area 144
        {{2, 2}, {18, 2}, {18, 18}, {2, 18}},              // r3 level-1 hole, area 256
    };
    // (400 - 256) + (144 - 64)
    return checkForest(rings, {1, 2}, {{1, 3}, {2, 0}}, 224.0);
}

int topoOverlappingBoxesSeparated() {
    // r1 sits in the notch of L-shaped r0: bounding boxes overlap heavily while
    // the contours keep a strict gap and neither ring contains the other.
    Rings rings = {
        {{0, 0}, {6, 0}, {6, 2}, {2, 2}, {2, 6}, {0, 6}},  // r0 L shape, area 20
        {{3, 3}, {5, 3}, {5, 5}, {3, 5}},                  // r1 inside the notch, area 4
    };
    return checkForest(rings, {0, 1}, {{0}, {1}}, 24.0);
}

int topoTightGapHole() {
    // Hole runs half a unit inside the outer ring on every side; mixed winding.
    Rings rings = {
        {{0, 0}, {10, 0}, {10, 10}, {0, 10}},              // r0 CCW outer, area 100
        {{0.5, 0.5}, {0.5, 9.5}, {9.5, 9.5}, {9.5, 0.5}},  // r1 CW hole, area 81
    };
    return checkForest(rings, {0}, {{0, 1}}, 19.0);
}

// ---- forestIndex ----------------------------------------------------------

int indexClosingDuplicate() {
    // r0 and r1 repeat their first vertex at the end; those slots still occupy
    // their original concatenated positions and indices must stay in range.
    Rings rings = {
        {{0, 0}, {8, 0}, {8, 8}, {0, 8}, {0, 0}},          // 5 slots, offset 0
        {{2, 2}, {6, 2}, {6, 6}, {2, 6}, {2, 2}},          // 5 slots, offset 5
        {{3, 3}, {5, 3}, {5, 5}, {3, 5}},                  // 4 slots, offset 10
    };
    const int rc = checkForest(rings, {0, 2}, {{0, 1}, {2}}, 52.0);
    if (rc) return rc;

    std::vector<uint32_t> indices;
    std::vector<mapbox::ForestShell> shells;
    std::size_t bad = 999;
    TASK_CHECK(mapbox::triangulate_forest(rings, indices, shells, bad));
    // Closing-duplicate slots (4 in r0, 9 in r1) are valid addresses in the
    // caller's 14-vertex concatenation.
    for (uint32_t index : indices) TASK_CHECK(index < 14u);
    return 0;
}

int indexRangesAndRemap() {
    // Three shells; verify each shell's range maps back to the original ring
    // concatenation rather than to a per-shell re-numbering.
    Rings rings = {
        {{2, 2}, {2, 6}, {6, 6}, {6, 2}},                  // r0 hole, offset 0
        {{0, 0}, {8, 0}, {8, 8}, {0, 8}, {0, 0}},          // r1 outer + closing, offset 4
        {{3, 3}, {5, 3}, {5, 5}, {3, 5}},                  // r2 island, offset 9
        {{10, 0}, {12, 0}, {12, 2}, {10, 2}},              // r3 detached, offset 13
    };
    return checkForest(rings, {1, 2, 3}, {{1, 0}, {2}, {3}}, 56.0);
}

int indexAppendsAfterExisting() {
    // Pre-existing content must be preserved with ranges accounting for it.
    Rings rings = {
        {{0, 0}, {2, 0}, {2, 2}, {0, 2}},
        {{5, 5}, {7, 5}, {7, 7}, {5, 7}},
    };
    const std::vector<uint32_t> preIndices = {11u, 12u, 13u};
    const std::vector<mapbox::ForestShell> preShells = {{99, 0, 1}};
    const int rc = checkForest(rings, {0, 1}, {{0}, {1}}, 8.0, preIndices, preShells);
    if (rc) return rc;

    std::vector<uint32_t> indices = preIndices;
    std::vector<mapbox::ForestShell> shells = preShells;
    std::size_t bad = 999;
    TASK_CHECK(mapbox::triangulate_forest(rings, indices, shells, bad));
    TASK_CHECK(shells[1].firstTriangle == 1);
    TASK_CHECK(shells[2].firstTriangle == 1 + shells[1].triangleCount);
    return 0;
}

// ---- forestInvalid --------------------------------------------------------

int invalidSelfCrossing() {
    Rings rings = {
        {{0, 0}, {4, 4}, {4, 0}, {0, 4}}, // bowtie
    };
    return checkFailure(rings, {0});
}

int invalidTouchingPoint() {
    // Hole vertex (4,0) sits on the outer ring's bottom edge: strict separation
    // violated even though no edges cross.
    Rings rings = {
        {{0, 0}, {8, 0}, {8, 8}, {0, 8}},
        {{4, 0}, {6, 0}, {6, 2}, {4, 2}},
    };
    return checkFailure(rings, {0, 1});
}

int invalidSharedEdge() {
    // Second ring's left edge overlaps a segment of the outer ring's right edge.
    Rings rings = {
        {{0, 0}, {8, 0}, {8, 8}, {0, 8}},
        {{8, 2}, {10, 2}, {10, 6}, {8, 6}},
    };
    return checkFailure(rings, {0, 1});
}

int invalidZeroArea() {
    {
        Rings rings = {{{0, 0}, {2, 0}, {4, 0}}}; // all collinear
        const int rc = checkFailure(rings, {0});
        if (rc) return rc;
    }
    {
        Rings rings = {{{0, 0}, {1, 1}}}; // fewer than three vertices
        const int rc = checkFailure(rings, {0});
        if (rc) return rc;
    }
    {
        // Closing duplicate leaves fewer than three distinct vertices.
        Rings rings = {{{0, 0}, {1, 1}, {0, 0}}};
        const int rc = checkFailure(rings, {0});
        if (rc) return rc;
    }
    return 0;
}

int invalidCrossingContours() {
    // Two bars whose edges cross properly.
    Rings rings = {
        {{0, 2}, {6, 2}, {6, 4}, {0, 4}},
        {{2, 0}, {4, 0}, {4, 6}, {2, 6}},
    };
    return checkFailure(rings, {0, 1});
}

int invalidDuplicateInteriorVertex() {
    Rings rings = {
        {{0, 0}, {4, 0}, {4, 4}, {4, 4}, {0, 4}}, // repeated non-closing vertex
    };
    return checkFailure(rings, {0});
}

} // namespace

extern const struct task_case task_cases[] = {
    {"forestTopology", "holeFirst", topoHoleFirst},
    {"forestTopology", "fourLevels", topoFourLevels},
    {"forestTopology", "overlappingBoxesSeparated", topoOverlappingBoxesSeparated},
    {"forestTopology", "tightGapHole", topoTightGapHole},
    {"forestIndex", "closingDuplicate", indexClosingDuplicate},
    {"forestIndex", "rangesAndRemap", indexRangesAndRemap},
    {"forestIndex", "appendsAfterExisting", indexAppendsAfterExisting},
    {"forestInvalid", "selfCrossing", invalidSelfCrossing},
    {"forestInvalid", "touchingPoint", invalidTouchingPoint},
    {"forestInvalid", "sharedEdge", invalidSharedEdge},
    {"forestInvalid", "zeroArea", invalidZeroArea},
    {"forestInvalid", "crossingContours", invalidCrossingContours},
    {"forestInvalid", "duplicateInteriorVertex", invalidDuplicateInteriorVertex},
};
extern const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
