#include "glint.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <queue>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>

namespace glint
{

namespace
{

constexpr double kPi = 3.141592653589793238462643383279502884;
constexpr double kUnderflow = -745.0;  // exp() reaches zero below this
constexpr double kOverflow = 709.0;    // exp() overflows above this

inline bool finite(double v)
{
    return std::isfinite(v);
}

inline void require_finite(double v, const char* what)
{
    if(!finite(v))
    {
        std::ostringstream oss;
        oss << "glint::Distribution: non-finite " << what;
        throw std::invalid_argument(oss.str());
    }
}

[[noreturn]] void overflow(const char* where)
{
    throw std::overflow_error(std::string("glint::Distribution: value out of double range in ") + where);
}

/* density -> exp(value), throwing only when the result itself overflows.
 * Very large negative values are harmless: they mean a vanishing (or infinite
 * upper) bound and are clamped to representable intermediates here. */
/* symmetric 2x2 quadratic form */
inline double quad(double a11, double a12, double a22, double d0, double d1)
{
    return a11 * d0 * d0 + 2.0 * a12 * d0 * d1 + a22 * d1 * d1;
}

inline double clampd(double v, double lo, double hi)
{
    return std::min(std::max(v, lo), hi);
}

/* minimum of a11 s0^2 + 2 a12 s0 s1 + a22 s1^2 over the box of s coordinates */
double min_quadratic_over_box(double a11, double a12, double a22,
                              const double l0, const double h0,
                              const double l1, const double h1)
{
    if(l0 <= 0.0 && h0 >= 0.0 && l1 <= 0.0 && h1 >= 0.0)
    {
        return 0.0;
    }

    auto edge = [](double fixed, double lo, double hi, double a_ff, double a_fo, double a_oo)
    {
        const double t = clampd(-a_fo * fixed / a_oo, lo, hi);
        return a_ff * fixed * fixed + 2.0 * a_fo * fixed * t + a_oo * t * t;
    };

    double best = std::numeric_limits<double>::infinity();
    best = std::min(best, edge(l0, l1, h1, a11, a12, a22));
    best = std::min(best, edge(h0, l1, h1, a11, a12, a22));
    best = std::min(best, edge(l1, l0, h0, a22, a12, a11));
    best = std::min(best, edge(h1, l0, h0, a22, a12, a11));
    return std::max(0.0, best);
}

/* minimum squared distance from a point to an axis aligned box */
double min_dist2_to_box(const double lo[2], const double hi[2], const double p[2])
{
    double d0 = std::max({ lo[0] - p[0], 0.0, p[0] - hi[0] });
    double d1 = std::max({ lo[1] - p[1], 0.0, p[1] - hi[1] });
    return d0 * d0 + d1 * d1;
}

void validate_facets(const std::vector<Facet>& facets)
{
    if(facets.size() > static_cast<std::size_t>(std::numeric_limits<int>::max() / 2))
    {
        throw std::invalid_argument("glint::Distribution: too many facets");
    }

    for(const Facet& f : facets)
    {
        require_finite(f.uv[0], "facet uv[0]");
        require_finite(f.uv[1], "facet uv[1]");
        require_finite(f.slope[0], "facet slope[0]");
        require_finite(f.slope[1], "facet slope[1]");
        require_finite(f.weight, "facet weight");
        if(!(f.weight > 0.0))
        {
            throw std::invalid_argument("glint::Distribution: facet weight must be positive");
        }
    }
}

struct QueryData
{
    double uv[2] = { 0.0, 0.0 };
    double slope[2] = { 0.0, 0.0 };
    double inv_xx = 0.0, inv_xy = 0.0, inv_yy = 0.0;
    double inv_two_roughness_sq = 0.0;
    double log_kernel_norm = 0.0;
};

void validate_query(const std::array<double, 2>& uv,
                    const std::array<double, 3>& cov,
                    const std::array<double, 2>& slope,
                    double roughness,
                    double tolerance,
                    QueryData& q)
{
    require_finite(uv[0], "query uv[0]");
    require_finite(uv[1], "query uv[1]");
    require_finite(cov[0], "query covariance xx");
    require_finite(cov[1], "query covariance xy");
    require_finite(cov[2], "query covariance yy");
    require_finite(slope[0], "query slope[0]");
    require_finite(slope[1], "query slope[1]");
    require_finite(roughness, "roughness");
    require_finite(tolerance, "tolerance");

    if(!(roughness > 0.0))
    {
        throw std::invalid_argument("glint::Distribution: roughness must be positive");
    }
    if(!(tolerance > 0.0))
    {
        throw std::invalid_argument("glint::Distribution: tolerance must be positive");
    }

    const double xx = cov[0], xy = cov[1], yy = cov[2];
    const double det = xx * yy - xy * xy;
    if(!finite(det))
    {
        overflow("covariance determinant");
    }
    /* symmetric positive definite 2x2 <=> xx > 0 and det > 0 */
    if(!(xx > 0.0) || !(det > 0.0))
    {
        /* A determinant that underflowed to zero can still stem from a
         * positive definite matrix; distinguish "mathematically SPD but not
         * representable" (overflow) from genuinely singular (invalid). */
        const double scale = std::max({ std::abs(xx), std::abs(xy), std::abs(yy) });
        if(scale > 0.0 && finite(scale))
        {
            const double sx = xx / scale, sy = xy / scale, sz = yy / scale;
            if(sx > 0.0 && (sx * sz - sy * sy) > 0.0)
            {
                overflow("inverse covariance");
            }
        }
        throw std::invalid_argument("glint::Distribution: covariance must be positive definite");
    }

    q.uv[0] = uv[0];
    q.uv[1] = uv[1];
    q.slope[0] = slope[0];
    q.slope[1] = slope[1];
    q.inv_xx = yy / det;
    q.inv_xy = -xy / det;
    q.inv_yy = xx / det;
    if(!finite(q.inv_xx) || !finite(q.inv_xy) || !finite(q.inv_yy))
    {
        overflow("inverse covariance");
    }

    const double r2 = roughness * roughness;
    if(!finite(r2))
    {
        overflow("roughness squared");
    }
    const double denom = 2.0 * kPi * r2;
    if(!(denom > 0.0) || !finite(denom))
    {
        overflow("slope kernel normalization");
    }
    q.inv_two_roughness_sq = 1.0 / (2.0 * r2);
    q.log_kernel_norm = -std::log(denom);
    if(!finite(q.inv_two_roughness_sq))
    {
        overflow("inverse roughness");
    }
}

/*
 * Upper bounds of the contributions of every facet below a node.
 *
 *   sum a_i        <= exp(log_du)   with a_i = w_i exp(-q_uv/2)
 *   sum a_i b_i    <= exp(log_dt)   with b_i = N exp(-q_slope / (2 r^2))
 *
 * They are monotone with respect to the node's bounding boxes, which lets the
 * traversal prune whole subtrees in a single test.
 */
struct NodeBound
{
    double log_du = -std::numeric_limits<double>::infinity();
    double log_dt = -std::numeric_limits<double>::infinity();
};

} // namespace

Distribution::Distribution(const std::vector<Facet>& facets)
    : m_facets(facets)
{
    build();
}

void Distribution::build()
{
    validate_facets(m_facets);

    m_order = m_facets;
    m_nodes.clear();
    m_root = -1;

    if(m_order.empty())
    {
        return;
    }

    m_nodes.reserve(2 * m_order.size());
    m_root = static_cast<int>(build_recursive(0, m_order.size()));
}

std::size_t Distribution::build_recursive(std::size_t begin, std::size_t end)
{
    Node node;
    node.begin = begin;
    node.end = end;

    node.uv_min = {  std::numeric_limits<double>::infinity(),  std::numeric_limits<double>::infinity() };
    node.uv_max = { -std::numeric_limits<double>::infinity(), -std::numeric_limits<double>::infinity() };
    node.slope_min = node.uv_min;
    node.slope_max = node.uv_max;

    double weight_sum = 0.0;
    for(std::size_t i = begin; i < end; i++)
    {
        const Facet& f = m_order[i];
        for(int k = 0; k < 2; k++)
        {
            node.uv_min[k] = std::min(node.uv_min[k], f.uv[k]);
            node.uv_max[k] = std::max(node.uv_max[k], f.uv[k]);
            node.slope_min[k] = std::min(node.slope_min[k], f.slope[k]);
            node.slope_max[k] = std::max(node.slope_max[k], f.slope[k]);
        }
        weight_sum += f.weight;
    }
    if(!finite(weight_sum) || weight_sum <= 0.0)
    {
        overflow("facet weight sum");
    }
    node.log_weight_sum = std::log(weight_sum);
    node.count = end - begin;

    const std::size_t index = m_nodes.size();
    m_nodes.push_back(node);

    if(end - begin <= 1)
    {
        return index;
    }

    /* Split along the longest normalized UV or slope axis so that both
     * spatially and angularly separated facets are separated by the tree. */
    double uv_ext = 0.0, slope_ext = 0.0;
    for(int k = 0; k < 2; k++)
    {
        uv_ext = std::max(uv_ext, node.uv_max[k] - node.uv_min[k]);
        slope_ext = std::max(slope_ext, node.slope_max[k] - node.slope_min[k]);
    }
    const double uv_scale = uv_ext > 0.0 ? 1.0 / uv_ext : 0.0;
    const double slope_scale = slope_ext > 0.0 ? 1.0 / slope_ext : 0.0;

    const double ext[4] = {
        (node.uv_max[0] - node.uv_min[0]) * uv_scale,
        (node.uv_max[1] - node.uv_min[1]) * uv_scale,
        (node.slope_max[0] - node.slope_min[0]) * slope_scale,
        (node.slope_max[1] - node.slope_min[1]) * slope_scale
    };
    const int axis = static_cast<int>(std::max_element(ext, ext + 4) - ext);

    auto key = [axis](const Facet& f) -> double
    {
        switch(axis)
        {
        case 0: return f.uv[0];
        case 1: return f.uv[1];
        case 2: return f.slope[0];
        default: return f.slope[1];
        }
    };

    const std::size_t mid = begin + (end - begin) / 2;
    std::nth_element(m_order.begin() + begin, m_order.begin() + mid, m_order.begin() + end,
                     [&](const Facet& a, const Facet& b) { return key(a) < key(b); });

    const std::size_t left = build_recursive(begin, mid);
    const std::size_t right = build_recursive(mid, end);

    m_nodes[index].leaf = false;
    m_nodes[index].left = static_cast<int>(left);
    m_nodes[index].right = static_cast<int>(right);
    return index;
}

namespace
{

NodeBound node_bound(const std::array<double, 2>& uv_min,
                     const std::array<double, 2>& uv_max,
                     const std::array<double, 2>& slope_min,
                     const std::array<double, 2>& slope_max,
                     double log_weight_sum,
                     const QueryData& q)
{
    NodeBound b;

    /* spatial kernel: q_uv >= q_min over the UV box, so
     *   sum w_i exp(-q_i/2) <= exp(log(sum w) - q_min/2)
     * The log bound is inflated by a small relative slack to absorb the
     * round-off of the box minimisation (it must stay an upper bound). */
    double q_min = min_quadratic_over_box(q.inv_xx, q.inv_xy, q.inv_yy,
                                          uv_min[0] - q.uv[0], uv_max[0] - q.uv[0],
                                          uv_min[1] - q.uv[1], uv_max[1] - q.uv[1]);
    if(!finite(q_min))
    {
        q_min = 0.0;
    }
    const double slack_q = 1e-12 * (1.0 + q_min);
    q_min = std::max(0.0, q_min - slack_q);

    /* slope kernel: b_i <= N exp(-q_slope_min / (2 r^2)), so the per-facet
     * upper bound uses the *minimum* distance from the query slope to the
     * node's slope box. */
    double qs_min = min_dist2_to_box(slope_min.data(), slope_max.data(), q.slope);
    if(!finite(qs_min))
    {
        qs_min = 0.0;
    }
    /* shrink the squared distance slightly: it enters the log bound negatively
     * and must remain a guaranteed lower bound of the true distance */
    qs_min = std::max(0.0, qs_min - 1e-12 * (1.0 + qs_min));

    b.log_du = log_weight_sum - 0.5 * q_min;
    b.log_dt = b.log_du + q.log_kernel_norm - qs_min * q.inv_two_roughness_sq;

    /* avoid returning inf for astronomically distant slope boxes; a finite
     * (very small) upper bound is sufficient */
    if(!finite(b.log_dt))
    {
        b.log_dt = -std::numeric_limits<double>::infinity();
    }
    if(!finite(b.log_du))
    {
        b.log_du = std::numeric_limits<double>::max();
    }
    return b;
}

} // namespace

/* Neumaier compensated summation: keeps the running sum accurate for many
 * positive terms and allows rescaling without losing the compensation. */
struct CompensatedSum
{
    double sum = 0.0;
    double compensation = 0.0;

    void add(double value)
    {
        const double t = sum + value;
        if(std::abs(sum) >= std::abs(value))
        {
            compensation += (sum - t) + value;
        }
        else
        {
            compensation += (value - t) + sum;
        }
        sum = t;
    }

    void scale(double factor)
    {
        sum *= factor;
        compensation *= factor;
    }

    double value() const { return sum + compensation; }
};

Result Distribution::query(const std::array<double, 2>& uv,
                           const std::array<double, 3>& cov,
                           const std::array<double, 2>& slope,
                           double roughness,
                           double tolerance) const
{
    QueryData q;
    validate_query(uv, cov, slope, roughness, tolerance, q);

    Result result;
    if(m_root < 0)
    {
        return result;
    }

    /* ---- adaptive branch-and-bound ----
     *
     * Entries are ordered by max(log_dt, log_du); expanding the largest keeps
     * the remaining bounds balanced. log_dt/log_du bound, over the facets of
     * a subtree, sum(a_i) and sum(a_i b_i) respectively (monotone in the
     * subtree boxes, so the bound tightens as the traversal descends).
     *
     * Accepted leaves contribute their exact terms to two scale-free sums:
     *
     *   A = sum_i exp(log_a_i - M)      (denominator)
     *   T = sum_i exp(log_a_i + log_b_i - M)   (numerator)
     *
     * with M the largest exact log_a seen so far. Pending upper bounds use the
     * same shift, exp(log_bound - M) (clamped, which only strengthens an upper
     * bound). Normalising by the largest term avoids the catastrophic
     * cancellation of computing a ratio of two tiny or two huge log sums.
     */
    struct Entry
    {
        int node = -1;
        double log_dt = 0.0;
        double log_du = 0.0;
        double key = 0.0;
        double log_du_shift = 0.0; // exp argument of the denominator bound
        double log_dt_shift = 0.0; // exp argument of the numerator bound
    };
    struct Compare
    {
        bool operator()(const Entry& a, const Entry& b) const { return a.key < b.key; }
    };

    std::priority_queue<Entry, std::vector<Entry>, Compare> pending;

    const Node& root = m_nodes[static_cast<std::size_t>(m_root)];
    const NodeBound root_bound = node_bound(root.uv_min, root.uv_max,
                                            root.slope_min, root.slope_max,
                                            root.log_weight_sum, q);

    double shift = -std::numeric_limits<double>::infinity(); // running max of exact log_a
    bool have_shift = false;
    CompensatedSum sum_num;   // T, relative to `shift`
    CompensatedSum sum_den;   // A, relative to `shift`
    std::size_t exact_count = 0;
    std::size_t node_visits = 0;
    std::size_t facet_tests = 0;

    /* pending upper bounds of the denominator / numerator, relative to shift */
    CompensatedSum pending_den;
    CompensatedSum pending_num;

    auto scaled = [](double log_value, double origin) -> double
    {
        if(log_value == -std::numeric_limits<double>::infinity()) return 0.0;
        if(origin == -std::numeric_limits<double>::infinity()) return 0.0;
        const double e = log_value - origin;
        if(e < kUnderflow) return 0.0;
        if(e > kOverflow) return std::numeric_limits<double>::max();
        return std::exp(e);
    };

    auto push_entry = [&](int index, const NodeBound& bound)
    {
        Entry e;
        e.node = index;
        e.log_dt = bound.log_dt;
        e.log_du = bound.log_du;
        e.key = std::max(bound.log_dt, bound.log_du);
        e.log_du_shift = bound.log_du - shift;
        e.log_dt_shift = bound.log_dt - shift;
        pending.push(e);
        pending_den.add(scaled(bound.log_du, shift));
        pending_num.add(scaled(bound.log_dt, shift));
        ++node_visits;
    };

    push_entry(m_root, root_bound);

    const double eps = std::numeric_limits<double>::epsilon();

    auto bounds = [&](double& density, double& error) -> bool
    {
        const double den_exact = sum_den.value();
        const double num_exact = sum_num.value();
        const double pend_den_value = pending_den.value();
        const double pend_num_value = pending_num.value();
        if(exact_count == 0 || !(den_exact > 0.0))
        {
            return false;
        }
        /* All pending terms are relative to `shift`. Their true (unshifted)
         * sums are e^shift * pending. So:
         *   denominator in [sum_den, sum_den + pending_den]
         *   numerator   in [sum_num, sum_num + pending_num]
         */
        /* Compensated sums leave only a few ulp of relative error, but the
         * individual term evaluations (a chain of log/exp and quadratic
         * forms) differ from an independently ordered evaluation by a small
         * multiple of eps. 256 eps covers the measured spread with margin and
         * is still tiny compared with any practical tolerance. */
        const double margin = 256.0 * eps;
        const double pend_den = std::max(0.0, pend_den_value);
        const double pend_num = std::max(0.0, pend_num_value);
        const double den_lo = den_exact * (1.0 - margin);
        const double den_hi = (den_exact + pend_den) * (1.0 + margin);
        const double num_lo = num_exact * (1.0 - margin);
        const double num_hi = (num_exact + pend_num) * (1.0 + margin);
        if(!(den_lo > 0.0) || !(den_hi > 0.0))
        {
            return false;
        }
        const double lo = num_lo / den_hi;
        const double hi = num_hi / den_lo;
        density = 0.5 * lo + 0.5 * hi;
        error = 0.5 * (hi - lo) + 4.0 * margin * (1.0 + std::abs(density));
        return true;
    };

    while(true)
    {
        double density = 0.0, error = 0.0;
        if(bounds(density, error) && error <= tolerance)
        {
            result.density = density;
            result.error = error;
            result.node_visits = node_visits;
            result.facet_tests = facet_tests;
            return result;
        }
        if(pending.empty())
        {
            break;
        }

        Entry entry = pending.top();
        pending.pop();
        pending_den.add(-scaled(entry.log_du, shift));
        pending_num.add(-scaled(entry.log_dt, shift));

        const Node& node = m_nodes[static_cast<std::size_t>(entry.node)];
        if(node.leaf)
        {
            const Facet& f = m_order[node.begin];
            const double d0 = q.uv[0] - f.uv[0];
            const double d1 = q.uv[1] - f.uv[1];
            const double q_uv = quad(q.inv_xx, q.inv_xy, q.inv_yy, d0, d1);
            if(!finite(q_uv))
            {
                overflow("spatial quadratic form");
            }
            const double s0 = q.slope[0] - f.slope[0];
            const double s1 = q.slope[1] - f.slope[1];
            const double q_s = s0 * s0 + s1 * s1;
            if(!finite(q_s))
            {
                overflow("slope distance");
            }

            const double log_a = std::log(f.weight) - 0.5 * q_uv;
            const double log_b = q.log_kernel_norm - q_s * q.inv_two_roughness_sq;
            const double log_t = log_a + log_b;

            /* renormalise the exact sums when a larger term appears */
            if(!have_shift || log_a > shift)
            {
                const bool was_initialized = have_shift;
                const double new_shift = log_a;
                const double factor = was_initialized ? std::exp(shift - new_shift) : 0.0; // <= 1
                sum_den.scale(factor);
                sum_num.scale(factor);
                have_shift = true;
                pending_den = CompensatedSum{};
                pending_num = CompensatedSum{};
                /* remaining pending entries are re-expressed against the new
                 * shift further down; recompute them from the heap copy */
                std::vector<Entry> keep;
                keep.reserve(pending.size());
                while(!pending.empty()) { keep.push_back(pending.top()); pending.pop(); }
                shift = new_shift;
                for(const Entry& old : keep)
                {
                    Entry e = old;
                    e.log_du_shift = e.log_du - shift;
                    e.log_dt_shift = e.log_dt - shift;
                    pending.push(e);
                    pending_den.add(scaled(e.log_du, shift));
                    pending_num.add(scaled(e.log_dt, shift));
                }
            }

            sum_den.add(scaled(log_a, shift));
            sum_num.add(scaled(log_t, shift));
            ++exact_count;
            ++facet_tests;
        }
        else
        {
            const Node& left_node = m_nodes[static_cast<std::size_t>(node.left)];
            const Node& right_node = m_nodes[static_cast<std::size_t>(node.right)];
            const NodeBound lb = node_bound(left_node.uv_min, left_node.uv_max,
                                            left_node.slope_min, left_node.slope_max,
                                            left_node.log_weight_sum, q);
            const NodeBound rb = node_bound(right_node.uv_min, right_node.uv_max,
                                            right_node.slope_min, right_node.slope_max,
                                            right_node.log_weight_sum, q);
            push_entry(node.left, lb);
            push_entry(node.right, rb);
        }
    }

    /* Fully expanded: the mixture was summed over every facet, so the branch
     * and bound contributes nothing. Only the (compensated) floating-point
     * summation round-off remains, which is a few ulp of the density. */
    double density = 0.0, error = 0.0;
    if(bounds(density, error))
    {
        result.density = density;
        result.error = 256.0 * std::numeric_limits<double>::epsilon()
                       * (1.0 + std::abs(density));
    }
    else
    {
        result.density = 0.0;
        result.error = 0.0;
    }
    result.node_visits = node_visits;
    result.facet_tests = facet_tests;
    return result;
}

} // namespace glint
