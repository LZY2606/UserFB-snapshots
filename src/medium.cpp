/*
 * src/medium.cpp - bounded homogeneous medium geometry, Henyey-Greenstein
 * phase function and CLI parsing for minpt_transport.h.
 *
 * Everything here is self-contained (plain C arrays / std types) so it can be
 * unit tested without pulling in the renderer's global types.
 */
#include "minpt_transport.h"

#include <cmath>
#include <cstdlib>
#include <string>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

namespace minpt {

namespace {
constexpr double kHuge = 1.0e10;

/* Slab interval [lo,hi] of ray o + t*d against an axis-aligned box.
 * Returns false when the ray misses the box. */
bool box_interval(const MediumConfig& m, const double o[3], const double d[3],
                  double& lo, double& hi) {
    lo = -kHuge;
    hi = kHuge;
    for (int i = 0; i < 3; ++i) {
        if (std::fabs(d[i]) < 1e-15) {
            if (o[i] < m.bmin[i] || o[i] > m.bmax[i]) return false;
            continue;
        }
        double inv = 1.0 / d[i];
        double t1 = (m.bmin[i] - o[i]) * inv;
        double t2 = (m.bmax[i] - o[i]) * inv;
        if (t1 > t2) std::swap(t1, t2);
        lo = std::max(lo, t1);
        hi = std::min(hi, t2);
        if (hi < lo) return false;
    }
    return true;
}
} /* namespace */

double medium_segment_length(const MediumConfig& m, const double origin[3],
                             const double dir[3], double tmin, double tmax) {
    if (!m.enabled || m.sigma_t == 0.0) return 0.0;
    double lo, hi;
    if (!box_interval(m, origin, dir, lo, hi)) return 0.0;
    double a = std::max(lo, tmin);
    double b = std::min(hi, tmax);
    /* Directions are normalized in this renderer, so parameter distance
     * equals geometric distance. */
    return b > a ? b - a : 0.0;
}

double medium_transmittance(const MediumConfig& m, const double origin[3],
                            const double dir[3], double tmin, double tmax) {
    double length = medium_segment_length(m, origin, dir, tmin, tmax);
    return std::exp(-m.sigma_t * length);
}

double medium_exit_distance(const MediumConfig& m, const double origin[3],
                            const double dir[3]) {
    if (!m.enabled) return kHuge;
    double best = kHuge;
    for (int i = 0; i < 3; ++i) {
        double bound = dir[i] >= 0.0 ? m.bmax[i] : m.bmin[i];
        double delta = bound - origin[i];
        if (std::fabs(dir[i]) < 1e-15) {
            if (delta < 0.0) return 0.0; /* outside on this axis */
            continue;
        }
        double t = delta / dir[i];
        if (t < 0.0) return 0.0;
        best = std::min(best, t);
    }
    return best;
}

bool medium_has_segment(const MediumConfig& m, const double origin[3],
                        const double dir[3], double tmax) {
    if (!m.enabled || m.sigma_t <= 0.0) return false;
    double lo, hi;
    if (!box_interval(m, origin, dir, lo, hi)) return false;
    return std::min(hi, tmax) > std::max(lo, 0.0);
}

bool medium_sample_event(const MediumConfig& m, const double origin[3],
                         const double dir[3], double tmax, double u,
                         double& tEvent) {
    if (!m.enabled || m.sigma_t <= 0.0) return false;
    double lo, hi;
    if (!box_interval(m, origin, dir, lo, hi)) return false;
    double t0 = std::max(lo, 0.0);
    double t1 = std::min(hi, tmax);
    if (t1 <= t0) return false;
    /* Free-flight optical depth; only the in-box segment accumulates. */
    double tau = -std::log(std::max(1e-300, 1.0 - u)) / m.sigma_t;
    if (tau >= t1 - t0) return false;
    tEvent = t0 + tau;
    return true;
}

double hg_phase(double cos_theta, double g) {
    double g2 = g * g;
    double denom = 1.0 + g2 - 2.0 * g * cos_theta;
    return (1.0 - g2) / (4.0 * M_PI * denom * std::sqrt(denom));
}

void hg_sample(double u1, double u2, const double wi[3], double g,
               double wo[3]) {
    /* Inverse-CDF sampling of cos(theta) for the HG phase function. */
    double cos_t;
    if (std::fabs(g) < 1e-6) {
        cos_t = 1.0 - 2.0 * u1;
    } else {
        double g2 = g * g;
        double s = (1.0 - g2) / (1.0 - g + 2.0 * g * u1);
        cos_t = (1.0 + g2 - s * s) / (2.0 * g);
    }
    cos_t = std::max(-1.0, std::min(1.0, cos_t));
    double sin_t = std::sqrt(std::max(0.0, 1.0 - cos_t * cos_t));
    double phi = 2.0 * M_PI * u2;

    /* Build a frame around the incident direction wi; forward scattering
     * (g > 0) leaves the ray predominantly along +wi. */
    double axis[3] = {std::fabs(wi[0]), std::fabs(wi[1]), std::fabs(wi[2])};
    int k = axis[0] <= axis[1] ? (axis[0] <= axis[2] ? 0 : 2)
                               : (axis[1] <= axis[2] ? 1 : 2);
    double u[3] = {0.0, 0.0, 0.0};
    double v[3] = {0.0, 0.0, 0.0};
    int a = (k + 1) % 3, b = (k + 2) % 3;
    double planar = std::sqrt(wi[a] * wi[a] + wi[b] * wi[b]);
    if (planar < 1e-12) {
        /* wi is (almost) exactly along axis k: use the other two axes. */
        u[a] = 1.0;
        v[b] = 1.0;
    } else {
        double inv = 1.0 / planar;
        u[a] = -wi[b] * inv;
        u[b] = wi[a] * inv;
        v[0] = wi[1] * u[2] - wi[2] * u[1];
        v[1] = wi[2] * u[0] - wi[0] * u[2];
        v[2] = wi[0] * u[1] - wi[1] * u[0];
    }
    double cp = std::cos(phi), sp = std::sin(phi);
    for (int i = 0; i < 3; ++i)
        wo[i] = sin_t * (cp * u[i] + sp * v[i]) + cos_t * wi[i];
}

std::string parse_medium_cli(int argc, char** argv, MediumConfig& cfg) {
    cfg = MediumConfig{};
    if (argc < 1 || argv[0] == nullptr || std::string(argv[0]) != "--medium")
        return "medium block must start with --medium";
    if (argc != 12)
        return "--medium expects 11 values: xmin ymin zmin xmax ymax zmax "
               "sigma_t albedo_r albedo_g albedo_b g";
    double values[11];
    for (int i = 0; i < 11; ++i) {
        const char* token = argv[i + 1];
        char* end = nullptr;
        values[i] = std::strtod(token, &end);
        if (end == token || *end != '\0' || !std::isfinite(values[i]))
            return std::string("non-numeric or non-finite medium parameter: ") +
                   token;
    }
    for (int i = 0; i < 3; ++i) {
        cfg.bmin[i] = values[i];
        cfg.bmax[i] = values[3 + i];
        if (!(cfg.bmax[i] > cfg.bmin[i]))
            return "medium box must have strictly positive extent on every "
                   "axis (xmax > xmin, ymax > ymin, zmax > zmin)";
    }
    cfg.sigma_t = values[6];
    if (cfg.sigma_t < 0.0)
        return "sigma_t must be non-negative";
    for (int i = 0; i < 3; ++i) {
        cfg.albedo[i] = values[7 + i];
        if (!(cfg.albedo[i] >= 0.0 && cfg.albedo[i] <= 1.0))
            return "scattering albedo components must lie in [0,1]";
    }
    cfg.g = values[10];
    if (!(cfg.g > -1.0 && cfg.g < 1.0))
        return "Henyey-Greenstein g must satisfy -1 < g < 1";
    cfg.enabled = true;
    return "";
}

} /* namespace minpt */
