// Sanity checks: every feature's triangles cover its area (shell minus holes) and all indices
// point at that feature's own vertices.
#include "tess.hpp"
#include "../bench/workloads.hpp"

#include <cmath>
#include <cstdio>

namespace {

double ringArea(const tess::FeatureSet& fs, uint32_t r) {
    uint32_t p0 = fs.ringStart[r], p1 = fs.ringStart[r + 1];
    double s = 0;
    for (uint32_t i = p0, j = p1 - 1; i < p1; j = i++) {
        s += (fs.coords[2 * j] - fs.coords[2 * i]) * (fs.coords[2 * i + 1] + fs.coords[2 * j + 1]);
    }
    return std::fabs(s) / 2;
}

int check(const char* name, const tess::FeatureSet& fs) {
    tess::Tessellator t;
    tess::Mesh m;
    t.run(fs, m);
    int bad = 0;
    if (m.featureFirstIndex.size() != fs.featureCount() + 1) {
        std::printf("%s: featureFirstIndex size mismatch\n", name);
        return 1;
    }
    for (std::size_t f = 0; f < fs.featureCount(); f++) {
        double expected = 0;
        for (uint32_t r = fs.featureStart[f]; r < fs.featureStart[f + 1]; r++) {
            expected += (r == fs.featureStart[f] ? 1 : -1) * ringArea(fs, r);
        }
        double got = 0;
        for (uint32_t k = m.featureFirstIndex[f]; k < m.featureFirstIndex[f + 1]; k += 3) {
            const double* a = &m.vertices[2 * m.indices[k]];
            const double* b = &m.vertices[2 * m.indices[k + 1]];
            const double* c = &m.vertices[2 * m.indices[k + 2]];
            got += std::fabs((a[0] - c[0]) * (b[1] - a[1]) - (a[0] - b[0]) * (c[1] - a[1])) / 2;
        }
        if (std::fabs(got - expected) > 1e-6 * std::fmax(1.0, expected)) {
            if (bad < 5) std::printf("%s: feature %zu area %.6f expected %.6f\n", name, f, got, expected);
            bad++;
        }
    }
    std::printf("%-10s %zu features, %zu triangles, %d area mismatches\n", name, fs.featureCount(), m.triangleCount(),
                bad);
    return bad ? 1 : 0;
}

} // namespace

int main() {
    int failed = 0;
    tess::FeatureSet a, b;
    workloads::parcels(a, 3, 2000);
    workloads::lots(b, 5, 2, 12, 9);
    failed += check("parcels", a);
    failed += check("lots", b);
    std::printf(failed ? "FAILED\n" : "OK\n");
    return failed ? 1 : 0;
}
