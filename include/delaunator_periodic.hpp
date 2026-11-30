#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <map>
#include <stdexcept>
#include <tuple>
#include <utility>
#include <vector>

#include "delaunator.hpp"

namespace delaunator {

// Delaunay triangulation on a cylinder: the X axis is periodic with the
// given period (map width) while the Y axis stays an ordinary open axis.
//
// Input coordinates may lie outside one period; they are wrapped into
// [0, period) first. Points that coincide exactly after wrapping are merged
// and the first occurrence wins. Output vertex ids always refer back to the
// input coordinate array.
//
// The triangulation is computed in the unfolded domain (the wrapped points
// replicated into the neighbouring periods) with the regular Delaunator, so
// collinearity is decided on the unfolded point set: samples that sit on a
// diagonal of the fundamental domain still produce faces, and only inputs
// whose unfolded copies remain collinear yield no faces at all.
//
// Each periodic equivalence class of faces is emitted exactly once. Next to
// the vertex ids, every face carries a per-corner wrap count so a renderer
// can rebuild the actually unfolded triangle:
//
//     unfolded_x = normalized[2 * v]     + triangle_shifts[3 * f + k] * period
//     unfolded_y = normalized[2 * v + 1]
//
// Halfedges keep the usual delaunator layout (3 per face; halfedge h is the
// edge from triangles[h] to triangles[next(h)], wound like the faces).
// Edges that meet across the seam are linked like any other pair.
// halfedge_shifts[h] is the integer frame translation applied when crossing
// halfedge h into the twin face, and halfedge_shifts[h] +
// halfedge_shifts[twin] == 0 (reversing the crossing cancels the shift).
// Edges on the open top/bottom boundary have halfedges[h] == INVALID_INDEX.
class PeriodicDelaunator {
public:
    std::vector<double> const& coords;
    const double period;

    std::vector<std::size_t> triangles;      // 3 vertex ids per face, ids refer to input points
    std::vector<std::size_t> halfedges;      // twin halfedge id or INVALID_INDEX (open boundary)
    std::vector<int> triangle_shifts;        // 3 per face: per-corner horizontal wrap counts
    std::vector<int> halfedge_shifts;        // 1 per halfedge: frame translation towards the twin
    std::vector<double> normalized;          // 2 per input point: x wrapped into [0, period)

    PeriodicDelaunator(std::vector<double> const& in_coords, double in_period);
};

inline PeriodicDelaunator::PeriodicDelaunator(std::vector<double> const& in_coords, double in_period)
    : coords(in_coords),
      period(in_period),
      triangles(),
      halfedges(),
      triangle_shifts(),
      halfedge_shifts(),
      normalized() {
    if (!(in_period > 0.0)) {
        throw std::invalid_argument("PeriodicDelaunator: period must be positive");
    }

    const std::size_t n = coords.size() / 2;
    normalized.resize(2 * n);

    // Wrap X into [0, period) and merge exact duplicates; the first
    // occurrence of a point keeps its input index as the vertex id.
    std::vector<double> canon;
    std::vector<std::size_t> first_input;
    std::map<std::pair<double, double>, std::size_t> seen;
    for (std::size_t i = 0; i < n; ++i) {
        const double x = coords[2 * i];
        const double y = coords[2 * i + 1];
        double xn = std::fmod(x, period);
        if (xn < 0.0) xn += period;
        if (xn == 0.0) xn = 0.0; // fold -0.0
        normalized[2 * i] = xn;
        normalized[2 * i + 1] = y;
        const std::pair<double, double> key(xn, y);
        if (seen.find(key) != seen.end()) continue;
        seen[key] = first_input.size();
        first_input.push_back(i);
        canon.push_back(xn);
        canon.push_back(y);
    }

    const std::size_t m = first_input.size();
    if (m < 3) return; // not enough distinct points for any face

    // Unfold: replicate the wrapped points into the neighbouring periods and
    // triangulate the unfolded strip with the existing Delaunator. Copies
    // -2..2 keep the kept strip (copies 0 and 1) far from the hull of the
    // replicated set.
    std::vector<double> unfolded;
    unfolded.reserve(2 * m * 5);
    for (int c = -2; c <= 2; ++c) {
        const double dx = static_cast<double>(c) * period;
        for (std::size_t p = 0; p < m; ++p) {
            unfolded.push_back(canon[2 * p] + dx);
            unfolded.push_back(canon[2 * p + 1]);
        }
    }

    std::unique_ptr<Delaunator> mesh;
    try {
        mesh.reset(new Delaunator(unfolded));
    } catch (const std::exception&) {
        return; // still collinear in the unfolded domain: no faces
    }

    // Keep one representative per periodic equivalence class of faces: the
    // translate whose smallest copy index is 0. Its stored wrap counts are
    // the absolute copy indices of that translate.
    typedef std::tuple<std::size_t, std::size_t, int> edge_key; // (from, to, shift_to - shift_from)
    std::map<edge_key, std::size_t> open_edges;

    const std::size_t tcount = mesh->triangles.size() / 3;
    for (std::size_t t = 0; t < tcount; ++t) {
        std::size_t v[3];
        int s[3];
        for (int k = 0; k < 3; ++k) {
            const std::size_t rid = mesh->triangles[3 * t + k];
            v[k] = rid % m;
            s[k] = static_cast<int>(rid / m) - 2;
        }
        if (std::min(std::min(s[0], s[1]), s[2]) != 0) continue;

        const std::size_t f = triangles.size() / 3;
        for (int k = 0; k < 3; ++k) {
            triangles.push_back(first_input[v[k]]);
            triangle_shifts.push_back(s[k]);
        }
        halfedges.resize(3 * f + 3, INVALID_INDEX);
        halfedge_shifts.resize(3 * f + 3, 0);

        for (int k = 0; k < 3; ++k) {
            const std::size_t h = 3 * f + static_cast<std::size_t>(k);
            const std::size_t a = triangles[h];
            const std::size_t b = triangles[3 * f + (k + 1) % 3];
            const int da = s[k];
            const int db = s[(k + 1) % 3];
            // The twin carries the reversed edge with the negated wrap delta.
            const auto it = open_edges.find(edge_key(b, a, da - db));
            if (it != open_edges.end()) {
                const std::size_t h2 = it->second;
                open_edges.erase(it);
                halfedges[h] = h2;
                halfedges[h2] = h;
                const std::size_t n2 = 3 * (h2 / 3) + (h2 + 1) % 3;
                const std::size_t n1 = 3 * (h / 3) + (h + 1) % 3;
                halfedge_shifts[h] = triangle_shifts[h] - triangle_shifts[n2];
                halfedge_shifts[h2] = triangle_shifts[h2] - triangle_shifts[n1];
            } else {
                open_edges.emplace(edge_key(a, b, db - da), h);
            }
        }
    }
    // Halfedges left without a partner are the open top/bottom boundary.
}

} //namespace delaunator
