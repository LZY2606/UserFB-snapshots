// ============================================================================
// task_tests/nib_cases.cpp
//
// C++17 tests for the calligraphy nib stroke entry:
//   - group "sweep":  tessellate_nib_stroke geometric accuracy against an
//                      independent ellipse membership predicate and a finer
//                      adaptive interval reference (rotating thin nib,
//                      multi-turn angle, varying axes, shear, mirror,
//                      epsilon-driven subdivision);
//   - group "union":   union semantics (self intersection, holes, segment
//                      split invariance, single/empty input, validation);
//   - group "canvas": drawNibStroke 8x8 supersampled rendering against an
//                      independent golden renderer (semi-transparent
//                      self-intersection, coordinate pattern sampler, clip,
//                      Multiply, double draw stacking).
//
// This file defines task_cases / task_case_count for task_support/driver.c
// and intentionally defines no main().
// ============================================================================

#define MICROGL_USE_STD_MATH

#include "task_support/check.h"

#include <microgl/nib_stroke.h>
#include <microgl/canvas.h>
#include <microgl/bitmaps/bitmap.h>
#include <microgl/pixel_coders/RGB888_PACKED_32.h>
#include <microgl/samplers/flat_color.h>
#include <microgl/samplers/sampler.h>
#include <microgl/blend_modes/Multiply.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <exception>
#include <functional>
#include <limits>
#include <string>
#include <vector>

using namespace microgl;

namespace {

constexpr double TEST_PI = 3.141592653589793238462643383279502884;
constexpr double TEST_TWO_PI = 2.0 * TEST_PI;

// ---------------------------------------------------------------------------
// Small affine matrix used by the tests (user -> device), kept independent
// from microgl::matrix_3x3 for the reference side.
// ---------------------------------------------------------------------------
struct TestMat {
    double a = 1, b = 0, tx = 0;
    double c = 0, d = 1, ty = 0;

    NibVertex apply(double x, double y) const { return {a * x + b * y + tx, c * x + d * y + ty}; }
    NibVertex inv(double qx, double qy) const {
        const double det = a * d - b * c;
        const double iv = 1.0 / det;
        const double rx = qx - tx, ry = qy - ty;
        return {iv * (d * rx - b * ry), iv * (-c * rx + a * ry)};
    }
    matrix_3x3<double> mg() const {
        matrix_3x3<double> m; // identity by default
        m(0, 0) = a; m(0, 1) = b; m(0, 2) = tx;
        m(1, 0) = c; m(1, 1) = d; m(1, 2) = ty;
        m(2, 0) = 0; m(2, 1) = 0; m(2, 2) = 1;
        return m;
    }
    static TestMat identity() { return TestMat{}; }
    static TestMat rotation(double ang) {
        TestMat m;
        const double c = std::cos(ang), s = std::sin(ang);
        m.a = c; m.b = -s; m.c = s; m.d = c;
        return m;
    }
    static TestMat scale(double sx, double sy) { TestMat m; m.a = sx; m.d = sy; return m; }
    static TestMat shearX(double k) { TestMat m; m.b = k; return m; }
    static TestMat mirrorX(double tx) { TestMat m; m.a = -1.0; m.tx = tx; return m; }
};

// ---------------------------------------------------------------------------
// Independent reference geometry: exact ellipse inequality plus a finer
// adaptive interval sweep search, written separately from the library.
// ---------------------------------------------------------------------------
namespace refgeo {

struct K { double x, y, a, b, ang; };

// Proper linear interpolation of the five knot quantities (angle stays
// expanded: the raw unwrapped delta is interpolated).
inline K interp(const K & k0, const K & k1, double t) {
    K k;
    k.x = k0.x + (k1.x - k0.x) * t;
    k.y = k0.y + (k1.y - k0.y) * t;
    k.a = k0.a + (k1.a - k0.a) * t;
    k.b = k0.b + (k1.b - k0.b) * t;
    k.ang = k0.ang + (k1.ang - k0.ang) * t;
    return k;
}

// Exact filled ellipse test in user space.
inline bool ellContains(const K & k, double px, double py) {
    const double dx = px - k.x, dy = py - k.y;
    const double c = std::cos(k.ang), s = std::sin(k.ang);
    const double lx = c * dx + s * dy;
    const double ly = -s * dx + c * dy;
    const double q = (lx * lx) / (k.a * k.a) + (ly * ly) / (k.b * k.b);
    return q <= 1.0 + 1e-11;
}

// Conservative motion bound for one segment (independent formula).
inline double motionBound(const K & k0, const K & k1) {
    const double dc = std::hypot(k1.x - k0.x, k1.y - k0.y);
    const double da = std::abs(k1.a - k0.a), db = std::abs(k1.b - k0.b);
    const double dth = k1.ang - k0.ang;
    const double am = std::max(k0.a, k1.a), bm = std::max(k0.b, k1.b);
    return dc + da + am * std::abs(dth) + db + bm * std::abs(dth);
}

// Adaptive segment sweep membership with bisection + dilation pruning and a
// fine leaf scan (the "finer adaptive interval reference").
inline bool segContains(const K & k0, const K & k1, double px, double py) {
    const double xlo = std::min(k0.x - k0.a - k0.b, k1.x - k1.a - k1.b);
    const double xhi = std::max(k0.x + k0.a + k0.b, k1.x + k1.a + k1.b);
    const double ylo = std::min(k0.y - k0.a - k0.b, k1.y - k1.a - k1.b);
    const double yhi = std::max(k0.y + k0.a + k0.b, k1.y + k1.b + k1.b);
    if (px < xlo || px > xhi || py < ylo || py > yhi) return false;
    const double B = motionBound(k0, k1);

    auto distEllipse = [&](const K & k) -> double {
        // distance from (px,py) to the ellipse boundary via Newton in local frame
        const double dx = px - k.x, dy = py - k.y;
        const double c = std::cos(k.ang), s = std::sin(k.ang);
        const double lx = c * dx + s * dy, ly = -s * dx + c * dy;
        if ((lx * lx) / (k.a * k.a) + (ly * ly) / (k.b * k.b) <= 1.0) return 0.0;
        double phi = std::atan2(ly / k.b, lx / k.a);
        for (int it = 0; it < 30; ++it) {
            const double cp = std::cos(phi), sp = std::sin(phi);
            const double h = (k.b * k.b - k.a * k.a) * sp * cp
                            + k.a * lx * sp - k.b * ly * cp;
            const double hp = (k.b * k.b - k.a * k.a) * (cp * cp - sp * sp)
                              + k.a * lx * cp + k.b * ly * sp;
            if (std::abs(hp) < 1e-30) break;
            double step = h / hp;
            if (std::abs(step) > 1.0) step = step > 0 ? 1.0 : -1.0;
            phi -= step;
            if (std::abs(step) < 1e-15) break;
        }
        const double cp = std::cos(phi), sp = std::sin(phi);
        return std::hypot(lx - k.a * cp, ly - k.b * sp);
    };

    std::function<bool(double, double, int)> rec = [&](double t0, double t1, int depth) -> bool {
        const double tm = 0.5 * (t0 + t1);
        const K km = interp(k0, k1, tm);
        if (ellContains(km, px, py)) return true;
        if (ellContains(interp(k0, k1, t0), px, py) ||
            ellContains(interp(k0, k1, t1), px, py)) return true;
        const double h = 0.5 * (t1 - t0);
        const double radius = h * B;
        const double d = distEllipse(km);
        if (d > radius + 1e-9 + 1e-12 * std::max(1.0, std::max(std::abs(px), std::abs(py))))
            return false;
        if (depth >= 42) {
            for (int i = 1; i < 24; ++i)
                if (ellContains(interp(k0, k1, t0 + (t1 - t0) * i / 24.0), px, py))
                    return true;
            return false;
        }
        return rec(t0, tm, depth + 1) || rec(tm, t1, depth + 1);
    };
    return rec(0.0, 1.0, 0);
}

inline bool unionContains(const K * ks, std::size_t n, double px, double py) {
    if (n == 0) return false;
    if (n == 1) return ellContains(ks[0], px, py);
    for (std::size_t i = 0; i + 1 < n; ++i)
        if (segContains(ks[i], ks[i + 1], px, py)) return true;
    return false;
}

// Device-space ellipse at interpolated t under the test affine map.
struct DevEll { double cx, cy, ux, uy, vx, vy; };
inline DevEll devEllAt(const K & k, const TestMat & M) {
    const double ct = std::cos(k.ang), st = std::sin(k.ang);
    const NibVertex c = M.apply(k.x, k.y);
    const double ux = k.a * ct, uy = k.a * st;
    const double vx = -k.b * st, vy = k.b * ct;
    return {c.x, c.y,
            M.a * ux + M.b * uy, M.c * ux + M.d * uy,
            M.a * vx + M.b * vy, M.c * vx + M.d * vy};
}

// Distance from a device point to a general ellipse boundary z(phi)=C+U cos+V sin.
inline double distToDevEllipse(double qx, double qy, const DevEll & e) {
    auto point = [&](double phi) {
        const double cp = std::cos(phi), sp = std::sin(phi);
        return std::make_pair(e.cx + e.ux * cp + e.vx * sp,
                              e.cy + e.uy * cp + e.vy * sp);
    };
    double best = std::numeric_limits<double>::infinity();
    // Multi-start + Newton on h = (z-q).z' = 0.
    for (int seed = 0; seed < 16; ++seed) {
        double phi = TEST_TWO_PI * seed / 16.0;
        for (int it = 0; it < 20; ++it) {
            const double cp = std::cos(phi), sp = std::sin(phi);
            const double zx = e.cx + e.ux * cp + e.vx * sp;
            const double zy = e.cy + e.uy * cp + e.vy * sp;
            const double dx = -e.ux * sp + e.vx * cp;
            const double dy = -e.uy * sp + e.vy * cp;
            const double h = (zx - qx) * dx + (zy - qy) * dy;
            const double ddx = -e.ux * cp - e.vx * sp;
            const double ddy = -e.uy * cp - e.vy * sp;
            const double hp = dx * dx + dy * dy + (zx - qx) * ddx + (zy - qy) * ddy;
            if (std::abs(hp) < 1e-30) break;
            double step = h / hp;
            if (std::abs(step) > 1.0) step = step > 0 ? 1.0 : -1.0;
            phi -= step;
            if (std::abs(step) < 1e-14) break;
        }
        auto [px, py] = point(phi);
        best = std::min(best, std::hypot(px - qx, py - qy));
    }
    return best;
}

// Minimum distance from a device point to the whole family of ellipse
// boundaries over all segments/t (branch and bound with a motion lower bound).
inline double minFamilyBoundaryDist(const K * ks, std::size_t n, const TestMat & M,
                                   double qx, double qy) {
    double best = std::numeric_limits<double>::infinity();
    for (std::size_t i = 0; i < n; ++i) {
        const K & k0 = ks[i];
        const K & k1 = (i + 1 < n) ? ks[i + 1] : ks[i];
        const bool single = (n == 1);
        // Dense scan to seed the upper bound.
        const int NSCAN = single ? 1 : 96;
        for (int j = 0; j <= NSCAN; ++j) {
            const double t = single ? 0.0 : double(j) / NSCAN;
            const K k = single ? k0 : interp(k0, k1, t);
            best = std::min(best, distToDevEllipse(qx, qy, devEllAt(k, M)));
        }
        if (single) continue;
        // Recursive branch-and-bound refinement.
        const double Bdev = [&]() {
            // conservative device motion rate per unit t
            const double dc = std::hypot(M.apply(k1.x, k1.y).x - M.apply(k0.x, k0.y).x,
                                         M.apply(k1.x, k1.y).y - M.apply(k0.x, k0.y).y);
            const double kl = M.a * M.a + M.c * M.c + M.b * M.b + M.d * M.d;
            const double K = std::sqrt(kl);
            const double dth = k1.ang - k0.ang;
            const double am = std::max(k0.a, k1.a), bm = std::max(k0.b, k1.b);
            const double da = std::abs(k1.a - k0.a), db = std::abs(k1.b - k0.b);
            return dc + K * (da + am * std::abs(dth) + db + bm * std::abs(dth));
        }();
        std::function<void(double, double, int)> rec = [&](double t0, double t1, int depth) {
            const double tm = 0.5 * (t0 + t1);
            const K km = interp(k0, k1, tm);
            const double dmid = distToDevEllipse(qx, qy, devEllAt(km, M));
            best = std::min(best, dmid);
            const double h = 0.5 * (t1 - t0);
            const double lb = dmid - h * Bdev;
            if (lb >= best - 1e-10 || depth >= 22) return;
            rec(t0, tm, depth + 1);
            rec(tm, t1, depth + 1);
        };
        rec(0.0, 1.0, 0);
    }
    return best;
}

} // namespace refgeo

// ---------------------------------------------------------------------------
// Mesh inspection helpers.
// ---------------------------------------------------------------------------
inline bool pointInTriangle(double px, double py, const NibVertex & A,
                           const NibVertex & B, const NibVertex & C, bool strict) {
    auto orient = [](double x1, double y1, double x2, double y2, double x3, double y3) {
        return (x1 - x3) * (y2 - y3) - (x2 - x3) * (y1 - y3);
    };
    const double d1 = orient(px, py, A.x, A.y, B.x, B.y);
    const double d2 = orient(px, py, B.x, B.y, C.x, C.y);
    const double d3 = orient(px, py, C.x, C.y, A.x, A.y);
    if (strict) {
        const double sc = 1e-9 * std::max(1.0,
            std::max(std::abs(A.x) + std::abs(A.y), std::max(
                std::abs(B.x) + std::abs(B.y), std::abs(C.x) + std::abs(C.y))));
        const bool pos = (d1 > sc && d2 > sc && d3 > sc);
        const bool neg = (d1 < -sc && d2 < -sc && d3 < -sc);
        return pos || neg;
    }
    const bool hasNeg = (d1 < 0) || (d2 < 0) || (d3 < 0);
    const bool hasPos = (d1 > 0) || (d2 > 0) || (d3 > 0);
    return !(hasNeg && hasPos);
}

inline int meshClassify(const NibMesh & m, double x, double y, bool strict = false) {
    int cnt = 0;
    for (std::size_t i = 0; i + 2 < m.triangles.size(); i += 3) {
        if (pointInTriangle(x, y, m.vertices[m.triangles[i]],
                            m.vertices[m.triangles[i + 1]],
                            m.vertices[m.triangles[i + 2]], strict))
            ++cnt;
    }
    return cnt;
}

inline double meshTriangleArea(const NibMesh & m) {
    double a = 0.0;
    for (std::size_t i = 0; i + 2 < m.triangles.size(); i += 3) {
        const NibVertex & A = m.vertices[m.triangles[i]];
        const NibVertex & B = m.vertices[m.triangles[i + 1]];
        const NibVertex & C = m.vertices[m.triangles[i + 2]];
        a += 0.5 * std::abs((B.x - A.x) * (C.y - A.y) - (C.x - A.x) * (B.y - A.y));
    }
    return a;
}

inline double loopAreaSum(const NibMesh & m) {
    double a = 0.0;
    for (const NibBoundaryLoop & l : m.boundaries) a += l.signed_area;
    return a;
}

// A grid point is considered outside the epsilon boundary band when the
// independent reference classification is unchanged under +/-band device
// perturbations on both axes (a smooth boundary cannot flip that close).
inline bool refStableAwayFromBand(const refgeo::K * ks, std::size_t n,
                                 const TestMat & M, double qx, double qy, double band) {
    const NibVertex p0 = M.inv(qx, qy);
    const bool c0 = refgeo::unionContains(ks, n, p0.x, p0.y);
    const double qs[4][2] = {{qx + band, qy}, {qx - band, qy},
                             {qx, qy + band}, {qx, qy - band}};
    for (const auto & q : qs) {
        const NibVertex p = M.inv(q[0], q[1]);
        if (refgeo::unionContains(ks, n, p.x, p.y) != c0) return false;
    }
    return true;
}

// Grid accuracy check shared by the sweep/union cases. Verifies that sample
// points outside the epsilon boundary band classify identically to the
// independent reference, and reports statistics via the returned counters.
struct GridReport { int total = 0, safe = 0, agree = 0, disagree = 0, multi = 0; };

inline GridReport checkGridAgainstReference(const NibMesh & m, const refgeo::K * ks,
                                           std::size_t n, const TestMat & M, double eps,
                                           double step = 1.0, double bandFactor = 2.0) {
    GridReport r;
    double minx = 1e100, miny = 1e100, maxx = -1e100, maxy = -1e100;
    for (const NibVertex & v : m.vertices) {
        minx = std::min(minx, v.x); maxx = std::max(maxx, v.x);
        miny = std::min(miny, v.y); maxy = std::max(maxy, v.y);
    }
    minx -= step; miny -= step; maxx += step; maxy += step;
    const double band = bandFactor * eps;
    for (double y = miny + 0.37 * step; y < maxy; y += step) {
        for (double x = minx + 0.61 * step; x < maxx; x += step) {
            ++r.total;
            const int mc = meshClassify(m, x, y, false);
            if (mc > 1) ++r.multi;
            const NibVertex p = M.inv(x, y);
            const bool refIn = refgeo::unionContains(ks, n, p.x, p.y);
            if (refStableAwayFromBand(ks, n, M, x, y, band)) {
                ++r.safe;
                const bool meshIn = mc > 0;
                if (meshIn == refIn) ++r.agree; else ++r.disagree;
            }
        }
    }
    return r;
}

inline bool expectInvalidThrow(const std::function<void()> & fn) {
    try { fn(); } catch (const std::invalid_argument &) { return true; }
    catch (...) { return false; }
    return false;
}

// ---------------------------------------------------------------------------
// Canvas test samplers.
// ---------------------------------------------------------------------------
struct CoordPatternSampler {
    using rgba = microgl::rgba_t<8, 8, 8, 0>;
    mutable int calls = 0;
    void sample(int u, int v, unsigned bits, color_t & out) const {
        ++calls;
        const double one = double(1 << bits);
        double un = double(u) / one, vn = double(v) / one;
        auto enc = [](double z) -> unsigned char {
            z = std::max(0.0, std::min(1.0, z));
            return static_cast<unsigned char>(std::lround(z * 255.0));
        };
        out.r = enc(un);
        out.g = enc(vn);
        out.b = static_cast<unsigned char>((((u >> 7) ^ (v >> 7)) & 1) ? 255 : 0);
        out.a = 255;
    }
};

struct AlphaSampler {
    using rgba = microgl::rgba_t<8, 8, 8, 8>;
    unsigned char alpha = 128;
    void sample(int, int, unsigned, color_t & out) const {
        out = color_t{220, 30, 40, alpha};
    }
};

using TestCanvas = canvas<bitmap<coder::RGB888_PACKED_32>, CANVAS_OPT_64_BIT_FREE>;

inline std::array<int, 3> readRGB(const TestCanvas & c, int x, int y) {
    color_t v;
    c.coder().decode(c.pixels()[static_cast<std::size_t>(y) * c.width() + x], v);
    return {v.r, v.g, v.b};
}

// Independent golden 8x8 renderer matching the specified algorithm and the
// repo integer compositing pipeline. Writes straight RGB into ref buffer.
struct GoldenCanvas {
    int W, H;
    std::vector<int> rr, gg, bb;
    GoldenCanvas(int w, int h, color_t bg) : W(w), H(h), rr(w*h, bg.r), gg(w*h, bg.g), bb(w*h, bg.b) {}

    template<typename Sampler, typename BlendTag>
    void render(const Sampler & sampler, const refgeo::K * ks, std::size_t n,
                const TestMat & M, double eps, unsigned opacity,
                double L, double T, double R, double B,
                int clipL, int clipT, int clipR, int clipB, BlendTag) {
        (void)eps;
        const unsigned uvBits = 15;
        const int x0 = std::max(0, clipL), x1 = std::min(W, clipR);
        const int y0 = std::max(0, clipT), y1 = std::min(H, clipB);
        const double rw = R - L, rh = B - T;
        for (int py = y0; py < y1; ++py) {
            for (int px = x0; px < x1; ++px) {
                std::uint64_t sR = 0, sG = 0, sB = 0, sA = 0;
                int covered = 0;
                for (int sy = 0; sy < 8; ++sy) {
                    const double qy = py + (sy + 0.5) / 8.0;
                    for (int sx = 0; sx < 8; ++sx) {
                        const double qx = px + (sx + 0.5) / 8.0;
                        const NibVertex p = M.inv(qx, qy);
                        if (!refgeo::unionContains(ks, n, p.x, p.y)) continue;
                        ++covered;
                        const double u = (p.x - L) / rw, v = (p.y - T) / rh;
                        const int uf = static_cast<int>(u * double(1u << uvBits));
                        const int vf = static_cast<int>(v * double(1u << uvBits));
                        color_t col;
                        sampler.sample(uf, vf, uvBits, col);
                        sR += std::uint64_t(col.r) * col.a;
                        sG += std::uint64_t(col.g) * col.a;
                        sB += std::uint64_t(col.b) * col.a;
                        sA += std::uint64_t(col.a);
                    }
                }
                if (covered == 0 || sA == 0) continue;
                const int A = std::min(255, static_cast<int>((sA + 32) / 64));
                if (A == 0) continue;
                const int sr = static_cast<int>((sR + sA / 2) / sA);
                const int sg = static_cast<int>((sG + sA / 2) / sA);
                const int sb = static_cast<int>((sB + sA / 2) / sA);
                int br = rr[py * W + px], bg = gg[py * W + px], bbl = bb[py * W + px];
                int blR = sr, blG = sg, blB = sb;
                if constexpr (std::is_same<BlendTag, blendmode::Multiply<>>::value) {
                    blR = (br * sr) >> 8;
                    blG = (bg * sg) >> 8;
                    blB = (bbl * sb) >> 8;
                }
                int a2 = A;
                if (opacity < 255)
                    a2 = (int((long long)A * opacity * 257 + 257) >> 16);
                const int comp = 255 - a2;
                const int outR = (a2 * blR + comp * br) >> 8;
                const int outG = (a2 * blG + comp * bg) >> 8;
                const int outB = (a2 * blB + comp * bbl) >> 8;
                rr[py * W + px] = std::max(0, std::min(255, outR));
                gg[py * W + px] = std::max(0, std::min(255, outG));
                bb[py * W + px] = std::max(0, std::min(255, outB));
            }
        }
    }

    int maxChannelDiff(const TestCanvas & c) const {
        int worst = 0;
        for (int y = 0; y < H; ++y) for (int x = 0; x < W; ++x) {
            auto rgb = readRGB(c, x, y);
            worst = std::max(worst, std::abs(rgb[0] - rr[y * W + x]));
            worst = std::max(worst, std::abs(rgb[1] - gg[y * W + x]));
            worst = std::max(worst, std::abs(rgb[2] - bb[y * W + x]));
        }
        return worst;
    }
};

struct NormalTag {};

// ---------------------------------------------------------------------------
// Case helpers
// ---------------------------------------------------------------------------
int countDark(const TestCanvas & c, int threshold = 128) {
    int n = 0;
    for (int y = 0; y < c.height(); ++y)
        for (int x = 0; x < c.width(); ++x)
            if (readRGB(c, x, y)[0] < threshold) ++n;
    return n;
}

} // namespace

// ===========================================================================
// GROUP sweep — tessellation accuracy
// ===========================================================================

static int case_sweep_single_ellipse() {
    const TestMat M = TestMat::identity();
    const refgeo::K k{48.0, 36.0, 20.0, 9.0, 0.6};
    const NibKnot nk{k.x, k.y, k.a, k.b, k.ang};
    const double eps = 1.0 / 32.0;

    NibMesh m = tessellate_nib_stroke(&nk, 1, M.mg(), eps);
    TASK_CHECK(!m.empty());
    TASK_CHECK(m.boundaries.size() == 1);
    TASK_CHECK(m.boundaries[0].hole == false);
    TASK_CHECK(m.boundaries[0].indices.size() >= 24);
    TASK_CHECK(m.triangles.size() % 3 == 0);
    for (std::uint32_t id : m.triangles) TASK_CHECK(id < m.vertices.size());
    for (const auto & l : m.boundaries)
        for (std::uint32_t id : l.indices) TASK_CHECK(id < m.vertices.size());

    const double areaLoop = loopAreaSum(m);
    const double areaTri = meshTriangleArea(m);
    const double exact = TEST_PI * k.a * k.b;
    TASK_CHECK(std::abs(areaLoop - exact) / exact < 0.02);
    TASK_CHECK(std::abs(areaTri - areaLoop) / std::max(1.0, areaLoop) < 0.03);
    TASK_CHECK(m.boundaries[0].signed_area > 0.0);

    GridReport g = checkGridAgainstReference(m, &k, 1, M, eps, 1.0, 2.0);
    TASK_CHECK(g.safe > 200);
    TASK_CHECK(g.disagree == 0);
    TASK_CHECK(g.multi == 0);

    // Boundary vertices lie in the epsilon neighbourhood of the true family.
    double worstFam = 0.0;
    for (const auto & l : m.boundaries)
        for (std::uint32_t id : l.indices) {
            const NibVertex & p = m.vertices[id];
            worstFam = std::max(worstFam, refgeo::minFamilyBoundaryDist(&k, 1, M, p.x, p.y));
        }
    TASK_CHECK(worstFam <= eps);

    // Finer epsilon drives more subdivision.
    NibMesh mf = tessellate_nib_stroke(&nk, 1, M.mg(), 1.0 / 256.0);
    TASK_CHECK(mf.vertices.size() > m.vertices.size());
    TASK_CHECK(mf.triangles.size() > m.triangles.size());
    return 0;
}

static int case_sweep_rotating_thin() {
    const TestMat M = TestMat::identity();
    refgeo::K ks[2] = {{40, 40, 22, 3, 0.0}, {40, 40, 22, 3, TEST_TWO_PI}};
    NibKnot nk[2] = {{40, 40, 22, 3, 0.0}, {40, 40, 22, 3, NIB_PI * 2.0}};
    const double eps = 1.0 / 16.0;

    NibMesh m = tessellate_nib_stroke(nk, 2, M.mg(), eps);
    TASK_CHECK(!m.empty());
    TASK_CHECK(m.boundaries.size() == 1);
    TASK_CHECK(m.boundaries[0].hole == false);

    // A full rotation of a 22x3 thin nib sweeps the disk of radius 22.
    const double areaLoop = loopAreaSum(m);
    TASK_CHECK(std::abs(areaLoop - TEST_PI * 22.0 * 22.0) / (TEST_PI * 484.0) < 0.03);
    TASK_CHECK(std::abs(meshTriangleArea(m) - areaLoop) / areaLoop < 0.03);

    GridReport g = checkGridAgainstReference(m, ks, 2, M, eps, 1.0, 2.0);
    TASK_CHECK(g.safe > 500);
    TASK_CHECK(g.disagree == 0);
    TASK_CHECK(g.multi == 0);

    // Every outer loop vertex stays within epsilon of the true disk boundary
    // (the analytic reference family confirms the curves).
    double worstRadial = 0.0;
    for (std::uint32_t id : m.boundaries[0].indices) {
        const NibVertex & p = m.vertices[id];
        worstRadial = std::max(worstRadial, std::abs(std::hypot(p.x - 40, p.y - 40) - 22.0));
    }
    TASK_CHECK(worstRadial <= eps + 1e-9);
    return 0;
}

static int case_sweep_multi_turn_vary_axes() {
    const TestMat M = TestMat::identity();
    refgeo::K ks[2] = {{30, 42, 14, 6, 0.0}, {98, 32, 10, 9, 4.0 * TEST_PI}};
    NibKnot nk[2] = {{30, 42, 14, 6, 0.0}, {98, 32, 10, 9, 4.0 * NIB_PI}};
    const double eps = 1.0 / 8.0; // heavy multi-turn: coarser tolerance keeps the case fast

    NibMesh m = tessellate_nib_stroke(nk, 2, M.mg(), eps);
    TASK_CHECK(!m.empty());
    TASK_CHECK(m.boundaries.size() >= 1);
    TASK_CHECK(meshTriangleArea(m) > 100.0);

    GridReport g = checkGridAgainstReference(m, ks, 2, M, eps, 1.5, 2.5);
    TASK_CHECK(g.safe > 300);
    TASK_CHECK(g.disagree == 0);
    TASK_CHECK(g.multi == 0);

    // Angle really spanned four turns: subdivision count must respond to the
    // large angular change (many stamps).
    TASK_CHECK(m.stamp_polygons > 50);
    return 0;
}

static int case_sweep_vary_axes() {
    const TestMat M = TestMat::identity();
    refgeo::K ks[2] = {{26, 40, 5, 26, 0.2}, {90, 36, 26, 5, TEST_PI / 2.0}};
    NibKnot nk[2] = {{26, 40, 5, 26, 0.2}, {90, 36, 26, 5, NIB_PI / 2.0}};
    const double eps = 1.0 / 16.0;

    NibMesh m = tessellate_nib_stroke(nk, 2, M.mg(), eps);
    TASK_CHECK(!m.empty());
    TASK_CHECK(m.boundaries.size() >= 1);
    GridReport g = checkGridAgainstReference(m, ks, 2, M, eps, 1.0, 2.0);
    TASK_CHECK(g.safe > 300);
    TASK_CHECK(g.disagree == 0);
    TASK_CHECK(g.multi == 0);
    TASK_CHECK(std::abs(meshTriangleArea(m) - loopAreaSum(m)) / loopAreaSum(m) < 0.05);
    return 0;
}

static int case_sweep_shear() {
    // Device-space shear qx = x + 0.55*y, qy = y. Accuracy is judged in the
    // transformed device space against the inverse-mapped reference.
    const TestMat M = TestMat::shearX(0.55);
    refgeo::K ks[2] = {{52, 34, 15, 6, 0.4}, {74, 44, 12, 8, 2.1}};
    NibKnot nk[2] = {{52, 34, 15, 6, 0.4}, {74, 44, 12, 8, 2.1}};
    const double eps = 1.0 / 16.0;

    NibMesh m = tessellate_nib_stroke(nk, 2, M.mg(), eps);
    TASK_CHECK(!m.empty());
    // All device coordinates must respect the stated bound.
    for (const NibVertex & v : m.vertices)
        TASK_CHECK(std::abs(v.x) <= 4096.0 && std::abs(v.y) <= 4096.0);

    GridReport g = checkGridAgainstReference(m, ks, 2, M, eps, 1.0, 2.0);
    TASK_CHECK(g.safe > 250);
    TASK_CHECK(g.disagree == 0);
    TASK_CHECK(g.multi == 0);
    return 0;
}

static int case_sweep_mirror() {
    // Mirror about x=60: qx = 120 - x. Compare against the unmirrored mesh:
    // areas and classification must be preserved by the orientation-reversing
    // map, and the returned loops keep the outer-CCW/hole-CW convention.
    const TestMat Mir = TestMat::mirrorX(120.0);
    const TestMat Id = TestMat::identity();
    refgeo::K ks[2] = {{40, 36, 16, 7, 0.8}, {74, 40, 12, 9, -0.6}};
    NibKnot nk[2] = {{40, 36, 16, 7, 0.8}, {74, 40, 12, 9, -0.6}};
    const double eps = 1.0 / 16.0;

    NibMesh mm = tessellate_nib_stroke(nk, 2, Mir.mg(), eps);
    NibMesh mi = tessellate_nib_stroke(nk, 2, Id.mg(), eps);
    TASK_CHECK(!mm.empty() && !mi.empty());
    TASK_CHECK(std::abs(loopAreaSum(mm) - loopAreaSum(mi)) / loopAreaSum(mi) < 0.02);
    TASK_CHECK(mm.boundaries.size() == mi.boundaries.size());
    for (const auto & l : mm.boundaries)
        TASK_CHECK((l.hole ? l.signed_area < 0 : l.signed_area > 0));

    GridReport g = checkGridAgainstReference(mm, ks, 2, Mir, eps, 1.0, 2.0);
    TASK_CHECK(g.safe > 250);
    TASK_CHECK(g.disagree == 0);
    TASK_CHECK(g.multi == 0);
    return 0;
}

static int case_sweep_epsilon_drives_subdivision() {
    const TestMat M = TestMat::identity();
    const refgeo::K k{40.0, 40.0, 8.0, 5.0, 0.9};
    const NibKnot nk{k.x, k.y, k.a, k.b, k.ang};

    NibMesh coarse = tessellate_nib_stroke(&nk, 1, M.mg(), 1.0 / 64.0);
    NibMesh fine = tessellate_nib_stroke(&nk, 1, M.mg(), 1.0 / 256.0);
    TASK_CHECK(fine.vertices.size() > coarse.vertices.size());
    TASK_CHECK(fine.triangles.size() > coarse.triangles.size());
    TASK_CHECK(fine.stamp_vertices >= coarse.stamp_vertices);

    // Finer tolerance yields a smaller max family distance on loop vertices.
    double cw = 0, fw = 0;
    for (const auto & l : coarse.boundaries)
        for (std::uint32_t id : l.indices) {
            const NibVertex & p = coarse.vertices[id];
            cw = std::max(cw, refgeo::minFamilyBoundaryDist(&k, 1, M, p.x, p.y));
        }
    for (const auto & l : fine.boundaries)
        for (std::uint32_t id : l.indices) {
            const NibVertex & p = fine.vertices[id];
            fw = std::max(fw, refgeo::minFamilyBoundaryDist(&k, 1, M, p.x, p.y));
        }
    TASK_CHECK(fw <= cw + 1e-12);
    TASK_CHECK(cw <= 1.0 / 64.0);
    TASK_CHECK(fw <= 1.0 / 256.0 + 1e-6);
    return 0;
}

// ===========================================================================
// GROUP union — union semantics, holes, splitting, validation
// ===========================================================================

static int case_union_self_intersect() {
    // Gerono lemniscate center path (crosses itself at the center) with a
    // fixed ellipse nib; the union must be one non-overlapping triangulation
    // whose classification matches the continuous sweep reference.
    const TestMat M = TestMat::identity();
    const double cx = 60, cy = 34, A = 42;
    std::vector<refgeo::K> ks;
    std::vector<NibKnot> nk;
    for (int i = 0; i <= 12; ++i) {
        const double t = TEST_TWO_PI * i / 12.0;
        const double den = 1.0 + std::sin(t) * std::sin(t);
        const double x = cx + A * std::cos(t) / den;
        const double y = cy + A * std::sin(t) * std::cos(t) / den;
        ks.push_back({x, y, 7.0, 4.0, 0.0});
        nk.push_back({x, y, 7.0, 4.0, 0.0});
    }
    const double eps = 1.0 / 16.0;
    NibMesh m = tessellate_nib_stroke(nk.data(), nk.size(), M.mg(), eps);
    TASK_CHECK(!m.empty());
    TASK_CHECK(m.boundaries.size() >= 1);
    TASK_CHECK(std::abs(meshTriangleArea(m) - loopAreaSum(m)) / loopAreaSum(m) < 0.05);

    GridReport g = checkGridAgainstReference(m, ks.data(), ks.size(), M, eps, 1.25, 2.0);
    TASK_CHECK(g.safe > 400);
    TASK_CHECK(g.disagree == 0);
    TASK_CHECK(g.multi == 0);
    return 0;
}

static int case_union_ring_hole() {
    // Decagonal closed center loop with a tangent-oriented nib produces an
    // annular ink region with a genuine hole.
    const TestMat M = TestMat::identity();
    const double cx = 48, cy = 36, R = 30;
    std::vector<refgeo::K> ks;
    std::vector<NibKnot> nk;
    for (int i = 0; i <= 10; ++i) {
        const double ph = TEST_TWO_PI * i / 10.0;
        const double x = cx + R * std::cos(ph);
        const double y = cy + R * std::sin(ph);
        const double ang = ph + TEST_PI / 2.0; // a-axis tangent, b-axis radial
        ks.push_back({x, y, 9.0, 5.0, ang});
        nk.push_back({x, y, 9.0, 5.0, ang});
    }
    const double eps = 1.0 / 16.0;
    NibMesh m = tessellate_nib_stroke(nk.data(), nk.size(), M.mg(), eps);
    TASK_CHECK(!m.empty());

    std::size_t holes = 0;
    double holeArea = 0.0;
    for (const auto & l : m.boundaries) {
        if (l.hole) { ++holes; holeArea += -l.signed_area; }
        TASK_CHECK((l.hole ? l.signed_area < 0 : l.signed_area > 0));
    }
    TASK_CHECK(holes >= 1);
    TASK_CHECK(holeArea > 400.0);

    // The ring center is empty in both the mesh and the analytic reference.
    TASK_CHECK(meshClassify(m, cx, cy) == 0);
    const NibVertex cp = M.inv(cx, cy);
    TASK_CHECK(!refgeo::unionContains(ks.data(), ks.size(), cp.x, cp.y));

    GridReport g = checkGridAgainstReference(m, ks.data(), ks.size(), M, eps, 1.0, 2.0);
    TASK_CHECK(g.safe > 500);
    TASK_CHECK(g.disagree == 0);
    TASK_CHECK(g.multi == 0);
    TASK_CHECK(std::abs(meshTriangleArea(m) - loopAreaSum(m)) / loopAreaSum(m) < 0.05);
    return 0;
}

static int case_union_split_invariance() {
    const TestMat M = TestMat::identity();
    const refgeo::K k0{20, 30, 14, 6, 0.0};
    const refgeo::K k1{84, 46, 10, 9, 2.4};
    const double eps = 1.0 / 16.0;

    const NibKnot wholeK[2] = {
        {k0.x, k0.y, k0.a, k0.b, k0.ang},
        {k1.x, k1.y, k1.a, k1.b, k1.ang}};
    NibMesh whole = tessellate_nib_stroke(wholeK, 2, M.mg(), eps);

    // Split the segment at t=0.5 with the exact linearly interpolated knot.
    const refgeo::K km = refgeo::interp(k0, k1, 0.5);
    const NibKnot split[3] = {
        {k0.x, k0.y, k0.a, k0.b, k0.ang},
        {km.x, km.y, km.a, km.b, km.ang},
        {k1.x, k1.y, k1.a, k1.b, k1.ang}};
    refgeo::K rks[3] = {k0, km, k1};
    NibMesh splitm = tessellate_nib_stroke(split, 3, M.mg(), eps);

    TASK_CHECK(!whole.empty() && !splitm.empty());
    TASK_CHECK(whole.boundaries.size() == splitm.boundaries.size());
    const double aw = loopAreaSum(whole), as = loopAreaSum(splitm);
    TASK_CHECK(std::abs(aw - as) / aw < 0.02);

    // Classification must agree on safe grid points between the two meshes
    // and against the reference chain (which is the same continuous family).
    double minx = 1e100, miny = 1e100, maxx = -1e100, maxy = -1e100;
    for (const NibVertex & v : whole.vertices) {
        minx = std::min(minx, v.x); maxx = std::max(maxx, v.x);
        miny = std::min(miny, v.y); maxy = std::max(maxy, v.y);
    }
    int safe = 0, mismatch = 0;
    const double band = 2.0 * eps;
    for (double y = miny + 0.5; y < maxy; y += 1.0) {
        for (double x = minx + 0.5; x < maxx; x += 1.0) {
            if (!refStableAwayFromBand(rks, 3, M, x, y, band)) continue;
            ++safe;
            const bool a = meshClassify(whole, x, y) > 0;
            const bool b = meshClassify(splitm, x, y) > 0;
            const NibVertex p = M.inv(x, y);
            const bool r = refgeo::unionContains(rks, 3, p.x, p.y);
            if (a != b || a != r) ++mismatch;
        }
    }
    TASK_CHECK(safe > 200);
    TASK_CHECK(mismatch == 0);
    return 0;
}

static int case_union_single_and_empty() {
    const TestMat M = TestMat::identity();
    const NibKnot k{50, 40, 12, 8, 0.3};

    NibMesh one = tessellate_nib_stroke(&k, 1, M.mg(), 1.0 / 32.0);
    TASK_CHECK(!one.empty());
    TASK_CHECK(one.boundaries.size() == 1);
    TASK_CHECK(one.boundaries[0].hole == false);

    NibMesh empty0 = tessellate_nib_stroke(nullptr, 0, M.mg(), 1.0 / 32.0);
    TASK_CHECK(empty0.empty());
    TASK_CHECK(empty0.boundaries.empty());
    TASK_CHECK(empty0.triangles.empty());

    NibKnot dummy{};
    NibMesh empty1 = tessellate_nib_stroke(&dummy, 0, M.mg(), 1.0 / 32.0);
    TASK_CHECK(empty1.empty());
    return 0;
}

static int case_union_invalid_inputs() {
    const TestMat M = TestMat::identity();
    const NibKnot good{10, 10, 1.0, 1.0, 0.0};

    // Null array with positive count.
    TASK_CHECK(expectInvalidThrow([&] { tessellate_nib_stroke(nullptr, 1, M.mg(), 1.0 / 16); }));

    // Non-finite quantities.
    {
        NibKnot k = good; k.x = std::nan("");
        TASK_CHECK(expectInvalidThrow([&] { tessellate_nib_stroke(&k, 1, M.mg(), 1.0 / 16); }));
    }
    {
        NibKnot k = good; k.angle = std::numeric_limits<double>::infinity();
        TASK_CHECK(expectInvalidThrow([&] { tessellate_nib_stroke(&k, 1, M.mg(), 1.0 / 16); }));
    }

    // Axis range.
    {
        NibKnot k = good; k.a = 0.1;
        TASK_CHECK(expectInvalidThrow([&] { tessellate_nib_stroke(&k, 1, M.mg(), 1.0 / 16); }));
    }
    {
        NibKnot k = good; k.b = 129.0;
        TASK_CHECK(expectInvalidThrow([&] { tessellate_nib_stroke(&k, 1, M.mg(), 1.0 / 16); }));
    }
    // Boundary values must be accepted.
    {
        NibKnot k0{10, 10, 0.25, 128.0, 0.0};
        NibMesh m = tessellate_nib_stroke(&k0, 1, M.mg(), 1.0 / 1024.0);
        TASK_CHECK(!m.empty());
        NibMesh m2 = tessellate_nib_stroke(&k0, 1, M.mg(), 1.0 / 8.0);
        TASK_CHECK(!m2.empty());
    }

    // Angle change > 8*pi (9*pi) rejected; exactly 8*pi accepted.
    {
        NibKnot ks[2] = {{10, 10, 1, 1, 0.0}, {10, 10, 1, 1, 9.0 * TEST_PI}};
        TASK_CHECK(expectInvalidThrow([&] { tessellate_nib_stroke(ks, 2, M.mg(), 1.0 / 16); }));
        NibKnot ok[2] = {{10, 10, 1, 1, 0.0}, {10, 10, 1, 1, 8.0 * NIB_PI}};
        NibMesh m = tessellate_nib_stroke(ok, 2, M.mg(), 1.0 / 16);
        TASK_CHECK(!m.empty());
    }

    // Too many knots.
    {
        std::vector<NibKnot> ks(33, good);
        TASK_CHECK(expectInvalidThrow([&] { tessellate_nib_stroke(ks.data(), ks.size(), M.mg(), 1.0 / 16); }));
        std::vector<NibKnot> ks32(32, good);
        NibMesh m = tessellate_nib_stroke(ks32.data(), ks32.size(), M.mg(), 1.0 / 16);
        TASK_CHECK(!m.empty());
    }

    // Epsilon range.
    TASK_CHECK(expectInvalidThrow([&] { tessellate_nib_stroke(&good, 1, M.mg(), 0.0); }));
    TASK_CHECK(expectInvalidThrow([&] { tessellate_nib_stroke(&good, 1, M.mg(), -1.0); }));
    TASK_CHECK(expectInvalidThrow([&] { tessellate_nib_stroke(&good, 1, M.mg(), std::nan("")); }));
    TASK_CHECK(expectInvalidThrow([&] { tessellate_nib_stroke(&good, 1, M.mg(), 0.25); }));
    TASK_CHECK(expectInvalidThrow([&] { tessellate_nib_stroke(&good, 1, M.mg(), 1.0 / 2048.0); }));

    // Non-invertible transforms.
    {
        matrix_3x3<double> zero;
        for (int i = 0; i < 9; ++i) zero[i] = 0.0;
        TASK_CHECK(expectInvalidThrow([&] { tessellate_nib_stroke(&good, 1, zero, 1.0 / 16); }));
        TestMat sing; sing.a = 1; sing.d = 0;
        TASK_CHECK(expectInvalidThrow([&] { tessellate_nib_stroke(&good, 1, sing.mg(), 1.0 / 16); }));
    }

    // Transformed coordinates beyond +/-4096.
    {
        TestMat big = TestMat::scale(100.0, 100.0);
        NibKnot k{0, 0, 128, 128, 0};
        TASK_CHECK(expectInvalidThrow([&] { tessellate_nib_stroke(&k, 1, big.mg(), 1.0 / 16); }));
        TestMat far = TestMat::identity(); far.tx = 5000.0;
        TASK_CHECK(expectInvalidThrow([&] { tessellate_nib_stroke(&good, 1, far.mg(), 1.0 / 16); }));
    }
    return 0;
}

// ===========================================================================
// GROUP canvas — drawNibStroke rendering
// ===========================================================================

static int case_canvas_flat_normal() {
    const int W = 72, H = 56;
    TestCanvas c(W, H);
    c.clear({255, 255, 255, 255});

    const TestMat M = TestMat::identity();
    const refgeo::K rks[2] = {{30, 26, 15, 6, 0.35}, {48, 34, 12, 8, 1.15}};
    const NibKnot nk[2] = {{30, 26, 15, 6, 0.35}, {48, 34, 12, 8, 1.15}};
    const double eps = 1.0 / 64.0;
    sampling::flat_color<> black({0, 0, 0, 255});

    c.drawNibStroke(black, nk, 2, M.mg(), eps, 255, 0, 0, W, H);

    GoldenCanvas gold(W, H, color_t{255, 255, 255, 255});
    gold.render(black, rks, 2, M, eps, 255, 0, 0, W, H, 0, 0, W, H, NormalTag{});
    const int worst = gold.maxChannelDiff(c);
    TASK_CHECK(worst <= 2);

    // Deterministic content checks.
    TASK_CHECK(readRGB(c, 2, 2)[0] == 255);
    TASK_CHECK(readRGB(c, W - 2, H - 2)[0] == 255);
    TASK_CHECK(countDark(c) > 100);
    // A deep interior pixel must be fully inked.
    TASK_CHECK(readRGB(c, 36, 30)[0] <= 2);
    return 0;
}

static int case_canvas_transparent_self_intersect() {
    const int W = 80, H = 60;
    // A self-overlapping looping chain (forward then back across the middle).
    std::vector<refgeo::K> rks;
    std::vector<NibKnot> nk;
    const double pts[][2] = {{14, 30}, {30, 30}, {46, 30}, {62, 30}, {66, 30},
                             {46, 30}, {30, 30}, {14, 30}};
    for (int i = 0; i < 8; ++i) {
        rks.push_back({pts[i][0], pts[i][1], 9.0, 5.0, 0.0});
        nk.push_back({pts[i][0], pts[i][1], 9.0, 5.0, 0.0});
    }
    const TestMat M = TestMat::identity();
    const double eps = 1.0 / 64.0;
    sampling::flat_color<> black({0, 0, 0, 255});
    const unsigned char OP = 128;

    TestCanvas c(W, H);
    c.clear({255, 255, 255, 255});
    c.drawNibStroke(black, nk.data(), nk.size(), M.mg(), eps, OP, 0, 0, W, H);

    GoldenCanvas gold(W, H, color_t{255, 255, 255, 255});
    gold.render(black, rks.data(), rks.size(), M, eps, OP, 0, 0, W, H, 0, 0, W, H, NormalTag{});
    TASK_CHECK(gold.maxChannelDiff(c) <= 2);

    // Fully covered interior pixels carry the single-union opacity result
    // (~126 for black at opacity 128 over white), never double darkness from
    // the self intersection.
    const int interior = readRGB(c, 30, 30)[0];
    TASK_CHECK(interior >= 120 && interior <= 132);

    // Drawing the same stroke a second time composites again (stacking).
    c.drawNibStroke(black, nk.data(), nk.size(), M.mg(), eps, OP, 0, 0, W, H);
    GoldenCanvas gold2(W, H, color_t{255, 255, 255, 255});
    gold2.render(black, rks.data(), rks.size(), M, eps, OP, 0, 0, W, H, 0, 0, W, H, NormalTag{});
    gold2.render(black, rks.data(), rks.size(), M, eps, OP, 0, 0, W, H, 0, 0, W, H, NormalTag{});
    TASK_CHECK(gold2.maxChannelDiff(c) <= 2);
    const int twice = readRGB(c, 30, 30)[0];
    TASK_CHECK(twice < interior - 40); // clearly darker after two passes
    return 0;
}

static int case_canvas_coordinate_pattern() {
    const int W = 80, H = 60;
    const double L = 6, T = 4, R = 74, B = 56; // positive user sampling rect
    const TestMat M = TestMat::identity();
    // One large ellipse covering a broad central area so many pixels are fully
    // covered and the uv mapping can be spot-checked.
    const refgeo::K rk{40, 30, 30, 22, 0.0};
    const NibKnot nk{40, 30, 30, 22, 0.0};
    const double eps = 1.0 / 64.0;
    CoordPatternSampler pattern;

    TestCanvas c(W, H);
    c.clear({255, 255, 255, 255});
    c.drawNibStroke(pattern, &nk, 1, M.mg(), eps, 255, L, T, R, B);

    GoldenCanvas gold(W, H, color_t{255, 255, 255, 255});
    gold.render(pattern, &rk, 1, M, eps, 255, L, T, R, B, 0, 0, W, H, NormalTag{});
    TASK_CHECK(gold.maxChannelDiff(c) <= 2);
    TASK_CHECK(pattern.calls > 0);

    // Spot check the normalized mapping at a fully covered pixel center:
    // u = ((px+0.5)-L)/(R-L), v = ((py+0.5)-T)/(B-T), no y flip.
    const int px = 40, py = 30;
    const auto rgb = readRGB(c, px, py);
    const double eu = ((px + 0.5) - L) / (R - L);
    const double ev = ((py + 0.5) - T) / (B - T);
    const int er = static_cast<int>(std::lround(std::max(0.0, std::min(1.0, eu)) * 255.0));
    const int eg = static_cast<int>(std::lround(std::max(0.0, std::min(1.0, ev)) * 255.0));
    TASK_CHECK(std::abs(rgb[0] - er) <= 3);
    TASK_CHECK(std::abs(rgb[1] - eg) <= 3);
    return 0;
}

static int case_canvas_clip_rect() {
    const int W = 72, H = 56;
    const int CL = 12, CT = 8, CR = 52, CB = 44;
    const TestMat M = TestMat::identity();
    const refgeo::K rks[2] = {{36, 28, 20, 10, 0.2}, {44, 34, 16, 8, 1.0}};
    const NibKnot nk[2] = {{36, 28, 20, 10, 0.2}, {44, 34, 16, 8, 1.0}};
    const double eps = 1.0 / 64.0;
    sampling::flat_color<> black({0, 0, 0, 255});

    TestCanvas c(W, H);
    c.clear({255, 255, 255, 255});
    c.updateClipRect(CL, CT, CR, CB);
    c.drawNibStroke(black, nk, 2, M.mg(), eps, 255, 0, 0, W, H);

    GoldenCanvas gold(W, H, color_t{255, 255, 255, 255});
    gold.render(black, rks, 2, M, eps, 255, 0, 0, W, H, CL, CT, CR, CB, NormalTag{});
    TASK_CHECK(gold.maxChannelDiff(c) <= 2);

    // Pixels outside the device clip rect are untouched.
    TASK_CHECK(readRGB(c, 2, 2)[0] == 255);
    TASK_CHECK(readRGB(c, W - 3, H - 3)[0] == 255);
    TASK_CHECK(readRGB(c, CL - 1, 28)[0] == 255);
    TASK_CHECK(readRGB(c, CR, 28)[0] == 255);
    TASK_CHECK(readRGB(c, 32, CT - 1)[0] == 255);
    TASK_CHECK(readRGB(c, 32, CB)[0] == 255);
    // Inside the clip the stroke is present somewhere.
    TASK_CHECK(countDark(c) > 50);
    return 0;
}

static int case_canvas_multiply_and_alpha() {
    const int W = 72, H = 56;
    const TestMat M = TestMat::identity();
    const refgeo::K rk{36, 28, 22, 12, 0.4};
    const NibKnot nk{36, 28, 22, 12, 0.4};
    const double eps = 1.0 / 64.0;

    // Multiply blend over a colored opaque backdrop with a white source.
    TestCanvas c(W, H);
    c.clear({90, 140, 200, 255});
    sampling::flat_color<> white({255, 255, 255, 255});
    c.drawNibStroke<blendmode::Multiply<>, porterduff::FastSourceOverOnOpaque>(
        white, &nk, 1, M.mg(), eps, 255, 0, 0, W, H);

    GoldenCanvas gold(W, H, color_t{90, 140, 200, 255});
    gold.render(white, &rk, 1, M, eps, 255, 0, 0, W, H, 0, 0, W, H,
                blendmode::Multiply<>{});
    TASK_CHECK(gold.maxChannelDiff(c) <= 2);

    // A fully covered pixel with white source under Multiply is the fast
    // integer product; the repo's two >>8 quantization stages land within 2
    // levels of the backdrop (the task's per-channel tolerance).
    const auto rgb = readRGB(c, 36, 28);
    TASK_CHECK(std::abs(rgb[0] - 90) <= 2);
    TASK_CHECK(std::abs(rgb[1] - 140) <= 2);
    TASK_CHECK(std::abs(rgb[2] - 200) <= 2);

    // Transparent source alpha is premultiplied then averaged (AlphaSampler
    // returns alpha=128); compare against the golden pipeline.
    TestCanvas c2(W, H);
    c2.clear({255, 255, 255, 255});
    AlphaSampler as; as.alpha = 128;
    c2.drawNibStroke(as, &nk, 1, M.mg(), eps, 255, 0, 0, W, H);
    GoldenCanvas gold2(W, H, color_t{255, 255, 255, 255});
    gold2.render(as, &rk, 1, M, eps, 255, 0, 0, W, H, 0, 0, W, H, NormalTag{});
    TASK_CHECK(gold2.maxChannelDiff(c2) <= 2);
    return 0;
}

static int case_canvas_empty_noop() {
    const int W = 32, H = 24;
    TestCanvas c(W, H);
    c.clear({10, 20, 30, 255});
    sampling::flat_color<> black({0, 0, 0, 255});
    const TestMat M = TestMat::identity();
    c.drawNibStroke(black, nullptr, 0, M.mg(), 1.0 / 32.0, 255, 0, 0, W, H);
    for (int y = 0; y < H; ++y)
        for (int x = 0; x < W; ++x) {
            auto rgb = readRGB(c, x, y);
            TASK_CHECK(rgb[0] == 10 && rgb[1] == 20 && rgb[2] == 30);
        }
    return 0;
}

// ---------------------------------------------------------------------------
// Registration (driver.c iterates task_cases and checks all three groups).
// ---------------------------------------------------------------------------
const struct task_case task_cases[] = {
    {"sweep", "single_ellipse",            case_sweep_single_ellipse},
    {"sweep", "rotating_thin",             case_sweep_rotating_thin},
    {"sweep", "multi_turn_vary_axes",      case_sweep_multi_turn_vary_axes},
    {"sweep", "vary_axes",                 case_sweep_vary_axes},
    {"sweep", "shear_device_scale",        case_sweep_shear},
    {"sweep", "mirror",                    case_sweep_mirror},
    {"sweep", "epsilon_drives_subdivision",case_sweep_epsilon_drives_subdivision},

    {"union", "self_intersect",            case_union_self_intersect},
    {"union", "ring_hole",                 case_union_ring_hole},
    {"union", "split_invariance",          case_union_split_invariance},
    {"union", "single_and_empty",          case_union_single_and_empty},
    {"union", "invalid_inputs",            case_union_invalid_inputs},

    {"canvas", "flat_normal",              case_canvas_flat_normal},
    {"canvas", "transparent_self_intersect", case_canvas_transparent_self_intersect},
    {"canvas", "coordinate_pattern",       case_canvas_coordinate_pattern},
    {"canvas", "clip_rect",                case_canvas_clip_rect},
    {"canvas", "multiply_and_alpha",       case_canvas_multiply_and_alpha},
    {"canvas", "empty_noop",               case_canvas_empty_noop},
};

const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
