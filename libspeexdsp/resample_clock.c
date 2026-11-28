/* Copyright (C) 2025 SpeexDSP contributors

   File: resample_clock.c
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

/*
   The precise clock keeps the nominal source cursor

      U = whole + frac/2^64   (input frames)

   as an exact rational accumulator.  Each generated output frame advances it
   by ratio_num/ratio_den, where the ratio is always kept reduced.  The
   per-frame increment is precomputed once per ratio change as

      inc = inc_whole + inc_frac/2^64   (truncated to 64 fractional bits)

   and each frame adds inc to the 64-bit fractional limb, carrying the wrap
   into the whole part.  The truncation error is below 2^-64 per frame, so
   after up to 2^20 frames the accumulated absolute error stays well under
   2^-40 frames, no matter how often the ratio changed in between.  Nothing
   here ever converts U back into a per-ratio denominator, so a later ratio
   change cannot snap an accumulated position onto a different grid.
*/

#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include <stdlib.h>
#include <string.h>

#include "resample_clock.h"

#ifndef FIXED_POINT

static uint32_t clock_gcd(uint32_t a, uint32_t b)
{
   while (b != 0)
   {
      uint32_t t = a % b;
      a = b;
      b = t;
   }
   return a;
}

int spx_clock_ratio_reduce(uint32_t num, uint32_t den,
                           uint32_t *rnum, uint32_t *rden)
{
   uint32_t g;
   if (num == 0 || den == 0)
      return 0;
   g = clock_gcd(num, den);
   num /= g;
   den /= g;
   /* Both reduced terms bounded and 0.5 <= num/den <= 2. */
   if (num > 1000000u || den > 1000000u)
      return 0;
   if ((uint64_t)num * 2u < (uint64_t)den)
      return 0;
   if ((uint64_t)num > (uint64_t)den * 2u)
      return 0;
   if (rnum)
      *rnum = num;
   if (rden)
      *rden = den;
   return 1;
}

SpxResampleClock *spx_clock_create(uint32_t channels)
{
   SpxResampleClock *clk;
   if (channels == 0)
      return NULL;
   clk = (SpxResampleClock *)calloc(1, sizeof(*clk));
   if (!clk)
      return NULL;
   clk->chan = (SpxClockChannel *)calloc(channels, sizeof(*clk->chan));
   if (!clk->chan)
   {
      free(clk);
      return NULL;
   }
   clk->channels = channels;
   clk->enabled = 1;
   clk->input_seen = 0;
   clk->ratio_num = 1;
   clk->ratio_den = 1;
   return clk;
}

void spx_clock_destroy(SpxResampleClock *clk)
{
   if (!clk)
      return;
   free(clk->chan);
   free(clk);
}

void spx_clock_reset(SpxResampleClock *clk)
{
   if (!clk)
      return;
   memset(clk->chan, 0, clk->channels * sizeof(*clk->chan));
   clk->input_seen = 0;
}

void spx_clock_set_ratio(SpxResampleClock *clk, uint32_t num, uint32_t den)
{
   uint64_t rem, q;
   uint32_t limb[4];
   int i;

   if (!clk || num == 0 || den == 0)
      return;
   clk->ratio_num = num;
   clk->ratio_den = den;

   /* inc = num/den as inc_whole + inc_frac/2^64 (truncated). */
   clk->inc_whole = (uint64_t)(num / den);
   rem = (uint64_t)(num % den);

   /* floor(rem * 2^64 / den) via 32-bit limb long division.  rem < den
      <= 1000000, so the quotient fits in 64 bits and every intermediate
      remainder shifted left by 32 fits in 64 bits. */
   limb[0] = 0;
   limb[1] = 0;
   limb[2] = (uint32_t)(rem & 0xffffffffu);
   limb[3] = (uint32_t)(rem >> 32);
   q = 0;
   rem = 0;
   for (i = 3; i >= 0; --i)
   {
      uint64_t cur = (rem << 32) | limb[i];
      q = (q << 32) | (cur / den);
      rem = cur % den;
   }
   clk->inc_frac = q;
}

void spx_clock_mark_input(SpxResampleClock *clk)
{
   if (clk)
      clk->input_seen = 1;
}

int spx_clock_input_seen(const SpxResampleClock *clk)
{
   return clk ? clk->input_seen : 0;
}

int64_t spx_clock_local(const SpxResampleClock *clk, uint32_t channel)
{
   return (int64_t)clk->chan[channel].whole - clk->chan[channel].origin;
}

void spx_clock_set_local(SpxResampleClock *clk, uint32_t channel, int64_t local)
{
   clk->chan[channel].origin = (int64_t)clk->chan[channel].whole - local;
}

void spx_clock_consume(SpxResampleClock *clk, uint32_t channel, uint32_t n)
{
   /* The filter memory slid left by n frames: the same source frame now
      lives n indices earlier, so the integer read index drops by n.  This
      only remaps the window; it does not move the nominal cursor U. */
   clk->chan[channel].origin += (int64_t)n;
}

void spx_clock_advance(SpxResampleClock *clk, uint32_t channel)
{
   SpxClockChannel *c = &clk->chan[channel];
   uint64_t old_frac = c->frac;
   uint64_t sum = old_frac + clk->inc_frac;
   /* Carry from the fractional limb plus the integer increment. */
   c->whole += clk->inc_whole + (sum < old_frac ? 1u : 0u);
   c->frac = sum;
}

void spx_clock_get(const SpxResampleClock *clk, uint32_t channel,
                   uint64_t *whole, uint64_t *frac)
{
   if (whole)
      *whole = clk->chan[channel].whole;
   if (frac)
      *frac = clk->chan[channel].frac;
}

uint64_t spx_clock_fraction(const SpxResampleClock *clk, uint32_t channel)
{
   return clk->chan[channel].frac;
}

#endif /* !FIXED_POINT */
