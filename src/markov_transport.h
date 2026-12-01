#ifndef MARKOV_TRANSPORT_H
#define MARKOV_TRANSPORT_H

// Integration of the two-phase Markov medium into the original path tracer.
//
// The medium lives inside one axis-aligned box (MarkovBox); outside the box is
// vacuum.  Box boundaries are invisible: crossing them neither scatters nor
// consumes an event.  The transport routine below competes a sampled Markov
// free flight against the nearest real Scene entity (Scene::intersect, i.e.
// the original Sphere/Mesh geometry); an exact distance tie is resolved in
// favour of the surface.  DIFF/SPEC surface continuation uses the original
// Material::get_reflected_ray rules unchanged.

#include "markov_medium.h"
#include "ray.h"
#include "vector.h"

#include <cstdint>
#include <memory>
#include <vector>

class Scene;

struct MarkovBox {
    Vec lo;
    Vec hi;
};

struct MarkovPointLight {
    Vec position;
    double intensity; // scalar radiant intensity; contribution is intensity / r^2
};

struct MarkovStats {
    uint64_t collisions[2] = {0, 0}; // volume collisions resolved per phase
    uint64_t surfaceEvents = 0;      // real surface events processed
    uint64_t shadowQueries = 0;      // finite shadow rays cast to point lights
    // Posterior hand-offs produced by a resolved medium flight: one per volume
    // collision (posterior becomes the selected phase unit vector) and one per
    // flight that reaches a surface without collision (posterior becomes m/S).
    uint64_t posteriorUpdates = 0;
};

// Immutable configuration owned by Scene while markov mode is enabled.
struct MarkovConfig {
    MarkovBox box;
    std::shared_ptr<const MarkovMedium> medium;
    std::vector<MarkovPointLight> lights;
    unsigned maxEvents = 16;
};

// One observable event for logging / tests.  kind: 0 = volume collision,
// 1 = surface event.  For surfaces `phase` carries the MaterialType
// (0 DIFF, 1 SPEC, 2 EMIT); for volume events it is the selected phase 0/1.
struct MarkovEventRecord {
    unsigned long rayId = 0;
    unsigned kind = 0;
    unsigned phase = 0;
    double distance = 0.0;
    Vec position;
    PhaseMass legQ = PhaseMass{{1.0, 0.0}};  // posterior at the leg start
    PhaseMass eventQ = PhaseMass{{1.0, 0.0}}; // posterior at event resolution
};

// Optional non-owning event sink (the example uses it for markov.csv).
struct MarkovRecorder {
    std::vector<MarkovEventRecord> records;
    void clear() { records.clear(); }
};

// Validate a full configuration before it replaces the active one.  Throws
// std::invalid_argument on any illegal field.
void markov_validate_config(const MarkovBox &box,
                            const std::shared_ptr<const MarkovMedium> &medium,
                            const std::vector<MarkovPointLight> &lights,
                            unsigned maxEvents);

// Clamp an erand48 sample into [2^-48, 1 - 2^-48].
double markov_clamp_sample(double x);

// Draw one erand48 sample and clamp it as above.
double markov_clamped_erand48(unsigned short *xi);

// Normalised Henyey-Greenstein phase value p(cosTheta; g) with integral 1.
double markov_hg_phase(double cosTheta, double g);

// Sample a unit outgoing direction from the HG distribution around `dir`
// (positive g biases toward `dir`, i.e. forward).  Consumes two erand48 draws.
Vec markov_sample_hg(const Vec &dir, double g, unsigned short *xi);

// Slab test for a ray against the box.  tEnter/tExit are the ray parameters
// of the box entry/exit (tExit may be <= 0 when the origin is behind the box).
// Returns false when the ray has no forward overlap with the box.
struct MarkovBoxInterval {
    bool hit = false;
    double tEnter = 0.0;
    double tExit = 0.0;
    bool originInside = false;
};
MarkovBoxInterval markov_box_interval(const Vec &origin, const Vec &dir,
                                      const MarkovBox &box);

// Run one markov-mode path from `ray`.  Uses `scene.intersect` for all real
// geometry and updates `stats`.  `recorder` may be null.  Returns the linear
// radiance accumulated for this ray.
Vec markov_trace_ray(Scene &scene, const MarkovConfig &config,
                     MarkovStats &stats, const Ray &ray,
                     unsigned short *xi, MarkovRecorder *recorder,
                     unsigned long rayId);

#endif // MARKOV_TRANSPORT_H
