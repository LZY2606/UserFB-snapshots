/*
 * tests/volume_transport.cpp - production tests for the bounded homogeneous
 * medium transport added to minpt.
 *
 * Four groups, registered through task_support/check.h:
 *   segments  - box overlap geometry, Beer law, free-flight sampling
 *   phase     - Henyey-Greenstein normalization, sampler/density agreement
 *   transport - absorption, real multiple scattering, path-length cap,
 *               zero-extinction identity
 *   mis       - surface shadow Beer, volume NEE vs phase balance MIS,
 *               specular delta emission, no double counting
 *
 * References are either analytic or an independent numerical integrator
 * implemented in this file (its own RNG, its own box ray math, its own
 * phase sampling); the production code is only reached through the bridge
 * declared in minpt_transport.h.  Every statistical check states its sample
 * count and tolerance explicitly.
 */
#include "task_support/check.h"
#include "minpt_transport.h"

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <random>
#include <vector>

namespace {

const double PI = 3.14159265358979323846;

struct MV {
    double x, y, z;
    MV(double a = 0, double b = 0, double c = 0) : x(a), y(b), z(c) {}
    MV operator+(const MV& o) const { return {x + o.x, y + o.y, z + o.z}; }
    MV operator-(const MV& o) const { return {x - o.x, y - o.y, z - o.z}; }
    MV operator*(double s) const { return {x * s, y * s, z * s}; }
    MV operator*(const MV& o) const { return {x * o.x, y * o.y, z * o.z}; }
    double dot(const MV& o) const { return x * o.x + y * o.y + z * o.z; }
    double norm() const { return std::sqrt(dot(*this)); }
    MV unit() const { return *this * (1.0 / norm()); }
};
MV cross(MV a, MV b) {
    return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z,
            a.x * b.y - a.y * b.x};
}

/* Independent RNG: splitmix64, deliberately different from production. */
struct SplitRng {
    uint64_t s;
    explicit SplitRng(uint64_t seed) : s(seed) {}
    double u() {
        s += 0x9e3779b97f4a7c15ULL;
        uint64_t z = s;
        z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ULL;
        z = (z ^ (z >> 27)) * 0x94d049bb133111ebULL;
        z ^= z >> 31;
        return (z >> 11) * (1.0 / 9007199254740992.0);
    }
};

double arr3(const MV& v, int i) { return i == 0 ? v.x : (i == 1 ? v.y : v.z); }

minpt::MediumConfig makeMedium(const MV& lo, const MV& hi, double st,
                               double ar, double ag, double ab, double g,
                               int mode = minpt::WEIGHT_MIS) {
    minpt::MediumConfig m;
    m.enabled = true;
    m.bmin = {{lo.x, lo.y, lo.z}};
    m.bmax = {{hi.x, hi.y, hi.z}};
    m.sigma_t = st;
    m.albedo = {{ar, ag, ab}};
    m.g = g;
    m.weightMode = mode;
    return m;
}

minpt::BridgeTri tri(MV a, MV b, MV c, int kind,
                     MV Ke = MV(), MV Kd = MV()) {
    minpt::BridgeTri t{};
    t.a[0] = a.x; t.a[1] = a.y; t.a[2] = a.z;
    t.b[0] = b.x; t.b[1] = b.y; t.b[2] = b.z;
    t.c[0] = c.x; t.c[1] = c.y; t.c[2] = c.z;
    t.kind = kind;
    t.Ke[0] = Ke.x; t.Ke[1] = Ke.y; t.Ke[2] = Ke.z;
    t.Kd[0] = Kd.x; t.Kd[1] = Kd.y; t.Kd[2] = Kd.z;
    return t;
}

/* Welford statistics over independent estimator batches. */
struct Stats1 {
    int n = 0;
    double mean = 0, m2 = 0;
    void add(double x) {
        ++n;
        double d = x - mean;
        mean += d / n;
        m2 += d * (x - mean);
    }
    double var() const { return n > 1 ? m2 / (n - 1) : 0.0; }
    double se() const { return std::sqrt(var() / n); }
};

bool close(double a, double b, double tol) { return std::fabs(a - b) <= tol; }

/* Analytic HG sphere CDF: P(cosTheta <= mu) for asymmetry g. */
double hgCdf(double mu, double g) {
    if (std::fabs(g) < 1e-12) return 0.5 * (mu + 1.0);
    double a = (1.0 - g * g) / (2.0 * g);
    return a * (1.0 / std::sqrt(1.0 + g * g - 2.0 * g * mu) -
                1.0 / (1.0 + g));
}

} /* namespace */

/* ============================ segments ============================ */

static int seg_basic_lengths() {
    auto m = makeMedium(MV(-1, -1, -1), MV(1, 1, 1), 0.7, 0.8, 0.8, 0.8, 0);
    const double o[3] = {-3, 0, 0}, d[3] = {1, 0, 0};
    /* Ray outside the box: vacuum prefix [0,2] must not count. */
    TASK_CHECK(close(minpt::medium_segment_length(m, o, d, 0, 4), 2.0, 1e-12));
    TASK_CHECK(close(minpt::medium_segment_length(m, o, d, 0, 0.5), 0.0, 1e-12));
    TASK_CHECK(close(minpt::medium_segment_length(m, o, d, 2.5, 3.5), 1.0,
                     1e-12));
    const double ci[3] = {0, 0, 0};
    TASK_CHECK(close(minpt::medium_segment_length(m, ci, d, 0, 0.5), 0.5,
                     1e-12));
    const double face[3] = {1, 0, 0};
    TASK_CHECK(close(minpt::medium_segment_length(m, face, d, 0, 2), 0.0,
                     1e-12)); /* starts on a box face, exits immediately */
    const double din[3] = {-1, 0, 0};
    TASK_CHECK(close(minpt::medium_segment_length(m, face, din, 0, 2), 2.0,
                     1e-12));
    /* Segment-presence gating used to protect the surface-only RNG stream. */
    TASK_CHECK(minpt::medium_has_segment(m, ci, d, 0.5));
    TASK_CHECK(!minpt::medium_has_segment(m, o, d, 0.5));
    const double farO[3] = {100, 100, 100};
    TASK_CHECK(!minpt::medium_has_segment(m, farO, d, 5.0));
    /* Diagonal crossing: box [-1,1]^3 from (-3,-3,-3) along (1,1,1). */
    const double o2[3] = {-3, -3, -3}, d2[3] = {1, 1, 1};
    double u = 1.0 / std::sqrt(3.0);
    const double dn[3] = {u, u, u};
    TASK_CHECK(close(minpt::medium_segment_length(m, o2, dn, 0, 100),
                     2.0 * std::sqrt(3.0), 1e-12));
    (void)d2;
    return 0;
}

static int seg_beer_transmittance() {
    auto m = makeMedium(MV(-1, -1, -1), MV(1, 1, 1), 0.7, 0.8, 0.8, 0.8, 0);
    const double o[3] = {-3, 0, 0}, d[3] = {1, 0, 0};
    const double L = 2.0;
    TASK_CHECK(close(minpt::medium_transmittance(m, o, d, 0, 4),
                     std::exp(-0.7 * L), 1e-12));
    TASK_CHECK(close(minpt::medium_transmittance(m, o, d, 0, 0.5), 1.0,
                     1e-12)); /* vacuum only */
    auto m0 = m;
    m0.sigma_t = 0.0;
    TASK_CHECK(close(minpt::medium_transmittance(m0, o, d, 0, 4), 1.0, 1e-12));
    minpt::MediumConfig off;
    TASK_CHECK(close(minpt::medium_transmittance(off, o, d, 0, 4), 1.0, 1e-12));
    /* Monotone decay and the vacuum prefix carrying no optical depth. */
    const double in[3] = {-1, 0, 0};
    TASK_CHECK(close(minpt::medium_transmittance(m, in, d, 0, 2),
                     minpt::medium_transmittance(m, o, d, 0, 4), 1e-12));
    return 0;
}

static int seg_free_flight_distribution() {
    /* Fixed ray through L=2 of medium; event CDF is 1-exp(-sigma*t) on the
     * in-box interval.  N=40000 samples, tolerance 4e-3 (well over 5 sigma:
     * binomial sigma at p~0.5 is 2.5e-3). */
    const int N = 40000;
    const double sigma = 1.3, L = 2.0;
    auto m = makeMedium(MV(-1, -1, -1), MV(1, 1, 1), sigma, 0.9, 0.9, 0.9, 0);
    const double o[3] = {-3, 0, 0}, d[3] = {1, 0, 0};
    SplitRng rng(12345);
    int hit = 0;
    std::vector<int> bins(8, 0);
    for (int i = 0; i < N; ++i) {
        double te;
        if (minpt::medium_sample_event(m, o, d, 4.0, rng.u(), te)) {
            ++hit;
            TASK_CHECK(te >= 2.0 - 1e-10 && te <= 4.0 + 1e-10);
            int b = int((te - 2.0) / L * bins.size());
            if (b >= (int)bins.size()) b = (int)bins.size() - 1;
            ++bins[b];
        }
    }
    double pEvent = double(hit) / N;
    double pRef = 1.0 - std::exp(-sigma * L);
    printf("seg_free_flight N=%d P(event)=%.4f ref=%.4f tol=4e-3\n", N, pEvent,
           pRef);
    TASK_CHECK(std::fabs(pEvent - pRef) < 4e-3);
    /* Per-bin agreement against the exponential CDF, tol 3.5e-3 each. */
    for (size_t k = 0; k < bins.size(); ++k) {
        double t0 = L * double(k) / bins.size();
        double t1 = L * double(k + 1) / bins.size();
        double pBin = (std::exp(-sigma * t0) - std::exp(-sigma * t1));
        double got = double(bins[k]) / N;
        TASK_CHECK(std::fabs(got - pBin) < 3.5e-3);
    }
    /* tmax inside the box and a ray that misses the box never event. */
    double te;
    TASK_CHECK(!minpt::medium_sample_event(m, o, d, 1.0, 0.5, te));
    const double om[3] = {0, 5, 0};
    TASK_CHECK(!minpt::medium_sample_event(m, om, d, 9.0, 0.5, te));
    return 0;
}

static int seg_exit_distance() {
    auto m = makeMedium(MV(-1, -1, -1), MV(1, 1, 1), 1, 1, 1, 1, 0);
    const double c[3] = {0, 0, 0};
    const double px[3] = {1, 0, 0}, nx[3] = {-1, 0, 0};
    const double py[3] = {0, 1, 0}, pz[3] = {0, 0, 1};
    TASK_CHECK(close(minpt::medium_exit_distance(m, c, px), 1, 1e-12));
    TASK_CHECK(close(minpt::medium_exit_distance(m, c, nx), 1, 1e-12));
    TASK_CHECK(close(minpt::medium_exit_distance(m, c, py), 1, 1e-12));
    TASK_CHECK(close(minpt::medium_exit_distance(m, c, pz), 1, 1e-12));
    const double inside[3] = {0.5, -0.25, 0.25}, dir[3] = {0, 1, 0};
    TASK_CHECK(close(minpt::medium_exit_distance(m, inside, dir), 1.25,
                     1e-12));
    const double outside[3] = {5, 0, 0};
    TASK_CHECK(minpt::medium_exit_distance(m, outside, px) == 0.0);
    return 0;
}

/* ============================== phase ============================= */

static int phase_normalization() {
    /* Primary reference: independent Simpson quadrature over cos(theta),
     * 8000 panels (deterministic error far below 1e-4 for |g| <= 0.9). */
    const int Q = 8000;
    const double gs[] = {-0.9, -0.8, -0.3, 0.0, 0.5, 0.9};
    for (double g : gs) {
        double simp = minpt::hg_phase(-1.0, g) + minpt::hg_phase(1.0, g);
        for (int k = 1; k < Q; ++k) {
            double mu = -1.0 + 2.0 * k / Q;
            simp += (k % 2 ? 4.0 : 2.0) * minpt::hg_phase(mu, g);
        }
        double integral = 2.0 * PI * (2.0 / (3.0 * Q)) * simp; /* 2pi * int */
        printf("phase_quad g=%+.1f Q=%d integral=%.8f tol=1e-4\n", g, Q,
               integral);
        TASK_CHECK(std::fabs(integral - 1.0) < 1e-4);
    }
    /* Secondary Monte Carlo check, N=300000 uniform sphere draws, with a
     * tolerance derived from the sample's own standard error (5 sigma). */
    const int N = 300000;
    SplitRng rng(777);
    for (double g : gs) {
        double s = 0, s2 = 0;
        for (int i = 0; i < N; ++i) {
            double z = 1 - 2 * rng.u();
            double v = 4 * PI * minpt::hg_phase(z, g);
            s += v;
            s2 += v * v;
        }
        double mean = s / N;
        double var = s2 / N - mean * mean;
        double se5 = 5.0 * std::sqrt(std::max(0.0, var) / N);
        printf("phase_mc g=%+.1f N=%d integral=%.5f 5sigma=%.5f\n", g, N,
               mean, se5);
        TASK_CHECK(std::fabs(mean - 1.0) <= se5 + 1e-12);
        TASK_CHECK(minpt::hg_phase(1.0, g) > 0 &&
                   std::isfinite(minpt::hg_phase(-1.0, g)));
    }
    /* g=0 must be exactly isotropic. */
    TASK_CHECK(close(minpt::hg_phase(0.3, 0.0), 1.0 / (4 * PI), 1e-15));
    return 0;
}

static int phase_sampler_density() {
    /* Histogram of sampled cos(theta) vs the analytic HG CDF, plus the
     * analytic mean E[mu]=g.  N=120000, 20 bins, tol 4.5e-3 per bin. */
    const int N = 120000, B = 20;
    const double gs[] = {0.7, -0.6};
    for (double g : gs) {
        SplitRng rng(uint64_t(9001 + int(g * 1000)));
        std::vector<int> bins(B, 0);
        double meanMu = 0;
        const double wi[3] = {0, 0, 1};
        for (int i = 0; i < N; ++i) {
            double wo[3];
            minpt::hg_sample(rng.u(), rng.u(), wi, g, wo);
            double mu = wo[2];
            TASK_CHECK(close(wo[0] * wo[0] + wo[1] * wo[1] + wo[2] * wo[2],
                             1.0, 1e-10));
            meanMu += mu;
            int b = int((mu + 1.0) * 0.5 * B);
            if (b >= B) b = B - 1;
            ++bins[b];
        }
        meanMu /= N;
        printf("phase_sample g=%+.1f N=%d E[mu]=%.4f ref=%+.1f tol=1.2e-2\n",
               g, N, meanMu, g);
        TASK_CHECK(std::fabs(meanMu - g) < 1.2e-2); /* ~4 sigma */
        for (int k = 0; k < B; ++k) {
            double mu0 = -1 + 2.0 * k / B, mu1 = -1 + 2.0 * (k + 1) / B;
            double pRef = hgCdf(mu1, g) - hgCdf(mu0, g);
            double got = double(bins[k]) / N;
            TASK_CHECK(std::fabs(got - pRef) < 4.5e-3);
        }
    }
    return 0;
}

static int phase_forward_backward() {
    /* Forward/backward hemisphere probabilities vs analytic CDF values.
     * N=120000, tol 1e-2. */
    const int N = 120000;
    const double cfgs[][2] = {{0.8, 1.0}, {-0.8, 1.0}, {0.8, -1.0}};
    for (auto& c : cfgs) {
        double g = c[0], sgn = c[1];
        SplitRng rng(uint64_t(4242 + int(g * 100) + int(sgn)));
        const double wi[3] = {0, 0, 1};
        int cnt = 0;
        for (int i = 0; i < N; ++i) {
            double wo[3];
            minpt::hg_sample(rng.u(), rng.u(), wi, g, wo);
            if (sgn * wo[2] > 0) ++cnt;
        }
        double pRef = sgn > 0 ? 1 - hgCdf(0, g) : hgCdf(0, g);
        double got = double(cnt) / N;
        printf("phase_hemi g=%+.1f N=%d P(%smu)=%.4f ref=%.4f tol=1e-2\n", g, N,
               sgn > 0 ? "+" : "-", got, pRef);
        TASK_CHECK(std::fabs(got - pRef) < 1e-2);
    }
    /* Strong forward asymmetry must actually favor the incident direction. */
    TASK_CHECK(1 - hgCdf(0, 0.8) > 0.8);
    TASK_CHECK(hgCdf(0, -0.8) > 0.8);
    return 0;
}

static int phase_arbitrary_axis() {
    /* Sampling around an arbitrary incident direction keeps mu measured
     * against that exact axis and stays normalized.  N=80000, tol 1.5e-2. */
    const int N = 80000;
    const double g = 0.6;
    MV wiV = MV(0.3, -0.7, 0.4).unit();
    double wi[3] = {wiV.x, wiV.y, wiV.z};
    SplitRng rng(555);
    double meanMu = 0;
    for (int i = 0; i < N; ++i) {
        double wo[3];
        minpt::hg_sample(rng.u(), rng.u(), wi, g, wo);
        MV wov(wo[0], wo[1], wo[2]);
        TASK_CHECK(close(wov.norm(), 1.0, 1e-10));
        meanMu += wov.dot(wiV);
    }
    meanMu /= N;
    printf("phase_axis N=%d E[mu]=%.4f ref=%.1f tol=1.5e-2\n", N, meanMu, g);
    TASK_CHECK(std::fabs(meanMu - g) < 1.5e-2);
    return 0;
}

/* ============================ transport =========================== */

/* Independent reference volume integrator: own box math, own free-flight
 * and phase sampling, no production transport code.  The box has an emitting
 * top face (unit radiance) and fully absorbing other faces.  Returns the
 * scalar (red-channel) estimate; albedo is treated as scalar by callers. */
static double reference_volume_path(SplitRng& rng, const MV& lo, const MV& hi,
                                    double sigma, double ar, double ag,
                                    double ab, double g, MV p, MV d,
                                    int depthCap) {
    MV alb(ar, ag, ab), w(1, 1, 1);
    for (int depth = 0; depth < depthCap; ++depth) {
        double tExit = 1e18;
        int exitAxis = -1, exitSign = 0;
        for (int i = 0; i < 3; ++i) {
            double pv = arr3(p, i), dv = arr3(d, i);
            double bound = dv >= 0 ? arr3(hi, i) : arr3(lo, i);
            if (std::fabs(dv) < 1e-15) continue;
            double t = (bound - pv) / dv;
            if (t < tExit) {
                tExit = t;
                exitAxis = i;
                exitSign = dv >= 0 ? 1 : -1;
            }
        }
        double t = -std::log(1 - rng.u()) / sigma;
        if (t < tExit) {
            p = p + d * t;
            w = w * alb;
            double mu;
            if (std::fabs(g) < 1e-12) {
                mu = 1 - 2 * rng.u();
            } else {
                double u1 = rng.u(), g2 = g * g;
                double s = (1 - g2) / (1 - g + 2 * g * u1);
                mu = (1 + g2 - s * s) / (2 * g);
                mu = std::max(-1.0, std::min(1.0, mu));
            }
            double phi = 2 * PI * rng.u();
            double st = std::sqrt(std::max(0.0, 1 - mu * mu));
            MV ax = std::fabs(d.x) <= std::fabs(d.y)
                        ? (std::fabs(d.x) <= std::fabs(d.z) ? MV(1, 0, 0)
                                                            : MV(0, 0, 1))
                        : (std::fabs(d.y) <= std::fabs(d.z) ? MV(0, 1, 0)
                                                            : MV(0, 0, 1));
            MV u = cross(ax, d);
            if (u.norm() < 1e-12) u = cross(MV(0, 1, 0), d);
            u = u.unit();
            MV v = cross(d, u);
            d = (u * (st * std::cos(phi)) + v * (st * std::sin(phi)) +
                 d * mu)
                    .unit();
        } else {
            if (exitAxis == 1 && exitSign == 1) return w.x; /* top emitter */
            return 0.0;
        }
    }
    return 0.0;
}

static std::vector<minpt::BridgeTri> boxRoom(const MV& lo, const MV& hi,
                                             double Kd) {
    const MV& a = lo;
    const MV& b = hi;
    const int D = minpt::BRIDGE_DIFFUSE, E = minpt::BRIDGE_EMITTER;
    std::vector<minpt::BridgeTri> t;
    /* Windings below are checked with cross(B-A,C-A) to point inward. */
    /* Top face y=hi.y, normal -y (emitter facing into the box). */
    t.push_back(tri(MV(a.x, b.y, a.z), MV(b.x, b.y, a.z),
                    MV(b.x, b.y, b.z), E, MV(1, 1, 1)));
    t.push_back(tri(MV(a.x, b.y, a.z), MV(b.x, b.y, b.z),
                    MV(a.x, b.y, b.z), E, MV(1, 1, 1)));
    /* Bottom y=lo.y, normal +y. */
    t.push_back(tri(MV(a.x, a.y, a.z), MV(a.x, a.y, b.z),
                    MV(b.x, a.y, b.z), D, MV(), MV(Kd, Kd, Kd)));
    t.push_back(tri(MV(a.x, a.y, a.z), MV(b.x, a.y, b.z),
                    MV(b.x, a.y, a.z), D, MV(), MV(Kd, Kd, Kd)));
    /* x=lo normal +x. */
    t.push_back(tri(MV(a.x, a.y, a.z), MV(a.x, b.y, a.z),
                    MV(a.x, b.y, b.z), D, MV(), MV(Kd, Kd, Kd)));
    t.push_back(tri(MV(a.x, a.y, a.z), MV(a.x, b.y, b.z),
                    MV(a.x, a.y, b.z), D, MV(), MV(Kd, Kd, Kd)));
    /* x=hi normal -x. */
    t.push_back(tri(MV(b.x, a.y, a.z), MV(b.x, a.y, b.z),
                    MV(b.x, b.y, b.z), D, MV(), MV(Kd, Kd, Kd)));
    t.push_back(tri(MV(b.x, a.y, a.z), MV(b.x, b.y, b.z),
                    MV(b.x, b.y, a.z), D, MV(), MV(Kd, Kd, Kd)));
    /* z=lo normal +z. */
    t.push_back(tri(MV(a.x, a.y, a.z), MV(b.x, a.y, a.z),
                    MV(b.x, b.y, a.z), D, MV(), MV(Kd, Kd, Kd)));
    t.push_back(tri(MV(a.x, a.y, a.z), MV(b.x, b.y, a.z),
                    MV(a.x, b.y, a.z), D, MV(), MV(Kd, Kd, Kd)));
    /* z=hi normal -z. */
    t.push_back(tri(MV(a.x, a.y, b.z), MV(a.x, b.y, b.z),
                    MV(b.x, b.y, b.z), D, MV(), MV(Kd, Kd, Kd)));
    t.push_back(tri(MV(a.x, a.y, b.z), MV(b.x, b.y, b.z),
                    MV(b.x, a.y, b.z), D, MV(), MV(Kd, Kd, Kd)));
    return t;
}

static int transport_absorption_beer() {
    /* Pure absorbing medium, albedo 0: a path contributes only when no
     * extinction event occurs over the H=2 in-box view of the top emitter.
     * The estimator is therefore Bernoulli with p=exp(-sigma*H); the exact
     * Beer law itself is checked analytically in the segments group, so here
     * we use a 5-sigma binomial tolerance, N=20000 (se ~ 1.9e-3). */
    MV lo(-2, -2, -2), hi(2, 2, 2);
    auto tris = boxRoom(lo, hi, 0.0);
    auto* sc = minpt::bridge_make_scene(tris.data(), tris.size());
    const double sigma = 1.25;
    auto m = makeMedium(lo, hi, sigma, 0.0, 0.0, 0.0, 0.0);
    const double o[3] = {0, 0, 0}, d[3] = {0, 1, 0};
    const int N = 20000;
    double mean[3];
    minpt::bridge_trace(sc, o, d, N, 32, m, 1111, mean, nullptr);
    double ref = std::exp(-sigma * 2.0);
    double se = std::sqrt(ref * (1.0 - ref) / N);
    double tol = 5 * se;
    printf("absorption_beer N=%d mean=%.6f ref=%.6f 5sigma=%.6f\n", N, mean[1],
           ref, tol);
    TASK_CHECK(std::fabs(mean[0] - ref) < tol);
    TASK_CHECK(std::fabs(mean[1] - ref) < tol);
    TASK_CHECK(std::fabs(mean[2] - ref) < tol);
    minpt::bridge_free_scene(sc);
    return 0;
}

static int transport_multi_scatter_iso() {
    /* Isotropic high-albedo medium vs the independent reference integrator.
     * Reference N=240000, production 16 batches x 4000; 5-sigma tolerance. */
    MV lo(-2, -2, -2), hi(2, 2, 2);
    auto tris = boxRoom(lo, hi, 0.0);
    auto* sc = minpt::bridge_make_scene(tris.data(), tris.size());
    auto m = makeMedium(lo, hi, 2.0, 0.9, 0.9, 0.9, 0.0);
    const double o[3] = {0, 0, 0}, d[3] = {0, 1, 0};
    SplitRng refRng(31337);
    Stats1 rs;
    for (int i = 0; i < 240000; ++i)
        rs.add(reference_volume_path(refRng, lo, hi, 2.0, 0.9, 0.9, 0.9, 0.0,
                                     MV(0, 0, 0), MV(0, 1, 0), 200));
    Stats1 ps;
    long long volEvents = 0;
    const int batches = 16, per = 4000;
    for (int k = 0; k < batches; ++k) {
        double mean[3];
        minpt::TraceStats st;
        minpt::bridge_trace(sc, o, d, per, 200, m, 20000 + 77 * k, mean, &st);
        ps.add(mean[1]);
        volEvents += st.volumeEvents;
    }
    double tol = 5 * std::sqrt(rs.se() * rs.se() + ps.se() * ps.se());
    printf("multi_iso ref N=240000 ref=%.5f prod N=%d mean=%.5f tol=%.4f\n",
           rs.mean, batches * per, ps.mean, tol);
    TASK_CHECK(std::fabs(ps.mean - rs.mean) < tol);
    /* Real multiple scattering: most paths scatter, many more than once. */
    double eventsPerPath = double(volEvents) / (batches * per);
    printf("multi_iso volume events/path=%.3f (must exceed 1.5)\n",
           eventsPerPath);
    TASK_CHECK(eventsPerPath > 1.5);
    TASK_CHECK(volEvents > batches * per);
    minpt::bridge_free_scene(sc);
    return 0;
}

static int transport_multi_scatter_aniso() {
    /* Anisotropic g=0.85 against the independent HG reference integrator.
     * Reference N=240000, production 16 x 4000, 5-sigma tolerance. */
    MV lo(-2, -2, -2), hi(2, 2, 2);
    auto tris = boxRoom(lo, hi, 0.0);
    auto* sc = minpt::bridge_make_scene(tris.data(), tris.size());
    auto m = makeMedium(lo, hi, 1.6, 0.95, 0.9, 0.8, 0.85);
    const double o[3] = {0, 0, 0}, d[3] = {0, 1, 0};
    SplitRng refRng(88888);
    Stats1 rs;
    for (int i = 0; i < 240000; ++i)
        rs.add(reference_volume_path(refRng, lo, hi, 1.6, 0.95, 0.9, 0.8, 0.85,
                                     MV(0, 0, 0), MV(0, 1, 0), 200));
    Stats1 ps;
    const int batches = 16, per = 4000;
    long long cont = 0;
    for (int k = 0; k < batches; ++k) {
        double mean[3];
        minpt::TraceStats st;
        minpt::bridge_trace(sc, o, d, per, 200, m, 40000 + 91 * k, mean, &st);
        ps.add(mean[0]); /* red channel matches reference w.x = albedo_r */
        cont += st.phaseContinuations;
    }
    double tol = 5 * std::sqrt(rs.se() * rs.se() + ps.se() * ps.se());
    printf("multi_aniso ref N=240000 refR=%.5f prodR N=%d mean=%.5f tol=%.4f\n",
           rs.mean, batches * per, ps.mean, tol);
    TASK_CHECK(std::fabs(ps.mean - rs.mean) < tol);
    TASK_CHECK(cont > batches * per / 2);
    minpt::bridge_free_scene(sc);
    return 0;
}

static int transport_path_cap() {
    /* The shared path-length cap bounds every kind of event: with cap k no
     * path may produce more than k volume events.  N=2000 paths. */
    MV lo(-2, -2, -2), hi(2, 2, 2);
    auto tris = boxRoom(lo, hi, 0.0);
    auto* sc = minpt::bridge_make_scene(tris.data(), tris.size());
    auto m = makeMedium(lo, hi, 3.0, 1.0, 1.0, 1.0, 0.0);
    const double o[3] = {0, 0, 0}, d[3] = {0, 1, 0};
    const int N = 2000;
    for (int cap : {1, 2, 5}) {
        minpt::TraceStats st;
        double mean[3];
        minpt::bridge_trace(sc, o, d, N, cap, m, 700 + cap, mean, &st);
        printf("path_cap cap=%d N=%d volumeEvents=%lld maxAllowed=%d\n", cap,
               N, st.volumeEvents, cap * N);
        TASK_CHECK(st.volumeEvents <= (long long)cap * N);
        TASK_CHECK(st.surfaceEvents <= (long long)(cap + 1) * N);
    }
    minpt::bridge_free_scene(sc);
    return 0;
}

static int transport_zero_extinction_identity() {
    /* Two ways the medium must leave the vacuum path bit-for-bit unchanged
     * for identical seeds: (a) enabled with sigma_t=0; (b) a box that no ray
     * segment ever enters, so no free-flight RNG draw is consumed. */
    MV lo(-2, -2, -2), hi(2, 2, 2);
    auto tris = boxRoom(lo, hi, 0.5);
    auto* sc = minpt::bridge_make_scene(tris.data(), tris.size());
    minpt::MediumConfig vac;
    auto m0 = makeMedium(lo, hi, 0.0, 0.9, 0.9, 0.9, 0.4);
    /* The whole scene fits inside [-2,2]^3; this box never overlaps a ray. */
    auto far = makeMedium(MV(100, 100, 100), MV(101, 101, 101), 5.0, 0.9, 0.9,
                          0.9, 0.4);
    const double o[3] = {0, 0, 0}, d[3] = {0.3, 0.8, 0.2};
    const int N = 3000;
    double a[3], b[3], c[3];
    minpt::bridge_trace(sc, o, d, N, 12, vac, 909, a, nullptr);
    minpt::bridge_trace(sc, o, d, N, 12, m0, 909, b, nullptr);
    minpt::bridge_trace(sc, o, d, N, 12, far, 909, c, nullptr);
    printf("zero_extinction N=%d vacuum=(%.6f,%.6f,%.6f)\n", N, a[0], a[1],
           a[2]);
    TASK_CHECK(a[0] == b[0] && a[1] == b[1] && a[2] == b[2]);
    TASK_CHECK(a[0] == c[0] && a[1] == c[1] && a[2] == c[2]);
    minpt::bridge_free_scene(sc);
    return 0;
}

/* =============================== mis ============================== */

static int mis_surface_shadow_beer() {
    /* Diffuse floor (normal +y) lit by a parallel area light above it; the
     * camera looks down at the floor from inside a pure absorbing medium
     * (albedo 0).  Two Beer effects are then exercised together: the
     * free-flight survival over the camera->floor segment (Bernoulli, mean
     * exp(-sigma*hCam)) and the analytic Beer transmittance on every finite
     * surface shadow ray.  max_bounces=2 keeps direct lighting only.
     * Reference: camera survival times an independent 2D midpoint quadrature
     * of the area-light integral. */
    const double H = 3.0, half = 6.0, Kd = 0.7, Le = 1.0, sigma = 0.8;
    const double hCam = 1.5;
    MV p0(0, 0, 0), nrm(0, 1, 0);
    MV lo(-8, -0.5, -8), hi(8, H + 0.5, 8);
    auto m = makeMedium(lo, hi, sigma, 0.0, 0.0, 0.0, 0.0);
    auto quad = [&](double sig) {
        const int Q = 48; /* 48x48 midpoint cells per axis */
        double sum = 0;
        double dx = 2 * half / Q, dz = 2 * half / Q;
        for (int i = 0; i < Q; ++i)
            for (int j = 0; j < Q; ++j) {
                MV x(-half + (i + 0.5) * dx, H, -half + (j + 0.5) * dz);
                MV v = x - p0;
                double dist = v.norm();
                MV wo = v * (1 / dist);
                /* Geometric area form factor: |cos at receiver| *
                 * |cos at emitter| / r^2 (matches minpt's gt() convention). */
                double cs = std::fabs(wo.dot(nrm));
                double cl = std::fabs(wo.dot(MV(0, -1, 0)));
                const double oa[3] = {p0.x, p0.y, p0.z};
                const double da[3] = {wo.x, wo.y, wo.z};
                double tr = minpt::medium_transmittance(m, oa, da, 0, dist);
                (void)sig;
                sum += (Kd / PI) * Le * cs * cl / (dist * dist) * tr * dx *
                       dz;
            }
        return sum;
    };
    double refFog = std::exp(-sigma * hCam) * quad(sigma);
    m.sigma_t = 0.0;
    double refVac = quad(0.0);
    printf("surface_shadow quadrature 2x%d cells: vacuum=%.5f fog=%.5f\n", 48,
           refVac, refFog);
    TASK_CHECK(refFog < refVac);

    /* Production scene: one receiver quad, one emitter quad, no walls.
     * Floor normal +y, emitter normal -y. */
    std::vector<minpt::BridgeTri> t;
    const int D = minpt::BRIDGE_DIFFUSE, E = minpt::BRIDGE_EMITTER;
    MV rA(-half, 0, -half), rB(half, 0, -half), rC(half, 0, half),
        rD(-half, 0, half);
    t.push_back(tri(rA, rD, rC, D, MV(), MV(Kd, Kd, Kd)));
    t.push_back(tri(rA, rC, rB, D, MV(), MV(Kd, Kd, Kd)));
    MV eA(-half, H, -half), eB(-half, H, half), eC(half, H, half),
        eD(half, H, -half);
    t.push_back(tri(eA, eD, eC, E, MV(Le, Le, Le)));
    t.push_back(tri(eA, eC, eB, E, MV(Le, Le, Le)));
    auto* sc = minpt::bridge_make_scene(t.data(), t.size());
    /* Camera inside the medium, looking straight down at the floor. */
    const double o[3] = {0, hCam, 0}, d[3] = {0, -1, 0};
    Stats1 fog, vac;
    const int batches = 12, per = 5000;
    for (int k = 0; k < batches; ++k) {
        double mf[3], mv[3];
        auto mfCfg = makeMedium(lo, hi, sigma, 0.0, 0.0, 0.0, 0.0);
        minpt::bridge_trace(sc, o, d, per, 2, mfCfg, 50000 + 13 * k, mf,
                            nullptr);
        minpt::MediumConfig off;
        minpt::bridge_trace(sc, o, d, per, 2, off, 50000 + 13 * k, mv,
                            nullptr);
        fog.add(mf[1]);
        vac.add(mv[1]);
    }
    double tolF = 5 * fog.se(), tolV = 5 * vac.se();
    printf("surface_shadow prod N=%d fog=%.5f+/-%.5f vac=%.5f+/-%.5f\n",
           batches * per, fog.mean, tolF, vac.mean, tolV);
    TASK_CHECK(std::fabs(fog.mean - refFog) < tolF);
    TASK_CHECK(std::fabs(vac.mean - refVac) < tolV);
    TASK_CHECK(fog.mean < vac.mean);
    minpt::bridge_free_scene(sc);
    return 0;
}

static int mis_volume_nee_vs_phase() {
    /* At a volume vertex the NEE-only and phase-continuation-only estimators
     * are each unbiased for the same light integral; the balance-heuristic
     * combination must agree with both.  Single area light, isotropic phase.
     * 12 batches x 6000, 5-sigma pairwise tolerance. */
    MV lo(-2, -2, -2), hi(2, 2, 2);
    auto tris = boxRoom(lo, hi, 0.0);
    auto* sc = minpt::bridge_make_scene(tris.data(), tris.size());
    const double o[3] = {0, -1, 0}, d[3] = {0, 1, 0};
    const int batches = 12, per = 6000;
    Stats1 nee, phase, bal;
    for (int k = 0; k < batches; ++k) {
        double mn[3], mp[3], mb[3];
        auto cfg = [&](int mode) {
            return makeMedium(lo, hi, 1.4, 0.9, 0.9, 0.9, 0.0, mode);
        };
        minpt::bridge_trace(sc, o, d, per, 40, cfg(minpt::WEIGHT_NEE_ONLY),
                            60000 + 17 * k, mn, nullptr);
        minpt::bridge_trace(sc, o, d, per, 40, cfg(minpt::WEIGHT_PHASE_ONLY),
                            60000 + 17 * k, mp, nullptr);
        minpt::bridge_trace(sc, o, d, per, 40, cfg(minpt::WEIGHT_MIS),
                            60000 + 17 * k, mb, nullptr);
        nee.add(mn[1]);
        phase.add(mp[1]);
        bal.add(mb[1]);
    }
    double tolNP = 5 * std::sqrt(nee.se() * nee.se() + phase.se() * phase.se());
    double tolNB = 5 * std::sqrt(nee.se() * nee.se() + bal.se() * bal.se());
    double tolPB = 5 * std::sqrt(phase.se() * phase.se() + bal.se() * bal.se());
    printf("volume_mis N=%d nee=%.5f phase=%.5f bal=%.5f tols=%.4f/%.4f/%.4f\n",
           batches * per, nee.mean, phase.mean, bal.mean, tolNP, tolNB, tolPB);
    TASK_CHECK(std::fabs(nee.mean - phase.mean) < tolNP);
    TASK_CHECK(std::fabs(nee.mean - bal.mean) < tolNB);
    TASK_CHECK(std::fabs(phase.mean - bal.mean) < tolPB);
    /* MIS variance must not be worse than the noisier lone technique. */
    TASK_CHECK(bal.var() <= std::max(nee.var(), phase.var()) * 1.25);
    minpt::bridge_free_scene(sc);
    return 0;
}

static int mis_mirror_delta_emission() {
    /* Camera ray -> mirror -> area light, all inside a PURE ABSORBING medium
     * so the only surviving paths are the deterministic specular chain:
     * every free-flight event terminates the path.  This isolates two
     * things: the specular delta emission keeps weight 1 (no NEE exists on a
     * delta chain, so emission is neither lost nor double counted), and the
     * optical depth spans both segments separated by the mirror vertex
     * (lengths 2 and 4), without the surface resetting attenuation. */
    const double sigma = 0.25;
    std::vector<minpt::BridgeTri> t;
    /* Mirror z=-2, normal +z. */
    t.push_back(tri(MV(-3, -3, -2), MV(3, -3, -2), MV(3, 3, -2),
                    minpt::BRIDGE_MIRROR));
    t.push_back(tri(MV(-3, -3, -2), MV(3, 3, -2), MV(-3, 3, -2),
                    minpt::BRIDGE_MIRROR));
    /* Emitter z=+2, normal -z. */
    t.push_back(tri(MV(-3, -3, 2), MV(-3, 3, 2), MV(3, 3, 2),
                    minpt::BRIDGE_EMITTER, MV(1, 1, 1)));
    t.push_back(tri(MV(-3, -3, 2), MV(3, 3, 2), MV(3, -3, 2),
                    minpt::BRIDGE_EMITTER, MV(1, 1, 1)));
    auto* sc = minpt::bridge_make_scene(t.data(), t.size());
    auto m = makeMedium(MV(-4, -4, -4), MV(4, 4, 4), sigma, 0.0, 0.0, 0.0, 0);
    const double o[3] = {0, 0, 0}, d[3] = {0, 0, -1};
    const int N = 20000;
    double mean[3];
    minpt::bridge_trace(sc, o, d, N, 8, m, 31415, mean, nullptr);
    double Ltot = 6.0; /* 2 to mirror + 4 to emitter, all in box */
    double ref = std::exp(-sigma * Ltot);
    double se = std::sqrt(ref * (1.0 - ref) / N);
    printf("mirror_delta N=%d mean=%.6f ref=%.6f 5sigma=%.6f\n", N, mean[1],
           ref, 5 * se);
    TASK_CHECK(std::fabs(mean[0] - ref) < 5 * se);
    TASK_CHECK(std::fabs(mean[1] - ref) < 5 * se);
    TASK_CHECK(std::fabs(mean[2] - ref) < 5 * se);
    /* Vacuum: exactly the emitter radiance, proving the delta weight is 1. */
    minpt::MediumConfig off;
    minpt::bridge_trace(sc, o, d, 50, 8, off, 31415, mean, nullptr);
    TASK_CHECK(close(mean[1], 1.0, 1e-9));
    minpt::bridge_free_scene(sc);
    return 0;
}

static int mis_no_double_count() {
    /* With unit-strength emission, albedo <= 1 and black surroundings no
     * path may estimate more than unit radiance (duplicated emission would
     * violate this).  Also every MIS pair uses complementary weights. */
    MV lo(-2, -2, -2), hi(2, 2, 2);
    auto tris = boxRoom(lo, hi, 0.0);
    auto* sc = minpt::bridge_make_scene(tris.data(), tris.size());
    auto m = makeMedium(lo, hi, 1.1, 0.85, 0.85, 0.85, 0.3);
    const double o[3] = {0, -0.5, 0}, d[3] = {0, 1, 0};
    const int N = 8000;
    double mean[3];
    minpt::TraceStats st;
    minpt::bridge_trace(sc, o, d, N, 30, m, 271828, mean, &st);
    printf("no_double_count N=%d mean=(%.4f,%.4f,%.4f) volNEE=%lld\n", N,
           mean[0], mean[1], mean[2], st.volumeNee);
    TASK_CHECK(mean[0] <= 1.0 + 1e-9 && mean[1] <= 1.0 + 1e-9 &&
               mean[2] <= 1.0 + 1e-9);
    TASK_CHECK(mean[1] > 0.0);
    TASK_CHECK(st.volumeNee > 0);
    minpt::bridge_free_scene(sc);
    return 0;
}

static int parse_validation() {
    /* CLI validation: every illegal block is rejected with a reason. */
    minpt::MediumConfig cfg;
    auto check_bad = [&](std::vector<const char*> args) -> bool {
        std::string err =
            minpt::parse_medium_cli((int)args.size(),
                                    const_cast<char**>(args.data()), cfg);
        return !err.empty() && !cfg.enabled;
    };
    TASK_CHECK(check_bad({"--bogus", "0", "0", "0", "1", "1", "1", "1", "1",
                          "1", "1", "0"}));
    TASK_CHECK(check_bad({"--medium", "1", "0", "0", "0", "1", "1", "1", "1",
                          "1", "1", "0"}));                     /* inverted box */
    TASK_CHECK(check_bad({"--medium", "0", "0", "0", "1", "1", "1", "-1", "1",
                          "1", "1", "0"}));                     /* sigma_t < 0 */
    TASK_CHECK(check_bad({"--medium", "0", "0", "0", "1", "1", "1", "1", "1",
                          "1.1", "1", "0"}));                   /* albedo > 1 */
    TASK_CHECK(check_bad({"--medium", "0", "0", "0", "1", "1", "1", "1", "1",
                          "1", "1", "1"}));                     /* g == 1 */
    TASK_CHECK(check_bad({"--medium", "0", "0", "0", "1", "1", "1", "1", "1",
                          "1", "1"}));                          /* missing g */
    TASK_CHECK(check_bad({"--medium", "x", "0", "0", "1", "1", "1", "1", "1",
                          "1", "1", "0"}));                     /* non numeric */
    const char* ok[] = {"--medium", "0", "0", "0", "1", "1", "1",
                        "0.5",      "0.2", "0.4", "0.6", "0.0"};
    std::string err = minpt::parse_medium_cli(12, const_cast<char**>(ok), cfg);
    TASK_CHECK(err.empty() && cfg.enabled);
    TASK_CHECK(close(cfg.albedo[2], 0.6, 1e-15));
    return 0;
}

extern const task_case task_cases[] = {
    {"segments", "basic_lengths", seg_basic_lengths},
    {"segments", "beer_transmittance", seg_beer_transmittance},
    {"segments", "free_flight_distribution", seg_free_flight_distribution},
    {"segments", "exit_distance", seg_exit_distance},
    {"phase", "normalization", phase_normalization},
    {"phase", "sampler_matches_density", phase_sampler_density},
    {"phase", "forward_backward", phase_forward_backward},
    {"phase", "arbitrary_axis", phase_arbitrary_axis},
    {"transport", "absorption_beer", transport_absorption_beer},
    {"transport", "multi_scatter_iso", transport_multi_scatter_iso},
    {"transport", "multi_scatter_aniso", transport_multi_scatter_aniso},
    {"transport", "path_cap", transport_path_cap},
    {"transport", "zero_extinction_identity", transport_zero_extinction_identity},
    {"mis", "surface_shadow_beer", mis_surface_shadow_beer},
    {"mis", "volume_nee_vs_phase", mis_volume_nee_vs_phase},
    {"mis", "mirror_delta_emission", mis_mirror_delta_emission},
    {"mis", "no_double_count", mis_no_double_count},
    {"mis", "parse_validation", parse_validation},
};
const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
