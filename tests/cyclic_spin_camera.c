/*
 * tests/cyclic_spin_camera.c - regression for the cyclic closed-loop camera
 * pose sampler in gemsiii/cyclic_spin_camera.c.
 *
 * The review harness (task_review/driver.c, attached by task_review/bin/cc
 * when this file is the translation target) supplies main() and the
 * TASK_CHECK assertion machinery.  This file only registers the three
 * mandated groups through task_cases / task_case_count and contains no
 * main().
 *
 * Coverage mapped to the task contract:
 *   normal       - single-axis net turns + uniform speed (incl. closure and
 *                  backward queries), coaxial equal-duration equal-turn
 *                  multi-key uniform motion through the closure joint,
 *                  mixed-axis Q-vs-zero-turn-B difference checked with the
 *                  rotation-matrix left difference, joint-side velocities
 *                  cross-checked by matrix finite differencing, the
 *                  same-directed-axis averaging rule, and quaternion-sign
 *                  invariance.
 *   boundary     - pi ambiguity (exact and within 1e-6), near-coincident
 *                  caller-axis fallback while keeping the real endpoints,
 *                  invalid arguments / zero axis, arbitrary time wrapping
 *                  and stateless repeated queries.
 *   compatibility- the original Graphics Gems open-ended slerp keeps its
 *                  own midpoint and spin convention, and still agrees with
 *                  the Euler quaternion routine.
 */
#include "../task_review/check.h"
#include "../gemsiii/cyclic_spin_camera.h"

#include "EulerAngles.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

/* ------------------------------------------------------------------ */
/* independent local matrix / vector helpers (deliberately not reused  */
/* from the implementation, so the matrix-difference checks are a      */
/* genuine cross-check)                                                */
/* ------------------------------------------------------------------ */

typedef double M3[3][3];

static void m_identity(M3 m) {
    memset(m, 0, sizeof(M3));
    m[0][0] = m[1][1] = m[2][2] = 1.0;
}

static void m_mul(const M3 a, const M3 b, M3 out) {
    M3 tmp;
    int i, j, k;
    for (i = 0; i < 3; ++i)
        for (j = 0; j < 3; ++j) {
            double s = 0.0;
            for (k = 0; k < 3; ++k) s += a[i][k] * b[k][j];
            tmp[i][j] = s;
        }
    memcpy(out, tmp, sizeof(M3));
}

static void m_transpose(const M3 a, M3 out) {
    int i, j;
    for (i = 0; i < 3; ++i)
        for (j = 0; j < 3; ++j) out[j][i] = a[i][j];
}

static double m_maxdiff(const M3 a, const M3 b) {
    double e = 0.0;
    int i, j;
    for (i = 0; i < 3; ++i)
        for (j = 0; j < 3; ++j) {
            double d = fabs(a[i][j] - b[i][j]);
            if (d > e) e = d;
        }
    return e;
}

static double v_maxdiff(const double a[3], const double b[3]) {
    double e = 0.0;
    int i;
    for (i = 0; i < 3; ++i) {
        double d = fabs(a[i] - b[i]);
        if (d > e) e = d;
    }
    return e;
}

/* Quaternion -> rotation matrix with the same Hamilton convention as the
 * implementation; written independently for the regression side. */
static void q_to_m(const csc_quat *q, M3 m) {
    double w = q->w, x = q->x, y = q->y, z = q->z;
    m[0][0] = 1.0 - 2.0 * (y * y + z * z);
    m[0][1] = 2.0 * (x * y - w * z);
    m[0][2] = 2.0 * (x * z + w * y);
    m[1][0] = 2.0 * (x * y + w * z);
    m[1][1] = 1.0 - 2.0 * (x * x + z * z);
    m[1][2] = 2.0 * (y * z - w * x);
    m[2][0] = 2.0 * (x * z - w * y);
    m[2][1] = 2.0 * (y * z + w * x);
    m[2][2] = 1.0 - 2.0 * (x * x + y * y);
}

static void rod_m(const double ax[3], double angle, M3 m) {
    double n = sqrt(ax[0] * ax[0] + ax[1] * ax[1] + ax[2] * ax[2]);
    double k[3], s, c, K[3][3], K2[3][3];
    int i, j;
    if (n <= 0.0) { k[0] = 0; k[1] = 0; k[2] = 1; }
    else { k[0] = ax[0] / n; k[1] = ax[1] / n; k[2] = ax[2] / n; }
    memset(K, 0, sizeof(K));
    K[0][1] = -k[2]; K[0][2] = k[1];
    K[1][0] = k[2];  K[1][2] = -k[0];
    K[2][0] = -k[1]; K[2][1] = k[0];
    m_mul(K, K, K2);
    s = sin(angle); c = cos(angle);
    m_identity(m);
    for (i = 0; i < 3; ++i)
        for (j = 0; j < 3; ++j)
            m[i][j] += s * K[i][j] + (1.0 - c) * K2[i][j];
}

/* Rotation vector (axis*angle) of a rotation matrix via the log map. */
static void m_to_rotvec(const M3 m, double r[3]) {
    double tr = m[0][0] + m[1][1] + m[2][2];
    double c = (tr - 1.0) / 2.0, ang, s, k;
    if (c > 1.0) c = 1.0;
    if (c < -1.0) c = -1.0;
    ang = acos(c);
    s = sin(ang);
    if (ang < 1.0e-12 || s < 1.0e-12) {
        r[0] = 0.5 * (m[2][1] - m[1][2]);
        r[1] = 0.5 * (m[0][2] - m[2][0]);
        r[2] = 0.5 * (m[1][0] - m[0][1]);
        return;
    }
    k = ang / (2.0 * s);
    r[0] = k * (m[2][1] - m[1][2]);
    r[1] = k * (m[0][2] - m[2][0]);
    r[2] = k * (m[1][0] - m[0][1]);
}

/* World angular velocity estimated by a central rotation-matrix
 * difference: R(t+h) R(t-h)^T = Rot(omega * 2h). */
static void fd_omega(const csc_plan *p, double t, double h, double w[3]) {
    csc_sample sa, sb;
    M3 ma, mb, mt, rel;
    double rv[3];
    csc_query(p, t - h, &sa);
    csc_query(p, t + h, &sb);
    q_to_m(&sa.pose, ma);
    q_to_m(&sb.pose, mb);
    m_transpose(ma, mt);
    m_mul(mb, mt, rel);
    m_to_rotvec(rel, rv);
    w[0] = rv[0] / (2.0 * h);
    w[1] = rv[1] / (2.0 * h);
    w[2] = rv[2] / (2.0 * h);
}

static void sample_m(const csc_sample *s, M3 m) { q_to_m(&s->pose, m); }

/* Check matrix finite-difference velocity on both sides of a joint at T:
 * central differences centered at T +/- off (each with half-window h),
 * compared against the analytic omega at those offset times.  Returns the
 * worst component error across the two sides. */
static double joint_fd_errors(const csc_plan *p, double T, double off,
                              double h, double worst[2]) {
    double wL[3], wR[3], eL, eR;
    csc_sample sL, sR;
    fd_omega(p, T - off, h, wL);
    fd_omega(p, T + off, h, wR);
    csc_query(p, T - off, &sL);
    csc_query(p, T + off, &sR);
    eL = v_maxdiff(wL, sL.omega);
    eR = v_maxdiff(wR, sR.omega);
    worst[0] = eL; worst[1] = eR;
    return eL > eR ? eL : eR;
}

/* ------------------------------------------------------------------ */
/* compatibility: the original Graphics Gems slerp, own convention      */
/* ------------------------------------------------------------------ */

typedef struct { double w, x, y, z; } GgQuat;
extern void slerp(double alpha, GgQuat *a, GgQuat *b, GgQuat *q, int spin);

/* ================================================================== */
/* group: normal                                                       */
/* ================================================================== */

static int case_normal_single_axis_net_turns(void) {
    /* One keyframe (identity) at t=0 over period 4 s; the segment has 2
     * signed extra turns and the near-coincident endpoints force the
     * caller-supplied z axis.  The whole loop must be exact uniform
     * Rot(z, 4*pi*t/4) = Rot(z, pi*t). */
    csc_keyframe keys[1] = { { 0.0, { 1.0, 0.0, 0.0, 0.0 } } };
    csc_segment segs[1] = { { 2, { 0.0, 0.0, 1.0 } } };
    csc_track tr = { 4.0, 1, keys, segs };
    csc_plan *p = NULL;
    csc_sample s, sn, sp2;
    M3 m, expect;
    int i;

    TASK_CHECK(csc_plan_create(&tr, &p) == CSC_OK);

    TASK_CHECK(csc_query(p, 0.0, &s) == CSC_OK);
    sample_m(&s, m);
    TASK_CHECK(m_maxdiff(m, (M3){ {1,0,0},{0,1,0},{0,0,1} }) < 1e-12);
    TASK_CHECK(fabs(s.omega[2] - CSC_PI) < 1e-9);
    TASK_CHECK(fabs(s.omega[0]) < 1e-12 && fabs(s.omega[1]) < 1e-12);
    TASK_CHECK(fabs(s.base_omega[2]) < 1e-12);
    TASK_CHECK(fabs(s.extra_omega[2] - CSC_PI) < 1e-12);
    printf("  KEYFRAME_VELOCITY single_axis t=0 omega=(%.10f,%.10f,%.10f) expected z=pi\n",
           s.omega[0], s.omega[1], s.omega[2]);

    /* t=1 -> u=0.25 -> unwrapped extra angle pi -> Rot(z,pi). */
    TASK_CHECK(csc_query(p, 1.0, &s) == CSC_OK);
    sample_m(&s, m);
    m_identity(expect);
    rod_m((double[3]){0, 0, 1}, CSC_PI, expect);
    TASK_CHECK(m_maxdiff(m, expect) < 1e-12);
    TASK_CHECK(fabs(s.angle - CSC_PI) < 1e-12);
    TASK_CHECK(fabs(s.axis[2] - 1.0) < 1e-12);

    /* t=2 -> one complete extra turn already -> orientation identity. */
    TASK_CHECK(csc_query(p, 2.0, &s) == CSC_OK);
    sample_m(&s, m);
    m_identity(expect);
    TASK_CHECK(m_maxdiff(m, expect) < 1e-12);
    TASK_CHECK(fabs(s.angle - 2.0 * CSC_PI) < 1e-12);

    /* Near the end the unwrapped angle approaches 2 turns = 4 pi. */
    TASK_CHECK(csc_query(p, 3.999, &s) == CSC_OK);
    TASK_CHECK(fabs(s.angle - 4.0 * CSC_PI * (3.999 / 4.0)) < 1e-9);

    /* Dense grid: exactly constant world speed everywhere. */
    for (i = 0; i <= 40; ++i) {
        double t = 4.0 * (double)i / 40.0;
        TASK_CHECK(csc_query(p, t, &s) == CSC_OK);
        TASK_CHECK(fabs(s.omega[2] - CSC_PI) < 1e-9);
        TASK_CHECK(fabs(s.omega[0]) < 1e-10 && fabs(s.omega[1]) < 1e-10);
    }

    /* Backward query t=-1 is the same cyclic point as t=3. */
    TASK_CHECK(csc_query(p, -1.0, &sn) == CSC_OK);
    TASK_CHECK(csc_query(p, 3.0, &sp2) == CSC_OK);
    TASK_CHECK(v_maxdiff(sn.omega, sp2.omega) < 1e-12);
    { M3 ma, mb; sample_m(&sn, ma); sample_m(&sp2, mb);
      TASK_CHECK(m_maxdiff(ma, mb) < 1e-12); }
    TASK_CHECK(csc_query(p, -4.0, &sn) == CSC_OK);
    sample_m(&sn, m); m_identity(expect);
    TASK_CHECK(m_maxdiff(m, expect) < 1e-12);
    TASK_CHECK(csc_query(p, 4.0, &sp2) == CSC_OK);
    { M3 ma, mb; sample_m(&sn, ma); sample_m(&sp2, mb);
      TASK_CHECK(m_maxdiff(ma, mb) < 1e-12); }

    /* Matrix-difference velocity at an interior point and across the
     * closure joint (central window straddles t=0 -> wraps to P-h / h). */
    {
        double wfd[3];
        fd_omega(p, 2.0, 1.0e-3, wfd);
        TASK_CHECK(csc_query(p, 2.0, &s) == CSC_OK);
        TASK_CHECK(v_maxdiff(wfd, s.omega) < 2.0e-6);
        fd_omega(p, 0.0, 1.0e-3, wfd);
        TASK_CHECK(csc_query(p, 0.0, &s) == CSC_OK);
        printf("  FD closure single_axis w=(%.9f,%.9f,%.9f) analytic z=%.9f\n",
               wfd[0], wfd[1], wfd[2], s.omega[2]);
        TASK_CHECK(v_maxdiff(wfd, s.omega) < 2.0e-6);
    }

    /* Repeated queries are identical and carry no state. */
    {
        csc_sample a, b;
        TASK_CHECK(csc_query(p, 1.234567, &a) == CSC_OK);
        TASK_CHECK(csc_query(p, 1.234567, &b) == CSC_OK);
        TASK_CHECK(v_maxdiff(a.omega, b.omega) == 0.0);
        TASK_CHECK(fabs(a.angle - b.angle) == 0.0);
    }
    csc_plan_destroy(p);

    /* Signed negative turns: k=-1 over P=2 -> constant -pi rad/s about z. */
    {
        csc_segment segs2[1] = { { -1, { 0.0, 0.0, 1.0 } } };
        csc_track tr2 = { 2.0, 1, keys, segs2 };
        csc_plan *p2 = NULL;
        TASK_CHECK(csc_plan_create(&tr2, &p2) == CSC_OK);
        TASK_CHECK(csc_query(p2, 0.5, &s) == CSC_OK); /* u=1/4, theta=-pi/2 */
        sample_m(&s, m);
        rod_m((double[3]){0, 0, 1}, -CSC_PI / 2.0, expect);
        TASK_CHECK(m_maxdiff(m, expect) < 1e-12);
        TASK_CHECK(fabs(s.omega[2] + CSC_PI) < 1e-9);
        TASK_CHECK(s.angle < 0.0 && fabs(s.angle + CSC_PI / 2.0) < 1e-12);
        csc_plan_destroy(p2);
    }
    return 0;
}

static int case_normal_coaxial_uniform_through_closure(void) {
    /* Four keyframes at 0/90/180/270 deg about the SAME world z axis,
     * times 0,1,2,3 with period 4 (all durations equal 1 s), one extra
     * turn per segment, all axes directed +z.  Every convention rule must
     * reduce the total motion to one uniform rotation:
     *   per segment baseline principal sweep = pi/2, extra = 2 pi,
     *   so total world speed = 2pi + pi/2 = 5pi/2 rad/s on every segment
     *   and at every joint including the closure at t=0/P. */
    csc_keyframe keys[4];
    csc_segment segs[4];
    csc_track tr = { 4.0, 4, keys, segs };
    int i;
    csc_plan *p = NULL;
    csc_sample s;
    M3 m, expect;
    double worst_fd = 0.0;
    static const double key_ang[4] = { 0.0, CSC_PI / 2.0, CSC_PI, 3.0 * CSC_PI / 2.0 };

    for (i = 0; i < 4; ++i) {
        keys[i].time = (double)i;
        keys[i].quat = csc_quat_axis_angle(0.0, 0.0, 1.0, key_ang[i]);
        segs[i].turns = 1;
        segs[i].axis[0] = 0.0; segs[i].axis[1] = 0.0; segs[i].axis[2] = 1.0;
    }
    /* `tr` stays in function scope: the plan references it until destroy. */
    TASK_CHECK(csc_plan_create(&tr, &p) == CSC_OK);

    /* Exact keyframe poses and keyframe world velocities. */
    for (i = 0; i < 4; ++i) {
        TASK_CHECK(csc_query(p, (double)i, &s) == CSC_OK);
        sample_m(&s, m);
        rod_m((double[3]){0, 0, 1}, key_ang[i], expect);
        TASK_CHECK(m_maxdiff(m, expect) < 1e-10);
        printf("  KEYFRAME_VELOCITY coaxial t=%d pose_angle=%.4f omega=(%.9f,%.9f,%.9f)\n",
               i, key_ang[i], s.omega[0], s.omega[1], s.omega[2]);
        TASK_CHECK(fabs(s.omega[2] - 5.0 * CSC_PI / 2.0) < 1e-8);
        TASK_CHECK(fabs(s.omega[0]) < 1e-9 && fabs(s.omega[1]) < 1e-9);
        /* Extra layer itself must be the uniform 2pi rad/s. */
        TASK_CHECK(fabs(s.extra_omega[2] - 2.0 * CSC_PI) < 1e-8);
    }
    /* Closure at t=4 is the same keyframe as t=0 with the same velocity. */
    {
        csc_sample s0, s4;
        TASK_CHECK(csc_query(p, 0.0, &s0) == CSC_OK);
        TASK_CHECK(csc_query(p, 4.0, &s4) == CSC_OK);
        TASK_CHECK(v_maxdiff(s0.omega, s4.omega) < 1e-12);
        { M3 m0, m4; sample_m(&s0, m0); sample_m(&s4, m4);
          TASK_CHECK(m_maxdiff(m0, m4) < 1e-12); }
    }

    /* Mid-segment poses follow the exact uniform total angle. */
    for (i = 0; i < 4; ++i) {
        double t = (double)i + 0.5;
        double total_ang = key_ang[i] + (5.0 * CSC_PI / 2.0) * 0.5;
        TASK_CHECK(csc_query(p, t, &s) == CSC_OK);
        sample_m(&s, m);
        rod_m((double[3]){0, 0, 1}, total_ang, expect);
        TASK_CHECK(m_maxdiff(m, expect) < 1e-9);
        TASK_CHECK(fabs(s.omega[2] - 5.0 * CSC_PI / 2.0) < 1e-8);
    }

    /* Dense speed constancy including samples straddling every joint. */
    for (i = 0; i <= 80; ++i) {
        double t = 4.0 * (double)i / 80.0;
        TASK_CHECK(csc_query(p, t, &s) == CSC_OK);
        TASK_CHECK(fabs(s.omega[2] - 5.0 * CSC_PI / 2.0) < 1e-7);
    }

    /* Matrix-difference velocity on both sides of every joint and of
     * the closure joint (T=4 window wraps across the period boundary). */
    for (i = 0; i < 4; ++i) {
        double T = (double)i;
        double worst[2];
        double e = joint_fd_errors(p, T, 2.0e-3, 5.0e-4, worst);
        if (e > worst_fd) worst_fd = e;
        printf("  FD joint t=%d side_errors L/R=%.3e/%.3e\n", i, worst[0], worst[1]);
        TASK_CHECK(e < 5.0e-4);
    }
    {
        double wfd[3];
        fd_omega(p, 4.0, 1.0e-3, wfd);
        TASK_CHECK(csc_query(p, 4.0, &s) == CSC_OK);
        TASK_CHECK(v_maxdiff(wfd, s.omega) < 2.0e-5);
        printf("  FD closure cross-joint w=(%.9f,%.9f,%.9f)\n", wfd[0], wfd[1], wfd[2]);
    }
    printf("  coaxial worst offset-central FD error=%.3e\n", worst_fd);
    csc_plan_destroy(p);
    return 0;
}

static int case_normal_mixed_axis_baseline_diff_and_joints(void) {
    /* Three genuinely mixed-axis keyframes over P=3, one second each:
     *   k0 = identity
     *   k1 = Rot(world x, 0.6)
     *   k2 = Rot(world y, 0.9)
     * turns [1,-1,2].  Derived axes are all different directions, so the
     * extra boundary velocity at every joint is 0 and B carries continuity.
     * A second track with all turns zero is exactly the baseline B. */
    csc_keyframe keys[3];
    csc_segment full_segs[3], base_segs[3];
    csc_track full_tr, base_tr;
    csc_plan *pf = NULL, *pb = NULL;
    csc_sample sf, sb;
    M3 mf, mb, mbt, diff, expected_ext;
    double grid[] = { 0.05, 0.3, 0.5, 0.7, 0.95, 1.05, 1.3, 1.5,
                      1.7, 1.95, 2.05, 2.3, 2.5, 2.7, 2.95 };
    size_t gi;
    double max_comp_err = 0.0;

    keys[0].time = 0.0; keys[0].quat = csc_quat_axis_angle(0, 0, 0, 0.0);
    keys[1].time = 1.0; keys[1].quat = csc_quat_axis_angle(1, 0, 0, 0.6);
    keys[2].time = 2.0; keys[2].quat = csc_quat_axis_angle(0, 1, 0, 0.9);
    {
        int turns[3] = { 1, -1, 2 };
        double ax[3][3] = { {0,0,1}, {0,1,0}, {1,0,0} };
        int i;
        for (i = 0; i < 3; ++i) {
            full_segs[i].turns = turns[i];
            base_segs[i].turns = 0;
            memcpy(full_segs[i].axis, ax[i], 3 * sizeof(double));
            memcpy(base_segs[i].axis, ax[i], 3 * sizeof(double));
        }
    }
    full_tr.period = 3.0; full_tr.key_count = 3;
    full_tr.keys = keys; full_tr.segments = full_segs;
    base_tr = full_tr; base_tr.segments = base_segs;

    TASK_CHECK(csc_plan_create(&full_tr, &pf) == CSC_OK);
    TASK_CHECK(csc_plan_create(&base_tr, &pb) == CSC_OK);

    /* Core contract at a time grid: the left difference between the real
     * pose and the zero-turn baseline is exactly the documented extra
     * rotation Rot(axis_i, theta_i(u)). */
    for (gi = 0; gi < sizeof(grid) / sizeof(grid[0]); ++gi) {
        double t = grid[gi];
        double e;
        TASK_CHECK(csc_query(pf, t, &sf) == CSC_OK);
        TASK_CHECK(csc_query(pb, t, &sb) == CSC_OK);
        sample_m(&sf, mf);
        sample_m(&sb, mb);
        m_transpose(mb, mbt);
        m_mul(mf, mbt, diff);              /* Q * B^-1 = R_ext */
        rod_m(sf.axis, sf.angle, expected_ext);
        e = m_maxdiff(diff, expected_ext);
        if (e > max_comp_err) max_comp_err = e;
        TASK_CHECK(e < 1.0e-9);
        /* The baseline sample's total velocity is B's velocity, equal to
         * the full sample's decomposed base velocity. */
        TASK_CHECK(v_maxdiff(sb.omega, sf.base_omega) < 1.0e-12);
    }
    printf("  MIXED composition Q*B^-1 vs Rot(axis,theta) max matrix err=%.3e\n",
           max_comp_err);

    /* At every real keyframe the extra angle is an endpoint multiple of
     * 2pi (hence identity) and Q equals the actual keyframe pose; the
     * closure t=3 reproduces k0. */
    {
        double kt[3] = { 0.0, 1.0, 2.0 };
        int j;
        for (j = 0; j < 3; ++j) {
            M3 km;
            TASK_CHECK(csc_query(pf, kt[j], &sf) == CSC_OK);
            sample_m(&sf, mf);
            q_to_m(&keys[j].quat, km);
            TASK_CHECK(m_maxdiff(mf, km) < 1.0e-11);
            TASK_CHECK(fabs(sf.angle) < 1.0e-12 ||
                       fabs(fabs(sf.angle) - 2.0 * CSC_PI) < 1.0e-10);
            TASK_CHECK(fabs(sf.extra_omega[0]) < 1e-12 &&
                       fabs(sf.extra_omega[1]) < 1e-12 &&
                       fabs(sf.extra_omega[2]) < 1e-12);
        }
        TASK_CHECK(csc_query(pf, 3.0, &sf) == CSC_OK);
        sample_m(&sf, mf);
        { M3 id; m_identity(id);
          TASK_CHECK(m_maxdiff(mf, id) < 1.0e-12); }
    }

    /* Matrix-difference velocity cross-check on BOTH sides of each joint
     * (keys at 0,1,2 plus the closure at 3), offset central differences. */
    {
        double joints[4] = { 0.0, 1.0, 2.0, 3.0 };
        int j;
        double worst_all = 0.0;
        for (j = 0; j < 4; ++j) {
            double worst[2], e;
            csc_sample atj;
            e = joint_fd_errors(pf, joints[j], 2.0e-3, 5.0e-4, worst);
            if (e > worst_all) worst_all = e;
            TASK_CHECK(e < 5.0e-4);
            TASK_CHECK(csc_query(pf, joints[j] == 3.0 ? 0.0 : joints[j], &atj) == CSC_OK);
            printf("  MIXED FD joint T=%.0f side_errors L/R=%.3e/%.3e analytic_w=(%7.4f,%7.4f,%7.4f)\n",
                   joints[j], worst[0], worst[1],
                   atj.omega[0], atj.omega[1], atj.omega[2]);
            /* The two sides must share the same analytic joint velocity
             * (sample exactly at the joint is the shared value). */
            {
                csc_sample sL, sR;
                csc_query(pf, joints[j] - 1.0e-7, &sL);
                csc_query(pf, joints[j] + 1.0e-7, &sR);
                TASK_CHECK(v_maxdiff(sL.omega, atj.omega) < 2.0e-5);
                TASK_CHECK(v_maxdiff(sR.omega, atj.omega) < 2.0e-5);
            }
        }
        printf("  MIXED worst joint FD error=%.3e\n", worst_all);
    }

    csc_plan_destroy(pf);
    csc_plan_destroy(pb);
    return 0;
}

static int case_normal_same_axis_averaging(void) {
    /* Continued same-direction +z rotation through keys 0 / 0.4 / 0.8:
     * segment axes are +z, +z, and the closure segment's principal axis is
     * -z (shortest way back).  Durations are all 1 s.  Turns [1,3,0]:
     *   average extra vectors  ebar0 = +2pi z, ebar1 = +6pi z.
     * At key 1 the adjacent axes have the SAME directed direction, so
     * the shared extra boundary velocity must be their arithmetic mean
     * 4pi z, used by both sides.  At key 2 and at the closure the axes
     * are opposite/different -> extra boundary velocity 0. */
    csc_keyframe keys[3];
    csc_segment segs[3];
    csc_track tr;
    csc_plan *p = NULL;
    csc_sample s;
    double worst[2];

    keys[0].time = 0.0; keys[0].quat = csc_quat_axis_angle(0, 0, 1, 0.0);
    keys[1].time = 1.0; keys[1].quat = csc_quat_axis_angle(0, 0, 1, 0.4);
    keys[2].time = 2.0; keys[2].quat = csc_quat_axis_angle(0, 0, 1, 0.8);
    segs[0].turns = 1; segs[0].axis[0] = 0; segs[0].axis[1] = 0; segs[0].axis[2] = 1;
    segs[1].turns = 3; segs[1].axis[0] = 0; segs[1].axis[1] = 0; segs[1].axis[2] = 1;
    segs[2].turns = 0; segs[2].axis[0] = 0; segs[2].axis[1] = 0; segs[2].axis[2] = 1;
    tr.period = 3.0; tr.key_count = 3; tr.keys = keys; tr.segments = segs;

    TASK_CHECK(csc_plan_create(&tr, &p) == CSC_OK);

    /* Exactly at key 1 the query reports segment 1 (its start, u=0); the
     * extra boundary velocity is the shared mean on the outgoing side. */
    TASK_CHECK(csc_query(p, 1.0, &s) == CSC_OK);
    TASK_CHECK(s.segment == 1);
    TASK_CHECK(fabs(s.extra_omega[2] - 4.0 * CSC_PI) < 1.0e-8);
    TASK_CHECK(fabs(s.extra_omega[0]) < 1e-12 && fabs(s.extra_omega[1]) < 1e-12);
    /* B's shared joint velocity is the mean of the two baseline rates
     * 0.4 z and 0.4 z -> 0.4 z; total at the joint is 4pi + 0.4. */
    TASK_CHECK(fabs(s.base_omega[2] - 0.4) < 1.0e-8);
    TASK_CHECK(fabs(s.omega[2] - (4.0 * CSC_PI + 0.4)) < 1.0e-8);
    printf("  AVERAGING key1 shared extra_wz=%.10f (expect 4pi=%.10f) total_wz=%.10f\n",
           s.extra_omega[2], 4.0 * CSC_PI, s.omega[2]);

    /* The incoming side (segment 0 ending at key 1) converges to the same
     * shared value; matrix FD confirms total velocity continuity. */
    {
        csc_sample sL;
        TASK_CHECK(csc_query(p, 1.0 - 1.0e-9, &sL) == CSC_OK);
        TASK_CHECK(sL.segment == 0);
        TASK_CHECK(fabs(sL.extra_omega[2] - 4.0 * CSC_PI) < 1.0e-6);
    }
    TASK_CHECK(joint_fd_errors(p, 1.0, 2.0e-3, 5.0e-4, worst) < 5.0e-4);
    printf("  AVERAGING FD side errors L/R=%.3e/%.3e\n", worst[0], worst[1]);

    /* At key 2 the +z / -z axes differ in direction -> extra boundary 0. */
    TASK_CHECK(csc_query(p, 2.0, &s) == CSC_OK);
    TASK_CHECK(fabs(s.extra_omega[0]) < 1e-12 &&
               fabs(s.extra_omega[1]) < 1e-12 &&
               fabs(s.extra_omega[2]) < 1e-12);
    /* At the closure key 0 the -z / +z axes also differ -> extra 0. */
    TASK_CHECK(csc_query(p, 0.0, &s) == CSC_OK);
    TASK_CHECK(fabs(s.extra_omega[2]) < 1e-12);

    /* Segment 0's angle curve still reaches its signed endpoint 2pi and
     * is non-linear between the zero start derivative and the 4pi end
     * derivative; check the endpoint value at t=1 via the joint pose. */
    {
        M3 m, km;
        TASK_CHECK(csc_query(p, 1.0, &s) == CSC_OK);
        sample_m(&s, m);
        q_to_m(&keys[1].quat, km);
        TASK_CHECK(m_maxdiff(m, km) < 1.0e-11);
    }
    csc_plan_destroy(p);
    return 0;
}

static int case_normal_quaternion_sign_invariance(void) {
    /* Negating any input quaternion is the same orientation cover.  The
     * sampled pose matrices and world angular velocities must be identical
     * for every sign pattern, at interior points, exact keys and wrapped
     * negative times. */
    csc_keyframe keys[3];
    csc_segment segs[3];
    csc_track tr;
    csc_plan *p0 = NULL;
    static const double grid[] = { -0.2, 0.0, 0.25, 0.6, 1.0, 1.4, 1.5,
                                   2.0, 2.3, 2.9, 3.0, 3.7 };
    static const int patterns[4][3] = {
        { 1, 1, 1 }, { -1, -1, -1 }, { -1, 1, -1 }, { 1, -1, 1 }
    };
    int pi, gi;
    double worst_m = 0.0, worst_w = 0.0;

    keys[0].time = 0.0; keys[0].quat = csc_quat_axis_angle(0, 0, 0, 0.0);
    keys[1].time = 1.0; keys[1].quat = csc_quat_axis_angle(1, 0, 0, 0.6);
    keys[2].time = 2.0; keys[2].quat = csc_quat_axis_angle(0, 1, 0, 0.9);
    segs[0].turns = 1; segs[0].axis[0] = 0; segs[0].axis[1] = 0; segs[0].axis[2] = 1;
    segs[1].turns = -1; segs[1].axis[0] = 0; segs[1].axis[1] = 1; segs[1].axis[2] = 0;
    segs[2].turns = 2; segs[2].axis[0] = 1; segs[2].axis[1] = 0; segs[2].axis[2] = 0;
    tr.period = 3.0; tr.key_count = 3; tr.keys = keys; tr.segments = segs;
    TASK_CHECK(csc_plan_create(&tr, &p0) == CSC_OK);

    for (pi = 0; pi < 4; ++pi) {
        csc_keyframe k2[3];
        csc_track tr2 = tr;
        csc_plan *p = NULL;
        int i;
        for (i = 0; i < 3; ++i) {
            k2[i].time = keys[i].time;
            k2[i].quat.w = keys[i].quat.w * patterns[pi][i];
            k2[i].quat.x = keys[i].quat.x * patterns[pi][i];
            k2[i].quat.y = keys[i].quat.y * patterns[pi][i];
            k2[i].quat.z = keys[i].quat.z * patterns[pi][i];
        }
        tr2.keys = k2;
        TASK_CHECK(csc_plan_create(&tr2, &p) == CSC_OK);
        for (gi = 0; gi < (int)(sizeof(grid) / sizeof(grid[0])); ++gi) {
            csc_sample a, b;
            M3 ma, mb;
            double em, ew;
            TASK_CHECK(csc_query(p0, grid[gi], &a) == CSC_OK);
            TASK_CHECK(csc_query(p, grid[gi], &b) == CSC_OK);
            sample_m(&a, ma); sample_m(&b, mb);
            em = m_maxdiff(ma, mb);
            ew = v_maxdiff(a.omega, b.omega);
            if (em > worst_m) worst_m = em;
            if (ew > worst_w) worst_w = ew;
            TASK_CHECK(em < 1.0e-12);
            TASK_CHECK(ew < 1.0e-11);
            TASK_CHECK(v_maxdiff(a.axis, b.axis) < 1.0e-12);
            TASK_CHECK(fabs(a.angle - b.angle) < 1.0e-12);
        }
        csc_plan_destroy(p);
    }
    printf("  SIGN_INVARIANCE worst pose-matrix diff=%.3e worst omega diff=%.3e\n",
           worst_m, worst_w);
    csc_plan_destroy(p0);
    return 0;
}

/* ================================================================== */
/* group: boundary                                                     */
/* ================================================================== */

static int case_boundary_pi_ambiguity(void) {
    csc_keyframe keys[2];
    csc_segment segs[2] = { { 0, { 0, 0, 1 } }, { 0, { 0, 1, 0 } } };
    csc_track tr;
    csc_plan *p = NULL;
    csc_sample s;
    int rc;

    keys[0].time = 0.0; keys[0].quat = csc_quat_axis_angle(1, 0, 0, 0.0);
    keys[1].time = 1.0; keys[1].quat = csc_quat_axis_angle(1, 0, 0, CSC_PI);
    tr.period = 2.0; tr.key_count = 2; tr.keys = keys; tr.segments = segs;

    rc = csc_plan_create(&tr, &p);
    TASK_CHECK(rc == CSC_E_PI_AMBIGUOUS);
    TASK_CHECK(p == NULL);
    TASK_CHECK(csc_sample_track(&tr, 0.5, &s) == CSC_E_PI_AMBIGUOUS);
    printf("  PI_AMBIGUITY exact pi reported: %s\n", csc_strerror(rc));

    /* Within the +/-1e-6 window on the near side of pi. */
    keys[1].quat = csc_quat_axis_angle(1, 0, 0, CSC_PI - 5.0e-7);
    TASK_CHECK(csc_plan_create(&tr, &p) == CSC_E_PI_AMBIGUOUS);

    /* Just outside the window is accepted and the directed x axis is
     * recovered stably. */
    keys[1].quat = csc_quat_axis_angle(1, 0, 0, CSC_PI - 2.0e-6);
    TASK_CHECK(csc_plan_create(&tr, &p) == CSC_OK);
    TASK_CHECK(p != NULL);
    TASK_CHECK(csc_query(p, 0.5, &s) == CSC_OK);
    TASK_CHECK(fabs(s.axis[0] - 1.0) < 1.0e-6);
    TASK_CHECK(fabs(s.axis[1]) < 1.0e-6 && fabs(s.axis[2]) < 1.0e-6);
    csc_plan_destroy(p);

    /* Exactly pi supplied as the literal antipodal quaternion too. */
    keys[1].quat.w = 0.0; keys[1].quat.x = 1.0; keys[1].quat.y = 0.0; keys[1].quat.z = 0.0;
    TASK_CHECK(csc_plan_create(&tr, &p) == CSC_E_PI_AMBIGUOUS);
    return 0;
}

static int case_boundary_near_coincident_fallback_and_real_endpoints(void) {
    csc_keyframe keys[2];
    csc_segment full_segs[2], base_segs[2];
    csc_track tr, btr;
    csc_plan *pf = NULL, *pb = NULL;
    csc_sample sf, sb;
    M3 mf, mb, mbt, diff, expected, k1m;
    double err;

    /* Segment 0 endpoints differ by only 5e-7 rad about x (<= 1e-6):
     * the extra axis must be the caller's +y, while B still goes through
     * the two real endpoints (no snapping to identity). */
    keys[0].time = 0.0; keys[0].quat = csc_quat_axis_angle(0, 0, 0, 0.0);
    keys[1].time = 1.0; keys[1].quat = csc_quat_axis_angle(1, 0, 0, 5.0e-7);
    full_segs[0].turns = 2; full_segs[0].axis[0] = 0; full_segs[0].axis[1] = 1; full_segs[0].axis[2] = 0;
    full_segs[1].turns = 0; full_segs[1].axis[0] = 0; full_segs[1].axis[1] = 0; full_segs[1].axis[2] = 1;
    base_segs[0] = full_segs[0]; base_segs[0].turns = 0;
    base_segs[1] = full_segs[1]; base_segs[1].turns = 0;
    tr.period = 2.0; tr.key_count = 2; tr.keys = keys; tr.segments = full_segs;
    btr = tr; btr.segments = base_segs;

    TASK_CHECK(csc_plan_create(&tr, &pf) == CSC_OK);
    TASK_CHECK(csc_plan_create(&btr, &pb) == CSC_OK);

    /* t=0.25 in segment 0: smoothstep factor 5/32 of K=4pi -> theta=5pi/8;
     * axis is the caller y. */
    TASK_CHECK(csc_query(pf, 0.25, &sf) == CSC_OK);
    TASK_CHECK(fabs(sf.axis[0]) < 1e-12 &&
               fabs(sf.axis[1] - 1.0) < 1e-12 &&
               fabs(sf.axis[2]) < 1e-12);
    TASK_CHECK(fabs(sf.angle - 5.0 * CSC_PI / 8.0) < 1.0e-9);
    TASK_CHECK(csc_query(pb, 0.25, &sb) == CSC_OK);
    sample_m(&sf, mf); sample_m(&sb, mb);
    m_transpose(mb, mbt); m_mul(mf, mbt, diff);
    rod_m(sf.axis, sf.angle, expected);
    err = m_maxdiff(diff, expected);
    TASK_CHECK(err < 1.0e-9);
    printf("  NEAR_COINCIDENT fallback y used; composition err=%.3e angle=%.6f\n",
           err, sf.angle);

    /* At the real keyframe t=1 the pose equals the real (slightly
     * non-identity) endpoint quaternion. */
    TASK_CHECK(csc_query(pf, 1.0, &sf) == CSC_OK);
    sample_m(&sf, mf);
    q_to_m(&keys[1].quat, k1m);
    err = m_maxdiff(mf, k1m);
    TASK_CHECK(err < 1.0e-11);
    {
        M3 id; m_identity(id);
        TASK_CHECK(m_maxdiff(k1m, id) > 1.0e-8); /* genuinely not snapped */
    }
    printf("  NEAR_COINCIDENT real endpoint retained maxerr=%.3e (and differs from identity)\n", err);

    /* Exact-coincident endpoints (identical key quaternions, n=2): both
     * segments use their caller axes; a pure-ish spin track still works. */
    {
        csc_keyframe k2[2] = { { 0.0, { 1, 0, 0, 0 } }, { 1.0, { 1, 0, 0, 0 } } };
        csc_segment s2[2] = { { 1, { 0, 1, 0 } }, { 1, { 0, 0, 1 } } };
        csc_track t2 = { 2.0, 2, k2, s2 };
        csc_plan *p2 = NULL;
        csc_sample x;
        TASK_CHECK(csc_plan_create(&t2, &p2) == CSC_OK);
        TASK_CHECK(csc_query(p2, 0.5, &x) == CSC_OK);
        TASK_CHECK(x.segment == 0);
        TASK_CHECK(fabs(x.axis[1] - 1.0) < 1e-12);
        /* zero endpoint derivatives at the y/z joint -> smoothstep mid
         * angle = K/2 = pi about y -> Rot(y,pi). */
        TASK_CHECK(fabs(x.angle - CSC_PI) < 1.0e-10);
        csc_plan_destroy(p2);
    }
    csc_plan_destroy(pf);
    csc_plan_destroy(pb);
    return 0;
}

static int case_boundary_invalid_arguments_and_zero_axis(void) {
    csc_keyframe good_keys[1] = { { 0.0, { 1, 0, 0, 0 } } };
    csc_segment good_segs[1] = { { 0, { 0, 0, 1 } } };
    csc_track good = { 1.0, 1, good_keys, good_segs };
    csc_plan *p = NULL;
    csc_sample s;
    int i;

    TASK_CHECK(csc_plan_create(NULL, &p) == CSC_E_ARG);
    TASK_CHECK(csc_plan_create(&good, NULL) == CSC_E_ARG);
    TASK_CHECK(csc_sample_track(NULL, 0.0, &s) == CSC_E_ARG);
    TASK_CHECK(csc_plan_create(&good, &p) == CSC_OK);
    TASK_CHECK(csc_query(p, 0.0, NULL) == CSC_E_ARG);
    TASK_CHECK(csc_query(NULL, 0.0, &s) == CSC_E_ARG);
    TASK_CHECK(csc_query(p, NAN, &s) == CSC_E_ARG);
    csc_plan_destroy(p);

    /* period must be positive and finite. */
    {
        csc_track t = good; t.period = 0.0;
        TASK_CHECK(csc_plan_create(&t, &p) == CSC_E_ARG);
        t.period = -1.0;
        TASK_CHECK(csc_plan_create(&t, &p) == CSC_E_ARG);
    }
    /* key count / arrays. */
    {
        csc_track t = good; t.key_count = 0;
        TASK_CHECK(csc_plan_create(&t, &p) == CSC_E_ARG);
        t.key_count = 1; t.keys = NULL;
        TASK_CHECK(csc_plan_create(&t, &p) == CSC_E_ARG);
        t.keys = good_keys; t.segments = NULL;
        TASK_CHECK(csc_plan_create(&t, &p) == CSC_E_ARG);
    }
    /* non-unit quaternion. */
    {
        csc_keyframe k[1] = { { 0.0, { 2.0, 0.0, 0.0, 0.0 } } };
        csc_track t = { 1.0, 1, k, good_segs };
        TASK_CHECK(csc_plan_create(&t, &p) == CSC_E_ARG);
    }
    /* time outside [0, period) and non-increasing times. */
    {
        csc_keyframe k[2] = { { 0.0, { 1, 0, 0, 0 } }, { 1.0, { 1, 0, 0, 0 } } };
        csc_segment sg[2] = { { 0, { 0, 0, 1 } }, { 0, { 0, 0, 1 } } };
        csc_track t = { 2.0, 2, k, sg };
        k[1].time = 2.0;
        TASK_CHECK(csc_plan_create(&t, &p) == CSC_E_ARG); /* time == period */
        k[1].time = -0.1;
        TASK_CHECK(csc_plan_create(&t, &p) == CSC_E_ARG);
        k[1].time = 0.0;
        TASK_CHECK(csc_plan_create(&t, &p) == CSC_E_ARG); /* equal times */
    }
    /* zero / non-finite fallback axis is CSC_E_AXIS. */
    {
        csc_segment sg[1] = { { 1, { 0.0, 0.0, 0.0 } } };
        csc_track t = { 1.0, 1, good_keys, sg };
        TASK_CHECK(csc_plan_create(&t, &p) == CSC_E_AXIS);
        sg[0].axis[0] = NAN;
        TASK_CHECK(csc_plan_create(&t, &p) == CSC_E_AXIS);
    }
    /* error strings are defined for every code. */
    for (i = 0; i <= CSC_E_NOMEM; ++i) {
        const char *msg = csc_strerror(i);
        TASK_CHECK(msg != NULL && msg[0] != '\0');
    }
    printf("  INVALID_ARGS all rejection paths returned the documented codes\n");
    return 0;
}

static int case_boundary_time_wrap_and_stateless(void) {
    csc_keyframe keys[2];
    csc_segment segs[2];
    csc_track tr;
    csc_plan *p = NULL;
    csc_sample a, b;
    M3 ma, mb;
    int m;

    keys[0].time = 0.0; keys[0].quat = csc_quat_axis_angle(1, 0, 0, 0.0);
    keys[1].time = 1.0; keys[1].quat = csc_quat_axis_angle(1, 0, 0, 0.7);
    segs[0].turns = 1; segs[0].axis[0] = 0; segs[0].axis[1] = 0; segs[0].axis[2] = 1;
    segs[1].turns = 0; segs[1].axis[0] = 0; segs[1].axis[1] = 1; segs[1].axis[2] = 0;
    tr.period = 2.0; tr.key_count = 2; tr.keys = keys; tr.segments = segs;
    TASK_CHECK(csc_plan_create(&tr, &p) == CSC_OK);

    /* t + m*P is the same cyclic query for every integer m. */
    for (m = -2; m <= 2; ++m) {
        double t = 0.37 + (double)m * tr.period;
        TASK_CHECK(csc_query(p, t, &a) == CSC_OK);
        TASK_CHECK(csc_query(p, 0.37, &b) == CSC_OK);
        sample_m(&a, ma); sample_m(&b, mb);
        TASK_CHECK(m_maxdiff(ma, mb) < 1.0e-12);
        TASK_CHECK(v_maxdiff(a.omega, b.omega) < 1.0e-11);
    }
    /* Negative non-multiple wraps to the matching positive time. */
    TASK_CHECK(csc_query(p, -0.37, &a) == CSC_OK);
    TASK_CHECK(csc_query(p, 2.0 - 0.37, &b) == CSC_OK);
    TASK_CHECK(a.segment == b.segment && a.u == b.u);
    TASK_CHECK(v_maxdiff(a.omega, b.omega) < 1.0e-12);

    /* Exact period boundary reproduces the t=0 keyframe sample. */
    TASK_CHECK(csc_query(p, 2.0, &a) == CSC_OK);
    TASK_CHECK(csc_query(p, 0.0, &b) == CSC_OK);
    sample_m(&a, ma); sample_m(&b, mb);
    TASK_CHECK(m_maxdiff(ma, mb) < 1.0e-12);
    TASK_CHECK(v_maxdiff(a.omega, b.omega) < 1.0e-12);

    /* A large but finite time still evaluates (pure lookup, no state). */
    TASK_CHECK(csc_query(p, 123456.789, &a) == CSC_OK);
    TASK_CHECK(csc_query(p, 123456.789, &b) == CSC_OK);
    TASK_CHECK(v_maxdiff(a.omega, b.omega) == 0.0);
    csc_plan_destroy(p);
    return 0;
}

/* ================================================================== */
/* group: compatibility                                                */
/* ================================================================== */

static int case_compat_original_slerp_midpoint_and_euler(void) {
    /* Exact assertions from task_baseline/baseline.c: the open-ended
     * Graphics Gems slerp keeps its own shortest-arc convention. */
    GgQuat a = { 1.0, 0.0, 0.0, 0.0 };
    GgQuat b = { cos(CSC_PI / 4.0), 0.0, 0.0, sin(CSC_PI / 4.0) };
    GgQuat r;
    Quat q;

    slerp(0.5, &a, &b, &r, 0);
    TASK_CHECK(fabs(r.z - sin(CSC_PI / 8.0)) < 1.0e-6);
    TASK_CHECK(fabs(r.w - cos(CSC_PI / 8.0)) < 1.0e-6);
    q = Eul_ToQuat(Eul_(0.0f, 0.0f, (float)(CSC_PI / 4.0), EulOrdXYZs));
    TASK_CHECK(fabs((double)q.z - r.z) < 1.0e-6);
    TASK_CHECK(fabs((double)q.w - r.w) < 1.0e-6);
    printf("  COMPAT slerp midpoint z=%.9f (expected %.9f), Euler q.z=%.9f\n",
           r.z, sin(CSC_PI / 8.0), (double)q.z);
    return 0;
}

static int case_compat_original_slerp_spin_convention(void) {
    GgQuat a = { 1.0, 0.0, 0.0, 0.0 };
    GgQuat b = { cos(CSC_PI / 4.0), 0.0, 0.0, sin(CSC_PI / 4.0) };
    int spin;

    /* The old routine's `spin` adds spin*pi to its quaternion arc
     * parameter (one extra camera full turn per unit); its endpoints are
     * orientations, so alpha=1 always yields +/-b.  This convention is
     * intentionally left as-is and is NOT the cyclic module's convention. */
    for (spin = -2; spin <= 2; ++spin) {
        GgQuat r, r0;
        double n, dot;
        slerp(1.0, &a, &b, &r, spin);
        dot = r.w * b.w + r.x * b.x + r.y * b.y + r.z * b.z;
        TASK_CHECK(fabs(fabs(dot) - 1.0) < 1.0e-12);
        n = sqrt(r.w * r.w + r.x * r.x + r.y * r.y + r.z * r.z);
        TASK_CHECK(fabs(n - 1.0) < 1.0e-12);
        slerp(0.0, &a, &b, &r0, spin);
        TASK_CHECK(fabs(r0.w - 1.0) < 1.0e-12 &&
                   fabs(r0.x) < 1.0e-12 && fabs(r0.y) < 1.0e-12 &&
                   fabs(r0.z) < 1.0e-12);
    }

    /* Pinned numeric value for spin=1 at alpha=1/2: the long arc yields
     * (-cos(3pi/8), 0, 0, sin(3pi/8)). */
    {
        GgQuat r;
        slerp(0.5, &a, &b, &r, 1);
        TASK_CHECK(fabs(r.w + cos(3.0 * CSC_PI / 8.0)) < 1.0e-12);
        TASK_CHECK(fabs(r.z - sin(3.0 * CSC_PI / 8.0)) < 1.0e-12);
        printf("  COMPAT slerp spin=1 midpoint q=(%.12f,0,0,%.12f) per Graphics Gems arc\n",
               r.w, r.z);
    }
    return 0;
}

/* ------------------------------------------------------------------ */
/* registration: exactly the three mandated review groups               */
/* ------------------------------------------------------------------ */

const struct task_case task_cases[] = {
    { "normal", "single_axis_net_turns_and_uniform_speed",
      case_normal_single_axis_net_turns },
    { "normal", "coaxial_uniform_through_closure",
      case_normal_coaxial_uniform_through_closure },
    { "normal", "mixed_axis_baseline_difference_and_joint_velocity",
      case_normal_mixed_axis_baseline_diff_and_joints },
    { "normal", "same_directed_axis_averaging_rule",
      case_normal_same_axis_averaging },
    { "normal", "input_quaternion_sign_invariance",
      case_normal_quaternion_sign_invariance },

    { "boundary", "pi_ambiguity_rejected_with_tolerance",
      case_boundary_pi_ambiguity },
    { "boundary", "near_coincident_caller_axis_and_real_endpoints",
      case_boundary_near_coincident_fallback_and_real_endpoints },
    { "boundary", "invalid_arguments_and_zero_axis",
      case_boundary_invalid_arguments_and_zero_axis },
    { "boundary", "time_wrap_arbitrary_query_stateless",
      case_boundary_time_wrap_and_stateless },

    { "compatibility", "graphics_gems_slerp_midpoint_and_euler",
      case_compat_original_slerp_midpoint_and_euler },
    { "compatibility", "graphics_gems_slerp_spin_convention_unchanged",
      case_compat_original_slerp_spin_convention },
};

const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
