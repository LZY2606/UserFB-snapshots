#include "tess.hpp"

#include <mapbox/earcut.hpp>

namespace tess {

namespace {

using Point = std::array<double, 2>;
using Ring = std::vector<Point>;
using Polygon = std::vector<Ring>;

// Copy feature f out of the packed layer. Closing duplicates are dropped and rings that end up
// with fewer than three points are skipped; a feature without a usable shell is empty.
Polygon extractPolygon(const FeatureSet& in, std::size_t f) {
    Polygon poly;
    const uint32_t r0 = in.featureStart[f], r1 = in.featureStart[f + 1];
    for (uint32_t r = r0; r < r1; r++) {
        uint32_t p0 = in.ringStart[r], p1 = in.ringStart[r + 1];
        if (p1 - p0 >= 2) {
            const double* first = &in.coords[2 * static_cast<std::size_t>(p0)];
            const double* last = &in.coords[2 * static_cast<std::size_t>(p1 - 1)];
            if (first[0] == last[0] && first[1] == last[1]) p1--;
        }
        if (p1 - p0 < 3) {
            if (r == r0) return Polygon();
            continue;
        }
        Ring ring;
        for (uint32_t p = p0; p < p1; p++) {
            ring.push_back({in.coords[2 * static_cast<std::size_t>(p)], in.coords[2 * static_cast<std::size_t>(p) + 1]});
        }
        poly.push_back(ring);
    }
    return poly;
}

} // namespace

void Mesh::clear() {
    vertices.clear();
    indices.clear();
    featureFirstIndex.clear();
}

void Tessellator::run(const FeatureSet& in, Mesh& out) {
    out.clear();
    const std::size_t features = in.featureCount();
    for (std::size_t f = 0; f < features; f++) {
        out.featureFirstIndex.push_back(static_cast<uint32_t>(out.indices.size()));

        Polygon poly = extractPolygon(in, f);
        if (poly.empty()) continue;

        const uint32_t base = static_cast<uint32_t>(out.vertices.size() / 2);
        for (const Ring& ring : poly) {
            for (const Point& p : ring) {
                out.vertices.push_back(p[0]);
                out.vertices.push_back(p[1]);
            }
        }

        std::vector<uint32_t> triangles = mapbox::earcut<uint32_t>(poly);
        for (uint32_t i : triangles) out.indices.push_back(base + i);
    }
    out.featureFirstIndex.push_back(static_cast<uint32_t>(out.indices.size()));
}

} // namespace tess
