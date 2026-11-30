// Regression tests for the two-level tileable noise interface.
//
// Registered through task_support/check.h; the repository driver supplies
// main(). Groups (all required): gradient, warp, seams.

#include <math.h>
#include <stddef.h>
#include <stdint.h>

#define STB_PERLIN_IMPLEMENTATION
#define SANDSTONE_IMPLEMENTATION
#include "sandstone.h"
#include "stb_perlin.h"

#include "../task_support/check.h"

// ---------------------------------------------------------------------------
// shared helpers
// ---------------------------------------------------------------------------

static int floats_close(float a, float b, float tol)
{
    const float d = fabsf(a - b);
    return d <= tol || d <= tol * (fabsf(a) + fabsf(b) + 1.0f) * 0.5f;
}

static float scalar_noise3(float x, float y, float z,
                           int wx, int wy, int wz, int seed)
{
    return stb_perlin_noise3_seed(x, y, z, wx, wy, wz, seed);
}

static void surface_normal(const float grad[3], float n[3])
{
    const float gx = grad[0], gy = grad[1];
    const float inv = 1.0f / sqrtf(gx * gx + gy * gy + 1.0f);
    n[0] = -gx * inv;
    n[1] = -gy * inv;
    n[2] = inv;
}

// Mirror of the production base-tile fold in sandstone_sample(): every
// wrapped, integer-frequency noise call is L-periodic, so folding q into
// [0, L) leaves value and derivative unchanged.
static void fold_into_tile(float q[3], const int lattice[3])
{
    int i;
    for (i = 0; i < 3; ++i) {
        const float Lf = (float)lattice[i];
        q[i] -= Lf * floorf(q[i] / Lf);
    }
}

// ===========================================================================
// group gradient: level-1 value + analytic gradient entry point
// ===========================================================================

// The joint entry must report exactly the scalar sampler's value, using the
// same permutation table, seed byte, lattice mask and fastfloor convention.
static int gradient_value_matches_scalar(void)
{
    static const int wraps[][3] = {
        {0, 0, 0}, {8, 4, 16}, {1, 1, 1}, {256, 128, 64}, {2, 8, 32}
    };
    static const float points[][3] = {
        { 0.0f,   0.0f,  0.0f  },
        {-0.375f, 0.25f, 1.625f},
        { 7.625f,-3.75f, 17.625f},
        { 3.999f,-7.001f, 0.5f  },
        {-8.5f,  12.25f,-9.75f  }
    };
    int w, p, s;
    for (w = 0; w < (int)(sizeof(wraps) / sizeof(wraps[0])); ++w) {
        for (p = 0; p < (int)(sizeof(points) / sizeof(points[0])); ++p) {
            for (s = 0; s < 4; ++s) {
                const int seed = 11 + 7 * s;
                float value, dx, dy, dz;
                const float ref = scalar_noise3(
                    points[p][0], points[p][1], points[p][2],
                    wraps[w][0], wraps[w][1], wraps[w][2], seed);
                int rc = stb_perlin_noise3_seed_grad(
                    points[p][0], points[p][1], points[p][2],
                    wraps[w][0], wraps[w][1], wraps[w][2], seed,
                    &value, &dx, &dy, &dz);
                TASK_CHECK(rc == 0);
                TASK_CHECK(value == ref);
                TASK_CHECK(isfinite(dx) && isfinite(dy) && isfinite(dz));
            }
        }
    }
    return 0;
}

// Independent finite-difference check of the analytic derivatives.
static int gradient_finite_difference(void)
{
    static const int wraps[][3] = {
        {0, 0, 0}, {8, 4, 16}, {256, 128, 64}
    };
    static const float points[][3] = {
        {-0.375f, 0.25f, 1.625f},
        { 7.625f,-3.75f, 17.625f},
        { 3.999f,-7.001f, 0.5f  },   // straddles integer cell borders
        {-8.5f,  12.25f,-9.75f  }
    };
    const float h = 1.0e-3f;
    const float tol = 2.0e-3f;
    int w, p, axis;
    for (w = 0; w < (int)(sizeof(wraps) / sizeof(wraps[0])); ++w) {
        for (p = 0; p < (int)(sizeof(points) / sizeof(points[0])); ++p) {
            const float x = points[p][0], y = points[p][1], z = points[p][2];
            float value, d[3], fd[3];
            int rc = stb_perlin_noise3_seed_grad(
                x, y, z, wraps[w][0], wraps[w][1], wraps[w][2], 13,
                &value, &d[0], &d[1], &d[2]);
            TASK_CHECK(rc == 0);
            fd[0] = (scalar_noise3(x + h, y, z, wraps[w][0], wraps[w][1], wraps[w][2], 13)
                   - scalar_noise3(x - h, y, z, wraps[w][0], wraps[w][1], wraps[w][2], 13)) / (2 * h);
            fd[1] = (scalar_noise3(x, y + h, z, wraps[w][0], wraps[w][1], wraps[w][2], 13)
                   - scalar_noise3(x, y - h, z, wraps[w][0], wraps[w][1], wraps[w][2], 13)) / (2 * h);
            fd[2] = (scalar_noise3(x, y, z + h, wraps[w][0], wraps[w][1], wraps[w][2], 13)
                   - scalar_noise3(x, y, z - h, wraps[w][0], wraps[w][1], wraps[w][2], 13)) / (2 * h);
            for (axis = 0; axis < 3; ++axis)
                TASK_CHECK(floats_close(d[axis], fd[axis], tol));
        }
    }
    return 0;
}

// Wrapped sampling must be periodic over the lattice wrap on both sides of
// zero, value and gradient alike.
static int gradient_wrap_periodicity(void)
{
    static const int wrap[3] = {8, 4, 16};
    static const float points[][3] = {
        { 0.375f,-0.625f, 2.25f },
        {-3.875f, 1.75f, -7.125f},
        { 7.875f, 3.875f,15.875f}
    };
    int p, axis, sign;
    for (p = 0; p < (int)(sizeof(points) / sizeof(points[0])); ++p) {
        for (sign = -1; sign <= 1; sign += 2) {
            float v0, d0[3], v1, d1[3];
            float shifted[3];
            for (axis = 0; axis < 3; ++axis)
                shifted[axis] = points[p][axis] + sign * (float)wrap[axis];
            TASK_CHECK(stb_perlin_noise3_seed_grad(
                points[p][0], points[p][1], points[p][2],
                wrap[0], wrap[1], wrap[2], 21, &v0, &d0[0], &d0[1], &d0[2]) == 0);
            TASK_CHECK(stb_perlin_noise3_seed_grad(
                shifted[0], shifted[1], shifted[2],
                wrap[0], wrap[1], wrap[2], 21, &v1, &d1[0], &d1[1], &d1[2]) == 0);
            TASK_CHECK(v0 == v1);
            for (axis = 0; axis < 3; ++axis)
                TASK_CHECK(d0[axis] == d1[axis]);
        }
    }
    return 0;
}

// Only power-of-two wraps in the table's range are accepted; the old scalar
// entry silently masks garbage, this one must reject it and write nothing.
static int gradient_rejects_bad_wrap(void)
{
    static const int bad[][3] = {
        {3, 8, 8},          // non power of two
        {8, 257, 8},        // beyond the 256-entry table
        {8, 8, -4},         // negative
        {255, 8, 8},        // non power of two inside the table range
        {0, 6, 0}
    };
    int i;
    for (i = 0; i < (int)(sizeof(bad) / sizeof(bad[0])); ++i) {
        float value = 1234.5f, dx = 1234.5f, dy = 1234.5f, dz = 1234.5f;
        int rc = stb_perlin_noise3_seed_grad(
            0.3f, 0.3f, 0.3f, bad[i][0], bad[i][1], bad[i][2], 1,
            &value, &dx, &dy, &dz);
        TASK_CHECK(rc != 0);
        TASK_CHECK(value == 1234.5f && dx == 1234.5f &&
                   dy == 1234.5f && dz == 1234.5f);
    }
    return 0;
}

// NULL output pointers are legal: value-only sampling still succeeds.
static int gradient_null_outputs(void)
{
    float value;
    TASK_CHECK(stb_perlin_noise3_seed_grad(
        0.4f, -1.2f, 2.7f, 8, 4, 16, 5,
        &value, NULL, NULL, NULL) == 0);
    TASK_CHECK(value == scalar_noise3(0.4f, -1.2f, 2.7f, 8, 4, 16, 5));
    TASK_CHECK(stb_perlin_noise3_seed_grad(
        0.4f, -1.2f, 2.7f, 0, 0, 0, 5,
        NULL, NULL, NULL, NULL) == 0);
    return 0;
}

// ===========================================================================
// group warp: level-2 procedural material entry
// ===========================================================================

static const struct sandstone_octave test_octaves[] = {
    {1, 3, 0.5f},
    {2, 7, 0.25f},
    {4, 11, 0.125f}
};

static const struct sandstone_warp_channel test_warp[] = {
    {2, 17, {0.30f, -0.20f, 0.10f}},
    {1, 23, {0.15f,  0.25f, -0.10f}}
};

// With no warp the material must reduce to a plain weighted octave sum,
// and the reported Jacobian is exactly the identity.
static int warp_identity_without_warp(void)
{
    struct sandstone_params cfg;
    const float period[3] = {4.0f, 2.0f, 4.0f};
    const int lattice[3] = {8, 4, 16};
    static const float points[][3] = {
        {0.375f, -0.625f, 1.25f},
        {-3.9f, 1.7f, -2.1f}
    };
    float scale[3];
    int p, i;

    cfg.period[0] = period[0]; cfg.period[1] = period[1]; cfg.period[2] = period[2];
    cfg.lattice_wrap[0] = lattice[0]; cfg.lattice_wrap[1] = lattice[1]; cfg.lattice_wrap[2] = lattice[2];
    cfg.octaves = test_octaves;
    cfg.octave_count = (int)(sizeof(test_octaves) / sizeof(test_octaves[0]));
    cfg.warp = NULL;
    cfg.warp_count = 0;
    for (i = 0; i < 3; ++i) scale[i] = (float)lattice[i] / period[i];

    for (p = 0; p < (int)(sizeof(points) / sizeof(points[0])); ++p) {
        float height, grad[3], jac[9];
        float expect_h = 0.0f, expect_gq[3] = {0, 0, 0};
        float q[3];
        int o, axis;

        TASK_CHECK(sandstone_sample(&cfg, points[p][0], points[p][1], points[p][2],
                                    &height, grad, jac) == 0);
        for (axis = 0; axis < 3; ++axis)
            q[axis] = points[p][axis] * scale[axis];
        fold_into_tile(q, lattice);
        for (o = 0; o < cfg.octave_count; ++o) {
            float v, d[3];
            TASK_CHECK(stb_perlin_noise3_seed_grad(
                q[0] * test_octaves[o].frequency,
                q[1] * test_octaves[o].frequency,
                q[2] * test_octaves[o].frequency,
                lattice[0], lattice[1], lattice[2],
                test_octaves[o].seed, &v, &d[0], &d[1], &d[2]) == 0);
            expect_h += test_octaves[o].amplitude * v;
            for (axis = 0; axis < 3; ++axis)
                expect_gq[axis] += test_octaves[o].amplitude
                                 * (float)test_octaves[o].frequency * d[axis];
        }
        TASK_CHECK(height == expect_h);
        for (axis = 0; axis < 3; ++axis)
            TASK_CHECK(grad[axis] == scale[axis] * expect_gq[axis]);
        for (i = 0; i < 9; ++i)
            TASK_CHECK(jac[i] == (i % 4 == 0 ? 1.0f : 0.0f));
    }
    return 0;
}

// Recompute the warp Jacobian directly from per-channel analytic gradients
// and compare against the reported J = I + dW/dq.
static int warp_jacobian_direct(void)
{
    struct sandstone_params cfg;
    static const float point[3] = {0.8f, -1.3f, 2.1f};
    float scale[3], q[3], expect_jac[9];
    float height, grad[3], jac[9];
    int k, j, i;

    cfg.period[0] = 3.0f; cfg.period[1] = 5.0f; cfg.period[2] = 2.0f;
    cfg.lattice_wrap[0] = 8; cfg.lattice_wrap[1] = 16; cfg.lattice_wrap[2] = 4;
    cfg.octaves = test_octaves;
    cfg.octave_count = (int)(sizeof(test_octaves) / sizeof(test_octaves[0]));
    cfg.warp = test_warp;
    cfg.warp_count = (int)(sizeof(test_warp) / sizeof(test_warp[0]));
    for (i = 0; i < 3; ++i) {
        scale[i] = (float)cfg.lattice_wrap[i] / cfg.period[i];
        q[i] = point[i] * scale[i];
    }
    fold_into_tile(q, cfg.lattice_wrap);
    for (i = 0; i < 9; ++i) expect_jac[i] = 0.0f;
    expect_jac[0] = expect_jac[4] = expect_jac[8] = 1.0f;

    for (k = 0; k < cfg.warp_count; ++k) {
        for (j = 0; j < 3; ++j) {
            float v, d[3];
            TASK_CHECK(stb_perlin_noise3_seed_grad(
                q[0] * test_warp[k].frequency,
                q[1] * test_warp[k].frequency,
                q[2] * test_warp[k].frequency,
                cfg.lattice_wrap[0], cfg.lattice_wrap[1], cfg.lattice_wrap[2],
                test_warp[k].seed + j, &v, &d[0], &d[1], &d[2]) == 0);
            for (i = 0; i < 3; ++i)
                expect_jac[3 * j + i] += test_warp[k].amplitude[j]
                                       * (float)test_warp[k].frequency * d[i];
        }
    }

    TASK_CHECK(sandstone_sample(&cfg, point[0], point[1], point[2],
                                &height, grad, jac) == 0);
    for (i = 0; i < 9; ++i)
        TASK_CHECK(floats_close(jac[i], expect_jac[i], 1.0e-6f));
    return 0;
}

static float material_height(const struct sandstone_params *cfg,
                             float x, float y, float z)
{
    float h, g[3];
    if (sandstone_sample(cfg, x, y, z, &h, g, NULL) != 0)
        return NAN;
    return h;
}

// End-to-end check that the returned world-space gradient (warp Jacobian
// included) matches independent central finite differences of the height.
static int warp_gradient_finite_difference(void)
{
    struct sandstone_params cfg;
    static const float points[][3] = {
        { 0.8f, -1.3f,  2.1f},
        {-2.7f,  4.4f, -1.9f},
        { 2.99f,-0.01f,  0.6f}      // close to the x/z tile borders
    };
    const float h = 1.0e-3f;
    const float tol = 2.0e-2f;
    int p, axis;

    cfg.period[0] = 3.0f; cfg.period[1] = 5.0f; cfg.period[2] = 2.0f;
    cfg.lattice_wrap[0] = 8; cfg.lattice_wrap[1] = 16; cfg.lattice_wrap[2] = 4;
    cfg.octaves = test_octaves;
    cfg.octave_count = (int)(sizeof(test_octaves) / sizeof(test_octaves[0]));
    cfg.warp = test_warp;
    cfg.warp_count = (int)(sizeof(test_warp) / sizeof(test_warp[0]));

    for (p = 0; p < (int)(sizeof(points) / sizeof(points[0])); ++p) {
        const float x = points[p][0], y = points[p][1], z = points[p][2];
        float height, grad[3], fd[3];
        TASK_CHECK(sandstone_sample(&cfg, x, y, z, &height, grad, NULL) == 0);
        fd[0] = (material_height(&cfg, x + h, y, z)
               - material_height(&cfg, x - h, y, z)) / (2 * h);
        fd[1] = (material_height(&cfg, x, y + h, z)
               - material_height(&cfg, x, y - h, z)) / (2 * h);
        fd[2] = (material_height(&cfg, x, y, z + h)
               - material_height(&cfg, x, y, z - h)) / (2 * h);
        for (axis = 0; axis < 3; ++axis) {
            TASK_CHECK(isfinite(fd[axis]));
            TASK_CHECK(floats_close(grad[axis], fd[axis], tol));
        }
    }
    return 0;
}

// Invalid parameter sets must fail and leave every output untouched.
static int warp_invalid_params_no_write(void)
{
    struct sandstone_params cfg;
    struct sandstone_octave bad_oct = test_octaves[0];
    struct sandstone_warp_channel bad_warp = test_warp[0];
    float height = 7.0f, grad[3] = {7, 7, 7}, jac[9];
    int i;

    cfg.period[0] = 3.0f; cfg.period[1] = 5.0f; cfg.period[2] = 2.0f;
    cfg.lattice_wrap[0] = 8; cfg.lattice_wrap[1] = 16; cfg.lattice_wrap[2] = 4;
    cfg.octaves = test_octaves;
    cfg.octave_count = (int)(sizeof(test_octaves) / sizeof(test_octaves[0]));
    cfg.warp = test_warp;
    cfg.warp_count = (int)(sizeof(test_warp) / sizeof(test_warp[0]));
    for (i = 0; i < 9; ++i) jac[i] = 7.0f;

    // NULL config / outputs
    TASK_CHECK(sandstone_sample(NULL, 0, 0, 0, &height, grad, jac) != 0);
    TASK_CHECK(sandstone_sample(&cfg, 0, 0, 0, NULL, grad, jac) != 0);
    // non-finite coordinate
    TASK_CHECK(sandstone_sample(&cfg, NAN, 0, 0, &height, grad, jac) != 0);
    // non-positive / non-finite period
    cfg.period[1] = 0.0f;
    TASK_CHECK(sandstone_sample(&cfg, 0, 0, 0, &height, grad, jac) != 0);
    cfg.period[1] = 5.0f;
    cfg.period[2] = INFINITY;
    TASK_CHECK(sandstone_sample(&cfg, 0, 0, 0, &height, grad, jac) != 0);
    cfg.period[2] = 2.0f;
    // lattice wrap outside the power-of-two table range
    cfg.lattice_wrap[0] = 12;
    TASK_CHECK(sandstone_sample(&cfg, 0, 0, 0, &height, grad, jac) != 0);
    cfg.lattice_wrap[0] = 8;
    cfg.lattice_wrap[2] = 512;
    TASK_CHECK(sandstone_sample(&cfg, 0, 0, 0, &height, grad, jac) != 0);
    cfg.lattice_wrap[2] = 4;
    // octave bookkeeping
    cfg.octave_count = SANDSTONE_MAX_OCTAVES + 1;
    TASK_CHECK(sandstone_sample(&cfg, 0, 0, 0, &height, grad, jac) != 0);
    cfg.octave_count = 1;
    cfg.octaves = NULL;
    TASK_CHECK(sandstone_sample(&cfg, 0, 0, 0, &height, grad, jac) != 0);
    cfg.octaves = test_octaves;
    cfg.octave_count = (int)(sizeof(test_octaves) / sizeof(test_octaves[0]));
    bad_oct.frequency = 0;
    cfg.octaves = &bad_oct;
    cfg.octave_count = 1;
    TASK_CHECK(sandstone_sample(&cfg, 0, 0, 0, &height, grad, jac) != 0);
    bad_oct.frequency = 1;
    bad_oct.amplitude = NAN;
    TASK_CHECK(sandstone_sample(&cfg, 0, 0, 0, &height, grad, jac) != 0);
    cfg.octaves = test_octaves;
    cfg.octave_count = (int)(sizeof(test_octaves) / sizeof(test_octaves[0]));
    // warp bookkeeping
    cfg.warp_count = SANDSTONE_MAX_WARP_CHANNELS + 1;
    TASK_CHECK(sandstone_sample(&cfg, 0, 0, 0, &height, grad, jac) != 0);
    cfg.warp_count = 1;
    cfg.warp = NULL;
    TASK_CHECK(sandstone_sample(&cfg, 0, 0, 0, &height, grad, jac) != 0);
    cfg.warp = &bad_warp;
    bad_warp.frequency = -2;
    TASK_CHECK(sandstone_sample(&cfg, 0, 0, 0, &height, grad, jac) != 0);

    // Nothing was written on any of the failed calls.
    TASK_CHECK(height == 7.0f);
    for (i = 0; i < 3; ++i) TASK_CHECK(grad[i] == 7.0f);
    for (i = 0; i < 9; ++i) TASK_CHECK(jac[i] == 7.0f);
    return 0;
}

// ===========================================================================
// group seams: tile repetition with two unequal world periods
// ===========================================================================

// Periods chosen so every world->lattice scale is an exact power of two;
// the two in-plane periods are deliberately unequal.
#define SEAM_TX 4.0f
#define SEAM_TY 2.0f
#define SEAM_TZ 1.0f
#define SEAM_LX 8
#define SEAM_LY 8
#define SEAM_LZ 8

static struct sandstone_params seam_config(void)
{
    struct sandstone_params cfg;
    cfg.period[0] = SEAM_TX; cfg.period[1] = SEAM_TY; cfg.period[2] = SEAM_TZ;
    cfg.lattice_wrap[0] = SEAM_LX;
    cfg.lattice_wrap[1] = SEAM_LY;
    cfg.lattice_wrap[2] = SEAM_LZ;
    cfg.octaves = test_octaves;
    cfg.octave_count = (int)(sizeof(test_octaves) / sizeof(test_octaves[0]));
    cfg.warp = test_warp;
    cfg.warp_count = (int)(sizeof(test_warp) / sizeof(test_warp[0]));
    return cfg;
}

// Across a seam (both +T and -T sides) height, gradient and derived normal
// must agree exactly when the period maps onto whole lattice cells.
static int seams_exact_period_repeat(void)
{
    struct sandstone_params cfg = seam_config();
    static const float points[][3] = {
        { 0.375f,  0.625f, 0.25f},
        {-3.625f, -1.375f,-0.75f},
        { 3.875f,  1.875f, 0.875f}   // hugging each positive seam
    };
    const float period[3] = {SEAM_TX, SEAM_TY, SEAM_TZ};
    int p, axis, sign, k;
    for (p = 0; p < (int)(sizeof(points) / sizeof(points[0])); ++p) {
        for (axis = 0; axis < 3; ++axis) {
            for (sign = -1; sign <= 1; sign += 2) {
                float shifted[3];
                float h0, g0[3], n0[3], h1, g1[3], n1[3];
                for (k = 0; k < 3; ++k)
                    shifted[k] = points[p][k] + (k == axis ? sign * period[k] : 0.0f);
                TASK_CHECK(sandstone_sample(&cfg, points[p][0], points[p][1], points[p][2],
                                            &h0, g0, NULL) == 0);
                TASK_CHECK(sandstone_sample(&cfg, shifted[0], shifted[1], shifted[2],
                                            &h1, g1, NULL) == 0);
                surface_normal(g0, n0);
                surface_normal(g1, n1);
                TASK_CHECK(h0 == h1);
                for (k = 0; k < 3; ++k) {
                    TASK_CHECK(g0[k] == g1[k]);
                    TASK_CHECK(n0[k] == n1[k]);
                }
            }
        }
    }
    return 0;
}

// Generic (non-power-of-two) world periods cannot be bit-exact after the
// float world->lattice mapping, but both sides of every seam still have to
// agree to tight numerical tolerances, on negative coordinates too.
static int seams_generic_period_tight(void)
{
    struct sandstone_params cfg;
    static const float points[][3] = {
        { 0.4f, -0.7f,  0.3f},
        {-2.6f,  4.2f, -1.5f},
        { 2.999f, 4.999f, 1.999f}
    };
    const float period[3] = {3.0f, 5.0f, 2.0f};
    const float h_tol = 2.0e-5f, g_tol = 2.0e-4f, n_tol = 5.0e-4f;
    int p, axis, sign, k;

    cfg.period[0] = period[0]; cfg.period[1] = period[1]; cfg.period[2] = period[2];
    cfg.lattice_wrap[0] = 8; cfg.lattice_wrap[1] = 16; cfg.lattice_wrap[2] = 4;
    cfg.octaves = test_octaves;
    cfg.octave_count = (int)(sizeof(test_octaves) / sizeof(test_octaves[0]));
    cfg.warp = test_warp;
    cfg.warp_count = (int)(sizeof(test_warp) / sizeof(test_warp[0]));

    for (p = 0; p < (int)(sizeof(points) / sizeof(points[0])); ++p) {
        for (axis = 0; axis < 3; ++axis) {
            for (sign = -1; sign <= 1; sign += 2) {
                float shifted[3];
                float h0, g0[3], n0[3], h1, g1[3], n1[3];
                for (k = 0; k < 3; ++k)
                    shifted[k] = points[p][k] + (k == axis ? sign * period[k] : 0.0f);
                TASK_CHECK(sandstone_sample(&cfg, points[p][0], points[p][1], points[p][2],
                                            &h0, g0, NULL) == 0);
                TASK_CHECK(sandstone_sample(&cfg, shifted[0], shifted[1], shifted[2],
                                            &h1, g1, NULL) == 0);
                surface_normal(g0, n0);
                surface_normal(g1, n1);
                TASK_CHECK(floats_close(h0, h1, h_tol));
                for (k = 0; k < 3; ++k) {
                    TASK_CHECK(floats_close(g0[k], g1[k], g_tol));
                    TASK_CHECK(floats_close(n0[k], n1[k], n_tol));
                }
            }
        }
    }
    return 0;
}

// A small texture tiled twice: every texel of the tile must match the same
// texel one and two tiles away, including across the zero seam.
static int seams_tile_grid_repeats_twice(void)
{
    struct sandstone_params cfg = seam_config();
    enum { NX = 8, NY = 8 };
    int ix, iy, copy;
    for (ix = 0; ix < NX; ++ix) {
        for (iy = 0; iy < NY; ++iy) {
            const float px = ix * SEAM_TX / NX - SEAM_TX * 0.5f;
            const float py = iy * SEAM_TY / NY - SEAM_TY * 0.5f;
            float h0, g0[3], n0[3];
            TASK_CHECK(sandstone_sample(&cfg, px, py, 0.25f, &h0, g0, NULL) == 0);
            surface_normal(g0, n0);
            for (copy = 1; copy <= 2; ++copy) {
                float h, g[3], n[3];
                TASK_CHECK(sandstone_sample(&cfg,
                    px + copy * SEAM_TX, py + copy * SEAM_TY, 0.25f,
                    &h, g, NULL) == 0);
                surface_normal(g, n);
                TASK_CHECK(h == h0);
                TASK_CHECK(g[0] == g0[0] && g[1] == g0[1] && g[2] == g0[2]);
                TASK_CHECK(n[0] == n0[0] && n[1] == n0[1] && n[2] == n0[2]);
            }
        }
    }
    return 0;
}

// Independent finite-difference normal/gradient check at seam-adjacent
// points on both sides of zero.
static int seams_finite_difference(void)
{
    struct sandstone_params cfg = seam_config();
    static const float points[][3] = {
        { SEAM_TX - 0.005f,  SEAM_TY - 0.005f,  0.3f},
        {-0.005f,           -0.005f,           0.3f},
        {-SEAM_TX + 0.005f, -SEAM_TY + 0.005f, 0.3f}
    };
    const float h = 1.0e-3f;
    const float tol = 2.0e-2f;
    int p, axis;
    for (p = 0; p < (int)(sizeof(points) / sizeof(points[0])); ++p) {
        const float x = points[p][0], y = points[p][1], z = points[p][2];
        float height, grad[3], fd[3];
        TASK_CHECK(sandstone_sample(&cfg, x, y, z, &height, grad, NULL) == 0);
        fd[0] = (material_height(&cfg, x + h, y, z)
               - material_height(&cfg, x - h, y, z)) / (2 * h);
        fd[1] = (material_height(&cfg, x, y + h, z)
               - material_height(&cfg, x, y - h, z)) / (2 * h);
        fd[2] = (material_height(&cfg, x, y, z + h)
               - material_height(&cfg, x, y, z - h)) / (2 * h);
        for (axis = 0; axis < 3; ++axis) {
            TASK_CHECK(isfinite(fd[axis]));
            TASK_CHECK(floats_close(grad[axis], fd[axis], tol));
        }
    }
    return 0;
}

// ===========================================================================
// registration
// ===========================================================================

const struct task_case task_cases[] = {
    {"gradient", "value_matches_scalar",   gradient_value_matches_scalar},
    {"gradient", "finite_difference",      gradient_finite_difference},
    {"gradient", "wrap_periodicity",       gradient_wrap_periodicity},
    {"gradient", "rejects_bad_wrap",       gradient_rejects_bad_wrap},
    {"gradient", "null_outputs",           gradient_null_outputs},
    {"warp",     "identity_without_warp",  warp_identity_without_warp},
    {"warp",     "jacobian_direct",        warp_jacobian_direct},
    {"warp",     "gradient_finite_difference", warp_gradient_finite_difference},
    {"warp",     "invalid_params_no_write", warp_invalid_params_no_write},
    {"seams",    "exact_period_repeat",    seams_exact_period_repeat},
    {"seams",    "generic_period_tight",   seams_generic_period_tight},
    {"seams",    "tile_grid_repeats_twice", seams_tile_grid_repeats_twice},
    {"seams",    "finite_difference",      seams_finite_difference},
};

const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
