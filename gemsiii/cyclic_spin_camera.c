/*
 * cyclic_spin_camera.c - Closed-loop quaternion keyframe sampler with
 * explicit signed full-turn counts per segment.  See cyclic_spin_camera.h
 * for the sampling conventions; this file only implements them.
 */
#include "cyclic_spin_camera.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

#define CSC_PRINCIPAL_EPS 1.0e-6  /* rad: near-coincident / near-pi threshold */
#define CSC_SAME_AXIS_TOL 1.0e-9  /* 1 - dot tolerance for "same axis" */

/* ------------------------------------------------------------------ */
/* small quaternion / vector helpers                                   */

static CSCQuat q_mul(CSCQuat a, CSCQuat b)
{
    CSCQuat r;
    r.w = a.w*b.w - a.x*b.x - a.y*b.y - a.z*b.z;
    r.x = a.w*b.x + a.x*b.w + a.y*b.z - a.z*b.y;
    r.y = a.w*b.y - a.x*b.z + a.y*b.w + a.z*b.x;
    r.z = a.w*b.z + a.x*b.y - a.y*b.x + a.z*b.w;
    return r;
}

static CSCQuat q_conj(CSCQuat q)
{
    CSCQuat r = { q.w, -q.x, -q.y, -q.z };
    return r;
}

/* Canonical hemisphere representative: q and -q are the same pose, so pick
 * one of them deterministically.  This is what makes the whole track
 * invariant under negation of any input quaternion. */
static CSCQuat q_canon(CSCQuat q)
{
    if (q.w < 0.0 ||
        (q.w == 0.0 && (q.x < 0.0 ||
        (q.x == 0.0 && (q.y < 0.0 ||
        (q.y == 0.0 && q.z < 0.0)))))) {
        q.w = -q.w; q.x = -q.x; q.y = -q.y; q.z = -q.z;
    }
    return q;
}

static double q_norm(CSCQuat q)
{
    return sqrt(q.w*q.w + q.x*q.x + q.y*q.y + q.z*q.z);
}

static CSCVec3 v_add(CSCVec3 a, CSCVec3 b)
{
    CSCVec3 r = { a.x + b.x, a.y + b.y, a.z + b.z };
    return r;
}

static CSCVec3 v_scale(double s, CSCVec3 a)
{
    CSCVec3 r = { s*a.x, s*a.y, s*a.z };
    return r;
}

static double v_dot(CSCVec3 a, CSCVec3 b)
{
    return a.x*b.x + a.y*b.y + a.z*b.z;
}

static double v_len(CSCVec3 a)
{
    return sqrt(v_dot(a, a));
}

static CSCVec3 v_cross(CSCVec3 a, CSCVec3 b)
{
    CSCVec3 r = { a.y*b.z - a.z*b.y, a.z*b.x - a.x*b.z, a.x*b.y - a.y*b.x };
    return r;
}

/* Unit quaternion for the rotation of |rho| radians about rho/|rho|. */
static CSCQuat q_exp(CSCVec3 rho)
{
    double th = v_len(rho);
    double half = 0.5*th;
    double s;
    CSCQuat q;
    if (th < 1e-8)
        s = 0.5*(1.0 - half*half/6.0);      /* sin(th/2)/th series */
    else
        s = sin(half)/th;
    q.w = cos(half);
    q.x = s*rho.x; q.y = s*rho.y; q.z = s*rho.z;
    return q;
}

/* Rotation vector (angle*|axis| in [0, pi]) of a canonical unit quaternion. */
static CSCVec3 q_log(CSCQuat q)
{
    double s = sqrt(q.x*q.x + q.y*q.y + q.z*q.z);
    double scale;
    CSCVec3 r = { 0.0, 0.0, 0.0 };
    if (s == 0.0)
        return r;
    if (s < 1e-12)
        scale = 2.0/q.w;                    /* theta/s -> 2/w for small s */
    else
        scale = 2.0*atan2(s, q.w)/s;
    r.x = scale*q.x; r.y = scale*q.y; r.z = scale*q.z;
    return r;
}

static CSCVec3 q_rot(CSCQuat q, CSCVec3 v)
{
    CSCVec3 qv = { q.x, q.y, q.z };
    CSCVec3 t = v_scale(2.0, v_cross(qv, v));
    return v_add(v_add(v, v_scale(q.w, t)), v_cross(qv, t));
}

/* Right Jacobian of SO(3): for R = exp([rho]x), the world angular velocity
 * is omega = Jr(rho) * rho_dot. */
static CSCVec3 jr_apply(CSCVec3 rho, CSCVec3 x)
{
    double th2 = v_dot(rho, rho);
    double a, b;
    CSCVec3 c1 = v_cross(rho, x);
    CSCVec3 c2 = v_cross(rho, c1);
    if (th2 < 1e-4) {
        a = 0.5 - th2/24.0;
        b = 1.0/6.0 - th2/120.0;
    } else {
        double th = sqrt(th2);
        a = (1.0 - cos(th))/th2;
        b = (th - sin(th))/(th2*th);
    }
    return v_add(x, v_add(v_scale(a, c1), v_scale(b, c2)));
}

static CSCVec3 jr_inv_apply(CSCVec3 rho, CSCVec3 x)
{
    double th2 = v_dot(rho, rho);
    double c;
    CSCVec3 c1 = v_cross(rho, x);
    CSCVec3 c2 = v_cross(rho, c1);
    if (th2 < 1e-4)
        c = 1.0/12.0 + th2/720.0;
    else {
        double th = sqrt(th2);
        c = 1.0/th2 - (1.0 + cos(th))/(2.0*th*sin(th));
    }
    return v_add(x, v_add(v_scale(-0.5, c1), v_scale(c, c2)));
}

/* ------------------------------------------------------------------ */
/* track construction                                                  */

int csc_init(CSCTrack *tr, size_t n,
             const double *times, const CSCQuat *quats, const int *spins,
             double period, CSCVec3 fallback_axis)
{
    size_t i;
    double fa_len;
    double *block;

    if (!tr)
        return CSC_ERR_ARGUMENT;
    memset(tr, 0, sizeof(*tr));
    if (!times || !quats || !spins || n < 2 || !(period > 0.0))
        return CSC_ERR_ARGUMENT;
    for (i = 1; i < n; ++i)
        if (!(times[i] > times[i-1]))
            return CSC_ERR_ARGUMENT;
    if (!(times[n-1] - times[0] < period))
        return CSC_ERR_ARGUMENT;
    fa_len = v_len(fallback_axis);
    if (!(fa_len > 0.0))
        return CSC_ERR_ARGUMENT;
    for (i = 0; i < n; ++i)
        if (!(q_norm(quats[i]) > 0.0))
            return CSC_ERR_ARGUMENT;

    /* one backing allocation: 1+4+3+1+1+3+3+3+1 = 20 doubles per key */
    block = (double *)malloc(n*20*sizeof(double));
    if (!block)
        return CSC_ERR_MEMORY;
    tr->storage = block;
    tr->times       = (double  *)(block);           block += n;
    tr->keys        = (CSCQuat *)(block);           block += 4*n;
    tr->axis        = (CSCVec3 *)(block);           block += 3*n;
    tr->turns       = (double  *)(block);           block += n;
    tr->dur         = (double  *)(block);           block += n;
    tr->log_rel     = (CSCVec3 *)(block);           block += 3*n;
    tr->hermite_end = (CSCVec3 *)(block);           block += 3*n;
    tr->omega_key   = (CSCVec3 *)(block);           block += 3*n;
    tr->rate        = (double  *)(block);
    tr->n = n;
    tr->period = period;

    for (i = 0; i < n; ++i) {
        CSCQuat q = quats[i];
        double inv = 1.0/q_norm(q);
        q.w *= inv; q.x *= inv; q.y *= inv; q.z *= inv;
        tr->keys[i] = q_canon(q);
        tr->times[i] = times[i];
        tr->turns[i] = 2.0*M_PI*(double)spins[i];
    }
    for (i = 0; i < n; ++i)
        tr->dur[i] = (i + 1 < n) ? times[i+1] - times[i]
                                 : period - (times[n-1] - times[0]);

    for (i = 0; i < n; ++i) {
        size_t j = (i + 1 == n) ? 0 : i + 1;
        CSCQuat rel = q_canon(q_mul(tr->keys[j], q_conj(tr->keys[i])));
        CSCVec3 rho = q_log(rel);
        double th = v_len(rho);
        if (fabs(th - M_PI) <= CSC_PRINCIPAL_EPS) {
            csc_free(tr);
            return CSC_ERR_AMBIGUOUS_AXIS;
        }
        tr->log_rel[i] = rho;
        if (th <= CSC_PRINCIPAL_EPS)
            tr->axis[i] = v_scale(1.0/fa_len, fallback_axis);
        else
            tr->axis[i] = v_scale(1.0/th, rho);
    }

    for (i = 0; i < n; ++i) {
        size_t prev = (i == 0) ? n - 1 : i - 1;
        CSCVec3 a0 = v_scale(1.0/tr->dur[prev], tr->log_rel[prev]);
        CSCVec3 a1 = v_scale(1.0/tr->dur[i], tr->log_rel[i]);
        tr->omega_key[i] = v_scale(0.5, v_add(a0, a1));
    }
    for (i = 0; i < n; ++i) {
        size_t j = (i + 1 == n) ? 0 : i + 1;
        /* end derivative of the baseline rotation-vector Hermite curve,
         * chosen so the world angular velocity at the joint is omega_key[j] */
        tr->hermite_end[i] = jr_inv_apply(tr->log_rel[i], tr->omega_key[j]);
    }
    for (i = 0; i < n; ++i) {
        size_t prev = (i == 0) ? n - 1 : i - 1;
        double d = v_dot(tr->axis[prev], tr->axis[i]);
        if (d >= 1.0 - CSC_SAME_AXIS_TOL)
            tr->rate[i] = 0.5*(tr->turns[prev]/tr->dur[prev]
                             + tr->turns[i]/tr->dur[i]);
        else
            tr->rate[i] = 0.0;
    }
    return CSC_OK;
}

void csc_free(CSCTrack *tr)
{
    if (!tr)
        return;
    free(tr->storage);
    memset(tr, 0, sizeof(*tr));
}

/* ------------------------------------------------------------------ */
/* sampling                                                            */

void csc_sample(const CSCTrack *tr, double t, CSCQuat *out_quat, CSCVec3 *out_omega)
{
    size_t i, next, lo, hi;
    double tau, time, u, d, u2, u3;
    double h10, h01, h11, dh10, dh01, dh11;
    double th, dth, r0, r1, sh;
    CSCVec3 m0, m1, v, dv, omega_b, omega, a;
    CSCQuat B, S, q;

    /* wrap t into [times[0], times[0] + period) */
    tau = fmod(t - tr->times[0], tr->period);
    if (tau < 0.0)
        tau += tr->period;
    time = tr->times[0] + tau;

    /* segment: last i with times[i] <= time (time >= times[0] always) */
    lo = 0; hi = tr->n - 1;
    while (lo < hi) {
        size_t mid = (lo + hi + 1)/2;
        if (tr->times[mid] <= time) lo = mid;
        else                        hi = mid - 1;
    }
    i = lo;
    next = (i + 1 == tr->n) ? 0 : i + 1;

    d = tr->dur[i];
    u = (time - tr->times[i])/d;
    u2 = u*u; u3 = u2*u;
    h10 = u3 - 2.0*u2 + u;  h01 = -2.0*u3 + 3.0*u2;  h11 = u3 - u2;
    dh10 = 3.0*u2 - 4.0*u + 1.0;  dh01 = -6.0*u2 + 6.0*u;  dh11 = 3.0*u2 - 2.0*u;

    /* baseline B(t): cubic Hermite rotation vector about the segment start,
     * v(0) = 0, v(1) = log_rel, v'(0) = omega_key[i], v'(1) = hermite_end */
    m0 = v_scale(d, tr->omega_key[i]);
    m1 = v_scale(d, tr->hermite_end[i]);
    v = v_add(v_scale(h10, m0),
        v_add(v_scale(h01, tr->log_rel[i]), v_scale(h11, m1)));
    dv = v_scale(1.0/d, v_add(v_scale(dh10, m0),
                 v_add(v_scale(dh01, tr->log_rel[i]), v_scale(dh11, m1))));
    B = q_mul(q_exp(v), tr->keys[i]);
    omega_b = jr_apply(v, dv);

    /* spin layer: unwrapped angle about the fixed segment world axis */
    r0 = tr->rate[i];
    r1 = tr->rate[next];
    th = h10*(d*r0) + h01*tr->turns[i] + h11*(d*r1);
    dth = (dh10*(d*r0) + dh01*tr->turns[i] + dh11*(d*r1))/d;
    a = tr->axis[i];
    sh = sin(0.5*th);
    S.w = cos(0.5*th);
    S.x = sh*a.x; S.y = sh*a.y; S.z = sh*a.z;

    q = q_canon(q_mul(S, B));
    omega = v_add(v_scale(dth, a), q_rot(S, omega_b));

    if (out_quat)  *out_quat = q;
    if (out_omega) *out_omega = omega;
}
