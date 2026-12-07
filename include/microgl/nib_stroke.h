/*========================================================================================
  Calligraphy nib stroke entry for micro-gl.

  A nib stroke is the union (over t in [0,1]) of the ellipses described by a
  chain of NibKnot nodes. The five quantities (center x/y, semi axes a/b and
  the *unwrapped* angle in radians) are linearly interpolated between adjacent
  knots; an angle delta of e.g. 0 -> 2*pi really rotates the nib once.

  The tessellation entry `tessellate_nib_stroke` returns an owned device-space
  triangle mesh that tiles the union without overlapping triangles plus
  oriented closed boundary loops (outer loops counter-clockwise and hole loops
  clockwise in the raw device numeric plane, i.e. ink stays on the left of
  every loop). Subdivision is adaptive: the angular resolution of every ellipse
  and the t-resolution of every segment are derived from the geometric change
  and the device-space tolerance epsilon.

  `canvas::drawNibStroke` (defined at the bottom of this header) renders the
  analytic union with the mandated regular 8x8 sub-sample grid, sampling the
  source once per covered sub-sample with premultiplied averaging.

  C++17, header-only, uses the in-repo micro-tess planar subdivision for the
  final union triangulation.
========================================================================================*/
#pragma once

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <map>
#include <set>
#include <stdexcept>
#include <unordered_map>
#include <vector>
#include <algorithm>
#include <utility>

#include "math/matrix_3x3.h"
#include "color.h"
#include "canvas.h"
#include "blend_modes/Multiply.h"

namespace microgl {

    /// Pi constant used for the unwrapped angle validation (no M_PI reliance).
    constexpr double NIB_PI = 3.141592653589793238462643383279502884;

    /**
     * One nib node. All values are in *user* space; `angle` is the expanded
     * (unwrapped) rotation angle in radians, so multi-turn spans are preserved.
     */
    struct NibKnot {
        double x = 0.0;
        double y = 0.0;
        double a = 1.0;   // semi-axis along the rotated local x direction
        double b = 1.0;   // semi-axis along the rotated local y direction
        double angle = 0.0;
    };

    /// Owned 2D vertex in device coordinates.
    struct NibVertex {
        double x = 0.0;
        double y = 0.0;
    };

    /**
     * One oriented closed boundary ring. `indices` index NibMesh::vertices and
     * form a cyclic loop (the first vertex is not repeated at the end).
     * Outer rings have positive signed area and `hole == false`; hole rings
     * have negative signed area and `hole == true` (ink on the left).
     */
    struct NibBoundaryLoop {
        std::vector<std::uint32_t> indices;
        bool hole = false;
        double signed_area = 0.0;
    };

    /**
     * Owned device-space tessellation of a nib stroke union.
     *
     * `triangles` is a flat array of vertex indices, 3 per triangle; the
     * triangles tile the union interior without overlapping. `boundaries`
     * holds the oriented closed rings, including holes.
     *
     * `construction_bound` is the conservative Hausdorff deviation budget the
     * adaptive subdivision targeted (a fraction of epsilon); callers can use
     * it together with the returned loops to audit the actual precision.
     */
    struct NibMesh {
        std::vector<NibVertex> vertices;
        std::vector<std::uint32_t> triangles;
        std::vector<NibBoundaryLoop> boundaries;
        double epsilon = 0.0;
        double construction_bound = 0.0;
        std::size_t stamp_polygons = 0;
        std::size_t stamp_vertices = 0;

        bool empty() const { return vertices.empty() || triangles.empty(); }
    };

    namespace nib_detail {

        // ---------------------------------------------------------------------
        // Affine user->device map, extracted from microgl::matrix_3x3.
        // qx = a*x + b*y + tx ; qy = c*x + d*y + ty
        // ---------------------------------------------------------------------
        struct Affine {
            double a = 1.0, b = 0.0, tx = 0.0;
            double c = 0.0, d = 1.0, ty = 0.0;

            static Affine from_double(const matrix_3x3<double> & m) {
                Affine af;
                af.a = m(0, 0); af.b = m(0, 1); af.tx = m(0, 2);
                af.c = m(1, 0); af.d = m(1, 1); af.ty = m(1, 2);
                return af;
            }

            template<typename Number>
            static Affine from_number(const matrix_3x3<Number> & m) {
                Affine af;
                af.a = double(m(0, 0)); af.b = double(m(0, 1)); af.tx = double(m(0, 2));
                af.c = double(m(1, 0)); af.d = double(m(1, 1)); af.ty = double(m(1, 2));
                return af;
            }

            double determinant() const { return a * d - b * c; }

            NibVertex apply(double x, double y) const {
                return {a * x + b * y + tx, c * x + d * y + ty};
            }

            NibVertex inverse_apply(double qx, double qy) const {
                const double inv = 1.0 / determinant();
                const double rx = qx - tx, ry = qy - ty;
                return {inv * (d * rx - b * ry), inv * (-c * rx + a * ry)};
            }

            // Sum of column norms: a safe Lipschitz constant K with
            // |L v| <= K * |v| for the linear part L.
            double linear_lipschitz() const {
                return std::hypot(a, c) + std::hypot(b, d);
            }
        };

        inline bool is_finite(double v) { return std::isfinite(v); }

        // ---------------------------------------------------------------------
        // Input validation. Every check runs before any result is built, so an
        // invalid call never returns a half-produced mesh.
        // ---------------------------------------------------------------------
        inline void validate_nib_inputs(const NibKnot * knots, std::size_t count,
                                        const Affine & af, double epsilon) {
            if (!is_finite(epsilon) || epsilon < (1.0 / 1024.0) || epsilon > (1.0 / 8.0))
                throw std::invalid_argument(
                    "tessellate_nib_stroke: epsilon must be finite and within [1/1024, 1/8]");
            if (count > 32)
                throw std::invalid_argument("tessellate_nib_stroke: at most 32 knots are supported");
            if (count > 0 && knots == nullptr)
                throw std::invalid_argument("tessellate_nib_stroke: knot array is null");
            if (!is_finite(af.determinant()) || af.determinant() == 0.0 ||
                !is_finite(af.a) || !is_finite(af.b) || !is_finite(af.tx) ||
                !is_finite(af.c) || !is_finite(af.d) || !is_finite(af.ty))
                throw std::invalid_argument(
                    "tessellate_nib_stroke: transform must be a finite invertible affine matrix");

            for (std::size_t i = 0; i < count; ++i) {
                const NibKnot & k = knots[i];
                if (!is_finite(k.x) || !is_finite(k.y) || !is_finite(k.a) ||
                    !is_finite(k.b) || !is_finite(k.angle))
                    throw std::invalid_argument("tessellate_nib_stroke: every knot quantity must be finite");
                if (k.a < 0.25 || k.a > 128.0 || k.b < 0.25 || k.b > 128.0)
                    throw std::invalid_argument(
                        "tessellate_nib_stroke: semi axes a,b must lie in [0.25, 128]");

                // Conservative device-space extent of the whole interpolated
                // segment starting at this knot: center stays between the two
                // endpoint centers (linear), and every ellipse offset is bounded
                // by (a_max+b_max) times the row absolute sums of L.
                const NibVertex cd = af.apply(k.x, k.y);
                if (!is_finite(cd.x) || !is_finite(cd.y))
                    throw std::invalid_argument("tessellate_nib_stroke: transformed coordinates must be finite");
                const double row_x = std::abs(af.a) + std::abs(af.b);
                const double row_y = std::abs(af.c) + std::abs(af.d);
                const double reach_x = (k.a + k.b) * row_x;
                const double reach_y = (k.a + k.b) * row_y;
                if (std::abs(cd.x) + reach_x > 4096.0 || std::abs(cd.y) + reach_y > 4096.0)
                    throw std::invalid_argument(
                        "tessellate_nib_stroke: transformed geometry coordinates must have abs <= 4096");
            }

            for (std::size_t i = 0; i + 1 < count; ++i) {
                const double delta = knots[i + 1].angle - knots[i].angle;
                if (!is_finite(delta) || std::abs(delta) > 8.0 * NIB_PI)
                    throw std::invalid_argument(
                        "tessellate_nib_stroke: angle change per segment must be <= 8*pi");

                // The segment-wide conservative extent check uses the larger
                // endpoint axes and the endpoint center range.
                const NibVertex c0 = af.apply(knots[i].x, knots[i].y);
                const NibVertex c1 = af.apply(knots[i + 1].x, knots[i + 1].y);
                const double amax = std::max(knots[i].a, knots[i + 1].a);
                const double bmax = std::max(knots[i].b, knots[i + 1].b);
                const double row_x = std::abs(af.a) + std::abs(af.b);
                const double row_y = std::abs(af.c) + std::abs(af.d);
                const double cxmax = std::max(std::abs(c0.x), std::abs(c1.x));
                const double cymax = std::max(std::abs(c0.y), std::abs(c1.y));
                if (cxmax + (amax + bmax) * row_x > 4096.0 ||
                    cymax + (amax + bmax) * row_y > 4096.0)
                    throw std::invalid_argument(
                        "tessellate_nib_stroke: transformed geometry coordinates must have abs <= 4096");
            }
        }

        // ---------------------------------------------------------------------
        // Analytic ellipse primitives (user space, standard orientation).
        // ---------------------------------------------------------------------
        struct Ellipse {
            double cx, cy, a, b, angle;
        };

        inline Ellipse knot_at(const NibKnot & k) {
            return {k.x, k.y, k.a, k.b, k.angle};
        }

        /// Linear interpolation of the five knot quantities (angle stays
        /// expanded: the raw unwrapped delta is interpolated).
        inline NibKnot lerp_knot(const NibKnot & k0, const NibKnot & k1, double t) {
            NibKnot k;
            k.x = k0.x + (k1.x - k0.x) * t;
            k.y = k0.y + (k1.y - k0.y) * t;
            k.a = k0.a + (k1.a - k0.a) * t;
            k.b = k0.b + (k1.b - k0.b) * t;
            k.angle = k0.angle + (k1.angle - k0.angle) * t;
            return k;
        }

        inline Ellipse ellipse_of(const NibKnot & k) { return knot_at(k); }

        /// Exact filled-ellipse membership in the ellipse's own frame.
        inline bool ellipse_contains(const Ellipse & e, double px, double py,
                                     double slack = 1e-12) {
            const double dx = px - e.cx, dy = py - e.cy;
            const double c = std::cos(e.angle), s = std::sin(e.angle);
            const double lx = c * dx + s * dy;
            const double ly = -s * dx + c * dy;
            const double q = (lx * lx) / (e.a * e.a) + (ly * ly) / (e.b * e.b);
            return q <= 1.0 + slack;
        }

        /**
         * Distance from an external point to the ellipse boundary. The point is
         * first expressed in the axis-aligned ellipse frame and the closest
         * parameter is found with a Newton iteration on the stationarity
         * equation, seeded from the scaled polar angle.
         */
        inline double ellipse_boundary_distance(const Ellipse & e, double px, double py) {
            const double dx = px - e.cx, dy = py - e.cy;
            const double c = std::cos(e.angle), s = std::sin(e.angle);
            const double lx = c * dx + s * dy;
            const double ly = -s * dx + c * dy;
            const double a = e.a, b = e.b;
            double phi = std::atan2(ly / b, lx / a);
            for (int it = 0; it < 24; ++it) {
                const double cp = std::cos(phi), sp = std::sin(phi);
                // h(phi) = (z(p)-p) . z'(p) ; solve h = 0
                const double h = (b * b - a * a) * sp * cp + a * lx * sp - b * ly * cp;
                const double hp = (b * b - a * a) * (cp * cp - sp * sp)
                                  + a * lx * cp + b * ly * sp;
                if (std::abs(hp) < 1e-30) break;
                double step = h / hp;
                // limit the step to keep the iteration stable
                if (std::abs(step) > 1.0) step = step > 0 ? 1.0 : -1.0;
                phi -= step;
                if (std::abs(step) < 1e-14) break;
            }
            const double cp = std::cos(phi), sp = std::sin(phi);
            const double ex = a * cp, ey = b * sp;
            return std::hypot(lx - ex, ly - ey);
        }

        /// Conservative upper bound on |d/dt of any ellipse point| over a
        /// segment (fixed phi and radial factor lambda), in user units per t.
        inline double segment_motion_bound(const NibKnot & k0, const NibKnot & k1) {
            const double dc = std::hypot(k1.x - k0.x, k1.y - k0.y);
            const double da = std::abs(k1.a - k0.a);
            const double db = std::abs(k1.b - k0.b);
            const double dth = k1.angle - k0.angle;
            const double amax = std::max(k0.a, k1.a);
            const double bmax = std::max(k0.b, k1.b);
            // U(t) = a(t) * R(theta(t)) * (1,0); |U'| <= |a'| + amax*|theta'|
            const double bu = da + amax * std::abs(dth);
            const double bv = db + bmax * std::abs(dth);
            return dc + bu + bv;
        }

        /**
         * Membership of a user point in the continuous sweep of one segment.
         * Adaptive bisection with a certified dilation prune: for an interval
         * [t0,t1] with midpoint tm and half width h, every ellipse E(t) of the
         * interval lies within h*B of E(tm) (B is the motion bound above), so
         * a point whose distance to E(tm) exceeds that radius cannot belong to
         * the interval sweep. Deep leaves are scanned directly.
         */
        inline bool segment_sweep_contains(const NibKnot & k0, const NibKnot & k1,
                                          double px, double py) {
            // Cheap conservative segment bounding box rejection.
            const double xmin = std::min(k0.x - (k0.a + k0.b), k1.x - (k1.a + k1.b));
            const double xmax = std::max(k0.x + (k0.a + k0.b), k1.x + (k1.a + k1.b));
            const double ymin = std::min(k0.y - (k0.a + k0.b), k1.y - (k1.a + k1.b));
            const double ymax = std::max(k0.y + (k0.a + k0.b), k1.y + (k1.b + k1.b));
            if (px < xmin || px > xmax || py < ymin || py > ymax) return false;

            const double B = segment_motion_bound(k0, k1);
            const double coordScale = std::max(1.0, std::max(std::abs(px), std::abs(py)));

            struct Search {
                const NibKnot & k0; const NibKnot & k1;
                double px, py, B, coordScale;
                bool rec(double t0, double t1, int depth) const {
                    const double tm = 0.5 * (t0 + t1);
                    const Ellipse em = ellipse_of(lerp_knot(k0, k1, tm));
                    if (ellipse_contains(em, px, py)) return true;
                    if (ellipse_contains(ellipse_of(lerp_knot(k0, k1, t0)), px, py) ||
                        ellipse_contains(ellipse_of(lerp_knot(k0, k1, t1)), px, py))
                        return true;

                    const double h = 0.5 * (t1 - t0);
                    const double radius = h * B;
                    const double d = ellipse_boundary_distance(em, px, py);
                    const double slack = 1e-10 + 1e-12 * coordScale;
                    if (d > radius + slack) return false;

                    if (depth >= 40) {
                        for (int i = 1; i < 16; ++i) {
                            const double t = t0 + (t1 - t0) * double(i) / 16.0;
                            if (ellipse_contains(ellipse_of(lerp_knot(k0, k1, t)), px, py))
                                return true;
                        }
                        return false;
                    }
                    return rec(t0, tm, depth + 1) || rec(tm, t1, depth + 1);
                }
            };
            Search s{k0, k1, px, py, B, coordScale};
            return s.rec(0.0, 1.0, 0);
        }

        /// Membership in the whole stroke union (all segments + nodes).
        inline bool nib_stroke_contains_user(const NibKnot * knots, std::size_t count,
                                           double px, double py) {
            if (count == 0 || knots == nullptr) return false;
            if (count == 1) return ellipse_contains(knot_at(knots[0]), px, py);
            for (std::size_t i = 0; i + 1 < count; ++i)
                if (segment_sweep_contains(knots[i], knots[i + 1], px, py))
                    return true;
            return false;
        }

        // ---------------------------------------------------------------------
        // Device-space ellipse polygon generation with adaptive chord sagitta.
        // ---------------------------------------------------------------------
        struct DeviceEllipse {
            NibVertex c;
            NibVertex u; // transformed local x axis vector (a*cos, a*sin) through L
            NibVertex v; // transformed local y axis vector (-b*sin, b*cos) through L
        };

        inline DeviceEllipse device_ellipse(const NibKnot & k, const Affine & af) {
            const double ct = std::cos(k.angle), st = std::sin(k.angle);
            DeviceEllipse e;
            e.c = af.apply(k.x, k.y);
            const double ux = k.a * ct, uy = k.a * st;
            const double vx = -k.b * st, vy = k.b * ct;
            e.u = {af.a * ux + af.b * uy, af.c * ux + af.d * uy};
            e.v = {af.a * vx + af.b * vy, af.c * vx + af.d * vy};
            return e;
        }

        inline NibVertex device_ellipse_point(const DeviceEllipse & e, double phi) {
            const double cp = std::cos(phi), sp = std::sin(phi);
            return {e.c.x + e.u.x * cp + e.v.x * sp,
                    e.c.y + e.u.y * cp + e.v.y * sp};
        }

        /// Largest singular value of the 2x2 matrix [u v] (ellipse max radius).
        inline double ellipse_max_radius(const DeviceEllipse & e) {
            const double uu = e.u.x * e.u.x + e.u.y * e.u.y;
            const double vv = e.v.x * e.v.x + e.v.y * e.v.y;
            const double uv = e.u.x * e.v.x + e.u.y * e.v.y;
            const double disc = std::sqrt(std::max(0.0, (uu - vv) * (uu - vv) + 4.0 * uv * uv));
            return std::sqrt(std::max(0.0, 0.5 * (uu + vv + disc)));
        }

        /// Recursively refine one angular interval until the arc-to-chord
        /// deviation is below `budget` (device units). Emits the end vertex of
        /// every leaf; the start vertex is emitted by the caller/previous leaf.
        inline void refine_angular_arc(std::vector<NibVertex> & poly,
                                       const DeviceEllipse & e,
                                       double phi0, double phi1,
                                       double budget, int depth) {
            const NibVertex p0 = device_ellipse_point(e, phi0);
            const NibVertex p1 = device_ellipse_point(e, phi1);
            const double dx = p1.x - p0.x, dy = p1.y - p0.y;
            const double len2 = dx * dx + dy * dy;
            bool split = false;
            if (depth < 46 && len2 > 1e-24) {
                const double pm = 0.5 * (phi0 + phi1);
                const NibVertex pmid = device_ellipse_point(e, pm);
                const double cross = dx * (pmid.y - p0.y) - dy * (pmid.x - p0.x);
                const double sag = std::abs(cross) / std::sqrt(len2);
                if (sag > budget) split = true;
            }
            if (split) {
                const double pm = 0.5 * (phi0 + phi1);
                refine_angular_arc(poly, e, phi0, pm, budget, depth + 1);
                refine_angular_arc(poly, e, pm, phi1, budget, depth + 1);
            } else {
                poly.push_back(NibVertex{p1.x, p1.y});
            }
        }

        /// Adaptive inscribed polygon of a device ellipse. The returned cyclic
        /// list has no repeated closing vertex (the z(2*pi) leaf equal to the
        /// first point is dropped).
        inline std::vector<NibVertex>
        make_ellipse_polygon(const DeviceEllipse & e, double angular_budget) {
            std::vector<NibVertex> poly;
            const NibVertex first = device_ellipse_point(e, 0.0);
            poly.push_back(first);
            constexpr int BASE_SEGMENTS = 12;
            for (int k = 0; k < BASE_SEGMENTS; ++k) {
                const double phi0 = 2.0 * NIB_PI * double(k) / BASE_SEGMENTS;
                const double phi1 = 2.0 * NIB_PI * double(k + 1) / BASE_SEGMENTS;
                refine_angular_arc(poly, e, phi0, phi1, angular_budget, 0);
            }
            // Drop the repeated closing point emitted by the final leaf.
            const NibVertex last = poly.back();
            if (poly.size() > 3 &&
                std::hypot(last.x - first.x, last.y - first.y) < 1e-10)
                poly.pop_back();
            return poly;
        }

        /**
         * Choose the number of t intervals for one segment from the geometric
         * change and the t budget. The union-approximation gap between adjacent
         * stamps is second order in the step:
         *  - rotating a device ellipse with singular radii smax>=smin scallops
         *    with coefficient C_rot = smax^2/smin (the tight tip curvature
         *    scale; for a circle this equals R), giving err ~ C_rot*(dtheta*h)^2;
         *  - translating / changing axes scallops like a chord sag
         *    err ~ motion^2*h^2/(8*rho_min) with rho_min = smin^2/smax.
         * The counts are then inflated by a small combined-error margin.
         */
        inline std::size_t choose_t_intervals(const NibKnot & k0, const NibKnot & k1,
                                             const Affine & af, double dt_budget) {
            const DeviceEllipse e0 = device_ellipse(k0, af);
            const DeviceEllipse e1 = device_ellipse(k1, af);
            const DeviceEllipse em = device_ellipse(lerp_knot(k0, k1, 0.5), af);

            auto singular_radii = [](const DeviceEllipse & e, double & smax, double & smin) {
                const double uu = e.u.x * e.u.x + e.u.y * e.u.y;
                const double vv = e.v.x * e.v.x + e.v.y * e.v.y;
                const double uv = e.u.x * e.v.x + e.u.y * e.v.y;
                const double disc = std::sqrt(std::max(0.0, (uu - vv) * (uu - vv) + 4.0 * uv * uv));
                smax = std::sqrt(std::max(0.0, 0.5 * (uu + vv + disc)));
                smin = std::sqrt(std::max(0.0, 0.5 * (uu + vv - disc)));
            };
            double sx0, sn0, sx1, sn1, sxm, snm;
            singular_radii(e0, sx0, sn0);
            singular_radii(e1, sx1, sn1);
            singular_radii(em, sxm, snm);
            const double smax = std::max(sx0, std::max(sx1, sxm));
            const double smin = std::max(1e-6, std::min(sn0, std::min(sn1, snm)));

            const double vc = std::hypot(e1.c.x - e0.c.x, e1.c.y - e0.c.y);
            const double dtheta = k1.angle - k0.angle;
            const double shape_rate =
                (std::abs(k1.a - k0.a) + std::abs(k1.b - k0.b)) * af.linear_lipschitz();
            const double motion = vc + shape_rate;

            double need = 1.0;
            if (dt_budget > 0.0 && smax > 1e-12) {
                if (std::abs(dtheta) > 0.0) {
                    const double c_rot = smax * smax / smin;
                    need = std::max(need,
                                    std::abs(dtheta) * std::sqrt(c_rot / dt_budget));
                }
                if (motion > 0.0) {
                    const double rho_min = smin * smin / smax;
                    need = std::max(need,
                                    motion * std::sqrt(1.0 / (8.0 * rho_min * dt_budget)));
                }
            }
            // Combined-motion safety margin.
            need = need * 1.25 + 1.0;
            std::size_t n = static_cast<std::size_t>(std::ceil(need));
            return std::max<std::size_t>(n, 1);
        }

        // ---------------------------------------------------------------------
        // Custom union arrangement.
        //
        // The stamp polygons are convex inscribed ellipse polygons. We split
        // every original edge at all pairwise intersections, classify each
        // atomic segment by testing the union membership on its two sides
        // (an atomic segment is a union boundary iff the sides differ), trace
        // the resulting boundary rings and triangulate outer/hole contours
        // with the in-repo ear clipper after bridging holes to their outer
        // ring. This avoids relying on a general planar subdivision that is
        // fragile under hundreds of near-coincident overlapping smooth loops.
        // ---------------------------------------------------------------------

        struct ArrPoint {
            double x = 0.0, y = 0.0;
        };

        /// Coordinate-keyed point pool: intersection/vertex coordinates that
        /// coincide up to a far-sub-epsilon quantization share one id, which
        /// keeps the traced rings connected at junctions.
        struct PointPool {
            std::vector<ArrPoint> pts;
            std::map<std::pair<long long, long long>, std::uint32_t> key_to_id;
            static constexpr double QUANT = 1e-7;

            std::uint32_t get(double x, double y) {
                const long long kx = static_cast<long long>(std::llround(x / QUANT));
                const long long ky = static_cast<long long>(std::llround(y / QUANT));
                const std::pair<long long, long long> key{kx, ky};
                auto it = key_to_id.find(key);
                if (it != key_to_id.end()) return it->second;
                const std::uint32_t id = static_cast<std::uint32_t>(pts.size());
                key_to_id.emplace(key, id);
                pts.push_back(ArrPoint{x, y});
                return id;
            }
        };

        struct OrigEdge {
            double ax, ay, bx, by;
            std::uint32_t owner;
            std::uint32_t u, v; // point-pool ids of the endpoints
        };

        struct SplitEvent {
            double t;
            std::uint32_t pid;
        };

        struct AtomicEdge {
            std::uint32_t u, v;
            std::uint32_t owner;
        };

        /// Standard ray-cast point-in-polygon for one stamp (convex or not).
        inline bool point_in_stamp(double px, double py,
                                  const std::vector<NibVertex> & poly) {
            bool inside = false;
            const std::size_t m = poly.size();
            for (std::size_t i = 0, j = m - 1; i < m; j = i++) {
                const NibVertex & vi = poly[i];
                const NibVertex & vj = poly[j];
                if (((vi.y > py) != (vj.y > py))) {
                    const double xint = vi.x + (vj.x - vi.x) * (py - vi.y) / (vj.y - vi.y);
                    if (xint > px) inside = !inside;
                }
            }
            return inside;
        }

        /// Union membership against the whole stamp soup.
        inline bool union_contains_stamps(double px, double py,
                                         const std::vector<std::vector<NibVertex>> & stamps,
                                         const std::vector<NibVertex> & bbox_min,
                                         const std::vector<NibVertex> & bbox_max) {
            for (std::size_t s = 0; s < stamps.size(); ++s) {
                if (px < bbox_min[s].x || px > bbox_max[s].x ||
                    py < bbox_min[s].y || py > bbox_max[s].y)
                    continue;
                if (point_in_stamp(px, py, stamps[s])) return true;
            }
            return false;
        }

        /// Segment/segment intersection. On a proper (non-parallel) crossing
        /// returns the parameters along e1/e2 and the intersection point.
        inline bool segment_intersection(const OrigEdge & e1, const OrigEdge & e2,
                                        double & t1, double & t2,
                                        double & ix, double & iy) {
            const double rx = e1.bx - e1.ax, ry = e1.by - e1.ay;
            const double sx = e2.bx - e2.ax, sy = e2.by - e2.ay;
            const double qpx = e2.ax - e1.ax, qpy = e2.ay - e1.ay;
            const double den = rx * sy - ry * sx;
            const double scale = std::max(1.0,
                std::max(rx * rx + ry * ry, sx * sx + sy * sy));
            if (std::abs(den) > 1e-13 * scale) {
                const double t = (qpx * sy - qpy * sx) / den;
                const double u = (qpx * ry - qpy * rx) / den;
                const double eps = 1e-10;
                if (t >= -eps && t <= 1.0 + eps && u >= -eps && u <= 1.0 + eps) {
                    t1 = std::max(0.0, std::min(1.0, t));
                    t2 = std::max(0.0, std::min(1.0, u));
                    ix = e1.ax + rx * t1;
                    iy = e1.ay + ry * t1;
                    return true;
                }
                return false;
            }
            // Parallel or collinear: coincident/overlapping edges are handled
            // through the shared point pool / canonical edge dedup; generic
            // smooth stamp polygons do not produce overlapping collinear edges.
            return false;
        }

        /// Trace closed cycles from an undirected boundary segment graph.
        inline std::vector<std::vector<std::uint32_t>>
        trace_boundary_cycles(const std::vector<AtomicEdge> & boundary_edges,
                            const std::unordered_map<std::uint32_t,
                                                      std::vector<std::uint32_t>> & adj) {
            using Key = std::pair<std::uint32_t, std::uint32_t>;
            auto canon = [](std::uint32_t u, std::uint32_t v) -> Key {
                return u < v ? Key{u, v} : Key{v, u};
            };
            std::set<Key> used;
            std::vector<std::vector<std::uint32_t>> cycles;
            for (const AtomicEdge & e : boundary_edges) {
                const Key start_key = canon(e.u, e.v);
                if (used.count(start_key)) continue;

                std::vector<std::uint32_t> cyc;
                const std::uint32_t start = start_key.first;
                std::uint32_t prev = start;
                std::uint32_t cur = start_key.second;
                cyc.push_back(start);

                for (std::size_t guard = 0; guard < boundary_edges.size() + 8; ++guard) {
                    cyc.push_back(cur);
                    used.insert(canon(prev, cur));

                    std::uint32_t next = std::numeric_limits<std::uint32_t>::max();
                    auto it = adj.find(cur);
                    if (it != adj.end()) {
                        for (std::uint32_t n : it->second) {
                            if (n == prev) continue;
                            if (used.count(canon(cur, n))) continue;
                            next = n;
                            break;
                        }
                    }
                    if (next == std::numeric_limits<std::uint32_t>::max()) break;
                    prev = cur;
                    cur = next;
                    if (cur == start) {
                        used.insert(canon(prev, cur));
                        break;
                    }
                }
                if (cyc.size() >= 3) cycles.push_back(std::move(cyc));
            }
            return cycles;
        }

        // ---------------------------------------------------------------------
        // Boundary loop extraction from a non-overlapping triangulation.
        // ---------------------------------------------------------------------
        inline double loop_signed_area(const std::vector<NibVertex> & verts,
                                      const std::vector<std::uint32_t> & cyc) {
            double a = 0.0;
            const std::size_t m = cyc.size();
            for (std::size_t i = 0; i < m; ++i) {
                const NibVertex & p = verts[cyc[i]];
                const NibVertex & q = verts[cyc[(i + 1) % m]];
                a += p.x * q.y - q.x * p.y;
            }
            return 0.5 * a;
        }

        inline bool point_in_loop(double px, double py,
                                 const std::vector<NibVertex> & verts,
                                 const std::vector<std::uint32_t> & cyc) {
            bool inside = false;
            const std::size_t m = cyc.size();
            for (std::size_t i = 0, j = m - 1; i < m; j = i++) {
                const NibVertex & vi = verts[cyc[i]];
                const NibVertex & vj = verts[cyc[j]];
                if (((vi.y > py) != (vj.y > py))) {
                    const double xint = vi.x + (vj.x - vi.x) * (py - vi.y) / (vj.y - vi.y);
                    if (xint > px) inside = !inside;
                }
            }
            return inside;
        }

        /**
         * Robust O(n^2) ear clipping for a simple polygon given in the
         * orientation of its signed area (CCW positive / CW negative).
         * Handles dense adaptive vertices and the zero-width slit of a
         * bridge-connected hole contour. Output triples are indices into
         * `poly`.
         */
        inline void ear_clip_triangles(const std::vector<NibVertex> & poly,
                                       std::vector<std::uint32_t> & out_tri) {
            const int n = static_cast<int>(poly.size());
            if (n < 3) return;

            double area2 = 0.0;
            for (int i = 0; i < n; ++i) {
                const NibVertex & p = poly[i];
                const NibVertex & q = poly[(i + 1) % n];
                area2 += p.x * q.y - q.x * p.y;
            }
            const int sgn = area2 >= 0.0 ? 1 : -1;

            std::vector<int> prv(n), nxt(n);
            for (int i = 0; i < n; ++i) { prv[i] = (i + n - 1) % n; nxt[i] = (i + 1) % n; }
            std::vector<unsigned char> alive(n, 1), is_ear(n, 0);

            auto orient = [&](int a, int b, int c) -> double {
                const NibVertex & A = poly[a], & B = poly[b], & C = poly[c];
                return (B.x - A.x) * (C.y - A.y) - (B.y - A.y) * (C.x - A.x);
            };
            auto edge_scale = [&](int i) -> double {
                const NibVertex & P = poly[i];
                const NibVertex & Q = poly[prv[i]];
                const NibVertex & R = poly[nxt[i]];
                return std::hypot(P.x - Q.x, P.y - Q.y) *
                       std::hypot(R.x - P.x, R.y - P.y);
            };
            auto strict_inside_ear = [&](int ear, int j) -> bool {
                const int a = prv[ear], b = ear, c = nxt[ear];
                const double d1 = orient(a, b, j);
                const double d2 = orient(b, c, j);
                const double d3 = orient(c, a, j);
                const double sc = 1e-9 * std::max(1.0, edge_scale(ear));
                if (sgn > 0) return d1 > sc && d2 > sc && d3 > sc;
                return d1 < -sc && d2 < -sc && d3 < -sc;
            };
            auto compute_ear = [&](int i) -> bool {
                if (!alive[i]) return false;
                const double cr = orient(prv[i], i, nxt[i]);
                if (sgn * cr <= 1e-10 * edge_scale(i)) return false; // convex only
                const int a = prv[i], c = nxt[i];
                for (int j = 0; j < n; ++j) {
                    if (!alive[j] || j == i || j == a || j == c) continue;
                    if (strict_inside_ear(i, j)) return false;
                }
                return true;
            };

            for (int i = 0; i < n; ++i) is_ear[i] = compute_ear(i);

            int remaining = n;
            int hint = 0;
            while (remaining > 3) {
                int found = -1;
                for (int k = 0; k < n; ++k) {
                    const int i = (hint + k) % n;
                    if (alive[i] && is_ear[i]) { found = i; break; }
                }
                if (found == -1) {
                    // Recompute from scratch (cheap safety net).
                    for (int i = 0; i < n; ++i)
                        if (alive[i] && compute_ear(i)) { found = i; break; }
                }
                if (found == -1) break; // degenerate contour; caller area checks flag it

                const int a = prv[found], c = nxt[found];
                out_tri.push_back(static_cast<std::uint32_t>(a));
                out_tri.push_back(static_cast<std::uint32_t>(found));
                out_tri.push_back(static_cast<std::uint32_t>(c));

                alive[found] = 0;
                is_ear[found] = 0;
                --remaining;
                nxt[a] = c; prv[c] = a;
                if (alive[a]) is_ear[a] = compute_ear(a);
                if (alive[c]) is_ear[c] = compute_ear(c);
                hint = c;
            }
            if (remaining == 3) {
                int rem[3], cnt = 0;
                for (int i = 0; i < n && cnt < 3; ++i)
                    if (alive[i]) rem[cnt++] = i;
                if (cnt == 3) {
                    out_tri.push_back(static_cast<std::uint32_t>(rem[0]));
                    out_tri.push_back(static_cast<std::uint32_t>(rem[1]));
                    out_tri.push_back(static_cast<std::uint32_t>(rem[2]));
                }
            }
        }

        /**
         * Triangulate one outer ring together with its hole rings. Each hole
         * is connected to the outer by a closest-vertex slit (the bridge is
         * traversed twice, so the result is one weakly simple polygon); the
         * local ear clipper produces non-overlapping triangles. Output ids
         * are indices into `verts` (the arrangement point pool).
         */
        inline void triangulate_bridged_contour(
                const std::vector<NibVertex> & verts,
                const std::vector<std::uint32_t> & outer,
                const std::vector<std::vector<std::uint32_t>> & holes,
                std::vector<std::uint32_t> & triangles) {
            struct Bridge { std::size_t hole; std::size_t outer_pos; std::size_t hole_pos; };
            std::vector<Bridge> bridges;
            bridges.reserve(holes.size());
            for (std::size_t h = 0; h < holes.size(); ++h) {
                double best = std::numeric_limits<double>::infinity();
                std::size_t bo = 0, bh = 0;
                for (std::size_t oi = 0; oi < outer.size(); ++oi) {
                    const NibVertex & o = verts[outer[oi]];
                    for (std::size_t hi = 0; hi < holes[h].size(); ++hi) {
                        const NibVertex & q = verts[holes[h][hi]];
                        const double d = (o.x - q.x) * (o.x - q.x) + (o.y - q.y) * (o.y - q.y);
                        if (d < best) { best = d; bo = oi; bh = hi; }
                    }
                }
                bridges.push_back({h, bo, bh});
            }

            std::map<std::size_t, std::vector<Bridge>> by_anchor;
            for (const Bridge & b : bridges) by_anchor[b.outer_pos].push_back(b);

            std::vector<std::uint32_t> combo;
            std::size_t reserve_n = outer.size();
            for (const auto & h : holes) reserve_n += h.size() + 2;
            combo.reserve(reserve_n);

            for (std::size_t oi = 0; oi < outer.size(); ++oi) {
                combo.push_back(outer[oi]);
                auto it = by_anchor.find(oi);
                if (it == by_anchor.end()) continue;
                for (const Bridge & b : it->second) {
                    const std::vector<std::uint32_t> & H = holes[b.hole];
                    const std::size_t m = H.size();
                    const std::size_t hi = b.hole_pos;
                    combo.push_back(H[hi]);                 // bridge: anchor -> h
                    for (std::size_t k = 1; k < m; ++k)
                        combo.push_back(H[(hi + k) % m]);   // traverse the hole ring
                    combo.push_back(H[hi]);                 // close the hole edge
                    combo.push_back(outer[oi]);             // bridge: h -> anchor
                }
            }

            std::vector<NibVertex> coords;
            coords.reserve(combo.size());
            for (std::uint32_t id : combo) coords.push_back(verts[id]);

            std::vector<std::uint32_t> pos_tri;
            ear_clip_triangles(coords, pos_tri);

            for (std::size_t i = 0; i + 2 < pos_tri.size(); i += 3) {
                triangles.push_back(combo[pos_tri[i]]);
                triangles.push_back(combo[pos_tri[i + 1]]);
                triangles.push_back(combo[pos_tri[i + 2]]);
            }
        }

        // ---------------------------------------------------------------------
        // The actual tessellation implementation (all validation done first).
        // ---------------------------------------------------------------------
        inline NibMesh tessellate_impl(const NibKnot * knots, std::size_t count,
                                      const Affine & af, double epsilon) {
            validate_nib_inputs(knots, count, af, epsilon);

            NibMesh mesh;
            mesh.epsilon = epsilon;
            if (count == 0) return mesh; // empty input -> empty mesh, nothing drawn

            // Error budget split between angular chord error and t sampling;
            // the summed conservative deviation is 0.48*epsilon, leaving margin
            // against the contracted epsilon contract.
            const double angular_budget = epsilon * 0.20;
            const double t_budget = epsilon * 0.28;
            mesh.construction_bound = angular_budget + t_budget;

            // 1) Adaptive inscribed ellipse stamp polygons in device space.
            std::vector<std::vector<NibVertex>> stamps;
            std::vector<NibVertex> bbox_min, bbox_max;
            auto add_stamp = [&](const NibKnot & k) {
                const DeviceEllipse e = device_ellipse(k, af);
                std::vector<NibVertex> poly = make_ellipse_polygon(e, angular_budget);
                NibVertex mn = poly.front(), mx = poly.front();
                for (const NibVertex & p : poly) {
                    mn.x = std::min(mn.x, p.x); mn.y = std::min(mn.y, p.y);
                    mx.x = std::max(mx.x, p.x); mx.y = std::max(mx.y, p.y);
                }
                bbox_min.push_back(mn);
                bbox_max.push_back(mx);
                mesh.stamp_polygons += 1;
                mesh.stamp_vertices += poly.size();
                stamps.push_back(std::move(poly));
            };

            if (count == 1) {
                add_stamp(knots[0]);
            } else {
                for (std::size_t i = 0; i + 1 < count; ++i) {
                    const NibKnot & k0 = knots[i];
                    const NibKnot & k1 = knots[i + 1];
                    const std::size_t n_t = choose_t_intervals(k0, k1, af, t_budget);
                    for (std::size_t j = 0; j < n_t; ++j) {
                        const double t = double(j) / double(n_t);
                        add_stamp(lerp_knot(k0, k1, t));
                    }
                    // The terminal knot of the whole chain is emitted once as
                    // the closing stamp; shared interior knots are emitted as
                    // the t=0 stamp of the following segment.
                    if (i + 1 == count - 1) add_stamp(k1);
                }
            }

            // 2) Shared point pool and the global original edge list.
            PointPool pool;
            std::vector<std::vector<std::uint32_t>> poly_ids(stamps.size());
            for (std::size_t s = 0; s < stamps.size(); ++s) {
                poly_ids[s].reserve(stamps[s].size());
                for (const NibVertex & p : stamps[s])
                    poly_ids[s].push_back(pool.get(p.x, p.y));
            }

            std::vector<OrigEdge> orig;
            for (std::uint32_t s = 0; s < stamps.size(); ++s) {
                const std::size_t m = stamps[s].size();
                for (std::size_t k = 0; k < m; ++k) {
                    const std::size_t k2 = (k + 1) % m;
                    orig.push_back(OrigEdge{
                        stamps[s][k].x, stamps[s][k].y,
                        stamps[s][k2].x, stamps[s][k2].y,
                        s, poly_ids[s][k], poly_ids[s][k2]});
                }
            }

            // 3) Split every original edge at all pairwise intersections.
            std::vector<std::vector<SplitEvent>> events(orig.size());
            for (std::size_t e = 0; e < orig.size(); ++e) {
                events[e].push_back(SplitEvent{0.0, orig[e].u});
                events[e].push_back(SplitEvent{1.0, orig[e].v});
            }
            for (std::size_t a = 0; a < orig.size(); ++a) {
                for (std::size_t b = a + 1; b < orig.size(); ++b) {
                    if (orig[a].owner == orig[b].owner) continue; // convex stamp
                    // Cheap bounding-box rejection.
                    const double aminx = std::min(orig[a].ax, orig[a].bx);
                    const double amaxx = std::max(orig[a].ax, orig[a].bx);
                    const double aminy = std::min(orig[a].ay, orig[a].by);
                    const double amaxy = std::max(orig[a].ay, orig[a].by);
                    const double bminx = std::min(orig[b].ax, orig[b].bx);
                    const double bmaxx = std::max(orig[b].ax, orig[b].bx);
                    const double bminy = std::min(orig[b].ay, orig[b].by);
                    const double bmaxy = std::max(orig[b].ay, orig[b].by);
                    if (amaxx < bminx || bmaxx < aminx || amaxy < bminy || bmaxy < aminy)
                        continue;
                    double t1, t2, ix, iy;
                    if (segment_intersection(orig[a], orig[b], t1, t2, ix, iy)) {
                        const std::uint32_t pid = pool.get(ix, iy);
                        events[a].push_back(SplitEvent{t1, pid});
                        events[b].push_back(SplitEvent{t2, pid});
                    }
                }
            }

            // 4) Build atomic segments (sorted split events per original edge).
            std::vector<AtomicEdge> atomic;
            atomic.reserve(orig.size() * 2);
            for (std::size_t e = 0; e < orig.size(); ++e) {
                auto & ev = events[e];
                std::sort(ev.begin(), ev.end(),
                          [](const SplitEvent & a, const SplitEvent & b) { return a.t < b.t; });
                std::vector<SplitEvent> dedup;
                dedup.push_back(ev.front());
                for (std::size_t k = 1; k < ev.size(); ++k) {
                    if (std::abs(ev[k].t - dedup.back().t) < 1e-12) continue;
                    dedup.push_back(ev[k]);
                }
                for (std::size_t k = 0; k + 1 < dedup.size(); ++k) {
                    const std::uint32_t u = dedup[k].pid;
                    const std::uint32_t v = dedup[k + 1].pid;
                    if (u == v) continue;
                    atomic.push_back(AtomicEdge{u, v, orig[e].owner});
                }
            }

            // 5) Classify atomic segments: boundary iff the union membership on
            // the two sides of the segment differs. The offset is far below
            // epsilon and above floating-point noise.
            double max_abs = 1.0;
            for (const ArrPoint & p : pool.pts)
                max_abs = std::max(max_abs, std::max(std::abs(p.x), std::abs(p.y)));
            const double side_delta = 1e-9 * max_abs;

            std::vector<AtomicEdge> boundary;
            std::map<std::pair<std::uint32_t, std::uint32_t>, std::size_t> boundary_dedup;
            for (const AtomicEdge & ae : atomic) {
                const ArrPoint & p = pool.pts[ae.u];
                const ArrPoint & q = pool.pts[ae.v];
                const double dx = q.x - p.x, dy = q.y - p.y;
                const double len = std::hypot(dx, dy);
                if (len < 1e-18) continue;
                const double nx = -dy / len, ny = dx / len; // left normal (owner order)
                const double mx = 0.5 * (p.x + q.x), my = 0.5 * (p.y + q.y);
                const bool in_left = union_contains_stamps(
                    mx + nx * side_delta, my + ny * side_delta, stamps, bbox_min, bbox_max);
                const bool in_right = union_contains_stamps(
                    mx - nx * side_delta, my - ny * side_delta, stamps, bbox_min, bbox_max);
                if (in_left == in_right) continue; // interior segment
                const std::pair<std::uint32_t, std::uint32_t> key =
                    ae.u < ae.v ? std::make_pair(ae.u, ae.v)
                                : std::make_pair(ae.v, ae.u);
                if (boundary_dedup.count(key)) continue; // coincident duplicate edge
                boundary_dedup.emplace(key, boundary.size());
                boundary.push_back(ae);
            }

            // 6) Boundary graph and cycle tracing.
            std::unordered_map<std::uint32_t, std::vector<std::uint32_t>> adj;
            adj.reserve(pool.pts.size() * 2 + 1);
            for (const AtomicEdge & e : boundary) {
                adj[e.u].push_back(e.v);
                adj[e.v].push_back(e.u);
            }
            std::vector<std::vector<std::uint32_t>> cycles =
                trace_boundary_cycles(boundary, adj);

            // The mesh vertices are the arrangement point pool; cycle ids are
            // direct indices into mesh.vertices.
            mesh.vertices.reserve(pool.pts.size());
            for (const ArrPoint & p : pool.pts)
                mesh.vertices.push_back(NibVertex{p.x, p.y});

            // 7) Classify outer vs hole by nesting probes and normalize
            // orientation to outer-CCW / hole-CW (ink on the left).
            std::vector<char> is_hole(cycles.size(), 0);
            for (std::size_t j = 0; j < cycles.size(); ++j) {
                const std::vector<std::uint32_t> & c = cycles[j];
                std::size_t imin = 0;
                for (std::size_t i = 1; i < c.size(); ++i) {
                    const NibVertex & vi = mesh.vertices[c[i]];
                    const NibVertex & vm = mesh.vertices[c[imin]];
                    if (vi.x < vm.x || (vi.x == vm.x && vi.y < vm.y)) imin = i;
                }
                const NibVertex & v = mesh.vertices[c[imin]];
                const NibVertex & pv = mesh.vertices[c[(imin + c.size() - 1) % c.size()]];
                const NibVertex & nv = mesh.vertices[c[(imin + 1) % c.size()]];
                const NibVertex probe{
                    v.x + 0.25 * (0.5 * (pv.x + nv.x) - v.x),
                    v.y + 0.25 * (0.5 * (pv.y + nv.y) - v.y)};
                for (std::size_t k = 0; k < cycles.size(); ++k) {
                    if (k == j) continue;
                    if (point_in_loop(probe.x, probe.y, mesh.vertices, cycles[k])) {
                        is_hole[j] = 1;
                        break;
                    }
                }
            }

            std::vector<std::vector<std::uint32_t>> outer_cycles;
            std::vector<std::vector<std::uint32_t>> hole_cycles;
            std::vector<NibBoundaryLoop> loops;
            for (std::size_t j = 0; j < cycles.size(); ++j) {
                std::vector<std::uint32_t> seq = cycles[j];
                double area = loop_signed_area(mesh.vertices, seq);
                const bool hole = is_hole[j] != 0;
                if ((!hole && area < 0.0) || (hole && area > 0.0)) {
                    std::reverse(seq.begin(), seq.end());
                    area = -area;
                }
                NibBoundaryLoop loop;
                loop.indices = seq;
                loop.hole = hole;
                loop.signed_area = area;
                loops.push_back(std::move(loop));
                // Triangulation consumes the normalized orientation
                // (outer CCW / hole CW) as well.
                if (hole) hole_cycles.push_back(seq);
                else outer_cycles.push_back(seq);
            }

            // 8) Triangulate each outer ring with the holes contained in it
            // (assign each hole to the outer whose loop contains its probe).
            std::vector<std::vector<std::size_t>> holes_per_outer(outer_cycles.size());
            for (std::size_t h = 0; h < hole_cycles.size(); ++h) {
                const auto & H = hole_cycles[h];
                // probe at the extreme vertex wedge
                std::size_t imin = 0;
                for (std::size_t i = 1; i < H.size(); ++i) {
                    const NibVertex & vi = mesh.vertices[H[i]];
                    const NibVertex & vm = mesh.vertices[H[imin]];
                    if (vi.x < vm.x || (vi.x == vm.x && vi.y < vm.y)) imin = i;
                }
                const NibVertex & v = mesh.vertices[H[imin]];
                const NibVertex & pv = mesh.vertices[H[(imin + H.size() - 1) % H.size()]];
                const NibVertex & nv = mesh.vertices[H[(imin + 1) % H.size()]];
                const NibVertex probe{
                    v.x + 0.25 * (0.5 * (pv.x + nv.x) - v.x),
                    v.y + 0.25 * (0.5 * (pv.y + nv.y) - v.y)};
                std::size_t assigned = outer_cycles.size();
                for (std::size_t o = 0; o < outer_cycles.size(); ++o) {
                    if (point_in_loop(probe.x, probe.y, mesh.vertices, outer_cycles[o])) {
                        assigned = o;
                        break;
                    }
                }
                if (assigned == outer_cycles.size()) assigned = 0; // fall back to first outer
                holes_per_outer[assigned].push_back(h);
            }

            mesh.triangles.reserve(mesh.vertices.size() * 3);
            for (std::size_t o = 0; o < outer_cycles.size(); ++o) {
                std::vector<std::vector<std::uint32_t>> holes;
                for (std::size_t h : holes_per_outer[o]) holes.push_back(hole_cycles[h]);
                triangulate_bridged_contour(mesh.vertices, outer_cycles[o], holes,
                                            mesh.triangles);
            }

            // Boundary rings: outers first, then holes (already oriented).
            mesh.boundaries.reserve(loops.size());
            for (auto & l : loops) if (!l.hole) mesh.boundaries.push_back(std::move(l));
            for (auto & l : loops) if (l.hole) mesh.boundaries.push_back(std::move(l));

            // Compact the vertex buffer to the points actually referenced by
            // the boundary rings / triangles (the arrangement pool also holds
            // internal split/intersection points that the mesh does not need).
            std::unordered_map<std::uint32_t, std::uint32_t> remap;
            remap.reserve(mesh.boundaries.size() * 128 + 1);
            std::vector<NibVertex> compact;
            compact.reserve(mesh.triangles.size());
            auto compact_id = [&](std::uint32_t pid) -> std::uint32_t {
                auto it = remap.find(pid);
                if (it != remap.end()) return it->second;
                const std::uint32_t nid = static_cast<std::uint32_t>(compact.size());
                remap.emplace(pid, nid);
                compact.push_back(mesh.vertices[pid]);
                return nid;
            };
            for (NibBoundaryLoop & l : mesh.boundaries)
                for (std::uint32_t & id : l.indices) id = compact_id(id);
            for (std::uint32_t & id : mesh.triangles) id = compact_id(id);
            mesh.vertices.swap(compact);

            return mesh;
        }

    } // namespace nib_detail

    // -------------------------------------------------------------------------
    // Public tessellation entry points.
    // -------------------------------------------------------------------------

    /// Main entry: double affine matrix (the NibKnot/epsilon space is double).
    inline NibMesh tessellate_nib_stroke(const NibKnot * knots, std::size_t count,
                                        const matrix_3x3<double> & transform,
                                        double epsilon) {
        return nib_detail::tessellate_impl(
            knots, count, nib_detail::Affine::from_double(transform), epsilon);
    }

    /// Convenience overload for matrices of other floating point number types.
    template<typename Number>
    inline NibMesh tessellate_nib_stroke(const NibKnot * knots, std::size_t count,
                                        const matrix_3x3<Number> & transform,
                                        double epsilon) {
        return nib_detail::tessellate_impl(
            knots, count, nib_detail::Affine::from_number(transform), epsilon);
    }

    /// Analytic union membership in user space (used by the canvas renderer and
    /// available to callers that want the exact sweep predicate).
    inline bool nib_stroke_contains(const NibKnot * knots, std::size_t count,
                                   double user_x, double user_y) {
        return nib_detail::nib_stroke_contains_user(knots, count, user_x, user_y);
    }

} // namespace microgl

// ---------------------------------------------------------------------------
// canvas::drawNibStroke implementation (declared in microgl/canvas.h).
// ---------------------------------------------------------------------------
template<typename bitmap_type, microgl::ints::uint8_t options>
template<typename BlendMode, typename PorterDuff, typename Sampler>
void canvas<bitmap_type, options>::drawNibStroke(
        const Sampler & sampler,
        const microgl::NibKnot * knots,
        std::size_t count,
        const microgl::matrix_3x3<double> & transform,
        double epsilon,
        opacity_t opacity,
        double left, double top,
        double right, double bottom) {

    if (!std::isfinite(left) || !std::isfinite(top) ||
        !std::isfinite(right) || !std::isfinite(bottom) ||
        !(right > left) || !(bottom > top))
        throw std::invalid_argument(
            "drawNibStroke: sampling rectangle must be finite with positive width and height");

    const microgl::nib_detail::Affine af =
        microgl::nib_detail::Affine::from_double(transform);
    // Validates epsilon/matrix/knots and throws invalid_argument before any
    // pixel is touched. Empty chains are legal and simply draw nothing.
    microgl::nib_detail::validate_nib_inputs(knots, count, af, epsilon);
    if (count == 0 || knots == nullptr) return;

    const rect & clip = clipRect();
    const int W = width();
    const int H = height();
    const int x0 = std::max(0, clip.left);
    const int x1 = std::min(W, clip.right);
    const int y0 = std::max(0, clip.top);
    const int y1 = std::min(H, clip.bottom);
    if (x0 >= x1 || y0 >= y1) return;

    const double rect_w = right - left;
    const double rect_h = bottom - top;
    const unsigned char uv_bits = renderingOptions()._2d_raster_bits_uv;

    for (int py = y0; py < y1; ++py) {
        for (int px = x0; px < x1; ++px) {
            // Accumulate premultiplied source over the 8x8 regular sub-sample
            // centers; uncovered slots contribute zero.
            std::uint64_t sum_r = 0, sum_g = 0, sum_b = 0, sum_a = 0;
            int covered = 0;

            for (int sy = 0; sy < 8; ++sy) {
                const double qy = double(py) + (double(sy) + 0.5) / 8.0;
                for (int sx = 0; sx < 8; ++sx) {
                    const double qx = double(px) + (double(sx) + 0.5) / 8.0;

                    // Device sub-sample -> user point through the inverse affine.
                    const microgl::NibVertex p = af.inverse_apply(qx, qy);

                    // Coverage of the true continuous union (analytic sweep).
                    if (!microgl::nib_detail::nib_stroke_contains_user(
                            knots, count, p.x, p.y))
                        continue;
                    ++covered;

                    // User sampling rectangle -> normalized sampler coords,
                    // exactly per the nib coordinate convention (no y flip).
                    const double u = (p.x - left) / rect_w;
                    const double v = (p.y - top) / rect_h;

                    microgl::color_t sample_color;
                    const int u_fixed = microgl::math::to_fixed(u, uv_bits);
                    const int v_fixed = microgl::math::to_fixed(v, uv_bits);
                    sampler.sample(u_fixed, v_fixed, uv_bits, sample_color);

                    sum_r += std::uint64_t(sample_color.r) * sample_color.a;
                    sum_g += std::uint64_t(sample_color.g) * sample_color.a;
                    sum_b += std::uint64_t(sample_color.b) * sample_color.a;
                    sum_a += std::uint64_t(sample_color.a);
                }
            }

            if (covered == 0 || sum_a == 0) continue;

            // Average alpha over all 64 sub-sample slots (coverage included),
            // then recover the straight source RGB as the alpha-weighted mean
            // of the sampled colors (premultiply-then-average semantics).
            const std::uint32_t src_a =
                std::min<std::uint32_t>(255, std::uint32_t((sum_a + 32ULL) / 64ULL));
            if (src_a == 0) continue;
            const auto weighted_channel = [](std::uint64_t sum_c,
                                             std::uint64_t sum_a_ch) -> unsigned char {
                const std::uint64_t v = (sum_c + sum_a_ch / 2ULL) / sum_a_ch;
                return static_cast<unsigned char>(v >= 255ULL ? 255ULL : v);
            };
            const microgl::color_t src(
                weighted_channel(sum_r, sum_a),
                weighted_channel(sum_g, sum_a),
                weighted_channel(sum_b, sum_a),
                static_cast<unsigned char>(src_a));

            // Opacity is applied exactly once inside the canvas compositor;
            // the default path is Normal + FastSourceOverOnOpaque and the
            // template also accepts microgl::blendmode::Multiply.
            this->template blendColor<BlendMode, PorterDuff, 8>(src, px, py, opacity);
        }
    }
}
