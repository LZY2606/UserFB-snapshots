#include "markov_transport.h"

#include <cmath>
#include <stdexcept>

#include "scene.h"
#include "../lib/rand48/erand48.h"

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

MarkovStats::MarkovStats() : surfaceEvents(0), shadowQueries(0), posteriorUpdates(0) {
    collisions[0] = 0;
    collisions[1] = 0;
}

namespace {

const double kEps48 = 3.5527136788005009e-15; // 2^-48

// Draw a uniform sample clamped to [2^-48, 1 - 2^-48].
double clamped_erand(unsigned short *Xi) {
    double r = erand48(Xi);
    if (r < kEps48) return kEps48;
    if (r > 1.0 - kEps48) return 1.0 - kEps48;
    return r;
}

double get_comp(const Vec &v, int axis) {
    return axis == 0 ? v.x : (axis == 1 ? v.y : v.z);
}

void set_comp(Vec &v, int axis, double value) {
    if (axis == 0) v.x = value;
    else if (axis == 1) v.y = value;
    else v.z = value;
}

// Robust slab test against the medium box.  On a hit returns true and sets
// [t0, t1] to the entry/exit distances along the unit-direction ray; t1 > 0
// is guaranteed.  Rays parallel to a face never produce NaN.
bool box_intersect(const MarkovBox &b, const Vec &o, const Vec &d, double &t0, double &t1) {
    t0 = -1e300;
    t1 = 1e300;
    for (int a = 0; a < 3; ++a) {
        double oa = get_comp(o, a);
        double da = get_comp(d, a);
        double lo = get_comp(b.lo, a);
        double hi = get_comp(b.hi, a);
        if (da == 0.0) {
            if (oa < lo || oa > hi) return false;
        } else {
            double ta = (lo - oa) / da;
            double tb = (hi - oa) / da;
            if (ta > tb) { double tmp = ta; ta = tb; tb = tmp; }
            if (ta > t0) t0 = ta;
            if (tb < t1) t1 = tb;
            if (t0 > t1) return false;
        }
    }
    return t1 > 0.0;
}

// Snap a point that is meant to lie on the box boundary onto the exact face
// coordinates, so repeated crossings cannot accumulate drift.
Vec snap_to_box(const Vec &p, const MarkovBox &b) {
    Vec r = p;
    for (int a = 0; a < 3; ++a) {
        double lo = get_comp(b.lo, a);
        double hi = get_comp(b.hi, a);
        double c = get_comp(r, a);
        if (std::fabs(c - lo) <= 1e-9 * (1.0 + std::fabs(lo))) set_comp(r, a, lo);
        else if (std::fabs(c - hi) <= 1e-9 * (1.0 + std::fabs(hi))) set_comp(r, a, hi);
    }
    return r;
}

// Henyey-Greenstein phase function value (normalised over the sphere).
double hg_pdf(double g, double cos_theta) {
    double d = 1.0 + g * g - 2.0 * g * cos_theta;
    return (1.0 - g * g) / (4.0 * M_PI * d * std::sqrt(d));
}

// Sample the Henyey-Greenstein distribution around the forward direction w
// (positive g scatters forward, along the original propagation direction).
Vec sample_hg(double g, const Vec &w, unsigned short *Xi) {
    double u1 = clamped_erand(Xi);
    double u2 = clamped_erand(Xi);
    double cos_theta;
    if (g == 0.0) {
        cos_theta = 1.0 - 2.0 * u1;
    } else {
        double t = (1.0 - g * g) / (1.0 - g + 2.0 * g * u1);
        cos_theta = (1.0 + g * g - t * t) / (2.0 * g);
    }
    if (cos_theta < -1.0) cos_theta = -1.0;
    if (cos_theta > 1.0) cos_theta = 1.0;
    double sin_theta = std::sqrt(std::max(0.0, 1.0 - cos_theta * cos_theta));
    double phi = 2.0 * M_PI * u2;
    Vec wc = w; // operator% is non-const in this codebase
    Vec u = ((std::fabs(w.x) > 0.1 ? Vec(0, 1, 0) : Vec(1, 0, 0)) % wc).norm();
    Vec v = wc % u;
    return (u * (std::cos(phi) * sin_theta) +
            v * (std::sin(phi) * sin_theta) +
            w * cos_theta).norm();
}

// Medium transmittance along a finite segment (e.g. towards a point light).
// The portion of the segment inside the box is propagated with the same
// Markov kernel and the survival S of that kernel is returned.  The starting
// distribution is the current posterior q when the origin is inside the box,
// or the stationary distribution for a segment entering from vacuum.
double medium_transmittance(const MarkovMedium &med, const MarkovBox &box,
                            const Vec &o, const Vec &d, double maxDist,
                            const PhaseMass &q) {
    double t0, t1;
    if (!box_intersect(box, o, d, t0, t1)) return 1.0;
    double s1 = t1 < maxDist ? t1 : maxDist;
    double s0;
    PhaseMass qs;
    if (t0 <= 0.0) {
        s0 = 0.0;
        qs = q;
    } else {
        s0 = t0;
        qs = med.stationary();
    }
    if (s1 <= s0) return 1.0;
    PhaseMass m = med.propagate(s1 - s0, qs);
    return m[0] + m[1];
}

bool finite_vec(const Vec &v) {
    return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
}

} // namespace

void Scene::set_markov_medium(const MarkovBox &box,
                              std::shared_ptr<const MarkovMedium> medium,
                              const std::vector<MarkovPointLight> &lights,
                              unsigned maxEvents) {
    // Validate the complete configuration first; only replace on success.
    if (!medium)
        throw std::invalid_argument("set_markov_medium: medium is null");
    if (!finite_vec(box.lo) || !finite_vec(box.hi) ||
        !(box.hi.x > box.lo.x) || !(box.hi.y > box.lo.y) || !(box.hi.z > box.lo.z))
        throw std::invalid_argument("set_markov_medium: box axes must have strictly positive finite length");
    for (size_t i = 0; i < lights.size(); ++i) {
        const MarkovPointLight &l = lights[i];
        if (!finite_vec(l.position))
            throw std::invalid_argument("set_markov_medium: light position must be finite");
        if (!finite_vec(l.intensity) ||
            l.intensity.x < 0.0 || l.intensity.y < 0.0 || l.intensity.z < 0.0)
            throw std::invalid_argument("set_markov_medium: light intensity must be finite and non-negative");
    }
    if (maxEvents < 1 || maxEvents > 128)
        throw std::invalid_argument("set_markov_medium: maxEvents must be in [1,128]");

    m_markov_box = box;
    m_markov_medium = medium;
    m_markov_lights = lights;
    m_markov_max_events = maxEvents;
    m_markov_enabled = true;
}

void Scene::clear_markov_medium() {
    m_markov_enabled = false;
    m_markov_medium.reset();
    m_markov_lights.clear();
    m_markov_max_events = 1;
}

void Scene::reset_markov_stats() {
    m_markov_stats = MarkovStats();
}

const MarkovStats &Scene::markov_stats() const {
    return m_markov_stats;
}

// Iterative Markov-mode transport.  Every real volume or surface event
// consumes one of the maxEvents budget; invisible box boundary crossings do
// not.  No Russian roulette is used: the finite event count is the defined
// truncation of the integral.
Vec Scene::trace_ray_markov(const Ray &ray, unsigned short *Xi) {
    const MarkovMedium &med = *m_markov_medium;
    const MarkovBox &box = m_markov_box;

    Vec L(0, 0, 0);
    Vec throughput(1, 1, 1);
    PhaseMass q = med.stationary();
    Ray r = ray;
    unsigned events = 0;

    for (int guard = 0; guard < 100000; ++guard) {
        double tb0, tb1;
        bool boxHit = box_intersect(box, r.origin, r.direction, tb0, tb1);
        ObjectIntersection isct = intersect(r);
        double tSurf = isct.hit ? isct.u : 1e300;
        bool inside = boxHit && tb0 <= 0.0;

        if (!inside && boxHit && tb0 < tSurf) {
            // Invisible box entry from vacuum: start from the stationary
            // distribution.  Not an event; consumes no budget.
            r.origin = snap_to_box(r.origin + r.direction * tb0, box);
            q = med.stationary();
            ++m_markov_stats.posteriorUpdates;
            continue;
        }

        if (inside) {
            // Compete the medium segment against the nearest solid along the
            // same straight line (world lengths, unit direction).
            double segLen = tb1 < tSurf ? tb1 : tSurf;
            double u = clamped_erand(Xi);
            double v = clamped_erand(Xi);
            MarkovFlight f = med.sampleFlight(segLen, q, u, v);
            q = f.posterior;
            ++m_markov_stats.posteriorUpdates;

            if (f.collision) {
                // Real volume collision: a genuine event.
                ++events;
                ++m_markov_stats.collisions[f.phase];
                const MediumPhase &ph = med.phase(f.phase);
                Vec x = r.origin + r.direction * f.distance;

                // Explicit point-light lighting of the volume event.
                for (size_t li = 0; li < m_markov_lights.size(); ++li) {
                    const MarkovPointLight &light = m_markov_lights[li];
                    Vec lv = light.position - x;
                    double r2 = lv.dot(lv);
                    if (!(r2 > 0.0)) continue;
                    double dist = std::sqrt(r2);
                    Vec l = lv * (1.0 / dist);
                    ++m_markov_stats.shadowQueries;
                    ObjectIntersection sh = intersect(Ray(x, l));
                    if (sh.hit && sh.u < dist) continue; // finite solid occluder
                    double T = medium_transmittance(med, box, x, l, dist, q);
                    double hg = hg_pdf(ph.g, r.direction.dot(l));
                    L = L + throughput.mult(ph.albedo).mult(light.intensity) * (hg * T / r2);
                }

                if (events >= m_markov_max_events) return L;
                // Survival was already decided by sampling; only the selected
                // phase's albedo scales the throughput.  Never multiply by S.
                throughput = throughput.mult(ph.albedo);
                r = Ray(x, sample_hg(ph.g, r.direction, Xi));
                continue;
            }

            if (!(tSurf <= tb1)) {
                // Invisible box exit: the phase state is discarded outside.
                r.origin = snap_to_box(r.origin + r.direction * tb1, box);
                continue;
            }
            // Otherwise the flight ended exactly at a solid (ties go to the
            // surface): fall through to the surface event below.
        }

        if (!isct.hit) return L;

        // Real surface event.
        ++events;
        ++m_markov_stats.surfaceEvents;
        Vec x = r.origin + r.direction * isct.u;
        Material mat = isct.m;

        if (mat.get_type() == EMIT) {
            // Emission is only ever collected by real continuations.
            L = L + throughput.mult(mat.get_emission());
            return L;
        }

        Vec colour = mat.get_colour();

        if (mat.get_type() == DIFF) {
            // Explicit point-light lighting of the diffuse surface event.
            Vec nl = isct.n.dot(r.direction) < 0 ? isct.n : isct.n * -1;
            for (size_t li = 0; li < m_markov_lights.size(); ++li) {
                const MarkovPointLight &light = m_markov_lights[li];
                Vec lv = light.position - x;
                double r2 = lv.dot(lv);
                if (!(r2 > 0.0)) continue;
                double dist = std::sqrt(r2);
                Vec l = lv * (1.0 / dist);
                double cos = nl.dot(l);
                if (cos <= 0.0) continue;
                ++m_markov_stats.shadowQueries;
                ObjectIntersection sh = intersect(Ray(x, l));
                if (sh.hit && sh.u < dist) continue; // finite solid occluder
                double T = medium_transmittance(med, box, x, l, dist, q);
                L = L + throughput.mult(colour).mult(light.intensity) * (cos * T / (M_PI * r2));
            }
        }

        if (events >= m_markov_max_events) return L;
        throughput = throughput.mult(colour);
        // The conditional posterior q is kept across the redirection; it is
        // only discarded when the path actually leaves the box.
        r = mat.get_reflected_ray(r, x, isct.n, Xi);
    }
    return L;
}
