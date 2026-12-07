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
#include "refractive_connector.h"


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

    // Refractive NEE mode.  Configures the single-sided constant-emission quad light
    // described by q + a*u + b*v (a,b in [0,1]) together with the matching finite
    // dielectric windows in `windows` (propagation order receiver -> light).  The
    // caller guarantees the world contains the matching emissive quad and dielectric
    // window geometry with consistent orientation and indices.  When enabled, Lambert
    // vertices combine the refractive-connector area sample with the cosine continuation
    // through the real dielectric branches using balance MIS under light-area measure.
    using refractive_solver_fn = refractive_connection (*)(
        const point3&, const point3&, const vec3&,
        const std::vector<refractive_window>&);

    void set_refractive_light(const point3& q, const vec3& u, const vec3& v,
                              const std::vector<refractive_window>& windows) {
        refr_q = q;
        refr_u = u;
        refr_v = v;
        refr_windows = windows;
        refr_n = unit_vector(cross(u, v));
        refr_area = cross(u, v).length();
        refr_enabled = true;
        // Bound through a function pointer so TUs that only include camera.h and do
        // not link refractive_connector.cc (e.g. the baseline check) keep linking;
        // the symbol reference lives in this setter, which those TUs never call.
        refr_solver = &connect_refractive;
    }

    void clear_refractive_light() {
        refr_enabled = false;
        refr_windows.clear();
        refr_solver = nullptr;
        refr_area = 0.0;
    }

    bool refractive_light_enabled() const { return refr_enabled; }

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

    // Refractive light mode state (isolated per camera instance).
    bool                              refr_enabled = false;
    point3                            refr_q;
    vec3                              refr_u;
    vec3                              refr_v;
    vec3                              refr_n = vec3(0, 0, -1);
    double                            refr_area = 0.0;
    std::vector<refractive_window>    refr_windows;
    refractive_solver_fn              refr_solver = nullptr;

    struct continuation_trace {
        color            radiance;       // Transported radiance along the walked path
        bool             target_chain;   // Reached the configured light through the ordered windows
        point3           light_point;    // Terminal hit point on the light quad
        color            light_emission;
        std::vector<point3> window_hits; // Window patch hits in traversal order
    };

    // Walk the cosine continuation ray through the real world materials.  Specular
    // (zero-fuzz metal / dielectric) branches use the material's own random decision
    // and preserve ray.time; a later diffuse hit is delegated to ray_color.  The trace
    // only reports the ordered refractive chain when the terminal surface is the
    // configured light patch.
    continuation_trace trace_refractive_continuation(
        const ray& start, int depth, const hittable& world, const hittable& lights
    ) const {
        continuation_trace tr;
        tr.radiance = color(0, 0, 0);
        tr.target_chain = false;
        tr.light_point = point3(0, 0, 0);
        tr.light_emission = color(0, 0, 0);

        refractive_window light_patch;
        light_patch.q = refr_q;
        light_patch.u = refr_u;
        light_patch.v = refr_v;
        light_patch.eta_before = 1.0;
        light_patch.eta_after = 1.0;

        ray cur = start;
        color throughput(1, 1, 1);

        for (int remaining = depth; remaining > 0; --remaining) {
            hit_record rec;
            if (!world.hit(cur, interval(0.001, infinity), rec)) {
                tr.radiance = throughput * background;
                return tr;
            }

            color emission = rec.mat->emitted(cur, rec, rec.u, rec.v, rec.p);
            scatter_record srec;

            if (!rec.mat->scatter(cur, rec, srec)) {
                // Non-scattering terminal material (the constant-emission quad light,
                // or any other emitter).  Only the configured patch counts as the
                // refractive-chain target.
                tr.radiance = throughput * emission;
                if (refractive_point_in_window(light_patch, rec.p, 1e-5)) {
                    tr.target_chain = true;
                    tr.light_point = rec.p;
                    tr.light_emission = emission;
                }
                return tr;
            }

            if (srec.skip_pdf) {
                throughput = throughput * srec.attenuation;
                for (size_t i = 0; i < refr_windows.size(); ++i) {
                    if (refractive_point_in_window(refr_windows[i], rec.p, 1e-5)) {
                        tr.window_hits.push_back(rec.p);
                        break;
                    }
                }
                cur = srec.skip_pdf_ray;
                continue;
            }

            // A PDF (Lambert / isotropic) vertex was reached before the light: this
            // sample is indirect transport, not the ordered refractive chain.  Delegate
            // the remainder to the normal recursive renderer.
            color rest = ray_color(cur, remaining, world, lights);
            tr.radiance = throughput * rest;
            tr.target_chain = false;
            return tr;
        }

        tr.radiance = color(0, 0, 0);
        return tr;
    }

    // Read the constant light emission at the sampled light endpoint by hitting the
    // world (falling back to the separate lights list) in a narrow t window around the
    // last segment length.
    color endpoint_light_emission(
        const point3& last_segment_start, const point3& light_point,
        double time, const hittable& world, const hittable& lights
    ) const {
        vec3 diff = light_point - last_segment_start;
        double len = diff.length();
        if (!(len > 1e-12)) return color(0, 0, 0);
        vec3 dir = diff / len;
        double margin = 1e-5 * std::fmax(1.0, len);
        ray endpoint_ray(last_segment_start, dir, time);
        interval endpoint_range(len - margin, len + margin);

        color emission(0, 0, 0);
        hit_record rec;
        if (world.hit(endpoint_ray, endpoint_range, rec))
            emission = rec.mat->emitted(endpoint_ray, rec, rec.u, rec.v, rec.p);
        if (emission.length_squared() == 0.0) {
            hit_record rec2;
            if (lights.hit(endpoint_ray, endpoint_range, rec2))
                emission = rec2.mat->emitted(endpoint_ray, rec2, rec2.u, rec2.v, rec2.p);
        }
        return emission;
    }

    // Lambert shading in refractive-light mode: balance-MIS combination of (1) the
    // uniform light-area connector NEE and (2) the cosine continuation through the
    // real random dielectric branches.  Both densities are expressed w.r.t. light area.
    color refractive_lambert_color(
        const ray& r_in, const hit_record& rec, const scatter_record& srec,
        int depth, const hittable& world, const hittable& lights
    ) const {
        const color rho = srec.attenuation;
        const vec3  n_receiver = rec.normal;
        const double time = r_in.time();
        color result(0, 0, 0);

        // ---- Strategy 1: uniformly sample the light area and solve the connector ----
        {
            point3 light_sample = refr_q
                + random_double() * refr_u
                + random_double() * refr_v;

            refractive_connection conn =
                refr_solver(rec.p, light_sample, refr_n, refr_windows);

            if (conn.valid &&
                refractive_connection_visible(rec.p, light_sample, conn, time, world)) {
                point3 last_start = conn.points.empty() ? rec.p : conn.points.back();
                color light_emission = endpoint_light_emission(
                    last_start, light_sample, time, world, lights);

                double cos_receiver = dot(n_receiver, conn.direction);
                if (cos_receiver > 0.0 && light_emission.length_squared() > 0.0 &&
                    refr_area > 0.0) {
                    double p_nee = 1.0 / refr_area;
                    double p_cont = refractive_continuation_area_pdf(conn, n_receiver);
                    double w_nee = p_nee / (p_nee + p_cont);

                    // Area-measure integrand: rho * (cos/pi) * E * T * J.
                    color integrand = rho *
                        ((cos_receiver / pi) * conn.transmission * conn.domega_darea);
                    integrand = integrand * light_emission;

                    color nee_estimate = integrand / p_nee;  // integrand * area
                    result = result + (w_nee * nee_estimate);
                }
            }
        }

        // ---- Strategy 2: cosine continuation through the real dielectric branches ----
        vec3 cont_direction = srec.pdf_ptr->generate();
        double cosine_pdf = srec.pdf_ptr->value(cont_direction);
        ray cont_ray(rec.p, cont_direction, time);

        continuation_trace trace =
            trace_refractive_continuation(cont_ray, depth - 1, world, lights);

        bool used_mis_continuation = false;
        if (trace.target_chain && refr_solver != nullptr) {
            refractive_connection conn2 =
                refr_solver(rec.p, trace.light_point, refr_n, refr_windows);

            bool chain_matches = conn2.valid &&
                conn2.points.size() == refr_windows.size() &&
                trace.window_hits.size() == conn2.points.size() &&
                dot(unit_vector(cont_direction), conn2.direction) > 1.0 - 1e-6;

            if (chain_matches) {
                double scale = std::fmax(1.0, (trace.light_point - rec.p).length());
                for (size_t i = 0; i < conn2.points.size(); ++i) {
                    if ((trace.window_hits[i] - conn2.points[i]).length() > 1e-4 * scale)
                        chain_matches = false;
                }
            }

            if (chain_matches && refr_area > 0.0) {
                double p_cont = refractive_continuation_area_pdf(conn2, n_receiver);
                double p_nee = 1.0 / refr_area;
                double w_cont = p_cont / (p_nee + p_cont);

                // f(L)/p_cont collapses to rho * E for the visible all-transmitted chain
                // (the cosine pdf, the connection Jacobian and the discrete branch
                // probabilities all cancel against the continuation area density).
                color cont_estimate = rho * trace.light_emission;
                result = result + (w_cont * cont_estimate);
                used_mis_continuation = true;
            }
        }

        if (!used_mis_continuation) {
            // The cosine sample did not traverse the ordered refractive chain to the
            // configured light: keep the classic cosine-path estimator for whatever it
            // carried (indirect bounces, specular reflection branches, misses).  No
            // connector weight is reused from any other vertex or connection.
            double scattering_pdf =
                rec.mat->scattering_pdf(r_in, rec, cont_ray);
            double pdf_value = (cosine_pdf > 0.0) ? cosine_pdf : 0.0;
            if (pdf_value > 0.0) {
                result = result +
                    (rho * (scattering_pdf / pdf_value) * trace.radiance);
            }
        }

        return result;
    }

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

        // Refractive-light mode: only Lambert vertices use the connector + continuation
        // balance-MIS path.  All other PDF materials keep the original mixture estimator.
        if (refr_enabled &&
            dynamic_cast<const lambertian*>(rec.mat.get()) != nullptr) {
            return refractive_lambert_color(r, rec, srec, depth, world, lights);
        }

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
};


#endif
