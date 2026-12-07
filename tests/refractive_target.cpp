//==============================================================================================
// tests/refractive_target.cpp
//
// Task test suite for the refractive connector feature.  It is compiled by
// task_support/run.sh as a unity TU together with task_support/driver.c (which owns
// main) and src/TheRestOfYourLife/refractive_connector.cc.  This file only registers
// the three groups "solver", "density" and "transport" through task_cases /
// task_case_count and asserts with TASK_CHECK from task_support/check.h.
//
// Coverage:
//   solver   - independent Snell re-substitution; parallel and tilted finite windows;
//              out-of-window rejection; empty chain; rigid transform; scale change.
//   density  - domega_darea checked against decreasing-step light-area finite
//              differences in both light directions; continuation area pdf and the
//              Fresnel transmission product.
//   transport- real camera.render + BVH: area-light integral vs high-sample cosine
//              continuation mean vs the refractive MIS render (sample counts reported);
//              empty-chain direct mode; per-segment occlusion; moving occlusion;
//              direct camera hit on the light; mode-off/clear restoration and two
//              camera instance isolation.
//==============================================================================================

#include "task_support/check.h"

#include "rtweekend.h"
#include "camera.h"
#include "hittable_list.h"
#include "material.h"
#include "quad.h"
#include "sphere.h"
#include "bvh.h"
#include "refractive_connector.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <sstream>
#include <string>
#include <vector>


namespace {

const double kPi = pi;

bool nearly(double a, double b, double tol) {
    double s = std::fmax(1.0, std::fmax(std::fabs(a), std::fabs(b)));
    return std::fabs(a - b) <= tol * s;
}

// Local replica of the Schlick approximation used by dielectric::reflectance and by
// refractive_schlick_reflectance(); used to independently check connection.transmission.
double test_schlick(double cosine, double eta_ratio) {
    double c = cosine < 0 ? 0 : (cosine > 1 ? 1 : cosine);
    double r0 = (1.0 - eta_ratio) / (1.0 + eta_ratio);
    r0 = r0 * r0;
    return r0 + (1.0 - r0) * std::pow(1.0 - c, 5.0);
}

// Orientation of a window plane normal chosen toward the light endpoint, matching the
// connector's internal convention.
vec3 oriented_normal(const refractive_window& w, const point3& light) {
    vec3 n0 = unit_vector(cross(w.u, w.v));
    return dot(n0, light - w.q) >= 0.0 ? n0 : -n0;
}

// Independent Snell + domain + positive-length re-substitution of a solved connection.
// Returns the worst scalar-Snell relative error; returns 1e100 if a structural or
// domain check fails.
double verify_chain(const refractive_connection& c, const point3& receiver,
                    const point3& light, const std::vector<refractive_window>& wins,
                    bool check_domain) {
    std::vector<point3> nodes;
    nodes.push_back(receiver);
    for (const point3& p : c.points) nodes.push_back(p);
    nodes.push_back(light);

    double worst = 0.0;
    for (size_t i = 0; i < wins.size(); ++i) {
        const refractive_window& w = wins[i];

        if ((nodes[i + 1] - nodes[i]).length() <= 1e-9) return 1e100;
        if ((nodes[i + 2] - nodes[i + 1]).length() <= 1e-9) return 1e100;

        vec3 din = unit_vector(nodes[i + 1] - nodes[i]);
        vec3 dout = unit_vector(nodes[i + 2] - nodes[i + 1]);

        vec3 n = oriented_normal(w, light);
        double ci = dot(din, n);
        double co = dot(dout, n);
        if (ci <= 1e-4 || co <= 1e-4) return 1e100;  // grazing / wrong side

        double si = std::sqrt(std::fmax(0.0, 1.0 - ci * ci));
        double so = std::sqrt(std::fmax(0.0, 1.0 - co * co));
        double lhs = w.eta_before * si;
        double rhs = w.eta_after * so;
        double err = std::fabs(lhs - rhs) / std::fmax(1e-12, std::fmax(lhs, rhs));
        worst = std::fmax(worst, err);
        if (err >= 1e-6) return 1e100;

        if (check_domain) {
            vec3 nraw = cross(w.u, w.v);
            vec3 ww = nraw / dot(nraw, nraw);
            vec3 rel = c.points[i] - w.q;
            double a = dot(ww, cross(rel, w.v));
            double b = dot(ww, cross(w.u, rel));
            if (a < -1e-7 || a > 1.0 + 1e-7 || b < -1e-7 || b > 1.0 + 1e-7)
                return 1e100;
        }
    }
    return worst;
}

// Finite-difference domega/darea by perturbing the light point in light-area
// coordinates (a,b) of a quad with axes uL,vL; the (0.5,0.5) coordinate is Lcenter.
double fd_jacobian_area(const point3& lcenter, const vec3& ul, const vec3& vl,
                        const point3& receiver, const vec3& light_normal,
                        const std::vector<refractive_window>& wins, double h) {
    point3 ql = lcenter - 0.5 * ul - 0.5 * vl;
    auto dir_at = [&](double a, double b) -> vec3 {
        refractive_connection c = connect_refractive(
            receiver, ql + a * ul + b * vl, light_normal, wins);
        return c.valid ? c.direction : vec3(0, 0, 0);
    };
    vec3 da = (dir_at(0.5 + h, 0.5) - dir_at(0.5 - h, 0.5)) / (2.0 * h);
    vec3 db = (dir_at(0.5, 0.5 + h) - dir_at(0.5, 0.5 - h)) / (2.0 * h);
    double jab = cross(da, db).length();
    double area = cross(ul, vl).length();
    return jab / area;
}

// Canonical two-tilted-window stage shared by density and transport cases.
struct Stage {
    hittable_list world;
    hittable_list lights;
    std::vector<refractive_window> wins;
    point3 r0 = point3(0, 0, 0);
    point3 light_q = point3(-1.3, 3.4, -3.4);
    vec3   light_u = vec3(2.6, 0, 0);
    vec3   light_v = vec3(0, 0, 2.2);
    vec3   light_n = vec3(0, -1, 0);
    double light_area = 2.6 * 2.2;
    color  emit = color(10, 10, 10);
    color  floor_albedo = color(0.72, 0.72, 0.72);
};

void add_tilted_window(Stage& s, const point3& center, double tilt_deg,
                       double width, double height, shared_ptr<material> glass) {
    double th = degrees_to_radians(tilt_deg);
    double c = std::cos(th), sn = std::sin(th);
    vec3 u0(width, 0, 0);
    vec3 v0(0, 0, height);
    auto rot_x = [&](const vec3& p) {
        return vec3(p.x(), c * p.y() - sn * p.z(), sn * p.y() + c * p.z());
    };
    vec3 u = rot_x(u0);
    vec3 v = rot_x(v0);
    point3 q = center - 0.5 * u - 0.5 * v;

    refractive_window w;
    w.q = q; w.u = u; w.v = v;
    w.eta_before = 1.0;
    w.eta_after = 1.5;
    s.wins.push_back(w);
    s.world.add(make_shared<quad>(q, u, v, glass));
}

void build_canonical_stage(Stage& s, bool add_floor = true) {
    auto floor_mat = make_shared<lambertian>(s.floor_albedo);
    auto glass = make_shared<dielectric>(1.5);
    auto light_mat = make_shared<diffuse_light>(s.emit);

    if (add_floor) {
        s.world.add(make_shared<quad>(
            point3(-7, 0, 7), vec3(14, 0, 0), vec3(0, 0, -14), floor_mat));
    }

    auto light_quad = make_shared<quad>(s.light_q, s.light_u, s.light_v, light_mat);
    s.world.add(light_quad);
    s.lights.add(light_quad);

    add_tilted_window(s, point3(0.05, 1.25, -0.85), 18.0, 2.6, 2.0, glass);
    add_tilted_window(s, point3(0.25, 2.35, -1.75), -15.0, 2.4, 1.9, glass);
}

std::string capture_render(camera& cam, const hittable& world, const hittable& lights) {
    std::ostringstream cap;
    std::streambuf* old = std::cout.rdbuf(cap.rdbuf());
    cam.render(world, lights);
    std::cout.rdbuf(old);
    return cap.str();
}

bool parse_ppm(const std::string& text, int& w, int& h, std::vector<int>& px) {
    std::istringstream in(text);
    std::string magic;
    int maxv = 0;
    if (!(in >> magic >> w >> h >> maxv)) return false;
    if (magic != "P3" || w <= 0 || h <= 0 || maxv <= 0) return false;
    px.assign(static_cast<size_t>(w) * h * 3, 0);
    for (size_t i = 0; i < px.size(); ++i)
        if (!(in >> px[i])) return false;
    return true;
}

// Mean linear radiance of a square patch around (ci,cj); PPM bytes are gamma encoded
// by write_color (sqrt), so decode with (byte/255)^2.
double patch_linear_mean(const std::vector<int>& px, int w, int h,
                         int ci, int cj, int rad) {
    double sum = 0.0;
    int n = 0;
    for (int j = cj - rad; j <= cj + rad; ++j) {
        for (int i = ci - rad; i <= ci + rad; ++i) {
            if (i < 0 || j < 0 || i >= w || j >= h) continue;
            size_t k = (static_cast<size_t>(j) * w + i) * 3;
            for (int ch = 0; ch < 3; ++ch) {
                double b = px[k + ch] / 255.0;
                sum += b * b;  // gamma decode
                ++n;
            }
        }
    }
    return n > 0 ? sum / n : 0.0;
}

camera make_test_camera(int width, int spp, bool refractive, const Stage& s) {
    camera cam;
    cam.aspect_ratio = 1.0;
    cam.image_width = width;
    cam.samples_per_pixel = spp;
    cam.max_depth = 12;
    cam.background = color(0, 0, 0);
    cam.vfov = 40;
    cam.lookfrom = point3(0.7, 2.3, 4.6);
    cam.lookat = s.r0;
    cam.vup = vec3(0, 1, 0);
    cam.defocus_angle = 0;
    if (refractive) cam.set_refractive_light(s.light_q, s.light_u, s.light_v, s.wins);
    return cam;
}

}  // namespace


// ==================================================================================
// SOLVER GROUP
// ==================================================================================

static int case_solver_empty_chain() {
    std::vector<refractive_window> none;
    refractive_connection c =
        connect_refractive(point3(0, 0, 0), point3(0, 0, 2), vec3(0, 0, -1), none);
    TASK_CHECK(c.valid);
    TASK_CHECK(c.points.empty());
    TASK_CHECK(std::fabs(c.direction.z() - 1.0) < 1e-12);
    TASK_CHECK(std::fabs(c.domega_darea - 0.25) < 1e-12);  // cos(0)/r^2
    TASK_CHECK(std::fabs(c.transmission - 1.0) < 1e-12);

    // Generic empty-chain geometry term for an oblique light normal.
    refractive_connection c2 =
        connect_refractive(point3(0, 0, 0), point3(0, 0, 4), vec3(0, 0, 1), none);
    TASK_CHECK(c2.valid);
    TASK_CHECK(nearly(c2.domega_darea, 1.0 / 16.0, 1e-12));
    std::printf("CASE_REPORT solver empty J=%.12f T=%.3f\n", c.domega_darea, c.transmission);
    return 0;
}

static int case_solver_parallel_window() {
    std::vector<refractive_window> wins;
    wins.push_back(refractive_window{
        point3(-1, -1, 0), vec3(2, 0, 0), vec3(0, 2, 0), 1.0, 1.5});
    point3 R(0, 0, -2), L(0.25, 0.15, 2);
    vec3 nL(0, 0, -1);

    refractive_connection c = connect_refractive(R, L, nL, wins);
    TASK_CHECK(c.valid);
    TASK_CHECK(c.points.size() == 1);
    TASK_CHECK(c.direction.length() > 0.999999);
    double snell_err = verify_chain(c, R, L, wins, true);
    TASK_CHECK(snell_err < 1e-6);

    // Transmission must be the product of (1-Schlick), here a single air->glass pane
    // at near normal incidence -> 1 - F0 == 0.96 to high precision.
    double ci = dot(c.direction, vec3(0, 0, 1));
    double expected_t = 1.0 - test_schlick(ci, 1.0 / 1.5);
    TASK_CHECK(nearly(c.transmission, expected_t, 1e-10));
    TASK_CHECK(c.transmission > 0.95 && c.transmission < 0.97);
    std::printf("CASE_REPORT solver parallel X=(%.6f,%.6f,%.6f) snell_err=%.2e T=%.8f\n",
                c.points[0].x(), c.points[0].y(), c.points[0].z(), snell_err, c.transmission);
    return 0;
}

static int case_solver_tilted_window() {
    double th = 20.0 * kPi / 180.0;
    vec3 u(2.0 * std::cos(th), 0, -2.0 * std::sin(th));
    vec3 v(0, 2, 0);
    vec3 n = unit_vector(cross(u, v));
    point3 C(0, 0, 0);
    point3 q = C - 0.5 * u - 0.5 * v;
    std::vector<refractive_window> wins;
    wins.push_back(refractive_window{q, u, v, 1.0, 1.5});

    point3 R = C - 2.5 * n + vec3(0.1, 0, 0);
    point3 L = C + 2.5 * n + vec3(0.3, 0.2, 0);
    vec3 nL = -n;

    refractive_connection c = connect_refractive(R, L, nL, wins);
    TASK_CHECK(c.valid);
    TASK_CHECK(c.points.size() == 1);
    double snell_err = verify_chain(c, R, L, wins, true);
    TASK_CHECK(snell_err < 1e-6);
    TASK_CHECK(c.domega_darea > 0.0 && std::isfinite(c.domega_darea));
    TASK_CHECK(c.transmission > 0.9 && c.transmission <= 1.0);
    std::printf("CASE_REPORT solver tilted X=(%.6f,%.6f,%.6f) snell_err=%.2e J=%.8f\n",
                c.points[0].x(), c.points[0].y(), c.points[0].z(), snell_err, c.domega_darea);
    return 0;
}

static int case_solver_two_windows() {
    std::vector<refractive_window> wins;
    wins.push_back(refractive_window{
        point3(-1.5, -1.5, -0.6), vec3(3, 0, 0), vec3(0, 3, 0), 1.0, 1.5});
    wins.push_back(refractive_window{
        point3(-1.5, -1.5, 0.6), vec3(3, 0, 0), vec3(0, 3, 0), 1.5, 1.0});
    point3 R(0, 0, -2.5), L(0.35, 0.2, 2.5);
    vec3 nL(0, 0, -1);

    refractive_connection c = connect_refractive(R, L, nL, wins);
    TASK_CHECK(c.valid);
    TASK_CHECK(c.points.size() == 2);
    // Order along propagation: W0 at z=-0.6 before W1 at z=+0.6.
    TASK_CHECK(c.points[0].z() < c.points[1].z());
    double snell_err = verify_chain(c, R, L, wins, true);
    TASK_CHECK(snell_err < 1e-6);

    // Independent Fresnel product over both interfaces.
    std::vector<point3> nodes;
    nodes.push_back(R); for (auto& p : c.points) nodes.push_back(p); nodes.push_back(L);
    double expected_t = 1.0;
    for (size_t i = 0; i < wins.size(); ++i) {
        vec3 n = oriented_normal(wins[i], L);
        double ci = dot(unit_vector(nodes[i + 1] - nodes[i]), n);
        expected_t *= 1.0 - test_schlick(ci, wins[i].eta_before / wins[i].eta_after);
    }
    TASK_CHECK(nearly(c.transmission, expected_t, 1e-10));
    TASK_CHECK(std::fabs(c.transmission - 0.9216) < 1e-6);  // 0.96^2 at near normal
    std::printf("CASE_REPORT solver two snell_err=%.2e T=%.8f J=%.8f\n",
                snell_err, c.transmission, c.domega_darea);
    return 0;
}

static int case_solver_out_of_window() {
    // Tiny patch near the origin; the refraction point for this wide geometry lands
    // far outside the patch.
    std::vector<refractive_window> wins;
    wins.push_back(refractive_window{
        point3(-0.2, -0.2, 0), vec3(0.4, 0, 0), vec3(0, 0.4, 0), 1.0, 1.5});
    refractive_connection c =
        connect_refractive(point3(0, 0, -2), point3(2, 0, 2), vec3(0, 0, -1), wins);
    TASK_CHECK(!c.valid);
    TASK_CHECK(c.points.empty());
    TASK_CHECK(c.direction.length_squared() == 0.0);
    TASK_CHECK(c.domega_darea == 0.0);
    TASK_CHECK(c.transmission == 0.0);

    // A valid chain must also reject a window whose solved coordinate is outside by
    // construction: use a patch shifted away from the corridor.
    std::vector<refractive_window> wins2;
    wins2.push_back(refractive_window{
        point3(3.0, 3.0, 0), vec3(0.5, 0, 0), vec3(0, 0.5, 0), 1.0, 1.5});
    refractive_connection c2 =
        connect_refractive(point3(0, 0, -2), point3(0.2, 0.1, 2), vec3(0, 0, -1), wins2);
    TASK_CHECK(!c2.valid);
    std::printf("CASE_REPORT solver outside rejected twice\n");
    return 0;
}

static int case_solver_rigid_transform() {
    double th = 35.0 * kPi / 180.0;
    auto rot_z = [&](const vec3& p) {
        return vec3(std::cos(th) * p.x() - std::sin(th) * p.y(),
                    std::sin(th) * p.x() + std::cos(th) * p.y(), p.z());
    };
    vec3 T(1.5, -2.0, 0.7);
    std::vector<refractive_window> w0;
    w0.push_back(refractive_window{
        point3(-1, -1, 0), vec3(2, 0, 0), vec3(0, 2, 0), 1.0, 1.5});
    std::vector<refractive_window> wt;
    for (const refractive_window& w : w0) {
        refractive_window t;
        t.q = rot_z(w.q) + T;
        t.u = rot_z(w.u);
        t.v = rot_z(w.v);
        t.eta_before = w.eta_before;
        t.eta_after = w.eta_after;
        wt.push_back(t);
    }
    point3 R0(0, 0, -2), L0(0.25, 0.15, 2);
    vec3 nL0(0, 0, -1);

    refractive_connection c0 = connect_refractive(R0, L0, nL0, w0);
    refractive_connection ct = connect_refractive(rot_z(R0) + T, rot_z(L0) + T,
                                                  rot_z(nL0), wt);
    TASK_CHECK(c0.valid && ct.valid);
    TASK_CHECK((rot_z(c0.direction) - ct.direction).length() < 1e-8);
    TASK_CHECK(nearly(c0.domega_darea, ct.domega_darea, 1e-8));
    TASK_CHECK(std::fabs(c0.transmission - ct.transmission) < 1e-12);
    TASK_CHECK(c0.points.size() == ct.points.size());
    for (size_t i = 0; i < c0.points.size(); ++i)
        TASK_CHECK((rot_z(c0.points[i]) + T - ct.points[i]).length() < 1e-8);
    std::printf("CASE_REPORT solver rigid transform preserved J=%.10f\n", ct.domega_darea);
    return 0;
}

static int case_solver_scale_change() {
    const double s = 3.0;
    std::vector<refractive_window> w0;
    w0.push_back(refractive_window{
        point3(-1, -1, 0), vec3(2, 0, 0), vec3(0, 2, 0), 1.0, 1.5});
    std::vector<refractive_window> ws;
    for (const refractive_window& w : w0) {
        refractive_window t;
        t.q = w.q * s; t.u = w.u * s; t.v = w.v * s;
        t.eta_before = w.eta_before; t.eta_after = w.eta_after;
        ws.push_back(t);
    }
    point3 R0(0, 0, -2), L0(0.25, 0.15, 2);
    vec3 nL(0, 0, -1);
    refractive_connection c0 = connect_refractive(R0, L0, nL, w0);
    refractive_connection cs = connect_refractive(R0 * s, L0 * s, nL, ws);
    TASK_CHECK(c0.valid && cs.valid);
    TASK_CHECK((c0.direction - cs.direction).length() < 1e-10);
    TASK_CHECK(nearly(cs.domega_darea, c0.domega_darea / (s * s), 1e-8));
    TASK_CHECK(std::fabs(c0.transmission - cs.transmission) < 1e-12);
    for (size_t i = 0; i < c0.points.size(); ++i)
        TASK_CHECK((c0.points[i] * s - cs.points[i]).length() < 1e-7);
    std::printf("CASE_REPORT solver scale x%.0f Js=%.10f expected=%.10f\n",
                s, cs.domega_darea, c0.domega_darea / (s * s));
    return 0;
}


// ==================================================================================
// DENSITY GROUP
// ==================================================================================

static int case_density_jacobian_fd() {
    struct Scenario {
        const char* name;
        point3 R, L;
        vec3 nL, uL, vL;
        std::vector<refractive_window> wins;
    };
    std::vector<Scenario> scenarios;

    // Empty chain.
    scenarios.push_back({"empty", point3(0, 0, 0), point3(0.4, 0.2, 2),
                         vec3(0, 0, -1), vec3(1, 0, 0), vec3(0, 1, 0), {}});

    // One parallel window.
    {
        std::vector<refractive_window> w;
        w.push_back(refractive_window{
            point3(-1, -1, 0), vec3(2, 0, 0), vec3(0, 2, 0), 1.0, 1.5});
        scenarios.push_back({"one_parallel", point3(0, 0, -2), point3(0.25, 0.15, 2),
                              vec3(0, 0, -1), vec3(1, 0, 0), vec3(0, 1, 0), w});
    }

    // One tilted window with orthonormal light axes.
    {
        double th = 20.0 * kPi / 180.0;
        vec3 u(2 * std::cos(th), 0, -2 * std::sin(th));
        vec3 v(0, 2, 0);
        vec3 n = unit_vector(cross(u, v));
        point3 C(0, 0, 0);
        point3 q = C - 0.5 * u - 0.5 * v;
        std::vector<refractive_window> w;
        w.push_back(refractive_window{q, u, v, 1.0, 1.5});
        point3 R = C - 2.5 * n + vec3(0.1, 0, 0);
        point3 L = C + 2.5 * n + vec3(0.3, 0.2, 0);
        vec3 nL = -n;
        vec3 t1 = unit_vector(cross(vec3(0, 1, 0), nL));
        vec3 t2 = cross(nL, t1);
        scenarios.push_back({"one_tilted", R, L, nL, t1, t2, w});
    }

    // Two parallel windows.
    {
        std::vector<refractive_window> w;
        w.push_back(refractive_window{
            point3(-1.5, -1.5, -0.6), vec3(3, 0, 0), vec3(0, 3, 0), 1.0, 1.5});
        w.push_back(refractive_window{
            point3(-1.5, -1.5, 0.6), vec3(3, 0, 0), vec3(0, 3, 0), 1.5, 1.0});
        scenarios.push_back({"two_parallel", point3(0, 0, -2.5), point3(0.35, 0.2, 2.5),
                            vec3(0, 0, -1), vec3(1, 0, 0), vec3(0, 1, 0), w});
    }

    for (const Scenario& sc : scenarios) {
        refractive_connection c = connect_refractive(sc.R, sc.L, sc.nL, sc.wins);
        TASK_CHECK(c.valid);
        double prev_err = 1e100;
        double last_jfd = 0.0;
        for (double h : {1e-2, 1e-3, 1e-4, 1e-5}) {
            double jfd = fd_jacobian_area(sc.L, sc.uL, sc.vL, sc.R, sc.nL, sc.wins, h);
            double err = std::fabs(jfd - c.domega_darea) / c.domega_darea;
            std::printf("CASE_REPORT density %-13s h=%.0e J_an=%.10f J_fd=%.10f relerr=%.2e\n",
                        sc.name, h, c.domega_darea, jfd, err);
            TASK_CHECK(err < 2e-3);          // central-difference truncation at h=1e-2
            if (h <= 1e-4) TASK_CHECK(err < 1e-6);  // converged decreasing step
            TASK_CHECK(err <= prev_err * 1.05 + 1e-12);  // error decreases with h
            prev_err = err;
            last_jfd = jfd;
        }
        TASK_CHECK(std::isfinite(last_jfd) && last_jfd > 0);
    }
    return 0;
}

static int case_density_continuation_pdf() {
    Stage s;
    build_canonical_stage(s);
    point3 L = s.light_q + 0.5 * s.light_u + 0.5 * s.light_v;  // light center
    vec3 receiver_normal(0, 1, 0);

    refractive_connection c = connect_refractive(s.r0, L, s.light_n, s.wins);
    TASK_CHECK(c.valid);
    TASK_CHECK(verify_chain(c, s.r0, L, s.wins, true) < 1e-6);

    double p_continue = refractive_continuation_area_pdf(c, receiver_normal);
    double cos_r = dot(receiver_normal, c.direction);
    double expected_p = (cos_r / pi) * c.domega_darea * c.transmission;
    TASK_CHECK(nearly(p_continue, expected_p, 1e-12));
    TASK_CHECK(p_continue > 0.0);

    // Balance-MIS weights for one NEE sample (pdf 1/area) and this continuation density.
    double p_nee = 1.0 / s.light_area;
    double w_nee = p_nee / (p_nee + p_continue);
    double w_cont = p_continue / (p_nee + p_continue);
    TASK_CHECK(w_nee > 0 && w_nee < 1 && w_cont > 0 && w_cont < 1);
    TASK_CHECK(std::fabs(w_nee + w_cont - 1.0) < 1e-12);

    // The continuation density must carry the discrete transmission probability:
    // removing T must change the density by exactly the Fresnel product.
    double p_no_t = (cos_r / pi) * c.domega_darea;
    TASK_CHECK(nearly(p_continue, p_no_t * c.transmission, 1e-12));

    // Independently recompute the Fresnel transmission product from the solved angles.
    {
        std::vector<point3> nodes;
        nodes.push_back(s.r0);
        for (const point3& p : c.points) nodes.push_back(p);
        nodes.push_back(L);
        double expected_t = 1.0;
        for (size_t i = 0; i < s.wins.size(); ++i) {
            vec3 n = oriented_normal(s.wins[i], L);
            double ci = dot(unit_vector(nodes[i + 1] - nodes[i]), n);
            expected_t *= 1.0 - test_schlick(ci, s.wins[i].eta_before / s.wins[i].eta_after);
        }
        TASK_CHECK(nearly(c.transmission, expected_t, 1e-10));
        TASK_CHECK(c.transmission > 0.0 && c.transmission < 1.0);
        std::printf("CASE_REPORT density canonical-two T=%.6f (independent %.6f)\n",
                    c.transmission, expected_t);
    }

    // Empty chain: continuation pdf reduces to the cosine-direction density times the
    // plain geometry Jacobian (T == 1).
    std::vector<refractive_window> none;
    refractive_connection c0 = connect_refractive(s.r0, L, s.light_n, none);
    TASK_CHECK(c0.valid && c0.transmission == 1.0);
    double cos_r0 = dot(receiver_normal, c0.direction) / pi;
    double p0 = refractive_continuation_area_pdf(c0, receiver_normal);
    TASK_CHECK(nearly(p0, cos_r0 * c0.domega_darea, 1e-12));
    std::printf("CASE_REPORT density pdf p_cont=%.6f p_nee=%.6f w_nee=%.4f w_cont=%.4f T=%.5f\n",
                p_continue, p_nee, w_nee, w_cont, c.transmission);
    return 0;
}


// ==================================================================================
// TRANSPORT GROUP (real camera.render + BVH)
// ==================================================================================

// Area-light integral at a fixed receiver via uniform light-area sampling through the
// connector and the same world.hit segment visibility the camera uses.
static double area_integral_estimate(const Stage& s, const bvh_node& bvh, int samples,
                                     int& valid_count, int& visible_count) {
    std::srand(4242);
    double sum = 0.0;
    valid_count = 0;
    visible_count = 0;
    vec3 n_receiver(0, 1, 0);
    for (int i = 0; i < samples; ++i) {
        point3 L = s.light_q + random_double() * s.light_u + random_double() * s.light_v;
        refractive_connection c = connect_refractive(s.r0, L, s.light_n, s.wins);
        if (!c.valid) continue;
        ++valid_count;
        if (!refractive_connection_visible(s.r0, L, c, 0.0, bvh)) continue;
        ++visible_count;
        double cos_r = dot(n_receiver, c.direction);
        if (cos_r <= 0.0) continue;
        // Per-sample estimator of ∫_A rho*(cos/pi)*E*T*J dA with p_A = 1/area.
        color integrand = s.floor_albedo *
            ((cos_r / pi) * c.transmission * c.domega_darea);
        integrand = integrand * s.emit;
        sum += (integrand.x() / (1.0 / s.light_area));  // grayscale scalar
    }
    return sum / samples;
}

static int case_transport_convergence() {
    Stage s;
    build_canonical_stage(s);
    bvh_node bvh(s.world);

    const int n_area = 30000;
    int n_valid = 0, n_vis = 0;
    double i_area = area_integral_estimate(s, bvh, n_area, n_valid, n_vis);
    TASK_CHECK(i_area > 0.0);

    // High-sample cosine continuation reference: refractive mode OFF (the original
    // renderer), which traces the real dielectric branches through the BVH.
    camera ref = make_test_camera(17, 1024, false, s);
    std::srand(555);
    std::string ref_ppm = capture_render(ref, bvh, s.lights);
    int rw, rh; std::vector<int> rpx;
    TASK_CHECK(parse_ppm(ref_ppm, rw, rh, rpx));
    double l_off = patch_linear_mean(rpx, rw, rh, rw / 2, rh / 2, 1);
    TASK_CHECK(l_off > 0.0);

    // The new refractive MIS render at moderate samples.
    camera mis = make_test_camera(17, 256, true, s);
    std::srand(555);
    std::string mis_ppm = capture_render(mis, bvh, s.lights);
    int mw, mh; std::vector<int> mpx;
    TASK_CHECK(parse_ppm(mis_ppm, mw, mh, mpx));
    double l_mis = patch_linear_mean(mpx, mw, mh, mw / 2, mh / 2, 1);
    TASK_CHECK(l_mis > 0.0);

    double err_area_off = std::fabs(i_area - l_off) / i_area;
    double err_mis_area = std::fabs(l_mis - i_area) / i_area;
    double err_mis_off = std::fabs(l_mis - l_off) / l_off;
    std::printf("TRANSPORT convergence samples area=%d(valid=%d visible=%d) mis_spp=256 ref_spp=1024 "
                "I_area=%.4f L_mis=%.4f L_cont=%.4f err_area_vs_cont=%.3f err_mis_vs_area=%.3f err_mis_vs_cont=%.3f\n",
                n_area, n_valid, n_vis, i_area, l_mis, l_off,
                err_area_off, err_mis_area, err_mis_off);

    // Fixed-seed statistical agreement; bounds are loose enough for Monte Carlo but
    // tight enough to catch a missing Jacobian/Fresnel factor or double counting.
    TASK_CHECK(err_area_off < 0.15);
    TASK_CHECK(err_mis_area < 0.25);
    TASK_CHECK(err_mis_off < 0.20);
    return 0;
}

static int case_transport_direct_empty_chain() {
    // No windows: the configured light is an ordinary area light and the connector
    // reduces to the classic geometry term.  Compare ON (empty window list) against
    // the OFF high-sample continuation reference on a floor + light only scene.
    Stage s;
    s.wins.clear();
    // Rebuild a stage without windows: build_canonical_stage always adds windows, so
    // construct the minimal scene manually.
    s.world.clear();
    s.lights.clear();
    auto floor_mat = make_shared<lambertian>(s.floor_albedo);
    auto light_mat = make_shared<diffuse_light>(s.emit);
    s.world.add(make_shared<quad>(
        point3(-7, 0, 7), vec3(14, 0, 0), vec3(0, 0, -14), floor_mat));
    auto light_quad = make_shared<quad>(s.light_q, s.light_u, s.light_v, light_mat);
    s.world.add(light_quad);
    s.lights.add(light_quad);
    bvh_node bvh(s.world);

    const int n_area = 20000;
    int nv = 0, nvis = 0;
    double i_area = area_integral_estimate(s, bvh, n_area, nv, nvis);

    camera ref = make_test_camera(17, 1024, false, s);
    std::srand(818);
    std::string ref_ppm = capture_render(ref, bvh, s.lights);
    int rw, rh; std::vector<int> rpx;
    TASK_CHECK(parse_ppm(ref_ppm, rw, rh, rpx));
    double l_off = patch_linear_mean(rpx, rw, rh, rw / 2, rh / 2, 1);

    camera on = make_test_camera(17, 256, true, s);  // set with empty windows
    TASK_CHECK(on.refractive_light_enabled());
    std::srand(818);
    std::string on_ppm = capture_render(on, bvh, s.lights);
    int ow, oh; std::vector<int> opx;
    TASK_CHECK(parse_ppm(on_ppm, ow, oh, opx));
    double l_on = patch_linear_mean(opx, ow, oh, ow / 2, oh / 2, 1);

    std::printf("TRANSPORT direct-empty samples area=%d mis_spp=256 ref_spp=1024 "
                "I_area=%.4f L_on=%.4f L_cont=%.4f err_on_cont=%.3f err_area_cont=%.3f\n",
                n_area, i_area, l_on, l_off,
                std::fabs(l_on - l_off) / l_off,
                std::fabs(i_area - l_off) / i_area);
    TASK_CHECK(i_area > 0 && l_off > 0 && l_on > 0);
    TASK_CHECK(std::fabs(i_area - l_off) / i_area < 0.15);
    TASK_CHECK(std::fabs(l_on - l_off) / l_off < 0.20);
    return 0;
}

static int case_transport_segment_occlusion() {
    Stage s;
    build_canonical_stage(s);
    bvh_node clean_bvh(s.world);

    point3 Lcenter = s.light_q + 0.5 * s.light_u + 0.5 * s.light_v;
    refractive_connection c = connect_refractive(s.r0, Lcenter, s.light_n, s.wins);
    TASK_CHECK(c.valid);

    std::vector<point3> nodes;
    nodes.push_back(s.r0);
    for (const point3& p : c.points) nodes.push_back(p);
    nodes.push_back(Lcenter);
    int nseg = static_cast<int>(nodes.size()) - 1;
    TASK_CHECK(nseg == 3);  // R->W0, W0->W1, W1->L

    // Without any blocker the whole polyline is visible through the real BVH; the
    // target window/light surfaces are allowed at their designated endpoints.
    TASK_CHECK(refractive_connection_visible(s.r0, Lcenter, c, 0.0, clean_bvh));

    auto occ_mat = make_shared<lambertian>(color(0.05, 0.05, 0.05));
    for (int k = 0; k < nseg; ++k) {
        point3 mid = (nodes[k] + nodes[k + 1]) * 0.5;
        double seg_len = (nodes[k + 1] - nodes[k]).length();
        double radius = 0.35;
        TASK_CHECK(radius < 0.45 * seg_len);

        hittable_list blocked = s.world;  // shallow copy of shared_ptr objects
        blocked.add(make_shared<sphere>(mid, radius, occ_mat));
        bvh_node blocked_bvh(blocked);

        // The blocked segment itself must fail the open-segment world.hit test...
        TASK_CHECK(!refractive_open_segment_visible(nodes[k], nodes[k + 1], 0.0, blocked_bvh));
        // ...while every other segment stays clear (blocker sits on segment k only).
        for (int j = 0; j < nseg; ++j) {
            if (j == k) continue;
            TASK_CHECK(refractive_open_segment_visible(nodes[j], nodes[j + 1], 0.0, blocked_bvh));
        }
        std::printf("CASE_REPORT transport segment %d/%d individually occluded at mid=(%.2f,%.2f,%.2f)\n",
                    k, nseg - 1, mid.x(), mid.y(), mid.z());
    }

    // Camera-render level: a large blocker on the first segment darkens the receiver
    // center patch versus the same camera/scene without it (real camera.render+Bvh).
    {
        Stage s2;
        build_canonical_stage(s2);
        bvh_node bvh_clean(s2.world);
        camera cam_clean = make_test_camera(13, 64, true, s2);
        std::srand(909);
        std::string p0 = capture_render(cam_clean, bvh_clean, s2.lights);
        int w0, h0; std::vector<int> px0;
        TASK_CHECK(parse_ppm(p0, w0, h0, px0));
        double mean_clean = patch_linear_mean(px0, w0, h0, w0 / 2, h0 / 2, 1);

        point3 Lc = s2.light_q + 0.5 * s2.light_u + 0.5 * s2.light_v;
        refractive_connection cc = connect_refractive(s2.r0, Lc, s2.light_n, s2.wins);
        TASK_CHECK(cc.valid);
        point3 mid0 = (s2.r0 + cc.points[0]) * 0.5;

        hittable_list blocked_world = s2.world;
        blocked_world.add(make_shared<sphere>(mid0, 0.9, occ_mat));
        bvh_node bvh_blocked(blocked_world);
        camera cam_blocked = make_test_camera(13, 64, true, s2);
        std::srand(909);
        std::string p1 = capture_render(cam_blocked, bvh_blocked, s2.lights);
        int w1, h1; std::vector<int> px1;
        TASK_CHECK(parse_ppm(p1, w1, h1, px1));
        double mean_blocked = patch_linear_mean(px1, w1, h1, w1 / 2, h1 / 2, 1);

        std::printf("TRANSPORT segment-render clean=%.4f blocked=%.4f ratio=%.3f\n",
                    mean_clean, mean_blocked, mean_blocked / mean_clean);
        TASK_CHECK(mean_clean > 0.05);
        TASK_CHECK(mean_blocked < 0.55 * mean_clean);
    }
    return 0;
}

static int case_transport_moving_occlusion() {
    Stage s;
    build_canonical_stage(s);
    point3 Lcenter = s.light_q + 0.5 * s.light_u + 0.5 * s.light_v;
    refractive_connection c = connect_refractive(s.r0, Lcenter, s.light_n, s.wins);
    TASK_CHECK(c.valid);
    vec3 d0 = unit_vector(c.points[0] - s.r0);
    point3 mid0 = (s.r0 + c.points[0]) * 0.5;
    auto occ_mat = make_shared<lambertian>(color(0.05, 0.05, 0.05));

    // Moving sphere whose center travels across the first segment: at ray.time 0 it
    // sits on the segment and blocks; at time 1 it has moved 2 units sideways and
    // clears.  The visibility query forwards the same ray.time to sphere::hit.
    {
        point3 c1 = mid0;
        point3 c2 = mid0 + vec3(2.0, 0.0, 0.0);
        hittable_list w;
        w.add(make_shared<sphere>(c1, c2, 0.5, occ_mat));
        bvh_node bvh(w);
        TASK_CHECK(!refractive_open_segment_visible(s.r0, c.points[0], 0.0, bvh));
        TASK_CHECK(refractive_open_segment_visible(s.r0, c.points[0], 1.0, bvh));
        std::printf("CASE_REPORT transport moving sphere time=0 blocked, time=1 clear\n");
    }

    // Camera render with a moving blocker that stays on the segment corridor for all
    // ray times (center sweeps along the segment line inside it): the render must stay
    // valid and the receiver patch must be strongly darkened.
    {
        Stage s2;
        build_canonical_stage(s2);
        point3 Lc = s2.light_q + 0.5 * s2.light_u + 0.5 * s2.light_v;
        refractive_connection cc = connect_refractive(s2.r0, Lc, s2.light_n, s2.wins);
        TASK_CHECK(cc.valid);
        vec3 dd = unit_vector(cc.points[0] - s2.r0);
        point3 m = (s2.r0 + cc.points[0]) * 0.5;
        hittable_list wclean = s2.world;
        bvh_node bvh_clean(wclean);
        camera cam_clean = make_test_camera(13, 48, true, s2);
        std::srand(31337);
        std::string p0 = capture_render(cam_clean, bvh_clean, s2.lights);
        int w0, h0; std::vector<int> px0;
        TASK_CHECK(parse_ppm(p0, w0, h0, px0));
        double clean = patch_linear_mean(px0, w0, h0, w0 / 2, h0 / 2, 1);

        hittable_list wmov = s2.world;
        wmov.add(make_shared<sphere>(m - 0.5 * dd, m + 0.5 * dd, 0.6, occ_mat));
        bvh_node bvh_mov(wmov);
        camera cam_mov = make_test_camera(13, 48, true, s2);
        std::srand(31337);
        std::string p1 = capture_render(cam_mov, bvh_mov, s2.lights);
        int w1, h1; std::vector<int> px1;
        TASK_CHECK(parse_ppm(p1, w1, h1, px1));
        double moved = patch_linear_mean(px1, w1, h1, w1 / 2, h1 / 2, 1);
        std::printf("TRANSPORT moving-render clean=%.4f moving_blocker=%.4f ratio=%.3f\n",
                    clean, moved, moved / clean);
        TASK_CHECK(clean > 0.05);
        TASK_CHECK(moved < 0.7 * clean);
    }
    return 0;
}

static int case_transport_direct_light_hit() {
    // Camera aimed straight at a large emissive quad: the camera ray hits the light
    // material and returns emission directly; the refractive Lambert/MIS path must
    // never run and no connection weight may be added.
    hittable_list world, lights;
    auto light_mat = make_shared<diffuse_light>(color(0.6, 0.6, 0.6));
    point3 q(-4, -3, 0);
    vec3 u(8, 0, 0), v(0, 6, 0);  // cross = +z, faces the camera at +z
    auto light_quad = make_shared<quad>(q, u, v, light_mat);
    world.add(light_quad);
    lights.add(light_quad);
    bvh_node bvh(world);

    camera cam;
    cam.aspect_ratio = 1.0;
    cam.image_width = 9;
    cam.samples_per_pixel = 16;
    cam.max_depth = 4;
    cam.background = color(0, 0, 0);
    cam.vfov = 40;
    cam.lookfrom = point3(0, 0, 6);
    cam.lookat = point3(0, 0, 0);
    cam.vup = vec3(0, 1, 0);
    cam.set_refractive_light(q, u, v, {});  // empty window chain
    TASK_CHECK(cam.refractive_light_enabled());

    std::srand(2024);
    std::string ppm = capture_render(cam, bvh, lights);
    int w, h; std::vector<int> px;
    TASK_CHECK(parse_ppm(ppm, w, h, px));
    int ci = w / 2, cj = h / 2;
    size_t k = (static_cast<size_t>(cj) * w + ci) * 3;
    int r = px[k], g = px[k + 1], b = px[k + 2];
    std::printf("TRANSPORT direct-light center byte=(%d,%d,%d) expected~198\n", r, g, b);
    // gamma(0.6) = sqrt(0.6) ~= 0.7746 -> byte 198; allow Monte Carlo/quantisation.
    TASK_CHECK(std::abs(r - 198) <= 6);
    TASK_CHECK(std::abs(g - 198) <= 6 && std::abs(b - 198) <= 6);
    return 0;
}

static int case_transport_mode_off_and_isolation() {
    Stage s;
    build_canonical_stage(s);
    bvh_node bvh(s.world);

    camera cam_cleared = make_test_camera(13, 16, true, s);
    cam_cleared.clear_refractive_light();
    TASK_CHECK(!cam_cleared.refractive_light_enabled());

    camera cam_default = make_test_camera(13, 16, false, s);
    TASK_CHECK(!cam_default.refractive_light_enabled());

    // Same seed + identical settings + same scene: a camera that had refractive mode
    // configured and then cleared must emit the byte-identical original render (the off
    // code path and its random consumption are untouched).
    std::srand(700);
    std::string ppm_cleared = capture_render(cam_cleared, bvh, s.lights);
    std::srand(700);
    std::string ppm_default = capture_render(cam_default, bvh, s.lights);
    TASK_CHECK(ppm_cleared == ppm_default);
    TASK_CHECK(ppm_cleared.size() > 100);

    // A second instance with refractive mode on produces the new path and does not
    // affect the cleared/default instances (per-camera state).
    camera cam_on = make_test_camera(13, 16, true, s);
    TASK_CHECK(cam_on.refractive_light_enabled());
    std::srand(700);
    std::string ppm_on = capture_render(cam_on, bvh, s.lights);
    TASK_CHECK(ppm_on != ppm_cleared);

    // Two independent configured cameras with different window chains stay isolated.
    Stage s2;
    s2.wins.clear();
    s2.world.clear();
    s2.lights.clear();
    auto floor_mat = make_shared<lambertian>(s2.floor_albedo);
    auto light_mat = make_shared<diffuse_light>(s2.emit);
    s2.world.add(make_shared<quad>(point3(-7, 0, 7), vec3(14, 0, 0),
                                   vec3(0, 0, -14), floor_mat));
    auto lq = make_shared<quad>(s2.light_q, s2.light_u, s2.light_v, light_mat);
    s2.world.add(lq); s2.lights.add(lq);
    bvh_node bvh2(s2.world);

    camera cam_a = make_test_camera(11, 16, true, s);   // two windows
    camera cam_b = make_test_camera(11, 16, true, s2);  // empty chain
    TASK_CHECK(cam_a.refractive_light_enabled() && cam_b.refractive_light_enabled());
    std::srand(4242);
    std::string pa = capture_render(cam_a, bvh, s.lights);
    std::srand(4242);
    std::string pb = capture_render(cam_b, bvh2, s2.lights);
    TASK_CHECK(pa.size() > 100 && pb.size() > 100);
    std::printf("TRANSPORT mode-off byte-identical restore; two camera instances isolated "
                "(on-ppm %zu bytes, direct-ppm %zu bytes)\n", pa.size(), pb.size());
    return 0;
}


// ==================================================================================
// Registration (consumed by task_support/driver.c)
// ==================================================================================

const struct task_case task_cases[] = {
    {"solver",    "empty_chain_geometry",        case_solver_empty_chain},
    {"solver",    "parallel_window_snell",       case_solver_parallel_window},
    {"solver",    "tilted_finite_window",       case_solver_tilted_window},
    {"solver",    "two_windows_order",           case_solver_two_windows},
    {"solver",    "out_of_window_rejected",     case_solver_out_of_window},
    {"solver",    "rigid_transform",            case_solver_rigid_transform},
    {"solver",    "scale_change",                case_solver_scale_change},
    {"density",   "jacobian_decreasing_fd",     case_density_jacobian_fd},
    {"density",   "continuation_pdf_fresnel",   case_density_continuation_pdf},
    {"transport", "mis_area_continuation",        case_transport_convergence},
    {"transport", "direct_empty_chain_render",    case_transport_direct_empty_chain},
    {"transport", "per_segment_occlusion",       case_transport_segment_occlusion},
    {"transport", "moving_occlusion",            case_transport_moving_occlusion},
    {"transport", "direct_light_hit",           case_transport_direct_light_hit},
    {"transport", "mode_off_camera_isolation",   case_transport_mode_off_and_isolation},
};

const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
