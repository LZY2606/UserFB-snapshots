/*---------------------------------------------------------------------------*\

  FILE........: softlsp.c
  AUTHOR......: soft LSP decoding for Codec2 1300 bit/s
  DATE CREATED: 2026

  Soft (LLR driven) line spectrum pair decoding for the 1300 bit/s
  mode.

  The ten scalar LSP fields are decoded jointly rather than by hard
  sign decisions.  For each candidate k of field i the codebook gives
  a frequency f_i(k); the bit pattern of the candidate follows the
  instance natural/Gray rule.  Its unnormalised log weight combines
  the LLR evidence of its bits with a Gaussian temporal prior centred
  on the previous committed endpoint:

      log w_i(k) = sum_b (1 - 2 b) LLR_b / 2
                   - (f_i(k) - p_i)^2 / (2 * 200^2)

  Legal ten-element chains must satisfy f_i - f_{i-1} >= 50 Hz for
  i = 1..3 and >= 100 Hz for i = 4..9.  A bounded forward/backward
  pass over the per-field codebooks yields the marginal posterior
  probability of every candidate, and each reported endpoint is the
  marginal expectation.  The ten-dimensional joint space is never
  enumerated.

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

#include "softlsp.h"

#include <math.h>

#include "defines.h"
#include "quantise.h"

#define SOFT_LSP_ORDER LPC_ORD          /* ten scalar LSP fields          */
#define SOFT_LSP_PRIOR_SIGMA_HZ 200.0f  /* temporal prior width           */
#define SOFT_LSP_SEP_LOW_HZ 50.0f       /* min gap, fields 1..3           */
#define SOFT_LSP_SEP_HIGH_HZ 100.0f     /* min gap, fields 4..9           */
#define SOFT_LSP_MAX_CAND 16            /* largest scalar codebook        */
#define SOFT_LSP_LOG_ZERO (-1e30f)      /* finite stand-in for log(0)     */

/* bit position of the first LSP field in the 1300 bit/s frame:
   4 voicing + WO_BITS pitch + E_BITS energy */
#define SOFT_LSP_BASE (4 + WO_BITS + E_BITS)

static float soft_lsp_sep_hz(int field) {
  return field < 4 ? SOFT_LSP_SEP_LOW_HZ : SOFT_LSP_SEP_HIGH_HZ;
}

/* natural/Gray bit pattern of candidate k, MSB first within the field */
static int soft_lsp_candidate_bit(int k, int field_width, int bit_in_field,
                                  int gray) {
  int encoded = gray ? ((k >> 1) ^ k) : k;
  return (encoded >> (field_width - 1 - bit_in_field)) & 1;
}

/* log(sum_j exp(x_j)) computed in a bounded way; x is a row of n
   values that may contain SOFT_LSP_LOG_ZERO. */
static float soft_lsp_log_sum_exp(const float *x, int n) {
  float m = SOFT_LSP_LOG_ZERO;
  float sum = 0.0f;
  int i;

  for (i = 0; i < n; i++)
    if (x[i] > m) m = x[i];
  if (m <= SOFT_LSP_LOG_ZERO / 2) return SOFT_LSP_LOG_ZERO;

  for (i = 0; i < n; i++)
    if (x[i] > SOFT_LSP_LOG_ZERO / 2) sum += expf(x[i] - m);

  return m + logf(sum);
}

int soft_lsp_posterior_1300(const float *llr, int nbits, int gray,
                            const float *prev_lsp_hz, float *lsp_hz) {
  float local_w[SOFT_LSP_ORDER][SOFT_LSP_MAX_CAND];
  float alpha[SOFT_LSP_ORDER][SOFT_LSP_MAX_CAND];
  float beta[SOFT_LSP_ORDER][SOFT_LSP_MAX_CAND];
  float gamma[SOFT_LSP_MAX_CAND];
  int sizes[SOFT_LSP_ORDER];
  int i, k, j, bit_pos;

  if (llr == NULL || prev_lsp_hz == NULL || lsp_hz == NULL) return -1;
  if (nbits != SOFT_LSP_BASE + 36) return -1;

  /* per-candidate local log weights: LLR evidence + temporal prior */
  bit_pos = SOFT_LSP_BASE;
  for (i = 0; i < SOFT_LSP_ORDER; i++) {
    int width = lsp_bits(i);
    int m = lsp_cb[i].m;
    const float *cb = lsp_cb[i].cb;
    float prior_den = 2.0f * SOFT_LSP_PRIOR_SIGMA_HZ *
                      SOFT_LSP_PRIOR_SIGMA_HZ;

    sizes[i] = m;
    for (k = 0; k < m; k++) {
      float score = 0.0f;
      float diff;
      int b;
      for (b = 0; b < width; b++) {
        int bit = soft_lsp_candidate_bit(k, width, b, gray);
        score += (1 - 2 * bit) * llr[bit_pos + b] * 0.5f;
      }
      diff = cb[k] - prev_lsp_hz[i];
      local_w[i][k] = score - diff * diff / prior_den;
    }
    bit_pos += width;
  }

  /* forward pass, log domain, normalised per stage */
  for (k = 0; k < sizes[0]; k++) alpha[0][k] = local_w[0][k];
  for (i = 1; i < SOFT_LSP_ORDER; i++) {
    float row_max = SOFT_LSP_LOG_ZERO;
    float sep = soft_lsp_sep_hz(i);
    for (k = 0; k < sizes[i]; k++) {
      float acc[SOFT_LSP_MAX_CAND];
      int nacc = 0;
      for (j = 0; j < sizes[i - 1]; j++) {
        if (alpha[i - 1][j] <= SOFT_LSP_LOG_ZERO / 2) continue;
        if (lsp_cb[i].cb[k] - lsp_cb[i - 1].cb[j] >= sep)
          acc[nacc++] = alpha[i - 1][j];
      }
      alpha[i][k] = local_w[i][k] + soft_lsp_log_sum_exp(acc, nacc);
      if (alpha[i][k] > row_max) row_max = alpha[i][k];
    }
    if (row_max <= SOFT_LSP_LOG_ZERO / 2) return -1; /* no legal path */
    for (k = 0; k < sizes[i]; k++) alpha[i][k] -= row_max;
  }

  /* backward pass, log domain, normalised per stage */
  for (k = 0; k < sizes[SOFT_LSP_ORDER - 1]; k++)
    beta[SOFT_LSP_ORDER - 1][k] = 0.0f;
  for (i = SOFT_LSP_ORDER - 2; i >= 0; i--) {
    float row_max = SOFT_LSP_LOG_ZERO;
    float sep = soft_lsp_sep_hz(i + 1);
    for (j = 0; j < sizes[i]; j++) {
      float acc[SOFT_LSP_MAX_CAND];
      int nacc = 0;
      for (k = 0; k < sizes[i + 1]; k++) {
        if (beta[i + 1][k] <= SOFT_LSP_LOG_ZERO / 2) continue;
        if (lsp_cb[i + 1].cb[k] - lsp_cb[i].cb[j] >= sep)
          acc[nacc++] = local_w[i + 1][k] + beta[i + 1][k];
      }
      beta[i][j] = soft_lsp_log_sum_exp(acc, nacc);
      if (beta[i][j] > row_max) row_max = beta[i][j];
    }
    if (row_max <= SOFT_LSP_LOG_ZERO / 2) return -1; /* no legal path */
    for (j = 0; j < sizes[i]; j++) beta[i][j] -= row_max;
  }

  /* marginals and posterior expectations per field */
  for (i = 0; i < SOFT_LSP_ORDER; i++) {
    float norm;
    float expected = 0.0f;
    for (k = 0; k < sizes[i]; k++) gamma[k] = alpha[i][k] + beta[i][k];
    norm = soft_lsp_log_sum_exp(gamma, sizes[i]);
    if (norm <= SOFT_LSP_LOG_ZERO / 2) return -1;
    for (k = 0; k < sizes[i]; k++) {
      float prob = expf(gamma[k] - norm);
      expected += prob * lsp_cb[i].cb[k];
    }
    lsp_hz[i] = expected;
  }

  return 0;
}

void soft_lsp_pack_hard(const float *llr, int nbits, unsigned char *bits) {
  int i, byte, bit;

  bit = 7;
  byte = 0;
  for (i = 0; i < nbits; i++) {
    if (llr[i] < 0.0f) bits[byte] |= (unsigned char)(1 << bit);
    bit--;
    if (bit < 0) {
      bit = 7;
      byte++;
    }
  }
}
