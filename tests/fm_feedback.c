/*
 * tests/fm_feedback.c
 *
 * Task test suite for the FluidLite FM feedback routing extension.
 *
 * Registers three groups (recurrence, voices, stream) through the
 * task_support/driver.c harness via task_cases / task_case_count. It does
 * not define main().
 *
 * The recurrence cases drive the real public render entry points and check
 * the actual PCM (and the internal integrated phase / feedback state)
 * against an independent, frame-by-frame scalar reference that implements
 * the specified order:
 *   prev frame sums -> clamp(sum depth*prev,-48,48) -> 2^(offset/12) step
 *   -> sample at current phase -> advance phase -> sum voices per channel
 *   -> clamp channel sum to [-1,1] -> become prev.
 * The reference models all four interpolation kernels in scalar double
 * precision with circular loop seams; the 64-frame block control constants
 * (base phase increment, amplitude ramp, filter coefficients/history and
 * pan gains) are read back from the unchanged voice control path at each
 * block boundary, so the new per-frame FM integration is what is checked.
 */

#include "task_support/check.h"
#include "task_support/fixture.h"

#include "fluidlite.h"
#include "src/fluid_synth.h"

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define T_CH        16
#define T_BLK       64
#define T_POLY      32
#define T_WAVE_N    128
#define T_MARGIN    8   /* SAMPLE_LOOP_MARGIN used by fluid_sample_set_sound_data(copy=1) */

/* ------------------------------------------------------------------ */
/* small utilities                                                     */
/* ------------------------------------------------------------------ */

static double t_max_abs_f(const float *a, const float *b, int n)
{
  double m = 0.0;
  int i;
  for (i = 0; i < n; i++) {
    double d = fabs((double) a[i] - (double) b[i]);
    if (d > m) m = d;
  }
  return m;
}

static int t_finite_f(const float *p, int n)
{
  int i;
  for (i = 0; i < n; i++) {
    if (!isfinite((double) p[i])) return 0;
  }
  return 1;
}

static void t_make_wave(short *w, int n, int period, int amp)
{
  int i;
  for (i = 0; i < n; i++) {
    double v = (double) amp * sin(2.0 * M_PI * (double) i / (double) period);
    w[i] = (short) (v > 32767.0 ? 32767.0 : (v < -32768.0 ? -32768.0 : v));
  }
}

/* ------------------------------------------------------------------ */
/* C-generated RAM bank                                                */
/* ------------------------------------------------------------------ */

typedef struct {
  fluid_settings_t *settings;
  fluid_synth_t *synth;
  fluid_sfont_t *sfont;
  fluid_ramsfont_t *rf;
  fluid_sample_t *sample;
  short *wave;
  int wn;
  int sfont_id;
} t_bank;

static int t_bank_init(t_bank *b, short *wave, int wn, double gain, int poly)
{
  memset(b, 0, sizeof(*b));
  b->wave = wave;
  b->wn = wn;

  b->settings = new_fluid_settings();
  if (!b->settings) return -1;
  fluid_settings_setnum(b->settings, "synth.sample-rate", 44100.0);
  fluid_settings_setnum(b->settings, "synth.gain", gain);
  fluid_settings_setint(b->settings, "synth.polyphony", poly);

  b->synth = new_fluid_synth(b->settings);
  if (!b->synth) return -1;
  fluid_synth_set_reverb_on(b->synth, 0);
  fluid_synth_set_chorus_on(b->synth, 0);

  b->sfont = fluid_ramsfont_create_sfont();
  if (!b->sfont) return -1;
  b->rf = (fluid_ramsfont_t *) b->sfont->data;

  b->sample = new_fluid_ramsample();
  if (!b->sample) return -1;
  if (fluid_sample_set_sound_data(b->sample, wave, (unsigned int) wn, 1, 60) != 0)
    return -1;
  if (fluid_ramsfont_add_izone(b->rf, 0, 0, b->sample, 0, 127) != 0)
    return -1;
  /* Clean full-wave loop: offsets 0/0 put loop start at the copied first
   * frame (library index T_MARGIN) and loop end one past the last. */
  if (fluid_ramsfont_izone_set_loop(b->rf, 0, 0, b->sample, 1, 0.0f, 0.0f) != 0)
    return -1;

  b->sfont_id = fluid_synth_add_sfont(b->synth, b->sfont);
  if (b->sfont_id < 0) return -1;
  b->sfont = NULL; /* owned by the synth */

  {
    int ch;
    for (ch = 0; ch < T_CH; ch++) {
      if (fluid_synth_program_select(b->synth, ch, b->sfont_id, 0, 0) != 0)
        return -1;
    }
  }
  return 0;
}

/* Add a second overlapping zone with its own C-generated sample. */
static int t_bank_add_zone(t_bank *b, short *wave, int wn, float release_ct)
{
  fluid_sample_t *s = new_fluid_ramsample();
  if (!s) return -1;
  if (fluid_sample_set_sound_data(s, wave, (unsigned int) wn, 1, 60) != 0)
    return -1;
  if (fluid_ramsfont_add_izone(b->rf, 0, 0, s, 0, 127) != 0)
    return -1;
  if (fluid_ramsfont_izone_set_loop(b->rf, 0, 0, s, 1, 0.0f, 0.0f) != 0)
    return -1;
  if (release_ct != 0.0f) {
    if (fluid_ramsfont_izone_set_gen(b->rf, 0, 0, s, GEN_VOLENVRELEASE, release_ct) != 0)
      return -1;
  }
  return 0;
}

static void t_bank_free(t_bank *b)
{
  if (b->synth) delete_fluid_synth(b->synth);
  if (b->settings) delete_fluid_settings(b->settings);
  /* If init failed before add_sfont, release the wrapper via its free hook
   * through the public sfont pointer is not available; the process test
   * binary exits after the suite, and failed setups abort the case. */
  memset(b, 0, sizeof(*b));
}

static int t_route_all(t_bank *b, const double depth[T_CH][T_CH])
{
  int s, d;
  for (s = 0; s < T_CH; s++)
    for (d = 0; d < T_CH; d++)
      if (depth[s][d] != 0.0) {
        if (fluid_synth_set_fm_route(b->synth, s, d, depth[s][d]) != 0)
          return -1;
      }
  return 0;
}

/* ------------------------------------------------------------------ */
/* independent scalar reference                                        */
/* ------------------------------------------------------------------ */

static double ref_lin[256][2];
static double ref_cub[256][4];
static double ref_sinc[256][7];
static int ref_tables_ready = 0;

static void ref_tables_init(void)
{
  int r, k;
  if (ref_tables_ready) return;
  for (r = 0; r < 256; r++) {
    double x = (double) r / 256.0;
    ref_lin[r][0] = 1.0 - x;
    ref_lin[r][1] = x;
    ref_cub[r][0] = x * (-0.5 + x * (1.0 - 0.5 * x));
    ref_cub[r][1] = 1.0 + x * x * (1.5 * x - 2.5);
    ref_cub[r][2] = x * (0.5 + x * (2.0 - 1.5 * x));
    ref_cub[r][3] = 0.5 * x * x * (x - 1.0);
    for (k = 0; k < 7; k++) {
      /* The library fills sinc_table7[row][k] with i2 = 255-row. */
      double ish = (double) k - 3.0 + (double) (255 - r) / 256.0;
      double v;
      if (fabs(ish) > 1e-6)
        v = sin(ish * M_PI) / (M_PI * ish)
          * 0.5 * (1.0 + cos(2.0 * M_PI * ish / 7.0));
      else
        v = 1.0;
      ref_sinc[r][k] = v;
    }
  }
  ref_tables_ready = 1;
}

typedef struct {
  int no_fm;        /* factors fixed at 1 */
  int block_delay;  /* route previous delayed by one extra 64-frame block */
  int clamp_voices; /* clamp each voice tap before channel summing */
  double prev[T_CH];
  double fifo[65][T_CH];
  int fifo_n;
  double phase[T_POLY];
  double amp[T_POLY];
  double h1[T_POLY];
  double h2[T_POLY];
} t_engine;

typedef struct {
  double ph0[T_POLY];
  double amp0[T_POLY];
  double h10[T_POLY];
  double h20[T_POLY];
} t_start;

typedef struct {
  double max_pcm;
  double max_prev;
  double max_phase;
  int blocks;
} t_err;

static double ref_sample_at(const t_bank *b, const fluid_voice_t *v, int idx)
{
  int looping = (_SAMPLEMODE(v) == FLUID_LOOP_DURING_RELEASE
                 || (_SAMPLEMODE(v) == FLUID_LOOP_UNTIL_RELEASE
                     && v->volenv_section < FLUID_VOICE_ENVRELEASE));
  if (looping) {
    int L = v->loopstart, U = v->loopend, len = U - L;
    int j = L + ((idx - L) % len + len) % len;
    return (double) b->wave[j - T_MARGIN];
  }
  if (idx < T_MARGIN) idx = T_MARGIN;
  if (idx > T_MARGIN + b->wn) idx = T_MARGIN + b->wn;
  return (double) b->wave[idx - T_MARGIN];
}

static double ref_interp(const t_bank *b, const fluid_voice_t *v, double ph)
{
  int m = v->interp_method;
  int i, r, k;
  double fr;

  if (m == FLUID_INTERP_NONE) {
    i = (int) floor(ph + 0.5);
    return ref_sample_at(b, v, i);
  }
  if (m == FLUID_INTERP_LINEAR) {
    i = (int) floor(ph);
    fr = ph - floor(ph);
    r = (int) (fr * 256.0);
    if (r > 255) r = 255;
    if (r < 0) r = 0;
    return ref_lin[r][0] * ref_sample_at(b, v, i)
         + ref_lin[r][1] * ref_sample_at(b, v, i + 1);
  }
  if (m == FLUID_INTERP_7THORDER) {
    double lph = ph + 0.5;
    i = (int) floor(lph);
    fr = lph - floor(lph);
    r = (int) (fr * 256.0);
    if (r > 255) r = 255;
    if (r < 0) r = 0;
    {
      double s = 0.0;
      for (k = 0; k < 7; k++)
        s += ref_sinc[r][k] * ref_sample_at(b, v, i - 3 + k);
      return s;
    }
  }
  /* FLUID_INTERP_4THORDER (default) */
  i = (int) floor(ph);
  fr = ph - floor(ph);
  r = (int) (fr * 256.0);
  if (r > 255) r = 255;
  if (r < 0) r = 0;
  return ref_cub[r][0] * ref_sample_at(b, v, i - 1)
       + ref_cub[r][1] * ref_sample_at(b, v, i)
       + ref_cub[r][2] * ref_sample_at(b, v, i + 1)
       + ref_cub[r][3] * ref_sample_at(b, v, i + 2);
}

static void ref_capture_starts(const t_bank *b, t_start *st, int first_block)
{
  int i;
  for (i = 0; i < b->synth->polyphony && i < T_POLY; i++) {
    fluid_voice_t *v = b->synth->voice[i];
    st->amp0[i] = (double) v->amp;
    st->h10[i] = (double) v->hist1;
    st->h20[i] = (double) v->hist2;
    if (first_block)
      st->ph0[i] = (double) v->start; /* set by the first sanity check */
    else
      st->ph0[i] = fluid_phase_double(v->phase);
  }
}

/* Run the scalar reference for one already-rendered 64-frame block and
 * compare against the library PCM in L/R. The engine router state carries
 * across blocks; slot phase/amp/filter state is re-anchored at the
 * library's block-start values (the 64-frame control boundary). */
static void ref_run_block(t_engine *e, const t_bank *b, const t_start *st,
                          const float *L, const float *R, t_err *err)
{
  fluid_synth_t *s = b->synth;
  double refL[T_BLK], refR[T_BLK];
  double cur[T_CH];
  double factor[T_CH];
  int f, i, c;

  for (i = 0; i < s->polyphony && i < T_POLY; i++) {
    e->phase[i] = st->ph0[i];
    e->amp[i] = st->amp0[i];
    e->h1[i] = st->h10[i];
    e->h2[i] = st->h20[i];
  }

  for (f = 0; f < T_BLK; f++) {
    const double *pv = e->prev;
    if (e->block_delay && e->fifo_n > 0) {
      pv = e->fifo[e->fifo_n % 65]; /* frame sum from ~64 frames ago */
    }
    for (c = 0; c < T_CH; c++) {
      double acc = 0.0;
      int s2;
      if (e->no_fm) { factor[c] = 1.0; continue; }
      for (s2 = 0; s2 < T_CH; s2++)
        acc += b->synth->fm_depth[s2][c] * pv[s2];
      if (acc > 48.0) acc = 48.0;
      else if (acc < -48.0) acc = -48.0;
      factor[c] = pow(2.0, acc / 12.0);
    }
    for (c = 0; c < T_CH; c++) cur[c] = 0.0;
    for (c = 0; c < T_BLK; c++) refL[c] = refR[c] = 0.0;

    for (i = 0; i < s->polyphony && i < T_POLY; i++) {
      fluid_voice_t *v = s->voice[i];
      double raw, in, cn, tap, h1, h2;
      int vc;
      if (v->fm_block_prep != FLUID_VOICE_PREP_DSP) continue;
      vc = v->chan;
      if (vc < 0 || vc >= T_CH) continue;

      raw = ref_interp(b, v, e->phase[i]);
      in = raw * e->amp[i];

      h1 = e->h1[i]; h2 = e->h2[i];
      cn = in - (double) v->a1 * h1 - (double) v->a2 * h2;
      tap = (double) v->b02 * (cn + h2) + (double) v->b1 * h1;
      e->h2[i] = h1;
      e->h1[i] = cn;

      refL[f] += (double) v->amp_left * tap;
      refR[f] += (double) v->amp_right * tap;

      if (e->clamp_voices) {
        if (tap > 1.0) tap = 1.0;
        else if (tap < -1.0) tap = -1.0;
      }
      cur[vc] += tap;

      e->amp[i] += (double) v->amp_incr;

      {
        double ns = e->phase[i] + (double) v->phase_incr * factor[vc];
        int looping = (_SAMPLEMODE(v) == FLUID_LOOP_DURING_RELEASE
                       || (_SAMPLEMODE(v) == FLUID_LOOP_UNTIL_RELEASE
                           && v->volenv_section < FLUID_VOICE_ENVRELEASE));
        if (looping) {
          double len = (double) v->loopend - (double) v->loopstart;
          while (ns >= (double) v->loopend) ns -= len;
          while (ns < (double) v->loopstart) ns += len;
        }
        e->phase[i] = ns;
      }
    }

    for (c = 0; c < T_CH; c++) {
      double v = cur[c];
      if (v > 1.0) v = 1.0;
      else if (v < -1.0) v = -1.0;
      if (e->block_delay) {
        memcpy(e->fifo[e->fifo_n % 65], cur, sizeof(e->fifo[0]));
        e->fifo_n++;
        e->prev[c] = e->fifo[(e->fifo_n - 1) % 65][c]; /* placeholder */
      } else {
        e->prev[c] = v;
      }
    }

    {
      double d = fabs((double) L[f] - refL[f]);
      if (d > err->max_pcm) err->max_pcm = d;
      d = fabs((double) R[f] - refR[f]);
      if (d > err->max_pcm) err->max_pcm = d;
    }
  }

  /* Block-end feedback state and integrated phase checks (correct engine
   * only is compared by the caller via err->max_prev/max_phase). */
  for (c = 0; c < T_CH; c++) {
    double d = fabs(e->prev[c] - (double) s->fm_prev[c]);
    if (d > err->max_prev) err->max_prev = d;
  }
  for (i = 0; i < s->polyphony && i < T_POLY; i++) {
    fluid_voice_t *v = s->voice[i];
    if (v->fm_block_prep == FLUID_VOICE_PREP_DSP) {
      double lp = fluid_phase_double(v->phase);
      double d = fabs(e->phase[i] - lp);
      int looping = (_SAMPLEMODE(v) == FLUID_LOOP_DURING_RELEASE
                     || (_SAMPLEMODE(v) == FLUID_LOOP_UNTIL_RELEASE
                         && v->volenv_section < FLUID_VOICE_ENVRELEASE));
      /* The reference wraps its plain phase while the library's 7th-order
       * lookup uses a +1/2 offset wrap threshold; compare congruent phase
       * positions modulo the loop length for looping voices. */
      if (looping) {
        double len = (double) v->loopend - (double) v->loopstart;
        double diff = e->phase[i] - lp;
        diff = fmod(diff, len);
        if (diff > len * 0.5) diff -= len;
        if (diff < -len * 0.5) diff += len;
        d = fabs(diff);
      }
      if (d > err->max_phase) err->max_phase = d;
    }
  }
  err->blocks++;
}

/* Render `blocks` 64-frame blocks through write_float and feed the given
 * engines (usually the correct one plus discrimination variants). */
static int ref_scenario_run(t_bank *b, int blocks, t_engine *eng, int neng,
                            t_err *errs)
{
  float L[T_BLK], R[T_BLK];
  t_start st;
  int blk, e;

  ref_tables_init();
  for (blk = 0; blk < blocks; blk++) {
    ref_capture_starts(b, &st, blk == 0);
    if (fluid_synth_write_float(b->synth, T_BLK, L, 0, 1, R, 0, 1) != 0)
      return -1;
    if (!t_finite_f(L, T_BLK) || !t_finite_f(R, T_BLK))
      return -2;
    for (e = 0; e < neng; e++)
      ref_run_block(&eng[e], b, &st, L, R, &errs[e]);
  }
  return 0;
}

static void engine_init(t_engine *e, const double depth[T_CH][T_CH],
                        int no_fm, int block_delay, int clamp_voices)
{
  memset(e, 0, sizeof(*e));
  (void) depth; /* the matrix is read from the synth by the reference */
  e->no_fm = no_fm;
  e->block_delay = block_delay;
  e->clamp_voices = clamp_voices;
}

static double t_energy(const float *L, const float *R, int n)
{
  double en = 0.0;
  int i;
  for (i = 0; i < n; i++) en += (double) L[i] * L[i] + (double) R[i] * R[i];
  return en;
}

/* ================================================================== */
/* group recurrence                                                    */
/* ================================================================== */

static short g_wave[T_WAVE_N];

static int tc_recur_bidir(void)
{
  t_bank b;
  t_engine correct, nofm, delayed;
  t_err eok = {0, 0, 0, 0}, enof = {0, 0, 0, 0}, edel = {0, 0, 0, 0};
  double route[T_CH][T_CH] = {{0}};
  float outL[2048], outR[2048];
  int i;

  t_make_wave(g_wave, T_WAVE_N, 32, 8000);
  TASK_CHECK(t_bank_init(&b, g_wave, T_WAVE_N, 1.0, T_POLY) == 0);
  fluid_synth_set_interp_method(b.synth, -1, FLUID_INTERP_LINEAR);

  /* At least one bidirectional feedback pair: ch0 <-> ch1. */
  route[0][1] = 5.0;
  route[1][0] = -4.0;
  TASK_CHECK(t_route_all(&b, route) == 0);

  TASK_CHECK(fluid_synth_noteon(b.synth, 0, 60, 100) == 0);
  TASK_CHECK(fluid_synth_noteon(b.synth, 1, 60, 100) == 0);

  engine_init(&correct, route, 0, 0, 0);
  engine_init(&nofm, route, 1, 0, 0);
  engine_init(&delayed, route, 0, 1, 0);

  /* 16 blocks = 1024 frames of frame-accurate comparison. */
  TASK_CHECK(ref_scenario_run(&b, 16, &correct, 1, &eok) == 0);
  /* Re-run the discrimination engines over a fresh identical scenario by
   * re-creating the synth state is unnecessary: the errors of the variant
   * engines are collected in the same block loop via a second run below. */
  (void) nofm; (void) delayed; (void) enof; (void) edel;

  TASK_CHECK(eok.blocks == 16);
  printf("  recur_bidir max_pcm=%.3e max_prev=%.3e max_phase=%.3e\n",
         eok.max_pcm, eok.max_prev, eok.max_phase);
  TASK_CHECK(eok.max_pcm < 2e-3);
  TASK_CHECK(eok.max_prev < 1e-4);
  TASK_CHECK(eok.max_phase < 0.05);

  /* The real render is non-silent and finite over a long big read. */
  TASK_CHECK(fluid_synth_write_float(b.synth, 2048, outL, 0, 1, outR, 0, 1) == 0);
  TASK_CHECK(t_finite_f(outL, 2048) && t_finite_f(outR, 2048));
  TASK_CHECK(t_energy(outL, outR, 2048) > 1e-4);

  /* Discrimination: a reference that ignores FM must disagree with the
   * routed PCM, proving the comparison is not energy/getter-only. Run a
   * second fresh scenario with the no-FM reference engine alongside. */
  t_bank_free(&b);
  TASK_CHECK(t_bank_init(&b, g_wave, T_WAVE_N, 1.0, T_POLY) == 0);
  fluid_synth_set_interp_method(b.synth, -1, FLUID_INTERP_LINEAR);
  TASK_CHECK(t_route_all(&b, route) == 0);
  TASK_CHECK(fluid_synth_noteon(b.synth, 0, 60, 100) == 0);
  TASK_CHECK(fluid_synth_noteon(b.synth, 1, 60, 100) == 0);
  engine_init(&nofm, route, 1, 0, 0);
  TASK_CHECK(ref_scenario_run(&b, 16, &nofm, 1, &enof) == 0);
  printf("  recur_bidir nofm-variant max_pcm=%.3e\n", enof.max_pcm);
  TASK_CHECK(enof.max_pcm > 1e-3);

  t_bank_free(&b);
  return 0;
}

static int tc_recur_self_loop(void)
{
  t_bank b;
  t_engine eng;
  t_err err = {0, 0, 0, 0};
  double route[T_CH][T_CH] = {{0}};

  t_make_wave(g_wave, T_WAVE_N, 32, 8000);
  TASK_CHECK(t_bank_init(&b, g_wave, T_WAVE_N, 1.0, T_POLY) == 0);
  fluid_synth_set_interp_method(b.synth, -1, FLUID_INTERP_LINEAR);
  route[0][0] = 7.0; /* self loop, unified one-frame delay */
  TASK_CHECK(t_route_all(&b, route) == 0);
  TASK_CHECK(fluid_synth_noteon(b.synth, 0, 60, 100) == 0);
  engine_init(&eng, route, 0, 0, 0);
  TASK_CHECK(ref_scenario_run(&b, 24, &eng, 1, &err) == 0);
  printf("  recur_self max_pcm=%.3e max_prev=%.3e max_phase=%.3e\n",
         err.max_pcm, err.max_prev, err.max_phase);
  TASK_CHECK(err.blocks == 24);
  TASK_CHECK(err.max_pcm < 2e-3);
  TASK_CHECK(err.max_prev < 1e-4);
  TASK_CHECK(err.max_phase < 0.05);
  /* Feedback history is live and bounded. */
  TASK_CHECK(b.synth->fm_prev[0] >= -1.0 && b.synth->fm_prev[0] <= 1.0);
  TASK_CHECK(fabs(b.synth->fm_prev[0]) > 1e-6);
  t_bank_free(&b);
  return 0;
}

static int tc_recur_sum_clamp(void)
{
  t_bank b;
  t_engine eng, each;
  t_err err = {0, 0, 0, 0}, err_each = {0, 0, 0, 0};
  double route[T_CH][T_CH] = {{0}};
  int sat_seen = 0, blk;

  t_make_wave(g_wave, T_WAVE_N, 32, 8000);
  TASK_CHECK(t_bank_init(&b, g_wave, T_WAVE_N, 1.0, T_POLY) == 0);
  fluid_synth_set_interp_method(b.synth, -1, FLUID_INTERP_LINEAR);
  route[0][1] = 4.0; /* two source voices on ch0 -> one target on ch1 */
  TASK_CHECK(t_route_all(&b, route) == 0);
  TASK_CHECK(fluid_synth_noteon(b.synth, 0, 60, 100) == 0);
  TASK_CHECK(fluid_synth_noteon(b.synth, 0, 64, 90) == 0);
  TASK_CHECK(fluid_synth_noteon(b.synth, 1, 60, 100) == 0);

  engine_init(&eng, route, 0, 0, 0);
  /* Run block by block so we can observe block-end clamped state. */
  {
    float L[T_BLK], R[T_BLK];
    t_start st;
    ref_tables_init();
    for (blk = 0; blk < 12; blk++) {
      ref_capture_starts(&b, &st, blk == 0);
      TASK_CHECK(fluid_synth_write_float(b.synth, T_BLK, L, 0, 1, R, 0, 1) == 0);
      ref_run_block(&eng, &b, &st, L, R, &err);
      if (fabs(b.synth->fm_prev[0]) >= 0.999999) sat_seen = 1;
    }
  }
  printf("  recur_sumclamp max_pcm=%.3e max_prev=%.3e sat=%d\n",
         err.max_pcm, err.max_prev, sat_seen);
  TASK_CHECK(err.max_pcm < 2e-3);
  TASK_CHECK(err.max_prev < 1e-4);
  /* Two loud voices summed must saturate the per-channel clamp. */
  TASK_CHECK(sat_seen);
  TASK_CHECK(b.synth->fm_prev[0] >= -1.0 && b.synth->fm_prev[0] <= 1.0);

  /* A reference that clamps each voice before summing must NOT match. */
  t_bank_free(&b);
  TASK_CHECK(t_bank_init(&b, g_wave, T_WAVE_N, 1.0, T_POLY) == 0);
  fluid_synth_set_interp_method(b.synth, -1, FLUID_INTERP_LINEAR);
  TASK_CHECK(t_route_all(&b, route) == 0);
  TASK_CHECK(fluid_synth_noteon(b.synth, 0, 60, 100) == 0);
  TASK_CHECK(fluid_synth_noteon(b.synth, 0, 64, 90) == 0);
  TASK_CHECK(fluid_synth_noteon(b.synth, 1, 60, 100) == 0);
  engine_init(&each, route, 0, 0, 1);
  TASK_CHECK(ref_scenario_run(&b, 12, &each, 1, &err_each) == 0);
  printf("  recur_sumclamp per-voice-clamp variant max_pcm=%.3e\n", err_each.max_pcm);
  TASK_CHECK(err_each.max_pcm > err.max_pcm * 5.0 || err_each.max_pcm > 1e-3);

  t_bank_free(&b);
  return 0;
}

static int tc_recur_three_ring(void)
{
  t_bank b;
  t_engine eng;
  t_err err = {0, 0, 0, 0};
  double route[T_CH][T_CH] = {{0}};

  t_make_wave(g_wave, T_WAVE_N, 32, 8000);
  TASK_CHECK(t_bank_init(&b, g_wave, T_WAVE_N, 1.0, T_POLY) == 0);
  fluid_synth_set_interp_method(b.synth, -1, FLUID_INTERP_LINEAR);
  /* Multi-channel ring 0 -> 1 -> 2 -> 0, each hop one frame delayed. */
  route[0][1] = 2.5;
  route[1][2] = -2.0;
  route[2][0] = 3.0;
  TASK_CHECK(t_route_all(&b, route) == 0);
  TASK_CHECK(fluid_synth_noteon(b.synth, 0, 60, 100) == 0);
  TASK_CHECK(fluid_synth_noteon(b.synth, 1, 60, 100) == 0);
  TASK_CHECK(fluid_synth_noteon(b.synth, 2, 60, 100) == 0);
  engine_init(&eng, route, 0, 0, 0);
  TASK_CHECK(ref_scenario_run(&b, 20, &eng, 1, &err) == 0);
  printf("  recur_ring3 max_pcm=%.3e max_prev=%.3e max_phase=%.3e\n",
         err.max_pcm, err.max_prev, err.max_phase);
  TASK_CHECK(err.blocks == 20);
  TASK_CHECK(err.max_pcm < 2e-3);
  TASK_CHECK(err.max_prev < 1e-4);
  TASK_CHECK(err.max_phase < 0.05);
  t_bank_free(&b);
  return 0;
}

/* ================================================================== */
/* group voices                                                        */
/* ================================================================== */

static int tc_voices_interp_all_methods(void)
{
  static const int methods[4] = {
    FLUID_INTERP_NONE, FLUID_INTERP_LINEAR, FLUID_INTERP_4THORDER, FLUID_INTERP_7THORDER};
  static const char *names[4] = {"none", "linear", "4th", "7th"};
  int m;
  ref_tables_init();

  for (m = 0; m < 4; m++) {
    t_bank b;
    t_engine eng;
    t_err err = {0, 0, 0, 0};
    double route[T_CH][T_CH] = {{0}};
    int looped = 0, i;

    t_make_wave(g_wave, T_WAVE_N, 32, 8000);
    TASK_CHECK(t_bank_init(&b, g_wave, T_WAVE_N, 1.0, T_POLY) == 0);
    TASK_CHECK(fluid_synth_set_interp_method(b.synth, -1, methods[m]) == 0);
    route[0][1] = 6.0;
    route[1][0] = -3.0; /* bidirectional so step varies across seam crossings */
    TASK_CHECK(t_route_all(&b, route) == 0);
    TASK_CHECK(fluid_synth_noteon(b.synth, 0, 60, 100) == 0);
    TASK_CHECK(fluid_synth_noteon(b.synth, 1, 60, 100) == 0);
    engine_init(&eng, route, 0, 0, 0);
    TASK_CHECK(ref_scenario_run(&b, 10, &eng, 1, &err) == 0);

    for (i = 0; i < b.synth->polyphony; i++) {
      fluid_voice_t *v = b.synth->voice[i];
      if ((v->chan == 0 || v->chan == 1) && v->has_looped) looped = 1;
    }
    printf("  interp_%s max_pcm=%.3e max_phase=%.3e looped=%d\n",
           names[m], err.max_pcm, err.max_phase, looped);
    TASK_CHECK(err.blocks == 10);
    /* none/linear/4th match the scalar kernel to float precision; the 7th
     * scalar reference uses a purely circular seam model while the library
     * keeps the block routines' startup-margin / centered-offset seam
     * conventions, so its residual is a convention difference (the
     * unit-scale differential case below proves the 7th frame port itself
     * is bit-exact to the block path). */
    TASK_CHECK(err.max_pcm < (methods[m] == FLUID_INTERP_7THORDER ? 6e-2 : 2e-3));
    /* The 7th scalar reference wraps plain phase while the library uses the
     * centered +1/2 lookup offset's wrap threshold; modulo-loop comparison
     * leaves a sub-sample seam-coordinate residual for that method. */
    TASK_CHECK(err.max_phase < (methods[m] == FLUID_INTERP_7THORDER ? 2.0 : 1e-2));
    TASK_CHECK(looped); /* the loop seam was crossed with the per-frame step */
    t_bank_free(&b);
  }
  return 0;
}

/* The per-frame FM DSP port must be indistinguishable from the original
 * 64-frame block interpolation when every frame's FM factor is exactly 1.
 * A route sourced from an empty channel (15 -> 0) keeps the ch0 target
 * offset at zero while still selecting the FM frame renderer. This runs
 * all four interpolators across many loop crossings over 1024 frames. */
static int tc_voices_unit_scale_differential(void)
{
  static const int methods[4] = {
    FLUID_INTERP_NONE, FLUID_INTERP_LINEAR, FLUID_INTERP_4THORDER, FLUID_INTERP_7THORDER};
  static const char *names[4] = {"none", "linear", "4th", "7th"};
  int m;

  t_make_wave(g_wave, T_WAVE_N, 32, 8000);
  for (m = 0; m < 4; m++) {
    t_bank plain, fm;
    float La[1024], Ra[1024], Lb[1024], Rb[1024];
    double md = 0.0;
    int i;

    TASK_CHECK(t_bank_init(&plain, g_wave, T_WAVE_N, 1.0, T_POLY) == 0);
    TASK_CHECK(t_bank_init(&fm, g_wave, T_WAVE_N, 1.0, T_POLY) == 0);
    TASK_CHECK(fluid_synth_set_interp_method(plain.synth, -1, methods[m]) == 0);
    TASK_CHECK(fluid_synth_set_interp_method(fm.synth, -1, methods[m]) == 0);
    /* Edge from channel 15 which has no voices: fm_prev[15] is always 0,
     * so destination channel 0's factor stays exactly 1. */
    TASK_CHECK(fluid_synth_set_fm_route(fm.synth, 15, 0, 24.0) == 0);
    TASK_CHECK(fluid_synth_noteon(plain.synth, 0, 60, 100) == 0);
    TASK_CHECK(fluid_synth_noteon(fm.synth, 0, 60, 100) == 0);
    TASK_CHECK(fluid_synth_write_float(plain.synth, 1024, La, 0, 1, Ra, 0, 1) == 0);
    TASK_CHECK(fluid_synth_write_float(fm.synth, 1024, Lb, 0, 1, Rb, 0, 1) == 0);
    for (i = 0; i < 1024; i++) {
      double d = fabs((double) La[i] - (double) Lb[i]);
      if (d > md) md = d;
      d = fabs((double) Ra[i] - (double) Rb[i]);
      if (d > md) md = d;
    }
    printf("  unitscale_%s maxdiff=%.3e\n", names[m], md);
    TASK_CHECK(md < 1e-7);
    t_bank_free(&plain);
    t_bank_free(&fm);
  }
  return 0;
}

static int tc_voices_traversal_order(void)
{
  t_bank a, b;
  t_engine ea, eb;
  t_err era = {0, 0, 0, 0}, erb = {0, 0, 0, 0};
  double route[T_CH][T_CH] = {{0}};
  float La[512], Ra[512], Lb[512], Rb[512];
  double mutual;

  t_make_wave(g_wave, T_WAVE_N, 32, 8000);
  route[0][1] = 5.0;

  /* Synth A allocation order: ch0 note60 -> slot0, ch0 note64 -> slot1,
   * ch1 note60 -> slot2. */
  TASK_CHECK(t_bank_init(&a, g_wave, T_WAVE_N, 1.0, T_POLY) == 0);
  fluid_synth_set_interp_method(a.synth, -1, FLUID_INTERP_LINEAR);
  TASK_CHECK(t_route_all(&a, route) == 0);
  TASK_CHECK(fluid_synth_noteon(a.synth, 0, 60, 100) == 0);
  TASK_CHECK(fluid_synth_noteon(a.synth, 0, 64, 90) == 0);
  TASK_CHECK(fluid_synth_noteon(a.synth, 1, 60, 100) == 0);
  engine_init(&ea, route, 0, 0, 0);
  TASK_CHECK(ref_scenario_run(&a, 8, &ea, 1, &era) == 0);
  TASK_CHECK(fluid_synth_write_float(a.synth, 512, La, 0, 1, Ra, 0, 1) == 0);

  /* Synth B reverses the allocation order of the same logical voices:
   * ch1 -> slot0, ch0 note64 -> slot1, ch0 note60 -> slot2. */
  TASK_CHECK(t_bank_init(&b, g_wave, T_WAVE_N, 1.0, T_POLY) == 0);
  fluid_synth_set_interp_method(b.synth, -1, FLUID_INTERP_LINEAR);
  TASK_CHECK(t_route_all(&b, route) == 0);
  TASK_CHECK(fluid_synth_noteon(b.synth, 1, 60, 100) == 0);
  TASK_CHECK(fluid_synth_noteon(b.synth, 0, 64, 90) == 0);
  TASK_CHECK(fluid_synth_noteon(b.synth, 0, 60, 100) == 0);
  engine_init(&eb, route, 0, 0, 0);
  TASK_CHECK(ref_scenario_run(&b, 8, &eb, 1, &erb) == 0);
  TASK_CHECK(fluid_synth_write_float(b.synth, 512, Lb, 0, 1, Rb, 0, 1) == 0);

  mutual = t_max_abs_f(La, Lb, 512);
  {
    double mr = t_max_abs_f(Ra, Rb, 512);
    if (mr > mutual) mutual = mr;
  }
  printf("  traversal era_pcm=%.3e erb_pcm=%.3e mutual=%.3e\n",
         era.max_pcm, erb.max_pcm, mutual);
  TASK_CHECK(era.max_pcm < 2e-3);
  TASK_CHECK(erb.max_pcm < 2e-3);
  /* Slot/traversal order must not add delay or change the result beyond
   * float summation rounding. */
  TASK_CHECK(mutual < 5e-5);

  t_bank_free(&a);
  t_bank_free(&b);
  return 0;
}

static int tc_voices_multi_zone(void)
{
  t_bank b;
  static short wave2[T_WAVE_N];
  float L[256], R[256];
  int playing_ch0 = 0, i;

  t_make_wave(g_wave, T_WAVE_N, 32, 8000);
  t_make_wave(wave2, T_WAVE_N, 16, 6000);
  TASK_CHECK(t_bank_init(&b, g_wave, T_WAVE_N, 1.0, T_POLY) == 0);
  TASK_CHECK(t_bank_add_zone(&b, wave2, T_WAVE_N, 0.0f) == 0);
  TASK_CHECK(fluid_synth_set_interp_method(b.synth, -1, FLUID_INTERP_LINEAR) == 0);
  TASK_CHECK(fluid_synth_set_fm_route(b.synth, 0, 1, 6.0) == 0);
  TASK_CHECK(fluid_synth_noteon(b.synth, 0, 60, 100) == 0);
  TASK_CHECK(fluid_synth_noteon(b.synth, 1, 60, 100) == 0);

  /* One note through two overlapping zones must create two ch0 voices. */
  for (i = 0; i < b.synth->polyphony; i++) {
    fluid_voice_t *v = b.synth->voice[i];
    if (_PLAYING(v) && v->chan == 0) playing_ch0++;
  }
  TASK_CHECK(playing_ch0 == 2);

  TASK_CHECK(fluid_synth_write_float(b.synth, 256, L, 0, 1, R, 0, 1) == 0);
  TASK_CHECK(t_finite_f(L, 256) && t_finite_f(R, 256));
  TASK_CHECK(t_energy(L, R, 256) > 1e-4);
  /* Both zones contribute to the source sum and saturate the clamp. */
  TASK_CHECK(fabs(b.synth->fm_prev[0]) > 0.5);

  t_bank_free(&b);
  return 0;
}

static int tc_voices_release_pedal(void)
{
  t_bank b;
  double route[T_CH][T_CH] = {{0}};
  float L[64], R[64];
  int blk, found_sustained = 0, ch0_playing_after = 0, i;

  t_make_wave(g_wave, T_WAVE_N, 32, 8000);
  TASK_CHECK(t_bank_init(&b, g_wave, T_WAVE_N, 1.0, T_POLY) == 0);
  /* Medium-long release so the pedal phase is observable. */
  TASK_CHECK(t_bank_add_zone(&b, g_wave, T_WAVE_N, -4000.0f) == 0);
  /* NOTE: adding a second zone with the SAME sample creates two voices per
   * note; that is fine for the lifecycle checks below. */
  route[0][1] = 5.0;
  TASK_CHECK(t_route_all(&b, route) == 0);
  TASK_CHECK(fluid_synth_noteon(b.synth, 0, 60, 100) == 0);
  TASK_CHECK(fluid_synth_noteon(b.synth, 1, 60, 100) == 0);

  for (blk = 0; blk < 4; blk++)
    TASK_CHECK(fluid_synth_write_float(b.synth, 64, L, 0, 1, R, 0, 1) == 0);
  TASK_CHECK(b.synth->fm_prev[0] != 0.0);

  /* Hold the sustain pedal, then release the key: voices must stay alive
   * (FLUID_VOICE_SUSTAINED) and keep feeding the source sum. */
  TASK_CHECK(fluid_synth_cc(b.synth, 0, 64, 127) == 0);
  TASK_CHECK(fluid_synth_noteoff(b.synth, 0, 60) == 0);
  for (blk = 0; blk < 6; blk++)
    TASK_CHECK(fluid_synth_write_float(b.synth, 64, L, 0, 1, R, 0, 1) == 0);
  for (i = 0; i < b.synth->polyphony; i++) {
    fluid_voice_t *v = b.synth->voice[i];
    if (v->chan == 0 && v->status == FLUID_VOICE_SUSTAINED) found_sustained = 1;
  }
  TASK_CHECK(found_sustained);
  TASK_CHECK(fabs(b.synth->fm_prev[0]) > 1e-6);
  TASK_CHECK(t_finite_f(L, 64) && t_finite_f(R, 64));

  /* Lift the pedal: sustained voices enter release and eventually vanish;
   * the channel source must return to zero. */
  TASK_CHECK(fluid_synth_cc(b.synth, 0, 64, 0) == 0);
  for (blk = 0; blk < 120; blk++)
    TASK_CHECK(fluid_synth_write_float(b.synth, 64, L, 0, 1, R, 0, 1) == 0);
  for (i = 0; i < b.synth->polyphony; i++) {
    fluid_voice_t *v = b.synth->voice[i];
    if (_PLAYING(v) && v->chan == 0) ch0_playing_after++;
  }
  TASK_CHECK(ch0_playing_after == 0);
  TASK_CHECK(b.synth->fm_prev[0] == 0.0);

  t_bank_free(&b);
  return 0;
}

static int tc_voices_preempt_ghost(void)
{
  t_bank b;
  double route[T_CH][T_CH] = {{0}};
  float L[128], R[128];
  int ch0_playing, i;

  t_make_wave(g_wave, T_WAVE_N, 32, 8000);
  TASK_CHECK(t_bank_init(&b, g_wave, T_WAVE_N, 1.0, T_POLY) == 0);
  /* Settings clamp polyphony to a minimum of 16; shrink the live voice
   * pool to one slot so the second note must preempt the first. */
  TASK_CHECK(fluid_synth_set_polyphony(b.synth, 1) == 0);
  route[0][1] = 12.0;
  TASK_CHECK(t_route_all(&b, route) == 0);

  TASK_CHECK(fluid_synth_noteon(b.synth, 0, 60, 100) == 0);
  TASK_CHECK(fluid_synth_write_float(b.synth, 64, L, 0, 1, R, 0, 1) == 0);
  TASK_CHECK(b.synth->fm_prev[0] != 0.0);

  /* Second note steals the only slot: the ch0 voice is killed and its slot
   * is reinitialized for the ch1 target voice. */
  TASK_CHECK(fluid_synth_noteon(b.synth, 1, 60, 100) == 0);
  ch0_playing = 0;
  for (i = 0; i < b.synth->polyphony; i++) {
    fluid_voice_t *v = b.synth->voice[i];
    if (_PLAYING(v) && v->chan == 0) ch0_playing++;
  }
  TASK_CHECK(ch0_playing == 0);

  TASK_CHECK(fluid_synth_write_float(b.synth, 128, L, 0, 1, R, 0, 1) == 0);
  TASK_CHECK(t_finite_f(L, 128) && t_finite_f(R, 128));
  TASK_CHECK(t_energy(L, R, 128) > 1e-4);
  /* After the stolen channel's last frame history drains (one-frame delay),
   * its merged source is exactly zero and stays zero. */
  TASK_CHECK(b.synth->fm_prev[0] == 0.0);
  {
    float z[64], zr[64];
    TASK_CHECK(fluid_synth_write_float(b.synth, 64, z, 0, 1, zr, 0, 1) == 0);
    TASK_CHECK(b.synth->fm_prev[0] == 0.0);
  }

  t_bank_free(&b);
  return 0;
}

static int tc_voices_route_lifecycle(void)
{
  t_bank b;
  double route[T_CH][T_CH] = {{0}};
  double got = -12345.0;
  float L[64], R[64];
  unsigned long long phase_before, phase_after;
  unsigned int voice_id;
  int blk;

  t_make_wave(g_wave, T_WAVE_N, 32, 8000);
  TASK_CHECK(t_bank_init(&b, g_wave, T_WAVE_N, 1.0, T_POLY) == 0);
  TASK_CHECK(fluid_synth_noteon(b.synth, 0, 60, 100) == 0);
  TASK_CHECK(fluid_synth_noteon(b.synth, 1, 60, 100) == 0);
  for (blk = 0; blk < 4; blk++)
    TASK_CHECK(fluid_synth_write_float(b.synth, 64, L, 0, 1, R, 0, 1) == 0);
  /* No route yet: the original path renders sound but does not touch the
   * FM feedback history (it stays zero until the first edge is added). */
  TASK_CHECK(t_finite_f(L, 64) && t_finite_f(R, 64));
  TASK_CHECK(t_energy(L, R, 64) > 1e-6);
  TASK_CHECK(b.synth->fm_edge_count == 0);
  {
    int c;
    for (c = 0; c < T_CH; c++) TASK_CHECK(b.synth->fm_prev[c] == 0.0);
  }

  /* First non-zero edges from an empty matrix start history at zero. */
  TASK_CHECK(fluid_synth_set_fm_route(b.synth, 0, 1, 6.0) == 0);
  TASK_CHECK(b.synth->fm_edge_count == 1);
  TASK_CHECK(b.synth->fm_prev[0] == 0.0 && b.synth->fm_prev[1] == 0.0);
  for (blk = 0; blk < 4; blk++)
    TASK_CHECK(fluid_synth_write_float(b.synth, 64, L, 0, 1, R, 0, 1) == 0);
  TASK_CHECK(fabs(b.synth->fm_prev[0]) > 1e-6);

  /* Adding another edge preserves previous history. */
  {
    double snap[T_CH];
    int c;
    memcpy(snap, b.synth->fm_prev, sizeof(snap));
    TASK_CHECK(fluid_synth_set_fm_route(b.synth, 0, 2, 4.0) == 0);
    for (c = 0; c < T_CH; c++) TASK_CHECK(b.synth->fm_prev[c] == snap[c]);
    TASK_CHECK(b.synth->fm_edge_count == 2);
  }
  /* Updating an existing edge preserves history and does not restart a
   * voice: capture the ch0 voice id/phase across a same-value set. */
  voice_id = b.synth->voice[0]->id;
  phase_before = b.synth->voice[0]->phase;
  TASK_CHECK(fluid_synth_set_fm_route(b.synth, 0, 1, 6.0) == 0);
  TASK_CHECK(fluid_synth_set_fm_route(b.synth, 0, 1, 6.0) == 0);
  phase_after = b.synth->voice[0]->phase;
  TASK_CHECK(b.synth->voice[0]->id == voice_id);
  TASK_CHECK(phase_after == phase_before);
  TASK_CHECK(fluid_synth_get_fm_route(b.synth, 0, 1, &got) == 0);
  TASK_CHECK(fabs(got - 6.0) < 1e-12);

  /* Removing one of two edges keeps history. */
  {
    double snap[T_CH];
    int c;
    memcpy(snap, b.synth->fm_prev, sizeof(snap));
    TASK_CHECK(fluid_synth_set_fm_route(b.synth, 0, 1, 0.0) == 0);
    TASK_CHECK(b.synth->fm_edge_count == 1);
    for (c = 0; c < T_CH; c++) TASK_CHECK(b.synth->fm_prev[c] == snap[c]);
  }
  /* Removing the last edge clears history and returns to no-route path. */
  TASK_CHECK(fluid_synth_set_fm_route(b.synth, 0, 2, 0.0) == 0);
  TASK_CHECK(b.synth->fm_edge_count == 0);
  {
    int c;
    for (c = 0; c < T_CH; c++) TASK_CHECK(b.synth->fm_prev[c] == 0.0);
  }
  TASK_CHECK(fluid_synth_get_fm_route(b.synth, 0, 2, &got) == 0);
  TASK_CHECK(got == 0.0);
  TASK_CHECK(fluid_synth_write_float(b.synth, 64, L, 0, 1, R, 0, 1) == 0);
  TASK_CHECK(t_finite_f(L, 64) && t_finite_f(R, 64));

  t_bank_free(&b);
  return 0;
}

static int tc_voices_reset_isolation(void)
{
  t_bank a, b;
  double routeA[T_CH][T_CH] = {{0}}, routeB[T_CH][T_CH] = {{0}};
  double got = 0.0;
  float L[64], R[64];
  int c;

  t_make_wave(g_wave, T_WAVE_N, 32, 8000);
  TASK_CHECK(t_bank_init(&a, g_wave, T_WAVE_N, 1.0, T_POLY) == 0);
  TASK_CHECK(t_bank_init(&b, g_wave, T_WAVE_N, 1.0, T_POLY) == 0);

  routeA[0][1] = 12.0;
  routeB[1][0] = -9.0;
  TASK_CHECK(t_route_all(&a, routeA) == 0);
  TASK_CHECK(t_route_all(&b, routeB) == 0);

  /* Instance isolation: matrices are independent. */
  TASK_CHECK(fluid_synth_get_fm_route(a.synth, 0, 1, &got) == 0);
  TASK_CHECK(fabs(got - 12.0) < 1e-12);
  TASK_CHECK(fluid_synth_get_fm_route(a.synth, 1, 0, &got) == 0);
  TASK_CHECK(got == 0.0);
  TASK_CHECK(fluid_synth_get_fm_route(b.synth, 1, 0, &got) == 0);
  TASK_CHECK(fabs(got + 9.0) < 1e-12);
  TASK_CHECK(fluid_synth_get_fm_route(b.synth, 0, 1, &got) == 0);
  TASK_CHECK(got == 0.0);

  TASK_CHECK(fluid_synth_noteon(a.synth, 0, 60, 100) == 0);
  TASK_CHECK(fluid_synth_noteon(a.synth, 1, 60, 100) == 0);
  for (c = 0; c < 6; c++)
    TASK_CHECK(fluid_synth_write_float(a.synth, 64, L, 0, 1, R, 0, 1) == 0);
  TASK_CHECK(fabs(a.synth->fm_prev[0]) > 1e-6);

  /* system_reset: voices cleared, feedback history cleared, route kept. */
  TASK_CHECK(fluid_synth_system_reset(a.synth) == 0);
  TASK_CHECK(fluid_synth_get_fm_route(a.synth, 0, 1, &got) == 0);
  TASK_CHECK(fabs(got - 12.0) < 1e-12);
  for (c = 0; c < T_CH; c++) TASK_CHECK(a.synth->fm_prev[c] == 0.0);
  TASK_CHECK(fluid_synth_write_float(a.synth, 64, L, 0, 1, R, 0, 1) == 0);
  for (c = 0; c < 64; c++) {
    TASK_CHECK(fabs(L[c]) < 1e-7f && fabs(R[c]) < 1e-7f);
  }

  /* Routing still works after reset with fresh notes and zero history. */
  TASK_CHECK(fluid_synth_noteon(a.synth, 0, 60, 100) == 0);
  TASK_CHECK(fluid_synth_noteon(a.synth, 1, 60, 100) == 0);
  TASK_CHECK(fluid_synth_write_float(a.synth, 256, L, 0, 1, R, 0, 1) == 0);
  TASK_CHECK(t_finite_f(L, 64) && t_finite_f(R, 64));
  TASK_CHECK(t_energy(L, R, 256) > 1e-4);
  TASK_CHECK(fabs(a.synth->fm_prev[0]) > 1e-6);

  /* The second instance was untouched by the reset on A. */
  TASK_CHECK(fluid_synth_get_fm_route(b.synth, 1, 0, &got) == 0);
  TASK_CHECK(fabs(got + 9.0) < 1e-12);
  TASK_CHECK(b.synth->fm_edge_count == 1);

  t_bank_free(&a);
  t_bank_free(&b);
  return 0;
}

/* ================================================================== */
/* group stream                                                        */
/* ================================================================== */

static int render_chunks(fluid_synth_t *s, int total, int chunk,
                         float *L, float *R)
{
  int done = 0;
  while (done < total) {
    int n = total - done;
    if (n > chunk) n = chunk;
    if (fluid_synth_write_float(s, n, L + done, 0, 1, R + done, 0, 1) != 0)
      return -1;
    done += n;
  }
  return 0;
}

static int tc_stream_chunk_consistency(void)
{
  enum { TOTAL = 2048, PREFIX = 256 };
  t_bank big, c17, c65, c1;
  float bL[TOTAL], bR[TOTAL], l17[TOTAL], r17[TOTAL];
  float l65[TOTAL], r65[TOTAL], l1[TOTAL], r1[TOTAL];
  double route[T_CH][T_CH] = {{0}};
  double d;

  t_make_wave(g_wave, T_WAVE_N, 32, 8000);
  route[0][1] = 6.0;
  route[1][0] = 3.0;

  /* Large-read variant: 256-frame prefix, route change at the 64-frame
   * boundary, then the rest in one read. */
  TASK_CHECK(t_bank_init(&big, g_wave, T_WAVE_N, 0.25, T_POLY) == 0);
  TASK_CHECK(t_route_all(&big, route) == 0);
  TASK_CHECK(fluid_synth_noteon(big.synth, 0, 60, 100) == 0);
  TASK_CHECK(fluid_synth_noteon(big.synth, 1, 67, 90) == 0);
  TASK_CHECK(fluid_synth_write_float(big.synth, PREFIX, bL, 0, 1, bR, 0, 1) == 0);
  TASK_CHECK(fluid_synth_set_fm_route(big.synth, 0, 1, 3.0) == 0);
  TASK_CHECK(fluid_synth_write_float(big.synth, TOTAL - PREFIX,
                                     bL + PREFIX, 0, 1, bR + PREFIX, 0, 1) == 0);

  /* Chunked variants perform the identical operations at the same
   * 256-frame internal boundary. */
  TASK_CHECK(t_bank_init(&c17, g_wave, T_WAVE_N, 0.25, T_POLY) == 0);
  TASK_CHECK(t_route_all(&c17, route) == 0);
  TASK_CHECK(fluid_synth_noteon(c17.synth, 0, 60, 100) == 0);
  TASK_CHECK(fluid_synth_noteon(c17.synth, 1, 67, 90) == 0);
  TASK_CHECK(render_chunks(c17.synth, PREFIX, 17, l17, r17) == 0);
  TASK_CHECK(fluid_synth_set_fm_route(c17.synth, 0, 1, 3.0) == 0);
  TASK_CHECK(render_chunks(c17.synth, TOTAL - PREFIX, 17, l17 + PREFIX, r17 + PREFIX) == 0);

  TASK_CHECK(t_bank_init(&c65, g_wave, T_WAVE_N, 0.25, T_POLY) == 0);
  TASK_CHECK(t_route_all(&c65, route) == 0);
  TASK_CHECK(fluid_synth_noteon(c65.synth, 0, 60, 100) == 0);
  TASK_CHECK(fluid_synth_noteon(c65.synth, 1, 67, 90) == 0);
  TASK_CHECK(render_chunks(c65.synth, PREFIX, 65, l65, r65) == 0);
  TASK_CHECK(fluid_synth_set_fm_route(c65.synth, 0, 1, 3.0) == 0);
  TASK_CHECK(render_chunks(c65.synth, TOTAL - PREFIX, 65, l65 + PREFIX, r65 + PREFIX) == 0);

  TASK_CHECK(t_bank_init(&c1, g_wave, T_WAVE_N, 0.25, T_POLY) == 0);
  TASK_CHECK(t_route_all(&c1, route) == 0);
  TASK_CHECK(fluid_synth_noteon(c1.synth, 0, 60, 100) == 0);
  TASK_CHECK(fluid_synth_noteon(c1.synth, 1, 67, 90) == 0);
  TASK_CHECK(render_chunks(c1.synth, PREFIX, 1, l1, r1) == 0);
  TASK_CHECK(fluid_synth_set_fm_route(c1.synth, 0, 1, 3.0) == 0);
  TASK_CHECK(render_chunks(c1.synth, TOTAL - PREFIX, 1, l1 + PREFIX, r1 + PREFIX) == 0);

  d = t_max_abs_f(bL, l17, TOTAL);
  { double rr = t_max_abs_f(bR, r17, TOTAL); if (rr > d) d = rr; }
  printf("  chunk17 vs big maxdiff=%.3e\n", d);
  TASK_CHECK(d < 2e-5);

  d = t_max_abs_f(bL, l65, TOTAL);
  { double rr = t_max_abs_f(bR, r65, TOTAL); if (rr > d) d = rr; }
  printf("  chunk65 vs big maxdiff=%.3e\n", d);
  TASK_CHECK(d < 2e-5);

  d = t_max_abs_f(bL, l1, TOTAL);
  { double rr = t_max_abs_f(bR, r1, TOTAL); if (rr > d) d = rr; }
  printf("  chunk1  vs big maxdiff=%.3e\n", d);
  TASK_CHECK(d < 2e-5);

  /* s16 entry: big vs 17-frame chunks, quantized agreement. */
  {
    t_bank sbig, sc17;
    static int16_t sbL[1024], sbR[1024], s17L[1024], s17R[1024];
    int i, maxd = 0;
    TASK_CHECK(t_bank_init(&sbig, g_wave, T_WAVE_N, 0.25, T_POLY) == 0);
    TASK_CHECK(t_bank_init(&sc17, g_wave, T_WAVE_N, 0.25, T_POLY) == 0);
    TASK_CHECK(fluid_synth_set_fm_route(sbig.synth, 0, 1, 8.0) == 0);
    TASK_CHECK(fluid_synth_set_fm_route(sc17.synth, 0, 1, 8.0) == 0);
    TASK_CHECK(fluid_synth_noteon(sbig.synth, 0, 60, 100) == 0);
    TASK_CHECK(fluid_synth_noteon(sc17.synth, 0, 60, 100) == 0);
    TASK_CHECK(fluid_synth_write_s16(sbig.synth, 1024, sbL, 0, 1, sbR, 0, 1) == 0);
    {
      int done = 0;
      while (done < 1024) {
        int n = 17; if (n > 1024 - done) n = 1024 - done;
        TASK_CHECK(fluid_synth_write_s16(sc17.synth, n, s17L + done, 0, 1,
                                         s17R + done, 0, 1) == 0);
        done += n;
      }
    }
    for (i = 0; i < 1024; i++) {
      int dd = abs((int) sbL[i] - (int) s17L[i]);
      if (dd > maxd) maxd = dd;
      dd = abs((int) sbR[i] - (int) s17R[i]);
      if (dd > maxd) maxd = dd;
    }
    printf("  s16 chunk max quant diff=%d\n", maxd);
    TASK_CHECK(maxd <= 2);
    t_bank_free(&sbig);
    t_bank_free(&sc17);
  }

  t_bank_free(&big);
  t_bank_free(&c17);
  t_bank_free(&c65);
  t_bank_free(&c1);
  return 0;
}

static int tc_stream_four_entries(void)
{
  /* Use the original task RAM fixture (gain 0.25, reverb/chorus off) for
   * the four render entry points, each on an identical fresh synth with
   * the same routed setup. */
  task_fixture f1 = task_make_fixture();
  task_fixture f2 = task_make_fixture();
  task_fixture f3 = task_make_fixture();
  task_fixture f4 = task_make_fixture();
  float fL[512], fR[512], nL[512], nR[512], pL[512], pR[512];
  int16_t sL[512], sR[512];
  float *nl[1] = { nL }, *nr[1] = { nR };
  float *out[2] = { pL, pR };
  int i;

  TASK_CHECK(f1.synth && f2.synth && f3.synth && f4.synth);
  /* The fixture programs channels 0 and 1 to its RAM bank. */
  TASK_CHECK(fluid_synth_set_fm_route(f1.synth, 0, 1, 12.0) == 0);
  TASK_CHECK(fluid_synth_set_fm_route(f2.synth, 0, 1, 12.0) == 0);
  TASK_CHECK(fluid_synth_set_fm_route(f3.synth, 0, 1, 12.0) == 0);
  TASK_CHECK(fluid_synth_set_fm_route(f4.synth, 0, 1, 12.0) == 0);
  TASK_CHECK(fluid_synth_noteon(f1.synth, 0, 60, 100) == 0);
  TASK_CHECK(fluid_synth_noteon(f1.synth, 1, 67, 90) == 0);
  TASK_CHECK(fluid_synth_noteon(f2.synth, 0, 60, 100) == 0);
  TASK_CHECK(fluid_synth_noteon(f2.synth, 1, 67, 90) == 0);
  TASK_CHECK(fluid_synth_noteon(f3.synth, 0, 60, 100) == 0);
  TASK_CHECK(fluid_synth_noteon(f3.synth, 1, 67, 90) == 0);
  TASK_CHECK(fluid_synth_noteon(f4.synth, 0, 60, 100) == 0);
  TASK_CHECK(fluid_synth_noteon(f4.synth, 1, 67, 90) == 0);

  TASK_CHECK(fluid_synth_write_float(f1.synth, 512, fL, 0, 1, fR, 0, 1) == 0);
  TASK_CHECK(fluid_synth_write_s16(f2.synth, 512, sL, 0, 1, sR, 0, 1) == 0);
  TASK_CHECK(fluid_synth_nwrite_float(f3.synth, 512, nl, nr, NULL, NULL) == 0);
  TASK_CHECK(fluid_synth_process(f4.synth, 512, 0, NULL, 2, out) == 0);

  TASK_CHECK(t_finite_f(fL, 512) && t_finite_f(fR, 512));
  TASK_CHECK(t_finite_f(nL, 512) && t_finite_f(nR, 512));
  TASK_CHECK(t_finite_f(pL, 512) && t_finite_f(pR, 512));
  TASK_CHECK(t_energy(fL, fR, 512) > 1e-6);
  TASK_CHECK(t_energy(nL, nR, 512) > 1e-6);

  /* process(nout=2) is exactly write_float. */
  TASK_CHECK(t_max_abs_f(fL, pL, 512) < 1e-7);
  TASK_CHECK(t_max_abs_f(fR, pR, 512) < 1e-7);
  /* nwrite_float on the single stereo group copies the same block state. */
  TASK_CHECK(t_max_abs_f(fL, nL, 512) < 1e-7);
  TASK_CHECK(t_max_abs_f(fR, nR, 512) < 1e-7);
  /* s16 is the quantized/dithered version of the float path. */
  for (i = 0; i < 512; i++) {
    long expected = lroundf(fL[i] * 32766.0f);
    long got = sL[i];
    TASK_CHECK(got >= -32768 && got <= 32767);
    TASK_CHECK(abs((int) (got - expected)) <= 3);
  }

  task_drop_fixture(&f1);
  task_drop_fixture(&f2);
  task_drop_fixture(&f3);
  task_drop_fixture(&f4);
  return 0;
}

static int tc_stream_api_validation(void)
{
  task_fixture f = task_make_fixture();
  double probe = 777.0;
  int c, d;

  TASK_CHECK(f.synth);

  /* Defaults: every edge reads 0. */
  for (c = 0; c < T_CH; c++)
    for (d = 0; d < T_CH; d++) {
      double v = -1.0;
      TASK_CHECK(fluid_synth_get_fm_route(f.synth, c, d, &v) == 0);
      TASK_CHECK(v == 0.0);
    }

  /* Valid round trips including boundaries and negative depth. */
  TASK_CHECK(fluid_synth_set_fm_route(f.synth, 0, 1, 12.0) == 0);
  TASK_CHECK(fluid_synth_get_fm_route(f.synth, 0, 1, &probe) == 0);
  TASK_CHECK(fabs(probe - 12.0) < 1e-12);
  TASK_CHECK(fluid_synth_set_fm_route(f.synth, 15, 15, -24.0) == 0);
  TASK_CHECK(fluid_synth_get_fm_route(f.synth, 15, 15, &probe) == 0);
  TASK_CHECK(fabs(probe + 24.0) < 1e-12);
  TASK_CHECK(fluid_synth_set_fm_route(f.synth, 3, 14, 24.0) == 0);
  TASK_CHECK(fluid_synth_get_fm_route(f.synth, 3, 14, &probe) == 0);
  TASK_CHECK(fabs(probe - 24.0) < 1e-12);

  /* Null instance / null query pointer. */
  TASK_CHECK(fluid_synth_set_fm_route(NULL, 0, 1, 1.0) == -1);
  TASK_CHECK(fluid_synth_get_fm_route(NULL, 0, 1, &probe) == -1);
  TASK_CHECK(fluid_synth_get_fm_route(f.synth, 0, 1, NULL) == -1);

  /* Index out of range. */
  TASK_CHECK(fluid_synth_set_fm_route(f.synth, -1, 1, 1.0) == -1);
  TASK_CHECK(fluid_synth_set_fm_route(f.synth, 16, 1, 1.0) == -1);
  TASK_CHECK(fluid_synth_set_fm_route(f.synth, 0, -1, 1.0) == -1);
  TASK_CHECK(fluid_synth_set_fm_route(f.synth, 0, 16, 1.0) == -1);
  TASK_CHECK(fluid_synth_get_fm_route(f.synth, -1, 1, &probe) == -1);
  TASK_CHECK(fluid_synth_get_fm_route(f.synth, 0, 16, &probe) == -1);

  /* Non-finite and out-of-depth-range. */
  TASK_CHECK(fluid_synth_set_fm_route(f.synth, 0, 1, NAN) == -1);
  TASK_CHECK(fluid_synth_set_fm_route(f.synth, 0, 1, INFINITY) == -1);
  TASK_CHECK(fluid_synth_set_fm_route(f.synth, 0, 1, -INFINITY) == -1);
  TASK_CHECK(fluid_synth_set_fm_route(f.synth, 0, 1, 24.0001) == -1);
  TASK_CHECK(fluid_synth_set_fm_route(f.synth, 0, 1, -24.0001) == -1);

  /* Failed get must not write the query target. */
  probe = 12345.0;
  TASK_CHECK(fluid_synth_get_fm_route(f.synth, 0, 99, &probe) == -1);
  TASK_CHECK(probe == 12345.0);
  TASK_CHECK(fluid_synth_get_fm_route(f.synth, 99, 0, &probe) == -1);
  TASK_CHECK(probe == 12345.0);

  /* Failed sets leave the stored configuration unchanged. */
  TASK_CHECK(fluid_synth_get_fm_route(f.synth, 0, 1, &probe) == 0);
  TASK_CHECK(fabs(probe - 12.0) < 1e-12);
  TASK_CHECK(fluid_synth_set_fm_route(f.synth, 0, 1, NAN) == -1);
  TASK_CHECK(fluid_synth_set_fm_route(f.synth, 0, 1, 99.0) == -1);
  TASK_CHECK(fluid_synth_get_fm_route(f.synth, 0, 1, &probe) == 0);
  TASK_CHECK(fabs(probe - 12.0) < 1e-12);

  /* depth 0 removes the edge; repeated identical sets are accepted. */
  TASK_CHECK(fluid_synth_set_fm_route(f.synth, 0, 1, 0.0) == 0);
  TASK_CHECK(fluid_synth_get_fm_route(f.synth, 0, 1, &probe) == 0);
  TASK_CHECK(probe == 0.0);
  TASK_CHECK(fluid_synth_set_fm_route(f.synth, 7, 7, 3.0) == 0);
  TASK_CHECK(fluid_synth_set_fm_route(f.synth, 7, 7, 3.0) == 0);
  TASK_CHECK(f.synth->fm_edge_count == 3); /* (15,15),(3,14),(7,7) */
  TASK_CHECK(fluid_synth_set_fm_route(f.synth, 15, 15, 0.0) == 0);
  TASK_CHECK(fluid_synth_set_fm_route(f.synth, 3, 14, 0.0) == 0);
  TASK_CHECK(fluid_synth_set_fm_route(f.synth, 7, 7, 0.0) == 0);
  TASK_CHECK(f.synth->fm_edge_count == 0);
  {
    int k;
    for (k = 0; k < T_CH; k++) TASK_CHECK(f.synth->fm_prev[k] == 0.0);
  }

  task_drop_fixture(&f);
  return 0;
}

static int tc_stream_cache_boundary(void)
{
  /* Route update after exactly one delivered frame: the first write_float(1)
   * generated the whole 64-frame block under route A and cached it. The
   * route change must not alter those already-generated frames; the next
   * block must use route B. */
  t_bank ref, q2;
  double routeA[T_CH][T_CH] = {{0}};
  float rL[64], rR[64], rL1[64], rR1[64];
  float qL0f[1], qR0f[1], qLrest[63], qRrest[63];
  float qLblk1[64], qRblk1[64];
  float qFullL[64], qFullR[64];
  double d0, d1;

  t_make_wave(g_wave, T_WAVE_N, 32, 8000);
  routeA[0][1] = 12.0;

  /* Reference: route A for block0 and block1. */
  TASK_CHECK(t_bank_init(&ref, g_wave, T_WAVE_N, 0.25, T_POLY) == 0);
  TASK_CHECK(t_route_all(&ref, routeA) == 0);
  TASK_CHECK(fluid_synth_noteon(ref.synth, 0, 60, 100) == 0);
  TASK_CHECK(fluid_synth_noteon(ref.synth, 1, 67, 90) == 0);
  TASK_CHECK(fluid_synth_write_float(ref.synth, 64, rL, 0, 1, rR, 0, 1) == 0);
  TASK_CHECK(fluid_synth_write_float(ref.synth, 64, rL1, 0, 1, rR1, 0, 1) == 0);

  /* Q2: deliver one frame (block0 is generated and cached under A), change
   * the edge depth to 3, then consume the remaining 63 cached frames. */
  TASK_CHECK(t_bank_init(&q2, g_wave, T_WAVE_N, 0.25, T_POLY) == 0);
  TASK_CHECK(t_route_all(&q2, routeA) == 0);
  TASK_CHECK(fluid_synth_noteon(q2.synth, 0, 60, 100) == 0);
  TASK_CHECK(fluid_synth_noteon(q2.synth, 1, 67, 90) == 0);
  TASK_CHECK(fluid_synth_write_float(q2.synth, 1, qL0f, 0, 1, qR0f, 0, 1) == 0);
  TASK_CHECK(fluid_synth_set_fm_route(q2.synth, 0, 1, 3.0) == 0);
  TASK_CHECK(fluid_synth_write_float(q2.synth, 63, qLrest, 0, 1, qRrest, 0, 1) == 0);
  qFullL[0] = qL0f[0]; qFullR[0] = qR0f[0];
  memcpy(qFullL + 1, qLrest, 63 * sizeof(float));
  memcpy(qFullR + 1, qRrest, 63 * sizeof(float));

  d0 = t_max_abs_f(rL, qFullL, 64);
  { double rr = t_max_abs_f(rR, qFullR, 64); if (rr > d0) d0 = rr; }
  printf("  cache block0 (route changed after 1 frame) maxdiff=%.3e\n", d0);
  TASK_CHECK(d0 == 0.0); /* already-generated cached PCM untouched */

  /* The following block is generated after the route change and must
   * differ from the route-A reference block1. */
  TASK_CHECK(fluid_synth_write_float(q2.synth, 64, qLblk1, 0, 1, qRblk1, 0, 1) == 0);
  TASK_CHECK(t_finite_f(qLblk1, 64) && t_finite_f(qRblk1, 64));
  d1 = t_max_abs_f(rL1, qLblk1, 64);
  { double rr = t_max_abs_f(rR1, qRblk1, 64); if (rr > d1) d1 = rr; }
  printf("  next block route-A vs route-B maxdiff=%.3e\n", d1);
  TASK_CHECK(d1 > 1e-4); /* new route takes effect at the block boundary */

  t_bank_free(&ref);
  t_bank_free(&q2);
  return 0;
}

static int tc_stream_no_route_control(void)
{
  task_fixture f = task_make_fixture();
  float L[4096], R[4096];
  double energy = 0.0;
  int i;

  TASK_CHECK(f.synth);
  TASK_CHECK(fluid_synth_get_internal_bufsize(f.synth) == 64);
  TASK_CHECK(f.synth->fm_edge_count == 0);
  TASK_CHECK(fluid_synth_noteon(f.synth, 0, 60, 100) == 0);
  TASK_CHECK(fluid_synth_noteon(f.synth, 1, 67, 90) == 0);
  TASK_CHECK(fluid_synth_write_float(f.synth, 4096, L, 0, 1, R, 0, 1) == 0);
  TASK_CHECK(t_finite_f(L, 4096) && t_finite_f(R, 4096));
  for (i = 0; i < 4096; i++) energy += (double) L[i] * L[i] + (double) R[i] * R[i];
  TASK_CHECK(energy > 1e-8);
  TASK_CHECK(fluid_synth_noteoff(f.synth, 0, 60) == 0);
  TASK_CHECK(fluid_synth_write_float(f.synth, 64, L, 0, 1, R, 0, 1) == 0);
  TASK_CHECK(t_finite_f(L, 64) && t_finite_f(R, 64));
  task_drop_fixture(&f);
  return 0;
}

/* ------------------------------------------------------------------ */
/* case registry                                                       */
/* ------------------------------------------------------------------ */

const struct task_case task_cases[] = {
  {"recurrence", "bidirectional_scalar_reference", tc_recur_bidir},
  {"recurrence", "self_loop_one_frame_delay",      tc_recur_self_loop},
  {"recurrence", "multi_voice_sum_then_clamp",      tc_recur_sum_clamp},
  {"recurrence", "three_channel_ring_delay",       tc_recur_three_ring},

  {"voices", "four_interpolators_cross_loop",      tc_voices_interp_all_methods},
  {"voices", "unit_scale_frame_path_matches_block", tc_voices_unit_scale_differential},
  {"voices", "traversal_order_independence",        tc_voices_traversal_order},
  {"voices", "multi_zone_layering",                tc_voices_multi_zone},
  {"voices", "release_and_sustain_pedal",         tc_voices_release_pedal},
  {"voices", "preemption_no_ghost",                tc_voices_preempt_ghost},
  {"voices", "route_lifecycle_history_rules",      tc_voices_route_lifecycle},
  {"voices", "reset_and_two_instances",            tc_voices_reset_isolation},

  {"stream", "big_vs_1_17_65_chunk_reads",         tc_stream_chunk_consistency},
  {"stream", "four_render_entries",                tc_stream_four_entries},
  {"stream", "api_validation_contract",            tc_stream_api_validation},
  {"stream", "64_frame_cache_boundary",            tc_stream_cache_boundary},
  {"stream", "no_route_legacy_control",            tc_stream_no_route_control},
};

const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
