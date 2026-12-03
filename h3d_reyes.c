#include "h3d_reyes.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

// ---------------------------------------------------------------------------
// Cubic Bernstein helpers
// ---------------------------------------------------------------------------

static void bern3(double u, double b[4]) {
  const double t = 1.0 - u;
  b[0] = t * t * t;
  b[1] = 3.0 * u * t * t;
  b[2] = 3.0 * u * u * t;
  b[3] = u * u * u;
}

// ---------------------------------------------------------------------------
// Plan structure
// ---------------------------------------------------------------------------

typedef struct {
  int nu, nv;        // powers of two, each <= 2^max_level
  int source_patch;  // caller's original patch index
  double *uv;        // (nu+1)*(nv+1) parametric uvs, row-major [v][u][2]
  double bu, bv, bd; // micro-edge bounds for u, v and diagonal edges
  long edge_start;   // offset into the edge enumeration
} re_block;

struct h3d_reyes_plan {
  int num_blocks;
  re_block *blocks;
  long total_vertices;
  long total_edges;
  h3d_reyes_camera cam;
  h3d_reyes_limits lim;
  h3d_fb *texture;   // borrowed, never written by the plan
  h3d_fb fb;         // owned offscreen A1R5G5B5 target plus depth
  double *open;      // [num_blocks][4][4][3], owned copies
  double *close;     // [num_blocks][4][4][3]
  double (*corner)[4][2]; // owned copies of the four corner uvs
};

// ---------------------------------------------------------------------------
// Small utilities
// ---------------------------------------------------------------------------

static int finite_h(hfloat_t v) { return isfinite((double)v); }

static int is_pow2(int v) { return v > 0 && (v & (v - 1)) == 0; }

static int valid_texture(const h3d_fb *tex) {
  if (tex == NULL) return 0;
  if (tex->buffer == NULL) return 0;
  if (tex->width == 0 || tex->height == 0) return 0;
  if (!is_pow2((int)tex->width) || !is_pow2((int)tex->height)) return 0;
  return 1;
}

// ---------------------------------------------------------------------------
// Planning: bounds
// ---------------------------------------------------------------------------
//
// For a surface point P = (x, y, z), d = -z, the thin-lens projection is
//   sx = W/2 + F ((x - lx)/d + lx/D)
//   sy = H/2 - F ((y - ly)/d + ly/D)
// with D = focus_distance.  The lx/D and ly/D terms cancel in a difference
// between two endpoints that share the same lens point, so the derivative of
// the projection with respect to the surface parameters (at a fixed lens) is
//   dsx/dq =  F/d * dx/dq +  F (x - lx)/d^2 * dz/dq
//   dsy/dq = -F/d * dy/dq -  F (y - ly)/d^2 * dz/dq
//
// Using d >= dmin, |x - lx| <= Xmax + R (and likewise for y), and the convex
// hull property for Bernstein patches, one gets a rigorous bound on the
// projected length of a parameter segment (du, dv):
//
//   B(du, dv) = hypot( cx_u du + cx_v dv, cy_u du + cy_v dv )
// where
//   cx_u = F A / dmin + F (Xmax + R) E / dmin^2
//   cx_v = F B / dmin + F (Xmax + R) G / dmin^2
//   cy_u = F C / dmin + F (Ymax + R) E / dmin^2
//   cy_v = F D / dmin + F (Ymax + R) G / dmin^2
// and A = max |dx/du|, B = max |dx/dv|, C = max |dy/du|, D = max |dy/dv|,
// E = max |dz/du|, G = max |dz/dv|.  These coefficient maxima are taken over
// the whole patch domain and the whole shutter interval.  Because every
// control coordinate is affine in the shutter parameter t, its absolute value
// is convex in t, so the maximum is attained at t = 0 or t = 1; the derivative
// control values are likewise affine in t.  Thus continuous shutter coverage
// needs only the two endpoint nets.  The bound is applied with the *same*
// time and *same* lens point for both segment endpoints: it never subtracts
// swept endpoint boxes.
//
// The actual surface depth range can be tightened from the control d values:
// d is a Bernstein combination (weights sum to one) of the endpoint control
// depths, hence dmin / dmax are the min / max over all control d.

typedef struct {
  double cx_u, cx_v, cy_u, cy_v;
  double dmin;
} re_coeff;

static void compute_coeff(const h3d_reyes_plan *plan, int block,
                          re_coeff *out) {
  const double *op = plan->open + (size_t)block * 48;
  const double *cl = plan->close + (size_t)block * 48;
  const h3d_reyes_camera *cam = &plan->cam;
  const double F = (double)cam->focal_pixels;
  const double R = (double)cam->lens_radius;

  double A = 0, B = 0, C = 0, D = 0, E = 0, G = 0;
  // Coordinate maxima for x and y (control values at both shutter endpoints).
  double Xmax = 0, Ymax = 0, dmin = 0;
  int first = 1;
  for (int k = 0; k < 2; k++) {
    const double *n = k ? cl : op;
    for (int j = 0; j < 4; j++) {
      for (int i = 0; i < 4; i++) {
        double x = n[(j * 4 + i) * 3 + 0];
        double y = n[(j * 4 + i) * 3 + 1];
        double dd = -n[(j * 4 + i) * 3 + 2];
        if (fabs(x) > Xmax) Xmax = fabs(x);
        if (fabs(y) > Ymax) Ymax = fabs(y);
        if (first || dd < dmin) dmin = dd;
        first = 0;
      }
    }
  }

  // Derivative control maxima.  For a degree-3 Bezier the derivative control
  // values are 3 (P[i+1] - P[i]) (and 3 (P[j+1] - P[j]) in v).  Each is affine
  // in t, so checking the two endpoint nets covers the whole shutter.
  for (int k = 0; k < 2; k++) {
    const double *n = k ? cl : op;
    for (int j = 0; j < 4; j++) {
      for (int i = 0; i < 4; i++) {
        double x = n[(j * 4 + i) * 3 + 0];
        double y = n[(j * 4 + i) * 3 + 1];
        double z = n[(j * 4 + i) * 3 + 2];
        if (i < 3) {
          int q = (j * 4 + i + 1) * 3;
          double dx = 3.0 * (n[q + 0] - x);
          double dy = 3.0 * (n[q + 1] - y);
          double dz = 3.0 * (n[q + 2] - z);
          if (fabs(dx) > A) A = fabs(dx);
          if (fabs(dy) > C) C = fabs(dy);
          if (fabs(dz) > E) E = fabs(dz);
        }
        if (j < 3) {
          int q = ((j + 1) * 4 + i) * 3;
          double dx = 3.0 * (n[q + 0] - x);
          double dy = 3.0 * (n[q + 1] - y);
          double dz = 3.0 * (n[q + 2] - z);
          if (fabs(dx) > B) B = fabs(dx);
          if (fabs(dy) > D) D = fabs(dy);
          if (fabs(dz) > G) G = fabs(dz);
        }
      }
    }
  }

  out->dmin = dmin;
  if (dmin <= 0.0) dmin = 1.0; // already validated, defensive only
  out->cx_u = F * A / dmin + F * (Xmax + R) * E / (dmin * dmin);
  out->cx_v = F * B / dmin + F * (Xmax + R) * G / (dmin * dmin);
  out->cy_u = F * C / dmin + F * (Ymax + R) * E / (dmin * dmin);
  out->cy_v = F * D / dmin + F * (Ymax + R) * G / (dmin * dmin);
}

static double seg_bound(const re_coeff *c, double du, double dv) {
  double bx = c->cx_u * du + c->cx_v * dv;
  double by = c->cy_u * du + c->cy_v * dv;
  return hypot(bx, by);
}

// ---------------------------------------------------------------------------
// Planning: choose the uniform grid
// ---------------------------------------------------------------------------

static int choose_grid(const re_coeff *c, double max_edge, int max_level,
                       int *out_nu, int *out_nv, double *out_bu,
                       double *out_bv, double *out_bd) {
  const double tol = max_edge;
  int best_nu = 0, best_nv = 0;
  long best_vertices = 0;
  double best_bu = 0, best_bv = 0, best_bd = 0;

  for (int ku = 0; ku <= max_level; ku++) {
    const int nu = 1 << ku;
    const double du = 1.0 / (double)nu;
    const double bu = seg_bound(c, du, 0.0);
    for (int kv = 0; kv <= max_level; kv++) {
      const int nv = 1 << kv;
      const double dv = 1.0 / (double)nv;
      const double bv = seg_bound(c, 0.0, dv);
      const double bd = seg_bound(c, du, dv);
      if (bu > tol || bv > tol || bd > tol) continue;
      long vertices = (long)(nu + 1) * (long)(nv + 1);
      if (best_nu == 0 || vertices < best_vertices ||
          (vertices == best_vertices && (long)nu + nv < best_nu + best_nv)) {
        best_nu = nu;
        best_nv = nv;
        best_vertices = vertices;
        best_bu = bu;
        best_bv = bv;
        best_bd = bd;
      }
    }
  }

  if (best_nu == 0) return 1;
  *out_nu = best_nu;
  *out_nv = best_nv;
  *out_bu = best_bu;
  *out_bv = best_bv;
  *out_bd = best_bd;
  return 0;
}

// ---------------------------------------------------------------------------
// Public planning API
// ---------------------------------------------------------------------------

int h3d_reyes_plan_create(h3d_reyes_plan **out, const h3d_reyes_patch *patches,
                          int num_patches, const h3d_reyes_camera *camera,
                          const h3d_reyes_limits *limits, h3d_fb *texture) {
  if (out == NULL) return 1;
  if (camera == NULL || limits == NULL || texture == NULL) return 1;
  if (num_patches < 0) return 1;
  if (num_patches == 0) return 1;
  if (patches == NULL) return 1;

  // Camera validation.
  const h3d_reyes_camera *cam = camera;
  if (cam->width < 1 || cam->width > 2048) return 1;
  if (cam->height < 1 || cam->height > 2048) return 1;
  if (!finite_h(cam->focal_pixels) || cam->focal_pixels <= 0) return 1;
  if (!finite_h(cam->focus_distance) || cam->focus_distance <= 0) return 1;
  if (!finite_h(cam->lens_radius) || cam->lens_radius < 0) return 1;
  if (!finite_h(cam->near_distance) || cam->near_distance <= 0) return 1;
  if (!finite_h(cam->far_distance) || cam->far_distance <= 0) return 1;
  if (!(cam->near_distance < cam->far_distance)) return 1;

  // Limits validation.
  const h3d_reyes_limits *lim = limits;
  if (!finite_h(lim->max_edge_pixels) || lim->max_edge_pixels <= 0) return 1;
  if (lim->max_level < 0 || lim->max_level > 12) return 1;
  if (lim->max_vertices < 0) return 1;

  if (!valid_texture(texture)) return 1;

  // Patch validation and temporary storage of grids.
  for (int p = 0; p < num_patches; p++) {
    const h3d_reyes_patch *pch = &patches[p];
    if (pch->open == NULL || pch->close == NULL) return 1;
    for (int j = 0; j < 4; j++)
      for (int i = 0; i < 4; i++)
        for (int d = 0; d < 3; d++) {
          hfloat_t o = pch->open[(j * 4 + i) * 3 + d];
          hfloat_t c = pch->close[(j * 4 + i) * 3 + d];
          if (!finite_h(o) || !finite_h(c)) return 1;
        }
    for (int k = 0; k < 4; k++) {
      if (!finite_h(pch->uv[k][0]) || !finite_h(pch->uv[k][1])) return 1;
    }
    // Every control point's depth at both shutter endpoints must be in the
    // camera's legal depth range.
    for (int k = 0; k < 2; k++) {
      const hfloat_t *n = k ? pch->close : pch->open;
      for (int j = 0; j < 4; j++)
        for (int i = 0; i < 4; i++) {
          double dd = -(double)n[(j * 4 + i) * 3 + 2];
          if (!(dd >= (double)cam->near_distance &&
                dd <= (double)cam->far_distance))
            return 1;
        }
    }
  }

  // Allocate the staging plan.  Nothing is published until full success.
  h3d_reyes_plan *plan = (h3d_reyes_plan *)calloc(1, sizeof(*plan));
  if (plan == NULL) return 1;
  plan->cam = *cam;
  plan->lim = *lim;
  plan->texture = texture;
  plan->num_blocks = num_patches;

  if (num_patches > 0) {
    plan->blocks = (re_block *)calloc((size_t)num_patches, sizeof(re_block));
    plan->open = (double *)malloc((size_t)num_patches * 48 * sizeof(double));
    plan->close = (double *)malloc((size_t)num_patches * 48 * sizeof(double));
    plan->corner =
        (double(*)[4][2])malloc((size_t)num_patches * sizeof(*plan->corner));
    if (plan->blocks == NULL || plan->open == NULL || plan->close == NULL ||
        plan->corner == NULL) {
      h3d_reyes_plan_free(plan);
      return 1;
    }
  }

  const size_t npix = (size_t)cam->width * (size_t)cam->height;
  plan->fb.width = (uint16_t)cam->width;
  plan->fb.height = (uint16_t)cam->height;
  plan->fb.buffer = (uint16_t *)malloc(npix * sizeof(uint16_t));
  plan->fb.dbuffer = (hfloat_t *)malloc(npix * sizeof(hfloat_t));
  if (plan->fb.buffer == NULL || plan->fb.dbuffer == NULL) {
    h3d_reyes_plan_free(plan);
    return 1;
  }

  for (int p = 0; p < num_patches; p++) {
    const h3d_reyes_patch *pch = &patches[p];
    for (int j = 0; j < 4; j++)
      for (int i = 0; i < 4; i++)
        for (int d = 0; d < 3; d++) {
          plan->open[(size_t)p * 48 + (j * 4 + i) * 3 + d] =
              (double)pch->open[(j * 4 + i) * 3 + d];
          plan->close[(size_t)p * 48 + (j * 4 + i) * 3 + d] =
              (double)pch->close[(j * 4 + i) * 3 + d];
        }
    for (int k = 0; k < 4; k++) {
      plan->corner[p][k][0] = (double)pch->uv[k][0];
      plan->corner[p][k][1] = (double)pch->uv[k][1];
    }
  }

  // Choose a grid per block.
  long total_vertices = 0;
  for (int p = 0; p < num_patches; p++) {
    re_coeff coeff;
    compute_coeff(plan, p, &coeff);
    int nu, nv;
    double bu, bv, bd;
    if (choose_grid(&coeff, (double)lim->max_edge_pixels, lim->max_level, &nu,
                    &nv, &bu, &bv, &bd)) {
      h3d_reyes_plan_free(plan);
      return 1;
    }
    plan->blocks[p].nu = nu;
    plan->blocks[p].nv = nv;
    plan->blocks[p].source_patch = p;
    plan->blocks[p].bu = bu;
    plan->blocks[p].bv = bv;
    plan->blocks[p].bd = bd;
    total_vertices += (long)(nu + 1) * (long)(nv + 1);
  }
  plan->total_vertices = total_vertices;
  if (total_vertices > (long)lim->max_vertices) {
    h3d_reyes_plan_free(plan);
    return 1;
  }

  // Build the parametric uv grids, edge prefixes and the edge count.
  long edge_start = 0;
  for (int p = 0; p < num_patches; p++) {
    re_block *b = &plan->blocks[p];
    b->edge_start = edge_start;
    edge_start += 6L * (long)b->nu * (long)b->nv;
    const int nu = b->nu, nv = b->nv;
    size_t nvert = (size_t)(nu + 1) * (size_t)(nv + 1);
    b->uv = (double *)malloc(nvert * 2 * sizeof(double));
    if (b->uv == NULL) {
      h3d_reyes_plan_free(plan);
      return 1;
    }
    // Store each parametric vertex's own (u,v), as required by the plan
    // contract.  Texture uv is not stored; render derives it from the corners.
    for (int iv = 0; iv <= nv; iv++) {
      double v = (double)iv / (double)nv;
      for (int iu = 0; iu <= nu; iu++) {
        double u = (double)iu / (double)nu;
        double *dst = b->uv + ((size_t)iv * (size_t)(nu + 1) + (size_t)iu) * 2;
        dst[0] = u;
        dst[1] = v;
      }
    }
  }
  plan->total_edges = edge_start;

  *out = plan;
  return 0;
}

void h3d_reyes_plan_free(h3d_reyes_plan *plan) {
  if (plan == NULL) return;
  if (plan->blocks != NULL) {
    for (int i = 0; i < plan->num_blocks; i++) free(plan->blocks[i].uv);
  }
  free(plan->blocks);
  free(plan->fb.buffer);
  free(plan->fb.dbuffer);
  free(plan->open);
  free(plan->close);
  free(plan->corner);
  free(plan);
}

int h3d_reyes_plan_block_count(const h3d_reyes_plan *plan) {
  return plan ? plan->num_blocks : 0;
}

long h3d_reyes_plan_vertex_count(const h3d_reyes_plan *plan) {
  return plan ? plan->total_vertices : 0;
}

int h3d_reyes_plan_grid(const h3d_reyes_plan *plan, int block, int *nu, int *nv,
                        int *source_patch, int *num_vertices) {
  if (plan == NULL || block < 0 || block >= plan->num_blocks) return 1;
  const re_block *b = &plan->blocks[block];
  if (nu) *nu = b->nu;
  if (nv) *nv = b->nv;
  if (source_patch) *source_patch = b->source_patch;
  if (num_vertices)
    *num_vertices = (b->nu + 1) * (b->nv + 1);
  return 0;
}

int h3d_reyes_plan_vertex_uv(const h3d_reyes_plan *plan, int block, int iu,
                             int iv, hfloat_t uv[2]) {
  if (plan == NULL || block < 0 || block >= plan->num_blocks) return 1;
  const re_block *b = &plan->blocks[block];
  if (iu < 0 || iu > b->nu || iv < 0 || iv > b->nv) return 1;
  const double *src =
      b->uv + ((size_t)iv * (size_t)(b->nu + 1) + (size_t)iu) * 2;
  uv[0] = (hfloat_t)src[0];
  uv[1] = (hfloat_t)src[1];
  return 0;
}

long h3d_reyes_plan_edge_count(const h3d_reyes_plan *plan) {
  return plan ? plan->total_edges : -1;
}

int h3d_reyes_plan_edge_get(const h3d_reyes_plan *plan, long index,
                            h3d_reyes_edge *out) {
  if (plan == NULL || out == NULL || index < 0 ||
      index >= plan->total_edges)
    return 1;

  int block = 0;
  while (index >= plan->blocks[block].edge_start +
                     6L * (long)plan->blocks[block].nu *
                         (long)plan->blocks[block].nv)
    block++;
  const re_block *b = &plan->blocks[block];
  long local = index - b->edge_start;
  long cell = local / 6;
  int which = (int)(local % 6);

  int cu = (int)(cell % b->nu);
  int cv = (int)(cell / b->nu);
  double u0 = (double)cu / (double)b->nu;
  double u1 = (double)(cu + 1) / (double)b->nu;
  double v0 = (double)cv / (double)b->nv;
  double v1 = (double)(cv + 1) / (double)b->nv;

  out->block = block;
  out->source_patch = b->source_patch;
  out->cell_u = cu;
  out->cell_v = cv;

  // Cell triangles: half 0 = (00,10,11), half 1 = (00,01,11).
  switch (which) {
  case 0: // half 0, edge 0: (00)-(10), a u edge
    out->half = 0;
    out->edge = 0;
    out->u0 = u0;
    out->v0 = v0;
    out->u1 = u1;
    out->v1 = v0;
    out->bound = (hfloat_t)b->bu;
    break;
  case 1: // half 0, edge 1: (10)-(11), a v edge
    out->half = 0;
    out->edge = 1;
    out->u0 = u1;
    out->v0 = v0;
    out->u1 = u1;
    out->v1 = v1;
    out->bound = (hfloat_t)b->bv;
    break;
  case 2: // half 0, edge 2: diagonal (11)-(00)
  case 5: // half 1, edge 2: diagonal (11)-(00)
    out->half = which == 2 ? 0 : 1;
    out->edge = 2;
    out->u0 = u1;
    out->v0 = v1;
    out->u1 = u0;
    out->v1 = v0;
    out->bound = (hfloat_t)b->bd;
    break;
  case 3: // half 1, edge 0: (00)-(01), a v edge
    out->half = 1;
    out->edge = 0;
    out->u0 = u0;
    out->v0 = v0;
    out->u1 = u0;
    out->v1 = v1;
    out->bound = (hfloat_t)b->bv;
    break;
  case 4: // half 1, edge 1: (01)-(11), a u edge
    out->half = 1;
    out->edge = 1;
    out->u0 = u0;
    out->v0 = v1;
    out->u1 = u1;
    out->v1 = v1;
    out->bound = (hfloat_t)b->bu;
    break;
  }
  return 0;
}

// ---------------------------------------------------------------------------
// Rendering
// ---------------------------------------------------------------------------

// Surface point at patch parameters (u,v) and shutter time t, in camera space.
static void eval_point(const h3d_reyes_plan *plan, int block, double u,
                       double v, double t, double out[3]) {
  double bu[4], bv[4];
  bern3(u, bu);
  bern3(v, bv);
  const double *op = plan->open + (size_t)block * 48;
  const double *cl = plan->close + (size_t)block * 48;
  for (int d = 0; d < 3; d++) {
    double s = 0.0;
    for (int j = 0; j < 4; j++) {
      for (int i = 0; i < 4; i++) {
        double o = op[(j * 4 + i) * 3 + d];
        double c = cl[(j * 4 + i) * 3 + d];
        s += bv[j] * bu[i] * (o + t * (c - o));
      }
    }
    out[d] = s;
  }
}

int h3d_reyes_plan_eval_point(const h3d_reyes_plan *plan, int block, hfloat_t u,
                              hfloat_t v, hfloat_t time, hfloat_t out_xyz[3]) {
  if (plan == NULL || out_xyz == NULL) return 1;
  if (block < 0 || block >= plan->num_blocks) return 1;
  if (!finite_h(u) || !finite_h(v) || !finite_h(time)) return 1;
  double p[3];
  eval_point(plan, block, (double)u, (double)v, (double)time, p);
  out_xyz[0] = (hfloat_t)p[0];
  out_xyz[1] = (hfloat_t)p[1];
  out_xyz[2] = (hfloat_t)p[2];
  return 0;
}

h3d_fb *h3d_reyes_plan_framebuffer(h3d_reyes_plan *plan) {
  return plan ? &plan->fb : NULL;
}

int h3d_reyes_plan_max_bound(const h3d_reyes_plan *plan, hfloat_t *out) {
  if (plan == NULL || out == NULL) return 1;
  double m = 0;
  for (int i = 0; i < plan->num_blocks; i++) {
    const re_block *b = &plan->blocks[i];
    if (b->bu > m) m = b->bu;
    if (b->bv > m) m = b->bv;
    if (b->bd > m) m = b->bd;
  }
  *out = (hfloat_t)m;
  return 0;
}

// Camera-space point to a homogeneous clip-space vertex.  After
// h3d_3dface_normalize divides by d, we get NDC (ndcx, ndcy, 0, 1); w = d > 0
// passes the near plane, while w +/- x and w +/- y reproduce the exact
// viewport rectangle.  Clip interpolation of these quantities is linear in
// 1/d, matching the production path.
static void project_vertex(const h3d_reyes_plan *plan, int block, double u,
                           double v, double t, double lx, double ly,
                           h3d_3dvert *out) {
  double p[3];
  eval_point(plan, block, u, v, t, p);
  const h3d_reyes_camera *cam = &plan->cam;
  const double F = (double)cam->focal_pixels;
  const double fd = (double)cam->focus_distance;
  const double d = -p[2];
  double sx = 0.5 * (double)cam->width +
              F * ((p[0] - lx) / d + lx / fd);
  double sy = 0.5 * (double)cam->height -
              F * ((p[1] - ly) / d + ly / fd);
  double ndcx = 2.0 * sx / (double)cam->width - 1.0;
  double ndcy = 1.0 - 2.0 * sy / (double)cam->height;

  // Homogeneous coordinates: after h3d_3dface_normalize divides by w we get
  // (ndcx, ndcy, 0, 1).  w = d > 0 so the near plane (w + z) passes, while
  // w +/- x and w +/- y implement the exact viewport rectangle.
  out->pos[0] = (hfloat_t)(ndcx * d);
  out->pos[1] = (hfloat_t)(ndcy * d);
  out->pos[2] = 0.0f;
  out->pos[3] = (hfloat_t)d;

  double texu = 0.0, texv = 0.0;
  {
    // Bilinear corner uv interpolation at this parametric point.  The stored
    // vertex uvs are the parametric (u,v); the texture uv is derived here.
    const double *c00 = plan->corner[block][0];
    const double *c10 = plan->corner[block][1];
    const double *c11 = plan->corner[block][2];
    const double *c01 = plan->corner[block][3];
    texu = (1 - u) * (1 - v) * c00[0] + u * (1 - v) * c10[0] +
           u * v * c11[0] + (1 - u) * v * c01[0];
    texv = (1 - u) * (1 - v) * c00[1] + u * (1 - v) * c10[1] +
           u * v * c11[1] + (1 - u) * v * c01[1];
  }
  out->interpolants[0] = (hfloat_t)(texu / d);
  out->interpolants[1] = (hfloat_t)(texv / d);
  out->interpolants[2] = (hfloat_t)(1.0 / d);
}

static void submit_triangle(const h3d_reyes_plan *plan, h3d_3dface *face,
                            h3d_fb *fb) {
  h3d_3dface clipped[H3D_MAXCLIP];
  int tris = h3d_3dface_clip(*face, clipped, 3);
  h3d_rasterface rface;
  for (int ti = 0; ti < tris; ti++) {
    // Refit clipped points to w = 1.  The preview surface is two-sided, so we
    // do not cull either winding; H3DTRI's own rules handle the coverage.
    (void)h3d_3dface_normalize(clipped[ti]);
    for (int v = 0; v < 3; v++) {
      memcpy(rface[v].interpolants, clipped[ti][v].interpolants,
             sizeof(hfloat_t) * 3);
      h3d_viewport(clipped[ti][v].pos, plan->cam.width, plan->cam.height,
                   rface[v].pos);
    }
    h3d_3dface_submit_texdepth(rface, fb, plan->texture);
  }
}

static void render_sample(const h3d_reyes_plan *plan,
                          const h3d_reyes_sample *s, uint16_t *pixels,
                          hfloat_t *depth) {
  const int width = plan->cam.width;
  const int height = plan->cam.height;
  const h3d_reyes_sample smp = *s;
  h3d_fb fb;
  fb.buffer = pixels;
  fb.dbuffer = depth;
  fb.width = (uint16_t)width;
  fb.height = (uint16_t)height;

  for (int b = 0; b < plan->num_blocks; b++) {
    const re_block *blk = &plan->blocks[b];
    const int nu = blk->nu, nv = blk->nv;
    for (int iv = 0; iv < nv; iv++) {
      double v0 = (double)iv / (double)nv;
      double v1 = (double)(iv + 1) / (double)nv;
      for (int iu = 0; iu < nu; iu++) {
        double u0 = (double)iu / (double)nu;
        double u1 = (double)(iu + 1) / (double)nu;
        h3d_3dvert p00, p10, p11, p01;
        project_vertex(plan, b, u0, v0, (double)smp.time, (double)smp.lens_x,
                       (double)smp.lens_y, &p00);
        project_vertex(plan, b, u1, v0, (double)smp.time, (double)smp.lens_x,
                       (double)smp.lens_y, &p10);
        project_vertex(plan, b, u1, v1, (double)smp.time, (double)smp.lens_x,
                       (double)smp.lens_y, &p11);
        project_vertex(plan, b, u0, v1, (double)smp.time, (double)smp.lens_x,
                       (double)smp.lens_y, &p01);

        h3d_3dface f0, f1;
        f0[0] = p00;
        f0[1] = p10;
        f0[2] = p11;
        f1[0] = p00;
        f1[1] = p01;
        f1[2] = p11;
        submit_triangle(plan, &f0, &fb);
        submit_triangle(plan, &f1, &fb);
      }
    }
  }
}

int h3d_reyes_render(h3d_reyes_plan *plan, const h3d_reyes_sample *samples,
                     int num_samples, const hfloat_t background[3],
                     double *out_rgb) {
  if (plan == NULL || samples == NULL || num_samples <= 0) return 1;
  if (background == NULL || out_rgb == NULL) return 1;
  if (!valid_texture(plan->texture)) return 1;
  for (int i = 0; i < 3; i++) {
    if (!finite_h(background[i]) || background[i] < 0.0f ||
        background[i] > 1.0f)
      return 1;
  }

  const double R = (double)plan->cam.lens_radius;
  const double R2 = R * R;
  for (int i = 0; i < num_samples; i++) {
    if (!finite_h(samples[i].time) || !finite_h(samples[i].lens_x) ||
        !finite_h(samples[i].lens_y))
      return 1;
    if (samples[i].time < 0.0f || samples[i].time > 1.0f) return 1;
    double lx = (double)samples[i].lens_x;
    double ly = (double)samples[i].lens_y;
    double r2 = lx * lx + ly * ly;
    // Small tolerance so a mathematically on-boundary sample is accepted.
    if (r2 > R2 + 1e-9 * (1.0 + R2)) return 1;
  }

  const size_t npix = (size_t)plan->cam.width * (size_t)plan->cam.height;
  double *accum = (double *)malloc(npix * 3 * sizeof(double));
  if (accum == NULL) return 1;
  uint16_t *pixels = plan->fb.buffer;
  hfloat_t *depth = plan->fb.dbuffer;

  uint16_t bg = H3DC_A1R5G5B5(1, (int)(background[0] * 31 + 0.5),
                              (int)(background[1] * 31 + 0.5),
                              (int)(background[2] * 31 + 0.5));

  for (size_t i = 0; i < npix * 3; i++) accum[i] = 0.0;

  for (int si = 0; si < num_samples; si++) {
    for (size_t i = 0; i < npix; i++) {
      pixels[i] = bg;
      depth[i] = 0.0f;
    }
    render_sample(plan, &samples[si], pixels, depth);
    const double inv = 1.0 / 31.0;
    for (size_t i = 0; i < npix; i++) {
      if (depth[i] > 0.0f) {
        uint16_t c = pixels[i];
        accum[i * 3 + 0] += (double)H3DC_R5(c) * inv;
        accum[i * 3 + 1] += (double)H3DC_G5(c) * inv;
        accum[i * 3 + 2] += (double)H3DC_B5(c) * inv;
      } else {
        // Nothing covered this pixel in this sample: the caller's background
        // RGB is a continuous [0,1] value, not a per-sample 5-bit color.
        accum[i * 3 + 0] += (double)background[0];
        accum[i * 3 + 1] += (double)background[1];
        accum[i * 3 + 2] += (double)background[2];
      }
    }
  }

  const double invn = 1.0 / (double)num_samples;
  for (size_t i = 0; i < npix; i++) {
    out_rgb[i * 3 + 0] = accum[i * 3 + 0] * invn;
    out_rgb[i * 3 + 1] = accum[i * 3 + 1] * invn;
    out_rgb[i * 3 + 2] = accum[i * 3 + 2] * invn;
  }

  // Only now quantize the averaged image once into the A1R5G5B5 framebuffer.
  for (size_t i = 0; i < npix; i++) {
    int r = (int)floor(out_rgb[i * 3 + 0] * 31.0 + 0.5);
    int g = (int)floor(out_rgb[i * 3 + 1] * 31.0 + 0.5);
    int b = (int)floor(out_rgb[i * 3 + 2] * 31.0 + 0.5);
    if (r < 0) r = 0;
    if (r > 31) r = 31;
    if (g < 0) g = 0;
    if (g > 31) g = 31;
    if (b < 0) b = 0;
    if (b > 31) b = 31;
    plan->fb.buffer[i] = H3DC_A1R5G5B5(1, r, g, b);
  }

  free(accum);
  return 0;
}
