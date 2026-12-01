#ifndef MARKOV_MEDIUM_H
#define MARKOV_MEDIUM_H

// Two-phase Markov medium kernel.
//
// Phase i (i = 0,1) has scalar extinction sigma_i >= 0, RGB albedo a_i in
// [0,1] and a Henyey-Greenstein asymmetry g_i in [-0.9, 0.9].  The phase
// process is a continuous-time Markov chain with per-world-length switching
// rates k01 (0 -> 1) and k10 (1 -> 0).  Along a ray of unit direction,
// distance plays the role of time and the un-normalised surviving phase mass
// obeys
//
//     m(s) = q exp(A s),
//     A = [[-sigma0-k01, k01],
//          [ k10,        -sigma1-k10 ]].
//
// The row vector q is the conditional phase mass at the start of the segment
// (sum q == 1 for a sampled flight; propagate() itself never normalises and
// accepts un-normalised masses with sum <= 1).

#include "vector.h"

#include <array>
#include <cmath>
#include <stdexcept>

struct MediumPhase {
    double sigma;   // scalar extinction (collision rate per world length), >= 0
    Vec albedo;     // RGB single-scattering albedo, each component in [0,1]
    double g;       // HG asymmetry parameter in [-0.9, 0.9]
};

// Row phase mass: index 0 = phase 0, index 1 = phase 1.
using PhaseMass = std::array<double, 2>;

struct MarkovFlight {
    bool collision;        // true: a real volume collision happened
    double distance;      // collision distance, or maxDistance on escape
    unsigned phase;        // selected collision phase (0/1); 2 on escape
    PhaseMass posterior;  // phase posterior after the resolved flight
};

class MarkovMedium {
public:
    MarkovMedium(MediumPhase phase0, MediumPhase phase1, double k01, double k10);

    // Stationary phase distribution pi = (k10, k01) / (k01 + k10).
    PhaseMass stationary() const;

    // Return mass * exp(A * distance).  The input mass is used as-is: it may
    // be non-negative with sum <= 1 and is never normalised.
    PhaseMass propagate(double distance, PhaseMass mass) const;

    // Sample one free flight over a window of length maxDistance starting with
    // the normalised posterior q (sum q == 1).  u in (0,1) inverts the total
    // first-collision CDF F(s) = 1 - S(s) with S(s) = sum(q exp(A s)); v in
    // (0,1) selects the collision phase from the joint densities
    // m_i(s) * sigma_i.  A collision at exactly the window end is reported as
    // an escape (distance == maxDistance, phase == 2) together with the
    // normalised posterior m(maxDistance) / S(maxDistance).
    MarkovFlight sampleFlight(double maxDistance, PhaseMass q, double u, double v) const;

    // Accessors used by the transport layer and tests.
    const MediumPhase &phase(unsigned i) const { return m_phase[i]; }
    double k01() const { return m_k01; }
    double k10() const { return m_k10; }
    double kSum() const { return m_ksum; }
    bool bothSigmaZero() const {
        return m_phase[0].sigma == 0.0 && m_phase[1].sigma == 0.0;
    }

    // Row-major exp(A*s) as {M00, M01, M10, M11}.  Exposed so independent
    // numerical references can be cross-checked directly.
    std::array<double, 4> matrixExponential(double distance) const;

private:
    MediumPhase m_phase[2];
    double m_k01;
    double m_k10;
    double m_ksum;
    PhaseMass m_pi;
    double m_a00, m_a01, m_a10, m_a11;

    static bool finiteNonNegative(double x) { return std::isfinite(x) && x >= 0.0; }
};

#endif // MARKOV_MEDIUM_H
