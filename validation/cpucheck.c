/* Internal aubio CPU time spent analysing the same audio at the fine hop
 * sizes 44.1k/64 and 48k/128.  Reports user+system CPU measured around the
 * aubio_tempo_do loop, averaged over several repetitions. */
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
static void run(unsigned sr, unsigned hop) {
  double seconds = 60.;
  long n; float *x = click_track(100., seconds, sr, &n);
  aubio_tempo_t *t = new_aubio_tempo("default", 2 * hop, hop, sr);
  fvec_t *in = new_fvec(hop), *out = new_fvec(2);
  double c0, c1, acc = 0.; int reps = 5;
  for (int r = 0; r < reps; r++) {
    c0 = cpu_now();
    for (long pos = 0; pos + hop <= n; pos += hop) {
      for (unsigned i = 0; i < hop; i++) in->data[i] = x[pos + i];
      aubio_tempo_do(t, in, out);
    }
    c1 = cpu_now();
    acc += c1 - c0;
  }
  printf("%u/%-4u avg aubio CPU over %.0fs audio: %.4f s  (bpm %.2f)\n",
      sr, hop, seconds, acc / reps, aubio_tempo_get_bpm(t));
  del_fvec(in); del_fvec(out); del_aubio_tempo(t); free(x);
}
int main(void) {
  run(44100, 64);
  run(48000, 128);
  aubio_cleanup();
  return 0;
}
