#ifndef MINPT_TRANSPORT_H
#define MINPT_TRANSPORT_H
// Production entry point for minpt's path tracing core.
//
// The CLI (minpt.cpp) calls parse_cli_args() + render_scene(); the tests in
// tests/volume_transport.cpp build a Scene directly and call render_sample()
// or trace_scene(). All of it shares the single implementation in
// src/minpt_transport.cpp, which includes this header. Scene setup (camera,
// triangles, materials, lights, medium) is given by the caller, so no OBJ
// parsing or OpenMP runtime is required.

#include "src/minpt_core.h"

#include <cstddef>
#include <string>
#include <vector>

namespace minpt {

// Bounded homogeneous participating medium: an axis-aligned box. Rays outside
// the box travel through vacuum; vacuum length never contributes optical
// distance. Inside the box the extinction is the scalar sigma_t and the
// scattering albedo is RGB.
struct Medium {
    bool enabled = false;
    V lo{0, 0, 0};
    V hi{0, 0, 0};
    F sigma_t = 0;      // >= 0
    V albedo{1, 1, 1};  // each channel in [0,1]
    F g = 0;            // Henyey-Greenstein, -1 < g < 1
};

// One diffuse, two-sided triangle: Lambertian albedo / pi.
struct VolumeTriangle {
    V a, b, c;
    V albedo{1, 1, 1};
};

struct RenderOptions {
    int width = 1;
    int height = 1;
    int samples = 1;
    unsigned seed = 42;
    I max_path_length = 4;   // surface + volume events share this budget
};

// Per-path context passed to the production transport loop. `rng` is the
// caller's stream so results are reproducible.
struct TransportContext {
    Rng* rng = nullptr;
    Medium medium;
    I max_path_length = 4;
};

// Renders the scene through the given camera. Returns width*height radiance
// samples, row-major, bottom row first (the CLI's PFM order), one RGB value
// per pixel, averaged over `samples`.
std::vector<V> render_scene(Scene& scene, Obj& camera, const RenderOptions& opt,
                            const Medium& medium);

// Production transport entry: traces one primary ray directly and returns the
// radiance estimate. Uses the scene's materials, triangles, area lights and
// environment light.
V render_sample(Scene& scene, Obj& camera, const V& origin, const V& direction,
                const Medium& medium, I max_path_length, Rng& rng);

// Builds a triangle mesh scene from an explicit triangle list. `light_from`
// and `light_to` select the contiguous triangle range that forms the area
// light (world-space triangles); every other triangle is a diffuse surface
// with `albedo`. `ambient` adds a constant environment light. `light_emission`
// is applied to the emissive triangles. The same function is used by the CLI
// wrapper for synthetic scenes and by the tests. Returns a Scene ready for
// render_sample() / trace_scene().
struct TriangleSceneParams {
    const VolumeTriangle* triangles = nullptr;
    std::size_t triangle_count = 0;
    std::size_t light_from = 0, light_to = 0;  // [light_from, light_to)
    V light_emission{0, 0, 0};
    V diffuse_albedo{0.5, 0.5, 0.5};
    V ambient{0, 0, 0};  // constant environment radiance (may be black)
};
Scene build_triangle_scene(const TriangleSceneParams& p);

// Traces one primary ray with an explicit scene built by
// build_triangle_scene(). Thin wrapper over render_sample() with a camera
// object that samples pixels; here the ray is given directly, so the camera
// only needs its type flags. Prefer render_sample() with a real camera in the
// CLI; this overload exists for tests.
V trace_scene(Scene& scene, const V& origin, const V& direction,
              const Medium& medium, I max_path_length, Rng& rng);

// ---- medium helpers, shared by the renderer and the tests -----------------

// Parametric interval [t0,t1] of a ray inside the medium box. Returns false
// when the ray has no positive-length overlap; t0 is clamped at 0.
bool medium_interval(const Medium& m, const V& o, const V& d, F& t0, F& t1);

// Henyey-Greenstein phase value, normalized over the sphere. `cos_theta` is
// measured from the incoming propagation direction (forward scattering has
// cos_theta = 1).
F hg_eval(F g, F cos_theta);

// Samples the HG phase function around the propagation direction `wo`. g > 0
// means forward scattering. `pdf` receives the solid-angle density.
V hg_sample(F g, const V& wo, F u1, F u2, F& pdf);

// In-box (vacuum-excluded) path length of a segment of parametric length
// `tmax` starting at `o` along `d`.
F medium_length(const Medium& m, const V& o, const V& d, F tmax);

// Beer transmittance exp(-sigma_t * in-box length) over a segment.
F medium_transmittance(const Medium& m, const V& o, const V& d, F tmax);

// Free-flight distance sampling. Given the ray, the in-box entry t0 and the
// in-box length `len`, draws a distance (or reports no event within `len`)
// and returns the probability of the outcome. Used by the renderer and
// exposed so the tests can check the exponential distribution directly.
bool sample_free_flight(const Medium& m, F u, F len, F& dist, F& p_event,
                        F& p_survive);

// Parses the optional "--medium xmin ymin zmin xmax ymax zmax sigma_t
// albedo_r albedo_g albedo_b g" suffix (11 arguments). Returns true on
// success; otherwise returns false and sets `error`.
bool parse_medium_args(int argc, const char* const* argv, Medium& m,
                       std::string& error);

// Full CLI argument parsing. Positional arguments 1..19 are the original
// minpt interface; an optional --medium block may follow them. On error,
// writes a message to `error` and returns false.
struct CliOptions {
    const char* scene_path = nullptr;
    const char* env_path = nullptr;
    const char* lens_path = nullptr;
    const char* output_path = nullptr;
    int samples = 1;
    int max_path_length = 4;
    F env_rotation = 0;
    int width = 1;
    int height = 1;
    V camera_pos{0, 0, 0};
    V camera_lookat{0, 0, 0};
    F vertical_fov = 40;
    F focus_distance = 0;
    F sensor_diagonal = 0;
    F sensor_sensitivity = 1;
    Medium medium;
};
bool parse_cli_args(int argc, const char* const* argv, CliOptions& opt,
                    std::string& error);

}  // namespace minpt

#include "src/minpt_transport.cpp"

#endif  // MINPT_TRANSPORT_H
