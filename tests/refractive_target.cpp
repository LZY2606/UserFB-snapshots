// Tests for the refractive connection sampler (src/TheRestOfYourLife/refractive_connector.h)
// and the camera's refractive-connection next-event estimation mode. Cases are registered
// through task_support/check.h; main() lives in task_support/driver.c.

#include "task_support/check.h"

#include "rtweekend.h"
#include "refractive_connector.h"
#include "camera.h"
#include "hittable_list.h"
#include "material.h"
#include "quad.h"
#include "sphere.h"
#include "bvh.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <sstream>
#include <string>
#include <vector>


namespace {

// ---------------------------------------------------------------------------
// Generic helpers
// ---------------------------------------------------------------------------

refractive_window make_window(const point3& center, const vec3& u, const vec3& v,
                              double eta_before, double eta_after) {
    refractive_window w;
    w.q = center - 0.5*u - 0.5*v;
    w.u = u;
    w.v = v;
    w.eta_before = eta_before;
    w.eta_after = eta_after;
    return w;
}

bool vec_near(const vec3& a, const vec3& b, double tol) {
    return (a - b).length() < tol;
}

double schlick(double cosine, double eta_ratio) {
    double r0 = (1.0 - eta_ratio) / (1.0 + eta_ratio);
    r0 *= r0;
    return r0 + (1.0 - r0) * std::pow(1.0 - cosine, 5);
}

vec3 test_any_perp(const vec3& v) {
    vec3 a = (std::fabs(v.x()) < 0.9) ? vec3(1,0,0) : vec3(0,1,0);
    return unit_vector(cross(v, a));
}

void window_ab(const refractive_window& w, const point3& p, double& a, double& b) {
    vec3 pq = p - w.q;
    double guu = dot(w.u, w.u), guv = dot(w.u, w.v), gvv = dot(w.v, w.v);
    double det = guu*gvv - guv*guv;
    double ra = dot(pq, w.u), rb = dot(pq, w.v);
    a = (ra*gvv - rb*guv) / det;
    b = (rb*guu - ra*guv) / det;
}

// Independent re-substitution of a solved connection: walks the polyline and verifies unit
// directions, positive segment lengths, window plane/domain membership, Snell's law per
// window (twice: tangential-eta balance and vec3::refract agreement).
int check_connection(const refractive_connection& c, const point3& receiver,
                     const point3& light, const std::vector<refractive_window>& ws) {
    TASK_CHECK(c.valid);
    TASK_CHECK(c.points.size() == ws.size());
    TASK_CHECK(std::fabs(c.direction.length() - 1.0) < 1e-12);
    TASK_CHECK(c.domega_darea > 0.0);
    TASK_CHECK(c.transmission > 0.0 && c.transmission <= 1.0);

    point3 prev = receiver;
    vec3 dprev = c.direction;
    for (size_t i = 0; i < ws.size(); i++) {
        const point3& p = c.points[i];
        vec3 n = unit_vector(cross(ws[i].u, ws[i].v));
        TASK_CHECK(std::fabs(dot(p - ws[i].q, n)) < 1e-9);
        double a, b;
        window_ab(ws[i], p, a, b);
        TASK_CHECK(a >= -1e-9 && a <= 1.0 + 1e-9);
        TASK_CHECK(b >= -1e-9 && b <= 1.0 + 1e-9);

        vec3 seg = p - prev;
        double len = seg.length();
        TASK_CHECK(len > 1e-9);
        vec3 d = seg / len;
        TASK_CHECK(vec_near(d, dprev, 1e-9));

        vec3 dnext = (i + 1 < ws.size()) ? unit_vector(c.points[i+1] - p)
                                         : unit_vector(light - p);
        // Snell: eta_before * tangential(d_in) == eta_after * tangential(d_out).
        vec3 nn = n;
        if (dot(dprev, nn) > 0.0)
            nn = -nn;
        vec3 t_in  = dprev - dot(dprev, nn)*nn;
        vec3 t_out = dnext - dot(dnext, nn)*nn;
        TASK_CHECK(vec_near(ws[i].eta_before*t_in, ws[i].eta_after*t_out, 1e-9));
        // Same law through the shared refract() routine.
        vec3 rr = refract(dprev, nn, ws[i].eta_before / ws[i].eta_after);
        TASK_CHECK(vec_near(rr, dnext, 1e-9));

        prev = p;
        dprev = dnext;
    }

    vec3 seg = light - prev;
    TASK_CHECK(seg.length() > 1e-9);
    TASK_CHECK(vec_near(unit_vector(seg), dprev, 1e-9));
    return 0;
}

int check_zeroed(const refractive_connection& c) {
    TASK_CHECK(!c.valid);
    TASK_CHECK(c.points.empty());
    TASK_CHECK(c.direction.length() == 0.0);
    TASK_CHECK(c.domega_darea == 0.0);
    TASK_CHECK(c.transmission == 0.0);
    return 0;
}

// ---------------------------------------------------------------------------
// Solver cases
// ---------------------------------------------------------------------------

int solver_parallel_windows() {
    std::vector<refractive_window> ws;
    ws.push_back(make_window(point3(0,0,1), vec3(1,0,0), vec3(0,1,0), 1.0, 1.5));
    ws.push_back(make_window(point3(0,0,2), vec3(1,0,0), vec3(0,1,0), 1.5, 1.0));
    point3 receiver(0.1, 0.2, 0.0);
    point3 light(-0.2, 0.1, 3.0);
    vec3 light_n(0,0,-1);

    auto c = connect_refractive(receiver, light, light_n, ws);
    if (check_connection(c, receiver, light, ws))
        return 1;

    TASK_CHECK(std::fabs(c.points[0].z() - 1.0) < 1e-9);
    TASK_CHECK(std::fabs(c.points[1].z() - 2.0) < 1e-9);

    // Plane-parallel plates with equal outer media: outgoing direction parallel to incoming.
    vec3 d_last = unit_vector(light - c.points[1]);
    TASK_CHECK(cross(c.direction, d_last).length() < 1e-9);

    // Transmission is the product of the two independent Schlick factors.
    vec3 d1 = unit_vector(c.points[1] - c.points[0]);
    double cos0 = std::fabs(dot(c.direction, vec3(0,0,1)));
    double cos1 = std::fabs(dot(d1, vec3(0,0,1)));
    double expect = (1.0 - schlick(cos0, 1.0/1.5)) * (1.0 - schlick(cos1, 1.5));
    TASK_CHECK(std::fabs(c.transmission - expect) < 1e-12);
    return 0;
}

int solver_tilted_windows() {
    std::vector<refractive_window> ws;
    ws.push_back(make_window(point3(0.1, 0.0, 1.2), vec3(1.2,0,-0.35), vec3(0,1.2,0), 1.0, 1.6));
    ws.push_back(make_window(point3(-0.1, 0.1, 2.1), vec3(1.2,0,0), vec3(0,1.2,0.3), 1.6, 1.0));
    point3 receiver(0.2, -0.1, 0.0);
    point3 light(-0.15, 0.25, 3.2);
    vec3 light_n(0,0,-1);

    auto c = connect_refractive(receiver, light, light_n, ws);
    if (check_connection(c, receiver, light, ws))
        return 1;

    // The tilted interfaces genuinely bend the path away from the straight line.
    vec3 straight = unit_vector(light - receiver);
    TASK_CHECK((c.direction - straight).length() > 1e-3);
    return 0;
}

int solver_outside_window_rejected() {
    std::vector<refractive_window> ws;
    ws.push_back(make_window(point3(0,0,1), vec3(0.2,0,0), vec3(0,0.2,0), 1.0, 1.5));
    point3 receiver(0,0,0);
    point3 light(5,0,2);   // the Snell crossing point lies far outside the finite window
    auto c = connect_refractive(receiver, light, vec3(0,0,-1), ws);
    return check_zeroed(c);
}

int solver_empty_chain() {
    std::vector<refractive_window> ws;

    auto c = connect_refractive(point3(1,2,3), point3(4,2,3), vec3(-1,0,0), ws);
    TASK_CHECK(c.valid);
    TASK_CHECK(c.points.empty());
    TASK_CHECK(vec_near(c.direction, vec3(1,0,0), 1e-12));
    TASK_CHECK(std::fabs(c.domega_darea - 1.0/9.0) < 1e-12);
    TASK_CHECK(c.transmission == 1.0);

    // Tilted light normal: ordinary cos / distance^2 geometry term.
    point3 receiver(0,0,0), light(1,1,0);
    vec3 ln(-1,0,0);
    auto c2 = connect_refractive(receiver, light, ln, ws);
    TASK_CHECK(c2.valid);
    double expect = (1.0/std::sqrt(2.0)) / 2.0;
    TASK_CHECK(std::fabs(c2.domega_darea - expect) < 1e-12);

    // Back-facing light is rejected.
    auto c3 = connect_refractive(point3(0,0,0), point3(0,0,2), vec3(0,0,1), ws);
    if (check_zeroed(c3)) return 1;
    return 0;
}

vec3 rot_y(const vec3& v, double a) {
    double c = std::cos(a), s = std::sin(a);
    return vec3(c*v.x() + s*v.z(), v.y(), -s*v.x() + c*v.z());
}

vec3 rot_x(const vec3& v, double a) {
    double c = std::cos(a), s = std::sin(a);
    return vec3(v.x(), c*v.y() - s*v.z(), s*v.y() + c*v.z());
}

vec3 rot_all(const vec3& v) {
    return rot_x(rot_y(v, 0.63), -0.41);
}

int solver_rigid_transform() {
    std::vector<refractive_window> ws;
    ws.push_back(make_window(point3(0.1, 0.0, 1.2), vec3(1.2,0,-0.35), vec3(0,1.2,0), 1.0, 1.6));
    ws.push_back(make_window(point3(-0.1, 0.1, 2.1), vec3(1.2,0,0), vec3(0,1.2,0.3), 1.6, 1.0));
    point3 receiver(0.2, -0.1, 0.0);
    point3 light(-0.15, 0.25, 3.2);
    vec3 light_n(0,0,-1);

    auto c1 = connect_refractive(receiver, light, light_n, ws);
    TASK_CHECK(c1.valid);

    point3 t(3.0, -2.0, 5.0);
    std::vector<refractive_window> ws2;
    for (const auto& w : ws) {
        refractive_window r;
        r.q = rot_all(w.q) + t;
        r.u = rot_all(w.u);
        r.v = rot_all(w.v);
        r.eta_before = w.eta_before;
        r.eta_after = w.eta_after;
        ws2.push_back(r);
    }
    auto c2 = connect_refractive(rot_all(receiver) + t, rot_all(light) + t,
                                 rot_all(light_n), ws2);
    TASK_CHECK(c2.valid);
    TASK_CHECK(c2.points.size() == c1.points.size());
    TASK_CHECK(vec_near(c2.direction, rot_all(c1.direction), 1e-7));
    for (size_t i = 0; i < c1.points.size(); i++)
        TASK_CHECK(vec_near(c2.points[i], rot_all(c1.points[i]) + t, 1e-7));
    TASK_CHECK(std::fabs(c2.domega_darea/c1.domega_darea - 1.0) < 1e-6);
    TASK_CHECK(std::fabs(c2.transmission - c1.transmission) < 1e-12);
    return 0;
}

int solver_scale_change() {
    std::vector<refractive_window> ws;
    ws.push_back(make_window(point3(0.1, 0.0, 1.2), vec3(1.2,0,-0.35), vec3(0,1.2,0), 1.0, 1.6));
    ws.push_back(make_window(point3(-0.1, 0.1, 2.1), vec3(1.2,0,0), vec3(0,1.2,0.3), 1.6, 1.0));
    point3 receiver(0.2, -0.1, 0.0);
    point3 light(-0.15, 0.25, 3.2);
    vec3 light_n(0,0,-1);

    auto c1 = connect_refractive(receiver, light, light_n, ws);
    TASK_CHECK(c1.valid);

    const double s = 2.5;
    std::vector<refractive_window> ws2;
    for (const auto& w : ws) {
        refractive_window r;
        r.q = s*w.q;
        r.u = s*w.u;
        r.v = s*w.v;
        r.eta_before = w.eta_before;
        r.eta_after = w.eta_after;
        ws2.push_back(r);
    }
    auto c2 = connect_refractive(s*receiver, s*light, light_n, ws2);
    TASK_CHECK(c2.valid);
    TASK_CHECK(vec_near(c2.direction, c1.direction, 1e-9));
    for (size_t i = 0; i < c1.points.size(); i++)
        TASK_CHECK(vec_near(c2.points[i], s*c1.points[i], 1e-7));
    TASK_CHECK(std::fabs(c2.domega_darea/(c1.domega_darea/(s*s)) - 1.0) < 1e-6);
    TASK_CHECK(std::fabs(c2.transmission - c1.transmission) < 1e-12);
    return 0;
}

int solver_degenerate_rejected() {
    std::vector<refractive_window> ws;
    ws.push_back(make_window(point3(0,0,1), vec3(1,0,0), vec3(0,1,0), 1.0, 1.5));

    // Endpoints on the same side of the window plane.
    if (check_zeroed(connect_refractive(point3(0,0,0.5), point3(0,0,0.8), vec3(0,0,-1), ws))) return 1;

    // Receiver coincides with the light point.
    std::vector<refractive_window> empty;
    if (check_zeroed(connect_refractive(point3(1,1,1), point3(1,1,1), vec3(0,0,-1), empty))) return 1;

    // More than two windows are out of scope.
    std::vector<refractive_window> three;
    three.push_back(ws[0]);
    three.push_back(ws[0]);
    three.push_back(ws[0]);
    if (check_zeroed(connect_refractive(point3(0,0,0), point3(0,0,3), vec3(0,0,-1), three))) return 1;

    // Refractive index outside [1,2].
    std::vector<refractive_window> bad_eta;
    bad_eta.push_back(make_window(point3(0,0,1), vec3(1,0,0), vec3(0,1,0), 1.0, 2.5));
    if (check_zeroed(connect_refractive(point3(0,0,0), point3(0,0,3), vec3(0,0,-1), bad_eta))) return 1;

    // Degenerate window frame (u parallel to v).
    std::vector<refractive_window> bad_frame;
    bad_frame.push_back(make_window(point3(0,0,1), vec3(1,0,0), vec3(2,0,0), 1.0, 1.5));
    if (check_zeroed(connect_refractive(point3(0,0,0), point3(0,0,3), vec3(0,0,-1), bad_frame))) return 1;

    // Zero light normal.
    if (check_zeroed(connect_refractive(point3(0,0,0), point3(0,0,3), vec3(0,0,0), empty))) return 1;
    return 0;
}

// ---------------------------------------------------------------------------
// Density cases
// ---------------------------------------------------------------------------

int density_no_window_formula() {
    std::vector<refractive_window> ws;
    point3 receiver(0.3, -0.2, 0.1);
    point3 light(1.0, 0.5, 2.0);
    vec3 ln = unit_vector(vec3(-0.3, 0.2, -1.0));
    auto c = connect_refractive(receiver, light, ln, ws);
    TASK_CHECK(c.valid);
    vec3 d = unit_vector(light - receiver);
    double expect = std::fabs(dot(-d, unit_vector(ln))) / (light - receiver).length_squared();
    TASK_CHECK(std::fabs(c.domega_darea/expect - 1.0) < 1e-12);
    return 0;
}

int density_eta1_window_matches_straight() {
    // A window with eta_before == eta_after == 1 must reproduce the straight-line connection.
    std::vector<refractive_window> ws;
    ws.push_back(make_window(point3(0.05, 0.0, 1.3), vec3(1.1,0,-0.2), vec3(0,1.1,0.1),
                             1.0, 1.0));
    point3 receiver(0.1, 0.2, 0.0);
    point3 light(-0.2, 0.1, 2.6);
    vec3 ln(0,0,-1);
    auto c = connect_refractive(receiver, light, ln, ws);
    TASK_CHECK(c.valid);
    vec3 straight = unit_vector(light - receiver);
    TASK_CHECK(vec_near(c.direction, straight, 1e-9));
    double expect = std::fabs(dot(-straight, ln)) / (light - receiver).length_squared();
    TASK_CHECK(std::fabs(c.domega_darea/expect - 1.0) < 1e-9);
    // Schlick with r0 = 0 still reflects (1-cos)^5 at oblique angles, exactly like the
    // dielectric material; the transmission factor follows the same formula.
    vec3 n = unit_vector(cross(ws[0].u, ws[0].v));
    if (dot(c.direction, n) > 0.0)
        n = -n;
    double cos_i = -dot(c.direction, n);
    TASK_CHECK(std::fabs(c.transmission - (1.0 - schlick(cos_i, 1.0))) < 1e-12);
    return 0;
}

// Finite-difference Jacobian of the connection direction with respect to the light endpoint,
// along the two light-plane axes, with decreasing steps.
int fd_jacobian_check(const point3& receiver, const point3& light, const vec3& light_n,
                      const std::vector<refractive_window>& ws) {
    auto c = connect_refractive(receiver, light, light_n, ws);
    TASK_CHECK(c.valid);

    vec3 ln = unit_vector(light_n);
    vec3 e1 = test_any_perp(ln);
    vec3 e2 = cross(ln, e1);
    vec3 a = test_any_perp(c.direction);
    vec3 b = cross(c.direction, a);

    const double hs[] = {1e-1, 1e-2, 1e-3, 1e-4};
    double prev_err = 1e100;
    for (int ih = 0; ih < 4; ih++) {
        double h = hs[ih];
        vec3 dd[2];
        for (int k = 0; k < 2; k++) {
            vec3 e = (k == 0) ? e1 : e2;
            auto cp = connect_refractive(receiver, light + h*e, light_n, ws);
            auto cm = connect_refractive(receiver, light - h*e, light_n, ws);
            TASK_CHECK(cp.valid && cm.valid);
            dd[k] = (cp.direction - cm.direction) / (2.0*h);
        }
        double m00 = dot(dd[0], a), m01 = dot(dd[1], a);
        double m10 = dot(dd[0], b), m11 = dot(dd[1], b);
        double fd = std::fabs(m00*m11 - m01*m10);
        double err = std::fabs(fd - c.domega_darea) / c.domega_darea;
        TASK_CHECK(err <= 2.0*prev_err + 1e-9);   // decreasing area differences
        prev_err = err;
    }
    TASK_CHECK(prev_err < 2e-3);
    return 0;
}

int density_fd_jacobian_one_window() {
    std::vector<refractive_window> ws;
    ws.push_back(make_window(point3(0,0,1.4), vec3(1.6,0,-0.3), vec3(0,1.6,0), 1.0, 1.8));
    return fd_jacobian_check(point3(0.15,-0.1,0.0), point3(0.05,0.1,2.8), vec3(0,0,-1), ws);
}

int density_fd_jacobian_two_windows() {
    std::vector<refractive_window> ws;
    ws.push_back(make_window(point3(0.1, 0.0, 1.2), vec3(1.2,0,-0.35), vec3(0,1.2,0), 1.0, 1.6));
    ws.push_back(make_window(point3(-0.1, 0.1, 2.1), vec3(1.2,0,0), vec3(0,1.2,0.3), 1.6, 1.0));
    return fd_jacobian_check(point3(0.2,-0.1,0.0), point3(-0.15,0.25,3.2), vec3(0,0,-1), ws);
}

int density_transmission_schlick() {
    std::vector<refractive_window> ws;
    ws.push_back(make_window(point3(0,0,1.2), vec3(1.4,0,-0.4), vec3(0,1.4,0), 1.0, 1.5));
    point3 receiver(0.2, 0.1, 0.0);
    point3 light(-0.1, 0.2, 2.4);
    auto c = connect_refractive(receiver, light, vec3(0,0,-1), ws);
    TASK_CHECK(c.valid);

    vec3 n = unit_vector(cross(ws[0].u, ws[0].v));
    if (dot(c.direction, n) > 0.0)
        n = -n;
    double cos_i = -dot(c.direction, n);
    double expect = 1.0 - schlick(cos_i, 1.0/1.5);
    TASK_CHECK(std::fabs(c.transmission - expect) < 1e-12);
    TASK_CHECK(c.transmission < 1.0 && c.transmission > 0.5);
    return 0;
}

// ---------------------------------------------------------------------------
// Transport cases: real camera.render over a BVH world
// ---------------------------------------------------------------------------
//
// Scene layout along z: Lambert wall (receiver) at z = 0, camera at z = 1 looking straight
// at the wall, window 1 at z = 1.5, window 2 at z = 2.5, quad light at z = 4 facing -z.
// The windows fully cover the view of the light from the visible wall region, so essentially
// all direct light arrives through the refractive chain.

struct test_scene {
    hittable_list world;
    hittable_list lights;
    std::vector<refractive_window> windows;
    point3 light_q;
    vec3 light_u, light_v, light_n;
    double light_area;
    color emit;
    double albedo;
};

test_scene build_scene(double eta_glass, double albedo) {
    test_scene sc;
    sc.light_q = point3(-0.5, 0.5, 4.0);
    sc.light_u = vec3(1,0,0);
    sc.light_v = vec3(0,-1,0);
    sc.light_n = vec3(0,0,-1);
    sc.light_area = 1.0;
    sc.emit = color(3,3,3);
    sc.albedo = albedo;

    auto wall = make_shared<lambertian>(color(albedo, albedo, albedo));
    sc.world.add(make_shared<quad>(point3(-2,-2,0), vec3(4,0,0), vec3(0,4,0), wall));

    auto light_quad = make_shared<quad>(sc.light_q, sc.light_u, sc.light_v,
                                        make_shared<diffuse_light>(sc.emit));
    sc.world.add(light_quad);
    sc.lights.add(light_quad);

    if (eta_glass > 0.0) {
        refractive_window w1 = make_window(point3(0,0,1.5), vec3(1.6,0,-0.24), vec3(0,1.6,0),
                                           1.0, eta_glass);
        refractive_window w2 = make_window(point3(0.1,-0.1,2.5), vec3(1.6,0,0),
                                           vec3(0,1.6,0.192), eta_glass, 1.0);
        sc.windows.push_back(w1);
        sc.windows.push_back(w2);
        // Matching dielectric quads in the world, outward normals toward the receiver side.
        sc.world.add(make_shared<quad>(w1.q + w1.v, w1.u, -w1.v,
                                       make_shared<dielectric>(eta_glass)));
        sc.world.add(make_shared<quad>(w2.q + w2.v, w2.u, -w2.v,
                                       make_shared<dielectric>(1.0/eta_glass)));
    }
    return sc;
}

camera make_cam(int spp) {
    camera cam;
    cam.aspect_ratio = 1.0;
    cam.image_width = 48;
    cam.samples_per_pixel = spp;
    cam.max_depth = 8;
    cam.background = color(0,0,0);
    cam.vfov = 60;
    cam.lookfrom = point3(0,0,1);
    cam.lookat = point3(0,0,0);
    cam.vup = vec3(0,1,0);
    cam.defocus_angle = 0;
    return cam;
}

std::string render_string(camera& cam, const hittable& world, const hittable& lights) {
    std::ostringstream capture;
    std::streambuf* old_out = std::cout.rdbuf(capture.rdbuf());
    std::ostringstream clog_capture;
    std::streambuf* old_log = std::clog.rdbuf(clog_capture.rdbuf());
    cam.render(world, lights);
    std::cout.rdbuf(old_out);
    std::clog.rdbuf(old_log);
    return capture.str();
}

double ppm_mean_linear(const std::string& text, int& pixels) {
    std::istringstream in(text);
    std::string magic;
    int w, h, maxv;
    in >> magic >> w >> h >> maxv;
    pixels = w * h;
    double sum = 0.0;
    for (long i = 0; i < 3L*w*h; i++) {
        int byte = 0;
        in >> byte;
        double g = byte / 255.0;
        sum += g*g;   // undo the gamma-2 encoding of write_color
    }
    return sum / (3.0 * w * h);
}

// Segment-visibility replica of the camera's connection check (open segments, shared time).
bool path_visible(const hittable& world, const point3& receiver, const point3& lp,
                  const refractive_connection& conn, double time) {
    std::vector<point3> verts;
    verts.push_back(receiver);
    for (size_t i = 0; i < conn.points.size(); i++)
        verts.push_back(conn.points[i]);
    verts.push_back(lp);
    hit_record rec;
    for (size_t i = 0; i + 1 < verts.size(); i++) {
        vec3 seg = verts[i+1] - verts[i];
        double len = seg.length();
        if (len < 1e-8)
            return false;
        ray shadow(verts[i], seg/len, time);
        if (world.hit(shadow, interval(1e-4, len - 1e-4), rec))
            return false;
    }
    return true;
}

double connection_term(const hittable& world, const point3& recv, const vec3& rn,
                       const point3& lp, const vec3& light_n,
                       const std::vector<refractive_window>& ws, double time,
                       bool use_transmission) {
    auto conn = connect_refractive(recv, lp, light_n, ws);
    if (!conn.valid)
        return 0.0;
    double cos_r = dot(rn, conn.direction);
    if (cos_r <= 0.0)
        return 0.0;
    if (!path_visible(world, recv, lp, conn, time))
        return 0.0;
    double t = use_transmission ? conn.transmission : 1.0;
    return cos_r * t * conn.domega_darea;
}

// Reference value: albedo/pi * emission, integrated over the light area (windowed connection
// plus direct connection) and averaged over the wall region seen by the camera.
double scene_value(const hittable& world, const test_scene& sc, double time,
                   int nrecv, int nlight, bool use_transmission) {
    const double half = 0.5773502691896258;   // tan(30 deg) at distance 1
    std::vector<refractive_window> no_windows;
    double total = 0.0;
    for (int iy = 0; iy < nrecv; iy++) {
        for (int ix = 0; ix < nrecv; ix++) {
            point3 recv(-half + (ix+0.5)*(2.0*half)/nrecv,
                        -half + (iy+0.5)*(2.0*half)/nrecv, 0.0);
            vec3 rn(0,0,1);
            double acc = 0.0;
            for (int ib = 0; ib < nlight; ib++) {
                for (int ia = 0; ia < nlight; ia++) {
                    point3 lp = sc.light_q
                              + ((ia+0.5)/nlight)*sc.light_u
                              + ((ib+0.5)/nlight)*sc.light_v;
                    acc += connection_term(world, recv, rn, lp, sc.light_n, sc.windows,
                                           time, use_transmission);
                    if (!sc.windows.empty())
                        acc += connection_term(world, recv, rn, lp, sc.light_n, no_windows,
                                               time, true);
                }
            }
            total += acc * (sc.light_area / (nlight*nlight));
        }
    }
    return (sc.albedo/pi) * sc.emit.x() * total / (nrecv*nrecv);
}

int transport_two_window_render() {
    test_scene sc = build_scene(1.5, 0.7);
    bvh_node tree(sc.world);

    double analytic = scene_value(tree, sc, 0.0, 8, 24, true);
    double analytic_no_fresnel = scene_value(tree, sc, 0.0, 8, 24, false);
    TASK_CHECK(analytic > 0.01);
    TASK_CHECK(analytic_no_fresnel > 1.05 * analytic);   // Fresnel-sensitive config

    camera cam = make_cam(64);
    cam.set_refractive_light(sc.light_q, sc.light_u, sc.light_v, sc.windows);
    int pixels = 0;
    double mean = ppm_mean_linear(render_string(cam, tree, sc.lights), pixels);
    int samples = pixels * 64;
    std::printf("INFO transport_two_window samples=%d mean=%.6f analytic=%.6f relerr=%.4f\n",
                samples, mean, analytic, std::fabs(mean - analytic)/analytic);
    TASK_CHECK(std::fabs(mean - analytic)/analytic < 0.12);
    TASK_CHECK(mean < 1.2 * analytic);   // emission not double counted

    // High-sample directional continuation through the original estimator path (mode off).
    camera cam2 = make_cam(256);
    double mean2 = ppm_mean_linear(render_string(cam2, tree, sc.lights), pixels);
    int samples2 = pixels * 256;
    std::printf("INFO transport_two_window_continuation samples=%d mean=%.6f relerr=%.4f\n",
                samples2, mean2, std::fabs(mean2 - analytic)/analytic);
    TASK_CHECK(std::fabs(mean2 - analytic)/analytic < 0.15);
    return 0;
}

int transport_direct_render() {
    test_scene sc = build_scene(0.0, 0.7);   // no windows: direct connection only
    bvh_node tree(sc.world);

    double analytic = scene_value(tree, sc, 0.0, 8, 24, true);
    TASK_CHECK(analytic > 0.01);

    camera cam = make_cam(64);
    cam.set_refractive_light(sc.light_q, sc.light_u, sc.light_v, sc.windows);
    int pixels = 0;
    double mean = ppm_mean_linear(render_string(cam, tree, sc.lights), pixels);
    std::printf("INFO transport_direct samples=%d mean=%.6f analytic=%.6f relerr=%.4f\n",
                pixels*64, mean, analytic, std::fabs(mean - analytic)/analytic);
    TASK_CHECK(std::fabs(mean - analytic)/analytic < 0.10);
    return 0;
}

int transport_segment_occlusion() {
    const double zseg[3] = {0.75, 2.0, 3.3};
    test_scene open_scene = build_scene(1.5, 0.7);
    double analytic_open;
    {
        bvh_node open_tree(open_scene.world);
        analytic_open = scene_value(open_tree, open_scene, 0.0, 6, 16, true);
    }
    TASK_CHECK(analytic_open > 0.01);

    for (int seg = 0; seg < 3; seg++) {
        test_scene sc = build_scene(1.5, 0.7);
        auto black = make_shared<lambertian>(color(0,0,0));
        sc.world.add(make_shared<quad>(point3(-1.5,-1.5,zseg[seg]), vec3(3,0,0), vec3(0,3,0),
                                       black));
        bvh_node tree(sc.world);

        double analytic_blocked = scene_value(tree, sc, 0.0, 6, 16, true);
        TASK_CHECK(analytic_blocked < 0.05 * analytic_open);

        camera cam = make_cam(16);
        cam.set_refractive_light(sc.light_q, sc.light_u, sc.light_v, sc.windows);
        int pixels = 0;
        double mean = ppm_mean_linear(render_string(cam, tree, sc.lights), pixels);
        std::printf("INFO transport_occlusion segment=%d samples=%d mean=%.6f open=%.6f\n",
                    seg, pixels*16, mean, analytic_open);
        TASK_CHECK(mean < 0.2 * analytic_open);
    }
    return 0;
}

int transport_moving_occluder() {
    test_scene sc = build_scene(1.5, 0.7);
    auto black = make_shared<lambertian>(color(0,0,0));
    sc.world.add(make_shared<sphere>(point3(-4,0,3.3), point3(4,0,3.3), 0.8, black));
    bvh_node tree(sc.world);

    test_scene open_scene = build_scene(1.5, 0.7);
    double analytic_open;
    {
        bvh_node open_tree(open_scene.world);
        analytic_open = scene_value(open_tree, open_scene, 0.0, 6, 16, true);
    }

    // Time-averaged reference: the moving sphere blocks the corridor only part of the time.
    const int K = 9;
    double avg = 0.0;
    for (int k = 0; k < K; k++)
        avg += scene_value(tree, sc, (k+0.5)/double(K), 6, 16, true);
    avg /= K;
    TASK_CHECK(avg < 0.95 * analytic_open);   // the occluder must really matter
    TASK_CHECK(avg > 0.3 * analytic_open);

    camera cam = make_cam(64);
    cam.set_refractive_light(sc.light_q, sc.light_u, sc.light_v, sc.windows);
    int pixels = 0;
    double mean = ppm_mean_linear(render_string(cam, tree, sc.lights), pixels);
    std::printf("INFO transport_moving samples=%d mean=%.6f time_avg=%.6f open=%.6f\n",
                pixels*64, mean, avg, analytic_open);
    TASK_CHECK(std::fabs(mean - avg)/avg < 0.15);
    TASK_CHECK(mean < 0.95 * analytic_open);
    return 0;
}

int transport_fresnel_and_weights() {
    // High-eta windows: strong Fresnel losses (and total internal reflection at the exit
    // window, which also feeds indirect light back to the wall). The reference is the same
    // scene rendered through the original estimator path at high samples, which contains the
    // same indirect transport; the area integrals below show the direct-light Fresnel effect.
    test_scene sc = build_scene(2.0, 0.7);
    bvh_node tree(sc.world);

    double analytic = scene_value(tree, sc, 0.0, 8, 24, true);
    double analytic_no_fresnel = scene_value(tree, sc, 0.0, 8, 24, false);
    TASK_CHECK(analytic > 0.005);
    TASK_CHECK(analytic_no_fresnel > 1.15 * analytic);   // config is Fresnel-sensitive

    camera cam = make_cam(64);
    cam.set_refractive_light(sc.light_q, sc.light_u, sc.light_v, sc.windows);
    int pixels = 0;
    double mean = ppm_mean_linear(render_string(cam, tree, sc.lights), pixels);

    camera cam2 = make_cam(256);
    double mean2 = ppm_mean_linear(render_string(cam2, tree, sc.lights), pixels);
    std::printf("INFO transport_fresnel samples=%d ref_samples=%d mean=%.6f ref=%.6f analytic=%.6f no_fresnel=%.6f\n",
                pixels*64, pixels*256, mean, mean2, analytic, analytic_no_fresnel);
    // The Fresnel transmission factors must be included: dropping them would shift the
    // mode-on mean well above the reference (the direct part alone changes by >15%).
    TASK_CHECK(std::fabs(mean - mean2)/mean2 < 0.08);
    // Emission is not double counted by the two strategies (a missing MIS weight would
    // roughly double the direct contribution).
    TASK_CHECK(mean < 1.5 * mean2);
    TASK_CHECK(mean > 0.5 * mean2);
    return 0;
}

int transport_disabled_and_isolation() {
    test_scene sc = build_scene(0.0, 0.7);
    bvh_node tree(sc.world);

    camera cam_a = make_cam(16);
    std::srand(11);
    std::string out_a = render_string(cam_a, tree, sc.lights);

    // Set-then-clear must restore the original render and random-number consumption.
    camera cam_b = make_cam(16);
    cam_b.set_refractive_light(sc.light_q, sc.light_u, sc.light_v, sc.windows);
    cam_b.clear_refractive_light();
    std::srand(11);
    std::string out_b = render_string(cam_b, tree, sc.lights);
    TASK_CHECK(out_a == out_b);

    // With the mode on, the same scene renders differently (the mode is really active).
    camera cam_c = make_cam(16);
    cam_c.set_refractive_light(sc.light_q, sc.light_u, sc.light_v, sc.windows);
    std::srand(11);
    std::string out_c = render_string(cam_c, tree, sc.lights);
    TASK_CHECK(out_c != out_a);

    // A second camera instance is unaffected by the first one's mode.
    camera cam_d = make_cam(16);
    std::srand(11);
    std::string out_d = render_string(cam_d, tree, sc.lights);
    TASK_CHECK(out_d == out_a);
    return 0;
}

}  // namespace


const struct task_case task_cases[] = {
    {"solver", "parallel_windows", solver_parallel_windows},
    {"solver", "tilted_windows", solver_tilted_windows},
    {"solver", "outside_window_rejected", solver_outside_window_rejected},
    {"solver", "empty_chain", solver_empty_chain},
    {"solver", "rigid_transform", solver_rigid_transform},
    {"solver", "scale_change", solver_scale_change},
    {"solver", "degenerate_rejected", solver_degenerate_rejected},
    {"density", "no_window_formula", density_no_window_formula},
    {"density", "eta1_window_matches_straight", density_eta1_window_matches_straight},
    {"density", "fd_jacobian_one_window", density_fd_jacobian_one_window},
    {"density", "fd_jacobian_two_windows", density_fd_jacobian_two_windows},
    {"density", "transmission_schlick", density_transmission_schlick},
    {"transport", "two_window_render", transport_two_window_render},
    {"transport", "direct_render", transport_direct_render},
    {"transport", "segment_occlusion", transport_segment_occlusion},
    {"transport", "moving_occluder", transport_moving_occluder},
    {"transport", "fresnel_and_weights", transport_fresnel_and_weights},
    {"transport", "disabled_and_isolation", transport_disabled_and_isolation},
};

const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
