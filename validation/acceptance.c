/* Full acceptance check for the reworked tempo tracking, driven through the
 * public aubio_tempo API.  Covers click tracks, plain drum loops and drum
 * loops with eighth-note hi-hat subdivisions across the required
 * samplerate/hop combinations. */
#include <aubio.h>
#include <stdio.h>
#include <stdlib.h>
#include <math.h>

static float *click_track(double bpm, double seconds, unsigned sr, long *len) {
  long n = (long)(seconds * sr), i;
  double period = 60.0 * sr / bpm;
  unsigned rs = 12345;
  float *x = malloc(sizeof(float) * n);
  for (i = 0; i < n; i++) {
    double ph = fmod((double)i, period), v = 0.;
    if (ph < 0.01 * sr)
      v = exp(-ph / (0.002 * sr)) * sin(2 * M_PI * 1000. * ph / sr);
    rs = rs * 1103515245u + 12345u;
    v += 0.001 * ((rs >> 16) / 32768.0 - 1.);
    x[i] = (float)v;
  }
  *len = n;
  return x;
}
static float *drum_track(double bpm, double seconds, unsigned sr, long *len) {
  long n = (long)(seconds * sr), i;
  double period = 60.0 * sr / bpm;
  unsigned rs = 12345;
  float *x = calloc(n, sizeof(float));
  for (i = 0; i < n; i++) {
    double ph = fmod((double)i, period);
    if (ph < 0.05 * sr) {
      rs = rs * 1103515245u + 12345u;
      double nz = (rs >> 16) / 32768.0 - 1.;
      x[i] = (float)(0.6 * exp(-ph / (0.004 * sr)) * nz
          + 0.8 * exp(-ph / (0.01 * sr)) * sin(2 * M_PI * 80. * ph / sr));
    }
    rs = rs * 1103515245u + 12345u;
    x[i] += 0.0005f * ((rs >> 16) / 32768.0f - 1.f);
  }
  *len = n;
  return x;
}
static float *hat_track(double bpm, double seconds, unsigned sr, long *len) {
  long n = (long)(seconds * sr), i;
  double period = 60.0 * sr / bpm;
  unsigned rs = 777;
  float *x = calloc(n, sizeof(float));
  for (i = 0; i < n; i++) {
    double t = (double)i / sr;
    double phb = fmod((double)i, period);
    double phh = fmod((double)i, period / 2.);
    if (phb < 0.05 * sr) {
      rs = rs * 1103515245u + 12345u;
      double nz = (rs >> 16) / 32768.0 - 1.;
      x[i] += (float)(0.7 * exp(-phb / (0.004 * sr)) * nz
          + 0.9 * exp(-phb / (0.01 * sr)) * sin(2 * M_PI * 80. * phb / sr));
    }
    if (phh < 0.02 * sr) {
      rs = rs * 1103515245u + 12345u;
      double nz = (rs >> 16) / 32768.0 - 1.;
      x[i] += (float)(0.5 * exp(-phh / (0.0015 * sr)) * nz);
    }
    rs = rs * 1103515245u + 12345u;
    x[i] += (float)(0.002 * ((rs >> 16) / 32768.0 - 1.) + 0.0008 * sin(2 * M_PI * 55. * t));
  }
  *len = n;
  return x;
}

static int dcmp(const void *a, const void *b) {
  double x = *(const double *)a, y = *(const double *)b;
  return (x > y) - (x < y);
}

typedef struct {
  double bpm_mean;     /* mean reading after 15 s */
  double spread_ms;    /* p95 - p5 beat offset after 15 s */
  double med_ms;       /* median beat offset */
  int count;           /* beats in (15 s, 30 s] */
} result_t;

static void run(int kind, double bpm, unsigned sr, unsigned hop, result_t *r) {
  long n;
  float *x = kind == 0 ? click_track(bpm, 30., sr, &n)
          : kind == 1 ? drum_track(bpm, 30., sr, &n)
                      : hat_track(bpm, 30., sr, &n);
  aubio_tempo_t *t = new_aubio_tempo("default", 2 * hop, hop, sr);
  fvec_t *in = new_fvec(hop), *out = new_fvec(2);
  double period = 60.0 * sr / bpm;
  double *err = malloc(sizeof(double) * 256);
  int nb = 0;
  double bpm_acc = 0.; uint_t bpm_n = 0;
  for (long pos = 0; pos + hop <= n; pos += hop) {
    for (unsigned i = 0; i < hop; i++) in->data[i] = x[pos + i];
    aubio_tempo_do(t, in, out);
    if ((pos + hop) / (double)sr > 15.) { bpm_acc += aubio_tempo_get_bpm(t); bpm_n++; }
    if (out->data[0] != 0) {
      double tb = aubio_tempo_get_last(t);
      if (tb > 15. * sr && tb <= 30. * sr) {
        double kk = floor(tb / period + 0.5);
        err[nb++] = (tb - kk * period) * 1000. / sr;
      }
    }
  }
  qsort(err, nb, sizeof(double), dcmp);
  r->bpm_mean = bpm_n ? bpm_acc / bpm_n : 0.;
  r->spread_ms = nb ? err[(int)(0.95 * (nb - 1))] - err[(int)(0.05 * nb)] : 0.;
  r->med_ms = nb ? err[nb / 2] : 0.;
  r->count = nb;
  free(err);
  del_fvec(in); del_fvec(out); del_aubio_tempo(t); free(x);
}

int main(void) {
  const double tempos[] = {70., 78.125, 86.25, 94.375, 102.5, 110.625,
                           118.75, 126.875, 135.};
  const unsigned nt = sizeof(tempos) / sizeof(tempos[0]);
  const struct { unsigned sr, hop; } cfgs[] = {
    {44100, 512}, {44100, 256}, {48000, 512}, {22050, 256}, {96000, 512},
    {44100, 64}, {48000, 128}};
  const unsigned nc = sizeof(cfgs) / sizeof(cfgs[0]);
  const char *kname[] = {"click", "drum ", "hat  "};
  int fails = 0;
  double worst_bpm = 0., worst_spread = 0., worst_x = 0.;
  int worst_count = 0;
  for (int kind = 0; kind < 3; kind++) {
    for (unsigned ci = 0; ci < nc; ci++) {
      for (unsigned ti = 0; ti < nt; ti++) {
        result_t r;
        run(kind, tempos[ti], cfgs[ci].sr, cfgs[ci].hop, &r);
        double e = 100. * fabs(r.bpm_mean - tempos[ti]) / tempos[ti];
        int expected = (int)(tempos[ti] / 60. * 15. + 0.5);
        int cd = abs(r.count - expected);
        if (e > worst_bpm) worst_bpm = e;
        if (r.spread_ms > worst_spread) worst_spread = r.spread_ms;
        if (cd > worst_count) worst_count = cd;
        int main_cfg = ci < 5;
        if (main_cfg && !(e <= 0.4 && r.spread_ms <= 20. && cd <= 2)) {
          fails++;
          printf("FAIL %s %u/%-4u %7.3f -> %8.3f (%+.3f%%) spread %6.2f ms med %+7.2f count %d vs %d\n",
              kname[kind], cfgs[ci].sr, cfgs[ci].hop, tempos[ti], r.bpm_mean,
              (r.bpm_mean - tempos[ti]) / tempos[ti] * 100., r.spread_ms,
              r.med_ms, r.count, expected);
        }
      }
    }
  }
  /* cross-config consistency over the five required configurations */
  for (int kind = 0; kind < 3; kind++) {
    for (unsigned ti = 0; ti < nt; ti++) {
      double mn = 1e9, mx = -1e9;
      for (unsigned ci = 0; ci < 5; ci++) {
        result_t r;
        run(kind, tempos[ti], cfgs[ci].sr, cfgs[ci].hop, &r);
        if (r.bpm_mean < mn) mn = r.bpm_mean;
        if (r.bpm_mean > mx) mx = r.bpm_mean;
      }
      double x = 100. * (mx - mn) / tempos[ti];
      if (x > worst_x) worst_x = x;
      if (x > 0.4) {
        fails++;
        printf("FAIL cross-config %s %.3f spread %.3f%%\n", kname[kind], tempos[ti], x);
      }
    }
  }
  printf("SUMMARY worst bpm err %.3f%% | worst p5-p95 %.2f ms | worst count diff %d | worst cross-config %.3f%% | fails %d\n",
      worst_bpm, worst_spread, worst_count, worst_x, fails);
  aubio_cleanup();
  return fails ? 1 : 0;
}
