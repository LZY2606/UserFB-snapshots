#include "nbr_graph.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>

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

/**
 * Combined result set for the single radius traversal.
 *
 * It reproduces, from one tree walk per query, the information the original
 * code obtained from a sorted radiusSearch *and* (when the radius ball already
 * contains the k nearest other points) the kNN mean:
 *   - `in_radius` counts every point other than the query index whose squared
 *     distance is strictly less than the squared radius (the boundary is
 *     exclusive, as in nanoflann::RadiusResultSet);
 *   - the reusable `best` buffer keeps the `cap` smallest squared distances
 *     among those non-self hits in ascending order, where
 *     cap = max(max_nbrs, knn_terms). The first `max_nbrs` entries give
 *     near_sum; the first `knn_terms` entries give the fused knn mean.
 *
 * `worstDist()` stays the constant radius cap so the traversal never prunes a
 * candidate that could contribute to the total count.
 */
class RadiusStatsCallback
{
   public:
    using DistanceType = float;
    using IndexType    = uint32_t;

    RadiusStatsCallback(const float radius2, const size_t self_index,
                        const uint32_t max_nbrs, const size_t knn_terms,
                        uint32_t& in_radius, double& near_sum, std::vector<float>& best)
        : radius2_(radius2),
          self_index_(self_index),
          max_nbrs_(max_nbrs),
          knn_terms_(knn_terms),
          cap_(std::max<size_t>(max_nbrs, knn_terms)),
          in_radius_(in_radius),
          near_sum_(near_sum),
          best_(best)
    {
        best_.clear();
    }

    // Called by the KD-tree traversal for each candidate passing its own
    // `dist < worstDist()` gate. The explicit test keeps the exclusive
    // boundary semantics identical to RadiusResultSet::addPoint.
    bool addPoint(const float dist, const uint32_t index)
    {
        if (dist < radius2_ && static_cast<size_t>(index) != self_index_)
        {
            ++in_radius_;
            insertBest(dist);
        }
        return true;  // keep traversing: the radius count is unbounded
    }

    NANOFLANN_NODISCARD float worstDist() const noexcept { return radius2_; }
    NANOFLANN_NODISCARD bool  full() const noexcept { return true; }
    NANOFLANN_NODISCARD size_t size() const noexcept { return in_radius_; }
    void                       sort() noexcept {}  // best_ is maintained sorted

    /** Adds sqrt of the first max_nbrs kept distances to near_sum. */
    void finishNearSum()
    {
        const size_t take = std::min<size_t>(max_nbrs_, best_.size());
        double       acc  = 0.0;
        for (size_t j = 0; j < take; ++j) acc += std::sqrt(static_cast<double>(best_[j]));
        near_sum_ += acc;
    }

    /**
     * True when the radius walk captured all `knn_terms` distances that the
     * original unbounded kNN query would average (the `knn_terms` smallest
     * non-self points are all strictly inside the radius).
     */
    NANOFLANN_NODISCARD bool knnAvailableFromRadius() const noexcept
    {
        return knn_terms_ == 0 || static_cast<size_t>(in_radius_) >= knn_terms_;
    }

    /** Mean of the first knn_terms kept (ascending) distances. */
    NANOFLANN_NODISCARD double fusedKnnMean() const
    {
        if (knn_terms_ == 0) return 0.0;
        double acc = 0.0;
        for (size_t j = 0; j < knn_terms_; ++j) acc += std::sqrt(static_cast<double>(best_[j]));
        return acc / static_cast<double>(knn_terms_);
    }

   private:
    // Keeps the at-most-cap smallest distances in best_ ascending. The buffer
    // is reused across points (cleared per query), so after its first growth
    // it never allocates again.
    void insertBest(const float d)
    {
        if (cap_ == 0) return;

        if (best_.size() < cap_)
        {
            const auto it = std::lower_bound(best_.begin(), best_.end(), d);
            best_.insert(it, d);
            return;
        }
        if (d >= best_.back()) return;  // outside the cap smallest

        const auto it = std::lower_bound(best_.begin(), best_.end(), d);
        best_.insert(it, d);
        best_.pop_back();
    }

    float               radius2_;
    size_t              self_index_;
    uint32_t            max_nbrs_;
    size_t              knn_terms_;
    size_t              cap_;
    uint32_t&           in_radius_;
    double&             near_sum_;
    std::vector<float>& best_;
};

/**
 * Runs one frame with a compile-time fixed dimension when possible. A fixed
 * DIM makes nanoflann's per-query distance vector and bounding boxes
 * stack-resident std::array (no per-query heap allocation) and lets the
 * compiler unroll the coordinate loop; DIM == -1 keeps the original
 * runtime-dimension path for arbitrary dimensionalities.
 */
template <int DIM>
void processFrame(const FrameView& f, const Params& p, std::vector<PointStats>& out,
                  std::vector<uint32_t>& knn_idx, std::vector<float>& knn_dist,
                  std::vector<float>& near_best)
{
    FrameAdaptor adaptor{f};
    using Tree = nanoflann::KDTreeSingleIndexAdaptor<Metric, FrameAdaptor, DIM, uint32_t>;
    Tree tree(static_cast<int>(f.dim), adaptor,
              nanoflann::KDTreeSingleIndexAdaptorParams(p.leaf_size));

    // Identical expressions to the original implementation: r2 is computed in
    // float, and kq keeps the original (uint32 wrap-safe) k+1 semantics.
    const float  r2 = p.radius * p.radius;
    const size_t kq = std::min<size_t>(p.k + 1, f.n);
    // Number of distances averaged by the original kNN loop (slots 1..got-1).
    const size_t knn_terms = std::min<size_t>(p.k, f.n - 1);

    if (knn_idx.size() < kq) knn_idx.resize(kq);
    if (knn_dist.size() < kq) knn_dist.resize(kq);

    nanoflann::SearchParameters sp;
    sp.sorted = false;  // the callback keeps the order it needs

    const float* const data = f.data;
    for (size_t i = 0; i < f.n; ++i)
    {
        const float* const query = data + i * f.dim;
        PointStats&              s = out[i];

        // One radius traversal produces the count, the near sum and, for the
        // dense common case, the kNN mean as well.
        RadiusStatsCallback cb(r2, i, p.max_nbrs, knn_terms, s.in_radius, s.near_sum,
                               near_best);
        (void)tree.radiusSearchCustomCallback(query, cb, sp);
        cb.finishNearSum();

        if (cb.knnAvailableFromRadius())
        {
            // The radius walk already saw the k nearest other points, so the
            // second tree query is redundant for this point.
            s.knn_mean = cb.fusedKnnMean();
            continue;
        }

        // Sparse point: the radius ball does not contain k neighbours, so run
        // the original unbounded kNN query with reusable output arrays. The
        // closest hit is the point itself (or an exact duplicate) at distance
        // 0 and is excluded from the mean exactly as in the original code.
        const size_t got = tree.knnSearch(query, kq, knn_idx.data(), knn_dist.data());
        double       acc = 0.0;
        for (size_t j = 1; j < got; ++j) acc += std::sqrt(static_cast<double>(knn_dist[j]));
        s.knn_mean = got > 1 ? acc / static_cast<double>(got - 1) : 0.0;
    }
}

}  // namespace

GraphBuilder::GraphBuilder(const Params& p) : p_(p) {}
GraphBuilder::~GraphBuilder() = default;

void GraphBuilder::process(const FrameView& f, std::vector<PointStats>& out)
{
    out.assign(f.n, PointStats());
    if (f.n == 0) return;

    // The production batch is 6..8 dimensional; instantiate fixed-dimension
    // trees for the whole small range and fall back to the runtime-dimension
    // tree for anything else, preserving full generality.
    switch (f.dim)
    {
        case 1:
            processFrame<1>(f, p_, out, knn_idx_, knn_dist_, near_best_);
            break;
        case 2:
            processFrame<2>(f, p_, out, knn_idx_, knn_dist_, near_best_);
            break;
        case 3:
            processFrame<3>(f, p_, out, knn_idx_, knn_dist_, near_best_);
            break;
        case 4:
            processFrame<4>(f, p_, out, knn_idx_, knn_dist_, near_best_);
            break;
        case 5:
            processFrame<5>(f, p_, out, knn_idx_, knn_dist_, near_best_);
            break;
        case 6:
            processFrame<6>(f, p_, out, knn_idx_, knn_dist_, near_best_);
            break;
        case 7:
            processFrame<7>(f, p_, out, knn_idx_, knn_dist_, near_best_);
            break;
        case 8:
            processFrame<8>(f, p_, out, knn_idx_, knn_dist_, near_best_);
            break;
        default:
            processFrame<-1>(f, p_, out, knn_idx_, knn_dist_, near_best_);
            break;
    }
}

}  // namespace nbrgraph
