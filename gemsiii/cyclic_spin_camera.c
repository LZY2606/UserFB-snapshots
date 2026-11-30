/*
 * cyclic_spin_camera.c
 *
 * Closed-loop attitude sampling with explicit extra full turns.
 *
 * The curve is periodic.  Numbering key frames modulo n, every segment i
 * (from key i to key i+1, the last segment closing back onto key 0 one
 * period later) obeys:
 *
 *      Q(t) = R(a_i, phi_i(t)) * B(t)
 *
 *   - B(t) is the spin-free closed baseline: a cyclic quaternion squad
 *     spline through every real key frame.  It has continuous world-space
 *     angular velocity at every joint and is independent of the spins.
 *   - a_i is a fixed world-space axis: the principal (shortest-arc)
 *     rotation axis carrying the start pose onto the end pose, or the
 *     caller supplied fallback axis when the principal angle is at most
 *     1e-6 rad.  Segments whose principal angle lies within 1e-6 rad of
 *     pi are rejected, because no oriented axis can be chosen stably.
 *   - phi_i is the continuously unwrapped extra angle: 0 at the segment
 *     start, 2*pi*spin_i (signed) at its end, shaped by a cubic Hermite
 *     polynomial whose endpoint slopes implement the joint rules.
 *
 * Joint rules for the extra angular velocity (the squad baseline already
 * carries continuous velocity of its own):
 *
 *   - neighbouring segments whose axes point the same way (positive dot)
 *     and which both carry spins share one extra rate at the joint, the
 *     arithmetic mean of their two average rates;
 *   - otherwise (different axes, or a neighbour with zero spin, which has
 *     no spin degrees of freedom) the extra rate is zero at the joint and
 *     continuity is left to B(t).
 *
 * With one axis, equal durations and equal spin counts every joint slope
 * equals the constant average rate, so phi is linear in time and the pure
 * rotation stays uniform, including across the closing joint.
 *
 * All outputs are pure functions of the built curve; sampling keeps no
 * per-query state and may run forwards, backwards or across any number of
 * periods.  Input key quaternions are sign-normalised on input, so
 * negating any of them changes neither the output poses nor the output
 * world angular velocities.
 */
#include "cyclic_spin_camera.h"

#include <math.h>
#include <stdlib.h>

#define CSC_EPS         1.0e-6      /* principal angle thresholds (rad) */
#define CSC_UNIT_EPS    1.0e-8      /* unit quaternion tolerance */
#define CSC_AXIS_EPS    1.0e-12     /* rejectable fallback axis length */
#define CSC_FD_EPS      1.0e-6      /* central difference step in alpha */

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

struct CscCurve {
    size_t n;
    double period;
    double t0;
    CscQuat *key;                 /* sign-normalised key frames */
    CscQuat *squad_s;             /* squad tangent control points */
    double *t_start;
    double *t_end;
    double *dur;
    double *axes;                /* flat n x 3 world spin axes */
    int *spin;
    double *phi_end;              /* 2*pi*spin_i */
    double *dphi_da0;             /* dphi/dalpha at segment start */
    double *dphi_da1;             /* dphi/dalpha at segment end */
};

/* ---------- small quaternion helpers ---------- */

static CscQuat q_mul(CscQuat a, CscQuat b) {
    CscQuat r;
    r.w = a.w*b.w - a.x*b.x - a.y*b.y - a.z*b.z;
    r.x = a.w*b.x + a.x*b.w + a.y*b.z - a.z*b.y;
    r.y = a.w*b.y - a.x*b.z + a.y*b.w + a.z*b.x;
    r.z = a.w*b.z + a.x*b.y - a.y*b.x + a.z*b.w;
    return r;
}

static CscQuat q_conj(CscQuat q) {
    CscQuat r = { q.w, -q.x, -q.y, -q.z };
    return r;
}

static double q_norm(CscQuat q) {
    return sqrt(q.w*q.w + q.x*q.x + q.y*q.y + q.z*q.z);
}

static CscQuat q_unit(CscQuat q) {
    double k = 1.0 / q_norm(q);
    CscQuat r = { q.w*k, q.x*k, q.y*k, q.z*k };
    return r;
}

/* Logarithm at identity: q = (cos theta, u sin theta) -> theta * u. */
static void q_log(CscQuat q, double v[3]) {
    double vn = sqrt(q.x*q.x + q.y*q.y + q.z*q.z);
    double theta = atan2(vn, q.w);           /* [0, pi] */
    double k = (vn > 1.0e-15) ? theta / vn : 1.0;
    v[0] = q.x*k; v[1] = q.y*k; v[2] = q.z*k;
}

/* Inverse of q_log. */
static CscQuat q_exp(const double v[3]) {
    double theta = sqrt(v[0]*v[0] + v[1]*v[1] + v[2]*v[2]);
    double k = (theta > 1.0e-15) ? sin(theta) / theta : 1.0;
    CscQuat r = { cos(theta), v[0]*k, v[1]*k, v[2]*k };
    return r;
}

/* Shortest-arc unit slerp; also reports dq/dalpha. */
static CscQuat slerp_deriv(CscQuat p0, CscQuat p1, double alpha,
                           CscQuat *dq) {
    CscQuat q, d;
    if (p0.w*p1.w + p0.x*p1.x + p0.y*p1.y + p0.z*p1.z < 0.0) {
        p1.w = -p1.w; p1.x = -p1.x; p1.y = -p1.y; p1.z = -p1.z;
    }
    double vx = p1.x - p0.x, vy = p1.y - p0.y, vz = p1.z - p0.z;
    double vw = p1.w - p0.w;
    double dot = p0.w*p1.w + p0.x*p1.x + p0.y*p1.y + p0.z*p1.z;
    if (dot > 1.0) dot = 1.0;
    if (dot < -1.0) dot = -1.0;
    double theta = atan2(sqrt(fmax(0.0, 1.0 - dot*dot)), dot);
    if (theta < 1.0e-10) {
        /* normalised linear interpolation */
        double lw = (1.0 - alpha)*p0.w + alpha*p1.w;
        double lx = (1.0 - alpha)*p0.x + alpha*p1.x;
        double ly = (1.0 - alpha)*p0.y + alpha*p1.y;
        double lz = (1.0 - alpha)*p0.z + alpha*p1.z;
        double ln = sqrt(lw*lw + lx*lx + ly*ly + lz*lz);
        q.w = lw/ln; q.x = lx/ln; q.y = ly/ln; q.z = lz/ln;
        double dot = lw*vw + lx*vx + ly*vy + lz*vz;
        d.w = vw/ln - lw*dot/(ln*ln*ln);
        d.x = vx/ln - lx*dot/(ln*ln*ln);
        d.y = vy/ln - ly*dot/(ln*ln*ln);
        d.z = vz/ln - lz*dot/(ln*ln*ln);
    } else {
        double s = sin(theta);
        double b0 = sin((1.0 - alpha)*theta) / s;
        double b1 = sin(alpha*theta) / s;
        q.w = b0*p0.w + b1*p1.w;
        q.x = b0*p0.x + b1*p1.x;
        q.y = b0*p0.y + b1*p1.y;
        q.z = b0*p0.z + b1*p1.z;
        double k0 = -theta*cos((1.0 - alpha)*theta) / s;
        double k1 =  theta*cos(alpha*theta) / s;
        d.w = k0*p0.w + k1*p1.w;
        d.x = k0*p0.x + k1*p1.x;
        d.y = k0*p0.y + k1*p1.y;
        d.z = k0*p0.z + k1*p1.z;
    }
    if (dq) *dq = d;
    return q;
}

static CscQuat slerp_q(CscQuat p0, CscQuat p1, double alpha) {
    return slerp_deriv(p0, p1, alpha, NULL);
}

/* Cyclic squad interpolation on segment i. */
static CscQuat squad_eval(const CscCurve *c, size_t i, double alpha) {
    size_t j = (i + 1) % c->n;
    CscQuat inner = slerp_q(c->key[i], c->key[j], alpha);
    CscQuat outer = slerp_q(c->squad_s[i], c->squad_s[j], alpha);
    return slerp_q(inner, outer, 2.0*alpha*(1.0 - alpha));
}

static void rotate_vec(const CscQuat *q, const double v[3], double out[3]) {
    CscQuat qv = { 0.0, v[0], v[1], v[2] };
    CscQuat r = q_mul(q_mul(*q, qv), q_conj(*q));
    out[0] = r.x; out[1] = r.y; out[2] = r.z;
}

/* ---------- construction ---------- */

CscCurve *csc_curve_build(const CscKey *keys, size_t n, double period,
                          const int *spins, const double fallback_axes[][3],
                          int *error) {
    int status = CSC_OK;
    CscCurve *c = NULL;

    if (!keys || !spins || !fallback_axes || n < 2) {
        status = CSC_ERR_INVALID;
    } else if (!isfinite(period)) {
        status = CSC_ERR_INVALID;
    } else {
        for (size_t i = 0; i < n; ++i) {
            if (!isfinite(keys[i].t) ||
                (i > 0 && !(keys[i].t > keys[i-1].t))) {
                status = CSC_ERR_INVALID;
                break;
            }
        }
        if (status == CSC_OK &&
            !(period > keys[n-1].t - keys[0].t)) {
            status = CSC_ERR_INVALID;
        }
    }
    if (status != CSC_OK) {
        if (error) *error = status;
        return NULL;
    }

    c = (CscCurve *)calloc(1, sizeof(*c));
    if (!c) {
        if (error) *error = CSC_ERR_INVALID;
        return NULL;
    }
    c->n = n;
    c->period = period;
    c->t0 = keys[0].t;
    c->key = (CscQuat *)calloc(n, sizeof(CscQuat));
    c->squad_s = (CscQuat *)calloc(n, sizeof(CscQuat));
    c->t_start = (double *)calloc(n, sizeof(double));
    c->t_end = (double *)calloc(n, sizeof(double));
    c->dur = (double *)calloc(n, sizeof(double));
    c->axes = (double *)calloc(3*n, sizeof(double));
    c->spin = (int *)calloc(n, sizeof(int));
    c->phi_end = (double *)calloc(n, sizeof(double));
    c->dphi_da0 = (double *)calloc(n, sizeof(double));
    c->dphi_da1 = (double *)calloc(n, sizeof(double));
    if (!c->key || !c->squad_s || !c->t_start || !c->t_end || !c->dur ||
        !c->axes || !c->spin || !c->phi_end || !c->dphi_da0 ||
        !c->dphi_da1) {
        csc_curve_free(c);
        if (error) *error = CSC_ERR_INVALID;
        return NULL;
    }

    /* validate and normalise key quaternions */
    for (size_t i = 0; i < n; ++i) {
        CscQuat q = keys[i].q;
        if (!isfinite(q.w) || !isfinite(q.x) || !isfinite(q.y) ||
            !isfinite(q.z) ||
            fabs(q_norm(q) - 1.0) > CSC_UNIT_EPS) {
            csc_curve_free(c);
            if (error) *error = CSC_ERR_NONUNIT;
            return NULL;
        }
        c->key[i] = q_unit(q);
    }

    /* sign-normalise onto one consistent hemisphere chain */
    for (size_t i = 1; i < n; ++i) {
        double dot = c->key[i-1].w*c->key[i].w +
                     c->key[i-1].x*c->key[i].x +
                     c->key[i-1].y*c->key[i].y +
                     c->key[i-1].z*c->key[i].z;
        if (dot < 0.0) {
            c->key[i].w = -c->key[i].w;
            c->key[i].x = -c->key[i].x;
            c->key[i].y = -c->key[i].y;
            c->key[i].z = -c->key[i].z;
        }
    }

    /* validate fallback axes */
    for (size_t i = 0; i < n; ++i) {
        double nx = fallback_axes[i][0], ny = fallback_axes[i][1],
               nz = fallback_axes[i][2];
        double len = sqrt(nx*nx + ny*ny + nz*nz);
        if (!isfinite(nx) || !isfinite(ny) || !isfinite(nz) ||
            len <= CSC_AXIS_EPS) {
            csc_curve_free(c);
            if (error) *error = CSC_ERR_ZERO_AXIS;
            return NULL;
        }
        c->axes[3*i+0] = nx/len;
        c->axes[3*i+1] = ny/len;
        c->axes[3*i+2] = nz/len;
    }

    /* segment timing */
    for (size_t i = 0; i < n; ++i) {
        c->t_start[i] = keys[i].t;
        c->t_end[i] = (i + 1 < n) ? keys[i+1].t
                                  : keys[0].t + period;
        c->dur[i] = c->t_end[i] - c->t_start[i];
        c->spin[i] = spins[i];
        c->phi_end[i] = 2.0*M_PI*(double)spins[i];
    }

    /* principal-angle checks and spin axes */
    for (size_t i = 0; i < n; ++i) {
        size_t j = (i + 1) % n;
        CscQuat rel = q_mul(c->key[j], q_conj(c->key[i]));
        double vn = sqrt(rel.x*rel.x + rel.y*rel.y + rel.z*rel.z);
        /* principal rotation angle: 2*atan2(vn, |w|), in [0, pi] */
        double theta = 2.0*atan2(vn, fabs(rel.w));
        if (theta > M_PI) theta = M_PI;
        if (M_PI - theta <= CSC_EPS) {
            csc_curve_free(c);
            if (error) *error = CSC_ERR_AMBIGUOUS_AXIS;
            return NULL;
        }
        if (theta <= CSC_EPS) {
            /* keep the caller supplied fallback axis */
        } else {
            double sgn = (rel.w < 0.0) ? -1.0 : 1.0;
            double k = sgn / vn;
            c->axes[3*i+0] = rel.x*k;
            c->axes[3*i+1] = rel.y*k;
            c->axes[3*i+2] = rel.z*k;
        }
    }

    /* cyclic squad control points:
     * s_i = q_i exp(-(log(q_i^-1 q_{i+1}) + log(q_i^-1 q_{i-1})) / 4) */
    for (size_t i = 0; i < n; ++i) {
        size_t ip = (i + 1) % n;
        size_t im = (i + n - 1) % n;
        double lp[3], lm[3], t[3];
        q_log(q_mul(q_conj(c->key[i]), c->key[ip]), lp);
        q_log(q_mul(q_conj(c->key[i]), c->key[im]), lm);
        t[0] = -0.25*(lp[0] + lm[0]);
        t[1] = -0.25*(lp[1] + lm[1]);
        t[2] = -0.25*(lp[2] + lm[2]);
        c->squad_s[i] = q_mul(c->key[i], q_exp(t));
    }

    /* spin endpoint slopes from the joint rules */
    for (size_t j = 0; j < n; ++j) {
        size_t p = (j + n - 1) % n;       /* segment ending at joint j */
        size_t k = j;                     /* segment starting at joint j */
        double *ap = &c->axes[3*p];
        double *ak = &c->axes[3*k];
        double dot = ap[0]*ak[0] + ap[1]*ak[1] + ap[2]*ak[2];
        if (c->spin[p] != 0 && c->spin[k] != 0 && dot > 0.0) {
            double wp = c->phi_end[p] / c->dur[p];
            double wk = c->phi_end[k] / c->dur[k];
            double common = 0.5*(wp + wk);
            c->dphi_da1[p] = common*c->dur[p];
            c->dphi_da0[k] = common*c->dur[k];
        } else {
            if (c->spin[p] != 0) c->dphi_da1[p] = 0.0;
            if (c->spin[k] != 0) c->dphi_da0[k] = 0.0;
        }
    }

    if (error) *error = CSC_OK;
    return c;
}

void csc_curve_free(CscCurve *c) {
    if (!c) return;
    free(c->key);
    free(c->squad_s);
    free(c->t_start);
    free(c->t_end);
    free(c->dur);
    free(c->axes);
    free(c->spin);
    free(c->phi_end);
    free(c->dphi_da0);
    free(c->dphi_da1);
    free(c);
}

size_t csc_segment_count(const CscCurve *c) {
    return c ? c->n : 0;
}

double csc_period(const CscCurve *c) {
    return c ? c->period : 0.0;
}

void csc_segment_axis(const CscCurve *c, size_t i, double axis[3]) {
    if (!c || !axis) return;
    i %= c->n;
    axis[0] = c->axes[i*3+0];
    axis[1] = c->axes[i*3+1];
    axis[2] = c->axes[i*3+2];
}

/* Cubic Hermite basis for phi: f(0)=0, f(1)=1, f'(0)=1+s0, f'(1)=1+s1,
 * where s0 = dphi_da0/phi_end - 1, s1 = dphi_da1/phi_end - 1. */
static double spin_basis(double alpha, double s0, double s1) {
    return (1.0 + s0)*alpha + (-2.0*s0 - s1)*alpha*alpha +
           (s0 + s1)*alpha*alpha*alpha;
}

static double spin_basis_deriv(double alpha, double s0, double s1) {
    return (1.0 + s0) + 2.0*(-2.0*s0 - s1)*alpha +
           3.0*(s0 + s1)*alpha*alpha;
}

/* Locate the segment covering wrapped time u and its local alpha. */
static size_t locate(const CscCurve *c, double u, double *alpha) {
    for (size_t i = 0; i < c->n; ++i) {
        if (u < c->t_end[i] || i + 1 == c->n) {
            double a = (u - c->t_start[i]) / c->dur[i];
            if (a < 0.0) a = 0.0;
            if (a > 1.0) a = 1.0;
            *alpha = a;
            return i;
        }
    }
    *alpha = 0.0;
    return 0;
}

void csc_sample(const CscCurve *c, double t,
                CscQuat *pose, double omega[3]) {
    if (!c) return;

    /* wrap into [t0, t0 + period) without any retained state */
    double u = fmod(t - c->t0, c->period);
    if (u < 0.0) u += c->period;
    u += c->t0;

    double alpha;
    size_t i = locate(c, u, &alpha);

    /* baseline pose and its world angular velocity (central difference
     * of the C1 squad curve) */
    CscQuat b = squad_eval(c, i, alpha);
    double ap = alpha + CSC_FD_EPS;
    double am = alpha - CSC_FD_EPS;
    if (ap > 1.0) ap = 1.0;
    if (am < 0.0) am = 0.0;
    CscQuat bp = squad_eval(c, i, ap);
    CscQuat bm = squad_eval(c, i, am);
    CscQuat bd;
    double step = ap - am;
    bd.w = (bp.w - bm.w)/(step*c->dur[i]);
    bd.x = (bp.x - bm.x)/(step*c->dur[i]);
    bd.y = (bp.y - bm.y)/(step*c->dur[i]);
    bd.z = (bp.z - bm.z)/(step*c->dur[i]);
    CscQuat bw = q_mul(bd, q_conj(b));
    double omega_b[3] = { 2.0*bw.x, 2.0*bw.y, 2.0*bw.z };

    /* extra spin on this segment's fixed world axis */
    double phi = 0.0, dphi = 0.0;
    if (c->spin[i] != 0) {
        double end = c->phi_end[i];
        double s0 = c->dphi_da0[i]/end - 1.0;
        double s1 = c->dphi_da1[i]/end - 1.0;
        phi = end*spin_basis(alpha, s0, s1);
        dphi = end*spin_basis_deriv(alpha, s0, s1) / c->dur[i];
    }
    const double *a = &c->axes[3*i];
    double half[3] = { 0.5*phi*a[0], 0.5*phi*a[1], 0.5*phi*a[2] };
    CscQuat r = q_exp(half);

    if (pose) *pose = q_mul(r, b);
    if (omega) {
        double turned[3];
        rotate_vec(&r, omega_b, turned);
        omega[0] = dphi*a[0] + turned[0];
        omega[1] = dphi*a[1] + turned[1];
        omega[2] = dphi*a[2] + turned[2];
    }
}

void csc_key_omega(const CscCurve *c, size_t j, double omega[3]) {
    if (!c || !omega) return;
    j %= c->n;
    /* a key time belongs to the segment starting there; joint slope rules
     * make both sides identical */
    csc_sample(c, c->t_start[j], NULL, omega);
}
