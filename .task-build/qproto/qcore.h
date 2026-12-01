// Prototype of the quadratic-curve parameter clipping + global closest-point
// solver. Pure double, C99/C++ common style. Fuzz harness in fuzz.cpp.
#ifndef QCORE_H
#define QCORE_H
#include <math.h>
#include <string.h>
#include <stdlib.h>
#include <stdio.h>

typedef struct { double x, y, z, w; } qv4;
typedef struct { double a, b; } q_interval;
#define Q_MAX_INTERVALS 16

static double q_bern(const double c[3], double t)
{
    double u = 1.0 - t;
    return c[0]*u*u + c[1]*2.0*t*u + c[2]*t*t;
}

static void q_hom(const qv4 C[3], double t, qv4* h)
{
    double u = 1.0 - t;
    double B0 = u*u, B1 = 2.0*t*u, B2 = t*t;
    h->x = B0*C[0].x + B1*C[1].x + B2*C[2].x;
    h->y = B0*C[0].y + B1*C[1].y + B2*C[2].y;
    h->z = B0*C[0].z + B1*C[1].z + B2*C[2].z;
    h->w = B0*C[0].w + B1*C[1].w + B2*C[2].w;
}

static void q_bern2_to_power(const double b[3], double p[3])
{
    p[0] = b[0];
    p[1] = -2.0*b[0] + 2.0*b[1];
    p[2] = b[0] - 2.0*b[1] + b[2];
}

static double q_poly_eval(const double* p, int deg, double t)
{
    double r = p[deg];
    for (int i = deg-1; i >= 0; --i) r = r*t + p[i];
    return r;
}

static int q_quad_roots(const double p[3], double roots[4])
{
    double A = p[2], B = p[1], C = p[0];
    double scale = fabs(A) + fabs(B) + fabs(C);
    int n = 0;
    if (scale < 1e-300) return 0;
    if (fabs(A) <= 1e-14 * scale) {
        if (fabs(B) <= 1e-14 * scale) return 0;
        double r = -C / B;
        if (r >= -1e-12 && r <= 1.0 + 1e-12) {
            if (r < 0) r = 0; if (r > 1) r = 1;
            roots[n++] = r;
        }
        return n;
    }
    double disc = B*B - 4.0*A*C;
    double dscale = B*B + 4.0*fabs(A*C) + 1e-300;
    if (disc < 0.0) {
        if (disc > -1e-12 * dscale) disc = 0.0;
        else return 0;
    }
    double sq = sqrt(disc);
    double q = -0.5 * (B + (B >= 0.0 ? sq : -sq));
    double r1 = q / A;
    double r2 = (q != 0.0) ? C / q : (-B - sq) / (2.0*A);
    double rr[2] = { r1, r2 };
    for (int i = 0; i < 2; ++i) {
        double r = rr[i];
        if (r >= -1e-10 && r <= 1.0 + 1e-10) {
            if (r < 0) r = 0.0; if (r > 1) r = 1.0;
            int dup = 0;
            for (int j = 0; j < n; ++j) if (fabs(roots[j]-r) < 1e-12) dup = 1;
            if (!dup) roots[n++] = r;
        }
    }
    return n;
}

static int q_cmp_double(const void* a, const void* b)
{
    double x = *(const double*)a, y = *(const double*)b;
    return (x > y) - (x < y);
}

static int q_clip_intervals(const qv4 C[3], q_interval out[Q_MAX_INTERVALS])
{
    double plane[6][3];
    for (int ax = 0; ax < 3; ++ax) {
        for (int side = 0; side < 2; ++side) {
            int j = ax*2 + side;
            for (int i = 0; i < 3; ++i) {
                double comp = (ax == 0 ? C[i].x : ax == 1 ? C[i].y : C[i].z);
                double w = C[i].w;
                plane[j][i] = (side == 0) ? (comp + w) : (w - comp);
            }
        }
    }
    double bp[32]; int nbp = 0;
    bp[nbp++] = 0.0; bp[nbp++] = 1.0;
    for (int j = 0; j < 6; ++j) {
        double pow[3]; q_bern2_to_power(plane[j], pow);
        double roots[4]; int nr = q_quad_roots(pow, roots);
        for (int i = 0; i < nr; ++i) {
            double r = roots[i];
            if (r > 1e-12 && r < 1.0 - 1e-12) bp[nbp++] = r;
        }
    }
    qsort(bp, nbp, sizeof(double), q_cmp_double);
    double br[32]; int nbr = 0;
    for (int i = 0; i < nbp; ++i) {
        if (nbr == 0 || fabs(bp[i] - br[nbr-1]) > 1e-11) br[nbr++] = bp[i];
        else br[nbr-1] = 0.5*(br[nbr-1] + bp[i]);
    }
    int niv = 0, cur_open = 0; double cur_a = 0.0;
    for (int k = 0; k + 1 < nbr; ++k) {
        double mid = 0.5*(br[k] + br[k+1]);
        int ok = 1;
        for (int j = 0; j < 6; ++j) {
            double v = q_bern(plane[j], mid);
            double scale = 0.0;
            for (int i = 0; i < 3; ++i) scale += fabs(plane[j][i]);
            if (v < -1e-12 * (1.0 + scale)) { ok = 0; break; }
        }
        if (ok) {
            if (!cur_open) { cur_open = 1; cur_a = br[k]; }
        } else if (cur_open) {
            double b = br[k];
            if (b - cur_a > 1e-12 && niv < Q_MAX_INTERVALS)
                out[niv++] = (q_interval){ cur_a, b };
            cur_open = 0;
        }
    }
    if (cur_open) {
        double b = br[nbr-1];
        if (b - cur_a > 1e-12 && niv < Q_MAX_INTERVALS)
            out[niv++] = (q_interval){ cur_a, b };
    }
    return niv;
}

typedef struct { int deg; double c[6]; } qpoly;

static qpoly q_poly_mul(qpoly a, qpoly b)
{
    qpoly r; memset(&r, 0, sizeof(r));
    r.deg = a.deg + b.deg;
    for (int i = 0; i <= a.deg; ++i)
        for (int j = 0; j <= b.deg; ++j)
            r.c[i+j] += a.c[i]*b.c[j];
    return r;
}
static qpoly q_poly_scale(qpoly a, double s)
{
    for (int i = 0; i <= a.deg; ++i) a.c[i] *= s; return a;
}
static qpoly q_poly_add(qpoly a, qpoly b)
{
    qpoly r; memset(&r, 0, sizeof(r));
    r.deg = a.deg > b.deg ? a.deg : b.deg;
    for (int i = 0; i <= r.deg; ++i)
        r.c[i] = (i <= a.deg ? a.c[i] : 0.0) + (i <= b.deg ? b.c[i] : 0.0);
    return r;
}
static qpoly q_poly_sub(qpoly a, qpoly b)
{
    qpoly r; memset(&r, 0, sizeof(r));
    r.deg = a.deg > b.deg ? a.deg : b.deg;
    for (int i = 0; i <= r.deg; ++i)
        r.c[i] = (i <= a.deg ? a.c[i] : 0.0) - (i <= b.deg ? b.c[i] : 0.0);
    return r;
}
static qpoly q_poly_deriv(qpoly a)
{
    qpoly r; memset(&r, 0, sizeof(r));
    if (a.deg <= 0) { r.deg = 0; r.c[0] = 0; return r; }
    r.deg = a.deg - 1;
    for (int i = 1; i <= a.deg; ++i) r.c[i-1] = a.c[i]*(double)i;
    return r;
}
static qpoly q_bern2_pp(const double b[3])
{
    qpoly p; p.deg = 2; q_bern2_to_power(b, p.c); return p;
}
static double q_pe(const qpoly* p, double t) { return q_poly_eval(p->c, p->deg, t); }

static void q_power_to_bern_interval(const qpoly* p, double lo, double hi, double bc[6])
{
    int d = p->deg;
    double s = hi - lo, q[6]; memset(q, 0, sizeof(q));
    double lo_pow[7], s_pow[7];
    lo_pow[0] = s_pow[0] = 1.0;
    for (int i = 1; i <= d; ++i) { lo_pow[i] = lo_pow[i-1]*lo; s_pow[i] = s_pow[i-1]*s; }
    for (int k = 0; k <= d; ++k) {
        for (int j = 0; j <= k; ++j) {
            double comb = 1.0;
            for (int i = 0; i < j; ++i) comb = comb*(double)(k-i)/(double)(i+1);
            q[j] += p->c[k]*comb*lo_pow[k-j]*s_pow[j];
        }
    }
    for (int i = 0; i <= d; ++i) {
        bc[i] = 0.0;
        for (int j = 0; j <= i; ++j) {
            double cij = 1.0, cdj = 1.0;
            for (int m = 0; m < j; ++m) {
                cij = cij*(double)(i-m)/(double)(m+1);
                cdj = cdj*(double)(d-m)/(double)(m+1);
            }
            bc[i] += q[j]*cij/cdj;
        }
    }
}

static void q_add_root(double roots[], int* nroots, int cap, double r)
{
    if (r < 0.0) r = 0.0; if (r > 1.0) r = 1.0;
    for (int i = 0; i < *nroots; ++i)
        if (fabs(roots[i] - r) < 1e-11) return;
    if (*nroots < cap) roots[(*nroots)++] = r;
}

// V==1 leaf: exactly one root in the open interval. Locate its sign bracket
// with a bounded scan (endpoint zeros are recorded separately by the caller)
// and polish by bisection.
static void q_refine_leaf(const qpoly* e, double lo, double hi, double roots[], int* nroots, int cap)
{
    int NS = 128;
    double prev_t = 0.0, prev_v = 0.0; int have = 0;
    for (int i = 0; i <= NS; ++i) {
        double t = lo + (hi - lo) * (double)i / (double)NS;
        double v = q_pe(e, t);
        if (v == 0.0) {
            // Exact interior root: done. Endpoint zeros are recorded by the
            // caller and must not act as sign-bracket anchors.
            if (t > lo && t < hi) { q_add_root(roots, nroots, cap, t); return; }
            continue;
        }
        if (have && (prev_v < 0) != (v < 0)) {
            double l = prev_t, r = t, el = prev_v;
            for (int it = 0; it < 80; ++it) {
                double m = 0.5*(l+r), em = q_pe(e, m);
                if (em == 0.0) { l = r = m; break; }
                if ((el < 0) == (em < 0)) { l = m; el = em; } else { r = m; }
                if (r - l < 1e-15) break;
            }
            q_add_root(roots, nroots, cap, 0.5*(l+r));
            return;
        }
        prev_t = t; prev_v = v; have = 1;
    }
    // No sign-changing bracket (even multiplicity / numerical): Newton from mid.
    qpoly ep = q_poly_deriv(*e);
    double t = 0.5*(lo+hi);
    for (int it = 0; it < 50; ++it) {
        double ev = q_pe(e, t), dv = q_pe(&ep, t);
        if (fabs(dv) < 1e-300) break;
        double nt = t - ev/dv;
        if (!(nt >= lo && nt <= hi)) nt = 0.5*(lo+hi);
        if (fabs(nt - t) < 1e-14) { t = nt; break; }
        t = nt;
    }
    q_add_root(roots, nroots, cap, t);
}

static void q_isolate_rec(const qpoly* e, double lo, double hi, int depth,
                          double roots[], int* nroots, int cap)
{
    if (*nroots >= cap) return;
    // Roots sitting exactly on node boundaries are stationary candidates too
    // (original interval endpoints are already in the candidate list; dyadic
    // split points can be exact symmetry minima).
    if (q_pe(e, lo) == 0.0) q_add_root(roots, nroots, cap, lo);
    if (q_pe(e, hi) == 0.0) q_add_root(roots, nroots, cap, hi);

    double bc[6];
    q_power_to_bern_interval(e, lo, hi, bc);
    int d = e->deg, vars = 0, last_sign = 0; double mx = 0.0;
    for (int i = 0; i <= d; ++i) mx = fmax(mx, fabs(bc[i]));
    for (int i = 0; i <= d; ++i) {
        if (fabs(bc[i]) <= 1e-18*(mx + 1e-300)) continue;
        int s = bc[i] > 0 ? 1 : -1;
        if (last_sign != 0 && s != last_sign) ++vars;
        last_sign = s;
    }
    if (vars == 0) return;
    if (vars == 1 || depth >= 58) {
        q_refine_leaf(e, lo, hi, roots, nroots, cap);
        return;
    }
    double m = 0.5*(lo+hi);
    q_isolate_rec(e, lo, m, depth+1, roots, nroots, cap);
    q_isolate_rec(e, m, hi, depth+1, roots, nroots, cap);
}

typedef struct { double m[16]; } qmat;

static qv4 q_xform(const qmat* M, const qv4* v)
{
    qv4 r;
    r.x = M->m[0]*v->x + M->m[4]*v->y + M->m[8]*v->z + M->m[12]*v->w;
    r.y = M->m[1]*v->x + M->m[5]*v->y + M->m[9]*v->z + M->m[13]*v->w;
    r.z = M->m[2]*v->x + M->m[6]*v->y + M->m[10]*v->z + M->m[14]*v->w;
    r.w = M->m[3]*v->x + M->m[7]*v->y + M->m[11]*v->z + M->m[15]*v->w;
    return r;
}

static qpoly q_stationary_poly(const qv4 C[3], const qmat* M, double px, double py)
{
    double bx[3] = {C[0].x,C[1].x,C[2].x};
    double by[3] = {C[0].y,C[1].y,C[2].y};
    double bz[3] = {C[0].z,C[1].z,C[2].z};
    double bw[3] = {C[0].w,C[1].w,C[2].w};
    qpoly Hx = q_bern2_pp(bx), Hy = q_bern2_pp(by);
    qpoly Hz = q_bern2_pp(bz), Hw = q_bern2_pp(bw);
    qpoly Sx = q_poly_add(q_poly_add(q_poly_scale(Hx,M->m[0]), q_poly_scale(Hy,M->m[4])),
                          q_poly_add(q_poly_scale(Hz,M->m[8]), q_poly_scale(Hw,M->m[12])));
    qpoly Sy = q_poly_add(q_poly_add(q_poly_scale(Hx,M->m[1]), q_poly_scale(Hy,M->m[5])),
                          q_poly_add(q_poly_scale(Hz,M->m[9]), q_poly_scale(Hw,M->m[13])));
    qpoly Sw = q_poly_add(q_poly_add(q_poly_scale(Hx,M->m[3]), q_poly_scale(Hy,M->m[7])),
                          q_poly_add(q_poly_scale(Hz,M->m[11]), q_poly_scale(Hw,M->m[15])));
    qpoly Rx = q_poly_sub(Sx, q_poly_scale(Sw, px));
    qpoly Ry = q_poly_sub(Sy, q_poly_scale(Sw, py));
    qpoly Rxd = q_poly_deriv(Rx), Ryd = q_poly_deriv(Ry), Wd = q_poly_deriv(Sw);
    qpoly dot = q_poly_add(q_poly_mul(Rx,Rxd), q_poly_mul(Ry,Ryd));
    qpoly R2  = q_poly_add(q_poly_mul(Rx,Rx), q_poly_mul(Ry,Ry));
    qpoly E   = q_poly_sub(q_poly_mul(Sw,dot), q_poly_mul(R2,Wd));
    return E;
}

static void q_project(const qv4 C[3], const qmat* M, double t, double* qx, double* qy, double* qz, double* cw)
{
    qv4 h; q_hom(C, t, &h);
    qv4 s = q_xform(M, &h);
    *qx = s.x/s.w; *qy = s.y/s.w; *qz = s.z/s.w; *cw = h.w;
}

typedef struct { double t; double d2; } qbest;

static qbest q_solve(const qv4 C[3], const qmat* M, const q_interval* iv, int niv, double px, double py)
{
    qbest best; best.t = 0.0; best.d2 = 1e300;
    for (int k = 0; k < niv; ++k) {
        double cand[20]; int nc = 0;
        cand[nc++] = iv[k].a; cand[nc++] = iv[k].b;
        qpoly E = q_stationary_poly(C, M, px, py);
        double roots[20]; int nr = 0;
        q_isolate_rec(&E, iv[k].a, iv[k].b, 0, roots, &nr, 20);
        for (int i = 0; i < nr && nc < 20; ++i) cand[nc++] = roots[i];
        for (int i = 0; i < nc; ++i) {
            double t = cand[i];
            double qx, qy, qz, cw;
            q_project(C, M, t, &qx, &qy, &qz, &cw);
            double dx = qx - px, dy = qy - py;
            double d2 = dx*dx + dy*dy;
            if (d2 < best.d2 - 1e-12) { best.d2 = d2; best.t = t; }
            else if (fabs(d2 - best.d2) <= 1e-12 && t < best.t) { best.t = t; best.d2 = d2; }
        }
    }
    return best;
}

static qbest q_ref(const qv4 C[3], const qmat* M, const q_interval* iv, int niv, double px, double py)
{
    qbest best; best.t = 0; best.d2 = 1e300;
    const int N = 2048;
    for (int k = 0; k < niv; ++k) {
        double a = iv[k].a, b = iv[k].b;
        auto ev = [&](double t) {
            double qx,qy,qz,cw; q_project(C,M,t,&qx,&qy,&qz,&cw);
            double dx=qx-px, dy=qy-py; return dx*dx+dy*dy;
        };
        static double gt[N+1]; static double gd[N+1];
        for (int i = 0; i <= N; ++i) { double t = a + (b-a)*i/N; gt[i]=t; gd[i]=ev(t);
            if (gd[i] < best.d2) { best.d2 = gd[i]; best.t = t; } }
        auto golden = [&](double l, double r) {
            for (int it = 0; it < 90; ++it) {
                double m1 = l + (r-l)*0.3819660112501051;
                double m2 = l + (r-l)*0.6180339887498949;
                if (ev(m1) < ev(m2)) r = m2; else l = m1;
            }
            double t = 0.5*(l+r), d = ev(t);
            if (d < best.d2) { best.d2 = d; best.t = t; }
        };
        for (int i = 1; i < N; ++i)
            if (gd[i] <= gd[i-1] && gd[i] <= gd[i+1])
                golden(gt[i-1], gt[i+1]);
        // Unconditional refinement of the cells adjacent to each interval end,
        // where a stationary minimum can sit closer than one grid step.
        golden(gt[0], gt[2]);
        golden(gt[N-2], gt[N]);
        double d0 = ev(a), d1 = ev(b);
        if (d0 < best.d2) { best.d2 = d0; best.t = a; }
        if (d1 < best.d2) { best.d2 = d1; best.t = b; }
    }
    return best;
}
#endif
