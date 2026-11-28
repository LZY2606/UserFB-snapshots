/* Copyright (C) 2025 SpeexDSP contributors

   File: resample_clock.h
   Precise rational output clock for the resampler

   Redistribution and use in source and binary forms, with or without
   modification, are permitted provided that the following conditions are
   met:

   1. Redistributions of source code must retain the above copyright notice,
   this list of conditions and the following disclaimer.

   2. Redistributions in binary form must reproduce the above copyright
   notice, this list of conditions and the following disclaimer in the
   documentation and/or other materials provided with the distribution.

   3. The name of the author may not be used to endorse or promote products
   derived from this software without specific prior written permission.

   THIS SOFTWARE IS PROVIDED BY THE AUTHOR ``AS IS'' AND ANY EXPRESS OR
   IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE IMPLIED WARRANTIES
   OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE
   DISCLAIMED. IN NO EVENT SHALL THE AUTHOR BE LIABLE FOR ANY DIRECT,
   INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES
   (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR
   SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION)
   HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT,
   STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN
   ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE
   POSSIBILITY OF SUCH DAMAGE.
*/

#ifndef RESAMPLE_CLOCK_H
#define RESAMPLE_CLOCK_H

#include <stdint.h>

#ifdef FIXED_POINT
/* The precise clock is only defined for floating-point builds.  The type is
   still declared so that the resampler state can carry an (always empty)
   pointer without conditional compilation in the structure definition, and
   the handful of entry points used outside #ifndef FIXED_POINT compile to
   no-ops (the pointer is always NULL in fixed-point builds). */
typedef struct SpxResampleClock_ SpxResampleClock;

static int spx_clock_ratio_reduce(uint32_t num, uint32_t den,
                                  uint32_t *rnum, uint32_t *rden)
{
   (void)num; (void)den; (void)rnum; (void)rden;
   return 0;
}
static void spx_clock_destroy(SpxResampleClock *clk) { (void)clk; }
static void spx_clock_set_ratio(SpxResampleClock *clk, uint32_t num, uint32_t den)
{
   (void)clk; (void)num; (void)den;
}
static int spx_clock_input_seen(const SpxResampleClock *clk)
{
   (void)clk;
   return 0;
}
#else

/* One clock channel.

   The nominal source cursor U is stored as an exact fixed-point value:
      U = whole + frac / 2^64    (in input frames)
   and `origin` maps it to the integer read index used by the FIR kernel:
      local = whole - origin
   `frac` is the fractional part used for the interpolation coefficient.
   Keeping U itself independent of the integer read index is what makes a
   ratio change leave the accumulated fractional position untouched. */
typedef struct {
   uint64_t whole;
   uint64_t frac;
   int64_t  origin;
} SpxClockChannel;

struct SpxResampleClock_ {
   int enabled;
   int input_seen;
   uint32_t channels;
   uint32_t ratio_num;   /* reduced */
   uint32_t ratio_den;   /* reduced */
   /* Per-output-frame increment: ratio_num/ratio_den expressed as
      inc_whole + inc_frac/2^64, truncated to 64 fractional bits. */
   uint64_t inc_whole;
   uint64_t inc_frac;
   SpxClockChannel *chan;
};
typedef struct SpxResampleClock_ SpxResampleClock;

#endif /* FIXED_POINT */

#ifdef __cplusplus
extern "C" {
#endif

/* Validate and reduce a rational ratio for precise mode.  Returns 1 when the
   reduced numerator and denominator are both at most 1000000 and the ratio
   lies in [0.5, 2].  rnum/rden are only written on success. */
int spx_clock_ratio_reduce(uint32_t num, uint32_t den,
                           uint32_t *rnum, uint32_t *rden);

#ifndef FIXED_POINT
SpxResampleClock *spx_clock_create(uint32_t channels);
void spx_clock_destroy(SpxResampleClock *clk);

/* Clear all history and cursors; enabled state and current ratio survive. */
void spx_clock_reset(SpxResampleClock *clk);

/* Change the ratio used by subsequent advances.  The cursor is not moved. */
void spx_clock_set_ratio(SpxResampleClock *clk, uint32_t num, uint32_t den);

void spx_clock_mark_input(SpxResampleClock *clk);
int  spx_clock_input_seen(const SpxResampleClock *clk);

/* Integer source index of the next output window, relative to the current
   input buffer. */
int64_t spx_clock_local(const SpxResampleClock *clk, uint32_t channel);

/* Re-anchor the integer read index after the filter memory was rearranged.
   The nominal cursor U is not changed. */
void spx_clock_set_local(SpxResampleClock *clk, uint32_t channel, int64_t local);

/* Account for `n` input frames being consumed (memory sliding left). */
void spx_clock_consume(SpxResampleClock *clk, uint32_t channel, uint32_t n);

/* Advance U by ratio_num/ratio_den after one output frame was produced. */
void spx_clock_advance(SpxResampleClock *clk, uint32_t channel);

void spx_clock_get(const SpxResampleClock *clk, uint32_t channel,
                   uint64_t *whole, uint64_t *frac);
uint64_t spx_clock_fraction(const SpxResampleClock *clk, uint32_t channel);
#endif /* !FIXED_POINT */

#ifdef __cplusplus
}
#endif

#endif /* RESAMPLE_CLOCK_H */
