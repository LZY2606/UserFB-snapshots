#include "markov_medium.h"

#include <cmath>
#include <stdexcept>

namespace {

bool finite_double(double x) { return std::isfinite(x); }

void validate_phase(const MediumPhase &p) {
    if (!finite_double(p.sigma) || p.sigma < 0.0)
        throw std::invalid_argument("markov medium: sigma must be finite and >= 0");
    if (!finite_double(p.albedo.x) || !finite_double(p.albedo.y) || !finite_double(p.albedo.z) ||
        p.albedo.x < 0.0 || p.albedo.x > 1.0 ||
        p.albedo.y < 0.0 || p.albedo.y > 1.0 ||
        p.albedo.z < 0.0 || p.albedo.z > 1.0)
        throw std::invalid_argument("markov medium: albedo channels must be finite and in [0,1]");
    if (!finite_double(p.g) || p.g < -0.9 || p.g > 0.9)
        throw std::invalid_argument("markov medium: g must be finite and in [-0.9,0.9]");
}

} // namespace

MarkovMedium::MarkovMedium(MediumPhase p0, MediumPhase p1, double k01, double k10) {
    validate_phase(p0);
    validate_phase(p1);
    if (!finite_double(k01) || k01 < 0.0 || !finite_double(k10) || k10 < 0.0)
        throw std::invalid_argument("markov medium: switch rates must be finite and >= 0");
    if (!(k01 + k10 > 0.0))
        throw std::invalid_argument("markov medium: switch rates must not both be zero");
    m_phases[0] = p0;
    m_phases[1] = p1;
    m_k01 = k01;
    m_k10 = k10;
}

PhaseMass MarkovMedium::stationary() const {
    double s = m_k01 + m_k10;
    PhaseMass pi = {{ m_k10 / s, m_k01 / s }};
    return pi;
}

PhaseMass MarkovMedium::propagate(double distance, PhaseMass mass) const {
    if (!finite_double(distance) || distance < 0.0)
        throw std::invalid_argument("propagate: distance must be finite and >= 0");
    if (!finite_double(mass[0]) || !finite_double(mass[1]) || mass[0] < 0.0 || mass[1] < 0.0)
        throw std::invalid_argument("propagate: mass entries must be finite and >= 0");
    if (mass[0] + mass[1] > 1.0 + 1e-12)
        throw std::invalid_argument("propagate: mass sum must be <= 1");

    // Generator with killing:
    //   A = [[a, b], [c, d]] with a = -(sigma0+k01), b = k01,
    //                             c = k10,          d = -(sigma1+k10)
    const double a = -(m_phases[0].sigma + m_k01);
    const double b = m_k01;
    const double c = m_k10;
    const double d = -(m_phases[1].sigma + m_k10);

    // Closed-form exp(A*s).  The discriminant (a-d)^2 + 4bc is always >= 0,
    // so both eigenvalues l1 >= l2 are real and <= 0 (row sums of A are <= 0).
    const double mu = 0.5 * (a + d);
    const double disc = (a - d) * (a - d) + 4.0 * b * c;
    const double delta = 0.5 * std::sqrt(disc);
    const double l1 = mu + delta;
    const double l2 = mu - delta;
    const double E1 = std::exp(l1 * distance); // in [0,1], never overflows
    const double E2 = std::exp(l2 * distance);
    const double S2 = 0.5 * (E1 + E2);
    // exp(A s) = D * (A - mu*I) + S2 * I with D = (E1 - E2) / (l1 - l2).
    double D;
    const double x = delta * distance;
    if (x < 1e-4) {
        // D = exp(mu*s) * s * sinh(x)/x; series form stays exact at repeated
        // eigenvalues (delta == 0) and avoids cancellation for small x.
        const double x2 = x * x;
        D = std::exp(mu * distance) * distance *
            (1.0 + x2 * (1.0 / 6.0) + x2 * x2 * (1.0 / 120.0));
    } else {
        D = (E1 - E2) / (2.0 * delta);
    }
    const double P00 = D * (a - mu) + S2;
    const double P01 = D * b;
    const double P10 = D * c;
    const double P11 = D * (d - mu) + S2;

    PhaseMass r = {{
        mass[0] * P00 + mass[1] * P10,
        mass[0] * P01 + mass[1] * P11
    }};
    // Entries are mathematically non-negative; clamp roundoff-level negatives
    // so callers never observe a negative probability.
    if (r[0] < 0.0) r[0] = 0.0;
    if (r[1] < 0.0) r[1] = 0.0;
    return r;
}

MarkovFlight MarkovMedium::sampleFlight(double maxDistance, PhaseMass q, double u, double v) const {
    if (!finite_double(maxDistance) || maxDistance < 0.0)
        throw std::invalid_argument("sampleFlight: maxDistance must be finite and >= 0");
    if (!finite_double(q[0]) || !finite_double(q[1]) || q[0] < 0.0 || q[1] < 0.0)
        throw std::invalid_argument("sampleFlight: q entries must be finite and >= 0");
    if (std::fabs(q[0] + q[1] - 1.0) > 1e-9)
        throw std::invalid_argument("sampleFlight: q must sum to 1");
    if (!finite_double(u) || !(u > 0.0) || !(u < 1.0) ||
        !finite_double(v) || !(v > 0.0) || !(v < 1.0))
        throw std::invalid_argument("sampleFlight: u and v must lie in (0,1)");

    // Free-path CDF is F(s) = 1 - S(s); invert S(s) = 1 - u.
    const double target = 1.0 - u;
    const PhaseMass mend = propagate(maxDistance, q);
    const double send = mend[0] + mend[1];

    if (send >= target) {
        // Escape; an arrival exactly at the window end counts as escape too.
        MarkovFlight f;
        f.collision = false;
        f.distance = maxDistance;
        f.phase = 2;
        f.posterior = {{ mend[0] / send, mend[1] / send }};
        return f;
    }

    // Collision inside the window: solve S(s) = target with a safeguarded
    // Newton iteration (bisection bracket [lo, hi] as fallback).  S is
    // continuous and non-increasing, and S(0) = 1 >= target > send, so a
    // unique root exists in (0, maxDistance).
    double lo = 0.0, hi = maxDistance;
    double s = 0.5 * (lo + hi);
    PhaseMass m = propagate(s, q);
    for (int it = 0; it < 200; ++it) {
        m = propagate(s, q);
        const double S = m[0] + m[1];
        const double diff = S - target;
        if (diff > 0.0) lo = s; else hi = s;
        if (std::fabs(diff) <= 1e-13) break;
        // dS/ds = sum(m * A) = -(m0*sigma0 + m1*sigma1)
        const double dS = -(m[0] * m_phases[0].sigma + m[1] * m_phases[1].sigma);
        double sn;
        if (dS < 0.0) {
            sn = s - diff / dS;
            if (!(sn > lo && sn < hi)) sn = 0.5 * (lo + hi);
        } else {
            sn = 0.5 * (lo + hi);
        }
        if (sn == s) break;
        s = sn;
    }

    const double f0 = m[0] * m_phases[0].sigma;
    const double f1 = m[1] * m_phases[1].sigma;
    const double ft = f0 + f1;
    if (!(ft > 0.0)) {
        // Defensive: cannot happen when a collision root exists, but never
        // emit NaN/Inf if roundoff ever gets here.
        MarkovFlight f;
        f.collision = false;
        f.distance = maxDistance;
        f.phase = 2;
        f.posterior = {{ mend[0] / send, mend[1] / send }};
        return f;
    }

    MarkovFlight f;
    f.collision = true;
    f.distance = s;
    // Choose the colliding phase from the first-collision densities.
    f.phase = (v * ft < f0) ? 0u : 1u;
    // After a real collision the posterior is the selected phase's unit vector.
    f.posterior = {{ 0.0, 0.0 }};
    f.posterior[f.phase] = 1.0;
    return f;
}
