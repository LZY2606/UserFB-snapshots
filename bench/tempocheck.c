/* Click-track tempo check: synthesizes metronome tracks at known tempos,
 * runs aubio_tempo over them and reports the BPM reading, the beat timing
 * spread and the CPU time spent inside aubio. */
#include <aubio.h>
#include <stdio.h>
#include <stdlib.h>
#include <math.h>
#include <sys/resource.h>

static double cpu_now(void) {
  struct rusage ru; getrusage(RUSAGE_SELF, &ru);
  return ru.ru_utime.tv_sec + ru.ru_utime.tv_usec * 1e-6
       + ru.ru_stime.tv_sec + ru.ru_stime.tv_usec * 1e-6;
}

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


static int dcmp(const void *a, const void *b) {
  double x = *(const double *)a, y = *(const double *)b;
  return (x > y) - (x < y);
}

static void run(double bpm, double seconds, unsigned sr, unsigned hop) {
  long n, pos;
  int i, nb = 0;
  float *x = click_track(bpm, seconds, sr, &n);
  aubio_tempo_t *t = new_aubio_tempo("default", 2 * hop, hop, sr);
  fvec_t *in = new_fvec(hop), *out = new_fvec(2);
  double period = 60.0 * sr / bpm, c0, c1, lo, hi;
  double *err = malloc(sizeof(double) * (size_t)(seconds * bpm / 60. + 16));
  c0 = cpu_now();
  for (pos = 0; pos + hop <= n; pos += hop) {
    for (i = 0; i < (int)hop; i++) in->data[i] = x[pos + i];
    aubio_tempo_do(t, in, out);
    if (out->data[0] != 0) {
      double tb = aubio_tempo_get_last(t);
      if (tb > 10. * sr) {
        double k = floor(tb / period + 0.5);
        err[nb++] = (tb - k * period) * 1000. / sr;
      }
    }
  }
  c1 = cpu_now();
  qsort(err, nb, sizeof(double), dcmp);
  lo = nb ? err[(int)(0.05 * nb)] : 0; hi = nb ? err[(int)(0.95 * (nb - 1))] : 0;
  printf("%6u/%-4u %7.2f bpm  ->  %8.3f bpm (%+6.2f%%)  beat offset p5..p95 %7.1f..%6.1f ms  cpu %.2fs\n",
      sr, hop, bpm, aubio_tempo_get_bpm(t),
      100. * (aubio_tempo_get_bpm(t) - bpm) / bpm, lo, hi, c1 - c0);
  del_fvec(in); del_fvec(out); del_aubio_tempo(t); free(x); free(err);
}

int main(void) {
  const double tempos[] = { 72.5, 97.3, 127.3, 156.7 };
  unsigned k;
  for (k = 0; k < 4; k++) run(tempos[k], 60., 44100, 512);
  for (k = 0; k < 4; k++) run(tempos[k], 60., 44100, 256);
  for (k = 0; k < 4; k++) run(tempos[k], 60., 48000, 512);
  run(127.3, 120., 96000, 256);
  aubio_cleanup();
  return 0;
}
