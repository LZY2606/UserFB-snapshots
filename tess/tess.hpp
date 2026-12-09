#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace tess {

// Polygon features as they come off disk: all coordinates of a layer packed in one array.
// Rings follow the GeoJSON convention (first ring is the shell, the rest are holes) and are
// usually closed, i.e. the last point repeats the first one.
struct FeatureSet {
    std::vector<double> coords;          // x0, y0, x1, y1, ...
    std::vector<uint32_t> ringStart;     // first point of ring r; ringStart.back() == point count
    std::vector<uint32_t> featureStart;  // first ring of feature f; featureStart.back() == ring count

    std::size_t featureCount() const { return featureStart.empty() ? 0 : featureStart.size() - 1; }
    std::size_t ringCount() const { return ringStart.empty() ? 0 : ringStart.size() - 1; }
    std::size_t pointCount() const { return coords.size() / 2; }

    void clear();
    void beginFeature();
    void beginRing();
    void addPoint(double x, double y);
    void finish();
};

bool loadFeatureSet(const std::string& path, FeatureSet& out, std::string* error = nullptr);
bool saveFeatureSet(const std::string& path, const FeatureSet& in, std::string* error = nullptr);

// Triangle mesh for a whole layer. Vertices of feature f are appended in ring order with the
// closing duplicate dropped; indices are absolute into `vertices`.
struct Mesh {
    std::vector<double> vertices;            // x, y pairs
    std::vector<uint32_t> indices;           // 3 per triangle
    std::vector<uint32_t> featureFirstIndex; // first index of feature f; back() == indices.size()

    void clear();
    std::size_t triangleCount() const { return indices.size() / 3; }
};

class Tessellator {
public:
    Tessellator();
    ~Tessellator();

    // Triangulates every feature of `in` into `out` (previous contents of `out` are discarded).
    void run(const FeatureSet& in, Mesh& out);

private:
    // Reusable tessellation state (earcut instance plus scratch ring storage); kept behind a
    // pointer so the heavy header stays out of this public header and buffers survive passes.
    struct Core;
    std::unique_ptr<Core> core_;
};

} // namespace tess
