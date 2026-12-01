// Regression tests for the rolling-shutter motion-vector output of camera.
//
// Registered through task_support/check.h + the task_support driver (no main
// here). The required groups are timing / motion / visibility; every case
// returns 0 on success and uses TASK_CHECK for production results.
//
// All geometry below uses the same fixed pinhole setup:
//   camera at the origin looking along -z, u=+x (right), v=+y (up), w=+z,
//   image 9x9, vfov=90deg (projection scale K = height/2 = 4.5),
//   focus_dist=10, no defocus and no sample jitter.
// Continuous coordinates: upper-left outer edge (0,0), pixel (i,j) center
// at (i+0.5, j+0.5), exposure time t = s + r*y/9.

#include "task_support/check.h"

#include "rtweekend.h"

#include "bvh.h"
#include "camera.h"
#include "hittable_list.h"
#include "quad.h"
#include "sphere.h"

#include <sstream>
#include <string>


namespace {

constexpr double kTol = 1e-7;

bool approx(double a, double b, double tol = kTol) {
    return std::fabs(a - b) <= tol * (1.0 + std::fabs(b));
}

bool approx(const vec3& a, const vec3& b, double tol = kTol) {
    return approx(a.x(), b.x(), tol) &&
           approx(a.y(), b.y(), tol) &&
           approx(a.z(), b.z(), tol);
}

camera make_camera9() {
    camera cam;
    cam.aspect_ratio = 1.0;
    cam.image_width = 9;
    cam.samples_per_pixel = 1;
    cam.max_depth = 4;
    cam.background = color(0.70, 0.80, 1.00);
    cam.vfov = 90.0;
    cam.lookfrom = point3(0, 0, 0);
    cam.lookat = point3(0, 0, -1);
    cam.vup = vec3(0, 1, 0);
    cam.defocus_angle = 0.0;
    cam.focus_dist = 10.0;
    return cam;
}

shared_ptr<material> test_material() {
    return make_shared<lambertian>(color(0.30, 0.40, 0.70));
}

// Build a linear moving sphere whose current-pixel center ray has P0 as its
// nearest (center-ray pole) hit at time t0, with tracked-point velocity V
// (equal to the sphere center velocity, since the local offset is fixed).
shared_ptr<sphere> designed_sphere(const camera& cam, int i, int j, double t0,
                                   const point3& p0, const vec3& velocity,
                                   double radius, shared_ptr<material> mat) {
    ray current_ray = cam.ray_for_continuous(i + 0.5, j + 0.5, t0);
    vec3 ray_dir = unit_vector(current_ray.direction());
    point3 center_at_t0 = p0 + radius * ray_dir;
    point3 center_at_zero = center_at_t0 - t0 * velocity;
    point3 center_at_one = center_at_t0 + (1.0 - t0) * velocity;
    return make_shared<sphere>(center_at_zero, center_at_one, radius, mat);
}

// A test-only primitive that reports a hit but has no linear-sphere motion
// model: the "unsupported moving object" category.
struct unsupported_mover : public hittable {
    bool hit(const ray& r, interval ray_t, hit_record& rec) const override {
        // Horizontal plane z = -4; the center pixel ray is (0,0,-10).
        double denom = r.direction().z();
        if (std::fabs(denom) < 1e-12) return false;
        double t = (-4.0 - r.origin().z()) / denom;
        if (!ray_t.contains(t)) return false;
        point3 p = r.at(t);
        if (std::fabs(p.x()) > 0.5 || std::fabs(p.y()) > 0.5) return false;
        rec.t = t;
        rec.p = p;
        rec.normal = vec3(0, 0, 1);
        rec.front_face = true;
        rec.u = rec.v = 0.0;
        rec.mat = nullptr;
        rec.object = this;
        return true;
    }

    aabb bounding_box() const override {
        return aabb(point3(-0.5, -0.5, -4.5), point3(0.5, 0.5, -3.5));
    }
};

const rolling_frame_timing kFullFrame{0.0, 1.0};

}  // namespace


// ---------------------------------------------------------------------------
// timing group
// ---------------------------------------------------------------------------

// The row exposure formula itself: t(y) = s + r*y/height, using pixel
// centers, plus timing-parameter rejection.
static int case_timing_row_schedule() {
    camera cam = make_camera9();
    hittable_list world;  // empty: the query reports current_miss but still
                          // fills the current coordinate/time fields.
    rolling_frame_timing cur{0.20, 0.80};
    rolling_frame_timing tgt{0.10, 0.40};

    for (int j = 0; j < 9; ++j) {
        auto res = cam.motion_vector(4, j, cur, tgt, world);
        double y_center = j + 0.5;
        double expected_t = 0.20 + 0.80 * y_center / 9.0;
        TASK_CHECK(res.status == motion_vector_status::current_miss);
        TASK_CHECK(approx(res.current_x, 4.5));
        TASK_CHECK(approx(res.current_y, y_center));
        TASK_CHECK(approx(res.current_time, expected_t, 1e-12));
    }

    auto bad_overrun = cam.motion_vector(4, 4,
                                        rolling_frame_timing{0.9, 0.5},
                                        tgt, world);
    TASK_CHECK(bad_overrun.status == motion_vector_status::bad_timing);

    auto bad_negative_r = cam.motion_vector(4, 4, cur,
                                            rolling_frame_timing{0.0, -0.1},
                                            world);
    TASK_CHECK(bad_negative_r.status == motion_vector_status::bad_timing);

    auto ok_boundary = cam.motion_vector(4, 4,
                                         rolling_frame_timing{0.0, 1.0},
                                         rolling_frame_timing{0.0, 1.0},
                                         world);
    TASK_CHECK(ok_boundary.status == motion_vector_status::current_miss);
    return 0;
}

// The old PPM beauty entry point must keep working unchanged.
static int case_timing_ppm_beauty_entry() {
    hittable_list world;
    camera cam;
    cam.background = color(1.0, 0.25, 0.0);
    cam.image_width = 2;
    cam.samples_per_pixel = 3;

    std::ostringstream ppm;
    auto* old_buf = std::cout.rdbuf(ppm.rdbuf());
    cam.render(world);
    std::cout.rdbuf(old_buf);

    std::istringstream read(ppm.str());
    std::string type;
    int width = 0, height = 0, intensity = 0;
    TASK_CHECK(read >> type >> width >> height >> intensity);
    TASK_CHECK(type == "P3" && width == 2 && height == 2 && intensity == 255);
    for (int p = 0; p < 4; ++p) {
        int r = 0, g = 0, b = 0;
        TASK_CHECK(read >> r >> g >> b);
        TASK_CHECK(r == 255 && g == 128 && b == 0);
    }
    int extra = 0;
    TASK_CHECK(!(read >> extra));
    return 0;
}


// ---------------------------------------------------------------------------
// motion group
// ---------------------------------------------------------------------------

// Flagship scene: a small ball moving both vertically (+y) and in depth
// (+z, toward the camera). The current center pixel (4,4) at the current
// full-frame schedule exposes row y=4.5 at t0=0.5; the sphere at t0 has
// center (0,0,-5), radius 1 and the near hit is P0=(0,0,-4), so the fixed
// tracked offset is q=(0,0,1). Center trajectory C(t)=(0,-1,-7)+t*(0,2,4),
// hence the tracked point P(t)=(0,-1,-6)+t*(0,2,4).
//
// Target schedule s=31/60, r=1/3 gives the unique admissible root
//   t* = 2/3,  (x*, y*) = (9/2, 81/20) = (4.5, 4.05)
// with screen displacement (dx,dy) = (0, -9/20) and world displacement
// P(2/3)-P(1/2) = (0, 1/3, 2/3). The other quadratic root (t=8/5) is behind
// the camera and out of the interval.
static int case_motion_vertical_depth_handcalc() {
    auto mat = test_material();
    auto ball = make_shared<sphere>(point3(0, -1, -7), point3(0, 1, -3), 1.0, mat);
    hittable_list world;
    world.add(ball);

    camera cam = make_camera9();
    rolling_frame_timing target{31.0 / 60.0, 1.0 / 3.0};
    motion_vector_result res = cam.motion_vector(4, 4, kFullFrame, target, world);

    TASK_CHECK(res.status == motion_vector_status::ok);
    TASK_CHECK(res.valid);
    TASK_CHECK(res.current_object == ball.get());
    TASK_CHECK(res.hit_material.get() == mat.get());

    TASK_CHECK(approx(res.current_x, 4.5));
    TASK_CHECK(approx(res.current_y, 4.5));
    TASK_CHECK(approx(res.current_time, 0.5, 1e-12));

    TASK_CHECK(res.candidates.size() == 1);
    TASK_CHECK(approx(res.target_time, 2.0 / 3.0, 1e-9));
    TASK_CHECK(approx(res.target_x, 9.0 / 2.0, 1e-9));
    TASK_CHECK(approx(res.target_y, 81.0 / 20.0, 1e-8));

    // Motion vector in continuous pixel units and the row-exposure identity.
    TASK_CHECK(approx(res.delta_x, 0.0, 1e-9));
    TASK_CHECK(approx(res.delta_y, -9.0 / 20.0, 1e-8));
    TASK_CHECK(approx(res.target_time,
                     target.start + target.readout * res.target_y / 9.0, 1e-9));

    // World-space displacement, hand computed.
    TASK_CHECK(approx(res.current_point, point3(0, 0, -4), 1e-9));
    TASK_CHECK(approx(res.target_point, point3(0, 1.0 / 3.0, -10.0 / 3.0), 1e-8));
    TASK_CHECK(approx(res.world_delta, vec3(0, 1.0 / 3.0, 2.0 / 3.0), 1e-8));

    // The naive "copy the current row to the next frame" answer would be
    // t_naive = s + r*4.5/9 = 41/60, which the rolling-shutter coupling must
    // move away from (the solved time is 2/3).
    double naive_time = target.start + target.readout * 4.5 / 9.0;
    TASK_CHECK(std::fabs(naive_time - 41.0 / 60.0) < 1e-12);
    TASK_CHECK(std::fabs(res.target_time - naive_time) > 1e-3);

    // The occlusion ray confirms the same sphere point as the foremost hit.
    TASK_CHECK(res.visibility_object == ball.get());
    TASK_CHECK(approx(res.visibility_point, res.target_point, 1e-7));
    return 0;
}

// Two admissible roots in the target readout interval; the earliest must be
// selected. Scene designed with pixel (2,2) center (2.5,2.5), current full
// frame t0 = 2.5/9 = 5/18, P0 = (-16/9, 16/9, -4), tracked velocity
// V = (0, -158/7, -90/7). Target s=0, r=3/4 yields roots
//   t=1/3 -> (x,y) = (185/66, 4)   (earliest, verified front hit)
//   t=2/3 -> (x,y) = (65/18, 8)
static int case_motion_double_root_earliest() {
    auto mat = test_material();
    camera cam = make_camera9();
    cam.initialize_camera();

    const double t0 = 5.0 / 18.0;
    const point3 p0(-16.0 / 9.0, 16.0 / 9.0, -4.0);
    const vec3 velocity(0.0, -158.0 / 7.0, -90.0 / 7.0);

    hittable_list world;
    auto ball = designed_sphere(cam, 2, 2, t0, p0, velocity, 1.0, mat);
    world.add(ball);

    rolling_frame_timing target{0.0, 3.0 / 4.0};
    motion_vector_result res = cam.motion_vector(2, 2, kFullFrame, target, world);

    TASK_CHECK(res.status == motion_vector_status::ok);
    TASK_CHECK(res.candidates.size() == 2);
    TASK_CHECK(res.current_object == ball.get());

    TASK_CHECK(approx(res.candidates[0].time, 1.0 / 3.0, 1e-8));
    TASK_CHECK(approx(res.candidates[0].x, 185.0 / 66.0, 1e-8));
    TASK_CHECK(approx(res.candidates[0].y, 4.0, 1e-8));

    TASK_CHECK(approx(res.candidates[1].time, 2.0 / 3.0, 1e-8));
    TASK_CHECK(approx(res.candidates[1].x, 65.0 / 18.0, 1e-8));
    TASK_CHECK(approx(res.candidates[1].y, 8.0, 1e-8));

    // Earliest root is the selected answer, not the later one.
    TASK_CHECK(approx(res.target_time, 1.0 / 3.0, 1e-8));
    TASK_CHECK(approx(res.target_x, 185.0 / 66.0, 1e-8));
    TASK_CHECK(approx(res.target_y, 4.0, 1e-8));
    TASK_CHECK(res.visibility_object == ball.get());
    TASK_CHECK(approx(res.visibility_point, res.target_point, 1e-6));
    return 0;
}

// A tangent (repeated) root: the quadratic discriminant is zero by
// construction and the root must be reported once. Center pixel (4,4),
// current t0=0.5; sphere C(0)=(0,5/3,-10), C(1)=(0,-5/3,0), R=1 (so
// C(0.5)=(0,0,-5) and the current near hit is (0,0,-4)). Target
// s=3/10, r=3/5 gives the double root t=7/10 at (x,y)=(9/2,6).
static int case_motion_repeated_root_once() {
    auto mat = test_material();
    const vec3 velocity(0.0, -10.0 / 3.0, 10.0);
    const double t0 = 0.5;
    const point3 center_at_t0(0, 0, -5);
    point3 center_at_zero = center_at_t0 - t0 * velocity;
    point3 center_at_one = center_at_t0 + (1.0 - t0) * velocity;

    hittable_list world;
    auto ball = make_shared<sphere>(center_at_zero, center_at_one, 1.0, mat);
    world.add(ball);

    camera cam = make_camera9();
    rolling_frame_timing target{3.0 / 10.0, 3.0 / 5.0};
    motion_vector_result res = cam.motion_vector(4, 4, kFullFrame, target, world);

    TASK_CHECK(res.status == motion_vector_status::ok);
    TASK_CHECK(res.candidates.size() == 1);  // double root counted once
    TASK_CHECK(approx(res.target_time, 7.0 / 10.0, 1e-8));
    TASK_CHECK(approx(res.target_x, 9.0 / 2.0, 1e-8));
    TASK_CHECK(approx(res.target_y, 6.0, 1e-7));
    TASK_CHECK(res.visibility_object == ball.get());
    return 0;
}

// Zero readout duration: every target row is exposed at the single time s,
// so the coupled equation degenerates and the target time is exactly s.
// Uses the flagship trajectory; for s=1/3 the tracked point is
// P(1/3)=(0,-1/3,-14/3) and projects to y=135/28 (dy=+9/28).
static int case_motion_zero_readout() {
    auto mat = test_material();
    hittable_list world;
    world.add(make_shared<sphere>(point3(0, -1, -7), point3(0, 1, -3), 1.0, mat));
    camera cam = make_camera9();

    motion_vector_result res = cam.motion_vector(4, 4, kFullFrame,
                                                rolling_frame_timing{1.0 / 3.0, 0.0},
                                                world);
    TASK_CHECK(res.status == motion_vector_status::ok);
    TASK_CHECK(res.candidates.size() == 1);
    TASK_CHECK(approx(res.target_time, 1.0 / 3.0, 1e-12));
    TASK_CHECK(approx(res.target_x, 4.5, 1e-9));
    TASK_CHECK(approx(res.target_y, 135.0 / 28.0, 1e-8));
    TASK_CHECK(approx(res.delta_y, 9.0 / 28.0, 1e-8));
    TASK_CHECK(approx(res.world_delta, vec3(0, -1.0 / 3.0, -2.0 / 3.0), 1e-8));
    TASK_CHECK(res.visibility_object != nullptr);

    // s=0.5 coincides with the current row time: zero screen vector.
    motion_vector_result same = cam.motion_vector(4, 4, kFullFrame,
                                                  rolling_frame_timing{0.5, 0.0},
                                                  world);
    TASK_CHECK(same.status == motion_vector_status::ok);
    TASK_CHECK(approx(same.target_time, 0.5, 1e-12));
    TASK_CHECK(approx(same.target_x, 4.5, 1e-9));
    TASK_CHECK(approx(same.target_y, 4.5, 1e-9));
    TASK_CHECK(approx(same.delta_x, 0.0, 1e-12));
    TASK_CHECK(approx(same.delta_y, 0.0, 1e-12));
    return 0;
}

// Two different sphere instances sharing one material: identity tracking
// must follow the instance, not the material pointer.
static int case_motion_shared_material() {
    auto shared = make_shared<lambertian>(color(0.20, 0.60, 0.30));

    // Sphere A: flagship vertical+depth mover, hit by pixel (4,4).
    auto ball_a = make_shared<sphere>(point3(0, -1, -7), point3(0, 1, -3),
                                     1.0, shared);

    // Sphere B: pixel (4,2) center (4.5,2.5), current t0=2.5/9=5/18,
    // P0=(0,16/9,-4), velocity (0,2,4); target is r=0 at s=0.5, giving
    // target y = 9/7.
    camera cam = make_camera9();
    cam.initialize_camera();
    const double t0_b = 2.5 / 9.0;
    const point3 p0_b(0.0, 16.0 / 9.0, -4.0);
    const vec3 velocity_b(0.0, 2.0, 4.0);
    auto ball_b = designed_sphere(cam, 4, 2, t0_b, p0_b, velocity_b, 1.0, shared);

    hittable_list world;
    world.add(ball_a);
    world.add(ball_b);

    motion_vector_result res_a = cam.motion_vector(
        4, 4, kFullFrame, rolling_frame_timing{31.0 / 60.0, 1.0 / 3.0}, world);
    motion_vector_result res_b = cam.motion_vector(
        4, 2, kFullFrame, rolling_frame_timing{0.5, 0.0}, world);

    TASK_CHECK(res_a.status == motion_vector_status::ok);
    TASK_CHECK(res_b.status == motion_vector_status::ok);

    TASK_CHECK(res_a.current_object == ball_a.get());
    TASK_CHECK(res_b.current_object == ball_b.get());
    TASK_CHECK(res_a.current_object != res_b.current_object);

    TASK_CHECK(res_a.hit_material.get() == shared.get());
    TASK_CHECK(res_b.hit_material.get() == shared.get());

    TASK_CHECK(approx(res_a.target_time, 2.0 / 3.0, 1e-8));
    TASK_CHECK(approx(res_a.target_y, 81.0 / 20.0, 1e-7));
    TASK_CHECK(approx(res_b.target_time, 0.5, 1e-12));
    TASK_CHECK(approx(res_b.target_x, 4.5, 1e-8));
    TASK_CHECK(approx(res_b.target_y, 9.0 / 7.0, 1e-7));

    // Each visibility ray confirms its own sphere point.
    TASK_CHECK(res_a.visibility_object == ball_a.get());
    TASK_CHECK(res_b.visibility_object == ball_b.get());
    return 0;
}

// A single sphere instance whose originally tracked point is the FAR root
// of the target ray: the sphere's own front side blocks it and the result
// must be self_occluded (never a later algebraic root).
//
// Current pixel (0,0) center (0.5,0.5), current full frame t0=0.5/9=1/18.
// P0=(-32/9,32/9,-4); the center-ray construction gives fixed offset
// q = -dhat0 with dhat0 proportional to (-8,8,-9). Velocity
// V=(9,-9,-9/8) places the tracked point at t*=17/18 on the opposite
// corner ray (x*,y*)=(8.5,8.5). Target schedule s=17/36, r=1/2 has the
// unique valid root t=17/18 (the other root is negative); at target the
// fixed offset is the exit-side intersection, so the nearest target hit is
// a different point of the same sphere.
static int case_motion_backface_self_occlusion() {
    auto mat = test_material();
    camera cam = make_camera9();
    cam.initialize_camera();

    const double t0 = 1.0 / 18.0;
    const point3 p0(-32.0 / 9.0, 32.0 / 9.0, -4.0);
    const vec3 velocity(9.0, -9.0, -9.0 / 8.0);
    auto ball = designed_sphere(cam, 0, 0, t0, p0, velocity, 1.0, mat);

    hittable_list world;
    world.add(ball);

    rolling_frame_timing target{17.0 / 36.0, 0.5};
    motion_vector_result res = cam.motion_vector(0, 0, kFullFrame, target, world);

    TASK_CHECK(res.status == motion_vector_status::self_occluded);
    TASK_CHECK(!res.valid);
    TASK_CHECK(res.candidates.size() == 1);
    TASK_CHECK(res.current_object == ball.get());
    TASK_CHECK(res.visibility_object == ball.get());  // same instance...

    TASK_CHECK(approx(res.target_time, 17.0 / 18.0, 1e-7));
    TASK_CHECK(approx(res.target_x, 8.5, 1e-7));
    TASK_CHECK(approx(res.target_y, 8.5, 1e-7));

    // ...but the foremost hit is a different surface point.
    double separation = (res.visibility_point - res.target_point).length();
    TASK_CHECK(separation > 0.3);
    TASK_CHECK(approx(res.visibility_point, res.target_point, 1e-6) == false);
    return 0;
}

// The row-exposure relation holds for the whole readout interval: the tracked
// point moves vertically at constant depth so that y(t) = 9t exactly for the
// shared (s=0,r=1) schedule. The result must be "ambiguous", not a chosen
// root. Sphere C(0)=(0,4,-5), C(1)=(0,-4,-5), R=1; at t0=0.5 the center is
// (0,0,-5) and the center-pixel near hit is (0,0,-4).
static int case_motion_ambiguous_full_interval() {
    auto mat = test_material();
    hittable_list world;
    world.add(make_shared<sphere>(point3(0, 4, -5), point3(0, -4, -5), 1.0, mat));

    camera cam = make_camera9();
    motion_vector_result res = cam.motion_vector(4, 4, kFullFrame, kFullFrame, world);

    TASK_CHECK(res.status == motion_vector_status::ambiguous);
    TASK_CHECK(!res.valid);
    return 0;
}

// A stationary sphere in the world: zero screen motion, target row time
// taken from the target schedule, visibility confirmed on the same point.
static int case_motion_stationary_sphere() {
    auto mat = test_material();
    auto ball = make_shared<sphere>(point3(0, 0, -5), 1.0, mat);
    hittable_list world;
    world.add(ball);

    camera cam = make_camera9();
    rolling_frame_timing target{31.0 / 60.0, 1.0 / 3.0};
    motion_vector_result res = cam.motion_vector(4, 4, kFullFrame, target, world);

    TASK_CHECK(res.status == motion_vector_status::stationary);
    TASK_CHECK(res.valid);
    TASK_CHECK(res.current_object == ball.get());
    TASK_CHECK(res.visibility_object == ball.get());
    TASK_CHECK(approx(res.current_x, 4.5));
    TASK_CHECK(approx(res.current_y, 4.5));
    TASK_CHECK(approx(res.target_x, 4.5, 1e-9));
    TASK_CHECK(approx(res.target_y, 4.5, 1e-9));
    TASK_CHECK(approx(res.delta_x, 0.0, 1e-12));
    TASK_CHECK(approx(res.delta_y, 0.0, 1e-12));
    double expected_t = target.start + target.readout * 4.5 / 9.0;  // 41/60
    TASK_CHECK(approx(res.target_time, expected_t, 1e-12));
    TASK_CHECK(approx(res.target_time, 41.0 / 60.0, 1e-12));
    TASK_CHECK(approx(res.visibility_point, point3(0, 0, -4), 1e-8));
    return 0;
}


// ---------------------------------------------------------------------------
// visibility group
// ---------------------------------------------------------------------------

// The flagship moving ball plus a plain occlusion quad placed on the TARGET
// ray (through (4.5,4.05), t=2/3) at (0,0.25,-2.5). The quad's y-span is
// [0.10,0.40], so the current center ray (y=0) misses it: it blocks only the
// target-time reprojection ray.
static int case_visibility_target_quad() {
    auto mat = test_material();
    auto ball = make_shared<sphere>(point3(0, -1, -7), point3(0, 1, -3), 1.0, mat);
    auto blocker_mat = make_shared<lambertian>(color(1.0, 0.2, 0.2));
    auto blocker = make_shared<quad>(point3(-0.5, 0.10, -2.5),
                                     vec3(1.0, 0, 0),
                                     vec3(0, 0.30, 0),
                                     blocker_mat);

    hittable_list world;
    world.add(ball);
    world.add(blocker);

    camera cam = make_camera9();
    rolling_frame_timing target{31.0 / 60.0, 1.0 / 3.0};
    motion_vector_result res = cam.motion_vector(4, 4, kFullFrame, target, world);

    // The current frame still hits the ball (the quad is off the current ray).
    TASK_CHECK(res.current_object == ball.get());
    TASK_CHECK(approx(res.current_point, point3(0, 0, -4), 1e-9));

    // The selected algebraic answer is unchanged...
    TASK_CHECK(approx(res.target_time, 2.0 / 3.0, 1e-8));
    TASK_CHECK(approx(res.target_y, 81.0 / 20.0, 1e-7));

    // ...but the actual occlusion ray is stopped by the quad first.
    TASK_CHECK(res.status == motion_vector_status::occluded);
    TASK_CHECK(!res.valid);
    TASK_CHECK(res.visibility_object != nullptr);
    TASK_CHECK(res.visibility_object != ball.get());
    TASK_CHECK(res.visibility_object == blocker.get());
    TASK_CHECK(approx(res.visibility_point, point3(0, 0.25, -2.5), 1e-6));
    return 0;
}

// A hit box (the box() helper, six quads inside a hittable_list) placed across
// the target ray reports occlusion through the nested list traversal.
static int case_visibility_hit_box() {
    auto mat = test_material();
    auto ball = make_shared<sphere>(point3(0, -1, -7), point3(0, 1, -3), 1.0, mat);
    auto box_mat = make_shared<lambertian>(color(0.8, 0.8, 0.2));
    auto hit_box = box(point3(-0.6, 0.05, -2.6), point3(0.6, 0.35, -1.6), box_mat);

    hittable_list world;
    world.add(ball);
    world.add(hit_box);

    camera cam = make_camera9();
    rolling_frame_timing target{31.0 / 60.0, 1.0 / 3.0};
    motion_vector_result res = cam.motion_vector(4, 4, kFullFrame, target, world);

    TASK_CHECK(res.current_object == ball.get());
    TASK_CHECK(res.status == motion_vector_status::occluded);
    TASK_CHECK(!res.valid);
    TASK_CHECK(res.visibility_object != nullptr);
    TASK_CHECK(res.visibility_object != ball.get());
    // The target ray enters the box front face at z = max.z = -1.6.
    TASK_CHECK(approx(res.visibility_point.z(), -1.6, 1e-6));
    TASK_CHECK(std::fabs(res.visibility_point.x()) < 0.6);
    TASK_CHECK(res.visibility_point.y() > 0.05 && res.visibility_point.y() < 0.35);
    return 0;
}

// Empty world -> sky/background miss, reported distinctly.
static int case_visibility_sky_miss() {
    hittable_list world;
    camera cam = make_camera9();
    motion_vector_result res = cam.motion_vector(4, 4, kFullFrame,
                                                 rolling_frame_timing{0.2, 0.6},
                                                 world);
    TASK_CHECK(res.status == motion_vector_status::current_miss);
    TASK_CHECK(!res.valid);
    TASK_CHECK(res.current_object == nullptr);
    TASK_CHECK(res.visibility_object == nullptr);
    TASK_CHECK(approx(res.current_time, 0.2 + 0.6 * 4.5 / 9.0, 1e-12));
    return 0;
}

// A current hit on a primitive without a linear-sphere motion model is
// reported as unsupported rather than guessed.
static int case_visibility_unsupported_mover() {
    hittable_list world;
    auto mover = make_shared<unsupported_mover>();
    world.add(mover);

    camera cam = make_camera9();
    motion_vector_result res = cam.motion_vector(4, 4, kFullFrame, kFullFrame, world);
    TASK_CHECK(res.status == motion_vector_status::unsupported);
    TASK_CHECK(!res.valid);
    TASK_CHECK(res.current_object == mover.get());
    return 0;
}

// The same geometry must yield the same motion vector when traversed through
// a BVH node (sphere + hittable_list + BVH sharing the existing hit path).
static int case_visibility_bvh_matches_list() {
    auto mat = test_material();
    auto ball = make_shared<sphere>(point3(0, -1, -7), point3(0, 1, -3), 1.0, mat);

    hittable_list list_world;
    list_world.add(ball);
    bvh_node bvh_world(list_world);

    camera cam = make_camera9();
    rolling_frame_timing target{31.0 / 60.0, 1.0 / 3.0};

    motion_vector_result list_res =
        cam.motion_vector(4, 4, kFullFrame, target, list_world);
    motion_vector_result bvh_res =
        cam.motion_vector(4, 4, kFullFrame, target, bvh_world);

    TASK_CHECK(list_res.status == motion_vector_status::ok);
    TASK_CHECK(bvh_res.status == motion_vector_status::ok);
    TASK_CHECK(bvh_res.current_object == ball.get());
    TASK_CHECK(bvh_res.visibility_object == ball.get());

    TASK_CHECK(approx(bvh_res.target_time, list_res.target_time, 1e-12));
    TASK_CHECK(approx(bvh_res.target_x, list_res.target_x, 1e-12));
    TASK_CHECK(approx(bvh_res.target_y, list_res.target_y, 1e-12));
    TASK_CHECK(approx(bvh_res.delta_y, list_res.delta_y, 1e-12));
    TASK_CHECK(approx(bvh_res.target_point, list_res.target_point, 1e-10));
    return 0;
}


// ---------------------------------------------------------------------------
// Registration (consumed by task_support/driver.c; no main in this file).
// ---------------------------------------------------------------------------

const struct task_case task_cases[] = {
    {"timing",    "row_exposure_schedule",        case_timing_row_schedule},
    {"timing",    "ppm_beauty_entry",             case_timing_ppm_beauty_entry},
    {"motion",    "vertical_depth_handcalc",      case_motion_vertical_depth_handcalc},
    {"motion",    "double_root_earliest",         case_motion_double_root_earliest},
    {"motion",    "repeated_root_once",           case_motion_repeated_root_once},
    {"motion",    "zero_readout",                 case_motion_zero_readout},
    {"motion",    "shared_material_instances",    case_motion_shared_material},
    {"motion",    "backface_self_occlusion",      case_motion_backface_self_occlusion},
    {"motion",    "ambiguous_full_interval",      case_motion_ambiguous_full_interval},
    {"motion",    "stationary_sphere",            case_motion_stationary_sphere},
    {"visibility","target_quad_only_at_target",   case_visibility_target_quad},
    {"visibility","hit_box",                      case_visibility_hit_box},
    {"visibility","sky_miss",                     case_visibility_sky_miss},
    {"visibility","unsupported_moving_object",   case_visibility_unsupported_mover},
    {"visibility","bvh_matches_list",            case_visibility_bvh_matches_list},
};

const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
