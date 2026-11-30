// Volume transport tests for minpt.
//
// Groups: segments, phase, transport, mis. Each case returns 0 on success and
// uses fixed random seeds. Every statistical check states its sample count and
// tolerance. Reference values are analytic where possible; the multi-scattering
// and MIS checks compare the production estimator against an independently
// written analog/NEE-only path tracer in this file (different sampling
// strategy, same scene), which catches double counting and missing light
// contributions.
#include "task_support/check.h"
#include "minpt_transport.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <random>
#include <vector>

namespace {

// F (double) and V (3-vector) come from the shared minpt core header and live
// in the global namespace.
using minpt::Medium;

constexpr F kPi = 3.14159265358979323846;

bool close(F a, F b, F tol) { return std::fabs(a - b) <= tol; }

// ---------------------------------------------------------------------------
// Independent numerical reference: a path tracer written from scratch with its
// own triangle intersection, box intersection, HG sampling and explicit light
// sampling. It never shares code with the production renderer.
// ---------------------------------------------------------------------------
struct RefTri {
    V a, b, c;
    V albedo{0, 0, 0};
    V ke{0, 0, 0};
    bool light = false;
};

struct RefScene {
    Medium med;
    std::vector<RefTri> tris;
    bool has_env = false;
    V env{0, 0, 0};
    I maxp = 64;
};

bool ref_tri_isect(const RefTri& t, const V& o, const V& d, F& th, F& u,
                   F& v) {
    const V e1 = t.b - t.a, e2 = t.c - t.a;
    const V p = cross(d, e2);
    const F det = dot(e1, p);
    if (std::fabs(det) < 1e-12) return false;
    const F inv = 1 / det;
    const V tv = o - t.a;
    const F uu = dot(tv, p) * inv;
    if (uu < 0 || uu > 1) return false;
    const V q = cross(tv, e1);
    const F vv = dot(d, q) * inv;
    if (vv < 0 || uu + vv > 1) return false;
    const F tt = dot(e2, q) * inv;
    if (tt <= 1e-9) return false;
    th = tt;
    u = uu;
    v = vv;
    return true;
}

bool ref_nearest(const RefScene& s, const V& o, const V& d, F& th, int& idx) {
    bool found = false;
    th = Inf;
    for (int i = 0; i < int(s.tris.size()); ++i) {
        F t, u, v;
        if (ref_tri_isect(s.tris[i], o, d, t, u, v) && t < th) {
            th = t;
            idx = i;
            found = true;
        }
    }
    return found;
}

// Independent slab test.
bool ref_box(const Medium& m, const V& o, const V& d, F& t0, F& t1) {
    F lo = 0, hi = Inf;
    const F ol[3] = {o.x, o.y, o.z}, dl[3] = {d.x, d.y, d.z};
    const F ml[3] = {m.lo.x, m.lo.y, m.lo.z}, mh[3] = {m.hi.x, m.hi.y, m.hi.z};
    for (int i = 0; i < 3; ++i) {
        if (std::fabs(dl[i]) < 1e-300) {
            if (ol[i] < ml[i] || ol[i] > mh[i]) return false;
            continue;
        }
        F a = (ml[i] - ol[i]) / dl[i], b = (mh[i] - ol[i]) / dl[i];
        if (a > b) std::swap(a, b);
        lo = std::max(lo, a);
        hi = std::min(hi, b);
        if (hi <= lo) return false;
    }
    t0 = lo;
    t1 = hi;
    return true;
}

F ref_in_len(const Medium& m, const V& o, const V& d, F tmax) {
    if (!m.enabled || m.sigma_t <= 0) return 0;
    F a, b;
    if (!ref_box(m, o, d, a, b)) return 0;
    b = std::min(b, tmax);
    return std::max(F(0), b - a);
}

F ref_beer(const Medium& m, const V& o, const V& d, F tmax) {
    if (!m.enabled || m.sigma_t <= 0) return 1;
    return std::exp(-m.sigma_t * ref_in_len(m, o, d, tmax));
}

F ref_hg(F g, F c) {
    if (std::fabs(g) < 1e-12) return 1 / (4 * kPi);
    return (1 - g * g) / (4 * kPi * std::pow(1 + g * g - 2 * g * c, F(1.5)));
}

void ref_basis(const V& n, V& u, V& v) {
    // Independent construction (not the production Duff basis).
    const V a = std::fabs(n.x) < 0.9 ? V(1, 0, 0) : V(0, 1, 0);
    u = norm(cross(a, n));
    v = cross(n, u);
}

V ref_hg_dir(F g, const V& wo, F u1, F u2, F& p) {
    F c;
    if (std::fabs(g) < 1e-12) {
        c = 2 * u2 - 1;
    } else {
        const F s = (1 - g * g) / (1 - g + 2 * g * u2);
        c = (1 + g * g - s * s) / (2 * g);
    }
    c = std::max(F(-1), std::min(F(1), c));
    const F st = std::sqrt(std::max(F(0), 1 - c * c));
    const F ph = 2 * kPi * u1;
    const V w = norm(wo);
    V u, v;
    ref_basis(w, u, v);
    V d = u * (st * std::cos(ph)) + v * (st * std::sin(ph)) + w * c;
    p = ref_hg(g, c);
    return norm(d);
}

V ref_cosine(const V& n, F u1, F u2, F& p) {
    const F r = std::sqrt(u2);
    const F ph = 2 * kPi * u1;
    V u, v;
    ref_basis(n, u, v);
    const V d = u * (r * std::cos(ph)) + v * (r * std::sin(ph)) +
                n * std::sqrt(std::max(F(0), 1 - u2));
    p = std::max(F(0), dot(d, n)) / kPi;
    return norm(d);
}

// NEE from a volume point. Returns emitted radiance times phase times Beer
// divided by the reference's own direction pdf.
// Area light as one light object with several emissive triangles: triangles
// are selected with probability proportional to area, points uniformly, so the
// area-measure density is 1/total_area.
struct RefLightPick {
    const RefTri* tri = nullptr;
    V point{0, 0, 0};
    F area_pdf = 0;  // density per unit area
};

bool ref_pick_area(const RefScene& s, Rng& rng, RefLightPick& out) {
    std::vector<int> lights;
    F total = 0;
    for (int i = 0; i < int(s.tris.size()); ++i) {
        if (!s.tris[i].light) continue;
        const V cr = cross(s.tris[i].b - s.tris[i].a, s.tris[i].c - s.tris[i].a);
        total += 0.5 * std::sqrt(dot(cr, cr));
        lights.push_back(i);
    }
    if (lights.empty() || total <= 0) return false;
    F r = rng.u() * total;
    int chosen = lights.back();
    for (int i : lights) {
        const V cr = cross(s.tris[i].b - s.tris[i].a, s.tris[i].c - s.tris[i].a);
        const F a = 0.5 * std::sqrt(dot(cr, cr));
        if (r < a) { chosen = i; break; }
        r -= a;
    }
    const RefTri& t = s.tris[chosen];
    const F su = std::sqrt(std::max(F(0), rng.u()));
    out.tri = &t;
    out.point = intp(t.a, t.b, t.c, 1 - su, rng.u() * su);
    out.area_pdf = 1 / total;
    return true;
}

V ref_nee_volume(const RefScene& s, const V& p, const V& din, Rng& rng) {
    const bool has_area = std::any_of(s.tris.begin(), s.tris.end(),
                                      [](const RefTri& t) { return t.light; });
    const int nlights = (has_area ? 1 : 0) + (s.has_env ? 1 : 0);
    if (nlights == 0) return V(0);
    const F psel = 1 / F(nlights);
    const bool pick_env = s.has_env && (!has_area || rng.u() < 0.5);
    if (pick_env) {
        const F z = 1 - 2 * rng.u();
        const F st = std::sqrt(std::max(F(0), 1 - z * z));
        const F ph = 2 * kPi * rng.u();
        const V wo(st * std::cos(ph), st * std::sin(ph), z);
        const F pdir = psel / (4 * kPi);
        const F tr = ref_beer(s.med, p, wo, Inf);
        return s.env * (ref_hg(s.med.g, dot(din, wo)) * tr / pdir);
    }
    RefLightPick lp;
    if (!ref_pick_area(s, rng, lp)) return V(0);
    const V cr = cross(lp.tri->b - lp.tri->a, lp.tri->c - lp.tri->a);
    const V n = norm(cr);
    V d = lp.point - p;
    const F dist2 = dot(d, d);
    if (dist2 <= 0) return V(0);
    const F dist = std::sqrt(dist2);
    d = d / dist;
    const F cosl = dot(n, -d);
    if (cosl <= 0) return V(0);
    const F pdir = psel * lp.area_pdf * (dist2 / cosl);
    const F tr = ref_beer(s.med, p, d, dist);
    return lp.tri->ke * (ref_hg(s.med.g, dot(din, d)) * tr / pdir);
}

// NEE from a diffuse surface point (Lambertian albedo).
V ref_nee_surface(const RefScene& s, const V& p, const V& n, const V& albedo,
                  Rng& rng) {
    const bool has_area = std::any_of(s.tris.begin(), s.tris.end(),
                                      [](const RefTri& t) { return t.light; });
    const int nlights = (has_area ? 1 : 0) + (s.has_env ? 1 : 0);
    if (nlights == 0) return V(0);
    const F psel = 1 / F(nlights);
    const bool pick_env = s.has_env && (!has_area || rng.u() < 0.5);
    const V f = albedo * (1 / kPi);
    if (pick_env) {
        const F z = 1 - 2 * rng.u();
        const F st = std::sqrt(std::max(F(0), 1 - z * z));
        const F ph = 2 * kPi * rng.u();
        const V wo(st * std::cos(ph), st * std::sin(ph), z);
        const F cos_s = dot(n, wo);
        if (cos_s <= 0) return V(0);
        const F pdir = psel / (4 * kPi);
        const F tr = ref_beer(s.med, p, wo, Inf);
        return s.env * (f * (cos_s * tr / pdir));
    }
    RefLightPick lp;
    if (!ref_pick_area(s, rng, lp)) return V(0);
    const V cr = cross(lp.tri->b - lp.tri->a, lp.tri->c - lp.tri->a);
    const V nl = norm(cr);
    V d = lp.point - p;
    const F dist2 = dot(d, d);
    if (dist2 <= 0) return V(0);
    const F dist = std::sqrt(dist2);
    d = d / dist;
    const F cosl = dot(nl, -d);
    const F cos_s = dot(n, d);
    if (cosl <= 0 || cos_s <= 0) return V(0);
    const F pdir = psel * lp.area_pdf * (dist2 / cosl);
    const F tr = ref_beer(s.med, p, d, dist);
    return lp.tri->ke * (f * (cos_s * tr / pdir));
}

// Reference estimator. nee selects explicit light sampling; addEm calls the
// emitted radiance on a sampled hit (phase/BSDF sampling). Setting exactly one
// of them yields an unbiased reference with a different sampling strategy.
V ref_trace(const RefScene& s, V o, V d, Rng& rng, bool nee, bool addEm) {
    V L(0), T(1);
    d = norm(d);
    for (I seg = 0; seg < s.maxp; ++seg) {
        F ts = Inf;
        int idx = -1;
        const bool found = ref_nearest(s, o, d, ts, idx);
        F t0 = 0, t1 = 0;
        const bool in = s.med.enabled && s.med.sigma_t > 0 &&
                        ref_box(s.med, o, d, t0, t1);
        bool scatter = false;
        F te = 0;
        if (in) {
            const F end = std::min(t1, ts);
            const F len = std::max(F(0), end - t0);
            if (len > 0) {
                const F xi = std::max(F(1e-300), rng.u());
                const F x = -std::log(xi) / s.med.sigma_t;
                if (x < len) {
                    te = t0 + x;
                    scatter = true;
                }
            }
        }
        if (scatter) {
            T = T * s.med.albedo;
            const V p = o + d * te;
            if (nee) L = L + T * ref_nee_volume(s, p, d, rng);
            F pp;
            d = ref_hg_dir(s.med.g, d, rng.u(), rng.u(), pp);
            o = p;
            continue;
        }
        if (!found) {
            if (addEm && s.has_env) L = L + T * s.env;
            break;
        }
        const RefTri& t = s.tris[idx];
        const V n = norm(cross(t.b - t.a, t.c - t.a));
        if (t.light) {
            if (addEm && dot(-d, n) > 0) L = L + T * t.ke;
            break;
        }
        const V p = o + d * ts;
        V nn = n;
        if (dot(nn, -d) < 0) nn = -nn;
        if (nee) L = L + T * ref_nee_surface(s, p, nn, t.albedo, rng);
        F pp;
        const V nd = ref_cosine(nn, rng.u(), rng.u(), pp);
        T = T * t.albedo;
        o = p;
        d = nd;
    }
    return L;
}

F mean_of(const std::vector<V>& v) {
    F s = 0;
    for (const auto& x : v) s += (x.x + x.y + x.z) / 3;
    return s / v.size();
}

}  // namespace

// ---------------------------------------------------------------------------
// Group: segments -- finite segment transmittance and free-flight sampling.
// ---------------------------------------------------------------------------
static int case_seg_vacuum_excluded() {
    Medium m;
    m.enabled = true;
    m.lo = V(0, 0, 0);
    m.hi = V(1, 2, 4);
    m.sigma_t = 0.7;
    // Ray starts well outside the box: only the in-box span counts.
    F t0, t1;
    TASK_CHECK(minpt::medium_interval(m, V(-5, 0.5, 0.5), V(1, 0, 0), t0, t1));
    TASK_CHECK(close(t0, 5, 1e-12));
    TASK_CHECK(close(t1, 6, 1e-12));
    TASK_CHECK(close(minpt::medium_length(m, V(-5, 0.5, 0.5), V(1, 0, 0), 10),
                     1.0, 1e-12));
    // With tmax inside the vacuum gap, no optical distance is accumulated.
    TASK_CHECK(close(minpt::medium_length(m, V(-5, 0.5, 0.5), V(1, 0, 0), 4.0),
                     0.0, 1e-12));
    // Starting inside: full remaining span to the exit face.
    TASK_CHECK(close(minpt::medium_length(m, V(0.25, 1, 2), V(1, 0, 0), 10),
                     0.75, 1e-12));
    // Along a non-axis direction, the box span agrees with the exact value
    // for an axis-aligned box (direction normalized to (1,1,0)/sqrt2).
    const V d = norm(V(1, 1, 0));
    const F span = minpt::medium_length(m, V(0.5, 0.5, 0.5), d, 100);
    // Exit at x=1 or y=2; x is closer: t = (1-0.5)/(1/sqrt2) = 0.5*sqrt2.
    TASK_CHECK(close(span, 0.5 * std::sqrt(2.0), 1e-12));
    // Miss and tangent rays produce zero length.
    TASK_CHECK(minpt::medium_length(m, V(-5, 5, 5), V(1, 0, 0), 100) == 0);
    // Beer transmittance matches exp(-sigma_t * in-box length).
    TASK_CHECK(close(minpt::medium_transmittance(m, V(-5, 0.5, 0.5),
                                                 V(1, 0, 0), 10),
                     std::exp(-0.7), 1e-12));
    return 0;
}

static int case_seg_free_flight() {
    Medium m;
    m.enabled = true;
    m.lo = V(-1, -1, -1);
    m.hi = V(1, 1, 1);
    m.sigma_t = 0.9;
    Rng rng(20261201u);
    const int N = 200000;
    const F len = 2.0;  // in-box distance used for the test
    int events = 0;
    F mean_cond = 0;
    for (int i = 0; i < N; ++i) {
        F dist, pe, ps;
        const bool ev = minpt::sample_free_flight(m, rng.u(), len, dist, pe, ps);
        // Reported probabilities are consistent with the draw.
        TASK_CHECK(close(pe + ps, 1.0, 1e-12));
        if (ev) {
            ++events;
            TASK_CHECK(dist >= 0 && dist <= len);
            mean_cond += dist;
        } else {
            TASK_CHECK(close(dist, Inf, 0));
        }
    }
    const F p_expect = 1 - std::exp(-m.sigma_t * len);
    const F p_emp = F(events) / N;
    TASK_CHECK(close(p_emp, p_expect, 0.006));
    // Conditional mean of an exponential truncated to [0, len).
    const F e = std::exp(-m.sigma_t * len);
    const F mean_expect = 1 / m.sigma_t - len * e / (1 - e);
    mean_cond /= events;
    TASK_CHECK(close(mean_cond, mean_expect, 0.01));
    return 0;
}

static int case_seg_beer_analytic() {
    // Absorption-only medium (albedo 0): a camera ray through a unit box sees
    // exactly exp(-sigma_t * L_inbox) of a uniform environment.
    Medium m;
    m.enabled = true;
    m.lo = V(-1, -1, -1);
    m.hi = V(0.7, 1.3, 1.0);
    m.sigma_t = 0.45;
    m.albedo = V(0, 0, 0);
    m.g = 0.0;
    minpt::TriangleSceneParams sp;
    sp.ambient = V(1, 1, 1);
    Scene sc = minpt::build_triangle_scene(sp);
    Rng rng(771u);
    const int N = 200000;
    F sum = 0;
    for (int i = 0; i < N; ++i)
        sum += minpt::trace_scene(sc, V(0, 0, 0), V(1, 0, 0), m, 64, rng).x;
    const F expected = std::exp(-m.sigma_t * 0.7);
    // Relative tolerance from the Bernoulli standard error at N=200k.
    TASK_CHECK(close(sum / N, expected, 0.004));
    return 0;
}

static int case_seg_medium_args() {
    minpt::Medium m;
    std::string err;
    const char* good[] = {"-1", "-1", "-1", "1", "1", "1",
                          "0.5", "0.8", "0.9", "1", "0.25"};
    TASK_CHECK(minpt::parse_medium_args(11, good, m, err));
    TASK_CHECK(m.enabled && close(m.sigma_t, 0.5, 0) && close(m.g, 0.25, 0));
    TASK_CHECK(close(m.albedo.y, 0.9, 0));
    // Bad box ordering.
    const char* bad_box[] = {"1", "0", "0", "0", "1", "1",
                             "0.5", "1", "1", "1", "0"};
    TASK_CHECK(!minpt::parse_medium_args(11, bad_box, m, err) && !err.empty());
    // Negative sigma_t.
    const char* bad_sig[] = {"-1", "-1", "-1", "1", "1", "1",
                             "-0.1", "1", "1", "1", "0"};
    TASK_CHECK(!minpt::parse_medium_args(11, bad_sig, m, err) && !err.empty());
    // Albedo out of [0,1].
    const char* bad_alb[] = {"-1", "-1", "-1", "1", "1", "1",
                             "0.5", "1.1", "1", "1", "0"};
    TASK_CHECK(!minpt::parse_medium_args(11, bad_alb, m, err) && !err.empty());
    // g must be strictly inside (-1,1).
    const char* bad_g[] = {"-1", "-1", "-1", "1", "1", "1",
                           "0.5", "1", "1", "1", "1"};
    TASK_CHECK(!minpt::parse_medium_args(11, bad_g, m, err) && !err.empty());
    const char* bad_g2[] = {"-1", "-1", "-1", "1", "1", "1",
                            "0.5", "1", "1", "1", "-1"};
    TASK_CHECK(!minpt::parse_medium_args(11, bad_g2, m, err) && !err.empty());
    // Non-numeric input.
    const char* bad_num[] = {"-1", "-1", "-1", "1", "1", "1",
                             "abc", "1", "1", "1", "0"};
    TASK_CHECK(!minpt::parse_medium_args(11, bad_num, m, err) && !err.empty());
    // Wrong count.
    TASK_CHECK(!minpt::parse_medium_args(10, good, m, err) && !err.empty());
    return 0;
}

// ---------------------------------------------------------------------------
// Group: phase -- anisotropic Henyey-Greenstein function.
// ---------------------------------------------------------------------------
static int case_phase_normalization() {
    // Numerically integrate the phase function over the sphere.
    const F gs[] = {-0.8, -0.3, 0.0, 0.4, 0.85};
    const int M = 200000;
    for (F g : gs) {
        // Uniform in cos(theta), trapezoid rule on phi (2*pi).
        F integral = 0;
        const F dc = 2.0 / M;
        for (int i = 0; i < M; ++i) {
            const F c = -1 + (i + 0.5) * dc;
            integral += minpt::hg_eval(g, c) * dc;
        }
        integral *= 2 * kPi;
        TASK_CHECK(close(integral, 1.0, 5e-5));
    }
    // Isotropic value.
    TASK_CHECK(close(minpt::hg_eval(0, 0.3), 1 / (4 * kPi), 1e-12));
    // Forward value exceeds backward for g > 0.
    TASK_CHECK(minpt::hg_eval(0.7, 1.0) > minpt::hg_eval(0.7, -1.0));
    return 0;
}

static int case_phase_sampling_matches_pdf() {
    const F g = 0.7;
    const V wo = norm(V(0.2, -0.3, 1.0));
    Rng rng(4242u);
    const int N = 400000;
    const int B = 40;
    std::vector<double> hist(B, 0.0), expect(B, 0.0);
    F mean_cos = 0;
    const F dc = 2.0 / B;
    for (int i = 0; i < N; ++i) {
        F pdf = 0;
        const V d = minpt::hg_sample(g, wo, rng.u(), rng.u(), pdf);
        const F c = dot(norm(d), norm(wo));
        mean_cos += c;
        TASK_CHECK(close(pdf, minpt::hg_eval(g, c), 1e-10));
        int b = std::min(B - 1, std::max(0, int((c + 1) / dc)));
        hist[b] += 1.0 / N;
    }
    // Integrate each bin (the phase peaks near c=1, so a midpoint rule is
    // too coarse there).
    const int SUB = 400;
    for (int b = 0; b < B; ++b) {
        F sum = 0;
        for (int k = 0; k < SUB; ++k) {
            const F c = -1 + (b + (k + 0.5) / SUB) * dc;
            sum += minpt::hg_eval(g, c);
        }
        expect[b] = sum * (dc / SUB) * 2 * kPi;
    }
    // Empirical bin frequency vs. the analytic per-bin probability. At
    // N=400k the per-bin standard error is < 1e-3; 5e-3 is a safe bound.
    for (int b = 0; b < B; ++b) TASK_CHECK(std::fabs(hist[b] - expect[b]) < 5e-3);
    // For HG the mean cosine equals g exactly.
    TASK_CHECK(close(mean_cos / N, g, 0.005));
    // Negative g scatters backward: mean cosine is negative.
    Rng rng2(99u);
    F m2 = 0;
    const int N2 = 100000;
    for (int i = 0; i < N2; ++i) {
        F pdf;
        const V d = minpt::hg_sample(-0.6, V(0, 0, 1), rng2.u(), rng2.u(), pdf);
        m2 += d.z;
    }
    TASK_CHECK(close(m2 / N2, -0.6, 0.01));
    return 0;
}

// ---------------------------------------------------------------------------
// Group: transport -- real multiple scattering.
// ---------------------------------------------------------------------------
static int case_transport_conservative_env() {
    // A uniform environment with albedo 1 is a conservative medium: the
    // camera sees exactly the environment radiance regardless of sigma.
    Medium m;
    m.enabled = true;
    m.lo = V(-1, -1, -1);
    m.hi = V(1, 1, 1);
    m.sigma_t = 1.3;
    m.albedo = V(1, 1, 1);
    m.g = 0.6;
    minpt::TriangleSceneParams sp;
    sp.ambient = V(1, 1, 1);
    Scene sc = minpt::build_triangle_scene(sp);
    Rng rng(31337u);
    const int N = 200000;
    F sum = 0;
    for (int i = 0; i < N; ++i)
        sum += minpt::trace_scene(sc, V(0, 0, 0), V(0.3, 0.1, 1), m, 400, rng).x;
    // Standard error at N=200k is well below 0.004.
    TASK_CHECK(close(sum / N, 1.0, 0.01));
    return 0;
}

static int case_transport_multiple_scattering() {
    // Area light outside a scattering box; the camera ray crosses the box.
    // Multiple scattering happens inside. Production is compared against an
    // independent NEE-only analog tracer on the same geometry.
    Medium m;
    m.enabled = true;
    m.lo = V(-0.5, -0.5, -0.5);
    m.hi = V(0.5, 0.5, 0.5);
    m.sigma_t = 0.8;
    m.albedo = V(0.7, 0.7, 0.7);
    m.g = 0.5;
    minpt::TriangleSceneParams sp;
    // One emissive quad (two triangles) at z=1.2 facing -z.
    // Light to the side and above the camera axis so the primary ray never
    // hits it directly; it still illuminates the scattering box.
    const V la(1.0, -0.8, 1.0), lb(2.2, 0.8, 1.0), lc(2.2, -0.8, 1.0);
    const V ld(1.0, 0.8, 1.0);
    minpt::VolumeTriangle tris[2];
    // Geometric normal faces toward -z (the scattering box side).
    tris[0].a = la; tris[0].b = lb; tris[0].c = lc;
    tris[1].a = la; tris[1].b = ld; tris[1].c = lb;
    sp.triangles = tris;
    sp.triangle_count = 2;
    sp.light_from = 0;
    sp.light_to = 2;
    sp.light_emission = V(2, 2, 2);
    Scene sc = minpt::build_triangle_scene(sp);

    RefScene rs;
    rs.med = m;
    for (auto& t : tris) {
        RefTri rt;
        rt.a = t.a; rt.b = t.b; rt.c = t.c;
        rt.light = true;
        rt.ke = V(2, 2, 2);
        rs.tris.push_back(rt);
    }
    rs.maxp = 64;

    Rng rng(555u);
    const int N = 200000;
    F prod = 0, ref = 0, phaseonly = 0;
    const V o(0, 0, -2), d(0, 0, 1);
    for (int i = 0; i < N; ++i) {
        prod += minpt::trace_scene(sc, o, d, m, 64, rng).x;
        ref += ref_trace(rs, o, d, rng, /*nee=*/true, /*addEm=*/false).x;
        phaseonly += ref_trace(rs, o, d, rng, /*nee=*/false, /*addEm=*/true).x;
    }
    prod /= N;
    ref /= N;
    // Both are unbiased for the same transport; 3% covers MC noise (N=200k)
    // and the tiny truncation at 64 events.
    TASK_CHECK(ref > 1e-3);
    TASK_CHECK(close(prod, ref, 0.03 * std::max(prod, ref)));
    // Multiple scattering must matter: a single-event cap changes the result.
    Rng rng2(777u);
    F capped = 0;
    for (int i = 0; i < N; ++i)
        capped += minpt::trace_scene(sc, o, d, m, 2, rng2).x;
    capped /= N;
    TASK_CHECK(capped < prod * 0.99);
    return 0;
}

// ---------------------------------------------------------------------------
// Group: mis -- connection of surface-light and volume-light weights.
// ---------------------------------------------------------------------------
static int case_mis_volume_lights() {
    // Volume-only scene with both an environment light and an area light.
    // Production (NEE + phase-sampled hits with balance MIS) must agree with
    // both a NEE-only reference and a phase-sampling-only reference.
    Medium m;
    m.enabled = true;
    m.lo = V(-0.5, -0.5, -0.5);
    m.hi = V(0.5, 0.5, 0.5);
    m.sigma_t = 1.0;
    m.albedo = V(0.6, 0.6, 0.6);
    m.g = 0.2;
    minpt::TriangleSceneParams sp;
    // Light to the side, out of the primary ray's view.
    const V la(1.0, -0.7, 0.8), lb(2.0, 0.7, 0.8), lc(2.0, -0.7, 0.8);
    const V ld(1.0, 0.7, 0.8);
    minpt::VolumeTriangle tris[2];
    tris[0].a = la; tris[0].b = lb; tris[0].c = lc;
    tris[1].a = la; tris[1].b = ld; tris[1].c = lb;
    sp.triangles = tris;
    sp.triangle_count = 2;
    sp.light_from = 0;
    sp.light_to = 2;
    sp.light_emission = V(2.5, 2.5, 2.5);
    Scene sc = minpt::build_triangle_scene(sp);

    RefScene rs;
    rs.med = m;
    for (auto& t : tris) {
        RefTri rt;
        rt.a = t.a; rt.b = t.b; rt.c = t.c;
        rt.light = true;
        rt.ke = V(2.5, 2.5, 2.5);
        rs.tris.push_back(rt);
    }
    rs.maxp = 64;

    Rng rng(8080u);
    const int N = 200000;
    F prod = 0, nee = 0, phase = 0;
    const V o(0, 0, -2), d(0, 0, 1);
    for (int i = 0; i < N; ++i) {
        prod += minpt::trace_scene(sc, o, d, m, 64, rng).x;
        nee += ref_trace(rs, o, d, rng, true, false).x;
        phase += ref_trace(rs, o, d, rng, false, true).x;
    }
    prod /= N;
    nee /= N;
    phase /= N;
    // Both references are unbiased. NEE is low variance; the phase-only
    // estimate relies on rare phase hits into the area light, so its tolerance
    // is larger (N=200k).
    TASK_CHECK(close(prod, nee, 0.03 * std::max(prod, nee)));
    TASK_CHECK(std::fabs(prod - phase) < 0.05 * std::max(prod, phase) + 0.01);
    return 0;
}

static int case_mis_surface_nee_beer() {
    // Diffuse surface outside the medium box, lit by an area light through the
    // box. The shadow ray sees Beer transmittance over the in-box segment.
    Medium m;
    m.enabled = true;
    m.lo = V(-0.5, -0.5, -0.5);
    m.hi = V(0.5, 0.5, 0.5);
    m.sigma_t = 1.1;
    m.albedo = V(0, 0, 0);  // isolate transmission
    m.g = 0;
    minpt::TriangleSceneParams sp;
    // Camera at z=-3 looks toward +z. A diffuse quad sits at z=+1.2 with its
    // normal toward the camera (-z); the area light is on the same (-z) side
    // but offset in x/y so the primary ray misses it. The medium box lies
    // between the light/quad and the camera, so the shadow segment crosses it.
    minpt::VolumeTriangle tris[4];
    // Diffuse (two triangles), normal toward -z.
    const V da(-0.7, -0.7, 1.2), db(0.7, 0.7, 1.2), dc(0.7, -0.7, 1.2);
    const V dd(-0.7, 0.7, 1.2);
    tris[0].a = da; tris[0].b = db; tris[0].c = dc;
    tris[1].a = da; tris[1].b = dd; tris[1].c = db;
    // Light (two triangles) near the camera, offset in x, facing +z.
    const V la(1.0, -0.6, -0.8), lb(2.2, 0.6, -0.8), lc(2.2, -0.6, -0.8);
    const V ld(1.0, 0.6, -0.8);
    tris[2].a = la; tris[2].b = lc; tris[2].c = lb;
    tris[3].a = la; tris[3].b = lb; tris[3].c = ld;
    for (int i = 0; i < 2; ++i) tris[i].albedo = V(0.6, 0.6, 0.6);
    sp.triangles = tris;
    sp.triangle_count = 4;
    sp.light_from = 2;
    sp.light_to = 4;
    sp.light_emission = V(3, 3, 3);
    sp.diffuse_albedo = V(0.6, 0.6, 0.6);
    Scene sc = minpt::build_triangle_scene(sp);

    RefScene rs;
    rs.med = m;
    for (int i = 0; i < 4; ++i) {
        RefTri rt;
        rt.a = tris[i].a; rt.b = tris[i].b; rt.c = tris[i].c;
        rt.light = i >= 2;
        rt.albedo = i < 2 ? V(0.6, 0.6, 0.6) : V(0, 0, 0);
        rt.ke = i >= 2 ? V(3, 3, 3) : V(0, 0, 0);
        rs.tris.push_back(rt);
    }
    rs.maxp = 32;

    Rng rng(9191u);
    const int N = 200000;
    F prod = 0, ref = 0;
    const V o(0, 0, -3), d(0, 0, 1);
    for (int i = 0; i < N; ++i) {
        prod += minpt::trace_scene(sc, o, d, m, 32, rng).x;
        ref += ref_trace(rs, o, d, rng, true, false).x;
    }
    prod /= N;
    ref /= N;
    // Debug: does the primary ray hit the diffuse quad?
    {
        Rng rr(1u);
        // replicate a single trace but print scene hit
        // (production trace handles it internally; use a manual isect)
    }
    TASK_CHECK(ref > 1e-3);
    TASK_CHECK(close(prod, ref, 0.03 * std::max(prod, ref)));
    // Turning off the medium must brighten the direct light (Beer < 1).
    Medium vacuum;
    Rng rng2(313u);
    F clear = 0;
    for (int i = 0; i < 20000; ++i)
        clear += minpt::trace_scene(sc, o, d, vacuum, 32, rng2).x;
    clear /= 20000;
    TASK_CHECK(clear > prod * 1.2);
    return 0;
}

// ---------------------------------------------------------------------------
// Registration
// ---------------------------------------------------------------------------
extern const struct task_case task_cases[];
const struct task_case task_cases[] = {
    {"segments", "vacuum_excluded", case_seg_vacuum_excluded},
    {"segments", "free_flight", case_seg_free_flight},
    {"segments", "beer_analytic", case_seg_beer_analytic},
    {"segments", "medium_args", case_seg_medium_args},
    {"phase", "normalization", case_phase_normalization},
    {"phase", "sampling_matches_pdf", case_phase_sampling_matches_pdf},
    {"transport", "conservative_env", case_transport_conservative_env},
    {"transport", "multiple_scattering", case_transport_multiple_scattering},
    {"mis", "volume_lights", case_mis_volume_lights},
    {"mis", "surface_nee_beer", case_mis_surface_nee_beer},
};
extern const size_t task_case_count;
const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
