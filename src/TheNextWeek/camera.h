#ifndef CAMERA_H
#define CAMERA_H
//==============================================================================================
// Originally written in 2016 by Peter Shirley <ptrshrl@gmail.com>
//
// To the extent possible under law, the author(s) have dedicated all copyright and related and
// neighboring rights to this software to the public domain worldwide. This software is
// distributed without any warranty.
//
// You should have received a copy (see file COPYING.txt) of the CC0 Public Domain Dedication
// along with this software. If not, see <http://creativecommons.org/publicdomain/zero/1.0/>.
//==============================================================================================

#include "hittable.h"
#include "material.h"

#include <algorithm>
#include <cmath>
#include <vector>


// Rolling-shutter readout timing for one frame.
//
// Continuous image coordinates use the upper-left OUTER edge as (0,0), with
// pixel centers at (i+0.5, j+0.5). A continuous row y is exposed at
//     time(y) = start + readout * y / image_height
// so `start` is the exposure time of the top edge (y=0) and the whole
// readout interval [start, start+readout] maps to y in [0, image_height].
// The contract is readout >= 0 and [start, start+readout] subset of [0,1],
// the same time domain used by ray.time and the linear moving sphere.
struct rolling_frame_timing {
    double start   = 0.0;  // s
    double readout = 0.0;  // r, non-negative full-frame readout duration
};


// Distinguishable outcomes of a rolling-shutter motion-vector query.
enum class motion_vector_status {
    ok,              // Tracked moving sphere; earliest candidate verified by an occlusion ray
    stationary,      // Current hit is a stationary sphere; zero screen motion, verified
    ambiguous,       // The row-exposure relation holds for the entire readout interval
    occluded,        // Target ray's foremost hit is a different instance/object
    self_occluded,   // Same sphere instance, but its own front side hides the tracked point
    current_miss,    // Current pixel ray hits nothing (sky/background)
    unsupported,     // Current hit has no linear moving-sphere motion model
    no_candidate,    // No root survives the camera/frame/round-trip filters
    bad_timing       // Frame timing violates the [0,1] readout contract
};


inline const char* motion_vector_status_name(motion_vector_status status) {
    switch (status) {
        case motion_vector_status::ok:             return "ok";
        case motion_vector_status::stationary:     return "stationary";
        case motion_vector_status::ambiguous:      return "ambiguous";
        case motion_vector_status::occluded:       return "occluded";
        case motion_vector_status::self_occluded:  return "self_occluded";
        case motion_vector_status::current_miss:   return "current_miss";
        case motion_vector_status::unsupported:    return "unsupported";
        case motion_vector_status::no_candidate:   return "no_candidate";
        case motion_vector_status::bad_timing:     return "bad_timing";
    }
    return "unknown";
}


// One admissible solution of "fixed sphere-local point at time t projects to
// continuous (x,y) whose row exposure is t". Candidates are returned in
// ascending time order; a repeated root is listed once.
struct motion_candidate {
    double time = 0.0;
    double x    = 0.0;
    double y    = 0.0;
};


struct motion_vector_result {
    motion_vector_status status = motion_vector_status::no_candidate;
    bool valid = false;  // true only for ok / stationary after visibility confirmation

    int    pixel_i = -1;
    int    pixel_j = -1;

    // Current frame pixel center and its true row exposure time.
    double current_x = 0.0;
    double current_y = 0.0;
    double current_time = 0.0;

    // Selected (earliest) target continuous coordinate and target time.
    double target_x = 0.0;
    double target_y = 0.0;
    double target_time = 0.0;

    // Screen-space motion vector in continuous pixel units (target - current).
    double delta_x = 0.0;
    double delta_y = 0.0;

    // World-space tracked point at both exposure times and its displacement.
    point3 current_point;
    point3 target_point;
    vec3   world_delta;

    // Every admissible candidate found in the target readout interval.
    std::vector<motion_candidate> candidates;

    // Identity/material bookkeeping used by the visibility check and tests.
    const hittable* current_object = nullptr;
    const hittable* visibility_object = nullptr;
    point3          visibility_point;
    shared_ptr<material> hit_material;

    const char* status_name() const { return motion_vector_status_name(status); }
};


class camera {
  public:
    double aspect_ratio      = 1.0;  // Ratio of image width over height
    int    image_width       = 100;  // Rendered image width in pixel count
    int    samples_per_pixel = 10;   // Count of random samples for each pixel
    int    max_depth         = 10;   // Maximum number of ray bounces into scene
    color  background;               // Scene background color

    double vfov     = 90;              // Vertical view angle (field of view)
    point3 lookfrom = point3(0,0,0);   // Point camera is looking from
    point3 lookat   = point3(0,0,-1);  // Point camera is looking at
    vec3   vup      = vec3(0,1,0);     // Camera-relative "up" direction

    double defocus_angle = 0;  // Variation angle of rays through each pixel
    double focus_dist = 10;    // Distance from camera lookfrom point to plane of perfect focus

    void render(const hittable& world) {
        initialize();

        std::cout << "P3\n" << image_width << ' ' << image_height << "\n255\n";

        for (int j = 0; j < image_height; j++) {
            std::clog << "\rScanlines remaining: " << (image_height - j) << ' ' << std::flush;
            for (int i = 0; i < image_width; i++) {
                color pixel_color(0,0,0);
                for (int sample = 0; sample < samples_per_pixel; sample++) {
                    ray r = get_ray(i, j);
                    pixel_color += ray_color(r, max_depth, world);
                }
                write_color(std::cout, pixel_samples_scale * pixel_color);
            }
        }

        std::clog << "\rDone.                 \n";
    }

    // Deterministic pinhole ray through a CONTINUOUS image coordinate (x,y),
    // with no defocus disk and no sample jitter. Pixel (i,j) center is
    // (i+0.5, j+0.5); the upper-left outer edge is (0,0).
    ray ray_for_continuous(double x, double y, double time) const {
        auto pixel_sample = pixel00_loc
                         + (x - 0.5) * pixel_delta_u
                         + (y - 0.5) * pixel_delta_v;
        return ray(center, pixel_sample - center, time);
    }

    ray ray_for_pixel_center(int i, int j, double time) const {
        return ray_for_continuous(i + 0.5, j + 0.5, time);
    }

    // Recompute the pinhole basis/viewport state. render() and motion_vector()
    // call this automatically; it is exposed so callers can construct the
    // deterministic center rays themselves (e.g. when setting up a scene).
    void initialize_camera() { initialize(); }

    // Optional rolling-shutter motion vector for one current-frame pixel.
    //
    // current_frame supplies (s,r) for the frame the pixel belongs to;
    // target_frame supplies the next frame's readout schedule. Both frames
    // share this camera's fixed position, orientation, FOV and pinhole
    // projection. The current hit is evaluated at the pixel center using the
    // row's real exposure time; the moving sphere's tracked material point is
    // then reprojected against the target row-exposure relation, all admissible
    // roots are collected, the earliest is selected, and a real occlusion ray
    // is cast into the same world to confirm the same instance and surface
    // point are the foremost target hit.
    motion_vector_result motion_vector(int i, int j,
                                       const rolling_frame_timing& current_frame,
                                       const rolling_frame_timing& target_frame,
                                       const hittable& world) {
        return motion_vector(i, j,
                             current_frame.start, current_frame.readout,
                             target_frame.start,  target_frame.readout,
                             world);
    }

    motion_vector_result motion_vector(int i, int j,
                                        double s_current, double r_current,
                                        double s_target,  double r_target,
                                        const hittable& world) {
        initialize();

        motion_vector_result result;
        result.pixel_i = i;
        result.pixel_j = j;

        const double H = double(image_height);
        const double W = double(image_width);

        result.current_x = i + 0.5;
        result.current_y = j + 0.5;
        result.current_time = s_current + r_current * result.current_y / H;

        // Validate the readout contract (tiny floating-point overshoot allowed).
        const double timing_eps = 1e-10;
        auto timing_finite = [](double v) { return std::isfinite(v); };
        if (!timing_finite(s_current) || !timing_finite(r_current) ||
            !timing_finite(s_target)  || !timing_finite(r_target) ||
            r_current < -timing_eps || r_target < -timing_eps ||
            s_current < -timing_eps || s_target < -timing_eps ||
            s_current + r_current > 1.0 + timing_eps ||
            s_target  + r_target  > 1.0 + timing_eps) {
            result.status = motion_vector_status::bad_timing;
            return result;
        }
        if (r_current < 0.0) r_current = 0.0;
        if (r_target  < 0.0) r_target  = 0.0;

        // ---- Current frame: pixel center + the row's true exposure time ----
        ray current_ray = ray_for_pixel_center(i, j, result.current_time);
        hit_record current_rec{};
        if (!world.hit(current_ray, interval(0.001, infinity), current_rec)) {
            result.status = motion_vector_status::current_miss;  // sky/background
            return result;
        }

        result.current_point  = current_rec.p;
        result.hit_material   = current_rec.mat;
        result.current_object = current_rec.object;

        linear_sphere_motion model;
        if (!current_rec.object ||
            !current_rec.object->linear_sphere_motion_model(model)) {
            // Stationary quads/boxes and any other non-linear-sphere primitive
            // cannot supply the required point trajectory.
            result.status = motion_vector_status::unsupported;
            return result;
        }

        // The sphere-local offset of the hit point stays fixed while the
        // center moves linearly: P(t) = Q + t*V with Q = C(0) + q and
        // V = center velocity.
        const vec3 velocity = model.velocity;
        const point3 center_at_current = model.center_at_zero
                                       + result.current_time * velocity;
        const vec3 fixed_offset = current_rec.p - center_at_current;
        const point3 tracked_at_zero = model.center_at_zero + fixed_offset;

        const bool stationary = velocity.near_zero();

        // ---- Stationary sphere: fixed projection, target row time only ----
        if (stationary) {
            double sx = 0.0, sy = 0.0;
            if (!project_continuous(current_rec.p, sx, sy)) {
                result.status = motion_vector_status::no_candidate;
                return result;
            }
            double t_target = s_target + r_target * sy / H;
            motion_candidate cand{t_target, sx, sy};
            result.candidates.push_back(cand);
            result.target_x = sx;
            result.target_y = sy;
            result.target_time = t_target;
            result.delta_x = sx - result.current_x;
            result.delta_y = sy - result.current_y;
            result.target_point = current_rec.p;
            result.world_delta = vec3(0, 0, 0);
            verify_target_visibility(world, result, cand, current_rec.object,
                                     model.radius);
            if (result.status == motion_vector_status::ok)
                result.status = motion_vector_status::stationary;
            return result;
        }

        // ---- Moving sphere: solve the coupled projection/readout equation ----
        //
        // Pinhole projection in the camera basis (u right, v up, w points from
        // lookat to lookfrom; the camera looks along -w). For P(t)=Q+tV:
        //   D(t)   = -dot(P-center, w) = d0 + d1*t  (depth, positive in front)
        //   Yv(t)  =  dot(P-center, v) = p0 + p1*t
        //   y(t)   = H/2 - Kv * Yv(t)/D(t),  Kv = focus_dist / |pixel_delta_v|
        // Target exposure: t = s + r*y/H = alpha - beta*Yv/D with
        //   alpha = s + r/2,  beta = r*Kv/H.
        // Multiplying by D gives the quadratic F(t) = (t-alpha)D + beta*Yv = 0:
        //   A t^2 + B t + C = 0
        const double dv_len = pixel_delta_v.length();
        const double kv = (dv_len > 1e-300) ? focus_dist / dv_len : 0.0;

        const vec3 rel0 = tracked_at_zero - center;
        const double d0 = -dot(rel0, w);
        const double d1 = -dot(velocity, w);
        const double p0 =  dot(rel0, v);
        const double p1 =  dot(velocity, v);

        const double alpha = s_target + 0.5 * r_target;
        const double beta  = r_target * kv / H;

        const double A = d1;
        const double B = d0 - alpha * d1 + beta * p1;
        const double C = -alpha * d0 + beta * p0;

        std::vector<double> root_times;

        if (r_target == 0.0) {
            // Global-shutter-like schedule: every row reads at the same time s.
            // The row coupling does not constrain y; the target time is fixed.
            root_times.push_back(s_target);
        } else {
            const double coeff_scale = std::max({1.0, std::fabs(A),
                                                     std::fabs(B),
                                                     std::fabs(C)});
            const double term_scale = std::max({1.0, std::fabs(d0), std::fabs(d1),
                                                     std::fabs(p0), std::fabs(p1),
                                                     std::fabs(alpha*d1),
                                                     std::fabs(beta*p1),
                                                     std::fabs(alpha*d0),
                                                     std::fabs(beta*p0)});

            // Identically satisfied polynomial => the relation holds for the
            // whole interval: the target cannot be uniquely determined.
            if (std::fabs(A) <= 1e-11 * term_scale &&
                std::fabs(B) <= 1e-11 * term_scale &&
                std::fabs(C) <= 1e-11 * term_scale) {
                bool identity_holds = true;
                for (double frac : {0.25, 0.5, 0.75}) {
                    double t = s_target + frac * r_target;
                    double D = d0 + d1 * t;
                    double Yv = p0 + p1 * t;
                    double residual = (t - alpha) * D + beta * Yv;
                    if (std::fabs(residual) > 1e-9 * term_scale) {
                        identity_holds = false;
                        break;
                    }
                }
                if (identity_holds && d0 + d1 * (s_target + 0.5*r_target) > 0.0) {
                    result.status = motion_vector_status::ambiguous;
                    return result;
                }
            }

            const double a_zero_eps = 1e-12 * coeff_scale;
            if (std::fabs(A) <= a_zero_eps) {
                // Degenerates to a linear equation (or a constant).
                if (std::fabs(B) > 1e-12 * coeff_scale)
                    root_times.push_back(-C / B);
            } else {
                double discriminant = B*B - 4.0*A*C;
                const double disc_scale = std::max({1.0, std::fabs(B*B),
                                                         std::fabs(4.0*A*C)});
                const double tangent_eps = 1e-10 * disc_scale;
                if (discriminant < -tangent_eps) {
                    // No real root.
                } else if (std::fabs(discriminant) <= tangent_eps) {
                    // A repeated (tangent) root: count it exactly once and use
                    // the vertex, which is far more stable than splitting the
                    // tiny discriminant into two near-equal roots.
                    root_times.push_back(-B / (2.0 * A));
                } else {
                    double sqrtd = std::sqrt(discriminant);
                    // Stable quadratic formula.
                    double q = -0.5 * (B + (B >= 0.0 ? sqrtd : -sqrtd));
                    if (q == 0.0) {
                        root_times.push_back(-B / (2.0 * A));
                    } else {
                        root_times.push_back(q / A);
                        root_times.push_back(C / q);
                    }
                }
            }

            // Sort and de-duplicate (double root counted once).
            std::sort(root_times.begin(), root_times.end());
            std::vector<double> unique_roots;
            for (double t : root_times) {
                if (!std::isfinite(t)) continue;
                if (unique_roots.empty() ||
                    std::fabs(t - unique_roots.back()) > 1e-10 *
                        std::max({1.0, std::fabs(t), std::fabs(unique_roots.back())})) {
                    unique_roots.push_back(t);
                }
            }
            root_times = std::move(unique_roots);
        }

        // ---- Filter roots: readout interval, in front, valid substitution,
        //      inside the half-open continuous frame [0,W) x [0,H) ----
        const double interval_eps = 1e-9;
        const double frame_eps = 1e-9 * std::max(1.0, std::max(W, H));
        const double sub_eps = 1e-8;

        for (double t : root_times) {
            if (t < s_target - interval_eps ||
                t > s_target + r_target + interval_eps)
                continue;

            point3 P = tracked_at_zero + t * velocity;
            double px = 0.0, py = 0.0;
            if (!project_continuous(P, px, py))
                continue;  // camera plane / behind camera: formula invalid

            double depth = -dot(P - center, w);
            if (!(depth > 1e-9))
                continue;  // behind the camera or on the projection plane

            if (r_target > 0.0) {
                double t_roundtrip = s_target + r_target * py / H;
                if (std::fabs(t_roundtrip - t) > sub_eps *
                        std::max(1.0, std::fabs(t)))
                    continue;  // substituting back does not satisfy the relation
            }

            if (px < -frame_eps || px >= W - frame_eps ||
                py < -frame_eps || py >= H - frame_eps)
                continue;  // outside the half-open image frame

            result.candidates.push_back(motion_candidate{t, px, py});
        }

        if (result.candidates.empty()) {
            result.status = motion_vector_status::no_candidate;
            return result;
        }

        // Candidates are ordered by time; take the earliest.
        const motion_candidate& chosen = result.candidates.front();
        result.target_time = chosen.time;
        result.target_x = chosen.x;
        result.target_y = chosen.y;
        result.delta_x = chosen.x - result.current_x;
        result.delta_y = chosen.y - result.current_y;
        result.target_point = tracked_at_zero + chosen.time * velocity;
        result.world_delta = result.target_point - result.current_point;

        // ---- Real occlusion ray through the chosen target coordinate ----
        verify_target_visibility(world, result, chosen, current_rec.object,
                                  model.radius);
        return result;
    }

  private:
    int    image_height;         // Rendered image height
    double pixel_samples_scale;  // Color scale factor for a sum of pixel samples
    point3 center;               // Camera center
    point3 pixel00_loc;          // Location of pixel 0, 0
    vec3   pixel_delta_u;        // Offset to pixel to the right
    vec3   pixel_delta_v;        // Offset to pixel below
    vec3   u, v, w;              // Camera frame basis vectors
    vec3   defocus_disk_u;       // Defocus disk horizontal radius
    vec3   defocus_disk_v;       // Defocus disk vertical radius

    void initialize() {
        image_height = int(image_width / aspect_ratio);
        image_height = (image_height < 1) ? 1 : image_height;

        pixel_samples_scale = 1.0 / samples_per_pixel;

        center = lookfrom;

        // Determine viewport dimensions.
        auto theta = degrees_to_radians(vfov);
        auto h = std::tan(theta/2);
        auto viewport_height = 2 * h * focus_dist;
        auto viewport_width = viewport_height * (double(image_width)/image_height);

        // Calculate the u,v,w unit basis vectors for the camera coordinate frame.
        w = unit_vector(lookfrom - lookat);
        u = unit_vector(cross(vup, w));
        v = cross(w, u);

        // Calculate the vectors across the horizontal and down the vertical viewport edges.
        vec3 viewport_u = viewport_width * u;    // Vector across viewport horizontal edge
        vec3 viewport_v = viewport_height * -v;  // Vector down viewport vertical edge

        // Calculate the horizontal and vertical delta vectors from pixel to pixel.
        pixel_delta_u = viewport_u / image_width;
        pixel_delta_v = viewport_v / image_height;

        // Calculate the location of the upper left pixel.
        auto viewport_upper_left = center - (focus_dist * w) - viewport_u/2 - viewport_v/2;
        pixel00_loc = viewport_upper_left + 0.5 * (pixel_delta_u + pixel_delta_v);

        // Calculate the camera defocus disk basis vectors.
        auto defocus_radius = focus_dist * std::tan(degrees_to_radians(defocus_angle / 2));
        defocus_disk_u = u * defocus_radius;
        defocus_disk_v = v * defocus_radius;
    }

    // Inverse pinhole projection: world point -> continuous image coordinate.
    // Returns false when the point lies on/behind the camera plane (depth <= 0).
    bool project_continuous(const point3& p, double& x, double& y) const {
        vec3 rel = p - center;
        double rw = dot(rel, w);
        if (rw >= 0.0) return false;  // w points toward the camera back; front is rw < 0
        double depth = -rw;
        double lambda = depth / focus_dist;  // rel = lambda * (pixel_sample - center)
        if (!(lambda > 1e-300)) return false;

        double du_len = pixel_delta_u.length();
        double dv_len = pixel_delta_v.length();
        if (!(du_len > 1e-300) || !(dv_len > 1e-300)) return false;

        double ru = dot(rel, u);
        double rv = dot(rel, v);

        x = image_width / 2.0 + ru / (lambda * du_len);
        y = image_height / 2.0 - rv / (lambda * dv_len);
        return std::isfinite(x) && std::isfinite(y);
    }

    // Cast the actual target occlusion ray and decide whether the foremost
    // hit is still the same instance and the same tracked sphere point.
    // On failure the result status distinguishes another blocker from the
    // sphere's own front side; later roots are never tried.
    void verify_target_visibility(const hittable& world,
                                   motion_vector_result& result,
                                   const motion_candidate& chosen,
                                   const hittable* current_object,
                                   double sphere_radius) const {
        ray target_ray = ray_for_continuous(chosen.x, chosen.y, chosen.time);

        hit_record target_rec{};
        if (!world.hit(target_ray, interval(0.001, infinity), target_rec)) {
            result.status = motion_vector_status::no_candidate;
            return;
        }

        result.visibility_object = target_rec.object;
        result.visibility_point   = target_rec.p;

        const bool same_instance = (target_rec.object != nullptr &&
                                    target_rec.object == current_object);

        const double point_tol = 1e-6 * std::max({1.0, sphere_radius,
                                                   result.target_point.length()});
        const bool same_surface_point =
            (target_rec.p - result.target_point).length() <= point_tol;

        if (same_instance && same_surface_point) {
            result.status = motion_vector_status::ok;
            result.valid = true;
        } else if (same_instance) {
            // The same sphere is foremost, but its nearest intersection is a
            // different surface point: the sphere's own front side hides the
            // originally tracked point (it is now the far root).
            result.status = motion_vector_status::self_occluded;
            result.valid = false;
        } else {
            // Another object is the foremost target hit (quad, box, ...).
            result.status = motion_vector_status::occluded;
            result.valid = false;
        }
    }

    ray get_ray(int i, int j) const {
        // Construct a camera ray originating from the defocus disk and directed at a randomly
        // sampled point around the pixel location i, j.

        auto offset = sample_square();
        auto pixel_sample = pixel00_loc
                          + ((i + offset.x()) * pixel_delta_u)
                          + ((j + offset.y()) * pixel_delta_v);

        auto ray_origin = (defocus_angle <= 0) ? center : defocus_disk_sample();
        auto ray_direction = pixel_sample - ray_origin;
        auto ray_time = random_double();

        return ray(ray_origin, ray_direction, ray_time);
    }

    vec3 sample_square() const {
        // Returns the vector to a random point in the [-.5,-.5]-[+.5,+.5] unit square.
        return vec3(random_double() - 0.5, random_double() - 0.5, 0);
    }

    vec3 sample_disk(double radius) const {
        // Returns a random point in the unit (radius 0.5) disk centered at the origin.
        return radius * random_in_unit_disk();
    }

    point3 defocus_disk_sample() const {
        // Returns a random point in the camera defocus disk.
        auto p = random_in_unit_disk();
        return center + (p[0] * defocus_disk_u) + (p[1] * defocus_disk_v);
    }

    color ray_color(const ray& r, int depth, const hittable& world) const {
        // If we've exceeded the ray bounce limit, no more light is gathered.
        if (depth <= 0)
            return color(0,0,0);

        hit_record rec;

        // If the ray hits nothing, return the background color.
        if (!world.hit(r, interval(0.001, infinity), rec))
            return background;

        ray scattered;
        color attenuation;
        color color_from_emission = rec.mat->emitted(rec.u, rec.v, rec.p);

        if (!rec.mat->scatter(r, rec, attenuation, scattered))
            return color_from_emission;

        color color_from_scatter = attenuation * ray_color(scattered, depth-1, world);

        return color_from_emission + color_from_scatter;
    }
};


#endif
