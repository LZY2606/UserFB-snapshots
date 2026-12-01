// task_tests/markov.cpp
//
// Three test groups for the two-phase Markov fog:
//   kernel    - MarkovMedium math: stationary distribution, stable matrix
//               exponential vs an independent long-double scaling-and-squaring
//               reference, semigroup law, degenerate/extreme regimes, HG
//   flights   - sampleFlight: CDF back-substitution, phase frequencies vs the
//               independent joint-density reference, window/endpoint/escape
//               rules, argument validation, and the strong-contrast bias
//               demonstration against average-sigma and per-segment pi reset
//   transport - real Scene/Renderer integration: direct point lighting, finite
//               shadow occlusion, original EMIT attribution, exact event
//               budgets, posterior carry across a surface direction change,
//               configuration validation/failure recovery, inert-mode legacy
//               equivalence and a real Renderer PNG pass.
//
// Randomised checks use the tree erand48 generator with fixed seeds (so the
// suite is deterministic); sample sizes and error bounds are stated at each
// statistical check and printed as NOTE lines.

#include "task_support/check.h"

#include "src/camera.h"
#include "src/markov_medium.h"
#include "src/markov_transport.h"
#include "src/material.h"
#include "src/objects.h"
#include "src/renderer.h"
#include "src/scene.h"
#include "src/vector.h"
#include "lib/rand48/erand48.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>
#include <sys/stat.h>

// ---------------------------------------------------------------------------
// Small helpers
// ---------------------------------------------------------------------------

static bool dnear(double a, double b, double tol = 1e-10) {
    return std::isfinite(a) && std::isfinite(b) && std::fabs(a - b) <= tol;
}

static bool pmNear(const PhaseMass &a, const PhaseMass &b, double tol = 1e-10) {
    return dnear(a[0], b[0], tol) && dnear(a[1], b[1], tol);
}

static bool statsEqual(const MarkovStats &a, const MarkovStats &b) {
    return a.collisions[0] == b.collisions[0] &&
           a.collisions[1] == b.collisions[1] &&
           a.surfaceEvents == b.surfaceEvents &&
           a.shadowQueries == b.shadowQueries &&
           a.posteriorUpdates == b.posteriorUpdates;
}

template <class F>
static bool throwsInvalidArgument(F f) {
    try {
        f();
    } catch (const std::invalid_argument &) {
        return true;
    } catch (...) {
        return false;
    }
    return false;
}

static MarkovMedium makeMedium(double s0, double s1, double k01, double k10,
                               double g0 = 0.0, double g1 = 0.0,
                               double a0 = 1.0, double a1 = 1.0) {
    return MarkovMedium(MediumPhase{s0, Vec(a0, a0, a0), g0},
                        MediumPhase{s1, Vec(a1, a1, a1), g1}, k01, k10);
}

// Independent matrix exponential reference: long-double Taylor series with
// scaling-and-squaring, written separately from the production closed form.
// Returns row-major E = {E00,E01,E10,E11} for exp(A*s).
static void refExp(double s, double s0, double s1, double k01, double k10,
                   long double E[4]) {
    long double X[4] = {
        -(long double)s0 - (long double)k01, (long double)k01,
        (long double)k10, -(long double)s1 - (long double)k10
    };
    for (int i = 0; i < 4; ++i) X[i] *= (long double)s;

    int squares = 0;
    long double mx = 0.0L;
    for (int i = 0; i < 4; ++i) mx = std::max(mx, std::fabsl(X[i]));
    while (mx > 0.5L && squares < 80) {
        for (int i = 0; i < 4; ++i) X[i] *= 0.5L;
        mx *= 0.5L;
        ++squares;
    }

    auto mul = [](const long double A[4], const long double B[4], long double C[4]) {
        C[0] = A[0] * B[0] + A[1] * B[2];
        C[1] = A[0] * B[1] + A[1] * B[3];
        C[2] = A[2] * B[0] + A[3] * B[2];
        C[3] = A[2] * B[1] + A[3] * B[3];
    };

    long double R[4] = {1, 0, 0, 1}; // result accumulator = I
    long double term[4] = {1, 0, 0, 1};
    for (int k = 1; k <= 24; ++k) {
        long double nxt[4];
        mul(term, X, nxt);
        for (int i = 0; i < 4; ++i) { nxt[i] /= (long double)k; term[i] = nxt[i]; R[i] += term[i]; }
        long double tn = 0;
        for (int i = 0; i < 4; ++i) tn = std::max(tn, std::fabsl(term[i]));
        if (tn < 1e-22L) break;
    }
    for (int q = 0; q < squares; ++q) {
        long double sq[4];
        mul(R, R, sq);
        for (int i = 0; i < 4; ++i) R[i] = sq[i];
    }
    for (int i = 0; i < 4; ++i) E[i] = R[i];
}

// Reference row propagation q * exp(A*s).
static PhaseMass refProp(const MarkovMedium &m, double s, const PhaseMass &q) {
    long double E[4];
    refExp(s, m.phase(0).sigma, m.phase(1).sigma, m.k01(), m.k10(), E);
    PhaseMass out;
    out[0] = (double)(q[0] * E[0] + q[1] * E[2]);
    out[1] = (double)(q[0] * E[1] + q[1] * E[3]);
    return out;
}

// Independent quadrature (trapezoid on the long-double reference exp) of the
// joint first-collision density integral I_i(L) = integral_0^L m_i(t) sigma_i
// dt starting from q.  Used as the phase-frequency reference.
static void refCollisionIntegrals(const MarkovMedium &m, const PhaseMass &q,
                                  double L, double h, double I[2]) {
    I[0] = I[1] = 0.0;
    long double prevF[2] = {
        (long double)q[0] * m.phase(0).sigma,
        (long double)q[1] * m.phase(1).sigma
    };
    for (double t = h; t <= L + 0.5 * h; t += h) {
        long double E[4];
        refExp(t, m.phase(0).sigma, m.phase(1).sigma, m.k01(), m.k10(), E);
        long double mm[2] = {
            q[0] * E[0] + q[1] * E[2],
            q[0] * E[1] + q[1] * E[3]
        };
        long double f[2] = { mm[0] * m.phase(0).sigma, mm[1] * m.phase(1).sigma };
        for (int i = 0; i < 2; ++i)
            I[i] += (double)((prevF[i] + f[i]) * 0.5L * (long double)h);
        prevF[0] = f[0]; prevF[1] = f[1];
    }
}

static long fileSize(const std::string &p) {
    struct stat st;
    if (::stat(p.c_str(), &st) != 0) return -1;
    return (long)st.st_size;
}

// ---------------------------------------------------------------------------
// KERNEL group
// ---------------------------------------------------------------------------

static int test_kernel_stationary() {
    MarkovMedium m = makeMedium(1.0, 2.0, 0.3, 0.7);
    TASK_CHECK(pmNear(m.stationary(), PhaseMass{{0.7, 0.3}}, 1e-12));

    MarkovMedium oneWay01 = makeMedium(1.0, 1.0, 0.0, 2.0); // k01=0 -> pi=(1,0)
    TASK_CHECK(pmNear(oneWay01.stationary(), PhaseMass{{1.0, 0.0}}, 1e-15));

    MarkovMedium oneWay10 = makeMedium(1.0, 1.0, 2.0, 0.0); // k10=0 -> pi=(0,1)
    TASK_CHECK(pmNear(oneWay10.stationary(), PhaseMass{{0.0, 1.0}}, 1e-15));

    MarkovMedium equal = makeMedium(0.0, 0.0, 1.0, 1.0);
    TASK_CHECK(pmNear(equal.stationary(), PhaseMass{{0.5, 0.5}}, 1e-15));

    // g boundaries are inclusive; albedo boundaries too.
    MarkovMedium edge(MediumPhase{0.0, Vec(0, 0, 0), -0.9},
                      MediumPhase{0.0, Vec(1, 1, 1), 0.9}, 0.1, 0.1);
    TASK_CHECK(std::isfinite(edge.stationary()[0]));

    TASK_CHECK(throwsInvalidArgument([]{ MarkovMedium bad(MediumPhase{-1, Vec(1,1,1), 0}, MediumPhase{1, Vec(1,1,1), 0}, .1,.1); }));
    TASK_CHECK(throwsInvalidArgument([]{ MarkovMedium bad(MediumPhase{1, Vec(1.2,1,1), 0}, MediumPhase{1, Vec(1,1,1), 0}, .1,.1); }));
    TASK_CHECK(throwsInvalidArgument([]{ MarkovMedium bad(MediumPhase{1, Vec(1,-0.2,1), 0}, MediumPhase{1, Vec(1,1,1), 0}, .1,.1); }));
    TASK_CHECK(throwsInvalidArgument([]{ MarkovMedium bad(MediumPhase{1, Vec(1,1,1), 1.0}, MediumPhase{1, Vec(1,1,1), 0}, .1,.1); }));
    TASK_CHECK(throwsInvalidArgument([]{ MarkovMedium bad(MediumPhase{1, Vec(1,1,1), -0.91}, MediumPhase{1, Vec(1,1,1), 0}, .1,.1); }));
    TASK_CHECK(throwsInvalidArgument([]{ MarkovMedium bad(MediumPhase{1, Vec(1,1,1), 0}, MediumPhase{1, Vec(1,1,1), 0}, -0.1, .1); }));
    TASK_CHECK(throwsInvalidArgument([]{ MarkovMedium bad(MediumPhase{1, Vec(1,1,1), 0}, MediumPhase{1, Vec(1,1,1), 0}, 0.0, 0.0); }));
    TASK_CHECK(throwsInvalidArgument([]{ MarkovMedium bad(MediumPhase{std::nan(""), Vec(1,1,1), 0}, MediumPhase{1, Vec(1,1,1), 0}, .1,.1); }));
    return 0;
}

static int test_kernel_propagate_linearity() {
    MarkovMedium m = makeMedium(0.7, 1.3, 0.2, 0.6);
    PhaseMass q0 = {{1.0, 0.0}}, q1 = {{0.0, 1.0}};
    PhaseMass a = m.propagate(1.3, q0);
    PhaseMass b = m.propagate(1.3, q1);
    PhaseMass mix = m.propagate(1.3, PhaseMass{{0.3, 0.4}});
    // Linear in the input mass and never normalised.
    TASK_CHECK(dnear(mix[0], 0.3 * a[0] + 0.4 * b[0], 1e-12));
    TASK_CHECK(dnear(mix[1], 0.3 * a[1] + 0.4 * b[1], 1e-12));
    PhaseMass zero = m.propagate(0.0, PhaseMass{{0.2, 0.8}});
    TASK_CHECK(pmNear(zero, PhaseMass{{0.2, 0.8}}, 1e-15));
    PhaseMass partial = m.propagate(0.0, PhaseMass{{0.1, 0.2}});
    TASK_CHECK(pmNear(partial, PhaseMass{{0.1, 0.2}}, 1e-15));
    // Invalid inputs throw.
    TASK_CHECK(throwsInvalidArgument([&]{ m.propagate(-1.0, PhaseMass{{1,0}}); }));
    TASK_CHECK(throwsInvalidArgument([&]{ m.propagate(1.0, PhaseMass{{-0.1,1.1}}); }));
    return 0;
}

struct RefCase { double s0, s1, k01, k10; const char *name; };

static const RefCase kRefCases[] = {
    {1.2, 1.2, 0.3, 0.7, "equal-sigma"},
    {0.0, 2.0, 0.3, 0.7, "sigma0-zero"},
    {2.0, 0.0, 0.3, 0.7, "sigma1-zero"},
    {0.5, 0.2, 0.0, 0.8, "one-way-10"},
    {0.5, 0.2, 0.8, 0.0, "one-way-01"},
    {1.0, 0.0, 0.0, 1.0, "repeated-eigenvalue"},
    {1.0, 0.0, 1e-6, 1.0, "near-repeated"},
    {18.0, 0.15, 0.08, 0.08, "strong-contrast"},
    {0.0, 0.0, 0.3, 0.7, "pure-switching"},
    {100.0, 50.0, 5.0, 2.0, "optical-thick-params"},
};

static int test_kernel_reference_exponential() {
    const double distances[] = {0.0, 1e-9, 1e-4, 0.37, 3.0, 20.0, 120.0};
    const PhaseMass qs[] = {
        PhaseMass{{1, 0}}, PhaseMass{{0, 1}},
        PhaseMass{{0.7, 0.3}}, PhaseMass{{0.2, 0.8}},
    };
    double worst = 0.0;
    for (size_t c = 0; c < sizeof(kRefCases) / sizeof(kRefCases[0]); ++c) {
        const RefCase &rc = kRefCases[c];
        MarkovMedium m = makeMedium(rc.s0, rc.s1, rc.k01, rc.k10);
        PhaseMass pi = m.stationary();
        for (size_t di = 0; di < sizeof(distances) / sizeof(distances[0]); ++di) {
            double s = distances[di];
            for (size_t qi = 0; qi < sizeof(qs) / sizeof(qs[0]); ++qi) {
                PhaseMass q = qs[qi];
                PhaseMass got = m.propagate(s, q);
                PhaseMass ref = refProp(m, s, q);
                worst = std::max(worst, std::fabs(got[0] - ref[0]));
                worst = std::max(worst, std::fabs(got[1] - ref[1]));
                TASK_CHECK(dnear(got[0], ref[0], 1e-10));
                TASK_CHECK(dnear(got[1], ref[1], 1e-10));
                TASK_CHECK(std::isfinite(got[0]) && std::isfinite(got[1]));
                TASK_CHECK(got[0] >= -1e-12 && got[1] >= -1e-12);
            }
            // pi is stationary for the *switching* part only; with extinction
            // present propagate(s, pi) is the decaying survival mass and must
            // match the independent reference.  For the pure-switching regime
            // (both sigma zero) pi is a true zero mode and stays invariant.
            PhaseMass pPi = m.propagate(s, pi);
            PhaseMass refPi = refProp(m, s, pi);
            worst = std::max(worst, std::fabs(pPi[0] - refPi[0]));
            worst = std::max(worst, std::fabs(pPi[1] - refPi[1]));
            TASK_CHECK(pmNear(pPi, refPi, 1e-10));
            if (rc.s0 == 0.0 && rc.s1 == 0.0)
                TASK_CHECK(pmNear(pPi, pi, 1e-10));
        }
        // Exact repeated-eigenvalue analytic limit: exp(A s) = e^{a s}(I + s B)
        // with a = tr(A)/2 and B = A - a I.
        if (std::strcmp(rc.name, "repeated-eigenvalue") == 0) {
            double s = 0.7;
            std::array<double,4> M = m.matrixExponential(s);
            double A[4] = {-(rc.s0 + rc.k01), rc.k01, rc.k10, -(rc.s1 + rc.k10)};
            double a = 0.5 * (A[0] + A[3]);
            double e = std::exp(a * s);
            double B[4] = {A[0] - a, A[1], A[2], A[3] - a};
            double An[4] = {e * (1.0 + s * B[0]), e * (s * B[1]),
                            e * (s * B[2]), e * (1.0 + s * B[3])};
            for (int i = 0; i < 4; ++i) TASK_CHECK(dnear(M[i], An[i], 1e-10));
        }
    }
    std::printf("NOTE kernel/reference worst propagation error vs long-double reference = %.3e (budget 1e-10)\n", worst);
    TASK_CHECK(worst <= 1e-10);
    return 0;
}

static int test_kernel_semigroup() {
    const double s1s[] = {1e-4, 0.5, 2.0, 7.0};
    const double s2s[] = {1e-4, 0.7, 2.3, 5.0};
    const PhaseMass qs[] = {PhaseMass{{1,0}}, PhaseMass{{0,1}}, PhaseMass{{0.4,0.6}}};
    double worst = 0.0;
    for (size_t c = 0; c < sizeof(kRefCases) / sizeof(kRefCases[0]); ++c) {
        const RefCase &rc = kRefCases[c];
        MarkovMedium m = makeMedium(rc.s0, rc.s1, rc.k01, rc.k10);
        PhaseMass pi = m.stationary();
        for (size_t a = 0; a < sizeof(s1s)/sizeof(s1s[0]); ++a) {
            for (size_t b = 0; b < sizeof(s2s)/sizeof(s2s[0]); ++b) {
                for (size_t qi = 0; qi < sizeof(qs)/sizeof(qs[0]); ++qi) {
                    PhaseMass q = qs[qi];
                    PhaseMass via = m.propagate(s1s[a], m.propagate(s2s[b], q));
                    PhaseMass direct = m.propagate(s1s[a] + s2s[b], q);
                    worst = std::max(worst, std::fabs(via[0]-direct[0]));
                    worst = std::max(worst, std::fabs(via[1]-direct[1]));
                    TASK_CHECK(pmNear(via, direct, 1e-10));
                    // Reverse order must agree too (same matrix powers commute).
                    PhaseMass via2 = m.propagate(s2s[b], m.propagate(s1s[a], q));
                    TASK_CHECK(pmNear(via2, direct, 1e-10));
                }
                PhaseMass q = pi;
                PhaseMass via = m.propagate(s1s[a], m.propagate(s2s[b], q));
                PhaseMass direct = m.propagate(s1s[a] + s2s[b], q);
                TASK_CHECK(pmNear(via, direct, 1e-10));
            }
        }
    }
    std::printf("NOTE kernel/semigroup worst composition error = %.3e (budget 1e-10)\n", worst);
    TASK_CHECK(worst <= 1e-10);
    return 0;
}

static int test_kernel_stability_sweep() {
    // Extreme-but-finite parameter and distance combos must never produce
    // NaN/Inf or negative mass.
    const double sig[] = {0.0, 1e-9, 0.01, 1.0, 1e3};
    const double rates[] = {0.0, 1e-9, 0.5, 1e3};
    const double dists[] = {0.0, 1e-12, 1e-3, 1.0, 1e3, 1e6};
    int checked = 0;
    for (size_t i0 = 0; i0 < sizeof(sig)/sizeof(sig[0]); ++i0) {
        for (size_t i1 = 0; i1 < sizeof(sig)/sizeof(sig[0]); ++i1) {
            for (size_t k0 = 0; k0 < sizeof(rates)/sizeof(rates[0]); ++k0) {
                for (size_t k1 = 0; k1 < sizeof(rates)/sizeof(rates[0]); ++k1) {
                    double k01 = rates[k0], k10 = rates[k1];
                    if (k01 == 0.0 && k10 == 0.0) k10 = 1e-6; // constructor needs K>0
                    MarkovMedium m = makeMedium(sig[i0], sig[i1], k01, k10);
                    for (size_t di = 0; di < sizeof(dists)/sizeof(dists[0]); ++di) {
                        PhaseMass q = m.stationary();
                        PhaseMass p = m.propagate(dists[di], q);
                        TASK_CHECK(std::isfinite(p[0]) && std::isfinite(p[1]));
                        TASK_CHECK(p[0] >= -1e-12 && p[1] >= -1e-12);
                        TASK_CHECK(p[0] <= 1.0 + 1e-9 && p[1] <= 1.0 + 1e-9);
                        // A flight with clamped samples must stay well-defined.
                        MarkovFlight f = m.sampleFlight(std::max(1.0, dists[di] * 0.5 + 1e-6), q,
                                                        0.123456789, 0.987654321);
                        TASK_CHECK(std::isfinite(f.distance));
                        TASK_CHECK(std::isfinite(f.posterior[0]) && std::isfinite(f.posterior[1]));
                        TASK_CHECK(f.posterior[0] >= -1e-12 && f.posterior[1] >= -1e-12);
                        if (f.collision) {
                            TASK_CHECK(f.distance > 0.0 && f.distance <= std::max(1.0, dists[di]*0.5+1e-6) + 1e-9);
                            TASK_CHECK(f.phase <= 1u);
                        } else {
                            TASK_CHECK(f.phase == 2u);
                        }
                        ++checked;
                    }
                }
            }
        }
    }
    std::printf("NOTE kernel/stability sweep covered %d parameter/distance combos\n", checked);
    TASK_CHECK(checked > 0);
    return 0;
}

static int test_kernel_hg_distribution() {
    // g = 0 must be the uniform phase function 1/(4 pi).
    TASK_CHECK(dnear(markov_hg_phase(0.5, 0.0), 1.0 / (4.0 * M_PI), 1e-15));
    TASK_CHECK(dnear(markov_hg_phase(-1.0, 0.0), 1.0 / (4.0 * M_PI), 1e-15));

    // Normalisation: 2*pi * integral_{-1}^{1} p(c) dc == 1 (Simpson).
    const double gs[] = {-0.9, -0.3, 0.0, 0.6, 0.9};
    for (size_t gi = 0; gi < sizeof(gs)/sizeof(gs[0]); ++gi) {
        double g = gs[gi];
        const int N = 4000;
        double h = 2.0 / N;
        double sum = markov_hg_phase(-1.0, g) + markov_hg_phase(1.0, g);
        for (int i = 1; i < N; ++i) {
            double c = -1.0 + i * h;
            double p = markov_hg_phase(c, g);
            TASK_CHECK(std::isfinite(p) && p >= 0.0);
            sum += (i & 1) ? 4.0 * p : 2.0 * p;
        }
        double integralCos = sum * h / 3.0;          // int_{-1}^1 p(c) dc
        double sphereIntegral = 2.0 * M_PI * integralCos;
        TASK_CHECK(dnear(sphereIntegral, 1.0, 2e-4));
    }

    // Sampled mean cosine must track g.  N=12000 per regime, fixed erand48
    // stream; standard error of the mean is sqrt(Var(cos)/N) <= ~0.005 for
    // these g values, so a 0.06 bound is >10 sigma and cannot flake.
    struct HGStat { double g; double expected; double tol; };
    const HGStat stats[] = {{0.9, 0.9, 0.06}, {-0.9, -0.9, 0.06}, {0.0, 0.0, 0.03}};
    for (size_t si = 0; si < sizeof(stats)/sizeof(stats[0]); ++si) {
        unsigned short xi[3] = {0x330e, 0xabcd, 0x1234};
        const int N = 12000;
        double meanCos = 0.0;
        Vec dir(1.0, 0.0, 0.0);
        for (int i = 0; i < N; ++i) {
            Vec d = markov_sample_hg(dir, stats[si].g, xi);
            TASK_CHECK(dnear(d.mag(), 1.0, 1e-12));
            meanCos += d.dot(dir);
        }
        meanCos /= N;
        std::printf("NOTE kernel/HG g=%.1f N=%d sampled mean cos(theta)=%.4f (expected %.2f, bound %.2f; binomial-style SE <= ~0.005)\n",
                    stats[si].g, N, meanCos, stats[si].expected, stats[si].tol);
        TASK_CHECK(std::fabs(meanCos - stats[si].expected) <= stats[si].tol);
    }
    return 0;
}

static int test_kernel_box_slab() {
    MarkovBox box{Vec(-1, -2, -3), Vec(4, 5, 6)};
    MarkovBoxInterval in = markov_box_interval(Vec(0, 0, 0), Vec(1, 0, 0), box);
    TASK_CHECK(in.hit && in.originInside && dnear(in.tEnter, -1.0, 1e-12) && dnear(in.tExit, 4.0, 1e-12));

    MarkovBoxInterval fromOutside = markov_box_interval(Vec(10, 0, 0), Vec(-1, 0, 0), box);
    TASK_CHECK(fromOutside.hit && !fromOutside.originInside && dnear(fromOutside.tEnter, 6.0, 1e-12) && dnear(fromOutside.tExit, 11.0, 1e-12));

    // Ray parallel to a slab axis but outside it: no overlap.
    MarkovBoxInterval parallelOut = markov_box_interval(Vec(0, 9, 0), Vec(1, 0, 0), box);
    TASK_CHECK(!parallelOut.hit);
    // Ray missing the box entirely.
    MarkovBoxInterval miss = markov_box_interval(Vec(0, 9, 0), Vec(0, 0, 1), box);
    TASK_CHECK(!miss.hit);
    // Zero-length-ish direction component exactly 0 is handled (axis ray).
    MarkovBoxInterval axisZ = markov_box_interval(Vec(0, 0, -10), Vec(0, 0, 1), box);
    TASK_CHECK(axisZ.hit && dnear(axisZ.tEnter, 7.0, 1e-12) && dnear(axisZ.tExit, 16.0, 1e-12));
    return 0;
}

// ---------------------------------------------------------------------------
// FLIGHTS group
// ---------------------------------------------------------------------------

static int test_flights_invalid_arguments() {
    MarkovMedium m = makeMedium(1.0, 0.5, 0.3, 0.7);
    TASK_CHECK(throwsInvalidArgument([&]{ m.sampleFlight(1.0, PhaseMass{{0.5, 0.6}}, 0.5, 0.5); }));
    TASK_CHECK(throwsInvalidArgument([&]{ m.sampleFlight(1.0, PhaseMass{{-0.1, 1.1}}, 0.5, 0.5); }));
    TASK_CHECK(throwsInvalidArgument([&]{ m.sampleFlight(1.0, PhaseMass{{1.0, 0.0}}, 0.0, 0.5); }));
    TASK_CHECK(throwsInvalidArgument([&]{ m.sampleFlight(1.0, PhaseMass{{1.0, 0.0}}, 1.0, 0.5); }));
    TASK_CHECK(throwsInvalidArgument([&]{ m.sampleFlight(1.0, PhaseMass{{1.0, 0.0}}, -0.2, 0.5); }));
    TASK_CHECK(throwsInvalidArgument([&]{ m.sampleFlight(1.0, PhaseMass{{1.0, 0.0}}, std::nan(""), 0.5); }));
    TASK_CHECK(throwsInvalidArgument([&]{ m.sampleFlight(1.0, PhaseMass{{1.0, 0.0}}, 0.5, 0.0); }));
    TASK_CHECK(throwsInvalidArgument([&]{ m.sampleFlight(1.0, PhaseMass{{1.0, 0.0}}, 0.5, 1.0); }));
    TASK_CHECK(throwsInvalidArgument([&]{ m.sampleFlight(-1.0, PhaseMass{{1.0, 0.0}}, 0.5, 0.5); }));
    TASK_CHECK(throwsInvalidArgument([&]{ m.sampleFlight(std::nan(""), PhaseMass{{1.0, 0.0}}, 0.5, 0.5); }));
    // Valid clamped-range samples and zero window are accepted.
    const double lo48 = std::ldexp(1.0, -48);          // 2^-48
    MarkovFlight f0 = m.sampleFlight(0.0, m.stationary(), lo48, 1.0 - lo48);
    TASK_CHECK(!f0.collision && dnear(f0.distance, 0.0) && f0.phase == 2u);
    return 0;
}

static int test_flights_inert_escape() {
    MarkovMedium m = makeMedium(0.0, 0.0, 0.3, 0.7); // pure switching, S(s)=1
    PhaseMass q{{0.2, 0.8}};
    for (size_t i = 0; i < 8; ++i) {
        double u = 0.05 + 0.11 * i;
        double v = 0.9 - 0.07 * i;
        MarkovFlight f = m.sampleFlight(1.5, q, u, v);
        TASK_CHECK(!f.collision);
        TASK_CHECK(dnear(f.distance, 1.5, 1e-15));
        TASK_CHECK(f.phase == 2u);
        PhaseMass expected = m.propagate(1.5, q);
        double S = expected[0] + expected[1];
        TASK_CHECK(dnear(f.posterior[0], expected[0] / S, 1e-12));
        TASK_CHECK(dnear(f.posterior[1], expected[1] / S, 1e-12));
        TASK_CHECK(dnear(f.posterior[0] + f.posterior[1], 1.0, 1e-12));
    }
    // Stationary q stays exactly stationary on escape.
    MarkovFlight fp = m.sampleFlight(4.0, m.stationary(), 0.4, 0.6);
    TASK_CHECK(!fp.collision && pmNear(fp.posterior, m.stationary(), 1e-12));
    return 0;
}

static int test_flights_endpoint_rule() {
    MarkovMedium m = makeMedium(1.0, 0.2, 0.3, 0.7);
    PhaseMass pi = m.stationary();
    const double L = 2.0;
    PhaseMass mEnd = m.propagate(L, pi);
    double S = mEnd[0] + mEnd[1];
    double uEnd = 1.0 - S; // exactly F(L) from the same kernel evaluation
    TASK_CHECK(uEnd > 0.0 && uEnd < 1.0);

    // Sample landing exactly on the window end is an escape by contract.
    MarkovFlight atEnd = m.sampleFlight(L, pi, uEnd, 0.5);
    TASK_CHECK(!atEnd.collision);
    TASK_CHECK(dnear(atEnd.distance, L, 1e-15));
    TASK_CHECK(atEnd.phase == 2u);
    TASK_CHECK(dnear(atEnd.posterior[0], mEnd[0] / S, 1e-12));
    TASK_CHECK(dnear(atEnd.posterior[1], mEnd[1] / S, 1e-12));

    // A sample just inside the CDF must collide strictly before the end.
    double uIn = uEnd - 1e-9;
    if (uIn > 0.0) {
        MarkovFlight in = m.sampleFlight(L, pi, uIn, 0.5);
        TASK_CHECK(in.collision);
        TASK_CHECK(in.distance > 0.0 && in.distance < L);
        TASK_CHECK(in.phase <= 1u);
        TASK_CHECK((in.phase == 0u && dnear(in.posterior[0], 1.0)) ||
                   (in.phase == 1u && dnear(in.posterior[1], 1.0)));
    }
    // u beyond F(L) escapes.
    MarkovFlight beyond = m.sampleFlight(L, pi, std::min(0.999999, uEnd + 0.01), 0.5);
    TASK_CHECK(!beyond.collision && dnear(beyond.distance, L));
    return 0;
}

static int test_flights_cdf_roundtrip() {
    MarkovMedium m = makeMedium(1.5, 0.4, 0.5, 0.8);
    PhaseMass qs[] = {m.stationary(), PhaseMass{{0.2, 0.8}}, PhaseMass{{1.0, 0.0}}};
    double worstResidual = 0.0;
    int collisions = 0;
    // Deterministic u grid plus fixed erand48 samples.
    unsigned short xi[3] = {0x1111, 0x2222, 0x3333};
    for (size_t qi = 0; qi < sizeof(qs)/sizeof(qs[0]); ++qi) {
        PhaseMass q = qs[qi];
        for (int i = 0; i < 400; ++i) {
            double u;
            if (i < 200) u = (double)(i + 1) / 201.0;       // uniform grid in (0,1)
            else u = markov_clamped_erand48(xi);           // fixed RNG stream
            double v = markov_clamped_erand48(xi);
            MarkovFlight f = m.sampleFlight(30.0, q, u, v);
            if (!f.collision) continue; // thick window: only pathological q can escape
            ++collisions;
            PhaseMass mt = m.propagate(f.distance, q);
            double cdfBack = 1.0 - (mt[0] + mt[1]);
            double resid = std::fabs(cdfBack - u);
            worstResidual = std::max(worstResidual, resid);
            TASK_CHECK(resid <= 1e-9); // required first-collision CDF back-sub error
            TASK_CHECK(f.distance > 0.0 && f.distance < 30.0);
            TASK_CHECK(f.phase <= 1u);
        }
    }
    std::printf("NOTE flights/cdf-roundtrip collisions=%d worst |F(t)-u|=%.3e (budget 1e-9)\n",
                collisions, worstResidual);
    TASK_CHECK(collisions > 1000);
    TASK_CHECK(worstResidual <= 1e-9);
    return 0;
}

static int test_flights_phase_frequency() {
    // Moderate two-phase medium where both phases eventually collide.
    MarkovMedium m = makeMedium(2.0, 0.35, 0.4, 0.6);
    PhaseMass q = m.stationary();
    const double L = 40.0, h = 0.005;
    double I[2];
    refCollisionIntegrals(m, q, L, h, I);
    double Ftot = I[0] + I[1];
    double p0ref = I[0] / Ftot; // conditional phase-0 fraction among collisions in [0,L]
    TASK_CHECK(dnear(Ftot, 1.0, 0.02)); // window is optically long

    const int N = 20000; // sample size; binomial standard error basis below
    unsigned short xi[3] = {0x7777, 0x8888, 0x9999};
    int n0 = 0, nColl = 0, nEscape = 0;
    for (int i = 0; i < N; ++i) {
        double u = markov_clamped_erand48(xi);
        double v = markov_clamped_erand48(xi);
        MarkovFlight f = m.sampleFlight(L, q, u, v);
        if (f.collision) { ++nColl; if (f.phase == 0u) ++n0; }
        else ++nEscape;
    }
    double obs = (double)n0 / (double)nColl;
    double se = std::sqrt(p0ref * (1.0 - p0ref) / (double)nColl);
    double bound = 8.0 * se + 1e-4; // ~8 sigma guard against seed luck
    std::printf("NOTE flights/phase-frequency N=%d (collisions=%d escapes=%d) obs P0=%.4f ref P0=%.4f "
                "binomial SE=%.5f used bound=%.4f (8*SE+1e-4)\n",
                N, nColl, nEscape, obs, p0ref, se, bound);
    TASK_CHECK(nColl > N * 0.9);
    TASK_CHECK(std::fabs(obs - p0ref) <= bound);
    // The reference phase mix must be non-trivial (both phases contribute).
    TASK_CHECK(p0ref > 0.05 && p0ref < 0.95);
    return 0;
}

static int test_flights_strong_contrast_bias() {
    // Strong contrast: phase 0 is dense (sigma 18), phase 1 thin (0.15),
    // slow symmetric switching so the Markov memory is clearly visible.
    MarkovMedium m = makeMedium(18.0, 0.15, 0.08, 0.08);
    PhaseMass pi = m.stationary();
    TASK_CHECK(pmNear(pi, PhaseMass{{0.5, 0.5}}, 1e-15));
    double sigmaBar = pi[0] * 18.0 + pi[1] * 0.15; // wrong average-sigma Beer rate

    // (a) The true joint CDF differs strongly from the averaged Beer CDF.
    double maxGap = 0.0; double sAtMax = 0.0;
    for (double s = 0.0; s <= 3.0; s += 0.01) {
        PhaseMass mm = m.propagate(s, pi);
        double Ftrue = 1.0 - (mm[0] + mm[1]);
        double Favg = 1.0 - std::exp(-sigmaBar * s);
        double g = std::fabs(Ftrue - Favg);
        if (g > maxGap) { maxGap = g; sAtMax = s; }
    }
    std::printf("NOTE flights/contrast avg-sigma bias: max |F_markov - F_avgBeer|=%.4f at s=%.2f (sigmaBar=%.3f)\n",
                maxGap, sAtMax, sigmaBar);
    TASK_CHECK(maxGap > 0.15); // measured ~0.44: averaging extinctions is plainly wrong

    // (b) Surviving a segment shifts the posterior hard toward the thin phase;
    // resetting q back to pi for the next segment would bias the next CDF.
    const double L = 1.0;
    PhaseMass survived = m.propagate(L, pi);
    double S = survived[0] + survived[1];
    PhaseMass qTrue = {{survived[0] / S, survived[1] / S}};
    std::printf("NOTE flights/contrast posterior after surviving s=%.1f: q=[%.4f,%.4f] vs pi=[0.5,0.5]\n",
                L, qTrue[0], qTrue[1]);
    TASK_CHECK(qTrue[1] > 0.8);                       // thin phase dominates survivors
    TASK_CHECK(std::fabs(qTrue[1] - 0.5) > 0.3);    // large posterior shift

    double maxResetGap = 0.0;
    for (double s = 0.0; s <= 2.0; s += 0.01) {
        PhaseMass a = m.propagate(s, pi);           // wrong: reset to pi every leg
        PhaseMass b = m.propagate(s, qTrue);        // correct: carry posterior
        double Fa = 1.0 - (a[0] + a[1]);
        double Fb = 1.0 - (b[0] + b[1]);
        maxResetGap = std::max(maxResetGap, std::fabs(Fa - Fb));
    }
    std::printf("NOTE flights/contrast reset-pi bias: max next-leg CDF gap=%.4f\n", maxResetGap);
    TASK_CHECK(maxResetGap > 0.15); // measured ~0.46

    // (c) A large sampled flight set matches the Markov phase-frequency
    // reference rather than the naive 50/50 stationary mix.
    const int N = 12000;
    unsigned short xi[3] = {0xaaaa, 0xbbbb, 0xcccc};
    int n0 = 0, nColl = 0;
    for (int i = 0; i < N; ++i) {
        MarkovFlight f = m.sampleFlight(20.0, pi, markov_clamped_erand48(xi),
                                        markov_clamped_erand48(xi));
        if (f.collision) { ++nColl; if (f.phase == 0u) ++n0; }
    }
    double obsP0 = (double)n0 / nColl;
    double I[2];
    refCollisionIntegrals(m, pi, 20.0, 0.005, I);
    double refP0 = I[0] / (I[0] + I[1]);
    double se = std::sqrt(refP0 * (1 - refP0) / nColl);
    std::printf("NOTE flights/contrast frequency N=%d obs P0=%.4f markov-ref P0=%.4f "
                "(naive pi0=0.5) SE=%.5f\n", N, obsP0, refP0, se);
    TASK_CHECK(std::fabs(obsP0 - refP0) <= 8.0 * se + 1e-4);
    TASK_CHECK(std::fabs(refP0 - 0.5) > 0.05); // phase history changes the mix
    return 0;
}

static int test_flights_regime_sweep() {
    struct Regime { double s0, s1, k01, k10; const char *name; };
    const Regime regs[] = {
        {1.0, 1.0, 0.3, 0.7, "equal-sigma"},
        {0.0, 3.0, 0.3, 0.7, "one-sigma-zero"},
        {3.0, 0.0, 0.3, 0.7, "other-sigma-zero"},
        {1.0, 0.2, 0.0, 1.0, "one-way-k01"},
        {1.0, 0.2, 1.0, 0.0, "one-way-k10"},
        {1.0, 0.0, 0.0, 1.0, "repeated-eigenvalue"},
        {0.001, 0.001, 1e-6, 1e-6, "very-thin"},
        {50.0, 40.0, 0.01, 0.02, "optical-thick"},
        {0.0, 0.0, 0.3, 0.7, "no-extinction"},
        {1e3, 1e3, 1e3, 1e3, "large-rates"},
    };
    int flights = 0;
    for (size_t r = 0; r < sizeof(regs)/sizeof(regs[0]); ++r) {
        MarkovMedium m = makeMedium(regs[r].s0, regs[r].s1, regs[r].k01, regs[r].k10);
        PhaseMass q = m.stationary();
        const double windows[] = {1e-6, 0.05, 1.0, 25.0};
        for (size_t w = 0; w < sizeof(windows)/sizeof(windows[0]); ++w) {
            for (int i = 0; i < 40; ++i) {
                unsigned short xi[3] = {(unsigned short)(i + 1), (unsigned short)(r*7+3), (unsigned short)(w*13+5)};
                MarkovFlight f = m.sampleFlight(windows[w], q,
                                                markov_clamped_erand48(xi),
                                                markov_clamped_erand48(xi));
                TASK_CHECK(std::isfinite(f.distance));
                TASK_CHECK(std::isfinite(f.posterior[0]) && std::isfinite(f.posterior[1]));
                TASK_CHECK(f.posterior[0] >= 0.0 && f.posterior[1] >= 0.0);
                TASK_CHECK(dnear(f.posterior[0] + f.posterior[1], 1.0, 1e-9));
                if (f.collision) {
                    TASK_CHECK(f.phase == 0u || f.phase == 1u);
                    TASK_CHECK(f.distance > 0.0 && f.distance < windows[w] + 1e-12);
                    TASK_CHECK((f.phase == 0u && f.posterior[0] == 1.0) ||
                               (f.phase == 1u && f.posterior[1] == 1.0));
                } else {
                    TASK_CHECK(f.phase == 2u);
                    TASK_CHECK(dnear(f.distance, windows[w], 1e-12));
                }
                ++flights;
            }
        }
    }
    std::printf("NOTE flights/regime-sweep executed %d flights across 10 regimes x 4 windows\n", flights);
    TASK_CHECK(flights == 10 * 4 * 40);
    return 0;
}

// ---------------------------------------------------------------------------
// TRANSPORT group (real Scene / Renderer)
// ---------------------------------------------------------------------------

static int test_transport_stats_defaults() {
    Scene s;
    MarkovStats z;
    TASK_CHECK(z.collisions[0] == 0 && z.collisions[1] == 0);
    TASK_CHECK(z.surfaceEvents == 0 && z.shadowQueries == 0 && z.posteriorUpdates == 0);
    s.reset_markov_stats();
    const MarkovStats &st = s.markov_stats();
    TASK_CHECK(st.collisions[0] == 0 && st.collisions[1] == 0);
    TASK_CHECK(st.surfaceEvents == 0 && st.shadowQueries == 0 && st.posteriorUpdates == 0);
    TASK_CHECK(!s.markov_enabled());

    MarkovMedium m = makeMedium(1.0, 0.5, 0.3, 0.7);
    MarkovBox box{Vec(-1,-1,-1), Vec(1,1,1)};
    std::vector<MarkovPointLight> lights;
    // Boundary event budgets are accepted.
    s.set_markov_medium(box, std::make_shared<MarkovMedium>(m), lights, 1);
    TASK_CHECK(s.markov_enabled());
    s.set_markov_medium(box, std::make_shared<MarkovMedium>(m), lights, 128);
    TASK_CHECK(s.markov_enabled());
    // Illegal budgets rejected.
    TASK_CHECK(throwsInvalidArgument([&]{ s.set_markov_medium(box, std::make_shared<MarkovMedium>(m), lights, 0); }));
    TASK_CHECK(throwsInvalidArgument([&]{ s.set_markov_medium(box, std::make_shared<MarkovMedium>(m), lights, 129); }));
    s.clear_markov_medium();
    TASK_CHECK(!s.markov_enabled());
    TASK_CHECK(s.markov_stats().surfaceEvents == 0);
    return 0;
}

static int test_transport_config_recovery() {
    Scene s;
    Sphere irrelevant(Vec(0, 0, 0), 1.0, Material(DIFF, Vec(0.5,0.5,0.5)));
    s.add(&irrelevant);
    MarkovMedium m1 = makeMedium(1.0, 0.5, 0.3, 0.7);
    std::shared_ptr<MarkovMedium> med1 = std::make_shared<MarkovMedium>(m1);
    MarkovBox box1{Vec(-3,-3,-3), Vec(3,3,3)};
    std::vector<MarkovPointLight> noLights;

    s.set_markov_medium(box1, med1, noLights, 8);
    TASK_CHECK(s.markov_enabled());

    Ray ray(Vec(0, 0, 5), Vec(0, 0, -1));
    unsigned short xiA[3] = {11, 22, 33};
    Vec c1 = s.trace_ray(ray, 0, xiA);
    MarkovStats s1 = s.markov_stats();
    TASK_CHECK(std::isfinite(c1.x) && std::isfinite(c1.y) && std::isfinite(c1.z));
    TASK_CHECK(s1.collisions[0] + s1.collisions[1] > 0); // active medium was used

    // Reproduce with a fresh identical seed: deterministic.
    s.reset_markov_stats();
    unsigned short xiB[3] = {11, 22, 33};
    Vec c2 = s.trace_ray(ray, 0, xiB);
    MarkovStats s2 = s.markov_stats();
    TASK_CHECK(c1.x == c2.x && c1.y == c2.y && c1.z == c2.z);
    TASK_CHECK(statsEqual(s1, s2));

    // A series of invalid configurations must all throw and leave config A.
    MarkovBox zeroLen{Vec(0,0,0), Vec(0,1,1)};
    MarkovBox nanBox{Vec(0,0,0), Vec(std::nan(""),1,1)};
    std::vector<MarkovPointLight> badIntensity;
    badIntensity.push_back(MarkovPointLight{Vec(0,0,0), -1.0});
    std::vector<MarkovPointLight> nanIntensity;
    nanIntensity.push_back(MarkovPointLight{Vec(0,0,0), std::nan("")});
    std::vector<MarkovPointLight> badPos;
    badPos.push_back(MarkovPointLight{Vec(std::nan(""),0,0), 1.0});
    TASK_CHECK(throwsInvalidArgument([&]{ s.set_markov_medium(box1, nullptr, noLights, 8); }));
    TASK_CHECK(throwsInvalidArgument([&]{ s.set_markov_medium(zeroLen, med1, noLights, 8); }));
    TASK_CHECK(throwsInvalidArgument([&]{ s.set_markov_medium(nanBox, med1, noLights, 8); }));
    TASK_CHECK(throwsInvalidArgument([&]{ s.set_markov_medium(box1, med1, badIntensity, 8); }));
    TASK_CHECK(throwsInvalidArgument([&]{ s.set_markov_medium(box1, med1, nanIntensity, 8); }));
    TASK_CHECK(throwsInvalidArgument([&]{ s.set_markov_medium(box1, med1, badPos, 8); }));
    TASK_CHECK(throwsInvalidArgument([&]{ s.set_markov_medium(box1, med1, noLights, 0); }));
    TASK_CHECK(throwsInvalidArgument([&]{ s.set_markov_medium(box1, med1, noLights, 129); }));

    // Old configuration and its deterministic trace must be untouched.
    s.reset_markov_stats();
    unsigned short xiC[3] = {11, 22, 33};
    Vec c3 = s.trace_ray(ray, 0, xiC);
    MarkovStats s3 = s.markov_stats();
    TASK_CHECK(c1.x == c3.x && c1.y == c3.y && c1.z == c3.z);
    TASK_CHECK(statsEqual(s1, s3));
    TASK_CHECK(s.markov_enabled());

    // A valid replacement is accepted and resets counters.
    MarkovMedium m2 = makeMedium(0.2, 0.2, 0.9, 0.1);
    s.set_markov_medium(MarkovBox{Vec(-2,-2,-2), Vec(2,2,2)},
                        std::make_shared<MarkovMedium>(m2), noLights, 3);
    TASK_CHECK(s.markov_enabled());
    const MarkovStats &st = s.markov_stats();
    TASK_CHECK(st.collisions[0] == 0 && st.surfaceEvents == 0);
    return 0;
}

static int test_transport_direct_light() {
    // Inert medium (both sigma zero) but a non-empty light list selects the
    // full Markov transport; with maxEvents=1 the primary DIFF event is
    // shaded by the explicit point light and no continuation is traced.
    Scene s;
    Sphere ball(Vec(0, 0, 0), 1.0, Material(DIFF, Vec(0.5, 0.5, 0.5)));
    s.add(&ball);
    MarkovMedium inert(MediumPhase{0, Vec(1,1,1), 0}, MediumPhase{0, Vec(1,1,1), 0}, 0.3, 0.7);
    std::vector<MarkovPointLight> lights;
    lights.push_back(MarkovPointLight{Vec(0, 0, 3), 4.0 * M_PI}); // I/r^2 * cos/pi -> 0.5
    s.set_markov_medium(MarkovBox{Vec(-5,-5,-5), Vec(5,5,5)},
                        std::make_shared<MarkovMedium>(inert), lights, 1);
    unsigned short xi[3] = {11, 22, 33};
    Vec c = s.trace_ray(Ray(Vec(0, 0, 6), Vec(0, 0, -1)), 0, xi);
    std::printf("NOTE transport/direct-light on-axis c=(%.12g,%.12g,%.12g)\n", c.x, c.y, c.z);
    TASK_CHECK(dnear(c.x, 0.5, 1e-9) && dnear(c.y, 0.5, 1e-9) && dnear(c.z, 0.5, 1e-9));
    const MarkovStats &st = s.markov_stats();
    TASK_CHECK(st.surfaceEvents == 1);
    TASK_CHECK(st.shadowQueries == 1);
    TASK_CHECK(st.collisions[0] == 0 && st.collisions[1] == 0);
    TASK_CHECK(st.posteriorUpdates == 1); // m/S arrival posterior hand-off
    return 0;
}

static int test_transport_shadow_occlusion() {
    const double intensity = 20.0;
    const Vec lightPos(2, 0, 3);
    const Vec P(0, 0, 1);                 // primary sphere hit point
    const Vec toL = lightPos - P;
    const double d2 = toL.dot(toL);       // 8
    const double cosv = Vec(0,0,1).dot(toL * (1.0 / std::sqrt(d2))); // 1/sqrt2
    const double expectedOpen = 0.5 * (cosv / M_PI) * (intensity / d2);

    // Open shadow path: contribution matches the analytic kernel.
    {
        Scene s;
        Sphere ball(Vec(0, 0, 0), 1.0, Material(DIFF, Vec(0.5, 0.5, 0.5)));
        s.add(&ball);
        MarkovMedium inert(MediumPhase{0, Vec(1,1,1), 0}, MediumPhase{0, Vec(1,1,1), 0}, .3, .7);
        std::vector<MarkovPointLight> lights;
        lights.push_back(MarkovPointLight{lightPos, intensity});
        s.set_markov_medium(MarkovBox{Vec(-5,-5,-5), Vec(5,5,5)},
                            std::make_shared<MarkovMedium>(inert), lights, 1);
        unsigned short xi[3] = {11, 22, 33};
        Vec c = s.trace_ray(Ray(Vec(0, 0, 6), Vec(0, 0, -1)), 0, xi);
        std::printf("NOTE transport/shadow open c=%.12g expected=%.12g\n", c.x, expectedOpen);
        TASK_CHECK(dnear(c.x, expectedOpen, 1e-9));
        TASK_CHECK(dnear(c.y, expectedOpen, 1e-9));
        TASK_CHECK(s.markov_stats().shadowQueries == 1);
    }

    // A finite DIFF blocker sitting exactly on the shadow segment (but off
    // the primary ray) must occlude the light: the event contributes zero.
    {
        Scene s;
        Sphere ball(Vec(0, 0, 0), 1.0, Material(DIFF, Vec(0.5, 0.5, 0.5)));
        s.add(&ball);
        Sphere blocker(Vec(1, 0, 2), 0.25, Material(DIFF, Vec(0.2, 0.2, 0.2)));
        s.add(&blocker);
        MarkovMedium inert(MediumPhase{0, Vec(1,1,1), 0}, MediumPhase{0, Vec(1,1,1), 0}, .3, .7);
        std::vector<MarkovPointLight> lights;
        lights.push_back(MarkovPointLight{lightPos, intensity});
        s.set_markov_medium(MarkovBox{Vec(-5,-5,-5), Vec(5,5,5)},
                            std::make_shared<MarkovMedium>(inert), lights, 1);
        unsigned short xi[3] = {11, 22, 33};
        Vec c = s.trace_ray(Ray(Vec(0, 0, 6), Vec(0, 0, -1)), 0, xi);
        std::printf("NOTE transport/shadow blocked c=(%.3g,%.3g,%.3g)\n", c.x, c.y, c.z);
        TASK_CHECK(c.x == 0.0 && c.y == 0.0 && c.z == 0.0);
        const MarkovStats &st = s.markov_stats();
        TASK_CHECK(st.surfaceEvents == 1); // primary ball only; blocker not hit by primary
        TASK_CHECK(st.shadowQueries == 1); // the shadow query was still cast and occluded
    }
    return 0;
}

static int test_transport_emit_attribution() {
    Scene s;
    Sphere lamp(Vec(0, 0, 0), 1.0, Material(EMIT, Vec(), Vec(1, 2, 3)));
    s.add(&lamp);
    MarkovMedium inert(MediumPhase{0, Vec(1,1,1), 0}, MediumPhase{0, Vec(1,1,1), 0}, .3, .7);
    std::vector<MarkovPointLight> lights;
    lights.push_back(MarkovPointLight{Vec(0, 0, 4), 100.0}); // must not touch EMIT
    s.set_markov_medium(MarkovBox{Vec(-5,-5,-5), Vec(5,5,5)},
                        std::make_shared<MarkovMedium>(inert), lights, 4);
    unsigned short xi[3] = {7, 7, 7};
    Vec c = s.trace_ray(Ray(Vec(0, 0, 3), Vec(0, 0, -1)), 0, xi);
    // Original EMIT is accumulated exactly by the real continuation/hit and
    // point lights never add to an EMIT surface.
    TASK_CHECK(c.x == 1.0 && c.y == 2.0 && c.z == 3.0);
    const MarkovStats &st = s.markov_stats();
    TASK_CHECK(st.surfaceEvents == 1);
    TASK_CHECK(st.shadowQueries == 0);
    TASK_CHECK(st.collisions[0] == 0 && st.collisions[1] == 0);
    TASK_CHECK(st.posteriorUpdates == 1);
    return 0;
}

static int test_transport_event_cap() {
    // Equal, very high extinction makes every sampled flight collide within
    // << box size regardless of the clamped draw; each trace must spend
    // exactly maxEvents real volume events and stop.
    for (unsigned E = 1; E <= 5; ++E) {
        Scene s;
        MarkovMedium dense(MediumPhase{50.0, Vec(0.8,0.8,0.8), 0.0},
                           MediumPhase{50.0, Vec(0.8,0.8,0.8), 0.0}, 0.01, 0.01);
        std::vector<MarkovPointLight> noLights;
        s.set_markov_medium(MarkovBox{Vec(-10,-10,-10), Vec(10,10,10)},
                            std::make_shared<MarkovMedium>(dense), noLights, E);
        unsigned short xi[3] = {(unsigned short)(100 + E), 200, 300};
        Vec c = s.trace_ray(Ray(Vec(0, 0, 0), Vec(0, 0, 1)), 0, xi);
        const MarkovStats &st = s.markov_stats();
        uint64_t coll = st.collisions[0] + st.collisions[1];
        std::printf("NOTE transport/cap E=%u collisions=%llu (p0=%llu p1=%llu) surf=%llu post=%llu c=(%.2g,%.2g,%.2g)\n",
                    E, (unsigned long long)coll,
                    (unsigned long long)st.collisions[0], (unsigned long long)st.collisions[1],
                    (unsigned long long)st.surfaceEvents, (unsigned long long)st.posteriorUpdates,
                    c.x, c.y, c.z);
        TASK_CHECK(coll == (uint64_t)E);
        TASK_CHECK(st.surfaceEvents == 0);
        TASK_CHECK(st.shadowQueries == 0);
        TASK_CHECK(st.posteriorUpdates == (uint64_t)E);
        TASK_CHECK(std::isfinite(c.x) && std::isfinite(c.y) && std::isfinite(c.z));
        TASK_CHECK(c.x >= 0 && c.y >= 0 && c.z >= 0);
    }
    return 0;
}

static int test_transport_posterior_chain() {
    // Real Scene with one DIFF sphere inside a contrasting medium.  Search
    // deterministic seeds (varying erand48's high seed word, which drives the
    // first clamped sample) for a trace whose primary leg reaches the surface
    // without a volume collision.  Then verify the recorded posterior chain:
    // the surface arrival q = m/S matches the independent propagation of the
    // known segment length from pi, is clearly not pi, and every later leg
    // starts from the previous event's posterior (crossing the DIFF direction
    // change without resetting).
    Scene s;
    Sphere ball(Vec(0, 1, 0), 0.8, Material(DIFF, Vec(0.7, 0.7, 0.7)));
    s.add(&ball);
    MarkovMedium med = makeMedium(2.0, 0.25, 0.3, 0.5, 0.2, -0.2);
    PhaseMass pi = med.stationary();
    s.set_markov_medium(MarkovBox{Vec(-6,-6,-6), Vec(6,6,6)},
                        std::make_shared<MarkovMedium>(med),
                        std::vector<MarkovPointLight>{}, 4);
    MarkovRecorder rec;
    s.set_markov_recorder(&rec);

    bool found = false;
    for (int seed = 0; seed < 256 && !found; ++seed) {
        s.reset_markov_stats();
        rec.clear();
        unsigned short xi[3] = {1, 2, (unsigned short)seed};
        Vec c = s.trace_ray(Ray(Vec(0, -1.5, 0), Vec(0, 1, 0)), 0, xi);
        (void)c;
        if (rec.records.empty() || rec.records[0].kind != 1 || rec.records[0].phase != 0u)
            continue;
        const MarkovEventRecord &r0 = rec.records[0];
        // Primary leg starts at the camera ray origin inside the box -> pi;
        // the surface distance is the recorded flight distance (1.7).
        PhaseMass ref = med.propagate(r0.distance, pi);
        double S = ref[0] + ref[1];
        PhaseMass qRef = {{ref[0] / S, ref[1] / S}};
        if (!pmNear(r0.eventQ, qRef, 1e-10)) continue;
        if (std::fabs(r0.eventQ[0] - pi[0]) <= 0.05) continue; // must actually move
        // Chain invariant across all events of this single ray.
        bool chain = true;
        for (size_t i = 1; i < rec.records.size(); ++i) {
            if (!pmNear(rec.records[i].legQ, rec.records[i-1].eventQ, 1e-12)) chain = false;
        }
        if (!chain || rec.records.size() < 2) continue;
        found = true;
        const MarkovStats &st = s.markov_stats();
        TASK_CHECK(st.collisions[0] + st.collisions[1] + st.surfaceEvents ==
                   (uint64_t)rec.records.size());
        std::printf("NOTE transport/posterior-chain seed=%d records=%zu r0d=%.3f qSurface=[%.4f,%.4f] "
                    "ref=[%.4f,%.4f] pi=[%.4f,%.4f] seq:",
                    seed, rec.records.size(), r0.distance,
                    r0.eventQ[0], r0.eventQ[1], qRef[0], qRef[1], pi[0], pi[1]);
        for (size_t i = 0; i < rec.records.size(); ++i)
            std::printf(" %s%u", rec.records[i].kind == 0 ? "V" : "S", rec.records[i].phase);
        std::printf("\n");
        TASK_CHECK(rec.records[1].legQ[0] != pi[0] || rec.records[1].legQ[1] != pi[1]);
    }
    TASK_CHECK(found);
    return 0;
}

static int test_transport_inert_legacy_equivalence() {
    // Both sigmas zero and no point lights: markov mode delegates to the
    // original recursive tracer, so colours and the erand48 successor must be
    // bit-identical to a scene with markov mode disabled.
    Sphere ball(Vec(0, 0, 0), 1.0, Material(DIFF, Vec(0.8, 0.2, 0.2)));
    Sphere lamp(Vec(0, -3, 0), 1.0, Material(EMIT, Vec(), Vec(2.0, 2.0, 2.0)));

    Scene marked;
    marked.add(&ball);
    marked.add(&lamp);
    MarkovMedium inert(MediumPhase{0, Vec(1,1,1), 0}, MediumPhase{0, Vec(1,1,1), 0}, .3, .7);
    marked.set_markov_medium(MarkovBox{Vec(-6,-6,-6), Vec(6,6,6)},
                             std::make_shared<MarkovMedium>(inert),
                             std::vector<MarkovPointLight>{}, 16);
    unsigned short xiM[3] = {1234, 5678, 9012};
    Vec cM = marked.trace_ray(Ray(Vec(0, 0, 4), Vec(0, 0, -1)), 0, xiM);

    Scene plain;
    plain.add(&ball);
    plain.add(&lamp);
    unsigned short xiP[3] = {1234, 5678, 9012};
    Vec cP = plain.trace_ray(Ray(Vec(0, 0, 4), Vec(0, 0, -1)), 0, xiP);

    std::printf("NOTE transport/inert-legacy marked=(%.17g,%.17g,%.17g) plain=(%.17g,%.17g,%.17g)\n",
                cM.x, cM.y, cM.z, cP.x, cP.y, cP.z);
    TASK_CHECK(cM.x == cP.x && cM.y == cP.y && cM.z == cP.z);
    TASK_CHECK(xiM[0] == xiP[0] && xiM[1] == xiP[1] && xiM[2] == xiP[2]);

    // The fixed api-consumer EMIT case additionally guarantees the direct EMIT
    // fast path leaves the seed untouched.
    Scene emitOnly;
    Sphere eLamp(Vec(0, 0, 0), 1.0, Material(EMIT, Vec(), Vec(1, 2, 3)));
    emitOnly.add(&eLamp);
    emitOnly.set_markov_medium(MarkovBox{Vec(-1,-1,-1), Vec(1,1,1)},
                               std::make_shared<MarkovMedium>(inert),
                               std::vector<MarkovPointLight>{}, 16);
    unsigned short xiE[3] = {1, 2, 3};
    Vec cE = emitOnly.trace_ray(Ray(Vec(0, 0, 3), Vec(0, 0, -1)), 0, xiE);
    TASK_CHECK(cE.x == 1.0 && cE.y == 2.0 && cE.z == 3.0);
    TASK_CHECK(xiE[0] == 1 && xiE[1] == 2 && xiE[2] == 3);
    return 0;
}

static int test_transport_renderer_png() {
    Scene s;
    Sphere hero(Vec(0, 0, 0.4), 0.8, Material(DIFF, Vec(0.85, 0.6, 0.45)));
    s.add(&hero);
    Sphere glow(Vec(1.4, -0.2, 1.4), 0.3, Material(EMIT, Vec(), Vec(3, 2, 1)));
    s.add(&glow);
    MarkovMedium med = makeMedium(1.2, 0.15, 0.35, 0.25, 0.6, -0.3, 0.9, 0.9);
    std::vector<MarkovPointLight> lights;
    lights.push_back(MarkovPointLight{Vec(1.6, -1.4, 3.0), 24.0});
    lights.push_back(MarkovPointLight{Vec(-2.0, 1.0, 2.4), 14.0});
    s.set_markov_medium(MarkovBox{Vec(-3,-3,-1), Vec(3,3,3.4)},
                        std::make_shared<MarkovMedium>(med), lights, 6);

    Camera camera(Vec(0, -6.5, 1.4), Vec(0, 0.1, 0.7), 24, 18);
    Renderer renderer(&s, &camera);
    renderer.render(1);
    for (int y = 0; y < renderer.height(); ++y) {
        for (int x = 0; x < renderer.width(); ++x) {
            Vec p = renderer.get_pixel(x, y);
            TASK_CHECK(std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.z));
            TASK_CHECK(p.x >= 0.0 && p.y >= 0.0 && p.z >= 0.0);
        }
    }
    const char *td = std::getenv("TMPDIR");
    std::string path = td ? std::string(td) + "/markov_suite_render.png"
                          : std::string(".task-build/markov_suite_render.png");
    renderer.save_image(path.c_str());
    long sz = fileSize(path);
    std::printf("NOTE transport/renderer-png %s bytes=%ld stats surf=%llu coll=%llu shadow=%llu\n",
                path.c_str(), sz,
                (unsigned long long)s.markov_stats().surfaceEvents,
                (unsigned long long)(s.markov_stats().collisions[0] + s.markov_stats().collisions[1]),
                (unsigned long long)s.markov_stats().shadowQueries);
    TASK_CHECK(sz > 0);
    return 0;
}

// ---------------------------------------------------------------------------
// Case table (driver.c provides main and task_check)
// ---------------------------------------------------------------------------

const struct task_case task_cases[] = {
    {"kernel", "stationary_and_validation", test_kernel_stationary},
    {"kernel", "propagate_linearity",       test_kernel_propagate_linearity},
    {"kernel", "reference_matrix_exponential", test_kernel_reference_exponential},
    {"kernel", "semigroup_law",             test_kernel_semigroup},
    {"kernel", "stability_sweep",           test_kernel_stability_sweep},
    {"kernel", "hg_distribution",           test_kernel_hg_distribution},
    {"kernel", "box_slab",                  test_kernel_box_slab},

    {"flights", "invalid_arguments",        test_flights_invalid_arguments},
    {"flights", "inert_escape",             test_flights_inert_escape},
    {"flights", "endpoint_rule",            test_flights_endpoint_rule},
    {"flights", "cdf_roundtrip",            test_flights_cdf_roundtrip},
    {"flights", "phase_frequency",          test_flights_phase_frequency},
    {"flights", "strong_contrast_bias",     test_flights_strong_contrast_bias},
    {"flights", "regime_sweep",             test_flights_regime_sweep},

    {"transport", "stats_defaults",         test_transport_stats_defaults},
    {"transport", "config_recovery",        test_transport_config_recovery},
    {"transport", "direct_light",           test_transport_direct_light},
    {"transport", "shadow_occlusion",       test_transport_shadow_occlusion},
    {"transport", "emit_attribution",       test_transport_emit_attribution},
    {"transport", "event_cap",              test_transport_event_cap},
    {"transport", "posterior_chain",        test_transport_posterior_chain},
    {"transport", "inert_legacy_equivalence", test_transport_inert_legacy_equivalence},
    {"transport", "renderer_png",           test_transport_renderer_png},
};

const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
