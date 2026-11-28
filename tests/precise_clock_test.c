/* Tests for the optional precise-clock resampler mode.

   Groups: arithmetic (exact cursor bookkeeping), audio (actual filtered
   sample positions and impulse behaviour), streaming (schedule invariance
   across feed/capacity/stride/channel styles).

   The reference arithmetic deliberately uses a common denominator (21) to
   accumulate 2/3 and 5/7 independently of the production recurrence. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include "speex_resampler.h"
#include "check.h"

#define TWO64 18446744073709551616.0
#define ULP_BITS 24 /* 2^-40 frames expressed after multiplying by 2^64 */

static double clock_u(SpeexResamplerState *st, int ch)
{
   spx_uint64_t w = 0, f = 0;
   if (speex_resampler_get_precise_clock(st, (spx_uint32_t)ch, &w, &f))
      return -1.0;
   return (double)w + (double)f / TWO64;
}

/* Exact check that U == count*num/den to within 2^-40 input frames.
   Works entirely in integers: |den*U - count*num| <= den * 2^-40, and U is
   stored scaled by 2^64. */
static int clock_close(SpeexResamplerState *st, int ch,
                       unsigned long long num, unsigned long long den,
                       unsigned long long count)
{
   spx_uint64_t w = 0, f = 0;
   __int128 u, diff, thresh;
   if (speex_resampler_get_precise_clock(st, (spx_uint32_t)ch, &w, &f))
      return 0;
   u = ((__int128)w << 64) + (__int128)f;
   diff = (__int128)den * u - ((__int128)count * (__int128)num << 64);
   if (diff < 0)
      diff = -diff;
   thresh = ((__int128)den) << ULP_BITS;
   return diff <= thresh;
}

static SpeexResamplerState *mk(int ch, unsigned num, unsigned den, int q)
{
   int err = 0;
   SpeexResamplerState *st = speex_resampler_init_frac((spx_uint32_t)ch,
         (spx_uint32_t)num, (spx_uint32_t)den,
         (spx_uint32_t)num, (spx_uint32_t)den, q, &err);
   if (!st || err)
      return NULL;
   if (speex_resampler_enable_precise_clock(st))
   {
      speex_resampler_destroy(st);
      return NULL;
   }
   return st;
}

static int set_frac(SpeexResamplerState *st, unsigned num, unsigned den)
{
   return speex_resampler_set_rate_frac(st, (spx_uint32_t)num,
         (spx_uint32_t)den, (spx_uint32_t)num, (spx_uint32_t)den);
}

/* ------------------------------------------------------------------ */
/* Frame-based ratio schedules (never keyed on process-call count).    */

#define SCHED_BLOCK 257
/* 2/3, 5/7, 2/3 repeating */
static int sched_is57(long k) { return ((k / SCHED_BLOCK) % 3) == 1; }
static long sched_bound(long k) { return (k / SCHED_BLOCK + 1) * SCHED_BLOCK; }
static void sched_apply(SpeexResamplerState *st, long k)
{
   if (sched_is57(k))
      set_frac(st, 5, 7);
   else
      set_frac(st, 2, 3);
}

#define PHASE_HEAD 400
#define PHASE_BLOCK 317
static int phase_is57(long k)
{
   if (k < PHASE_HEAD)
      return 0;
   return (((k - PHASE_HEAD) / PHASE_BLOCK) % 2) == 1;
}
static long phase_bound(long k)
{
   if (k < PHASE_HEAD)
      return PHASE_HEAD;
   return PHASE_HEAD + ((k - PHASE_HEAD) / PHASE_BLOCK + 1) * PHASE_BLOCK;
}
static void phase_apply(SpeexResamplerState *st, long k)
{
   if (phase_is57(k))
      set_frac(st, 5, 7);
   else
      set_frac(st, 2, 3);
}

/* ------------------------------------------------------------------ */

struct inj {
   long at;
   int done;
   int rate_ok;
   int qual_ok;
   int ratio_kept;
};

typedef void (*apply_fn)(SpeexResamplerState *, long);
typedef long (*bound_fn)(long);

/* Drive channel `ch` to produce output frames [start,end).  `out` is indexed
   by absolute frame number (caller passes the base of the whole array).
   Returns the number produced, or a negative error.  The ratio is applied by
   absolute output-frame index; a call never crosses a schedule boundary, so
   the decision cannot depend on how input/output are split into calls. */
static long drive_chan(SpeexResamplerState *st, int ch, const float *in,
                       long Nin, float *out, long start, long end,
                       int chunk, int cap, double *Urec,
                       apply_fn ap, bound_fn bf, struct inj *inject)
{
   long k = start;
   long feed = 0;
   long guard = 0;
   while (k < end)
   {
      long lim = bf(k), room = lim - k;
      spx_uint32_t il, ol;
      const float *src;
      if (room > cap)
         room = cap;
      if (room > end - k)
         room = end - k;
      if (room <= 0)
         break;
      if (inject && !inject->done && k >= inject->at)
      {
         inject->done = 1;
         inject->rate_ok = speex_resampler_set_rate_frac(st, 1, 3, 1, 3)
                           == RESAMPLER_ERR_INVALID_ARG;
         /* Out-of-range quality is INVALID_ARG; a valid but mid-stream
            quality change is refused as BAD_STATE. */
         inject->qual_ok = speex_resampler_set_quality(st, 11)
                           == RESAMPLER_ERR_INVALID_ARG;
         inject->qual_ok = inject->qual_ok
                           && speex_resampler_set_quality(st, 7)
                              == RESAMPLER_ERR_BAD_STATE;
         inject->ratio_kept = 1;
      }
      ap(st, k);
      if (Urec)
         Urec[k] = clock_u(st, ch);
      il = (feed < Nin) ? (spx_uint32_t)((Nin - feed < chunk) ? (Nin - feed) : chunk) : 0;
      src = (feed < Nin) ? (in + feed) : NULL;
      ol = (spx_uint32_t)room;
      if (speex_resampler_process_float(st, (spx_uint32_t)ch, src, &il,
                                        out + k, &ol))
         return -1;
      feed += il;
      k += ol;
      if (++guard > 8 * (end - start) + 10000)
         return -2;
      if (ol == 0 && il == 0)
         return -3;
   }
   return k;
}

static long drive_interleaved_n(SpeexResamplerState *st, const float *in,
                                long Nin, float *out, long start, long end,
                                int chunk, int cap, int nch,
                                apply_fn ap, bound_fn bf)
{
   long k = start, feed = 0, guard = 0;
   while (k < end)
   {
      long lim = bf(k), room = lim - k;
      spx_uint32_t il, ol;
      if (room > cap)
         room = cap;
      if (room > end - k)
         room = end - k;
      if (room <= 0)
         break;
      ap(st, k);
      il = (feed < Nin) ? (spx_uint32_t)((Nin - feed < chunk) ? (Nin - feed) : chunk) : 0;
      ol = (spx_uint32_t)room;
      if (speex_resampler_process_interleaved_float(st,
            (feed < Nin) ? (in + nch * feed) : NULL, &il, out + nch * k, &ol))
         return -1;
      feed += il;
      k += ol;
      if (++guard > 8 * (end - start) + 10000)
         return -2;
      if (ol == 0 && il == 0)
         return -3;
   }
   return k;
}

static long drive_interleaved(SpeexResamplerState *st, const float *in,
                              long Nin, float *out, long start, long end,
                              int chunk, int cap,
                              apply_fn ap, bound_fn bf)
{
   return drive_interleaved_n(st, in, Nin, out, start, end, chunk, cap, 2,
                              ap, bf);
}

/* ============================ arithmetic ========================== */

static int ar_enable_validation(void)
{
   int err = 0;
   spx_uint64_t w = 1, f = 1;
   SpeexResamplerState *st = speex_resampler_init(1, 1, 1, 4, &err);

   TASK_CHECK(st != NULL && err == 0);
   /* Not enabled yet: query must fail. */
   TASK_CHECK(speex_resampler_get_precise_clock(st, 0, &w, &f) == RESAMPLER_ERR_BAD_STATE);
   TASK_CHECK(speex_resampler_enable_precise_clock(st) == RESAMPLER_ERR_SUCCESS);
   /* Enabling again is harmless and cannot be undone. */
   TASK_CHECK(speex_resampler_enable_precise_clock(st) == RESAMPLER_ERR_SUCCESS);
   TASK_CHECK(speex_resampler_get_precise_clock(st, 0, &w, &f) == RESAMPLER_ERR_SUCCESS);
   TASK_CHECK(w == 0 && f == 0);
   /* Out-of-range channel and NULL pointers. */
   TASK_CHECK(speex_resampler_get_precise_clock(st, 1, &w, &f) == RESAMPLER_ERR_INVALID_ARG);
   TASK_CHECK(speex_resampler_get_precise_clock(st, 0, NULL, &f) == RESAMPLER_ERR_INVALID_ARG);
   TASK_CHECK(speex_resampler_get_precise_clock(st, 0, &w, NULL) == RESAMPLER_ERR_INVALID_ARG);
   TASK_CHECK(speex_resampler_enable_precise_clock(NULL) == RESAMPLER_ERR_INVALID_ARG);
   /* Unsupported ratio on a fresh instance is refused, without a clock. */
   speex_resampler_destroy(st);

   st = speex_resampler_init(1, 1, 4, 4, &err); /* ratio 1/4 */
   TASK_CHECK(st != NULL);
   TASK_CHECK(speex_resampler_enable_precise_clock(st) == RESAMPLER_ERR_INVALID_ARG);
   TASK_CHECK(speex_resampler_get_precise_clock(st, 0, &w, &f) == RESAMPLER_ERR_BAD_STATE);
   speex_resampler_destroy(st);

   /* After input has been processed enabling is refused. */
   st = speex_resampler_init(1, 1, 1, 4, &err);
   {
      float in[8] = {0}, out[16];
      spx_uint32_t il = 8, ol = 16;
      TASK_CHECK(speex_resampler_process_float(st, 0, in, &il, out, &ol) == RESAMPLER_ERR_SUCCESS);
   }
   TASK_CHECK(speex_resampler_enable_precise_clock(st) == RESAMPLER_ERR_BAD_STATE);
   /* But reset_mem re-opens the window. */
   TASK_CHECK(speex_resampler_reset_mem(st) == RESAMPLER_ERR_SUCCESS);
   TASK_CHECK(speex_resampler_enable_precise_clock(st) == RESAMPLER_ERR_SUCCESS);
   TASK_CHECK(speex_resampler_get_precise_clock(st, 0, &w, &f) == RESAMPLER_ERR_SUCCESS);
   TASK_CHECK(w == 0 && f == 0);
   speex_resampler_destroy(st);
   return 0;
}

static int ar_zero_and_reset(void)
{
   SpeexResamplerState *st = mk(1, 2, 3, 6);
   float in[4096], out[4096];
   spx_uint32_t il, ol;
   spx_uint64_t w, f;
   long i;

   TASK_CHECK(st != NULL);
   for (i = 0; i < 4096; i++)
      in[i] = (float)(0.5 * sin(0.07 * i));
   il = 4096;
   ol = 4096;
   TASK_CHECK(speex_resampler_process_float(st, 0, in, &il, out, &ol) == RESAMPLER_ERR_SUCCESS);
   TASK_CHECK(ol > 0);
   TASK_CHECK(speex_resampler_get_precise_clock(st, 0, &w, &f) == RESAMPLER_ERR_SUCCESS);
   TASK_CHECK(w > 0 || f > 0);
   /* reset_mem clears history and the cursor, keeps enabled state + ratio. */
   TASK_CHECK(speex_resampler_reset_mem(st) == RESAMPLER_ERR_SUCCESS);
   TASK_CHECK(speex_resampler_get_precise_clock(st, 0, &w, &f) == RESAMPLER_ERR_SUCCESS);
   TASK_CHECK(w == 0 && f == 0);
   {
      spx_uint32_t rn = 0, rd = 0;
      speex_resampler_get_ratio(st, &rn, &rd);
      TASK_CHECK(rn == 2 && rd == 3);
   }
   /* Processing restarts from the fresh cursor. */
   il = 4096;
   ol = 4096;
   TASK_CHECK(speex_resampler_process_float(st, 0, in, &il, out, &ol) == RESAMPLER_ERR_SUCCESS);
   TASK_CHECK(clock_close(st, 0, 2, 3, (unsigned long long)ol));
   speex_resampler_destroy(st);
   return 0;
}

static int ar_single_frame_advance(void)
{
   SpeexResamplerState *st = mk(1, 2, 3, 4);
   float in[4096], out[64];
   long i;

   TASK_CHECK(st != NULL);
   for (i = 0; i < 4096; i++)
      in[i] = (float)(0.3 * sin(0.11 * i));
   for (i = 0; i < 50; i++)
   {
      spx_uint32_t il = 64, ol = 1;
      TASK_CHECK(speex_resampler_process_float(st, 0, in + (i * 64) % 2048, &il, out, &ol) == RESAMPLER_ERR_SUCCESS);
      TASK_CHECK(ol == 1);
      TASK_CHECK(clock_close(st, 0, 2, 3, (unsigned long long)(i + 1)));
   }
   /* Ratio change alters only the next step, not the accumulated position. */
   {
      spx_uint64_t w0, f0, w1, f1;
      TASK_CHECK(speex_resampler_get_precise_clock(st, 0, &w0, &f0) == RESAMPLER_ERR_SUCCESS);
      TASK_CHECK(set_frac(st, 5, 7) == RESAMPLER_ERR_SUCCESS);
      TASK_CHECK(speex_resampler_get_precise_clock(st, 0, &w1, &f1) == RESAMPLER_ERR_SUCCESS);
      TASK_CHECK(w0 == w1 && f0 == f1);
      {
         spx_uint32_t il = 64, ol = 1;
         TASK_CHECK(speex_resampler_process_float(st, 0, in, &il, out, &ol) == RESAMPLER_ERR_SUCCESS);
         TASK_CHECK(ol == 1);
      }
      /* After 50 frames of 2/3 and one frame of 5/7. */
      {
         __int128 u, diff;
         spx_uint64_t w2, f2;
         TASK_CHECK(speex_resampler_get_precise_clock(st, 0, &w2, &f2) == RESAMPLER_ERR_SUCCESS);
         u = ((__int128)w2 << 64) + (__int128)f2;
         /* Reference: 50*(2/3) + 5/7 = 100/3 + 5/7 = (700+15)/21 = 715/21 */
         diff = (__int128)21 * u - ((__int128)715 << 64);
         if (diff < 0)
            diff = -diff;
         TASK_CHECK(diff <= ((__int128)21 << ULP_BITS));
      }
   }
   speex_resampler_destroy(st);
   return 0;
}

static int ar_no_output_roundtrip(void)
{
   SpeexResamplerState *p = mk(1, 2, 3, 6); /* pristine, never touched */
   SpeexResamplerState *q = mk(1, 2, 3, 6);
   float in[4096], a[4096], b[4096];
   spx_uint64_t w0, f0, w1, f1;
   spx_uint32_t il, ol;
   long i;
   int r;

   TASK_CHECK(p != NULL && q != NULL);
   for (i = 0; i < 4096; i++)
      in[i] = (float)(0.4 * sin(0.05 * i) + 0.2 * sin(0.31 * i));
   TASK_CHECK(speex_resampler_get_precise_clock(q, 0, &w0, &f0) == RESAMPLER_ERR_SUCCESS);
   /* Many ratio changes that produce no output at all. */
   for (r = 0; r < 9; r++)
   {
      TASK_CHECK(set_frac(q, 5, 7) == RESAMPLER_ERR_SUCCESS);
      TASK_CHECK(set_frac(q, 1, 2) == RESAMPLER_ERR_SUCCESS);
      TASK_CHECK(set_frac(q, 2, 1) == RESAMPLER_ERR_SUCCESS);
      TASK_CHECK(set_frac(q, 2, 3) == RESAMPLER_ERR_SUCCESS);
   }
   TASK_CHECK(speex_resampler_get_precise_clock(q, 0, &w1, &f1) == RESAMPLER_ERR_SUCCESS);
   TASK_CHECK(w0 == w1 && f0 == f1);
   /* Identical to the untouched instance, including later audio. */
   il = 4096;
   ol = 4096;
   TASK_CHECK(speex_resampler_process_float(p, 0, in, &il, a, &ol) == RESAMPLER_ERR_SUCCESS);
   {
      spx_uint32_t il2 = 4096, ol2 = 4096;
      TASK_CHECK(speex_resampler_process_float(q, 0, in, &il2, b, &ol2) == RESAMPLER_ERR_SUCCESS);
      TASK_CHECK(il == il2 && ol == ol2);
   }
   for (i = 0; i < (long)ol; i++)
      TASK_CHECK(fabs(a[i] - b[i]) <= 1e-7);
   TASK_CHECK(speex_resampler_get_precise_clock(q, 0, &w1, &f1) == RESAMPLER_ERR_SUCCESS);
   {
      spx_uint64_t wp, fp;
      TASK_CHECK(speex_resampler_get_precise_clock(p, 0, &wp, &fp) == RESAMPLER_ERR_SUCCESS);
      TASK_CHECK(wp == w1 && fp == f1);
   }
   speex_resampler_destroy(p);
   speex_resampler_destroy(q);
   return 0;
}

static int ar_zero_capacity_and_empty(void)
{
   SpeexResamplerState *st = mk(1, 2, 3, 6);
   float in[64], out[64];
   spx_uint32_t il, ol;
   spx_uint64_t w0, f0, w1, f1;

   TASK_CHECK(st != NULL);
   memset(in, 0, sizeof(in));
   TASK_CHECK(speex_resampler_get_precise_clock(st, 0, &w0, &f0) == RESAMPLER_ERR_SUCCESS);
   /* Zero output capacity: nothing generated, cursor idle. */
   il = 64;
   ol = 0;
   TASK_CHECK(speex_resampler_process_float(st, 0, in, &il, out, &ol) == RESAMPLER_ERR_SUCCESS);
   TASK_CHECK(ol == 0);
   TASK_CHECK(speex_resampler_get_precise_clock(st, 0, &w1, &f1) == RESAMPLER_ERR_SUCCESS);
   TASK_CHECK(w0 == w1 && f0 == f1);
   /* Empty supply. */
   il = 0;
   ol = 64;
   TASK_CHECK(speex_resampler_process_float(st, 0, in, &il, out, &ol) == RESAMPLER_ERR_SUCCESS);
   TASK_CHECK(ol == 0);
   TASK_CHECK(speex_resampler_get_precise_clock(st, 0, &w1, &f1) == RESAMPLER_ERR_SUCCESS);
   TASK_CHECK(w0 == w1 && f0 == f1);
   /* Queries never advance. */
   TASK_CHECK(speex_resampler_get_precise_clock(st, 0, &w1, &f1) == RESAMPLER_ERR_SUCCESS);
   TASK_CHECK(speex_resampler_get_precise_clock(st, 0, &w1, &f1) == RESAMPLER_ERR_SUCCESS);
   TASK_CHECK(w0 == w1 && f0 == f1);
   speex_resampler_destroy(st);
   return 0;
}

static int ar_precision_2p20(void)
{
   /* 2^20 actual output frames with a frame-scheduled 2/3 <-> 5/7 ratio,
      checked against an independent common-denominator-21 accumulator. */
   const long total = 1L << 20;
   const long block = 4096;
   SpeexResamplerState *st;
   static float zin[4096], zout[4096];
   unsigned long long n21 = 0; /* reference in 1/21 input frames */
   long k = 0, guard = 0;

   st = mk(1, 2, 3, 2);
   TASK_CHECK(st != NULL);
   memset(zin, 0, sizeof(zin));
   while (k < total)
   {
      long lim = (k / block + 1) * block;
      long room = lim - k;
      spx_uint32_t il = 4096, ol;
      int is57 = ((k / block) % 2) == 1;
      TASK_CHECK(set_frac(st, is57 ? 5 : 2, is57 ? 7 : 3) == RESAMPLER_ERR_SUCCESS);
      if (room > total - k)
         room = total - k;
      ol = (spx_uint32_t)room;
      TASK_CHECK(speex_resampler_process_float(st, 0, zin, &il, zout, &ol) == RESAMPLER_ERR_SUCCESS);
      TASK_CHECK(ol == (spx_uint32_t)room);
      /* Both ratios on denominator 21: 2/3 = 14/21, 5/7 = 15/21. */
      n21 += (unsigned long long)room * (is57 ? 15u : 14u);
      k += (long)ol;
      if (++guard > (total / block) + 10)
      {
         TASK_CHECK(0);
         break;
      }
   }
   TASK_CHECK(k == total);
   TASK_CHECK(clock_close(st, 0, n21, 21, 1));
   speex_resampler_destroy(st);
   return 0;
}

static int ar_reject_preserves(void)
{
   SpeexResamplerState *ref = mk(1, 2, 3, 6);
   SpeexResamplerState *st = mk(1, 2, 3, 6);
   static float in[16000], a[4000], b[4000];
   struct inj inj;
   long i, oa, ob;

   TASK_CHECK(ref != NULL && st != NULL);
   for (i = 0; i < 16000; i++)
      in[i] = (float)(0.4 * sin(0.05 * i) + 0.2 * sin(0.31 * i));
   memset(&inj, 0, sizeof(inj));
   inj.at = 500;
   oa = drive_chan(ref, 0, in, 16000, a, 0, 1500, 4096, 4096, NULL,
                   sched_apply, sched_bound, NULL);
   ob = drive_chan(st, 0, in, 16000, b, 0, 1500, 4096, 4096, NULL,
                   sched_apply, sched_bound, &inj);
   TASK_CHECK(oa == 1500);
   TASK_CHECK(ob == 1500);
   TASK_CHECK(inj.done);
   TASK_CHECK(inj.rate_ok);
   TASK_CHECK(inj.qual_ok);
   for (i = 0; i < 1500; i++)
      TASK_CHECK(fabs(a[i] - b[i]) <= 1e-7);
   /* Ratio rejection also leaves the current ratio in place. */
   {
      spx_uint32_t rn = 0, rd = 0;
      TASK_CHECK(speex_resampler_set_rate_frac(st, 3, 1, 3, 1) == RESAMPLER_ERR_INVALID_ARG);
      TASK_CHECK(speex_resampler_set_rate_frac(st, 1, 7, 1, 7) == RESAMPLER_ERR_INVALID_ARG);
      TASK_CHECK(speex_resampler_set_rate_frac(st, 1000003, 1000000, 1, 1) == RESAMPLER_ERR_INVALID_ARG);
      speex_resampler_get_ratio(st, &rn, &rd);
      TASK_CHECK(rn == 2 && rd == 3); /* last scheduled 2/3 in [1500-1] */
   }
   speex_resampler_destroy(ref);
   speex_resampler_destroy(st);
   return 0;
}

/* ============================== audio ============================= */

#define PHASE_M 1700
static int au_sine_phase(void)
{
   SpeexResamplerState *st = mk(1, 2, 3, 10);
   static float in[8 * PHASE_M];
   static float y[PHASE_M];
   static double U[PHASE_M];
   const double period = 4096.0;
   long i, k, bad = 0;
   double worst = 0, peak = 0;

   TASK_CHECK(st != NULL);
   for (i = 0; i < 8 * PHASE_M; i++)
      in[i] = (float)sin(2.0 * M_PI * (double)i / period);
   TASK_CHECK(speex_resampler_skip_zeros(st) == RESAMPLER_ERR_SUCCESS);
   {
      long end;
      end = drive_chan(st, 0, in, 8 * PHASE_M, y, 0, PHASE_M, 4096, 1,
                       U, phase_apply, phase_bound, NULL);
      TASK_CHECK(end == PHASE_M);
   }
   /* Skip the start-up and tail transients. */
   for (k = 256; k < PHASE_M - 256; k++)
   {
      double expect = sin(2.0 * M_PI * U[k] / period);
      double e = fabs((double)y[k] - expect);
      if (e > worst)
         worst = e;
      if (e > 2e-4)
         bad++;
      if (fabs(expect) > peak)
         peak = fabs(expect);
   }
   TASK_CHECK(peak > 0.9);
   TASK_CHECK(bad == 0);
   TASK_CHECK(worst <= 2e-4);
   /* Cursor must match the exact rational schedule (independent 21ths). */
   {
      unsigned long long n21 = 0;
      long kk;
      for (kk = 0; kk < PHASE_M; kk++)
         n21 += phase_is57(kk) ? 15u : 14u;
      TASK_CHECK(clock_close(st, 0, n21, 21, 1));
   }
   speex_resampler_destroy(st);
   return 0;
}

static int au_impulse_inverted(void)
{
   const long O = 3000;
   const long Nin = 4 * O;
   SpeexResamplerState *st = mk(2, 2, 3, 8);
   float *in = (float *)calloc(2 * Nin, sizeof(float));
   float *out = (float *)calloc(2 * O, sizeof(float));
   double *U = (double *)calloc(O, sizeof(double));
   long k, end;
   double worst_neg = 0, peak = 0, tail = 0;
   long peak_k = -1;

   TASK_CHECK(st != NULL && in != NULL && out != NULL && U != NULL);
   if (!st || !in || !out || !U)
   {
      free(in); free(out); free(U);
      if (st) speex_resampler_destroy(st);
      return 1;
   }
   /* Channel 0 gets an impulse; channel 1 gets its exact inverse. */
   in[2 * 2000] = 1.0f;
   in[2 * 2000 + 1] = -1.0f;
   /* A ratio schedule that crosses 1x several times, forcing the filter
      window to expand and shrink (magic samples). */
   {
      /* Record U for both channels via a manual per-frame loop, because the
         interleaved driveway does not capture cursors. */
      long feed = 0;
      k = 0;
      while (k < O)
      {
         long blk = k / 400;
         long lim = (blk + 1) * 400;
         long room = (lim - k > 16) ? 16 : lim - k;
         if (room > O - k)
            room = O - k;
         /* Only produce one frame per call so each frame's cursor can be
            recorded exactly (cursor does not advance during a query). */
         {
            long kk;
            for (kk = 0; kk < room; kk++)
            {
               spx_uint32_t one_il, one_ol;
               if (kk == 0)
               {
                  switch (blk % 5)
                  {
                     case 0: TASK_CHECK(set_frac(st, 2, 1) == RESAMPLER_ERR_SUCCESS); break;
                     case 1: TASK_CHECK(set_frac(st, 1, 2) == RESAMPLER_ERR_SUCCESS); break;
                     case 2: TASK_CHECK(set_frac(st, 1, 1) == RESAMPLER_ERR_SUCCESS); break;
                     case 3: TASK_CHECK(set_frac(st, 1, 2) == RESAMPLER_ERR_SUCCESS); break;
                     default: TASK_CHECK(set_frac(st, 2, 1) == RESAMPLER_ERR_SUCCESS); break;
                  }
               }
               U[k + kk] = clock_u(st, 0);
               one_il = (spx_uint32_t)((Nin - feed < 37) ? (Nin - feed) : 37);
               one_ol = 1;
               TASK_CHECK(speex_resampler_process_interleaved_float(st,
                          in + 2 * feed, &one_il, out + 2 * (k + kk),
                          &one_ol) == RESAMPLER_ERR_SUCCESS);
               feed += one_il;
               if (one_ol == 0)
                  break;
            }
            k += kk;
         }
         if (k >= O)
            break;
      }
      end = k;
   }
   TASK_CHECK(end == O);
   /* Both channels finite, exact negatives, impulse not lost. */
   for (k = 0; k < O; k++)
   {
      double a = out[2 * k], b = out[2 * k + 1], d;
      TASK_CHECK(isfinite(a) && isfinite(b));
      d = fabs(a + b);
      if (d > worst_neg)
         worst_neg = d;
      if (fabs(a) > peak)
      {
         peak = fabs(a);
         peak_k = k;
      }
   }
   TASK_CHECK(worst_neg <= 2e-6);
   TASK_CHECK(peak >= 0.2);            /* the impulse survived resizing */
   TASK_CHECK(peak_k >= 0);
   TASK_CHECK(U[peak_k] >= 1800.0 && U[peak_k] <= 2200.0);
   /* Tail has drained (magic samples flushed through the filter). */
   for (k = O - 100; k < O; k++)
      tail += fabs(out[2 * k]);
   TASK_CHECK(tail <= 1e-3);

   free(in);
   free(out);
   free(U);
   speex_resampler_destroy(st);
   return 0;
}

static int au_magic_drain(void)
{
   /* Feed a short burst while the window is shrinking, then supply silence
      and confirm it passes through and fully drains; U stays exact. */
   SpeexResamplerState *st = mk(1, 2, 3, 8);
   static float in[20000];
   static float y[8000];
   double U[8000];
   long i, k = 0, feed = 0, end;
   double energy = 0;

   TASK_CHECK(st != NULL);
   memset(in, 0, sizeof(in));
   for (i = 1000; i < 1200; i++)
      in[i] = (float)(0.7 * sin(0.2 * i));
   TASK_CHECK(speex_resampler_skip_zeros(st) == RESAMPLER_ERR_SUCCESS);
   /* Drive with a schedule that first expands (2/1) then contracts (1/2) and
      back, while feeding short chunks. */
   {
      long kk = 0;
      while (kk < 6000)
      {
         long blk = kk / 300;
         long lim = (blk + 1) * 300;
         long room = (lim - kk > 7) ? 7 : lim - kk;
         spx_uint32_t il, ol;
         unsigned rn = (blk % 3 == 0) ? 2 : ((blk % 3 == 1) ? 1 : 2);
         unsigned rd = (blk % 3 == 0) ? 1 : ((blk % 3 == 1) ? 2 : 3);
         TASK_CHECK(set_frac(st, rn, rd) == RESAMPLER_ERR_SUCCESS);
         if (room > 6000 - kk)
            room = 6000 - kk;
         U[kk] = clock_u(st, 0);
         il = (spx_uint32_t)((20000 - feed < 7) ? (20000 - feed) : 7);
         ol = (spx_uint32_t)room;
         TASK_CHECK(speex_resampler_process_float(st, 0, in + feed, &il, y + kk, &ol) == RESAMPLER_ERR_SUCCESS);
         feed += il;
         kk += ol;
         if (ol == 0 && il == 0)
            break;
      }
      end = kk;
   }
   TASK_CHECK(end == 6000);
   for (k = 0; k < end; k++)
   {
      TASK_CHECK(isfinite(y[k]));
      energy += (double)y[k] * y[k];
   }
   TASK_CHECK(energy > 1.0);          /* burst content made it through */
   /* Last stretch (well after the burst) is silent: drained. */
   {
      double tail = 0;
      for (k = end - 200; k < end; k++)
         tail += fabs(y[k]);
      TASK_CHECK(tail <= 1e-3);
   }
   speex_resampler_destroy(st);
   return 0;
}

/* ============================ streaming =========================== */

static int st_chunk_invariance(void)
{
   const long O = 3000, Nin = 4 * O;
   SpeexResamplerState *st;
   float *in = (float *)calloc(2 * Nin, sizeof(float));
   float *ref = (float *)calloc(2 * O, sizeof(float));
   float *alt = (float *)calloc(2 * O, sizeof(float));
   long i, ra, rb;
   int cfg;
   struct { int chunk, cap; } cfgs[] = { {7, 3}, {113, 1}, {1, 2}, {4096, 4096} };

   TASK_CHECK(in && ref && alt);
   if (!in || !ref || !alt)
   {
      free(in); free(ref); free(alt);
      return 1;
   }
   for (i = 0; i < 2 * Nin; i++)
      in[i] = (float)(0.35 * sin(0.037 * i) + 0.15 * sin(0.19 * i + 0.3));
   /* Reference: whole-block feed, whole capacity, interleaved entry. */
   st = mk(2, 2, 3, 8);
   TASK_CHECK(st != NULL);
   ra = drive_interleaved(st, in, Nin, ref, 0, O, 4096, 4096,
                          sched_apply, sched_bound);
   TASK_CHECK(ra == O);
   speex_resampler_destroy(st);

   for (cfg = 0; cfg < 4; cfg++)
   {
      /* Interleaved entry, split into tiny feeds / tiny output capacity.
         The schedule is keyed by output-frame index, never by call count. */
      st = mk(2, 2, 3, 8);
      TASK_CHECK(st != NULL);
      rb = drive_interleaved(st, in, Nin, alt, 0, O, cfgs[cfg].chunk,
                             cfgs[cfg].cap, sched_apply, sched_bound);
      TASK_CHECK(rb == O);
      speex_resampler_destroy(st);
      for (i = 0; i < 2 * O; i++)
         TASK_CHECK(fabs(ref[i] - alt[i]) <= 2e-6);
   }

   /* Per-channel processing of contiguous buffers must match the
      interleaved result for both channels. */
   {
      float *c0 = (float *)calloc(Nin, sizeof(float));
      float *c1 = (float *)calloc(Nin, sizeof(float));
      float *p0 = (float *)calloc(O, sizeof(float));
      float *p1 = (float *)calloc(O, sizeof(float));
      TASK_CHECK(c0 && c1 && p0 && p1);
      if (c0 && c1 && p0 && p1)
      {
         for (i = 0; i < Nin; i++)
         {
            c0[i] = in[2 * i];
            c1[i] = in[2 * i + 1];
         }
         for (cfg = 0; cfg < 4; cfg++)
         {
            st = mk(2, 2, 3, 8);
            TASK_CHECK(st != NULL);
            TASK_CHECK(drive_chan(st, 0, c0, Nin, p0, 0, O, cfgs[cfg].chunk,
                                  cfgs[cfg].cap, NULL, sched_apply, sched_bound, NULL) == O);
            TASK_CHECK(drive_chan(st, 1, c1, Nin, p1, 0, O, cfgs[cfg].chunk,
                                  cfgs[cfg].cap, NULL, sched_apply, sched_bound, NULL) == O);
            speex_resampler_destroy(st);
            for (i = 0; i < O; i++)
            {
               TASK_CHECK(fabs(ref[2 * i] - p0[i]) <= 2e-6);
               TASK_CHECK(fabs(ref[2 * i + 1] - p1[i]) <= 2e-6);
            }
         }
      }
      free(c0); free(c1); free(p0); free(p1);
   }
   free(in);
   free(ref);
   free(alt);
   return 0;
}

static int st_stride_sentinel(void)
{
   SpeexResamplerState *st = mk(2, 2, 3, 6);
   float in[2 * 4096], *strided, out[4096];
   spx_uint32_t il, ol;
   long i;

   TASK_CHECK(st != NULL);
   for (i = 0; i < 2 * 4096; i++)
      in[i] = (float)(0.3 * sin(0.05 * i));
   /* Set sentinel strides, then let the interleaved entry points save and
      restore them. */
   speex_resampler_set_input_stride(st, 7);
   speex_resampler_set_output_stride(st, 5);
   il = 4096;
   ol = 4096;
   TASK_CHECK(speex_resampler_process_interleaved_float(st, in, &il, out, &ol) == RESAMPLER_ERR_SUCCESS);
   {
      spx_uint32_t si = 0, so = 0;
      speex_resampler_get_input_stride(st, &si);
      speex_resampler_get_output_stride(st, &so);
      TASK_CHECK(si == 7 && so == 5);
   }
   /* Explicit strided input must match the contiguous read. */
   speex_resampler_destroy(st);
   st = mk(1, 2, 3, 6);
   TASK_CHECK(st != NULL);
   strided = (float *)calloc(2 * 4096, sizeof(float));
   TASK_CHECK(strided != NULL);
   {
      float *contig = (float *)calloc(4096, sizeof(float));
      TASK_CHECK(contig != NULL);
      for (i = 0; i < 4096; i++)
      {
         contig[i] = in[2 * i];       /* contiguous channel-0 samples */
         strided[2 * i] = contig[i];  /* same value at stride 2 */
         strided[2 * i + 1] = 1e6f;   /* poison: strided read must skip it */
      }
      {
         float ref[2048], got[2048];
         SpeexResamplerState *s2 = mk(1, 2, 3, 6);
         spx_uint32_t i1 = 4096, o1 = 2048, i2 = 4096, o2 = 2048;
         TASK_CHECK(s2 != NULL);
         TASK_CHECK(speex_resampler_process_float(st, 0, contig, &i1, ref, &o1) == RESAMPLER_ERR_SUCCESS);
         speex_resampler_set_input_stride(s2, 2);
         TASK_CHECK(speex_resampler_process_float(s2, 0, strided, &i2, got, &o2) == RESAMPLER_ERR_SUCCESS);
         TASK_CHECK(i1 == i2 && o1 == o2);
         for (i = 0; i < (long)o1; i++)
            TASK_CHECK(fabs(ref[i] - got[i]) <= 1e-7);
         speex_resampler_destroy(s2);
      }
      free(contig);
   }
   free(strided);
   speex_resampler_destroy(st);
   return 0;
}

static int st_int_vs_float(void)
{
   const long O = 2000, Nin = 4 * O;
   SpeexResamplerState *fp = mk(1, 2, 3, 8);
   SpeexResamplerState *ip = mk(1, 2, 3, 8);
   short *isig = (short *)calloc(Nin, sizeof(short));
   short *iout = (short *)calloc(O, sizeof(short));
   float *fin = (float *)calloc(Nin, sizeof(float));
   float *fout = (float *)calloc(O, sizeof(float));
   long i, k = 0;
   int bad = 0, worst = 0;

   TASK_CHECK(fp && ip && isig && iout && fin && fout);
   if (!fp || !ip || !isig || !iout || !fin || !fout)
   {
      free(isig); free(iout); free(fin); free(fout);
      if (fp) speex_resampler_destroy(fp);
      if (ip) speex_resampler_destroy(ip);
      return 1;
   }
   for (i = 0; i < Nin; i++)
   {
      double v = 900.0 * sin(0.043 * i) + 200.0 * sin(0.21 * i);
      isig[i] = (short)floor(0.5 + v);
      fin[i] = (float)isig[i]; /* float build: same numeric sample value */
   }
   /* Both use the same frame-scheduled ratio. Feed interleaved-by-call. */
   {
      long kf = 0, ki = 0, ff = 0, fi = 0;
      while (kf < O)
      {
         long lim = sched_bound(kf), room = lim - kf;
         spx_uint32_t il, ol;
         if (room > O - kf)
            room = O - kf;
         sched_apply(fp, kf);
         il = (spx_uint32_t)((Nin - ff < 31) ? (Nin - ff) : 31);
         ol = (spx_uint32_t)room;
         TASK_CHECK(speex_resampler_process_float(fp, 0, fin + ff, &il, fout + kf, &ol) == RESAMPLER_ERR_SUCCESS);
         ff += il;
         kf += ol;
      }
      k = kf;
      while (ki < O)
      {
         long lim = sched_bound(ki), room = lim - ki;
         spx_uint32_t il, ol;
         if (room > O - ki)
            room = O - ki;
         sched_apply(ip, ki);
         il = (spx_uint32_t)((Nin - fi < 31) ? (Nin - fi) : 31);
         ol = (spx_uint32_t)room;
         TASK_CHECK(speex_resampler_process_int(ip, 0, isig + fi, &il, iout + ki, &ol) == RESAMPLER_ERR_SUCCESS);
         fi += il;
         ki += ol;
      }
      TASK_CHECK(ki == k);
      /* Apply the original float->int quantization rule manually. */
      for (i = 0; i < O; i++)
      {
         float x = fout[i];
         short q;
         if (x < -32767.5f) q = -32768;
         else if (x > 32766.5f) q = 32767;
         else q = (short)floor(0.5 + x);
         if (abs((int)q - (int)iout[i]) > 1)
            bad++;
         if (abs((int)q - (int)iout[i]) > worst)
            worst = abs((int)q - (int)iout[i]);
      }
      TASK_CHECK(bad == 0);
      TASK_CHECK(worst <= 1);
   }
   free(isig);
   free(iout);
   free(fin);
   free(fout);
   speex_resampler_destroy(fp);
   speex_resampler_destroy(ip);
   return 0;
}

static int st_reset_reuse(void)
{
   SpeexResamplerState *st = mk(1, 2, 3, 6);
   static float in[16000], a[4000], b[4000];
   long i, oa, ob;

   TASK_CHECK(st != NULL);
   for (i = 0; i < 16000; i++)
      in[i] = (float)(0.4 * sin(0.05 * i) + 0.2 * sin(0.31 * i));
   oa = drive_chan(st, 0, in, 16000, a, 0, 1500, 4096, 4096, NULL,
                   sched_apply, sched_bound, NULL);
   TASK_CHECK(oa == 1500);
   TASK_CHECK(speex_resampler_reset_mem(st) == RESAMPLER_ERR_SUCCESS);
   {
      spx_uint64_t w = 1, f = 1;
      TASK_CHECK(speex_resampler_get_precise_clock(st, 0, &w, &f) == RESAMPLER_ERR_SUCCESS);
      TASK_CHECK(w == 0 && f == 0);
   }
   /* Same instance, same input: fresh output and cursor. */
   ob = drive_chan(st, 0, in, 16000, b, 0, 1500, 4096, 4096, NULL,
                   sched_apply, sched_bound, NULL);
   TASK_CHECK(ob == 1500);
   for (i = 0; i < 1500; i++)
      TASK_CHECK(fabs(a[i] - b[i]) <= 1e-7);
   {
      unsigned long long n21 = 0;
      long kk;
      for (kk = 0; kk < 1500; kk++)
         n21 += sched_is57(kk) ? 15u : 14u;
      TASK_CHECK(clock_close(st, 0, n21, 21, 1));
   }
   /* Precise mode remains enabled after reset. */
   {
      spx_uint64_t w, f;
      TASK_CHECK(speex_resampler_get_precise_clock(st, 0, &w, &f) == RESAMPLER_ERR_SUCCESS);
   }
   speex_resampler_destroy(st);
   return 0;
}

/* One/two/six channels, float and int interleaved, with per-channel cursors
   advancing by the same per-frame step. */
static int st_multichannel(void)
{
   static const int nch[3] = { 1, 2, 6 };
   const long O = 2400, Nin = 4 * O;
   int ci, c;
   long i, k;
   float *in = (float *)calloc(6 * Nin, sizeof(float));
   float *ref = (float *)calloc(6 * O, sizeof(float));
   float *alt = (float *)calloc(6 * O, sizeof(float));
   short *iin = (short *)calloc(6 * Nin, sizeof(short));
   short *iref = (short *)calloc(6 * O, sizeof(short));
   short *ialt = (short *)calloc(6 * O, sizeof(short));

   TASK_CHECK(in && ref && alt && iin && iref && ialt);
   if (!in || !ref || !alt || !iin || !iref || !ialt)
   {
      free(in); free(ref); free(alt); free(iin); free(iref); free(ialt);
      return 1;
   }
   for (i = 0; i < 6 * Nin; i++)
   {
      double v = 0.3 * sin(0.041 * i) + 0.2 * cos(0.017 * i);
      in[i] = (float)v;
      iin[i] = (short)floor(0.5 + 8000.0 * v);
   }
   for (ci = 0; ci < 3; ci++)
   {
      int n = nch[ci];
      SpeexResamplerState *st;
      long feed, ol;
      /* Whole-block reference, float interleaved. */
      st = mk(n, 2, 3, 8);
      TASK_CHECK(st != NULL);
      feed = 0;
      k = 0;
      while (k < O)
      {
         long lim = sched_bound(k), room = lim - k;
         spx_uint32_t il, o;
         if (room > O - k)
            room = O - k;
         sched_apply(st, k);
         il = (spx_uint32_t)((Nin - feed < 4096) ? (Nin - feed) : 4096);
         o = (spx_uint32_t)room;
         TASK_CHECK(speex_resampler_process_interleaved_float(st, in + n * feed,
                    &il, ref + n * k, &o) == RESAMPLER_ERR_SUCCESS);
         feed += il;
         k += o;
      }
      /* All per-channel cursors must agree. */
      {
         spx_uint64_t w0 = 0, f0 = 0;
         TASK_CHECK(speex_resampler_get_precise_clock(st, 0, &w0, &f0) == RESAMPLER_ERR_SUCCESS);
         for (c = 1; c < n; c++)
         {
            spx_uint64_t w = 0, f = 0;
            TASK_CHECK(speex_resampler_get_precise_clock(st, (spx_uint32_t)c, &w, &f) == RESAMPLER_ERR_SUCCESS);
            TASK_CHECK(w == w0 && f == f0);
         }
      }
      speex_resampler_destroy(st);
      /* Tiny feeds / capacity, float interleaved. */
      st = mk(n, 2, 3, 8);
      TASK_CHECK(st != NULL);
      TASK_CHECK(drive_interleaved_n(st, in, Nin, alt, 0, O, 7, 2, n,
                                     sched_apply, sched_bound) == O);
      speex_resampler_destroy(st);
      for (i = 0; i < n * O; i++)
         TASK_CHECK(fabs(ref[i] - alt[i]) <= 2e-6);
      /* Int interleaved must match the float result under the original
         quantisation rule. */
      st = mk(n, 2, 3, 8);
      TASK_CHECK(st != NULL);
      feed = 0;
      k = 0;
      while (k < O)
      {
         long lim = sched_bound(k), room = lim - k;
         spx_uint32_t il, o;
         if (room > O - k)
            room = O - k;
         sched_apply(st, k);
         il = (spx_uint32_t)((Nin - feed < 37) ? (Nin - feed) : 37);
         o = (spx_uint32_t)room;
         TASK_CHECK(speex_resampler_process_interleaved_int(st, iin + n * feed,
                    &il, iref + n * k, &o) == RESAMPLER_ERR_SUCCESS);
         feed += il;
         k += o;
      }
      speex_resampler_destroy(st);
      st = mk(n, 2, 3, 8);
      TASK_CHECK(st != NULL);
      feed = 0;
      k = 0;
      while (k < O)
      {
         long lim = sched_bound(k), room = lim - k;
         spx_uint32_t il, o;
         if (room > O - k)
            room = O - k;
         sched_apply(st, k);
         il = (spx_uint32_t)((Nin - feed < 7) ? (Nin - feed) : 7);
         o = (spx_uint32_t)room;
         TASK_CHECK(speex_resampler_process_interleaved_int(st, iin + n * feed,
                    &il, ialt + n * k, &o) == RESAMPLER_ERR_SUCCESS);
         feed += il;
         k += o;
      }
      speex_resampler_destroy(st);
      for (i = 0; i < n * O; i++)
         TASK_CHECK(iref[i] == ialt[i]);
      /* Int output must equal the float path fed the *same quantised*
         samples, under the original float->int rule. */
      {
         SpeexResamplerState *fq = mk(n, 2, 3, 8);
         float *qin = (float *)calloc(n * Nin, sizeof(float));
         float *qout = (float *)calloc(n * O, sizeof(float));
         TASK_CHECK(fq != NULL && qin != NULL && qout != NULL);
         if (fq && qin && qout)
         {
            for (i = 0; i < n * Nin; i++)
               qin[i] = (float)iin[i];
            feed = 0;
            k = 0;
            while (k < O)
            {
               long lim = sched_bound(k), room = lim - k;
               spx_uint32_t il, o;
               if (room > O - k)
                  room = O - k;
               sched_apply(fq, k);
               il = (spx_uint32_t)((Nin - feed < 37) ? (Nin - feed) : 37);
               o = (spx_uint32_t)room;
               TASK_CHECK(speex_resampler_process_interleaved_float(fq, qin + n * feed,
                          &il, qout + n * k, &o) == RESAMPLER_ERR_SUCCESS);
               feed += il;
               k += o;
            }
            speex_resampler_destroy(fq);
            for (i = 0; i < n * O; i++)
            {
               float x = qout[i];
               short q;
               if (x < -32767.5f) q = -32768;
               else if (x > 32766.5f) q = 32767;
               else q = (short)floor(0.5 + x);
               TASK_CHECK(abs((int)q - (int)iref[i]) <= 1);
            }
         }
         free(qin);
         free(qout);
      }
   }
   free(in); free(ref); free(alt);
   free(iin); free(iref); free(ialt);
   return 0;
}

/* ------------------------------------------------------------------ */

const struct task_case task_cases[] = {
   { "arithmetic", "enable_validation", ar_enable_validation },
   { "arithmetic", "zero_and_reset", ar_zero_and_reset },
   { "arithmetic", "single_frame_advance", ar_single_frame_advance },
   { "arithmetic", "no_output_roundtrip", ar_no_output_roundtrip },
   { "arithmetic", "zero_capacity_and_empty", ar_zero_capacity_and_empty },
   { "arithmetic", "precision_2p20", ar_precision_2p20 },
   { "arithmetic", "reject_preserves", ar_reject_preserves },
   { "audio", "sine_phase", au_sine_phase },
   { "audio", "impulse_inverted", au_impulse_inverted },
   { "audio", "magic_drain", au_magic_drain },
   { "streaming", "chunk_invariance", st_chunk_invariance },
   { "streaming", "stride_sentinel", st_stride_sentinel },
   { "streaming", "int_vs_float", st_int_vs_float },
   { "streaming", "multichannel", st_multichannel },
   { "streaming", "reset_reuse", st_reset_reuse }
};

const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
