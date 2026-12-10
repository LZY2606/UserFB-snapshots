// Per-batch neighbourhood statistics over feature vectors.
//
// Each frame is a dense row-major block of `n` points with `dim` float
// coordinates. For every point we report how many other points of the same
// frame fall strictly inside `radius`, the summed distance to the
// `max_nbrs` closest of those, and the mean distance to its `k` nearest
// neighbours. Downstream (dedup / density weighting) only consumes these
// three numbers per point.
#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

namespace nbrgraph
{
struct Params
{
    float    radius    = 0.3f;
    uint32_t max_nbrs  = 16;
    uint32_t k         = 8;
    size_t   leaf_size = 10;
};

struct PointStats
{
    uint32_t in_radius = 0;  //!< other points with distance < radius
    double   near_sum  = 0;  //!< sum of distances to the max_nbrs closest of them
    double   knn_mean  = 0;  //!< mean distance to the k nearest other points
};

struct FrameView
{
    const float* data = nullptr;
    size_t       n    = 0;
    size_t       dim  = 0;
};

class GraphBuilder
{
   public:
    explicit GraphBuilder(const Params& p);
    ~GraphBuilder();

    GraphBuilder(const GraphBuilder&)            = delete;
    GraphBuilder& operator=(const GraphBuilder&) = delete;

    /** Computes the stats of every point of \a f; \a out is resized to f.n. */
    void process(const FrameView& f, std::vector<PointStats>& out);

    const Params& params() const { return p_; }

   private:
    Params p_;
};

}  // namespace nbrgraph
