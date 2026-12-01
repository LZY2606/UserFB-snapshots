#include "render/wave_field.h"

#include <float.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

/*
 * Spatial hierarchy for the wave field.
 *
 * The tree is a median-split bounding-volume hierarchy over atom centers.
 * Every node stores only aggregate extrema of its atoms, so a group bound is
 * computed from the node metadata plus the current query footprint - never by
 * evaluating the group's atoms. The bound is a sum of per-atom modulus
 * envelopes; signed phase cancellation is never used. Because the bound is
 * recomputed for every sample from the supplied Sigma, a footprint that
 * grows can make previously irrelevant far atoms matter again; no fixed
 * point-query radius is involved.
 */

#define WAVE_BOUND_MARGIN (1.0L + 1.0e-12L)
#define WAVE_SYMM_TOL 1.0e-10

typedef struct WaveAtomStored {
  double mu[3];
  double C[3][3]; /* symmetrized */
  double k[3];
  double a;
  double phi;
  double logdetC;
  double cmin; /* smallest eigenvalue of C */
  double cmax; /* largest eigenvalue of C */
} WaveAtomStored;

typedef struct WaveNode {
  double box_lo[3];
  double box_hi[3];
  double amax;
  double cmin;
  double cmax;
  double kmax;
  size_t count;
  int left;  /* child node index, -1 for a leaf */
  int right;
  size_t atom; /* leaf: index into WaveField.atoms */
} WaveNode;

struct WaveField {
  WaveAtomStored *atoms;
  size_t count;
  WaveNode *nodes;
  int node_count;
  int root;
};

/* ------------------------------------------------------------------ math */

static int wf_finite3(const double v[3]) {
  return isfinite(v[0]) && isfinite(v[1]) && isfinite(v[2]);
}

static int wf_finite9(const double m[3][3]) {
  int i, j;
  for (i = 0; i < 3; ++i)
    for (j = 0; j < 3; ++j)
      if (!isfinite(m[i][j]))
        return 0;
  return 1;
}

static double wf_dot3(const double a[3], const double b[3]) {
  return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}

static void wf_mat3_vec(const double m[3][3], const double v[3],
                        double out[3]) {
  int i;
  for (i = 0; i < 3; ++i)
    out[i] = m[i][0] * v[0] + m[i][1] * v[1] + m[i][2] * v[2];
}

static void wf_mat3_mul(const double a[3][3], const double b[3][3],
                        double out[3][3]) {
  int i, j, k;
  for (i = 0; i < 3; ++i) {
    for (j = 0; j < 3; ++j) {
      double s = 0.0;
      for (k = 0; k < 3; ++k)
        s += a[i][k] * b[k][j];
      out[i][j] = s;
    }
  }
}

/* Eigenvalues of a symmetric 3x3 matrix via cyclic Jacobi rotations. */
static void wf_sym3_eig(const double ain[3][3], double eig[3]) {
  double a[3][3];
  int sweep, i;
  memcpy(a, ain, sizeof(a));

  for (sweep = 0; sweep < 200; ++sweep) {
    int p = 0, q = 1;
    double mx = 0.0;
    for (i = 0; i < 3; ++i) {
      int j;
      for (j = i + 1; j < 3; ++j) {
        if (fabs(a[i][j]) > mx) {
          mx = fabs(a[i][j]);
          p = i;
          q = j;
        }
      }
    }
    double scale = fabs(a[0][0]) + fabs(a[1][1]) + fabs(a[2][2]) + mx;
    if (mx <= 1.0e-18 * (scale > 0.0 ? scale : 1.0))
      break;

    {
      double app = a[p][p], aqq = a[q][q], apq = a[p][q];
      double tau = (aqq - app) / (2.0 * apq);
      double t;
      double c, s;
      if (tau == 0.0) {
        t = 0.0;
      } else {
        t = copysign(1.0, tau) / (fabs(tau) + sqrt(1.0 + tau * tau));
      }
      c = 1.0 / sqrt(1.0 + t * t);
      s = t * c;

      for (i = 0; i < 3; ++i) {
        double aip, aiq;
        if (i == p || i == q)
          continue;
        aip = a[i][p];
        aiq = a[i][q];
        a[i][p] = a[p][i] = c * aip - s * aiq;
        a[i][q] = a[q][i] = s * aip + c * aiq;
      }
      a[p][p] = c * c * app - 2.0 * s * c * apq + s * s * aqq;
      a[q][q] = s * s * app + 2.0 * s * c * apq + c * c * aqq;
      a[p][q] = a[q][p] =
          s * c * (app - aqq) + (c * c - s * s) * apq;
    }
  }

  eig[0] = a[0][0];
  eig[1] = a[1][1];
  eig[2] = a[2][2];
}

/* Cholesky decomposition A = L L^T for a symmetric positive definite A.
 * Returns 0 on success, -1 when A is not finite or not positive definite. */
static int wf_chol3(const double a[3][3], double l[3][3]) {
  int i, j, k;
  memset(l, 0, sizeof(double) * 9);
  for (i = 0; i < 3; ++i) {
    for (j = 0; j <= i; ++j) {
      double sum = a[i][j];
      for (k = 0; k < j; ++k)
        sum -= l[i][k] * l[j][k];
      if (i == j) {
        if (!isfinite(sum) || sum <= 0.0)
          return -1;
        l[i][j] = sqrt(sum);
      } else {
        if (l[j][j] == 0.0 || !isfinite(sum))
          return -1;
        l[i][j] = sum / l[j][j];
      }
    }
  }
  if (!wf_finite9(l))
    return -1;
  return 0;
}

/* Solves L y = b with the lower triangular Cholesky factor. */
static int wf_chol_solve(const double l[3][3], const double b[3],
                         double x[3]) {
  int i, j;
  for (i = 0; i < 3; ++i) {
    double sum = b[i];
    for (j = 0; j < i; ++j)
      sum -= l[i][j] * x[j];
    if (l[i][i] == 0.0 || !isfinite(sum))
      return -1;
    x[i] = sum / l[i][i];
  }
  return 0;
}

/* Solves L^T x = y with the lower triangular Cholesky factor. */
static int wf_chol_solve_t(const double l[3][3], const double b[3],
                           double x[3]) {
  int i, j;
  for (i = 2; i >= 0; --i) {
    double sum = b[i];
    for (j = i + 1; j < 3; ++j)
      sum -= l[j][i] * x[j];
    if (l[i][i] == 0.0 || !isfinite(sum))
      return -1;
    x[i] = sum / l[i][i];
  }
  return 0;
}

/* Solves (L L^T) x = b, i.e. S x = b for the Cholesky factor of S. */
static int wf_chol_solve_full(const double l[3][3], const double b[3],
                              double x[3]) {
  double y[3];
  if (wf_chol_solve(l, b, y) != 0)
    return -1;
  return wf_chol_solve_t(l, y, x);
}

/* ------------------------------------------------------------- construction */

static int wf_symmetric_enough(const WaveAtom *atom) {
  int i, j;
  for (i = 0; i < 3; ++i) {
    for (j = i + 1; j < 3; ++j) {
      double d = fabs(atom->C[i][j] - atom->C[j][i]);
      double scale =
          fmax(1.0, fmax(fabs(atom->C[i][j]), fabs(atom->C[j][i])));
      if (d > WAVE_SYMM_TOL * scale)
        return 0;
    }
  }
  return 1;
}

static int wf_store_atom(WaveAtomStored *dst, const WaveAtom *src) {
  double eig[3];
  double l[3][3];
  int i, j;

  for (i = 0; i < 3; ++i) {
    dst->mu[i] = src->mu[i];
    dst->k[i] = src->k[i];
  }
  dst->a = src->a;
  dst->phi = src->phi;

  /* Work from the symmetric part: inputs are contracted as symmetric C. */
  for (i = 0; i < 3; ++i)
    for (j = 0; j < 3; ++j)
      dst->C[i][j] = 0.5 * (src->C[i][j] + src->C[j][i]);

  if (wf_chol3(dst->C, l) != 0)
    return WAVE_INVALID_ATOM;

  dst->logdetC = 0.0;
  for (i = 0; i < 3; ++i)
    dst->logdetC += 2.0 * log(l[i][i]);
  if (!isfinite(dst->logdetC))
    return WAVE_INVALID_ATOM;

  wf_sym3_eig(dst->C, eig);
  dst->cmin = fmin(fmin(eig[0], eig[1]), eig[2]);
  dst->cmax = fmax(fmax(eig[0], eig[1]), eig[2]);
  if (!isfinite(dst->cmin) || !isfinite(dst->cmax) || dst->cmin <= 0.0)
    return WAVE_INVALID_ATOM;
  return WAVE_OK;
}

typedef struct WaveSortItem {
  double key;
  size_t idx;
} WaveSortItem;

static int wf_cmp_sort_item(const void *a, const void *b) {
  const WaveSortItem *x = (const WaveSortItem *)a;
  const WaveSortItem *y = (const WaveSortItem *)b;
  if (x->key < y->key)
    return -1;
  if (x->key > y->key)
    return 1;
  if (x->idx < y->idx)
    return -1;
  if (x->idx > y->idx)
    return 1;
  return 0;
}

static void wf_node_scan(WaveField *f, WaveNode *nd, const size_t *order,
                          size_t n) {
  size_t t;
  int d;
  nd->count = n;
  nd->amax = 0.0;
  nd->cmin = DBL_MAX;
  nd->cmax = -DBL_MAX;
  nd->kmax = 0.0;
  for (d = 0; d < 3; ++d) {
    nd->box_lo[d] = DBL_MAX;
    nd->box_hi[d] = -DBL_MAX;
  }
  for (t = 0; t < n; ++t) {
    const WaveAtomStored *at = &f->atoms[order[t]];
    double ka = 0.0;
    for (d = 0; d < 3; ++d) {
      if (at->mu[d] < nd->box_lo[d])
        nd->box_lo[d] = at->mu[d];
      if (at->mu[d] > nd->box_hi[d])
        nd->box_hi[d] = at->mu[d];
      ka += at->k[d] * at->k[d];
    }
    nd->amax = fmax(nd->amax, fabs(at->a));
    nd->cmin = fmin(nd->cmin, at->cmin);
    nd->cmax = fmax(nd->cmax, at->cmax);
    nd->kmax = fmax(nd->kmax, sqrt(ka));
  }
}

static int wf_build_node(WaveField *f, size_t *order, size_t n,
                         int *counter, int *out_index) {
  int my = (*counter)++;
  WaveNode *nd = &f->nodes[my];
  int axis, d;
  size_t mid;
  WaveSortItem *items;
  int left_index, right_index;
  int status;

  nd->left = -1;
  nd->right = -1;
  nd->atom = 0;
  wf_node_scan(f, nd, order, n);

  if (n == 1) {
    nd->atom = order[0];
    *out_index = my;
    return WAVE_OK;
  }

  axis = 0;
  if (nd->box_hi[1] - nd->box_lo[1] > nd->box_hi[axis] - nd->box_lo[axis])
    axis = 1;
  if (nd->box_hi[2] - nd->box_lo[2] > nd->box_hi[axis] - nd->box_lo[axis])
    axis = 2;

  items = (WaveSortItem *)malloc(n * sizeof(WaveSortItem));
  if (items == NULL)
    return WAVE_OVERFLOW;
  for (d = 0; d < (int)n; ++d) {
    items[d].key = f->atoms[order[d]].mu[axis];
    items[d].idx = order[d];
  }
  qsort(items, n, sizeof(WaveSortItem), wf_cmp_sort_item);
  for (d = 0; d < (int)n; ++d)
    order[d] = items[d].idx;
  free(items);

  mid = n / 2;
  status = wf_build_node(f, order, mid, counter, &left_index);
  if (status != WAVE_OK)
    return status;
  status = wf_build_node(f, order + mid, n - mid, counter, &right_index);
  if (status != WAVE_OK)
    return status;

  nd->left = left_index;
  nd->right = right_index;
  *out_index = my;
  return WAVE_OK;
}

WaveField *wave_field_create(const WaveAtom *atoms, size_t count) {
  WaveField *f;
  size_t i;
  size_t node_capacity;
  size_t *order;
  int counter = 0;

  if (count > 0 && atoms == NULL)
    return NULL;

  f = (WaveField *)calloc(1, sizeof(WaveField));
  if (f == NULL)
    return NULL;
  f->count = count;
  f->root = -1;

  if (count == 0)
    return f;

  f->atoms = (WaveAtomStored *)calloc(count, sizeof(WaveAtomStored));
  if (f->atoms == NULL) {
    free(f);
    return NULL;
  }
  for (i = 0; i < count; ++i) {
    const WaveAtom *src = &atoms[i];
    if (!wf_finite3(src->mu) || !wf_finite9(src->C) || !wf_finite3(src->k) ||
        !isfinite(src->a) || !isfinite(src->phi)) {
      wave_field_destroy(f);
      return NULL;
    }
    if (!wf_symmetric_enough(src) ||
        wf_store_atom(&f->atoms[i], src) != WAVE_OK) {
      wave_field_destroy(f);
      return NULL;
    }
  }

  /* A full binary tree with `count` leaves has 2*count-1 nodes. */
  node_capacity = 2 * count - 1;
  f->nodes = (WaveNode *)calloc(node_capacity, sizeof(WaveNode));
  order = (size_t *)malloc(count * sizeof(size_t));
  if (f->nodes == NULL || order == NULL) {
    free(order);
    wave_field_destroy(f);
    return NULL;
  }
  for (i = 0; i < count; ++i)
    order[i] = i;

  if (wf_build_node(f, order, count, &counter, &f->root) != WAVE_OK) {
    free(order);
    wave_field_destroy(f);
    return NULL;
  }
  free(order);
  f->node_count = counter;
  return f;
}

void wave_field_destroy(WaveField *field) {
  if (field == NULL)
    return;
  free(field->atoms);
  free(field->nodes);
  free(field);
}

size_t wave_field_count(const WaveField *field) {
  return field == NULL ? 0 : field->count;
}

/* -------------------------------------------------------------- sampling */

typedef struct WaveQuery {
  const WaveField *f;
  double P[3];
  double Sigma[3][3];
  double tolF;
  double tolG;
  double sigma_max;
  long double accBF;
  long double accBG;
  double sumF;
  double sumG[3];
  size_t visits;
  size_t leaves;
} WaveQuery;

/* Conservative group bounds valid for every atom in the node for this
 * query. The formulas are the triangle inequality over per-atom modulus
 * envelopes; see wave_field.h for the convolution derivation. */
static void wf_node_bounds(const WaveQuery *q, const WaveNode *nd,
                           long double *out_bf, long double *out_bg) {
  long double dnear2 = 0.0L, dfar2 = 0.0L;
  long double cmax_safe, cmin_safe, kmax_safe, smax_safe;
  long double r_lo, r_hi;
  long double m_bound, g_fac, bf, bg;
  int d;

  for (d = 0; d < 3; ++d) {
    long double p = (long double)q->P[d];
    long double lo = (long double)nd->box_lo[d];
    long double hi = (long double)nd->box_hi[d];
    long double dn = (p < lo) ? (lo - p) : (p > hi ? (p - hi) : 0.0L);
    long double near_gap = fabsl(p - lo);
    long double far_gap = fabsl(p - hi);
    long double far_corner = (near_gap < far_gap) ? hi : lo;
    long double df = p - far_corner;
    dnear2 += dn * dn;
    dfar2 += df * df;
  }

  cmax_safe = (long double)nd->cmax * (1.0L + 1.0e-12L);
  cmin_safe = (long double)nd->cmin * (1.0L - 1.0e-12L);
  kmax_safe = (long double)nd->kmax * (1.0L + 1.0e-12L);
  smax_safe = (long double)q->sigma_max * (1.0L + 1.0e-12L);

  /* lambda_max(C_i + Sigma) <= cmax_node + lambda_max(Sigma), and
   * lambda_min(R_i) = 1/lambda_max(C_i+Sigma), hence
   * y^T R_i y >= r_lo * ||y||^2. */
  r_lo = 1.0L / (cmax_safe + smax_safe);
  /* ||R_i||_2 = lambda_max(R_i) = 1/lambda_min(C_i+Sigma)
   * <= 1/lambda_min(C_i) <= 1/cmin_node. */
  r_hi = 1.0L / cmin_safe;

  /* N_i = sqrt(det C_i / det(C_i+Sigma)) <= 1 and the k damping <= 1. */
  m_bound = expl(-0.5L * r_lo * sqrtl(dnear2) * sqrtl(dnear2));

  bf = (long double)nd->count * (long double)nd->amax * m_bound;

  /* sqrt(||R y||^2 + ||R C k||^2), bounded with node extrema. */
  {
    long double ry = r_hi * sqrtl(dfar2);
    long double rck = r_hi * cmax_safe * kmax_safe;
    g_fac = sqrtl(ry * ry + rck * rck);
  }
  bg = (long double)nd->count * (long double)nd->amax * m_bound * g_fac;

  *out_bf = bf * WAVE_BOUND_MARGIN;
  *out_bg = bg * WAVE_BOUND_MARGIN;
}

/* Evaluates one atom's exact analytic convolution and adds it to the query
 * sums. This is the only place an atom's analytic value/gradient is computed,
 * and every call counts as one LeafEvaluation. */
static int wf_evaluate_leaf(WaveQuery *q, size_t atom_index) {
  const WaveAtomStored *at = &q->f->atoms[atom_index];
  double y[3], s[3][3], l[3][3], rmat[3][3];
  double bm[3][3], km[3][3];
  double ry[3], btk[3];
  double logdet_s, log_n, nfac, y_ry, k_kk;
  double m_env, phase, hre, him;
  double cp, sp, fi;
  int col, i, j;

  ++q->leaves;

  for (i = 0; i < 3; ++i)
    y[i] = q->P[i] - at->mu[i];

  for (i = 0; i < 3; ++i)
    for (j = 0; j < 3; ++j)
      s[i][j] = at->C[i][j] + q->Sigma[i][j];
  if (!wf_finite9(s) || wf_chol3(s, l) != 0)
    return WAVE_OVERFLOW;

  logdet_s = 0.0;
  for (i = 0; i < 3; ++i)
    logdet_s += 2.0 * log(l[i][i]);
  if (!isfinite(logdet_s))
    return WAVE_OVERFLOW;

  /* R = S^-1, one full Cholesky solve per column. */
  for (col = 0; col < 3; ++col) {
    double e[3] = {0.0, 0.0, 0.0};
    double x[3];
    e[col] = 1.0;
    if (wf_chol_solve_full(l, e, x) != 0)
      return WAVE_OVERFLOW;
    for (i = 0; i < 3; ++i)
      rmat[i][col] = x[i];
  }
  for (i = 0; i < 3; ++i) {
    for (j = i + 1; j < 3; ++j) {
      double v = 0.5 * (rmat[i][j] + rmat[j][i]);
      rmat[i][j] = rmat[j][i] = v;
    }
  }
  if (!wf_finite9(rmat))
    return WAVE_OVERFLOW;

  log_n = 0.5 * (at->logdetC - logdet_s);
  if (log_n > 0.0)
    log_n = 0.0; /* det(C) <= det(C+Sigma) for PSD Sigma */
  nfac = exp(log_n);

  wf_mat3_mul(at->C, rmat, bm); /* B = C (C+Sigma)^-1 */
  wf_mat3_mul(bm, q->Sigma, km); /* K = B Sigma */
  for (i = 0; i < 3; ++i) {
    for (j = i + 1; j < 3; ++j) {
      double v = 0.5 * (km[i][j] + km[j][i]);
      km[i][j] = km[j][i] = v;
    }
  }

  wf_mat3_vec(rmat, y, ry);
  y_ry = wf_dot3(y, ry);
  if (!isfinite(y_ry))
    return WAVE_OVERFLOW;
  if (y_ry < 0.0)
    y_ry = 0.0;

  {
    double kk_vec[3];
    wf_mat3_vec(km, at->k, kk_vec);
    k_kk = wf_dot3(at->k, kk_vec);
  }
  if (!isfinite(k_kk))
    return WAVE_OVERFLOW;
  if (k_kk < 0.0)
    k_kk = 0.0;

  m_env = nfac * exp(-0.5 * y_ry) * exp(-0.5 * k_kk);
  if (!isfinite(m_env))
    return WAVE_OVERFLOW;

  {
    double by[3];
    wf_mat3_vec(bm, y, by);
    phase = wf_dot3(at->k, by);
  }

  hre = m_env * cos(phase);
  him = m_env * sin(phase);
  cp = cos(at->phi);
  sp = sin(at->phi);

  fi = at->a * (cp * hre - sp * him);
  q->sumF += fi;
  if (!isfinite(q->sumF))
    return WAVE_OVERFLOW;

  for (i = 0; i < 3; ++i)
    btk[i] = bm[0][i] * at->k[0] + bm[1][i] * at->k[1] +
             bm[2][i] * at->k[2];

  for (i = 0; i < 3; ++i) {
    double vre = -ry[i];
    double vim = btk[i];
    double gh_re = hre * vre - him * vim;
    double gh_im = hre * vim + him * vre;
    double gi = at->a * (cp * gh_re - sp * gh_im);
    q->sumG[i] += gi;
    if (!isfinite(q->sumG[i]))
      return WAVE_OVERFLOW;
  }
  return WAVE_OK;
}

static int wf_visit(WaveQuery *q, int node_index) {
  const WaveNode *nd = &q->f->nodes[node_index];
  long double bf = 0.0L, bg = 0.0L;
  long double rem_f, rem_g;
  int exhaustive;
  int status;

  ++q->visits;
  wf_node_bounds(q, nd, &bf, &bg);

  rem_f = (long double)q->tolF - q->accBF;
  rem_g = (long double)q->tolG - q->accBG;
  exhaustive = (q->tolF == 0.0 && q->tolG == 0.0);

  /* Skip the whole group only when both guaranteed bounds fit the remaining
   * tolerance budget. The bound is added to the reported error regardless
   * of phase or signed cancellation inside the group. */
  if (!exhaustive && isfinite((double)bf) && isfinite((double)bg) &&
      bf <= rem_f && bg <= rem_g) {
    q->accBF += bf;
    q->accBG += bg;
    return WAVE_OK;
  }

  if (nd->left < 0)
    return wf_evaluate_leaf(q, nd->atom);

  status = wf_visit(q, nd->left);
  if (status != WAVE_OK)
    return status;
  return wf_visit(q, nd->right);
}

int wave_field_sample(const WaveField *field, const double P[3],
                      const double Sigma[3][3], double tol_value,
                      double tol_gradient, WaveSample *out) {
  WaveQuery q;
  WaveSample result;
  double sigma_eig[3];
  int status, i;

  if (field == NULL || P == NULL || Sigma == NULL || out == NULL)
    return WAVE_NULL_ARGUMENT;
  if (!isfinite(tol_value) || !isfinite(tol_gradient) || tol_value < 0.0 ||
      tol_gradient < 0.0)
    return WAVE_INVALID_ATOM;
  if (!wf_finite3(P) || !wf_finite9(Sigma))
    return WAVE_INVALID_FOOTPRINT;

  memset(&q, 0, sizeof(q));
  q.f = field;
  for (i = 0; i < 3; ++i) {
    q.P[i] = P[i];
    q.tolF = tol_value;
    q.tolG = tol_gradient;
  }
  memcpy(q.Sigma, Sigma, sizeof(q.Sigma));

  /* lambda_max(Sigma) for the group bounds; Sigma is PSD by contract. */
  wf_sym3_eig(q.Sigma, sigma_eig);
  q.sigma_max = fmax(0.0, fmax(fmax(sigma_eig[0], sigma_eig[1]),
                               sigma_eig[2]));
  if (!isfinite(q.sigma_max))
    return WAVE_OVERFLOW;

  memset(&result, 0, sizeof(result));

  if (field->count > 0) {
    status = wf_visit(&q, field->root);
    if (status != WAVE_OK)
      return status;
  }

  if (!isfinite(q.sumF) || !wf_finite3(q.sumG))
    return WAVE_OVERFLOW;

  result.F = q.sumF;
  for (i = 0; i < 3; ++i)
    result.G[i] = q.sumG[i];
  result.ErrorValue = (double)q.accBF;
  result.ErrorGradient = (double)q.accBG;
  result.NodeVisits = q.visits;
  result.LeafEvaluations = q.leaves;

  if (!isfinite(result.ErrorValue) || !isfinite(result.ErrorGradient) ||
      result.ErrorValue < 0.0 || result.ErrorGradient < 0.0)
    return WAVE_OVERFLOW;

  /* Commit only after everything succeeded: on failure *out is untouched. */
  *out = result;
  return WAVE_OK;
}
