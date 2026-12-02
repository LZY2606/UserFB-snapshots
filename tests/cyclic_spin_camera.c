/*
 * tests/cyclic_spin_camera.c - regression cases for the closed-loop spin
 * camera sampler in gemsiii/cyclic_spin_camera.c.  Registered through
 * task_cases/task_case_count; task_review/driver.c supplies main().
 */
#include "task_review/check.h"
#include "../gemsiii/cyclic_spin_camera.h"

#include <math.h>
#include <stddef.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

/* the historical open-ended slerp keeps its own convention; declare it the
 * same way task_baseline/baseline.c does */
typedef struct { double w, x, y, z; } SpinQuaternion;
extern void slerp(double alpha, SpinQuaternion *a, SpinQuaternion *b,
                  SpinQuaternion *q, int spin);

/* ------------------------------------------------------------------ */
/* local helpers                                                       */

static CSCQuat t_qmul(CSCQuat a, CSCQuat b)
{
    CSCQuat r;
    r.w = a.w*b.w - a.x*b.x - a.y*b.y - a.z*b.z;
    r.x = a.w*b.x + a.x*b.w + a.y*b.z - a.z*b.y;
    r.y = a.w*b.y - a.x*b.z + a.y*b.w + a.z*b.x;
    r.z = a.w*b.z + a.x*b.y - a.y*b.x + a.z*b.w;
    return r;
}

static CSCQuat t_qconj(CSCQuat q)
{
    CSCQuat r = { q.w, -q.x, -q.y, -q.z };
    return r;
}

static CSCQuat t_qcanon(CSCQuat q)
{
    if (q.w < 0.0 ||
        (q.w == 0.0 && (q.x < 0.0 ||
        (q.x == 0.0 && (q.y < 0.0 ||
        (q.y == 0.0 && q.z < 0.0)))))) {
        q.w = -q.w; q.x = -q.x; q.y = -q.y; q.z = -q.z;
    }
    return q;
}

static CSCQuat t_axis_angle(CSCVec3 a, double ang)
{
    double n = sqrt(a.x*a.x + a.y*a.y + a.z*a.z);
    double s = sin(0.5*ang)/n;
    CSCQuat q;
    q.w = cos(0.5*ang);
    q.x = s*a.x; q.y = s*a.y; q.z = s*a.z;
    return q;
}

/* principal rotation vector of a quaternion (independent re-computation) */
static CSCVec3 t_qlog(CSCQuat q)
{
    double s, scale;
    CSCVec3 r = { 0.0, 0.0, 0.0 };
    q = t_qcanon(q);
    s = sqrt(q.x*q.x + q.y*q.y + q.z*q.z);
    if (s == 0.0)
        return r;
    scale = (s < 1e-12) ? 2.0/q.w : 2.0*atan2(s, q.w)/s;
    r.x = scale*q.x; r.y = scale*q.y; r.z = scale*q.z;
    return r;
}

/* max |component| difference after canonicalization */
static double t_qdist(CSCQuat a, CSCQuat b)
{
    double d, m;
    a = t_qcanon(a); b = t_qcanon(b);
    m = fabs(a.w - b.w);
    d = fabs(a.x - b.x); if (d > m) m = d;
    d = fabs(a.y - b.y); if (d > m) m = d;
    d = fabs(a.z - b.z); if (d > m) m = d;
    return m;
}

static void t_quat_to_mat(CSCQuat q, double m[3][3])
{
    double x = q.x, y = q.y, z = q.z, w = q.w;
    m[0][0] = 1.0 - 2.0*(y*y + z*z);
    m[0][1] = 2.0*(x*y - w*z);
    m[0][2] = 2.0*(x*z + w*y);
    m[1][0] = 2.0*(x*y + w*z);
    m[1][1] = 1.0 - 2.0*(x*x + z*z);
    m[1][2] = 2.0*(y*z - w*x);
    m[2][0] = 2.0*(x*z - w*y);
    m[2][1] = 2.0*(y*z + w*x);
    m[2][2] = 1.0 - 2.0*(x*x + y*y);
}

/* world angular velocity from rotation matrices: vee(dR * R^T) */
static CSCVec3 t_mat_omega(const double dR[3][3], const double R[3][3])
{
    double m[3][3];
    CSCVec3 w;
    int i, j, k;
    for (i = 0; i < 3; ++i)
        for (j = 0; j < 3; ++j) {
            double s = 0.0;
            for (k = 0; k < 3; ++k)
                s += dR[i][k]*R[j][k];
            m[i][j] = s;
        }
    w.x = 0.5*(m[2][1] - m[1][2]);
    w.y = 0.5*(m[0][2] - m[2][0]);
    w.z = 0.5*(m[1][0] - m[0][1]);
    return w;
}

static double t_vdist(CSCVec3 a, CSCVec3 b)
{
    double dx = a.x - b.x, dy = a.y - b.y, dz = a.z - b.z;
    return sqrt(dx*dx + dy*dy + dz*dz);
}

/* one-sided world angular velocities at t from rotation-matrix differences */
static void t_fd_omega(const CSCTrack *tr, double t, double h,
                       CSCVec3 *left, CSCVec3 *right, CSCVec3 *central)
{
    CSCQuat qm, q0, qp;
    double Rm[3][3], R0[3][3], Rp[3][3], dl[3][3], dr[3][3], dc[3][3];
    int i, j;
    csc_sample(tr, t - h, &qm, NULL);
    csc_sample(tr, t,     &q0, NULL);
    csc_sample(tr, t + h, &qp, NULL);
    t_quat_to_mat(qm, Rm);
    t_quat_to_mat(q0, R0);
    t_quat_to_mat(qp, Rp);
    for (i = 0; i < 3; ++i)
        for (j = 0; j < 3; ++j) {
            dl[i][j] = (R0[i][j] - Rm[i][j])/h;
            dr[i][j] = (Rp[i][j] - R0[i][j])/h;
            dc[i][j] = (Rp[i][j] - Rm[i][j])/(2.0*h);
        }
    *left    = t_mat_omega(dl, R0);
    *right   = t_mat_omega(dr, R0);
    *central = t_mat_omega(dc, R0);
}

/* mixed-axis key set shared by the normal/compatibility cases */
static void t_mixed_keys(CSCQuat k[4])
{
    k[0].w = 1.0; k[0].x = 0.0; k[0].y = 0.0; k[0].z = 0.0;
    k[1] = t_axis_angle((CSCVec3){ 1.0, 0.0, 0.0 }, 1.1);
    k[2] = t_qmul(t_axis_angle((CSCVec3){ 0.0, 1.0, 0.0 }, 0.8), k[1]);
    k[3] = t_qmul(t_axis_angle((CSCVec3){ 0.0, 0.0, 1.0 }, 1.3), k[2]);
}

/* ------------------------------------------------------------------ */
/* normal group                                                        */

/* single axis: uniform angular velocity everywhere, closure point included,
 * and exact pose for any query direction (stateless sampling) */
static int normal_uniform_spin_single_axis(void)
{
    CSCQuat keys[4] = { {1,0,0,0}, {1,0,0,0}, {1,0,0,0}, {1,0,0,0} };
    double times[4] = { 0.0, 1.0, 2.0, 3.0 };
    int spins[4] = { 2, 2, 2, 2 };
    double probe[9] = { 0.0, 0.3, 1.0, 1.5, 2.75, 3.999999, -0.25, -4.0, 100.25 };
    CSCTrack tr;
    size_t k;

    TASK_CHECK(csc_init(&tr, 4, times, keys, spins, 4.0,
                        (CSCVec3){ 0.0, 0.0, 2.0 }) == CSC_OK);
    for (k = 0; k < sizeof(probe)/sizeof(probe[0]); ++k) {
        double t = probe[k];
        double tw = t - 4.0*floor(t/4.0);
        double th = 4.0*M_PI*tw;   /* 2 turns per unit time, unwrapped */
        CSCQuat expect, q;
        CSCVec3 w;
        expect.w = cos(0.5*th); expect.x = 0.0; expect.y = 0.0;
        expect.z = sin(0.5*th);
        csc_sample(&tr, t, &q, &w);
        TASK_CHECK(t_qdist(q, expect) < 1e-12);
        TASK_CHECK(fabs(w.x) < 1e-9 && fabs(w.y) < 1e-9);
        TASK_CHECK(fabs(w.z - 4.0*M_PI) < 1e-9);
    }
    csc_free(&tr);
    return 0;
}

/* single axis: net turns observable from the angular velocity, exact joint
 * rates (arithmetic mean of segment averages), poses pass through the keys */
static int normal_net_turns_and_joint_rates(void)
{
    CSCQuat keys[4] = { {1,0,0,0}, {1,0,0,0}, {1,0,0,0}, {1,0,0,0} };
    double times[4] = { 0.0, 1.0, 2.0, 3.0 };
    int spins[4] = { 1, 2, -1, 0 };          /* net: 2 full turns */
    double expect_rate[4] = { M_PI, 3.0*M_PI, M_PI, -M_PI };
    const long N = 20000;
    CSCTrack tr;
    long k;
    double h, integral;
    int i;

    TASK_CHECK(csc_init(&tr, 4, times, keys, spins, 4.0,
                        (CSCVec3){ 0.0, 0.0, 1.0 }) == CSC_OK);
    for (i = 0; i <= 4; ++i) {
        CSCQuat q;
        CSCVec3 w;
        csc_sample(&tr, (double)i, &q, &w);
        TASK_CHECK(t_qdist(q, keys[0]) < 1e-12);
        if (i < 4)
            TASK_CHECK(fabs(w.z - expect_rate[i]) < 1e-12);
    }
    /* net turns = integral of the returned world angular velocity */
    h = 4.0/(double)N;
    integral = 0.0;
    for (k = 0; k < N; ++k) {
        CSCVec3 w;
        csc_sample(&tr, (double)k*h, NULL, &w);
        integral += w.z*h;
    }
    TASK_CHECK(fabs(integral - 4.0*M_PI) < 1e-4);
    csc_free(&tr);
    return 0;
}

/* mixed axes: actual pose differs from the zero-spin baseline exactly by the
 * segment's world-axis rotation; joint world angular velocity is continuous,
 * cross-checked with rotation-matrix finite differences on both sides */
static int normal_mixed_axis_baseline_diff(void)
{
    CSCQuat keys[4];
    double times[4] = { 0.0, 1.5, 2.5, 4.0 };
    double durs[4] = { 1.5, 1.0, 1.5, 1.0 };
    int spins_a[4] = { 1, -1, 2, 0 };
    int spins_0[4] = { 0, 0, 0, 0 };
    double us[3] = { 0.2, 0.5, 0.8 };
    CSCVec3 ax[4];
    CSCTrack ta, tb;
    int i, j;

    t_mixed_keys(keys);
    TASK_CHECK(csc_init(&ta, 4, times, keys, spins_a, 5.0,
                        (CSCVec3){ 0.0, 0.0, 1.0 }) == CSC_OK);
    TASK_CHECK(csc_init(&tb, 4, times, keys, spins_0, 5.0,
                        (CSCVec3){ 0.0, 0.0, 1.0 }) == CSC_OK);

    /* segment world axes from an independent principal-log computation */
    for (i = 0; i < 4; ++i) {
        CSCVec3 rho = t_qlog(t_qmul(keys[(i + 1) % 4], t_qconj(keys[i])));
        double th = sqrt(rho.x*rho.x + rho.y*rho.y + rho.z*rho.z);
        ax[i].x = rho.x/th; ax[i].y = rho.y/th; ax[i].z = rho.z/th;
    }

    /* pose difference qA * qB^-1 == axis-angle(a_i, smoothstep(u)*2*pi*s_i)
     * (adjacent axes differ, so every joint spin rate is zero) */
    for (i = 0; i < 4; ++i)
        for (j = 0; j < 3; ++j) {
            double u = us[j];
            double ss = -2.0*u*u*u + 3.0*u*u;
            CSCQuat qa, qb, diff, expect;
            csc_sample(&ta, times[i] + u*durs[i], &qa, NULL);
            csc_sample(&tb, times[i] + u*durs[i], &qb, NULL);
            diff = t_qmul(qa, t_qconj(qb));
            expect = t_axis_angle(ax[i], ss*2.0*M_PI*(double)spins_a[i]);
            TASK_CHECK(t_qdist(diff, expect) < 1e-12);
        }

    /* baseline passes through the real key poses */
    for (i = 0; i < 4; ++i) {
        CSCQuat q;
        csc_sample(&ta, times[i], &q, NULL);
        TASK_CHECK(t_qdist(q, keys[i]) < 1e-12);
    }

    /* joint velocities: matrix finite differences on both sides of every
     * joint, for the spinning track and for the zero-spin baseline */
    for (i = 0; i < 4; ++i) {
        const CSCTrack *trk[2] = { &ta, &tb };
        for (j = 0; j < 2; ++j) {
            CSCVec3 wl, wr, wc, wa;
            CSCQuat q;
            t_fd_omega(trk[j], times[i], 1e-6, &wl, &wr, &wc);
            csc_sample(trk[j], times[i], &q, &wa);
            TASK_CHECK(t_vdist(wl, wr) < 1e-3);
            TASK_CHECK(t_vdist(wc, wa) < 1e-3);
        }
    }
    csc_free(&ta);
    csc_free(&tb);
    return 0;
}

/* ------------------------------------------------------------------ */
/* boundary group                                                      */

/* near-coincident endpoints: the caller axis takes over and the full turn
 * does NOT vanish; the loop closes with continuous world angular velocity */
static int boundary_near_coincident_fallback(void)
{
    CSCQuat keys[2];
    double times[2] = { 0.0, 1.0 };
    int spins[2] = { 1, 0 };
    CSCTrack tr;
    CSCQuat q;
    CSCVec3 w, wa, wb;

    keys[0].w = 1.0; keys[0].x = 0.0; keys[0].y = 0.0; keys[0].z = 0.0;
    keys[1] = t_axis_angle((CSCVec3){ 1.0, 0.0, 0.0 }, 1e-8);

    TASK_CHECK(csc_init(&tr, 2, times, keys, spins, 2.0,
                        (CSCVec3){ 0.0, 0.0, 1.0 }) == CSC_OK);

    /* mid-segment: half of the extra turn is present (plain slerp would
     * have collapsed it) */
    csc_sample(&tr, 0.5, &q, &w);
    TASK_CHECK(fabs(q.w) < 1e-6);
    TASK_CHECK(fabs(fabs(q.z) - 1.0) < 1e-6);
    TASK_CHECK(fabs(w.z - 2.5*M_PI) < 1e-6);

    /* B(t) still passes through both real endpoints */
    csc_sample(&tr, 0.0, &q, NULL);
    TASK_CHECK(t_qdist(q, keys[0]) < 1e-12);
    csc_sample(&tr, 1.0, &q, NULL);
    TASK_CHECK(t_qdist(q, keys[1]) < 1e-12);

    /* continuous world angular velocity across the closure point ... */
    csc_sample(&tr, -1e-8, NULL, &wa);
    csc_sample(&tr,  1e-8, NULL, &wb);
    TASK_CHECK(t_vdist(wa, wb) < 1e-5);
    /* ... and across the interior joint */
    csc_sample(&tr, 1.0 - 1e-8, NULL, &wa);
    csc_sample(&tr, 1.0 + 1e-8, NULL, &wb);
    TASK_CHECK(t_vdist(wa, wb) < 1e-5);

    csc_free(&tr);
    return 0;
}

/* principal angle near pi is reported as ambiguous; malformed inputs are
 * rejected as argument errors */
static int boundary_ambiguity_and_arguments(void)
{
    double times[2] = { 0.0, 1.0 };
    double bad_times[2] = { 1.0, 1.0 };
    int spins[2] = { 0, 0 };
    CSCQuat k_pi[2]   = { {1,0,0,0}, {0,1,0,0} };
    CSCQuat k_near[2], k_ok[2], k_zero[2];
    CSCVec3 zaxis = { 0.0, 0.0, 1.0 };
    CSCVec3 zero3 = { 0.0, 0.0, 0.0 };
    CSCTrack tr;

    k_near[0] = k_pi[0];
    k_near[1] = t_axis_angle((CSCVec3){ 1.0, 0.0, 0.0 }, M_PI - 5e-7);
    k_ok[0] = k_pi[0];
    k_ok[1] = t_axis_angle((CSCVec3){ 1.0, 0.0, 0.0 }, M_PI - 2e-6);
    k_zero[0] = k_pi[0];
    k_zero[1].w = 0.0; k_zero[1].x = 0.0; k_zero[1].y = 0.0; k_zero[1].z = 0.0;

    TASK_CHECK(csc_init(&tr, 2, times, k_pi, spins, 2.0, zaxis)
               == CSC_ERR_AMBIGUOUS_AXIS);
    TASK_CHECK(csc_init(&tr, 2, times, k_near, spins, 2.0, zaxis)
               == CSC_ERR_AMBIGUOUS_AXIS);
    TASK_CHECK(csc_init(&tr, 2, times, k_ok, spins, 2.0, zaxis) == CSC_OK);
    csc_free(&tr);

    TASK_CHECK(csc_init(&tr, 1, times, k_ok, spins, 2.0, zaxis)
               == CSC_ERR_ARGUMENT);
    TASK_CHECK(csc_init(&tr, 2, bad_times, k_ok, spins, 2.0, zaxis)
               == CSC_ERR_ARGUMENT);
    TASK_CHECK(csc_init(&tr, 2, times, k_ok, spins, 1.0, zaxis)
               == CSC_ERR_ARGUMENT);
    TASK_CHECK(csc_init(&tr, 2, times, k_ok, spins, 2.0, zero3)
               == CSC_ERR_ARGUMENT);
    TASK_CHECK(csc_init(&tr, 2, times, k_zero, spins, 2.0, zaxis)
               == CSC_ERR_ARGUMENT);
    return 0;
}

/* ------------------------------------------------------------------ */
/* compatibility group                                                 */

/* the open-ended Graphics Gems slerp keeps its historical convention */
static int compatibility_open_slerp_convention(void)
{
    SpinQuaternion a = { 1.0, 0.0, 0.0, 0.0 };
    SpinQuaternion b = { cos(M_PI/4.0), 0.0, 0.0, sin(M_PI/4.0) };
    SpinQuaternion r;

    slerp(0.5, &a, &b, &r, 0);
    TASK_CHECK(fabs(r.w - cos(M_PI/8.0)) < 1e-12);
    TASK_CHECK(fabs(r.z - sin(M_PI/8.0)) < 1e-12);
    TASK_CHECK(fabs(r.x) < 1e-12 && fabs(r.y) < 1e-12);

    /* spin=1 sweeps theta + pi: midpoint lands at 5*pi/8 about z */
    slerp(0.5, &a, &b, &r, 1);
    TASK_CHECK(fabs(r.w - cos(5.0*M_PI/8.0)) < 1e-12);
    TASK_CHECK(fabs(r.z - sin(5.0*M_PI/8.0)) < 1e-12);
    return 0;
}

/* negating any input quaternion leaves poses and world angular velocities
 * bit-for-bit identical */
static int compatibility_negated_inputs_same_output(void)
{
    CSCQuat keys[4];
    double times[4] = { 0.0, 1.5, 2.5, 4.0 };
    int spins[4] = { 1, -1, 2, 0 };
    double probe[6] = { 0.4, 1.7, 2.5, 3.3, 4.9, -0.6 };
    CSCTrack ref;
    int k;
    size_t p;

    t_mixed_keys(keys);
    TASK_CHECK(csc_init(&ref, 4, times, keys, spins, 5.0,
                        (CSCVec3){ 0.0, 0.0, 1.0 }) == CSC_OK);
    for (k = -1; k < 4; ++k) {   /* k == -1: negate every key at once */
        CSCQuat alt[4];
        CSCTrack tr;
        int i;
        for (i = 0; i < 4; ++i)
            alt[i] = keys[i];
        if (k < 0) {
            for (i = 0; i < 4; ++i) {
                alt[i].w = -alt[i].w; alt[i].x = -alt[i].x;
                alt[i].y = -alt[i].y; alt[i].z = -alt[i].z;
            }
        } else {
            alt[k].w = -alt[k].w; alt[k].x = -alt[k].x;
            alt[k].y = -alt[k].y; alt[k].z = -alt[k].z;
        }
        TASK_CHECK(csc_init(&tr, 4, times, alt, spins, 5.0,
                            (CSCVec3){ 0.0, 0.0, 1.0 }) == CSC_OK);
        for (p = 0; p < sizeof(probe)/sizeof(probe[0]); ++p) {
            CSCQuat q0, q1;
            CSCVec3 w0, w1;
            csc_sample(&ref, probe[p], &q0, &w0);
            csc_sample(&tr,  probe[p], &q1, &w1);
            TASK_CHECK(t_qdist(q0, q1) < 1e-14);
            TASK_CHECK(t_vdist(w0, w1) < 1e-14);
        }
        csc_free(&tr);
    }
    csc_free(&ref);
    return 0;
}

/* ------------------------------------------------------------------ */

const struct task_case task_cases[] = {
    { "normal", "uniform_spin_single_axis", normal_uniform_spin_single_axis },
    { "normal", "net_turns_and_joint_rates", normal_net_turns_and_joint_rates },
    { "normal", "mixed_axis_baseline_diff", normal_mixed_axis_baseline_diff },
    { "boundary", "near_coincident_fallback", boundary_near_coincident_fallback },
    { "boundary", "ambiguity_and_arguments", boundary_ambiguity_and_arguments },
    { "compatibility", "open_slerp_convention", compatibility_open_slerp_convention },
    { "compatibility", "negated_inputs_same_output", compatibility_negated_inputs_same_output },
};
const size_t task_case_count = sizeof(task_cases)/sizeof(task_cases[0]);
