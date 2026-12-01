#include "../h3d_reyes.h"
#include "../haloo3d_ex.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// Generate a moving bicubic Bezier patch, plan a Reyes-style micro-grid, and
// render three images through the production plan/render entry points:
//
//   pinhole.ppm   a single pinhole sample (lens_x = lens_y = 0)
//   static.ppm    the open end only (time 0, pinhole), for comparison
//   exposure.ppm  a many-sample shutter/lens exposure
//
// A text report of the actual grid sizes and bounds is printed to stdout.

#define WIDTH 256
#define HEIGHT 256
#define FOCAL 160.0
#define FOCUS 4.0
#define LENS 0.25
#define NEAR 0.25
#define FAR 40.0
#define MAXEDGE 2
#define MAXLEVEL 9
#define TEXSIZE 16

// A checkerboard texture, alternating two saturated 5-bit colours.
static void make_checker(h3d_fb *tex) {
  H3D_FB_TEXINIT(tex, TEXSIZE, TEXSIZE);
  for (int y = 0; y < TEXSIZE; y++) {
    for (int x = 0; x < TEXSIZE; x++) {
      int on = ((x / 2) + (y / 2)) & 1;
      tex->buffer[y * TEXSIZE + x] =
          on ? H3DC_A1R5G5B5(1, 31, 18, 4) : H3DC_A1R5G5B5(1, 4, 10, 28);
    }
  }
}

// Camera-space bicubic net.  The open end is a gently curved sheet; over the
// shutter the whole sheet translates and twists about a point closer than the
// focal distance, so different parts cross the focal plane at different
// times and the worst projected edges occur inside the shutter.
static void make_patch(h3d_reyes_patch *p, h3d_fb *tex) {
  memset(p, 0, sizeof(*p));
  for (int j = 0; j < 4; j++) {
    for (int i = 0; i < 4; i++) {
      double u = i / 3.0, v = j / 3.0;
      int k = j * 4 + i;
      double x = -1.6 + 3.2 * u;
      double y = -1.3 + 2.6 * v;
      double z = -3.6 - 0.9 * u + 0.35 * v + 0.25 * sin(2.0 * u * v);
      p->open[k][0] = x;
      p->open[k][1] = y;
      p->open[k][2] = z;
      // Rotate around the camera-space point (0, 0, -4.2) and translate
      // sideways; the control points sweep a visible arc during the shutter.
      double rx = x + 0.55 * sin(1.7 * v + 0.6);
      double ry = y + 0.35 * cos(1.3 * u) + 0.45;
      double rz = z + 0.5 * u - 0.3 * v - 0.35;
      p->close[k][0] = rx;
      p->close[k][1] = ry;
      p->close[k][2] = rz;
    }
  }
  p->corners[0][0] = 0.0;
  p->corners[0][1] = 0.0;
  p->corners[1][0] = 1.0;
  p->corners[1][1] = 0.0;
  p->corners[2][0] = 1.0;
  p->corners[2][1] = 1.0;
  p->corners[3][0] = 0.0;
  p->corners[3][1] = 1.0;
  p->texture = tex;
}

static int write_result(const h3d_reyes_plan *plan, const char *path,
                        const char *label, const h3d_reyes_sample *samples,
                        int nsamples) {
  const int w = plan->camera.width;
  const int h = plan->camera.height;
  double background[3] = {0.06, 0.07, 0.10};
  double *rgb = malloc(sizeof(double) * (size_t)w * h * 3);
  h3d_fb fb;
  H3D_FB_INIT(&fb, w, h, sizeof(uint16_t));
  if (!rgb) {
    return 0;
  }
  if (!h3d_reyes_render(plan, samples, nsamples, background, &fb, rgb)) {
    free(rgb);
    H3D_FB_FREE(&fb);
    return 0;
  }
  h3d_fb_writeppmfile(&fb, (char *)path, h3d_fb_out_A1R5G5B5);
  int covered = 0;
  for (int i = 0; i < w * h; i++) {
    if (fabs(rgb[3 * i] - background[0]) > 1e-9 ||
        fabs(rgb[3 * i + 1] - background[1]) > 1e-9 ||
        fabs(rgb[3 * i + 2] - background[2]) > 1e-9) {
      covered++;
    }
  }
  printf("%s: samples=%d covered_pixels=%d\n", label, nsamples, covered);
  free(rgb);
  H3D_FB_FREE(&fb);
  return 1;
}

int main(void) {
  // Note: the texture must outlive the plan, so every framebuffer allocated
  // for the output images is fully initialised by H3D_FB_INIT.
  h3d_fb tex;
  make_checker(&tex);

  h3d_reyes_patch patch;
  make_patch(&patch, &tex);

  h3d_reyes_camera cam;
  cam.width = WIDTH;
  cam.height = HEIGHT;
  cam.focal_pixels = FOCAL;
  cam.focus_distance = FOCUS;
  cam.lens_radius = LENS;
  cam.near_distance = NEAR;
  cam.far_distance = FAR;

  h3d_reyes_limits limits;
  limits.max_edge_pixels = MAXEDGE;
  limits.max_vertices = 200000;
  limits.max_level = MAXLEVEL;

  h3d_reyes_plan *plan = h3d_reyes_plan_create(&patch, 1, &cam, &limits);
  if (!plan) {
    fprintf(stderr, "Planning failed for %dx%d, max edge %d, level %d\n",
            WIDTH, HEIGHT, MAXEDGE, MAXLEVEL);
    H3D_FB_FREE(&tex);
    return 1;
  }

  printf("REYES REPORT\n");
  printf("image %dx%d focal=%g focus=%g lens=%g near=%g far=%g\n", WIDTH,
         HEIGHT, FOCAL, FOCUS, LENS, NEAR, FAR);
  int total_vertices = h3d_reyes_plan_num_vertices(plan);
  for (int b = 0; b < plan->num_blocks; b++) {
    const h3d_reyes_block *blk = &plan->blocks[b];
    printf("block %d: nu=%d nv=%d parameter_vertices=%d cells=%d\n", b, blk->nu,
           blk->nv, (blk->nu + 1) * (blk->nv + 1), blk->nu * blk->nv);
  }
  printf("total_vertices=%d total_edges=%d max_upper_bound=%.9f "
         "max_edge_pixels=%d\n",
         total_vertices, h3d_reyes_plan_num_edges(plan),
         h3d_reyes_plan_max_upper_bound(plan), MAXEDGE);

  // Pinhole preview: one sample in the middle of the shutter, centre of lens.
  h3d_reyes_sample pinhole = {0.5, 0.0, 0.0};
  int ok = write_result(plan, "pinhole.ppm", "pinhole", &pinhole, 1);
  if (ok) {
    ok = write_result(plan, "static.ppm", "static",
                      &(h3d_reyes_sample){0.0, 0.0, 0.0}, 1);
  }
  if (!ok) {
    h3d_reyes_plan_free(plan);
    H3D_FB_FREE(&tex);
    return 1;
  }

  // Exposure: a 5x5 shutter/lens grid, all samples inside the disk.
  enum { NT = 5, NL = 5 };
  h3d_reyes_sample samples[NT * NL * NL];
  int nsamples = 0;
  for (int it = 0; it < NT; it++) {
    double t = (NT == 1) ? 0.5 : (double)it / (NT - 1);
    for (int ir = 0; ir < NL; ir++) {
      for (int ia = 0; ia < NL; ia++) {
        double lx = LENS * (2.0 * ir / (NL - 1) - 1.0);
        double ly = LENS * (2.0 * ia / (NL - 1) - 1.0);
        if (lx * lx + ly * ly > LENS * LENS) {
          continue;
        }
        samples[nsamples].time = t;
        samples[nsamples].lens_x = lx;
        samples[nsamples].lens_y = ly;
        nsamples++;
      }
    }
  }
  ok = write_result(plan, "exposure.ppm", "exposure", samples, nsamples);
  if (!ok) {
    h3d_reyes_plan_free(plan);
    H3D_FB_FREE(&tex);
    return 1;
  }
  printf("exposure_samples=%d\n", nsamples);

  h3d_reyes_plan_free(plan);
  H3D_FB_FREE(&tex);
  return 0;
}
