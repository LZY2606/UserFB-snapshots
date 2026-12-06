/*
 * cyclic_spin_camera.c - convention-explicit closed-loop cyclic camera pose.
 *
 * See cyclic_spin_camera.h for the full convention.  This file is meant to
 * sit next to the Graphics Gems III quaternion code (quatspin.c); it does
 * not modify or depend on the open-ended slerp routine there, whose own
 * spin convention remains untouched.
 *
 * The sampler is a pure function of (prepared immutable plan, query time):
 * every query rebuilds its segment state from the keyframe table, so the
 * camera may be queried forwards or backwards at any time without carrying
 * sampling state.
 */
#include "cyclic_spin_camera.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

/* ------------------------------------------------------------------ */
/* small vector / matrix / quaternion math                             */
/* ------------------------------------------------------------------ */

typedef double v3[3];
typedef double m3[3][3];

static double v3_dot(const double a[3], const double b[3]) {
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}

static void v3_cross(const double a[3], const double b[3], double out[3]) {
    out[0] = a[1] * b[2] - a[2] * b[1];
    out[1] = a[2] * b[0] - a[0] * b[2];
    out[2] = a[0] * b[1] - a[1] * b[0];
}

static double v3_norm(const double a[3]) {
    return sqrt(a[0] * a[0] + a[1] * a[1] + a[2] * a[2]);
}

static void v3_scale(const double a[3], double s, double out[3]) {
    out[0] = a[0] * s;
    out[1] = a[1] * s;
    out[2] = a[2] * s;
}

static void v3_add(const double a[3], const double b[3], double out[3]) {
    out[0] = a[0] + b[0];
    out[1] = a[1] + b[1];
    out[2] = a[2] + b[2];
}

static void m3_identity(m3 m) {
    memset(m, 0, sizeof(m3));
    m[0][0] = m[1][1] = m[2][2] = 1.0;
}

static void m3_mul(const m3 a, const m3 b, m3 out) {
    m3 tmp;
    int i, j, k;
    for (i = 0; i < 3; ++i)
        for (j = 0; j < 3; ++j) {
            double s = 0.0;
            for (k = 0; k < 3; ++k) s += a[i][k] * b[k][j];
            tmp[i][j] = s;
        }
    memcpy(out, tmp, sizeof(m3));
}

static void m3_vec(const m3 m, const double v[3], double out[3]) {
    int i;
    double tmp[3];
    for (i = 0; i < 3; ++i)
        tmp[i] = m[i][0] * v[0] + m[i][1] * v[1] + m[i][2] * v[2];
    memcpy(out, tmp, sizeof(tmp));
}

/* Skew-symmetric matrix [r]x such that [r]x * v = r cross v. */
static void skew_from_vec(const double r[3], m3 k) {
    k[0][0] = 0.0;      k[0][1] = -r[2];    k[0][2] = r[1];
    k[1][0] = r[2];     k[1][1] = 0.0;      k[1][2] = -r[0];
    k[2][0] = -r[1];    k[2][1] = r[0];     k[2][2] = 0.0;
}

void csc_quat_normalize(csc_quat *q) {
    double n = sqrt(q->w * q->w + q->x * q->x + q->y * q->y + q->z * q->z);
    if (n > 0.0) { q->w /= n; q->x /= n; q->y /= n; q->z /= n; }
}

csc_quat csc_quat_axis_angle(double ax, double ay, double az, double angle) {
    csc_quat q;
    double n = sqrt(ax * ax + ay * ay + az * az);
    double h, s;
    if (!(n > 0.0) || !isfinite(n)) { ax = 0.0; ay = 0.0; az = 1.0; n = 1.0; }
    ax /= n; ay /= n; az /= n;
    h = 0.5 * angle;
    s = sin(h);
    q.w = cos(h);
    q.x = s * ax;
    q.y = s * ay;
    q.z = s * az;
    return q;
}

/* Hamilton product: result represents R_a * R_b (apply b first). */
static csc_quat quat_mul(const csc_quat *a, const csc_quat *b) {
    csc_quat r;
    r.w = a->w * b->w - a->x * b->x - a->y * b->y - a->z * b->z;
    r.x = a->w * b->x + a->x * b->w + a->y * b->z - a->z * b->y;
    r.y = a->w * b->y - a->x * b->z + a->y * b->w + a->z * b->x;
    r.z = a->w * b->z + a->x * b->y - a->y * b->x + a->z * b->w;
    return r;
}

static csc_quat quat_conj(const csc_quat *q) {
    csc_quat r = *q;
    r.x = -r.x; r.y = -r.y; r.z = -r.z;
    return r;
}

void csc_quat_to_matrix(const csc_quat *q, m3 m) {
    double w = q->w, x = q->x, y = q->y, z = q->z;
    double xx = x * x, yy = y * y, zz = z * z;
    double xy = x * y, xz = x * z, yz = y * z;
    double wx = w * x, wy = w * y, wz = w * z;
    m[0][0] = 1.0 - 2.0 * (yy + zz);
    m[0][1] = 2.0 * (xy - wz);
    m[0][2] = 2.0 * (xz + wy);
    m[1][0] = 2.0 * (xy + wz);
    m[1][1] = 1.0 - 2.0 * (xx + zz);
    m[1][2] = 2.0 * (yz - wx);
    m[2][0] = 2.0 * (xz - wy);
    m[2][1] = 2.0 * (yz + wx);
    m[2][2] = 1.0 - 2.0 * (xx + yy);
}

void csc_matrix_to_quat(const m3 m, csc_quat *q) {
    double tr = m[0][0] + m[1][1] + m[2][2];
    if (tr > 0.0) {
        double s = 2.0 * sqrt(1.0 + tr);
        q->w = 0.25 * s;
        q->x = (m[2][1] - m[1][2]) / s;
        q->y = (m[0][2] - m[2][0]) / s;
        q->z = (m[1][0] - m[0][1]) / s;
    } else if (m[0][0] > m[1][1] && m[0][0] > m[2][2]) {
        double s = 2.0 * sqrt(1.0 + m[0][0] - m[1][1] - m[2][2]);
        q->w = (m[2][1] - m[1][2]) / s;
        q->x = 0.25 * s;
        q->y = (m[0][1] + m[1][0]) / s;
        q->z = (m[0][2] + m[2][0]) / s;
    } else if (m[1][1] > m[2][2]) {
        double s = 2.0 * sqrt(1.0 + m[1][1] - m[0][0] - m[2][2]);
        q->w = (m[0][2] - m[2][0]) / s;
        q->x = (m[0][1] + m[1][0]) / s;
        q->y = 0.25 * s;
        q->z = (m[1][2] + m[2][1]) / s;
    } else {
        double s = 2.0 * sqrt(1.0 + m[2][2] - m[0][0] - m[1][1]);
        q->w = (m[1][0] - m[0][1]) / s;
        q->x = (m[0][2] + m[2][0]) / s;
        q->y = (m[1][2] + m[2][1]) / s;
        q->z = 0.25 * s;
    }
    csc_quat_normalize(q);
    if (q->w < 0.0) { q->w = -q->w; q->x = -q->x; q->y = -q->y; q->z = -q->z; }
}

void csc_rodrigues(const double axis[3], double angle, m3 m) {
    double k[3], s, c;
    m3 K, K2;
    double n = v3_norm(axis);
    int i, j;
    if (n > 0.0) { k[0] = axis[0] / n; k[1] = axis[1] / n; k[2] = axis[2] / n; }
    else { k[0] = 0.0; k[1] = 0.0; k[2] = 1.0; }
    skew_from_vec(k, K);
    m3_mul(K, K, K2); /* K^2 */
    s = sin(angle); c = cos(angle);
    m3_identity(m);
    for (i = 0; i < 3; ++i)
        for (j = 0; j < 3; ++j)
            m[i][j] += s * K[i][j] + (1.0 - c) * K2[i][j];
}

/* Rotation matrix from a rotation vector r (axis * angle, angle = |r|).
 * Uses the skew matrix of r directly so small vectors stay stable. */
static void rotvec_to_matrix(const double r[3], m3 m) {
    double phi = v3_norm(r);
    m3 K, K2;
    double c1, c2;
    int i, j;
    skew_from_vec(r, K);
    m3_mul(K, K, K2);
    if (phi < 1.0e-12) {
        /* sin(phi)/phi -> 1, (1-cos phi)/phi^2 -> 1/2 */
        c1 = 1.0;
        c2 = 0.5;
    } else {
        c1 = sin(phi) / phi;
        c2 = (1.0 - cos(phi)) / (phi * phi);
    }
    m3_identity(m);
    for (i = 0; i < 3; ++i)
        for (j = 0; j < 3; ++j)
            m[i][j] += c1 * K[i][j] + c2 * K2[i][j];
}

/* Left Jacobian J_l(r) applied to v:
 *   d exp([r]x)/dt * exp(-[r]x) = [J_l(r) rdot]x  (world angular velocity). */
static void jl_apply(const double r[3], const double v[3], double out[3]) {
    double phi = v3_norm(r);
    double cx[3], cxx[3];
    if (phi < 1.0e-10) {
        /* J_l = I + 1/2 [r]x + 1/6 [r]x^2 + O(phi^3) */
        v3_cross(r, v, cx);
        v3_cross(r, cx, cxx);
        out[0] = v[0] + 0.5 * cx[0] + (1.0 / 6.0) * cxx[0];
        out[1] = v[1] + 0.5 * cx[1] + (1.0 / 6.0) * cxx[1];
        out[2] = v[2] + 0.5 * cx[2] + (1.0 / 6.0) * cxx[2];
        return;
    }
    v3_cross(r, v, cx);
    v3_cross(r, cx, cxx);
    {
        double c1 = (1.0 - cos(phi)) / (phi * phi);
        double c2 = (phi - sin(phi)) / (phi * phi * phi);
        out[0] = v[0] + c1 * cx[0] + c2 * cxx[0];
        out[1] = v[1] + c1 * cx[1] + c2 * cxx[1];
        out[2] = v[2] + c1 * cx[2] + c2 * cxx[2];
    }
}

/* J_l(r)^{-1} applied to v, used to choose Hermite end tangents that
 * realise a prescribed world angular velocity at r(1) = rho. */
static void jl_inv_apply(const double r[3], const double v[3], double out[3]) {
    double phi = v3_norm(r);
    double cx[3], cxx[3];
    if (phi < 1.0e-10) {
        v3_cross(r, v, cx);
        v3_cross(r, cx, cxx);
        /* J_l^{-1} = I - 1/2 [r]x + 1/12 [r]x^2 + O(phi^3) */
        out[0] = v[0] - 0.5 * cx[0] + (1.0 / 12.0) * cxx[0];
        out[1] = v[1] - 0.5 * cx[1] + (1.0 / 12.0) * cxx[1];
        out[2] = v[2] - 0.5 * cx[2] + (1.0 / 12.0) * cxx[2];
        return;
    }
    v3_cross(r, v, cx);
    v3_cross(r, cx, cxx);
    {
        double coef = 1.0 / (phi * phi) *
                      (1.0 - (phi * sin(phi)) / (2.0 * (1.0 - cos(phi))));
        out[0] = v[0] - 0.5 * cx[0] + coef * cxx[0];
        out[1] = v[1] - 0.5 * cx[1] + coef * cxx[1];
        out[2] = v[2] - 0.5 * cx[2] + coef * cxx[2];
    }
}

/* Cubic Hermite scalar curve with p(0)=p0, p(1)=p1 and derivatives
 * m0 = p'(0), m1 = p'(1) with respect to u.  Also returns dp/du. */
static void hermite_scalar(double p0, double p1, double m0, double m1,
                           double u, double *val, double *dval) {
    double u2 = u * u, u3 = u2 * u;
    double h00 = 2.0 * u3 - 3.0 * u2 + 1.0;
    double h10 = u3 - 2.0 * u2 + u;
    double h01 = -2.0 * u3 + 3.0 * u2;
    double h11 = u3 - u2;
    *val = h00 * p0 + h10 * m0 + h01 * p1 + h11 * m1;
    *dval = (6.0 * u2 - 6.0 * u) * p0
          + (3.0 * u2 - 4.0 * u + 1.0) * m0
          + (6.0 * u - 6.0 * u2) * p1
          + (3.0 * u2 - 2.0 * u) * m1;
}

/* ------------------------------------------------------------------ */
/* plan                                                                */
/* ------------------------------------------------------------------ */

#define CSC_AXIS_SAME_DOT_EPS 1.0e-10

typedef struct {
    double duration;        /* d_i seconds */
    double end_angle;       /* K_i = 2*pi*turns_i (unwrapped extra end) */
    double axis[3];         /* directed extra axis actually used, unit */
    double m0;              /* theta_i'(0) w.r.t. u */
    double m1;              /* theta_i'(1) w.r.t. u */
    double rho[3];          /* canonical principal rotation vector A_i->B_i */
    double rv0[3];          /* r_i'(0) for the baseline Hermite curve */
    double rv1[3];          /* r_i'(1) for the baseline Hermite curve */
    double ebar[3];         /* segment average extra world angular velocity */
    double vbar[3];         /* segment average baseline world angular velocity */
} csc_seg_plan;

typedef struct {
    double E[3];            /* shared extra boundary angular velocity */
    double W[3];            /* shared baseline boundary world angular velocity */
} csc_joint_plan;

struct csc_plan {
    const csc_track *track;
    size_t n;
    csc_seg_plan *seg;
    csc_joint_plan *joint;
};

const char *csc_strerror(int status) {
    switch (status) {
    case CSC_OK: return "ok";
    case CSC_E_ARG: return "invalid cyclic spin camera track or argument";
    case CSC_E_AXIS: return "fallback segment axis must be a nonzero finite vector";
    case CSC_E_PI_AMBIGUOUS:
        return "segment principal angle is within 1e-6 rad of pi; directed axis ambiguous";
    case CSC_E_NOMEM: return "out of memory";
    default: return "unknown cyclic spin camera error";
    }
}

static int quat_is_unit(const csc_quat *q) {
    double n2 = q->w * q->w + q->x * q->x + q->y * q->y + q->z * q->z;
    return isfinite(q->w) && isfinite(q->x) && isfinite(q->y) && isfinite(q->z)
        && fabs(n2 - 1.0) <= CSC_QUAT_UNIT_TOL;
}

int csc_plan_create(const csc_track *track, csc_plan **out_plan) {
    csc_plan *plan;
    size_t i, j, n;

    if (out_plan == NULL) return CSC_E_ARG;
    *out_plan = NULL;
    if (track == NULL || track->keys == NULL || track->segments == NULL)
        return CSC_E_ARG;
    n = track->key_count;
    if (n == 0 || n > 100000) return CSC_E_ARG;
    if (!isfinite(track->period) || !(track->period > 0.0)) return CSC_E_ARG;

    for (i = 0; i < n; ++i) {
        const csc_keyframe *k = &track->keys[i];
        const csc_segment *s = &track->segments[i];
        double an;
        if (!isfinite(k->time) || k->time < 0.0 || k->time >= track->period)
            return CSC_E_ARG;
        if (i > 0 && k->time <= track->keys[i - 1].time) return CSC_E_ARG;
        if (!quat_is_unit(&k->quat)) return CSC_E_ARG;
        if (!isfinite(s->axis[0]) || !isfinite(s->axis[1]) || !isfinite(s->axis[2]))
            return CSC_E_AXIS;
        an = v3_norm(s->axis);
        if (!(an >= CSC_AXIS_NORM_MIN)) return CSC_E_AXIS;
    }

    plan = (csc_plan *)calloc(1, sizeof(*plan));
    if (plan == NULL) return CSC_E_NOMEM;
    plan->track = track;
    plan->n = n;
    plan->seg = (csc_seg_plan *)calloc(n, sizeof(csc_seg_plan));
    plan->joint = (csc_joint_plan *)calloc(n, sizeof(csc_joint_plan));
    if (plan->seg == NULL || plan->joint == NULL) {
        free(plan->seg); free(plan->joint); free(plan);
        return CSC_E_NOMEM;
    }

    /* Pass 1: per-segment principal relative rotation, axis, duration,
     * average velocities.  Everything here is invariant to the sign of
     * either endpoint quaternion because the relative quaternion is
     * canonicalised to w >= 0 before the axis/angle are read. */
    for (i = 0; i < n; ++i) {
        csc_seg_plan *sp = &plan->seg[i];
        const csc_keyframe *ka = &track->keys[i];
        const csc_keyframe *kb = &track->keys[(i + 1) % n];
        const csc_segment *si = &track->segments[i];
        csc_quat qa = ka->quat;
        csc_quat qb = kb->quat;
        csc_quat qrel, qai;
        double sw, alpha;
        double paxis[3];

        if (i + 1 < n)
            sp->duration = kb->time - ka->time;
        else
            sp->duration = track->period + track->keys[0].time - ka->time;

        qai = quat_conj(&qa);
        qrel = quat_mul(&qb, &qai);   /* R_end * R_start^{-1} in world frame */
        if (qrel.w < 0.0) {           /* canonical hemisphere: w >= 0 */
            qrel.w = -qrel.w; qrel.x = -qrel.x;
            qrel.y = -qrel.y; qrel.z = -qrel.z;
        }
        sw = sqrt(qrel.x * qrel.x + qrel.y * qrel.y + qrel.z * qrel.z);
        alpha = 2.0 * atan2(sw, qrel.w);   /* principal angle in [0, pi] */

        if (fabs(alpha - CSC_PI) <= CSC_PI_AMBIGUITY_EPS) {
            csc_plan_destroy(plan);
            return CSC_E_PI_AMBIGUOUS;
        }

        /* Canonical principal rotation vector rho = alpha * axis.  The
         * factor alpha/sw tends to 2 as alpha -> 0, so compute it stably. */
        if (sw > 1.0e-15) {
            double k = alpha / sw;
            sp->rho[0] = qrel.x * k;
            sp->rho[1] = qrel.y * k;
            sp->rho[2] = qrel.z * k;
            paxis[0] = qrel.x / sw;
            paxis[1] = qrel.y / sw;
            paxis[2] = qrel.z / sw;
        } else {
            sp->rho[0] = 2.0 * qrel.x;
            sp->rho[1] = 2.0 * qrel.y;
            sp->rho[2] = 2.0 * qrel.z;
            paxis[0] = 0.0; paxis[1] = 0.0; paxis[2] = 1.0;
        }

        if (alpha <= CSC_NEAR_COINCIDENT_EPS) {
            /* Nearly coincident endpoints: the directed principal axis is
             * not stable; the caller supplies the world direction. */
            double an = v3_norm(si->axis);
            sp->axis[0] = si->axis[0] / an;
            sp->axis[1] = si->axis[1] / an;
            sp->axis[2] = si->axis[2] / an;
        } else {
            sp->axis[0] = paxis[0];
            sp->axis[1] = paxis[1];
            sp->axis[2] = paxis[2];
        }

        sp->end_angle = 2.0 * CSC_PI * (double)si->turns;
        {
            double rate = sp->end_angle / sp->duration;
            v3_scale(sp->axis, rate, sp->ebar);
        }
        v3_scale(sp->rho, 1.0 / sp->duration, sp->vbar);
    }

    /* Pass 2: shared joint boundary velocities.  Joint j sits at keyframe
     * j; incoming segment is (j-1 mod n), outgoing is j. */
    for (j = 0; j < n; ++j) {
        size_t in = (j + n - 1) % n;
        size_t out = j;
        csc_joint_plan *jp = &plan->joint[j];
        double d = v3_dot(plan->seg[in].axis, plan->seg[out].axis);
        if (d >= 1.0 - CSC_AXIS_SAME_DOT_EPS) {
            /* Same directed axis: average the two segment average extra
             * angular velocities; both sides use this one vector. */
            double tmp[3];
            v3_add(plan->seg[in].ebar, plan->seg[out].ebar, tmp);
            v3_scale(tmp, 0.5, jp->E);
        } else {
            /* Different axes (including opposite directions): the extra
             * boundary velocity vanishes; B(t) keeps continuity. */
            jp->E[0] = jp->E[1] = jp->E[2] = 0.0;
        }
        v3_add(plan->seg[in].vbar, plan->seg[out].vbar, jp->W);
        v3_scale(jp->W, 0.5, jp->W);
    }

    /* Pass 3: Hermite endpoint derivatives for every segment. */
    for (i = 0; i < n; ++i) {
        csc_seg_plan *sp = &plan->seg[i];
        size_t end_j = (i + 1) % n;
        const csc_joint_plan *j0 = &plan->joint[i];
        const csc_joint_plan *j1 = &plan->joint[end_j];

        sp->m0 = sp->duration * v3_dot(j0->E, sp->axis);
        sp->m1 = sp->duration * v3_dot(j1->E, sp->axis);

        v3_scale(j0->W, sp->duration, sp->rv0);
        jl_inv_apply(sp->rho, j1->W, sp->rv1);
        v3_scale(sp->rv1, sp->duration, sp->rv1);
    }

    *out_plan = plan;
    return CSC_OK;
}

void csc_plan_destroy(csc_plan *plan) {
    if (plan == NULL) return;
    free(plan->seg);
    free(plan->joint);
    free(plan);
}

/* ------------------------------------------------------------------ */
/* query                                                               */
/* ------------------------------------------------------------------ */

int csc_query(const csc_plan *plan, double time, csc_sample *out) {
    const csc_track *tr;
    size_t n, seg;
    double tw, tu, u;
    const csc_seg_plan *sp;
    const csc_keyframe *ka;
    csc_quat qa;
    m3 RA, Rr, Re, Bm, Qm;
    double r[3], drdu[3], rdot[3], bomega[3];
    double theta, dtheta_du, theta_dot;
    double eomega[3], rotated_b[3];
    int i;

    if (plan == NULL || out == NULL) return CSC_E_ARG;
    if (!isfinite(time)) return CSC_E_ARG;
    tr = plan->track;
    n = plan->n;

    /* Wrap any time onto [0, period) with a floor cycle index, so negative
     * and over-period queries map exactly onto the loop. */
    {
        double cyc = floor(time / tr->period);
        tw = time - cyc * tr->period;
        if (tw < 0.0) tw += tr->period; /* defensive; floor already prevents it */
        if (tw >= tr->period) tw -= tr->period;
    }

    if (tw < tr->keys[0].time) {
        /* Before the first key time inside the cycle: this is the tail of
         * the wrap segment, whose unwrapped coordinate is period + tw. */
        seg = n - 1;
        tu = tr->period + tw;
    } else if (tw >= tr->keys[n - 1].time) {
        seg = n - 1;
        tu = tw;
    } else {
        seg = 0;
        for (i = 0; i + 1 < (int)n; ++i) {
            if (tw < tr->keys[i + 1].time) { seg = (size_t)i; break; }
        }
        tu = tw;
    }

    sp = &plan->seg[seg];
    u = (tu - tr->keys[seg].time) / sp->duration;
    if (u < 0.0) u = 0.0;
    if (u > 1.0) u = 1.0;

    ka = &tr->keys[seg];
    qa = ka->quat;
    csc_quat_to_matrix(&qa, RA);

    /* Baseline B(u) = Rot(r(u)) * R_start, with r a cubic Hermite curve
     * through 0 and the canonical principal rotation vector rho and with
     * endpoint tangents realising the shared joint world velocities W. */
    {
        hermite_scalar(0.0, sp->rho[0], sp->rv0[0], sp->rv1[0], u, &r[0], &drdu[0]);
        hermite_scalar(0.0, sp->rho[1], sp->rv0[1], sp->rv1[1], u, &r[1], &drdu[1]);
        hermite_scalar(0.0, sp->rho[2], sp->rv0[2], sp->rv1[2], u, &r[2], &drdu[2]);
    }
    rotvec_to_matrix(r, Rr);
    m3_mul(Rr, RA, Bm);

    /* Extra unwrapped spin theta(u): cubic Hermite with the mandated
     * endpoint angles and joint velocity derivatives. */
    hermite_scalar(0.0, sp->end_angle, sp->m0, sp->m1, u, &theta, &dtheta_du);
    theta_dot = dtheta_du / sp->duration;
    v3_scale(sp->axis, theta_dot, eomega);

    csc_rodrigues(sp->axis, theta, Re);
    m3_mul(Re, Bm, Qm);

    /* World angular velocity of B: J_l(r) * (dr/du / d). */
    v3_scale(drdu, 1.0 / sp->duration, rdot);
    jl_apply(r, rdot, bomega);

    /* Q = Re * B with Re a world-space left rotation:
     * omega_Q = omega_Re + Re * omega_B. */
    m3_vec(Re, bomega, rotated_b);
    for (i = 0; i < 3; ++i) out->omega[i] = eomega[i] + rotated_b[i];
    for (i = 0; i < 3; ++i) {
        out->base_omega[i] = bomega[i];
        out->extra_omega[i] = eomega[i];
        out->axis[i] = sp->axis[i];
    }

    csc_matrix_to_quat(Qm, &out->pose);
    out->angle = theta;
    out->segment = seg;
    out->u = u;
    return CSC_OK;
}

int csc_sample_track(const csc_track *track, double time, csc_sample *out) {
    csc_plan *plan = NULL;
    int rc = csc_plan_create(track, &plan);
    if (rc != CSC_OK) return rc;
    rc = csc_query(plan, time, out);
    csc_plan_destroy(plan);
    return rc;
}
