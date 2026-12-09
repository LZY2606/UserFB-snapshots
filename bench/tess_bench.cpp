// Tessellation cost for the two layer types we ship. Usage:
//   tess_bench                 run the built-in parcel and lot layers
//   tess_bench FILE.plyb ...   run saved layers instead
//   tess_bench --save DIR      write the built-in layers to DIR as .plyb
#include "alloc_counter.hpp"
#include "tess.hpp"
#include "workloads.hpp"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <string>
#include <vector>

namespace {

double cpuSeconds() {
    timespec ts;
    clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &ts);
    return static_cast<double>(ts.tv_sec) + 1e-9 * static_cast<double>(ts.tv_nsec);
}

uint64_t checksum(const tess::Mesh& m) {
    uint64_t h = 1469598103934665603ull;
    auto mix = [&](const void* data, std::size_t len) {
        const unsigned char* b = static_cast<const unsigned char*>(data);
        for (std::size_t i = 0; i < len; i++) h = (h ^ b[i]) * 1099511628211ull;
    };
    mix(m.vertices.data(), m.vertices.size() * sizeof(double));
    mix(m.indices.data(), m.indices.size() * sizeof(uint32_t));
    mix(m.featureFirstIndex.data(), m.featureFirstIndex.size() * sizeof(uint32_t));
    return h;
}

void runLayer(const std::string& name, const tess::FeatureSet& fs) {
    tess::Tessellator t;
    tess::Mesh mesh;
    t.run(fs, mesh); // warm-up
    const int passes = 5;
    double best = 1e30;
    unsigned long long allocs = 0;
    for (int i = 0; i < passes; i++) {
        const unsigned long long a0 = alloc_counter::count().load();
        const double t0 = cpuSeconds();
        t.run(fs, mesh);
        best = std::min(best, cpuSeconds() - t0);
        allocs = alloc_counter::count().load() - a0;
    }
    std::printf("%-12s features %7zu  points %8zu  triangles %8zu  cpu %9.2f ms/pass  heap allocs %9llu/pass "
                "(%.2f per feature)  checksum %016llx\n",
                name.c_str(), fs.featureCount(), fs.pointCount(), mesh.triangleCount(), best * 1e3, allocs,
                fs.featureCount() ? static_cast<double>(allocs) / static_cast<double>(fs.featureCount()) : 0.0,
                static_cast<unsigned long long>(checksum(mesh)));
}

void builtin(std::vector<std::pair<std::string, tess::FeatureSet>>& layers) {
    layers.emplace_back("parcels", tess::FeatureSet());
    workloads::parcels(layers.back().second, 7, 40000);
    layers.emplace_back("lots", tess::FeatureSet());
    workloads::lots(layers.back().second, 11, 3, 48, 30);
}

} // namespace

int main(int argc, char** argv) {
    std::vector<std::pair<std::string, tess::FeatureSet>> layers;
    if (argc >= 3 && std::strcmp(argv[1], "--save") == 0) {
        builtin(layers);
        for (auto& l : layers) {
            const std::string path = std::string(argv[2]) + "/" + l.first + ".plyb";
            std::string err;
            if (!tess::saveFeatureSet(path, l.second, &err)) {
                std::fprintf(stderr, "%s\n", err.c_str());
                return 1;
            }
            std::printf("wrote %s\n", path.c_str());
        }
        return 0;
    }
    if (argc > 1) {
        for (int i = 1; i < argc; i++) {
            layers.emplace_back(argv[i], tess::FeatureSet());
            std::string err;
            if (!tess::loadFeatureSet(argv[i], layers.back().second, &err)) {
                std::fprintf(stderr, "%s\n", err.c_str());
                return 1;
            }
        }
    } else {
        builtin(layers);
    }
    for (auto& l : layers) runLayer(l.first, l.second);
    return 0;
}
