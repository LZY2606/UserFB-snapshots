#include "mapbox/earcut_forest.hpp"

#include "mapbox/earcut.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace mapbox {
namespace {

using Point = std::array<double, 2>;

struct Ring {
    // The contour with consecutive duplicate points, including a repeated closing point, removed.
    // Those would only produce zero-area edges, so they are dropped from the geometry, but they
    // still occupy positions in the caller's flat vertex sequence.
    std::vector<Point> points;
    // Original position (within this ring's input) of each retained point.
    std::vector<std::size_t> original;
};

double cross(const Point& a, const Point& b, const Point& c) {
    return (b[0] - a[0]) * (c[1] - a[1]) - (b[1] - a[1]) * (c[0] - a[0]);
}

int sign(double v) { return (v > 0.0) - (v < 0.0); }

bool onSegment(const Point& a, const Point& b, const Point& p) {
    return p[0] >= std::min(a[0], b[0]) && p[0] <= std::max(a[0], b[0]) && p[1] >= std::min(a[1], b[1]) &&
           p[1] <= std::max(a[1], b[1]);
}

// Inclusive of endpoint contacts: distinct rings may not touch at all, and within a ring only
// adjacency is exempt, so any hit here means a boundary contact/overlap.
bool segmentsIntersect(const Point& a, const Point& b, const Point& c, const Point& d) {
    const double o1 = cross(a, b, c);
    const double o2 = cross(a, b, d);
    const double o3 = cross(c, d, a);
    const double o4 = cross(c, d, b);
    const int s1 = sign(o1), s2 = sign(o2), s3 = sign(o3), s4 = sign(o4);
    if (s1 * s2 < 0 && s3 * s4 < 0) return true;
    if (s1 == 0 && onSegment(a, b, c)) return true;
    if (s2 == 0 && onSegment(a, b, d)) return true;
    if (s3 == 0 && onSegment(c, d, a)) return true;
    if (s4 == 0 && onSegment(c, d, b)) return true;
    return false;
}

// Shoelace over the closed contour; doubled signed area.
double doubledArea(const std::vector<Point>& pts) {
    double sum = 0.0;
    const std::size_t n = pts.size();
    for (std::size_t i = 0, j = n > 0 ? n - 1 : 0; i < n; j = i++) {
        sum += pts[j][0] * pts[i][1] - pts[i][0] * pts[j][1];
    }
    return sum;
}

bool prepareRing(const std::vector<Point>& in, Ring& out) {
    out.points.clear();
    out.original.clear();
    for (std::size_t i = 0; i < in.size(); ++i) {
        if (!std::isfinite(in[i][0]) || !std::isfinite(in[i][1])) return false;
        // Drop consecutive duplicates: they would only contribute zero-area edges.
        if (out.points.empty() || in[i] != out.points.back()) {
            out.points.push_back(in[i]);
            out.original.push_back(i);
        }
    }
    // A repeated closing point is allowed, and still occupies its input position, but it is not a
    // distinct vertex of the contour, so drop it from the geometry as well.
    if (out.points.size() > 1 && out.points.front() == out.points.back()) {
        out.points.pop_back();
        out.original.pop_back();
    }
    return true;
}

// A simple contour: adjacent collinear edges may continue straight, but must never retrace (a
// spike is an overlapping edge pair); every non-adjacent edge pair must be disjoint.
bool isSimple(const Ring& ring) {
    const std::vector<Point>& p = ring.points;
    const std::size_t m = p.size();
    if (m < 3) return false;

    for (std::size_t i = 0; i < m; ++i) {
        const Point& prev = p[(i + m - 1) % m];
        const Point& cur = p[i];
        const Point& next = p[(i + 1) % m];
        if (cross(prev, cur, next) == 0.0) {
            const double dx1 = cur[0] - prev[0], dy1 = cur[1] - prev[1];
            const double dx2 = next[0] - cur[0], dy2 = next[1] - cur[1];
            if (dx1 * dx2 + dy1 * dy2 < 0.0) return false; // retraced / overlapping incident edges
        }
    }

    for (std::size_t i = 0; i < m; ++i) {
        for (std::size_t j = i + 1; j < m; ++j) {
            if (j == i + 1) continue;                // share p[j]
            if (i == 0 && j == m - 1) continue;      // closing edge meets the first edge at p[0]
            const Point& a = p[i];
            const Point& b = p[(i + 1) % m];
            const Point& c = p[j];
            const Point& d = p[(j + 1) % m];
            if (segmentsIntersect(a, b, c, d)) return false;
        }
    }
    return true;
}

bool ringsConflict(const Ring& x, const Ring& y) {
    const std::vector<Point>& p = x.points;
    const std::vector<Point>& q = y.points;
    for (std::size_t i = 0; i < p.size(); ++i) {
        const Point& a = p[i];
        const Point& b = p[(i + 1) % p.size()];
        for (std::size_t j = 0; j < q.size(); ++j) {
            const Point& c = q[j];
            const Point& d = q[(j + 1) % q.size()];
            if (segmentsIntersect(a, b, c, d)) return true;
        }
    }
    return false;
}

// Even-odd test for a point known not to lie on the ring boundary (separation was checked first).
bool pointInsideRing(const Point& pt, const Ring& ring) {
    const std::vector<Point>& p = ring.points;
    bool inside = false;
    for (std::size_t i = 0, j = p.size() - 1; i < p.size(); j = i++) {
        const Point& a = p[i];
        const Point& b = p[j];
        if ((a[1] > pt[1]) != (b[1] > pt[1])) {
            const double x = a[0] + (pt[1] - a[1]) * (b[0] - a[0]) / (b[1] - a[1]);
            if (pt[0] < x) inside = !inside;
        }
    }
    return inside;
}

} // namespace

bool triangulate_forest(const std::vector<std::vector<std::array<double, 2>>>& rings,
                        std::vector<uint32_t>& indices,
                        std::vector<ForestShell>& shells,
                        std::size_t& badRing) {
    const std::size_t n = rings.size();

    // Flat vertex offsets use the caller's raw concatenation order, so every input position (even a
    // dropped duplicate) keeps its slot.
    std::vector<std::size_t> offsets(n + 1, 0);
    for (std::size_t i = 0; i < n; ++i) offsets[i + 1] = offsets[i] + rings[i].size();

    std::vector<Ring> prepared(n);
    for (std::size_t i = 0; i < n; ++i) {
        if (!prepareRing(rings[i], prepared[i])) {
            badRing = i;
            return false;
        }
        if (prepared[i].points.size() < 3 || doubledArea(prepared[i].points) == 0.0) {
            badRing = i;
            return false;
        }
        if (!isSimple(prepared[i])) {
            badRing = i;
            return false;
        }
    }

    // Strict separation: any boundary intersection or contact between distinct rings is fatal.
    for (std::size_t i = 0; i < n; ++i) {
        for (std::size_t j = i + 1; j < n; ++j) {
            if (ringsConflict(prepared[i], prepared[j])) {
                badRing = i;
                return false;
            }
        }
    }

    // Containment depth decides parity: even -> filled shell, odd -> hole of the nearest container.
    std::vector<std::vector<unsigned char>> inside(n, std::vector<unsigned char>(n, 0));
    for (std::size_t i = 0; i < n; ++i) {
        for (std::size_t j = 0; j < n; ++j) {
            if (i != j) inside[i][j] = pointInsideRing(prepared[i].points[0], prepared[j]) ? 1 : 0;
        }
    }

    std::vector<std::size_t> depth(n, 0);
    for (std::size_t i = 0; i < n; ++i) {
        for (std::size_t j = 0; j < n; ++j) {
            if (inside[i][j]) ++depth[i];
        }
    }

    // The immediate container is the containing ring of greatest depth; all depths must be known
    // before this pass, so it is kept separate from the one above.
    std::vector<std::size_t> parent(n, n); // n == no container
    for (std::size_t i = 0; i < n; ++i) {
        std::size_t best = n;
        std::size_t bestDepth = 0;
        for (std::size_t j = 0; j < n; ++j) {
            if (inside[i][j] && (best == n || depth[j] > bestDepth)) {
                best = j;
                bestDepth = depth[j];
            }
        }
        parent[i] = best;
    }

    std::vector<std::vector<std::size_t>> children(n);
    for (std::size_t i = 0; i < n; ++i) {
        if (parent[i] != n) children[parent[i]].push_back(i);
    }

    // Build the result off to the side so a failure can never leave a partial (or mixed) result
    // behind; only a fully successful pass replaces the caller's vectors.
    std::vector<uint32_t> newIndices;
    std::vector<ForestShell> newShells;
    std::size_t writtenTriangles = 0;

    for (std::size_t i = 0; i < n; ++i) {
        if (depth[i] % 2 != 0) continue; // holes are consumed by their parent shell

        std::vector<std::vector<Point>> polygon;
        std::vector<std::size_t> globalVertex;
        auto addRing = [&](std::size_t r) {
            polygon.push_back(prepared[r].points);
            for (std::size_t k = 0; k < prepared[r].points.size(); ++k) {
                globalVertex.push_back(offsets[r] + prepared[r].original[k]);
            }
        };

        addRing(i);
        // Only direct child holes (odd depth, this ring as immediate container) belong here; rings
        // nested inside those holes are islands and become shells of their own.
        for (std::size_t h : children[i]) addRing(h);

        const std::vector<uint32_t> tris = mapbox::earcut<uint32_t>(polygon);
        newShells.push_back(ForestShell{i, writtenTriangles, tris.size() / 3});
        for (uint32_t v : tris) {
            newIndices.push_back(static_cast<uint32_t>(globalVertex[v]));
        }
        writtenTriangles += tris.size() / 3;
    }

    indices = std::move(newIndices);
    shells = std::move(newShells);
    return true;
}

} // namespace mapbox
