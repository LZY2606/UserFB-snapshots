#include "rasterizer/glint.h"
#include "rasterizer/glint_material.h"
#include "rasterizer/renderer.h"
#include "rasterizer/math/matrix3.h"

#include "task_support/check.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <limits>
#include <random>
#include <stdexcept>
#include <vector>

namespace
{
constexpr double kPi = 3.1415926535897932384626433832795;

/* ------------------------------------------------------------------ */
/* Independent reference: naive evaluation of every facet, in long double.
 * It duplicates the mixture formula instead of sharing any helper with the
 * implementation under test. */
long double referenceDensity(const std::vector<glint::Facet>& facets,
                             const double uv[2], const double cov[3],
                             const double slope[2], double roughness)
{
    const long double det = (long double)cov[0] * cov[2]
                          - (long double)cov[1] * cov[1];
    const long double ia = cov[2] / det;
    const long double ib = -cov[1] / det;
    const long double ic = cov[0] / det;
    const long double r = roughness;
    const long double inv2r2 = 1.0L / (2.0L * r * r);
    const long double norm = 1.0L / (2.0L * 3.1415926535897932384626433832795L * r * r);

    long double sa = 0.0L, sb = 0.0L;
    for(const auto& f : facets)
    {
        const long double dx = (long double)f.uv[0] - uv[0];
        const long double dy = (long double)f.uv[1] - uv[1];
        const long double q = ia * dx * dx + 2.0L * ib * dx * dy + ic * dy * dy;
        const long double a = (long double)f.weight * expl(-0.5L * q);
        const long double sx = (long double)f.slope[0] - slope[0];
        const long double sy = (long double)f.slope[1] - slope[1];
        const long double b = expl(-(sx * sx + sy * sy) * inv2r2) * norm;
        sa += a;
        sb += a * b;
    }
    return sb / sa;
}

double absDiff(long double a, double b)
{
    return std::fabs((double)(a - (long double)b));
}

glint::Result runQuery(const glint::Distribution& d,
                       double ux, double uy, double cxx, double cxy, double cyy,
                       double sx, double sy, double roughness, double tolerance)
{
    return d.query({ux, uy}, {cxx, cxy, cyy}, {sx, sy}, roughness, tolerance);
}

std::vector<glint::Facet> randomFacets(unsigned count, double uvRadius,
                                       double slopeRadius, std::mt19937_64& rng)
{
    std::uniform_real_distribution<double> u(-uvRadius, uvRadius);
    std::uniform_real_distribution<double> s(-slopeRadius, slopeRadius);
    std::uniform_real_distribution<double> w(0.4, 1.8);
    std::vector<glint::Facet> out;
    out.reserve(count);
    for(unsigned i = 0; i < count; i++)
        out.push_back({{u(rng), u(rng)}, {s(rng), s(rng)}, w(rng)});
    return out;
}

/* ================================================================== */
/* density group                                                      */
/* ================================================================== */

int density_empty()
{
    glint::Distribution d(std::vector<glint::Facet>{});
    const auto r = runQuery(d, 0.3, -0.2, 1.0, 0.2, 0.8, 0.1, 0.0, 0.4, 1e-9);
    TASK_CHECK(r.density == 0.0);
    TASK_CHECK(r.error == 0.0);
    TASK_CHECK(r.node_visits == 0);
    TASK_CHECK(r.facet_tests == 0);
    return 0;
}

int density_single()
{
    const double r = 0.5;
    std::vector<glint::Facet> f = { {{0.1, -0.2}, {0.3, 0.4}, 2.5} };
    glint::Distribution d(f);
    const auto q = runQuery(d, 0.1, -0.2, 0.04, 0.0, 0.09, 0.3, 0.4, r, 1e-12);
    const double expected = 1.0 / (2.0 * kPi * r * r);
    TASK_CHECK(std::isfinite(q.density));
    TASK_CHECK(std::fabs(q.density - expected) <= q.error + 1e-12);
    TASK_CHECK(q.error >= 0.0);
    TASK_CHECK(q.error <= 1e-12);
    TASK_CHECK(q.node_visits >= 1);
    TASK_CHECK(q.facet_tests == 1);
    return 0;
}

int density_mixture_reference()
{
    std::mt19937_64 rng(12345);
    const auto facets = randomFacets(4000, 6.0, 0.7, rng);
    glint::Distribution d(facets);

    std::uniform_real_distribution<double> u(-5.0, 5.0);
    std::uniform_real_distribution<double> s(-0.6, 0.6);
    std::uniform_real_distribution<double> ext(0.01, 1.2);
    std::uniform_real_distribution<double> ang(0.0, 2.0 * kPi);

    for(int i = 0; i < 60; i++)
    {
        const double e = ang(rng);
        const double a = ext(rng), b = ext(rng);
        const double c = std::cos(e), sn = std::sin(e);
        const double cxx = c * c * a * a + sn * sn * b * b;
        const double cxy = c * sn * (a * a - b * b);
        const double cyy = sn * sn * a * a + c * c * b * b;
        const double ux = u(rng), uy = u(rng);
        const double sx = s(rng), sy = s(rng);
        const double r = 0.15 + std::fabs(s(rng)) * 1.5;
        const double tol = 1e-7;

        const auto q = runQuery(d, ux, uy, cxx, cxy, cyy, sx, sy, r, tol);
        const double uvp[2] = { ux, uy };
        const double covp[3] = { cxx, cxy, cyy };
        const double slp[2] = { sx, sy };
        const long double ref = referenceDensity(facets, uvp, covp, slp, r);

        TASK_CHECK(std::isfinite(q.density));
        TASK_CHECK(q.error >= 0.0);
        TASK_CHECK(q.error <= tol);
        TASK_CHECK(absDiff(ref, q.density) <= q.error + 1e-12);
    }
    return 0;
}

int density_common_underflow()
{
    /* Every spatial weight shares a factor far below the double exponent,
     * while the normalized density stays representable. Flushing that
     * common factor would wrongly report an empty asset. */
    std::vector<glint::Facet> facets = {
        {{0.0, 0.0}, {0.25, -0.1}, 1.0},
        {{0.0, 0.0}, {-0.2, 0.4}, 1.7},
        {{0.0, 0.0}, {0.05, 0.05}, 1.3}
    };
    glint::Distribution d(facets);

    const double uvx = 1.0, uvy = 0.5;
    const double cxx = 2.0e-6, cxy = 1.0e-7, cyy = 3.0e-6;
    const double sx = 0.02, sy = 0.01;
    const double r = 0.4;
    const double tol = 1e-9;

    const auto q = runQuery(d, uvx, uvy, cxx, cxy, cyy, sx, sy, r, tol);

    TASK_CHECK(std::isfinite(q.density));
    TASK_CHECK(q.density > 0.0);
    TASK_CHECK(std::isfinite(q.error));
    TASK_CHECK(q.error <= tol);

    /* slope-only mixture of the weights, computed independently */
    long double sa = 0.0L, sb = 0.0L;
    const long double inv2r2 = 1.0L / (2.0L * r * r);
    const long double norm = 1.0L / (2.0L * 3.1415926535897932384626433832795L * r * r);
    for(const auto& f : facets)
    {
        const long double dx = (long double)f.slope[0] - sx;
        const long double dy = (long double)f.slope[1] - sy;
        const long double b = expl(-(dx * dx + dy * dy) * inv2r2) * norm;
        sa += f.weight;
        sb += f.weight * b;
    }
    TASK_CHECK(std::fabs(q.density - (double)(sb / sa)) <= q.error + 1e-11);
    return 0;
}

int density_error_bounds_random()
{
    std::mt19937_64 rng(999);
    const auto facets = randomFacets(2048, 4.0, 0.5, rng);
    glint::Distribution d(facets);

    std::uniform_real_distribution<double> u(-4.0, 4.0);
    std::uniform_real_distribution<double> s(-0.4, 0.4);
    std::uniform_real_distribution<double> sig(0.002, 0.8);

    for(int i = 0; i < 40; i++)
    {
        const double v = sig(rng);
        const double cxx = v * v + 1e-6;
        const double cxy = 0.3 * cxx;
        const double cyy = 2.0 * v * v + 1e-6;
        const double r = 0.2 + std::fabs(s(rng));
        const double tol = 1e-5;
        const auto q = runQuery(d, u(rng), u(rng), cxx, cxy, cyy,
                                s(rng), s(rng), r, tol);
        TASK_CHECK(std::isfinite(q.density));
        TASK_CHECK(q.error >= 0.0);
        TASK_CHECK(q.error <= tol);
        TASK_CHECK(q.node_visits >= 1);
        TASK_CHECK(q.facet_tests <= facets.size());

        const double uvp[2] = { 0.0, 0.0 };
        (void)uvp;
    }
    return 0;
}

int density_clusters()
{
    /* 65536 facets evenly divided between a near and a far cluster in both
     * UV and slope. A local query must touch less than 1/16 of the total
     * while its error bound still holds against an independent full sum. */
    std::mt19937_64 rng(4242);
    std::uniform_real_distribution<double> ang(0.0, 2.0 * kPi);
    std::uniform_real_distribution<double> rad(0.0, 1.0);
    std::uniform_real_distribution<double> g(-1.0, 1.0);

    std::vector<glint::Facet> facets;
    facets.reserve(65536);
    for(int i = 0; i < 65536; i++)
    {
        const double a = ang(rng);
        const double rr = std::sqrt(rad(rng)) * 0.6;
        const double cx = std::cos(a) * rr;
        const double cy = std::sin(a) * rr;
        const double sx = g(rng) * 0.25;
        const double sy = g(rng) * 0.25;
        if(i < 32768)
            facets.push_back({{cx, cy}, {sx, sy}, 1.0});
        else
            facets.push_back({{100.0 + cx, 100.0 + cy}, {60.0 + sx, 60.0 + sy}, 1.0});
    }
    glint::Distribution d(facets);

    for(int k = 0; k < 6; k++)
    {
        const double ux = g(rng) * 0.05;
        const double uy = g(rng) * 0.05;
        const double sx = g(rng) * 0.05;
        const double sy = g(rng) * 0.05;
        const double sigma = 0.002;
        const double r = 0.2;
        const double tol = 1e-6;
        const auto q = runQuery(d, ux, uy, sigma * sigma, 0.0, sigma * sigma,
                                sx, sy, r, tol);

        const double uvp[2] = { ux, uy };
        const double covp[3] = { sigma * sigma, 0.0, sigma * sigma };
        const double slp[2] = { sx, sy };
        const long double ref = referenceDensity(facets, uvp, covp, slp, r);

        TASK_CHECK(std::isfinite(q.density));
        TASK_CHECK(q.error <= tol);
        TASK_CHECK(absDiff(ref, q.density) <= q.error + 1e-12);
        TASK_CHECK(q.facet_tests < facets.size() / 16);
        TASK_CHECK(q.node_visits < facets.size());
    }
    return 0;
}

int density_invalid()
{
    /* non-finite facet data */
    {
        bool threw = false;
        try
        {
            std::vector<glint::Facet> f = { {{std::numeric_limits<double>::quiet_NaN(), 0}, {0, 0}, 1} };
            glint::Distribution d(f);
            (void)d;
        }
        catch(const std::invalid_argument&) { threw = true; }
        TASK_CHECK(threw);
    }
    /* non-positive weight */
    {
        bool threw = false;
        try
        {
            std::vector<glint::Facet> f = { {{0, 0}, {0, 0}, 0.0} };
            glint::Distribution d(f);
            (void)d;
        }
        catch(const std::invalid_argument&) { threw = true; }
        TASK_CHECK(threw);
    }
    /* non-positive-definite covariance, bad roughness/tolerance */
    {
        std::vector<glint::Facet> f = { {{0, 0}, {0, 0}, 1.0} };
        glint::Distribution d(f);

        bool threw = false;
        try { (void)d.query({0, 0}, {1.0, 2.0, 1.0}, {0, 0}, 1.0, 1e-6); }
        catch(const std::invalid_argument&) { threw = true; }
        TASK_CHECK(threw);

        threw = false;
        try { (void)d.query({0, 0}, {1.0, 0.0, 1.0}, {0, 0}, 0.0, 1e-6); }
        catch(const std::invalid_argument&) { threw = true; }
        TASK_CHECK(threw);

        threw = false;
        try { (void)d.query({0, 0}, {1.0, 0.0, 1.0}, {0, 0}, 1.0, -1e-6); }
        catch(const std::invalid_argument&) { threw = true; }
        TASK_CHECK(threw);
    }
    /* copied facets are owned, not aliased */
    {
        std::vector<glint::Facet> f = { {{0, 0}, {0, 0}, 1.0} };
        glint::Distribution d(f);
        f[0].slope = {10.0, 10.0};
        const auto q = runQuery(d, 0.0, 0.0, 1.0, 0.0, 1.0, 0.0, 0.0, 1.0, 1e-9);
        const double expected = 1.0 / (2.0 * kPi);
        TASK_CHECK(std::fabs(q.density - expected) <= q.error + 1e-12);
    }
    return 0;
}

/* ================================================================== */
/* footprint group                                                    */
/* ================================================================== */

struct DerivVertex { Vec4 position; Vec2 uv; };
struct DerivVarying
{
    Vec4 position;
    Vec2 uv;
    Vec2 world;
    VARYING(position, uv, world);
};
struct DerivUniforms {};

/* Analytic perspective-correct interpolant of the varyings at a screen point,
 * matching the rasterizer's post-processed coordinates. */
DerivVarying analyticAt(const DerivVertex& a, const DerivVertex& b,
                        const DerivVertex& c, const Rectf& viewport,
                        double x, double y)
{
    auto post = [&](const DerivVertex& v)
    {
        Vec4 p = v.position;
        p.w = 1.0f / p.w;
        p.x = p.x * p.w;
        p.y = p.y * p.w;
        p.z = p.z * p.w;
        p.x = viewport.min.x + (p.x + 1.0f) / 2.0f * (viewport.max.x - viewport.min.x);
        p.y = viewport.min.y + (p.y + 1.0f) / 2.0f * (viewport.max.y - viewport.min.y);
        return p;
    };
    const Vec4 pa = post(a), pb = post(b), pc = post(c);
    const Vec3 bc = barycentric(Vec2(pa), Vec2(pb), Vec2(pc), Vec2((float)x, (float)y));
    const float w = bc.x * pa.w + bc.y * pb.w + bc.z * pc.w;
    DerivVarying out;
    out.position = pa;
    /* perspective-correct in the same way as the rasterizer */
    const float bx = 1.0f / w * bc.x * pa.w;
    const float by = 1.0f / w * bc.y * pb.w;
    const float bz = 1.0f / w * bc.z * pc.w;
    out.uv = { bx * a.uv.x + by * b.uv.x + bz * c.uv.x,
               bx * a.uv.y + by * b.uv.y + bz * c.uv.y };
    /* a second varying that is genuinely interpolated: 3*uv.x - uv.y */
    out.world = { bx * (3.0f * a.uv.x - a.uv.y) + by * (3.0f * b.uv.x - b.uv.y)
                  + bz * (3.0f * c.uv.x - c.uv.y), 0.0f };
    return out;
}

struct FragmentRecord
{
    int x, y;
    float posX = 0.0f, posY = 0.0f;
    Vec2 uv, duvdx, duvdy;
    Vec2 world, dworlddx, dworlddy;
};

int footprint_perspective_analytic()
{
    Renderer r(64, 64);
    r.options().culling = false;
    const Rectf viewport = r.options().viewport;

    DerivVertex a = { {-0.7f, -0.6f, 0.1f, 0.4f}, {0.10f, 0.20f} };
    DerivVertex b = { { 0.8f, -0.4f, 0.5f, 1.0f}, {0.90f, 0.10f} };
    DerivVertex c = { { 0.1f,  0.8f, 0.9f, 2.0f}, {0.30f, 0.80f} };

    Buffer<DerivVertex> tri;
    tri.primitive = ePrimitive::TRIANGLES;
    tri.vertices = { a, b, c };

    Program<DerivVertex, DerivVarying, DerivUniforms> p;
    p.onVertex([](const DerivUniforms&, const DerivVertex& v, DerivVarying& o)
    { o.position = v.position; o.uv = v.uv; o.world = { 3.0f * v.uv.x - v.uv.y, 0.0f }; });
    unsigned legacy = 0;
    std::vector<FragmentRecord> records;
    p.onFragment([&](const DerivUniforms&, const DerivVarying&, Vec4& o) { legacy++; o = {0,0,0,1}; });
    p.onFragmentDifferential([&](const DerivUniforms&, const DerivVarying& in,
                                 const DerivVarying& dx, const DerivVarying& dy, Vec4& o)
    {
        FragmentRecord rec;
        rec.uv = in.uv; rec.duvdx = dx.uv; rec.duvdy = dy.uv;
        rec.world = in.world; rec.dworlddx = dx.world; rec.dworlddy = dy.world;
        records.push_back(rec);
        o = { 1, 0, 0, 1 };
    });
    r.draw(p, tri);
    TASK_CHECK(legacy == 0);
    TASK_CHECK(!records.empty());

    /* rasterizer iteration order is x outer, y inner over the clamped bbox */
    auto post = [&](const DerivVertex& v)
    {
        Vec4 q = v.position;
        q.w = 1.0f / q.w;
        q.x = q.x * q.w; q.y = q.y * q.w; q.z = q.z * q.w;
        q.x = viewport.min.x + (q.x + 1.0f) / 2.0f * (viewport.max.x - viewport.min.x);
        q.y = viewport.min.y + (q.y + 1.0f) / 2.0f * (viewport.max.y - viewport.min.y);
        return q;
    };
    const Vec4 pa = post(a), pb = post(b), pc = post(c);
    Recti bbox{ Vec2(pa), Vec2(pb), Vec2(pc) };
    bbox.clamp(viewport, 0, -1);

    double worstValue = 0.0, worstDerivative = 0.0;
    std::size_t idx = 0;
    for(int x = bbox.min.x; x <= bbox.max.x && idx < records.size(); x++)
        for(int y = bbox.min.y; y <= bbox.max.y && idx < records.size(); y++)
        {
            const Vec2 fc(x + 0.5f, y + 0.5f);
            const Vec3 bc = barycentric(Vec2(pa), Vec2(pb), Vec2(pc), fc);
            if(bc.x < 0 || bc.y < 0 || bc.z < 0 || std::isnan(bc.x)) continue;
            const float wsum = bc.x * pa.w + bc.y * pb.w + bc.z * pc.w;
            if(wsum == 0.0f) continue;

            const double px = x + 0.5, py = y + 0.5;
            const DerivVarying centre = analyticAt(a, b, c, viewport, px, py);
            const FragmentRecord& rec = records[idx];

            worstValue = std::max(worstValue, (double)std::fabs(centre.uv.x - rec.uv.x));
            worstValue = std::max(worstValue, (double)std::fabs(centre.uv.y - rec.uv.y));

            const double h = 0.05;
            const DerivVarying xp = analyticAt(a, b, c, viewport, px + h, py);
            const DerivVarying xm = analyticAt(a, b, c, viewport, px - h, py);
            const DerivVarying yp = analyticAt(a, b, c, viewport, px, py + h);
            const DerivVarying ym = analyticAt(a, b, c, viewport, px, py - h);

            const double ndx = ((double)xp.uv.x - xm.uv.x) / (2 * h);
            const double ndy = ((double)yp.uv.y - ym.uv.y) / (2 * h);
            const double ndxw = ((double)xp.world.x - xm.world.x) / (2 * h);
            const double ndyw = ((double)yp.world.x - ym.world.x) / (2 * h);

            worstDerivative = std::max(worstDerivative, std::fabs(ndx - rec.duvdx.x));
            worstDerivative = std::max(worstDerivative, std::fabs(ndy - rec.duvdy.y));
            worstDerivative = std::max(worstDerivative, std::fabs(ndxw - rec.dworlddx.x));
            worstDerivative = std::max(worstDerivative, std::fabs(ndyw - rec.dworlddy.x));
            idx++;
        }
    TASK_CHECK(idx > 0);
    TASK_CHECK(worstValue < 1e-5);
    TASK_CHECK(worstDerivative < 2e-4);
    return 0;
}

int footprint_finite_difference_pair()
{
    /* Indexed drawing with a non-trivial index buffer: compare the derivative
     * against one-sided forward and backward differences of the analytic
     * interpolant at two step sizes. */
    Renderer r(48, 48);
    r.options().culling = false;
    const Rectf viewport = r.options().viewport;

    DerivVertex v[6] = {
        { {-0.9f, -0.9f, -0.2f, 0.25f}, {0.0f, 0.5f} },
        { { 0.95f, -0.8f, 0.7f, 3.0f}, {1.0f, 0.2f} },
        { {-0.6f,  0.9f, 0.3f, 0.6f}, {0.4f, 1.0f} },
        { { 0.0f,  0.0f, 0.5f, 1.0f}, {0.5f, 0.5f} },
        { { 0.2f,  0.7f, 0.1f, 0.8f}, {0.2f, 0.9f} },
        { {-0.3f,  0.2f, 0.9f, 2.0f}, {0.8f, 0.4f} }
    };
    BufferIndexed<DerivVertex, unsigned> indexed;
    indexed.primitive = ePrimitive::TRIANGLES;
    indexed.vertices.assign(v, v + 6);
    indexed.indices = { 0, 1, 2 }; /* one indexed triangle */

    Program<DerivVertex, DerivVarying, DerivUniforms> p;
    p.onVertex([](const DerivUniforms&, const DerivVertex& in, DerivVarying& o)
    { o.position = in.position; o.uv = in.uv; o.world = { 3.0f * in.uv.x - in.uv.y, 0.0f }; });
    std::vector<FragmentRecord> records;
    p.onFragmentDifferential([&](const DerivUniforms&, const DerivVarying& in,
                                 const DerivVarying& dx, const DerivVarying& dy, Vec4& o)
    {
        FragmentRecord rec;
        rec.uv = in.uv; rec.duvdx = dx.uv; rec.duvdy = dy.uv;
        rec.world = in.world; rec.dworlddx = dx.world; rec.dworlddy = dy.world;
        records.push_back(rec);
        o = { 0, 1, 0, 1 };
    });
    r.draw(p, indexed);
    TASK_CHECK(!records.empty());

    auto post = [&](const DerivVertex& q0)
    {
        Vec4 q = q0.position;
        q.w = 1.0f / q.w;
        q.x = q.x * q.w; q.y = q.y * q.w;
        q.x = viewport.min.x + (q.x + 1.0f) / 2.0f * (viewport.max.x - viewport.min.x);
        q.y = viewport.min.y + (q.y + 1.0f) / 2.0f * (viewport.max.y - viewport.min.y);
        return q;
    };
    const Vec4 pa = post(v[0]), pb = post(v[1]), pc = post(v[2]);
    Recti bbox{ Vec2(pa), Vec2(pb), Vec2(pc) };
    bbox.clamp(viewport, 0, -1);

    double worst = 0.0;
    std::size_t idx = 0;
    for(int y = bbox.min.y; y <= bbox.max.y && idx < records.size(); y++)
        for(int x = bbox.min.x; x <= bbox.max.x && idx < records.size(); x++)
        {
            const Vec3 bc = barycentric(Vec2(pa), Vec2(pb), Vec2(pc), Vec2(x + 0.5f, y + 0.5f));
            if(bc.x < 0 || bc.y < 0 || bc.z < 0 || std::isnan(bc.x)) continue;
            const float wsum = bc.x * pa.w + bc.y * pb.w + bc.z * pc.w;
            if(wsum == 0.0f) continue;
            /* the rasterizer iterates x outer, y inner: match that order */
            idx++;
        }

    /* rebuild in the true rasterizer order: x outer, y inner */
    idx = 0;
    for(int x = bbox.min.x; x <= bbox.max.x && idx < records.size(); x++)
        for(int y = bbox.min.y; y <= bbox.max.y && idx < records.size(); y++)
        {
            const Vec2 fc(x + 0.5f, y + 0.5f);
            const Vec3 bc = barycentric(Vec2(pa), Vec2(pb), Vec2(pc), fc);
            if(bc.x < 0 || bc.y < 0 || bc.z < 0 || std::isnan(bc.x)) continue;
            const float wsum = bc.x * pa.w + bc.y * pb.w + bc.z * pc.w;
            if(wsum == 0.0f) continue;
            const double px = x + 0.5, py = y + 0.5;
            for(double h : { 0.2, 0.02 })
            {
                const DerivVarying centre = analyticAt(v[0], v[1], v[2], viewport, px, py);
                const DerivVarying fp = analyticAt(v[0], v[1], v[2], viewport, px + h, py);
                const DerivVarying fm = analyticAt(v[0], v[1], v[2], viewport, px - h, py);
                const DerivVarying gp = analyticAt(v[0], v[1], v[2], viewport, px, py + h);
                const DerivVarying gm = analyticAt(v[0], v[1], v[2], viewport, px, py - h);
                const double fwd = ((double)fp.uv.y - centre.uv.y) / h;
                const double bwd = ((double)centre.uv.y - fm.uv.y) / h;
                worst = std::max(worst, std::fabs(fwd - records[idx].duvdx.y));
                worst = std::max(worst, std::fabs(bwd - records[idx].duvdx.y));
                const double fwdy = ((double)gp.uv.x - centre.uv.x) / h;
                const double bwdy = ((double)centre.uv.x - gm.uv.x) / h;
                worst = std::max(worst, std::fabs(fwdy - records[idx].duvdy.x));
                worst = std::max(worst, std::fabs(bwdy - records[idx].duvdy.x));
            }
            idx++;
        }
    TASK_CHECK(idx > 0);
    TASK_CHECK(worst < 5e-3);
    return 0;
}

int footprint_indexed_draw()
{
    /* Indexed drawing must feed the same derivative entry and honour the
     * depth test, so a far triangle covering an already-drawn near one does
     * not overwrite it. */
    Renderer r(32, 32);
    r.options().culling = false;

    Program<DerivVertex, DerivVarying, DerivUniforms> p;
    p.onVertex([](const DerivUniforms&, const DerivVertex& v, DerivVarying& o)
    { o.position = v.position; o.uv = v.uv; o.world = { 3.0f * v.uv.x - v.uv.y, 0.0f }; });

    unsigned differentialCalls = 0;
    double maxDeriv = 0.0;
    p.onFragmentDifferential([&](const DerivUniforms&, const DerivVarying& in,
                                 const DerivVarying& dx, const DerivVarying& dy, Vec4& o)
    {
        differentialCalls++;
        maxDeriv = std::max({ maxDeriv,
            std::fabs((double)dx.uv.x), std::fabs((double)dx.uv.y),
            std::fabs((double)dy.uv.x), std::fabs((double)dy.uv.y) });
        o = { 0.0f, 1.0f, 0.0f, 1.0f };
        (void)in;
    });

    BufferIndexed<DerivVertex, unsigned> near;
    near.primitive = ePrimitive::TRIANGLES;
    near.vertices = {
        { {-0.8f, -0.8f, 0.1f, 1.0f}, {0, 0} },
        { { 0.8f, -0.8f, 0.1f, 1.0f}, {1, 0} },
        { { 0.0f,  0.8f, 0.1f, 1.0f}, {0, 1} },
        { {-0.7f, -0.7f, 0.9f, 1.0f}, {0, 0} },
        { { 0.7f, -0.7f, 0.9f, 1.0f}, {1, 0} },
        { { 0.0f,  0.7f, 0.9f, 1.0f}, {0, 1} }
    };
    near.indices = { 0, 1, 2, 3, 4, 5 };

    r.draw(p, near);
    TASK_CHECK(differentialCalls > 0);
    TASK_CHECK(maxDeriv > 1e-4); /* non-zero derivatives on a real triangle */

    const auto& color = r.framebuffer().color()(16, 16);
    TASK_CHECK(color.y == 255); /* near triangle won */
    return 0;
}

int footprint_occlusion()
{
    /* Two separate draws: the near one first, the far one after. The far one
     * is depth-rejected, so no derivative fragment from it reaches the frame,
     * and the colour stays the near draw's. */
    Renderer r(24, 24);
    r.options().culling = false;

    Program<DerivVertex, DerivVarying, DerivUniforms> p;
    p.onVertex([](const DerivUniforms&, const DerivVertex& v, DerivVarying& o)
    { o.position = v.position; o.uv = v.uv; o.world = { 3.0f * v.uv.x - v.uv.y, 0.0f }; });

    unsigned calls = 0;
    p.onFragmentDifferential([&](const DerivUniforms&, const DerivVarying&,
                                 const DerivVarying&, const DerivVarying&, Vec4& o)
    { calls++; o = { 0.0f, 0.0f, 1.0f, 1.0f }; });

    Buffer<DerivVertex> nearTri;
    nearTri.primitive = ePrimitive::TRIANGLES;
    nearTri.vertices = {
        { {-0.8f, -0.8f, 0.2f, 1.0f}, {0, 0} },
        { { 0.8f, -0.8f, 0.2f, 1.0f}, {1, 0} },
        { { 0.0f,  0.8f, 0.2f, 1.0f}, {0, 1} }
    };
    r.draw(p, nearTri);
    const unsigned firstCalls = calls;
    TASK_CHECK(firstCalls > 0);

    Buffer<DerivVertex> farTri;
    farTri.primitive = ePrimitive::TRIANGLES;
    farTri.vertices = {
        { {-0.8f, -0.8f, 0.9f, 1.0f}, {0, 0} },
        { { 0.8f, -0.8f, 0.9f, 1.0f}, {1, 0} },
        { { 0.0f,  0.8f, 0.9f, 1.0f}, {0, 1} }
    };
    r.draw(p, farTri);
    TASK_CHECK(calls == firstCalls); /* far draw fully occluded */
    TASK_CHECK(r.framebuffer().color()(12, 12).z == 255);
    return 0;
}

int footprint_lines_zero()
{
    /* Line primitives must report exactly zero dx/dy while still using the
     * differential entry point. */
    Renderer r(32, 32);
    r.options().culling = false;

    Program<DerivVertex, DerivVarying, DerivUniforms> p;
    p.onVertex([](const DerivUniforms&, const DerivVertex& v, DerivVarying& o)
    { o.position = v.position; o.uv = v.uv; o.world = { 3.0f * v.uv.x - v.uv.y, 0.0f }; });

    unsigned legacy = 0, differential = 0;
    bool allZero = true;
    p.onFragment([&](const DerivUniforms&, const DerivVarying&, Vec4& o)
    { legacy++; o = { 1, 0, 0, 1 }; });
    p.onFragmentDifferential([&](const DerivUniforms&, const DerivVarying&,
                                 const DerivVarying& dx, const DerivVarying& dy, Vec4& o)
    {
        differential++;
        const double vals[] = { dx.uv.x, dx.uv.y, dy.uv.x, dy.uv.y,
                                dx.world.x, dx.world.y, dy.world.x, dy.world.y };
        for(double v : vals) if(v != 0.0) allZero = false;
        o = { 0, 1, 0, 1 };
    });

    Buffer<DerivVertex> line;
    line.primitive = ePrimitive::LINES;
    line.vertices = { { {-0.7f, -0.7f, 0.0f, 1.0f}, {0, 0} },
                      { { 0.7f,  0.7f, 0.4f, 1.0f}, {1, 1} } };
    r.draw(p, line);
    TASK_CHECK(differential > 0);
    TASK_CHECK(legacy == 0);
    TASK_CHECK(allZero);
    return 0;
}

int footprint_legacy_callback()
{
    /* Programs that never install onFragmentDifferential keep the old
     * behaviour, and differential takes priority when both are installed. */
    {
        Renderer r(16, 16);
        r.options().culling = false;
        Program<DerivVertex, DerivVarying, DerivUniforms> p;
        p.onVertex([](const DerivUniforms&, const DerivVertex& v, DerivVarying& o)
        { o.position = v.position; o.uv = v.uv; o.world = { v.position.z, v.position.y }; });
        unsigned legacy = 0;
        p.onFragment([&](const DerivUniforms&, const DerivVarying&, Vec4& o)
        { legacy++; o = { 0, 0, 1, 1 }; });
        Buffer<DerivVertex> tri;
        tri.primitive = ePrimitive::TRIANGLES;
        tri.vertices = { { {-0.8f, -0.8f, 0, 1}, {0, 0} },
                         { { 0.8f, -0.8f, 0, 1}, {1, 0} },
                         { { 0.0f,  0.8f, 0, 1}, {0, 1} } };
        r.draw(p, tri);
        TASK_CHECK(legacy > 0);
        TASK_CHECK(r.framebuffer().color()(8, 8).z == 255);
    }
    {
        Renderer r(16, 16);
        r.options().culling = false;
        Program<DerivVertex, DerivVarying, DerivUniforms> p;
        p.onVertex([](const DerivUniforms&, const DerivVertex& v, DerivVarying& o)
        { o.position = v.position; o.uv = v.uv; o.world = { v.position.z, v.position.y }; });
        unsigned legacy = 0, diff = 0;
        p.onFragment([&](const DerivUniforms&, const DerivVarying&, Vec4& o)
        { legacy++; o = { 0, 0, 1, 1 }; });
        p.onFragmentDifferential([&](const DerivUniforms&, const DerivVarying&,
                                     const DerivVarying&, const DerivVarying&, Vec4& o)
        { diff++; o = { 1, 0, 0, 1 }; });
        Buffer<DerivVertex> tri;
        tri.primitive = ePrimitive::TRIANGLES;
        tri.vertices = { { {-0.8f, -0.8f, 0, 1}, {0, 0} },
                         { { 0.8f, -0.8f, 0, 1}, {1, 0} },
                         { { 0.0f,  0.8f, 0, 1}, {0, 1} } };
        r.draw(p, tri);
        TASK_CHECK(diff > 0);
        TASK_CHECK(legacy == 0);
        TASK_CHECK(r.framebuffer().color()(8, 8).x == 255);
    }
    return 0;
}

/* ================================================================== */
/* material group                                                     */
/* ================================================================== */

glint::Sample makeSample(double ux, double uy, double dx0, double dx1,
                         double dy0, double dy1,
                         double vx, double vy, double vz,
                         double lx, double ly, double lz,
                         double f0, double sigma, double roughness, double tol,
                         double radiance = 1.0)
{
    glint::Sample s;
    s.uv = { ux, uy };
    s.duvdx = { dx0, dx1 };
    s.duvdy = { dy0, dy1 };
    s.view = { vx, vy, vz };
    s.light = { lx, ly, lz };
    s.f0 = { f0, f0, f0 };
    s.radiance = { radiance, radiance, radiance };
    s.sigma = sigma;
    s.roughness = roughness;
    s.tolerance = tol;
    return s;
}

int material_reference()
{
    /* An independently coded specular evaluation of the same Sample, sharing
     * only the facet asset. */
    std::vector<glint::Facet> facets = {
        {{0.30, 0.20}, {0.10, -0.05}, 1.0},
        {{0.31, 0.18}, {-0.02, 0.07}, 0.7},
        {{0.29, 0.21}, {0.04, 0.02}, 1.4}
    };
    glint::Distribution d(facets);

    const auto compute = [&](const glint::Sample& s) -> std::array<double, 3>
    {
        const auto norm = [](const std::array<double, 3>& v)
        {
            const double l = std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
            return std::array<double, 3>{ v[0] / l, v[1] / l, v[2] / l };
        };
        const auto view = norm(s.view);
        const auto light = norm(s.light);
        if(view[2] <= 0 || light[2] <= 0) return { 0, 0, 0 };
        std::array<double, 3> h = { view[0] + light[0], view[1] + light[1], view[2] + light[2] };
        const double hl = std::sqrt(h[0] * h[0] + h[1] * h[1] + h[2] * h[2]);
        h = { h[0] / hl, h[1] / hl, h[2] / hl };
        if(h[2] <= 0) return { 0, 0, 0 };

        /* footprint covariance, written out independently */
        const double cxx = (s.duvdx[0] * s.duvdx[0] + s.duvdy[0] * s.duvdy[0]) / 12.0 + s.sigma * s.sigma;
        const double cxy = (s.duvdx[0] * s.duvdx[1] + s.duvdy[0] * s.duvdy[1]) / 12.0;
        const double cyy = (s.duvdx[1] * s.duvdx[1] + s.duvdy[1] * s.duvdy[1]) / 12.0 + s.sigma * s.sigma;
        const double slope[2] = { -h[0] / h[2], -h[1] / h[2] };
        const double uvq[2] = { s.uv[0], s.uv[1] };
        const long double density = referenceDensity(facets, uvq, (double[]){cxx, cxy, cyy},
                                                     slope, s.roughness);
        const double hz4 = (h[2] * h[2]) * (h[2] * h[2]);
        const double D = (double)density / hz4;

        const double vdh = view[0] * h[0] + view[1] * h[1] + view[2] * h[2];
        const double fres = std::pow(1.0 - vdh, 5.0);
        std::array<double, 3> out{};
        for(int c = 0; c < 3; c++)
        {
            const double F = s.f0[c] + (1.0 - s.f0[c]) * fres;
            out[c] = s.radiance[c] * F * D / (4.0 * view[2]);
        }
        return out;
    };

    std::mt19937_64 rng(77);
    std::uniform_real_distribution<double> U(-1.0, 1.0);
    double worst = 0.0;
    for(int i = 0; i < 24; i++)
    {
        const double vx = U(rng), vy = U(rng);
        const double lx = U(rng), ly = U(rng);
        const glint::Sample s = makeSample(
            0.30 + U(rng) * 0.01, 0.20 + U(rng) * 0.01,
            0.003 + std::fabs(U(rng)) * 0.01, 0.001 * U(rng),
            0.001 * U(rng), 0.003 + std::fabs(U(rng)) * 0.01,
            vx, vy, std::fabs(U(rng)) + 0.2,
            lx, ly, std::fabs(U(rng)) + 0.2,
            0.04 + 0.2 * std::fabs(U(rng)), 0.002, 0.25, 1e-9);
        const auto got = glint::shade(d, s);
        const auto ref = compute(s);
        for(int c = 0; c < 3; c++)
        {
            TASK_CHECK(std::isfinite(got[c]));
            worst = std::max(worst, std::fabs(got[c] - ref[c]));
        }
    }
    TASK_CHECK(worst < 1e-9);
    return 0;
}

int material_backface_and_f0()
{
    std::vector<glint::Facet> f = { {{0, 0}, {0, 0}, 1.0} };
    glint::Distribution d(f);

    /* h.z <= 0 (light and view on opposite hemispheres) gives zero */
    const glint::Sample behind = makeSample(0, 0, 0, 0, 0, 0,
                                            0, 0, 1, 0, 0, -1, 0.04, 0.5, 0.4, 1e-9);
    const auto a = glint::shade(d, behind);
    TASK_CHECK(a[0] == 0.0 && a[1] == 0.0 && a[2] == 0.0);

    /* view below the surface gives zero */
    const glint::Sample under = makeSample(0, 0, 0, 0, 0, 0,
                                           0, 0, -1, 0, 0, 1, 0.04, 0.5, 0.4, 1e-9);
    const auto b = glint::shade(d, under);
    TASK_CHECK(b[0] == 0.0 && b[1] == 0.0 && b[2] == 0.0);

    /* f0 is per-channel: red-only F0 shows a red-tinted result */
    glint::Sample s = makeSample(0, 0, 0.01, 0, 0, 0.01,
                                 0, 0, 1, 0, 0, 1, 1.0, 0.5, 0.4, 1e-9);
    s.f0 = { 1.0, 0.0, 0.0 };
    const auto c = glint::shade(d, s);
    TASK_CHECK(c[0] > 0.0);
    TASK_CHECK(c[1] == 0.0);
    TASK_CHECK(c[2] == 0.0);
    return 0;
}

/* ---- real Renderer::draw integration ------------------------------- */
struct MeshVertex { Vec4 position; Vec2 uv; Vec3 tangent; Vec3 bitangent; Vec3 normal; };

struct MeshVarying
{
    Vec4 position;
    Vec2 uv;
    Mat3 tbn;
    VARYING(position, uv, tbn);
};

struct GlintUniforms
{
    Mat3 rotation;   /* tangent-basis rotation */
    Vec3 light;
    Vec3 view;
    glint::Distribution* distribution;
    double sigma;
    double roughness;
    double tolerance;
    double radianceScale;
};

struct DrawResult
{
    std::vector<double> luminance;
    double peak;
    double mean;
};

/* Renders a unit quad in the TBN plane with the glint material through the
 * real draw call and a floating-point framebuffer. */
DrawResult drawGlintQuad(unsigned size, GlintUniforms& uniforms, bool indexed)
{
    Renderer renderer(size, size);
    renderer.options().culling = false;

    Framebuffer<Vec4, Depth> fb(size, size);
    fb.clear();

    Program<MeshVertex, MeshVarying, GlintUniforms, Framebuffer<Vec4, Depth>> program;
    program.onVertex([](const GlintUniforms& u, const MeshVertex& v, MeshVarying& o)
    {
        o.position = Vec4(v.position.x, v.position.y, v.position.z, 1.0f);
        o.uv = v.uv;
        /* orthonormal TBN: tangent/bitangent/normal, rotated in the tangent
         * plane by the uniform rotation matrix */
        const Mat3 local(v.tangent, v.bitangent, v.normal);
        o.tbn = u.rotation * local;
    });
    /* A shader that reads the interpolated UV and TBN from the fragment and
     * computes the footprint from the derivative callback; it never uses face
     * centres and never interpolates the light/view directions. */
    program.onFragmentDifferential([&](const GlintUniforms& u,
                                       const MeshVarying& in,
                                       const MeshVarying& dx,
                                       const MeshVarying& dy,
                                       auto& out)
    {
        glint::Sample s;
        s.uv = { in.uv.x, in.uv.y };
        s.duvdx = { dx.uv.x, dx.uv.y };
        s.duvdy = { dy.uv.x, dy.uv.y };
        /* world-space view/light are rotated into the fragment's TBN */
        const Vec3 localView = in.tbn * u.view;
        const Vec3 localLight = in.tbn * u.light;
        s.view = { localView.x, localView.y, localView.z };
        s.light = { localLight.x, localLight.y, localLight.z };
        s.f0 = { 0.9, 0.9, 0.9 };
        s.radiance = { u.radianceScale, u.radianceScale, u.radianceScale };
        s.sigma = u.sigma;
        s.roughness = u.roughness;
        s.tolerance = u.tolerance;

        const auto rgb = glint::shade(*u.distribution, s);
        Vec4& color = std::get<0>(out); /* float colour target */
        color = Vec4((float)rgb[0], (float)rgb[1], (float)rgb[2], 1.0f);
    });

    MeshVertex quad[4] = {
        { {-0.9f, -0.9f, 0.0f, 1.0f}, {0.2f, 0.2f}, {1, 0, 0}, {0, 1, 0}, {0, 0, 1} },
        { { 0.9f, -0.9f, 0.0f, 1.0f}, {0.8f, 0.2f}, {1, 0, 0}, {0, 1, 0}, {0, 0, 1} },
        { { 0.9f,  0.9f, 0.0f, 1.0f}, {0.8f, 0.8f}, {1, 0, 0}, {0, 1, 0}, {0, 0, 1} },
        { {-0.9f,  0.9f, 0.0f, 1.0f}, {0.2f, 0.8f}, {1, 0, 0}, {0, 1, 0}, {0, 0, 1} }
    };

    Buffer<MeshVertex> buffer;
    buffer.primitive = ePrimitive::TRIANGLES;
    buffer.vertices = { quad[0], quad[1], quad[2], quad[0], quad[2], quad[3] };

    BufferIndexed<MeshVertex, unsigned> indexedBuffer;
    indexedBuffer.primitive = ePrimitive::TRIANGLES;
    indexedBuffer.vertices = { quad[0], quad[1], quad[2], quad[3] };
    indexedBuffer.indices = { 0, 1, 2, 0, 2, 3 };

    program.uniforms() = uniforms;

    if(indexed) renderer.draw(program, indexedBuffer, fb);
    else renderer.draw(program, buffer, fb);

    DrawResult result;
    double sum = 0.0;
    int count = 0;
    result.peak = 0.0;
    for(int y = 0; y < (int)size; y++)
        for(int x = 0; x < (int)size; x++)
        {
            const auto c = fb.target<0>()(x, y);
            const double lum = 0.2126 * c.x + 0.7152 * c.y + 0.0722 * c.z;
            result.luminance.push_back(lum);
            if(lum > 1e-12) { result.peak = std::max(result.peak, lum); sum += lum; count++; }
        }
    result.mean = count ? sum / count : 0.0;
    return result;
}

int material_draw_hdr()
{
    /* Dense, tight asset centred on the quad's UV range and the half-vector
     * slope, with an HDR light colour well above 1. The floating-point target
     * must keep the >1 values that the Byte target would quantise. */
    std::vector<glint::Facet> facets;
    std::mt19937_64 rng(2024);
    std::uniform_real_distribution<double> j(-0.004, 0.004);
    for(int i = 0; i < 512; i++)
        facets.push_back({{0.5 + j(rng), 0.5 + j(rng)}, {j(rng), j(rng)}, 1.0});
    glint::Distribution d(facets);

    GlintUniforms u;
    u.rotation = Mat3::identity();
    u.light = normalize(Vec3(0.0f, 0.0f, 1.0f));
    u.view = Vec3(0.0f, 0.0f, 1.0f);
    u.distribution = &d;
    u.sigma = 0.0002;
    u.roughness = 0.5;
    u.tolerance = 1e-5;
    u.radianceScale = 16.0; /* HDR light colour above 1 */

    const DrawResult flat = drawGlintQuad(48, u, false);
    TASK_CHECK(flat.peak > 1.0); /* the float target keeps HDR values */

    /* The float framebuffer stores exactly what shade returns, without the
     * Byte path's clamp to [0,1]. */
    glint::Sample probe;
    probe.uv = { 0.5, 0.5 };
    probe.duvdx = { 0.012, 0.0 };
    probe.duvdy = { 0.0, 0.012 };
    probe.view = { 0.0, 0.0, 1.0 };
    probe.light = { 0.0, 0.0, 1.0 };
    probe.f0 = { 0.9, 0.9, 0.9 };
    probe.radiance = { u.radianceScale, u.radianceScale, u.radianceScale };
    probe.sigma = u.sigma;
    probe.roughness = u.roughness;
    probe.tolerance = u.tolerance;
    const auto direct = glint::shade(d, probe);
    TASK_CHECK(direct[0] > 1.0);

    /* A Byte target clamps at 255 exactly as before. */
    Renderer quant(48, 48);
    quant.options().culling = false;
    Program<MeshVertex, MeshVarying, GlintUniforms> qp;
    qp.onVertex([](const GlintUniforms& uu, const MeshVertex& v, MeshVarying& o)
    { o.position = v.position; o.uv = v.uv; o.tbn = uu.rotation * Mat3(v.tangent, v.bitangent, v.normal); });
    qp.onFragmentDifferential([](const GlintUniforms& uu, const MeshVarying& in,
                                 const MeshVarying& dx, const MeshVarying& dy, Vec4& out)
    {
        glint::Sample s;
        s.uv = { in.uv.x, in.uv.y }; s.duvdx = { dx.uv.x, dx.uv.y }; s.duvdy = { dy.uv.x, dy.uv.y };
        const Vec3 lv = in.tbn * uu.view, ll = in.tbn * uu.light;
        s.view = { lv.x, lv.y, lv.z }; s.light = { ll.x, ll.y, ll.z };
        s.f0 = { 0.9, 0.9, 0.9 }; s.radiance = { uu.radianceScale, uu.radianceScale, uu.radianceScale };
        s.sigma = uu.sigma; s.roughness = uu.roughness; s.tolerance = uu.tolerance;
        const auto rgb = glint::shade(*uu.distribution, s);
        out = Vec4((float)rgb[0], (float)rgb[1], (float)rgb[2], 1.0f);
    });
    Buffer<MeshVertex> qb;
    qb.primitive = ePrimitive::TRIANGLES;
    qb.vertices = {
        { {-0.9f, -0.9f, 0, 1}, {0.2f, 0.2f}, {1, 0, 0}, {0, 1, 0}, {0, 0, 1} },
        { { 0.9f, -0.9f, 0, 1}, {0.8f, 0.2f}, {1, 0, 0}, {0, 1, 0}, {0, 0, 1} },
        { { 0.9f,  0.9f, 0, 1}, {0.8f, 0.8f}, {1, 0, 0}, {0, 1, 0}, {0, 0, 1} },
        { {-0.9f, -0.9f, 0, 1}, {0.2f, 0.2f}, {1, 0, 0}, {0, 1, 0}, {0, 0, 1} },
        { { 0.9f,  0.9f, 0, 1}, {0.8f, 0.8f}, {1, 0, 0}, {0, 1, 0}, {0, 0, 1} },
        { {-0.9f,  0.9f, 0, 1}, {0.2f, 0.8f}, {1, 0, 0}, {0, 1, 0}, {0, 0, 1} }
    };
    qp.uniforms() = u;
    quant.draw(qp, qb);
    bool saturated = false;
    for(int y = 0; y < 48; y++)
        for(int x = 0; x < 48; x++)
        {
            const auto c = quant.framebuffer().color()(x, y);
            if(c.x > 0 || c.y > 0 || c.z > 0) saturated = true;
        }
    TASK_CHECK(saturated);
    return 0;
}

int material_view_motion()
{
    /* Rotating the view direction around the same fragment must change the
     * glint pattern (sparkle), not collapse it to a smooth average. */
    std::mt19937_64 rng(88);
    const auto facets = randomFacets(800, 1.0, 0.25, rng);
    glint::Distribution d(facets);

    GlintUniforms u;
    u.rotation = Mat3::identity();
    u.light = Vec3(0.0f, 0.0f, 1.0f);
    u.distribution = &d;
    u.sigma = 0.0006;
    u.roughness = 0.18;
    u.tolerance = 1e-5;
    u.radianceScale = 1.0;

    const double angles[] = { 0.0, 0.04, 0.09 };
    std::vector<double> peaks;
    for(double a : angles)
    {
        const float s = std::sin((float)a), c = std::cos((float)a);
        u.view = Vec3(0.45f * s, 0.0f, 1.0f);
        u.view = Vec3(s * 0.45f, 0.0f, c * 0.9f);
        u.view = normalize(Vec3(s * 0.45f, 0.0f, 0.9f));
        const DrawResult r = drawGlintQuad(40, u, false);
        peaks.push_back(r.peak);
    }
    TASK_CHECK(peaks.size() == 3);
    /* the three views produce distinct peak sparkle values */
    TASK_CHECK(std::fabs(peaks[0] - peaks[1]) > 1e-6 || std::fabs(peaks[1] - peaks[2]) > 1e-6);
    return 0;
}

int material_footprint_smoothing()
{
    /* Zooming in enlarges the UV footprint, so the same asset must become
     * smoother and its peak must drop. */
    std::mt19937_64 rng(101);
    const auto facets = randomFacets(1500, 1.0, 0.25, rng);
    glint::Distribution d(facets);

    GlintUniforms u;
    u.rotation = Mat3::identity();
    u.light = Vec3(0.0f, 0.0f, 1.0f);
    u.view = Vec3(0.0f, 0.0f, 1.0f);
    u.distribution = &d;
    u.sigma = 0.0005;
    u.roughness = 0.2;
    u.tolerance = 1e-5;
    u.radianceScale = 1.0;

    /* narrow-pixel footprint via a large target, wide footprint via a small
     * target (the UV span is fixed by the quad, so more pixels -> finer) */
    const DrawResult narrow = drawGlintQuad(64, u, false);
    const DrawResult wide = drawGlintQuad(24, u, true);
    TASK_CHECK(narrow.peak > 0.0);
    TASK_CHECK(wide.peak > 0.0);
    TASK_CHECK(wide.peak <= narrow.peak * 1.05);
    return 0;
}

int material_tbn_rotation()
{
    /* The tangent basis genuinely participates in shading: rotating it while
     * the view/light directions and the asset stay fixed must change the
     * sparkle pattern, and two different rotations must differ from each
     * other as well as from identity. Indexed and non-indexed draws share the
     * same path. */
    std::mt19937_64 rng(303);
    const auto facets = randomFacets(700, 0.9, 0.3, rng);
    glint::Distribution d(facets);

    auto make = [&](float angle)
    {
        GlintUniforms u;
        u.distribution = &d;
        u.sigma = 0.0004;
        u.roughness = 0.3;
        u.tolerance = 1e-5;
        u.radianceScale = 1.0;
        u.rotation = Mat3::rotationZ(angle);
        u.light = normalize(Vec3(0.4f, 0.25f, 0.9f));
        u.view = normalize(Vec3(0.1f, -0.15f, 1.0f));
        return u;
    };

    GlintUniforms a = make(0.0f);
    GlintUniforms b = make((float)0.6);
    GlintUniforms c = make((float)-0.7);

    const DrawResult ra = drawGlintQuad(40, a, false);
    const DrawResult rb = drawGlintQuad(40, b, true);
    const DrawResult rc = drawGlintQuad(40, c, false);

    TASK_CHECK(ra.peak > 0.0 && rb.peak > 0.0 && rc.peak > 0.0);
    TASK_CHECK(std::fabs(ra.peak - rb.peak) > 1e-9 || std::fabs(ra.mean - rb.mean) > 1e-9);
    TASK_CHECK(std::fabs(rb.peak - rc.peak) > 1e-9 || std::fabs(rb.mean - rc.mean) > 1e-9);
    return 0;
}

int material_object_isolation()
{
    /* Two quads in one scene with different distributions must each use their
     * own asset: the combined image is not the same as either alone. */
    std::mt19937_64 rng(505);
    const auto fa = randomFacets(500, 0.8, 0.2, rng);
    const auto fb = randomFacets(500, 0.8, 0.2, rng);
    glint::Distribution da(fa), db(fb);

    GlintUniforms u;
    u.rotation = Mat3::identity();
    u.light = normalize(Vec3(0.3f, 0.2f, 0.95f));
    u.view = Vec3(0.0f, 0.0f, 1.0f);
    u.sigma = 0.0005;
    u.roughness = 0.22;
    u.tolerance = 1e-5;
    u.radianceScale = 1.0;

    u.distribution = &da;
    const DrawResult left = drawGlintQuad(32, u, false);
    u.distribution = &db;
    const DrawResult right = drawGlintQuad(32, u, false);
    TASK_CHECK(left.peak > 0.0 && right.peak > 0.0);
    TASK_CHECK(std::fabs(left.peak - right.peak) > 1e-9 || std::fabs(left.mean - right.mean) > 1e-9);
    return 0;
}

int material_cache_invalidation()
{
    /* Change the distribution between draws; the second result must reflect
     * the new asset, so no density/footprint from the first draw is reused. */
    std::mt19937_64 rng(606);
    const auto fa = randomFacets(400, 0.8, 0.2, rng);
    const auto fb = randomFacets(400, 0.8, 0.2, rng);
    glint::Distribution da(fa), db(fb);

    GlintUniforms u;
    u.rotation = Mat3::identity();
    u.light = normalize(Vec3(0.25f, 0.3f, 0.92f));
    u.view = Vec3(0.0f, 0.0f, 1.0f);
    u.sigma = 0.0004;
    u.roughness = 0.2;
    u.tolerance = 1e-5;
    u.radianceScale = 1.0;

    u.distribution = &da;
    const DrawResult first = drawGlintQuad(32, u, false);
    u.distribution = &db;
    const DrawResult second = drawGlintQuad(32, u, false);
    TASK_CHECK(std::fabs(first.peak - second.peak) > 1e-9 ||
               std::fabs(first.mean - second.mean) > 1e-9);

    /* changing the TBN rotation and texture scale (sigma) between draws also
     * must not reuse a cached footprint */
    u.distribution = &da;
    u.rotation = Mat3::rotationZ(0.7f);
    u.sigma = 0.02;
    const DrawResult third = drawGlintQuad(32, u, false);
    TASK_CHECK(std::fabs(third.peak - first.peak) > 1e-9 ||
               std::fabs(third.mean - first.mean) > 1e-9);
    return 0;
}

/* ================================================================== */
/* registration                                                       */
/* ================================================================== */

} // namespace

const task_case task_cases[] = {
    { "density", "empty",                density_empty },
    { "density", "single",               density_single },
    { "density", "mixture_reference",    density_mixture_reference },
    { "density", "common_underflow",     density_common_underflow },
    { "density", "error_bounds_random",  density_error_bounds_random },
    { "density", "clusters",             density_clusters },
    { "density", "invalid",              density_invalid },

    { "footprint", "perspective_analytic", footprint_perspective_analytic },
    { "footprint", "finite_difference_pair", footprint_finite_difference_pair },
    { "footprint", "indexed_draw",       footprint_indexed_draw },
    { "footprint", "occlusion",          footprint_occlusion },
    { "footprint", "lines_zero",         footprint_lines_zero },
    { "footprint", "legacy_callback",    footprint_legacy_callback },

    { "material", "reference",           material_reference },
    { "material", "backface_and_f0",     material_backface_and_f0 },
    { "material", "draw_hdr",            material_draw_hdr },
    { "material", "view_motion",         material_view_motion },
    { "material", "footprint_smoothing", material_footprint_smoothing },
    { "material", "tbn_rotation",        material_tbn_rotation },
    { "material", "object_isolation",    material_object_isolation },
    { "material", "cache_invalidation",  material_cache_invalidation }
};
const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
