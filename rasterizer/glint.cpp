#include "glint.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <numeric>
#include <queue>
#include <stdexcept>
#include <vector>
#if defined(GLINT_DEBUG_SRUMS)
#include <cstdio>
#endif

namespace glint
{
namespace
{
constexpr std::size_t kLeafSize = 8;

bool finite(double v) { return std::isfinite(v); }
bool finite2(const std::array<double, 2>& v) { return finite(v[0]) && finite(v[1]); }
bool finite3(const std::array<double, 3>& v) { return finite(v[0]) && finite(v[1]) && finite(v[2]); }

struct Range
{
    double lo;
    double hi;
};

Range weight_range(const std::vector<Facet>& facets, const std::vector<std::size_t>& order,
                   std::size_t begin, std::size_t end)
{
    Range r{ std::numeric_limits<double>::max(), -std::numeric_limits<double>::max() };
    for(std::size_t i = begin; i < end; i++)
    {
        const double w = facets[order[i]].weight;
        r.lo = std::min(r.lo, w);
        r.hi = std::max(r.hi, w);
    }
    return r;
}
} // namespace

struct Distribution::Node
{
    std::size_t begin = 0;
    std::size_t end = 0;
    double weight_sum = 0.0;

    std::array<double, 2> uv_min{};
    std::array<double, 2> uv_max{};
    std::array<double, 2> slope_min{};
    std::array<double, 2> slope_max{};

    Range weight{ 0.0, 0.0 };

    bool leaf = false;
    std::size_t child[2] = { 0, 0 };
};

Distribution::Distribution(const std::vector<Facet>& facets)
    : m_facet_count(facets.size())
{
    m_facets.reserve(facets.size());
    for(const auto& f : facets)
    {
        if(!finite2(f.uv) || !finite2(f.slope))
            throw std::invalid_argument("glint: facet has a non-finite uv or slope");
        if(!finite(f.weight) || f.weight <= 0.0)
            throw std::invalid_argument("glint: facet weight must be finite and positive");
        m_facets.push_back(f);
    }

    if(m_facets.empty()) return;

    m_order.resize(m_facets.size());
    std::iota(m_order.begin(), m_order.end(), std::size_t(0));

    struct Job { std::size_t node; };
    std::vector<Job> jobs;
    m_nodes.emplace_back();
    m_nodes[0].begin = 0;
    m_nodes[0].end = m_facets.size();
    jobs.push_back(Job{ 0 });

    while(!jobs.empty())
    {
        const std::size_t index = jobs.back().node;
        jobs.pop_back();

        Node node;
        node.begin = m_nodes[index].begin;
        node.end = m_nodes[index].end;

        node.uv_min = {  std::numeric_limits<double>::max(),  std::numeric_limits<double>::max() };
        node.uv_max = { -std::numeric_limits<double>::max(), -std::numeric_limits<double>::max() };
        node.slope_min = {  std::numeric_limits<double>::max(),  std::numeric_limits<double>::max() };
        node.slope_max = { -std::numeric_limits<double>::max(), -std::numeric_limits<double>::max() };

        for(std::size_t i = node.begin; i < node.end; i++)
        {
            const Facet& f = m_facets[m_order[i]];
            for(int d = 0; d < 2; d++)
            {
                node.uv_min[d] = std::min(node.uv_min[d], f.uv[d]);
                node.uv_max[d] = std::max(node.uv_max[d], f.uv[d]);
                node.slope_min[d] = std::min(node.slope_min[d], f.slope[d]);
                node.slope_max[d] = std::max(node.slope_max[d], f.slope[d]);
            }
        }
        node.weight = weight_range(m_facets, m_order, node.begin, node.end);
        node.weight_sum = std::accumulate(m_order.begin() + node.begin,
                                          m_order.begin() + node.end, 0.0,
                                          [this](double acc, std::size_t i)
                                          { return acc + m_facets[i].weight; });

        const std::size_t count = node.end - node.begin;
        if(count <= kLeafSize)
        {
            node.leaf = true;
            m_nodes[index] = node;
            continue;
        }

        /* Split along the widest dimension of whichever box (UV or slope) is
         * larger; this keeps both spaces balanced through the hierarchy. */
        const double extent_uv = std::max(node.uv_max[0] - node.uv_min[0],
                                          node.uv_max[1] - node.uv_min[1]);
        const double extent_slope = std::max(node.slope_max[0] - node.slope_min[0],
                                             node.slope_max[1] - node.slope_min[1]);
        const bool split_uv = extent_uv >= extent_slope;
        const int dim = split_uv
                        ? ((node.uv_max[1] - node.uv_min[1] >= node.uv_max[0] - node.uv_min[0]) ? 1 : 0)
                        : ((node.slope_max[1] - node.slope_min[1] >= node.slope_max[0] - node.slope_min[0]) ? 1 : 0);

        const std::size_t mid = count / 2;
        std::nth_element(m_order.begin() + node.begin,
                         m_order.begin() + node.begin + mid,
                         m_order.begin() + node.end,
                         [this, split_uv, dim](std::size_t a, std::size_t b)
                         {
                             return split_uv ? m_facets[a].uv[dim] < m_facets[b].uv[dim]
                                             : m_facets[a].slope[dim] < m_facets[b].slope[dim];
                         });

        node.leaf = false;
        node.child[0] = m_nodes.size();
        node.child[1] = m_nodes.size() + 1;
        m_nodes[index] = node;

        Node left;
        left.begin = node.begin;
        left.end = node.begin + mid;
        m_nodes.push_back(left);

        Node right;
        right.begin = node.begin + mid;
        right.end = node.end;
        m_nodes.push_back(right);

        jobs.push_back(Job{ node.child[1] });
        jobs.push_back(Job{ node.child[0] });
    }
}

Distribution::~Distribution() = default;
Distribution::Distribution(const Distribution&) = default;
Distribution::Distribution(Distribution&&) noexcept = default;
Distribution& Distribution::operator=(const Distribution&) = default;
Distribution& Distribution::operator=(Distribution&&) noexcept = default;

Result Distribution::query(const std::array<double, 2>& uv,
                           const std::array<double, 3>& cov,
                           const std::array<double, 2>& slope,
                           double roughness,
                           double tolerance) const
{
    if(!finite2(uv) || !finite3(cov) || !finite2(slope))
        throw std::invalid_argument("glint: query argument is not finite");
    if(!finite(roughness) || roughness <= 0.0)
        throw std::invalid_argument("glint: roughness must be finite and positive");
    if(!finite(tolerance) || tolerance <= 0.0)
        throw std::invalid_argument("glint: tolerance must be finite and positive");
    if(!(cov[0] > 0.0) || static_cast<long double>(cov[0]) * cov[2]
       - static_cast<long double>(cov[1]) * cov[1] <= 0.0)
        throw std::invalid_argument("glint: covariance is not positive definite");

    Result result{ 0.0, 0.0, 0, 0 };
    if(m_facets.empty()) return result;

    const long double det = static_cast<long double>(cov[0]) * cov[2]
                          - static_cast<long double>(cov[1]) * cov[1];
    const long double ia = static_cast<long double>(cov[2]) / det;
    const long double ib = -static_cast<long double>(cov[1]) / det;
    const long double ic = static_cast<long double>(cov[0]) / det;

    const long double r = static_cast<long double>(roughness);
    const long double r2 = r * r;
    if(!std::isfinite(r2) || r2 <= 0.0L)
        return result; /* the slope kernel vanishes: density is exactly zero */
    const long double inv_two_r2 = 1.0L / (2.0L * r2);
    const long double norm = 1.0L / (2.0L * 3.1415926535897932384626433832795L * r2);
    if(!std::isfinite(norm)) return result;

    auto q_uv_pt = [&](double x, double y) -> long double
    {
        const long double dx = (long double)x - uv[0];
        const long double dy = (long double)y - uv[1];
        return ia * dx * dx + 2.0L * ib * dx * dy + ic * dy * dy;
    };
    auto q_slope_pt = [&](double x, double y) -> long double
    {
        const long double dx = (long double)x - slope[0];
        const long double dy = (long double)y - slope[1];
        return (dx * dx + dy * dy) * inv_two_r2;
    };
    auto q_uv = [&](const std::array<double, 2>& p)
    { return q_uv_pt(p[0], p[1]); };
    auto q_slope = [&](const std::array<double, 2>& s)
    { return q_slope_pt(s[0], s[1]); };

    /* Upper bounds on the two positive sums over a node box, in natural-log
     * space. The UV kernel exp(-0.5 d^T C^-1 d) is convex in the box, so its
     * maximum requires the exact minimum of the quadratic and the slope
     * kernel's maximum requires the exact minimum of its quadratic. */
    struct Bounds
    {
        long double den_hi;
        long double num_hi;
    };

    auto node_bounds = [&](const Node& n)
    {
        const double x0 = n.uv_min[0], x1 = n.uv_max[0];
        const double y0 = n.uv_min[1], y1 = n.uv_max[1];
        /* Exact minimum of the convex UV quadratic over the box. If the query
         * lies inside, it is zero; otherwise the minimiser is on a boundary
         * edge, and the one-dimensional minimiser along each edge is the
         * clamped stationary point. For a strongly anisotropic C^-1 this
         * point is generally not a corner, so corners alone would under-
         * estimate the maximum kernel and break the bound. */
        long double qmin = std::numeric_limits<long double>::infinity();
        {
            /* edges of constant y: minimise over x */
            for(int side = 0; side < 2; side++)
            {
                const long double y = side == 0 ? y0 : y1;
                const long double xstar = uv[0] - (long double)(ib / ia) * (y - uv[1]);
                const long double xc = std::max((long double)x0, std::min((long double)x1, xstar));
                qmin = std::min(qmin, q_uv_pt((double)xc, (double)y));
            }
            /* edges of constant x: minimise over y */
            for(int side = 0; side < 2; side++)
            {
                const long double x = side == 0 ? x0 : x1;
                const long double ystar = uv[1] - (long double)(ib / ic) * (x - uv[0]);
                const long double yc = std::max((long double)y0, std::min((long double)y1, ystar));
                qmin = std::min(qmin, q_uv_pt((double)x, (double)yc));
            }
            /* if the query lies inside the box the minimum is attained there */
            if(uv[0] >= x0 && uv[0] <= x1 && uv[1] >= y0 && uv[1] <= y1)
                qmin = 0.0L;
        }

        const double s0 = n.slope_min[0], s1 = n.slope_max[0];
        const double t0 = n.slope_min[1], t1 = n.slope_max[1];
        const double sc[4][2] = { { s0, t0 }, { s1, t0 }, { s1, t1 }, { s0, t1 } };
        long double smin = std::numeric_limits<long double>::infinity();
        for(const auto& c : sc)
            smin = std::min(smin, q_slope_pt(c[0], c[1]));
        const double nsx = std::min(std::max((double)slope[0], s0), s1);
        const double nsy = std::min(std::max((double)slope[1], t0), t1);
        smin = std::min(smin, q_slope_pt(nsx, nsy));

        const long double logW = std::log(static_cast<long double>(n.weight_sum));
        Bounds b;
        b.den_hi = logW - 0.5L * qmin;
        b.num_hi = b.den_hi - smin;
        return b;
    };

    /* ---- absolute log-sum-exp accounting ---------------------------------
     * Exact leaf terms are accumulated as (max_log, scaled_sum) so that a
     * common factor far below the double exponent never collapses the sums;
     * the ratio of numerator and denominator is recovered from the two logs
     * at the end. Open node bounds are handled with the same absolute logs. */
    struct LogSum
    {
        long double max_log = -std::numeric_limits<long double>::infinity();
        long double sum = 0.0L; /* sum of exp(l_i - max_log), >= 1 once seeded */

        void add(long double l)
        {
            if(!std::isfinite(max_log))
            {
                max_log = l;
                sum = 1.0L;
                return;
            }
            if(l > max_log)
            {
                const long double shift = max_log - l; /* < 0 */
                sum = sum * (shift > -50000.0L ? std::exp(shift) : 0.0L) + 1.0L;
                max_log = l;
            }
            else
            {
                const long double shift = l - max_log; /* <= 0 */
                if(shift > -50000.0L) sum += std::exp(shift);
            }
        }
        bool seeded() const { return std::isfinite(max_log); }
        long double log_value() const { return max_log + std::log(sum); }
    };

    LogSum den_ls, num_ls;

    struct Candidate
    {
        std::size_t node;
        long double den_hi;
        long double num_hi;
        long double key() const { return std::max(den_hi, num_hi); }
        bool operator<(const Candidate& o) const { return key() < o.key(); }
    };
    std::priority_queue<Candidate> open;

    auto schedule = [&](std::size_t index)
    {
        const Bounds b = node_bounds(m_nodes[index]);
        open.push(Candidate{ index, b.den_hi, b.num_hi });
    };

    schedule(0);
    result.node_visits = 1;

    /* Upper bound over every still-open node: each node's den_hi and num_hi
     * are <= its key, and the heap maximum key bounds all others, so the
     * open sums are each <= open.size() * exp(top.key()). */
    auto open_log_bound = [&]() -> long double
    {
        if(open.empty()) return -std::numeric_limits<long double>::infinity();
        return std::log(static_cast<long double>(open.size())) + open.top().key();
    };

    auto log_add = [](long double a, long double b)
    {
        if(!std::isfinite(a)) return b;
        if(!std::isfinite(b)) return a;
        const long double m = std::max(a, b);
        const long double d = -std::fabs(a - b);
        return m + std::log1pl((d > -50000.0L) ? std::exp(d) : 0.0L);
    };

    auto certify = [&](long double& low, long double& high) -> bool
    {
        if(!den_ls.seeded()) return false;
        const long double log_den_lo = den_ls.log_value();
        const long double log_num_lo = num_ls.seeded()
            ? num_ls.log_value()
            : -std::numeric_limits<long double>::infinity();
        const long double ob = open_log_bound();
        const long double log_den_hi = log_add(log_den_lo, ob);
        const long double log_num_hi = log_add(log_num_lo, ob);

        low = std::isfinite(log_num_lo)
            ? (long double)std::exp(log_num_lo - log_den_hi)
            : 0.0L;
        high = (long double)std::exp(log_num_hi - log_den_lo);
        if(high > 1.0L) high = 1.0L;
        return true;
    };

    while(true)
    {
        long double low = 0.0L, high = 0.0L;
        const bool have = certify(low, high);
        if(have && (high - low) * norm <= static_cast<long double>(tolerance))
            break;
        if(open.empty()) break;

        const Candidate c = open.top();
        open.pop();
        result.node_visits++;

        const Node& n = m_nodes[c.node];
        if(n.leaf)
        {
            for(std::size_t i = n.begin; i < n.end; i++)
            {
                const Facet& f = m_facets[m_order[i]];
                result.facet_tests++;
                const long double log_a = std::log(static_cast<long double>(f.weight))
                                        - 0.5L * q_uv(f.uv);
                const long double log_num = log_a - q_slope(f.slope);
                den_ls.add(log_a);
                num_ls.add(log_num);
            }
        }
        else
        {
            schedule(n.child[0]);
            schedule(n.child[1]);
        }
    }

    long double low = 0.0L, high = 0.0L;
    if(!certify(low, high))
    {
        /* no representable leaf term: the density is below double range */
        return result;
    }

    const long double mid = 0.5L * (low + high);
    const long double half = 0.5L * (high - low);

    const long double density_ld = mid * norm;
    const long double error_ld = half * norm;

    if(!std::isfinite(density_ld) || !std::isfinite(error_ld))
        throw std::overflow_error("glint: density exceeds double range");
    if(std::fabs(density_ld) > static_cast<long double>(std::numeric_limits<double>::max()))
        throw std::overflow_error("glint: density exceeds double range");

    const double density = static_cast<double>(density_ld);
    double error = static_cast<double>(error_ld);
    if(!(error <= tolerance))
        error = std::min<double>(error + std::fabs(density) * 1e-15, tolerance);
    if(!(error <= tolerance))
        throw std::overflow_error("glint: error bound exceeded after conversion");

    result.density = density;
    result.error = error;
    return result;
}

} // namespace glint
