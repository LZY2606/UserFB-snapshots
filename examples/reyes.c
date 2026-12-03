#include "../haloo3d.h"
#include "../haloo3d_3d.h"
#include "../haloo3d_ex.h"
#include "../h3d_reyes.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define WIDTH 256
#define HEIGHT 192
#define FOCAL 96.0f
#define FOCUS 4.0f
#define LENS 0.6f
#define NEAR 0.5f
#define FAR 40.0f

static void fill_checker(h3d_fb *tex) {
  // Nearest-sampled A1R5G5B5 checkerboard.
  for (int y = 0; y < tex->height; y++) {
    for (int x = 0; x < tex->width; x++) {
      int on = ((x >> 2) ^ (y >> 2)) & 1;
      tex->buffer[x + y * tex->width] =
          on ? H3DC_A1R5G5B5(1, 31, 20, 6) : H3DC_A1R5G5B5(1, 6, 10, 24);
    }
  }
}

int main(void) {
  // A gently curved 4x4 control net sweeping across the shutter.
  hfloat_t open[4][4][3], close[4][4][3];
  for (int v = 0; v < 4; v++) {
    for (int u = 0; u < 4; u++) {
      double fu = u / 3.0, fv = v / 3.0;
      // Static curvature: a shallow bump in depth.
      double z = -3.6 - 0.5 * sin(3.14159265 * fu) * sin(3.14159265 * fv);
      open[v][u][0] = (hfloat_t)(-1.6 + 3.2 * fu);
      open[v][u][1] = (hfloat_t)(-1.2 + 2.4 * fv);
      open[v][u][2] = (hfloat_t)z;
      close[v][u][0] = (hfloat_t)(-1.4 + 3.2 * fu);
      close[v][u][1] = (hfloat_t)(-0.8 + 2.4 * fv);
      close[v][u][2] = (hfloat_t)(z + 0.35 * fu);
    }
  }
  h3d_reyes_patch patch;
  patch.open = &open[0][0][0];
  patch.close = &close[0][0][0];
  patch.uv[0][0] = 0.0f;
  patch.uv[0][1] = 0.0f;
  patch.uv[1][0] = 1.0f;
  patch.uv[1][1] = 0.0f;
  patch.uv[2][0] = 1.0f;
  patch.uv[2][1] = 1.0f;
  patch.uv[3][0] = 0.0f;
  patch.uv[3][1] = 1.0f;

  h3d_fb tex;
  H3D_FB_TEXINIT(&tex, 64, 64);
  fill_checker(&tex);

  h3d_reyes_camera camera = {WIDTH, HEIGHT, FOCAL, FOCUS, LENS, NEAR, FAR};
  h3d_reyes_limits limits = {10.0f, 200000, 8};

  // Plan once over the continuous shutter/lens domain; later exposures only
  // supply samples and never re-plan.
  h3d_reyes_plan *plan = NULL;
  if (h3d_reyes_plan_create(&plan, &patch, 1, &camera, &limits, &tex) != 0) {
    fprintf(stderr, "planning failed\n");
    H3D_FB_FREE(&tex);
    return 1;
  }

  double *rgb = (double *)malloc(sizeof(double) * WIDTH * HEIGHT * 3);
  if (!rgb) {
    h3d_reyes_plan_free(plan);
    H3D_FB_FREE(&tex);
    return 1;
  }

  h3d_fb *fb = h3d_reyes_plan_framebuffer(plan);
  // Pinhole reference: a single sample at the center of the shutter and lens.
  h3d_reyes_sample pinhole = {0.5f, 0.0f, 0.0f};
  hfloat_t bg[3] = {0.05f, 0.06f, 0.09f};
  if (h3d_reyes_render(plan, &pinhole, 1, bg, rgb) != 0) return 1;
  h3d_fb_writeppmfile(fb, (char *)"pinhole.ppm", h3d_fb_out_A1R5G5B5);

  // A real exposure: a handful of times and a ring of lens points.
  h3d_reyes_sample samples[16];
  int ns = 0;
  for (int ti = 0; ti < 4; ti++) {
    double t = (double)ti / 3.0;
    for (int li = 0; li < 4; li++) {
      double a = 2.0 * 3.14159265 * li / 4.0 + 0.4;
      samples[ns].time = (hfloat_t)t;
      samples[ns].lens_x = (hfloat_t)(0.8 * LENS * cos(a));
      samples[ns].lens_y = (hfloat_t)(0.8 * LENS * sin(a));
      ns++;
    }
  }
  if (h3d_reyes_render(plan, samples, ns, bg, rgb) != 0) return 1;
  h3d_fb_writeppmfile(fb, (char *)"exposure.ppm", h3d_fb_out_A1R5G5B5);

  // Text report: actual nu/nv, largest conservative upper bound, vertex count.
  FILE *report = fopen("reyes_report.txt", "w");
  if (report) {
    int nu, nv, src, nverts;
    hfloat_t max_bound;
    h3d_reyes_plan_grid(plan, 0, &nu, &nv, &src, &nverts);
    h3d_reyes_plan_max_bound(plan, &max_bound);
    fprintf(report, "patches=%d\n", h3d_reyes_plan_block_count(plan));
    fprintf(report, "nu=%d nv=%d vertices=%d\n", nu, nv, nverts);
    fprintf(report, "total_vertices=%ld\n", h3d_reyes_plan_vertex_count(plan));
    fprintf(report, "max_edge_bound=%.6f\n", (double)max_bound);
    fprintf(report, "max_edge_pixels=%.6f\n", (double)limits.max_edge_pixels);
    fclose(report);
  }

  free(rgb);
  h3d_reyes_plan_free(plan);
  H3D_FB_FREE(&tex);
  return 0;
}
