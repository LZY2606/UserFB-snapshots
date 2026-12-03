#include "deep_shadow.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <limits>
#include <set>
#include <sstream>
#include <utility>

namespace deep_shadow {

namespace {

constexpr double kDepthEpsRel = 1e-12;

bool finiteAll(const DMat4& m)
{
    for (int r = 0; r < 4; ++r)
        for (int c = 0; c < 4; ++c)
            if (!std::isfinite(m.m[r][c])) return false;
    return true;
}

bool finiteVec(const DVec3& v)
{
    return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
}

} // namespace

// ---------------------------------------------------------------------------
// Double vector / matrix basics
// ---------------------------------------------------------------------------

DVec3 operator+(const DVec3& a, const DVec3& b) { return DVec3(a.x + b.x, a.y + b.y, a.z + b.z); }
DVec3 operator-(const DVec3& a, const DVec3& b) { return DVec3(a.x - b.x, a.y - b.y, a.z - b.z); }
DVec3 operator*(const DVec3& a, double s) { return DVec3(a.x * s, a.y * s, a.z * s); }
DVec3 operator*(double s, const DVec3& a) { return a * s; }

double dot(const DVec3& a, const DVec3& b) { return a.x * b.x + a.y * b.y + a.z * b.z; }

DVec3 cross(const DVec3& a, const DVec3& b)
{
    return DVec3(a.y * b.z - a.z * b.y,
                 a.z * b.x - a.x * b.z,
                 a.x * b.y - a.y * b.x);
}

double lengthSquared(const DVec3& v) { return dot(v, v); }

DVec4 operator+(const DVec4& a, const DVec4& b)
{
    return DVec4(a.x + b.x, a.y + b.y, a.z + b.z, a.w + b.w);
}

DVec4 operator*(const DVec4& a, double s)
{
    return DVec4(a.x * s, a.y * s, a.z * s, a.w * s);
}

DVec4 operator*(double s, const DVec4& a) { return a * s; }

DMat4 DMat4::identity()
{
    DMat4 m;
    m.m[0][0] = m.m[1][1] = m.m[2][2] = m.m[3][3] = 1.0;
    return m;
}

DMat4 DMat4::translation(double x, double y, double z)
{
    DMat4 m = identity();
    m.m[0][3] = x;
    m.m[1][3] = y;
    m.m[2][3] = z;
    return m;
}

DMat4 DMat4::scale(double sx, double sy, double sz)
{
    DMat4 m = identity();
    m.m[0][0] = sx;
    m.m[1][1] = sy;
    m.m[2][2] = sz;
    return m;
}

DMat4 DMat4::rotationAxis(double angleRad, const DVec3& axis)
{
    double len = std::sqrt(lengthSquared(axis));
    if (len == 0.0 || !std::isfinite(len)) return identity();
    double x = axis.x / len, y = axis.y / len, z = axis.z / len;
    double c = std::cos(angleRad), s = std::sin(angleRad), d = 1.0 - c;
    DMat4 m = identity();
    // Row-major rotation matrix (Rodrigues).
    m.m[0][0] = c + x * x * d;       m.m[0][1] = x * y * d - z * s; m.m[0][2] = x * z * d + y * s;
    m.m[1][0] = y * x * d + z * s;  m.m[1][1] = c + y * y * d;     m.m[1][2] = y * z * d - x * s;
    m.m[2][0] = z * x * d - y * s;   m.m[2][1] = z * y * d + x * s; m.m[2][2] = c + z * z * d;
    return m;
}

DMat4 DMat4::lookAlong(const DVec3& eye, const DVec3& target, const DVec3& up)
{
    DVec3 zAxis = target - eye;
    double zl = std::sqrt(lengthSquared(zAxis));
    if (zl == 0.0) return identity();
    zAxis = zAxis * (1.0 / zl); // view +Z is the ray direction

    DVec3 xAxis = cross(up, zAxis);
    double xl = std::sqrt(lengthSquared(xAxis));
    if (xl < 1e-18) xAxis = DVec3(1.0, 0.0, 0.0);
    else xAxis = xAxis * (1.0 / xl);

    DVec3 yAxis = cross(zAxis, xAxis); // right-handed: x cross y = z

    DMat4 r;
    r.m[0][0] = xAxis.x; r.m[0][1] = xAxis.y; r.m[0][2] = xAxis.z; r.m[0][3] = -dot(xAxis, eye);
    r.m[1][0] = yAxis.x; r.m[1][1] = yAxis.y; r.m[1][2] = yAxis.z; r.m[1][3] = -dot(yAxis, eye);
    r.m[2][0] = zAxis.x; r.m[2][1] = zAxis.y; r.m[2][2] = zAxis.z; r.m[2][3] = -dot(zAxis, eye);
    r.m[3][0] = 0.0;    r.m[3][1] = 0.0;    r.m[3][2] = 0.0;    r.m[3][3] = 1.0;
    return r;
}

DVec4 DMat4::transform(const DVec4& v) const
{
    return DVec4(
        m[0][0] * v.x + m[0][1] * v.y + m[0][2] * v.z + m[0][3] * v.w,
        m[1][0] * v.x + m[1][1] * v.y + m[1][2] * v.z + m[1][3] * v.w,
        m[2][0] * v.x + m[2][1] * v.y + m[2][2] * v.z + m[2][3] * v.w,
        m[3][0] * v.x + m[3][1] * v.y + m[3][2] * v.z + m[3][3] * v.w);
}

DVec3 DMat4::transformPoint(const DVec3& p) const
{
    DVec4 r = transform(DVec4(p.x, p.y, p.z, 1.0));
    // Affine placements and rigid views have w == 1; guard anyway.
    double iw = (r.w != 0.0 && std::isfinite(r.w)) ? 1.0 / r.w : 1.0;
    return DVec3(r.x * iw, r.y * iw, r.z * iw);
}

double DMat4::determinant3() const
{
    const double a = m[0][0], b = m[0][1], c = m[0][2];
    const double d = m[1][0], e = m[1][1], f = m[1][2];
    const double g = m[2][0], h = m[2][1], i = m[2][2];
    return a * (e * i - f * h) - b * (d * i - f * g) + c * (d * h - e * g);
}

DMat4 operator*(const DMat4& A, const DMat4& B)
{
    DMat4 C;
    for (int r = 0; r < 4; ++r)
        for (int c = 0; c < 4; ++c)
        {
            double s = 0.0;
            for (int k = 0; k < 4; ++k) s += A.m[r][k] * B.m[k][c];
            C.m[r][c] = s;
        }
    return C;
}

// ---------------------------------------------------------------------------
// Curve evaluation
// ---------------------------------------------------------------------------

double curveTau(const std::vector<double>& knotZ,
                const std::vector<double>& knotTau, double z)
{
    const int n = static_cast<int>(knotZ.size());
    if (n == 0) return 0.0;
    if (z <= knotZ.front()) return knotTau.front();
    if (z >= knotZ.back()) return knotTau.back();

    // First knot strictly greater than z.
    int hi = 1;
    while (hi < n && knotZ[hi] <= z) ++hi;
    int lo = hi - 1;
    double span = knotZ[hi] - knotZ[lo];
    double t = span != 0.0 ? (z - knotZ[lo]) / span : 0.0;
    return knotTau[lo] + t * (knotTau[hi] - knotTau[lo]);
}

double curveTransmission(const std::vector<double>& knotZ,
                         const std::vector<double>& knotTau, double z)
{
    if (knotZ.empty()) return 1.0;
    if (z <= knotZ.front()) return 1.0; // T(near) = 1, before near = 1
    double tau = curveTau(knotZ, knotTau, z);
    double t = std::exp(-tau);
    if (!std::isfinite(t)) t = (tau > 0.0) ? 0.0 : 1.0;
    return std::clamp(t, 0.0, 1.0);
}

// ---------------------------------------------------------------------------
// Profile construction
// ---------------------------------------------------------------------------

Profile makeProfile(double nearZ, double farZ,
                    const std::vector<EventRecord>& events,
                    const std::vector<double>& sigmas)
{
    Profile p;
    p.nearZ = nearZ;
    p.farZ = farZ;
    p.rawEventCount = static_cast<int>(events.size());

    double scale = 1.0;
    scale = std::max(scale, std::fabs(nearZ));
    scale = std::max(scale, std::fabs(farZ));
    for (const auto& e : events) scale = std::max(scale, std::fabs(e.z));
    const double eps = kDepthEpsRel * scale;

    // Sort events by depth.
    std::vector<EventRecord> sorted = events;
    std::sort(sorted.begin(), sorted.end(),
              [](const EventRecord& a, const EventRecord& b) { return a.z < b.z; });

    // Group events at the same depth (within the relative epsilon) and sum
    // the per-instance winding deltas of the group.
    struct Group
    {
        double z;
        std::vector<int> delta; // indexed by instance
    };
    std::vector<Group> groups;
    for (const auto& e : sorted)
    {
        if (groups.empty() || std::fabs(e.z - groups.back().z) > eps)
        {
            Group g;
            g.z = e.z;
            g.delta.assign(sigmas.size(), 0);
            if (e.instance >= 0 && e.instance < static_cast<int>(g.delta.size()))
                g.delta[e.instance] += e.delta;
            groups.push_back(std::move(g));
        }
        else
        {
            if (e.instance >= 0 && e.instance < static_cast<int>(groups.back().delta.size()))
                groups.back().delta[e.instance] += e.delta;
            // Keep the representative depth stable; snap later.
        }
    }

    // Snap groups lying on the range endpoints to the endpoints.
    for (auto& g : groups)
    {
        if (std::fabs(g.z - nearZ) <= eps) g.z = nearZ;
        else if (std::fabs(g.z - farZ) <= eps) g.z = farZ;
    }
    std::sort(groups.begin(), groups.end(),
              [](const Group& a, const Group& b) { return a.z < b.z; });
    groups.erase(std::unique(groups.begin(), groups.end(),
                             [](const Group& a, const Group& b) { return a.z == b.z; }),
                 groups.end());

    // Candidate depths: endpoints + distinct internal group depths.
    p.candidates.push_back(nearZ);
    for (const auto& g : groups)
    {
        if (g.z > nearZ && g.z < farZ) p.candidates.push_back(g.z);
    }
    p.candidates.push_back(farZ);
    std::sort(p.candidates.begin(), p.candidates.end());
    p.candidates.erase(std::unique(p.candidates.begin(), p.candidates.end()),
                     p.candidates.end());

    // Sweep winding per instance; the state on [c[k], c[k+1]) is after all
    // groups at depth <= c[k], so media crossing `near` is counted from
    // near onward using the carry-in winding.
    std::vector<int> winding(sigmas.size(), 0);
    size_t gi = 0;
    p.sigma.assign(p.candidates.size() - 1, 0.0);
    for (int k = 0; k + 1 < static_cast<int>(p.candidates.size()); ++k)
    {
        double ck = p.candidates[k];
        while (gi < groups.size() && groups[gi].z <= ck)
        {
            for (int i = 0; i < static_cast<int>(winding.size()); ++i)
                winding[i] += groups[gi].delta[i];
            ++gi;
        }
        double active = 0.0;
        for (int i = 0; i < static_cast<int>(sigmas.size()); ++i)
            if (winding[i] != 0) active += sigmas[i]; // same instance shells: one layer
        p.sigma[k] = active;
    }

    p.tauAt.assign(p.candidates.size(), 0.0);
    for (int k = 0; k + 1 < static_cast<int>(p.candidates.size()); ++k)
        p.tauAt[k + 1] = p.tauAt[k] + p.sigma[k] * (p.candidates[k + 1] - p.candidates[k]);

    return p;
}

// ---------------------------------------------------------------------------
// Exact segment error and minimum-knot compression
// ---------------------------------------------------------------------------

double segmentMaxError(const Profile& p, int i, int j)
{
    const int n = static_cast<int>(p.candidates.size());
    if (i < 0 || j >= n || i >= j) return 0.0;

    double zI = p.candidates[i], zJ = p.candidates[j];
    double tauI = p.tauAt[i], tauJ = p.tauAt[j];
    double span = zJ - zI;
    double m = span != 0.0 ? (tauJ - tauI) / span : 0.0; // compressed chord slope

    double worst = 0.0;
    for (int k = i; k < j; ++k)
    {
        double z0 = p.candidates[k];
        double z1 = p.candidates[k + 1];
        double s = p.sigma[k]; // true slope on this elementary interval
        double tauK = p.tauAt[k];

        auto trueT = [&](double z) { return std::exp(-(tauK + s * (z - z0))); };
        auto compT = [&](double z) { return std::exp(-(tauI + m * (z - zI))); };
        auto errAt = [&](double z) { return std::fabs(trueT(z) - compT(z)); };

        worst = std::max(worst, errAt(z0));
        worst = std::max(worst, errAt(z1));

        // Interior extremum of D(z)=T_true-T_comp where D'=0:
        //   s*T_true = m*T_comp  =>  tau_true - tau_comp = ln(s/m).
        // tau_true - tau_comp is linear with slope (s - m).
        if (s > 0.0 && m > 0.0)
        {
            double delta0 = tauK - (tauI + m * (z0 - zI));
            double denom = s - m;
            if (std::fabs(denom) > 1e-300)
            {
                double zStar = z0 + (std::log(s / m) - delta0) / denom;
                if (zStar > z0 && zStar < z1)
                    worst = std::max(worst, errAt(zStar));
            }
        }
    }
    return worst;
}

Compression compressProfile(const Profile& p, double tolerance)
{
    const int n = static_cast<int>(p.candidates.size());
    Compression result;
    if (n == 0) return result;

    // Edge admissibility cache (computed on demand).
    auto edgeOk = [&](int i, int j, double* errOut) {
        double e = segmentMaxError(p, i, j);
        if (errOut) *errOut = e;
        return e <= tolerance;
    };

    const int INF = std::numeric_limits<int>::max() / 4;
    std::vector<int> need(n, INF); // min number of segments from i to n-1
    need[n - 1] = 0;
    for (int i = n - 2; i >= 0; --i)
    {
        for (int j = i + 1; j < n; ++j)
        {
            if (edgeOk(i, j, nullptr) && need[j] != INF)
                need[i] = std::min(need[i], need[j] + 1);
        }
    }

    // Reconstruct the lexicographically smallest index sequence among all
    // minimum-knot solutions: at each step pick the smallest next index that
    // is admissible and still achieves the optimal remaining segment count.
    std::vector<int> sel;
    sel.push_back(0);
    int cur = 0;
    while (cur != n - 1)
    {
        bool advanced = false;
        for (int j = cur + 1; j < n; ++j)
        {
            if (need[j] != INF && need[j] == need[cur] - 1 && edgeOk(cur, j, nullptr))
            {
                sel.push_back(j);
                cur = j;
                advanced = true;
                break;
            }
        }
        if (!advanced)
        {
            // Defensive fallback: keep every candidate (always exact).
            sel.clear();
            for (int k = 0; k < n; ++k) sel.push_back(k);
            break;
        }
    }

    result.selected = std::move(sel);
    result.knotZ.reserve(result.selected.size());
    result.knotTau.reserve(result.selected.size());
    result.errorBound = 0.0;
    for (int idx : result.selected)
    {
        result.knotZ.push_back(p.candidates[idx]);
        result.knotTau.push_back(p.tauAt[idx]);
    }
    for (size_t q = 0; q + 1 < result.selected.size(); ++q)
        result.errorBound = std::max(result.errorBound,
                                     segmentMaxError(p, result.selected[q], result.selected[q + 1]));
    return result;
}

// ---------------------------------------------------------------------------
// Map validation and rasterization build
// ---------------------------------------------------------------------------

namespace {

struct AssembledTriangle
{
    int instance;
    int va, vb, vc;          // local vertex indices (for edge diagnostics)
    DVec3 p[3];             // light-view vertices
    int delta;              // corrected winding contribution of this triangle
};

std::string validateInputs(const LightSetup& light,
                           const std::vector<Instance>& instances,
                           double tolerance)
{
    if (!std::isfinite(tolerance) || tolerance <= 0.0 || tolerance >= 1.0)
        return "tolerance must satisfy 0 < tolerance < 1";
    if (light.width <= 0 || light.height <= 0)
        return "light pixel dimensions must be positive";
    if (!std::isfinite(light.nearZ) || !std::isfinite(light.farZ) ||
        !(light.nearZ < light.farZ))
        return "light requires finite near < far";
    if (!std::isfinite(light.rect.minX) || !std::isfinite(light.rect.minY) ||
        !std::isfinite(light.rect.maxX) || !std::isfinite(light.rect.maxY) ||
        !(light.rect.maxX > light.rect.minX) || !(light.rect.maxY > light.rect.minY))
        return "light rectangle must be finite with positive width and height";
    if (!finiteAll(light.lightView))
        return "lightView matrix contains non-finite entries";

    for (size_t ii = 0; ii < instances.size(); ++ii)
    {
        const Instance& inst = instances[ii];
        std::ostringstream os;
        os << "instance " << ii;
        if (!std::isfinite(inst.sigma) || inst.sigma < 0.0)
            return os.str() + ": sigma must be finite and non-negative";
        if (!finiteAll(inst.placement))
            return os.str() + ": placement matrix contains non-finite entries";
        if (std::fabs(inst.placement.determinant3()) <
            std::numeric_limits<double>::min() * 1024.0)
            return os.str() + ": placement must be reversible (non-zero linear determinant)";
        const Mesh& mesh = inst.mesh;
        if (mesh.vertices.empty() || mesh.triangles.empty())
            return os.str() + ": mesh is empty";
        for (const auto& v : mesh.vertices)
            if (!finiteVec(v)) return os.str() + ": vertex position is not finite";
        if (mesh.triangles.size() % 3 != 0)
            return os.str() + ": triangle index count is not a multiple of 3";
        for (size_t t = 0; t < mesh.triangles.size(); t += 3)
        {
            int ia = mesh.triangles[t], ib = mesh.triangles[t + 1], ic = mesh.triangles[t + 2];
            if (ia < 0 || ib < 0 || ic < 0 ||
                ia >= static_cast<int>(mesh.vertices.size()) ||
                ib >= static_cast<int>(mesh.vertices.size()) ||
                ic >= static_cast<int>(mesh.vertices.size()))
                return os.str() + ": triangle index out of range";
            const DVec3& a = mesh.vertices[ia];
            const DVec3& b = mesh.vertices[ib];
            const DVec3& c = mesh.vertices[ic];
            DVec3 n = cross(b - a, c - a);
            if (lengthSquared(n) == 0.0)
                return os.str() + ": degenerate (zero-area) triangle";
        }
    }
    return {};
}

// Half-open (top-left style) center coverage in PIXEL coordinates (pixel
// centers at integer+0.5). Vertex pixel coordinates are the affine mapping of
// the light-view XY coordinates; barycentric weights are invariant under
// that affine map and are reused for light-space Z interpolation.
//
// The rule canonicalizes each triangle to CCW in pixel space and treats a
// zero edge function as covered only for a directed "top/left" edge
// (dy > 0, or dy == 0 and dx < 0 in the canonical direction). For a shared
// edge the two incident triangles traverse it in opposite canonical
// directions, so exactly one of them owns a pixel-center sample on the edge.
bool halfOpenCoverage(double p0x, double p0y,
                      double p1x, double p1y,
                      double p2x, double p2y,
                      double qx, double qy,
                      double& w0, double& w1, double& w2)
{
    const double ar = (p1x - p0x) * (p2y - p0y) - (p2x - p0x) * (p1y - p0y);
    if (ar == 0.0) return false; // projected edge-on / zero projected area

    const double sign = ar > 0.0 ? 1.0 : -1.0;

    // Edge functions in original cyclic order.
    const double e0 = (p1x - p0x) * (qy - p0y) - (p1y - p0y) * (qx - p0x);
    const double e1 = (p2x - p1x) * (qy - p1y) - (p2y - p1y) * (qx - p1x);
    const double e2 = (p0x - p2x) * (qy - p2y) - (p0y - p2y) * (qx - p2x);

    const double s0 = e0 * sign, s1 = e1 * sign, s2 = e2 * sign;
    if (s0 < 0.0 || s1 < 0.0 || s2 < 0.0) return false;

    auto boundaryOwned = [&](double edgeFnSigned, double dxOrig, double dyOrig, int edgeIndex) {
        if (edgeFnSigned > 0.0) return true; // strictly interior side
        // Canonical (CCW) direction of this original cyclic edge.
        double cdx = dxOrig, cdy = dyOrig;
        if (sign < 0.0) { cdx = -cdx; cdy = -cdy; }
        (void)edgeIndex;
        return (cdy > 0.0) || (cdy == 0.0 && cdx < 0.0);
    };

    if (!boundaryOwned(s0, p1x - p0x, p1y - p0y, 0)) return false;
    if (!boundaryOwned(s1, p2x - p1x, p2y - p1y, 1)) return false;
    if (!boundaryOwned(s2, p0x - p2x, p0y - p2y, 2)) return false;

    // Barycentric weights for the original order (double precision).
    const double v2x = qx - p0x, v2y = qy - p0y;
    w1 = ((v2x * (p2y - p0y) - (p2x - p0x) * v2y)) / ar; // weight of q1
    w2 = ((p1x - p0x) * v2y - v2x * (p1y - p0y)) / ar;   // weight of q2
    w0 = 1.0 - w1 - w2;
    return true;
}

} // namespace

std::optional<DeepShadowMap> DeepShadowMap::build(const LightSetup& light,
                                                 const std::vector<Instance>& instances,
                                                 double tolerance,
                                                 std::string* error)
{
    std::string err = validateInputs(light, instances, tolerance);
    if (!err.empty())
    {
        if (error) *error = err;
        return std::nullopt;
    }

    DeepShadowMap map;
    map.m_width = light.width;
    map.m_height = light.height;
    map.m_near = light.nearZ;
    map.m_far = light.farZ;
    map.m_tolerance = tolerance;
    map.m_rect = light.rect;
    map.m_pixels.assign(static_cast<size_t>(light.width) * light.height, PixelCurve{});

    const double rx = light.rect.width();
    const double ry = light.rect.height();
    auto toU = [&](double lx) { return (lx - light.rect.minX) / rx * light.width; };
    auto toV = [&](double ly) { return (ly - light.rect.minY) / ry * light.height; };

    // Assemble all instance triangles into one production-style triangle list,
    // transforming vertices into light view and deriving the corrected enter
    // /leave sign (mirror placements reverse the transformed winding).
    std::vector<AssembledTriangle> tris;
    std::vector<double> sigmas;
    sigmas.reserve(instances.size());
    for (int ii = 0; ii < static_cast<int>(instances.size()); ++ii)
    {
        const Instance& inst = instances[ii];
        sigmas.push_back(inst.sigma);
        DMat4 L = light.lightView * inst.placement;
        double detL = L.determinant3();
        int detSign = (detL > 0.0) ? 1 : -1;

        const Mesh& mesh = inst.mesh;
        for (size_t t = 0; t + 3 <= mesh.triangles.size(); t += 3)
        {
            int ia = mesh.triangles[t];
            int ib = mesh.triangles[t + 1];
            int ic = mesh.triangles[t + 2];
            DVec3 pa = L.transformPoint(mesh.vertices[ia]);
            DVec3 pb = L.transformPoint(mesh.vertices[ib]);
            DVec3 pc = L.transformPoint(mesh.vertices[ic]);

            DVec3 ng = cross(pb - pa, pc - pa);
            // delta = -sign(d_lightDir . n_out); n_out follows the true
            // outside of the placed solid, i.e. detSign * geometric normal
            // of the transformed stored winding.
            int ngzSign = (ng.z > 0.0) ? 1 : (ng.z < 0.0 ? -1 : 0);
            int delta = -detSign * ngzSign;

            AssembledTriangle at;
            at.instance = ii;
            at.va = ia; at.vb = ib; at.vc = ic;
            at.p[0] = pa; at.p[1] = pb; at.p[2] = pc;
            at.delta = delta;
            tris.push_back(at);
        }
    }

    // Scatter rasterization: for every triangle scan its pixel bbox and emit
    // at most one boundary event per covered pixel center.
    std::vector<std::vector<EventRecord>> pixelEvents(
        static_cast<size_t>(light.width) * light.height);

    for (const AssembledTriangle& tr : tris)
    {
        double u0 = toU(tr.p[0].x), v0 = toV(tr.p[0].y);
        double u1 = toU(tr.p[1].x), v1 = toV(tr.p[1].y);
        double u2 = toU(tr.p[2].x), v2 = toV(tr.p[2].y);

        double minU = std::min({u0, u1, u2});
        double maxU = std::max({u0, u1, u2});
        double minV = std::min({v0, v1, v2});
        double maxV = std::max({v0, v1, v2});

        int x0 = static_cast<int>(std::floor(minU));
        int x1 = static_cast<int>(std::ceil(maxU));
        int y0 = static_cast<int>(std::floor(minV));
        int y1 = static_cast<int>(std::ceil(maxV));
        x0 = std::max(x0, 0);
        y0 = std::max(y0, 0);
        x1 = std::min(x1, light.width - 1);
        y1 = std::min(y1, light.height - 1);
        if (x0 > x1 || y0 > y1) continue;

        for (int px = x0; px <= x1; ++px)
        {
            double qx = static_cast<double>(px) + 0.5;
            for (int py = y0; py <= y1; ++py)
            {
                double qy = static_cast<double>(py) + 0.5;
                double w0, w1, w2;
                if (!halfOpenCoverage(u0, v0, u1, v1, u2, v2, qx, qy, w0, w1, w2))
                    continue;

                double z = w0 * tr.p[0].z + w1 * tr.p[1].z + w2 * tr.p[2].z;
                size_t idx = static_cast<size_t>(py) * light.width + px;
                pixelEvents[idx].push_back(EventRecord{z, tr.instance, tr.delta});
            }
        }
    }

    // Build the compressed curve for every pixel and publish it.
    for (int py = 0; py < light.height; ++py)
    {
        for (int px = 0; px < light.width; ++px)
        {
            size_t idx = static_cast<size_t>(py) * light.width + px;
            PixelCurve& pc = map.m_pixels[idx];
            pc.events = std::move(pixelEvents[idx]);
            pc.originalEventCount = static_cast<int>(pc.events.size());

            Profile profile = makeProfile(light.nearZ, light.farZ, pc.events, sigmas);
            pc.candidateCount = static_cast<int>(profile.candidates.size());

            Compression comp = compressProfile(profile, tolerance);
            pc.knotZ = std::move(comp.knotZ);
            pc.knotTau = std::move(comp.knotTau);
            pc.errorBound = comp.errorBound;
        }
    }

    return map;
}

const PixelCurve& DeepShadowMap::curve(int px, int py) const
{
    static const PixelCurve empty;
    if (px < 0 || py < 0 || px >= m_width || py >= m_height) return empty;
    return m_pixels[static_cast<size_t>(py) * m_width + px];
}

const std::vector<EventRecord>& DeepShadowMap::events(int px, int py) const
{
    return curve(px, py).events;
}

double DeepShadowMap::opticalDepth(int px, int py, double z) const
{
    const PixelCurve& c = curve(px, py);
    if (c.knotZ.empty()) return 0.0;
    if (z <= m_near) return 0.0;
    if (z >= m_far) return c.knotTau.back();
    return curveTau(c.knotZ, c.knotTau, z);
}

double DeepShadowMap::transmission(int px, int py, double z) const
{
    const PixelCurve& c = curve(px, py);
    if (c.knotZ.empty()) return 1.0;
    return curveTransmission(c.knotZ, c.knotTau, z);
}

double bilinearFromCurves(const DeepShadowMap& map, double lx, double ly, double z)
{
    const DRect& r = map.rect();
    double u = (lx - r.minX) / r.width() * map.width();
    double v = (ly - r.minY) / r.height() * map.height();
    double gx = u - 0.5;
    double gy = v - 0.5;
    int i0 = static_cast<int>(std::floor(gx));
    int j0 = static_cast<int>(std::floor(gy));
    double tx = gx - static_cast<double>(i0);
    double ty = gy - static_cast<double>(j0);

    int W = map.width(), H = map.height();
    auto clampIdx = [](int i, int n) { return std::clamp(i, 0, n - 1); };

    double t00 = std::clamp(map.transmission(clampIdx(i0, W), clampIdx(j0, H), z), 0.0, 1.0);
    double t10 = std::clamp(map.transmission(clampIdx(i0 + 1, W), clampIdx(j0, H), z), 0.0, 1.0);
    double t01 = std::clamp(map.transmission(clampIdx(i0, W), clampIdx(j0 + 1, H), z), 0.0, 1.0);
    double t11 = std::clamp(map.transmission(clampIdx(i0 + 1, W), clampIdx(j0 + 1, H), z), 0.0, 1.0);

    double a = t00 * (1.0 - tx) + t10 * tx;
    double b = t01 * (1.0 - tx) + t11 * tx;
    return std::clamp(a * (1.0 - ty) + b * ty, 0.0, 1.0);
}

double DeepShadowMap::sampleBilinear(double lx, double ly, double z) const
{
    // Same convention as bilinearFromCurves but using the stored rectangle.
    double u = (lx - m_rect.minX) / m_rect.width() * m_width;
    double v = (ly - m_rect.minY) / m_rect.height() * m_height;
    double gx = u - 0.5;
    double gy = v - 0.5;
    int i0 = static_cast<int>(std::floor(gx));
    int j0 = static_cast<int>(std::floor(gy));
    double tx = gx - static_cast<double>(i0);
    double ty = gy - static_cast<double>(j0);

    auto clampIdx = [](int i, int n) { return std::clamp(i, 0, n - 1); };
    int W = m_width, H = m_height;

    // Query each of the four adjacent compressed curves independently at the
    // receiver z; never blend knot positions or average optical depths.
    double t00 = std::clamp(transmission(clampIdx(i0, W), clampIdx(j0, H), z), 0.0, 1.0);
    double t10 = std::clamp(transmission(clampIdx(i0 + 1, W), clampIdx(j0, H), z), 0.0, 1.0);
    double t01 = std::clamp(transmission(clampIdx(i0, W), clampIdx(j0 + 1, H), z), 0.0, 1.0);
    double t11 = std::clamp(transmission(clampIdx(i0 + 1, W), clampIdx(j0 + 1, H), z), 0.0, 1.0);

    double low = t00 * (1.0 - tx) + t10 * tx;
    double high = t01 * (1.0 - tx) + t11 * tx;
    return std::clamp(low * (1.0 - ty) + high * ty, 0.0, 1.0);
}

} // namespace deep_shadow
