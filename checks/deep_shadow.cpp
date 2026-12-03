// Acceptance checks for the deep transmissive shadow map.
//
// Registers three groups with task_support/check.h:
//   events       - rasterized boundary events / winding / intervals
//   compression  - exact internal-extremum error and optimal subsequence
//   rendering    - double bilinear query and a real Renderer Program draw
//
// This file defines no main(); task_support/driver.c provides it.

#include "task_support/check.h"

#include "deep_shadow.h"
#include "renderer.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdint>
#include <random>
#include <string>
#include <tuple>
#include <vector>

using namespace deep_shadow;

namespace {

constexpr double kPi = 3.1415926535897932384626433832795;

bool nearEq(double a, double b, double eps)
{
    double d = std::fabs(a - b);
    double s = std::max(1.0, std::max(std::fabs(a), std::fabs(b)));
    return d <= eps * s;
}

// ---------------------------------------------------------------------------
// Program-generated geometry
// ---------------------------------------------------------------------------

// Axis-aligned closed oriented box with the verified outward winding used by
// the implementation probes.
Mesh boxMesh(double x0, double y0, double z0, double x1, double y1, double z1)
{
    Mesh m;
    m.vertices = {
        DVec3(x0, y0, z0), DVec3(x1, y0, z0), DVec3(x1, y1, z0), DVec3(x0, y1, z0),
        DVec3(x0, y0, z1), DVec3(x1, y0, z1), DVec3(x1, y1, z1), DVec3(x0, y1, z1)};
    m.triangles = {
        0, 2, 1, 0, 3, 2,   // low z  (outward -z), shared diagonal 0-2
        4, 5, 6, 4, 6, 7,   // high z (outward +z), shared diagonal 4-6
        0, 1, 5, 0, 5, 4,   // y0 face (-y)
        3, 6, 2, 3, 7, 6,   // y1 face (+y)
        0, 7, 3, 0, 4, 7,   // x0 face (-x)
        1, 2, 6, 1, 6, 5};  // x1 face (+x)
    return m;
}

// Ear clipping for a simple CCW polygon given as (x, z) points (the C shell
// cross-section plane). Returns triangle index triples in polygon order.
static std::vector<std::array<int, 3>> earClipXZ(const std::vector<DVec3>& poly)
{
    int n = static_cast<int>(poly.size());
    std::vector<int> idx(n);
    for (int i = 0; i < n; ++i) idx[i] = i;

    auto cross2 = [&](int a, int b, int c) {
        return (poly[b].x - poly[a].x) * (poly[c].z - poly[a].z) -
               (poly[c].x - poly[a].x) * (poly[b].z - poly[a].z);
    };
    auto insideTri = [&](int q, int a, int b, int c) {
        auto edgeSign = [&](int p, int r) {
            return (poly[r].x - poly[p].x) * (poly[q].z - poly[p].z) -
                   (poly[r].z - poly[p].z) * (poly[q].x - poly[p].x);
        };
        return edgeSign(a, b) >= 0.0 && edgeSign(b, c) >= 0.0 && edgeSign(c, a) >= 0.0;
    };

    std::vector<std::array<int, 3>> tris;
    int guard = 0;
    while (idx.size() > 2 && guard++ < 4 * n + 16)
    {
        bool clipped = false;
        for (size_t i = 0; i < idx.size(); ++i)
        {
            int a = idx[(i + idx.size() - 1) % idx.size()];
            int b = idx[i];
            int c = idx[(i + 1) % idx.size()];
            if (cross2(a, b, c) <= 0.0) continue; // convex ear for CCW
            bool ear = true;
            for (int q : idx)
            {
                if (q == a || q == b || q == c) continue;
                if (insideTri(q, a, b, c)) { ear = false; break; }
            }
            if (ear)
            {
                tris.push_back({a, b, c});
                idx.erase(idx.begin() + static_cast<long>(i));
                clipped = true;
                break;
            }
        }
        if (!clipped) break;
    }
    return tris;
}

// Program-generated connected, closed, non-convex C-shaped shell: a C cross
// section in the XZ plane (opening toward +x) extruded along Y in [0,1].
// A +Z ray at (x=1.75, y=0.375) passes through the two arms and collects
// four exact planar crossings at z = -2, -1, +1, +2.
Mesh cShellMesh()
{
    // CCW C polygon in (x, z): outer rectangle [-2,2]x[-2,2] minus the
    // notch [-1,2]x[-1,1] open toward +x.
    std::vector<DVec3> P = {
        DVec3(-2.0, 0.0, -2.0), DVec3(2.0, 0.0, -2.0),
        DVec3(2.0, 0.0, -1.0),  DVec3(-1.0, 0.0, -1.0),
        DVec3(-1.0, 0.0, 1.0),  DVec3(2.0, 0.0, 1.0),
        DVec3(2.0, 0.0, 2.0),   DVec3(-2.0, 0.0, 2.0)};

    Mesh m;
    for (const DVec3& p : P)
    {
        m.vertices.push_back(DVec3(p.x, 0.0, p.z)); // index 2*k   : y=0
        m.vertices.push_back(DVec3(p.x, 1.0, p.z)); // index 2*k+1 : y=1
    }

    // Extruded side walls with outward winding (derived from the CCW XZ
    // polygon's right-hand edge normal).
    for (int k = 0; k < 8; ++k)
    {
        int k1 = (k + 1) % 8;
        int A = 2 * k, B = 2 * k1, C = 2 * k1 + 1, D = 2 * k + 1;
        m.triangles.push_back(A); m.triangles.push_back(C); m.triangles.push_back(B);
        m.triangles.push_back(A); m.triangles.push_back(D); m.triangles.push_back(C);
    }

    // Concave caps via ear clipping. y=0 cap outward is -Y (CCW XZ order);
    // y=1 cap outward is +Y (reversed order).
    for (const auto& t : earClipXZ(P))
    {
        int a = t[0], b = t[1], c = t[2];
        m.triangles.push_back(2 * a);     m.triangles.push_back(2 * b);     m.triangles.push_back(2 * c);
        m.triangles.push_back(2 * c + 1); m.triangles.push_back(2 * b + 1); m.triangles.push_back(2 * a + 1);
    }
    return m;
}

LightSetup squareLight(double rectHalf, int pixels, double nearZ, double farZ)
{
    LightSetup L;
    L.lightView = DMat4::identity();
    L.rect = DRect(-rectHalf, -rectHalf, rectHalf, rectHalf);
    L.width = L.height = pixels;
    L.nearZ = nearZ;
    L.farZ = farZ;
    return L;
}

// Independent double bilinear reference built only from the published
// compressed per-pixel curves.
double refBilinear(const DeepShadowMap& map, double lx, double ly, double z)
{
    const DRect& r = map.rect();
    double u = (lx - r.minX) / r.width() * map.width();
    double v = (ly - r.minY) / r.height() * map.height();
    double gx = u - 0.5, gy = v - 0.5;
    int i0 = static_cast<int>(std::floor(gx));
    int j0 = static_cast<int>(std::floor(gy));
    double tx = gx - static_cast<double>(i0);
    double ty = gy - static_cast<double>(j0);
    int W = map.width(), H = map.height();
    auto ci = [](int i, int n) { return std::clamp(i, 0, n - 1); };
    auto T = [&](int i, int j) { return std::clamp(map.transmission(ci(i, W), ci(j, H), z), 0.0, 1.0); };
    double t00 = T(i0, j0), t10 = T(i0 + 1, j0);
    double t01 = T(i0, j0 + 1), t11 = T(i0 + 1, j0 + 1);
    double lo = t00 * (1.0 - tx) + t10 * tx;
    double hi = t01 * (1.0 - tx) + t11 * tx;
    return std::clamp(lo * (1.0 - ty) + hi * ty, 0.0, 1.0);
}

// Independent exact segment maximum (same analytic extremum idea, coded
// separately from the production implementation for cross-checking).
double refSegmentMax(const Profile& p, int i, int j)
{
    double m = (p.tauAt[j] - p.tauAt[i]) / (p.candidates[j] - p.candidates[i]);
    double worst = 0.0;
    for (int k = i; k < j; ++k)
    {
        double z0 = p.candidates[k], z1 = p.candidates[k + 1];
        double s = p.sigma[k], tk = p.tauAt[k];
        auto tt = [&](double z) { return std::exp(-(tk + s * (z - z0))); };
        auto tc = [&](double z) { return std::exp(-(p.tauAt[i] + m * (z - p.candidates[i]))); };
        auto e = [&](double z) { return std::fabs(tt(z) - tc(z)); };
        worst = std::max(worst, e(z0));
        worst = std::max(worst, e(z1));
        if (s > 0.0 && m > 0.0)
        {
            double d0 = tk - (p.tauAt[i] + m * (z0 - p.candidates[i]));
            double den = s - m;
            if (std::fabs(den) > 1e-300)
            {
                double zs = z0 + (std::log(s / m) - d0) / den;
                if (zs > z0 && zs < z1) worst = std::max(worst, e(zs));
            }
        }
    }
    return worst;
}

std::vector<int> bruteOptimal(const Profile& p, double tol, double& bestErr)
{
    int n = static_cast<int>(p.candidates.size());
    std::vector<int> bestSel;
    bestErr = std::numeric_limits<double>::infinity();

    auto evaluate = [&](const std::vector<int>& sel) {
        double e = 0.0;
        for (size_t q = 0; q + 1 < sel.size(); ++q)
            e = std::max(e, refSegmentMax(p, sel[q], sel[q + 1]));
        return e;
    };

    // Enumerate every subsequence that keeps both endpoints.
    std::vector<int> internal(n - 2);
    for (int k = 0; k < n - 2; ++k) internal[k] = k + 1;
    for (unsigned mask = 0; mask < (1u << std::max(0, n - 2)); ++mask)
    {
        std::vector<int> sel{0};
        for (int k = 0; k < n - 2; ++k)
            if (mask & (1u << k)) sel.push_back(internal[k]);
        sel.push_back(n - 1);
        double e = evaluate(sel);
        if (e > tol + 1e-12) continue;
        if (bestSel.empty() || sel.size() < bestSel.size() ||
            (sel.size() == bestSel.size() && sel < bestSel))
        {
            bestSel = sel;
            bestErr = e;
        }
    }
    return bestSel;
}

Profile makeSyntheticProfile(const std::vector<double>& z, const std::vector<double>& s)
{
    Profile p;
    p.nearZ = z.front();
    p.farZ = z.back();
    p.candidates = z;
    p.sigma = s;
    p.tauAt.assign(z.size(), 0.0);
    for (size_t k = 0; k + 1 < z.size(); ++k)
        p.tauAt[k + 1] = p.tauAt[k] + s[k] * (z[k + 1] - z[k]);
    return p;
}

} // namespace

// ===========================================================================
// events group
// ===========================================================================

static int case_box_intervals()
{
    LightSetup L;
    L.lightView = DMat4::identity();
    L.rect = DRect(0.0, 0.0, 8.0, 8.0); // pixel coordinate == light XY
    L.width = L.height = 8;
    L.nearZ = 0.0;
    L.farZ = 8.0;

    Instance inst;
    inst.mesh = boxMesh(2.0, 2.0, 1.0, 6.0, 6.0, 3.0);
    inst.sigma = 0.7;

    std::string err;
    auto mapOpt = DeepShadowMap::build(L, {inst}, 1e-12, &err);
    TASK_CHECK(mapOpt.has_value());
    if (!mapOpt) { std::fprintf(stderr, "build error: %s\n", err.c_str()); return 1; }
    DeepShadowMap map = std::move(*mapOpt);

    // Generic interior pixel center (3.5, 2.5): two cap crossings.
    const auto& ev = map.events(3, 2);
    TASK_CHECK(ev.size() == 2);
    TASK_CHECK(nearEq(ev[0].z, 1.0, 1e-12));
    TASK_CHECK(nearEq(ev[1].z, 3.0, 1e-12));
    TASK_CHECK(ev[0].delta == +1); // enter at the low-z outward -z cap
    TASK_CHECK(ev[1].delta == -1); // leave at the high-z outward +z cap
    TASK_CHECK(ev[0].instance == 0 && ev[1].instance == 0);

    const PixelCurve& c = map.curve(3, 2);
    TASK_CHECK(c.originalEventCount == 2);
    TASK_CHECK(c.candidateCount == 4); // near, 1, 3, far
    TASK_CHECK(c.knotZ.size() == 4);   // tolerance tiny -> keep all candidates
    TASK_CHECK(c.errorBound <= 1e-10);

    // Independent interval-union transmittance: media only on z in [1,3].
    auto truth = [&](double z) {
        double tau = 0.7 * std::max(0.0, std::min(z, 3.0) - std::max(0.0, 1.0));
        return std::exp(-tau);
    };
    TASK_CHECK(nearEq(map.transmission(3, 2, 0.5), truth(0.5), 1e-12));
    TASK_CHECK(nearEq(map.transmission(3, 2, 1.0), truth(1.0), 1e-12));
    TASK_CHECK(nearEq(map.transmission(3, 2, 2.0), std::exp(-0.7), 1e-12));
    TASK_CHECK(nearEq(map.transmission(3, 2, 3.0), std::exp(-1.4), 1e-12));
    TASK_CHECK(nearEq(map.transmission(3, 2, 5.0), std::exp(-1.4), 1e-12));
    TASK_CHECK(nearEq(map.transmission(3, 2, 8.0), std::exp(-1.4), 1e-12));
    // Spec clamping outside the map range.
    TASK_CHECK(map.transmission(3, 2, -3.0) == 1.0);
    TASK_CHECK(nearEq(map.transmission(3, 2, 20.0), std::exp(-1.4), 1e-12));

    // Pixel outside the box footprint is completely empty.
    TASK_CHECK(map.events(0, 0).empty());
    TASK_CHECK(map.curve(0, 0).knotZ.size() == 2);
    TASK_CHECK(map.transmission(0, 0, 2.0) == 1.0);

    // A pixel center exactly on the shared cap diagonal still yields exactly
    // one crossing per cap (half-open coverage, no double edge event).
    const auto& edgeEv = map.events(3, 3); // center (3.5,3.5) on y=x diagonal
    TASK_CHECK(edgeEv.size() == 2);
    TASK_CHECK(nearEq(edgeEv[0].z, 1.0, 1e-12));
    TASK_CHECK(nearEq(edgeEv[1].z, 3.0, 1e-12));
    TASK_CHECK(edgeEv[0].delta == +1 && edgeEv[1].delta == -1);

    return 0;
}

static int case_nonconvex_c_shell()
{
    // rect x[-3,3] (range 6) / y[-1,2] (range 3), 12x12 pixels:
    // pixel (9,5) center maps to light (1.75, 0.375), inside both C arms.
    LightSetup L;
    L.lightView = DMat4::identity();
    L.rect = DRect(-3.0, -1.0, 3.0, 2.0);
    L.width = L.height = 12;
    L.nearZ = -4.0;
    L.farZ = 4.0;

    Instance inst;
    inst.mesh = cShellMesh();
    inst.sigma = 1.0;
    auto mapOpt = DeepShadowMap::build(L, {inst}, 1e-11);
    TASK_CHECK(mapOpt.has_value());
    if (!mapOpt) return 1;
    DeepShadowMap map = std::move(*mapOpt);

    const auto& ev = map.events(9, 5);
    TASK_CHECK(ev.size() == 4);
    if (ev.size() == 4)
    {
        std::vector<std::pair<double, int>> ordered;
        for (const auto& e : ev) ordered.push_back({e.z, e.delta});
        std::sort(ordered.begin(), ordered.end(),
                  [](const auto& a, const auto& b) { return a.first < b.first; });
        TASK_CHECK(nearEq(ordered[0].first, -2.0, 1e-10));
        TASK_CHECK(nearEq(ordered[1].first, -1.0, 1e-10));
        TASK_CHECK(nearEq(ordered[2].first, 1.0, 1e-10));
        TASK_CHECK(nearEq(ordered[3].first, 2.0, 1e-10));
        // Correct outward orientation: enter/leave alternate across the two
        // arm intervals (the middle gap is outside the shell).
        TASK_CHECK(ordered[0].second == +1);
        TASK_CHECK(ordered[1].second == -1);
        TASK_CHECK(ordered[2].second == +1);
        TASK_CHECK(ordered[3].second == -1);
    }

    const PixelCurve& c = map.curve(9, 5);
    TASK_CHECK(c.originalEventCount == 4);
    TASK_CHECK(c.candidateCount == 6); // near, -2,-1,1,2, far
    TASK_CHECK(c.knotZ.size() == 6);
    TASK_CHECK(c.errorBound <= 1e-9);

    // Independent interval-union truth: from near=-4 the ray traverses the
    // two C-arm intervals [-2,-1] and [1,2] (sigma=1).
    auto truth = [&](double z) {
        double tau = 0.0;
        auto addInterval = [&](double a, double b) {
            double lo = std::max(L.nearZ, a);
            double hi = std::min(z, b);
            if (hi > lo) tau += hi - lo;
        };
        addInterval(-2.0, -1.0);
        addInterval(1.0, 2.0);
        return std::exp(-tau);
    };
    TASK_CHECK(nearEq(map.transmission(9, 5, -1.5), truth(-1.5), 1e-10));
    TASK_CHECK(nearEq(map.transmission(9, 5, -0.5), truth(-0.5), 1e-10));
    TASK_CHECK(nearEq(map.transmission(9, 5, 0.0), truth(0.0), 1e-10));
    TASK_CHECK(nearEq(map.transmission(9, 5, 0.5), truth(0.5), 1e-10)); // gap
    TASK_CHECK(nearEq(map.transmission(9, 5, 1.5), truth(1.5), 1e-10));
    TASK_CHECK(nearEq(map.transmission(9, 5, 3.0), truth(3.0), 1e-10));
    TASK_CHECK(nearEq(map.transmission(9, 5, -4.0), truth(-4.0), 1e-12));

    // A ray through the C spine (x=-1.5) crosses one continuous interval
    // z[-2,2]: only two events.
    const auto& spineEv = map.events(3, 5); // px=3 center x=-3+3.5*0.5=-1.25 (spine)
    TASK_CHECK(spineEv.size() == 2);
    return 0;
}

static int case_crosses_near()
{
    LightSetup L;
    L.lightView = DMat4::identity();
    L.rect = DRect(0.0, 0.0, 8.0, 8.0);
    L.width = L.height = 8;
    L.nearZ = 0.0;
    L.farZ = 8.0;

    // Box whose front cap is at z=-2 (before near) and back cap at z=1.5.
    Instance inst;
    inst.mesh = boxMesh(2.0, 2.0, -2.0, 6.0, 6.0, 1.5);
    inst.sigma = 0.8;
    auto mapOpt = DeepShadowMap::build(L, {inst}, 1e-12);
    TASK_CHECK(mapOpt.has_value());
    if (!mapOpt) return 1;
    DeepShadowMap map = std::move(*mapOpt);

    const auto& ev = map.events(3, 2);
    TASK_CHECK(ev.size() == 2);
    // The boundary before near must still be collected for winding carry-in.
    bool hasBeforeNear = false;
    for (const auto& e : ev)
        if (nearEq(e.z, -2.0, 1e-12) && e.delta == +1) hasBeforeNear = true;
    TASK_CHECK(hasBeforeNear);
    bool hasInside = false;
    for (const auto& e : ev)
        if (nearEq(e.z, 1.5, 1e-12) && e.delta == -1) hasInside = true;
    TASK_CHECK(hasInside);

    const PixelCurve& c = map.curve(3, 2);
    TASK_CHECK(c.candidateCount == 3); // near=0, event 1.5, far=8 (z=-2 excluded)

    // Accumulation starts at near=0 with the carried-in active medium; the
    // length before near (2 units) must NOT be counted.
    TASK_CHECK(nearEq(map.transmission(3, 2, 0.5), std::exp(-0.8 * 0.5), 1e-12));
    TASK_CHECK(nearEq(map.transmission(3, 2, 1.5), std::exp(-0.8 * 1.5), 1e-12));
    TASK_CHECK(nearEq(map.transmission(3, 2, 4.0), std::exp(-0.8 * 1.5), 1e-12));

    // A closed shell entirely before near leaves zero winding at near: no
    // attenuation anywhere on [near, far].
    Instance before;
    before.mesh = boxMesh(2.0, 2.0, -3.0, 6.0, 6.0, -1.0);
    before.sigma = 2.0;
    auto map2Opt = DeepShadowMap::build(L, {before}, 1e-12);
    TASK_CHECK(map2Opt.has_value());
    if (!map2Opt) return 1;
    DeepShadowMap map2 = std::move(*map2Opt);
    TASK_CHECK(map2.events(3, 2).size() == 2);
    TASK_CHECK(map2.curve(3, 2).candidateCount == 2);
    TASK_CHECK(map2.transmission(3, 2, 0.0) == 1.0);
    TASK_CHECK(map2.transmission(3, 2, 2.0) == 1.0);
    TASK_CHECK(map2.transmission(3, 2, 7.0) == 1.0);
    return 0;
}

static int case_shared_edge_halfopen()
{
    // Dedicated shared-edge check: a triangulated cap diagonal passes exactly
    // through several pixel centers; each such pixel must collect the edge
    // once (2 events for the two caps), never twice per cap.
    LightSetup L;
    L.lightView = DMat4::identity();
    L.rect = DRect(0.0, 0.0, 8.0, 8.0);
    L.width = L.height = 8;
    L.nearZ = 0.0;
    L.farZ = 8.0;
    Instance inst;
    inst.mesh = boxMesh(2.0, 2.0, 1.0, 6.0, 6.0, 3.0);
    inst.sigma = 1.0;
    auto mapOpt = DeepShadowMap::build(L, {inst}, 1e-12);
    TASK_CHECK(mapOpt.has_value());
    if (!mapOpt) return 1;
    DeepShadowMap map = std::move(*mapOpt);

    // Diagonal y=x from (2,2) to (6,6) contains centers (2.5,2.5),(3.5,3.5),
    // (4.5,4.5),(5.5,5.5) -> pixels (2,2),(3,3),(4,4),(5,5).
    for (int p : {2, 3, 4, 5})
    {
        const auto& ev = map.events(p, p);
        TASK_CHECK(ev.size() == 2);
        if (ev.size() == 2)
        {
            TASK_CHECK(nearEq(ev[0].z, 1.0, 1e-12));
            TASK_CHECK(nearEq(ev[1].z, 3.0, 1e-12));
        }
    }
    // The two triangles of one cap share the diagonal: total raw events for
    // the diagonal pixel must not contain duplicate depths from both faces.
    const auto& ev = map.events(4, 4);
    int atZ1 = 0, atZ3 = 0;
    for (const auto& e : ev) { if (nearEq(e.z, 1.0, 1e-12)) ++atZ1; if (nearEq(e.z, 3.0, 1e-12)) ++atZ3; }
    TASK_CHECK(atZ1 == 1 && atZ3 == 1);
    return 0;
}

static int case_mirror_orientation()
{
    LightSetup L = squareLight(4.0, 16, 0.0, 8.0); // rect [-4,4], 16 px

    Instance mir;
    mir.mesh = boxMesh(1.0, -1.0, 2.0, 3.0, 1.0, 4.0); // local box x[1,3]
    mir.sigma = 0.5;
    mir.placement = DMat4::scale(-1.0, 1.0, 1.0);      // reversible mirror
    auto mapOpt = DeepShadowMap::build(L, {mir}, 1e-12);
    TASK_CHECK(mapOpt.has_value());
    if (!mapOpt) return 1;
    DeepShadowMap map = std::move(*mapOpt);

    // Pixel (5,6) center light (-1.25,-0.75): inside the mirrored box
    // x[-3,-1], y[-1,1]; it lies on a cap diagonal as well.
    const auto& ev = map.events(5, 6);
    TASK_CHECK(ev.size() == 2);
    if (ev.size() == 2)
    {
        TASK_CHECK(nearEq(ev[0].z, 2.0, 1e-12));
        TASK_CHECK(nearEq(ev[1].z, 4.0, 1e-12));
        // Mirror must not invert the enter/leave semantics.
        TASK_CHECK(ev[0].delta == +1);
        TASK_CHECK(ev[1].delta == -1);
    }
    TASK_CHECK(nearEq(map.transmission(5, 6, 3.0), std::exp(-0.5), 1e-12));
    TASK_CHECK(nearEq(map.transmission(5, 6, 4.0), std::exp(-1.0), 1e-12));

    // A mirrored placement with a translation also works.
    Instance mir2;
    mir2.mesh = boxMesh(-1.0, -1.0, -1.0, 1.0, 1.0, 1.0);
    mir2.sigma = 1.0;
    DMat4 M = DMat4::scale(-1.0, 1.0, 1.0);
    M.m[0][3] = 5.0; // translate after reflection: x -> 5 - x
    mir2.placement = M;
    LightSetup L2 = squareLight(8.0, 16, -2.0, 6.0);
    auto map2Opt = DeepShadowMap::build(L2, {mir2}, 1e-12);
    TASK_CHECK(map2Opt.has_value());
    if (!map2Opt) return 1;
    DeepShadowMap map2 = std::move(*map2Opt);
    // Mirrored+translated box occupies x in [4,6]; pixel (12,8) center
    // (-8 + 12.5*(16/16)? rect half 8 -> range16/16px scale1: center x=-8+12.5=4.5,
    // y=-8+8.5=0.5) inside.
    TASK_CHECK(map2.events(12, 8).size() == 2);
    TASK_CHECK(nearEq(map2.transmission(12, 8, 0.0), std::exp(-1.0), 1e-11)); // z in [-1,1], at z=0 half
    return 0;
}

static int case_rotated_light_view()
{
    // Non-identity rigid lightView: rotate world by -90 deg about Y so light
    // +Z travels along world +X. The box's world X span [1,3] becomes the
    // light depth span z in [1,3].
    LightSetup L = squareLight(4.0, 16, 0.0, 8.0);
    L.lightView = DMat4::rotationAxis(-kPi / 2.0, DVec3(0.0, 1.0, 0.0));

    Instance inst;
    inst.mesh = boxMesh(1.0, -1.0, -1.0, 3.0, 1.0, 1.0); // depth along world x
    inst.sigma = 1.0;
    auto mapOpt = DeepShadowMap::build(L, {inst}, 1e-12);
    TASK_CHECK(mapOpt.has_value());
    if (!mapOpt) return 1;
    DeepShadowMap map = std::move(*mapOpt);

    // Pixel (8,8) center light (0.25,0.25); maps to world (x=zLight, y=0.25,
    // zWorld=-lightX=-0.25), inside the box.
    const auto& ev = map.events(8, 8);
    TASK_CHECK(ev.size() == 2);
    if (ev.size() == 2)
    {
        std::vector<double> zs = {ev[0].z, ev[1].z};
        std::sort(zs.begin(), zs.end());
        TASK_CHECK(nearEq(zs[0], 1.0, 1e-9));
        TASK_CHECK(nearEq(zs[1], 3.0, 1e-9));
        TASK_CHECK(ev[0].delta == +1 && ev[1].delta == -1);
    }
    TASK_CHECK(nearEq(map.transmission(8, 8, 2.0), std::exp(-1.0), 1e-10));
    return 0;
}

static int case_instance_order_swap()
{
    LightSetup L = squareLight(4.0, 12, 0.0, 8.0);
    Instance A;
    A.mesh = boxMesh(-2.5, -2.0, 1.0, 0.5, 2.0, 4.0);
    A.sigma = 0.6;
    Instance B;
    B.mesh = boxMesh(-0.5, -1.5, 2.0, 2.5, 1.5, 5.0);
    B.sigma = 0.9;

    auto m1 = DeepShadowMap::build(L, {A, B}, 1e-11);
    auto m2 = DeepShadowMap::build(L, {B, A}, 1e-11);
    TASK_CHECK(m1.has_value() && m2.has_value());
    if (!m1 || !m2) return 1;

    for (int py = 0; py < 12; ++py)
        for (int px = 0; px < 12; ++px)
        {
            TASK_CHECK(m1->events(px, py).size() == m2->events(px, py).size());
            TASK_CHECK(m1->curve(px, py).knotZ.size() == m2->curve(px, py).knotZ.size());
            for (double z : {0.5, 1.5, 2.5, 3.5, 4.5, 6.0, 7.5})
                TASK_CHECK(nearEq(m1->transmission(px, py, z),
                                  m2->transmission(px, py, z), 1e-12));
            for (double lx : {-3.0, -1.0, 0.2, 1.7, 3.1})
                for (double ly : {-2.5, -0.5, 0.8, 2.2})
                    TASK_CHECK(nearEq(m1->sampleBilinear(lx, ly, 3.0),
                                      m2->sampleBilinear(lx, ly, 3.0), 1e-12));
        }
    return 0;
}

static int case_input_destroyed()
{
    LightSetup L = squareLight(4.0, 8, 0.0, 8.0);
    std::optional<DeepShadowMap> opt;
    {
        std::vector<Instance> instances;
        Instance a;
        a.mesh = boxMesh(-2.0, -2.0, 1.0, 2.0, 2.0, 3.5);
        a.sigma = 1.25;
        instances.push_back(a);
        Instance b;
        b.mesh = boxMesh(-1.0, -1.0, 2.0, 1.0, 1.0, 5.0);
        b.sigma = 0.5;
        instances.push_back(b);
        opt = DeepShadowMap::build(L, instances, 1e-12);
        TASK_CHECK(opt.has_value());
        // Destroy the source geometry and instances.
        instances.clear();
        instances.shrink_to_fit();
    }
    TASK_CHECK(opt.has_value());
    DeepShadowMap map = std::move(*opt);

    // Map must hold its own curves and keep answering correctly.
    TASK_CHECK(map.width() == 8 && map.height() == 8);
    TASK_CHECK(map.events(4, 4).size() >= 2);
    // Pixel (4,4) center with rect half4/8px scale1: (0.5,0.5) inside both
    // boxes; at z=4 the union of A z[1,3.5] (length2.5) and B z[2,5]
    // (length to 4 = 2) overlaps [2,3.5] but instances add independently:
    // tau = 1.25*2.5 + 0.5*(4-2) = 3.125 + 1.0 = 4.125.
    TASK_CHECK(nearEq(map.transmission(4, 4, 4.0), std::exp(-4.125), 1e-10));
    TASK_CHECK(nearEq(map.sampleBilinear(0.5, 0.5, 4.0),
                      map.transmission(4, 4, 4.0), 1e-12));
    return 0;
}

static int case_zero_sigma_and_empty()
{
    LightSetup L = squareLight(4.0, 8, 0.0, 8.0);

    // Zero sigma instance: geometry/events exist but no extinction.
    Instance z;
    z.mesh = boxMesh(-2.0, -2.0, 1.0, 2.0, 2.0, 4.0);
    z.sigma = 0.0;
    auto mOpt = DeepShadowMap::build(L, {z}, 0.3);
    TASK_CHECK(mOpt.has_value());
    if (!mOpt) return 1;
    DeepShadowMap m = std::move(*mOpt);
    TASK_CHECK(m.events(4, 4).size() == 2);
    const PixelCurve& c = m.curve(4, 4);
    TASK_CHECK(c.knotZ.size() == 2); // minimal compression keeps only首尾
    TASK_CHECK(c.errorBound == 0.0);
    for (double zq : {0.0, 1.0, 2.5, 4.0, 7.0})
        TASK_CHECK(m.transmission(4, 4, zq) == 1.0);
    TASK_CHECK(m.sampleBilinear(0.0, 0.0, 2.5) == 1.0);

    // Completely empty pixel in a map whose geometry sits elsewhere.
    Instance small;
    small.mesh = boxMesh(2.0, 1.5, 1.0, 4.0, 3.5, 3.0);
    small.sigma = 1.0;
    auto m2Opt = DeepShadowMap::build(L, {small}, 1e-12);
    TASK_CHECK(m2Opt.has_value());
    if (!m2Opt) return 1;
    DeepShadowMap m2 = std::move(*m2Opt);
    TASK_CHECK(m2.events(0, 0).empty());
    TASK_CHECK(m2.curve(0, 0).originalEventCount == 0);
    TASK_CHECK(m2.curve(0, 0).candidateCount == 2);
    TASK_CHECK(m2.curve(0, 0).knotZ[0] == 0.0 && m2.curve(0, 0).knotZ[1] == 8.0);
    TASK_CHECK(m2.transmission(0, 0, 4.0) == 1.0);
    // Pixel (6,6) center (2.5,2.5) is a generic interior point of this box.
    TASK_CHECK(m2.events(6, 6).size() == 2);
    TASK_CHECK(nearEq(m2.transmission(6, 6, 2.0), std::exp(-1.0), 1e-12));
    return 0;
}

// ===========================================================================
// compression group
// ===========================================================================

static int case_compression_counterexample()
{
    // Endpoint/candidate-point errors all pass tol, but the true-vs-compressed
    // exponential difference has a large INTERNAL extremum on the first
    // elementary interval. A naive endpoint-only simplification would accept
    // the 2-knot curve; the production segment check must reject it and keep
    // the middle candidate.
    Profile p = makeSyntheticProfile({0.0, 0.7, 1.0}, {12.0, 0.0});
    const double tol = 0.05;

    double fullErr = segmentMaxError(p, 0, 2);
    TASK_CHECK(fullErr > 0.10); // internal max ~0.1305

    // Errors at the candidate depths of the full chord (endpoints are exact;
    // the omitted middle candidate is the only nonzero candidate check).
    double chordM = p.tauAt[2] / (p.candidates[2] - p.candidates[0]);
    double midCandidateErr = std::fabs(std::exp(-p.tauAt[1]) -
                                      std::exp(-chordM * p.candidates[1]));
    TASK_CHECK(midCandidateErr < tol); // ~0.0026: endpoint-only check passes

    Compression comp = compressProfile(p, tol);
    TASK_CHECK(comp.selected.size() == 3);
    TASK_CHECK(comp.selected[0] == 0 && comp.selected[1] == 1 && comp.selected[2] == 2);
    TASK_CHECK(comp.nodeCount() == 3);
    TASK_CHECK(comp.errorBound <= tol + 1e-12);
    TASK_CHECK(comp.errorBound < 1e-8); // with the middle knot the fit is exact

    // The exhaustive enumeration agrees.
    double be = 0.0;
    std::vector<int> best = bruteOptimal(p, tol, be);
    TASK_CHECK(best == comp.selected);
    return 0;
}

static int case_compression_lexicographic_tie()
{
    // Two minimum (3-node) solutions [0,1,4] and [0,2,4]; the spec requires
    // the lexicographically smallest retained index sequence.
    Profile p = makeSyntheticProfile({0.0, 1.0, 2.0, 3.0, 4.0},
                                     {0.2, 0.2, 0.5, 0.2});
    const double tol = 0.08;

    TASK_CHECK(segmentMaxError(p, 0, 4) > tol);       // 2 nodes rejected
    TASK_CHECK(segmentMaxError(p, 0, 1) <= tol);
    TASK_CHECK(segmentMaxError(p, 1, 4) <= tol);      // solution [0,1,4]
    TASK_CHECK(segmentMaxError(p, 0, 2) <= tol);
    TASK_CHECK(segmentMaxError(p, 2, 4) <= tol);      // solution [0,2,4]
    // Option [0,3,4] is infeasible because the long chord (0,3) overshoots.
    TASK_CHECK(segmentMaxError(p, 0, 3) > tol);
    TASK_CHECK(segmentMaxError(p, 3, 4) <= tol);

    Compression comp = compressProfile(p, tol);
    TASK_CHECK(comp.selected == std::vector<int>({0, 1, 4}));
    TASK_CHECK(comp.nodeCount() == 3);
    TASK_CHECK(comp.errorBound <= tol + 1e-12);

    double be = 0.0;
    std::vector<int> best = bruteOptimal(p, tol, be);
    TASK_CHECK(best == std::vector<int>({0, 1, 4}));
    TASK_CHECK(comp.selected == best);
    return 0;
}

static int case_compression_exhaustive()
{
    struct Case { std::vector<double> z; std::vector<double> s; double tol; };
    std::vector<Case> cases = {
        {{0.0, 1.0, 2.0}, {1.0, 1.0}, 0.1},                 // exactly linear tau
        {{0.0, 1.0, 2.0, 3.0}, {0.0, 0.0, 0.0}, 0.01},      // all zero
        {{0.0, 0.7, 1.0}, {12.0, 0.0}, 0.05},               // interior trap
        {{0.0, 1.0, 2.0, 3.0, 4.0}, {0.2, 0.2, 0.5, 0.2}, 0.08}, // tie
        {{0.0, 0.3, 0.8, 1.5, 2.2, 3.0}, {2.0, 0.5, 3.0, 0.2, 1.5}, 0.03},
        {{0.0, 0.2, 0.5, 0.9, 1.4, 2.0}, {0.8, 2.5, 0.1, 1.8, 0.4}, 0.1},
        {{-2.0, -1.2, -0.4, 0.3, 1.1, 2.0}, {1.5, 0.0, 2.2, 0.7, 1.1}, 0.07},
    };

    std::mt19937_64 rng(123456789ull);
    std::uniform_real_distribution<double> ud(0.05, 1.0);
    std::uniform_real_distribution<double> sd(0.0, 4.0);
    std::uniform_int_distribution<int> nd(3, 8);
    std::vector<double> tols = {1e-4, 0.01, 0.02, 0.05, 0.1, 0.25};
    for (int k = 0; k < 24; ++k)
    {
        int n = nd(rng);
        std::vector<double> z(n);
        z[0] = 0.0;
        for (int i = 1; i < n; ++i) z[i] = z[i - 1] + ud(rng);
        std::vector<double> s(n - 1);
        for (auto& v : s) v = sd(rng);
        cases.push_back({z, s, tols[k % tols.size()]});
    }

    for (size_t ci = 0; ci < cases.size(); ++ci)
    {
        const auto& tc = cases[ci];
        Profile p = makeSyntheticProfile(tc.z, tc.s);
        Compression comp = compressProfile(p, tc.tol);

        double bruteErr = 0.0;
        std::vector<int> best = bruteOptimal(p, tc.tol, bruteErr);
        TASK_CHECK(!best.empty());
        if (best.empty()) { std::fprintf(stderr, "case %zu: no feasible subsequence\n", ci); return 1; }

        TASK_CHECK(comp.selected == best);
        if (comp.selected != best)
        {
            std::fprintf(stderr, "case %zu tol=%g mismatch: prod", ci, tc.tol);
            for (int i : comp.selected) std::fprintf(stderr, " %d", i);
            std::fprintf(stderr, " brute");
            for (int i : best) std::fprintf(stderr, " %d", i);
            std::fprintf(stderr, "\n");
            return 1;
        }
        TASK_CHECK(comp.nodeCount() == static_cast<int>(best.size()));
        // Reported bound must be a real upper bound and within tolerance.
        TASK_CHECK(comp.errorBound <= tc.tol + 1e-12);
        double prodRefit = 0.0;
        for (size_t q = 0; q + 1 < comp.selected.size(); ++q)
            prodRefit = std::max(prodRefit,
                                 refSegmentMax(p, comp.selected[q], comp.selected[q + 1]));
        TASK_CHECK(nearEq(comp.errorBound, prodRefit, 1e-10));
        TASK_CHECK(comp.errorBound >= bruteErr - 1e-12);

        // The compressed curve query must reproduce exp(-tau) at knots and
        // stay within the certified bound everywhere via the analytic check.
        for (int idx : comp.selected)
            TASK_CHECK(nearEq(curveTransmission(comp.knotZ, comp.knotTau, p.candidates[idx]),
                              std::exp(-p.tauAt[idx]), 1e-14));
    }
    return 0;
}

static int case_compression_error_is_internal()
{
    // Directly verify that segmentMaxError locates an INTERIOR maximum for a
    // two-rate segment and that checking candidate endpoints alone
    // underestimates the true full-interval error.
    Profile p = makeSyntheticProfile({0.0, 0.5, 1.0}, {6.0, 0.0});
    const double m = p.tauAt[2] / (p.candidates[2] - p.candidates[0]); // chord slope = 3
    double e = segmentMaxError(p, 0, 2);
    double eMid = std::fabs(std::exp(-p.tauAt[1]) - std::exp(-m * p.candidates[1]));
    TASK_CHECK(e > eMid + 1e-3); // internal extremum (~0.25) beats the midpoint check (~0.173)
    TASK_CHECK(e > 0.2);
    TASK_CHECK(nearEq(e, refSegmentMax(p, 0, 2), 1e-12));

    // Independently place the stationary point of D(z)=T_true-T_comp on the
    // first elementary interval and confirm it is the reported maximum.
    double s = p.sigma[0];
    double zStar = (std::log(s / m)) / (s - m); // delta0 = 0 at z0 = 0
    TASK_CHECK(zStar > 0.0 && zStar < 0.5);
    double tTrueStar = std::exp(-s * zStar);
    double tCompStar = std::exp(-m * zStar);
    double eStar = std::fabs(tTrueStar - tCompStar);
    TASK_CHECK(nearEq(e, eStar, 1e-10));

    // The dramatic endpoint-pass / interior-fail regime is also covered
    // here with the strong trap parameters.
    Profile trap = makeSyntheticProfile({0.0, 0.7, 1.0}, {12.0, 0.0});
    double eTrap = segmentMaxError(trap, 0, 2);
    double mTrap = trap.tauAt[2];
    double eTrapMid = std::fabs(std::exp(-trap.tauAt[1]) - std::exp(-mTrap * 0.7));
    TASK_CHECK(eTrap > 0.10);
    TASK_CHECK(eTrapMid < 0.005);
    TASK_CHECK(eTrap > 20.0 * eTrapMid);

    // A constant-slope (true tau linear) profile compresses to the endpoints
    // with zero error even with few knots.
    Profile lin = makeSyntheticProfile({0.0, 0.25, 0.5, 0.75, 1.0}, {2.0, 2.0, 2.0, 2.0});
    Compression c = compressProfile(lin, 1e-9);
    TASK_CHECK(c.selected == std::vector<int>({0, 4}));
    TASK_CHECK(c.errorBound <= 1e-12);
    return 0;
}

// ===========================================================================
// rendering group
// ===========================================================================

static int case_bilinear_double_query()
{
    // 4x4 grid, rect [0,4] so pixel coords equal light XY; box x[1,3],y[1,3],
    // z[1,3], sigma=1. Pixel (1,1)/(2,1)/(1,2)/(2,2) are inside.
    LightSetup L;
    L.lightView = DMat4::identity();
    L.rect = DRect(0.0, 0.0, 4.0, 4.0);
    L.width = L.height = 4;
    L.nearZ = 0.0;
    L.farZ = 8.0;
    Instance inst;
    inst.mesh = boxMesh(1.0, 1.0, 1.0, 3.0, 3.0, 3.0);
    inst.sigma = 1.0;
    auto mapOpt = DeepShadowMap::build(L, {inst}, 1e-12);
    TASK_CHECK(mapOpt.has_value());
    if (!mapOpt) return 1;
    DeepShadowMap map = std::move(*mapOpt);

    // Exact double points covering centers, offsets, borders and z clamps.
    struct Q { double x, y, z; };
    std::vector<Q> qs = {
        {1.5, 1.5, 2.0}, {2.5, 2.5, 2.0}, {1.5, 2.5, 3.0},
        {2.0, 2.0, 1.5}, {1.0, 1.5, 2.0}, {1.0, 2.0, 2.5},
        {0.5, 0.5, 2.0}, {3.5, 3.5, 2.0}, {0.25, 1.75, 2.0},
        {1.2, 0.8, 2.0}, {1.2, 1.8, 0.5}, {1.2, 1.8, 7.0},
        {-10.0, 2.0, 2.0}, {2.0, 10.0, 2.0}, {-10.0, -10.0, -5.0},
        {2.0, 2.0, 100.0}, {0.0, 0.0, 0.0}, {4.0, 4.0, 8.0},
    };
    for (const auto& q : qs)
    {
        double got = map.sampleBilinear(q.x, q.y, q.z);
        double ref = refBilinear(map, q.x, q.y, q.z);
        TASK_CHECK(std::fabs(got - ref) <= 1e-12);
        TASK_CHECK(got >= 0.0 && got <= 1.0);
    }

    // At (lx=1,ly=1.5,z=2) the bilinear weights mix outside pixel (0,1)
    // (T=1) and inside pixel (1,1) (T=exp(-1)) with tx=0.5, ty=0.
    double got = map.sampleBilinear(1.0, 1.5, 2.0);
    double expected = 0.5 * 1.0 + 0.5 * std::exp(-1.0);
    TASK_CHECK(nearEq(got, expected, 1e-12));
    // It must blend TRANSMITTANCE, not average optical depth:
    double wrongTauAvg = std::exp(-0.5 * 1.0);
    TASK_CHECK(std::fabs(got - wrongTauAvg) > 1e-4);

    // Border clamp: query far outside the rectangle collapses to edge pixels.
    TASK_CHECK(nearEq(map.sampleBilinear(-10.0, 2.0, 2.0),
                      map.transmission(0, 1, 2.0), 1e-12));
    // z clamps through the bilinear path.
    TASK_CHECK(map.sampleBilinear(2.0, 2.0, -1.0) == 1.0);
    double farT = map.transmission(2, 2, 8.0);
    TASK_CHECK(nearEq(map.sampleBilinear(2.0, 2.0, 50.0), farT, 1e-12));
    return 0;
}

// Real Renderer Program draw with a double-precision color target so the
// fragment shader's shadow factor can be checked to double precision.
struct DrawVertex
{
    Vec4 p;          // float clip/NDC position consumed by Renderer
    DVec4 light;     // double light-view (x,y,z) + unused w
};
struct DrawVarying
{
    Vec4 position;
    DVec4 light;
    VARYING(position, light);
};
struct DrawUniforms
{
    Vec4 baseColor{0.8f, 0.7f, 0.6f, 1.0f};
    const DeepShadowMap* map = nullptr;
};

static int case_rendering_real_draw()
{
    LightSetup L = squareLight(4.0, 16, 0.0, 8.0);
    Instance caster;
    caster.mesh = boxMesh(-2.0, -2.0, 1.0, 2.0, 2.0, 4.0);
    caster.sigma = 1.0;
    auto mapOpt = DeepShadowMap::build(L, {caster}, 1e-10);
    TASK_CHECK(mapOpt.has_value());
    if (!mapOpt) return 1;
    DeepShadowMap map = std::move(*mapOpt);

    constexpr int RW = 32, RH = 32;
    Renderer renderer(RW, RH);
    renderer.options().culling = false;

    using DoubleTarget = Framebuffer<DVec4, DVec4, Depth>;
    DoubleTarget fb(RW, RH);
    fb.clear(RGBA8(0, 0, 0, 0));

    Program<DrawVertex, DrawVarying, DrawUniforms, DoubleTarget> program;
    program.uniforms().map = &map;

    program.onVertex([](const DrawUniforms&, const DrawVertex& v, DrawVarying& out) {
        out.position = v.p;
        out.light = v.light;
    });
    program.onFragment([](const DrawUniforms& u, const DrawVarying& in,
                          std::tuple<DVec4&, DVec4&, float&> out) {
        double T = u.map->sampleBilinear(in.light.x, in.light.y, in.light.z);
        std::get<0>(out) = DVec4(u.baseColor.x * T, u.baseColor.y * T,
                                 u.baseColor.z * T, 1.0);
        std::get<1>(out) = DVec4(in.light.x, in.light.y, in.light.z, T);
    });

    // Three receiver bands tiling the light XY rectangle, each at a distinct
    // constant light Z behind the caster (caster ends at z=4).
    struct Band { double y0, y1, z; };
    std::vector<Band> bands = {
        {-4.0, -4.0 / 3.0, 4.5},
        {-4.0 / 3.0, 4.0 / 3.0, 5.5},
        {4.0 / 3.0, 4.0, 6.5},
    };

    Buffer<DrawVertex> buffer;
    auto ndcY = [](double ly) { return static_cast<float>(2.0 * (ly + 4.0) / 8.0 - 1.0); };
    auto ndcX = [](double lx) { return static_cast<float>(2.0 * (lx + 4.0) / 8.0 - 1.0); };
    for (const Band& b : bands)
    {
        DVec3 c00(-4.0, b.y0, b.z), c10(4.0, b.y0, b.z);
        DVec3 c11(4.0, b.y1, b.z), c01(-4.0, b.y1, b.z);
        auto push = [&](const DVec3& c) {
            DrawVertex v;
            v.p = Vec4(ndcX(c.x), ndcY(c.y), 0.0f, 1.0f);
            v.light = DVec4(c.x, c.y, c.z, 1.0);
            buffer.vertices.push_back(v);
        };
        push(c00); push(c10); push(c11); // triangle 0
        push(c00); push(c11); push(c01); // triangle 1
    }

    renderer.draw(program, buffer, fb);

    auto& colorTarget = fb.target<0>();
    auto& coordTarget = fb.target<1>();

    int shadowed = 0, bright = 0, checked = 0;
    std::vector<double> depths;
    // The shader multiplies by the float uniform channels, so the reference
    // promotes those exact float values to double.
    const double br = static_cast<double>(program.uniforms().baseColor.x);
    const double bg = static_cast<double>(program.uniforms().baseColor.y);
    const double bb = static_cast<double>(program.uniforms().baseColor.z);
    for (int py = 0; py < RH; ++py)
    {
        for (int px = 0; px < RW; ++px)
        {
            const DVec4& coord = coordTarget(px, py);
            const DVec4& col = colorTarget(px, py);
            // Every pixel is covered by one of the three bands.
            TASK_CHECK(coord.w >= 0.0 && coord.w <= 1.0);
            depths.push_back(coord.z);

            // The shader's T must match an independent double bilinear
            // reference evaluated at the SAME interpolated coordinates.
            double refT = refBilinear(map, coord.x, coord.y, coord.z);
            TASK_CHECK(std::fabs(coord.w - refT) <= 1e-8);
            // Color target is the receiver RGB multiplied by T.
            TASK_CHECK(std::fabs(col.x - br * coord.w) <= 1e-12);
            TASK_CHECK(std::fabs(col.y - bg * coord.w) <= 1e-12);
            TASK_CHECK(std::fabs(col.z - bb * coord.w) <= 1e-12);
            ++checked;
            if (coord.w < 0.5) ++shadowed;
            if (coord.w > 0.9) ++bright;

            // End-to-end double accuracy at fragment centers deep inside the
            // caster footprint: all four neighboring map pixels are identical
            // exp(-3) (box z[1,4], sigma 1; receiver z > 4), so float
            // interpolation of XY cannot perturb the result.
            double lxExact = -4.0 + (px + 0.5) / RW * 8.0;
            double lyExact = -4.0 + (py + 0.5) / RH * 8.0;
            if (std::fabs(lxExact) < 1.0 && std::fabs(lyExact) < 1.0)
            {
                TASK_CHECK(std::fabs(coord.w - std::exp(-3.0)) <= 1e-8);
            }
        }
    }
    TASK_CHECK(checked == RW * RH);
    TASK_CHECK(shadowed > 100); // central shadow region really drawn dark
    TASK_CHECK(bright > 100);   // outer receiver stays bright

    // Multiple distinct receiver depths reached real fragments.
    std::sort(depths.begin(), depths.end());
    auto nearDepth = [&](double target) {
        for (double d : depths) if (std::fabs(d - target) < 1e-9) return true;
        return false;
    };
    TASK_CHECK(nearDepth(4.5) && nearDepth(5.5) && nearDepth(6.5));

    // Constant-depth band delivery through the real Renderer varying
    // interpolation (the production rasterizer carries float barycentric
    // weights, so the double z varying shows ~1e-8 weighting noise; the
    // shadow query itself is verified to 1e-8/1e-12 above). Routing to the
    // correct receiver band is checked at the pipeline precision.
    int depthMismatch = 0;
    double maxDepthNoise = 0.0;
    for (int py = 0; py < RH; ++py)
        for (int px = 0; px < RW; ++px)
        {
            double lyExact = -4.0 + (py + 0.5) / RH * 8.0;
            double expectedZ = (lyExact < -4.0 / 3.0) ? 4.5 :
                               (lyExact < 4.0 / 3.0) ? 5.5 : 6.5;
            double dz = std::fabs(coordTarget(px, py).z - expectedZ);
            maxDepthNoise = std::max(maxDepthNoise, dz);
            if (dz > 1e-6) ++depthMismatch;
        }
    TASK_CHECK(depthMismatch == 0);
    TASK_CHECK(maxDepthNoise < 1e-6);
    return 0;
}

static int case_rendering_plain_path()
{
    // The ordinary RGBA8 + depth production path must keep working unchanged
    // alongside the new module (same geometry/sample as task_support/baseline).
    Renderer r(8, 8);
    r.options().culling = false;
    struct V { Vec4 p; };
    struct W { Vec4 position; VARYING(position); };
    struct U { Vec4 color; };
    Program<V, W, U> p;
    p.onVertex([](const U&, const V& v, W& o) { o.position = v.p; });
    p.onFragment([](const U& u, const W&, Vec4& o) { o = u.color; });
    Buffer<V> b;
    b.vertices = {
        {Vec4(-0.9f, -0.9f, 0.0f, 1.0f)},
        {Vec4(0.9f, -0.9f, 0.0f, 1.0f)},
        {Vec4(-0.9f, 0.9f, 0.0f, 1.0f)}};
    p.uniforms().color = Vec4(1.0f, 0.0f, 0.0f, 1.0f);
    r.draw(p, b);
    RGBA8 px = r.framebuffer().color()(2, 2);
    TASK_CHECK(px.x == 255 && px.y == 0 && px.z == 0);
    TASK_CHECK(std::fabs(r.framebuffer().depth()(2, 2) - 0.5f) < 1e-6f);
    return 0;
}

static int case_invalid_inputs_rejected()
{
    LightSetup L = squareLight(4.0, 8, 0.0, 8.0);
    Instance good;
    good.mesh = boxMesh(-1, -1, -1, 1, 1, 1);
    good.sigma = 1.0;

    TASK_CHECK(!DeepShadowMap::build(L, {good}, 0.0).has_value());
    TASK_CHECK(!DeepShadowMap::build(L, {good}, 1.0).has_value());
    TASK_CHECK(!DeepShadowMap::build(L, {good}, -0.1).has_value());
    TASK_CHECK(!DeepShadowMap::build(L, {good}, 2.0).has_value());

    LightSetup badNear = L; badNear.nearZ = 5.0; badNear.farZ = 5.0;
    TASK_CHECK(!DeepShadowMap::build(badNear, {good}, 0.1).has_value());
    LightSetup badDim = L; badDim.width = 0;
    TASK_CHECK(!DeepShadowMap::build(badDim, {good}, 0.1).has_value());
    LightSetup badRect = L; badRect.rect = DRect(0, 0, 0, 1);
    TASK_CHECK(!DeepShadowMap::build(badRect, {good}, 0.1).has_value());

    Instance badSigma = good; badSigma.sigma = -1.0;
    TASK_CHECK(!DeepShadowMap::build(L, {badSigma}, 0.1).has_value());
    Instance nanSigma = good; nanSigma.sigma = std::nan("");
    TASK_CHECK(!DeepShadowMap::build(L, {nanSigma}, 0.1).has_value());

    Instance badPlace = good; badPlace.placement = DMat4::scale(0, 1, 1);
    TASK_CHECK(!DeepShadowMap::build(L, {badPlace}, 0.1).has_value());

    Instance badIndex = good; badIndex.mesh = good.mesh;
    badIndex.mesh.triangles[0] = 999;
    TASK_CHECK(!DeepShadowMap::build(L, {badIndex}, 0.1).has_value());

    Instance degenerate = good;
    degenerate.mesh = Mesh();
    degenerate.mesh.vertices = {DVec3(0, 0, 0), DVec3(1, 0, 0), DVec3(2, 0, 0)};
    degenerate.mesh.triangles = {0, 1, 2};
    TASK_CHECK(!DeepShadowMap::build(L, {degenerate}, 0.1).has_value());

    // Valid call with an error string reports something non-empty.
    std::string err;
    TASK_CHECK(!DeepShadowMap::build(L, {badSigma}, 0.1, &err).has_value());
    TASK_CHECK(!err.empty());
    return 0;
}

// ---------------------------------------------------------------------------
// Registration consumed by task_support/driver.c
// ---------------------------------------------------------------------------

const struct task_case task_cases[] = {
    {"events", "box_intervals", case_box_intervals},
    {"events", "nonconvex_c_shell", case_nonconvex_c_shell},
    {"events", "crosses_near", case_crosses_near},
    {"events", "shared_edge_halfopen", case_shared_edge_halfopen},
    {"events", "mirror_orientation", case_mirror_orientation},
    {"events", "rotated_light_view", case_rotated_light_view},
    {"events", "instance_order_swap", case_instance_order_swap},
    {"events", "input_destroyed", case_input_destroyed},
    {"events", "zero_sigma_and_empty", case_zero_sigma_and_empty},
    {"compression", "counterexample_internal_max", case_compression_counterexample},
    {"compression", "lexicographic_tie", case_compression_lexicographic_tie},
    {"compression", "exhaustive_subsequences", case_compression_exhaustive},
    {"compression", "error_is_internal", case_compression_error_is_internal},
    {"rendering", "bilinear_double_query", case_bilinear_double_query},
    {"rendering", "real_draw_double_target", case_rendering_real_draw},
    {"rendering", "plain_path_unchanged", case_rendering_plain_path},
    {"rendering", "invalid_inputs_rejected", case_invalid_inputs_rejected},
};

const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
