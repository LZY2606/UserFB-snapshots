#include "tess.hpp"

#include <cstdio>
#include <cstring>

namespace tess {

namespace {
const char kMagic[8] = {'P', 'L', 'Y', 'B', '1', 0, 0, 0};

void setError(std::string* error, const std::string& msg) {
    if (error) *error = msg;
}
} // namespace

void FeatureSet::clear() {
    coords.clear();
    ringStart.clear();
    featureStart.clear();
}

void FeatureSet::beginFeature() {
    if (featureStart.empty()) featureStart.push_back(0);
    if (ringStart.empty()) ringStart.push_back(0);
    featureStart.push_back(featureStart.back());
}

void FeatureSet::beginRing() {
    ringStart.push_back(ringStart.back());
    featureStart.back()++;
}

void FeatureSet::addPoint(double x, double y) {
    coords.push_back(x);
    coords.push_back(y);
    ringStart.back()++;
}

void FeatureSet::finish() {
    if (featureStart.empty()) featureStart.push_back(0);
    if (ringStart.empty()) ringStart.push_back(0);
}

bool loadFeatureSet(const std::string& path, FeatureSet& out, std::string* error) {
    out.clear();
    std::FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) {
        setError(error, "cannot open " + path);
        return false;
    }
    bool ok = false;
    char magic[8];
    uint32_t features = 0;
    if (std::fread(magic, 1, 8, f) != 8 || std::memcmp(magic, kMagic, 8) != 0) {
        setError(error, "bad magic in " + path);
    } else if (std::fread(&features, 4, 1, f) != 1) {
        setError(error, "truncated header in " + path);
    } else {
        ok = true;
        for (uint32_t fi = 0; ok && fi < features; fi++) {
            uint32_t rings = 0;
            if (std::fread(&rings, 4, 1, f) != 1) {
                ok = false;
                break;
            }
            out.beginFeature();
            for (uint32_t r = 0; ok && r < rings; r++) {
                uint32_t n = 0;
                if (std::fread(&n, 4, 1, f) != 1) {
                    ok = false;
                    break;
                }
                out.beginRing();
                std::vector<double> buf(static_cast<std::size_t>(n) * 2);
                if (n && std::fread(buf.data(), sizeof(double), buf.size(), f) != buf.size()) {
                    ok = false;
                    break;
                }
                for (uint32_t i = 0; i < n; i++) out.addPoint(buf[2 * i], buf[2 * i + 1]);
            }
        }
        if (!ok) setError(error, "truncated feature data in " + path);
        out.finish();
    }
    std::fclose(f);
    return ok;
}

bool saveFeatureSet(const std::string& path, const FeatureSet& in, std::string* error) {
    std::FILE* f = std::fopen(path.c_str(), "wb");
    if (!f) {
        setError(error, "cannot create " + path);
        return false;
    }
    const uint32_t features = static_cast<uint32_t>(in.featureCount());
    std::fwrite(kMagic, 1, 8, f);
    std::fwrite(&features, 4, 1, f);
    for (uint32_t fi = 0; fi < features; fi++) {
        const uint32_t r0 = in.featureStart[fi], r1 = in.featureStart[fi + 1];
        const uint32_t rings = r1 - r0;
        std::fwrite(&rings, 4, 1, f);
        for (uint32_t r = r0; r < r1; r++) {
            const uint32_t p0 = in.ringStart[r], p1 = in.ringStart[r + 1];
            const uint32_t n = p1 - p0;
            std::fwrite(&n, 4, 1, f);
            if (n) std::fwrite(in.coords.data() + 2 * static_cast<std::size_t>(p0), sizeof(double), 2 * n, f);
        }
    }
    const bool ok = std::fclose(f) == 0;
    if (!ok) setError(error, "write failed for " + path);
    return ok;
}

} // namespace tess
