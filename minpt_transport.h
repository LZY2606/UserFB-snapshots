#ifndef MINPT_TRANSPORT_H
#define MINPT_TRANSPORT_H
/*
 * minpt_transport.h - production entry points for the optional bounded
 * homogeneous participating medium.
 *
 * The legacy surface-only renderer lives in minpt.cpp.  This header exposes:
 *   - MediumConfig: one axis-aligned box of uniform participating medium;
 *   - ray/medium geometric queries used by the transport loop and tests;
 *   - the Henyey-Greenstein phase function (normalized density + sampler);
 *   - parse_medium_cli(): CLI validation for the trailing --medium block;
 *   - trace_path(): the unified surface/volume path transport loop;
 *   - render_image(): the CLI image driver, built on top of trace_path().
 *
 * No medium grid and no refractive boundary: the box only changes medium
 * occupancy.  Crossing a box face is neither a scattering vertex nor a path
 * vertex, so it never consumes the maximum path length.
 */
#include <array>
#include <cstdio>
#include <string>

namespace minpt {

/* Estimator selection for the volume vertex light connections.  The CLI
 * always uses WEIGHT_MIS; the other modes exist so tests can verify that the
 * two unbiased techniques and their balance-heuristic combination agree. */
enum WeightMode { WEIGHT_MIS = 0, WEIGHT_NEE_ONLY = 1, WEIGHT_PHASE_ONLY = 2 };

/* Axis-aligned homogeneous participating medium.  enabled == false means
 * vacuum everywhere and restores the original surface-only transport. */
struct MediumConfig {
    bool enabled = false;
    std::array<double, 3> bmin{{0.0, 0.0, 0.0}};
    std::array<double, 3> bmax{{0.0, 0.0, 0.0}};
    double sigma_t = 0.0;                         /* extinction, >= 0 */
    std::array<double, 3> albedo{{0.0, 0.0, 0.0}}; /* RGB scattering albedo */
    double g = 0.0;                               /* HG asymmetry, -1 < g < 1 */
    int weightMode = WEIGHT_MIS;
};

/* Per-path event counters; optional, pass nullptr when not needed. */
struct TraceStats {
    long long volumeEvents = 0;    /* free-flight scattering/absorption events */
    long long surfaceEvents = 0;   /* triangle intersections */
    long long phaseContinuations = 0; /* HG-sampled continuation rays */
    long long volumeNee = 0;       /* accepted next-event estimates in medium */
};

/* CLI validation/parsing.  argv points at the "--medium" token and argc is
 * the number of remaining tokens (must be 12).  On success returns an empty
 * string and fills cfg; on failure cfg.enabled is cleared and a
 * human-readable reason is returned. */
std::string parse_medium_cli(int argc, char** argv, MediumConfig& cfg);

/* Length of the overlap of ray segment [tmin,tmax] with the medium box.
 * Vacuum portions of the ray never contribute to the optical distance. */
double medium_segment_length(const MediumConfig& m, const double origin[3],
                             const double dir[3], double tmin, double tmax);

/* Beer transmittance exp(-sigma_t * L), where L is the in-box distance. */
double medium_transmittance(const MediumConfig& m, const double origin[3],
                            const double dir[3], double tmin, double tmax);

/* Distance to the first box exit for a ray starting strictly inside. */
double medium_exit_distance(const MediumConfig& m, const double origin[3],
                            const double dir[3]);

/* Whether ray segment [0,tmax) overlaps any interior of the box.  Used to
 * gate the free-flight RNG draw so rays that never touch the medium keep the
 * exact surface-only random stream. */
bool medium_has_segment(const MediumConfig& m, const double origin[3],
                        const double dir[3], double tmax);

/* Free-flight sampling over the in-box portion of ray segment [0,tmax).
 * Works for rays starting outside, inside or on a box face: the vacuum
 * prefix is skipped and only optical depth accumulated inside the box.
 * u is a caller-supplied uniform sample in [0,1).  Returns true and sets
 * tEvent when an extinction event occurs before tmax; false means the ray
 * reaches the surface at tmax or leaves the box before any event. */
bool medium_sample_event(const MediumConfig& m, const double origin[3],
                         const double dir[3], double tmax, double u,
                         double& tEvent);

/* Henyey-Greenstein phase function, per unit solid angle. */
double hg_phase(double cos_theta, double g);

/* Sample the HG phase function around incident direction wi (unit vector);
 * writes a unit outgoing direction.  g > 0 scatters forward (along wi). */
void hg_sample(double u1, double u2, const double wi[3], double g,
               double wo[3]);

} /* namespace minpt */

/* The renderer primitives V, R, Rng and Scene are defined at global scope
 * in minpt.cpp; forward-declare them here so this header stays standalone. */
struct V;
struct R;
struct Rng;
struct Scene;

/* Unified surface/volume path transport for one already-generated camera
 * ray.  max_bounces is the shared maximum path length for surface and volume
 * events; when it is reached no further vertex is generated.  Russian
 * roulette keeps its original place in the sequence, so sigma_t == 0 (or a
 * disabled medium) reproduces the original random stream and result exactly.
 * W0 is the camera-sampling throughput weight (1 for a pinhole). */
V trace_path(Scene& sc, Rng& rn, const R& camera_ray, int max_bounces,
             const minpt::MediumConfig& medium, const V& W0,
             minpt::TraceStats* stats = nullptr);

/* Image driver used by the CLI: renders w*h pixels with samples-per-pixel
 * radiance, the original per-thread RNG seeding and PFM output. */
int render_image(Scene& sc, const std::string& out_path, int samples,
                 int max_bounces, int w, int h,
                 const minpt::MediumConfig& medium);

/* ------------------------------------------------------------------ */
/* Plain-data bridge so tests can build their own small triangle scenes
 * without touching the internal renderer types (the test never includes
 * minpt.cpp).  This is a thin typed wrapper over trace_path(). */
namespace minpt {

enum BridgeKind { BRIDGE_DIFFUSE = 0, BRIDGE_MIRROR = 1, BRIDGE_EMITTER = 2 };

struct BridgeTri {
    double a[3], b[3], c[3];   /* world-space vertices, winding gives normal */
    int kind;                  /* one of BridgeKind */
    double Ke[3];              /* emission, used for BRIDGE_EMITTER */
    double Kd[3];              /* diffuse reflectance, used for BRIDGE_DIFFUSE */
};

struct BridgeScene; /* holds a renderer Scene by value, defined in minpt.cpp */

BridgeScene* bridge_make_scene(const BridgeTri* tris, size_t count);
void bridge_free_scene(BridgeScene* scene);

/* Runs `samples` independent transport paths for the same camera ray with a
 * caller-chosen fixed RNG seed, returns the sample mean radiance and
 * (optionally) the summed event counters. */
void bridge_trace(const BridgeScene* scene, const double origin[3],
                  const double dir[3], int samples, int max_bounces,
                  const MediumConfig& medium, unsigned seed,
                  double mean_out[3], TraceStats* totals);

} /* namespace minpt */

#endif /* MINPT_TRANSPORT_H */
