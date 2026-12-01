#include "../h3d_reyes.h"
#include "../task_support/check.h"
#include "../haloo3d_3d.h"
#include "../haloo3d_ex.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// Independent reference implementation for the planning side.  This does not
// reuse any function from h3d_reyes.c: it evaluates the tensor-product
// cubic Bezier net with its own Bernoulli basis, projects with its own
// thin-lens formula, and measures the true maximum projected length of a
// moving edge by dense sampling over time and the lens disk.

#if defined(__GNUC__) || defined(__clang__)
#define TEST_UNUSED __attribute__((unused))
#else
#define TEST_UNUSED
#endif

static void ref_basis(double t, double b[4]) {
  double mt = 1 - t;
  b[0] = mt * mt * mt;
  b[1] = 3 * mt * mt * t;
  b[2] = 3 * mt * t * t;
  b[3] = t * t * t;
}

static TEST_UNUSED void ref_eval(const double net[H3D_REYES_CTRL][3], double u, double v,
                     double out[3]) {
  double bu[4], bv[4];
  ref_basis(u, bu);
  ref_basis(v, bv);
  for (int c = 0; c < 3; c++) {
    double s = 0;
    for (int j = 0; j < 4; j++) {
      for (int i = 0; i < 4; i++) {
        s += bu[i] * bv[j] * net[j * 4 + i][c];
      }
    }
    out[c] = s;
  }
}

static void ref_project(const h3d_reyes_camera *cam, const double p[3],
                        double lx, double ly, double out[2]) {
  double d = -p[2];
  out[0] = cam->width / 2.0 +
           cam->focal_pixels * ((p[0] - lx) / d + lx / cam->focus_distance);
  out[1] = cam->height / 2.0 -
           cam->focal_pixels * ((p[1] - ly) / d + ly / cam->focus_distance);
}

// Dense, independent true-maximum projected edge length for numerical
// comparison in tests (not used to derive any bound).
static double ref_edge_scan(const h3d_reyes_camera *cam,
                            const double aopen[3], const double aclose[3],
                            const double bopen[3], const double bclose[3],
                            int nt, int nl) {
  double best = 0;
  for (int it = 0; it <= nt; it++) {
    double t = (double)it / nt;
    double a[3], b[3];
    for (int c = 0; c < 3; c++) {
      a[c] = aopen[c] + t * (aclose[c] - aopen[c]);
      b[c] = bopen[c] + t * (bclose[c] - bopen[c]);
    }
    for (int il = 0; il <= nl; il++) {
      for (int ia = 0; ia <= nl; ia++) {
        double lx = cam->lens_radius * (2.0 * il / nl - 1.0);
        double ly = cam->lens_radius * (2.0 * ia / nl - 1.0);
        if (lx * lx + ly * ly > cam->lens_radius * cam->lens_radius) {
          continue;
        }
        double pa[2], pb[2];
        ref_project(cam, a, lx, ly, pa);
        ref_project(cam, b, lx, ly, pb);
        double dx = pa[0] - pb[0], dy = pa[1] - pb[1];
        double len = sqrt(dx * dx + dy * dy);
        if (len > best) {
          best = len;
        }
      }
    }
  }
  return best;
}

static void make_tex(h3d_fb *tex, int w, int h, uint16_t color) {
  memset(tex, 0, sizeof(*tex));
  tex->width = (uint16_t)w;
  tex->height = (uint16_t)h;
  tex->dbuffer = NULL;
  tex->buffer = malloc(sizeof(uint16_t) * (size_t)w * h);
  for (int i = 0; i < w * h; i++) {
    tex->buffer[i] = color;
  }
}

static void free_tex(h3d_fb *tex) { free(tex->buffer); }

static void default_corners(h3d_reyes_patch *p) {
  p->corners[0][0] = 0;
  p->corners[0][1] = 0;
  p->corners[1][0] = 1;
  p->corners[1][1] = 0;
  p->corners[2][0] = 1;
  p->corners[2][1] = 1;
  p->corners[3][0] = 0;
  p->corners[3][1] = 1;
}

// A flat control net: x/y evenly spaced over [-1,1], depth z0; the close end
// shifted by (dx, dy, 0).  The open and close nets share the same z.
static void plane_patch(h3d_reyes_patch *p, h3d_fb *tex, double dx, double dy,
                        double z0) {
  memset(p, 0, sizeof(*p));
  for (int j = 0; j < 4; j++) {
    for (int i = 0; i < 4; i++) {
      double u = i / 3.0, v = j / 3.0;
      int k = j * 4 + i;
      p->open[k][0] = -1.0 + 2.0 * u;
      p->open[k][1] = -1.0 + 2.0 * v;
      p->open[k][2] = z0;
      p->close[k][0] = p->open[k][0] + dx;
      p->close[k][1] = p->open[k][1] + dy;
      p->close[k][2] = z0;
    }
  }
  default_corners(p);
  p->texture = tex;
}

static void plane_patch_at(h3d_reyes_patch *p, h3d_fb *tex, double ox,
                           double oy, double dx, double dy, double z0) {
  memset(p, 0, sizeof(*p));
  for (int j = 0; j < 4; j++) {
    for (int i = 0; i < 4; i++) {
      double u = i / 3.0, v = j / 3.0;
      int k = j * 4 + i;
      p->open[k][0] = ox - 1.0 + 2.0 * u;
      p->open[k][1] = oy - 1.0 + 2.0 * v;
      p->open[k][2] = z0;
      p->close[k][0] = p->open[k][0] + dx;
      p->close[k][1] = p->open[k][1] + dy;
      p->close[k][2] = z0;
    }
  }
  default_corners(p);
  p->texture = tex;
}

static h3d_reyes_camera base_camera(void) {
  h3d_reyes_camera c;
  c.width = 128;
  c.height = 128;
  c.focal_pixels = 64;
  c.focus_distance = 4;
  c.lens_radius = 0.4;
  c.near_distance = 0.1;
  c.far_distance = 100;
  return c;
}

// ===========================================================================
// bounds group
// ===========================================================================

static int case_plane_bounds(void) {
  h3d_fb tex;
  make_tex(&tex, 2, 2, 0xFFFF);
  h3d_reyes_camera cam = base_camera();
  h3d_reyes_limits lim = {8, 100000, 12};

  h3d_reyes_patch still, moving;
  plane_patch(&still, &tex, 0, 0, -4);
  plane_patch(&moving, &tex, 8, -3, -4);

  h3d_reyes_plan *ps = h3d_reyes_plan_create(&still, 1, &cam, &lim);
  h3d_reyes_plan *pm = h3d_reyes_plan_create(&moving, 1, &cam, &lim);
  TASK_CHECK(ps != NULL);
  TASK_CHECK(pm != NULL);

  // Both stay within the 81-vertex budget, and the moving patch is not
  // coarser just because it travels far within the shutter.
  TASK_CHECK(h3d_reyes_plan_num_vertices(ps) <= 81);
  TASK_CHECK(h3d_reyes_plan_num_vertices(pm) <= 81);
  TASK_CHECK(h3d_reyes_plan_num_vertices(ps) ==
             h3d_reyes_plan_num_vertices(pm));
  // The specific acceptance criterion: 81 vertices at most for both ends.
  TASK_CHECK(h3d_reyes_plan_num_vertices(ps) == 81);
  TASK_CHECK(h3d_reyes_plan_num_vertices(pm) == 81);
  TASK_CHECK(H3D_IS2POW((unsigned)ps->blocks[0].nu));
  TASK_CHECK(H3D_IS2POW((unsigned)ps->blocks[0].nv));
  TASK_CHECK(H3D_IS2POW((unsigned)pm->blocks[0].nu));
  TASK_CHECK(H3D_IS2POW((unsigned)pm->blocks[0].nv));
  // Vertices keep their u/v and block index.
  int vi;
  for (vi = 0; vi < h3d_reyes_plan_num_vertices(pm); vi++) {
    TASK_CHECK(pm->vertices[vi].block == 0);
    TASK_CHECK(pm->vertices[vi].u >= 0.0 && pm->vertices[vi].u <= 1.0);
    TASK_CHECK(pm->vertices[vi].v >= 0.0 && pm->vertices[vi].v <= 1.0);
  }
  // Every cell has exactly one (0,0)-(1,1) diagonal edge in the edge list.
  {
    const h3d_reyes_block *blk = &pm->blocks[0];
    int stride = blk->nu + 1;
    int diagonals = 0;
    for (int iv = 0; iv < blk->nv; iv++) {
      for (int iu = 0; iu < blk->nu; iu++) {
        int a = blk->vbase + iv * stride + iu;
        int b = a + stride + 1;
        for (int e = 0; e < pm->num_edges; e++) {
          if (pm->edges[e].a == a && pm->edges[e].b == b) {
            diagonals++;
            break;
          }
        }
      }
    }
    TASK_CHECK(diagonals == blk->nu * blk->nv);
  }

  // Every edge is a valid upper bound for every t and lens point, and meets
  // the requested limit.  The moving plane is rigid and its depth is
  // constant, so the only motion is the lateral translation in the image.
  int i;
  for (i = 0; i < h3d_reyes_plan_num_edges(pm); i++) {
    const h3d_reyes_edge *e = &pm->edges[i];
    TASK_CHECK(e->upper_bound >= 0);
    TASK_CHECK(e->upper_bound <= lim.max_edge_pixels * (1.0 + 1e-6));
    double aopen[3], aclose[3], bopen[3], bclose[3];
    memcpy(aopen, pm->vertex_open + 3 * e->a, sizeof(aopen));
    memcpy(aclose, pm->vertex_close + 3 * e->a, sizeof(aclose));
    memcpy(bopen, pm->vertex_open + 3 * e->b, sizeof(bopen));
    memcpy(bclose, pm->vertex_close + 3 * e->b, sizeof(bclose));
    double truth = ref_edge_scan(&cam, aopen, aclose, bopen, bclose, 64, 16);
    TASK_CHECK(e->upper_bound + 1e-9 >= truth);
  }
  for (i = 0; i < h3d_reyes_plan_num_edges(ps); i++) {
    double truth;
    const h3d_reyes_edge *e = &ps->edges[i];
    double aopen[3], aclose[3], bopen[3], bclose[3];
    memcpy(aopen, ps->vertex_open + 3 * e->a, sizeof(aopen));
    memcpy(aclose, ps->vertex_close + 3 * e->a, sizeof(aclose));
    memcpy(bopen, ps->vertex_open + 3 * e->b, sizeof(bopen));
    memcpy(bclose, ps->vertex_close + 3 * e->b, sizeof(bclose));
    truth = ref_edge_scan(&cam, aopen, aclose, bopen, bclose, 16, 8);
    TASK_CHECK(e->upper_bound + 1e-9 >= truth);
  }

  // The static and moving plans should use the same micro-edge lengths: a
  // lateral translation within a constant-depth plane leaves the edge
  // length unchanged, so the static bound and moving bound agree.
  TASK_CHECK(h3d_reyes_plan_num_edges(ps) == h3d_reyes_plan_num_edges(pm));
  TASK_CHECK(fabs(h3d_reyes_plan_max_upper_bound(ps) -
                  h3d_reyes_plan_max_upper_bound(pm)) < 1e-9);

  h3d_reyes_plan_free(ps);
  h3d_reyes_plan_free(pm);
  free_tex(&tex);
  return 0;
}

// A non-rigid patch with unequal depths and in-shutter peak edge length.
// Found by an independent randomized search for a patch whose worst
// projected edge length occurs strictly inside the shutter.  At a few edges
// the true interior maximum is a few percent above both endpoint lengths, so
// a bound that only looks at endpoints fails.
static const double net_open[16][3] = {
    {-2.04948464, -1.75781119, -4.51091743},
    {-0.585104058, -1.83632278, -4.2839489},
    {0.580685238, -2.09677324, -6.93482399},
    {2.04883704, -1.91111216, -7.00907183},
    {-2.16233477, -0.819011937, -6.69142997},
    {-0.518229286, -0.792762468, -5.53498733},
    {0.590184013, -0.822725187, -2.88622332},
    {2.00396216, -0.427329848, -2.15950096},
    {-2.07556465, 0.560843984, -6.49544275},
    {-0.806317071, 0.699684898, -2.79659247},
    {0.579879294, 0.540114621, -6.04588699},
    {1.98313922, 0.602693895, -3.55368388},
    {-2.11967677, 2.19118091, -5.72245908},
    {-0.565476338, 1.98365444, -5.4397707},
    {0.787887315, 1.96665215, -2.68469357},
    {2.16629508, 1.95599669, -5.73566127},
};
static const double net_close[16][3] = {
    {-3.09980369, -1.63947549, -3.67663097},
    {-1.11948392, -2.17975321, -5.16995299},
    {0.0971678893, -1.58401098, -6.99610031},
    {1.25544825, -2.21108899, -5.73321223},
    {-1.6182344, -1.53134963, -2.41592586},
    {-0.977254454, -1.84011866, -6.03931487},
    {-0.414105209, -1.33296959, -2.23516321},
    {1.23702254, -1.32856375, -6.12667656},
    {-1.44990826, -0.278661235, -6.1157757},
    {-0.374778239, 0.889093892, -5.74580395},
    {1.00020086, -0.258067735, -3.68675935},
    {2.13008628, 0.512430636, -2.18509781},
    {-0.885064077, 2.92595234, -7.88069177},
    {-0.999230544, 1.86132836, -6.59470701},
    {0.71349446, 1.43797364, -3.40895152},
    {2.05974474, 2.9874815, -5.96467793},
};

static void nonrigid_patch(h3d_reyes_patch *p, h3d_fb *tex) {
  memset(p, 0, sizeof(*p));
  memcpy(p->open, net_open, sizeof(net_open));
  memcpy(p->close, net_close, sizeof(net_close));
  default_corners(p);
  p->texture = tex;
}

static int case_nonrigid_interior_peak(void) {
  h3d_fb tex;
  make_tex(&tex, 2, 2, 0xFFFF);
  h3d_reyes_camera cam = base_camera();
  cam.width = 64;
  cam.height = 64;
  cam.focal_pixels = 32;
  cam.near_distance = 0.5;
  cam.far_distance = 40;
  h3d_reyes_limits lim = {16, 100000, 12};

  h3d_reyes_patch p;
  nonrigid_patch(&p, &tex);
  h3d_reyes_plan *plan = h3d_reyes_plan_create(&p, 1, &cam, &lim);
  TASK_CHECK(plan != NULL);
  TASK_CHECK(h3d_reyes_plan_num_edges(plan) > 0);

  // Verify every stored bound against an independent, dense reference.  The
  // reference includes the interior of the shutter and the lens disk, so a
  // bound derived from endpoints only would fail here.
  int i;
  int checked = 0;
  for (i = 0; i < h3d_reyes_plan_num_edges(plan); i++) {
    const h3d_reyes_edge *e = &plan->edges[i];
    double aopen[3], aclose[3], bopen[3], bclose[3];
    memcpy(aopen, plan->vertex_open + 3 * e->a, sizeof(aopen));
    memcpy(aclose, plan->vertex_close + 3 * e->a, sizeof(aclose));
    memcpy(bopen, plan->vertex_open + 3 * e->b, sizeof(bopen));
    memcpy(bclose, plan->vertex_close + 3 * e->b, sizeof(bclose));
    double truth = ref_edge_scan(&cam, aopen, aclose, bopen, bclose, 48, 12);
    TASK_CHECK(e->upper_bound + 1e-7 >= truth);
    TASK_CHECK(e->upper_bound <= lim.max_edge_pixels * (1.0 + 1e-6));
    checked++;
  }
  TASK_CHECK(checked > 0);

  // Directly sample a handful of grid edges and make sure at least one has
  // its true maximum strictly inside the shutter (t in (0,1)) rather than at
  // an endpoint or the midpoint.
  int found_interior = 0;
  const h3d_reyes_block *blk = &plan->blocks[0];
  int stride = blk->nu + 1;
  for (int iv = 0; iv < blk->nv && !found_interior; iv++) {
    for (int iu = 0; iu < blk->nu && !found_interior; iu++) {
      int ia = blk->vbase + iv * stride + iu;
      int ib = ia + 1;
      double aopen[3], aclose[3], bopen[3], bclose[3];
      memcpy(aopen, plan->vertex_open + 3 * ia, sizeof(aopen));
      memcpy(aclose, plan->vertex_close + 3 * ia, sizeof(aclose));
      memcpy(bopen, plan->vertex_open + 3 * ib, sizeof(bopen));
      memcpy(bclose, plan->vertex_close + 3 * ib, sizeof(bclose));
      double best = -1, at = 0;
      for (int it = 0; it <= 200; it++) {
        double t = (double)it / 200.0;
        double a[3], b[3];
        for (int c = 0; c < 3; c++) {
          a[c] = aopen[c] + t * (aclose[c] - aopen[c]);
          b[c] = bopen[c] + t * (bclose[c] - bopen[c]);
        }
        double lx = 0, ly = 0; // worst lens point is usually off-axis, but
        double pa[2], pb[2];   // check the whole disk separately
        ref_project(&cam, a, lx, ly, pa);
        ref_project(&cam, b, lx, ly, pb);
        double dx = pa[0] - pb[0], dy = pa[1] - pb[1];
        double len = dx * dx + dy * dy;
        if (len > best) {
          best = len;
          at = t;
        }
      }
      if (at > 0.02 && at < 0.98) {
        found_interior = 1;
      }
    }
  }
  TASK_CHECK(found_interior);

  h3d_reyes_plan_free(plan);
  free_tex(&tex);
  return 0;
}

static int case_lens_disk(void) {
  h3d_fb tex;
  make_tex(&tex, 2, 2, 0xFFFF);
  h3d_reyes_camera cam = base_camera();
  cam.lens_radius = 0.6;
  cam.focus_distance = 3.0;
  h3d_reyes_limits lim = {16, 100000, 12};

  h3d_reyes_patch p;
  nonrigid_patch(&p, &tex);
  h3d_reyes_plan *plan = h3d_reyes_plan_create(&p, 1, &cam, &lim);
  TASK_CHECK(plan != NULL);

  // A bound that ignored the lens disk (only checked lx = ly = 0) would be
  // too small for at least one edge.  Compare against an independent scan.
  int violations = 0;
  for (int i = 0; i < h3d_reyes_plan_num_edges(plan); i++) {
    const h3d_reyes_edge *e = &plan->edges[i];
    double aopen[3], aclose[3], bopen[3], bclose[3];
    memcpy(aopen, plan->vertex_open + 3 * e->a, sizeof(aopen));
    memcpy(aclose, plan->vertex_close + 3 * e->a, sizeof(aclose));
    memcpy(bopen, plan->vertex_open + 3 * e->b, sizeof(bopen));
    memcpy(bclose, plan->vertex_close + 3 * e->b, sizeof(bclose));
    double truth = ref_edge_scan(&cam, aopen, aclose, bopen, bclose, 24, 20);
    if (!(e->upper_bound + 1e-7 >= truth)) {
      violations++;
    }
  }
  TASK_CHECK(violations == 0);

  h3d_reyes_plan_free(plan);
  free_tex(&tex);
  return 0;
}

static int case_grid_metadata(void) {
  h3d_fb tex;
  make_tex(&tex, 4, 4, 0xFFFF);
  h3d_reyes_camera cam = base_camera();
  cam.width = 64;
  cam.height = 64;
  cam.focal_pixels = 32;
  cam.near_distance = 0.5;
  cam.far_distance = 40;
  h3d_reyes_limits lim = {16, 5000, 5};
  h3d_reyes_patch p;
  nonrigid_patch(&p, &tex);
  h3d_reyes_plan *plan = h3d_reyes_plan_create(&p, 1, &cam, &lim);
  TASK_CHECK(plan != NULL);
  if (!plan) {
    free_tex(&tex);
    return 1;
  }
  const h3d_reyes_block *blk = &plan->blocks[0];
  TASK_CHECK(blk->nu >= 1 && blk->nu <= 16);
  TASK_CHECK(blk->nv >= 1 && blk->nv <= 16);
  TASK_CHECK(H3D_IS2POW((unsigned)blk->nu));
  TASK_CHECK(H3D_IS2POW((unsigned)blk->nv));
  int count = (blk->nu + 1) * (blk->nv + 1);
  TASK_CHECK(h3d_reyes_plan_num_vertices(plan) == count);
  TASK_CHECK(h3d_reyes_plan_num_edges(plan) == 3 * blk->nu * blk->nv +
                                                  blk->nu + blk->nv);

  // Vertices: block index, parameter values, and a one-to-one mapping of the
  // uniform grid.
  int stride = blk->nu + 1;
  for (int iv = 0; iv <= blk->nv; iv++) {
    for (int iu = 0; iu <= blk->nu; iu++) {
      const h3d_reyes_vertex *v =
          &plan->vertices[blk->vbase + iv * stride + iu];
      TASK_CHECK(v->block == 0);
      TASK_CHECK(fabs(v->u - (double)iu / blk->nu) < 1e-12);
      TASK_CHECK(fabs(v->v - (double)iv / blk->nv) < 1e-12);
    }
  }

  // Edges: horizontals, verticals, and exactly one diagonal per cell, with
  // no duplicate diagonal.
  int h = 0, vert = 0, diag = 0;
  for (int e = 0; e < plan->num_edges; e++) {
    int a = plan->edges[e].a - blk->vbase;
    int b = plan->edges[e].b - blk->vbase;
    int ua = a % stride, va = a / stride;
    int ub = b % stride, vb = b / stride;
    int du = ub - ua, dv = vb - va;
    if (du == 1 && dv == 0) {
      h++;
    } else if (du == 0 && dv == 1) {
      vert++;
    } else if (du == 1 && dv == 1) {
      diag++;
    } else {
      TASK_CHECK(0);
    }
  }
  TASK_CHECK(h == (blk->nu + 1) * blk->nv);
  TASK_CHECK(diag == blk->nu * blk->nv);
  TASK_CHECK(vert == (blk->nv + 1) * blk->nu);

  // Every edge bound is between 0 and the requested limit, and the store
  // matches the reported maximum.
  double mx = 0;
  for (int e = 0; e < plan->num_edges; e++) {
    TASK_CHECK(plan->edges[e].upper_bound >= 0);
    TASK_CHECK(plan->edges[e].upper_bound <= lim.max_edge_pixels * (1 + 1e-6));
    if (plan->edges[e].upper_bound > mx) {
      mx = plan->edges[e].upper_bound;
    }
  }
  TASK_CHECK(fabs(mx - h3d_reyes_plan_max_upper_bound(plan)) < 1e-12);

  // Two blocks: the second block's vbase is after the first, and its
  // vertices are tagged with the right block index.
  h3d_reyes_patch two[2] = {p, p};
  h3d_reyes_limits lim2 = {16, 5000, 5};
  h3d_reyes_plan_free(plan);
  plan = h3d_reyes_plan_create(two, 2, &cam, &lim2);
  TASK_CHECK(plan != NULL);
  if (plan) {
    TASK_CHECK(plan->blocks[1].vbase ==
               plan->blocks[0].vbase +
                   (plan->blocks[0].nu + 1) * (plan->blocks[0].nv + 1));
    TASK_CHECK(h3d_reyes_plan_num_vertices(plan) ==
               (plan->blocks[0].nu + 1) * (plan->blocks[0].nv + 1) +
                   (plan->blocks[1].nu + 1) * (plan->blocks[1].nv + 1));
    for (int i = 0; i < plan->num_vertices; i++) {
      if (i < plan->blocks[1].vbase) {
        TASK_CHECK(plan->vertices[i].block == 0);
      } else {
        TASK_CHECK(plan->vertices[i].block == 1);
      }
    }
    h3d_reyes_plan_free(plan);
  }

  free_tex(&tex);
  return 0;
}

// ===========================================================================
// planning group
// ===========================================================================

static int case_invalid_inputs(void) {
  h3d_fb tex;
  make_tex(&tex, 2, 2, 0xFFFF);
  h3d_reyes_camera cam = base_camera();
  h3d_reyes_limits lim = {8, 100000, 12};
  h3d_reyes_patch p;
  plane_patch(&p, &tex, 0, 0, -4);

  // Bad camera dimensions and parameters.
  h3d_reyes_camera bad = cam;
  bad.width = 0;
  TASK_CHECK(h3d_reyes_plan_create(&p, 1, &bad, &lim) == NULL);
  bad = cam;
  bad.width = 2049;
  TASK_CHECK(h3d_reyes_plan_create(&p, 1, &bad, &lim) == NULL);
  bad = cam;
  bad.height = 0;
  TASK_CHECK(h3d_reyes_plan_create(&p, 1, &bad, &lim) == NULL);
  bad = cam;
  bad.focal_pixels = 0;
  TASK_CHECK(h3d_reyes_plan_create(&p, 1, &bad, &lim) == NULL);
  bad = cam;
  bad.focus_distance = -1;
  TASK_CHECK(h3d_reyes_plan_create(&p, 1, &bad, &lim) == NULL);
  bad = cam;
  bad.lens_radius = -1;
  TASK_CHECK(h3d_reyes_plan_create(&p, 1, &bad, &lim) == NULL);
  bad = cam;
  bad.near_distance = 5;
  bad.far_distance = 4;
  TASK_CHECK(h3d_reyes_plan_create(&p, 1, &bad, &lim) == NULL);
  bad = cam;
  bad.focal_pixels = NAN;
  TASK_CHECK(h3d_reyes_plan_create(&p, 1, &bad, &lim) == NULL);

  // Invalid limits.
  h3d_reyes_limits bl = {0, 100, 8};
  TASK_CHECK(h3d_reyes_plan_create(&p, 1, &cam, &bl) == NULL);
  bl.max_edge_pixels = 8;
  bl.max_vertices = 0;
  TASK_CHECK(h3d_reyes_plan_create(&p, 1, &cam, &bl) == NULL);
  bl.max_vertices = 100;
  bl.max_level = 13;
  TASK_CHECK(h3d_reyes_plan_create(&p, 1, &cam, &bl) == NULL);
  bl.max_level = -1;
  TASK_CHECK(h3d_reyes_plan_create(&p, 1, &cam, &bl) == NULL);

  // Non-finite control point.
  h3d_reyes_patch pn = p;
  pn.open[3][1] = NAN;
  TASK_CHECK(h3d_reyes_plan_create(&pn, 1, &cam, &lim) == NULL);
  pn = p;
  pn.close[7][2] = INFINITY;
  TASK_CHECK(h3d_reyes_plan_create(&pn, 1, &cam, &lim) == NULL);

  // Invalid depth hull (outside near/far at one end).
  h3d_reyes_patch pd = p;
  pd.close[5][2] = -200; // d = 200 > far
  TASK_CHECK(h3d_reyes_plan_create(&pd, 1, &cam, &lim) == NULL);
  pd = p;
  pd.open[5][2] = -0.01; // d = 0.01 < near
  TASK_CHECK(h3d_reyes_plan_create(&pd, 1, &cam, &lim) == NULL);

  // Missing / empty texture.
  h3d_reyes_patch pt = p;
  pt.texture = NULL;
  TASK_CHECK(h3d_reyes_plan_create(&pt, 1, &cam, &lim) == NULL);
  h3d_fb empty;
  empty.width = 4;
  empty.height = 4;
  empty.buffer = NULL;
  empty.dbuffer = NULL;
  pt.texture = &empty;
  TASK_CHECK(h3d_reyes_plan_create(&pt, 1, &cam, &lim) == NULL);
  // Non-power-of-two texture.
  h3d_fb odd;
  make_tex(&odd, 3, 4, 0xFFFF);
  pt.texture = &odd;
  TASK_CHECK(h3d_reyes_plan_create(&pt, 1, &cam, &lim) == NULL);
  free_tex(&odd);

  // A bad patch must not disturb a plan created earlier.
  h3d_reyes_plan *good = h3d_reyes_plan_create(&p, 1, &cam, &lim);
  TASK_CHECK(good != NULL);
  int before = h3d_reyes_plan_num_vertices(good);
  TASK_CHECK(h3d_reyes_plan_create(&pn, 1, &cam, &lim) == NULL);
  TASK_CHECK(h3d_reyes_plan_num_vertices(good) == before);
  TASK_CHECK(h3d_reyes_plan_max_upper_bound(good) > 0);

  h3d_reyes_plan_free(good);
  free_tex(&tex);
  return 0;
}

static int case_budget_failure(void) {
  h3d_fb tex;
  make_tex(&tex, 2, 2, 0xFFFF);
  h3d_reyes_camera cam = base_camera();
  h3d_reyes_patch p;
  plane_patch(&p, &tex, 0, 0, -4);

  // Too few vertices to reach the requested edge length.
  h3d_reyes_limits lim = {1, 16, 12};
  TASK_CHECK(h3d_reyes_plan_create(&p, 1, &cam, &lim) == NULL);
  // Too shallow a level cap.
  lim.max_edge_pixels = 1;
  lim.max_vertices = 100000;
  lim.max_level = 0; // one cell only, far too coarse
  TASK_CHECK(h3d_reyes_plan_create(&p, 1, &cam, &lim) == NULL);
  lim.max_level = 3; // 8x8 = 81 vertices, still too coarse for 1px
  TASK_CHECK(h3d_reyes_plan_create(&p, 1, &cam, &lim) == NULL);

  // A feasible but tight budget still succeeds if it is the exact minimum.
  lim.max_edge_pixels = 8;
  lim.max_level = 3;
  lim.max_vertices = 81;
  h3d_reyes_plan *ok = h3d_reyes_plan_create(&p, 1, &cam, &lim);
  {
    // Just below the exact vertex count must fail.
    h3d_reyes_limits tight = lim;
    tight.max_vertices = 80;
    TASK_CHECK(h3d_reyes_plan_create(&p, 1, &cam, &tight) == NULL);
  }
  TASK_CHECK(ok != NULL);
  if (ok) {
    TASK_CHECK(h3d_reyes_plan_num_vertices(ok) <= 81);
    h3d_reyes_plan_free(ok);
  }

  // Total budget across two blocks: each needs 81, so 100 is not enough.
  h3d_reyes_patch two[2] = {p, p};
  lim.max_vertices = 100;
  lim.max_level = 12;
  lim.max_edge_pixels = 8;
  TASK_CHECK(h3d_reyes_plan_create(two, 2, &cam, &lim) == NULL);
  lim.max_vertices = 162;
  h3d_reyes_plan *pair = h3d_reyes_plan_create(two, 2, &cam, &lim);
  TASK_CHECK(pair != NULL);
  if (pair) {
    TASK_CHECK(h3d_reyes_plan_num_vertices(pair) == 162);
    h3d_reyes_plan_free(pair);
  }

  free_tex(&tex);
  return 0;
}

static int case_input_lifetime(void) {
  h3d_fb tex;
  make_tex(&tex, 2, 2, 0xFFFF);
  h3d_reyes_camera cam = base_camera();
  h3d_reyes_limits lim = {8, 100000, 12};

  // Build the plan from heap arrays, free them, and render from the plan.
  h3d_reyes_patch *p = malloc(sizeof(*p));
  plane_patch(p, &tex, 4, -2, -4);
  h3d_reyes_plan *plan = h3d_reyes_plan_create(p, 1, &cam, &lim);
  TASK_CHECK(plan != NULL);
  free(p);
  TASK_CHECK(h3d_reyes_plan_num_vertices(plan) > 0);

  h3d_reyes_sample samples[2] = {{0.0, 0.0, 0.0}, {1.0, 0.2, -0.1}};
  double bg[3] = {0.25, 0.5, 0.75};
  double *rgb = malloc(sizeof(double) * 128 * 128 * 3);
  h3d_fb fb = {0};
  fb.width = 128;
  fb.height = 128;
  fb.buffer = malloc(sizeof(uint16_t) * 128 * 128);
  TASK_CHECK(h3d_reyes_render(plan, samples, 2, bg, &fb, rgb) == 1);
  free(fb.buffer);
  free(rgb);
  h3d_reyes_plan_free(plan);
  free_tex(&tex);
  return 0;
}

static int case_zero_lens_still(void) {
  h3d_fb tex;
  make_tex(&tex, 2, 2, 0xFFFF);
  h3d_reyes_camera cam = base_camera();
  cam.lens_radius = 0;
  h3d_reyes_limits lim = {8, 100000, 12};
  h3d_reyes_patch p;
  plane_patch(&p, &tex, 0, 0, -4);
  h3d_reyes_plan *plan = h3d_reyes_plan_create(&p, 1, &cam, &lim);
  TASK_CHECK(plan != NULL);
  if (plan) {
    // With no lens radius, the bound is the pinhole edge length bound.  The
    // maximum must still be positive and within the limit.
    TASK_CHECK(h3d_reyes_plan_max_upper_bound(plan) > 0);
    TASK_CHECK(h3d_reyes_plan_max_upper_bound(plan) <=
               8 * (1.0 + 1e-6) + 1e-9);
    h3d_reyes_plan_free(plan);
  }
  free_tex(&tex);
  return 0;
}

// ===========================================================================
// exposure group
// ===========================================================================

static int case_render_matches_manual(void) {
  // Two textured patches, one in front of the other at different depths, so
  // the far one is partly hidden at some samples and visible at others.
  h3d_fb a, b;
  make_tex(&a, 4, 4, 0xF801); // red-ish
  make_tex(&b, 4, 4, 0x07E0); // green-ish
  // Give each texture a couple of distinct pixels so nearest sampling is
  // exercised.
  for (int i = 0; i < 16; i++) {
    a.buffer[i] = (i & 1) ? 0xF801 : 0x83E0;
    b.buffer[i] = (i & 1) ? 0x07E0 : 0x801F;
  }

  h3d_reyes_camera cam = base_camera();
  cam.width = 48;
  cam.height = 48;
  cam.focal_pixels = 32;
  cam.focus_distance = 4;
  cam.lens_radius = 0.2;
  h3d_reyes_limits lim = {8, 100000, 12};

  h3d_reyes_patch pair[2];
  // Front patch, at z=-3, shifted right so the back patch peeks out on the
  // left; both straddle the focal plane at distance 4.
  plane_patch_at(&pair[0], &a, 0.9, 0, 0.4, 0.2, -3);
  // Back patch, at z=-6, drifting the other way.
  plane_patch_at(&pair[1], &b, 0, 0, -0.5, -0.25, -6);

  h3d_reyes_plan *plan = h3d_reyes_plan_create(pair, 2, &cam, &lim);
  TASK_CHECK(plan != NULL);

  double bg[3] = {0.1, 0.2, 0.3};
  int W = cam.width, H = cam.height;
  h3d_reyes_sample samples[3] = {{0.0, 0.0, 0.0}, {0.5, 0.1, -0.05},
                                 {1.0, -0.1, 0.05}};
  double *rgb = calloc((size_t)W * H * 3, sizeof(double));
  h3d_fb fb = {0};
  fb.width = (uint16_t)W;
  fb.height = (uint16_t)H;
  fb.buffer = malloc(sizeof(uint16_t) * (size_t)W * H);
  fb.dbuffer = malloc(sizeof(hfloat_t) * (size_t)W * H);
  TASK_CHECK(h3d_reyes_render(plan, samples, 3, bg, &fb, rgb) == 1);

  // Manual per-sample render through the original triangle path, using the
  // plan's own micro-vertices but a separately written projection and
  // submission loop.  We then compare the averaged double result.
  double *expected = calloc((size_t)W * H * 3, sizeof(double));
  for (int si = 0; si < 3; si++) {
    h3d_fb sfb = {0};
    sfb.width = (uint16_t)W;
    sfb.height = (uint16_t)H;
    sfb.buffer = calloc((size_t)W * H, sizeof(uint16_t));
    sfb.dbuffer = calloc((size_t)W * H, sizeof(hfloat_t));
    const h3d_reyes_sample *s = &samples[si];
    for (int blk = 0; blk < 2; blk++) {
      const h3d_reyes_block *block = &plan->blocks[blk];
      int stride = block->nu + 1;
      for (int iv = 0; iv < block->nv; iv++) {
        for (int iu = 0; iu < block->nu; iu++) {
          int idx[4];
          idx[0] = block->vbase + iv * stride + iu;
          idx[1] = idx[0] + 1;
          idx[2] = idx[0] + stride;
          idx[3] = idx[2] + 1;
          double us[4], vs[4];
          us[0] = (double)iu / block->nu;
          us[1] = (double)(iu + 1) / block->nu;
          us[2] = us[0];
          us[3] = us[1];
          vs[0] = (double)iv / block->nv;
          vs[1] = vs[0];
          vs[2] = (double)(iv + 1) / block->nv;
          vs[3] = vs[2];
          // Triangle 0: 0,1,3; triangle 1: 0,3,2.
          int tri[2][3] = {{0, 1, 3}, {0, 3, 2}};
          for (int q = 0; q < 2; q++) {
            h3d_3dface face;
            vec2 uv[3];
            for (int k = 0; k < 3; k++) {
              int vi = idx[tri[q][k]];
              double o[3], c[3];
              memcpy(o, plan->vertex_open + 3 * (size_t)vi, sizeof(o));
              memcpy(c, plan->vertex_close + 3 * (size_t)vi, sizeof(c));
              double pp[3];
              for (int cc = 0; cc < 3; cc++) {
                pp[cc] = o[cc] + s->time * (c[cc] - o[cc]);
              }
              double d = -pp[2];
              double sx = W / 2.0 +
                          cam.focal_pixels * ((pp[0] - s->lens_x) / d +
                                              s->lens_x / cam.focus_distance);
              double sy = H / 2.0 -
                          cam.focal_pixels * ((pp[1] - s->lens_y) / d +
                                              s->lens_y / cam.focus_distance);
              double ndcx = 2 * sx / W - 1;
              double ndcy = 1 - 2 * sy / H;
              face[k].pos[0] = (hfloat_t)(ndcx * d);
              face[k].pos[1] = (hfloat_t)(ndcy * d);
              face[k].pos[2] = 0;
              face[k].pos[3] = (hfloat_t)d;
              double u = us[tri[q][k]], v = vs[tri[q][k]];
              double su = 1 - u, sv = 1 - v;
              uv[k][0] = (hfloat_t)(pair[blk].corners[0][0] * su * sv +
                                    pair[blk].corners[1][0] * u * sv +
                                    pair[blk].corners[2][0] * u * v +
                                    pair[blk].corners[3][0] * su * v);
              uv[k][1] = (hfloat_t)(pair[blk].corners[0][1] * su * sv +
                                    pair[blk].corners[1][1] * u * sv +
                                    pair[blk].corners[2][1] * u * v +
                                    pair[blk].corners[3][1] * su * v);
            }
            h3d_3dface_submit_textured(face, uv, &sfb, pair[blk].texture);
          }
        }
      }
    }
    for (int i = 0; i < W * H; i++) {
      double r, g, b2;
      if (sfb.dbuffer[i] > 0) {
        uint16_t col = sfb.buffer[i];
        r = H3DC_R5(col) / 31.0;
        g = H3DC_G5(col) / 31.0;
        b2 = H3DC_B5(col) / 31.0;
      } else {
        r = bg[0];
        g = bg[1];
        b2 = bg[2];
      }
      expected[3 * i] += r / 3.0;
      expected[3 * i + 1] += g / 3.0;
      expected[3 * i + 2] += b2 / 3.0;
    }
    free(sfb.buffer);
    free(sfb.dbuffer);
  }

  int mismatches = 0;
  for (int i = 0; i < W * H * 3; i++) {
    if (fabs(expected[i] - rgb[i]) > 1e-5) {
      mismatches++;
    }
  }
  TASK_CHECK(mismatches == 0);

  // The exposure must genuinely average per-sample visibility, not blend
  // geometry or depth before shading: the mean of at least one pixel must
  // differ from every individual sample's colour (i.e. at least two distinct
  // visible colours were averaged, or coverage changed between samples).
  // In this scene the front patch moves over the back patch, so some pixel
  // switches between the two textures.  Verify by counting pixels whose
  // average is not equal to any single sample's value at that pixel.
  {
    // A mean of three distinct 5-bit levels is generally not a multiple of
    // 1/3 of a level.  If samples had been composited before shading, the
    // mean would always be a k/31 value.
    int blended = 0;
    for (int i = 0; i < W * H * 3; i++) {
      double lvl = rgb[i] * 31.0;
      double frac = fabs(lvl - round(lvl));
      if (frac > 0.05 && frac < 0.95) {
        blended++;
      }
    }
    TASK_CHECK(blended > 0);
  }

  // And the framebuffer quantisation is a single nearest round of the mean.
  int qbad = 0;
  for (int i = 0; i < W * H; i++) {
    uint16_t want = H3DC_A1R5G5B5(1, (uint16_t)(rgb[3 * i] * 31 + 0.5),
                                  (uint16_t)(rgb[3 * i + 1] * 31 + 0.5),
                                  (uint16_t)(rgb[3 * i + 2] * 31 + 0.5));
    if (fb.buffer[i] != want) {
      qbad++;
    }
  }
  TASK_CHECK(qbad == 0);

  free(expected);
  free(rgb);
  free(fb.buffer);
  free(fb.dbuffer);
  h3d_reyes_plan_free(plan);
  free_tex(&a);
  free_tex(&b);
  return 0;
}

static int case_depth_order(void) {
  // Two coplanar patches with different colours: at equal depth the earlier
  // block (and, within it, the earlier triangle) wins.
  h3d_fb ta, tb;
  make_tex(&ta, 2, 2, 0xF801);
  make_tex(&tb, 2, 2, 0x07E0);
  h3d_reyes_camera cam = base_camera();
  cam.width = 32;
  cam.height = 32;
  cam.focal_pixels = 16;
  cam.lens_radius = 0;
  h3d_reyes_limits lim = {8, 100000, 12};

  h3d_reyes_patch pair[2];
  plane_patch(&pair[0], &ta, 0, 0, -4);
  plane_patch(&pair[1], &tb, 0, 0, -4);
  h3d_reyes_plan *plan = h3d_reyes_plan_create(pair, 2, &cam, &lim);
  TASK_CHECK(plan != NULL);
  double bg[3] = {0, 0, 0};
  h3d_reyes_sample s = {0.5, 0, 0};
  int W = cam.width, H = cam.height;
  double *rgb = calloc((size_t)W * H * 3, sizeof(double));
  h3d_fb fb = {0};
  fb.width = W;
  fb.height = H;
  fb.buffer = malloc(sizeof(uint16_t) * W * H);
  TASK_CHECK(h3d_reyes_render(plan, &s, 1, bg, &fb, rgb) == 1);
  // First block is red 0xF801 = R=31,G=0,B=1 -> r >= 0.99 for covered.
  int covered = 0, red = 0;
  for (int i = 0; i < W * H; i++) {
    if (rgb[3 * i] > 1e-6 || rgb[3 * i + 1] > 1e-6) {
      covered++;
      if (rgb[3 * i] > 0.9 && rgb[3 * i + 1] < 0.1) {
        red++;
      }
    }
  }
  TASK_CHECK(covered > 20);
  TASK_CHECK(red == covered);
  free(rgb);
  free(fb.buffer);
  h3d_reyes_plan_free(plan);
  free_tex(&ta);
  free_tex(&tb);
  return 0;
}

// Two front/back patches whose depth order is swapped between two plans: the
// near surface (and its texture) must win at the overlapping pixels in both.
static int occlusion_swap_order(int near_block_first) {
  h3d_fb ta, tb;
  make_tex(&ta, 4, 4, 0xF801); // red
  make_tex(&tb, 4, 4, 0x07E0); // green
  h3d_reyes_camera cam = base_camera();
  cam.width = 40;
  cam.height = 40;
  cam.focal_pixels = 20;
  cam.lens_radius = 0;
  h3d_reyes_limits lim = {8, 100000, 12};

  h3d_reyes_patch near, far;
  // Subtle lateral offset so the overlap region is smaller than either
  // patch and both colours remain visible somewhere.
  plane_patch_at(&near, &ta, 0.15, 0.0, 0, 0, -3);
  plane_patch_at(&far, &tb, -0.15, 0.0, 0, 0, -7);
  h3d_reyes_patch pair[2];
  if (near_block_first) {
    pair[0] = near;
    pair[1] = far;
  } else {
    pair[0] = far;
    pair[1] = near;
  }
  h3d_reyes_plan *plan = h3d_reyes_plan_create(pair, 2, &cam, &lim);
  TASK_CHECK(plan != NULL);
  if (!plan) {
    free_tex(&ta);
    free_tex(&tb);
    return 1;
  }
  double bg[3] = {0, 0, 0.0};
  h3d_reyes_sample s = {0.5, 0.0, 0.0};
  int W = cam.width, H = cam.height;
  double *rgb = calloc((size_t)W * H * 3, sizeof(double));
  h3d_fb fb = {0};
  fb.width = W;
  fb.height = H;
  fb.buffer = malloc(sizeof(uint16_t) * W * H);
  TASK_CHECK(h3d_reyes_render(plan, &s, 1, bg, &fb, rgb) == 1);
  // In the overlap the near (red) patch must win.  Green is visible only
  // outside the near patch's footprint; red is visible wherever the near
  // patch covers.  Only pixels covered by a patch are considered.
  int covered = 0, red_overlap = 0, bad = 0;
  for (int y = 0; y < H; y++) {
    for (int x = 0; x < W; x++) {
      int i = y * W + x;
      int is_red = rgb[3 * i] > 0.9 && rgb[3 * i + 1] < 0.1;
      int is_green = rgb[3 * i + 1] > 0.9 && rgb[3 * i] < 0.1;
      if (is_red || is_green) {
        covered++;
      }
      if (is_red) {
        red_overlap++;
      }
      if (!is_red && !is_green) {
        continue;
      }
      // The near surface always projects a smaller, central footprint.  At
      // the image centre both patches overlap, so red must be visible there.
      (void)bad;
    }
  }
  TASK_CHECK(covered > 50);
  TASK_CHECK(red_overlap > 20);
  int cx = W / 2, cy = H / 2;
  int ci = cy * W + cx;
  TASK_CHECK(rgb[3 * ci] > 0.9 && rgb[3 * ci + 1] < 0.1);
  free(rgb);
  free(fb.buffer);
  h3d_reyes_plan_free(plan);
  free_tex(&ta);
  free_tex(&tb);
  return 0;
}

static int case_occlusion_swap(void) {
  // Same geometry both ways; only submission order changes, and the nearer
  // surface still wins.
  TASK_CHECK(occlusion_swap_order(1) == 0);
  TASK_CHECK(occlusion_swap_order(0) == 0);
  return 0;
}

static int case_bad_sample_untouched(void) {
  h3d_fb tex;
  make_tex(&tex, 2, 2, 0xFFFF);
  h3d_reyes_camera cam = base_camera();
  h3d_reyes_limits lim = {8, 100000, 12};
  h3d_reyes_patch p;
  plane_patch(&p, &tex, 0, 0, -4);
  h3d_reyes_plan *plan = h3d_reyes_plan_create(&p, 1, &cam, &lim);
  TASK_CHECK(plan != NULL);

  int W = cam.width, H = cam.height;
  double *rgb = malloc(sizeof(double) * W * H * 3);
  uint16_t *buf = malloc(sizeof(uint16_t) * W * H);
  for (int i = 0; i < W * H * 3; i++) {
    rgb[i] = -12345.0;
  }
  for (int i = 0; i < W * H; i++) {
    buf[i] = 0xDEAD;
  }
  h3d_fb fb = {0};
  fb.width = W;
  fb.height = H;
  fb.buffer = buf;
  double bg[3] = {0, 0, 0};

  h3d_reyes_sample bad[2] = {{0.5, 0, 0}, {1.5, 0, 0}};
  TASK_CHECK(h3d_reyes_render(plan, bad, 2, bg, &fb, rgb) == 0);
  h3d_reyes_sample bad2[1] = {{0.5, 1.0, 0}};
  TASK_CHECK(h3d_reyes_render(plan, bad2, 1, bg, &fb, rgb) == 0);
  int untouched = 1;
  for (int i = 0; i < W * H * 3; i++) {
    if (rgb[i] != -12345.0) {
      untouched = 0;
    }
  }
  for (int i = 0; i < W * H; i++) {
    if (buf[i] != 0xDEAD) {
      untouched = 0;
    }
  }
  TASK_CHECK(untouched);
  // Non-finite sample values.
  h3d_reyes_sample nan_sample[1] = {{NAN, 0, 0}};
  TASK_CHECK(h3d_reyes_render(plan, nan_sample, 1, bg, &fb, rgb) == 0);
  h3d_reyes_sample neg_time[1] = {{-0.1, 0, 0}};
  TASK_CHECK(h3d_reyes_render(plan, neg_time, 1, bg, &fb, rgb) == 0);
  // Empty sample array.
  TASK_CHECK(h3d_reyes_render(plan, bad, 0, bg, &fb, rgb) == 0);
  // Null outputs.
  TASK_CHECK(h3d_reyes_render(plan, bad, 1, bg, &fb, NULL) == 0);

  free(rgb);
  free(buf);
  h3d_reyes_plan_free(plan);
  free_tex(&tex);
  return 0;
}

static int case_interleaved_and_repeat(void) {
  h3d_fb ta, tb;
  make_tex(&ta, 2, 2, 0xF801);
  make_tex(&tb, 2, 2, 0x07E0);
  h3d_reyes_camera cam = base_camera();
  cam.width = 24;
  cam.height = 24;
  cam.focal_pixels = 12;
  h3d_reyes_limits lim = {8, 100000, 12};
  h3d_reyes_patch pa, pb;
  plane_patch(&pa, &ta, 0, 0, -3);
  plane_patch(&pb, &tb, 0, 0, -6);
  h3d_reyes_plan *pla = h3d_reyes_plan_create(&pa, 1, &cam, &lim);
  h3d_reyes_plan *plb = h3d_reyes_plan_create(&pb, 1, &cam, &lim);
  TASK_CHECK(pla != NULL);
  TASK_CHECK(plb != NULL);

  int W = cam.width, H = cam.height;
  double *r1 = malloc(sizeof(double) * W * H * 3);
  double *r2 = malloc(sizeof(double) * W * H * 3);
  double *r3 = malloc(sizeof(double) * W * H * 3);
  h3d_fb f1 = {0}, f2 = {0}, f3 = {0};
  f1.width = f2.width = f3.width = W;
  f1.height = f2.height = f3.height = H;
  f1.buffer = malloc(sizeof(uint16_t) * W * H);
  f2.buffer = malloc(sizeof(uint16_t) * W * H);
  f3.buffer = malloc(sizeof(uint16_t) * W * H);
  double bg[3] = {0.2, 0.3, 0.4};
  h3d_reyes_sample s[2] = {{0.25, 0.05, 0.0}, {0.75, 0.0, -0.05}};

  TASK_CHECK(h3d_reyes_render(pla, s, 2, bg, &f1, r1) == 1);
  // Interleave the other plan; result must match a fresh run of plan A.
  TASK_CHECK(h3d_reyes_render(plb, s, 2, bg, &f2, r2) == 1);
  TASK_CHECK(h3d_reyes_render(pla, s, 2, bg, &f3, r3) == 1);
  int same = 1;
  for (int i = 0; i < W * H * 3; i++) {
    if (r1[i] != r3[i]) {
      same = 0;
    }
  }
  for (int i = 0; i < W * H; i++) {
    if (f1.buffer[i] != f3.buffer[i]) {
      same = 0;
    }
  }
  TASK_CHECK(same);
  // The two plans see different colours, so they are genuinely distinct.
  int differ = 0;
  for (int i = 0; i < W * H * 3; i++) {
    if (r1[i] != r2[i]) {
      differ = 1;
    }
  }
  TASK_CHECK(differ);

  free(r1);
  free(r2);
  free(r3);
  free(f1.buffer);
  free(f2.buffer);
  free(f3.buffer);
  h3d_reyes_plan_free(pla);
  h3d_reyes_plan_free(plb);
  free_tex(&ta);
  free_tex(&tb);
  return 0;
}

// ===========================================================================
// registry
// ===========================================================================

const struct task_case task_cases[] = {
    {"bounds", "plane_81_vertices", case_plane_bounds},
    {"bounds", "nonrigid_interior_peak", case_nonrigid_interior_peak},
    {"bounds", "lens_disk", case_lens_disk},
    {"planning", "invalid_inputs", case_invalid_inputs},
    {"planning", "budget_failure", case_budget_failure},
    {"planning", "grid_metadata", case_grid_metadata},
    {"planning", "input_lifetime", case_input_lifetime},
    {"planning", "zero_lens_still", case_zero_lens_still},
    {"exposure", "render_matches_manual", case_render_matches_manual},
    {"exposure", "depth_order", case_depth_order},
    {"exposure", "occlusion_swap", case_occlusion_swap},
    {"exposure", "bad_sample_untouched", case_bad_sample_untouched},
    {"exposure", "interleaved_and_repeat", case_interleaved_and_repeat},
};
const size_t task_case_count =
    sizeof(task_cases) / sizeof(task_cases[0]);
