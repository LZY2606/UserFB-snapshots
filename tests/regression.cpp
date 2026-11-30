// Regression checks for earcutWithEdges(): triangle indices plus per-edge provenance.
//
// The cases exercise three polygons called out in the task:
//   A  a rectangle with two holes and collinear subdivisions on the outer ring
//   B  a one-hole polygon fed in both normal and reversed ring winding
//   C  a concave polygon with consecutive collinear points, a duplicate closure and a
//      zero-length ring edge
//
// Groups: triangulation (full index payload), provenance (edge lengths / source segments /
// bridge pairing), compatibility (the legacy index-only API keeps working unchanged).

#include "task_support/check.h"

#include "mapbox/earcut.hpp"

#include <array>
#include <cmath>
#include <cstdint>
#include <map>
#include <utility>
#include <vector>

namespace {

using Point = std::array<double, 2>;
using N = uint32_t;
using Edge = mapbox::TriangleEdge<N>;

constexpr double EPS = 1e-9;

bool nearEq(double a, double b) { return std::abs(a - b) <= EPS * (1.0 + std::max(std::abs(a), std::abs(b))); }

double dist(const Point& a, const Point& b) { return std::hypot(b[0] - a[0], b[1] - a[1]); }

// perimeter of the input rings, skipping zero-length original edges (they have no stroke length)
double perimeterOf(const std::vector<std::vector<Point>>& rings) {
    double total = 0;
    for (const auto& ring : rings) {
        for (size_t k = 0; k < ring.size(); ++k) {
            const double d = dist(ring[k], ring[(k + 1) % ring.size()]);
            if (d > 0) total += d;
        }
    }
    return total;
}

const Edge* findEdge(const mapbox::Triangulation<N>& t, N a, N b) {
    for (const auto& e : t.edges)
        if (e.a == a && e.b == b) return &e;
    return nullptr;
}

// Polygon A: outer ring with two collinear subdivisions on the bottom (e0+e1) and right
// (e2+e3) sides, plus two strictly interior holes.
std::vector<std::vector<Point>> polygonA() {
    return {
        {{0, 0}, {5, 0}, {10, 0}, {10, 5}, {10, 10}, {0, 10}},
        {{2, 2}, {2, 4}, {4, 4}, {4, 2}},
        {{6, 6}, {8, 6}, {8, 8}, {6, 8}},
    };
}

// Polygon B in the winding earcut normalizes toward, and the same geometry fed in reversed.
std::vector<std::vector<Point>> polygonBNormal() {
    return {
        {{0, 0}, {10, 0}, {10, 10}, {0, 10}},
        {{2, 2}, {2, 4}, {4, 4}, {4, 2}},
    };
}
std::vector<std::vector<Point>> polygonBReversed() {
    return {
        {{0, 0}, {0, 10}, {10, 10}, {10, 0}},
        {{2, 2}, {4, 2}, {4, 4}, {2, 4}},
    };
}

// Polygon C: concave notch, four consecutive collinear bottom vertices, a repeated closed-loop
// vertex (v9 == v10), a zero-length edge (e9) and a zero-length closing edge (e11).
std::vector<std::vector<Point>> polygonC() {
    return {
        {{0, 0}, {2, 0}, {4, 0}, {6, 0}, {6, 4}, {4, 4}, {4, 2}, {2, 2},
         {2, 4}, {0, 4}, {0, 4}, {0, 0}},
    };
}

bool sameIndices(const std::vector<N>& got, const std::vector<N>& want) {
    if (got.size() != want.size()) return false;
    for (size_t i = 0; i < got.size(); ++i)
        if (got[i] != want[i]) return false;
    return true;
}

// ---------------- triangulation group ----------------

int triangulationTwoHoles() {
    const auto rings = polygonA();
    const auto t = mapbox::earcutWithEdges<N>(rings);
    const std::vector<N> want = {
        5, 0, 6,  5, 6, 7,  5, 7, 10,  5, 10, 13,  5, 13, 12,  11, 10, 7,
        11, 7, 8,  11, 8, 9,  9, 6, 0,  9, 0, 2,  4, 5, 12,  4, 12, 11,
        11, 9, 2,  11, 2, 4};
    TASK_CHECK(sameIndices(t.indices, want));
    TASK_CHECK(t.indices.size() == 42);          // 14 triangles
    TASK_CHECK(t.edges.size() == t.indices.size()); // 3 edges per triangle
    return 0;
}

int triangulationReversed() {
    const auto normal = mapbox::earcutWithEdges<N>(polygonBNormal());
    const auto reversed = mapbox::earcutWithEdges<N>(polygonBReversed());
    const std::vector<N> wantReversed = {
        0, 4, 7,  5, 4, 0,  5, 0, 3,  5, 3, 2,
        1, 0, 7,  1, 7, 6,  6, 5, 2,  6, 2, 1};
    TASK_CHECK(sameIndices(reversed.indices, wantReversed));
    // reversed input triangulates the same region into the same number of triangles
    TASK_CHECK(reversed.indices.size() == normal.indices.size());
    TASK_CHECK(reversed.edges.size() == reversed.indices.size());
    return 0;
}

int triangulationConcave() {
    const auto t = mapbox::earcutWithEdges<N>(polygonC());
    const std::vector<N> want = {
        10, 0, 1,  2, 3, 4,  4, 5, 6,  2, 4, 6,
        2, 6, 7,  1, 2, 7,  10, 1, 7,  10, 7, 8};
    TASK_CHECK(sameIndices(t.indices, want));
    TASK_CHECK(t.indices.size() == 24); // 8 triangles
    TASK_CHECK(t.edges.size() == 24);
    return 0;
}

// Every edge follows its triangle's own winding (edge 3k is idx[3k] -> idx[3k+1]) and every
// triangle is consistently oriented (CCW in a y-up system).
int triangulationWindingAndAlignment() {
    const auto rings = polygonA();
    const auto t = mapbox::earcutWithEdges<N>(rings);
    std::vector<Point> flat;
    for (const auto& r : rings) flat.insert(flat.end(), r.begin(), r.end());
    for (size_t k = 0; k < t.indices.size(); k += 3) {
        TASK_CHECK(t.edges[k].a == t.indices[k] && t.edges[k].b == t.indices[k + 1]);
        TASK_CHECK(t.edges[k + 1].a == t.indices[k + 1] && t.edges[k + 1].b == t.indices[k + 2]);
        TASK_CHECK(t.edges[k + 2].a == t.indices[k + 2] && t.edges[k + 2].b == t.indices[k]);
        const Point& a = flat[t.indices[k]];
        const Point& b = flat[t.indices[k + 1]];
        const Point& c = flat[t.indices[k + 2]];
        const double cross = (b[0] - a[0]) * (c[1] - a[1]) - (b[1] - a[1]) * (c[0] - a[0]);
        TASK_CHECK(cross > 0);
    }
    return 0;
}

// ---------------- provenance group ----------------

// Edge lengths match the caller's coordinates; the collinear outer-ring subdivisions merge into
// one triangle edge that still names every source segment; all nonzero ring edges are covered
// exactly once and the stroked length equals the input perimeter.
int provenanceLengthsAndCoverage() {
    const auto rings = polygonA();
    const auto t = mapbox::earcutWithEdges<N>(rings);
    std::vector<Point> flat;
    for (const auto& r : rings) flat.insert(flat.end(), r.begin(), r.end());

    // merged bottom edge: one triangle edge, two source segments in brush order
    const Edge* bottom = findEdge(t, 0, 2);
    TASK_CHECK(bottom && bottom->kind == mapbox::EdgeKind::ring);
    TASK_CHECK(bottom->segments.size() == 2);
    TASK_CHECK(bottom->segments[0].ring == 0 && bottom->segments[0].edge == 0 && bottom->segments[0].forward);
    TASK_CHECK(bottom->segments[1].ring == 0 && bottom->segments[1].edge == 1 && bottom->segments[1].forward);
    TASK_CHECK(nearEq(bottom->length, 10.0));

    // merged right edge: e2 + e3, distinct segment entries rather than one collapsed id
    const Edge* right = findEdge(t, 2, 4);
    TASK_CHECK(right && right->kind == mapbox::EdgeKind::ring);
    TASK_CHECK(right->segments.size() == 2);
    TASK_CHECK(right->segments[0].edge == 2 && right->segments[1].edge == 3);
    TASK_CHECK(nearEq(right->length, 10.0));

    // per-edge length always equals the coordinate distance, whatever its kind
    std::map<std::pair<uint32_t, uint32_t>, int> cover;
    double stroked = 0, fragmentLength = 0;
    for (const Edge& e : t.edges) {
        TASK_CHECK(nearEq(e.length, dist(flat[e.a], flat[e.b])));
        if (e.kind == mapbox::EdgeKind::ring) {
            stroked += e.length;
            TASK_CHECK(e.slitId == 0);
        }
        double segSum = 0;
        for (const auto& s : e.segments) {
            cover[{s.ring, s.edge}]++;
            const double sl = dist(rings[s.ring][s.edge],
                                   rings[s.ring][(s.edge + 1) % rings[s.ring].size()]);
            segSum += sl;
            fragmentLength += sl;
        }
        if (e.kind == mapbox::EdgeKind::ring) TASK_CHECK(nearEq(segSum, e.length));
    }

    // every nonzero ring edge of all three rings is named exactly once, fragments from distinct
    // rings keep their own ring id instead of being conflated by coincident geometry
    size_t nonzeroEdges = 0;
    for (const auto& r : rings)
        for (size_t k = 0; k < r.size(); ++k)
            if (dist(r[k], r[(k + 1) % r.size()]) > 0) ++nonzeroEdges;
    TASK_CHECK(cover.size() == nonzeroEdges);
    for (const auto& kv : cover) TASK_CHECK(kv.second == 1);
    TASK_CHECK(cover.count({1, 0}) && cover.count({2, 0})); // hole ids stay distinct
    TASK_CHECK(nearEq(fragmentLength, perimeterOf(rings)));
    TASK_CHECK(nearEq(stroked, perimeterOf(rings))); // no fused slit in this polygon
    return 0;
}

// Each hole elimination inserts one bridge: its two sides share a pairing id, are typed bridge,
// and run between the same endpoints in opposite directions. Plain interior diagonals have no
// pairing id and also occur as opposite-oriented twins.
int provenanceBridgePairs() {
    const auto t = mapbox::earcutWithEdges<N>(polygonA());

    std::map<uint32_t, std::vector<const Edge*>> bridges;
    std::map<std::pair<N, N>, int> diagonalSides;
    for (const Edge& e : t.edges) {
        if (e.kind == mapbox::EdgeKind::bridge) {
            TASK_CHECK(e.slitId != 0 && e.segments.empty());
            bridges[e.slitId].push_back(&e);
        } else if (e.kind == mapbox::EdgeKind::diagonal) {
            TASK_CHECK(e.slitId == 0 && e.segments.empty());
            diagonalSides[{std::min(e.a, e.b), std::max(e.a, e.b)}]++;
        }
    }

    TASK_CHECK(bridges.size() == 2); // one bridge per hole
    for (const auto& kv : bridges) {
        TASK_CHECK(kv.second.size() == 2);
        const Edge* e1 = kv.second[0];
        const Edge* e2 = kv.second[1];
        TASK_CHECK(e1->a == e2->b && e1->b == e2->a);
        TASK_CHECK(nearEq(e1->length, e2->length));
    }
    // a known pair: hole 1 bridge 0 <-> 6
    const Edge* fwd = findEdge(t, 0, 6);
    const Edge* rev = findEdge(t, 6, 0);
    TASK_CHECK(fwd && rev && fwd->kind == mapbox::EdgeKind::bridge && rev->kind == mapbox::EdgeKind::bridge);
    TASK_CHECK(fwd->slitId == rev->slitId);
    TASK_CHECK(nearEq(fwd->length, std::sqrt(8.0)));

    for (const auto& kv : diagonalSides) TASK_CHECK(kv.second == 2);
    return 0;
}

// Reversed input: geometry and lengths are unchanged, but every source segment is reported in the
// reverse direction, and segment ids still point at the caller's original ring edges.
int provenanceReversedDirections() {
    const auto rings = polygonBReversed();
    const auto t = mapbox::earcutWithEdges<N>(rings);

    std::map<std::pair<uint32_t, uint32_t>, int> cover;
    for (const Edge& e : t.edges) {
        for (const auto& s : e.segments) {
            TASK_CHECK(!s.forward); // whole polygon was fed in the opposite winding
            cover[{s.ring, s.edge}]++;
        }
    }
    // all four outer and all four hole edges are covered, each once
    for (uint32_t r = 0; r < 2; ++r)
        for (uint32_t k = 0; k < 4; ++k) {
            const int count = cover[{r, k}];
            TASK_CHECK(count == 1);
        }

    // a normal-winding run on the same geometry reports the inverse directions
    const auto normal = mapbox::earcutWithEdges<N>(polygonBNormal());
    for (const Edge& e : normal.edges)
        for (const auto& s : e.segments) TASK_CHECK(s.forward);

    // the ring-edge length totals agree regardless of winding
    double reversedStroke = 0, normalStroke = 0;
    for (const Edge& e : t.edges)
        if (e.kind == mapbox::EdgeKind::ring) reversedStroke += e.length;
    for (const Edge& e : normal.edges)
        if (e.kind == mapbox::EdgeKind::ring) normalStroke += e.length;
    TASK_CHECK(nearEq(reversedStroke, 48.0));
    TASK_CHECK(nearEq(normalStroke, 48.0));
    return 0;
}

// Collinear/duplicate handling in the concave polygon: a triangle edge spanning the repeated
// closed-loop vertex still resolves to the single real ring edge; zero-length original edges
// contribute nothing and never appear as segments.
int provenanceCollinearAndDegenerate() {
    const auto rings = polygonC();
    const auto t = mapbox::earcutWithEdges<N>(rings);

    // v8 -> v10 skips the duplicate v9: one real ring edge (e8), length 2, no phantom segment
    const Edge* acrossDuplicate = findEdge(t, 8, 10);
    TASK_CHECK(acrossDuplicate && acrossDuplicate->kind == mapbox::EdgeKind::ring);
    TASK_CHECK(acrossDuplicate->segments.size() == 1);
    TASK_CHECK(acrossDuplicate->segments[0].ring == 0 && acrossDuplicate->segments[0].edge == 8);
    TASK_CHECK(acrossDuplicate->segments[0].forward);
    TASK_CHECK(nearEq(acrossDuplicate->length, 2.0));

    // the long edge across the repeated closure keeps the real closing edge e10
    const Edge* closing = findEdge(t, 10, 0);
    TASK_CHECK(closing && closing->kind == mapbox::EdgeKind::ring);
    TASK_CHECK(closing->segments.size() == 1 && closing->segments[0].edge == 10);
    TASK_CHECK(nearEq(closing->length, 4.0));

    for (const Edge& e : t.edges)
        for (const auto& s : e.segments) {
            TASK_CHECK(s.edge != 9);  // v9 -> v10 is zero-length
            TASK_CHECK(s.edge != 11); // v11 -> v0 is zero-length
        }

    double stroked = 0;
    std::map<uint32_t, int> coveredEdges;
    for (const Edge& e : t.edges) {
        if (e.kind == mapbox::EdgeKind::ring) stroked += e.length;
        for (const auto& s : e.segments) coveredEdges[s.edge]++;
    }
    // every nonzero edge (e0..e8, e10) exactly once
    for (uint32_t k = 0; k <= 8; ++k) TASK_CHECK(coveredEdges[k] == 1);
    TASK_CHECK(coveredEdges[10] == 1);
    TASK_CHECK(coveredEdges.count(9) == 0 && coveredEdges.count(11) == 0);
    TASK_CHECK(nearEq(stroked, perimeterOf(rings)));
    TASK_CHECK(nearEq(stroked, 24.0));
    return 0;
}

// ---------------- compatibility group ----------------

// The legacy index-only API is byte-for-byte the same triangulation, and the baseline fixture
// still produces its known triangle count and area.
int compatibilityLegacyApi() {
    const std::vector<std::vector<Point>> baseline = {
        {{0, 0}, {6, 0}, {6, 5}, {0, 5}},
        {{1, 1}, {1, 3}, {3, 3}, {3, 1}},
    };
    const auto legacy = mapbox::earcut<N>(baseline);
    const auto tracked = mapbox::earcutWithEdges<N>(baseline);
    TASK_CHECK(legacy.size() == 24);
    TASK_CHECK(legacy == tracked.indices);

    std::vector<Point> flat;
    for (const auto& r : baseline) flat.insert(flat.end(), r.begin(), r.end());
    double area = 0;
    for (size_t k = 0; k < legacy.size(); k += 3) {
        const Point& a = flat[legacy[k]];
        const Point& b = flat[legacy[k + 1]];
        const Point& c = flat[legacy[k + 2]];
        area += std::abs((b[0] - a[0]) * (c[1] - a[1]) - (b[1] - a[1]) * (c[0] - a[0])) / 2;
    }
    TASK_CHECK(nearEq(area, 26.0));

    for (const auto& rings : {polygonA(), polygonBReversed(), polygonC()}) {
        TASK_CHECK(mapbox::earcut<N>(rings) == mapbox::earcutWithEdges<N>(rings).indices);
    }
    return 0;
}

// Other index widths and the optional Delaunay post-pass keep working on the legacy payload.
int compatibilityIndexTypesAndRefine() {
    const auto rings = polygonA();
    const auto wide = mapbox::earcut<uint32_t>(rings);
    const auto narrow = mapbox::earcut<uint16_t>(rings);
    TASK_CHECK(wide.size() == narrow.size());
    for (size_t i = 0; i < wide.size(); ++i) TASK_CHECK(wide[i] == narrow[i]);

    std::vector<Point> flat;
    for (const auto& r : rings) flat.insert(flat.end(), r.begin(), r.end());
    auto refined = wide;
    mapbox::refine(refined, flat);
    TASK_CHECK(refined.size() == wide.size()); // refinement never changes triangle count
    return 0;
}

int compatibilityEmptyInput() {
    const std::vector<std::vector<Point>> empty;
    TASK_CHECK(mapbox::earcut<N>(empty).empty());
    const auto t = mapbox::earcutWithEdges<N>(empty);
    TASK_CHECK(t.indices.empty() && t.edges.empty());
    return 0;
}

} // namespace

// External linkage on purpose: task_support/driver.c references these symbols directly.
extern const struct task_case task_cases[] = {
    {"triangulation", "two_holes_full_indices", triangulationTwoHoles},
    {"triangulation", "reversed_full_indices", triangulationReversed},
    {"triangulation", "concave_full_indices", triangulationConcave},
    {"triangulation", "winding_and_edge_alignment", triangulationWindingAndAlignment},

    {"provenance", "lengths_and_coverage", provenanceLengthsAndCoverage},
    {"provenance", "bridge_pairing", provenanceBridgePairs},
    {"provenance", "reversed_directions", provenanceReversedDirections},
    {"provenance", "collinear_and_degenerate", provenanceCollinearAndDegenerate},

    {"compatibility", "legacy_api_unchanged", compatibilityLegacyApi},
    {"compatibility", "index_types_and_refine", compatibilityIndexTypesAndRefine},
    {"compatibility", "empty_polygon", compatibilityEmptyInput},
};

extern const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
