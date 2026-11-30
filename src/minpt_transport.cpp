// Implementation of minpt's production path tracing core with an optional
// bounded homogeneous participating medium.
//
// With no medium (or sigma_t == 0) the CLI renders through the original minpt
// transport loop, kept below verbatim, so default behaviour, the random stream
// and the output are unchanged. The volume pipeline extends that loop:
//
//  * On every real segment the nearest surface is compared with an
//    exponentially sampled free-flight event inside the medium box. Vacuum
//    length outside the box never contributes optical distance.
//  * A volume event replaces the surface BSDF with the Henyey-Greenstein phase
//    function and shares the maximum path length budget with surface events.
//  * Direct lighting from surface and volume vertices applies Beer
//    transmittance over the in-box part of the shadow segment.
//  * A phase-sampled ray that reaches an emitter is combined with explicit
//    light sampling through the balance heuristic, using solid-angle densities;
//    the legacy surface-light pdf (projected measure) is never reused for the
//    volume estimate.
//
// Standalone compilation support: the runner also builds this file as its own
// translation unit, so include the public header (which supplies the core
// types) unless it is already being included from there.
#ifndef MINPT_TRANSPORT_H
#include "minpt_transport.h"
#endif
#ifndef MINPT_TRANSPORT_IMPL
#define MINPT_TRANSPORT_IMPL

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <random>
#include <string>
#include <vector>

namespace minpt {

// ---------------------------------------------------------------------------
// Medium geometry, attenuation and phase function
// ---------------------------------------------------------------------------
inline bool medium_interval(const Medium& m, const V& o, const V& d, F& t0,
                            F& t1) {
    t0 = 0;
    t1 = Inf;
    const F lo[3] = {m.lo.x, m.lo.y, m.lo.z};
    const F hi[3] = {m.hi.x, m.hi.y, m.hi.z};
    const F oo[3] = {o.x, o.y, o.z};
    const F dd[3] = {d.x, d.y, d.z};
    for (I i = 0; i < 3; ++i) {
        if (std::fabs(dd[i]) < 1e-300) {
            if (oo[i] < lo[i] || oo[i] > hi[i]) return false;
            continue;
        }
        const F inv = 1 / dd[i];
        F a = (lo[i] - oo[i]) * inv;
        F b = (hi[i] - oo[i]) * inv;
        if (a > b) { const F t = a; a = b; b = t; }
        if (a > t0) t0 = a;
        if (b < t1) t1 = b;
        if (t1 <= t0) return false;
    }
    return t1 > t0;
}

inline F medium_length(const Medium& m, const V& o, const V& d, F tmax) {
    if (!m.enabled || m.sigma_t <= 0) return 0;
    F t0, t1;
    if (!medium_interval(m, o, d, t0, t1)) return 0;
    if (t1 > tmax) t1 = tmax;
    const F L = t1 - t0;
    return L > 0 ? L : 0;
}

inline F medium_transmittance(const Medium& m, const V& o, const V& d,
                              F tmax) {
    if (!m.enabled || m.sigma_t <= 0) return 1;
    return std::exp(-m.sigma_t * medium_length(m, o, d, tmax));
}

inline F hg_eval(F g, F c) {
    if (std::fabs(g) < 1e-12) return F(1) / (4 * Pi);
    const F den = 1 + g * g - 2 * g * c;
    if (den <= 0) return 0;
    return (1 - g * g) / (4 * Pi * den * std::sqrt(den));
}

inline V hg_sample(F g, const V& wo, F u1, F u2, F& pdf) {
    F cost;
    if (std::fabs(g) < 1e-12) {
        cost = 2 * u2 - 1;
    } else {
        const F s = (1 - g * g) / (1 - g + 2 * g * u2);
        cost = (1 + g * g - s * s) / (2 * g);
    }
    cost = std::max(F(-1), std::min(F(1), cost));
    const F sint = std::sqrt(std::max(F(0), 1 - cost * cost));
    const F phi = 2 * Pi * u1;
    const V w = norm(wo);
    V u, v;
    tie(u, v) = odr(w);
    V d = u * (sint * std::cos(phi)) + v * (sint * std::sin(phi)) + w * cost;
    d = norm(d);
    pdf = hg_eval(g, cost);
    return d;
}

// Balance-heuristic MIS weight for a density `p` competing against `q`.
inline F balance_weight(F p, F q) {
    const F s = p + q;
    return s > 0 ? p / s : 0;
}

// ---------------------------------------------------------------------------
// Light direction pdfs in pure solid-angle measure (volume MIS)
// ---------------------------------------------------------------------------

// Environment-map direction pdf per steradian for a direction pointing from
// the scene into the environment (no projected-measure factor).
inline F env_dir_pdf(Scene& sc, const Obj& envObj, const V& dir) {
    if (envObj.EL.map.w <= 0 || envObj.EL.map.h <= 0 ||
        envObj.EL.dist.ds.empty() || envObj.EL.dist.m.c.size() < 2)
        return 0;
    const V d = norm(dir);
    F at = std::atan2(d.x, d.z);
    if (at < 0) at += 2 * Pi;
    const F t = (at - envObj.EL.rot) * .5 / Pi;
    const F u = t - std::floor(t);
    const F v = std::acos(std::max(F(-1), std::min(F(1), d.y))) / Pi;
    const F st = std::sqrt(std::max(F(0), 1 - d.y * d.y));
    if (st == 0) return 0;
    return envObj.EL.dist.p(u, v) / (2 * Pi * Pi * st) * sc.pdfL();
}

// Solid-angle pdf (including the uniform light-selection probability) of
// sampling `hitObj` from `from` in travel direction `dir`, where `dist` is the
// distance to the sampled point and `hit_normal` the emitter's geometric
// normal. No projected-measure factor from the shading point is used.
inline F emitter_dir_pdf(Scene& sc, const Obj& hitObj, const V& dir, F dist,
                         const V& hit_normal) {
    if (hitObj.t & T::EnvL) return env_dir_pdf(sc, hitObj, dir);
    if (hitObj.t & T::AreaL) {
        if (hitObj.fs.empty() || !(dist > 0) || dist >= Inf) return 0;
        const F cosl = dot(hit_normal, -dir);
        if (cosl <= 0) return 0;
        return hitObj.L.invA * (dist * dist) / cosl * sc.pdfL();
    }
    return 0;
}

// ---------------------------------------------------------------------------
// Free-flight sampling (also used by the tests)
// ---------------------------------------------------------------------------
// The exponential free-flight distance is measured in the medium only. With
// in-box length `len` the probability of an event within the box is
// 1 - exp(-sigma_t*len); a survivor has probability exp(-sigma_t*len).
inline bool sample_free_flight(const Medium& m, F u, F len, F& dist,
                               F& p_event, F& p_survive) {
    dist = Inf;
    p_event = 0;
    p_survive = 1;
    if (!m.enabled || m.sigma_t <= 0 || len <= 0) return false;
    p_survive = std::exp(-m.sigma_t * len);
    p_event = 1 - p_survive;
    if (u < p_event) {
        // Conditional exponential draw, uniform u in [0, p_event).
        dist = -std::log(1 - u) / m.sigma_t;
        if (dist >= len) dist = len * (1 - 1e-12);
        return true;
    }
    return false;
}

namespace {

struct Ctx {
    Scene* sc;
    Medium med;
    I maxpl;
};

// Returns a copy of the surface whose normal (and basis) face the incoming
// direction, so diffuse/glossy materials shade both sides.
inline Surf face_forward(const Surf& sp, const V& incoming) {
    if (dot(sp.n, incoming) >= 0) return sp;
    Surf f;
    f.p = sp.p;
    f.n = -sp.n;
    f.t = sp.t;
    tie(f.u, f.v) = odr(f.n);
    return f;
}

// Safe nearest-hit test: the upstream BVH cannot be queried when it has no
// node (an emissive-only or empty scene), so treat that as a miss.
inline op<H> nearest_hit(Scene& sc, const R& r) {
    if (sc.ns.empty()) return {};
    return sc.isect(r, Eps, Inf);
}

// Safe occlusion test for a shadow segment of length `tmax`.
inline bool occluded(Scene& sc, const V& o, const V& d, F tmax) {
    if (sc.ns.empty()) return false;
    if (!(tmax > 0)) return false;
    return bool(sc.isect({o, d}, Eps, tmax * (1 - Eps)));
}

struct LightSampleVol {
    V wo{0, 0, 0};
    F dist = Inf;
    V emit{0, 0, 0};
    F pdir = 0;  // solid-angle density, including light selection
    bool ok = false;
};

// Sample a light as seen from `vp`, following the scene's uniform light
// selection, and report the solid-angle pdf. Mirrors Scene::sampL but exposes
// the direction density rather than the projected surface measure.
inline LightSampleVol sample_light_vol(Scene& sc, Rng& rng, const V& vp) {
    LightSampleVol out;
    if (sc.Ls.empty()) return out;
    auto [oL, pLs] = sc.sampL(rng);
    if (oL.t & T::AreaL) {
        if (oL.fs.empty()) return out;
        const I i = oL.L.dist.samp(rng);
        const F s = std::sqrt(std::max(F(0), rng.u()));
        const V a = sc.G.ps[oL.fs[3 * i].p];
        const V b = sc.G.ps[oL.fs[3 * i + 1].p];
        const V c = sc.G.ps[oL.fs[3 * i + 2].p];
        const V p = intp(a, b, c, 1 - s, rng.u() * s);
        const V n = norm(cross(b - a, c - a));
        const V d = p - vp;
        const F d2 = dot(d, d);
        if (d2 <= 0) return out;
        out.dist = std::sqrt(d2);
        out.wo = d / out.dist;
        const F cosl = dot(n, -out.wo);
        if (cosl <= 0) return out;
        out.pdir = oL.L.invA * d2 / cosl * pLs;
        out.emit = oL.M->Ke;
        out.ok = true;
    } else if (oL.t & T::EnvL) {
        auto [u, v] = oL.EL.dist.samp(rng);
        const F theta = Pi * v, st = std::sin(theta);
        const F phi = 2 * Pi * u + oL.EL.rot;
        out.wo = V(st * std::sin(phi), std::cos(theta), st * std::cos(phi));
        out.dist = Inf;
        const F p = st == 0 ? 0 : oL.EL.dist.p(u, v) / (2 * Pi * Pi * st);
        out.pdir = p * pLs;
        out.emit = oL.EL.map.ev({u - std::floor(u), v, 0});
        out.ok = p > 0;
    }
    return out;
}

// Surface direct lighting (NEE) for a non-specular surface vertex. The light
// is sampled with the scene's light-selection distribution and the estimate is
// combined with BSDF sampling through the balance heuristic; both densities are
// per solid angle. The shadow ray checks for occlusion and applies the
// medium's Beer transmittance over the in-box part of the segment.
inline void surface_nee(Ctx& ctx, Rng& rng, Obj& o, const Surf& sp, I ty,
                        const V& wi, V& T, V& L) {
    Scene& sc = *ctx.sc;
    if (sc.Ls.empty()) return;
    LightSampleVol ls = sample_light_vol(sc, rng, sp.p);
    if (!ls.ok) return;
    if (occluded(sc, sp.p, ls.wo, ls.dist)) return;
    const F tr = medium_transmittance(ctx.med, sp.p, ls.wo, ls.dist);
    // `ev` returns the BRDF (no cosine); with a solid-angle light density the
    // integrand needs the cosine at the shading point.
    const F cos_o = std::fabs(dot(ls.wo, sp.n));
    const V f = o.ev(ty, sp, wi, ls.wo) * ls.emit * cos_o;
    const F pbs = o.pdf(ty, sp, wi, ls.wo);
    const F w = balance_weight(ls.pdir, pbs);
    if (ls.pdir > 0) L = L + T * (f * (tr * w / ls.pdir));
}

// Which vertex produced the last sampled direction.
enum class Vertex { Delta, Surface, Volume };

// Emitted radiance at a light hit with balance MIS. `prior_pdf` is the
// solid-angle density of whatever sampled this direction (surface BSDF or
// phase function); the competing explicit light density is computed in the
// same measure. The throughput `T` already carries the BSDF/phase value times
// the sampling ratio (BSDF sampling of the surface, exact phase sampling for
// the volume), so only the emitted radiance and the MIS weight are applied.
// No extra transmittance is applied: a no-event free flight already realises
// exp(-sigma_t * L) stochastically.
inline void add_emitter(Ctx& ctx, const H& h, const V& dir, F dist,
                        F prior_pdf, Vertex prior, V& T, V& L) {
    const V f = h.o->ev(h.o->t & T::L, h.sp, V(0), -dir);
    F w = 1;
    if (prior != Vertex::Delta) {
        const F p_light = emitter_dir_pdf(*ctx.sc, *h.o, dir, dist, h.sp.n);
        w = balance_weight(prior_pdf, p_light);
    }
    L = L + T * f * w;
}

// ---------------------------------------------------------------------------
// Volume-aware path tracing from an explicit primary ray
// ---------------------------------------------------------------------------
inline V trace_volume(Ctx& ctx, Rng& rng, R r, V T, I segments) {
    Scene& sc = *ctx.sc;
    const Medium& med = ctx.med;
    V L(0);

    Vertex prior = Vertex::Delta;
    F prior_pdf = 0;

    for (;;) {
        // Nearest surface along this segment.
        auto hit = nearest_hit(sc, r);
        F t_surf = Inf;
        if (hit) t_surf = dot(hit->sp.p - r.o, r.d);

        // Free-flight event competing with the surface.
        bool scattered = false;
        F t_event = 0;
        {
            F t0, t1;
            if (med.enabled && med.sigma_t > 0 &&
                medium_interval(med, r.o, r.d, t0, t1)) {
                const F tend = std::min(t1, t_surf);
                const F len = std::max(F(0), tend - t0);
                if (len > 0) {
                    // The free-flight distance is measured inside the medium
                    // only; the survivor probability exp(-sigma_t*len) is
                    // realised by the draw (not applied again downstream).
                    F dist, pe, ps;
                    if (sample_free_flight(med, rng.u(), len, dist, pe, ps)) {
                        t_event = t0 + dist;
                        scattered = true;
                    }
                }
            }
        }

        if (!scattered) {
            // Reached the surface/environment. The no-event probability
            // exp(-sigma_t * L) was already realised by the free-flight draw,
            // so no attenuation is applied again here. The estimate is a BSDF
            // sample (surface) or a phase sample (volume vertex).
            if (!hit) {
                const Obj* env = sc.envL();
                if (!env) break;
                H h{Surf(), const_cast<Obj*>(env)};
                add_emitter(ctx, h, r.d, Inf, prior_pdf, prior, T, L);
                break;
            }
            if (hit->o->t & T::L) {
                add_emitter(ctx, *hit, r.d, t_surf, prior_pdf, prior, T, L);
                break;
            }
            // Diffuse surface vertex: sample the BSDF and perform NEE.
            Obj* o = hit->o;
            const Surf sp = face_forward(hit->sp, -r.d);
            const I ty = o->t & ~T::L;
            const V wi = -r.d;
            auto s = o->samp(rng, ty, sp, wi);
            if (!s) break;
            auto [nt, nr, w, pcs] = *s;
            if (pcs <= 0) break;
            T = T / pcs;
            if (ty & T::NonS) surface_nee(ctx, rng, *o, sp, nt, wi, T, L);
            T = T * w;
            prior = (nt & T::NonS) ? Vertex::Surface : Vertex::Delta;
            prior_pdf = o->pdf(nt, sp, wi, nr.d);
            if (++segments >= ctx.maxpl) break;
            if (segments > 3) {
                const F q = std::max(F(.2), F(1 - T.m()));
                T = T / (1 - q);
                if (rng.u() < q) break;
            }
            r = nr;
            continue;
        }

        // ---- volume scattering event ------------------------------------
        T = T * med.albedo;
        const V vp = r.o + r.d * t_event;
        const V d_in = r.d;

        // NEE from the volume vertex, combined with phase sampling.
        if (!sc.Ls.empty()) {
            LightSampleVol ls = sample_light_vol(sc, rng, vp);
            if (ls.ok && !occluded(sc, vp, ls.wo, ls.dist)) {
                const F ph = hg_eval(med.g, dot(d_in, ls.wo));
                const F tr = medium_transmittance(med, vp, ls.wo, ls.dist);
                const F w = balance_weight(ls.pdir, ph);
                if (w > 0) L = L + T * (ls.emit * (ph * tr * w / ls.pdir));
            }
        }

        if (++segments >= ctx.maxpl) break;
        if (segments > 3) {
            const F q = std::max(F(.2), F(1 - T.m()));
            T = T / (1 - q);
            if (rng.u() < q) break;
        }

        F ppdf = 0;
        const F u1 = rng.u(), u2 = rng.u();
        const V d_out = hg_sample(med.g, d_in, u1, u2, ppdf);
        if (ppdf <= 0) break;
        prior = Vertex::Volume;
        prior_pdf = ppdf;
        r = R{vp, d_out};
    }
    return L;
}

// Surface-only path tracing from an explicit primary ray (medium disabled).
// Uses the same solid-angle balance MIS as the volume pipeline for emitter
// hits; optical distances are irrelevant because there is no medium.
inline V trace_surface_ray(Ctx& ctx, Rng& rng, R r, V T) {
    Scene& sc = *ctx.sc;
    V L(0);
    Vertex prior = Vertex::Delta;
    F prior_pdf = 0;
    for (I segments = 0;; ++segments) {
        auto hit = nearest_hit(sc, r);
        if (!hit) {
            const Obj* env = sc.envL();
            if (!env) break;
            add_emitter(ctx, H{Surf(), const_cast<Obj*>(env)}, r.d, Inf,
                        prior_pdf, prior, T, L);
            break;
        }
        if (hit->o->t & T::L) {
            add_emitter(ctx, *hit, r.d, dot(hit->sp.p - r.o, r.d), prior_pdf,
                        prior, T, L);
            break;
        }
        Obj* o = hit->o;
        const Surf sp = face_forward(hit->sp, -r.d);
        const I ty = o->t & ~T::L;
        const V wi = -r.d;
        if (segments >= ctx.maxpl) break;
        auto s = o->samp(rng, ty, sp, wi);
        if (!s) break;
        auto [nt, nr, w, pcs] = *s;
        if (pcs <= 0) break;
        T = T / pcs;
        if (ty & T::NonS) surface_nee(ctx, rng, *o, sp, nt, wi, T, L);
        T = T * w;
        if (segments > 3) {
            const F q = std::max(F(.2), F(1 - T.m()));
            T = T / (1 - q);
            if (rng.u() < q) break;
        }
        prior = (nt & T::NonS) ? Vertex::Surface : Vertex::Delta;
        prior_pdf = o->pdf(nt, sp, wi, nr.d);
        r = nr;
    }
    return L;
}

}  // namespace

// ---------------------------------------------------------------------------
// Scene construction for synthetic triangle scenes (tests and CLI wrapper)
// ---------------------------------------------------------------------------
inline Scene build_triangle_scene(const TriangleSceneParams& p) {
    Scene sc;
    std::vector<std::array<Ind, 3>> faces;
    for (std::size_t i = 0; i < p.triangle_count; ++i) {
        const V a = p.triangles[i].a, b = p.triangles[i].b, c = p.triangles[i].c;
        const I base = I(sc.G.ps.size());
        sc.G.ps.push_back(a);
        sc.G.ps.push_back(b);
        sc.G.ps.push_back(c);
        // A face normal is required; derive it from the winding.
        const V n = norm(cross(b - a, c - a));
        const I nbase = I(sc.G.ns.size());
        sc.G.ns.push_back(n);
        sc.G.ns.push_back(n);
        sc.G.ns.push_back(n);
        std::array<Ind, 3> f;
        for (int k = 0; k < 3; ++k) {
            f[k].p = base + k;
            f[k].n = nbase + k;
            f[k].t = -1;
        }
        faces.push_back(f);
    }
    // Materials: diffuse first, emissive second.
    sc.ms.clear();
    sc.ms.emplace_back();
    sc.ms[0].t = T::D;
    sc.ms[0].Kd = p.diffuse_albedo;
    sc.ms[0].Ks = V(0);
    sc.ms.emplace_back();
    // Area-light material: emissive plus a (black) two-sided diffuse BSDF so
    // the AreaL flag is carried consistently on both object and material.
    sc.ms[1].t = T::AreaL | T::D;
    sc.ms[1].Kd = V(0);
    sc.ms[1].Ks = V(0);
    sc.ms[1].Ke = p.light_emission;
    Obj diffuse;
    diffuse.t = T::D;
    diffuse.M = &sc.ms[0];
    Obj light;
    // Area-light object: must carry AreaL but NOT EnvL, otherwise light
    // sampling and pdf classification confuse it with the environment.
    light.t = T::AreaL | T::D;
    light.M = &sc.ms[1];
    for (std::size_t i = 0; i < faces.size(); ++i) {
        Obj& o = (i >= p.light_from && i < p.light_to) ? light : diffuse;
        o.fs.push_back(faces[i][0]);
        o.fs.push_back(faces[i][1]);
        o.fs.push_back(faces[i][2]);
    }
    // The area light must be registered before any triangle-owning object is
    // queried; keep diffuse first, light second (mirrors Scene::load order).
    sc.os.push_back(diffuse);
    sc.os.push_back(light);
    sc.Ls.clear();
    if (sc.os[1].M && (sc.os[1].M->t & T::AreaL)) {
        sc.Ls.push_back(1);
        sc.os[1].initAreaL(sc.G);
    }
    // Constant environment light.
    if (p.ambient.m() > 0) {
        sc.useEL = true;
        Obj env;
        env.t = T::EnvL;
        env.EL.map.w = 1;
        env.EL.map.h = 1;
        env.EL.map.cs = {p.ambient.x, p.ambient.y, p.ambient.z};
        env.EL.rot = 0;
        env.EL.dist.init({1}, 1, 1);
        sc.os.insert(sc.os.begin(), env);
        for (auto& i : sc.Ls) ++i;  // shift light object indices
        // The environment is sampled through Scene::sampL, so register it in
        // the light list as well; the distinct EnvL flag keeps the two kinds
        // of light sampling apart.
        sc.Ls.push_back(0);
    }
    std::size_t total_faces = 0;
    for (const Obj& o : sc.os) total_faces += o.fs.size();
    if (total_faces > 0) sc.build();
    return sc;
}

// ---------------------------------------------------------------------------
// Public entry points
// ---------------------------------------------------------------------------
inline V render_sample(Scene& scene, Obj&, const V& origin, const V& direction,
                       const Medium& medium, I maxpl, Rng& rng) {
    Ctx ctx{&scene, medium, maxpl};
    R r{origin, norm(direction)};
    if (medium.enabled && medium.sigma_t > 0)
        return trace_volume(ctx, rng, r, V(1), 0);
    return trace_surface_ray(ctx, rng, r, V(1));
}

inline V trace_scene(Scene& scene, const V& origin, const V& direction,
                     const Medium& medium, I maxpl, Rng& rng) {
    Obj unused;
    return render_sample(scene, unused, origin, direction, medium, maxpl, rng);
}

// Renders through the camera. The medium-disabled branch is the original
// minpt path tracing loop, kept for bit-identical default CLI output.
inline std::vector<V> render_scene(Scene& sc, Obj& camera,
                                   const RenderOptions& opt,
                                   const Medium& medium) {
    const I ns = opt.samples, mb = opt.max_path_length;
    const I w = opt.width, h = opt.height;
    vector<V> D(w * h, V());
    const bool medium_on = medium.enabled && medium.sigma_t > 0;

    if (!medium_on) {
        auto L = [&](Rng& rn, V&& uv) {
            V L, T(1), wi = uv;
            I ty = T::E;
            Obj* o = &camera;
            Surf sp;
            for (I b = 0; b < mb; b++) {
                bool nee = !sc.Ls.empty() && b > 0 && ty & T::NonS;
                auto s = o->samp(rn, ty, sp, wi);
                if (!s) break;
                auto [t, r, ww, pcs] = *s;
                T = T / pcs;
                if (nee) {
                    auto [oL, pLs] = sc.sampL(rn);
                    auto sL = oL.sampL(rn, sc.G, sp);
                    if (sL) {
                        auto [wo, d, fL, pL] = *sL;
                        if (!sc.isect({sp.p, wo}, Eps, d * (1 - Eps))) {
                            L = L + T * o->ev(t, sp, wi, wo) * fL /
                                            (o->pdf(t, sp, wi, wo) + pL * pLs);
                        }
                    }
                }
                T = T * ww;
                auto hi = sc.isect(r);
                if (!hi) {
                    hi = H{{}, sc.envL()};
                    if (!hi->o) break;
                }
                auto [spH, oH] = *hi;
                if (oH->t & T::L) {
                    L = L + T * oH->ev(oH->t & T::L, spH, {}, -r.d) /
                                    (b == 0 || t & T::S
                                         ? 1
                                         : oH->pdfL(sp, spH, -r.d) * sc.pdfL() /
                                                   o->pdf(t, sp, wi, r.d) +
                                               1);
                }
                if (b > 3) {
                    F q = max(.2, 1 - T.m());
                    T = T / (1 - q);
                    if (rn.u() < q) break;
                }
                wi = -r.d;
                o = oH;
                sp = spH;
                ty = o->t & ~T::L;
            }
            return L;
        };
#pragma omp parallel for schedule(dynamic, 1)
        for (I i = 0; i < w * h; i++) {
            thread_local Rng rn(42 + omp_get_thread_num() + I(opt.seed));
            for (I j = 0; j < ns; j++)
                D[i] = D[i] + L(rn, V((i % w + rn.u()) / w,
                                      (i / w + rn.u()) / h, 0)) / ns;
        }
        return D;
    }

    // ---- volume transport ------------------------------------------------
    Ctx ctx{&sc, medium, mb};
#pragma omp parallel for schedule(dynamic, 1)
    for (I i = 0; i < w * h; i++) {
        thread_local Rng rn(42 + omp_get_thread_num() + I(opt.seed));
        for (I j = 0; j < ns; j++) {
            const V uv((i % w + rn.u()) / w, (i / w + rn.u()) / h, 0);
            auto s = camera.samp(rn, T::E, Surf(), uv);
            if (!s) continue;
            auto [t, r, cw, pcs] = *s;
            D[i] = D[i] + trace_volume(ctx, rn, r, cw / pcs, 0) / ns;
        }
    }
    return D;
}

// ---------------------------------------------------------------------------
// Argument parsing
// ---------------------------------------------------------------------------
inline bool parse_medium_args(int argc, const char* const* argv, Medium& m,
                              std::string& error) {
    if (argc != 11) {
        error = "--medium expects 11 values: xmin ymin zmin xmax ymax zmax "
                "sigma_t albedo_r albedo_g albedo_b g";
        return false;
    }
    F v[11];
    for (I i = 0; i < 11; ++i) {
        char* end = nullptr;
        v[i] = std::strtod(argv[i], &end);
        if (end == argv[i] || *end != '\0' || !std::isfinite(v[i])) {
            error = std::string("--medium: not a finite number: '") +
                    argv[i] + "'";
            return false;
        }
    }
    if (!(v[0] < v[3] && v[1] < v[4] && v[2] < v[5])) {
        error = "--medium: box must satisfy xmin<xmax, ymin<ymax, zmin<zmax";
        return false;
    }
    if (v[6] < 0) {
        error = "--medium: sigma_t must be non-negative";
        return false;
    }
    for (I i = 7; i <= 9; ++i) {
        if (v[i] < 0 || v[i] > 1) {
            error = "--medium: albedo channels must lie in [0,1]";
            return false;
        }
    }
    if (!(v[10] > -1 && v[10] < 1)) {
        error = "--medium: g must satisfy -1 < g < 1";
        return false;
    }
    m.enabled = true;
    m.lo = V(v[0], v[1], v[2]);
    m.hi = V(v[3], v[4], v[5]);
    m.sigma_t = v[6];
    m.albedo = V(v[7], v[8], v[9]);
    m.g = v[10];
    return true;
}

inline bool parse_cli_args(int argc, const char* const* argv, CliOptions& opt,
                           std::string& error) {
    if (argc < 20) {
        error = "minpt: expected 19 positional arguments (scene, env, lens, "
                "output, spp, max_path_length, env_rotation, width, height, "
                "camera position, look-at, vfov, focus, sensor diagonal, "
                "sensitivity)";
        return false;
    }
    opt.scene_path = argv[1];
    opt.env_path = argv[2];
    opt.lens_path = argv[3];
    opt.output_path = argv[4];
    opt.samples = std::atoi(argv[5]);
    opt.max_path_length = std::atoi(argv[6]);
    opt.env_rotation = F(std::atof(argv[7]));
    opt.width = std::atoi(argv[8]);
    opt.height = std::atoi(argv[9]);
    opt.camera_pos = V(F(std::atof(argv[10])), F(std::atof(argv[11])),
                       F(std::atof(argv[12])));
    opt.camera_lookat = V(F(std::atof(argv[13])), F(std::atof(argv[14])),
                          F(std::atof(argv[15])));
    opt.vertical_fov = F(std::atof(argv[16]));
    opt.focus_distance = F(std::atof(argv[17]));
    opt.sensor_diagonal = F(std::atof(argv[18]));
    opt.sensor_sensitivity = F(std::atof(argv[19]));
    if (argc == 20) return true;
    if (std::strcmp(argv[20], "--medium") != 0) {
        error = std::string("minpt: unknown extra argument '") + argv[20] +
                "' (only --medium is supported)";
        return false;
    }
    if (argc != 32) {
        error = "--medium expects 11 values after the flag: xmin ymin zmin "
                "xmax ymax zmax sigma_t albedo_r albedo_g albedo_b g";
        return false;
    }
    return parse_medium_args(11, argv + 21, opt.medium, error);
}

}  // namespace minpt

#endif  // MINPT_TRANSPORT_IMPL
