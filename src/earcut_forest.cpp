#include "mapbox/earcut_forest.hpp"

#include "mapbox/earcut.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <vector>

namespace mapbox {
namespace {

using Point = std::array<double, 2>;
using Ring = std::vector<Point>;

// Winding sign of the (b - a) x (c - a) cross product; zero means collinear.
double orient(const Point& a, const Point& b, const Point& c) {
    return (b[0] - a[0]) * (c[1] - a[1]) - (b[1] - a[1]) * (c[0] - a[0]);
}

bool samePoint(const Point& a, const Point& b) { return a[0] == b[0] && a[1] == b[1]; }

// True when p lies on the closed segment a-b (collinear and inside its bbox).
bool onSegment(const Point& p, const Point& a, const Point& b) {
    return orient(a, b, p) == 0.0 && std::min(a[0], b[0]) <= p[0] && p[0] <= std::max(a[0], b[0]) &&
           std::min(a[1], b[1]) <= p[1] && p[1] <= std::max(a[1], b[1]);
}

// Strict crossing: the two segments cut through each other at an interior point.
bool properCross(const Point& a, const Point& b, const Point& c, const Point& d) {
    const double c1 = orient(a, b, c);
    const double c2 = orient(a, b, d);
    const double c3 = orient(c, d, a);
    const double c4 = orient(c, d, b);
    const bool ab = (c1 > 0.0 && c2 < 0.0) || (c1 < 0.0 && c2 > 0.0);
    const bool cd = (c3 > 0.0 && c4 < 0.0) || (c3 < 0.0 && c4 > 0.0);
    return ab && cd;
}

// Any contact between two closed segments: a proper crossing, an endpoint lying
// on the other segment, or collinear overlap (partial or full).
// `sharedAllowed` names endpoint pairs that coincide by construction (adjacent
// edges of one ring); every other contact is a violation.
bool segmentsContact(const Point& a, const Point& b, const Point& c, const Point& d,
                     bool sharedAllowed) {
    if (properCross(a, b, c, d)) return true;
    if (onSegment(a, c, d) && !(sharedAllowed && (samePoint(a, c) || samePoint(a, d)))) return true;
    if (onSegment(b, c, d) && !(sharedAllowed && (samePoint(b, c) || samePoint(b, d)))) return true;
    if (onSegment(c, a, b) && !(sharedAllowed && (samePoint(c, a) || samePoint(c, b)))) return true;
    if (onSegment(d, a, b) && !(sharedAllowed && (samePoint(d, a) || samePoint(d, b)))) return true;
    return false;
}

struct RingInfo {
    Ring points;                 // closing duplicate, if any, removed
    std::size_t vertexCount = 0; // original size, closing duplicate kept
    double minX = 0, minY = 0, maxX = 0, maxY = 0;
    double bboxArea = 0;
};

bool bboxesDisjoint(const RingInfo& a, const RingInfo& b) {
    return a.maxX < b.minX || b.maxX < a.minX || a.maxY < b.minY || b.maxY < b.minY;
}

// Ray-cast containment; callers guarantee p is never on the ring's boundary.
bool pointInRing(const Point& p, const Ring& ring) {
    bool inside = false;
    for (std::size_t i = 0, j = ring.size() - 1; i < ring.size(); j = i++) {
        const Point& a = ring[j];
        const Point& b = ring[i];
        if ((b[1] > p[1]) != (a[1] > p[1]) &&
            p[0] < (a[0] - b[0]) * (p[1] - b[1]) / (a[1] - b[1]) + b[0]) {
            inside = !inside;
        }
    }
    return inside;
}

} // namespace

bool triangulate_forest(const std::vector<std::vector<Point>>& rings,
                        std::vector<uint32_t>& indices,
                        std::vector<ForestShell>& shells,
                        std::size_t& badRing) {
    const std::size_t n = rings.size();

    // Everything is built into local outputs first; they replace the caller's
    // vectors only once every ring has validated and every shell triangulated.
    std::vector<uint32_t> outIndices;
    std::vector<ForestShell> outShells;

    // Shell ranges index into the caller's final indices vector, so triangles
    // appended after pre-existing content keep absolute firstTriangle values.
    const std::size_t triangleBase = indices.size() / 3;

    auto fail = [&](std::size_t bad) -> bool {
        badRing = bad;
        return false;
    };

    std::vector<RingInfo> info(n);
    std::vector<std::size_t> offset(n, 0);

    // earcut packs vertex indices into a 31-bit node field for N = uint32_t.
    constexpr std::size_t maxVertices = static_cast<std::size_t>(0x7fffffff);
    std::size_t totalVertices = 0;

    // ---- per-ring validation: closing point, duplicates, area, simplicity ----
    for (std::size_t r = 0; r < n; ++r) {
        const Ring& orig = rings[r];
        if (orig.size() < 3) return fail(r);

        RingInfo& ir = info[r];
        ir.vertexCount = orig.size();
        ir.points = orig;
        if (samePoint(ir.points.front(), ir.points.back())) ir.points.pop_back();
        if (ir.points.size() < 3) return fail(r);

        const std::size_t m = ir.points.size();

        for (std::size_t a = 0; a < m; ++a) {
            for (std::size_t b = a + 1; b < m; ++b) {
                if (samePoint(ir.points[a], ir.points[b])) return fail(r);
            }
        }

        double twiceArea = 0.0;
        for (std::size_t a = 0; a < m; ++a) {
            const Point& p = ir.points[a];
            const Point& q = ir.points[(a + 1) % m];
            twiceArea += p[0] * q[1] - q[0] * p[1];
        }
        // Exact-zero shoelace, plus the all-collinear case whose rounded
        // shoelace sum can come out tiny but non-zero: both are zero-area rings.
        bool allCollinear = true;
        for (std::size_t a = 2; a < m; ++a) {
            if (orient(ir.points[0], ir.points[1], ir.points[a]) != 0.0) {
                allCollinear = false;
                break;
            }
        }
        if (twiceArea == 0.0 || allCollinear) return fail(r);

        for (std::size_t e1 = 0; e1 < m; ++e1) {
            const Point& a = ir.points[e1];
            const Point& b = ir.points[(e1 + 1) % m];
            for (std::size_t e2 = e1 + 1; e2 < m; ++e2) {
                const Point& c = ir.points[e2];
                const Point& d = ir.points[(e2 + 1) % m];
                const bool adjacent = (e2 == e1 + 1) || (e1 == 0 && e2 == m - 1);
                if (segmentsContact(a, b, c, d, adjacent)) return fail(r);
            }
        }

        ir.minX = ir.maxX = ir.points[0][0];
        ir.minY = ir.maxY = ir.points[0][1];
        for (const Point& p : ir.points) {
            ir.minX = std::min(ir.minX, p[0]);
            ir.maxX = std::max(ir.maxX, p[0]);
            ir.minY = std::min(ir.minY, p[1]);
            ir.maxY = std::max(ir.maxY, p[1]);
        }
        ir.bboxArea = (ir.maxX - ir.minX) * (ir.maxY - ir.minY);

        offset[r] = totalVertices;
        totalVertices += ir.vertexCount;
        if (totalVertices > maxVertices) return fail(r);
    }

    // ---- pairwise validation: rings must be strictly separated ----
    for (std::size_t i = 0; i < n; ++i) {
        for (std::size_t j = i + 1; j < n; ++j) {
            if (bboxesDisjoint(info[i], info[j])) continue;
            const Ring& ri = info[i].points;
            const Ring& rj = info[j].points;
            for (std::size_t e1 = 0; e1 < ri.size(); ++e1) {
                const Point& a = ri[e1];
                const Point& b = ri[(e1 + 1) % ri.size()];
                for (std::size_t e2 = 0; e2 < rj.size(); ++e2) {
                    const Point& c = rj[e2];
                    const Point& d = rj[(e2 + 1) % rj.size()];
                    // Distinct rings share no vertices: any contact is forbidden.
                    if (segmentsContact(a, b, c, d, false)) return fail(i);
                }
            }
        }
    }

    // ---- recover the nesting forest from geometry ---------------------------
    // Boundaries never touch, so a ring whose vertex lies inside another ring is
    // fully contained by it. The smallest containing ring is the direct parent.
    std::vector<int> parent(n, -1);
    std::vector<std::vector<std::size_t>> children(n);

    for (std::size_t idx = 0; idx < n; ++idx) {
        std::size_t found = n;
        double bestArea = std::numeric_limits<double>::infinity();
        for (std::size_t r = 0; r < n; ++r) {
            if (r == idx) continue;
            if (pointInRing(info[idx].points[0], info[r].points) && info[r].bboxArea < bestArea) {
                bestArea = info[r].bboxArea;
                found = r;
            }
        }
        parent[idx] = found == n ? -1 : static_cast<int>(found);
        if (found != n) children[found].push_back(idx);
    }

    std::vector<int> depth(n, -1);
    for (std::size_t root = 0; root < n; ++root) {
        if (parent[root] != -1) continue;
        std::vector<std::size_t> stack;
        stack.push_back(root);
        depth[root] = 0;
        while (!stack.empty()) {
            const std::size_t cur = stack.back();
            stack.pop_back();
            for (std::size_t child : children[cur]) {
                if (depth[child] != -1) return fail(child); // defensive: nesting cycle
                depth[child] = depth[cur] + 1;
                stack.push_back(child);
            }
        }
    }
    for (std::size_t r = 0; r < n; ++r) {
        if (depth[r] < 0) return fail(r);
    }

    // Even depth: filled region (outer shells and solid islands get their own
    // shell); odd depth: hole, triangulated as a direct child of its shell.
    std::vector<std::size_t> shellRings;
    for (std::size_t r = 0; r < n; ++r) {
        if (depth[r] % 2 == 0) shellRings.push_back(r);
    }

    // ---- one earcut polygon per shell, indices remapped to the input layout --
    for (std::size_t shell : shellRings) {
        std::vector<std::vector<Point>> polygon;
        std::vector<std::size_t> ringOrder;
        std::vector<std::size_t> localOffset;
        std::size_t localVertices = 0;

        polygon.push_back(info[shell].points);
        ringOrder.push_back(shell);
        localOffset.push_back(localVertices);
        localVertices += info[shell].points.size();

        for (std::size_t hole : children[shell]) {
            if (depth[hole] % 2 != 1) continue; // islands become shells themselves
            polygon.push_back(info[hole].points);
            ringOrder.push_back(hole);
            localOffset.push_back(localVertices);
            localVertices += info[hole].points.size();
        }

        std::vector<uint32_t> tris = earcut<uint32_t>(polygon);
        if (tris.empty() || tris.size() % 3 != 0) return fail(shell);
        for (uint32_t local : tris) {
            if (static_cast<std::size_t>(local) >= localVertices) return fail(shell);
        }

        // Map earcut's per-polygon indices back to the caller's concatenation.
        std::vector<uint32_t> localToGlobal(localVertices);
        for (std::size_t k = 0; k < ringOrder.size(); ++k) {
            const std::size_t r = ringOrder[k];
            for (std::size_t v = 0; v < info[r].points.size(); ++v) {
                localToGlobal[localOffset[k] + v] =
                    static_cast<uint32_t>(offset[r] + v);
            }
        }

        ForestShell record;
        record.ring = shell;
        record.firstTriangle = triangleBase + outIndices.size() / 3;
        record.triangleCount = tris.size() / 3;
        for (uint32_t local : tris) outIndices.push_back(localToGlobal[local]);
        outShells.push_back(record);
    }

    indices.insert(indices.end(), outIndices.begin(), outIndices.end());
    shells.insert(shells.end(), outShells.begin(), outShells.end());
    return true;
}

} // namespace mapbox
