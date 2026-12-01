#include "h3d_reyes.h"

#include "haloo3d_3d.h"

#include <float.h>
#include <limits.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

// ---------------------------------------------------------------------------
// Bernstein tensor-product surface
// ---------------------------------------------------------------------------

static double bern3(double b0, double b1, double b2, double b3, double t) {
  const double mt = 1.0 - t;
  const double mt2 = mt * mt;
  const double t2 = t * t;
  return b0 * mt2 * mt + 3.0 * b1 * mt2 * t + 3.0 * b2 * mt * t2 +
         b3 * t2 * t;
}

// Evaluate one component of a 4x4 control net at (u, v).  The net is laid out
// as [v][u] (u varies fastest).
static double net_eval(const double net[H3D_REYES_CTRL][3], int comp, double u,
                       double v) {
  double rows[4];
  for (int j = 0; j < 4; j++) {
    rows[j] = bern3(net[j * 4 + 0][comp], net[j * 4 + 1][comp],
                    net[j * 4 + 2][comp], net[j * 4 + 3][comp], u);
  }
  return bern3(rows[0], rows[1], rows[2], rows[3], v);
}

static void patch_eval(const h3d_reyes_patch *patch, double u, double v,
                       int close_end, double out[3]) {
  const double(*net)[3] = close_end ? patch->close : patch->open;
  for (int c = 0; c < 3; c++) {
    out[c] = net_eval(net, c, u, v);
  }
}

// Bilinear interpolation of the four texture corners, ordered
// (0,0), (1,0), (1,1), (0,1).
static void patch_uv(const h3d_reyes_patch *patch, double u, double v,
                     double out[2]) {
  const double su = 1.0 - u;
  const double sv = 1.0 - v;
  for (int c = 0; c < 2; c++) {
    out[c] = patch->corners[0][c] * su * sv +
             patch->corners[1][c] * u * sv + patch->corners[2][c] * u * v +
             patch->corners[3][c] * su * v;
  }
}

// ---------------------------------------------------------------------------
// Validation
// ---------------------------------------------------------------------------

static int finite(double x) { return isfinite(x) != 0; }

static int valid_limits(const h3d_reyes_limits *lim) {
  if (!lim) {
    return 0;
  }
  if (!finite((double)lim->max_edge_pixels) || lim->max_edge_pixels <= 0) {
    return 0;
  }
  if (lim->max_vertices <= 0) {
    return 0;
  }
  if (lim->max_level < 0 || lim->max_level > 12) {
    return 0;
  }
  return 1;
}

static int valid_camera(const h3d_reyes_camera *cam) {
  if (!cam) {
    return 0;
  }
  if (cam->width < 1 || cam->width > 2048 || cam->height < 1 ||
      cam->height > 2048) {
    return 0;
  }
  if (!finite(cam->focal_pixels) || cam->focal_pixels <= 0.0 ||
      !finite(cam->focus_distance) || cam->focus_distance <= 0.0 ||
      !finite(cam->lens_radius) || cam->lens_radius < 0.0) {
    return 0;
  }
  if (!finite(cam->near_distance) || !finite(cam->far_distance)) {
    return 0;
  }
  // The actual surface depths are checked per patch: d = -z must be strictly
  // positive for the projection and the lens offset, and the whole moving
  // surface must stay inside the requested near/far range.
  if (!(cam->near_distance < cam->far_distance) ||
      !(cam->far_distance > 0.0)) {
    return 0;
  }
  return 1;
}

static int valid_patch(const h3d_reyes_patch *patch,
                       const h3d_reyes_camera *cam) {
  if (!patch) {
    return 0;
  }
  // The texture is borrowed but mandatory.  Nearest sampling masks with
  // width-1 / height-1, so the extents must be powers of two.
  if (!patch->texture || !patch->texture->buffer ||
      patch->texture->width == 0 || patch->texture->height == 0 ||
      !H3D_IS2POW((unsigned)patch->texture->width) ||
      !H3D_IS2POW((unsigned)patch->texture->height)) {
    return 0;
  }
  for (int i = 0; i < H3D_REYES_CTRL; i++) {
    for (int c = 0; c < 3; c++) {
      if (!finite(patch->open[i][c]) || !finite(patch->close[i][c])) {
        return 0;
      }
    }
    // Both control nets must lie inside the depth range at both shutter
    // ends, and their depth must be strictly positive (the Bezier surface
    // stays in the convex hull of the control points, so this also covers
    // every intermediate time): d = -z is a denominator.
    const double dopen = -patch->open[i][2];
    const double dclose = -patch->close[i][2];
    if (!(dopen > 0.0) || !(dclose > 0.0)) {
      return 0;
    }
    if (dopen < cam->near_distance || dopen > cam->far_distance ||
        dclose < cam->near_distance || dclose > cam->far_distance) {
      return 0;
    }
  }
  for (int i = 0; i < H3D_REYES_CORNERS; i++) {
    for (int c = 0; c < 2; c++) {
      if (!finite(patch->corners[i][c])) {
        return 0;
      }
    }
  }
  return 1;
}

// ---------------------------------------------------------------------------
// Conservative projected edge bound
// ---------------------------------------------------------------------------
//
// Thin-lens projection of a camera-space point (d = -z > 0):
//
//   sx = width/2  + F * ((x - lx)/d + lx/focus)
//   sy = height/2 - F * ((y - ly)/d + ly/focus)
//
// For two points A and B evaluated at the same shutter time and the same
// lens point, the focus terms cancel:
//
//   sxA - sxB = F * ( xA/dA - xB/dB - lx * (1/dA - 1/dB) )
//   syA - syB = -F * ( yA/dA - yB/dB - ly * (1/dA - 1/dB) )
//
// and likewise for y.  With linear control-point motion, every vertex moves
// linearly: X(t) = X0 + t * Xm, hence d(t) is linear and in
// [near_distance, far_distance] for the whole shutter.
//
// The rational difference r(t) = xA(t)/dA(t) - xB(t)/dB(t) is written over
// the common positive denominator dA(t) dB(t):
//
//   r(t) = N(t) / (dA(t) dB(t)),
//   N(t) = xA(t) dB(t) - xB(t) dA(t)   (a quadratic polynomial)
//
// and for a quadratic, |N(t)| <= max(|b0|, |b1|, |b2|) with its Bernstein
// coefficients.  The denominator is at least
// min(dA0, dA1) * min(dB0, dB1).  The lens factor is
//
//   1/dA - 1/dB = (dB - dA) / (dA dB),
//
// whose numerator is linear, so |1/dA - 1/dB| is bounded the same way.  This
// gives a bound valid for every t in [0,1] and every point of the closed
// lens disk, and it degrades gracefully to the exact edge length for a plane
// moving rigidly (dA = dB and the lens term vanishes), instead of summing two
// endpoint sweeps.

static double max_abs_quadratic(double c0, double c1, double c2) {
  // Bernstein coefficients on [0,1] for c0 + c1 t + c2 t^2.
  double b0 = c0;
  double b1 = c0 + 0.5 * c1;
  double b2 = c0 + c1 + c2;
  double m = fabs(b0);
  if (fabs(b1) > m) {
    m = fabs(b1);
  }
  if (fabs(b2) > m) {
    m = fabs(b2);
  }
  return m;
}

static double max_abs_linear(double c0, double c1) {
  double m = fabs(c0);
  if (fabs(c0 + c1) > m) {
    m = fabs(c0 + c1);
  }
  return m;
}

static double edge_bound(const double pa[3], const double qa[3],
                         const double pb[3], const double qb[3],
                         const h3d_reyes_camera *cam) {
  const double F = cam->focal_pixels;
  const double r = cam->lens_radius;

  // Open depths are positive by validation; the motion is linear in t.
  const double dA0 = -pa[2];
  const double dA1 = -(pa[2] + qa[2]);
  const double dB0 = -pb[2];
  const double dB1 = -(pb[2] + qb[2]);
  const double dAm = dA1 - dA0;
  const double dBm = dB1 - dB0;

  const double Dmin = fmin(dA0, dA1) * fmin(dB0, dB1);
  if (!(Dmin > 0.0)) {
    // Cannot happen for validated input; return a flag value that will make
    // planning fail rather than silently under-bound.
    return HUGE_VAL;
  }

  const double axm = qa[0], aym = qa[1];
  const double bxm = qb[0], bym = qb[1];

  // N_x(t) = (ax0 + axm t)(dB0 + dBm t) - (bx0 + bxm t)(dA0 + dAm t)
  const double nx0 = pa[0] * dB0 - pb[0] * dA0;
  const double nx1 = axm * dB0 + pa[0] * dBm - (bxm * dA0 + pb[0] * dAm);
  const double nx2 = axm * dBm - bxm * dAm;
  const double ny0 = pa[1] * dB0 - pb[1] * dA0;
  const double ny1 = aym * dB0 + pa[1] * dBm - (bym * dA0 + pb[1] * dAm);
  const double ny2 = aym * dBm - bym * dAm;

  const double rx = max_abs_quadratic(nx0, nx1, nx2) / Dmin;
  const double ry = max_abs_quadratic(ny0, ny1, ny2) / Dmin;

  // K(t) = 1/dA - 1/dB = (dB - dA) / (dA dB)
  const double k0 = dB0 - dA0;
  const double k1 = dBm - dAm;
  const double kmax = max_abs_linear(k0, k1) / Dmin;

  const double dx = F * (rx + r * kmax);
  const double dy = F * (ry + r * kmax);
  double bound = sqrt(dx * dx + dy * dy);
  // Guard the real-arithmetic bound against floating-point rounding in the
  // evaluation the renderer performs later.  This is far below the 1e-6
  // allowance in the acceptance criterion.
  bound *= 1.0 + 1e-12;
  bound += 1e-15;
  return bound;
}

// ---------------------------------------------------------------------------
// Plan construction
// ---------------------------------------------------------------------------

static void free_plan_fields(h3d_reyes_plan *plan) {
  if (!plan) {
    return;
  }
  free(plan->patches);
  free(plan->blocks);
  free(plan->vertices);
  free(plan->edges);
  free(plan->vertex_open);
  free(plan->vertex_close);
  memset(plan, 0, sizeof(*plan));
}

void h3d_reyes_plan_free(h3d_reyes_plan *plan) {
  if (!plan) {
    return;
  }
  free_plan_fields(plan);
  free(plan);
}

int h3d_reyes_plan_num_vertices(const h3d_reyes_plan *plan) {
  return plan ? plan->num_vertices : 0;
}

int h3d_reyes_plan_num_edges(const h3d_reyes_plan *plan) {
  return plan ? plan->num_edges : 0;
}

double h3d_reyes_plan_max_upper_bound(const h3d_reyes_plan *plan) {
  return plan ? plan->max_upper_bound : 0.0;
}

// Number of distinct micro edges in an nu x nv cell grid: one diagonal per
// cell plus all horizontal and vertical grid edges.
static int grid_edge_count(int nu, int nv) {
  return 3 * nu * nv + nu + nv;
}

// Evaluate the open/close positions of one grid vertex.
static void eval_vertex(const h3d_reyes_patch *patch, int nu, int nv, int iu,
                        int iv, double open[3], double close[3]) {
  const double u = (double)iu / (double)nu;
  const double v = (double)iv / (double)nv;
  patch_eval(patch, u, v, 0, open);
  patch_eval(patch, u, v, 1, close);
}

// Bound of the edge between two parameter vertices, using their evaluated
// open/close positions.  The motion of each endpoint is linear in t.
static double vertex_edge_bound(const double aopen[3], const double aclose[3],
                                const double bopen[3], const double bclose[3],
                                const h3d_reyes_camera *cam) {
  double qa[3], qb[3];
  for (int c = 0; c < 3; c++) {
    qa[c] = aclose[c] - aopen[c];
    qb[c] = bclose[c] - bopen[c];
  }
  return edge_bound(aopen, qa, bopen, qb, cam);
}

// Check every distinct edge of the grid, early-outing on the first
// violation.  Vertices are evaluated on demand: only the two rows of the
// current horizontal strip are kept in memory, which also makes the check
// independent of the final vertex budget.
static int grid_feasible(const h3d_reyes_patch *patch, int nu, int nv,
                         const h3d_reyes_camera *cam, double limit) {
  double *prev_open = malloc(sizeof(double) * 3 * (size_t)(nu + 1));
  double *prev_close = malloc(sizeof(double) * 3 * (size_t)(nu + 1));
  double *cur_open = malloc(sizeof(double) * 3 * (size_t)(nu + 1));
  double *cur_close = malloc(sizeof(double) * 3 * (size_t)(nu + 1));
  int ok = 1;
  if (!prev_open || !prev_close || !cur_open || !cur_close) {
    free(prev_open);
    free(prev_close);
    free(cur_open);
    free(cur_close);
    return 0;
  }

  for (int iv = 0; iv <= nv && ok; iv++) {
    double *row_open = (iv & 1) ? prev_open : cur_open;
    double *row_close = (iv & 1) ? prev_close : cur_close;
    for (int iu = 0; iu <= nu; iu++) {
      eval_vertex(patch, nu, nv, iu, iv, row_open + 3 * iu,
                  row_close + 3 * iu);
    }
    // Horizontal edges within this row.
    for (int iu = 0; iu < nu; iu++) {
      if (!(vertex_edge_bound(row_open + 3 * iu, row_close + 3 * iu,
                              row_open + 3 * (iu + 1),
                              row_close + 3 * (iu + 1), cam) <= limit)) {
        ok = 0;
        break;
      }
    }
    if (ok && iv > 0) {
      // Vertical and diagonal edges connecting to the previous row.
      const double *up_open = (iv & 1) ? cur_open : prev_open;
      const double *up_close = (iv & 1) ? cur_close : prev_close;
      for (int iu = 0; iu < nu; iu++) {
        if (!(vertex_edge_bound(row_open + 3 * iu, row_close + 3 * iu,
                                up_open + 3 * iu, up_close + 3 * iu, cam) <=
              limit)) {
          ok = 0;
          break;
        }
        if (!(vertex_edge_bound(row_open + 3 * iu, row_close + 3 * iu,
                                up_open + 3 * (iu + 1),
                                up_close + 3 * (iu + 1), cam) <= limit)) {
          ok = 0;
          break;
        }
      }
      // The vertical edge on the far right is included by the diagonal loop
      // only up to nu-1; add the last vertical explicitly.
      if (ok) {
        if (!(vertex_edge_bound(row_open + 3 * nu, row_close + 3 * nu,
                                up_open + 3 * nu, up_close + 3 * nu, cam) <=
              limit)) {
          ok = 0;
        }
      }
    }
  }

  free(prev_open);
  free(prev_close);
  free(cur_open);
  free(cur_close);
  return ok;
}

// Find a grid satisfying the bound with the fewest stored vertices.
// nu and nv are powers of two no larger than 2^max_level.  The search starts
// from the coarsest square grid and refines both axes until a feasible grid
// is found; if no grid within max_level / max_vertices works, planning fails.
static int choose_grid(const h3d_reyes_patch *patch,
                       const h3d_reyes_camera *cam,
                       const h3d_reyes_limits *lim, int *out_nu,
                       int *out_nv) {
  const double limit = (double)lim->max_edge_pixels * (1.0 + 1e-6);
  const int max_side = 1 << lim->max_level;

  // Candidate cell counts per axis: powers of two up to max_side.
  int best_count = INT_MAX;
  int best_nu = 0, best_nv = 0;
  int found = 0;

  // Search levels in increasing vertex-count order.  For each level pair we
  // keep the smallest feasible product.
  for (int lu = 0; lu <= lim->max_level; lu++) {
    const int nu = 1 << lu;
    if (nu > max_side) {
      break;
    }
    for (int lv = 0; lv <= lim->max_level; lv++) {
      const int nv = 1 << lv;
      const long count = (long)(nu + 1) * (long)(nv + 1);
      if (count > lim->max_vertices || count >= best_count) {
        continue;
      }
      if (grid_feasible(patch, nu, nv, cam, limit)) {
        best_count = (int)count;
        best_nu = nu;
        best_nv = nv;
        found = 1;
      }
    }
  }

  if (!found) {
    return 0;
  }
  *out_nu = best_nu;
  *out_nv = best_nv;
  return 1;
}

// Evaluate the open/close positions of every grid vertex for one block.
// The grid is stored row-major with nu+1 vertices per row.
static void eval_grid(const h3d_reyes_patch *patch, int nu, int nv,
                      double *vopen, double *vclose) {
  const int stride = nu + 1;
  for (int iv = 0; iv <= nv; iv++) {
    for (int iu = 0; iu <= nu; iu++) {
      const int i = iv * stride + iu;
      eval_vertex(patch, nu, nv, iu, iv, vopen + 3 * (size_t)i,
                  vclose + 3 * (size_t)i);
    }
  }
}

h3d_reyes_plan *h3d_reyes_plan_create(const h3d_reyes_patch *patches,
                                      int patch_count,
                                      const h3d_reyes_camera *camera,
                                      const h3d_reyes_limits *limits) {
  if (!valid_limits(limits) || !valid_camera(camera) || patch_count <= 0 ||
      !patches) {
    return NULL;
  }
  for (int b = 0; b < patch_count; b++) {
    if (!valid_patch(&patches[b], camera)) {
      return NULL;
    }
  }

  h3d_reyes_plan *plan = calloc(1, sizeof(*plan));
  if (!plan) {
    return NULL;
  }
  plan->camera = *camera;
  plan->limits = *limits;
  plan->num_blocks = patch_count;

  plan->patches = malloc(sizeof(h3d_reyes_patch) * (size_t)patch_count);
  plan->blocks = calloc((size_t)patch_count, sizeof(h3d_reyes_block));
  if (!plan->patches || !plan->blocks) {
    h3d_reyes_plan_free(plan);
    return NULL;
  }
  memcpy(plan->patches, patches,
         sizeof(h3d_reyes_patch) * (size_t)patch_count);

  // Choose the smallest grid for each block independently.
  struct grid_choice {
    int nu;
    int nv;
  };
  struct grid_choice *choices =
      malloc(sizeof(struct grid_choice) * (size_t)patch_count);
  if (!choices) {
    h3d_reyes_plan_free(plan);
    return NULL;
  }

  long total_vertices = 0;
  long total_edges = 0;
  int failed = 0;
  for (int b = 0; b < patch_count; b++) {
    int nu = 0, nv = 0;
    if (!choose_grid(&plan->patches[b], &plan->camera, &plan->limits, &nu,
                     &nv)) {
      failed = 1;
      break;
    }
    choices[b].nu = nu;
    choices[b].nv = nv;
    total_vertices += (long)(nu + 1) * (long)(nv + 1);
    total_edges += grid_edge_count(nu, nv);
    if (total_vertices > plan->limits.max_vertices ||
        total_vertices > INT_MAX || total_edges > INT_MAX) {
      failed = 1;
      break;
    }
  }
  if (failed) {
    free(choices);
    h3d_reyes_plan_free(plan);
    return NULL;
  }
  for (int b = 0; b < patch_count; b++) {
    plan->blocks[b].nu = choices[b].nu;
    plan->blocks[b].nv = choices[b].nv;
  }
  free(choices);

  plan->num_vertices = (int)total_vertices;
  plan->num_edges = (int)total_edges;
  plan->vertices =
      malloc(sizeof(h3d_reyes_vertex) * (size_t)plan->num_vertices);
  plan->edges = malloc(sizeof(h3d_reyes_edge) * (size_t)plan->num_edges);
  plan->vertex_open =
      malloc(sizeof(double) * 3 * (size_t)plan->num_vertices);
  plan->vertex_close =
      malloc(sizeof(double) * 3 * (size_t)plan->num_vertices);
  if (!plan->vertices || !plan->edges || !plan->vertex_open ||
      !plan->vertex_close) {
    h3d_reyes_plan_free(plan);
    return NULL;
  }

  // Fill the geometry and the per-edge bounds.
  const double limit = (double)plan->limits.max_edge_pixels * (1.0 + 1e-6);
  int vbase = 0;
  int ebase = 0;
  double max_bound = 0.0;

  for (int b = 0; b < plan->num_blocks; b++) {
    h3d_reyes_block *blk = &plan->blocks[b];
    const h3d_reyes_patch *patch = &plan->patches[b];
    const int nu = blk->nu;
    const int nv = blk->nv;
    const int stride = nu + 1;
    blk->vbase = vbase;

    double *vopen = plan->vertex_open + 3 * (size_t)vbase;
    double *vclose = plan->vertex_close + 3 * (size_t)vbase;
    eval_grid(patch, nu, nv, vopen, vclose);

    for (int iv = 0; iv <= nv; iv++) {
      for (int iu = 0; iu <= nu; iu++) {
        h3d_reyes_vertex *vert = &plan->vertices[vbase + iv * stride + iu];
        vert->block = b;
        vert->u = (double)iu / (double)nu;
        vert->v = (double)iv / (double)nv;
      }
    }

#define STORE_EDGE(ia, ib)                                                     \
  do {                                                                         \
    const int _ia = (ia) + vbase;                                              \
    const int _ib = (ib) + vbase;                                              \
    const double *_a = plan->vertex_open + 3 * (size_t)_ia;                    \
    const double *_b = plan->vertex_open + 3 * (size_t)_ib;                    \
    const double *_am = plan->vertex_close + 3 * (size_t)_ia;                  \
    const double *_bm = plan->vertex_close + 3 * (size_t)_ib;                  \
    double _qa[3], _qb[3];                                                     \
    for (int _c = 0; _c < 3; _c++) {                                           \
      _qa[_c] = _am[_c] - _a[_c];                                              \
      _qb[_c] = _bm[_c] - _b[_c];                                              \
    }                                                                          \
    double _bound = edge_bound(_a, _qa, _b, _qb, &plan->camera);               \
    if (!(_bound <= limit)) {                                                  \
      h3d_reyes_plan_free(plan);                                               \
      return NULL;                                                             \
    }                                                                          \
    plan->edges[ebase].block = b;                                              \
    plan->edges[ebase].a = _ia;                                                \
    plan->edges[ebase].b = _ib;                                                \
    plan->edges[ebase].upper_bound = _bound;                                   \
    if (_bound > max_bound) {                                                  \
      max_bound = _bound;                                                      \
    }                                                                          \
    ebase++;                                                                   \
  } while (0)

    for (int iv = 0; iv <= nv; iv++) {
      for (int iu = 0; iu < nu; iu++) {
        STORE_EDGE(iv * stride + iu, iv * stride + iu + 1);
      }
    }
    for (int iv = 0; iv < nv; iv++) {
      for (int iu = 0; iu <= nu; iu++) {
        STORE_EDGE(iv * stride + iu, (iv + 1) * stride + iu);
      }
    }
    for (int iv = 0; iv < nv; iv++) {
      for (int iu = 0; iu < nu; iu++) {
        STORE_EDGE(iv * stride + iu, (iv + 1) * stride + iu + 1);
      }
    }
#undef STORE_EDGE

    vbase += (nu + 1) * (nv + 1);
  }

  plan->max_upper_bound = max_bound;
  return plan;
}

// ---------------------------------------------------------------------------
// Rendering
// ---------------------------------------------------------------------------

static int sample_valid(const h3d_reyes_plan *plan,
                        const h3d_reyes_sample *s) {
  if (!finite(s->time) || !finite(s->lens_x) || !finite(s->lens_y)) {
    return 0;
  }
  if (s->time < 0.0 || s->time > 1.0) {
    return 0;
  }
  const double r2 = plan->camera.lens_radius * plan->camera.lens_radius;
  const double l2 = s->lens_x * s->lens_x + s->lens_y * s->lens_y;
  // Allow a negligible tolerance for a sample exactly on the disk boundary.
  return l2 <= r2 * (1.0 + 1e-12) + 1e-15;
}

// Project a camera-space point for one exposure sample into homogeneous clip
// space.  w = d keeps 1/w as a continuous, strictly decreasing depth value;
// the x/y clip coordinates are d times the normalized device coordinates so
// the library's w +/- x, w +/- y clip planes and h3d_viewport reproduce the
// thin-lens projection exactly.
static void project_point(const h3d_reyes_camera *cam,
                          const h3d_reyes_sample *s, const double p[3],
                          vec4 out) {
  const double d = -p[2];
  const double lx = s->lens_x;
  const double ly = s->lens_y;
  const double invd = 1.0 / d;
  const double sx = cam->width * 0.5 +
                    cam->focal_pixels * ((p[0] - lx) * invd +
                                         lx / cam->focus_distance);
  const double sy = cam->height * 0.5 -
                    cam->focal_pixels * ((p[1] - ly) * invd +
                                         ly / cam->focus_distance);
  const double ndc_x = 2.0 * sx / (double)cam->width - 1.0;
  const double ndc_y = 1.0 - 2.0 * sy / (double)cam->height;
  out[H3DX] = (hfloat_t)(ndc_x * d);
  out[H3DY] = (hfloat_t)(ndc_y * d);
  out[H3DZ] = 0.0;
  out[H3DW] = (hfloat_t)d;
}

static void fill_face_vertex(const h3d_reyes_plan *plan,
                             const h3d_reyes_sample *s, int block, int idx,
                             double u, double v, h3d_3dvert *vert,
                             double outuv[2]) {
  const double *po = plan->vertex_open + 3 * (size_t)idx;
  const double *pc = plan->vertex_close + 3 * (size_t)idx;
  const double t = s->time;
  double p[3];
  for (int c = 0; c < 3; c++) {
    p[c] = po[c] + t * (pc[c] - po[c]);
  }
  project_point(&plan->camera, s, p, vert->pos);
  patch_uv(&plan->patches[block], u, v, outuv);
}

static void uv_float(const double in[3][2], vec2 out[3]) {
  for (int v = 0; v < 3; v++) {
    out[v][0] = (hfloat_t)in[v][0];
    out[v][1] = (hfloat_t)in[v][1];
  }
}

int h3d_reyes_render(const h3d_reyes_plan *plan,
                     const h3d_reyes_sample *samples, int sample_count,
                     const double background[3], h3d_fb *framebuffer,
                     double *out_rgb) {
  if (!plan || !samples || sample_count <= 0 || !background ||
      !framebuffer || !framebuffer->buffer || !out_rgb) {
    return 0;
  }
  const int w = plan->camera.width;
  const int h = plan->camera.height;
  if (framebuffer->width != w || framebuffer->height != h) {
    return 0;
  }
  for (int c = 0; c < 3; c++) {
    if (!finite(background[c]) || background[c] < 0.0 || background[c] > 1.0) {
      return 0;
    }
  }
  // Validate every sample before touching any output: a bad sample must not
  // leave a half-rendered image behind.
  for (int i = 0; i < sample_count; i++) {
    if (!sample_valid(plan, &samples[i])) {
      return 0;
    }
  }

  const size_t npix = (size_t)w * (size_t)h;
  uint16_t *scratch = malloc(sizeof(uint16_t) * npix);
  hfloat_t *depth = malloc(sizeof(hfloat_t) * npix);
  if (!scratch || !depth) {
    free(scratch);
    free(depth);
    return 0;
  }
  memset(out_rgb, 0, sizeof(double) * 3 * npix);

  for (int si = 0; si < sample_count; si++) {
    const h3d_reyes_sample *s = &samples[si];
    // Each exposure sample has its own depth and colour buffer.
    for (size_t i = 0; i < npix; i++) {
      depth[i] = H3DVF(0.0);
    }
    h3d_fb fb;
    fb.buffer = scratch;
    fb.dbuffer = depth;
    fb.width = (uint16_t)w;
    fb.height = (uint16_t)h;

    // Submission order is block order, then cell order, then the two
    // triangles of the cell.  Equal depths resolve to the first submission.
    for (int b = 0; b < plan->num_blocks; b++) {
      const h3d_reyes_block *blk = &plan->blocks[b];
      const h3d_reyes_patch *patch = &plan->patches[b];
      const int stride = blk->nu + 1;
      for (int iv = 0; iv < blk->nv; iv++) {
        for (int iu = 0; iu < blk->nu; iu++) {
          const int i00 = blk->vbase + iv * stride + iu;
          const int i10 = i00 + 1;
          const int i01 = i00 + stride;
          const int i11 = i01 + 1;
          const double u0 = (double)iu / (double)blk->nu;
          const double u1 = (double)(iu + 1) / (double)blk->nu;
          const double v0 = (double)iv / (double)blk->nv;
          const double v1 = (double)(iv + 1) / (double)blk->nv;

          // The cell is split along the (0,0)-(1,1) diagonal.  The
          // library treats counter-clockwise in its NDC (y down on screen)
          // as front-facing, so the submission order below is reversed from
          // the parameter-space listing.
          // Triangle 0: (0,0) -> (1,0) -> (1,1)
          {
            h3d_3dface face;
            double duv[3][2];
            vec2 uv[3];
            fill_face_vertex(plan, s, b, i00, u0, v0, &face[0], duv[0]);
            fill_face_vertex(plan, s, b, i10, u1, v0, &face[1], duv[1]);
            fill_face_vertex(plan, s, b, i11, u1, v1, &face[2], duv[2]);
            uv_float(duv, uv);
            h3d_3dface_submit_textured(face, uv, &fb, patch->texture);
          }
          // Triangle 1: (0,0) -> (1,1) -> (0,1)
          {
            h3d_3dface face;
            double duv[3][2];
            vec2 uv[3];
            fill_face_vertex(plan, s, b, i00, u0, v0, &face[0], duv[0]);
            fill_face_vertex(plan, s, b, i11, u1, v1, &face[1], duv[1]);
            fill_face_vertex(plan, s, b, i01, u0, v1, &face[2], duv[2]);
            uv_float(duv, uv);
            h3d_3dface_submit_textured(face, uv, &fb, patch->texture);
          }
        }
      }
    }

    // Accumulate the 5-bit colour of the sample's visible surface, or the
    // caller-provided background where nothing was covered.
    for (size_t i = 0; i < npix; i++) {
      double r, g, b;
      if (depth[i] > H3DVF(0.0)) {
        const uint16_t col = scratch[i];
        r = H3DC_R5(col) / 31.0;
        g = H3DC_G5(col) / 31.0;
        b = H3DC_B5(col) / 31.0;
      } else {
        r = background[0];
        g = background[1];
        b = background[2];
      }
      out_rgb[3 * i + 0] += r;
      out_rgb[3 * i + 1] += g;
      out_rgb[3 * i + 2] += b;
    }
  }

  const double inv = 1.0 / (double)sample_count;
  for (size_t i = 0; i < 3 * npix; i++) {
    out_rgb[i] *= inv;
  }

  // Only now, after all averaging, quantise to the 5-bit framebuffer.
  for (size_t i = 0; i < npix; i++) {
    const double r = out_rgb[3 * i + 0];
    const double g = out_rgb[3 * i + 1];
    const double b = out_rgb[3 * i + 2];
    framebuffer->buffer[i] = H3DC_A1R5G5B5(1,
                                           (uint16_t)(r * 31.0 + 0.5),
                                           (uint16_t)(g * 31.0 + 0.5),
                                           (uint16_t)(b * 31.0 + 0.5));
  }

  free(scratch);
  free(depth);
  return 1;
}
