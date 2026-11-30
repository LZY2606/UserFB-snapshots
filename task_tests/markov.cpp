// Tests for the two-phase Markov medium: kernel, flights, transport.
//
// Random comparisons state their sample size N and error basis inline.
// Unless noted otherwise the tolerance is 5 standard deviations of a
// binomial proportion, sigma = sqrt(p(1-p)/N) (central limit theorem);
// the per-check false-failure probability is then ~3e-7.

#include <cmath>
#include <cstdio>
#include <memory>
#include <stdexcept>
#include <vector>

#include "task_support/check.h"
#include "src/markov_medium.h"
#include "src/markov_transport.h"
#include "src/scene.h"
#include "lib/rand48/erand48.h"

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

namespace {

// ---------------------------------------------------------------------------
// Independent reference matrix exponential (scaling & squaring with a Taylor
// polynomial).  Used to validate the closed-form kernel in MarkovMedium.
// ---------------------------------------------------------------------------
struct RefMat { double a00, a01, a10, a11; };

RefMat ref_mul(const RefMat &A, const RefMat &B) {
    RefMat R;
    R.a00 = A.a00 * B.a00 + A.a01 * B.a10;
    R.a01 = A.a00 * B.a01 + A.a01 * B.a11;
    R.a10 = A.a10 * B.a00 + A.a11 * B.a10;
    R.a11 = A.a10 * B.a01 + A.a11 * B.a11;
    return R;
}

RefMat ref_expm(RefMat A, double s) {
    RefMat M = { A.a00 * s, A.a01 * s, A.a10 * s, A.a11 * s };
    double norm = std::max(std::fabs(M.a00) + std::fabs(M.a01),
                           std::fabs(M.a10) + std::fabs(M.a11));
    int k = 0;
    while (norm > 0.25 && k < 80) {
        M.a00 *= 0.5; M.a01 *= 0.5; M.a10 *= 0.5; M.a11 *= 0.5;
        norm *= 0.5;
        ++k;
    }
    RefMat R = { 1.0, 0.0, 0.0, 1.0 };
    RefMat T = { 1.0, 0.0, 0.0, 1.0 };
    for (int n = 1; n <= 40; ++n) {
        T = ref_mul(T, M);
        double inv = 1.0 / n;
        T.a00 *= inv; T.a01 *= inv; T.a10 *= inv; T.a11 *= inv;
        R.a00 += T.a00; R.a01 += T.a01; R.a10 += T.a10; R.a11 += T.a11;
    }
    for (int i = 0; i < k; ++i) R = ref_mul(R, R);
    return R;
}

RefMat generator_of(double s0, double s1, double k01, double k10) {
    RefMat A = { -(s0 + k01), k01, k10, -(s1 + k10) };
    return A;
}

PhaseMass ref_propagate(RefMat A, double s, PhaseMass q) {
    RefMat P = ref_expm(A, s);
    PhaseMass r = {{ q[0] * P.a00 + q[1] * P.a10,
                     q[0] * P.a01 + q[1] * P.a11 }};
    return r;
}

// First-collision CDF per phase, F_i(s) = integral_0^s [q exp(A t)]_i sigma_i
// dt, integrated with Simpson's rule on the reference exponential.
void ref_collision_cdf(RefMat A, PhaseMass q, double s0, double s1, double s, double F[2]) {
    const int n = 4096; // Simpson error O(h^4), far below the test tolerances
    double h = s / n;
    double acc0 = 0.0, acc1 = 0.0;
    for (int i = 0; i <= n; ++i) {
        PhaseMass m = ref_propagate(A, i * h, q);
        double w = (i == 0 || i == n) ? 1.0 : (i % 2 ? 4.0 : 2.0);
        acc0 += w * m[0] * s0;
        acc1 += w * m[1] * s1;
    }
    F[0] = acc0 * h / 3.0;
    F[1] = acc1 * h / 3.0;
}

template <typename F>
bool throws_invalid(F f) {
    try { f(); }
    catch (const std::invalid_argument &) { return true; }
    catch (...) { return false; }
    return false;
}

bool finite2(PhaseMass m) {
    return std::isfinite(m[0]) && std::isfinite(m[1]);
}

MediumPhase ph(double sigma, double alb, double g) {
    MediumPhase p = { sigma, Vec(alb, alb, alb), g };
    return p;
}

// ---------------------------------------------------------------------------
// kernel group
// ---------------------------------------------------------------------------

int kernel_validation() {
    MediumPhase good0 = ph(0.5, 0.6, 0.3);
    MediumPhase good1 = ph(0.0, 0.0, -0.9);

    // Valid edge configurations must construct.
    TASK_CHECK(!throws_invalid([&] { MarkovMedium m(good0, good1, 0.0, 0.5); }));
    TASK_CHECK(!throws_invalid([&] { MarkovMedium m(good0, good1, 0.5, 0.0); }));
    TASK_CHECK(!throws_invalid([&] { MarkovMedium m(ph(0, 0, 0.9), ph(3, 1, -0.9), 0.1, 0.2); }));

    // Invalid phase parameters.
    TASK_CHECK(throws_invalid([&] { MarkovMedium m(ph(-1e-9, 0.5, 0), good1, 0.1, 0.2); }));
    TASK_CHECK(throws_invalid([&] { MarkovMedium m(ph(NAN, 0.5, 0), good1, 0.1, 0.2); }));
    TASK_CHECK(throws_invalid([&] { MarkovMedium m(ph(INFINITY, 0.5, 0), good1, 0.1, 0.2); }));
    TASK_CHECK(throws_invalid([&] { MarkovMedium m(ph(0.5, -0.1, 0), good1, 0.1, 0.2); }));
    TASK_CHECK(throws_invalid([&] { MarkovMedium m(ph(0.5, 1.1, 0), good1, 0.1, 0.2); }));
    TASK_CHECK(throws_invalid([&] { MarkovMedium m(ph(0.5, NAN, 0), good1, 0.1, 0.2); }));
    TASK_CHECK(throws_invalid([&] { MarkovMedium m(ph(0.5, 0.5, 0.91), good1, 0.1, 0.2); }));
    TASK_CHECK(throws_invalid([&] { MarkovMedium m(ph(0.5, 0.5, -0.91), good1, 0.1, 0.2); }));
    TASK_CHECK(throws_invalid([&] { MarkovMedium m(ph(0.5, 0.5, NAN), good1, 0.1, 0.2); }));
    // Invalid switching rates.
    TASK_CHECK(throws_invalid([&] { MarkovMedium m(good0, good1, -0.1, 0.2); }));
    TASK_CHECK(throws_invalid([&] { MarkovMedium m(good0, good1, 0.1, -0.2); }));
    TASK_CHECK(throws_invalid([&] { MarkovMedium m(good0, good1, 0.0, 0.0); }));
    TASK_CHECK(throws_invalid([&] { MarkovMedium m(good0, good1, NAN, 0.2); }));
    TASK_CHECK(throws_invalid([&] { MarkovMedium m(good0, good1, 0.1, INFINITY); }));

    // Stationary distribution pi = (k10, k01) / (k01 + k10).
    MarkovMedium m(good0, good1, 0.25, 0.75);
    PhaseMass pi = m.stationary();
    TASK_CHECK(std::fabs(pi[0] - 0.75) < 1e-15 && std::fabs(pi[1] - 0.25) < 1e-15);

    // propagate argument validation.
    PhaseMass half = {{ 0.5, 0.5 }};
    TASK_CHECK(throws_invalid([&] { m.propagate(-1.0, half); }));
    TASK_CHECK(throws_invalid([&] { m.propagate(NAN, half); }));
    TASK_CHECK(throws_invalid([&] { m.propagate(INFINITY, half); }));
    TASK_CHECK(throws_invalid([&] { m.propagate(1.0, PhaseMass{{ -0.1, 0.5 }}); }));
    TASK_CHECK(throws_invalid([&] { m.propagate(1.0, PhaseMass{{ 0.6, 0.6 }}); }));
    TASK_CHECK(throws_invalid([&] { m.propagate(1.0, PhaseMass{{ NAN, 0.5 }}); }));

    // propagate must not renormalise: scaling the input scales the output.
    PhaseMass a = m.propagate(0.7, PhaseMass{{ 0.2, 0.3 }});
    PhaseMass b = m.propagate(0.7, PhaseMass{{ 0.4, 0.6 }});
    TASK_CHECK(std::fabs(2.0 * a[0] - b[0]) < 1e-12 && std::fabs(2.0 * a[1] - b[1]) < 1e-12);
    TASK_CHECK(a[0] + a[1] <= 0.5 + 1e-12);
    return 0;
}

int kernel_expm_reference() {
    // Parameter regimes: equal sigmas; one sigma zero; one-way switching;
    // exactly repeated eigenvalues; a general mix.
    const double S[5] = { 2.0, 0.0, 1.0, 3.0, 0.7 };
    const double T[5] = { 2.0, 1.5, 2.0, 1.0, 2.3 };
    const double K01[5] = { 0.7, 0.8, 0.0, 0.0, 1.1 };
    const double K10[5] = { 1.3, 0.4, 0.9, 2.0, 0.6 };
    const double dists[8] = { 0.0, 1e-12, 1e-6, 0.37, 1.0, 5.5, 100.0, 1e6 };
    const double qs[5][2] = {
        { 0.5, 0.5 }, { 1.0, 0.0 }, { 0.0, 1.0 }, { 0.3, 0.7 }, { 0.2, 0.3 }
    };

    for (int c = 0; c < 5; ++c) {
        MarkovMedium med(ph(S[c], 0.5, 0.0), ph(T[c], 0.5, 0.0), K01[c], K10[c]);
        RefMat A = generator_of(S[c], T[c], K01[c], K10[c]);
        for (int d = 0; d < 8; ++d) {
            for (int qi = 0; qi < 5; ++qi) {
                PhaseMass q = {{ qs[qi][0], qs[qi][1] }};
                PhaseMass got = med.propagate(dists[d], q);
                PhaseMass want = ref_propagate(A, dists[d], q);
                // Absolute error of the matrix propagation must be <= 1e-10.
                TASK_CHECK(std::fabs(got[0] - want[0]) <= 1e-10);
                TASK_CHECK(std::fabs(got[1] - want[1]) <= 1e-10);
                // Stable output: finite, non-negative, non-increasing mass.
                TASK_CHECK(finite2(got) && got[0] >= 0.0 && got[1] >= 0.0);
                TASK_CHECK(got[0] + got[1] <= q[0] + q[1] + 1e-12);
            }
        }
    }

    // Equal sigmas reduce to the scalar Beer law for the total mass.
    MarkovMedium med(ph(2.0, 0.5, 0.0), ph(2.0, 0.5, 0.0), 0.7, 1.3);
    PhaseMass q = {{ 0.4, 0.6 }};
    PhaseMass r = med.propagate(1.7, q);
    TASK_CHECK(std::fabs((r[0] + r[1]) - std::exp(-2.0 * 1.7)) < 1e-12);

    // Repeated eigenvalues (k01 = 0, sigma0 = sigma1 + k10) have the exact
    // closed form exp(A s) = e^{-3s} (I + s (A + 3I)).
    MarkovMedium rep(ph(3.0, 0.5, 0.0), ph(1.0, 0.5, 0.0), 0.0, 2.0);
    PhaseMass rr = rep.propagate(0.8, PhaseMass{{ 0.6, 0.4 }});
    double e = std::exp(-3.0 * 0.8);
    TASK_CHECK(std::fabs(rr[0] - (0.6 * e + 0.4 * 2.0 * 0.8 * e)) < 1e-12);
    TASK_CHECK(std::fabs(rr[1] - 0.4 * e) < 1e-12);
    return 0;
}

int kernel_semigroup() {
    const double S[4] = { 2.0, 0.0, 3.0, 0.7 };
    const double T[4] = { 2.0, 1.5, 1.0, 2.3 };
    const double K01[4] = { 0.7, 0.8, 0.0, 1.1 };
    const double K10[4] = { 1.3, 0.4, 2.0, 0.6 };
    const double splits[3][2] = { { 0.4, 0.9 }, { 1e-9, 1e-9 }, { 50.0, 50.0 } };
    for (int c = 0; c < 4; ++c) {
        MarkovMedium med(ph(S[c], 0.5, 0.0), ph(T[c], 0.5, 0.0), K01[c], K10[c]);
        PhaseMass q = {{ 0.35, 0.65 }};
        for (int sp = 0; sp < 3; ++sp) {
            double s1 = splits[sp][0], s2 = splits[sp][1];
            PhaseMass whole = med.propagate(s1 + s2, q);
            PhaseMass piece = med.propagate(s2, med.propagate(s1, q));
            // Piecewise propagation satisfies the semigroup law.
            TASK_CHECK(std::fabs(whole[0] - piece[0]) <= 1e-10);
            TASK_CHECK(std::fabs(whole[1] - piece[1]) <= 1e-10);
        }
    }
    return 0;
}

int kernel_stationary() {
    // With zero extinction the stationary distribution is preserved exactly.
    MarkovMedium cold(ph(0.0, 0.5, 0.0), ph(0.0, 0.5, 0.0), 0.3, 0.7);
    PhaseMass pi = cold.stationary();
    PhaseMass r = cold.propagate(3.7, pi);
    TASK_CHECK(std::fabs(r[0] - pi[0]) < 1e-12 && std::fabs(r[1] - pi[1]) < 1e-12);

    // With extinction the first-order decay of pi is -(pi0 sigma0, pi1 sigma1).
    MarkovMedium hot(ph(1.5, 0.5, 0.0), ph(0.5, 0.5, 0.0), 0.3, 0.7);
    PhaseMass hp = hot.stationary();
    double h = 1e-9;
    PhaseMass dr = hot.propagate(h, hp);
    TASK_CHECK(std::fabs(dr[0] - (hp[0] - h * hp[0] * 1.5)) < 1e-12);
    TASK_CHECK(std::fabs(dr[1] - (hp[1] - h * hp[1] * 0.5)) < 1e-12);
    return 0;
}

// ---------------------------------------------------------------------------
// flights group
// ---------------------------------------------------------------------------

int flights_escape() {
    // Zero extinction: every flight escapes with the stationary posterior.
    MarkovMedium cold(ph(0.0, 1.0, 0.0), ph(0.0, 1.0, 0.0), 0.3, 0.7);
    PhaseMass pi = cold.stationary();
    MarkovFlight f = cold.sampleFlight(2.5, pi, 0.4, 0.6);
    TASK_CHECK(!f.collision && f.distance == 2.5 && f.phase == 2);
    TASK_CHECK(std::fabs(f.posterior[0] - pi[0]) < 1e-12 &&
               std::fabs(f.posterior[1] - pi[1]) < 1e-12);
    // Zero-length window escapes immediately.
    f = cold.sampleFlight(0.0, pi, 0.4, 0.6);
    TASK_CHECK(!f.collision && f.distance == 0.0 && f.phase == 2);

    // General medium: escape posterior equals the normalised propagated mass.
    MarkovMedium med(ph(0.7, 0.5, 0.0), ph(1.3, 0.5, 0.0), 0.9, 0.4);
    PhaseMass q = {{ 0.3, 0.7 }};
    f = med.sampleFlight(0.5, q, 0.999999, 0.5);
    PhaseMass m = med.propagate(0.5, q);
    double S = m[0] + m[1];
    TASK_CHECK(!f.collision && f.phase == 2 && f.distance == 0.5);
    TASK_CHECK(std::fabs(f.posterior[0] - m[0] / S) < 1e-12);
    TASK_CHECK(std::fabs(f.posterior[1] - m[1] / S) < 1e-12);
    TASK_CHECK(std::fabs(f.posterior[0] + f.posterior[1] - 1.0) < 1e-12);

    // A flight ending exactly at the window end is treated as an escape.
    double u = 1.0 - S; // S(maxDistance) == 1 - u exactly
    TASK_CHECK(u > 0.0 && u < 1.0);
    f = med.sampleFlight(0.5, q, u, 0.5);
    TASK_CHECK(!f.collision && f.phase == 2 && f.distance == 0.5);
    return 0;
}

int flights_cdf_inversion() {
    const double Sg[4] = { 0.7, 0.0, 3.0, 1.0 };
    const double Tg[4] = { 1.3, 1.5, 1.0, 1.0 };
    const double K01[4] = { 0.9, 0.8, 0.0, 2.0 };
    const double K10[4] = { 0.4, 0.4, 2.0, 0.5 };
    const double maxd[4] = { 3.0, 2.0, 4.0, 1e4 };
    for (int c = 0; c < 4; ++c) {
        MarkovMedium med(ph(Sg[c], 0.5, 0.0), ph(Tg[c], 0.5, 0.0), K01[c], K10[c]);
        PhaseMass q = med.stationary();
        PhaseMass mend = med.propagate(maxd[c], q);
        double send = mend[0] + mend[1];
        for (int iu = 1; iu <= 19; ++iu) {
            double u = 0.05 * iu;
            MarkovFlight f = med.sampleFlight(maxd[c], q, u, 0.5);
            if (f.collision) {
                // First-collision CDF back-substitution error must be <= 1e-9.
                PhaseMass m = med.propagate(f.distance, q);
                double S = m[0] + m[1];
                TASK_CHECK(std::fabs(1.0 - S - u) <= 1e-9);
                TASK_CHECK(f.distance >= 0.0 && f.distance < maxd[c]);
                TASK_CHECK(f.phase <= 1);
                // Posterior after a collision is the phase's unit vector.
                TASK_CHECK(f.posterior[f.phase] == 1.0 &&
                           f.posterior[1 - f.phase] == 0.0);
            } else {
                TASK_CHECK(send >= 1.0 - u);
                TASK_CHECK(f.distance == maxd[c] && f.phase == 2);
            }
        }
    }
    // Equal sigmas: the collision distance is the scalar exponential inverse.
    MarkovMedium eq(ph(2.0, 0.5, 0.0), ph(2.0, 0.5, 0.0), 0.7, 1.3);
    PhaseMass q = eq.stationary();
    MarkovFlight f = eq.sampleFlight(100.0, q, 0.63, 0.5);
    TASK_CHECK(f.collision);
    TASK_CHECK(std::fabs(f.distance + 0.5 * std::log(1.0 - 0.63)) < 1e-9);
    // Very thin window: essentially always escape, never a NaN.
    MarkovFlight t = eq.sampleFlight(1e-9, q, 1.0 - 1e-12, 0.5);
    TASK_CHECK(!t.collision && t.distance == 1e-9 && t.phase == 2);
    return 0;
}

int flights_phase_frequency() {
    // Strongly contrasted phases.  Analytic references come from the
    // independent reference exponential, not from the code under test.
    const double s0 = 10.0, s1 = 0.05, k01 = 0.4, k10 = 0.1, maxd = 3.0;
    MarkovMedium med(ph(s0, 0.5, 0.0), ph(s1, 0.5, 0.0), k01, k10);
    PhaseMass pi = med.stationary();
    RefMat A = generator_of(s0, s1, k01, k10);
    double F[2];
    ref_collision_cdf(A, pi, s0, s1, maxd, F);
    double pcol = F[0] + F[1];
    double p0given = F[0] / pcol;

    const int N = 20000;
    unsigned short Xi[3] = { 17, 23, 29 };
    int ncol = 0, n0 = 0;
    for (int i = 0; i < N; ++i) {
        double u = erand48(Xi), v = erand48(Xi);
        if (u <= 0.0) u = 1e-15; if (u >= 1.0) u = 1.0 - 1e-15;
        if (v <= 0.0) v = 1e-15; if (v >= 1.0) v = 1.0 - 1e-15;
        MarkovFlight f = med.sampleFlight(maxd, pi, u, v);
        if (f.collision) { ++ncol; if (f.phase == 0) ++n0; }
    }
    // N = 20000; tolerance 5 sigma of a binomial proportion (CLT).
    // ncol/N estimates P(collision) = F0+F1 and n0/N estimates the joint
    // probability P(collision in phase 0) = F0.
    double tol_col = 5.0 * std::sqrt(pcol * (1.0 - pcol) / N);
    double tol_ph = 5.0 * std::sqrt(F[0] * (1.0 - F[0]) / N);
    std::printf("NOTE flights_phase_frequency N=%d tol_col=%.5f tol_phase=%.5f (5 sigma binomial) p0_given_collision=%.5f\n",
                N, tol_col, tol_ph, p0given);
    TASK_CHECK(p0given > 0.0 && p0given < 1.0);
    TASK_CHECK(std::fabs((double)ncol / N - pcol) < tol_col);
    TASK_CHECK(std::fabs((double)n0 / N - F[0]) < tol_ph);
    return 0;
}

int flights_joint_cdf() {
    const double s0 = 10.0, s1 = 0.05, k01 = 0.4, k10 = 0.1, maxd = 3.0;
    MarkovMedium med(ph(s0, 0.5, 0.0), ph(s1, 0.5, 0.0), k01, k10);
    PhaseMass pi = med.stationary();
    RefMat A = generator_of(s0, s1, k01, k10);
    const double cuts[3] = { 0.3, 1.0, 3.0 };

    const int N = 20000;
    unsigned short Xi[3] = { 31, 37, 41 };
    double emp[3][2] = { { 0, 0 }, { 0, 0 }, { 0, 0 } };
    for (int i = 0; i < N; ++i) {
        double u = erand48(Xi), v = erand48(Xi);
        if (u <= 0.0) u = 1e-15; if (u >= 1.0) u = 1.0 - 1e-15;
        if (v <= 0.0) v = 1e-15; if (v >= 1.0) v = 1.0 - 1e-15;
        MarkovFlight f = med.sampleFlight(maxd, pi, u, v);
        if (!f.collision) continue;
        for (int c = 0; c < 3; ++c)
            if (f.distance <= cuts[c]) emp[c][f.phase] += 1.0;
    }
    // Joint CDF P(collision in phase i, distance <= s) against the reference
    // integral.  N = 20000; tolerance 5 sigma binomial per cell.
    for (int c = 0; c < 3; ++c) {
        double F[2];
        ref_collision_cdf(A, pi, s0, s1, cuts[c], F);
        for (int p = 0; p < 2; ++p) {
            double tol = 5.0 * std::sqrt(F[p] * (1.0 - F[p]) / N) + 1e-12;
            TASK_CHECK(std::fabs(emp[c][p] / N - F[p]) < tol);
        }
    }
    std::printf("NOTE flights_joint_cdf N=%d tol=5 sigma binomial per cell\n", N);
    return 0;
}

int flights_avg_sigma_biased() {
    // sigma0 = 20, sigma1 = 0 with slow switching: averaging the extinction
    // into one Beer coefficient (sigma_bar = 10) is grossly wrong, while the
    // Markov kernel stays exact.
    const double s0 = 20.0, s1 = 0.0, k01 = 0.05, k10 = 0.05, maxd = 1.0;
    MarkovMedium med(ph(s0, 0.5, 0.0), ph(s1, 0.5, 0.0), k01, k10);
    PhaseMass pi = med.stationary();
    PhaseMass m = med.propagate(maxd, pi);
    double S_true = m[0] + m[1];
    double S_avg = std::exp(-(pi[0] * s0 + pi[1] * s1) * maxd);
    TASK_CHECK(S_true > 0.3);
    TASK_CHECK(std::fabs(S_true - S_avg) > 0.1);

    const int N = 20000;
    unsigned short Xi[3] = { 43, 47, 53 };
    int escaped = 0;
    for (int i = 0; i < N; ++i) {
        double u = erand48(Xi);
        if (u <= 0.0) u = 1e-15; if (u >= 1.0) u = 1.0 - 1e-15;
        MarkovFlight f = med.sampleFlight(maxd, pi, u, 0.5);
        if (!f.collision) ++escaped;
    }
    // N = 20000; tolerance 5 sigma binomial.  The empirical survival matches
    // the Markov kernel and is far from the averaged-Beer prediction.
    double tol = 5.0 * std::sqrt(S_true * (1.0 - S_true) / N);
    std::printf("NOTE flights_avg_sigma_biased N=%d tol=%.5f S_true=%.5f S_avg=%.7f\n",
                N, tol, S_true, S_avg);
    TASK_CHECK(std::fabs((double)escaped / N - S_true) < tol);
    TASK_CHECK(std::fabs((double)escaped / N - S_avg) > 10.0 * tol);
    return 0;
}

int flights_pi_reset_biased() {
    // Restarting every segment from the stationary distribution is biased:
    // the survival-conditioned posterior after a segment is not pi.
    MarkovMedium med(ph(4.0, 0.5, 0.0), ph(0.2, 0.5, 0.0), 1.0, 1.0);
    PhaseMass pi = med.stationary();
    PhaseMass m1 = med.propagate(1.0, pi);
    double S1 = m1[0] + m1[1];
    PhaseMass q1 = {{ m1[0] / S1, m1[1] / S1 }};
    PhaseMass m2 = med.propagate(1.0, q1);
    double S_cont = S1 * (m2[0] + m2[1]);       // correct two-segment survival
    PhaseMass mfull = med.propagate(2.0, pi);
    double S_full = mfull[0] + mfull[1];
    double S_reset = S1 * S1;                    // biased "reset to pi" model
    TASK_CHECK(std::fabs(S_cont - S_full) <= 1e-10); // semigroup consistency
    TASK_CHECK(std::fabs(S_reset - S_full) > 0.01);  // reset model is biased
    std::printf("NOTE flights_pi_reset_biased S_full=%.6f S_reset=%.6f (resetting pi per segment is biased)\n",
                S_full, S_reset);
    return 0;
}

int flights_validation() {
    MarkovMedium med(ph(0.7, 0.5, 0.0), ph(1.3, 0.5, 0.0), 0.9, 0.4);
    PhaseMass q = {{ 0.5, 0.5 }};
    TASK_CHECK(throws_invalid([&] { med.sampleFlight(1.0, q, 0.0, 0.5); }));
    TASK_CHECK(throws_invalid([&] { med.sampleFlight(1.0, q, 1.0, 0.5); }));
    TASK_CHECK(throws_invalid([&] { med.sampleFlight(1.0, q, -0.5, 0.5); }));
    TASK_CHECK(throws_invalid([&] { med.sampleFlight(1.0, q, NAN, 0.5); }));
    TASK_CHECK(throws_invalid([&] { med.sampleFlight(1.0, q, 0.5, 0.0); }));
    TASK_CHECK(throws_invalid([&] { med.sampleFlight(1.0, q, 0.5, 1.0); }));
    TASK_CHECK(throws_invalid([&] { med.sampleFlight(1.0, PhaseMass{{ 0.5, 0.4 }}, 0.5, 0.5); }));
    TASK_CHECK(throws_invalid([&] { med.sampleFlight(1.0, PhaseMass{{ 0.7, 0.7 }}, 0.5, 0.5); }));
    TASK_CHECK(throws_invalid([&] { med.sampleFlight(1.0, PhaseMass{{ -0.1, 1.1 }}, 0.5, 0.5); }));
    TASK_CHECK(throws_invalid([&] { med.sampleFlight(1.0, PhaseMass{{ NAN, 1.0 }}, 0.5, 0.5); }));
    TASK_CHECK(throws_invalid([&] { med.sampleFlight(-1.0, q, 0.5, 0.5); }));
    TASK_CHECK(throws_invalid([&] { med.sampleFlight(NAN, q, 0.5, 0.5); }));
    TASK_CHECK(throws_invalid([&] { med.sampleFlight(INFINITY, q, 0.5, 0.5); }));
    TASK_CHECK(!throws_invalid([&] { med.sampleFlight(0.0, q, 0.5, 0.5); }));
    return 0;
}

int flights_stability() {
    // Sweep of regimes and windows: output must stay finite, non-negative,
    // and the posterior must be a valid distribution.
    const double Sg[5] = { 2.0, 0.0, 3.0, 0.7, 1.0 };
    const double Tg[5] = { 2.0, 1.5, 1.0, 2.3, 1.0 };
    const double K01[5] = { 0.7, 0.8, 0.0, 1.1, 3.0 };
    const double K10[5] = { 1.3, 0.4, 2.0, 0.6, 0.0 };
    const double maxd[4] = { 1e-9, 0.5, 7.0, 1e4 };
    for (int c = 0; c < 5; ++c) {
        MarkovMedium med(ph(Sg[c], 0.9, 0.0), ph(Tg[c], 0.1, 0.0), K01[c], K10[c]);
        PhaseMass q = med.stationary();
        for (int d = 0; d < 4; ++d) {
            for (int iu = 1; iu < 20; ++iu) {
                double u = 0.05 * iu;
                MarkovFlight f = med.sampleFlight(maxd[d], q, u, 0.37);
                TASK_CHECK(std::isfinite(f.distance) && f.distance >= 0.0 &&
                           f.distance <= maxd[d]);
                TASK_CHECK(f.phase <= 2);
                TASK_CHECK(finite2(f.posterior) &&
                           f.posterior[0] >= 0.0 && f.posterior[1] >= 0.0);
                TASK_CHECK(std::fabs(f.posterior[0] + f.posterior[1] - 1.0) < 1e-9);
            }
        }
    }
    return 0;
}

// ---------------------------------------------------------------------------
// transport group
// ---------------------------------------------------------------------------

bool stats_zero(const MarkovStats &s) {
    return s.collisions[0] == 0 && s.collisions[1] == 0 &&
           s.surfaceEvents == 0 && s.shadowQueries == 0 && s.posteriorUpdates == 0;
}

int transport_vacuum_preserved() {
    // No medium: original colour and RNG successor are preserved.
    Scene s;
    Sphere lamp(Vec(0, 0, 0), 1, Material(EMIT, Vec(), Vec(1, 2, 3)));
    s.add(&lamp);
    unsigned short xi[3] = { 1, 2, 3 };
    Vec c = s.trace_ray(Ray(Vec(0, 0, 3), Vec(0, 0, -1)), 0, xi);
    TASK_CHECK(std::fabs(c.x - 1) < 1e-12 && std::fabs(c.y - 2) < 1e-12 &&
               std::fabs(c.z - 3) < 1e-12);
    TASK_CHECK(xi[0] == 1 && xi[1] == 2 && xi[2] == 3);
    TASK_CHECK(stats_zero(s.markov_stats()));

    // Zero-extinction medium with no lights: original behaviour preserved.
    std::shared_ptr<MarkovMedium> med = std::make_shared<MarkovMedium>(
        ph(0.0, 1.0, 0.0), ph(0.0, 0.5, 0.0), 0.3, 0.7);
    s.set_markov_medium(MarkovBox{ Vec(-1, -1, -1), Vec(1, 1, 1) }, med,
                        std::vector<MarkovPointLight>(), 16);
    unsigned short xi2[3] = { 1, 2, 3 };
    Vec c2 = s.trace_ray(Ray(Vec(0, 0, 3), Vec(0, 0, -1)), 0, xi2);
    TASK_CHECK(std::fabs(c2.x - 1) < 1e-12 && std::fabs(c2.y - 2) < 1e-12 &&
               std::fabs(c2.z - 3) < 1e-12);
    TASK_CHECK(xi2[0] == 1 && xi2[1] == 2 && xi2[2] == 3);
    TASK_CHECK(stats_zero(s.markov_stats()));

    // Clearing the medium restores the original behaviour as well.
    s.clear_markov_medium();
    unsigned short xi3[3] = { 1, 2, 3 };
    Vec c3 = s.trace_ray(Ray(Vec(0, 0, 3), Vec(0, 0, -1)), 0, xi3);
    TASK_CHECK(std::fabs(c3.x - 1) < 1e-12 && std::fabs(c3.y - 2) < 1e-12 &&
               std::fabs(c3.z - 3) < 1e-12);
    TASK_CHECK(xi3[0] == 1 && xi3[1] == 2 && xi3[2] == 3);
    return 0;
}

int transport_surface_lighting_posterior() {
    // Diffuse ball inside the medium box, one point light inside the box,
    // purely absorbing medium (albedo 0), maxEvents = 1.  Each path either
    // collides (contributes 0) or reaches the ball and collects explicit
    // point lighting that uses the survival-conditioned posterior q1 for the
    // medium transmittance towards the light.
    Scene s;
    Sphere ball(Vec(0, 0, 0), 0.5, Material(DIFF, Vec(0.8, 0.8, 0.8)));
    s.add(&ball);
    std::shared_ptr<MarkovMedium> med = std::make_shared<MarkovMedium>(
        ph(8.0, 0.0, 0.0), ph(0.2, 0.0, 0.0), 2.0, 2.0);
    std::vector<MarkovPointLight> lights(
        1, MarkovPointLight{ Vec(0, 0, 0.9), Vec(2, 2, 2) });
    s.set_markov_medium(MarkovBox{ Vec(-1, -1, -1), Vec(1, 1, 1) }, med, lights, 1);

    // Analytic expectation via the (independently verified) kernel.
    PhaseMass pi = med->stationary();
    PhaseMass m1 = med->propagate(0.5, pi); // entry z=1 to ball top z=0.5
    double S1 = m1[0] + m1[1];
    PhaseMass q1 = {{ m1[0] / S1, m1[1] / S1 }};
    PhaseMass ms = med->propagate(0.4, q1); // shadow segment z=0.5 to z=0.9
    double T = ms[0] + ms[1];
    double Lsurf = 0.8 / M_PI * 2.0 / 0.16 * 1.0 * T; // colour/pi * I/r^2 * cos * T
    double expected = S1 * Lsurf;
    // Wrong model: resetting the posterior to pi at the surface.
    PhaseMass mw = med->propagate(0.4, pi);
    double wrong = S1 * (0.8 / M_PI * 2.0 / 0.16 * (mw[0] + mw[1]));

    const int N = 20000;
    unsigned short Xi[3] = { 7, 11, 13 };
    double sum = 0.0;
    for (int i = 0; i < N; ++i)
        sum += s.trace_ray(Ray(Vec(0, 0, 3), Vec(0, 0, -1)), 0, Xi).x;
    double mean = sum / N;
    // L is Bernoulli * Lsurf with p = S1.  N = 20000, tolerance 5 sigma.
    double tol = 5.0 * Lsurf * std::sqrt(S1 * (1.0 - S1) / N);
    std::printf("NOTE transport_surface_lighting_posterior N=%d tol=%.5f expected=%.5f wrong=%.5f\n",
                N, tol, expected, wrong);
    TASK_CHECK(std::fabs(mean - expected) < tol);
    TASK_CHECK(std::fabs(expected - wrong) > 3.0 * tol); // models resolvable

    // Every path has exactly one event (maxEvents = 1) and one shadow query.
    const MarkovStats &st = s.markov_stats();
    TASK_CHECK(st.collisions[0] + st.collisions[1] + st.surfaceEvents == (uint64_t)N);
    TASK_CHECK(st.shadowQueries == (uint64_t)N);
    TASK_CHECK(st.posteriorUpdates == 2 * (uint64_t)N); // box entry + one flight
    TASK_CHECK(st.surfaceEvents > 0 && st.collisions[0] + st.collisions[1] > 0);
    return 0;
}

int transport_shadow_occlusion() {
    // Same idea with an off-axis light.  Without an occluder the mean matches
    // the analytic value; with a small finite occluder between the surface
    // and the light the contribution vanishes exactly.
    std::shared_ptr<MarkovMedium> med = std::make_shared<MarkovMedium>(
        ph(8.0, 0.0, 0.0), ph(0.2, 0.0, 0.0), 2.0, 2.0);
    std::vector<MarkovPointLight> lights(
        1, MarkovPointLight{ Vec(0.3, 0, 0.9), Vec(2, 2, 2) });
    MarkovBox box = { Vec(-1, -1, -1), Vec(1, 1, 1) };

    PhaseMass pi = med->stationary();
    PhaseMass m1 = med->propagate(0.5, pi);
    double S1 = m1[0] + m1[1];
    PhaseMass q1 = {{ m1[0] / S1, m1[1] / S1 }};
    PhaseMass ms = med->propagate(0.5, q1); // shadow segment of length 0.5
    double T = ms[0] + ms[1];
    double cosl = 0.8, r2 = 0.25;
    double Lsurf = 0.8 / M_PI * 2.0 / r2 * cosl * T;
    double expected = S1 * Lsurf;

    const int N = 20000;
    // Unoccluded reference.
    Scene s1;
    Sphere ball1(Vec(0, 0, 0), 0.5, Material(DIFF, Vec(0.8, 0.8, 0.8)));
    s1.add(&ball1);
    s1.set_markov_medium(box, med, lights, 1);
    unsigned short Xa[3] = { 5, 9, 17 };
    double sum = 0.0;
    for (int i = 0; i < N; ++i)
        sum += s1.trace_ray(Ray(Vec(0, 0, 3), Vec(0, 0, -1)), 0, Xa).x;
    double mean = sum / N;
    double tol = 5.0 * Lsurf * std::sqrt(S1 * (1.0 - S1) / N);
    std::printf("NOTE transport_shadow_occlusion N=%d tol=%.5f expected=%.5f\n", N, tol, expected);
    TASK_CHECK(std::fabs(mean - expected) < tol);

    // Occluded: every sample is exactly zero.
    Scene s2;
    Sphere ball2(Vec(0, 0, 0), 0.5, Material(DIFF, Vec(0.8, 0.8, 0.8)));
    Sphere occluder(Vec(0.15, 0, 0.7), 0.08, Material(DIFF, Vec(0.5, 0.5, 0.5)));
    s2.add(&ball2);
    s2.add(&occluder);
    s2.set_markov_medium(box, med, lights, 1);
    unsigned short Xb[3] = { 5, 9, 17 };
    double maxabs = 0.0;
    for (int i = 0; i < N; ++i) {
        Vec c = s2.trace_ray(Ray(Vec(0, 0, 3), Vec(0, 0, -1)), 0, Xb);
        maxabs = std::max(maxabs, std::fabs(c.x));
        maxabs = std::max(maxabs, std::fabs(c.y));
        maxabs = std::max(maxabs, std::fabs(c.z));
    }
    TASK_CHECK(maxabs == 0.0);
    const MarkovStats &st = s2.markov_stats();
    TASK_CHECK(st.shadowQueries == (uint64_t)N);
    TASK_CHECK(st.collisions[0] + st.collisions[1] + st.surfaceEvents == (uint64_t)N);
    return 0;
}

int transport_posterior_across_bounce() {
    // The conditional posterior must survive a surface redirection: after
    // escaping to a diffuse ball inside a slab box and reflecting, the
    // continuation uses the survival-conditioned posterior q1, not pi.
    // Purely absorbing medium, enclosing EMIT sphere, no point lights.
    Scene s;
    Sphere ball(Vec(0, 0, 0), 0.5, Material(DIFF, Vec(1, 1, 1)));
    Sphere sky(Vec(0, 0, 0), 100, Material(EMIT, Vec(), Vec(2, 2, 2)));
    s.add(&ball);
    s.add(&sky);
    std::shared_ptr<MarkovMedium> med = std::make_shared<MarkovMedium>(
        ph(6.0, 0.0, 0.0), ph(0.3, 0.0, 0.0), 1.5, 1.5);
    s.set_markov_medium(MarkovBox{ Vec(-50, -50, -1), Vec(50, 50, 1) }, med,
                        std::vector<MarkovPointLight>(), 4);

    PhaseMass pi = med->stationary();
    PhaseMass m1 = med->propagate(0.5, pi); // entry z=1 to ball top z=0.5
    double S1 = m1[0] + m1[1];
    PhaseMass q1 = {{ m1[0] / S1, m1[1] / S1 }};

    // E[L] = E0 * S1 * E_w[S_q1(d2(w))] over the cosine hemisphere, using the
    // same (r1, r2) -> direction map as Material::get_reflected_ray.
    // Midpoint quadrature 64 x 256; the integrand is smooth and the
    // quadrature error is negligible next to the Monte Carlo tolerance.
    double slab_lo[3] = { -50, -50, -1 }, slab_hi[3] = { 50, 50, 1 };
    const int N1 = 64, N2 = 256;
    double acc_q1 = 0.0, acc_pi = 0.0;
    for (int i = 0; i < N1; ++i) {
        double r1 = 2.0 * M_PI * (i + 0.5) / N1;
        for (int j = 0; j < N2; ++j) {
            double r2 = (j + 0.5) / N2;
            double r2s = std::sqrt(r2);
            double w[3] = { std::sin(r1) * r2s, -std::cos(r1) * r2s, std::sqrt(1.0 - r2) };
            // Box exit distance from (0,0,0.5) along w (slab test).
            double o[3] = { 0, 0, 0.5 };
            double t1 = 1e300;
            for (int a = 0; a < 3; ++a) {
                if (w[a] == 0.0) continue;
                double ta = (slab_lo[a] - o[a]) / w[a];
                double tb = (slab_hi[a] - o[a]) / w[a];
                double te = ta > tb ? ta : tb;
                if (te < t1) t1 = te;
            }
            PhaseMass mq = med->propagate(t1, q1);
            PhaseMass mp = med->propagate(t1, pi);
            acc_q1 += mq[0] + mq[1];
            acc_pi += mp[0] + mp[1];
        }
    }
    double E0 = 2.0;
    double expected = E0 * S1 * acc_q1 / (N1 * N2);
    double wrong = E0 * S1 * acc_pi / (N1 * N2); // pi-reset model

    const int N = 40000;
    unsigned short Xi[3] = { 19, 23, 29 };
    double sum = 0.0;
    long success = 0;
    for (int i = 0; i < N; ++i) {
        Vec c = s.trace_ray(Ray(Vec(0, 0, 3), Vec(0, 0, -1)), 0, Xi);
        sum += c.x;
        if (c.x > 0.0) ++success;
    }
    double mean = sum / N;
    double p = expected / E0;
    // L is Bernoulli(p) * E0.  N = 40000, tolerance 5 sigma.
    double tol = 5.0 * E0 * std::sqrt(p * (1.0 - p) / N);
    std::printf("NOTE transport_posterior_across_bounce N=%d tol=%.5f expected=%.5f wrong=%.5f\n",
                N, tol, expected, wrong);
    TASK_CHECK(std::fabs(mean - expected) < tol);
    TASK_CHECK(std::fabs(expected - wrong) > 3.0 * tol); // models resolvable

    const MarkovStats &st = s.markov_stats();
    // Each successful path contributes exactly two surface events (ball +
    // sky); every path has at most one ball hit and one sky hit.
    TASK_CHECK(st.surfaceEvents >= 2 * (uint64_t)success);
    TASK_CHECK(st.surfaceEvents <= 2 * (uint64_t)N);
    TASK_CHECK(st.collisions[0] + st.collisions[1] + st.surfaceEvents <= 4 * (uint64_t)N);
    TASK_CHECK(st.shadowQueries == 0); // no point lights in this scene
    TASK_CHECK(st.posteriorUpdates >= 2 * (uint64_t)N);

    // Cutoff: with maxEvents = 1 the surface event consumes the whole budget
    // and no continuation is ever traced, so nothing can reach the emitter.
    Scene s1ev;
    s1ev.add(&ball);
    s1ev.add(&sky);
    s1ev.set_markov_medium(MarkovBox{ Vec(-50, -50, -1), Vec(50, 50, 1) }, med,
                           std::vector<MarkovPointLight>(), 1);
    unsigned short X1[3] = { 19, 23, 29 };
    double maxabs = 0.0;
    for (int i = 0; i < 2000; ++i) {
        Vec c = s1ev.trace_ray(Ray(Vec(0, 0, 3), Vec(0, 0, -1)), 0, X1);
        maxabs = std::max(maxabs, std::fabs(c.x));
    }
    TASK_CHECK(maxabs == 0.0);
    return 0;
}

int transport_multi_volume_cutoff() {
    // Camera inside a huge optically thick box, albedo 1, no lights and no
    // surfaces: every path performs exactly maxEvents volume collisions.
    // The collision-phase sequence follows the Markov chain
    // P_ij = [(-A)^-1]_ij * sigma_j, derived from the same kernel.
    const double s0 = 2.0, s1 = 5.0, k01 = 1.0, k10 = 1.0;
    std::shared_ptr<MarkovMedium> med = std::make_shared<MarkovMedium>(
        ph(s0, 1.0, 0.0), ph(s1, 1.0, 0.0), k01, k10);
    MarkovBox box = { Vec(-100, -100, -100), Vec(100, 100, 100) };

    // Analytic chain.  -A = [[s0+k01, -k01], [-k10, s1+k10]].
    double a = s0 + k01, b = -k01, c = -k10, d = s1 + k10;
    double det = a * d - b * c;
    double M00 = d / det, M01 = -b / det, M10 = -c / det, M11 = a / det;
    double P00 = M00 * s0, P01 = M01 * s1, P10 = M10 * s0, P11 = M11 * s1;
    PhaseMass pi = med->stationary();
    double w0 = (pi[0] * M00 + pi[1] * M10) * s0;
    double w1 = (pi[0] * M01 + pi[1] * M11) * s1;
    double wsum = w0 + w1;
    w0 /= wsum; w1 /= wsum;
    double frac = 0.0, c0 = w0, c1 = w1;
    for (int k = 0; k < 3; ++k) {
        frac += c0;
        double n0 = c0 * P00 + c1 * P10;
        double n1 = c0 * P01 + c1 * P11;
        c0 = n0; c1 = n1;
    }
    double p0 = frac / 3.0;

    const int N = 4000;
    Scene s;
    s.set_markov_medium(box, med, std::vector<MarkovPointLight>(), 3);
    unsigned short Xi[3] = { 3, 5, 11 };
    double maxabs = 0.0;
    for (int i = 0; i < N; ++i) {
        Vec col = s.trace_ray(Ray(Vec(0, 0, 0), Vec(0, 0, 1)), 0, Xi);
        maxabs = std::max(maxabs, std::fabs(col.x));
    }
    TASK_CHECK(maxabs == 0.0); // no lights, no emitters
    const MarkovStats &st = s.markov_stats();
    // Exactly 3 collisions per path: the event budget truncates the path.
    TASK_CHECK(st.collisions[0] + st.collisions[1] == 3 * (uint64_t)N);
    TASK_CHECK(st.surfaceEvents == 0 && st.shadowQueries == 0);
    TASK_CHECK(st.posteriorUpdates == 3 * (uint64_t)N); // camera starts inside
    // Phase frequency: 3*N = 12000 correlated draws; tolerance 0.05 is
    // ~11 binomial sigmas and also covers intra-path correlation.
    double got = (double)st.collisions[0] / (3.0 * N);
    std::printf("NOTE transport_multi_volume_cutoff N=%d collisions=%llu expected_p0=%.5f tol=0.05 (~11 sigma)\n",
                N, (unsigned long long)(st.collisions[0] + st.collisions[1]), p0);
    TASK_CHECK(std::fabs(got - p0) < 0.05);

    // maxEvents = 1: exactly one collision per path, then truncation.
    Scene s1cut;
    s1cut.set_markov_medium(box, med, std::vector<MarkovPointLight>(), 1);
    unsigned short X1[3] = { 3, 5, 11 };
    for (int i = 0; i < 1000; ++i)
        s1cut.trace_ray(Ray(Vec(0, 0, 0), Vec(0, 0, 1)), 0, X1);
    const MarkovStats &st1 = s1cut.markov_stats();
    TASK_CHECK(st1.collisions[0] + st1.collisions[1] == 1000);
    TASK_CHECK(st1.posteriorUpdates == 1000);
    return 0;
}

int transport_emit_through_medium() {
    // EMIT sphere behind the medium box: emission is collected only by real
    // continuations, attenuated by the kernel survival over the box crossing.
    std::shared_ptr<MarkovMedium> med = std::make_shared<MarkovMedium>(
        ph(1.5, 0.0, 0.2), ph(0.5, 0.0, 0.2), 0.7, 0.7);
    MarkovBox box = { Vec(-1, -1, -1), Vec(1, 1, 1) };
    PhaseMass pi = med->stationary();
    PhaseMass m2 = med->propagate(2.0, pi); // box crossing z=1 to z=-1
    double S2 = m2[0] + m2[1];

    Scene s1n;
    Sphere sky1(Vec(0, 0, -100), 50, Material(EMIT, Vec(), Vec(1, 2, 3)));
    s1n.add(&sky1);
    s1n.set_markov_medium(box, med, std::vector<MarkovPointLight>(), 8);

    Scene s2n;
    Sphere sky2(Vec(0, 0, -100), 50, Material(EMIT, Vec(), Vec(1, 2, 3)));
    s2n.add(&sky2);
    std::vector<MarkovPointLight> lights(
        1, MarkovPointLight{ Vec(5, 5, 5), Vec(10, 20, 30) });
    s2n.set_markov_medium(box, med, lights, 8);

    const int N = 20000;
    unsigned short Xa[3] = { 9, 8, 7 }, Xb[3] = { 9, 8, 7 };
    double sum[3] = { 0, 0, 0 };
    double maxdiff = 0.0;
    for (int i = 0; i < N; ++i) {
        Vec ca = s1n.trace_ray(Ray(Vec(0, 0, 3), Vec(0, 0, -1)), 0, Xa);
        Vec cb = s2n.trace_ray(Ray(Vec(0, 0, 3), Vec(0, 0, -1)), 0, Xb);
        sum[0] += ca.x; sum[1] += ca.y; sum[2] += ca.z;
        // Point lights must not add anything here (absorbing medium, EMIT
        // surface): identical RNG streams give identical samples.
        maxdiff = std::max(maxdiff, std::fabs(ca.x - cb.x));
        maxdiff = std::max(maxdiff, std::fabs(ca.y - cb.y));
        maxdiff = std::max(maxdiff, std::fabs(ca.z - cb.z));
    }
    TASK_CHECK(maxdiff == 0.0);
    // L per channel is Bernoulli(S2) * emission.  N = 20000, 5 sigma.
    const double em[3] = { 1, 2, 3 };
    for (int ch = 0; ch < 3; ++ch) {
        double tol = 5.0 * em[ch] * std::sqrt(S2 * (1.0 - S2) / N);
        TASK_CHECK(std::fabs(sum[ch] / N - em[ch] * S2) < tol);
    }
    std::printf("NOTE transport_emit_through_medium N=%d S2=%.5f tol=5 sigma binomial\n", N, S2);

    // Only volume events query the light; EMIT hits are surface events.
    const MarkovStats &st = s2n.markov_stats();
    TASK_CHECK(st.shadowQueries == st.collisions[0] + st.collisions[1]);
    TASK_CHECK(st.surfaceEvents > 0);
    TASK_CHECK(st.posteriorUpdates >= 2 * (uint64_t)N);
    return 0;
}

int transport_config_validation() {
    std::shared_ptr<MarkovMedium> med = std::make_shared<MarkovMedium>(
        ph(1.0, 0.5, 0.0), ph(0.5, 0.5, 0.0), 0.5, 0.5);
    MarkovBox goodBox = { Vec(-1, -1, -1), Vec(1, 1, 1) };
    std::vector<MarkovPointLight> goodLights(
        1, MarkovPointLight{ Vec(0, 0, 0.5), Vec(1, 1, 1) });

    Scene s;
    Sphere sky(Vec(0, 0, -100), 50, Material(EMIT, Vec(), Vec(1, 2, 3)));
    s.add(&sky);
    s.set_markov_medium(goodBox, med, goodLights, 4);

    // Boundary values of maxEvents are accepted.
    TASK_CHECK(!throws_invalid([&] { s.set_markov_medium(goodBox, med, goodLights, 1); }));
    TASK_CHECK(!throws_invalid([&] { s.set_markov_medium(goodBox, med, goodLights, 128); }));

    // Invalid configurations throw and must keep the previous configuration.
    TASK_CHECK(throws_invalid([&] {
        s.set_markov_medium(MarkovBox{ Vec(0, 0, 0), Vec(0, 1, 1) }, med, goodLights, 4); }));
    TASK_CHECK(throws_invalid([&] {
        s.set_markov_medium(MarkovBox{ Vec(0, 0, 2), Vec(1, 1, 1) }, med, goodLights, 4); }));
    TASK_CHECK(throws_invalid([&] {
        s.set_markov_medium(MarkovBox{ Vec(NAN, 0, 0), Vec(1, 1, 1) }, med, goodLights, 4); }));
    TASK_CHECK(throws_invalid([&] {
        s.set_markov_medium(goodBox, std::shared_ptr<MarkovMedium>(), goodLights, 4); }));
    TASK_CHECK(throws_invalid([&] {
        s.set_markov_medium(goodBox, med,
            std::vector<MarkovPointLight>(1, MarkovPointLight{ Vec(0, 0, 0), Vec(-1, 0, 0) }), 4); }));
    TASK_CHECK(throws_invalid([&] {
        s.set_markov_medium(goodBox, med,
            std::vector<MarkovPointLight>(1, MarkovPointLight{ Vec(0, 0, 0), Vec(NAN, 0, 0) }), 4); }));
    TASK_CHECK(throws_invalid([&] {
        s.set_markov_medium(goodBox, med,
            std::vector<MarkovPointLight>(1, MarkovPointLight{ Vec(NAN, 0, 0), Vec(1, 1, 1) }), 4); }));
    TASK_CHECK(throws_invalid([&] { s.set_markov_medium(goodBox, med, goodLights, 0); }));
    TASK_CHECK(throws_invalid([&] { s.set_markov_medium(goodBox, med, goodLights, 129); }));

    // The retained configuration still behaves exactly like a fresh one.
    Scene s2;
    Sphere sky2(Vec(0, 0, -100), 50, Material(EMIT, Vec(), Vec(1, 2, 3)));
    s2.add(&sky2);
    s2.set_markov_medium(goodBox, med, goodLights, 4);
    // s currently has maxEvents = 128 from the boundary check above; set the
    // reference configuration again to compare like for like.
    s.set_markov_medium(goodBox, med, goodLights, 4);
    unsigned short xa[3] = { 3, 5, 7 }, xb[3] = { 3, 5, 7 };
    Vec ca = s.trace_ray(Ray(Vec(0, 0, 3), Vec(0, 0, -1)), 0, xa);
    Vec cb = s2.trace_ray(Ray(Vec(0, 0, 3), Vec(0, 0, -1)), 0, xb);
    TASK_CHECK(ca.x == cb.x && ca.y == cb.y && ca.z == cb.z);
    TASK_CHECK(xa[0] == xb[0] && xa[1] == xb[1] && xa[2] == xb[2]);

    // Stats accumulate in the new mode and reset on request.
    TASK_CHECK(!stats_zero(s.markov_stats()));
    s.reset_markov_stats();
    TASK_CHECK(stats_zero(s.markov_stats()));

    // Clearing restores the vacuum behaviour and RNG successor.
    s.clear_markov_medium();
    unsigned short xc[3] = { 1, 2, 3 };
    Vec cc = s.trace_ray(Ray(Vec(0, 0, 3), Vec(0, 0, -1)), 0, xc);
    TASK_CHECK(std::fabs(cc.x - 1) < 1e-12 && std::fabs(cc.y - 2) < 1e-12 &&
               std::fabs(cc.z - 3) < 1e-12);
    TASK_CHECK(xc[0] == 1 && xc[1] == 2 && xc[2] == 3);
    return 0;
}

} // namespace

extern const struct task_case task_cases[] = {
    { "kernel", "validation", kernel_validation },
    { "kernel", "expm_reference", kernel_expm_reference },
    { "kernel", "semigroup", kernel_semigroup },
    { "kernel", "stationary", kernel_stationary },
    { "flights", "escape", flights_escape },
    { "flights", "cdf_inversion", flights_cdf_inversion },
    { "flights", "phase_frequency", flights_phase_frequency },
    { "flights", "joint_cdf", flights_joint_cdf },
    { "flights", "avg_sigma_biased", flights_avg_sigma_biased },
    { "flights", "pi_reset_biased", flights_pi_reset_biased },
    { "flights", "validation", flights_validation },
    { "flights", "stability", flights_stability },
    { "transport", "vacuum_preserved", transport_vacuum_preserved },
    { "transport", "surface_lighting_posterior", transport_surface_lighting_posterior },
    { "transport", "shadow_occlusion", transport_shadow_occlusion },
    { "transport", "posterior_across_bounce", transport_posterior_across_bounce },
    { "transport", "multi_volume_cutoff", transport_multi_volume_cutoff },
    { "transport", "emit_through_medium", transport_emit_through_medium },
    { "transport", "config_validation", transport_config_validation },
};
extern const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
