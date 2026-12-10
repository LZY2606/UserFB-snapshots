#include "tess.hpp"

#include <mapbox/earcut.hpp>

namespace tess {

namespace {

using Point = std::array<double, 2>;

// Zero-copy ring/polygon views over one flat point buffer, matching the container interface
// earcut instantiates against. The points are exactly the ones the old vector-of-vectors
// extraction produced, in the same order, so triangulation results are identical.
struct RingSpan {
    using value_type = Point;
    const Point* pts;
    std::size_t n;
    std::size_t size() const { return n; }
    const Point& operator[](std::size_t i) const { return pts[i]; }
};

struct PolySpan {
    const RingSpan* rings;
    std::size_t n;
    bool empty() const { return n == 0; }
    std::size_t size() const { return n; }
    const RingSpan& operator[](std::size_t i) const { return rings[i]; }
};

} // namespace

// Per-Tessellator scratch, reused across features and across run() calls: the earcut object's
// node pool and index buffers plus the extraction buffers. In steady state a run allocates
// nothing on the heap.
struct Tessellator::Scratch {
    mapbox::detail::Earcut<uint32_t> earcut;
    std::vector<Point> points;   // extracted points of the current feature, packed flat
    std::vector<RingSpan> rings; // spans into `points` for the current feature
};

void Mesh::clear() {
    vertices.clear();
    indices.clear();
    featureFirstIndex.clear();
}

void Tessellator::run(const FeatureSet& in, Mesh& out) {
    out.clear();
    if (!scratch_) scratch_ = std::make_shared<Scratch>();
    Scratch& s = *scratch_;

    const std::size_t features = in.featureCount();
    for (std::size_t f = 0; f < features; f++) {
        out.featureFirstIndex.push_back(static_cast<uint32_t>(out.indices.size()));

        // Copy feature f out of the packed layer. Closing duplicates are dropped and rings that
        // end up with fewer than three points are skipped; a feature without a usable shell is
        // empty. `points` is reserved up front so the ring spans stay valid while filling.
        const uint32_t r0 = in.featureStart[f], r1 = in.featureStart[f + 1];
        s.points.clear();
        s.points.reserve(in.ringStart[r1] - in.ringStart[r0]);
        s.rings.clear();
        for (uint32_t r = r0; r < r1; r++) {
            uint32_t p0 = in.ringStart[r], p1 = in.ringStart[r + 1];
            if (p1 - p0 >= 2) {
                const double* first = &in.coords[2 * static_cast<std::size_t>(p0)];
                const double* last = &in.coords[2 * static_cast<std::size_t>(p1 - 1)];
                if (first[0] == last[0] && first[1] == last[1]) p1--;
            }
            if (p1 - p0 < 3) {
                if (r == r0) {
                    s.rings.clear();
                    break;
                }
                continue;
            }
            const std::size_t off = s.points.size();
            for (uint32_t p = p0; p < p1; p++) {
                s.points.push_back({in.coords[2 * static_cast<std::size_t>(p)],
                                    in.coords[2 * static_cast<std::size_t>(p) + 1]});
            }
            s.rings.push_back({s.points.data() + off, s.points.size() - off});
        }
        if (s.rings.empty()) continue;

        const uint32_t base = static_cast<uint32_t>(out.vertices.size() / 2);
        for (const Point& p : s.points) {
            out.vertices.push_back(p[0]);
            out.vertices.push_back(p[1]);
        }

        const PolySpan poly{s.rings.data(), s.rings.size()};
        s.earcut(poly);
        for (uint32_t i : s.earcut.indices) out.indices.push_back(base + i);
    }
    out.featureFirstIndex.push_back(static_cast<uint32_t>(out.indices.size()));
}

} // namespace tess
