#pragma once

// Deep transmissive shadow map for the CPU rasterizer.
//
// All new geometry, matrix and curve interfaces use double precision.
//
// Light convention:
//   * The light is orthographic. `LightSetup::lightView` is a rigid
//     body transform mapping world points into light-view coordinates.
//   * Light rays travel along light-view +Z, so light-view Z is the
//     optical path length unit (ds == dZ).
//   * The caller supplies `rect` (light-view XY rectangle) and the pixel
//     grid size (width x height). Pixel (px,py) center maps to
//       lx = rect.minX + (px + 0.5) / width  * (rect.maxX - rect.minX)
//       ly = rect.minY + (py + 0.5) / height * (rect.maxY - rect.minY)
//     i.e. pixel centers live at integer+0.5 in pixel coordinates.
//   * near < far are finite. Transmission is T(z)=exp(-tau(z)) with
//     tau(z) = integral from near to z of the active extinction sum.
//     T(near)=1, T(z)=1 for z<near, T(z)=T(far) for z>far.
//
// The builder rasterizes the assembled, instance-transformed triangles
// over the light pixel grid (the same triangle-assembly / center-coverage
// path style as Renderer) and collects per-pixel boundary events. It does
// not run a separate ray/triangle intersection search.

#include <cstddef>
#include <optional>
#include <string>
#include <vector>

namespace deep_shadow {

// ---------------------------------------------------------------------------
// Double precision geometry / matrix types
// ---------------------------------------------------------------------------

struct DVec3
{
    double x = 0.0, y = 0.0, z = 0.0;

    DVec3() = default;
    DVec3(double x_, double y_, double z_) : x(x_), y(y_), z(z_) {}

    DVec3 operator-() const { return DVec3(-x, -y, -z); }
    DVec3& operator+=(const DVec3& o) { x += o.x; y += o.y; z += o.z; return *this; }
    DVec3& operator-=(const DVec3& o) { x -= o.x; y -= o.y; z -= o.z; return *this; }
};

DVec3 operator+(const DVec3& a, const DVec3& b);
DVec3 operator-(const DVec3& a, const DVec3& b);
DVec3 operator*(const DVec3& a, double s);
DVec3 operator*(double s, const DVec3& a);
double dot(const DVec3& a, const DVec3& b);
DVec3 cross(const DVec3& a, const DVec3& b);
double lengthSquared(const DVec3& v);

struct DVec4
{
    double x = 0.0, y = 0.0, z = 0.0, w = 0.0;

    DVec4() = default;
    DVec4(double x_, double y_, double z_, double w_ = 1.0)
        : x(x_), y(y_), z(z_), w(w_) {}

    DVec4& operator+=(const DVec4& o) { x += o.x; y += o.y; z += o.z; w += o.w; return *this; }
};

DVec4 operator+(const DVec4& a, const DVec4& b);
DVec4 operator*(const DVec4& a, double s);
DVec4 operator*(double s, const DVec4& a);

// Row-major 4x4 matrix: M(r,c) is row r, column c.
struct DMat4
{
    double m[4][4]{};

    DMat4() = default;

    static DMat4 identity();
    static DMat4 translation(double x, double y, double z);
    static DMat4 scale(double sx, double sy, double sz);
    // Right-handed rotation about the given axis (axis need not be unit).
    static DMat4 rotationAxis(double angleRad, const DVec3& axis);
    // Rigid view transform whose +Z axis points along (target-eye).
    static DMat4 lookAlong(const DVec3& eye, const DVec3& target,
                           const DVec3& up = DVec3(0.0, 1.0, 0.0));

    double& operator()(int r, int c) { return m[r][c]; }
    double operator()(int r, int c) const { return m[r][c]; }

    DVec4 transform(const DVec4& v) const;
    DVec3 transformPoint(const DVec3& p) const; // applies with w = 1
    double determinant3() const;                // determinant of the linear part
};

DMat4 operator*(const DMat4& a, const DMat4& b); // a then b? returns a*b column convention

struct DRect
{
    double minX = 0.0, minY = 0.0, maxX = 1.0, maxY = 1.0;

    DRect() = default;
    DRect(double minX_, double minY_, double maxX_, double maxY_)
        : minX(minX_), minY(minY_), maxX(maxX_), maxY(maxY_) {}

    double width() const { return maxX - minX; }
    double height() const { return maxY - minY; }
};

// A closed, oriented triangle mesh. `triangles` stores 3 vertex indices per
// triangle; winding is outward (CCW seen from outside the solid). The mesh
// may contain several connected shells; every edge is manifold.
struct Mesh
{
    std::vector<DVec3> vertices;
    std::vector<int> triangles;
};

// One shadow-casting instance: an oriented mesh, a non-negative extinction
// coefficient sigma (per light-space Z length, units 1/length), and a
// reversible affine placement mapping mesh-local coordinates to world.
// A placement with negative linear determinant (mirror) is handled by
// orienting crossings from the transformed solid's actual outside.
struct Instance
{
    Mesh mesh;
    double sigma = 0.0;
    DMat4 placement = DMat4::identity();
};

struct LightSetup
{
    DMat4 lightView = DMat4::identity(); // rigid world -> light view
    DRect rect;                          // light-view XY rectangle
    int width = 1;                       // light pixel columns
    int height = 1;                      // light pixel rows
    double nearZ = 0.0;
    double farZ = 1.0;
};

// One raw boundary crossing collected for a light pixel.
struct EventRecord
{
    double z = 0.0;       // true light-view Z of the triangle boundary
    int instance = -1;    // instance index
    int delta = 0;        // winding contribution: +1 enter, -1 leave
};

// ---------------------------------------------------------------------------
// Exact piecewise-constant extinction profile of one pixel
// ---------------------------------------------------------------------------

struct Profile
{
    double nearZ = 0.0;
    double farZ = 1.0;
    // Candidate depths: [near, ...distinct internal event depths..., far],
    // strictly increasing.
    std::vector<double> candidates;
    // sigma[k] is the active total extinction on [candidates[k], candidates[k+1]).
    std::vector<double> sigma;
    // tauAt[k] = true optical depth at candidates[k] (tauAt[0] == 0).
    std::vector<double> tauAt;
    int rawEventCount = 0;
};

// Sweep all events (including those outside [near,far], which carry the
// winding into `near`) and build the candidate profile. sigmas are the
// per-instance coefficients indexed by EventRecord::instance.
Profile makeProfile(double nearZ, double farZ,
                    const std::vector<EventRecord>& events,
                    const std::vector<double>& sigmas);

// Compressed curve: a subsequence of Profile::candidates (always including
// index 0 and the last index) whose tau values are the true tauAt values and
// whose inter-knot tau is linear.
struct Compression
{
    std::vector<int> selected;       // selected candidate indices
    std::vector<double> knotZ;       // candidates[selected]
    std::vector<double> knotTau;     // tauAt[selected]
    double errorBound = 0.0;         // exact analytic max |T_true - T_comp|
    int nodeCount() const { return static_cast<int>(knotZ.size()); }
};

// Exact maximum absolute transmittance error of the compressed chord that
// joins candidate indices i and j, accounting for every elementary exponential
// segment it spans and for the interior extremum of each difference.
double segmentMaxError(const Profile& profile, int i, int j);

// Minimum-knot compression under the absolute transmittance tolerance; among
// all minimum-knot solutions the lexicographically smallest retained
// candidate-index sequence is returned.
Compression compressProfile(const Profile& profile, double tolerance);

// Evaluate a compressed tau-polyline / exp curve at z (clamped to the
// [first,last] knot range semantics used by the map).
double curveTau(const std::vector<double>& knotZ,
                const std::vector<double>& knotTau, double z);
double curveTransmission(const std::vector<double>& knotZ,
                        const std::vector<double>& knotTau, double z);

// ---------------------------------------------------------------------------
// The published deep shadow map (owns all of its data)
// ---------------------------------------------------------------------------

struct PixelCurve
{
    std::vector<double> knotZ;
    std::vector<double> knotTau;
    int candidateCount = 0;   // candidate nodes before compression
    int originalEventCount = 0; // raw collected boundary events
    double errorBound = 0.0;  // verified full-interval absolute error upper bound
    std::vector<EventRecord> events; // diagnostic copy of the raw events
};

class DeepShadowMap
{
public:
    DeepShadowMap() = default;

    // Validate all inputs; on failure returns std::nullopt and fills *error
    // (when non-null) with a human-readable reason. On success the map owns
    // every curve/event and remains usable after the source geometry and
    // instances are destroyed.
    static std::optional<DeepShadowMap> build(const LightSetup& light,
                                             const std::vector<Instance>& instances,
                                             double tolerance,
                                             std::string* error = nullptr);

    int width() const { return m_width; }
    int height() const { return m_height; }
    double nearZ() const { return m_near; }
    double farZ() const { return m_far; }
    double tolerance() const { return m_tolerance; }
    const DRect& rect() const { return m_rect; }

    // Compressed-curve-only queries. px/py are light pixel indices; z is a
    // receiver point's light-view Z. Outside [near,far] the spec clamping
    // applies (T=1 before near, T=T(far) after far).
    double transmission(int px, int py, double z) const;
    double opticalDepth(int px, int py, double z) const;

    // Bilinear reconstruction at a receiver light-view point (lx,ly,z):
    // query the four adjacent light pixels independently at z, blend the
    // four transmittances with weights in pixel-center coordinates and
    // clamp every neighbor index/value. Knot positions and optical depths
    // are never blended and tau is never averaged.
    double sampleBilinear(double lx, double ly, double z) const;

    const PixelCurve& curve(int px, int py) const;
    const std::vector<EventRecord>& events(int px, int py) const;

private:
    int m_width = 0;
    int m_height = 0;
    double m_near = 0.0, m_far = 1.0, m_tolerance = 0.0;
    DRect m_rect;
    std::vector<PixelCurve> m_pixels; // size width*height, index py*width+px
};

// Independent double-precision bilinear reference built from per-pixel
// compressed curves (used by checks and available to integrators).
double bilinearFromCurves(const DeepShadowMap& map, double lx, double ly, double z);

} // namespace deep_shadow
