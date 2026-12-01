#include "markov_transport.h"

#include "material.h"
#include "objects.h"
#include "scene.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <stdexcept>

namespace {

const double SAMPLE_LO = std::ldexp(1.0, -48);         // 2^-48
const double SAMPLE_HI = 1.0 - std::ldexp(1.0, -48);  // 1 - 2^-48
const double SELF_OFFSET = 1.0e-4;
const double OCC_EPS = 1.0e-5;

bool finiteVec(const Vec &v) {
    return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
}

// Clamp a direction cosine to the valid [-1, 1] range.
double clampCos(double x) {
    if (!std::isfinite(x)) return 0.0;
    return x < -1.0 ? -1.0 : (x > 1.0 ? 1.0 : x);
}

// Total medium survival S along the in-box portion of a shadow ray.
// `qEvent` is the posterior at the shading event (carried surface posterior
// or the collision phase unit vector); when the shadow origin is outside the
// box the ray enters from outside and the stationary pi is used at entry.
double shadow_transmittance(const Ray &shadowRay, double rayLength,
                            const PhaseMass &qEvent,
                            const MarkovConfig &config) {
    MarkovBoxInterval bi = markov_box_interval(shadowRay.origin,
                                               shadowRay.direction, config.box);
    if (!bi.hit) return 1.0;
    double a = std::max(bi.tEnter, 0.0);
    double b = std::min(bi.tExit, rayLength);
    if (!(b > a)) return 1.0;
    double len = b - a;
    PhaseMass q = bi.tEnter <= 0.0 ? qEvent : config.medium->stationary();
    PhaseMass m = config.medium->propagate(len, q);
    double s = m[0] + m[1];
    if (!std::isfinite(s) || s < 0.0) return 0.0;
    if (s > 1.0) s = 1.0;
    return s;
}

// Explicit point-light contribution at a DIFF surface.  Returns linear RGB
// radiance (reflectance * cos/pi * intensity/r^2 * medium S), summed over
// lights.  Casts one finite shadow query per evaluated light.
Vec surface_direct_lighting(const ObjectIntersection &hit, const Vec &point,
                            const Vec &nShade, const PhaseMass &qAtEvent,
                            const MarkovConfig &config, MarkovStats &stats,
                            Scene &scene) {
    Vec acc(0.0, 0.0, 0.0);
    Vec reflectance = hit.m.get_colour();
    for (size_t i = 0; i < config.lights.size(); ++i) {
        const MarkovPointLight &light = config.lights[i];
        Vec toLight = light.position - point;
        double dist2 = toLight.dot(toLight);
        if (!std::isfinite(dist2) || dist2 <= 1e-24) continue;
        double dist = std::sqrt(dist2);
        Vec lDir = toLight * (1.0 / dist);
        double cosTheta = nShade.dot(lDir);
        if (!(cosTheta > 0.0)) continue;

        ++stats.shadowQueries;

        Vec shOrigin = point + nShade * SELF_OFFSET;
        Ray shadowRay(shOrigin, lDir);
        double shLen = (light.position - shOrigin).mag();
        ObjectIntersection occl = scene.intersect(shadowRay);
        if (occl.hit && occl.u < shLen - OCC_EPS) continue; // finite blocker

        double trans = shadow_transmittance(shadowRay, shLen, qAtEvent, config);
        double kernel = light.intensity / dist2 * trans * (cosTheta / M_PI);
        acc = acc + Vec(reflectance.x * kernel,
                        reflectance.y * kernel,
                        reflectance.z * kernel);
    }
    return acc;
}

// HG direct-light kernel at a volume collision: sum over lights of
// p_HG(dIn -> lDir) * intensity / r^2 * medium S (grey scalar per light).
Vec volume_light_kernel(const Vec &point, const Vec &dIn, unsigned phase,
                         const PhaseMass &qEvent,
                         const MarkovConfig &config, MarkovStats &stats,
                         Scene &scene) {
    Vec acc(0.0, 0.0, 0.0);
    double g = config.medium->phase(phase).g;
    for (size_t i = 0; i < config.lights.size(); ++i) {
        const MarkovPointLight &light = config.lights[i];
        Vec toLight = light.position - point;
        double dist2 = toLight.dot(toLight);
        if (!std::isfinite(dist2) || dist2 <= 1e-24) continue;
        double dist = std::sqrt(dist2);
        Vec lDir = toLight * (1.0 / dist);

        ++stats.shadowQueries;

        Ray shadowRay(point, lDir);
        ObjectIntersection occl = scene.intersect(shadowRay);
        if (occl.hit && occl.u < dist - OCC_EPS) continue;

        double trans = shadow_transmittance(shadowRay, dist, qEvent, config);
        double cosTheta = clampCos(dIn.dot(lDir));
        double hg = markov_hg_phase(cosTheta, g);
        double k = hg * light.intensity / dist2 * trans;
        acc = acc + Vec(k, k, k);
    }
    return acc;
}

} // namespace

void markov_validate_config(const MarkovBox &box,
                           const std::shared_ptr<const MarkovMedium> &medium,
                           const std::vector<MarkovPointLight> &lights,
                           unsigned maxEvents) {
    if (!medium)
        throw std::invalid_argument("set_markov_medium: medium must not be null");
    if (!finiteVec(box.lo) || !finiteVec(box.hi))
        throw std::invalid_argument("set_markov_medium: box coordinates must be finite");
    if (!(box.hi.x - box.lo.x > 0.0) ||
        !(box.hi.y - box.lo.y > 0.0) ||
        !(box.hi.z - box.lo.z > 0.0))
        throw std::invalid_argument("set_markov_medium: box axes must have strictly positive length");
    for (size_t i = 0; i < lights.size(); ++i) {
        if (!finiteVec(lights[i].position))
            throw std::invalid_argument("set_markov_medium: light position must be finite");
        if (!std::isfinite(lights[i].intensity) || lights[i].intensity < 0.0)
            throw std::invalid_argument("set_markov_medium: light intensity must be finite and non-negative");
    }
    if (maxEvents < 1u || maxEvents > 128u)
        throw std::invalid_argument("set_markov_medium: maxEvents must be in [1, 128]");
}

double markov_clamp_sample(double x) {
    if (!std::isfinite(x)) return 0.5;
    if (x < SAMPLE_LO) return SAMPLE_LO;
    if (x > SAMPLE_HI) return SAMPLE_HI;
    return x;
}

double markov_clamped_erand48(unsigned short *xi) {
    return markov_clamp_sample(erand48(xi));
}

double markov_hg_phase(double cosTheta, double g) {
    cosTheta = clampCos(cosTheta);
    double denom = 1.0 + g * g - 2.0 * g * cosTheta;
    if (!(denom > 0.0)) return 0.0;
    return (1.0 - g * g) / (4.0 * M_PI * std::pow(denom, 1.5));
}

Vec markov_sample_hg(const Vec &dir, double g, unsigned short *xi) {
    double r1 = markov_clamped_erand48(xi);
    double r2 = markov_clamped_erand48(xi);
    double cosTheta;
    if (std::fabs(g) < 1e-12) {
        cosTheta = 1.0 - 2.0 * r2;
    } else {
        double g2 = g * g;
        double denom = 1.0 - g + 2.0 * r2 * g;
        double s = (1.0 - g2) / denom;
        cosTheta = (1.0 + g2 - s * s) / (2.0 * g);
    }
    cosTheta = clampCos(cosTheta);
    double sinTheta = std::sqrt(std::max(0.0, 1.0 - cosTheta * cosTheta));
    double phi = 2.0 * M_PI * r1;

    Vec w = dir;
    double wm = w.mag();
    if (wm > 0.0) w = w * (1.0 / wm);
    Vec helper = std::fabs(w.x) < 0.9 ? Vec(1.0, 0.0, 0.0) : Vec(0.0, 1.0, 0.0);
    Vec u = helper.cross(w).norm();
    Vec v = w.cross(u);

    Vec d = u * (std::cos(phi) * sinTheta)
          + v * (std::sin(phi) * sinTheta)
          + w * cosTheta;
    double dm = d.mag();
    if (dm > 0.0) d = d * (1.0 / dm);
    return d;
}

MarkovBoxInterval markov_box_interval(const Vec &origin, const Vec &dir,
                                      const MarkovBox &box) {
    MarkovBoxInterval result;
    const double oa[3] = {origin.x, origin.y, origin.z};
    const double da[3] = {dir.x, dir.y, dir.z};
    const double lo[3] = {box.lo.x, box.lo.y, box.lo.z};
    const double hi[3] = {box.hi.x, box.hi.y, box.hi.z};

    double tMin = -std::numeric_limits<double>::infinity();
    double tMax =  std::numeric_limits<double>::infinity();
    for (int axis = 0; axis < 3; ++axis) {
        if (da[axis] == 0.0) {
            if (oa[axis] < lo[axis] || oa[axis] > hi[axis])
                return result; // parallel to this slab and outside it
        } else {
            double t1 = (lo[axis] - oa[axis]) / da[axis];
            double t2 = (hi[axis] - oa[axis]) / da[axis];
            if (t1 > t2) { double tmp = t1; t1 = t2; t2 = tmp; }
            tMin = std::max(tMin, t1);
            tMax = std::min(tMax, t2);
        }
    }
    if (!std::isfinite(tMin) || !std::isfinite(tMax) || tMax < tMin)
        return result;
    result.hit = true;
    result.tEnter = tMin;
    result.tExit = tMax;
    result.originInside = (tMin <= 0.0 && tMax > 0.0);
    return result;
}

Vec markov_trace_ray(Scene &scene, const MarkovConfig &config,
                     MarkovStats &stats, const Ray &ray0,
                     unsigned short *xi, MarkovRecorder *recorder,
                     unsigned long rayId) {
    Vec radiance(0.0, 0.0, 0.0);
    Vec throughput(1.0, 1.0, 1.0);
    Ray ray = ray0;
    unsigned events = 0;

    PhaseMass pi = config.medium->stationary();
    PhaseMass q = pi;       // posterior at the current ray origin inside box
    bool qValid = false;   // q is meaningful at ray.origin

    // Camera/ray origin already inside the box starts from the stationary pi.
    {
        MarkovBoxInterval bi0 = markov_box_interval(ray.origin, ray.direction, config.box);
        if (bi0.hit && bi0.originInside) {
            q = pi;
            qValid = true;
        }
    }

    auto recordEvent = [&](unsigned kind, unsigned phase, double distance,
                           const Vec &position, const PhaseMass &legQ,
                           const PhaseMass &eventQ) {
        if (!recorder) return;
        MarkovEventRecord rec;
        rec.rayId = rayId;
        rec.kind = kind;
        rec.phase = phase;
        rec.distance = distance;
        rec.position = position;
        rec.legQ = legQ;
        rec.eventQ = eventQ;
        recorder->records.push_back(rec);
    };

    // Process one real surface event.  Returns true when the path must stop
    // (EMIT reached, or the event budget is exhausted).
    auto handleSurface = [&](const ObjectIntersection &hit, const Vec &point,
                             const PhaseMass &qArrival,
                             const PhaseMass &qLeg) -> bool {
        ++events;
        ++stats.surfaceEvents;
        MaterialType mt = hit.m.get_type();
        recordEvent(1u, static_cast<unsigned>(mt),
                    (point - ray.origin).mag(), point, qLeg, qArrival);

        if (mt == EMIT) {
            radiance = radiance + throughput.mult(hit.m.get_emission());
            return true; // original EMIT is only accumulated by a real continuation
        }

        Vec nShade = hit.n.dot(ray.direction) < 0.0 ? hit.n : hit.n * -1.0;
        if (mt == DIFF) {
            Vec direct = surface_direct_lighting(hit, point, nShade, qArrival,
                                                  config, stats, scene);
            radiance = radiance + throughput.mult(direct);
        }

        if (events >= config.maxEvents)
            return true; // budget exhausted: shade this event, no continuation

        // Original material continuation rules (DIFF cosine / SPEC mirror+rough).
        throughput = throughput.mult(hit.m.get_colour());
        Vec pLocal = point;
        Ray bounced = hit.m.get_reflected_ray(ray, pLocal, hit.n, xi);
        ray = bounced;
        q = qArrival;       // carry the posterior across the direction change
        qValid = true;
        return false;
    };

    while (events < config.maxEvents) {
        ObjectIntersection surf = scene.intersect(ray);
        double tSurf = surf.hit ? surf.u : std::numeric_limits<double>::infinity();

        MarkovBoxInterval bi = markov_box_interval(ray.origin, ray.direction, config.box);
        double fwdEnter = bi.hit ? std::max(bi.tEnter, 0.0) : 0.0;
        double fwdExit = bi.hit ? bi.tExit : 0.0;
        bool boxLegAhead = bi.hit && fwdExit > fwdEnter;

        if (qValid && bi.hit && bi.originInside) {
            // ---- Medium leg starting at the current origin (inside box) ----
            double tBoxEnd = bi.tExit;
            bool surfaceWins = surf.hit && tSurf <= tBoxEnd; // exact tie: surface
            double window = surfaceWins ? tSurf : tBoxEnd;
            if (!std::isfinite(window) || window < 0.0) window = tBoxEnd;

            double u = markov_clamped_erand48(xi);
            double v = markov_clamped_erand48(xi);
            MarkovFlight flight = config.medium->sampleFlight(window, q, u, v);
            PhaseMass qLeg = q;

            if (flight.collision) {
                Vec point = ray.origin + ray.direction * flight.distance;
                unsigned phase = flight.phase;
                PhaseMass qAfter = flight.posterior; // unit vector of selected phase

                ++events;
                ++stats.collisions[phase];
                ++stats.posteriorUpdates;
                recordEvent(0u, phase, flight.distance, point, qLeg, qAfter);

                Vec kernel = volume_light_kernel(point, ray.direction, phase,
                                                  qAfter, config, stats, scene);
                // Throughput multiplies only the selected phase albedo.
                throughput = throughput.mult(config.medium->phase(phase).albedo);
                radiance = radiance + throughput.mult(kernel);

                if (events >= config.maxEvents)
                    break; // last allowed event is shaded but not continued

                Vec dOut = markov_sample_hg(ray.direction,
                                            config.medium->phase(phase).g, xi);
                ray = Ray(point, dOut);
                q = qAfter;
                qValid = true;
                continue;
            }

            // No volume collision inside the window.
            if (surfaceWins) {
                // Reached the real entity (window end == surface distance;
                // the exact-end rule makes the endpoint an escape here).
                // The no-collision evolution updates the posterior to m/S,
                // which the surface continuation must carry.
                ++stats.posteriorUpdates;
                Vec point = ray.origin + ray.direction * (surf.u > 0.0 ? surf.u : window);
                if (handleSurface(surf, point, flight.posterior, qLeg))
                    break;
                continue;
            }

            // Window ended at the invisible box boundary: leave the medium and
            // discard the phase state.
            Vec exitPoint = ray.origin + ray.direction * tBoxEnd;
            ray = Ray(exitPoint, ray.direction);
            qValid = false;
            continue;
        }

        if (boxLegAhead && fwdEnter > 0.0) {
            // ---- Outside the box with an entry ahead: vacuum until entry ----
            if (surf.hit && tSurf <= fwdEnter) {
                // Surface at or before box entry (tie -> surface priority).
                Vec point = ray.origin + ray.direction * surf.u;
                if (handleSurface(surf, point, pi, pi))
                    break;
                continue;
            }
            // Invisible boundary crossing: advance to entry, start from pi.
            Vec entryPoint = ray.origin + ray.direction * fwdEnter;
            ray = Ray(entryPoint, ray.direction);
            q = pi;
            qValid = true;
            continue;
        }

        // ---- No medium on this segment: pure vacuum ----
        if (surf.hit) {
            Vec point = ray.origin + ray.direction * surf.u;
            if (handleSurface(surf, point, pi, pi))
                break;
            continue;
        }
        break; // ray escapes to the background
    }

    return radiance;
}
