#include "nbr_graph.hpp"

#include <cmath>
#include <nanoflann.hpp>

namespace nbrgraph
{
namespace
{
struct FrameAdaptor
{
    FrameView f;

    size_t kdtree_get_point_count() const { return f.n; }
    float  kdtree_get_pt(const size_t idx, const size_t d) const { return f.data[idx * f.dim + d]; }
    template <class BBOX>
    bool kdtree_get_bbox(BBOX&) const
    {
        return false;
    }
};

using Metric = nanoflann::L2_Simple_Adaptor<float, FrameAdaptor, float, uint32_t>;
using Tree   = nanoflann::KDTreeSingleIndexAdaptor<Metric, FrameAdaptor, -1, uint32_t>;
using Match  = nanoflann::ResultItem<uint32_t, float>;

}  // namespace

GraphBuilder::GraphBuilder(const Params& p) : p_(p) {}
GraphBuilder::~GraphBuilder() = default;

void GraphBuilder::process(const FrameView& f, std::vector<PointStats>& out)
{
    out.assign(f.n, PointStats());
    if (f.n == 0) return;

    FrameAdaptor adaptor{f};
    Tree         tree(
        static_cast<int>(f.dim), adaptor,
        nanoflann::KDTreeSingleIndexAdaptorParams(p_.leaf_size));

    const float  r2 = p_.radius * p_.radius;
    const size_t kq = std::min<size_t>(p_.k + 1, f.n);

    nanoflann::SearchParameters sp;
    sp.sorted = true;

    for (size_t i = 0; i < f.n; ++i)
    {
        const std::vector<float> query(f.data + i * f.dim, f.data + (i + 1) * f.dim);
        PointStats&              s = out[i];

        // Radius neighbourhood, closest first.
        std::vector<Match> matches;
        (void)tree.radiusSearch(query.data(), r2, matches, sp);
        uint32_t taken = 0;
        for (const Match& m : matches)
        {
            if (m.first == i) continue;
            ++s.in_radius;
            if (taken < p_.max_nbrs)
            {
                s.near_sum += std::sqrt(static_cast<double>(m.second));
                ++taken;
            }
        }

        // k nearest; the closest hit is the point itself (or an exact
        // duplicate of it), at distance 0.
        std::vector<uint32_t> idx(kq);
        std::vector<float>    dist(kq);
        const size_t          got = tree.knnSearch(query.data(), kq, idx.data(), dist.data());
        double                acc = 0;
        for (size_t j = 1; j < got; ++j) acc += std::sqrt(static_cast<double>(dist[j]));
        s.knn_mean = got > 1 ? acc / static_cast<double>(got - 1) : 0.0;
    }
}

}  // namespace nbrgraph
