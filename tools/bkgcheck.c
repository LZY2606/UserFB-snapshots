/* Background sanity check on synthetic detector frames.
 *
 * Builds deterministic frames that look like raw CCD readouts (sky level,
 * read noise, a sprinkling of faint stars, values written out as integer
 * ADU) and runs sep_background() on them.
 *
 *   ./bkgcheck              run the default checks
 *   ./bkgcheck pedestal     only the pedestal check
 *   ./bkgcheck mask         only the masked-frame timing
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>

#include "sep.h"

static unsigned long long rng = 0x9e3779b97f4a7c15ULL;
static double urand(void) {
  rng = rng * 6364136223846793005ULL + 1442695040888963407ULL;
  return ((rng >> 11) + 0.5) / 9007199254740992.0;
}
static double nrand(void) {
  double u1 = urand(), u2 = urand();
  return sqrt(-2.0 * log(u1)) * cos(2.0 * M_PI * u2);
}

static double cpu_seconds(void) {
  struct rusage ru;
  getrusage(RUSAGE_SELF, &ru);
  return ru.ru_utime.tv_sec + ru.ru_utime.tv_usec * 1e-6 + ru.ru_stime.tv_sec
         + ru.ru_stime.tv_usec * 1e-6;
}

/* sky + noise + stars, kept as double so the same scene can be written
 * out in several ways */
static double * make_scene(int w, int h, double sky, double noise, int nstars) {
  double * img = malloc(sizeof(double) * (size_t)w * h);
  int i, x, y;
  for (i = 0; i < w * h; i++) {
    img[i] = sky + noise * nrand();
  }
  for (i = 0; i < nstars; i++) {
    double cx = urand() * w, cy = urand() * h;
    double flux = 20.0 * noise * pow(urand(), -0.8);
    double s = 1.2 + urand();
    int r = (int)(4 * s) + 1;
    for (y = (int)cy - r; y <= (int)cy + r; y++) {
      for (x = (int)cx - r; x <= (int)cx + r; x++) {
        if (x < 0 || y < 0 || x >= w || y >= h) {
          continue;
        }
        double d2 = (x - cx) * (x - cx) + (y - cy) * (y - cy);
        img[(size_t)y * w + x] += flux / (2 * M_PI * s * s) * exp(-0.5 * d2 / (s * s));
      }
    }
  }
  return img;
}

static int run_bkg(
    const void * data, int dtype, const void * mask, int w, int h, int bw,
    double * global, double * rms, double * mapmean, double * cpu
) {
  sep_image im;
  sep_bkg * bkg = NULL;
  float * map;
  double t0, s = 0.0;
  int status;
  size_t i;

  memset(&im, 0, sizeof(im));
  im.data = data;
  im.dtype = dtype;
  im.w = w;
  im.h = h;
  im.noise_type = SEP_NOISE_NONE;
  if (mask) {
    im.mask = mask;
    im.mdtype = SEP_TBYTE;
    im.maskthresh = 0.0;
  }
  t0 = cpu_seconds();
  status = sep_background(&im, bw, bw, 3, 3, 0.0, &bkg);
  if (cpu) {
    *cpu = cpu_seconds() - t0;
  }
  if (status != 0) {
    char msg[128];
    sep_get_errmsg(status, msg);
    fprintf(stderr, "sep_background failed: %s\n", msg);
    return status;
  }
  *global = sep_bkg_global(bkg);
  *rms = sep_bkg_globalrms(bkg);
  map = malloc(sizeof(float) * (size_t)w * h);
  sep_bkg_array(bkg, map, SEP_TFLOAT);
  for (i = 0; i < (size_t)w * h; i++) {
    s += map[i];
  }
  *mapmean = s / ((double)w * h);
  free(map);
  sep_bkg_free(bkg);
  return 0;
}

static void pedestal_check(void) {
  const int w = 1024, h = 1024, bw = 64;
  const double sky = 1000.0, noise = 3.0;
  const double pedestals[] = {0.0, 0.25, 0.5, 0.75, 1.0};
  double * scene = make_scene(w, h, sky, noise, 400);
  int * adu = malloc(sizeof(int) * w * h);
  double g0 = 0, r0 = 0, m0 = 0;
  size_t i, k;

  printf("== pedestal: raw ADU frame %dx%d, sky %.0f ADU, read noise %.1f ADU, box %d\n",
         w, h, sky, noise, bw);
  printf("   pedestal   global      d(global)   map mean    d(map)      globalrms\n");
  for (k = 0; k < sizeof(pedestals) / sizeof(pedestals[0]); k++) {
    double g, r, m;
    for (i = 0; i < (size_t)w * h; i++) {
      adu[i] = (int)floor(scene[i] + pedestals[k] + 0.5);
    }
    run_bkg(adu, SEP_TINT, NULL, w, h, bw, &g, &r, &m, NULL);
    if (k == 0) {
      g0 = g;
      r0 = r;
      m0 = m;
    }
    printf("   %+6.2f   %10.4f  %+9.4f   %10.4f  %+9.4f   %8.4f\n", pedestals[k], g,
           g - g0, m, m - m0, r);
  }
  (void)r0;
  printf("   (each row is the same exposure read out with an extra pedestal)\n");
  free(adu);
  free(scene);
}

static void mask_check(void) {
  const int w = 4096, h = 4096, bw = 16;
  const double sky = 1000.0, noise = 3.0;
  double * scene = make_scene(w, h, sky, noise, 6000);
  int * adu = malloc(sizeof(int) * w * h);
  unsigned char * mask = calloc((size_t)w * h, 1);
  double g, r, m, cpu0, cpu1;
  int x, y;
  size_t i;

  for (i = 0; i < (size_t)w * h; i++) {
    adu[i] = (int)floor(scene[i] + 0.5);
  }
  /* dead amplifier in the lower-left quadrant, plus a bad column block */
  for (y = 0; y < h / 2; y++) {
    for (x = 0; x < w / 2; x++) {
      mask[(size_t)y * w + x] = 1;
    }
  }
  for (y = 0; y < h; y++) {
    for (x = 3000; x < 3080; x++) {
      mask[(size_t)y * w + x] = 1;
    }
  }
  printf("== mask: %dx%d, box %d, dead quadrant + bad column block masked\n", w, h, bw);
  run_bkg(adu, SEP_TINT, NULL, w, h, bw, &g, &r, &m, &cpu0);
  printf("   no mask : global %.4f rms %.4f  cpu %.3f s\n", g, r, cpu0);
  run_bkg(adu, SEP_TINT, mask, w, h, bw, &g, &r, &m, &cpu1);
  printf("   masked  : global %.4f rms %.4f  cpu %.3f s  (%.1fx)\n", g, r, cpu1,
         cpu1 / (cpu0 > 0 ? cpu0 : 1e-9));
  free(mask);
  free(adu);
  free(scene);
}

int main(int argc, char ** argv) {
  const char * which = argc > 1 ? argv[1] : "all";
  if (!strcmp(which, "all") || !strcmp(which, "pedestal")) {
    pedestal_check();
  }
  if (!strcmp(which, "all") || !strcmp(which, "mask")) {
    mask_check();
  }
  return 0;
}
