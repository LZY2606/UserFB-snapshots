/**
 * Target checks for DevelopedStrip.
 *
 * Three groups are registered:
 *   isometry    - first fundamental form preservation and analytic development
 *                 of a cylinder and a cone frustum, plus the non-rotational
 *                 tangent developable of C(t)=(t,t^2,t^3);
 *   cut_traces  - periodic cutting, seam identity and trace mapping rules;
 *   production  - option/structure validation, grid mapping and robustness.
 *
 * This translation unit defines no main(): task_support/driver.c supplies it.
 *
 * Use of this source code is governed by a BSD-style license that can be found in
 * the LICENSE file.
 */

#include "task_support/check.h"

#include <tinynurbs/tinynurbs.h>

#include <algorithm>
#include <cmath>
#include <sstream>
#include <vector>

using namespace tinynurbs;
using glm::dvec2;
using glm::dvec3;

namespace
{

constexpr double kPi = 3.14159265358979323846;

double relErr(double a, double b)
{
    return std::abs(a - b) / std::max(1.0, std::max(std::abs(a), std::abs(b)));
}

// Full rational cylinder of radius r, height h; U domain [0,4] (quarter arcs).
RationalSurface3d makeCylinder(double r, double h)
{
    const double w = std::sqrt(0.5);
    std::vector<dvec3> ring = {{r, 0, 0},    {r, r, 0},    {0, r, 0},    {-r, r, 0},
                               {-r, 0, 0},   {-r, -r, 0},  {0, -r, 0},   {r, -r, 0},
                               {r, 0, 0}};
    std::vector<double> wts = {1, w, 1, w, 1, w, 1, w, 1};
    RationalSurface3d s;
    s.degree_u = 2;
    s.degree_v = 1;
    s.knots_u = {0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 4};
    s.knots_v = {0, 0, 1, 1};
    std::vector<dvec3> cp;
    std::vector<double> sw;
    for (size_t i = 0; i < ring.size(); ++i)
    {
        cp.push_back(ring[i]);
        cp.push_back(ring[i] + dvec3(0, 0, h));
        sw.push_back(wts[i]);
        sw.push_back(wts[i]);
    }
    s.control_points = {9, 2, cp};
    s.weights = {9, 2, sw};
    return s;
}

// Closed rational conical frustum between radii r0 (z=0) and r1 (z=h).
RationalSurface3d makeFrustum(double r0, double r1, double h)
{
    const double w = std::sqrt(0.5);
    auto ring = [&](double r, double z) {
        return std::vector<dvec3>{{r, 0, z},    {r, r, z},    {0, r, z},   {-r, r, z},
                                  {-r, 0, z},   {-r, -r, z},  {0, -r, z},  {r, -r, z},
                                  {r, 0, z}};
    };
    auto A = ring(r0, 0);
    auto B = ring(r1, h);
    std::vector<double> wts = {1, w, 1, w, 1, w, 1, w, 1};
    RationalSurface3d s;
    s.degree_u = 2;
    s.degree_v = 1;
    s.knots_u = {0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 4};
    s.knots_v = {0, 0, 1, 1};
    std::vector<dvec3> cp;
    std::vector<double> sw;
    for (size_t i = 0; i < A.size(); ++i)
    {
        cp.push_back(A[i]);
        cp.push_back(B[i]);
        sw.push_back(wts[i]);
        sw.push_back(wts[i]);
    }
    s.control_points = {9, 2, cp};
    s.weights = {9, 2, sw};
    return s;
}

// Cubic monomial curve P(u)=c0+c1 u+c2 u^2+c3 u^3 as a cubic Bezier polygon.
std::vector<dvec3> cubicBezier(dvec3 c0, dvec3 c1, dvec3 c2, dvec3 c3)
{
    return {c0, c0 + c1 / 3.0, c0 + 2.0 * c1 / 3.0 + c2 / 3.0, c0 + c1 + c2 + c3};
}

// Tangent developable of C(t)=(t,t^2,t^3): edges C+.25 C' and C+.5 C'.
RationalSurface3d makeTangentDevelopable()
{
    dvec3 a0(.25, 0, 0), a1(1, .5, 0), a2(0, 1, .75), a3(0, 0, 1);
    dvec3 b0(.5, 0, 0), b1(1, 1, 0), b2(0, 1, 1.5), b3(0, 0, 1);
    auto Ab = cubicBezier(a0, a1, a2, a3);
    auto Bb = cubicBezier(b0, b1, b2, b3);
    RationalSurface3d s;
    s.degree_u = 3;
    s.degree_v = 1;
    s.knots_u = {0, 0, 0, 0, 1, 1, 1, 1};
    s.knots_v = {0, 0, 1, 1};
    std::vector<dvec3> cp;
    for (size_t i = 0; i < 4; ++i)
    {
        cp.push_back(Ab[i]);
        cp.push_back(Bb[i]);
    }
    s.control_points = {4, 2, cp};
    s.weights = {4, 2, std::vector<double>(8, 1.0)};
    return s;
}

void metricAt(const RationalSurface3d &s, double u, double v, double &E, double &G, double &F)
{
    auto d = surfaceDerivatives(s, 1, u, v);
    E = glm::dot(d(1, 0), d(1, 0));
    G = glm::dot(d(0, 1), d(0, 1));
    F = glm::dot(d(1, 0), d(0, 1));
}

double worstMetricRel(const DevelopedStrip &ds, const RationalSurface3d &s, int nu, int nv)
{
    double worst = 0.0;
    for (int i = 0; i < nu; ++i)
    {
        double fu = (i + 0.37) / nu;
        double u = ds.uMin() + fu * (ds.uMax() - ds.uMin());
        for (int j = 0; j < nv; ++j)
        {
            double fv = (j + 0.5) / nv;
            double v = ds.vMin() + fv * (ds.vMax() - ds.vMin());
            double E, G, F;
            metricAt(s, u, v, E, G, F);
            FlatPoint fp = ds.evaluate(u, v);
            double Ee = glm::dot(fp.derivative_u, fp.derivative_u);
            double Ge = glm::dot(fp.derivative_v, fp.derivative_v);
            double Fe = glm::dot(fp.derivative_u, fp.derivative_v);
            worst = std::max({worst, relErr(Ee, E), relErr(Ge, G), relErr(Fe, F)});
        }
    }
    return worst;
}

// Fine 3D polyline length of a straight UV segment, used as the metric reference.
double referenceCurveLength(const RationalSurface3d &s, dvec2 p0, dvec2 p1, int n = 2000)
{
    double len = 0.0;
    dvec3 prev = surfacePoint(s, p0.x, p0.y);
    for (int i = 1; i <= n; ++i)
    {
        double t = static_cast<double>(i) / n;
        dvec2 uv = p0 + t * (p1 - p0);
        dvec3 cur = surfacePoint(s, uv.x, uv.y);
        len += glm::length(cur - prev);
        prev = cur;
    }
    return len;
}

} // namespace

// ===========================================================================
// isometry group
// ===========================================================================

static int isometryCylinder()
{
    const double r = 1.0, h = 2.0;
    RationalSurface3d s = makeCylinder(r, h);
    DevelopOptions opt;
    DevelopedStrip ds(s, true, opt);
    TASK_CHECK(ds.workUsed() <= static_cast<size_t>(opt.work_limit));

    // Bottom edge developed length equals the analytic circumference.
    double arc = 0.0;
    const int N = 400;
    dvec2 prev = ds.evaluate(ds.uMin(), ds.vMin()).point;
    for (int i = 1; i <= N; ++i)
    {
        double u = ds.uMin() + (ds.uMax() - ds.uMin()) * i / N;
        dvec2 cur = ds.evaluate(u, ds.vMin()).point;
        arc += glm::length(cur - prev);
        prev = cur;
    }
    TASK_CHECK(relErr(arc, 2 * kPi * r) < 1e-5);

    // Ruling length and the right angle between the developed edge families.
    double rl = glm::length(ds.evaluate(1.3, ds.vMax()).point -
                            ds.evaluate(1.3, ds.vMin()).point);
    TASK_CHECK(relErr(rl, h) < 1e-6);
    FlatPoint fp = ds.evaluate(1.3, ds.vMin());
    TASK_CHECK(std::abs(glm::dot(fp.derivative_u, fp.derivative_v)) < 1e-7);
    TASK_CHECK(worstMetricRel(ds, s, 25, 5) < 1e-6);
    return 0;
}

static int isometryFrustum()
{
    const double r0 = 1.0, r1 = 0.6, h = 2.0;
    RationalSurface3d s = makeFrustum(r0, r1, h);
    DevelopedStrip ds(s, true, DevelopOptions{});

    double slant = std::sqrt(h * h + (r1 - r0) * (r1 - r0));
    double rl = glm::length(ds.evaluate(2.1, ds.vMax()).point -
                            ds.evaluate(2.1, ds.vMin()).point);
    TASK_CHECK(relErr(rl, slant) < 1e-6);

    double arc = 0.0;
    const int N = 400;
    dvec2 prev = ds.evaluate(ds.uMin(), ds.vMin()).point;
    for (int i = 1; i <= N; ++i)
    {
        double u = ds.uMin() + (ds.uMax() - ds.uMin()) * i / N;
        dvec2 cur = ds.evaluate(u, ds.vMin()).point;
        arc += glm::length(cur - prev);
        prev = cur;
    }
    TASK_CHECK(relErr(arc, 2 * kPi * r0) < 1e-5);

    // Angle between ruling and U tangent is the same in 3D and the plane.
    double u = 1.7, v = 0.5;
    double E, G, F;
    metricAt(s, u, v, E, G, F);
    double angle3d = std::acos(F / std::sqrt(E * G));
    FlatPoint p = ds.evaluate(u, v);
    double Ef = glm::dot(p.derivative_u, p.derivative_u);
    double Gf = glm::dot(p.derivative_v, p.derivative_v);
    double Ff = glm::dot(p.derivative_u, p.derivative_v);
    double angleFlat = std::acos(Ff / std::sqrt(Ef * Gf));
    TASK_CHECK(relErr(angleFlat, angle3d) < 1e-6);
    TASK_CHECK(worstMetricRel(ds, s, 25, 5) < 1e-6);
    return 0;
}

static int isometryTangentDevelopable()
{
    RationalSurface3d s = makeTangentDevelopable();
    DevelopedStrip ds(s, false, DevelopOptions{});
    TASK_CHECK(worstMetricRel(ds, s, 30, 5) < 1e-6);

    // A mapped trace length matches the intrinsic 3D metric integral.
    dvec2 p0(0.1, 0.2), p1(0.9, 0.8);
    TracePolyline tr;
    tr.id = 1;
    tr.uv = {p0, p1};
    auto mapped = ds.mapTraces({tr});
    double flatLen = 0.0;
    for (size_t i = 1; i < mapped.size(); ++i)
    {
        if (mapped[i].segment_index == mapped[i - 1].segment_index ||
            mapped[i].t >= mapped[i - 1].t)
        {
            flatLen += glm::length(mapped[i].flat - mapped[i - 1].flat);
        }
    }
    double ref = referenceCurveLength(s, p0, p1);
    TASK_CHECK(relErr(flatLen, ref) < 1e-5);

    // Every ruling stays straight and keeps its length.
    for (double u : {0.2, 0.5, 0.8})
    {
        dvec3 a3 = surfacePoint(s, u, 0.0), b3 = surfacePoint(s, u, 1.0);
        dvec2 af = ds.evaluate(u, 0.0).point, bf = ds.evaluate(u, 1.0).point;
        TASK_CHECK(relErr(glm::length(bf - af), glm::length(b3 - a3)) < 1e-6);
    }
    return 0;
}

static int isometryDomainKnotAndInvariance()
{
    RationalSurface3d s;
    s.degree_u = 2;
    s.degree_v = 1;
    s.knots_u = {2, 2, 2, 5, 5, 5};
    s.knots_v = {10, 10, 14, 14};
    s.control_points = {3, 2,
                        {dvec3(0, 0, 0), dvec3(0, 4, 0), dvec3(1.5, 0, 0),
                         dvec3(1.5, 4, 0), dvec3(3, 0, 0), dvec3(3, 4, 0)}};
    double w = std::sqrt(0.5);
    s.weights = {3, 2, {1, 1, w, w, 1, 1}};

    DevelopedStrip d0(s, false, DevelopOptions{});
    TASK_CHECK(std::abs(d0.uMin() - 2.0) < 1e-12 && std::abs(d0.vMax() - 14.0) < 1e-12);

    // Knot insertion preserves the geometry and the development.
    RationalSurface3d inserted = surfaceKnotInsertU(s, 3.5, 1);
    DevelopedStrip d1(inserted, false, DevelopOptions{});
    double maxd = 0.0;
    for (int i = 0; i <= 20; ++i)
        for (int j = 0; j <= 5; ++j)
        {
            double u = 2 + 3.0 * i / 20, v = 10 + 4.0 * j / 5;
            maxd = std::max(maxd, glm::length(d0.evaluate(u, v).point -
                                              d1.evaluate(u, v).point));
        }
    TASK_CHECK(maxd < 1e-10);

    // Uniform weight scaling does not change rational geometry.
    RationalSurface3d scaled = s;
    for (size_t i = 0; i < scaled.weights.size(); ++i) scaled.weights[i] *= 2.5;
    DevelopedStrip d2(scaled, false, DevelopOptions{});
    double maxw = 0.0;
    for (int i = 0; i <= 20; ++i)
        for (int j = 0; j <= 5; ++j)
        {
            double u = 2 + 3.0 * i / 20, v = 10 + 4.0 * j / 5;
            maxw = std::max(maxw, glm::length(d0.evaluate(u, v).point -
                                              d2.evaluate(u, v).point));
        }
    TASK_CHECK(maxw < 1e-10);

    // A rigid body motion leaves the intrinsic development unchanged.
    RationalSurface3d moved = s;
    dvec3 tau(7, -3, 11);
    for (size_t i = 0; i < moved.control_points.size(); ++i)
    {
        dvec3 p = moved.control_points[i];
        moved.control_points[i] = dvec3(-p.y, p.x, p.z) + tau;
    }
    DevelopedStrip d3(moved, false, DevelopOptions{});
    double maxr = 0.0;
    for (int i = 0; i <= 20; ++i)
        for (int j = 0; j <= 5; ++j)
        {
            double u = 2 + 3.0 * i / 20, v = 10 + 4.0 * j / 5;
            maxr = std::max(maxr, glm::length(d0.evaluate(u, v).point -
                                              d3.evaluate(u, v).point));
        }
    TASK_CHECK(maxr < 1e-10);
    return 0;
}

static int isometryRejectsTwistAndBudget()
{
    // A genuinely non-developable ruled strip must be refused.
    RationalSurface3d twist;
    twist.degree_u = 1;
    twist.degree_v = 1;
    twist.knots_u = {0, 0, 1, 1};
    twist.knots_v = {0, 0, 1, 1};
    twist.control_points = {2, 2,
                            {dvec3(0, 0, 0), dvec3(0, 1, 0), dvec3(1, 0, 0.5),
                             dvec3(1, 1, -0.5)}};
    twist.weights = {2, 2, {1, 1, 1, 1}};
    bool rejected = false;
    try
    {
        DevelopedStrip bad(twist, false, DevelopOptions{});
    }
    catch (const std::runtime_error &)
    {
        rejected = true;
    }
    TASK_CHECK(rejected);

    // A perturbation that keeps the end rulings exact still breaks
    // developability in the interior and must not slip through.
    RationalSurface3d tan0 = makeTangentDevelopable();
    RationalSurface3d pert = tan0;
    pert.control_points(1, 1) = pert.control_points(1, 1) + dvec3(0.35, 0.0, 0.2);
    pert.weights(1, 1) = pert.weights(1, 0);
    bool pertRejected = false;
    try
    {
        DevelopedStrip bad(pert, false, DevelopOptions{});
    }
    catch (const std::runtime_error &)
    {
        pertRejected = true;
    }
    TASK_CHECK(pertRejected);

    // Exhausting the work budget throws runtime_error; a retry with the normal
    // budget succeeds and leaves a usable workspace.
    DevelopOptions tiny;
    tiny.work_limit = 25;
    bool budgetFailed = false;
    try
    {
        DevelopedStrip bad(makeCylinder(1, 2), true, tiny);
    }
    catch (const std::runtime_error &)
    {
        budgetFailed = true;
    }
    TASK_CHECK(budgetFailed);
    DevelopedStrip retry(makeCylinder(1, 2), true, DevelopOptions{});
    TASK_CHECK(worstMetricRel(retry, makeCylinder(1, 2), 10, 3) < 1e-6);
    return 0;
}

// ===========================================================================
// cut_traces group
// ===========================================================================

static int cutTracesSeamIdentity()
{
    RationalSurface3d s = makeCylinder(1, 2);
    DevelopedStrip ds(s, true, DevelopOptions{});

    FlatPoint lo = ds.evaluate(ds.uMin(), 0.5);
    FlatPoint hi = ds.evaluate(ds.uMax(), 0.5);
    TASK_CHECK(glm::length(hi.point - lo.point) > 1.0); // cut sides stay apart
    TASK_CHECK(glm::length(ds.evaluate3d(ds.uMin(), 0.5) -
                           ds.evaluate3d(ds.uMax(), 0.5)) < 1e-12);

    // Forward crossing, then reverse across the same seam.
    TracePolyline tr;
    tr.id = 3;
    tr.uv = {dvec2(3.5, 0.5), dvec2(4.5, 0.5), dvec2(3.5, 0.5)};
    auto pts = ds.mapTraces({tr});
    TASK_CHECK(pts.size() >= 4);

    // The crossing emits two cut records: coincident in 3D but on the two
    // distinct planar cut lines (one at the low cut, one at the high cut).
    double seamWidth = 0.0;
    {
        FlatPoint lo = ds.evaluate(ds.uMin(), 0.5);
        FlatPoint hi = ds.evaluate(ds.uMax(), 0.5);
        seamWidth = glm::length(hi.point - lo.point);
    }
    bool foundCutPair = false;
    for (size_t i = 1; i < pts.size(); ++i)
    {
        bool rawSeam =
            std::abs(pts[i - 1].u - ds.uMax()) < 1e-9 ||
            std::abs(pts[i].u - ds.uMax()) < 1e-9;
        bool same3d = glm::length(pts[i].point3d - pts[i - 1].point3d) < 1e-9;
        bool apartFlat =
            std::abs(glm::length(pts[i].flat - pts[i - 1].flat) - seamWidth) < 1e-6;
        if (rawSeam && same3d && apartFlat) foundCutPair = true;
    }
    TASK_CHECK(foundCutPair);

    // Away from the explicit cut transition, consecutive output points stay
    // close (no segment is connected straight across the cut in the plane).
    for (size_t i = 1; i < pts.size(); ++i)
    {
        double d = glm::length(pts[i].flat - pts[i - 1].flat);
        bool cutTransition = std::abs(d - seamWidth) < 1e-6;
        TASK_CHECK(cutTransition || d < 1.0);
    }
    return 0;
}

static int cutTracesExactSeamVertex()
{
    RationalSurface3d s = makeCylinder(1, 2);
    DevelopedStrip ds(s, true, DevelopOptions{});

    // A vertex sitting exactly on the seam must not create an empty segment.
    TracePolyline tr;
    tr.id = 4;
    tr.uv = {dvec2(3.0, 0.3), dvec2(4.0, 0.3), dvec2(5.0, 0.3)};
    auto pts = ds.mapTraces({tr});
    for (const auto &p : pts) TASK_CHECK(std::isfinite(p.flat.x) && std::isfinite(p.flat.y));

    // Every reported point carries both raw and domain U/V.
    for (const auto &p : pts)
    {
        TASK_CHECK(p.domain_u >= ds.uMin() - 1e-12 && p.domain_u <= ds.uMax() + 1e-12);
        TASK_CHECK(p.domain_v >= ds.vMin() - 1e-12 && p.domain_v <= ds.vMax() + 1e-12);
    }

    // A whole polyline walking along the seam is assigned to the minimum side.
    TracePolyline seamLine;
    seamLine.id = 5;
    seamLine.uv = {dvec2(4.0, 0.0), dvec2(4.0, 1.0)};
    auto sp = ds.mapTraces({seamLine});
    TASK_CHECK(sp.size() >= 2);
    for (const auto &p : sp) TASK_CHECK(std::abs(p.domain_u - ds.uMin()) < 1e-9);
    return 0;
}

static int cutTracesPeriodTranslation()
{
    RationalSurface3d s = makeCylinder(1, 2);
    DevelopedStrip ds(s, true, DevelopOptions{});
    TracePolyline a, b;
    a.id = 1;
    b.id = 1;
    a.uv = {dvec2(0.2, 0.4), dvec2(3.7, 0.4)};
    double period = ds.uMax() - ds.uMin();
    b.uv = {dvec2(0.2 + period, 0.4), dvec2(3.7 + period, 0.4)};
    auto pa = ds.mapTraces({a});
    auto pb = ds.mapTraces({b});
    TASK_CHECK(pa.size() == pb.size());
    // Translating every input U by an integer period gives identical planar
    // output (the canonical single-band development), while raw U differs.
    double maxFlat = 0.0, maxRawU = 0.0;
    for (size_t i = 0; i < pa.size(); ++i)
    {
        maxFlat = std::max(maxFlat, glm::length(pa[i].flat - pb[i].flat));
        maxRawU = std::max(maxRawU, std::abs(pa[i].u - pb[i].u));
        TASK_CHECK(pa[i].id == pb[i].id && pa[i].segment_index == pb[i].segment_index);
    }
    TASK_CHECK(maxFlat < 1e-12);
    TASK_CHECK(std::abs(maxRawU - period) < 1e-12);
    return 0;
}

static int cutTracesOpenRejectsOutside()
{
    RationalSurface3d s = makeTangentDevelopable();
    DevelopedStrip ds(s, false, DevelopOptions{});
    TracePolyline bad;
    bad.id = 1;
    bad.uv = {dvec2(-0.4, 0.5), dvec2(0.5, 0.5)};
    bool threw = false;
    try
    {
        ds.mapTraces({bad});
    }
    catch (const std::invalid_argument &)
    {
        threw = true;
    }
    TASK_CHECK(threw);

    bool threwEval = false;
    try
    {
        ds.evaluate(1.3, 0.5);
    }
    catch (const std::invalid_argument &)
    {
        threwEval = true;
    }
    TASK_CHECK(threwEval);
    return 0;
}

static int cutTracesNoKnotCrossingAndFields()
{
    RationalSurface3d s = makeCylinder(1, 2);
    DevelopedStrip ds(s, true, DevelopOptions{});
    TracePolyline tr;
    tr.id = 9;
    tr.uv = {dvec2(0.2, 0.2), dvec2(3.9, 0.9)};
    auto pts = ds.mapTraces({tr});
    TASK_CHECK(pts.size() >= 4);
    for (const auto &p : pts)
    {
        TASK_CHECK(p.id == 9);
        TASK_CHECK(p.t >= -1e-12 && p.t <= 1.0 + 1e-12);
        TASK_CHECK(std::isfinite(p.point3d.x));
    }
    // No output segment spans a knot line in domain U.
    for (size_t i = 1; i < pts.size(); ++i)
    {
        if (pts[i].segment_index != pts[i - 1].segment_index) continue;
        double lo = std::min(pts[i - 1].domain_u, pts[i].domain_u);
        double hi = std::max(pts[i - 1].domain_u, pts[i].domain_u);
        for (double k : {1.0, 2.0, 3.0})
        {
            TASK_CHECK(!(lo < k - 1e-12 && hi > k + 1e-12));
        }
    }
    // Different ids are reported independently and never merged.
    TracePolyline other = tr;
    other.id = 10;
    auto two = ds.mapTraces({tr, other});
    size_t n9 = 0, n10 = 0;
    for (const auto &p : two)
    {
        if (p.id == 9) ++n9;
        if (p.id == 10) ++n10;
    }
    TASK_CHECK(n9 > 0 && n10 > 0 && n9 == n10);
    return 0;
}

// ===========================================================================
// production group
// ===========================================================================

static int productionGridAndCorrespondence()
{
    RationalSurface3d s = makeCylinder(1, 2);
    DevelopedStrip ds(s, true, DevelopOptions{});
    std::vector<double> us = {0, 1, 2, 3, 4};
    std::vector<double> vs = {0, 0.5, 1};
    FlatGrid grid = ds.mapGrid(us, vs);
    TASK_CHECK(grid.num_u == us.size() && grid.num_v == vs.size());
    TASK_CHECK(grid.vertices.size() == us.size() * vs.size());
    TASK_CHECK(grid.triangles.size() == 2 * (us.size() - 1) * (vs.size() - 1));

    // Each corner keeps its original UV and matching 2D/3D positions.
    for (size_t i = 0; i < us.size(); ++i)
        for (size_t j = 0; j < vs.size(); ++j)
        {
            const GridVertex &gv = grid.vertices[i * vs.size() + j];
            TASK_CHECK(std::abs(gv.uv.x - us[i]) < 1e-12 &&
                       std::abs(gv.uv.y - vs[j]) < 1e-12);
            TASK_CHECK(glm::length(gv.point3d - surfacePoint(s, us[i], vs[j])) < 1e-10);
            TASK_CHECK(glm::length(gv.flat - ds.evaluate(us[i], vs[j]).point) < 1e-10);
        }
    // The two cut columns are independent vertices with distinct flat points.
    dvec2 cutA = grid.vertices[0].flat;
    dvec2 cutB = grid.vertices[(us.size() - 1) * vs.size()].flat;
    TASK_CHECK(glm::length(cutA - cutB) > 1.0);

    // A grid missing a knot line is rejected.
    bool threw = false;
    try
    {
        ds.mapGrid({0, 2, 3, 4}, vs);
    }
    catch (const std::invalid_argument &)
    {
        threw = true;
    }
    TASK_CHECK(threw);
    return 0;
}

static int productionValidation()
{
    RationalSurface3d s = makeTangentDevelopable();

    bool badDegree = false;
    {
        RationalSurface3d t = s;
        t.degree_v = 2;
        try
        {
            DevelopedStrip d(t, false, DevelopOptions{});
        }
        catch (const std::invalid_argument &)
        {
            badDegree = true;
        }
    }
    TASK_CHECK(badDegree);

    bool badWeights = false;
    {
        RationalSurface3d t = s;
        t.weights(0, 1) = t.weights(0, 0) * 1.5;
        try
        {
            DevelopedStrip d(t, false, DevelopOptions{});
        }
        catch (const std::invalid_argument &)
        {
            badWeights = true;
        }
    }
    TASK_CHECK(badWeights);

    bool badOption = false;
    try
    {
        DevelopOptions o;
        o.chord_tolerance = 0;
        DevelopedStrip d(s, false, o);
    }
    catch (const std::invalid_argument &)
    {
        badOption = true;
    }
    TASK_CHECK(badOption);

    // Requesting closure on an open strip is a runtime failure.
    bool badClosure = false;
    try
    {
        DevelopedStrip d(s, true, DevelopOptions{});
    }
    catch (const std::runtime_error &)
    {
        badClosure = true;
    }
    TASK_CHECK(badClosure);

    // A ruled strip whose directrix makes a real corner at an interior knot is
    // position continuous but tangent discontinuous and must be refused.
    RationalSurface3d corner;
    corner.degree_u = 1;
    corner.degree_v = 1;
    corner.knots_u = {0, 0, 1, 2, 2}; // interior knot 1 with multiplicity = degree
    corner.knots_v = {0, 0, 1, 1};
    corner.control_points = {3, 2,
                             {dvec3(0, 0, 0), dvec3(0, 0, 1),
                              dvec3(1, 0, 0), dvec3(1, 0, 1),
                              dvec3(1, 1, 0), dvec3(1, 1, 1)}};
    corner.weights = {3, 2, std::vector<double>(6, 1.0)};
    bool c0Rejected = false;
    try
    {
        DevelopedStrip d(corner, false, DevelopOptions{});
    }
    catch (const std::runtime_error &)
    {
        c0Rejected = true;
    }
    TASK_CHECK(c0Rejected);
    return 0;
}

static int productionOwnershipAndBaseline()
{
    RationalSurface3d s = makeTangentDevelopable();
    DevelopedStrip ds(s, false, DevelopOptions{});
    FlatPoint before = ds.evaluate(0.5, 0.5);

    // Mutating the caller's surface after construction leaves the map intact.
    s.control_points(0, 0) = dvec3(99, 99, 99);
    FlatPoint after = ds.evaluate(0.5, 0.5);
    TASK_CHECK(glm::length(before.point - after.point) < 1e-12);

    // Returned trace data is independent storage.
    TracePolyline tr;
    tr.id = 1;
    tr.uv = {dvec2(0.1, 0.1), dvec2(0.9, 0.9)};
    auto pts = ds.mapTraces({tr});
    size_t n = pts.size();
    pts.clear();
    auto pts2 = ds.mapTraces({tr});
    TASK_CHECK(pts2.size() == n && !pts2.empty());

    // The original surface OBJ interface still works.
    std::ostringstream os;
    RationalSurface3d cyl = makeCylinder(1, 2);
    surfaceSaveOBJ(os, cyl);
    TASK_CHECK(os.str().find("cstype rat bspline") != std::string::npos);
    TASK_CHECK(surfaceIsValid(cyl));
    return 0;
}

static int productionAnchorConvention()
{
    RationalSurface3d s = makeFrustum(1.2, 0.8, 1.5);
    DevelopedStrip ds(s, true, DevelopOptions{});
    FlatPoint corner = ds.evaluate(ds.uMin(), ds.vMin());
    TASK_CHECK(glm::length(corner.point) < 1e-10);            // lower left at origin
    TASK_CHECK(std::abs(corner.derivative_v.y) < 1e-9);       // V growth along +X
    TASK_CHECK(corner.derivative_v.x > 0.0);
    TASK_CHECK(corner.derivative_u.y > 0.0);                  // U perpendicular to +Y
    return 0;
}

static int productionChordTolerance()
{
    RationalSurface3d s = makeCylinder(1, 2);
    DevelopOptions tight;
    tight.chord_tolerance = 1e-7;
    DevelopedStrip ds(s, true, tight);
    DevelopedStrip loose(s, true, DevelopOptions{});
    TracePolyline tr;
    tr.id = 1;
    tr.uv = {dvec2(0.1, 0.2), dvec2(3.9, 0.8)};
    auto pt = ds.mapTraces({tr});
    auto pl = loose.mapTraces({tr});
    TASK_CHECK(pt.size() >= pl.size()); // tighter tolerance yields >= pieces

    // Verify the three-sample chord criterion on every output segment.
    for (size_t i = 1; i < pt.size(); ++i)
    {
        if (pt[i].segment_index != pt[i - 1].segment_index) continue;
        const TracePoint &a = pt[i - 1];
        const TracePoint &b = pt[i];
        double scale = std::max(1.0, glm::length(b.flat - a.flat));
        for (double f : {0.25, 0.5, 0.75})
        {
            dvec2 uv;
            uv.x = a.u + (b.u - a.u) * f;
            uv.y = a.v + (b.v - a.v) * f;
            FlatPoint exact = ds.evaluate(uv.x, uv.y);
            dvec2 chord = a.flat + f * (b.flat - a.flat);
            TASK_CHECK(glm::length(exact.point - chord) / scale <= tight.chord_tolerance * 10);
        }
    }
    return 0;
}

// ===========================================================================
// Registration
// ===========================================================================

extern const struct task_case task_cases[];
const struct task_case task_cases[] = {
    {"isometry", "cylinder_analytic", isometryCylinder},
    {"isometry", "cone_frustum_analytic", isometryFrustum},
    {"isometry", "tangent_developable_metric", isometryTangentDevelopable},
    {"isometry", "domain_knot_invariance", isometryDomainKnotAndInvariance},
    {"isometry", "reject_twist_and_budget", isometryRejectsTwistAndBudget},

    {"cut_traces", "seam_identity", cutTracesSeamIdentity},
    {"cut_traces", "exact_seam_vertex", cutTracesExactSeamVertex},
    {"cut_traces", "period_translation", cutTracesPeriodTranslation},
    {"cut_traces", "open_rejects_outside", cutTracesOpenRejectsOutside},
    {"cut_traces", "no_knot_crossing_fields", cutTracesNoKnotCrossingAndFields},

    {"production", "grid_correspondence", productionGridAndCorrespondence},
    {"production", "structure_validation", productionValidation},
    {"production", "ownership_and_baseline", productionOwnershipAndBaseline},
    {"production", "anchor_convention", productionAnchorConvention},
    {"production", "chord_tolerance", productionChordTolerance},
};
const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
