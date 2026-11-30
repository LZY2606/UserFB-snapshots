#ifndef MARKOV_MEDIUM_H
#define MARKOV_MEDIUM_H

#include <array>

#include "vector.h"

// One phase of the two-phase Markov medium.
struct MediumPhase {
    double sigma;   // extinction coefficient [1/world length], finite, >= 0
    Vec albedo;     // single-scattering albedo, RGB, each channel in [0,1]
    double g;       // Henyey-Greenstein asymmetry parameter, [-0.9, 0.9]
};

// Unnormalised conditional phase mass, used as a row vector.
// Entries are >= 0 and the sum is <= 1 (the missing mass is absorbed).
using PhaseMass = std::array<double, 2>;

// Result of sampling one free flight through the two-phase medium.
struct MarkovFlight {
    bool collision;     // true: a real volume collision happened at `distance`
    double distance;    // collision distance, or maxDistance on escape
    unsigned phase;     // colliding phase 0/1; 2 on escape (no phase selected)
    PhaseMass posterior;// conditional phase distribution to continue with:
                        // unit vector of the selected phase after a collision,
                        // normalised survival posterior m/S after an escape
};

// Two-phase Markov medium.
//
// Inside the medium the conditional phase state is a row vector q propagated
// over a distance s as m = q * exp(A s) with
//     A = [[-sigma0-k01, k01], [k10, -sigma1-k10]]
// where k01 (k10) is the 0->1 (1->0) switching rate per unit world length.
// S = sum(m) is the probability of travelling s without a real collision and
// m_i*sigma_i is the first-collision density of phase i.  This is the exact
// Markov kernel: phase switches are not scattering events and the two
// extinction coefficients are never averaged into a single Beer coefficient.
class MarkovMedium {
public:
    // Throws std::invalid_argument on any invalid parameter.
    MarkovMedium(MediumPhase p0, MediumPhase p1, double k01, double k10);

    // Stationary distribution pi = (k10, k01) / (k01 + k10).
    PhaseMass stationary() const;

    // m = mass * exp(A * distance).  Accepts non-negative, possibly
    // unnormalised mass with sum <= 1 and never renormalises it.
    // Throws std::invalid_argument on invalid input.
    PhaseMass propagate(double distance, PhaseMass mass) const;

    // Samples a free flight starting in conditional phase distribution q
    // (must sum to 1) over a finite window [0, maxDistance], inverting the
    // total first-collision CDF 1 - S with u in (0,1).  On a collision the
    // phase is chosen from the densities m_i*sigma_i using v in (0,1).
    // Reaching the window end exactly counts as an escape.
    // Throws std::invalid_argument on invalid input.
    MarkovFlight sampleFlight(double maxDistance, PhaseMass q, double u, double v) const;

    const MediumPhase &phase(unsigned i) const { return m_phases[i]; }
    double k01() const { return m_k01; }
    double k10() const { return m_k10; }

private:
    MediumPhase m_phases[2];
    double m_k01, m_k10;
};

#endif // MARKOV_MEDIUM_H
