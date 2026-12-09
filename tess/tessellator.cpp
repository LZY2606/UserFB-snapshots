#include "tess.hpp"

#include <mapbox/earcut.hpp>

#include <cstdint>
#include <vector>

namespace tess {

namespace {

using Point = std::array<double, 2>;
using Ring = std::vector<Point>;

// Read-only polygon shape fed to mapbox::earcut. operator[] yields the very same
// std::vector<std::array<double,2>> ring type that the old extractPolygon produced, so the
// earcut template body and every geometric decision are unchanged; the rings themselves live
// in the Tessellator's reusable storage instead of being freshly allocated per feature.
struct PolygonView {
    const std::vector<Ring>* rings;
    std::size_t count;

    std::size_t size() const { return count; }
    bool empty() const { return count == 0; }
    const Ring& operator[](std::size_t i) const { return (*rings)[i]; }
};

// Half-open point range of a raw ring after dropping a repeated closing first point.
// Mirrors extractPolygon exactly: the duplicate test only runs for rings with >= 2 raw points
// and compares the first raw point with the last raw point.
uint32_t adjustedEnd(const FeatureSet& in, uint32_t p0, uint32_t p1) {
    uint32_t end = p1;
    if (p1 - p0 >= 2) {
        const double* first = &in.coords[2 * static_cast<std::size_t>(p0)];
        const double* last = &in.coords[2 * static_cast<std::size_t>(p1 - 1)];
        if (first[0] == last[0] && first[1] == last[1]) end = p1 - 1;
    }
    return end;
}

} // namespace

// All long-lived tessellation state. The Earcut keeps its node pool, hole queue, z-order sort
// buffer and block index across runs; ringStore keeps the per-ring point buffers (slot i is
// reused for the i-th surviving ring of each feature), so repeated passes over the same layer
// perform no heap allocation after warm-up.
struct Tessellator::Core {
    mapbox::detail::Earcut<uint32_t> earcut;
    std::vector<Ring> ringStore;
};

Tessellator::Tessellator() : core_(std::make_unique<Core>()) {}
Tessellator::~Tessellator() = default;

void Mesh::clear() {
    vertices.clear();
    indices.clear();
    featureFirstIndex.clear();
}

void Tessellator::run(const FeatureSet& in, Mesh& out) {
    out.clear();
    Core& core = *core_;
    const std::size_t features = in.featureCount();
    for (std::size_t f = 0; f < features; f++) {
        out.featureFirstIndex.push_back(static_cast<uint32_t>(out.indices.size()));

        const uint32_t r0 = in.featureStart[f];
        const uint32_t r1 = in.featureStart[f + 1];

        // Build the feature's rings in the same order and with the same filtering as the old
        // extractPolygon. A shell (the feature's first ring) that ends up with fewer than three
        // points makes the whole feature empty; degenerate later rings (holes) are skipped.
        std::size_t ringCount = 0;
        bool shellUsable = false;
        for (uint32_t r = r0; r < r1; r++) {
            const uint32_t p0 = in.ringStart[r];
            const uint32_t p1 = in.ringStart[r + 1];
            const uint32_t end = adjustedEnd(in, p0, p1);
            if (end - p0 < 3) {
                if (r == r0) break;
                continue;
            }

            if (ringCount >= core.ringStore.size()) core.ringStore.emplace_back();
            Ring& ring = core.ringStore[ringCount];
            ring.clear();
            ring.reserve(static_cast<std::size_t>(end - p0));
            for (uint32_t p = p0; p < end; p++) {
                ring.push_back({in.coords[2 * static_cast<std::size_t>(p)],
                                in.coords[2 * static_cast<std::size_t>(p) + 1]});
            }
            ++ringCount;
            if (r == r0) shellUsable = true;
        }

        if (!shellUsable || ringCount == 0) continue;

        const uint32_t base = static_cast<uint32_t>(out.vertices.size() / 2);
        for (std::size_t i = 0; i < ringCount; i++) {
            for (const Point& p : core.ringStore[i]) {
                out.vertices.push_back(p[0]);
                out.vertices.push_back(p[1]);
            }
        }

        PolygonView view{&core.ringStore, ringCount};
        core.earcut(view);
        for (uint32_t i : core.earcut.indices) out.indices.push_back(base + i);
    }
    out.featureFirstIndex.push_back(static_cast<uint32_t>(out.indices.size()));
}

} // namespace tess
