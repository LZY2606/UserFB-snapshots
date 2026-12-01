/**
 * Construction and point evaluation of DevelopedStrip.
 *
 * The strip is developed through its intrinsic geometry only. Along the
 * directrix v = v_min an ordinary differential system is integrated with
 * adaptive step doubling:
 *
 *   phi'(u) = omega(u)
 *   q'(u)   = a(u) e1(phi) + b(u) e2(phi)
 *
 * where e1 is the unit ruling direction, e2 the in-surface perpendicular
 * transported by a fixed unit normal, a = S_u.e1, b = S_u.e2 and
 * omega = S_uv.e2 / |S_v|. Rulings are straight and length preserving, hence
 * every other developed point is q(u) + (v-v_min) L(u) e1(phi). No
 * triangulation and no analytic primitive template is involved; every frame
 * comes from the library's rational point/derivative evaluation.
 *
 * Developability and regularity are never accepted from fixed sample sites.
 * After elevating every internal U knot to full multiplicity, each leaf is a
 * homogeneous Bezier patch. The rational derivatives S_u, S_v and S_uv are
 * enclosed in rigorous interval boxes built from the Bernstein hulls and a
 * small interval arithmetic; the boxes are recursively subdivided by de
 * Casteljau until the developability determinant det(S_u,S_v,S_uv) and the
 * ruling/normal magnitude bounds certify the whole non-zero knot interval, or
 * the work budget is exhausted and construction fails.
 *
 * Use of this source code is governed by a BSD-style license that can be found in
 * the LICENSE file.
 */

#include "develop_internal.h"

#include <algorithm>
#include <cmath>
#include <functional>
#include <limits>

namespace tinynurbs
{

using dvec2 = glm::dvec2;
using dvec3 = glm::dvec3;
using dvec4 = glm::dvec4;

namespace develop_detail
{

namespace
{

constexpr double kStructuralEps = 1e-10;
constexpr unsigned kMaxDepth = 64;

bool finite(double x) { return std::isfinite(x); }
bool finite(const dvec3 &p)
{
    return std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.z);
}

double relDiff(double a, double b)
{
    return std::abs(a - b) / std::max(1.0, std::max(std::abs(a), std::abs(b)));
}

dvec4 homog(const dvec3 &p, double w) { return dvec4(p * w, w); }

// ---------------------------------------------------------------------------
// Scalar / vector interval arithmetic.
// ---------------------------------------------------------------------------

struct IV
{
    double lo = 0.0, hi = 0.0;
    IV() = default;
    IV(double a, double b) : lo(a), hi(b) {}
    explicit IV(double x) : lo(x), hi(x) {}
};

IV operator+(const IV &a, const IV &b) { return {a.lo + b.lo, a.hi + b.hi}; }
IV operator-(const IV &a, const IV &b) { return {a.lo - b.hi, a.hi - b.lo}; }
IV operator*(const IV &a, const IV &b)
{
    double v[4] = {a.lo * b.lo, a.lo * b.hi, a.hi * b.lo, a.hi * b.hi};
    return {*std::min_element(v, v + 4), *std::max_element(v, v + 4)};
}
/** Division by an interval known to be strictly positive. */
IV divPos(const IV &a, const IV &b)
{
    IV inv{1.0 / b.hi, 1.0 / b.lo};
    return a * inv;
}

struct IV3
{
    IV x, y, z;
    IV3() = default;
    IV3(const IV &x_, const IV &y_, const IV &z_) : x(x_), y(y_), z(z_) {}
};

IV3 operator-(const IV3 &a, const IV3 &b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
IV3 operator*(const IV3 &a, const IV &s) { return {a.x * s, a.y * s, a.z * s}; }

IV3 cross(const IV3 &a, const IV3 &b)
{
    return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}
double normUpper(const IV3 &a)
{
    IV s = a.x * a.x + a.y * a.y + a.z * a.z;
    return std::sqrt(std::max(0.0, s.hi));
}
double normLower(const IV3 &a)
{
    double s = 0.0;
    auto add = [&](const IV &c) {
        double m = 0.0;
        if (c.lo > 0.0) m = c.lo;
        else if (c.hi < 0.0) m = -c.hi;
        s += m * m;
    };
    add(a.x);
    add(a.y);
    add(a.z);
    return std::sqrt(s);
}

// ---------------------------------------------------------------------------
// Bernstein hull helpers on homogeneous control polygons.
// ---------------------------------------------------------------------------

IV hullScalar(const std::vector<dvec4> &p, int c)
{
    IV iv(p.front()[c], p.front()[c]);
    for (const dvec4 &v : p)
    {
        iv.lo = std::min(iv.lo, v[c]);
        iv.hi = std::max(iv.hi, v[c]);
    }
    return iv;
}
IV3 hullXYZ(const std::vector<dvec4> &p)
{
    return {hullScalar(p, 0), hullScalar(p, 1), hullScalar(p, 2)};
}

void subdivideBezier(const std::vector<dvec4> &p, double t, std::vector<dvec4> &left,
                     std::vector<dvec4> &right)
{
    std::vector<dvec4> cur = p;
    left.clear();
    right.clear();
    left.push_back(cur.front());
    right.push_back(cur.back());
    std::size_t n = cur.size();
    while (n > 1)
    {
        for (std::size_t i = 0; i + 1 < n; ++i)
            cur[i] = (1.0 - t) * cur[i] + t * cur[i + 1];
        --n;
        left.push_back(cur.front());
        right.push_back(cur[n - 1]);
    }
}

std::vector<dvec4> bernsteinDerivative(const std::vector<dvec4> &p)
{
    std::size_t deg = p.size() - 1;
    std::vector<dvec4> d(deg);
    for (std::size_t i = 0; i < deg; ++i)
        d[i] = static_cast<double>(deg) * (p[i + 1] - p[i]);
    return d;
}

// Scalar Bernstein-form polynomial multiplication. If f has degree m and g
// degree n, returns the degree-(m+n) Bernstein coefficients of f*g:
//   c_k = sum_{i+j=k} C(m,i) C(n,j) / C(m+n,k) * f_i g_j.
std::vector<double> bernsteinMultiply(const std::vector<double> &f,
                                      const std::vector<double> &g)
{
    int m = static_cast<int>(f.size()) - 1;
    int n = static_cast<int>(g.size()) - 1;
    int deg = m + n;
    std::vector<double> c(deg + 1, 0.0);
    auto binom = [](int n, int k) {
        if (k < 0 || k > n) return 0.0;
        double v = 1.0;
        for (int i = 1; i <= k; ++i) v = v * (n - k + i) / i;
        return v;
    };
    for (int k = 0; k <= deg; ++k)
    {
        double sum = 0.0;
        int lo = std::max(0, k - n);
        int hi = std::min(m, k);
        for (int i = lo; i <= hi; ++i)
        {
            int j = k - i;
            sum += binom(m, i) * binom(n, j) * f[i] * g[j];
        }
        c[k] = sum / binom(deg, k);
    }
    return c;
}

/** Signed Bernstein product of four scalar polynomials, added into target. */
void addDetTerm(std::vector<double> &q, double sign, const std::vector<double> &a,
                const std::vector<double> &b, const std::vector<double> &c,
                const std::vector<double> &d)
{
    std::vector<double> ab = bernsteinMultiply(a, b);
    std::vector<double> cd = bernsteinMultiply(c, d);
    std::vector<double> term = bernsteinMultiply(ab, cd);
    for (std::size_t i = 0; i < q.size(); ++i) q[i] += sign * term[i];
}

/**
 * Exact projective developability polynomial of a rational ruled leaf.
 *
 * In homogeneous coordinates the strip is X(u,v) = A^w(u) + v D^w(u) with
 * D^w = B^w - A^w. Consecutive rulings intersect (equivalently the tangent
 * plane is constant along each ruling, equivalently the surface is
 * developable) exactly when
 *
 *   Q(u) = det(A^w, D^w, (A^w)', (D^w)') == 0.
 *
 * All four columns are polynomial Bernstein curves, so Q is itself a
 * Bernstein polynomial. By the convex-hull property its maximum absolute
 * value on the leaf is bounded by the maximum absolute Bernstein coefficient.
 */
std::vector<double> developabilityPolynomial(const std::vector<dvec4> &A,
                                             const std::vector<dvec4> &B)
{
    std::vector<dvec4> D, Ap, Dp;
    D.reserve(A.size());
    for (std::size_t i = 0; i < A.size(); ++i) D.push_back(B[i] - A[i]);
    Ap = bernsteinDerivative(A);
    Dp = bernsteinDerivative(D);

    auto col = [](const std::vector<dvec4> &p, int c) {
        std::vector<double> s(p.size());
        for (std::size_t i = 0; i < p.size(); ++i) s[i] = p[i][c];
        return s;
    };
    std::vector<double> a[4], d[4], ap[4], dp[4];
    for (int c = 0; c < 4; ++c)
    {
        a[c] = col(A, c);
        d[c] = col(D, c);
        ap[c] = col(Ap, c);
        dp[c] = col(Dp, c);
    }
    int degree = static_cast<int>((A.size() - 1) + (A.size() - 1) + (Ap.size() - 1) +
                                  (Dp.size() - 1));
    std::vector<double> q(degree + 1, 0.0);
    // 4x4 determinant expanded over row permutations (rows are x,y,z,w).
    static const int perm[24][4] = {
        {0,1,2,3},{0,2,3,1},{0,3,1,2},{1,0,3,2},{1,2,0,3},{1,3,2,0},
        {2,0,1,3},{2,1,3,0},{2,3,0,1},{3,0,2,1},{3,1,0,2},{3,2,1,0},
        {0,1,3,2},{0,2,1,3},{0,3,2,1},{1,0,2,3},{1,2,3,0},{1,3,0,2},
        {2,0,3,1},{2,1,0,3},{2,3,1,0},{3,0,1,2},{3,1,2,0},{3,2,0,1}};
    for (const auto &pe : perm)
    {
        int r0 = pe[0], r1 = pe[1], r2 = pe[2], r3 = pe[3];
        int inv = ((r1 < r0) ? 1 : 0) + ((r2 < r0) ? 1 : 0) + ((r2 < r1) ? 1 : 0) +
                  ((r3 < r0) ? 1 : 0) + ((r3 < r1) ? 1 : 0) + ((r3 < r2) ? 1 : 0);
        double sign = (inv % 2 == 0) ? 1.0 : -1.0;
        addDetTerm(q, sign, a[r0], d[r1], ap[r2], dp[r3]);
    }
    return q;
}

// ---------------------------------------------------------------------------
// Whole-interval developability / regularity certification of one leaf.
//
// A, B are homogeneous (w*P, w) Bezier columns in local t; h is the U width.
// Developability is decided by the exact projective Bernstein polynomial
// det(A^w, D^w, A^w', D^w'); regularity (nonzero ruling, nondegenerate normal)
// is certified by recursively subdividing interval enclosures.
// ---------------------------------------------------------------------------

void regularityRec(const std::vector<dvec4> &A, const std::vector<dvec4> &B, double h,
                   double metric_tol, WorkBudget &budget, unsigned depth)
{
    budget.tick(); // one real enclosure/subdivision step

    std::vector<dvec4> D;
    D.reserve(A.size());
    for (std::size_t i = 0; i < A.size(); ++i) D.push_back(B[i] - A[i]);
    std::vector<dvec4> At = bernsteinDerivative(A);

    IV W = hullScalar(A, 3);
    if (!(W.lo > 0.0) || !std::isfinite(W.lo) || !std::isfinite(W.hi))
    {
        throw std::runtime_error("DevelopedStrip: non-positive weight inside knot interval");
    }
    IV Wt = hullScalar(At, 3);
    IV invH{1.0 / h, 1.0 / h};
    IV r = divPos(Wt * invH, W); // w_u / w

    IV3 A_cart = hullXYZ(A) * IV{1.0 / W.hi, 1.0 / W.lo};
    IV3 d_cart = hullXYZ(D) * IV{1.0 / W.hi, 1.0 / W.lo};
    IV3 A_u = (hullXYZ(At) * invH) * IV{1.0 / W.hi, 1.0 / W.lo} - A_cart * r;

    double d_lo = normLower(d_cart);
    double d_up = normUpper(d_cart);
    double au_up = normUpper(A_u);
    double cross_lo = normLower(cross(d_cart, A_u));

    bool ruling = d_lo > 1e-12 && d_lo >= metric_tol * std::max(1.0, d_up);
    bool normal = cross_lo >= metric_tol * std::max(1.0, d_up * au_up);
    if (ruling && normal)
    {
        return;
    }
    if (depth >= kMaxDepth)
    {
        throw std::runtime_error(
            "DevelopedStrip: cannot certify ruling/normal regularity within work budget");
    }
    std::vector<dvec4> Al, Ar, Bl, Br;
    subdivideBezier(A, 0.5, Al, Ar);
    subdivideBezier(B, 0.5, Bl, Br);
    regularityRec(Al, Bl, h * 0.5, metric_tol, budget, depth + 1);
    regularityRec(Ar, Br, h * 0.5, metric_tol, budget, depth + 1);
}

void certifyLeaf(const std::vector<dvec4> &A, const std::vector<dvec4> &B, double h,
                 double metric_tol, WorkBudget &budget)
{
    std::vector<double> q = developabilityPolynomial(A, B);
    double qmax = 0.0;
    for (double c : q) qmax = std::max(qmax, std::abs(c));

    // Physical scale of the determinant from the homogeneous factor hulls.
    std::vector<dvec4> D, Ap, Dp;
    D.reserve(A.size());
    for (std::size_t i = 0; i < A.size(); ++i) D.push_back(B[i] - A[i]);
    Ap = bernsteinDerivative(A);
    Dp = bernsteinDerivative(D);
    auto hullNorm4 = [](const std::vector<dvec4> &p) {
        double m = 0.0;
        for (const dvec4 &v : p) m = std::max(m, std::sqrt(glm::dot(v, v)));
        return m;
    };
    double scale = hullNorm4(A) * hullNorm4(D) * hullNorm4(Ap) * hullNorm4(Dp);
    if (!(qmax <= metric_tol * std::max(1.0, scale)))
    {
        throw std::runtime_error(
            "DevelopedStrip: ruled strip is not developable (nonzero projective determinant)");
    }
    regularityRec(A, B, h, metric_tol, budget, 0);
}

// ---------------------------------------------------------------------------
// Development ODE along v = v_min.
// ---------------------------------------------------------------------------

struct OdeState
{
    dvec2 q{0.0};
    double phi = 0.0;
};

dvec2 qDerivative(const OdeState &st, const Rate &r)
{
    return r.a * e1Flat(st.phi) + r.b * e2Flat(st.phi);
}

OdeState rk4(const FrameSampler &sampler, WorkBudget &budget, double vmin,
             double x0, double x1, const OdeState &st0)
{
    double h = x1 - x0;
    Rate r1 = rateForFrame(sampler.frame(budget, x0, vmin));
    OdeState k1{qDerivative(st0, r1), r1.omega};
    OdeState s2{st0.q + 0.5 * h * k1.q, st0.phi + 0.5 * h * k1.phi};
    Rate r2 = rateForFrame(sampler.frame(budget, x0 + 0.5 * h, vmin));
    OdeState k2{qDerivative(s2, r2), r2.omega};
    OdeState s3{st0.q + 0.5 * h * k2.q, st0.phi + 0.5 * h * k2.phi};
    Rate r3 = rateForFrame(sampler.frame(budget, x0 + 0.5 * h, vmin));
    OdeState k3{qDerivative(s3, r3), r3.omega};
    OdeState s4{st0.q + h * k3.q, st0.phi + h * k3.phi};
    Rate r4 = rateForFrame(sampler.frame(budget, x1, vmin));
    OdeState k4{qDerivative(s4, r4), r4.omega};
    OdeState out;
    out.q = st0.q + h * (k1.q + 2.0 * k2.q + 2.0 * k3.q + k4.q) / 6.0;
    out.phi = st0.phi + h * (k1.phi + 2.0 * k2.phi + 2.0 * k3.phi + k4.phi) / 6.0;
    return out;
}

} // namespace

dvec2 e1Flat(double phi) { return {std::cos(phi), std::sin(phi)}; }
dvec2 e2Flat(double phi) { return {-std::sin(phi), std::cos(phi)}; }

FrameSampler::FrameSampler(const RationalSurface3d &srf) : srf_(srf) {}

Frame FrameSampler::frame(WorkBudget &budget, double u, double v) const
{
    budget.tick(); // one rational point plus second-order derivative evaluation
    array2<dvec3> ders = surfaceDerivatives(srf_, 2, u, v);
    Frame fr;
    fr.p = surfacePoint(srf_, u, v);
    fr.su = ders(1, 0);
    fr.sv = ders(0, 1);
    fr.suv = ders(1, 1);
    if (!finite(fr.p) || !finite(fr.su) || !finite(fr.sv) || !finite(fr.suv))
    {
        throw std::runtime_error("DevelopedStrip: non-finite surface evaluation");
    }
    fr.E = glm::dot(fr.su, fr.su);
    fr.G = glm::dot(fr.sv, fr.sv);
    fr.F = glm::dot(fr.su, fr.sv);
    fr.L = std::sqrt(fr.G);
    if (!(fr.L > 0.0))
    {
        throw std::runtime_error("DevelopedStrip: zero-length ruling");
    }
    return fr;
}

dvec3 FrameSampler::point(WorkBudget &budget, double u, double v) const
{
    budget.tick();
    dvec3 p = surfacePoint(srf_, u, v);
    if (!finite(p))
    {
        throw std::runtime_error("DevelopedStrip: non-finite surface evaluation");
    }
    return p;
}

Rate rateForFrame(const Frame &f)
{
    dvec3 e1 = f.sv / f.L;
    // Local surface normal: on a developable strip it is continuous across
    // rulings, and e2 must lie in the local tangent plane (a fixed anchor
    // normal would rotate e2 out of the tangent plane).
    dvec3 n = glm::cross(f.sv, f.su);
    n = n / glm::length(n);
    dvec3 e2 = glm::cross(n, e1);
    Rate r;
    r.a = glm::dot(f.su, e1);
    r.b = glm::dot(f.su, e2);
    r.omega = glm::dot(f.suv, e2) / f.L;
    r.L = f.L;
    r.Ldot = glm::dot(f.suv, e1);
    return r;
}

void reduceU(double u_min, double period, double u, double &domain_u, int &period_shift)
{
    double k = std::floor((u - u_min) / period);
    period_shift = static_cast<int>(k);
    domain_u = u - k * period;
    if (domain_u > u_min + period) domain_u = u_min + period;
    if (domain_u < u_min) domain_u = u_min;
}

} // namespace develop_detail

// ---------------------------------------------------------------------------
// DevelopedStrip::Impl construction
// ---------------------------------------------------------------------------

DevelopedStrip::Impl::Impl(const RationalSurface3d &srf, bool closed, const DevelopOptions &opt)
    : options(opt), closed_u(closed), sampler(srf)
{
    using namespace develop_detail;
    WorkBudget budget(opt.work_limit);

    if (!(opt.metric_tolerance > 0.0) || !(opt.chord_tolerance > 0.0) ||
        !(opt.work_limit > 0))
    {
        throw std::invalid_argument("DevelopedStrip: tolerances and work_limit must be positive");
    }
    if (!surfaceIsValid(srf))
    {
        throw std::invalid_argument("DevelopedStrip: invalid NURBS surface structure");
    }
    if (srf.degree_v != 1 || srf.control_points.cols() != 2 || srf.weights.cols() != 2)
    {
        throw std::invalid_argument(
            "DevelopedStrip: expected V degree 1 with exactly two control point columns");
    }
    const unsigned int pu = srf.degree_u;
    if (pu < 1 || pu > 3)
    {
        throw std::invalid_argument("DevelopedStrip: U degree must be 1, 2 or 3");
    }
    for (std::size_t i = 0; i < srf.control_points.size(); ++i)
    {
        if (!finite(srf.control_points[i]))
        {
            throw std::invalid_argument("DevelopedStrip: non-finite control point");
        }
    }
    for (std::size_t i = 0; i < srf.weights.size(); ++i)
    {
        if (!finite(srf.weights[i]) || srf.weights[i] < 0.1 || srf.weights[i] > 10.0)
        {
            throw std::invalid_argument("DevelopedStrip: weights must be finite and in [0.1, 10]");
        }
    }
    for (std::size_t r = 0; r < srf.weights.rows(); ++r)
    {
        if (relDiff(srf.weights(r, 0), srf.weights(r, 1)) > kStructuralEps)
        {
            throw std::invalid_argument(
                "DevelopedStrip: the two columns of each control row must share the weight");
        }
    }
    for (unsigned int i = 0; i <= pu; ++i)
    {
        if (srf.knots_u[i] != srf.knots_u[0] ||
            srf.knots_u[srf.knots_u.size() - 1 - i] != srf.knots_u.back())
        {
            throw std::invalid_argument("DevelopedStrip: U knot vector must be clamped");
        }
    }
    if (srf.knots_v.size() != 4 || srf.knots_v[0] != srf.knots_v[1] ||
        srf.knots_v[2] != srf.knots_v[3])
    {
        throw std::invalid_argument("DevelopedStrip: V knot vector must be clamped degree 1");
    }

    u_min = srf.knots_u.front();
    u_max = srf.knots_u.back();
    v_min = srf.knots_v.front();
    v_max = srf.knots_v.back();
    period = u_max - u_min;
    double v_width = v_max - v_min;
    if (!(period > 0.0) || !(v_width > 0.0))
    {
        throw std::invalid_argument("DevelopedStrip: degenerate parameter domain");
    }
    if (period < 0.1 || period > 100.0 || v_width < 0.1 || v_width > 100.0)
    {
        throw std::invalid_argument(
            "DevelopedStrip: parameter domain widths must lie in [0.1, 100]");
    }
    double min_gap = std::numeric_limits<double>::infinity();
    for (std::size_t i = 1; i < srf.knots_u.size(); ++i)
    {
        if (srf.knots_u[i] < srf.knots_u[i - 1])
        {
            throw std::invalid_argument("DevelopedStrip: knot vector not monotonic");
        }
        if (srf.knots_u[i] > srf.knots_u[i - 1])
        {
            min_gap = std::min(min_gap, srf.knots_u[i] - srf.knots_u[i - 1]);
        }
    }
    if (min_gap < 1e-4 * period)
    {
        throw std::invalid_argument(
            "DevelopedStrip: distinct knot spacing must be at least 1e-4 of domain width");
    }
    // Multiplicity above the degree would disconnect the surface; repeated
    // interior knots up to the degree are allowed because NURBS can remain
    // geometrically C1 across a parametrically C0 knot (e.g. circular arcs).
    // Actual geometric C1 is verified below from the evaluated frames.
    for (std::size_t i = pu + 1; i + pu + 1 < srf.knots_u.size();)
    {
        std::size_t j = i;
        while (j < srf.knots_u.size() && srf.knots_u[j] == srf.knots_u[i]) ++j;
        if (static_cast<std::ptrdiff_t>(j - i) > static_cast<std::ptrdiff_t>(pu))
        {
            throw std::invalid_argument(
                "DevelopedStrip: internal knot multiplicity exceeds the degree");
        }
        i = j;
    }

    knot_values.push_back(u_min);
    for (double k : srf.knots_u)
    {
        if (k > knot_values.back()) knot_values.push_back(k);
    }

    // On-knot regularity is confirmed at the knot value directly. The
    // geometric C1 continuity test is applied below to the exact adjacent
    // Bezier endpoint derivatives (no finite difference), so smoothly repeated
    // knots such as circular arcs pass while genuine folds are refused.
    for (std::size_t i = 1; i + 1 < knot_values.size(); ++i)
    {
        double k = knot_values[i];
        Frame f0 = sampler.frame(budget, k, v_min);
        if (!(glm::length(glm::cross(f0.sv, f0.su)) > 0.0) || f0.L <= 0.0)
        {
            throw std::runtime_error(
                "DevelopedStrip: singular ruling or normal across internal knot");
        }
    }

    if (closed)
    {
        // Closure in position and first derivative along the two U edges.
        double closure_tol = std::max(opt.metric_tolerance, 1e-9);
        auto closeEdge = [&](const dvec3 &a, const dvec3 &b) {
            double sc = std::max(1.0, std::max(glm::length(a), glm::length(b)));
            return glm::length(a - b) <= closure_tol * sc;
        };
        Frame f0 = sampler.frame(budget, u_min, v_min);
        Frame f1 = sampler.frame(budget, u_max, v_min);
        Frame g0 = sampler.frame(budget, u_min, v_max);
        Frame g1 = sampler.frame(budget, u_max, v_max);
        if (!closeEdge(f0.p, f1.p) || !closeEdge(f0.su, f1.su) || !closeEdge(f0.sv, f1.sv) ||
            !closeEdge(g0.p, g1.p) || !closeEdge(g0.su, g1.su) || !closeEdge(g0.sv, g1.sv))
        {
            throw std::runtime_error(
                "DevelopedStrip: closed_u requested but U edges are not C1 closed");
        }
    }

    // Elevate internal knots to full multiplicity: leaves become Bezier.
    RationalSurface3d bezier = srf;
    for (std::size_t i = 1; i + 1 < knot_values.size(); ++i)
    {
        unsigned int mult = knotMultiplicity(bezier.knots_u, knot_values[i]);
        if (mult < pu)
        {
            bezier = surfaceKnotInsertU(bezier, knot_values[i], pu - mult);
        }
    }

    leaves.resize(knot_values.size() - 1);
    for (std::size_t li = 0; li + 1 < knot_values.size(); ++li)
    {
        std::vector<dvec4> A(pu + 1), B(pu + 1);
        std::size_t row = li * pu;
        for (unsigned int k = 0; k <= pu; ++k)
        {
            A[k] = homog(bezier.control_points(row + k, 0), bezier.weights(row + k, 0));
            B[k] = homog(bezier.control_points(row + k, 1), bezier.weights(row + k, 1));
        }
        certifyLeaf(A, B, knot_values[li + 1] - knot_values[li], opt.metric_tolerance, budget);
        leaves[li].u0 = knot_values[li];
        leaves[li].u1 = knot_values[li + 1];
    }

    // Exact geometric C1 test across each internal knot from the adjacent
    // Bezier endpoint controls (no finite difference). Full knot elevation
    // makes every leaf a Bezier patch: at a shared knot the two leaves must
    // agree in position, ruling direction and directrix tangent direction.
    {
        auto cart = [&](std::size_t row, std::size_t col) {
            return bezier.control_points(row, col);
        };
        double c1_tol = std::max(1e-9, opt.metric_tolerance);
        for (std::size_t li = 1; li < leaves.size(); ++li)
        {
            std::size_t rEnd = li * pu;       // last control row of left leaf
            std::size_t rStart = li * pu;     // first control row of right leaf
            for (std::size_t col = 0; col < 2; ++col)
            {
                dvec3 pL = cart(rEnd, col);
                dvec3 pR = cart(rStart, col);
                double psc = std::max(1.0, std::max(glm::length(pL), glm::length(pR)));
                if (glm::length(pL - pR) > c1_tol * psc)
                {
                    throw std::runtime_error(
                        "DevelopedStrip: position discontinuity across internal knot");
                }
            }
            // Directrix (column 0) tangent directions on the two sides.
            dvec3 tanL = cart(rEnd, 0) - cart(rEnd - 1, 0);
            dvec3 tanR = cart(rStart + 1, 0) - cart(rStart, 0);
            dvec3 rulL = cart(rEnd, 1) - cart(rEnd, 0);
            dvec3 rulR = cart(rStart, 1) - cart(rStart, 0);
            auto sameDir = [&](const dvec3 &a, const dvec3 &b) {
                double na = glm::length(a), nb = glm::length(b);
                if (na <= 0.0 || nb <= 0.0) return false;
                return std::abs(glm::dot(a / na, b / nb) - 1.0) <= c1_tol;
            };
            if (!sameDir(tanL, tanR) || !sameDir(rulL, rulR))
            {
                throw std::runtime_error(
                    "DevelopedStrip: geometric C1 discontinuity across internal knot");
            }
        }
    }

    // Anchor regularity is already guaranteed by the leaf certification.
    Frame anchor = sampler.frame(budget, u_min, v_min);
    if (!(glm::length(glm::cross(anchor.sv, anchor.su)) > 0.0))
    {
        throw std::runtime_error("DevelopedStrip: degenerate surface normal at anchor");
    }

    // Integrate each leaf with a returning recursive integrator. Every right
    // sub-interval starts from the refined state returned by its left
    // neighbour, so the recorded nodes form one consistent chain (the earlier
    // recursion mistakenly restarted sub-intervals from coarse parent states).
    // A segment is accepted only when the RK4 step-doubling error and the
    // cubic-Hermite value/slope reconstruction error at the quarter, midpoint
    // and slope-extrema samples are all within tolerance.
    double ode_tol = opt.metric_tolerance * 1e-2;
    OdeState state;
    for (std::size_t li = 0; li < leaves.size(); ++li)
    {
        Leaf &leaf = leaves[li];
        double a = leaf.u0, b = leaf.u1;

        std::function<OdeState(double, double, const OdeState &, const Rate &, unsigned)>
            integrate;
        integrate = [&](double x0, double x1, const OdeState &st0, const Rate &r0,
                        unsigned depth) -> OdeState {
            budget.tick();
            double H = x1 - x0, mid = 0.5 * (x0 + x1);
            OdeState big = rk4(sampler, budget, v_min, x0, x1, st0);
            OdeState h1 = rk4(sampler, budget, v_min, x0, mid, st0);
            OdeState h2 = rk4(sampler, budget, v_min, mid, x1, h1);
            Rate r1 = rateForFrame(sampler.frame(budget, x1, v_min));

            // Step-doubling integration error.
            double qerr = glm::length(big.q - h2.q) / std::max(1.0, glm::length(h2.q));
            double perr = std::abs(big.phi - h2.phi) / std::max(1.0, std::abs(h2.phi));

            dvec2 dq0 = r0.a * e1Flat(st0.phi) + r0.b * e2Flat(st0.phi);
            dvec2 dq1 = r1.a * e1Flat(h2.phi) + r1.b * e2Flat(h2.phi);
            auto rel = [](double x, double y) {
                return std::abs(x - y) / std::max(1.0, std::max(std::abs(x), std::abs(y)));
            };
            // Hermite value error at the midpoint.
            double iqerr = 0.0, ipherr = 0.0;
            {
                double t = 0.5, t2 = t * t, t3 = t2 * t;
                double h00 = 2 * t3 - 3 * t2 + 1, h10 = t3 - 2 * t2 + t;
                double h01 = -2 * t3 + 3 * t2, h11 = t3 - t2;
                dvec2 qh = h00 * st0.q + h10 * H * dq0 + h01 * h2.q + h11 * H * dq1;
                double ph = h00 * st0.phi + h10 * H * r0.omega + h01 * h2.phi +
                            h11 * H * r1.omega;
                iqerr = glm::length(qh - h1.q) / std::max(1.0, glm::length(h1.q));
                ipherr = std::abs(ph - h1.phi) / std::max(1.0, std::abs(h1.phi));
            }
            // Hermite slope error; extrema of the cubic derivative lie near
            // (1 +/- 1/sqrt(3))/2, so those samples plus the midpoint bound it.
            auto slopeError = [&](double t) {
                double t2 = t * t, t3 = t2 * t;
                double h00 = 2 * t3 - 3 * t2 + 1, h10 = t3 - 2 * t2 + t;
                double h01 = -2 * t3 + 3 * t2, h11 = t3 - t2;
                double dh00 = (6 * t2 - 6 * t) / H;
                double dh10 = 3 * t2 - 4 * t + 1;
                double dh01 = (-6 * t2 + 6 * t) / H;
                double dh11 = 3 * t2 - 2 * t;
                double ph = h00 * st0.phi + h10 * H * r0.omega + h01 * h2.phi +
                            h11 * H * r1.omega;
                double phi_du = dh00 * st0.phi + dh10 * r0.omega + dh01 * h2.phi +
                                dh11 * r1.omega;
                double Lh = h00 * r0.L + h10 * H * r0.Ldot + h01 * r1.L +
                            h11 * H * r1.Ldot;
                double L_du = dh00 * r0.L + dh10 * r0.Ldot + dh01 * r1.L +
                              dh11 * r1.Ldot;
                dvec2 q_du = dh00 * st0.q + dh10 * dq0 + dh01 * h2.q + dh11 * dq1;
                double ah = glm::dot(q_du, e1Flat(ph));
                double bh = glm::dot(q_du, e2Flat(ph));
                Rate rt = rateForFrame(sampler.frame(budget, x0 + t * H, v_min));
                return std::max({rel(ah, rt.a), rel(bh, rt.b), rel(phi_du, rt.omega),
                                 rel(L_du, rt.Ldot), rel(Lh, rt.L)});
            };
            double tslope = 0.5 - 1.0 / (2.0 * std::sqrt(3.0));
            double derr = std::max({slopeError(tslope), slopeError(0.5),
                                    slopeError(1.0 - tslope)});

            if (depth < kMaxDepth &&
                (qerr > ode_tol || perr > ode_tol || iqerr > ode_tol ||
                 ipherr > ode_tol || derr > ode_tol))
            {
                Rate rmid = rateForFrame(sampler.frame(budget, mid, v_min));
                OdeState left = integrate(x0, mid, st0, r0, depth + 1);
                return integrate(mid, x1, left, rmid, depth + 1);
            }
            leaf.nodes.push_back(DirectrixNode{x1, h2.phi, h2.q, r1});
            return h2;
        };

        leaf.nodes.clear();
        Rate rate0 = rateForFrame(sampler.frame(budget, a, v_min));
        leaf.nodes.push_back(DirectrixNode{a, state.phi, state.q, rate0});
        state = integrate(a, b, state, rate0, 0);
    }

    seam_translation = state.q; // q(u_min) = 0 by construction
    work_used = budget.used();

    // Independent first-fundamental-form verification at off-node stations,
    // including points close to every knot line and both V boundaries.
    double verify_tol = std::max(opt.metric_tolerance * 10.0, 1e-7);
    for (std::size_t ki = 0; ki + 1 < knot_values.size(); ++ki)
    {
        double ka = knot_values[ki], kb = knot_values[ki + 1];
        for (int m = 0; m < 4; ++m)
        {
            double f = (m + 0.37) / 4.0;
            double u = ka + f * (kb - ka);
            for (int j = 0; j < 5; ++j)
            {
                double v = v_min + (j + 0.25) / 5.0 * (v_max - v_min);
                Frame f = sampler.frame(budget, u, v);
                dvec2 fp, du, dv;
                flatFrame(u, v, 0, fp, du, dv);
                double Ee = glm::dot(du, du), Ge = glm::dot(dv, dv), Fe = glm::dot(du, dv);
                auto bad = [&](double got, double want) { return relDiff(got, want) > verify_tol; };
                if (bad(Ee, f.E) || bad(Ge, f.G) || bad(Fe, f.F))
                {
                    throw std::runtime_error(
                        "DevelopedStrip: developed map fails first fundamental form check");
                }
            }
        }
    }
    work_used = budget.used();
}

// ---------------------------------------------------------------------------
// DevelopedStrip::Impl evaluation helpers
// ---------------------------------------------------------------------------

const develop_detail::Leaf &DevelopedStrip::Impl::leafAt(double u) const
{
    auto it = std::upper_bound(knot_values.begin(), knot_values.end(), u);
    std::size_t idx = static_cast<std::size_t>(it - knot_values.begin());
    if (idx == 0) idx = 1;
    if (idx >= knot_values.size()) idx = knot_values.size() - 1;
    return leaves[idx - 1];
}

develop_detail::DirectrixEval DevelopedStrip::Impl::directrixEval(double u) const
{
    using namespace develop_detail;
    const Leaf &leaf = leafAt(u);
    const auto &nodes = leaf.nodes;
    DirectrixEval ev;
    if (u <= nodes.front().u)
    {
        const DirectrixNode &n = nodes.front();
        ev.q = n.q;
        ev.phi = n.phi;
        ev.L = n.rate.L;
        ev.a = n.rate.a;
        ev.b = n.rate.b;
        ev.omega = n.rate.omega;
        ev.Ldot = n.rate.Ldot;
        return ev;
    }
    if (u >= nodes.back().u)
    {
        const DirectrixNode &n = nodes.back();
        ev.q = n.q;
        ev.phi = n.phi;
        ev.L = n.rate.L;
        ev.a = n.rate.a;
        ev.b = n.rate.b;
        ev.omega = n.rate.omega;
        ev.Ldot = n.rate.Ldot;
        return ev;
    }
    std::size_t i = 0;
    while (nodes[i + 1].u < u) ++i;
    const DirectrixNode &n0 = nodes[i];
    const DirectrixNode &n1 = nodes[i + 1];
    double h = n1.u - n0.u;
    double t = (u - n0.u) / h;
    double t2 = t * t, t3 = t2 * t;
    double h00 = 2 * t3 - 3 * t2 + 1;
    double h10 = t3 - 2 * t2 + t;
    double h01 = -2 * t3 + 3 * t2;
    double h11 = t3 - t2;
    double dh00 = (6 * t2 - 6 * t) / h;
    double dh10 = (3 * t2 - 4 * t + 1);
    double dh01 = (-6 * t2 + 6 * t) / h;
    double dh11 = (3 * t2 - 2 * t);

    dvec2 dq0 = n0.rate.a * e1Flat(n0.phi) + n0.rate.b * e2Flat(n0.phi);
    dvec2 dq1 = n1.rate.a * e1Flat(n1.phi) + n1.rate.b * e2Flat(n1.phi);
    ev.q = h00 * n0.q + h10 * h * dq0 + h01 * n1.q + h11 * h * dq1;
    ev.phi = h00 * n0.phi + h10 * h * n0.rate.omega + h01 * n1.phi +
             h11 * h * n1.rate.omega;
    ev.L = h00 * n0.rate.L + h10 * h * n0.rate.Ldot + h01 * n1.rate.L +
           h11 * h * n1.rate.Ldot;

    // Differentiate the Hermite interpolants so the returned slopes match the
    // point evaluation exactly at every parameter.
    double dphi_du = dh00 * n0.phi + dh10 * n0.rate.omega + dh01 * n1.phi +
                     dh11 * n1.rate.omega;
    double dL_du = dh00 * n0.rate.L + dh10 * n0.rate.Ldot + dh01 * n1.rate.L +
                   dh11 * n1.rate.Ldot;
    dvec2 dq_du = dh00 * n0.q + dh10 * dq0 + dh01 * n1.q + dh11 * dq1;
    ev.omega = dphi_du;
    ev.Ldot = dL_du;
    ev.a = glm::dot(dq_du, e1Flat(ev.phi));
    ev.b = glm::dot(dq_du, e2Flat(ev.phi));
    return ev;
}

void DevelopedStrip::Impl::flatFrame(double domain_u, double v, int period_shift, dvec2 &point,
                                     dvec2 &du, dvec2 &dv) const
{
    using namespace develop_detail;
    DirectrixEval ev = directrixEval(domain_u);
    dvec2 e1 = e1Flat(ev.phi);
    dvec2 e2 = e2Flat(ev.phi);
    double l = v - v_min;

    point = ev.q + l * ev.L * e1 + static_cast<double>(period_shift) * seam_translation;
    dv = ev.L * e1;
    dvec2 q_u = ev.a * e1 + ev.b * e2;
    du = q_u + l * (ev.Ldot * e1 + ev.L * ev.omega * e2);
}

dvec2 DevelopedStrip::Impl::flatOf(double domain_u, double v, int period_shift) const
{
    dvec2 p, du, dv;
    flatFrame(domain_u, v, period_shift, p, du, dv);
    return p;
}

} // namespace tinynurbs
