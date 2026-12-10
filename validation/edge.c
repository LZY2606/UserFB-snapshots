#include <aubio.h>
#include <stdio.h>
#include <math.h>
#include <assert.h>

static unsigned npot(unsigned a) {
  unsigned p = 1;
  while (p < a) p <<= 1;
  return p;
}

static void drive(aubio_tempo_t *t, unsigned hop, unsigned blocks, int with_click) {
  fvec_t *in = new_fvec(hop), *out = new_fvec(4);
  for (unsigned b = 0; b < blocks; b++) {
    for (unsigned i = 0; i < hop; i++)
      in->data[i] = with_click && (b % 8 == 0) ? 0.8f * sinf(2 * 3.14159f * 1000 * i / hop) : 0.f;
    aubio_tempo_do(t, in, out);
  }
  del_fvec(in); del_fvec(out);
}

int main(void) {
  /* 1. tiny / degenerate configurations must not crash or read OOB */
  struct { unsigned win, hop, sr; } cfgs[] = {
    {2048, 2048, 500}, {4, 4, 8000}, {8, 8, 22050}, {1024, 256, 44100},
    {4096, 1024, 96000}, {16, 16, 1000}};
  for (unsigned c = 0; c < sizeof(cfgs) / sizeof(cfgs[0]); c++) {
    aubio_tempo_t *t = new_aubio_tempo("default", cfgs[c].win, cfgs[c].hop, cfgs[c].sr);
    assert(t);
    drive(t, cfgs[c].hop, 300, 1);
    printf("cfg %u/%u/%u ok, bpm %.3f confidence %.4f\n",
        cfgs[c].sr, cfgs[c].hop, cfgs[c].win,
        aubio_tempo_get_bpm(t), aubio_tempo_get_confidence(t));
    del_aubio_tempo(t);
  }

  /* 2. direct beattracking use: output indices stay inside the buffer */
  for (unsigned c = 0; c < sizeof(cfgs) / sizeof(cfgs[0]); c++) {
    unsigned winlen = npot((unsigned)(5.8 * cfgs[c].sr / cfgs[c].hop));
    if (winlen < 4) winlen = 4;
    unsigned step = winlen / 4;
    aubio_beattracking_t *bt = new_aubio_beattracking(winlen, cfgs[c].hop, cfgs[c].sr);
    assert(bt);
    fvec_t *df = new_fvec(winlen), *out = new_fvec(step);
    for (unsigned b = 0; b < 60; b++) {
      fvec_zeros(df);
      for (unsigned j = (b % 3 == 0) ? 0 : 1; j < winlen; j += 7) df->data[j] = 1.f;
      aubio_beattracking_do(bt, df, out);
      uint_t cnt = (uint_t) out->data[0];
      /* buffer has length step: count occupies slot 0, beats slots 1..cnt-1 */
      assert(cnt <= step);
      for (uint_t i = 1; i < cnt; i++) assert(out->data[i] >= 0. && out->data[i] <= (smpl_t)step);
    }
    del_fvec(df); del_fvec(out); del_aubio_beattracking(bt);
  }
  printf("direct beattracking output bounds ok\n");

  /* 3. silence then a steady click must lock onto the right tempo */
  unsigned sr = 44100, hop = 512;
  aubio_tempo_t *t = new_aubio_tempo("default", 2 * hop, hop, sr);
  fvec_t *in = new_fvec(hop), *out = new_fvec(4);
  double bpm = 110., period = 60. * sr / bpm;
  long total = (long)(30. * sr);
  for (long pos = 0; pos + hop <= total; pos += hop) {
    for (unsigned i = 0; i < hop; i++) {
      double ph = fmod((double)(pos + i), period);
      in->data[i] = (ph < 0.01 * sr) ? (smpl_t)(0.7 * exp(-ph / (0.002 * sr))) : 0.f;
    }
    aubio_tempo_do(t, in, out);
  }
  double got = aubio_tempo_get_bpm(t);
  double err = 100. * fabs(got - bpm) / bpm;
  printf("post-silence lock: %.3f vs %.3f bpm (%.3f%%)\n", got, bpm, err);
  assert(err < 0.4);
  del_fvec(in); del_fvec(out); del_aubio_tempo(t);

  /* 4. getters sanity on a fresh object */
  aubio_beattracking_t *bt2 = new_aubio_beattracking(1024, 256, 44100);
  assert(aubio_beattracking_get_bpm(bt2) == 0.);
  assert(aubio_beattracking_get_period(bt2) == 0.);
  assert(aubio_beattracking_get_period_s(bt2) == 0.);
  assert(aubio_beattracking_get_confidence(bt2) == 0.);
  del_aubio_beattracking(bt2);
  printf("zero-state getters ok\n");

  aubio_cleanup();
  printf("ALL EDGE TESTS PASSED\n");
  return 0;
}
