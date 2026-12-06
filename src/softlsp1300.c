/*---------------------------------------------------------------------------*\

  FILE........: softlsp1300.c
  AUTHOR......: Codec 2 contributors
  DATE CREATED: 2026

  Soft line spectral pair (LSP) decoding for the 1300 bit/s mode.

  Given per-bit log likelihood ratios (LLRs) from a demodulator this
  builds a bounded 10-stage chain over the scalar LSP codebooks, applies
  the inter-LSP minimum spacing constraints as transition rules and
  returns the marginal posterior expected frequency of each LSP.  The
  voicing, pitch (Wo) and energy fields keep their ordinary hard sign
  decisions, and the resulting endpoint is fed through the regular 1300
  mode interpolation and synthesis path exactly once per frame.

  LLR convention: a positive LLR means bit value 0 is more likely, a
  negative LLR means bit value 1 is more likely, zero is treated as the
  hard bit 0.  Input LLRs are clipped to [-30, 30] before use.

  The chain runs in double precision log space with per-stage
  normalisation (log-sum-exp with max subtraction), so exp() is only ever
  called on non-positive differences: saturated finite LLRs, all-zero
  LLRs and near-deterministic single-path posteriors all stay numerically
  safe, without enumerating the 10-D combinations.  The public inputs and
  outputs remain float.

\*---------------------------------------------------------------------------*/

/*
  All rights reserved.

  This program is free software; you can redistribute it and/or modify
  it under the terms of the GNU Lesser General Public License version 2.1, as
  published by the Free Software Foundation.  This program is
  distributed in the hope that it will be useful, but WITHOUT ANY
  WARRANTY; without even the implied warranty of MERCHANTABILITY or
  FITNESS FOR A PARTICULAR PURPOSE.  See the GNU General Public
  License for more details.

  You should have received a copy of the GNU Lesser General Public License
  along with this program; if not, see <http://www.gnu.org/licenses/>.
*/

#include <math.h>

#include "codec2.h"
#include "codec2_internal.h"
#include "defines.h"
#include "quantise.h"

#define SOFT1300_NBITS 52
#define SOFT1300_LLR_LIMIT 30.0
#define SOFT1300_PRIOR_SIGMA 200.0

#define SOFT1300_MAX_M 16

static float clip_float(float x, float limit) {
  if (x > limit) return limit;
  if (x < -limit) return -limit;
  return x;
}

static int natural_to_gray(int x) { return (x >> 1) ^ x; }

static int gray_to_natural(int g) {
  int n = g;
  while (g >>= 1) n ^= g;
  return n;
}

/* hard decision for a bit field, MSB first; zero LLR maps to bit 0 */
static int hard_field_index(const float *llr, int offset, int width, int gray) {
  int code = 0, b;
  for (b = 0; b < width; b++) {
    code <<= 1;
    if (llr[offset + b] < 0.0f) code |= 1;
  }
  return gray ? gray_to_natural(code) : code;
}

/* log bit-pattern weight of one candidate index: sum of
   (1 - 2b) * LLR / 2 over the field's bits, with the on-line candidate
   bit pattern generated in natural or Gray coding as configured */
static double field_bit_logw(const double *llr, int offset, int width,
                             int gray, int index) {
  int code = gray ? natural_to_gray(index) : index;
  double sum = 0.0;
  int b;
  for (b = 0; b < width; b++) {
    int bit = (code >> (width - 1 - b)) & 1;
    sum += bit ? -0.5 * llr[offset + b] : 0.5 * llr[offset + b];
  }
  return sum;
}

/* log(sum_i exp(x_i))) with max subtraction; valid[i]==0 skips a term.
   Only exp() of non-positive differences is evaluated, so this can
   neither overflow nor need a fixed clip; returns -inf if no term. */
static double log_sum_exp(const double *x, int n, const int *valid) {
  double m = -INFINITY;
  double sum = 0.0;
  int i;
  for (i = 0; i < n; i++) {
    if (valid[i] && x[i] > m) m = x[i];
  }
  if (!isfinite(m)) return -INFINITY;
  for (i = 0; i < n; i++) {
    if (valid[i]) sum += exp(x[i] - m); /* x[i]-m <= 0 */
  }
  return m + log(sum);
}

/*---------------------------------------------------------------------------*\

  FUNCTION....: codec2_decode_soft_1300

  Soft LSP decode of one 52 bit, 40ms 1300 mode frame into 320 speech
  samples.  Returns 0 on success and -1 on any invalid argument, in which
  case the decoder state, outputs and diagnostics are untouched.

\*---------------------------------------------------------------------------*/

int codec2_decode_soft_1300(struct CODEC2 *c2, short speech[], const float *llr,
                            int nbits, float *lsp_hz) {
  double a[SOFT1300_NBITS];
  MODEL model[4];
  float lsp_end[LPC_ORD];
  double ftab[LPC_ORD][SOFT1300_MAX_M];
  double logw[LPC_ORD][SOFT1300_MAX_M];
  double la[LPC_ORD][SOFT1300_MAX_M]; /* log forward masses, normalised  */
  double lb[LPC_ORD][SOFT1300_MAX_M]; /* log backward suffix masses      */
  int valid[SOFT1300_MAX_M];
  double prior_hz[LPC_ORD];
  int msize[LPC_ORD];
  int foff[LPC_ORD];
  int i, k, j;
  int offset, Wo_index, e_index;
  float e3, llr_clip[SOFT1300_NBITS];
  double norm;

  /* argument validation: nothing in the instance is touched on failure */

  if (c2 == NULL || speech == NULL || llr == NULL) return -1;
  if (!CODEC2_MODE_ACTIVE(CODEC2_MODE_1300, c2->mode)) return -1;
  if (nbits != SOFT1300_NBITS) return -1;
  for (i = 0; i < SOFT1300_NBITS; i++) {
    if (!isfinite(llr[i])) return -1;
  }

  /* private clipped copy: the caller's LLR address is never retained */

  for (i = 0; i < SOFT1300_NBITS; i++) {
    llr_clip[i] = clip_float(llr[i], (float)SOFT1300_LLR_LIMIT);
    a[i] = (double)llr_clip[i];
  }

  /* field layout matches the current 1300 bit allocation:
     4 voicing bits, 7 Wo bits, 5 energy bits, then 10 scalar LSP fields */

  for (i = 0; i < 4; i++) model[i].voiced = (llr_clip[i] < 0.0f);

  Wo_index = hard_field_index(llr_clip, 4, WO_BITS, c2->gray);
  model[3].Wo = decode_Wo(&c2->c2const, Wo_index, WO_BITS);
  model[3].L = PI / model[3].Wo;

  e_index = hard_field_index(llr_clip, 4 + WO_BITS, E_BITS, c2->gray);
  e3 = decode_energy(e_index, E_BITS);

  offset = 4 + WO_BITS + E_BITS; /* first LSP field bit offset */
  for (i = 0; i < LPC_ORD; i++) {
    msize[i] = lsp_cb[i].m;
    foff[i] = offset;
    offset += lsp_bits(i);
  }
  /* layout must stay identical to the packed 1300 frame */
  if (offset != SOFT1300_NBITS) return -1;

  /* per-candidate univariate log weights.  The prior p_i is the last
     endpoint actually committed by this instance, in Hz; the initial
     history is the one installed by codec2_create() */

  for (i = 0; i < LPC_ORD; i++) {
    prior_hz[i] = (double)c2->prev_lsps_dec[i] * (4000.0 / PI);
    for (k = 0; k < msize[i]; k++) {
      double f = (double)lsp_cb[i].cb[k * lsp_cb[i].k];
      double d = f - prior_hz[i];
      ftab[i][k] = f;
      logw[i][k] =
          field_bit_logw(a, foff[i], lsp_bits(i), c2->gray, k) -
          (d * d) / (2.0 * SOFT1300_PRIOR_SIGMA * SOFT1300_PRIOR_SIGMA);
    }
  }

  /* forward pass in log space, normalised at every stage: a bounded
     chain rather than an enumeration of 10-D combinations */

  /* stage 0: every candidate is legal, normalise its log masses */
  {
    double m = -INFINITY, sum = 0.0;
    for (k = 0; k < msize[0]; k++) {
      la[0][k] = logw[0][k];
      if (la[0][k] > m) m = la[0][k];
    }
    if (!isfinite(m)) return -1;
    for (k = 0; k < msize[0]; k++) sum += exp(la[0][k] - m);
    norm = m + log(sum);
    for (k = 0; k < msize[0]; k++) la[0][k] -= norm;
  }

  for (i = 1; i < LPC_ORD; i++) {
    double min_sep = (i < 4) ? 50.0 : 100.0;
    for (k = 0; k < msize[i]; k++) {
      double terms[SOFT1300_MAX_M];
      for (j = 0; j < msize[i - 1]; j++) {
        valid[j] = (la[i - 1][j] != -INFINITY) &&
                   (ftab[i][k] - ftab[i - 1][j] >= min_sep);
        terms[j] = la[i - 1][j] + logw[i][k];
      }
      la[i][k] = log_sum_exp(terms, msize[i - 1], valid);
    }
    /* normalise this stage so its log masses stay at or below zero */
    {
      double m = -INFINITY, sum = 0.0;
      for (k = 0; k < msize[i]; k++)
        if (la[i][k] > m) m = la[i][k];
      if (!isfinite(m)) {
        /* no legal path through the chain: do not advance the instance */
        return -1;
      }
      for (k = 0; k < msize[i]; k++) sum += exp(la[i][k] - m);
      norm = m + log(sum);
      for (k = 0; k < msize[i]; k++) la[i][k] -= norm;
    }
  }

  /* backward pass in log space, carrying the suffix log mass under the
     same spacing constraints */

  for (k = 0; k < msize[LPC_ORD - 1]; k++) lb[LPC_ORD - 1][k] = 0.0;

  for (i = LPC_ORD - 2; i >= 0; i--) {
    double min_sep = (i + 1 < 4) ? 50.0 : 100.0;
    for (k = 0; k < msize[i]; k++) {
      double terms[SOFT1300_MAX_M];
      for (j = 0; j < msize[i + 1]; j++) {
        valid[j] = (ftab[i + 1][j] - ftab[i][k] >= min_sep);
        terms[j] = logw[i + 1][j] + lb[i + 1][j];
      }
      lb[i][k] = log_sum_exp(terms, msize[i + 1], valid);
    }
  }

  /* marginal posterior expectations from the log joint masses; the
     per-stage max subtraction keeps every exp() argument non-positive */

  float expected_hz[LPC_ORD];
  for (i = 0; i < LPC_ORD; i++) {
    double joint[SOFT1300_MAX_M];
    double m = -INFINITY, sum = 0.0, expected = 0.0;
    for (k = 0; k < msize[i]; k++) {
      joint[k] = (la[i][k] != -INFINITY && isfinite(lb[i][k]))
                     ? la[i][k] + lb[i][k]
                     : -INFINITY;
      if (joint[k] > m) m = joint[k];
    }
    if (!isfinite(m)) return -1;
    for (k = 0; k < msize[i]; k++) {
      double w = exp(joint[k] - m);
      sum += w;
      expected += w * ftab[i][k];
    }
    if (sum <= 0.0) return -1;
    expected_hz[i] = (float)(expected / sum);
  }

  /* all ten marginals succeeded: publish outputs only now, so a failed
     call never leaves a partially written lsp_hz or advances state */
  for (i = 0; i < LPC_ORD; i++) {
    /* the expectation of an ordered distribution keeps the spacing; no
       sorting or bandwidth expansion is applied to it */
    lsp_end[i] = expected_hz[i] * (PI / 4000.0f);
    if (lsp_hz != NULL) lsp_hz[i] = expected_hz[i];
  }

  /* regular 1300 interpolation, LPC recovery and speech synthesis; this
     also commits the endpoint and advances every decoder state once */

  synthesise_1300_lsps(c2, speech, model, lsp_end, e3);

  return 0;
}
