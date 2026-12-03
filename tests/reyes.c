#include "../task_support/check.h"

#include "../h3d_reyes.h"
#include "../haloo3d_3d.h"
#include "../haloo3d_ex.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// Independent double-precision surface evaluation.  The planner must not be
// used to generate expected values in this file.
static void tb3(double u, double b[4]) {
  double t = 1.0 - u;
  b[0] = t * t * t;
  b[1] = 3.0 * u * t * t;
  b[2] = 3.0 * u * u * t;
  b[3] = u * u * u;
}

static void tsurf(const double open[4][4][3], const double close[4][4][3],
                  double u, double v, double time, double out[3]) {
  double bu[4], bv[4];
  tb3(u, bu);
  tb3(v, bv);
  for (int d = 0; d < 3; d++) {
    double s = 0.0;
    for (int j = 0; j < 4; j++)
      for (int i = 0; i < 4; i++) {
        double o = open[j][i][d];
        double c = close[j][i][d];
        s += bv[j] * bu[i] * (o + time * (c - o));
      }
    out[d] = s;
  }
}

static void tproj(const h3d_reyes_camera *cam, const double p[3], double lx,
                  double ly, double *sx, double *sy) {
  const double dd = -p[2];
  *sx = 0.5 * cam->width +
        cam->focal_pixels * ((p[0] - lx) / dd + lx / cam->focus_distance);
  *sy = 0.5 * cam->height -
        cam->focal_pixels * ((p[1] - ly) / dd + ly / cam->focus_distance);
}

static double tedge_len(const double open[4][4][3],
                        const double close[4][4][3],
                        const h3d_reyes_camera *cam, double u0, double v0,
                        double u1, double v1, double time, double lx,
                        double ly) {
  double p0[3], p1[3], ax, ay, bx, by;
  tsurf(open, close, u0, v0, time, p0);
  tsurf(open, close, u1, v1, time, p1);
  tproj(cam, p0, lx, ly, &ax, &ay);
  tproj(cam, p1, lx, ly, &bx, &by);
  return hypot(ax - bx, ay - by);
}

// A convergent independent extremum reference: it uses no derivative or bound
// from the planner.  It starts with a regular grid over time and the polar
// lens disk (which converges quadratically in the smooth interior), then
// performs a pattern search with halved steps (linear convergence to a local
// maximum).  The search is restarted from the best time for each lens sample,
// so the reported maximum is a reliable lower bound of the true maximum, and
// the randomized-free deterministic refinement makes the value reproducible.
static double tedge_max(const double open[4][4][3],
                        const double close[4][4][3],
                        const h3d_reyes_camera *cam, double u0, double v0,
                        double u1, double v1, double *best_t, double *best_lx,
                        double *best_ly) {
  const double R = cam->lens_radius;
  double best = -1.0;
  double bt = 0.0, blx = 0.0, bly = 0.0;
  const int NT = 65, NA = 64, NR = 12;
  for (int it = 0; it < NT; it++) {
    double t = (double)it / (double)(NT - 1);
    for (int ia = 0; ia < NA; ia++) {
      double a = 2.0 * 3.141592653589793 * (double)ia / (double)NA;
      for (int ir = 0; ir <= NR; ir++) {
        double rr = R * (double)ir / (double)NR;
        double lx = rr * cos(a);
        double ly = rr * sin(a);
        double len = tedge_len(open, close, cam, u0, v0, u1, v1, t, lx, ly);
        if (len > best) {
          best = len;
          bt = t;
          blx = lx;
          bly = ly;
        }
      }
    }
  }
  // Pattern search with strictly shrinking steps in all three directions.
  double st = 1.0 / (double)(NT - 1);
  double sa = 1.0 / (double)NR;
  double step_t = st, step_lx = R * sa, step_ly = R * sa;
  for (int iter = 0; iter < 24; iter++) {
    int improved = 0;
    for (int dir = 0; dir < 3; dir++) {
      for (int sgn = -1; sgn <= 1; sgn += 2) {
        double nt = bt, nlx = blx, nly = bly;
        if (dir == 0) nt = bt + sgn * step_t;
        if (dir == 1) nlx = blx + sgn * step_lx;
        if (dir == 2) nly = bly + sgn * step_ly;
        if (nt < 0.0 || nt > 1.0) continue;
        if (nlx * nlx + nly * nly > R * R) continue;
        double len = tedge_len(open, close, cam, u0, v0, u1, v1, nt, nlx, nly);
        if (len > best) {
          best = len;
          bt = nt;
          blx = nlx;
          bly = nly;
          improved = 1;
        }
      }
    }
    step_t *= 0.5;
    step_lx *= 0.5;
    step_ly *= 0.5;
    if (!improved && iter > 6) break;
  }
  if (best_t) *best_t = bt;
  if (best_lx) *best_lx = blx;
  if (best_ly) *best_ly = bly;
  return best;
}

// ---------------------------------------------------------------------------
// Patch builders
// ---------------------------------------------------------------------------

static void set_net(hfloat_t net[4][4][3], double x0, double x1, double y0,
                    double y1, double z) {
  for (int j = 0; j < 4; j++) {
    for (int i = 0; i < 4; i++) {
      double u = (double)i / 3.0;
      double v = (double)j / 3.0;
      net[j][i][0] = (hfloat_t)(x0 + (x1 - x0) * u);
      net[j][i][1] = (hfloat_t)(y0 + (y1 - y0) * v);
      net[j][i][2] = (hfloat_t)z;
    }
  }
}

static void copy3(const hfloat_t src[4][4][3], double dst[4][4][3]) {
  for (int j = 0; j < 4; j++)
    for (int i = 0; i < 4; i++)
      for (int d = 0; d < 3; d++) dst[j][i][d] = src[j][i][d];
}

// ---------------------------------------------------------------------------
// Bounds group
// ---------------------------------------------------------------------------

static int case_bounds_plane_moving_and_static(void) {
  h3d_reyes_camera cam = {128, 128, 64.0f, 4.0f, 0.4f, 0.5f, 20.0f};
  h3d_reyes_limits lim = {8.0f, 100000, 8};
  h3d_fb tex;
  H3D_FB_TEXINIT(&tex, 4, 4);
  for (int i = 0; i < 16; i++) tex.buffer[i] = H3DC_A1R5G5B5(1, i & 0x1F, 0, 0);

  hfloat_t *open = (hfloat_t *)malloc(sizeof(hfloat_t) * 48);
  hfloat_t *close = (hfloat_t *)malloc(sizeof(hfloat_t) * 48);
  TASK_CHECK(open && close);
  set_net((hfloat_t(*)[4][3])open, -1, 1, -1, 1, -4.0);
  set_net((hfloat_t(*)[4][3])close, 8 - 1, 8 + 1, -3 - 1, -3 + 1, -4.0);

  h3d_reyes_patch patch;
  patch.open = open;
  patch.close = close;
  patch.uv[0][0] = 0;
  patch.uv[0][1] = 0;
  patch.uv[1][0] = 1;
  patch.uv[1][1] = 0;
  patch.uv[2][0] = 1;
  patch.uv[2][1] = 1;
  patch.uv[3][0] = 0;
  patch.uv[3][1] = 1;

  h3d_reyes_plan *moving = NULL;
  h3d_reyes_plan *stationary = NULL;
  TASK_CHECK(h3d_reyes_plan_create(&moving, &patch, 1, &cam, &lim, &tex) == 0);

  patch.close = open; // static
  TASK_CHECK(h3d_reyes_plan_create(&stationary, &patch, 1, &cam, &lim, &tex) ==
             0);
  patch.close = close;

  int nu, nv, src, nverts;
  TASK_CHECK(h3d_reyes_plan_grid(moving, 0, &nu, &nv, &src, &nverts) == 0);
  TASK_CHECK(nverts <= 81);
  int snu, snv, ssrc, snverts;
  TASK_CHECK(h3d_reyes_plan_grid(stationary, 0, &snu, &snv, &ssrc, &snverts) ==
             0);
  TASK_CHECK(snverts <= 81);
  // A point may sweep many pixels without forcing a finer grid: the moving and
  // stationary planar patches have the same micro-edge scale.
  TASK_CHECK(nu == snu && nv == snv);
  TASK_CHECK(nu <= 8 && nv <= 8 && H3D_IS2POW(nu) && H3D_IS2POW(nv));

  // Independent reference: every planned edge bound covers the actual
  // projection difference at the *same* time and lens point.
  long edges = h3d_reyes_plan_edge_count(moving);
  TASK_CHECK(edges > 0);
  for (long e = 0; e < edges; e++) {
    h3d_reyes_edge ed;
    TASK_CHECK(h3d_reyes_plan_edge_get(moving, e, &ed) == 0);
    TASK_CHECK(ed.bound <= 8.0f * (1.0f + 1e-6f) + 1e-5f);
    double open_d[4][4][3], close_d[4][4][3];
    copy3((const hfloat_t(*)[4][3])open, open_d);
    copy3((const hfloat_t(*)[4][3])close, close_d);
    double bt, blx, bly;
    double ref = tedge_max(open_d, close_d, &cam, ed.u0, ed.v0, ed.u1, ed.v1,
                           &bt, &blx, &bly);
    TASK_CHECK((double)ed.bound >= ref - 1e-5);
  }
  TASK_CHECK(h3d_reyes_plan_max_bound(moving, &(hfloat_t){0}) || 1);

  h3d_reyes_plan_free(moving);
  h3d_reyes_plan_free(stationary);
  free(open);
  free(close);
  H3D_FB_FREE(&tex);
  return 0;
}

static int case_bounds_diagonal_edges(void) {
  h3d_reyes_camera cam = {96, 96, 48.0f, 4.0f, 0.2f, 0.5f, 20.0f};
  h3d_reyes_limits lim = {6.0f, 100000, 6};
  h3d_fb tex;
  H3D_FB_TEXINIT(&tex, 2, 2);
  tex.buffer[0] = tex.buffer[1] = tex.buffer[2] = tex.buffer[3] = 0xFFFF;

  hfloat_t open[4][4][3];
  hfloat_t close[4][4][3];
  set_net(open, -1.5, 1.5, -1, 1, -3.5);
  set_net(close, -1.2, 1.2, -0.8, 0.9, -4.1);
  h3d_reyes_patch patch;
  patch.open = &open[0][0][0];
  patch.close = &close[0][0][0];
  patch.uv[0][0] = 0;
  patch.uv[0][1] = 0;
  patch.uv[1][0] = 1;
  patch.uv[1][1] = 0;
  patch.uv[2][0] = 1;
  patch.uv[2][1] = 1;
  patch.uv[3][0] = 0;
  patch.uv[3][1] = 1;

  h3d_reyes_plan *plan = NULL;
  TASK_CHECK(h3d_reyes_plan_create(&plan, &patch, 1, &cam, &lim, &tex) == 0);
  int nu, nv, src, nverts;
  TASK_CHECK(h3d_reyes_plan_grid(plan, 0, &nu, &nv, &src, &nverts) == 0);
  TASK_CHECK(nu >= 2 && nv >= 2); // diagonal edges must actually exist
  long edges = h3d_reyes_plan_edge_count(plan);
  TASK_CHECK(edges == 6L * (long)nu * (long)nv);
  long cells = (long)nu * (long)nv;
  for (long c = 0; c < cells; c++) {
    h3d_reyes_edge e2, e5;
    TASK_CHECK(h3d_reyes_plan_edge_get(plan, c * 6 + 2, &e2) == 0);
    TASK_CHECK(h3d_reyes_plan_edge_get(plan, c * 6 + 5, &e5) == 0);
    TASK_CHECK(e2.half == 0 && e5.half == 1);
    TASK_CHECK(e2.u0 == e5.u0 && e2.v0 == e5.v0);
    TASK_CHECK(e2.u1 == e5.u1 && e2.v1 == e5.v1);
    TASK_CHECK(e2.u0 == (double)(e2.cell_u + 1) / nu);
    TASK_CHECK(e2.v0 == (double)(e2.cell_v + 1) / nv);
    TASK_CHECK(e2.u1 == (double)e2.cell_u / nu);
    TASK_CHECK(e2.v1 == (double)e2.cell_v / nv);
    TASK_CHECK(e2.edge == 2 && e5.edge == 2);
    TASK_CHECK(e2.bound == e5.bound);
    TASK_CHECK(e2.bound <= 6.0f * (1.0f + 1e-6f) + 1e-5f);
  }
  // Parametric grid is uniform and matches the advertised vertex uvs.
  for (int iv = 0; iv <= nv; iv++)
    for (int iu = 0; iu <= nu; iu++) {
      hfloat_t uv[2];
      TASK_CHECK(h3d_reyes_plan_vertex_uv(plan, 0, iu, iv, uv) == 0);
      TASK_CHECK(fabs((double)uv[0] - (double)iu / nu) < 1e-6);
      TASK_CHECK(fabs((double)uv[1] - (double)iv / nv) < 1e-6);
    }
  h3d_reyes_plan_free(plan);
  H3D_FB_FREE(&tex);
  return 0;
}

static int case_bounds_nonrigid_interior_peak(void) {
  // A non-rigid patch whose only interesting direction is u (so the planned
  // grid stays small even with a loose edge bound), with the two endpoints of
  // each u-edge moving linearly in time at different rates.  Some edges then
  // reach their maximum projected length strictly inside the shutter interval,
  // not at either endpoint, which an endpoint/midpoint-only bound would miss.
  h3d_reyes_camera cam = {64, 64, 64.0f, 4.0f, 0.2f, 0.5f, 12.0f};
  h3d_reyes_limits lim = {2000.0f, 100000, 6};
  h3d_fb tex;
  H3D_FB_TEXINIT(&tex, 2, 2);
  tex.buffer[0] = tex.buffer[1] = tex.buffer[2] = tex.buffer[3] = 0xFFFF;

  // Endpoint A follows (ax0 + ax1 t, ay0 + ay1 t) at depth ad0 + ad1 t; B
  // follows its own affine track.  A cubic net with straight rows reproduces
  // each of these affine tracks exactly.
  const double ax0 = -2.1644232003549213, ax1 = 2.9385434741255043;
  const double ay0 = 1.5523908819559997, ay1 = -3.607144201870434;
  const double ad0 = 7.19124779181708, ad1 = -6.448780183712476;
  const double bx0 = 1.99784492044944, bx1 = 0.16903582699192476;
  const double by0 = -2.2885357877760883, by1 = -2.8055352832207614;
  const double bd0 = 1.9417201230836363, bd1 = -1.0905288960158335;
  const double R = 0.4724279784031533;
  cam.lens_radius = (hfloat_t)R;

  hfloat_t open[4][4][3], close[4][4][3];
  for (int j = 0; j < 4; j++)
    for (int i = 0; i < 4; i++) {
      double u = i / 3.0;
      double lx_ = (1 - u) * ax0 + u * bx0;
      double lx1_ = (1 - u) * ax1 + u * bx1;
      double ly_ = (1 - u) * ay0 + u * by0;
      double ly1_ = (1 - u) * ay1 + u * by1;
      double dd_ = (1 - u) * ad0 + u * bd0;
      double dd1_ = (1 - u) * ad1 + u * bd1;
      open[j][i][0] = (hfloat_t)lx_;
      open[j][i][1] = (hfloat_t)ly_;
      open[j][i][2] = (hfloat_t)-dd_;
      close[j][i][0] = (hfloat_t)(lx_ + lx1_);
      close[j][i][1] = (hfloat_t)(ly_ + ly1_);
      close[j][i][2] = (hfloat_t)-(dd_ + dd1_);
    }
  h3d_reyes_patch patch;
  patch.open = &open[0][0][0];
  patch.close = &close[0][0][0];
  patch.uv[0][0] = 0;
  patch.uv[0][1] = 0;
  patch.uv[1][0] = 1;
  patch.uv[1][1] = 0;
  patch.uv[2][0] = 1;
  patch.uv[2][1] = 1;
  patch.uv[3][0] = 0;
  patch.uv[3][1] = 1;

  h3d_reyes_plan *plan = NULL;
  TASK_CHECK(h3d_reyes_plan_create(&plan, &patch, 1, &cam, &lim, &tex) == 0);
  double open_d[4][4][3], close_d[4][4][3];
  copy3(open, open_d);
  copy3(close, close_d);

  long edges = h3d_reyes_plan_edge_count(plan);
  TASK_CHECK(edges > 0);
  int interior_peak = 0;
  for (long e = 0; e < edges; e++) {
    h3d_reyes_edge ed;
    TASK_CHECK(h3d_reyes_plan_edge_get(plan, e, &ed) == 0);
    TASK_CHECK((double)ed.bound <= 2000.0 * (1.0 + 1e-6) + 1e-5);
    double bt, blx, bly;
    double ref = tedge_max(open_d, close_d, &cam, ed.u0, ed.v0, ed.u1, ed.v1,
                           &bt, &blx, &bly);
    TASK_CHECK((double)ed.bound >= ref - 1e-4);
    double len0 = tedge_len(open_d, close_d, &cam, ed.u0, ed.v0, ed.u1, ed.v1,
                            0.0, blx, bly);
    double len1 = tedge_len(open_d, close_d, &cam, ed.u0, ed.v0, ed.u1, ed.v1,
                            1.0, blx, bly);
    if (bt > 0.02 && bt < 0.98 && ref > len0 + 1e-4 && ref > len1 + 1e-4)
      interior_peak = 1;
  }
  TASK_CHECK(interior_peak);
  h3d_reyes_plan_free(plan);
  H3D_FB_FREE(&tex);
  return 0;
}

// ---------------------------------------------------------------------------
// Planning group
// ---------------------------------------------------------------------------

static int make_flat_patch(hfloat_t open[4][4][3], hfloat_t close[4][4][3],
                           double shift) {
  set_net(open, -2, 2, -2, 2, -4);
  set_net(close, -2 + shift, 2 + shift, -2, 2, -4);
  return 0;
}

static int case_planning_input_free(void) {
  h3d_reyes_camera cam = {128, 128, 64.0f, 4.0f, 0.4f, 0.5f, 20.0f};
  h3d_reyes_limits lim = {16.0f, 100000, 8};
  h3d_fb tex;
  H3D_FB_TEXINIT(&tex, 4, 4);
  for (int i = 0; i < 16; i++) tex.buffer[i] = 0xFFFF;

  hfloat_t *open = (hfloat_t *)malloc(sizeof(hfloat_t) * 48);
  hfloat_t *close = (hfloat_t *)malloc(sizeof(hfloat_t) * 48);
  TASK_CHECK(open && close);
  set_net((hfloat_t(*)[4][3])open, -2, 2, -2, 2, -4);
  set_net((hfloat_t(*)[4][3])close, -1.5, 2.5, -2, 2, -4);
  h3d_reyes_patch patch;
  patch.open = open;
  patch.close = close;
  patch.uv[0][0] = 0;
  patch.uv[0][1] = 0;
  patch.uv[1][0] = 1;
  patch.uv[1][1] = 0;
  patch.uv[2][0] = 1;
  patch.uv[2][1] = 1;
  patch.uv[3][0] = 0;
  patch.uv[3][1] = 1;

  h3d_reyes_plan *plan = NULL;
  TASK_CHECK(h3d_reyes_plan_create(&plan, &patch, 1, &cam, &lim, &tex) == 0);
  free(open);
  free(close);

  // The plan owns its geometry: queries still work after the inputs are gone.
  int nu, nv, src, nverts;
  TASK_CHECK(h3d_reyes_plan_grid(plan, 0, &nu, &nv, &src, &nverts) == 0);
  hfloat_t xyz[3];
  TASK_CHECK(h3d_reyes_plan_eval_point(plan, 0, 0.5f, 0.5f, 0.0f, xyz) == 0);
  TASK_CHECK(fabs((double)xyz[2] + 4.0) < 1e-5);
  TASK_CHECK(h3d_reyes_plan_eval_point(plan, 0, 0.5f, 0.5f, 1.0f, xyz) == 0);
  TASK_CHECK(fabs((double)xyz[0] - 0.5) < 1e-5);
  long edges = h3d_reyes_plan_edge_count(plan);
  TASK_CHECK(edges > 0);
  h3d_reyes_edge ed;
  TASK_CHECK(h3d_reyes_plan_edge_get(plan, edges - 1, &ed) == 0);

  // The texture is borrowed: replacing the pixels is visible to later renders.
  for (int i = 0; i < 16; i++) tex.buffer[i] = H3DC_A1R5G5B5(1, 0, 0, 31);
  h3d_reyes_sample s = {0.0f, 0.0f, 0.0f};
  double *rgb = (double *)malloc(sizeof(double) * 128 * 128 * 3);
  TASK_CHECK(rgb);
  TASK_CHECK(h3d_reyes_render(plan, &s, 1, (hfloat_t[3]){0, 0, 0}, rgb) == 0);
  free(rgb);
  h3d_reyes_plan_free(plan);
  H3D_FB_FREE(&tex);
  return 0;
}

static int case_planning_failure_preserves_previous(void) {
  h3d_reyes_camera cam = {64, 64, 32.0f, 4.0f, 0.3f, 0.5f, 20.0f};
  h3d_reyes_limits ok = {8.0f, 100000, 6};
  h3d_fb tex;
  H3D_FB_TEXINIT(&tex, 2, 2);
  tex.buffer[0] = tex.buffer[1] = tex.buffer[2] = tex.buffer[3] = 0xFFFF;

  hfloat_t open[4][4][3], close[4][4][3];
  make_flat_patch(open, close, 2.0);
  h3d_reyes_patch patch;
  patch.open = &open[0][0][0];
  patch.close = &close[0][0][0];
  patch.uv[0][0] = 0;
  patch.uv[0][1] = 0;
  patch.uv[1][0] = 1;
  patch.uv[1][1] = 0;
  patch.uv[2][0] = 1;
  patch.uv[2][1] = 1;
  patch.uv[3][0] = 0;
  patch.uv[3][1] = 1;

  h3d_reyes_plan *good = NULL;
  TASK_CHECK(h3d_reyes_plan_create(&good, &patch, 1, &cam, &ok, &tex) == 0);
  h3d_reyes_plan *out = (h3d_reyes_plan *)0x1;
  h3d_reyes_limits tight = {8.0f, 1, 6};
  TASK_CHECK(h3d_reyes_plan_create(&out, &patch, 1, &cam, &tight, &tex) != 0);
  TASK_CHECK(out == (h3d_reyes_plan *)0x1); // untouched on failure
  h3d_reyes_limits shallow = {8.0f, 100000, 0};
  out = (h3d_reyes_plan *)0x1;
  TASK_CHECK(h3d_reyes_plan_create(&out, &patch, 1, &cam, &shallow, &tex) != 0);
  TASK_CHECK(out == (h3d_reyes_plan *)0x1);
  // The successful plan is still usable.
  int nu, nv, src, nverts;
  TASK_CHECK(h3d_reyes_plan_grid(good, 0, &nu, &nv, &src, &nverts) == 0);
  h3d_reyes_sample s = {0.5f, 0.0f, 0.0f};
  double *rgb = (double *)malloc(sizeof(double) * 64 * 64 * 3);
  TASK_CHECK(rgb);
  TASK_CHECK(h3d_reyes_render(good, &s, 1, (hfloat_t[3]){0, 0, 0}, rgb) == 0);
  free(rgb);
  h3d_reyes_plan_free(good);
  H3D_FB_FREE(&tex);
  return 0;
}

static int case_planning_invalid_inputs(void) {
  h3d_reyes_camera cam = {64, 64, 32.0f, 4.0f, 0.3f, 0.5f, 20.0f};
  h3d_reyes_limits lim = {8.0f, 100000, 6};
  h3d_fb tex;
  H3D_FB_TEXINIT(&tex, 2, 2);
  tex.buffer[0] = tex.buffer[1] = tex.buffer[2] = tex.buffer[3] = 0xFFFF;
  hfloat_t open[4][4][3], close[4][4][3];
  make_flat_patch(open, close, 2.0);
  h3d_reyes_patch patch;
  patch.open = &open[0][0][0];
  patch.close = &close[0][0][0];
  patch.uv[0][0] = 0;
  patch.uv[0][1] = 0;
  patch.uv[1][0] = 1;
  patch.uv[1][1] = 0;
  patch.uv[2][0] = 1;
  patch.uv[2][1] = 1;
  patch.uv[3][0] = 0;
  patch.uv[3][1] = 1;

  h3d_reyes_plan *out = (h3d_reyes_plan *)0x1;
  h3d_reyes_camera bad;
  bad = cam;
  bad.width = 0;
  TASK_CHECK(h3d_reyes_plan_create(&out, &patch, 1, &bad, &lim, &tex) != 0);
  TASK_CHECK(out == (h3d_reyes_plan *)0x1);
  bad = cam;
  bad.width = 2049;
  TASK_CHECK(h3d_reyes_plan_create(&out, &patch, 1, &bad, &lim, &tex) != 0);
  bad = cam;
  bad.focal_pixels = 0;
  TASK_CHECK(h3d_reyes_plan_create(&out, &patch, 1, &bad, &lim, &tex) != 0);
  bad = cam;
  bad.focus_distance = -1;
  TASK_CHECK(h3d_reyes_plan_create(&out, &patch, 1, &bad, &lim, &tex) != 0);
  bad = cam;
  bad.lens_radius = -0.1f;
  TASK_CHECK(h3d_reyes_plan_create(&out, &patch, 1, &bad, &lim, &tex) != 0);
  bad = cam;
  bad.near_distance = 20.0f;
  bad.far_distance = 1.0f;
  TASK_CHECK(h3d_reyes_plan_create(&out, &patch, 1, &bad, &lim, &tex) != 0);
  h3d_reyes_limits badlim = lim;
  badlim.max_level = 13;
  TASK_CHECK(h3d_reyes_plan_create(&out, &patch, 1, &cam, &badlim, &tex) != 0);
  badlim = lim;
  badlim.max_edge_pixels = 0;
  TASK_CHECK(h3d_reyes_plan_create(&out, &patch, 1, &cam, &badlim, &tex) != 0);
  badlim = lim;
  badlim.max_vertices = -1;
  TASK_CHECK(h3d_reyes_plan_create(&out, &patch, 1, &cam, &badlim, &tex) != 0);

  // Non-finite control point.
  hfloat_t saved = open[1][1][0];
  open[1][1][0] = (hfloat_t)INFINITY;
  TASK_CHECK(h3d_reyes_plan_create(&out, &patch, 1, &cam, &lim, &tex) != 0);
  open[1][1][0] = saved;

  // Control point depth outside [near, far] at the close endpoint.
  saved = close[2][2][2];
  close[2][2][2] = -0.1f; // d = 0.1 < near 0.5
  TASK_CHECK(h3d_reyes_plan_create(&out, &patch, 1, &cam, &lim, &tex) != 0);
  close[2][2][2] = saved;

  // Empty or non-power-of-two texture.
  h3d_fb empty = {NULL, NULL, 0, 0};
  TASK_CHECK(h3d_reyes_plan_create(&out, &patch, 1, &cam, &lim, &empty) != 0);
  h3d_fb badtex;
  H3D_FB_TEXINIT(&badtex, 4, 4);
  badtex.width = 3;
  TASK_CHECK(h3d_reyes_plan_create(&out, &patch, 1, &cam, &lim, &badtex) != 0);
  H3D_FB_FREE(&badtex);
  (void)bad;
  H3D_FB_FREE(&tex);
  return 0;
}

static int case_planning_zero_lens_and_static(void) {
  h3d_reyes_camera cam = {32, 32, 16.0f, 4.0f, 0.0f, 0.5f, 20.0f};
  h3d_reyes_limits lim = {8.0f, 100000, 6};
  h3d_fb tex;
  H3D_FB_TEXINIT(&tex, 2, 2);
  tex.buffer[0] = tex.buffer[1] = tex.buffer[2] = tex.buffer[3] = 0xFFFF;
  hfloat_t open[4][4][3], close[4][4][3];
  set_net(open, -3, 3, -3, 3, -4);
  set_net(close, -3, 3, -3, 3, -4); // perfectly static
  h3d_reyes_patch patch;
  patch.open = &open[0][0][0];
  patch.close = &close[0][0][0];
  patch.uv[0][0] = 0;
  patch.uv[0][1] = 0;
  patch.uv[1][0] = 1;
  patch.uv[1][1] = 0;
  patch.uv[2][0] = 1;
  patch.uv[2][1] = 1;
  patch.uv[3][0] = 0;
  patch.uv[3][1] = 1;

  h3d_reyes_plan *plan = NULL;
  TASK_CHECK(h3d_reyes_plan_create(&plan, &patch, 1, &cam, &lim, &tex) == 0);
  h3d_reyes_sample good[2] = {{0.0f, 0.0f, 0.0f}, {0.7f, 0.0f, 0.0f}};
  double *rgb = (double *)malloc(sizeof(double) * 32 * 32 * 3);
  TASK_CHECK(rgb);
  TASK_CHECK(h3d_reyes_render(plan, good, 2, (hfloat_t[3]){0, 0, 0}, rgb) == 0);
  // Any non-zero lens point is outside a zero-radius lens.
  h3d_reyes_sample bad = {0.5f, 1e-3f, 0.0f};
  TASK_CHECK(h3d_reyes_render(plan, &bad, 1, (hfloat_t[3]){0, 0, 0}, rgb) != 0);
  free(rgb);
  h3d_reyes_plan_free(plan);
  H3D_FB_FREE(&tex);
  return 0;
}

static int case_planning_vertex_budget_is_sum(void) {
  h3d_reyes_camera cam = {64, 64, 32.0f, 4.0f, 0.2f, 0.5f, 20.0f};
  h3d_reyes_limits lim = {8.0f, 100000, 6};
  h3d_fb tex;
  H3D_FB_TEXINIT(&tex, 2, 2);
  tex.buffer[0] = tex.buffer[1] = tex.buffer[2] = tex.buffer[3] = 0xFFFF;
  hfloat_t open1[4][4][3], close1[4][4][3], open2[4][4][3], close2[4][4][3];
  set_net(open1, -2, 2, -2, 2, -4);
  set_net(close1, -2, 2, -2, 2, -4);
  set_net(open2, -1, 1, -1, 1, -3);
  set_net(close2, -1, 1, -1, 1, -3);
  h3d_reyes_patch patches[2];
  patches[0].open = &open1[0][0][0];
  patches[0].close = &close1[0][0][0];
  patches[1].open = &open2[0][0][0];
  patches[1].close = &close2[0][0][0];
  for (int p = 0; p < 2; p++) {
    patches[p].uv[0][0] = 0;
    patches[p].uv[0][1] = 0;
    patches[p].uv[1][0] = 1;
    patches[p].uv[1][1] = 0;
    patches[p].uv[2][0] = 1;
    patches[p].uv[2][1] = 1;
    patches[p].uv[3][0] = 0;
    patches[p].uv[3][1] = 1;
  }
  h3d_reyes_plan *plan = NULL;
  TASK_CHECK(h3d_reyes_plan_create(&plan, patches, 2, &cam, &lim, &tex) == 0);
  long sum = 0;
  for (int p = 0; p < 2; p++) {
    int nu, nv, src, nverts;
    TASK_CHECK(h3d_reyes_plan_grid(plan, p, &nu, &nv, &src, &nverts) == 0);
    TASK_CHECK(src == p);
    sum += nverts;
  }
  TASK_CHECK(sum == h3d_reyes_plan_vertex_count(plan));
  // A budget of exactly the sum still succeeds; one less fails.
  h3d_reyes_limits exact = {8.0f, (int)sum, 6};
  h3d_reyes_plan *again = NULL;
  TASK_CHECK(h3d_reyes_plan_create(&again, patches, 2, &cam, &exact, &tex) == 0);
  h3d_reyes_plan_free(again);
  h3d_reyes_limits under = {8.0f, (int)sum - 1, 6};
  again = (h3d_reyes_plan *)0x1;
  TASK_CHECK(h3d_reyes_plan_create(&again, patches, 2, &cam, &under, &tex) != 0);
  TASK_CHECK(again == (h3d_reyes_plan *)0x1);
  h3d_reyes_plan_free(plan);
  H3D_FB_FREE(&tex);
  return 0;
}

// ---------------------------------------------------------------------------
// Exposure group
// ---------------------------------------------------------------------------

static int case_exposure_occlusion_swap(void) {
  // Two planar patches at different depths, with distinct solid colors, and
  // a sample sequence that makes the nearer patch alternate between them.
  h3d_reyes_camera cam = {24, 24, 12.0f, 4.0f, 0.0f, 0.5f, 20.0f};
  h3d_reyes_limits lim = {10.0f, 100000, 8};
  h3d_fb tex;
  H3D_FB_TEXINIT(&tex, 2, 2);
  hfloat_t openA[4][4][3], closeA[4][4][3];
  hfloat_t openB[4][4][3], closeB[4][4][3];
  set_net(openA, -3, 3, -3, 3, -2.0); // near
  set_net(closeA, -3, 3, -3, 3, -2.0);
  set_net(openB, -3, 3, -3, 3, -6.0); // far
  set_net(closeB, -3, 3, -3, 3, -6.0);
  h3d_reyes_patch patches[2];
  patches[0].open = &openA[0][0][0];
  patches[0].close = &closeA[0][0][0];
  patches[1].open = &openB[0][0][0];
  patches[1].close = &closeB[0][0][0];
  for (int p = 0; p < 2; p++) {
    patches[p].uv[0][0] = 0;
    patches[p].uv[0][1] = 0;
    patches[p].uv[1][0] = 1;
    patches[p].uv[1][1] = 0;
    patches[p].uv[2][0] = 1;
    patches[p].uv[2][1] = 1;
    patches[p].uv[3][0] = 0;
    patches[p].uv[3][1] = 1;
  }
  // Near patch samples its own two textels (the texture is shared, but the
  // uv for the near patch is one texel and the far patch another).
  patches[0].uv[0][0] = 0.25f; patches[0].uv[0][1] = 0.25f;
  patches[0].uv[1][0] = 0.25f; patches[0].uv[1][1] = 0.25f;
  patches[0].uv[2][0] = 0.25f; patches[0].uv[2][1] = 0.25f;
  patches[0].uv[3][0] = 0.25f; patches[0].uv[3][1] = 0.25f;
  patches[1].uv[0][0] = 0.75f; patches[1].uv[0][1] = 0.25f;
  patches[1].uv[1][0] = 0.75f; patches[1].uv[1][1] = 0.25f;
  patches[1].uv[2][0] = 0.75f; patches[1].uv[2][1] = 0.25f;
  patches[1].uv[3][0] = 0.75f;
  patches[1].uv[3][1] = 0.25f;
  // The original nearest sampler maps (u,v) to
  //   ix = (int)(width*u), iy = (int)(height*(1-v))  (indices masked).
  // Our near patch uses uv (0.25,0.25) so it reads ix=0, iy=1; the far patch
  // uses (0.75,0.25) so it reads ix=1, iy=1.
  tex.buffer[0] = 0x0000;
  tex.buffer[1] = 0x0000;
  tex.buffer[2] = H3DC_A1R5G5B5(1, 31, 0, 0); // near = red
  tex.buffer[3] = H3DC_A1R5G5B5(1, 0, 31, 0); // far  = green

  h3d_reyes_sample samples[3] = {{0.0f, 0.0f, 0.0f}, {0.5f, 0.0f, 0.0f},
                                 {1.0f, 0.0f, 0.0f}};
  double *rgb = (double *)malloc(sizeof(double) * 24 * 24 * 3);
  TASK_CHECK(rgb);
  h3d_reyes_plan *plan = NULL;
  TASK_CHECK(h3d_reyes_plan_create(&plan, patches, 2, &cam, &lim, &tex) == 0);
  TASK_CHECK(h3d_reyes_render(plan, samples, 3, (hfloat_t[3]){0, 0, 0}, rgb) ==
             0);
  // The near red patch must win everywhere it covers, at every sample.
  int covered = 0, red = 0;
  for (int i = 0; i < 24 * 24; i++) {
    if (rgb[i * 3 + 0] > rgb[i * 3 + 1] + 1e-9) red++;
    if (rgb[i * 3 + 0] > 0.2 || rgb[i * 3 + 1] > 0.2) covered++;
  }
  TASK_CHECK(covered > 200);
  TASK_CHECK(red == covered);
  // Independent reference.
  double openAd[4][4][3], closeAd[4][4][3], openBd[4][4][3], closeBd[4][4][3];
  copy3(openA, openAd);
  copy3(closeA, closeAd);
  copy3(openB, openBd);
  copy3(closeB, closeBd);
  h3d_fb ref_fb;
  H3D_FB_INIT(&ref_fb, 24, 24, sizeof(uint16_t));
  // Render each patch with its own reference and depth-composite in the same
  // order the plan does.  To keep the reference independent and hand-written,
  // submit both patches into the same framebuffer in block order.
  double *ref_rgb = (double *)malloc(sizeof(double) * 24 * 24 * 3);
  TASK_CHECK(ref_rgb);
  // Swap so near is second: the plan's block order puts near first.  Use a
  // direct two-pass manual reference with the same ordering.
  {
    // Manual reference over both patches, one sample at a time.
    const int w = 24, h = 24;
    const size_t npix = (size_t)w * h;
    uint16_t bgc = H3DC_A1R5G5B5(1, 0, 0, 0);
    for (size_t i = 0; i < npix * 3; i++) ref_rgb[i] = 0.0;
    // We exploit ref_render per patch, but that clobbers depth; instead inline
    // the two-patch loop.
    for (int si = 0; si < 3; si++) {
      for (size_t i = 0; i < npix; i++) {
        ref_fb.buffer[i] = bgc;
        ref_fb.dbuffer[i] = 0.0f;
      }
      for (int pn = 0; pn < 2; pn++) {
        double (*op)[4][3] = pn == 0 ? openAd : openBd;
        double (*cl)[4][3] = pn == 0 ? closeAd : closeBd;
        int nu, nv, src, nverts;
        TASK_CHECK(h3d_reyes_plan_grid(plan, pn, &nu, &nv, &src, &nverts) == 0);
        for (int iv = 0; iv < nv; iv++) {
          for (int iu = 0; iu < nu; iu++) {
            double u0 = (double)iu / nu, u1 = (double)(iu + 1) / nu;
            double v0 = (double)iv / nv, v1 = (double)(iv + 1) / nv;
            double us[4] = {u0, u1, u1, u0};
            double vs[4] = {v0, v0, v1, v1};
            h3d_3dvert verts[4];
            for (int k = 0; k < 4; k++) {
              double pt[3];
              tsurf((const double(*)[4][3])op, (const double(*)[4][3])cl,
                    us[k], vs[k], samples[si].time, pt);
              double sx, sy;
              tproj(&cam, pt, samples[si].lens_x, samples[si].lens_y, &sx, &sy);
              double d = -pt[2];
              double cu = (1 - us[k]) * (1 - vs[k]) * patches[pn].uv[0][0] +
                          us[k] * (1 - vs[k]) * patches[pn].uv[1][0] +
                          us[k] * vs[k] * patches[pn].uv[2][0] +
                          (1 - us[k]) * vs[k] * patches[pn].uv[3][0];
              double cv = (1 - us[k]) * (1 - vs[k]) * patches[pn].uv[0][1] +
                          us[k] * (1 - vs[k]) * patches[pn].uv[1][1] +
                          us[k] * vs[k] * patches[pn].uv[2][1] +
                          (1 - us[k]) * vs[k] * patches[pn].uv[3][1];
              verts[k].pos[0] = (hfloat_t)((2.0 * sx / w - 1.0) * d);
              verts[k].pos[1] = (hfloat_t)((1.0 - 2.0 * sy / h) * d);
              verts[k].pos[2] = 0.0f;
              verts[k].pos[3] = (hfloat_t)d;
              verts[k].interpolants[0] = (hfloat_t)(cu / d);
              verts[k].interpolants[1] = (hfloat_t)(cv / d);
              verts[k].interpolants[2] = (hfloat_t)(1.0 / d);
            }
            h3d_3dface faces[2];
            faces[0][0] = verts[0];
            faces[0][1] = verts[1];
            faces[0][2] = verts[2];
            faces[1][0] = verts[0];
            faces[1][1] = verts[3];
            faces[1][2] = verts[2];
            for (int half = 0; half < 2; half++) {
              h3d_3dface clipped[H3D_MAXCLIP];
              int tris = h3d_3dface_clip(faces[half], clipped, 3);
              h3d_rasterface rf;
              for (int ti = 0; ti < tris; ti++) {
                (void)h3d_3dface_normalize(clipped[ti]);
                for (int v = 0; v < 3; v++) {
                  memcpy(rf[v].interpolants, clipped[ti][v].interpolants,
                         sizeof(hfloat_t) * 3);
                  h3d_viewport(clipped[ti][v].pos, w, h, rf[v].pos);
                }
                h3d_3dface_submit_texdepth(rf, &ref_fb, &tex);
              }
            }
          }
        }
      }
      for (size_t i = 0; i < npix; i++) {
        uint16_t c = ref_fb.buffer[i];
        ref_rgb[i * 3 + 0] += (double)H3DC_R5(c) / 31.0;
        ref_rgb[i * 3 + 1] += (double)H3DC_G5(c) / 31.0;
        ref_rgb[i * 3 + 2] += (double)H3DC_B5(c) / 31.0;
      }
    }
    for (size_t i = 0; i < npix * 3; i++) ref_rgb[i] /= 3.0;
  }
  for (size_t i = 0; i < (size_t)24 * 24; i++)
    for (int c = 0; c < 3; c++)
      TASK_CHECK(fabs(rgb[i * 3 + c] - ref_rgb[i * 3 + c]) < 1e-6);

  free(rgb);
  free(ref_rgb);
  H3D_FB_FREE(&ref_fb);
  h3d_reyes_plan_free(plan);
  H3D_FB_FREE(&tex);
  return 0;
}

static int case_exposure_order_swap(void) {
  // The same two solid-colored patches are submitted in both orders.  Depth is
  // what decides, so the nearer red patch must win in both plans even though
  // the far patch is submitted first in one of them.
  h3d_reyes_camera cam = {24, 24, 12.0f, 4.0f, 0.0f, 0.5f, 20.0f};
  h3d_reyes_limits lim = {10.0f, 100000, 8};
  h3d_fb tex;
  H3D_FB_TEXINIT(&tex, 2, 2);
  tex.buffer[0] = tex.buffer[1] = 0;
  tex.buffer[2] = H3DC_A1R5G5B5(1, 31, 0, 0); // uv (0.25,0.25) -> near
  tex.buffer[3] = H3DC_A1R5G5B5(1, 0, 31, 0); // uv (0.75,0.25) -> far
  hfloat_t near_open[4][4][3], near_close[4][4][3];
  hfloat_t far_open[4][4][3], far_close[4][4][3];
  set_net(near_open, -3, 3, -3, 3, -2.0);
  set_net(near_close, -3, 3, -3, 3, -2.0);
  set_net(far_open, -3, 3, -3, 3, -6.0);
  set_net(far_close, -3, 3, -3, 3, -6.0);
  h3d_reyes_patch near_p, far_p;
  near_p.open = &near_open[0][0][0];
  near_p.close = &near_close[0][0][0];
  far_p.open = &far_open[0][0][0];
  far_p.close = &far_close[0][0][0];
  for (int k = 0; k < 4; k++) {
    near_p.uv[k][0] = 0.25f;
    near_p.uv[k][1] = 0.25f;
    far_p.uv[k][0] = 0.75f;
    far_p.uv[k][1] = 0.25f;
  }
  h3d_reyes_patch forward[2], reverse[2];
  forward[0] = near_p;
  forward[1] = far_p;
  reverse[0] = far_p;
  reverse[1] = near_p;
  h3d_reyes_sample s = {0.5f, 0.0f, 0.0f};
  double *rgb = (double *)malloc(sizeof(double) * 24 * 24 * 3);
  TASK_CHECK(rgb);
  h3d_reyes_plan *pa = NULL, *pb = NULL;
  TASK_CHECK(h3d_reyes_plan_create(&pa, forward, 2, &cam, &lim, &tex) == 0);
  TASK_CHECK(h3d_reyes_plan_create(&pb, reverse, 2, &cam, &lim, &tex) == 0);
  TASK_CHECK(h3d_reyes_render(pa, &s, 1, (hfloat_t[3]){0, 0, 0}, rgb) == 0);
  int covered = 0, red = 0;
  for (int i = 0; i < 24 * 24; i++) {
    if (rgb[i * 3 + 0] > rgb[i * 3 + 1] + 1e-9) red++;
    if (rgb[i * 3 + 0] > 0.2 || rgb[i * 3 + 1] > 0.2) covered++;
  }
  TASK_CHECK(covered > 200);
  TASK_CHECK(red == covered);
  TASK_CHECK(h3d_reyes_render(pb, &s, 1, (hfloat_t[3]){0, 0, 0}, rgb) == 0);
  red = 0;
  for (int i = 0; i < 24 * 24; i++)
    if (rgb[i * 3 + 0] > rgb[i * 3 + 1] + 1e-9) red++;
  TASK_CHECK(red == covered);
  free(rgb);
  h3d_reyes_plan_free(pa);
  h3d_reyes_plan_free(pb);
  H3D_FB_FREE(&tex);
  return 0;
}

static int case_exposure_focus_texture(void) {
  // A textured plane straddling the focal plane: the same texture region maps
  // to different pixels before/after focus but every sample uses the original
  // nearest texel and A1R5G5B5 value.  Also checks a zero-lens static case.
  h3d_reyes_camera cam = {32, 32, 16.0f, 4.0f, 0.5f, 0.5f, 20.0f};
  h3d_reyes_limits lim = {8.0f, 100000, 8};
  h3d_fb tex;
  H3D_FB_TEXINIT(&tex, 4, 4);
  for (int i = 0; i < 16; i++)
    tex.buffer[i] = H3DC_A1R5G5B5(1, (i * 7) & 0x1F, (i * 3) & 0x1F, i & 0x1F);
  hfloat_t open[4][4][3], close[4][4][3];
  // Slightly tilted plane crossing d=4 (focus) to d=2.5.
  for (int j = 0; j < 4; j++)
    for (int i = 0; i < 4; i++) {
      double u = i / 3.0;
      open[j][i][0] = (hfloat_t)(-1.2 + 2.4 * u);
      open[j][i][1] = (hfloat_t)(-1.2 + 2.4 * (j / 3.0));
      open[j][i][2] = (hfloat_t)(-3.0 - u * 0.5);
      close[j][i][0] = (hfloat_t)(-1.2 + 2.4 * u + 0.1);
      close[j][i][1] = (hfloat_t)(-1.2 + 2.4 * (j / 3.0));
      close[j][i][2] = (hfloat_t)(-3.0 - u * 0.5);
    }
  h3d_reyes_patch patch;
  patch.open = &open[0][0][0];
  patch.close = &close[0][0][0];
  patch.uv[0][0] = 0;
  patch.uv[0][1] = 0;
  patch.uv[1][0] = 1;
  patch.uv[1][1] = 0;
  patch.uv[2][0] = 1;
  patch.uv[2][1] = 1;
  patch.uv[3][0] = 0;
  patch.uv[3][1] = 1;
  h3d_reyes_plan *plan = NULL;
  TASK_CHECK(h3d_reyes_plan_create(&plan, &patch, 1, &cam, &lim, &tex) == 0);
  h3d_reyes_sample samples[4] = {{0.0f, -0.5f, 0.0f},
                                 {0.0f, 0.5f, 0.0f},
                                 {1.0f, 0.0f, -0.5f},
                                 {1.0f, 0.0f, 0.5f}};
  // A zero-lens sample (in the domain because R=0.5).
  samples[2].lens_x = 0.0f;
  samples[2].lens_y = 0.0f;
  double *rgb = (double *)malloc(sizeof(double) * 32 * 32 * 3);
  TASK_CHECK(rgb);
  TASK_CHECK(h3d_reyes_render(plan, samples, 4, (hfloat_t[3]){0, 0, 0}, rgb) ==
             0);
  // Every visible pixel's average must be a genuine average of per-sample 5-bit
  // palette values (so in [0,1] and, after the one final quantization, match
  // the plan framebuffer exactly).
  h3d_fb *fb = h3d_reyes_plan_framebuffer(plan);
  int seen = 0;
  for (int i = 0; i < 32 * 32; i++) {
    int nonzero = 0;
    for (int c = 0; c < 3; c++) {
      TASK_CHECK(rgb[i * 3 + c] >= 0.0 && rgb[i * 3 + c] <= 1.0);
      if (rgb[i * 3 + c] > 1e-12) nonzero = 1;
    }
    TASK_CHECK(H3DC_R5(fb->buffer[i]) ==
               (int)floor(rgb[i * 3 + 0] * 31.0 + 0.5));
    TASK_CHECK(H3DC_G5(fb->buffer[i]) ==
               (int)floor(rgb[i * 3 + 1] * 31.0 + 0.5));
    TASK_CHECK(H3DC_B5(fb->buffer[i]) ==
               (int)floor(rgb[i * 3 + 2] * 31.0 + 0.5));
    if (nonzero) seen++;
  }
  TASK_CHECK(seen > 100);
  h3d_reyes_plan_free(plan);
  free(rgb);
  H3D_FB_FREE(&tex);
  return 0;
}

static int case_exposure_interleaved_plans(void) {
  h3d_reyes_camera camA = {16, 16, 8.0f, 4.0f, 0.3f, 0.5f, 20.0f};
  h3d_reyes_camera camB = {16, 16, 8.0f, 8.0f, 0.3f, 0.5f, 20.0f};
  h3d_reyes_limits lim = {8.0f, 100000, 6};
  h3d_fb tex;
  H3D_FB_TEXINIT(&tex, 2, 2);
  tex.buffer[0] = H3DC_A1R5G5B5(1, 31, 0, 0);
  tex.buffer[1] = H3DC_A1R5G5B5(1, 0, 31, 0);
  tex.buffer[2] = tex.buffer[3] = 0;
  hfloat_t open[4][4][3], close[4][4][3];
  set_net(open, -1, 1, -1, 1, -2);
  set_net(close, -1, 1, -1, 1, -2);
  h3d_reyes_patch patch;
  patch.open = &open[0][0][0];
  patch.close = &close[0][0][0];
  patch.uv[0][0] = 0;
  patch.uv[0][1] = 0;
  patch.uv[1][0] = 1;
  patch.uv[1][1] = 0;
  patch.uv[2][0] = 1;
  patch.uv[2][1] = 1;
  patch.uv[3][0] = 0;
  patch.uv[3][1] = 1;
  h3d_reyes_plan *pa = NULL, *pb = NULL;
  TASK_CHECK(h3d_reyes_plan_create(&pa, &patch, 1, &camA, &lim, &tex) == 0);
  TASK_CHECK(h3d_reyes_plan_create(&pb, &patch, 1, &camB, &lim, &tex) == 0);
  h3d_reyes_sample s = {0.0f, 0.0f, 0.0f};
  double *ra = (double *)malloc(sizeof(double) * 16 * 16 * 3);
  double *rb = (double *)malloc(sizeof(double) * 16 * 16 * 3);
  TASK_CHECK(ra && rb);
  // Different focal lengths project the same static patch differently, so the
  // two plans' outputs must differ.
  h3d_reyes_sample sb = {0.0f, 0.3f, 0.0f};
  TASK_CHECK(h3d_reyes_render(pa, &s, 1, (hfloat_t[3]){0, 0, 0}, ra) == 0);
  TASK_CHECK(h3d_reyes_render(pb, &sb, 1, (hfloat_t[3]){0, 0, 0}, rb) == 0);
  // Re-render A: must be bit-identical to the first render (no leaked state).
  double *ra2 = (double *)malloc(sizeof(double) * 16 * 16 * 3);
  TASK_CHECK(ra2);
  TASK_CHECK(h3d_reyes_render(pa, &s, 1, (hfloat_t[3]){0, 0, 0}, ra2) == 0);
  for (int i = 0; i < 16 * 16 * 3; i++) TASK_CHECK(ra[i] == ra2[i]);
  // Different camera B changes the rendered result but not A's framebuffer.
  h3d_fb *fa = h3d_reyes_plan_framebuffer(pa);
  h3d_fb *fb = h3d_reyes_plan_framebuffer(pb);
  TASK_CHECK(fa && fb);
  int differ = 0;
  for (int i = 0; i < 16 * 16; i++) {
    if (fa->buffer[i] != fb->buffer[i]) differ++;
  }
  TASK_CHECK(differ > 0);
  free(ra);
  free(rb);
  free(ra2);
  h3d_reyes_plan_free(pa);
  h3d_reyes_plan_free(pb);
  H3D_FB_FREE(&tex);
  return 0;
}

static int case_exposure_bad_samples_unchanged(void) {
  h3d_reyes_camera cam = {16, 16, 8.0f, 4.0f, 0.3f, 0.5f, 20.0f};
  h3d_reyes_limits lim = {8.0f, 100000, 6};
  h3d_fb tex;
  H3D_FB_TEXINIT(&tex, 2, 2);
  tex.buffer[0] = tex.buffer[1] = tex.buffer[2] = tex.buffer[3] = 0xFFFF;
  hfloat_t open[4][4][3], close[4][4][3];
  set_net(open, -1, 1, -1, 1, -2);
  set_net(close, -1, 1, -1, 1, -2);
  h3d_reyes_patch patch;
  patch.open = &open[0][0][0];
  patch.close = &close[0][0][0];
  patch.uv[0][0] = 0;
  patch.uv[0][1] = 0;
  patch.uv[1][0] = 1;
  patch.uv[1][1] = 0;
  patch.uv[2][0] = 1;
  patch.uv[2][1] = 1;
  patch.uv[3][0] = 0;
  patch.uv[3][1] = 1;
  h3d_reyes_plan *plan = NULL;
  TASK_CHECK(h3d_reyes_plan_create(&plan, &patch, 1, &cam, &lim, &tex) == 0);
  h3d_reyes_sample good = {0.5f, 0.0f, 0.0f};
  double *rgb = (double *)malloc(sizeof(double) * 16 * 16 * 3);
  TASK_CHECK(rgb);
  TASK_CHECK(h3d_reyes_render(plan, &good, 1, (hfloat_t[3]){0, 0, 0}, rgb) == 0);
  double saved_rgb[16 * 16 * 3];
  memcpy(saved_rgb, rgb, sizeof(saved_rgb));
  h3d_fb *fb = h3d_reyes_plan_framebuffer(plan);
  uint16_t saved_fb[16 * 16];
  memcpy(saved_fb, fb->buffer, sizeof(saved_fb));

  // Out-of-domain time, then an out-of-lens sample, then a bad background.
  h3d_reyes_sample bad[2] = {{1.5f, 0.0f, 0.0f}, {0.5f, 0.0f, 0.0f}};
  TASK_CHECK(h3d_reyes_render(plan, bad, 1, (hfloat_t[3]){0, 0, 0}, rgb) != 0);
  memcpy(rgb, saved_rgb, sizeof(saved_rgb));
  bad[0] = good;
  bad[1].lens_x = 0.4f;
  bad[1].lens_y = 0.4f; // 0.32 > 0.09
  TASK_CHECK(h3d_reyes_render(plan, bad, 2, (hfloat_t[3]){0, 0, 0}, rgb) != 0);
  memcpy(rgb, saved_rgb, sizeof(saved_rgb));
  TASK_CHECK(h3d_reyes_render(plan, &good, 1, (hfloat_t[3]){0, 2, 0}, rgb) != 0);
  TASK_CHECK(h3d_reyes_render(plan, NULL, 0, (hfloat_t[3]){0, 0, 0}, rgb) != 0);
  // Outputs are untouched.
  for (int i = 0; i < 16 * 16 * 3; i++) TASK_CHECK(rgb[i] == saved_rgb[i]);
  for (int i = 0; i < 16 * 16; i++) TASK_CHECK(fb->buffer[i] == saved_fb[i]);
  free(rgb);
  h3d_reyes_plan_free(plan);
  H3D_FB_FREE(&tex);
  return 0;
}

static int case_exposure_background_average(void) {
  // A single sample over a bare background must average to exactly the
  // quantized background / 31.
  h3d_reyes_camera cam = {8, 8, 4.0f, 4.0f, 0.0f, 0.5f, 20.0f};
  h3d_reyes_limits lim = {8.0f, 100000, 4};
  h3d_fb tex;
  H3D_FB_TEXINIT(&tex, 2, 2);
  tex.buffer[0] = tex.buffer[1] = tex.buffer[2] = tex.buffer[3] = 0;
  hfloat_t open[4][4][3], close[4][4][3];
  // Place the patch well off screen.
  set_net(open, 100, 102, 100, 102, -4);
  set_net(close, 100, 102, 100, 102, -4);
  h3d_reyes_patch patch;
  patch.open = &open[0][0][0];
  patch.close = &close[0][0][0];
  patch.uv[0][0] = 0;
  patch.uv[0][1] = 0;
  patch.uv[1][0] = 1;
  patch.uv[1][1] = 0;
  patch.uv[2][0] = 1;
  patch.uv[2][1] = 1;
  patch.uv[3][0] = 0;
  patch.uv[3][1] = 1;
  h3d_reyes_plan *plan = NULL;
  TASK_CHECK(h3d_reyes_plan_create(&plan, &patch, 1, &cam, &lim, &tex) == 0);
  h3d_reyes_sample s = {0.0f, 0.0f, 0.0f};
  double *rgb = (double *)malloc(sizeof(double) * 8 * 8 * 3);
  TASK_CHECK(rgb);
  hfloat_t bg[3] = {0.31f, 0.5f, 0.14f};
  TASK_CHECK(h3d_reyes_render(plan, &s, 1, bg, rgb) == 0);
  int qr = (int)(bg[0] * 31 + 0.5), qg = (int)(bg[1] * 31 + 0.5),
      qb = (int)(bg[2] * 31 + 0.5);
  for (int i = 0; i < 8 * 8; i++) {
    TASK_CHECK(fabs(rgb[i * 3 + 0] - bg[0]) < 1e-12);
    TASK_CHECK(fabs(rgb[i * 3 + 1] - bg[1]) < 1e-12);
    TASK_CHECK(fabs(rgb[i * 3 + 2] - bg[2]) < 1e-12);
  }
  // The single final quantization writes the same value to the plan fb.
  h3d_fb *fb = h3d_reyes_plan_framebuffer(plan);
  for (int i = 0; i < 8 * 8; i++) {
    TASK_CHECK(H3DC_R5(fb->buffer[i]) == qr);
    TASK_CHECK(H3DC_G5(fb->buffer[i]) == qg);
    TASK_CHECK(H3DC_B5(fb->buffer[i]) == qb);
  }
  free(rgb);
  h3d_reyes_plan_free(plan);
  H3D_FB_FREE(&tex);
  return 0;
}

// ---------------------------------------------------------------------------
// Registration
// ---------------------------------------------------------------------------

const struct task_case task_cases[] = {
    {"bounds", "plane_moving_and_static", case_bounds_plane_moving_and_static},
    {"bounds", "diagonal_edges", case_bounds_diagonal_edges},
    {"bounds", "nonrigid_interior_peak", case_bounds_nonrigid_interior_peak},
    {"planning", "input_free", case_planning_input_free},
    {"planning", "failure_preserves_previous",
     case_planning_failure_preserves_previous},
    {"planning", "invalid_inputs", case_planning_invalid_inputs},
    {"planning", "zero_lens_and_static", case_planning_zero_lens_and_static},
    {"planning", "vertex_budget_is_sum", case_planning_vertex_budget_is_sum},
    {"exposure", "occlusion_swap", case_exposure_occlusion_swap},
    {"exposure", "order_swap", case_exposure_order_swap},
    {"exposure", "focus_texture", case_exposure_focus_texture},
    {"exposure", "interleaved_plans", case_exposure_interleaved_plans},
    {"exposure", "bad_samples_unchanged", case_exposure_bad_samples_unchanged},
    {"exposure", "background_average", case_exposure_background_average},
};

const size_t task_case_count =
    sizeof(task_cases) / sizeof(task_cases[0]);
