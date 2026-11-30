// sandstone.h - tileable procedural material sampling on top of stb_perlin
// public domain single-file C library
//
// to create the implementation,
//     #define SANDSTONE_IMPLEMENTATION
// in *one* C/CPP file that includes this file. The file must also link an
// stb_perlin implementation (i.e. some translation unit defines
// STB_PERLIN_IMPLEMENTATION).
//
//
// Coordinate convention
// ----------------------
// A material tile repeats in world space with a per-axis period T_i
// (sandstone_params.period). Each axis maps the tile to L_i lattice cells,
// where L_i is a power of two in [1,256] (sandstone_params.lattice_wrap):
//
//     q_i = (L_i / T_i) * p_i
//
// Every octave and every warp channel samples the wrapped Perlin noise with
// lattice wrap L = (L_x, L_y, L_z) at an integer frequency f >= 1:
//
//     n(f * q; wrap L)
//
// The noise is periodic in q over L_i, so the octave makes exactly f full
// cycles over one tile, i.e. one world period T_i. Frequencies and lattice
// wraps therefore refer to the same physical period by construction; there
// is no wrap parameter that could silently fail to match the tile size.
// Negative world coordinates go through the same fastfloor + bitmask lattice
// convention as stb_perlin, so seams on either side are C1 continuous.
//
// Domain warp
// -----------
// Up to three warp channels add a periodic displacement to the domain:
//
//     W_j(q) = sum_k amplitude[k][j] * n(f_k * q; seed_k + j)
//     q'     = q + W(q)
//     H(q)   = sum_oct amplitude_o * n(f_o * q'; seed_o)
//
// The returned world-space gradient includes the full warp Jacobian
// J = dq'/dq = I + dW/dq:
//
//     dH/dq = J^T * (dH/dq'),     dH/dp_i = (L_i/T_i) * dH/dq_i
//
// All parameters are validated. On any invalid argument the sampling
// function returns a non-zero error code and writes nothing through its
// output pointers.

#ifndef SANDSTONE_H
#define SANDSTONE_H

#ifdef __cplusplus
extern "C" {
#endif

#define SANDSTONE_MAX_OCTAVES 8
#define SANDSTONE_MAX_WARP_CHANNELS 3

struct sandstone_octave {
    int   frequency;                 // integer cycles per tile, >= 1
    int   seed;                      // low 8 bits used, as in stb_perlin
    float amplitude;                 // height weight
};

struct sandstone_warp_channel {
    int   frequency;                 // integer cycles per tile, >= 1
    int   seed;                      // axis j uses seed + j (j = 0,1,2)
    float amplitude[3];              // per-axis displacement, lattice units
};

struct sandstone_params {
    float period[3];                 // world repeat period per axis, > 0
    int   lattice_wrap[3];           // power of two in [1,256] per axis
    const struct sandstone_octave *octaves;
    int   octave_count;              // 0 .. SANDSTONE_MAX_OCTAVES
    const struct sandstone_warp_channel *warp;
    int   warp_count;                // 0 .. SANDSTONE_MAX_WARP_CHANNELS
};

// Samples the material at world point (wx,wy,wz).
//
// On success returns 0 and writes:
//   *out_height       the warped height H
//   out_grad[3]       world-space gradient (dH/dp_x, dH/dp_y, dH/dp_z),
//                     including the domain-warp Jacobian
//   out_jacobian[9]   optional (may be NULL), row-major J with
//                     J[3*j+i] = d q'_j / d q_i
//
// Returns non-zero and leaves every output untouched on invalid arguments
// or non-finite coordinates.
int sandstone_sample(const struct sandstone_params *cfg,
                     float wx, float wy, float wz,
                     float *out_height,
                     float out_grad[3],
                     float out_jacobian[9]);

#ifdef __cplusplus
}
#endif

#endif // SANDSTONE_H

#ifdef SANDSTONE_IMPLEMENTATION

#include <math.h>
#include <stddef.h>

// Pull in the stb_perlin declarations without ever instantiating its
// implementation a second time in this translation unit (the stb
// implementation section sits outside the header guard).
#ifdef STB_PERLIN_IMPLEMENTATION
#define SANDSTONE__STB_IMPL_WAS_DEFINED
#undef STB_PERLIN_IMPLEMENTATION
#endif
#include "stb_perlin.h"
#ifdef SANDSTONE__STB_IMPL_WAS_DEFINED
#define STB_PERLIN_IMPLEMENTATION
#undef SANDSTONE__STB_IMPL_WAS_DEFINED
#endif

static int sandstone__pow2_wrap_ok(int wrap)
{
    if (wrap < 1 || wrap > 256) return 0;
    return (wrap & (wrap - 1)) == 0;
}

static int sandstone__finite3(const float v[3])
{
    return isfinite(v[0]) && isfinite(v[1]) && isfinite(v[2]);
}

int sandstone_sample(const struct sandstone_params *cfg,
                     float wx, float wy, float wz,
                     float *out_height,
                     float out_grad[3],
                     float out_jacobian[9])
{
    float scale[3], q[3];
    float warp_vec[3] = {0.0f, 0.0f, 0.0f};
    float jac[9];
    float height = 0.0f;
    float gq[3] = {0.0f, 0.0f, 0.0f};
    int i, k, o;

    if (cfg == NULL || out_height == NULL || out_grad == NULL)
        return -1;
    if (!isfinite(wx) || !isfinite(wy) || !isfinite(wz))
        return -2;
    if (!sandstone__finite3(cfg->period) ||
        cfg->period[0] <= 0.0f || cfg->period[1] <= 0.0f || cfg->period[2] <= 0.0f)
        return -3;
    for (i = 0; i < 3; ++i) {
        if (!sandstone__pow2_wrap_ok(cfg->lattice_wrap[i]))
            return -4;
    }
    if (cfg->octave_count < 0 || cfg->octave_count > SANDSTONE_MAX_OCTAVES ||
        (cfg->octave_count > 0 && cfg->octaves == NULL))
        return -5;
    if (cfg->warp_count < 0 || cfg->warp_count > SANDSTONE_MAX_WARP_CHANNELS ||
        (cfg->warp_count > 0 && cfg->warp == NULL))
        return -6;

    for (o = 0; o < cfg->octave_count; ++o) {
        const struct sandstone_octave *oc = &cfg->octaves[o];
        if (oc->frequency < 1 || !isfinite(oc->amplitude))
            return -7;
    }
    for (k = 0; k < cfg->warp_count; ++k) {
        const struct sandstone_warp_channel *wc = &cfg->warp[k];
        if (wc->frequency < 1 || !sandstone__finite3(wc->amplitude))
            return -8;
    }

    // World point -> tile lattice coordinates.
    for (i = 0; i < 3; ++i) {
        scale[i] = (float)cfg->lattice_wrap[i] / cfg->period[i];
    }
    q[0] = wx * scale[0];
    q[1] = wy * scale[1];
    q[2] = wz * scale[2];

    // Fold q into the base tile [0, L_i) on every axis. Every noise call
    // below is L-periodic and uses an integer frequency, so the fold changes
    // neither value nor derivative; it makes samples on opposite sides of a
    // seam evaluate bit-identical coordinates whenever one world period maps
    // onto an exact integer lattice span, which removes tile-edge flicker.
    // (d q_fold/d q = 1 away from the measure-zero fold boundary.)
    for (i = 0; i < 3; ++i) {
        const float Lf = (float)cfg->lattice_wrap[i];
        q[i] -= Lf * floorf(q[i] / Lf);
    }

    // J starts as the identity; warp derivatives accumulate below.
    for (i = 0; i < 9; ++i) jac[i] = 0.0f;
    jac[0] = jac[4] = jac[8] = 1.0f;

    // Periodic domain warp: W_j(q) and dW_j/dq_i.
    for (k = 0; k < cfg->warp_count; ++k) {
        const struct sandstone_warp_channel *wc = &cfg->warp[k];
        const float coord[3] = {
            q[0] * (float)wc->frequency,
            q[1] * (float)wc->frequency,
            q[2] * (float)wc->frequency
        };
        int j;
        for (j = 0; j < 3; ++j) {
            float value, d[3];
            if (stb_perlin_noise3_seed_grad(coord[0], coord[1], coord[2],
                                            cfg->lattice_wrap[0],
                                            cfg->lattice_wrap[1],
                                            cfg->lattice_wrap[2],
                                            wc->seed + j,
                                            &value, &d[0], &d[1], &d[2]) != 0)
                return -9;
            warp_vec[j] += wc->amplitude[j] * value;
            // J[row=j][col=i] = d q'_j / d q_i
            for (i = 0; i < 3; ++i)
                jac[3*j+i] += wc->amplitude[j] * (float)wc->frequency * d[i];
        }
    }

    {
        float qp[3];
        for (i = 0; i < 3; ++i) qp[i] = q[i] + warp_vec[i];

        // Warped height octaves; gq accumulates dH/dq' first.
        for (o = 0; o < cfg->octave_count; ++o) {
            const struct sandstone_octave *oc = &cfg->octaves[o];
            float value, d[3];
            if (stb_perlin_noise3_seed_grad(
                    qp[0] * (float)oc->frequency,
                    qp[1] * (float)oc->frequency,
                    qp[2] * (float)oc->frequency,
                    cfg->lattice_wrap[0],
                    cfg->lattice_wrap[1],
                    cfg->lattice_wrap[2],
                    oc->seed,
                    &value, &d[0], &d[1], &d[2]) != 0)
                return -10;
            height += oc->amplitude * value;
            for (i = 0; i < 3; ++i)
                gq[i] += oc->amplitude * (float)oc->frequency * d[i];
        }
    }

    // dH/dq = J^T * (dH/dq'), then chain through q = scale * p.
    for (i = 0; i < 3; ++i) {
        float dhdq = jac[0*3+i] * gq[0]
                   + jac[1*3+i] * gq[1]
                   + jac[2*3+i] * gq[2];
        out_grad[i] = scale[i] * dhdq;
    }
    *out_height = height;
    if (out_jacobian) {
        for (i = 0; i < 9; ++i) out_jacobian[i] = jac[i];
    }
    return 0;
}

#endif // SANDSTONE_IMPLEMENTATION
