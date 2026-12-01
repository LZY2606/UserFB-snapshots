#include "markov_medium.h"

#include <algorithm>
#include <string>

namespace {

bool finiteVec3(const Vec &v) {
    return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
}

void validatePhase(const MediumPhase &p, const char *which) {
    if (!std::isfinite(p.sigma) || p.sigma < 0.0)
        throw std::invalid_argument(std::string("MarkovMedium: ") + which +
                                    " sigma must be finite and >= 0");
    if (!finiteVec3(p.albedo))
        throw std::invalid_argument(std::string("MarkovMedium: ") + which +
                                    " albedo components must be finite");
    if (p.albedo.x < 0.0 || p.albedo.x > 1.0 ||
        p.albedo.y < 0.0 || p.albedo.y > 1.0 ||
        p.albedo.z < 0.0 || p.albedo.z > 1.0)
        throw std::invalid_argument(std::string("MarkovMedium: ") + which +
                                    " albedo components must lie in [0,1]");
    if (!std::isfinite(p.g) || p.g < -0.9 || p.g > 0.9)
        throw std::invalid_argument(std::string("MarkovMedium: ") + which +
                                    " g must be finite and in [-0.9, 0.9]");
}

} // namespace

MarkovMedium::MarkovMedium(MediumPhase phase0, MediumPhase phase1,
                           double k01, double k10)
    : m_k01(k01), m_k10(k10), m_ksum(k01 + k10) {
    validatePhase(phase0, "phase0");
    validatePhase(phase1, "phase1");
    if (!std::isfinite(k01) || k01 < 0.0)
        throw std::invalid_argument("MarkovMedium: k01 must be finite and >= 0");
    if (!std::isfinite(k10) || k10 < 0.0)
        throw std::invalid_argument("MarkovMedium: k10 must be finite and >= 0");
    if (!std::isfinite(m_ksum) || m_ksum <= 0.0)
        throw std::invalid_argument("MarkovMedium: k01+k10 must be finite and > 0");

    m_phase[0] = phase0;
    m_phase[1] = phase1;

    m_pi[0] = m_k10 / m_ksum;
    m_pi[1] = m_k01 / m_ksum;

    m_a00 = -phase0.sigma - k01;
    m_a01 = k01;
    m_a10 = k10;
    m_a11 = -phase1.sigma - k10;
}

PhaseMass MarkovMedium::stationary() const { return m_pi; }

std::array<double, 4> MarkovMedium::matrixExponential(double s) const {
    if (!std::isfinite(s) || s < 0.0)
        throw std::invalid_argument("MarkovMedium::matrixExponential: distance must be finite and >= 0");

    const double a = m_a00, b = m_a01, c = m_a10, d = m_a11;
    const double tr = a + d;                 // <= 0
    const double alpha = 0.5 * tr;           // midpoint eigenvalue

    // Discriminant of the characteristic polynomial in a conditioning-safe
    // form: D = (sigma0 - sigma1 + k01 - k10)^2 + 4 k01 k10 >= 0.
    const double delta = m_phase[0].sigma - m_phase[1].sigma + m_k01 - m_k10;
    const double disc = delta * delta + 4.0 * m_k01 * m_k10;
    const double rootD = std::sqrt(disc);    // lambda+ - lambda- (>= 0)

    // lambda_\pm = alpha +/- rootD/2.  Both are <= 0 mathematically; clamp the
    // tiny rounding overshoot so exp() arguments never become positive.
    double lp = alpha + 0.5 * rootD;
    double lm = alpha - 0.5 * rootD;
    if (lp > 0.0) lp = 0.0;
    if (lm > lp) lm = lp;

    const double ep = std::exp(lp * s);      // exp(lambda+ s), slow mode
    const double em = std::exp(lm * s);      // exp(lambda- s), fast mode

    // e^{alpha s} cosh(rootD s / 2) = (ep + em) / 2.
    const double ec = 0.5 * (ep + em);

    // Coefficient K = e^{alpha s} * sinh(rootD s / 2) / (rootD / 2)
    //                = (ep - em) / rootD.
    // Near the repeated-eigenvalue limit the subtraction cancels; use
    // expm1 on em * exp(rootD*s) = ep - em instead.  At rootD == 0 the
    // analytic limit is K = s * exp(alpha s).
    double K;
    if (rootD == 0.0) {
        K = s * std::exp(alpha * s);
    } else {
        const double ds = rootD * s;
        if (ds < 1e-4) {
            K = em * std::expm1(ds) / rootD;
        } else {
            K = (ep - em) / rootD;
        }
    }

    // exp(A s) = ec * I + K * (A - alpha I).  Row-major order:
    // M = { M00, M01, M10, M11 }.
    const double b00 = a - alpha;
    const double b11 = d - alpha;
    std::array<double, 4> M = { ec + K * b00, K * b, K * c, ec + K * b11 };

    // The true matrix is non-negative with row sums <= 1 (A is a Metzler
    // generator with per-row extinction loss).  Remove only round-off level
    // excursions; this keeps downstream CDFs and posteriors free of negative
    // probabilities without touching the 1e-10 accuracy budget.
    for (int i = 0; i < 4; ++i) {
        if (!std::isfinite(M[i])) M[i] = 0.0;
        if (M[i] < 0.0) M[i] = 0.0;
        if (M[i] > 1.0) M[i] = 1.0;
    }
    return M;
}

PhaseMass MarkovMedium::propagate(double distance, PhaseMass mass) const {
    if (!std::isfinite(distance) || distance < 0.0)
        throw std::invalid_argument("MarkovMedium::propagate: distance must be finite and >= 0");
    if (!std::isfinite(mass[0]) || !std::isfinite(mass[1]) ||
        mass[0] < 0.0 || mass[1] < 0.0)
        throw std::invalid_argument("MarkovMedium::propagate: mass must be finite and non-negative");

    std::array<double, 4> M = matrixExponential(distance); // {M00,M01,M10,M11}
    PhaseMass out;
    // Row vector q times M: out[j] = sum_i q[i] * M[i][j].
    out[0] = mass[0] * M[0] + mass[1] * M[2]; // q0*M00 + q1*M10
    out[1] = mass[0] * M[1] + mass[1] * M[3]; // q0*M01 + q1*M11
    if (!std::isfinite(out[0])) out[0] = 0.0;
    if (!std::isfinite(out[1])) out[1] = 0.0;
    if (out[0] < 0.0) out[0] = 0.0;
    if (out[1] < 0.0) out[1] = 0.0;
    return out;
}

MarkovFlight MarkovMedium::sampleFlight(double maxDistance, PhaseMass q,
                                        double u, double v) const {
    if (!std::isfinite(maxDistance) || maxDistance < 0.0)
        throw std::invalid_argument("MarkovMedium::sampleFlight: maxDistance must be finite and >= 0");
    if (!std::isfinite(q[0]) || !std::isfinite(q[1]) || q[0] < 0.0 || q[1] < 0.0)
        throw std::invalid_argument("MarkovMedium::sampleFlight: q must be finite and non-negative");
    const double qsum = q[0] + q[1];
    if (!std::isfinite(qsum) || std::fabs(qsum - 1.0) > 1e-12)
        throw std::invalid_argument("MarkovMedium::sampleFlight: q must sum to 1");
    if (!std::isfinite(u) || !(u > 0.0 && u < 1.0))
        throw std::invalid_argument("MarkovMedium::sampleFlight: u must be in (0,1)");
    if (!std::isfinite(v) || !(v > 0.0 && v < 1.0))
        throw std::invalid_argument("MarkovMedium::sampleFlight: v must be in (0,1)");

    // Work with an exactly normalised local copy (tolerate round-off in q).
    PhaseMass qq = {q[0] / qsum, q[1] / qsum};

    const PhaseMass mEnd = propagate(maxDistance, qq);
    double sEnd = mEnd[0] + mEnd[1];
    if (!std::isfinite(sEnd) || sEnd < 0.0) sEnd = 0.0;
    if (sEnd > 1.0) sEnd = 1.0;
    const double fEnd = 1.0 - sEnd; // F(maxDistance) = 1 - S(maxDistance)

    auto escape = [&]() -> MarkovFlight {
        PhaseMass post;
        if (sEnd > 1e-300) {
            post[0] = mEnd[0] / sEnd;
            post[1] = 1.0 - post[0]; // enforce exact unit sum
            if (post[0] < 0.0) post[0] = 0.0;
            if (post[0] > 1.0) post[0] = 1.0;
            post[1] = 1.0 - post[0];
        } else {
            post = qq;
        }
        MarkovFlight f;
        f.collision = false;
        f.distance = maxDistance;
        f.phase = 2;
        f.posterior = post;
        return f;
    };

    // u >= F(window) means the global CDF sample lands at or beyond the
    // window end; reaching the exact end is an escape by contract.
    if (u >= fEnd)
        return escape();

    // Collision inside the open window: invert S(t) = 1 - u (equivalently
    // F(t) = u) by bisection on [0, maxDistance].  S is monotone decreasing.
    const double target = 1.0 - u;
    double lo = 0.0;
    double hi = maxDistance;
    for (int it = 0; it < 80; ++it) {
        double mid = 0.5 * (lo + hi);
        if (mid == lo || mid == hi) break; // floating bracket saturated
        PhaseMass m = propagate(mid, qq);
        double s = m[0] + m[1];
        if (s > target) lo = mid; else hi = mid;
    }
    double t = 0.5 * (lo + hi);

    // Newton polish using S'(t) = -(m0 sigma0 + m1 sigma1).
    for (int it = 0; it < 6; ++it) {
        PhaseMass m = propagate(t, qq);
        double s = m[0] + m[1];
        double density = m[0] * m_phase[0].sigma + m[1] * m_phase[1].sigma;
        if (!(density > 0.0) || !std::isfinite(density)) break;
        double tNew = t - (s - target) / (-density);
        if (!std::isfinite(tNew)) break;
        if (tNew < lo) tNew = lo;
        if (tNew > hi) tNew = hi;
        if (tNew == t) break;
        t = tNew;
    }
    if (!(t > 0.0) || t >= maxDistance) {
        // Numerically the root landed on the boundary: honour endpoint rule.
        return escape();
    }

    // Select the collision phase from the joint first-collision densities at t.
    PhaseMass mAt = propagate(t, qq);
    double d0 = mAt[0] * m_phase[0].sigma;
    double d1 = mAt[1] * m_phase[1].sigma;
    double dTot = d0 + d1;
    unsigned phase;
    if (!(dTot > 0.0) || !std::isfinite(dTot)) {
        // Defensive fallback (unreachable for a valid collision branch).
        phase = v < 0.5 ? 0u : 1u;
    } else {
        double p0 = d0 / dTot;
        if (!std::isfinite(p0)) p0 = 0.0;
        p0 = std::max(0.0, std::min(1.0, p0));
        phase = (v < p0) ? 0u : 1u;
    }

    MarkovFlight f;
    f.collision = true;
    f.distance = t;
    f.phase = phase;
    f.posterior[0] = (phase == 0u) ? 1.0 : 0.0;
    f.posterior[1] = (phase == 1u) ? 1.0 : 0.0;
    return f;
}
