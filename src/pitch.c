/* Copyright (c) 2007-2008 CSIRO
   Copyright (c) 2007-2009 Xiph.Org Foundation
   Written by Jean-Marc Valin */
/**
   @file pitch.c
   @brief Pitch analysis: original mono stages and channel-linked
          cross-channel-averaged search used by the shared RNNoise engine.
 */

/*
   Redistribution and use in source and binary forms, with or without
   modification, are permitted provided that the following conditions
   are met:

   - Redistributions of source code must retain the above copyright
     notice, this list of conditions and the following disclaimer.

   - Redistributions in binary form must reproduce the above copyright
     notice, this list of conditions and the following disclaimer in the
     documentation and/or other materials provided with the distribution.

   THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS
   ``AS IS'' AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT
   LIMITED TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR
   A PARTICULAR PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT OWNER
   OR CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL,
   EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO,
   PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR
   PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF
   LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING
   NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF THIS
   SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
*/

#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include "pitch.h"
#include "common.h"
#include "celt_lpc.h"
#include "math.h"

/* Mirrors RN_MAX_CHANNELS in rnnoise_engine.h / RN_OBS_MAX_CHANNELS. */
#define PITCH_LINKED_MAX_CH 8

/* Geometry of the two search decimation stages (constant expressions). */
#define LINKED_MAX_PITCH (PITCH_MAX_PERIOD-3*PITCH_MIN_PERIOD) /* 588 */
#define LINKED_X4LEN (PITCH_FRAME_SIZE>>2)                     /* 240 */
#define LINKED_Y4LEN ((PITCH_FRAME_SIZE+LINKED_MAX_PITCH)>>2)  /* 387 */
#define LINKED_MP4 (LINKED_MAX_PITCH>>2)                       /* 147 */
#define LINKED_FLEN (PITCH_FRAME_SIZE>>1)                      /* 480 */
#define LINKED_FMP (LINKED_MAX_PITCH>>1)                       /* 294 */

/* Candidate ranking shared by the mono-equivalent and linked searches.
 *
 * @param xcorr  correlation values for candidate lags
 * @param esq    esq[j] = squared reference sample at index j (i.e. y[j]^2
 *               in the single-channel case, or the cross-channel mean of
 *               y_c[j]^2 for the linked path).  It already holds energy,
 *               unlike the raw @p y of the upstream find_best_pitch.
 *
 * The ranking comparisons and the sliding window-energy recurrence are
 * exactly those of the original float find_best_pitch(); only the source
 * of the window energy is generalized to aggregated statistics.
 */
static void find_best_pitch_energy(opus_val32 *xcorr, const float *esq, int len,
                                   int max_pitch, int *best_pitch)
{
   int i, j;
   float Syy = 1.0f;
   float best_num[2];
   float best_den[2];

   best_num[0] = -1.0f;
   best_num[1] = -1.0f;
   best_den[0] = 0.0f;
   best_den[1] = 0.0f;
   best_pitch[0] = 0;
   best_pitch[1] = 1;
   for (j=0;j<len;j++)
      Syy += esq[j];
   for (i=0;i<max_pitch;i++)
   {
      if (xcorr[i]>0)
      {
         float num;
         float xcorr16 = xcorr[i];
         /* Same 1e-12 scaling as the upstream float path before squaring. */
         xcorr16 *= 1e-12f;
         num = xcorr16*xcorr16;
         if (num*best_den[1] > best_num[1]*Syy)
         {
            if (num*best_den[0] > best_num[0]*Syy)
            {
               best_num[1] = best_num[0];
               best_den[1] = best_den[0];
               best_pitch[1] = best_pitch[0];
               best_num[0] = num;
               best_den[0] = Syy;
               best_pitch[0] = i;
            } else {
               best_num[1] = num;
               best_den[1] = Syy;
               best_pitch[1] = i;
            }
         }
      }
      Syy += esq[i+len] - esq[i];
      Syy = MAX32(1.0f, Syy);
   }
}

static void celt_fir5(const opus_val16 *x,
         const opus_val16 *num,
         opus_val16 *y,
         int N,
         opus_val16 *mem)
{
   int i;
   opus_val16 num0, num1, num2, num3, num4;
   opus_val32 mem0, mem1, mem2, mem3, mem4;
   num0=num[0];
   num1=num[1];
   num2=num[2];
   num3=num[3];
   num4=num[4];
   mem0=mem[0];
   mem1=mem[1];
   mem2=mem[2];
   mem3=mem[3];
   mem4=mem[4];
   for (i=0;i<N;i++)
   {
      opus_val32 sum = SHL32(EXTEND32(x[i]), SIG_SHIFT);
      sum = MAC16_16(sum,num0,mem0);
      sum = MAC16_16(sum,num1,mem1);
      sum = MAC16_16(sum,num2,mem2);
      sum = MAC16_16(sum,num3,mem3);
      sum = MAC16_16(sum,num4,mem4);
      mem4 = mem3;
      mem3 = mem2;
      mem2 = mem1;
      mem1 = mem0;
      mem0 = x[i];
      y[i] = ROUND16(sum, SIG_SHIFT);
   }
   mem[0]=mem0;
   mem[1]=mem1;
   mem[2]=mem2;
   mem[3]=mem3;
   mem[4]=mem4;
}

void pitch_decimate(const celt_sig *x, opus_val16 *x_lp, int len)
{
   int i;
   for (i=1;i<len>>1;i++)
      x_lp[i] = SHR32(HALF32(HALF32(x[(2*i-1)]+x[(2*i+1)])+x[2*i]), 0);
   x_lp[0] = SHR32(HALF32(HALF32(x[1])+x[0]), 0);
}

void pitch_lpc_from_ac(opus_val32 *ac, opus_val16 lpc2[5])
{
   int i;
   opus_val16 tmp=Q15ONE;
   opus_val16 lpc[4];
   opus_val16 c1 = QCONST16(.8f,15);

   /* Noise floor -40 dB */
   ac[0] *= 1.0001f;
   /* Lag windowing */
   for (i=1;i<=4;i++)
      ac[i] -= ac[i]*(.008f*i)*(.008f*i);

   _celt_lpc(lpc, ac, 4);
   for (i=0;i<4;i++)
   {
      tmp = MULT16_16_Q15(QCONST16(.9f,15), tmp);
      lpc[i] = MULT16_16_Q15(lpc[i], tmp);
   }
   /* Add a zero */
   lpc2[0] = lpc[0] + QCONST16(.8f,SIG_SHIFT);
   lpc2[1] = lpc[1] + MULT16_16_Q15(c1,lpc[0]);
   lpc2[2] = lpc[2] + MULT16_16_Q15(c1,lpc[1]);
   lpc2[3] = lpc[3] + MULT16_16_Q15(c1,lpc[2]);
   lpc2[4] = MULT16_16_Q15(c1,lpc[3]);
}

void pitch_lpc_coeffs(const opus_val16 *x_lp, int n, opus_val16 lpc2[5])
{
   opus_val32 ac[5];
   _celt_autocorr((opus_val16 *)x_lp, ac, NULL, 0,
                  4, n);
   pitch_lpc_from_ac(ac, lpc2);
}

void pitch_whiten(opus_val16 *x_lp, const opus_val16 lpc2[5], int n)
{
   opus_val16 mem[5]={0,0,0,0,0};
   celt_fir5(x_lp, lpc2, x_lp, n, mem);
}

void celt_pitch_xcorr(const opus_val16 *_x, const opus_val16 *_y,
      opus_val32 *xcorr, int len, int max_pitch)
{
   int i;
   /*The EDSP version requires that max_pitch is at least 1, and that _x is
      32-bit aligned.
     Since it's hard to put asserts in assembly, put them here.*/
   celt_assert(max_pitch>0);
   celt_assert((((unsigned char *)_x-(unsigned char *)NULL)&3)==0);
   for (i=0;i<max_pitch-3;i+=4)
   {
      opus_val32 sum[4]={0,0,0,0};
      xcorr_kernel(_x, _y+i, sum, len);
      xcorr[i]=sum[0];
      xcorr[i+1]=sum[1];
      xcorr[i+2]=sum[2];
      xcorr[i+3]=sum[3];
   }
   /* In case max_pitch isn't a multiple of 4, do non-unrolled version. */
   for (;i<max_pitch;i++)
   {
      opus_val32 sum;
      sum = celt_inner_prod(_x, _y+i, len);
      xcorr[i] = sum;
   }
}

#ifndef FIXED_POINT
static opus_val16 compute_pitch_gain_float(opus_val32 xy, opus_val32 xx, opus_val32 yy)
{
   return xy/sqrt(1+xx*yy);
}
#endif

static const int second_check[16] = {0, 0, 3, 2, 3, 2, 5, 2, 3, 2, 3, 2, 5, 2, 3, 2};

/* Linked version of remove_doubling().  The geometry and decision rules
 * are unchanged; every inner product/energy is the cross-channel mean at
 * the same time indices.  For C==1 the arithmetic is the original
 * single-channel sequence. */
static opus_val16 linked_remove_doubling(const float *const w[], int C,
      int *T0_, int prev_period, opus_val16 prev_gain)
{
   int k, i, T, T0;
   opus_val16 g, g0, pg;
   opus_val32 xy,xx,yy;
   opus_val32 best_xy, best_yy;
   int offset;
   int minperiod0;
   opus_val32 yy_lookup[PITCH_MAX_PERIOD/2+1];

   minperiod0 = PITCH_MIN_PERIOD;
   {
      int maxperiod = PITCH_MAX_PERIOD/2;
      int minperiod = PITCH_MIN_PERIOD/2;
      int N = PITCH_FRAME_SIZE/2;
      *T0_ /= 2;
      prev_period /= 2;
      if (*T0_>=maxperiod)
         *T0_=maxperiod-1;

      T = T0 = *T0_;
      {
         opus_val32 xxc=0, xyc=0;
         int c;
         for (c=0;c<C;c++) {
            const float *x = w[c] + maxperiod;
            opus_val32 a=0, b=0;
            for (i=0;i<N;i++) {
               a = MAC16_16(a, x[i], x[i]);
               b = MAC16_16(b, x[i], x[i-T0]);
            }
            xxc += a;
            xyc += b;
         }
         xx = xxc/C;
         xy = xyc/C;
      }
      yy_lookup[0] = xx;
      yy = xx;
      for (i=1;i<=maxperiod;i++)
      {
         opus_val32 inc=0;
         int c;
         for (c=0;c<C;c++) {
            const float *x = w[c] + maxperiod;
            inc += MULT16_16(x[-i],x[-i]) - MULT16_16(x[N-i],x[N-i]);
         }
         yy = yy + inc/C;
         yy_lookup[i] = MAX32(0, yy);
      }
      yy = yy_lookup[T0];
      best_xy = xy;
      best_yy = yy;
      g = g0 = compute_pitch_gain_float(xy, xx, yy);
      /* Look for any pitch at T/k */
      for (k=2;k<=15;k++)
      {
         int T1, T1b;
         opus_val16 g1;
         opus_val16 cont=0;
         opus_val16 thresh;
         T1 = (2*T0+k)/(2*k);
         if (T1 < minperiod)
            break;
         /* Look for another strong correlation at T1b */
         if (k==2)
         {
            if (T1+T0>maxperiod)
               T1b = T0;
            else
               T1b = T0+T1;
         } else
         {
            T1b = (2*second_check[k]*T0+k)/(2*k);
         }
         {
            opus_val32 ac1=0, ac2=0;
            int c;
            for (c=0;c<C;c++) {
               const float *x = w[c] + maxperiod;
               ac1 += celt_inner_prod(x, &x[-T1], N);
               ac2 += celt_inner_prod(x, &x[-T1b], N);
            }
            xy = HALF32(ac1/C + ac2/C);
         }
         yy = HALF32(yy_lookup[T1] + yy_lookup[T1b]);
         g1 = compute_pitch_gain_float(xy, xx, yy);
         if (abs(T1-prev_period)<=1)
            cont = prev_gain;
         else if (abs(T1-prev_period)<=2 && 5*k*k < T0)
            cont = HALF16(prev_gain);
         else
            cont = 0;
         thresh = MAX16(QCONST16(.3f,15), MULT16_16_Q15(QCONST16(.7f,15),g0)-cont);
         /* Bias against very high pitch (very short period) to avoid false-positives
            due to short-term correlation */
         if (T1<3*minperiod)
            thresh = MAX16(QCONST16(.4f,15), MULT16_16_Q15(QCONST16(.85f,15),g0)-cont);
         else if (T1<2*minperiod)
            thresh = MAX16(QCONST16(.5f,15), MULT16_16_Q15(QCONST16(.9f,15),g0)-cont);
         if (g1 > thresh)
         {
            best_xy = xy;
            best_yy = yy;
            T = T1;
            g = g1;
         }
      }
      best_xy = MAX32(0, best_xy);
      if (best_yy <= best_xy)
         pg = Q15ONE;
      else
         pg = best_xy/(best_yy+1);

      {
         opus_val32 xcorr[3];
         for (k=0;k<3;k++) {
            opus_val32 s=0;
            int c;
            for (c=0;c<C;c++) {
               const float *x = w[c] + maxperiod;
               s += celt_inner_prod(x, x-(T+k-1), N);
            }
            xcorr[k] = s/C;
         }
         if ((xcorr[2]-xcorr[0]) > MULT16_32_Q15(QCONST16(.7f,15),xcorr[1]-xcorr[0]))
            offset = 1;
         else if ((xcorr[0]-xcorr[2]) > MULT16_32_Q15(QCONST16(.7f,15),xcorr[1]-xcorr[2]))
            offset = -1;
         else
            offset = 0;
      }
      if (pg > g)
         pg = g;
      *T0_ = 2*T+offset;

      if (*T0_<minperiod0)
         *T0_=minperiod0;
      return pg;
   }
}

opus_val16 rn_pitch_analyze_linked(const float *const w[], int C,
                                   int *pitch_index,
                                   int prev_period, opus_val16 prev_gain)
{
   int i;
   int best_pitch[2]={0,0};
   int offset;
   int pitch_raw;
   /* Coarse search with 4x decimation of the already 2x-decimated buffer. */
   {
      float x_lp4[PITCH_LINKED_MAX_CH][LINKED_X4LEN];
      float y_lp4[PITCH_LINKED_MAX_CH][LINKED_Y4LEN];
      opus_val32 xc[PITCH_LINKED_MAX_CH][LINKED_MP4];
      opus_val32 xcorr[LINKED_MP4];
      float esq[LINKED_Y4LEN];
      for (int c=0;c<C;c++) {
         const float *xl = w[c] + (PITCH_MAX_PERIOD>>1);
         for (i=0;i<LINKED_X4LEN;i++) x_lp4[c][i] = xl[2*i];
         for (i=0;i<LINKED_Y4LEN;i++) y_lp4[c][i] = w[c][2*i];
         celt_pitch_xcorr(x_lp4[c], y_lp4[c], xc[c], LINKED_X4LEN, LINKED_MP4);
      }
      for (i=0;i<LINKED_MP4;i++) {
         opus_val32 s=0;
         int c;
         for (c=0;c<C;c++) s += xc[c][i];
         xcorr[i] = s/C;
      }
      for (i=0;i<LINKED_Y4LEN;i++) {
         opus_val32 s=0;
         int c;
         for (c=0;c<C;c++) s += MULT16_16(y_lp4[c][i],y_lp4[c][i]);
         esq[i] = s/C;
      }
      find_best_pitch_energy(xcorr, esq, LINKED_X4LEN, LINKED_MP4, best_pitch);
   }
   /* Finer search with 2x decimation (the buffer rate itself). */
   {
      opus_val32 xcorr[LINKED_FMP];
      float esq[LINKED_FLEN+LINKED_FMP];
      for (i=0;i<LINKED_FMP;i++)
      {
         xcorr[i] = 0;
         if (abs(i-2*best_pitch[0])>2 && abs(i-2*best_pitch[1])>2)
            continue;
         {
            opus_val32 s=0;
            int c;
            const float *xl;
            for (c=0;c<C;c++) {
               xl = w[c] + (PITCH_MAX_PERIOD>>1);
               s += celt_inner_prod(xl, w[c]+i, LINKED_FLEN);
            }
            xcorr[i] = s/C;
         }
      }
      for (i=0;i<LINKED_FLEN+LINKED_FMP;i++) {
         opus_val32 s=0;
         int c;
         for (c=0;c<C;c++) s += MULT16_16(w[c][i],w[c][i]);
         esq[i] = s/C;
      }
      find_best_pitch_energy(xcorr, esq, LINKED_FLEN, LINKED_FMP, best_pitch);
      /* Refine by pseudo-interpolation */
      if (best_pitch[0]>0 && best_pitch[0]<LINKED_FMP-1)
      {
         opus_val32 a, b, c;
         a = xcorr[best_pitch[0]-1];
         b = xcorr[best_pitch[0]];
         c = xcorr[best_pitch[0]+1];
         if ((c-a) > MULT16_32_Q15(QCONST16(.7f,15),b-a))
            offset = 1;
         else if ((a-c) > MULT16_32_Q15(QCONST16(.7f,15),b-c))
            offset = -1;
         else
            offset = 0;
      } else {
         offset = 0;
      }
      pitch_raw = 2*best_pitch[0]-offset;
   }
   *pitch_index = PITCH_MAX_PERIOD - pitch_raw;
   return linked_remove_doubling(w, C, pitch_index, prev_period, prev_gain);
}
