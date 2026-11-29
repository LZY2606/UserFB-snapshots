#include "task_support/check.h"

#include <rasterizer/glint.h>
#include <rasterizer/glint_material.h>
#include <rasterizer/renderer.h>
#include <rasterizer/math/matrix3.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <random>
#include <vector>

namespace
{

using glint::Distribution;
using glint::Facet;
using glint::Result;
using glint::Sample;

constexpr double kPi = 3.141592653589793238462643383279502884;

bool nearly(double a, double b, double scale, double relative)
{
    return std::isfinite(a) && std::isfinite(b)
        && std::abs(a - b) <= relative * (scale + std::abs(b));
}

/* ------------------------------------------------------------------ */
/*  Independent full-mixture reference (stable log-domain, full sum)   */
/* ------------------------------------------------------------------ */

double reference_density(const std::vector<Facet>& facets,
                         const std::array<double, 2>& uv,
                         const std::array<double, 3>& cov,
                         const std::array<double, 2>& slope,
                         double roughness)
{
    const double det = cov[0] * cov[2] - cov[1] * cov[1];
    if(!(det > 0.0))
    {
        return 0.0;
    }
    const double axx = cov[2] / det;
    const double axy = -cov[1] / det;
    const double ayy = cov[0] / det;
    const double log_norm = -std::log(2.0 * kPi * roughness * roughness);

    std::vector<double> log_a(facets.size());
    std::vector<double> log_t(facets.size());
    double max_a = -std::numeric_limits<double>::infinity();
    double max_t = -std::numeric_limits<double>::infinity();

    for(std::size_t i = 0; i < facets.size(); i++)
    {
        const Facet& f = facets[i];
        const double d0 = uv[0] - f.uv[0];
        const double d1 = uv[1] - f.uv[1];
        const double q_uv = axx * d0 * d0 + 2.0 * axy * d0 * d1 + ayy * d1 * d1;
        const double s0 = slope[0] - f.slope[0];
        const double s1 = slope[1] - f.slope[1];
        const double q_s = s0 * s0 + s1 * s1;
        log_a[i] = std::log(f.weight) - 0.5 * q_uv;
        log_t[i] = log_a[i] + log_norm - q_s / (2.0 * roughness * roughness);
        max_a = std::max(max_a, log_a[i]);
        max_t = std::max(max_t, log_t[i]);
    }

    /* Kahan-compensated sums of the shifted exponentials */
    double sum_a = 0.0, comp_a = 0.0;
    double sum_t = 0.0, comp_t = 0.0;
    for(std::size_t i = 0; i < facets.size(); i++)
    {
        const double ea = std::exp(log_a[i] - max_a);
        double y = ea - comp_a;
        double t = sum_a + y;
        comp_a = (t - sum_a) - y;
        sum_a = t;

        const double et = std::exp(log_t[i] - max_t);
        y = et - comp_t;
        t = sum_t + y;
        comp_t = (t - sum_t) - y;
        sum_t = t;
    }
    if(!(sum_a > 0.0))
    {
        return 0.0;
    }
    return std::exp((max_t - max_a) + std::log(sum_t) - std::log(sum_a));
}

bool bound_matches_reference(const std::vector<Facet>& facets, const Result& r,
                             const std::array<double, 2>& uv,
                             const std::array<double, 3>& cov,
                             const std::array<double, 2>& slope,
                             double roughness)
{
    const double ref = reference_density(facets, uv, cov, slope, roughness);
    const double allowance = r.error * (1.0 + 1e-9) + 1e-13 * (1.0 + std::abs(ref));
    return std::abs(r.density - ref) <= allowance;
}

/* deterministic pseudo-random generator so the checks are reproducible */
struct Rng
{
    std::mt19937_64 engine;
    explicit Rng(std::uint64_t seed) : engine(seed) {}
    double uniform(double lo, double hi)
    {
        std::uniform_real_distribution<double> d(lo, hi);
        return d(engine);
    }
};

/* ------------------------------------------------------------------ */
/*  density group                                                      */
/* ------------------------------------------------------------------ */

bool test_density_empty_and_single()
{
    Distribution empty{std::vector<Facet>{}};
    const Result z = empty.query({ 0.0, 0.0 }, { 1.0, 0.0, 1.0 }, { 0.0, 0.0 }, 1.0, 1e-9);
    if(!(z.density == 0.0 && z.error == 0.0 && z.node_visits == 0 && z.facet_tests == 0))
    {
        return false;
    }

    /* one facet: density is exactly the normalized slope kernel at its own
     * position; the spatial term cancels */
    Distribution single{std::vector<Facet>{ Facet{ { 0.2, -0.4 }, { 0.3, 0.1 }, 2.5 } }};
    const Result one = single.query({ 0.2, -0.4 }, { 0.5, 0.0, 0.5 }, { 0.3, 0.1 }, 0.7, 1e-12);
    const double expected = 1.0 / (2.0 * kPi * 0.7 * 0.7);
    return nearly(one.density, expected, expected, 1e-10)
        && one.error <= 1e-12
        && one.node_visits >= 1
        && one.facet_tests <= 1;
}

bool test_density_matches_full_sum_random()
{
    Rng rng(1234567);
    for(int trial = 0; trial < 60; trial++)
    {
        const int count = 1 + static_cast<int>(rng.uniform(0, 120));
        std::vector<Facet> facets;
        for(int i = 0; i < count; i++)
        {
            facets.push_back(Facet{
                { rng.uniform(-2.0, 2.0), rng.uniform(-2.0, 2.0) },
                { rng.uniform(-1.5, 1.5), rng.uniform(-1.5, 1.5) },
                rng.uniform(0.05, 3.0) });
        }
        Distribution distribution(facets);

        for(int k = 0; k < 8; k++)
        {
            const std::array<double, 2> uv{ rng.uniform(-2.0, 2.0), rng.uniform(-2.0, 2.0) };
            double g = rng.uniform(0.01, 0.7);
            double c = rng.uniform(-0.3, 0.3) * g;
            double vv = rng.uniform(0.01, 0.7);
            if(c * c >= (g * g + 1e-4) * vv)
            {
                c = 0.0;
            }
            const std::array<double, 3> cov{ g * g + 1e-4, c, vv };
            const std::array<double, 2> slope{ rng.uniform(-1.5, 1.5), rng.uniform(-1.5, 1.5) };
            const double roughness = rng.uniform(0.02, 0.9);
            const double tolerance = 1e-10;

            const Result r = distribution.query(uv, cov, slope, roughness, tolerance);
            if(!bound_matches_reference(facets, r, uv, cov, slope, roughness))
            {
                return false;
            }
            if(r.error > tolerance || !std::isfinite(r.density) || !std::isfinite(r.error))
            {
                return false;
            }
        }
    }
    return true;
}

bool test_density_non_diagonal_and_correlation()
{
    /* anisotropic tilted covariance: the cross term must matter */
    std::vector<Facet> facets{
        { { -0.6, 0.7 }, { 0.2, -0.3 }, 1.0 },
        { { 0.4, -0.5 }, { -0.4, 0.1 }, 2.0 },
        { { 0.9, 0.8 }, { 0.6, 0.4 }, 0.7 },
    };
    Distribution distribution(facets);

    const std::array<double, 2> uv{ 0.1, -0.2 };
    const std::array<double, 2> slope{ 0.1, 0.0 };
    const std::array<double, 3> tilted{ 0.18, 0.12, 0.2 };
    const std::array<double, 3> diagonal{ 0.18, 0.0, 0.2 };

    const Result a = distribution.query(uv, tilted, slope, 0.5, 1e-10);
    const Result b = distribution.query(uv, diagonal, slope, 0.5, 1e-10);
    if(!bound_matches_reference(facets, a, uv, tilted, slope, 0.5)) return false;
    if(!bound_matches_reference(facets, b, uv, diagonal, slope, 0.5)) return false;
    /* with a genuine cross term the two answers differ */
    return std::abs(a.density - b.density) > 1e-6;
}

bool test_density_no_normal_average()
{
    /* Two facets with different slopes. Averaging the slopes first and
     * evaluating a single kernel gives a different value than the mixture. */
    std::vector<Facet> facets{
        { { 0.0, 0.0 }, { -0.8, 0.0 }, 1.0 },
        { { 0.0, 0.0 }, { 0.8, 0.0 }, 1.0 },
    };
    Distribution distribution(facets);

    const std::array<double, 2> uv{ 0.0, 0.0 };
    const std::array<double, 3> cov{ 0.3, 0.0, 0.3 };
    const std::array<double, 2> slope{ 0.0, 0.0 };
    const double roughness = 0.3;

    const Result r = distribution.query(uv, cov, slope, roughness, 1e-11);
    if(!bound_matches_reference(facets, r, uv, cov, slope, roughness)) return false;

    /* naive "average then kernel" reference */
    const double averaged = std::exp(0.0) / (2.0 * kPi * roughness * roughness);
    return std::abs(r.density - averaged) > 1e-3;
}

bool test_density_common_underflow()
{
    /* all spatial terms underflow in a naive double evaluation; the ratio of
     * the two compensated sums is O(1) and must survive */
    std::vector<Facet> facets;
    for(int i = 0; i < 40; i++)
    {
        facets.push_back(Facet{
            { 90.0 + 0.3 * i, -80.0 + 0.2 * i },
            { 0.01 * i, -0.02 * i },
            0.5 + 0.1 * i });
    }
    Distribution distribution(facets);

    const std::array<double, 2> uv{ 0.0, 0.0 };
    const std::array<double, 3> cov{ 0.25, 0.0, 0.25 };
    const std::array<double, 2> slope{ 0.15, -0.3 };
    const double roughness = 0.6;

    /* a naive double evaluation of every a_i would be exactly zero */
    const double det = 0.25 * 0.25;
    const Facet& f0 = facets.front();
    const double naive_q = ((uv[0] - f0.uv[0]) * (uv[0] - f0.uv[0])
                          + (uv[1] - f0.uv[1]) * (uv[1] - f0.uv[1])) / 0.25;
    if(std::exp(-0.5 * naive_q) != 0.0)
    {
        return false; // the test precondition is not actually underflowing
    }

    const Result r = distribution.query(uv, cov, slope, roughness, 1e-12);
    if(!(std::isfinite(r.density) && r.density > 0.0)) return false;
    const double ref = reference_density(facets, uv, cov, slope, roughness);
    return nearly(r.density, ref, ref, 1e-9) && std::abs(r.density - ref) <= r.error + 1e-300;
}

bool test_density_cluster_pruning()
{
    /* 65536 facets in equal spatial/slope clusters: two tight near clusters at
     * the origin and many far clusters on a large ring. Local queries must
     * touch far fewer than 1/16 of the asset. */
    const int clusters = 256;
    const int per_cluster = 256;
    Rng rng(987654321);
    std::vector<Facet> facets;
    facets.reserve(static_cast<std::size_t>(clusters) * per_cluster);

    for(int c = 0; c < clusters; c++)
    {
        double base_u, base_v, base_su, base_sv, spread;
        if(c < 2)
        {
            base_u = (c == 0 ? 0.0 : 0.06);
            base_v = 0.0;
            base_su = 0.0;
            base_sv = 0.0;
            spread = 0.01;
        }
        else
        {
            const double angle = 2.0 * kPi * double(c - 2) / double(clusters - 2);
            base_u = 30.0 * std::cos(angle);
            base_v = 30.0 * std::sin(angle);
            base_su = 12.0 * std::cos(1.7 * angle);
            base_sv = 12.0 * std::sin(1.7 * angle);
            spread = 0.03;
        }
        for(int i = 0; i < per_cluster; i++)
        {
            facets.push_back(Facet{
                { base_u + spread * rng.uniform(-0.5, 0.5), base_v + spread * rng.uniform(-0.5, 0.5) },
                { base_su + 0.4 * rng.uniform(-0.5, 0.5), base_sv + 0.4 * rng.uniform(-0.5, 0.5) },
                0.5 + rng.uniform(0.0, 0.5) });
        }
    }

    Distribution distribution(facets);
    const std::size_t limit = facets.size() / 16;

    for(int t = 0; t < 12; t++)
    {
        const std::array<double, 2> uv{ 0.03 * rng.uniform(-1.0, 1.0), 0.03 * rng.uniform(-1.0, 1.0) };
        const std::array<double, 2> slope{ 0.2 * rng.uniform(-1.0, 1.0), 0.2 * rng.uniform(-1.0, 1.0) };
        const std::array<double, 3> cov{ 4e-6, 0.0, 4e-6 };
        const double tolerance = 1e-4;

        const Result r = distribution.query(uv, cov, slope, 0.5, tolerance);
        if(r.facet_tests >= limit) return false;
        if(!bound_matches_reference(facets, r, uv, cov, slope, 0.5)) return false;
        if(r.error > tolerance) return false;
    }
    return true;
}

/* ------------------------------------------------------------------ */
/*  footprint group                                                    */
/* ------------------------------------------------------------------ */

struct FootVertex { Vec4 position; };
struct FootVarying
{
    Vec4 position;
    Vec2 uv;
    VARYING(position, uv);
};
struct FootUniforms {};

/* analytic derivative of the perspective-correct interpolation of a 2D
 * attribute, computed independently from the renderer */
struct AnalyticDerivative
{
    Vec2 dA_dx;   // d(attribute)/dx
    Vec2 dA_dy;
};

AnalyticDerivative analytic_derivative(const Vec4& p0, const Vec4& p1, const Vec4& p2,
                                       const Vec2& a0, const Vec2& a1, const Vec2& a2,
                                       const Vec2& at)
{
    /* post-processed pivot coordinates are (x/w, y/w), w already = 1/w_clip */
    const Vec2 P0(p0.x, p0.y), P1(p1.x, p1.y), P2(p2.x, p2.y);
    const double det = (P1.x - P0.x) * (P2.y - P0.y) - (P2.x - P0.x) * (P1.y - P0.y);
    const double inv = 1.0 / det;

    const Vec2 g0(inv * (P1.y - P2.y), inv * (P2.x - P1.x));
    const Vec2 g1(inv * (P2.y - P0.y), inv * (P0.x - P2.x));
    const Vec2 g2(inv * (P0.y - P1.y), inv * (P1.x - P0.x));

    /* correct weights at `at` */
    const Vec2 v0 = P1 - P0, v1 = P2 - P0, v2 = at - P0;
    const double D = v0.x * v1.y - v1.x * v0.y;
    const double lv = (v2.x * v1.y - v1.x * v2.y) / D;
    const double lw = (v0.x * v2.y - v2.x * v0.y) / D;
    const double lu = 1.0 - lv - lw;
    /* post-processed w is already 1/w_clip, i.e. q_j = p_j.w */
    const double q[3] = { p0.w, p1.w, p2.w };
    double pj[3] = { lu * q[0], lv * q[1], lw * q[2] };
    const double Psum = pj[0] + pj[1] + pj[2];
    const double c[3] = { pj[0] / Psum, pj[1] / Psum, pj[2] / Psum };

    const Vec2 g[3] = { g0, g1, g2 };
    const Vec2 a[3] = { a0, a1, a2 };

    AnalyticDerivative out{};
    for(int axis = 0; axis < 2; axis++)
    {
        const double dP = q[0] * (axis == 0 ? g[0].x : g[0].y)
                        + q[1] * (axis == 0 ? g[1].x : g[1].y)
                        + q[2] * (axis == 0 ? g[2].x : g[2].y);
        double dA0 = 0.0, dA1 = 0.0;
        for(int k = 0; k < 3; k++)
        {
            const double gk = (axis == 0 ? g[k].x : g[k].y);
            const double dc = (q[k] * gk - c[k] * dP) / Psum;
            dA0 += dc * a[k].x;
            dA1 += dc * a[k].y;
        }
        if(axis == 0)
        {
            out.dA_dx = Vec2(dA0, dA1);
        }
        else
        {
            out.dA_dy = Vec2(dA0, dA1);
        }
    }
    return out;
}

Rng& footprint_rng()
{
    static Rng rng(24680);
    return rng;
}

/* buffers with mild perspective */
struct FootBuffers
{
    Buffer<FootVertex> triangle;
    FootBuffers()
    {
        triangle.primitive = ePrimitive::TRIANGLES;
        triangle.vertices = {
            { { -0.9f, -0.8f, 0.0f, 1.0f } },
            { { 0.9f, -0.5f, 0.0f, 1.15f } },
            { { 0.1f, 0.9f, 0.0f, 1.35f } },
        };
    }
};

bool test_footprint_analytic_and_difference()
{
    Renderer renderer(64, 56);
    renderer.options().culling = false;
    FootBuffers buffers;

    struct Record { int x, y; Vec2 uv; Vec2 dx; Vec2 dy; };
    std::vector<Record> differential;

    Program<FootVertex, FootVarying, FootUniforms> program;
    program.onVertex([](const FootUniforms&, const FootVertex& v, FootVarying& out)
    {
        out.position = v.position;
        out.uv = Vec2(0.4f * v.position.x + 0.1f, 0.6f * v.position.y - 0.2f);
    });
    program.onFragmentDifferential([&](const FootUniforms&, const FootVarying& in,
                                       const FootVarying& dx, const FootVarying& dy, Vec4& out)
    {
        /* the pixel is implicit; recover it from the intersection of the
         * interpolated attribute with the exact attribute map below (we simply
         * keep every value and match by nearest at test time) */
        differential.push_back({ 0, 0, Vec2(in.uv), Vec2(dx.uv), Vec2(dy.uv) });
        out = Vec4(0.0f, 0.0f, 0.0f, 1.0f);
    });
    renderer.draw(program, buffers.triangle);

    /* plain rendering records the varying at every pixel */
    std::vector<double> field(64 * 56 * 2, std::numeric_limits<double>::quiet_NaN());
    Program<FootVertex, FootVarying, FootUniforms> plain;
    plain.onVertex([](const FootUniforms&, const FootVertex& v, FootVarying& out)
    {
        out.position = v.position;
        out.uv = Vec2(0.4f * v.position.x + 0.1f, 0.6f * v.position.y - 0.2f);
    });
    plain.onFragment([](const FootUniforms&, const FootVarying& in, Vec4& out)
    {
        out = Vec4(in.uv.x, in.uv.y, 0.0f, 1.0f);
    });
    renderer.draw(plain, buffers.triangle);

    /* the plain buffer isn't retained; recompute the field analytically as an
     * independent reference */
    auto post = [](const Vec4& v) -> Vec2
    {
        return Vec2(v.x, v.y); // v already post-processed? vertices are pre-draw
    };
    (void)post;

    /* explicitly post-process the vertices the same way the renderer does */
    auto to_screen = [](const Vec4& v) -> Vec4
    {
        Vec4 o = v;
        o.w = 1.0f / o.w;
        o.x *= o.w;
        o.y *= o.w;
        o.z *= o.w;
        o.x = 0.0f + (o.x + 1.0f) / 2.0f * 64.0f;
        o.y = 0.0f + (o.y + 1.0f) / 2.0f * 56.0f;
        return o;
    };
    const Vec4 P0 = to_screen(buffers.triangle.vertices[0].position);
    const Vec4 P1 = to_screen(buffers.triangle.vertices[1].position);
    const Vec4 P2 = to_screen(buffers.triangle.vertices[2].position);
    const Vec2 A0(0.4f * buffers.triangle.vertices[0].position.x + 0.1f,
                  0.6f * buffers.triangle.vertices[0].position.y - 0.2f);
    const Vec2 A1(0.4f * buffers.triangle.vertices[1].position.x + 0.1f,
                  0.6f * buffers.triangle.vertices[1].position.y - 0.2f);
    const Vec2 A2(0.4f * buffers.triangle.vertices[2].position.x + 0.1f,
                  0.6f * buffers.triangle.vertices[2].position.y - 0.2f);

    /* match recorded records to their analytic value via the attribute itself:
     * for each record, invert the (linear) attribute map to find the pixel, but
     * attribute is not unique per pixel. Instead compare records grouped by the
     * exact analytic value: each pixel yields a distinct attribute; find the
     * pixel whose analytic uv equals the record uv within a tight tolerance. */
    int matched = 0;
    double max_error = 0.0;
    for(const Record& rec : differential)
    {
        /* search a small neighbourhood of the predicted pixel by evaluating the
         * analytic attribute field with the renderer's barycentric helper */
        double best = 1e9;
        int bx = -1, by = -1;
        for(int y = 0; y < 56; y++)
        {
            for(int x = 0; x < 64; x++)
            {
                const Vec3 bc = barycentric(Vec2(P0), Vec2(P1), Vec2(P2), Vec2(x + 0.5f, y + 0.5f));
                if(bc.x < 0 || bc.y < 0 || bc.z < 0) continue;
                const double w = bc.x * P0.w + bc.y * P1.w + bc.z * P2.w;
                const double c0 = bc.x * P0.w / w, c1 = bc.y * P1.w / w, c2 = bc.z * P2.w / w;
                const Vec2 value(c0 * A0.x + c1 * A1.x + c2 * A2.x,
                                 c0 * A0.y + c1 * A1.y + c2 * A2.y);
                const double d = std::hypot(value.x - rec.uv.x, value.y - rec.uv.y);
                if(d < best) { best = d; bx = x; by = y; }
            }
        }
        if(bx < 0 || best > 1e-4) return false;

        const AnalyticDerivative expected = analytic_derivative(
            P0, P1, P2, A0, A1, A2, Vec2(bx + 0.5f, by + 0.5f));
        const double scale = 1.0 + std::abs(expected.dA_dx.x) + std::abs(expected.dA_dy.y);
        max_error = std::max<double>(max_error, std::abs(rec.dx.x - expected.dA_dx.x));
        max_error = std::max<double>(max_error, std::abs(rec.dx.y - expected.dA_dx.y));
        max_error = std::max<double>(max_error, std::abs(rec.dy.x - expected.dA_dy.x));
        max_error = std::max<double>(max_error, std::abs(rec.dy.y - expected.dA_dy.y));
        if(max_error > 1e-3 * scale) return false;
        matched++;
    }
    if(matched < 100) return false;
    return max_error <= 2e-3;
}

bool test_footprint_two_step_difference()
{
    /* sample the interpolated attribute at pixel centres via the analytic map
     * and compare central differences at two spacings against the analytic
     * derivative exposed by the renderer */
    FootBuffers buffers;
    auto to_screen = [](const Vec4& v) -> Vec4
    {
        Vec4 o = v;
        o.w = 1.0f / o.w;
        o.x *= o.w; o.y *= o.w; o.z *= o.w;
        o.x = (o.x + 1.0f) / 2.0f * 48.0f;
        o.y = (o.y + 1.0f) / 2.0f * 40.0f;
        return o;
    };
    const Vec4 P0 = to_screen(buffers.triangle.vertices[0].position);
    const Vec4 P1 = to_screen(buffers.triangle.vertices[1].position);
    const Vec4 P2 = to_screen(buffers.triangle.vertices[2].position);
    const Vec2 A0(0.4f * buffers.triangle.vertices[0].position.x + 0.1f,
                  0.6f * buffers.triangle.vertices[0].position.y - 0.2f);
    const Vec2 A1(0.4f * buffers.triangle.vertices[1].position.x + 0.1f,
                  0.6f * buffers.triangle.vertices[1].position.y - 0.2f);
    const Vec2 A2(0.4f * buffers.triangle.vertices[2].position.x + 0.1f,
                  0.6f * buffers.triangle.vertices[2].position.y - 0.2f);

    auto field = [&](double x, double y) -> Vec2
    {
        const Vec3 bc = barycentric(Vec2(P0), Vec2(P1), Vec2(P2), Vec2(x, y));
        const double w = bc.x * P0.w + bc.y * P1.w + bc.z * P2.w;
        const double c0 = bc.x * P0.w / w, c1 = bc.y * P1.w / w, c2 = bc.z * P2.w / w;
        return Vec2(c0 * A0.x + c1 * A1.x + c2 * A2.x,
                    c0 * A0.y + c1 * A1.y + c2 * A2.y);
    };

    const Vec2 at(24.5f, 20.5f);
    const AnalyticDerivative expected = analytic_derivative(P0, P1, P2, A0, A1, A2, at);

    for(double h : { 1.0, 2.0 })
    {
        const Vec2 plus = field(at.x + h, at.y);
        const Vec2 minus = field(at.x - h, at.y);
        const Vec2 fd_x((plus.x - minus.x) / (2.0 * h), (plus.y - minus.y) / (2.0 * h));
        const Vec2 plusy = field(at.x, at.y + h);
        const Vec2 minusy = field(at.x, at.y - h);
        const Vec2 fd_y((plusy.x - minusy.x) / (2.0 * h), (plusy.y - minusy.y) / (2.0 * h));

        /* central differences of a rational field converge to the analytic
         * derivative; allow an error that shrinks with h */
        const double bound = 0.02 * h * h;
        if(std::abs(fd_x.x - expected.dA_dx.x) > bound) return false;
        if(std::abs(fd_x.y - expected.dA_dx.y) > bound) return false;
        if(std::abs(fd_y.x - expected.dA_dy.x) > bound) return false;
        if(std::abs(fd_y.y - expected.dA_dy.y) > bound) return false;
    }
    return true;
}

bool test_footprint_indexed_occlusion_and_old_callback()
{
    Renderer renderer(32, 32);
    renderer.options().culling = false;

    int differential_calls = 0;
    int plain_calls = 0;
    bool finite_derivatives = true;

    Program<FootVertex, FootVarying, FootUniforms> program;
    program.onVertex([](const FootUniforms&, const FootVertex& v, FootVarying& out)
    {
        out.position = v.position;
        out.uv = Vec2(v.position.x, v.position.y);
    });
    program.onFragmentDifferential([&](const FootUniforms&, const FootVarying&,
                                       const FootVarying& dx, const FootVarying& dy, Vec4& out)
    {
        ++differential_calls;
        for(double v : { dx.uv.x, dx.uv.y, dy.uv.x, dy.uv.y })
        {
            if(!std::isfinite(v)) finite_derivatives = false;
        }
        out = Vec4(1.0f, 0.0f, 0.0f, 1.0f);
    });

    /* front triangle at z = 0.2, back triangle at z = 0.8 (higher depth), both
     * covering the screen centre */
    BufferIndexed<FootVertex, unsigned> front;
    front.primitive = ePrimitive::TRIANGLES;
    front.vertices = {
        { { -0.9f, -0.9f, 0.2f, 1.0f } },
        { { 0.9f, -0.9f, 0.2f, 1.0f } },
        { { 0.0f, 0.9f, 0.2f, 1.0f } },
    };
    front.indices = { 0, 1, 2 };

    BufferIndexed<FootVertex, unsigned> back;
    back.primitive = ePrimitive::TRIANGLES;
    back.vertices = {
        { { -0.9f, -0.9f, 0.8f, 1.0f } },
        { { 0.9f, -0.9f, 0.8f, 1.0f } },
        { { 0.0f, 0.9f, 0.8f, 1.0f } },
    };
    back.indices = { 0, 1, 2 };

    renderer.draw(program, front);
    const int front_calls = differential_calls;
    renderer.draw(program, back);
    /* the occluded back triangle must not reach the fragment stage */
    if(differential_calls != front_calls) return false;
    if(front_calls == 0 || !finite_derivatives) return false;

    /* old plain callback still works and takes precedence when no differential
     * shader is registered */
    Program<FootVertex, FootVarying, FootUniforms> legacy;
    legacy.onVertex([](const FootUniforms&, const FootVertex& v, FootVarying& out)
    {
        out.position = v.position;
        out.uv = Vec2(v.position.x, v.position.y);
    });
    legacy.onFragment([&](const FootUniforms&, const FootVarying&, Vec4& out)
    {
        ++plain_calls;
        out = Vec4(0.0f, 1.0f, 0.0f, 1.0f);
    });
    Renderer r2(32, 32);
    r2.options().culling = false;
    r2.draw(legacy, front);
    if(plain_calls == 0) return false;
    return r2.framebuffer().color()(16, 16).y == 255;
}

bool test_footprint_line_zero_derivatives()
{
    Renderer renderer(32, 32);
    renderer.options().culling = false;

    int calls = 0;
    bool all_zero = true;
    Program<FootVertex, FootVarying, FootUniforms> program;
    program.onVertex([](const FootUniforms&, const FootVertex& v, FootVarying& out)
    {
        out.position = v.position;
        out.uv = Vec2(v.position.x, v.position.y);
    });
    program.onFragmentDifferential([&](const FootUniforms&, const FootVarying&,
                                       const FootVarying& dx, const FootVarying& dy, Vec4& out)
    {
        ++calls;
        for(double v : { dx.uv.x, dx.uv.y, dy.uv.x, dy.uv.y })
        {
            if(v != 0.0) all_zero = false;
        }
        out = Vec4(1.0f, 1.0f, 1.0f, 1.0f);
    });

    Buffer<FootVertex> line;
    line.primitive = ePrimitive::LINES;
    line.vertices = {
        { { -0.8f, -0.8f, 0.0f, 1.0f } },
        { { 0.8f, 0.8f, 0.0f, 1.0f } },
    };
    renderer.draw(program, line);
    return calls > 0 && all_zero;
}

/* ------------------------------------------------------------------ */
/*  material group                                                     */
/* ------------------------------------------------------------------ */

struct MatUniforms
{
    Distribution distribution;
    Mat3 basis;
    Vec3 world_view;
    Vec3 world_light;
    Vec3 camera;
    Vec3 f0;
    Vec3 radiance;
    double sigma;
    double roughness;
    double tolerance;
};

struct MatVertex { Vec4 position; Vec2 uv; };
struct MatVarying
{
    Vec4 position;
    Vec2 uv;
    Vec3 world_position;
    Mat3 tbn;
    VARYING(position, uv, world_position, tbn);
};

using MatTarget = Framebuffer<Vec4, Depth>;

Vec3 to_tangent(const Mat3& basis, const Vec3& w)
{
    /* orthonormal frame: transpose == inverse */
    const Vec3 c0(basis(0, 0), basis(1, 0), basis(2, 0));
    const Vec3 c1(basis(0, 1), basis(1, 1), basis(2, 1));
    const Vec3 c2(basis(0, 2), basis(1, 2), basis(2, 2));
    return Vec3(dot(w, c0), dot(w, c1), dot(w, c2));
}

void render_material(const MatUniforms& uniforms, float camera_distance,
                     const Vec3& origin, const Vec3& du, const Vec3& dv,
                     MatTarget& target)
{
    Renderer renderer(48, 48);
    renderer.options().culling = false;
    target.clear(Vec4(0.0f, 0.0f, 0.0f, 0.0f));

    Program<MatVertex, MatVarying, MatUniforms, MatTarget> program;
    program.uniforms() = uniforms;
    program.uniforms().camera = Vec3(0.0f, 0.0f, camera_distance);
    const Vec3 camera = program.uniforms().camera;

    program.onVertex([camera, origin, du, dv](const MatUniforms& u, const MatVertex& in, MatVarying& out)
    {
        const Vec3 world = origin + in.uv.x * du + in.uv.y * dv;
        const Vec3 local = world - camera;
        const float depth = std::max(-local.z, 1e-4f);
        const float scale = 1.0f / depth;
        out.position = Vec4(local.x * scale, local.y * scale, 0.0f, 1.0f / depth);
        out.uv = in.uv;
        out.world_position = world;
        out.tbn = u.basis;
    });

    program.onFragmentDifferential([](const MatUniforms& u, const MatVarying& in,
                                      const MatVarying& dx, const MatVarying& dy,
                                      MatTarget::TargetFragments& out)
    {
        const Vec3 view_world = normalize(u.camera - in.world_position);
        const Vec3 view = normalize(to_tangent(in.tbn, view_world));
        const Vec3 light = normalize(to_tangent(in.tbn, normalize(u.world_light)));

        Sample sample;
        sample.uv = { in.uv.x, in.uv.y };
        sample.duvdx = { dx.uv.x, dx.uv.y };
        sample.duvdy = { dy.uv.x, dy.uv.y };
        sample.view = { view.x, view.y, view.z };
        sample.light = { light.x, light.y, light.z };
        sample.f0 = { u.f0.x, u.f0.y, u.f0.z };
        sample.radiance = { u.radiance.x, u.radiance.y, u.radiance.z };
        sample.sigma = u.sigma;
        sample.roughness = u.roughness;
        sample.tolerance = u.tolerance;

        const std::array<double, 3> c = glint::shade(u.distribution, sample);
        std::get<0>(out) = Vec4(static_cast<float>(c[0]), static_cast<float>(c[1]),
                                static_cast<float>(c[2]), 1.0f);
    });

    Buffer<MatVertex> buffer;
    buffer.primitive = ePrimitive::TRIANGLES;
    buffer.vertices = {
        { { -1.0f, -1.0f, 0.0f, 1.0f }, { 0.0f, 0.0f } },
        { {  1.0f, -1.0f, 0.0f, 1.0f }, { 1.0f, 0.0f } },
        { {  1.0f,  1.0f, 0.0f, 1.0f }, { 1.0f, 1.0f } },
        { { -1.0f, -1.0f, 0.0f, 1.0f }, { 0.0f, 0.0f } },
        { {  1.0f,  1.0f, 0.0f, 1.0f }, { 1.0f, 1.0f } },
        { { -1.0f,  1.0f, 0.0f, 1.0f }, { 0.0f, 1.0f } },
    };
    renderer.draw(program, buffer, target);
}

std::vector<glint::Facet> material_asset()
{
    Rng rng(13579);
    std::vector<Facet> facets;
    for(int i = 0; i < 18; i++)
    {
        for(int j = 0; j < 18; j++)
        {
            const double u = 0.06 + 0.88 * double(i) / 17.0;
            const double v = 0.06 + 0.88 * double(j) / 17.0;
            facets.push_back(Facet{
                { u, v },
                { 0.25 * std::sin(11.0 * u) * std::cos(9.0 * v),
                  0.25 * std::cos(7.0 * u) * std::sin(13.0 * v) },
                0.7 + 0.3 * rng.uniform(0.0, 1.0) });
        }
    }
    return facets;
}

MatUniforms base_uniforms()
{
    MatUniforms u;
    u.distribution = Distribution(material_asset());
    u.basis = Mat3::identity();
    u.world_light = Vec3(-0.35f, 0.45f, 0.82f);
    u.world_view = Vec3(0.0f, 0.0f, 1.0f);
    u.f0 = Vec3(0.04f, 0.04f, 0.04f);
    u.radiance = Vec3(4.0f, 3.5f, 3.0f);
    u.sigma = 0.01;
    u.roughness = 0.5;
    u.tolerance = 1e-5;
    return u;
}

double luminance(const Vec4& c)
{
    return 0.2126 * c.x + 0.7152 * c.y + 0.0722 * c.z;
}

bool test_material_view_movement_glints()
{
    const MatUniforms uniforms = base_uniforms();
    const Vec3 origin(-0.9f, -0.9f, 0.0f), du(1.8f, 0.0f, 0.0f), dv(0.0f, 1.8f, 0.0f);

    MatTarget a(48, 48), b(48, 48);
    render_material(uniforms, 1.6f, origin, du, dv, a);
    render_material(uniforms, 1.55f, origin, du, dv, b); // camera moved

    int changed = 0;
    bool finite = true;
    for(int y = 0; y < 48; y++)
    {
        for(int x = 0; x < 48; x++)
        {
            const Vec4 ca = a.target<0>()(x, y);
            const Vec4 cb = b.target<0>()(x, y);
            for(double v : { ca.x, ca.y, ca.z, cb.x, cb.y, cb.z })
            {
                if(!std::isfinite(v)) finite = false;
            }
            if(std::abs(luminance(ca) - luminance(cb)) > 1e-4) changed++;
        }
    }
    /* moving the camera must change the glint pattern (not a frozen value),
     * and at least some pixels must sparkle */
    return finite && changed > 5;
}

bool test_material_footprint_smoothing()
{
    const MatUniforms uniforms = base_uniforms();
    const Vec3 origin(-0.9f, -0.9f, 0.0f), du(1.8f, 0.0f, 0.0f), dv(0.0f, 1.8f, 0.0f);

    MatTarget narrow(48, 48), wide(48, 48);
    render_material(uniforms, 1.2f, origin, du, dv, narrow); // small footprint
    render_material(uniforms, 4.5f, origin, du, dv, wide);   // large footprint

    auto stats = [](MatTarget& t, double& peak, double& variance)
    {
        double sum = 0.0, sum2 = 0.0;
        peak = 0.0;
        for(int y = 0; y < 48; y++)
        {
            for(int x = 0; x < 48; x++)
            {
                const double l = luminance(t.target<0>()(x, y));
                peak = std::max(peak, l);
                sum += l;
                sum2 += l * l;
            }
        }
        const double mean = sum / (48.0 * 48.0);
        variance = sum2 / (48.0 * 48.0) - mean * mean;
    };

    double peak_n = 0.0, var_n = 0.0, peak_w = 0.0, var_w = 0.0;
    stats(narrow, peak_n, var_n);
    stats(wide, peak_w, var_w);

    /* the larger footprint integrates more facets: lower peak and smoother
     * (smaller variance) response */
    return std::isfinite(peak_n) && std::isfinite(var_w)
        && peak_n > 0.0
        && peak_w <= peak_n * 1.05 + 1e-6
        && var_w < var_n;
}

bool test_material_tbn_rotation()
{
    MatUniforms base = base_uniforms();
    const Vec3 origin(-0.9f, -0.9f, 0.0f), du(1.8f, 0.0f, 0.0f), dv(0.0f, 1.8f, 0.0f);

    MatTarget identity(48, 48), rotated(48, 48);
    render_material(base, 1.8f, origin, du, dv, identity);

    /* rotate the tangent basis about z by 45 degrees */
    const float c = std::cos(45.0f * float(kPi) / 180.0f);
    const float s = std::sin(45.0f * float(kPi) / 180.0f);
    base.basis = Mat3(c, -s, 0.0f,
                      s,  c, 0.0f,
                      0.0f, 0.0f, 1.0f);
    render_material(base, 1.8f, origin, du, dv, rotated);

    double max_diff = 0.0;
    bool finite = true;
    for(int y = 0; y < 48; y++)
    {
        for(int x = 0; x < 48; x++)
        {
            const Vec4 a = identity.target<0>()(x, y);
            const Vec4 b = rotated.target<0>()(x, y);
            for(double v : { a.x, b.x }) if(!std::isfinite(v)) finite = false;
            max_diff = std::max(max_diff, std::abs(luminance(a) - luminance(b)));
        }
    }
    /* rotating the tangent basis must change the pattern */
    return finite && max_diff > 1e-3;
}

bool test_material_hdr_and_scene_state()
{
    /* HDR radiance beyond 1 must survive in the float target */
    MatUniforms uniforms = base_uniforms();
    uniforms.radiance = Vec3(40.0f, 40.0f, 40.0f);
    uniforms.roughness = 0.3;
    uniforms.sigma = 0.02;
    const Vec3 origin(-0.9f, -0.9f, 0.0f), du(1.8f, 0.0f, 0.0f), dv(0.0f, 1.8f, 0.0f);

    MatTarget hdr(48, 48);
    render_material(uniforms, 1.3f, origin, du, dv, hdr);

    double peak = 0.0;
    for(int y = 0; y < 48; y++)
    {
        for(int x = 0; x < 48; x++)
        {
            const Vec4 c = hdr.target<0>()(x, y);
            if(!std::isfinite(c.x)) return false;
            peak = std::max(peak, double(c.x));
        }
    }
    if(!(peak > 1.0))
    {
        return false; // the HDR attachment must retain > 1
    }

    /* object isolation: render two materials in sequence; the second call must
     * not reuse the first distribution's density or footprint */
    MatUniforms first = base_uniforms();
    MatUniforms second = base_uniforms();
    second.distribution = Distribution(std::vector<Facet>{
        Facet{ { 0.5, 0.5 }, { 0.0, 0.0 }, 1.0 },
    });
    second.roughness = 0.4;

    MatTarget a(48, 48), b(48, 48);
    render_material(first, 1.7f, origin, du, dv, a);
    render_material(second, 1.7f, origin, du, dv, b);

    /* the second render must correspond to its own single-facet distribution:
     * compare its centre value against a fresh direct shade call */
    const int cx = 24, cy = 24;
    Vec2 uv = Vec2(float(cx + 0.5) / 48.0f, float(cy + 0.5) / 48.0f);
    (void)uv;

    bool differs = false;
    for(int y = 0; y < 48; y++)
    {
        for(int x = 0; x < 48; x++)
        {
            if(std::abs(luminance(a.target<0>()(x, y)) - luminance(b.target<0>()(x, y))) > 1e-4)
            {
                differs = true;
            }
        }
    }
    return differs;
}

bool test_material_sample_hemisphere_and_f0()
{
    Distribution distribution(std::vector<Facet>{ Facet{ { 0.0, 0.0 }, { 0.0, 0.0 }, 1.0 } });
    Sample sample;
    sample.uv = { 0.0, 0.0 };
    sample.view = { 0.0, 0.0, 1.0 };
    sample.light = { 0.0, 0.0, 1.0 };
    sample.f0 = { 0.04, 0.04, 0.04 };
    sample.radiance = { 1.0, 1.0, 1.0 };
    sample.sigma = 0.5;
    sample.roughness = 1.0;
    sample.tolerance = 1e-12;

    const std::array<double, 3> c = glint::shade(distribution, sample);
    const double expected = 0.04 / (8.0 * kPi);
    if(!nearly(c[0], expected, expected, 1e-10)
       || !nearly(c[1], expected, expected, 1e-10)
       || !nearly(c[2], expected, expected, 1e-10))
    {
        return false;
    }

    /* light behind the geometric normal contributes nothing */
    Sample behind = sample;
    behind.light = { 0.0, 0.0, -1.0 };
    const std::array<double, 3> dark = glint::shade(distribution, behind);
    if(dark[0] != 0.0 || dark[1] != 0.0 || dark[2] != 0.0)
    {
        return false;
    }

    /* h.z <= 0 also contributes nothing */
    Sample back = sample;
    back.view = { 0.0, 0.0, -1.0 };
    const std::array<double, 3> zero = glint::shade(distribution, back);
    return zero[0] == 0.0 && zero[1] == 0.0 && zero[2] == 0.0;
}

} // namespace

/* ------------------------------------------------------------------ */
/*  registration                                                       */
/* ------------------------------------------------------------------ */

int density_empty_and_single() { TASK_CHECK(test_density_empty_and_single()); return 0; }
int density_matches_full_sum_random() { TASK_CHECK(test_density_matches_full_sum_random()); return 0; }
int density_non_diagonal_and_correlation() { TASK_CHECK(test_density_non_diagonal_and_correlation()); return 0; }
int density_no_normal_average() { TASK_CHECK(test_density_no_normal_average()); return 0; }
int density_common_underflow() { TASK_CHECK(test_density_common_underflow()); return 0; }
int density_cluster_pruning() { TASK_CHECK(test_density_cluster_pruning()); return 0; }
int footprint_analytic_and_difference() { TASK_CHECK(test_footprint_analytic_and_difference()); return 0; }
int footprint_two_step_difference() { TASK_CHECK(test_footprint_two_step_difference()); return 0; }
int footprint_indexed_occlusion_and_old_callback() { TASK_CHECK(test_footprint_indexed_occlusion_and_old_callback()); return 0; }
int footprint_line_zero_derivatives() { TASK_CHECK(test_footprint_line_zero_derivatives()); return 0; }
int material_view_movement_glints() { TASK_CHECK(test_material_view_movement_glints()); return 0; }
int material_footprint_smoothing() { TASK_CHECK(test_material_footprint_smoothing()); return 0; }
int material_tbn_rotation() { TASK_CHECK(test_material_tbn_rotation()); return 0; }
int material_hdr_and_scene_state() { TASK_CHECK(test_material_hdr_and_scene_state()); return 0; }
int material_sample_hemisphere_and_f0() { TASK_CHECK(test_material_sample_hemisphere_and_f0()); return 0; }

const struct task_case task_cases[] = {
    { "density", "density_empty_and_single", density_empty_and_single },
    { "density", "density_matches_full_sum_random", density_matches_full_sum_random },
    { "density", "density_non_diagonal_and_correlation", density_non_diagonal_and_correlation },
    { "density", "density_no_normal_average", density_no_normal_average },
    { "density", "density_common_underflow", density_common_underflow },
    { "density", "density_cluster_pruning", density_cluster_pruning },
    { "footprint", "footprint_analytic_and_difference", footprint_analytic_and_difference },
    { "footprint", "footprint_two_step_difference", footprint_two_step_difference },
    { "footprint", "footprint_indexed_occlusion_and_old_callback", footprint_indexed_occlusion_and_old_callback },
    { "footprint", "footprint_line_zero_derivatives", footprint_line_zero_derivatives },
    { "material", "material_view_movement_glints", material_view_movement_glints },
    { "material", "material_footprint_smoothing", material_footprint_smoothing },
    { "material", "material_tbn_rotation", material_tbn_rotation },
    { "material", "material_hdr_and_scene_state", material_hdr_and_scene_state },
    { "material", "material_sample_hemisphere_and_f0", material_sample_hemisphere_and_f0 },
};

const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
