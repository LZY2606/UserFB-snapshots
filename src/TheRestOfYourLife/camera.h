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
#include "pdf.h"
#include "material.h"

// The refractive-connection NEE mode below is compiled only when refractive_connector.h has
// been included before this header (the task build force-includes it). Without it, this is
// exactly the original book camera, with identical behavior and random-number consumption.
#ifdef REFRACTIVE_CONNECTOR_H
#define CAMERA_REFRACTIVE_CONNECTOR 1
#endif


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

#ifdef CAMERA_REFRACTIVE_CONNECTOR
    // Enables refractive-connection next-event estimation toward the single-sided, constantly
    // emitting quad light q + a*u + b*v (the same quad that exists in the world), refracting
    // through the given dielectric windows (0 to 2, in propagation order). The caller
    // guarantees the world geometry and refractive indices match this description.
    void set_refractive_light(const point3& q, const vec3& u, const vec3& v,
                              const std::vector<refractive_window>& windows) {
        rl_q = q;
        rl_u = u;
        rl_v = v;
        rl_normal = unit_vector(cross(u, v));
        rl_area = cross(u, v).length();
        rl_windows = windows;
        refractive_mode = rl_area > 0.0;
    }

    // Disables the refractive-connection mode; rendering and random-number consumption return
    // to exactly the original behavior.
    void clear_refractive_light() {
        refractive_mode = false;
        rl_windows.clear();
    }
#endif

    void render(const hittable& world, const hittable& lights) {
        initialize();

        std::cout << "P3\n" << image_width << ' ' << image_height << "\n255\n";

        for (int j = 0; j < image_height; j++) {
            std::clog << "\rScanlines remaining: " << (image_height - j) << ' ' << std::flush;
            for (int i = 0; i < image_width; i++) {
                color pixel_color(0,0,0);
                for (int s_j = 0; s_j < sqrt_spp; s_j++) {
                    for (int s_i = 0; s_i < sqrt_spp; s_i++) {
                        ray r = get_ray(i, j, s_i, s_j);
                        pixel_color += ray_color(r, max_depth, world, lights);
                    }
                }
                write_color(std::cout, pixel_samples_scale * pixel_color);
            }
        }

        std::clog << "\rDone.                 \n";
    }

  private:
    int    image_height;         // Rendered image height
    double pixel_samples_scale;  // Color scale factor for a sum of pixel samples
    int    sqrt_spp;             // Square root of number of samples per pixel
    double recip_sqrt_spp;       // 1 / sqrt_spp
    point3 center;               // Camera center
    point3 pixel00_loc;          // Location of pixel 0, 0
    vec3   pixel_delta_u;        // Offset to pixel to the right
    vec3   pixel_delta_v;        // Offset to pixel below
    vec3   u, v, w;              // Camera frame basis vectors
    vec3   defocus_disk_u;       // Defocus disk horizontal radius
    vec3   defocus_disk_v;       // Defocus disk vertical radius

#ifdef CAMERA_REFRACTIVE_CONNECTOR
    // Refractive-connection NEE state (inactive unless set_refractive_light was called).
    bool   refractive_mode = false;
    point3 rl_q;                     // Light quad corner
    vec3   rl_u, rl_v;               // Light quad edge vectors
    vec3   rl_normal;                // Light quad unit outward normal
    double rl_area = 0.0;            // Light quad area
    std::vector<refractive_window> rl_windows;
#endif

    void initialize() {
        image_height = int(image_width / aspect_ratio);
        image_height = (image_height < 1) ? 1 : image_height;

        sqrt_spp = int(std::sqrt(samples_per_pixel));
        pixel_samples_scale = 1.0 / (sqrt_spp * sqrt_spp);
        recip_sqrt_spp = 1.0 / sqrt_spp;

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

    ray get_ray(int i, int j, int s_i, int s_j) const {
        // Construct a camera ray originating from the defocus disk and directed at a randomly
        // sampled point around the pixel location i, j for stratified sample square s_i, s_j.

        auto offset = sample_square_stratified(s_i, s_j);
        auto pixel_sample = pixel00_loc
                          + ((i + offset.x()) * pixel_delta_u)
                          + ((j + offset.y()) * pixel_delta_v);

        auto ray_origin = (defocus_angle <= 0) ? center : defocus_disk_sample();
        auto ray_direction = pixel_sample - ray_origin;
        auto ray_time = random_double();

        return ray(ray_origin, ray_direction, ray_time);
    }

    vec3 sample_square_stratified(int s_i, int s_j) const {
        // Returns the vector to a random point in the square sub-pixel specified by grid
        // indices s_i and s_j, for an idealized unit square pixel [-.5,-.5] to [+.5,+.5].

        auto px = ((s_i + random_double()) * recip_sqrt_spp) - 0.5;
        auto py = ((s_j + random_double()) * recip_sqrt_spp) - 0.5;

        return vec3(px, py, 0);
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

    color ray_color(const ray& r, int depth, const hittable& world, const hittable& lights)
    const {
        // If we've exceeded the ray bounce limit, no more light is gathered.
        if (depth <= 0)
            return color(0,0,0);

        hit_record rec;

        // If the ray hits nothing, return the background color.
        if (!world.hit(r, interval(0.001, infinity), rec))
            return background;

        scatter_record srec;
        color color_from_emission = rec.mat->emitted(r, rec, rec.u, rec.v, rec.p);

        if (!rec.mat->scatter(r, rec, srec))
            return color_from_emission;

        if (srec.skip_pdf) {
            return srec.attenuation * ray_color(srec.skip_pdf_ray, depth-1, world, lights);
        }

#ifdef CAMERA_REFRACTIVE_CONNECTOR
        if (refractive_mode)
            return color_from_emission + refractive_scatter(r, rec, srec, depth, world, lights);
#endif

        auto light_ptr = make_shared<hittable_pdf>(lights, rec.p);
        mixture_pdf p(light_ptr, srec.pdf_ptr);

        ray scattered = ray(rec.p, p.generate(), r.time());
        auto pdf_value = p.value(scattered.direction());

        double scattering_pdf = rec.mat->scattering_pdf(r, rec, scattered);

        color sample_color = ray_color(scattered, depth-1, world, lights);
        color color_from_scatter =
            (srec.attenuation * scattering_pdf * sample_color) / pdf_value;

        return color_from_emission + color_from_scatter;
    }

#ifdef CAMERA_REFRACTIVE_CONNECTOR
    // Direct lighting at a diffuse-like vertex while the refractive-connection mode is on.
    // Combines two strategies with the balance MIS heuristic, both expressed in the light
    // area measure: (1) uniform light-area sampling connected through the refractive windows,
    // (2) a cosine continuation that reaches the light through the random dielectric branches
    // of the world.
    color refractive_scatter(const ray& r_in, const hit_record& rec, const scatter_record& srec,
                             int depth, const hittable& world, const hittable& lights) const {
        color result(0,0,0);
        const double pdf_area = 1.0 / rl_area;

        // Strategy 1: uniform light-area sample plus a refractive connection.
        point3 lp = rl_q + random_double()*rl_u + random_double()*rl_v;
        auto conn = connect_refractive(rec.p, lp, rl_normal, rl_windows);
        if (conn.valid && dot(rec.normal, conn.direction) > 0.0) {
            color emission;
            if (connection_emission(rec.p, lp, conn, r_in.time(), world, emission)) {
                double pdf_other = srec.pdf_ptr->value(conn.direction)
                                 * conn.transmission * conn.domega_darea;
                ray scattered(rec.p, conn.direction, r_in.time());
                double scattering_pdf = rec.mat->scattering_pdf(r_in, rec, scattered);
                double weight = pdf_area / (pdf_area + pdf_other);
                result += (weight * conn.transmission * conn.domega_darea / pdf_area)
                        * srec.attenuation * scattering_pdf * emission;
            }
        }

        // Strategy 2: cosine continuation through the scene.
        if (depth > 1) {
            vec3 dir = srec.pdf_ptr->generate();
            double pdf_dir = srec.pdf_ptr->value(dir);
            if (pdf_dir > 0.0) {
                ray scattered(rec.p, dir, r_in.time());
                double scattering_pdf = rec.mat->scattering_pdf(r_in, rec, scattered);
                color cont = continuation_color(scattered, depth-1, world, lights,
                                                rec.p, pdf_dir);
                result += srec.attenuation * scattering_pdf * cont / pdf_dir;
            }
        }

        return result;
    }

    // Checks every segment of the connection polyline against the world over the open segment
    // (the target window or light may only appear at the segment's designated endpoint, so
    // nothing is removed from the world), and reads the emission at the light endpoint. All
    // segment rays share the incoming ray's time so moving occluders are handled.
    bool connection_emission(const point3& receiver, const point3& lp,
                             const refractive_connection& conn, double time,
                             const hittable& world, color& emission) const {
        std::vector<point3> verts;
        verts.push_back(receiver);
        for (const auto& p : conn.points)
            verts.push_back(p);
        verts.push_back(lp);

        hit_record hrec;
        for (size_t i = 0; i + 1 < verts.size(); i++) {
            vec3 seg = verts[i+1] - verts[i];
            double len = seg.length();
            if (len < 1e-8)
                return false;
            ray shadow(verts[i], seg/len, time);
            if (world.hit(shadow, interval(1e-4, len - 1e-4), hrec))
                return false;
        }

        // The open segments are clear, so the first hit beyond the last vertex must be the
        // light quad itself; read its emission for the actual radiance.
        vec3 seg = verts.back() - verts[verts.size()-2];
        double len = seg.length();
        ray eray(verts[verts.size()-2], seg/len, time);
        if (!world.hit(eray, interval(1e-4, infinity), hrec))
            return false;
        if (std::fabs(hrec.t - len) > 1e-3 || !on_light(hrec.p))
            return false;
        emission = hrec.mat->emitted(eray, hrec, hrec.u, hrec.v, hrec.p);
        return emission.length_squared() > 0.0;
    }

    // Traces the cosine-continuation sample. While the walk only crosses the designated
    // windows in propagation order (transmission branches), the chain stays compatible with
    // the connection strategy; a light hit then gets the balance MIS weight in the light area
    // measure. Any other event (reflection branch, foreign surface, wrong window order, a
    // diffuse bounce) drops the connection weight for the rest of the walk.
    color continuation_color(const ray& r0, int depth, const hittable& world,
                             const hittable& lights, const point3& receiver,
                             double pdf_dir) const {
        if (depth <= 0)
            return color(0,0,0);

        ray cur = r0;
        double p_branch = 1.0;          // product of realized discrete branch probabilities
        size_t next_window = 0;         // next window expected in propagation order
        bool clean = true;              // chain still matches the connection strategy

        for (int bounce = 0; bounce < depth; bounce++) {
            hit_record hrec;
            if (!world.hit(cur, interval(0.001, infinity), hrec))
                return background;

            color emission = hrec.mat->emitted(cur, hrec, hrec.u, hrec.v, hrec.p);
            if (emission.length_squared() > 0.0) {
                if (on_light(hrec.p) && clean && next_window == rl_windows.size()) {
                    auto conn = connect_refractive(receiver, hrec.p, rl_normal, rl_windows);
                    if (conn.valid &&
                        dot(conn.direction, unit_vector(r0.direction())) > 1.0 - 1e-9) {
                        double pdf_other = pdf_dir * p_branch * conn.domega_darea;
                        double pdf_area = 1.0 / rl_area;
                        double weight = pdf_other / (pdf_area + pdf_other);
                        return weight * emission;
                    }
                }
                return emission;   // no connection weight applies to this path
            }

            scatter_record s2;
            if (!hrec.mat->scatter(cur, hrec, s2))
                return color(0,0,0);

            if (s2.skip_pdf) {
                if (clean && next_window < rl_windows.size() &&
                    window_transmission(cur, hrec, s2.skip_pdf_ray,
                                        rl_windows[next_window], p_branch)) {
                    next_window++;
                } else {
                    clean = false;
                }
                cur = s2.skip_pdf_ray;
                continue;
            }

            // Diffuse-like surface: continue the walk normally from here; the connection
            // weight no longer applies deeper in the chain.
            return ray_color(cur, depth - bounce, world, lights);
        }

        return color(0,0,0);
    }

    // True when p lies on the designated light quad (within its finite domain).
    bool on_light(const point3& p) const {
        vec3 pq = p - rl_q;
        if (std::fabs(dot(pq, rl_normal)) > 1e-6)
            return false;
        double guu = dot(rl_u, rl_u);
        double guv = dot(rl_u, rl_v);
        double gvv = dot(rl_v, rl_v);
        double det = guu*gvv - guv*guv;
        double ra = dot(pq, rl_u);
        double rb = dot(pq, rl_v);
        double a = (ra*gvv - rb*guv) / det;
        double b = (rb*guu - ra*guv) / det;
        const double tol = 1e-6;
        return a > -tol && a < 1.0 + tol && b > -tol && b < 1.0 + tol;
    }

    // True when the specular bounce at hrec is a transmission through the expected window;
    // multiplies the discrete branch probability (1 - Schlick) into p_branch.
    bool window_transmission(const ray& r_in, const hit_record& hrec, const ray& out,
                             const refractive_window& win, double& p_branch) const {
        vec3 n = unit_vector(cross(win.u, win.v));
        vec3 pq = hrec.p - win.q;
        if (std::fabs(dot(pq, n)) > 1e-6)
            return false;
        double guu = dot(win.u, win.u);
        double guv = dot(win.u, win.v);
        double gvv = dot(win.v, win.v);
        double det = guu*gvv - guv*guv;
        double ra = dot(pq, win.u);
        double rb = dot(pq, win.v);
        double a = (ra*gvv - rb*guv) / det;
        double b = (rb*guu - ra*guv) / det;
        const double tol = 1e-6;
        if (a < -tol || a > 1.0 + tol || b < -tol || b > 1.0 + tol)
            return false;

        vec3 d_in  = unit_vector(r_in.direction());
        vec3 d_out = unit_vector(out.direction());
        double ci = dot(d_in, n);
        double co = dot(d_out, n);
        if (ci * co <= 0.0)
            return false;   // reflection branch flips the normal component; transmission keeps it

        double cosine = std::fabs(ci);
        double ratio = win.eta_before / win.eta_after;
        double r0 = (1.0 - ratio) / (1.0 + ratio);
        r0 *= r0;
        double reflectance = r0 + (1.0 - r0)*std::pow(1.0 - cosine, 5);
        p_branch *= 1.0 - reflectance;
        return true;
    }
#endif
};


#endif
