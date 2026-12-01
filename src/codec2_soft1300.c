/*---------------------------------------------------------------------------*\

  FILE........: codec2_soft1300.c
  AUTHOR......: soft LSP task
  DATE CREATED: 2026

  1300 bit/s Codec 2 soft LSP decoding.

  The voicing, pitch (Wo) and energy fields keep the existing sign based
  hard decisions, while the ten scalar quantised LSP fields are decoded
  jointly from bit level LLRs.  Candidate log weights combine the LLR
  evidence of every bit of a field with a Gaussian prior (200 Hz standard
  deviation) centred on the previous frame's endpoint.  Legal candidates
  must satisfy the minimum LSP spacing constraints, and the marginal
  expectations of the bounded chain are fed into the regular 1300
  interpolation/LPC/synthesis path.

  No neural models are used: only the existing scalar codebooks and the
  KISS FFT based synthesiser are involved.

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

#include "codec2.h"

#include <math.h>
#include <string.h>

#include "codec2_internal.h"
#include "defines.h"
#include "interp.h"
#include "lpc.h"
#include "lsp.h"
#include "phase.h"
#include "postfilter.h"
#include "quantise.h"
#include "sine.h"

#define SOFT1300_NBITS 52
#define SOFT1300_LLR_CLIP 30.0f
#define SOFT1300_PRIOR_SIGMA_HZ 200.0f
#define SOFT1300_MAX_M 16

/* log-domain chain node.  The chain arithmetic is kept in double
   precision so that deep log-sum-exp chains stay within the 0.02 Hz
   endpoint tolerance even with saturated or near single path weights */
typedef struct {
  int m;                        /* number of legal candidates            */
  int idx[SOFT1300_MAX_M];      /* codebook indices of the candidates    */
  float f[SOFT1300_MAX_M];      /* candidate frequencies in Hz           */
  double alpha[SOFT1300_MAX_M]; /* forward log mass reaching this node   */
  double beta[SOFT1300_MAX_M];  /* backward log mass through this node   */
  double logw[SOFT1300_MAX_M];  /* candidate's own log weight            */
} SOFT1300_NODE;

/* 1300 bit stream field positions, matching codec2_decode_1300() */
#define SOFT1300_N_VOICED 4
#define SOFT1300_WO_POS SOFT1300_N_VOICED
#define SOFT1300_E_POS (SOFT1300_WO_POS + WO_BITS)
#define SOFT1300_LSP_POS (SOFT1300_E_POS + E_BITS)

/* read only observation points for tests/soft_lsp_contract.c: the last
   successful soft decode's subframe LSPs, endpoint and prior */
static float soft1300_obs_lsps[4][LPC_ORD];
static float soft1300_obs_endpoint_hz[LPC_ORD];
static float soft1300_obs_prior_hz[LPC_ORD];
static unsigned long soft1300_obs_count;

static double soft1300_logadd(double a, double b) {
  if (a == -INFINITY) return b;
  if (b == -INFINITY) return a;
  if (a >= b)
    return a + log1p(exp(b - a));
  else
    return b + log1p(exp(a - b));
}

/* Gray (or plain natural) bit pattern for codebook index k */
static unsigned int soft1300_index_bits(int k, int nbits, int gray) {
  unsigned int x = (unsigned int)k;
  if (gray) x = (x >> 1) ^ x;
  return x & ((1u << nbits) - 1u);
}

/*
  LLR evidence for one codebook candidate: sum over the field bits of
  (1 - 2b) * LLR / 2.  Positive LLRs vote for bit 0, negative ones for 1.
*/
static double soft1300_field_loglike(const float *llr, int bit_pos, int nbits,
                                     unsigned int bitpat) {
  double ll = 0.0;
  int b;
  for (b = 0; b < nbits; b++) {
    int bit = (bitpat >> (nbits - 1 - b)) & 1;
    ll += bit ? -0.5 * (double)llr[bit_pos + b]
              : 0.5 * (double)llr[bit_pos + b];
  }
  return ll;
}

/*
  Bounded forward-backward chain over the ten scalar LSP codebooks.

  Each node keeps at most the 16 codebook candidates of its dimension,
  and every candidate stores its own log weight (LLR evidence plus the
  Gaussian prior), a forward log mass and a backward log mass.  All
  combinations use log-sum-exp so that all-zero, saturated and nearly
  single path distributions stay numerically well behaved, and no full
  ten dimensional combination is ever enumerated.

  Returns 0 on success, -1 if no legal path exists.
*/
static int soft1300_chain(const float *llr, const float *prior_hz, int gray,
                          SOFT1300_NODE node[LPC_ORD], float *endpoint_hz) {
  int i, k, q, r;
  int bit_pos = SOFT1300_LSP_POS;

  for (i = 0; i < LPC_ORD; i++) {
    int nbits = lsp_bits(i);
    int m = lsp_cb[i].m;
    const float *cb = lsp_cb[i].cb;
    float min_sep_hz = (i < 4) ? 50.0f : 100.0f;

    node[i].m = 0;
    if (m > SOFT1300_MAX_M) return -1;

    for (k = 0; k < m; k++) {
      float f = cb[k];
      unsigned int bitpat = soft1300_index_bits(k, nbits, gray);
      double logw = soft1300_field_loglike(llr, bit_pos, nbits, bitpat);
      double d = (double)f - (double)prior_hz[i];
      int s;
      logw -= (d * d) / (2.0 * SOFT1300_PRIOR_SIGMA_HZ *
                         SOFT1300_PRIOR_SIGMA_HZ);

      if (i > 0) {
        /* drop candidates that cannot extend any surviving path */
        double best = -INFINITY;
        for (r = 0; r < node[i - 1].m; r++) {
          if (f - node[i - 1].f[r] >= min_sep_hz &&
              node[i - 1].alpha[r] > best)
            best = node[i - 1].alpha[r];
        }
        if (best == -INFINITY) continue;
      }

      s = node[i].m++;
      node[i].idx[s] = k;
      node[i].f[s] = f;
      node[i].logw[s] = logw;

      if (i == 0) {
        node[i].alpha[s] = logw;
      } else {
        double acc = -INFINITY;
        for (r = 0; r < node[i - 1].m; r++) {
          if (f - node[i - 1].f[r] < min_sep_hz) continue;
          acc = soft1300_logadd(acc, node[i - 1].alpha[r]);
        }
        node[i].alpha[s] = logw + acc;
      }
    }

    if (node[i].m == 0) return -1;
    bit_pos += nbits;
  }

  /* backward pass */

  for (q = 0; q < node[LPC_ORD - 1].m; q++)
    node[LPC_ORD - 1].beta[q] = 0.0;

  for (i = LPC_ORD - 1; i >= 1; i--) {
    float min_sep_hz = (i < 4) ? 50.0f : 100.0f;
    for (r = 0; r < node[i - 1].m; r++) node[i - 1].beta[r] = -INFINITY;

    for (r = 0; r < node[i - 1].m; r++) {
      double acc = -INFINITY;
      for (q = 0; q < node[i].m; q++) {
        if (node[i].f[q] - node[i - 1].f[r] < min_sep_hz) continue;
        acc = soft1300_logadd(acc, node[i].logw[q] + node[i].beta[q]);
      }
      node[i - 1].beta[r] = acc;
    }
  }

  /* marginal expectations under the normalised joint distribution */

  for (i = 0; i < LPC_ORD; i++) {
    double norm = -INFINITY;
    double sum = 0.0;

    for (q = 0; q < node[i].m; q++)
      norm = soft1300_logadd(norm, node[i].alpha[q] + node[i].beta[q]);

    for (q = 0; q < node[i].m; q++) {
      double p = exp(node[i].alpha[q] + node[i].beta[q] - norm);
      sum += p * node[i].f[q];
    }
    endpoint_hz[i] = (float)sum;
  }

  return 0;
}

/*
  Shared 1300 synthesis tail: three interpolated 10 ms subframes followed
  by the endpoint subframe, then memory updates.  Identical to the tail of
  codec2_decode_1300() so the hard path output is unchanged; the soft path
  supplies lsps[3] in radians and skips the hard only order repair,
  bandwidth expansion and high BER handling.
*/
void codec2_synthesise_1300_tail(struct CODEC2 *c2, short speech[],
                                 MODEL model[4], float lsps[4][LPC_ORD],
                                 float e[4]) {
  float snr;
  float ak[4][LPC_ORD + 1];
  float weight;
  int i;
  COMP Aw[FFT_ENC];

  /* Wo, energy, and LSPs are sampled every 40ms so we interpolate
     the 3 frames in between */

  for (i = 0, weight = 0.25f; i < 3; i++, weight += 0.25f) {
    interpolate_lsp_ver2(&lsps[i][0], c2->prev_lsps_dec, &lsps[3][0], weight,
                         LPC_ORD);
    interp_Wo2(&model[i], &c2->prev_model_dec, &model[3], weight,
               c2->c2const.Wo_min);
    e[i] = interp_energy2(c2->prev_e_dec, e[3], weight);
  }

  /* then recover spectral amplitudes */

  for (i = 0; i < 4; i++) {
    lsp_to_lpc(&lsps[i][0], &ak[i][0], LPC_ORD);
    aks_to_M2(c2->fftr_fwd_cfg, &ak[i][0], LPC_ORD, &model[i], e[i], &snr, 0, 0,
              c2->lpc_pf, c2->bass_boost, c2->beta, c2->gamma, Aw);
    apply_lpc_correction(&model[i]);
    synthesise_one_frame(c2, &speech[c2->n_samp * i], &model[i], Aw, 1.0f);

    /* dump parameters for deep learning experiments */

    if (c2->fmlfeat != NULL) {
      /* 10 LSPs - energy - Wo - voicing flag - 10 LPCs */
      fwrite(&lsps[i][0], LPC_ORD, sizeof(float), c2->fmlfeat);
      fwrite(&e[i], 1, sizeof(float), c2->fmlfeat);
      fwrite(&model[i].Wo, 1, sizeof(float), c2->fmlfeat);
      float voiced_float = model[i].voiced;
      fwrite(&voiced_float, 1, sizeof(float), c2->fmlfeat);
      fwrite(&ak[i][1], LPC_ORD, sizeof(float), c2->fmlfeat);
    }
  }

#ifdef DUMP
  dump_lsp_(&lsps[3][0]);
  dump_ak_(&ak[3][0], LPC_ORD);
#endif

  /* update memories for next frame ----------------------------*/

  c2->prev_model_dec = model[3];
  c2->prev_e_dec = e[3];
  for (i = 0; i < LPC_ORD; i++) c2->prev_lsps_dec[i] = lsps[3][i];
}

int codec2_decode_soft_1300(struct CODEC2 *c2, short *speech, const float *llr,
                            int nbits, float *lsp_hz) {
  MODEL model[4];
  float lsps[4][LPC_ORD];
  float endpoint_hz[LPC_ORD];
  float prior_hz[LPC_ORD];
  SOFT1300_NODE node[LPC_ORD];
  float local_llr[SOFT1300_NBITS];
  int Wo_index, e_index;
  float e[4];
  int i, j;
  unsigned int nbit;

  /* argument validation: failures must leave every state untouched */

  if (c2 == NULL || speech == NULL || llr == NULL) return -1;
  if (!CODEC2_MODE_ACTIVE(CODEC2_MODE_1300, c2->mode)) return -1;
  if (nbits != SOFT1300_NBITS) return -1;
  for (i = 0; i < SOFT1300_NBITS; i++) {
    if (!isfinite(llr[i])) return -1;
  }

  /* clip into [-30, 30] into local storage; the caller's buffer is copied
     and never retained beyond this call */

  for (i = 0; i < SOFT1300_NBITS; i++) {
    float x = llr[i];
    if (x > SOFT1300_LLR_CLIP) x = SOFT1300_LLR_CLIP;
    if (x < -SOFT1300_LLR_CLIP) x = -SOFT1300_LLR_CLIP;
    local_llr[i] = x;
  }

  /* only need to zero these out due to (unused) snr calculation */

  for (i = 0; i < 4; i++)
    for (j = 1; j <= MAX_AMP; j++) model[i].A[j] = 0.0f;

  /* voicing, Wo and energy keep the existing sign based hard decision.
     zero LLRs decode as hard bit 0, matching the packed bit convention */

  nbit = 0;
  for (i = 0; i < SOFT1300_N_VOICED; i++)
    model[i].voiced = local_llr[nbit++] < 0.0f;

  Wo_index = 0;
  for (i = 0; i < WO_BITS; i++)
    Wo_index = (Wo_index << 1) | (local_llr[nbit++] < 0.0f);
  model[3].Wo = decode_Wo(&c2->c2const, Wo_index, WO_BITS);
  model[3].L = (int)(PI / model[3].Wo);

  e_index = 0;
  for (i = 0; i < E_BITS; i++)
    e_index = (e_index << 1) | (local_llr[nbit++] < 0.0f);
  e[3] = decode_energy(e_index, E_BITS);

  /* prior is the previous committed endpoint, expressed in Hz */

  for (i = 0; i < LPC_ORD; i++)
    prior_hz[i] = (4000.0f / PI) * c2->prev_lsps_dec[i];

  if (soft1300_chain(local_llr, prior_hz, c2->gray, node, endpoint_hz) != 0)
    return -1;

  for (i = 0; i < LPC_ORD; i++)
    lsps[3][i] = (PI / 4000.0f) * endpoint_hz[i];

  /* the posterior expectation already satisfies the spacing constraints,
     so no ordering repair or bandwidth expansion is applied */

  codec2_synthesise_1300_tail(c2, speech, model, lsps, e);

  /* snapshot read only observation points for the contract tests */

  for (i = 0; i < 4; i++)
    for (j = 0; j < LPC_ORD; j++) soft1300_obs_lsps[i][j] = lsps[i][j];
  for (i = 0; i < LPC_ORD; i++) {
    soft1300_obs_endpoint_hz[i] = endpoint_hz[i];
    soft1300_obs_prior_hz[i] = prior_hz[i];
  }
  soft1300_obs_count++;

  if (lsp_hz != NULL) {
    for (i = 0; i < LPC_ORD; i++) lsp_hz[i] = endpoint_hz[i];
  }

  return 0;
}

/* test accessor: copies the last successful soft decode observation,
   returns 0 once any decode has run and -1 otherwise */
int codec2_soft1300_get_obs(float lsps_rad[4][LPC_ORD], float endpoint_hz[],
                            float prior_hz[]) {
  int i, j;

  if (soft1300_obs_count == 0) return -1;

  if (lsps_rad != NULL)
    for (i = 0; i < 4; i++)
      for (j = 0; j < LPC_ORD; j++) lsps_rad[i][j] = soft1300_obs_lsps[i][j];
  if (endpoint_hz != NULL)
    for (i = 0; i < LPC_ORD; i++) endpoint_hz[i] = soft1300_obs_endpoint_hz[i];
  if (prior_hz != NULL)
    for (i = 0; i < LPC_ORD; i++) prior_hz[i] = soft1300_obs_prior_hz[i];
  return 0;
}
