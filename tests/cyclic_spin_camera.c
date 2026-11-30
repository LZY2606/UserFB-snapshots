/*
 * tests/cyclic_spin_camera.c
 *
 * Regression cases for the closed-loop cyclic spin camera.  The review
 * driver (task_review/driver.c) supplies main() and walks task_cases;
 * the build wrapper (task_review/bin/cc) links that driver in for this
 * target, so this file writes no main of its own.  This file only
 * registers normal / boundary / compatibility groups and expresses every
 * assertion through TASK_CHECK.
 */
#include "../task_review/check.h"
#include "../gemsiii/cyclic_spin_camera.h"

#include <math.h>
#include <stddef.h>
#include <stdio.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

/* ----------------------------- test helpers ----------------------------- */

static const double POSE_TOL = 1.0e-8;
static const double VEC_TOL  = 1.0e-5;

static CscQuat q_axis_angle(const double axis[3], double angle) {
    double n = sqrt(axis[0]*axis[0] + axis[1]*axis[1] + axis[2]*axis[2]);
    double u[3] = { axis[0]/n, axis[1]/n, axis[2]/n };
    double h = 0.5*angle, s = sin(h);
    CscQuat q = { cos(h), u[0]*s, u[1]*s, u[2]*s };
    return q;
}

static void q_to_matrix(const CscQuat *q, double m[3][3]) {
    double w = q->w, x = q->x, y = q->y, z = q->z;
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

static void mat_mul(const double a[3][3], const double b[3][3],
                    double r[3][3]) {
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j)
            r[i][j] = a[i][0]*b[0][j] + a[i][1]*b[1][j] +
                      a[i][2]*b[2][j];
}

static void mat_transpose(const double a[3][3], double r[3][3]) {
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j)
            r[j][i] = a[i][j];
}

static void mat_vec(const double m[3][3], const double v[3], double r[3]) {
    for (int i = 0; i < 3; ++i)
        r[i] = m[i][0]*v[0] + m[i][1]*v[1] + m[i][2]*v[2];
}

/*
 * One-sided second-order (three point) angular velocity stencil.
 * A plain one-sided difference is only O(h); on a C1 joint its O(h)
 * truncation term dominates and would mimic a velocity jump, so the
 * joint checks use the O(h^2) form instead.
 *   right = 0: points at t0, t0-h, t0-2h
 *   right = 1: points at t0, t0+h, t0+2h
 */
static void side_omega(const double r0[3][3], const double r1[3][3],
                       const double r2[3][3], int right, double h,
                       double w[3]) {
    double d[3][3], r0t[3][3], sk[3][3];
    mat_transpose(r0, r0t);
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j)
            d[i][j] = right
                ? (-3.0*r0[i][j] + 4.0*r1[i][j] - r2[i][j]) / (2.0*h)
                : ( 3.0*r0[i][j] - 4.0*r1[i][j] + r2[i][j]) / (2.0*h);
    mat_mul(d, r0t, sk);
    w[0] = 0.5*(sk[2][1] - sk[1][2]);
    w[1] = 0.5*(sk[0][2] - sk[2][0]);
    w[2] = 0.5*(sk[1][0] - sk[0][1]);
}

/* signed angle of rotation matrix m around unit axis a */
static double angle_about_axis(const double m[3][3], const double a[3]) {
    double v[3];
    if (fabs(a[0]) < 0.9) v[0] = 1.0, v[1] = 0.0, v[2] = 0.0;
    else v[0] = 0.0, v[1] = 1.0, v[2] = 0.0;
    double proj = v[0]*a[0] + v[1]*a[1] + v[2]*a[2];
    v[0] -= proj*a[0]; v[1] -= proj*a[1]; v[2] -= proj*a[2];
    double ln = sqrt(v[0]*v[0] + v[1]*v[1] + v[2]*v[2]);
    v[0] /= ln; v[1] /= ln; v[2] /= ln;
    double mv[3];
    mat_vec(m, v, mv);
    double cross[3] = {
        v[1]*mv[2] - v[2]*mv[1],
        v[2]*mv[0] - v[0]*mv[2],
        v[0]*mv[1] - v[1]*mv[0]
    };
    double dot = v[0]*mv[0] + v[1]*mv[1] + v[2]*mv[2];
    return atan2(a[0]*cross[0] + a[1]*cross[1] + a[2]*cross[2], dot);
}

static double quat_dist(CscQuat a, CscQuat b) {
    double d = a.w*b.w + a.x*b.x + a.y*b.y + a.z*b.z;
    return 1.0 - fabs(d);
}

static double vec_dist(const double a[3], const double b[3]) {
    double s = 0.0;
    for (int i = 0; i < 3; ++i) {
        double d = a[i] - b[i];
        s += d*d;
    }
    return sqrt(s);
}

static double vec_norm(const double a[3]) {
    return sqrt(a[0]*a[0] + a[1]*a[1] + a[2]*a[2]);
}

/* Build a curve; *ok is cleared (and NULL returned) on any failure so
 * the calling int test case can assert through TASK_CHECK. */
static CscCurve *build_checked(const CscKey *keys, size_t n, double period,
                               const int *spins, const double axes[][3],
                               int *ok) {
    int err = -1;
    CscCurve *c = csc_curve_build(keys, n, period, spins, axes, &err);
    if (!c || err != CSC_OK) {
        *ok = 0;
        return NULL;
    }
    return c;
}

/* --------------------------- normal group cases -------------------------- */

/*
 * One world axis, identical end poses, one extra turn per segment:
 * the spin must stay uniform everywhere, including the closing joint,
 * and the integrated rate must recover the signed turn count.
 */
static int run_single_axis_uniform(void) {
    CscKey keys[2] = {
        { 0.0, { 1.0, 0.0, 0.0, 0.0 } },
        { 1.0, { 1.0, 0.0, 0.0, 0.0 } }
    };
    int spins[2] = { 1, 1 };
    double axes[2][3] = { { 0.0, 0.0, 1.0 }, { 0.0, 0.0, 1.0 } };
    int ok1 = 1;
    CscCurve *c = build_checked(keys, 2, 2.0, spins, axes, &ok1);
    TASK_CHECK(ok1);

    const int N = 200;
    double lo = 1.0e9, hi = -1.0e9, integral = 0.0;
    double dt = 2.0 / N;
    for (int k = 0; k < N; ++k) {
        double t = (k + 0.5) * dt;
        CscQuat q;
        double w[3];
        csc_sample(c, t, &q, w);
        TASK_CHECK(fabs(w[0]) < VEC_TOL);
        TASK_CHECK(fabs(w[1]) < VEC_TOL);
        TASK_CHECK(w[2] > 0.0);
        if (w[2] < lo) lo = w[2];
        if (w[2] > hi) hi = w[2];
        integral += w[2] * dt;
    }
    /* uniform: constant 2*pi rad/s over both segments */
    TASK_CHECK(hi - lo < VEC_TOL);
    TASK_CHECK(fabs(lo - 2.0*M_PI) < VEC_TOL);
    /* net turns: two signed turns over the period */
    TASK_CHECK(fabs(integral - 4.0*M_PI) < 1.0e-3);

    /* the full-turn poses look like identity at the key frames */
    for (int k = 0; k < 2; ++k) {
        CscQuat q;
        csc_sample(c, keys[k].t, &q, NULL);
        TASK_CHECK(quat_dist(q, keys[k].q) < POSE_TOL);
    }
    csc_curve_free(c);
    return 0;
}

/*
 * Several key frames, all about one world axis, mixed spin signs.
 * The extra angle on each segment must unwrap from 0 to the signed
 * 2*pi*spin value when compared against the zero-spin baseline.
 */
static int run_single_axis_unwrapped_angles(void) {
    static const double z[3] = { 0.0, 0.0, 1.0 };
    CscKey keys[3] = {
        { 0.0, q_axis_angle(z, 0.3) },
        { 1.0, q_axis_angle(z, 1.2) },
        { 2.0, q_axis_angle(z, 2.0) }
    };
    int spins[3] = { 1, -1, 0 };
    double axes[3][3] = { { 0,0,1 }, { 0,0,1 }, { 0,0,1 } };
    int ok1 = 1, ok2 = 1;
    CscCurve *c = build_checked(keys, 3, 3.0, spins, axes, &ok1);
    TASK_CHECK(ok1);
    int zero_spins[3] = { 0, 0, 0 };
    CscCurve *base = build_checked(keys, 3, 3.0, zero_spins, axes, &ok2);
    TASK_CHECK(ok2);

    double expected_end[3] = { 2.0*M_PI, -2.0*M_PI, 0.0 };
    for (int seg = 0; seg < 3; ++seg) {
        double t0 = keys[seg].t;
        double t1 = (seg < 2) ? keys[seg+1].t : 3.0;
        double prev = 0.0, start_beta = 0.0, end_beta = 0.0;
        for (int k = 0; k <= 40; ++k) {
            double t = t0 + (t1 - t0)*k/40.0;
            CscQuat q, b;
            csc_sample(c, t, &q, NULL);
            csc_sample(base, t, &b, NULL);
            double rq[3][3], rb[3][3], rbt[3][3], m[3][3];
            q_to_matrix(&q, rq);
            q_to_matrix(&b, rb);
            mat_transpose(rb, rbt);
            mat_mul(rq, rbt, m);               /* R_Q R_B^T = R(a, phi) */
            double beta = angle_about_axis(m, z);
            if (k > 0) {
                while (beta - prev > M_PI) beta -= 2.0*M_PI;
                while (beta - prev < -M_PI) beta += 2.0*M_PI;
            }
            prev = beta;
            if (k == 0) start_beta = beta;
            if (k == 40) end_beta = beta;
        }
        TASK_CHECK(fabs(start_beta) < 1.0e-7);
        TASK_CHECK(fabs(end_beta - expected_end[seg]) < 1.0e-6);
    }

    /* zero-spin baseline loops through every real key frame */
    for (int k = 0; k < 3; ++k) {
        CscQuat b;
        csc_sample(base, keys[k].t, &b, NULL);
        TASK_CHECK(quat_dist(b, keys[k].q) < POSE_TOL);
        CscQuat q;
        csc_sample(c, keys[k].t, &q, NULL);
        TASK_CHECK(quat_dist(q, keys[k].q) < POSE_TOL);
    }
    csc_curve_free(c);
    csc_curve_free(base);
    return 0;
}

/*
 * Mixed world axes: the pose must equal a left multiplication of the
 * zero-spin baseline by a rotation about the segment world axis, and
 * the velocities on the two sides of every joint must agree when
 * estimated by differencing rotation matrices.
 */
static int run_mixed_axes_convention_and_joints(void) {
    static const double x[3] = { 1, 0, 0 };
    static const double y[3] = { 0, 1, 0 };
    CscKey keys[3] = {
        { 0.0, { 1.0, 0.0, 0.0, 0.0 } },
        { 1.0, q_axis_angle(x, 0.7) },
        { 2.0, q_axis_angle(y, 0.5) }
    };
    int spins[3] = { 1, 0, 2 };
    double axes[3][3] = { {1,0,0}, {0,1,0}, {0,0,1} };
    int ok1 = 1, ok2 = 1;
    CscCurve *c = build_checked(keys, 3, 3.0, spins, axes, &ok1);
    TASK_CHECK(ok1);
    int zero_spins[3] = { 0, 0, 0 };
    CscCurve *base = build_checked(keys, 3, 3.0, zero_spins, axes, &ok2);
    TASK_CHECK(ok2);

    /* the convention axes are the principal world axes the implementation
     * actually picks from each segment's real endpoints */
    double seg_axis[3][3];
    for (int seg = 0; seg < 3; ++seg)
        csc_segment_axis(c, (size_t)seg, seg_axis[seg]);
    TASK_CHECK(vec_dist(seg_axis[0], x) < 1.0e-12);
    for (int seg = 0; seg < 3; ++seg) {
        double t0 = keys[seg].t;
        double t1 = (seg < 2) ? keys[seg+1].t : 3.0;
        double prev = 0.0;
        for (int k = 0; k <= 50; ++k) {
            double t = t0 + (t1 - t0)*k/50.0;
            CscQuat q, b;
            csc_sample(c, t, &q, NULL);
            csc_sample(base, t, &b, NULL);
            double rq[3][3], rb[3][3], rbt[3][3], m[3][3];
            q_to_matrix(&q, rq);
            q_to_matrix(&b, rb);
            mat_transpose(rb, rbt);
            mat_mul(rq, rbt, m);

            /* the leftover rotation leaves the segment world axis fixed */
            double turned[3];
            mat_vec(m, seg_axis[seg], turned);
            TASK_CHECK(vec_dist(turned, seg_axis[seg]) < 1.0e-6);

            double beta = angle_about_axis(m, seg_axis[seg]);
            if (k > 0) {
                while (beta - prev > M_PI) beta -= 2.0*M_PI;
                while (beta - prev < -M_PI) beta += 2.0*M_PI;
            }
            prev = beta;
            if (k == 0) TASK_CHECK(fabs(beta) < 1.0e-7);
            if (k == 50) {
                double want = 2.0*M_PI*spins[seg];
                double d = beta - want;
                while (d > M_PI) d -= 2.0*M_PI;
                while (d < -M_PI) d += 2.0*M_PI;
                TASK_CHECK(fabs(d) < 1.0e-6);
            }
        }
    }

    /* joint velocities: one-sided O(h^2) matrix stencils from both sides */
    const double h = 1.0e-4;
    for (int j = 0; j < 3; ++j) {
        double tj = keys[j].t;
        CscQuat qm2, qm1, q0, qp1, qp2;
        csc_sample(c, tj - 2.0*h, &qm2, NULL);
        csc_sample(c, tj - h,       &qm1, NULL);
        csc_sample(c, tj,           &q0, NULL);
        csc_sample(c, tj + h,       &qp1, NULL);
        csc_sample(c, tj + 2.0*h,   &qp2, NULL);
        double rm2[3][3], rm1[3][3], r0[3][3], rp1[3][3], rp2[3][3];
        q_to_matrix(&qm2, rm2);
        q_to_matrix(&qm1, rm1);
        q_to_matrix(&q0, r0);
        q_to_matrix(&qp1, rp1);
        q_to_matrix(&qp2, rp2);
        double wL[3], wR[3], wj[3];
        side_omega(r0, rm1, rm2, 0, h, wL);
        side_omega(r0, rp1, rp2, 1, h, wR);
        csc_key_omega(c, (size_t)j, wj);
        TASK_CHECK(vec_dist(wL, wR) < 5.0e-5);
        TASK_CHECK(vec_dist(wL, wj) < 5.0e-5);
        TASK_CHECK(vec_dist(wR, wj) < 5.0e-5);
    }
    csc_curve_free(c);
    csc_curve_free(base);
    return 0;
}

/* -------------------------- boundary group cases ------------------------- */

/*
 * Principal angle at or below 1e-6 rad: the caller supplied nonzero
 * world axis must be used instead of an ill-defined principal axis.
 */
static int run_near_coincident_fallback_axis(void) {
    static const double x[3] = { 1.0, 0.0, 0.0 };
    CscKey keys[2] = {
        { 0.0, { 1.0, 0.0, 0.0, 0.0 } },
        { 1.0, q_axis_angle(x, 5.0e-7) }
    };
    int spins[2] = { 1, 1 };
    double axes[2][3] = { {1,0,0}, {1,0,0} };
    int ok1 = 1, ok2 = 1;
    CscCurve *c = build_checked(keys, 2, 2.0, spins, axes, &ok1);
    TASK_CHECK(ok1);
    int zero_spins[2] = { 0, 0 };
    CscCurve *base = build_checked(keys, 2, 2.0, zero_spins, axes, &ok2);
    TASK_CHECK(ok2);

    for (int k = 1; k <= 20; ++k) {
        double t = k/20.0;
        CscQuat q, b;
        csc_sample(c, t, &q, NULL);
        csc_sample(base, t, &b, NULL);
        double rq[3][3], rb[3][3], rbt[3][3], m[3][3];
        q_to_matrix(&q, rq);
        q_to_matrix(&b, rb);
        mat_transpose(rb, rbt);
        mat_mul(rq, rbt, m);
        double turned[3];
        mat_vec(m, x, turned);
        TASK_CHECK(vec_dist(turned, x) < 1.0e-7);      /* spinning about x */
    }
    double w[3];
    csc_sample(c, 0.5, NULL, w);
    TASK_CHECK(fabs(w[0] - 2.0*M_PI) < VEC_TOL);      /* uniform about x */
    TASK_CHECK(fabs(w[1]) < VEC_TOL);
    TASK_CHECK(fabs(w[2]) < VEC_TOL);
    csc_curve_free(c);
    csc_curve_free(base);
    return 0;
}

/* Principal angle within 1e-6 rad of pi and other invalid inputs. */
static int run_rejected_inputs(void) {
    static const double x[3] = { 1.0, 0.0, 0.0 };
    int spins[2] = { 1, 1 };
    double good_axes[2][3] = { {1,0,0}, {1,0,0} };
    int err = 0;

    /* nearly antipodal: ambiguous oriented axis */
    CscKey near_pi[2] = {
        { 0.0, { 1.0, 0.0, 0.0, 0.0 } },
        { 1.0, q_axis_angle(x, M_PI - 1.0e-7) }
    };
    TASK_CHECK(csc_curve_build(near_pi, 2, 2.0, spins, good_axes,
                               &err) == NULL);
    TASK_CHECK(err == CSC_ERR_AMBIGUOUS_AXIS);

    /* exactly antipodal */
    CscKey exact_pi[2] = {
        { 0.0, { 1.0, 0.0, 0.0, 0.0 } },
        { 1.0, { 0.0, 1.0, 0.0, 0.0 } }
    };
    TASK_CHECK(csc_curve_build(exact_pi, 2, 2.0, spins, good_axes,
                               &err) == NULL);
    TASK_CHECK(err == CSC_ERR_AMBIGUOUS_AXIS);

    /* zero fallback axis */
    CscKey same[2] = {
        { 0.0, { 1.0, 0.0, 0.0, 0.0 } },
        { 1.0, { 1.0, 0.0, 0.0, 0.0 } }
    };
    double zero_axes[2][3] = { {0,0,0}, {1,0,0} };
    TASK_CHECK(csc_curve_build(same, 2, 2.0, spins, zero_axes,
                               &err) == NULL);
    TASK_CHECK(err == CSC_ERR_ZERO_AXIS);

    /* non-unit quaternion */
    CscKey bad_unit[2] = {
        { 0.0, { 1.0, 0.0, 0.0, 0.0 } },
        { 1.0, { 1.2, 0.0, 0.0, 0.0 } }
    };
    TASK_CHECK(csc_curve_build(bad_unit, 2, 2.0, spins, good_axes,
                               &err) == NULL);
    TASK_CHECK(err == CSC_ERR_NONUNIT);

    /* bad period and unsorted times */
    TASK_CHECK(csc_curve_build(same, 2, 1.0, spins, good_axes,
                               &err) == NULL);
    TASK_CHECK(err == CSC_ERR_INVALID);
    CscKey unsorted[2] = {
        { 1.0, { 1.0, 0.0, 0.0, 0.0 } },
        { 0.0, { 1.0, 0.0, 0.0, 0.0 } }
    };
    TASK_CHECK(csc_curve_build(unsorted, 2, 2.0, spins, good_axes,
                               &err) == NULL);
    TASK_CHECK(err == CSC_ERR_INVALID);
    TASK_CHECK(csc_curve_build(NULL, 2, 2.0, spins, good_axes,
                               &err) == NULL);
    TASK_CHECK(err == CSC_ERR_INVALID);
    return 0;
}

/*
 * Opposite axis directions at a joint: the extra angular velocity must
 * drop to zero there on both sides; continuity is left to B(t).
 */
static int run_joint_extra_rate_zero(void) {
    CscKey keys[2] = {
        { 0.0, { 1.0, 0.0, 0.0, 0.0 } },
        { 1.0, { 1.0, 0.0, 0.0, 0.0 } }
    };
    int spins[2] = { 1, 1 };
    double opposite[2][3] = { {0,0,1}, {0,0,-1} };
    int ok1 = 1;
    CscCurve *c = build_checked(keys, 2, 2.0, spins, opposite, &ok1);
    TASK_CHECK(ok1);

    /* constant baseline B = identity, so total omega at the joint is the
     * extra rate, which the joint rule sets to zero */
    double w[3];
    csc_sample(c, 1.0, NULL, w);
    TASK_CHECK(vec_dist(w, (double[3]){0,0,0}) < 1.0e-7);

    /* the extra rate ramps smoothly down to zero and back up on the other
     * axis; with equal segment lengths the two ramps are mirror images */
    double wm[3], wp[3];
    csc_sample(c, 1.0 - 1.0e-3, NULL, wm);
    csc_sample(c, 1.0 + 1.0e-3, NULL, wp);
    TASK_CHECK(vec_norm(wm) < 0.1);
    TASK_CHECK(fabs(vec_norm(wm) - vec_norm(wp)) < 1.0e-10);
    TASK_CHECK(vec_dist(wm, (double[3]){ -wp[0], -wp[1], -wp[2] })
               < 1.0e-10);

    /* same axes but one segment carries no spin: extra rate also zero */
    double aligned[2][3] = { {0,0,1}, {0,0,1} };
    int one_spin[2] = { 1, 0 };
    int ok2 = 1;
    CscCurve *c2 = build_checked(keys, 2, 2.0, one_spin, aligned, &ok2);
    TASK_CHECK(ok2);
    csc_sample(c2, 1.0, NULL, w);
    TASK_CHECK(vec_dist(w, (double[3]){0,0,0}) < 1.0e-7);
    csc_curve_free(c);
    csc_curve_free(c2);
    return 0;
}

/* ------------------------ compatibility group cases ---------------------- */

/* Negating any input quaternion must not change poses or world omega. */
static int run_sign_invariance(void) {
    static const double x[3] = { 1, 0, 0 };
    static const double y[3] = { 0, 1, 0 };
    static const double z[3] = { 0, 0, 1 };
    CscKey keys[4] = {
        { 0.0, { 1.0, 0.0, 0.0, 0.0 } },
        { 1.0, q_axis_angle(x, 0.6) },
        { 2.0, q_axis_angle(y, 0.9) },
        { 3.0, q_axis_angle(z, 0.4) }
    };
    int spins[4] = { 1, -2, 0, 3 };
    double axes[4][3] = { {1,0,0}, {0,1,0}, {0,0,1}, {1,0,0} };
    int ok1 = 1;
    CscCurve *c = build_checked(keys, 4, 4.0, spins, axes, &ok1);
    TASK_CHECK(ok1);

    CscKey neg[4];
    for (int k = 0; k < 4; ++k) {
        neg[k].t = keys[k].t;
        neg[k].q.w = -keys[k].q.w;
        neg[k].q.x = -keys[k].q.x;
        neg[k].q.y = -keys[k].q.y;
        neg[k].q.z = -keys[k].q.z;
    }
    int ok2 = 1;
    CscCurve *cn = build_checked(neg, 4, 4.0, spins, axes, &ok2);
    TASK_CHECK(ok2);

    double probe[] = { -7.3, -0.01, 0.0, 0.5, 1.0, 2.5, 3.999, 11.7 };
    for (size_t k = 0; k < sizeof(probe)/sizeof(probe[0]); ++k) {
        CscQuat q1, q2;
        double w1[3], w2[3];
        csc_sample(c, probe[k], &q1, w1);
        csc_sample(cn, probe[k], &q2, w2);
        TASK_CHECK(quat_dist(q1, q2) < POSE_TOL);
        TASK_CHECK(vec_dist(w1, w2) < VEC_TOL);
    }
    csc_curve_free(c);
    csc_curve_free(cn);
    return 0;
}

/* Queries are stateless: any time shifted by whole periods agrees. */
static int run_period_wrap_and_reverse(void) {
    static const double x[3] = { 1, 0, 0 };
    static const double y[3] = { 0, 1, 0 };
    CscKey keys[3] = {
        { 0.0, { 1.0, 0.0, 0.0, 0.0 } },
        { 1.0, q_axis_angle(x, 0.8) },
        { 2.0, q_axis_angle(y, 0.6) }
    };
    int spins[3] = { 2, 1, -1 };
    double axes[3][3] = { {1,0,0}, {0,1,0}, {0,0,1} };
    int ok1 = 1;
    CscCurve *c = build_checked(keys, 3, 3.0, spins, axes, &ok1);
    TASK_CHECK(ok1);
    double period = csc_period(c);
    TASK_CHECK(period == 3.0);
    TASK_CHECK(csc_segment_count(c) == 3);

    double base_times[] = { 0.0, 0.37, 1.0, 1.81, 2.5 };
    for (size_t k = 0; k < sizeof(base_times)/sizeof(base_times[0]); ++k) {
        double t = base_times[k];
        CscQuat q0;
        double w0[3];
        csc_sample(c, t, &q0, w0);
        double shifts[] = { period, -period, 2.0*period, -3.0*period };
        for (size_t s = 0; s < sizeof(shifts)/sizeof(shifts[0]); ++s) {
            CscQuat q;
            double w[3];
            csc_sample(c, t + shifts[s], &q, w);
            TASK_CHECK(quat_dist(q0, q) < POSE_TOL);
            TASK_CHECK(vec_dist(w0, w) < VEC_TOL);
        }
    }
    csc_curve_free(c);
    return 0;
}

/*
 * The original open-ended Graphics Gems slerp keeps its own convention
 * and still works alongside the new closed-loop sampler.
 */
typedef struct { double w, x, y, z; } GgQuat;
extern void slerp(double alpha, GgQuat *a, GgQuat *b, GgQuat *q, int spin);

static int run_open_slerp_convention(void) {
    static const double z[3] = { 0.0, 0.0, 1.0 };
    GgQuat a = { 1.0, 0.0, 0.0, 0.0 };
    GgQuat b;
    CscQuat bq = q_axis_angle(z, M_PI/2.0);
    b.w = bq.w; b.x = bq.x; b.y = bq.y; b.z = bq.z;

    GgQuat r;
    slerp(0.5, &a, &b, &r, 0);
    TASK_CHECK(fabs(r.z - sin(M_PI/8.0)) < 1.0e-9);
    TASK_CHECK(fabs(r.w - cos(M_PI/8.0)) < 1.0e-9);

    /* one extra Graphics Gems spin: phi = theta + pi, and the source's
     * coefficient convention lands the midpoint on the 5*pi/4 quaternion
     * rather than the shortest-arc 3*pi/4 one.  This documents that the
     * open-ended routine keeps its own convention untouched. */
    slerp(0.5, &a, &b, &r, 1);
    TASK_CHECK(fabs(r.z - sin(3.0*M_PI/8.0)) < 1.0e-9);
    TASK_CHECK(fabs(r.w + cos(3.0*M_PI/8.0)) < 1.0e-9);
    return 0;
}

/* ------------------------------ registration ----------------------------- */

const struct task_case task_cases[] = {
    { "normal", "single_axis_uniform_rate_and_net_turns",
        run_single_axis_uniform },
    { "normal", "single_axis_unwrapped_extra_angles",
        run_single_axis_unwrapped_angles },
    { "normal", "mixed_axes_left_multiply_and_joint_velocity",
        run_mixed_axes_convention_and_joints },

    { "boundary", "near_coincident_uses_fallback_world_axis",
        run_near_coincident_fallback_axis },
    { "boundary", "ambiguous_and_invalid_inputs_rejected",
        run_rejected_inputs },
    { "boundary", "opposite_axes_joint_extra_rate_zero",
        run_joint_extra_rate_zero },

    { "compatibility", "quaternion_sign_invariance",
        run_sign_invariance },
    { "compatibility", "period_wrap_forward_and_backward",
        run_period_wrap_and_reverse },
    { "compatibility", "open_ended_slerp_keeps_own_convention",
        run_open_slerp_convention }
};
const size_t task_case_count = sizeof(task_cases)/sizeof(task_cases[0]);
