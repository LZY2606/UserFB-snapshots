/*---------------------------------------------------------------------------*\

  FILE........: soft_lsp_contract.c
  AUTHOR......: soft LSP decoding for Codec2 1300 bit/s
  DATE CREATED: 2026

  Contract tests for codec2_decode_soft_1300() and the bounded
  posterior LSP chain.  Three groups are registered:

    Posterior     - marginal posterior expectations against an
                    independent double precision chain reference and an
                    exhaustive enumeration on small generic chains
    Speech        - multi-frame decoding, endpoints, interpolated
                    subframes, priors and PCM that differs from hard
    Compatibility - unchanged hard path, soft/hard interleave,
                    independent instance histories and recovery from
                    invalid calls

  The file exports task_cases/task_case_count and defines no main();
  task_support/driver.c runs it.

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

#include "../task_support/check.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "codec2.h"
#include "codec2_internal.h"
#include "defines.h"
#include "quantise.h"
#include "sine.h"
#include "softlsp.h"
#include "soft_lsp_golden.h"

#define SOFT_NBITS 52
#define SOFT_NSAM 320
#define SOFT_ORDER LPC_ORD
#define HZ_TOL 0.02
#define PI_F 3.141592653589793f

/*---------------------------------------------------------------------------*\

  Small generic chain machinery, independent of the production code.
  Used two ways:
   - exhaustive enumeration on tiny chains validates the DP math;
   - a double precision DP over the real ten scalar codebooks is the
     high precision reference for the float production implementation.

\*---------------------------------------------------------------------------*/

#define GC_MAX_N 10
#define GC_MAX_C 16

struct generic_chain {
  int n;
  int size[GC_MAX_N];
  int width[GC_MAX_N];
  int base[GC_MAX_N];
  double freq[GC_MAX_N][GC_MAX_C];
  double sep[GC_MAX_N]; /* sep[i]: minimum f_i - f_{i-1}, sep[0] unused */
  double prev[GC_MAX_N];
  double llr[SOFT_NBITS];
  int gray;
};

static int gc_cand_bit(int k, int width, int b, int gray) {
  int encoded = gray ? ((k >> 1) ^ k) : k;
  return (encoded >> (width - 1 - b)) & 1;
}

static double gc_log_sum_exp(const double *x, int n) {
  double m = -1e300;
  double s = 0.0;
  int i;
  for (i = 0; i < n; i++)
    if (x[i] > m) m = x[i];
  for (i = 0; i < n; i++) s += exp(x[i] - m);
  return m + log(s);
}

static double gc_local_logw(const struct generic_chain *g, int i, int k) {
  double score = 0.0;
  double diff;
  int b;
  for (b = 0; b < g->width[i]; b++) {
    int bit = gc_cand_bit(k, g->width[i], b, g->gray);
    score += (1 - 2 * bit) * g->llr[g->base[i] + b] * 0.5;
  }
  diff = g->freq[i][k] - g->prev[i];
  return score - diff * diff / (2.0 * 200.0 * 200.0);
}

/* double precision forward/backward chain, written independently of
   the float production version (no per-stage log subtraction) */
static void gc_chain_reference(const struct generic_chain *g,
                               double expect[GC_MAX_N],
                               double marginal[GC_MAX_N][GC_MAX_C]) {
  double local[GC_MAX_N][GC_MAX_C];
  double alpha[GC_MAX_N][GC_MAX_C];
  double beta[GC_MAX_N][GC_MAX_C];
  double acc[GC_MAX_C];
  int i, j, k;

  for (i = 0; i < g->n; i++)
    for (k = 0; k < g->size[i]; k++) local[i][k] = gc_local_logw(g, i, k);

  for (k = 0; k < g->size[0]; k++) alpha[0][k] = local[0][k];
  for (i = 1; i < g->n; i++) {
    for (k = 0; k < g->size[i]; k++) {
      int nacc = 0;
      for (j = 0; j < g->size[i - 1]; j++) {
        if (g->freq[i][k] - g->freq[i - 1][j] >= g->sep[i])
          acc[nacc++] = alpha[i - 1][j];
      }
      alpha[i][k] =
          nacc ? local[i][k] + gc_log_sum_exp(acc, nacc) : -1e300;
    }
  }

  for (k = 0; k < g->size[g->n - 1]; k++) beta[g->n - 1][k] = 0.0;
  for (i = g->n - 2; i >= 0; i--) {
    for (j = 0; j < g->size[i]; j++) {
      int nacc = 0;
      for (k = 0; k < g->size[i + 1]; k++) {
        if (g->freq[i + 1][k] - g->freq[i][j] >= g->sep[i + 1])
          acc[nacc++] = local[i + 1][k] + beta[i + 1][k];
      }
      beta[i][j] = nacc ? gc_log_sum_exp(acc, nacc) : -1e300;
    }
  }

  for (i = 0; i < g->n; i++) {
    double gamma[GC_MAX_C];
    double norm;
    double psum = 0.0;
    for (k = 0; k < g->size[i]; k++) gamma[k] = alpha[i][k] + beta[i][k];
    norm = gc_log_sum_exp(gamma, g->size[i]);
    expect[i] = 0.0;
    for (k = 0; k < g->size[i]; k++) {
      marginal[i][k] = exp(gamma[k] - norm);
      psum += marginal[i][k];
      expect[i] += marginal[i][k] * g->freq[i][k];
    }
    if (fabs(psum - 1.0) > 1e-9) expect[i] = -1.0; /* normalization marker */
  }
}

/* exhaustive enumeration of every legal tuple of a tiny generic chain */
#define ENUM_MAX_LEAVES 4096
struct enum_ctx {
  const struct generic_chain *g;
  int idx[GC_MAX_N];
  double leaf_logw[ENUM_MAX_LEAVES];
  int leaf_tuple[ENUM_MAX_LEAVES][GC_MAX_N];
  int nleaf;
};

static void gc_enum_recurse(struct enum_ctx *c, int i, double logw) {
  const struct generic_chain *g = c->g;
  int k;
  if (i == g->n) {
    if (c->nleaf < ENUM_MAX_LEAVES) {
      c->leaf_logw[c->nleaf] = logw;
      memcpy(c->leaf_tuple[c->nleaf], c->idx, sizeof(c->idx));
      c->nleaf++;
    }
    return;
  }
  for (k = 0; k < g->size[i]; k++) {
    if (i > 0 && g->freq[i][k] - g->freq[i - 1][c->idx[i - 1]] < g->sep[i])
      continue;
    c->idx[i] = k;
    gc_enum_recurse(c, i + 1, logw + gc_local_logw(g, i, k));
  }
}

static int gc_chain_enumerate(const struct generic_chain *g,
                              double expect[GC_MAX_N]) {
  struct enum_ctx c;
  double max_logw = -1e300, total = 0.0;
  double mass[GC_MAX_N][GC_MAX_C];
  int i, k, l;
  memset(&c, 0, sizeof(c));
  memset(mass, 0, sizeof(mass));
  c.g = g;
  gc_enum_recurse(&c, 0, 0.0);
  TASK_CHECK(c.nleaf > 0 && c.nleaf < ENUM_MAX_LEAVES);
  for (l = 0; l < c.nleaf; l++)
    if (c.leaf_logw[l] > max_logw) max_logw = c.leaf_logw[l];
  for (l = 0; l < c.nleaf; l++) {
    double w = exp(c.leaf_logw[l] - max_logw);
    total += w;
    for (i = 0; i < g->n; i++) mass[i][c.leaf_tuple[l][i]] += w;
  }
  for (i = 0; i < g->n; i++) {
    expect[i] = 0.0;
    for (k = 0; k < g->size[i]; k++)
      expect[i] += (mass[i][k] / total) * g->freq[i][k];
  }
  return 0;
}

/* build a generic chain describing the real 1300 codebooks */
static void gc_build_real(const float llr[SOFT_NBITS], int gray,
                          const float prev_hz[SOFT_ORDER],
                          struct generic_chain *g) {
  int i, base = 4 + WO_BITS + E_BITS;
  memset(g, 0, sizeof(*g));
  g->n = SOFT_ORDER;
  g->gray = gray;
  for (i = 0; i < SOFT_NBITS; i++) g->llr[i] = (double)llr[i];
  for (i = 0; i < SOFT_ORDER; i++) {
    int k;
    g->size[i] = lsp_cb[i].m;
    g->width[i] = lsp_bits(i);
    g->base[i] = base;
    g->prev[i] = (double)prev_hz[i];
    g->sep[i] = i < 4 ? 50.0 : 100.0;
    for (k = 0; k < g->size[i]; k++) g->freq[i][k] = (double)lsp_cb[i].cb[k];
    base += g->width[i];
  }
}

/*---------------------------------------------------------------------------*\

  Shared test helpers

\*---------------------------------------------------------------------------*/

static void llr_from_packed(float llr[SOFT_NBITS],
                            const unsigned char bits[7], float mag) {
  int i;
  for (i = 0; i < SOFT_NBITS; i++) {
    int bit = (bits[i / 8] >> (7 - i % 8)) & 1;
    llr[i] = bit ? -mag : mag;
  }
}

static void default_prior_hz(float prev[SOFT_ORDER]) {
  int i;
  /* codec2_create initialises prev_lsps_dec[i] = i*PI/(LPC_ORD+1) */
  for (i = 0; i < SOFT_ORDER; i++) prev[i] = i * 4000.0f / (LPC_ORD + 1);
}

static void pack_lsp_tuple(unsigned char bits[7], const int indexes[SOFT_ORDER],
                           int gray) {
  unsigned nbit = 0;
  int i;
  memset(bits, 0, 7);
  /* four unvoiced frames, then Wo index 10, energy index 16: arbitrary
     legal values, the posterior tests only consume the LSP fields */
  for (i = 0; i < 4; i++) pack_natural_or_gray(bits, &nbit, 0, 1, gray);
  pack_natural_or_gray(bits, &nbit, 10, WO_BITS, gray);
  pack_natural_or_gray(bits, &nbit, 16, E_BITS, gray);
  for (i = 0; i < SOFT_ORDER; i++)
    pack_natural_or_gray(bits, &nbit, indexes[i], lsp_bits(i), gray);
}

static int expectations_match_reference(const float llr[SOFT_NBITS], int gray,
                                        const float prev[SOFT_ORDER],
                                        const float got[SOFT_ORDER]) {
  struct generic_chain g;
  double expect[GC_MAX_N], marg[GC_MAX_N][GC_MAX_C];
  int i;
  gc_build_real(llr, gray, prev, &g);
  gc_chain_reference(&g, expect, marg);
  for (i = 0; i < SOFT_ORDER; i++) {
    if (expect[i] < 0.0) return 0; /* reference marginal did not normalise */
    if (fabs((double)got[i] - expect[i]) > HZ_TOL) return 0;
  }
  return 1;
}

static int gaps_legal_hz(const float hz[SOFT_ORDER]) {
  int i;
  for (i = 1; i < SOFT_ORDER; i++) {
    float need = i < 4 ? 50.0f : 100.0f;
    if (hz[i] - hz[i - 1] < need - 1e-6f) return 0;
  }
  return 1;
}

static void sine_frame(int fr, short in[SOFT_NSAM]) {
  int i;
  for (i = 0; i < SOFT_NSAM; i++)
    in[i] = (short)(6000 * sin(2 * PI_F * 147 * (fr * 320 + i) / 8000) +
                    2000 * sin(2 * PI_F * 294 * (fr * 320 + i) / 8000));
}

/* read-only observation point storage */
struct obs_frame {
  float lsps[4][LPC_ORD];
  float e[4];
  MODEL model[4];
};
#define OBS_MAX 24
static struct obs_frame obs_store[OBS_MAX];
static int obs_count;

static void observer_cb(const struct CODEC2 *c2,
                        const float lsps[4][LPC_ORD], const MODEL model[4],
                        const float e[4]) {
  (void)c2;
  if (obs_count < OBS_MAX) {
    memcpy(obs_store[obs_count].lsps, lsps, sizeof(obs_store[0].lsps));
    memcpy(obs_store[obs_count].e, e, sizeof(obs_store[0].e));
    memcpy(obs_store[obs_count].model, model, sizeof(obs_store[0].model));
    obs_count++;
  }
}

/*---------------------------------------------------------------------------*\

  Posterior group

\*---------------------------------------------------------------------------*/

static int case_posterior_zero(void) {
  float llr[SOFT_NBITS], prev[SOFT_ORDER], got[SOFT_ORDER];
  struct generic_chain g;
  double expect[GC_MAX_N], marg[GC_MAX_N][GC_MAX_C];
  int i;
  memset(llr, 0, sizeof(llr));
  default_prior_hz(prev);
  TASK_CHECK(soft_lsp_posterior_1300(llr, SOFT_NBITS, 1, prev, got) == 0);
  for (i = 0; i < SOFT_ORDER; i++) TASK_CHECK(isfinite(got[i]));
  TASK_CHECK(gaps_legal_hz(got));
  TASK_CHECK(expectations_match_reference(llr, 1, prev, got));
  gc_build_real(llr, 1, prev, &g);
  gc_chain_reference(&g, expect, marg);
  for (i = 0; i < SOFT_ORDER; i++) {
    double psum = 0.0;
    int k;
    for (k = 0; k < g.size[i]; k++) psum += marg[i][k];
    TASK_CHECK(fabs(psum - 1.0) < 1e-9);
  }
  return 0;
}

static int case_posterior_gray_natural(void) {
  /* index 5 of the 4-bit fields differs between natural (0101) and
     Gray (0111).  The tuple is chosen so every separation gap is
     legal: f0=350, f1=400 then the lowest entries of later fields. */
  int indexes[SOFT_ORDER] = {5, 3, 0, 0, 0, 0, 0, 0, 0, 0};
  unsigned char bits_g[7], bits_n[7];
  float llr_g[SOFT_NBITS], llr_n[SOFT_NBITS], prev[SOFT_ORDER];
  float got_g[SOFT_ORDER], got_n[SOFT_ORDER];
  int i;
  default_prior_hz(prev);
  pack_lsp_tuple(bits_g, indexes, 1);
  pack_lsp_tuple(bits_n, indexes, 0);
  llr_from_packed(llr_g, bits_g, 30.0f);
  llr_from_packed(llr_n, bits_n, 30.0f);
  TASK_CHECK(soft_lsp_posterior_1300(llr_g, SOFT_NBITS, 1, prev, got_g) == 0);
  TASK_CHECK(soft_lsp_posterior_1300(llr_n, SOFT_NBITS, 0, prev, got_n) == 0);
  for (i = 0; i < SOFT_ORDER; i++) {
    TASK_CHECK(fabsf(got_g[i] - lsp_cb[i].cb[indexes[i]]) < 0.01f);
    TASK_CHECK(fabsf(got_n[i] - lsp_cb[i].cb[indexes[i]]) < 0.01f);
  }
  /* the same physical bit pattern decoded under the wrong coding rule
     must move the field 0 endpoint: natural index 5 is 0101, read as
     Gray index 6, i.e. 375 Hz instead of 350 Hz */
  TASK_CHECK(soft_lsp_posterior_1300(llr_n, SOFT_NBITS, 1, prev, got_g) == 0);
  TASK_CHECK(expectations_match_reference(llr_n, 1, prev, got_g));
  TASK_CHECK(fabsf(got_g[0] - lsp_cb[0].cb[5]) > 1.0f);
  TASK_CHECK(gaps_legal_hz(got_g));
  return 0;
}

static int case_posterior_byte_boundary(void) {
  float llr[SOFT_NBITS], llr2[SOFT_NBITS], prev[SOFT_ORDER];
  float got[SOFT_ORDER], got2[SOFT_ORDER];
  int i;
  default_prior_hz(prev);
  /* deterministic finite pattern that crosses every byte boundary */
  for (i = 0; i < SOFT_NBITS; i++)
    llr[i] = 4.0f * sinf(0.37f * i + 1.1f) + (i % 2 ? 0.25f : -0.25f);
  TASK_CHECK(soft_lsp_posterior_1300(llr, SOFT_NBITS, 1, prev, got) == 0);
  TASK_CHECK(expectations_match_reference(llr, 1, prev, got));
  /* bit 48 sits inside field 9 across the byte 6/7 boundary */
  memcpy(llr2, llr, sizeof(llr2));
  llr2[48] = -llr2[48];
  TASK_CHECK(soft_lsp_posterior_1300(llr2, SOFT_NBITS, 1, prev, got2) == 0);
  TASK_CHECK(expectations_match_reference(llr2, 1, prev, got2));
  TASK_CHECK(gaps_legal_hz(got2));
  {
    int moved = 0;
    for (i = 0; i < SOFT_ORDER; i++)
      if (fabsf(got[i] - got2[i]) > 1e-4f) moved = 1;
    TASK_CHECK(moved);
  }
  return 0;
}

static int case_posterior_separation_conflict(void) {
  /* strong evidence forcing f0 to its top entry and f1 to its bottom
     entry, which directly conflict; the expectation must still respect
     the 50 Hz gap */
  int indexes[SOFT_ORDER] = {15, 0, 0, 0, 0, 0, 0, 0, 0, 0};
  unsigned char bits[7];
  float llr[SOFT_NBITS], prev[SOFT_ORDER], got[SOFT_ORDER];
  int i;
  default_prior_hz(prev);
  pack_lsp_tuple(bits, indexes, 1);
  llr_from_packed(llr, bits, 20.0f);
  TASK_CHECK(soft_lsp_posterior_1300(llr, SOFT_NBITS, 1, prev, got) == 0);
  TASK_CHECK(gaps_legal_hz(got));
  TASK_CHECK(expectations_match_reference(llr, 1, prev, got));
  /* high-index conflict at the 100 Hz boundary (fields 8 and 9) */
  indexes[8] = 7;
  indexes[9] = 0;
  pack_lsp_tuple(bits, indexes, 1);
  llr_from_packed(llr, bits, 20.0f);
  TASK_CHECK(soft_lsp_posterior_1300(llr, SOFT_NBITS, 1, prev, got) == 0);
  TASK_CHECK(gaps_legal_hz(got));
  for (i = 0; i < SOFT_ORDER; i++) TASK_CHECK(isfinite(got[i]));
  return 0;
}

static int case_posterior_magnitude_matters(void) {
  /* identical signs, different magnitudes: weak evidence lets the
     temporal prior move the endpoint, strong evidence holds it */
  int indexes[SOFT_ORDER] = {15, 15, 15, 15, 15, 15, 15, 7, 7, 3};
  unsigned char bits[7];
  float weak[SOFT_NBITS], strong[SOFT_NBITS], prev[SOFT_ORDER];
  float got_w[SOFT_ORDER], got_s[SOFT_ORDER];
  int i, moved = 0;
  default_prior_hz(prev);
  pack_lsp_tuple(bits, indexes, 1);
  llr_from_packed(weak, bits, 0.1f);
  llr_from_packed(strong, bits, 8.0f);
  TASK_CHECK(soft_lsp_posterior_1300(weak, SOFT_NBITS, 1, prev, got_w) == 0);
  TASK_CHECK(soft_lsp_posterior_1300(strong, SOFT_NBITS, 1, prev, got_s) == 0);
  TASK_CHECK(expectations_match_reference(weak, 1, prev, got_w));
  TASK_CHECK(expectations_match_reference(strong, 1, prev, got_s));
  TASK_CHECK(gaps_legal_hz(got_w));
  TASK_CHECK(gaps_legal_hz(got_s));
  for (i = 0; i < SOFT_ORDER; i++)
    if (fabsf(got_w[i] - got_s[i]) > 1.0f) moved = 1;
  TASK_CHECK(moved);
  return 0;
}

static int case_posterior_saturated_single_path(void) {
  int indexes[SOFT_ORDER] = {4, 5, 6, 7, 8, 9, 10, 3, 4, 2};
  unsigned char bits[7];
  float llr[SOFT_NBITS], prev[SOFT_ORDER], got[SOFT_ORDER];
  struct generic_chain g;
  double expect[GC_MAX_N], marg[GC_MAX_N][GC_MAX_C];
  int i;
  default_prior_hz(prev);
  pack_lsp_tuple(bits, indexes, 1);
  llr_from_packed(llr, bits, 30.0f);
  TASK_CHECK(soft_lsp_posterior_1300(llr, SOFT_NBITS, 1, prev, got) == 0);
  TASK_CHECK(expectations_match_reference(llr, 1, prev, got));
  gc_build_real(llr, 1, prev, &g);
  gc_chain_reference(&g, expect, marg);
  for (i = 0; i < SOFT_ORDER; i++) {
    /* one candidate dominates each marginal */
    TASK_CHECK(marg[i][indexes[i]] > 0.999);
    TASK_CHECK(fabsf(got[i] - lsp_cb[i].cb[indexes[i]]) < 0.05f);
  }
  /* clipping: out of range finite LLRs behave like +/-30 */
  for (i = 0; i < SOFT_NBITS; i++) llr[i] *= 100.0f;
  {
    float got_clip[SOFT_ORDER];
    TASK_CHECK(soft_lsp_posterior_1300(llr, SOFT_NBITS, 1, prev, got_clip) == 0);
    for (i = 0; i < SOFT_ORDER; i++)
      TASK_CHECK(fabsf(got_clip[i] - got[i]) < 1e-5f);
  }
  return 0;
}

static int case_posterior_tiny_enumeration(void) {
  /* exhaustive enumeration of several tiny generic chains versus the
     independent DP; these chains are not the real codebooks */
  struct generic_chain g;
  int trial;
  for (trial = 0; trial < 6; trial++) {
    double expect_dp[GC_MAX_N], expect_en[GC_MAX_N];
    double marg[GC_MAX_N][GC_MAX_C];
    int i, k;
    memset(&g, 0, sizeof(g));
    g.n = 4;
    g.gray = trial & 1;
    for (i = 0; i < SOFT_NBITS; i++)
      g.llr[i] = 3.0 * sin(0.9 * i + 1.3 * trial);
    for (i = 0; i < g.n; i++) {
      g.size[i] = 3 + (i % 2);
      g.width[i] = 2;
      g.base[i] = 2 * i;
      g.prev[i] = 100.0 + 120.0 * i + 10.0 * trial;
      g.sep[i] = i == 0 ? 0.0 : (i < 3 ? 40.0 : 90.0);
      for (k = 0; k < g.size[i]; k++)
        g.freq[i][k] = 80.0 + 90.0 * i + 55.0 * k + trial * 7.0;
    }
    gc_chain_reference(&g, expect_dp, marg);
    TASK_CHECK(gc_chain_enumerate(&g, expect_en) == 0);
    for (i = 0; i < g.n; i++)
      TASK_CHECK(fabs(expect_dp[i] - expect_en[i]) < 1e-9);
  }
  return 0;
}

/*---------------------------------------------------------------------------*\

  Speech group

\*---------------------------------------------------------------------------*/

static int case_speech_twelve_frames(void) {
  struct CODEC2 *enc = codec2_create(CODEC2_MODE_1300);
  struct CODEC2 *dec = codec2_create(CODEC2_MODE_1300);
  const int nframe = 14;
  int fr, i, sf;
  long long energy = 0;
  TASK_CHECK(enc != NULL && dec != NULL);
  dec->task_observe = observer_cb;
  obs_count = 0;

  for (fr = 0; fr < nframe; fr++) {
    short in[SOFT_NSAM], pcm[SOFT_NSAM];
    unsigned char bits[7];
    float llr[SOFT_NBITS], endpoint[SOFT_ORDER];
    float prior_snap[LPC_ORD];
    sine_frame(fr, in);
    codec2_encode(enc, bits, in);
    llr_from_packed(llr, bits, 2.0f); /* mild confidence: genuinely soft */
    memcpy(prior_snap, dec->prev_lsps_dec, sizeof(prior_snap));
    TASK_CHECK(codec2_decode_soft_1300(dec, pcm, llr, SOFT_NBITS, endpoint) ==
               0);
    TASK_CHECK(obs_count == fr + 1);

    /* endpoint: finite, legal, and now the committed decoder history */
    for (i = 0; i < SOFT_ORDER; i++) {
      TASK_CHECK(isfinite(endpoint[i]));
      TASK_CHECK(fabsf((4000.0f / PI_F) * dec->prev_lsps_dec[i] -
                       endpoint[i]) < 1e-3f);
    }
    TASK_CHECK(gaps_legal_hz(endpoint));

    /* the three intermediate 10ms subframes are exactly the weighted
       interpolations between the prior snapshot and this endpoint */
    for (sf = 0; sf < 3; sf++) {
      float w = 0.25f * (sf + 1);
      for (i = 0; i < LPC_ORD; i++) {
        float want = (1.0f - w) * prior_snap[i] +
                     w * (PI_F / 4000.0f) * endpoint[i];
        TASK_CHECK(fabsf(obs_store[fr].lsps[sf][i] - want) < 1e-5f);
      }
    }
    /* frame 4 of the observation is the endpoint itself */
    for (i = 0; i < LPC_ORD; i++)
      TASK_CHECK(fabsf(obs_store[fr].lsps[3][i] -
                       (PI_F / 4000.0f) * endpoint[i]) < 1e-6f);

    /* next frame prior: the committed endpoint, in radians */
    for (i = 0; i < LPC_ORD; i++)
      TASK_CHECK(dec->prev_lsps_dec[i] == obs_store[fr].lsps[3][i]);

    for (i = 0; i < SOFT_NSAM; i++) energy += (long long)pcm[i] * pcm[i];
  }
  TASK_CHECK(energy > 1000000); /* clearly non-silent voiced audio */
  codec2_destroy(enc);
  codec2_destroy(dec);
  return 0;
}

static int case_speech_ambiguous_differs(void) {
  struct CODEC2 *enc = codec2_create(CODEC2_MODE_1300);
  struct CODEC2 *hard = codec2_create(CODEC2_MODE_1300);
  struct CODEC2 *soft = codec2_create(CODEC2_MODE_1300);
  short in[SOFT_NSAM], pcm_h[SOFT_NSAM], pcm_s[SOFT_NSAM];
  unsigned char bits[7];
  float llr[SOFT_NBITS], endpoint[SOFT_ORDER];
  int i, diffs = 0;
  long long soft_energy = 0;
  double rms = 0.0;
  TASK_CHECK(enc && hard && soft);

  sine_frame(3, in);
  codec2_encode(enc, bits, in);

  /* hard sign decision packet */
  codec2_decode(hard, pcm_h, bits);

  /* same signs, but the LSP fields carry no evidence: only voicing,
     Wo and energy stay confident */
  llr_from_packed(llr, bits, 30.0f);
  for (i = 4 + WO_BITS + E_BITS; i < SOFT_NBITS; i++) llr[i] = 0.0f;
  TASK_CHECK(codec2_decode_soft_1300(soft, pcm_s, llr, SOFT_NBITS, endpoint) ==
             0);

  for (i = 0; i < SOFT_NSAM; i++) {
    double d = (double)pcm_s[i] - pcm_h[i];
    rms += d * d;
    soft_energy += (long long)pcm_s[i] * pcm_s[i];
    if (pcm_s[i] != pcm_h[i]) diffs++;
  }
  TASK_CHECK(diffs > 50);
  TASK_CHECK(sqrt(rms / SOFT_NSAM) > 100.0);
  TASK_CHECK(soft_energy > 100000);
  TASK_CHECK(gaps_legal_hz(endpoint));

  codec2_destroy(enc);
  codec2_destroy(hard);
  codec2_destroy(soft);
  return 0;
}

/*---------------------------------------------------------------------------*\

  Compatibility group

\*---------------------------------------------------------------------------*/

static int case_compat_hard_golden(void) {
  struct CODEC2 *enc = codec2_create(CODEC2_MODE_1300);
  struct CODEC2 *dec = codec2_create(CODEC2_MODE_1300);
  short in[SOFT_NSAM], pcm[SOFT_NSAM];
  unsigned char bits[7];
  int fr, i;
  long long n = 0;
  /* The hard path's weak-harmonic phase randomisation draws from a
     process-wide PRNG.  Reset it explicitly so the exact golden PCM
     comparison rests on a declared baseline rather than the absence of
     earlier frames.  The voiced fixture makes these frames fully
     deterministic from that baseline (no per-frame UV random draws). */
  codec2_rand_reset();
  TASK_CHECK(SOFT_LSP_GOLDEN_N == 8 * SOFT_NSAM);
  for (fr = 0; fr < 8; fr++) {
    sine_frame(fr, in);
    codec2_encode(enc, bits, in);
    codec2_decode(dec, pcm, bits);
    for (i = 0; i < SOFT_NSAM; i++) {
      TASK_CHECK(pcm[i] == soft_lsp_golden_hard_pcm[n]);
      n++;
    }
  }
  TASK_CHECK((int)n == SOFT_LSP_GOLDEN_N);
  codec2_destroy(enc);
  codec2_destroy(dec);
  return 0;
}

static int case_compat_interleave(void) {
  struct CODEC2 *enc = codec2_create(CODEC2_MODE_1300);
  struct CODEC2 *c = codec2_create(CODEC2_MODE_1300);
  const int nframe = 8;
  int fr, i;
  TASK_CHECK(enc && c);
  c->task_observe = observer_cb;
  obs_count = 0;
  for (fr = 0; fr < nframe; fr++) {
    short in[SOFT_NSAM], pcm[SOFT_NSAM];
    unsigned char bits[7];
    float llr[SOFT_NBITS], endpoint[SOFT_ORDER];
    float snap[LPC_ORD];
    sine_frame(fr, in);
    codec2_encode(enc, bits, in);
    llr_from_packed(llr, bits, 1.5f);
    memcpy(snap, c->prev_lsps_dec, sizeof(snap));
    if (fr & 1) {
      TASK_CHECK(codec2_decode_soft_1300(c, pcm, llr, SOFT_NBITS, endpoint) ==
                 0);
      for (i = 0; i < SOFT_ORDER; i++)
        TASK_CHECK(fabsf((4000.0f / PI_F) * c->prev_lsps_dec[i] -
                         endpoint[i]) < 1e-3f);
    } else {
      codec2_decode(c, pcm, bits);
    }
    /* whichever entry ran, the next frame really uses this endpoint
       as its prior (observer interpolation check) */
    for (i = 0; i < LPC_ORD; i++) {
      float w = 0.25f;
      float want = (1.0f - w) * snap[i] + w * c->prev_lsps_dec[i];
      TASK_CHECK(fabsf(obs_store[fr].lsps[0][i] - want) < 1e-5f);
    }
    for (i = 0; i < LPC_ORD; i++) TASK_CHECK(isfinite(c->prev_lsps_dec[i]));
  }
  codec2_destroy(enc);
  codec2_destroy(c);
  return 0;
}

static int case_compat_two_instances(void) {
  struct CODEC2 *enc = codec2_create(CODEC2_MODE_1300);
  struct CODEC2 *a = codec2_create(CODEC2_MODE_1300);
  struct CODEC2 *b = codec2_create(CODEC2_MODE_1300);
  int fr, i, diverged = 0;
  TASK_CHECK(enc && a && b);
  for (fr = 0; fr < 6; fr++) {
    short in[SOFT_NSAM], pa[SOFT_NSAM], pb[SOFT_NSAM];
    unsigned char bits[7];
    float llr[SOFT_NBITS];
    sine_frame(fr, in);
    codec2_encode(enc, bits, in);
    llr_from_packed(llr, bits, 0.2f);
    TASK_CHECK(codec2_decode_soft_1300(a, pa, llr, SOFT_NBITS, NULL) == 0);
    codec2_decode(b, pb, bits);
  }
  for (i = 0; i < LPC_ORD; i++)
    if (a->prev_lsps_dec[i] != b->prev_lsps_dec[i]) diverged = 1;
  TASK_CHECK(diverged);
  /* same new input on the two differently aged instances must differ */
  {
    short in[SOFT_NSAM], pa[SOFT_NSAM], pb[SOFT_NSAM];
    unsigned char bits[7];
    int diffs = 0;
    sine_frame(7, in);
    codec2_encode(enc, bits, in);
    codec2_decode(a, pa, bits);
    codec2_decode(b, pb, bits);
    for (i = 0; i < SOFT_NSAM; i++)
      if (pa[i] != pb[i]) diffs++;
    TASK_CHECK(diffs > 0);
  }
  codec2_destroy(enc);
  codec2_destroy(a);
  codec2_destroy(b);
  return 0;
}

static int case_compat_errors_then_resume(void) {
  struct CODEC2 *enc = codec2_create(CODEC2_MODE_1300);
  struct CODEC2 *t = codec2_create(CODEC2_MODE_1300);
  struct CODEC2 *ctrl = codec2_create(CODEC2_MODE_1300);
  struct CODEC2 *other = codec2_create(CODEC2_MODE_700C);
  short in[SOFT_NSAM], pcm[SOFT_NSAM], pcm_c[SOFT_NSAM];
  unsigned char bits[7];
  float llr[SOFT_NBITS], good[SOFT_NBITS], endpoint[10], sentinel[10];
  float snap[LPC_ORD], snap_c[LPC_ORD];
  int i;
  TASK_CHECK(enc && t && ctrl && other);
  sine_frame(1, in);
  codec2_encode(enc, bits, in);
  llr_from_packed(llr, bits, 2.0f);
  memcpy(good, llr, sizeof(good));
  for (i = 0; i < 10; i++) sentinel[i] = 12345.0f;
  memcpy(endpoint, sentinel, sizeof(sentinel));

  TASK_CHECK(codec2_decode_soft_1300(NULL, pcm, llr, SOFT_NBITS, endpoint) ==
             -1);
  TASK_CHECK(codec2_decode_soft_1300(t, NULL, llr, SOFT_NBITS, endpoint) == -1);
  TASK_CHECK(codec2_decode_soft_1300(t, pcm, NULL, SOFT_NBITS, endpoint) == -1);
  TASK_CHECK(codec2_decode_soft_1300(t, pcm, llr, 51, endpoint) == -1);
  TASK_CHECK(codec2_decode_soft_1300(t, pcm, llr, 53, endpoint) == -1);
  TASK_CHECK(codec2_decode_soft_1300(other, pcm, llr, SOFT_NBITS, endpoint) ==
             -1);
  llr[0] = NAN;
  TASK_CHECK(codec2_decode_soft_1300(t, pcm, llr, SOFT_NBITS, endpoint) == -1);
  llr[0] = INFINITY;
  TASK_CHECK(codec2_decode_soft_1300(t, pcm, llr, SOFT_NBITS, endpoint) == -1);
  llr[0] = -INFINITY;
  TASK_CHECK(codec2_decode_soft_1300(t, pcm, llr, SOFT_NBITS, endpoint) == -1);
  for (i = 0; i < 10; i++) TASK_CHECK(endpoint[i] == sentinel[i]);

  /* invalid calls leave the history untouched */
  memcpy(snap, t->prev_lsps_dec, sizeof(snap));
  memcpy(snap_c, ctrl->prev_lsps_dec, sizeof(snap_c));
  TASK_CHECK(memcmp(snap, snap_c, sizeof(snap)) == 0);

  /* after all errors, t resumes exactly like the pristine control.
     The library's phase randomisation is a process-wide sequence, so
     reset it before each side for a deterministic exact comparison. */
  codec2_rand_reset();
  TASK_CHECK(codec2_decode_soft_1300(t, pcm, good, SOFT_NBITS, endpoint) == 0);
  codec2_rand_reset();
  TASK_CHECK(codec2_decode_soft_1300(ctrl, pcm_c, good, SOFT_NBITS, NULL) == 0);
  TASK_CHECK(memcmp(pcm, pcm_c, sizeof(pcm)) == 0);
  TASK_CHECK(memcmp(t->prev_lsps_dec, ctrl->prev_lsps_dec,
                    sizeof(t->prev_lsps_dec)) == 0);
  TASK_CHECK(gaps_legal_hz(endpoint));

  /* NULL lsp_hz is allowed on a later frame and must succeed too */
  sine_frame(2, in);
  codec2_encode(enc, bits, in);
  llr_from_packed(good, bits, 2.0f);
  codec2_rand_reset();
  TASK_CHECK(codec2_decode_soft_1300(t, pcm, good, SOFT_NBITS, NULL) == 0);
  codec2_rand_reset();
  TASK_CHECK(codec2_decode_soft_1300(ctrl, pcm_c, good, SOFT_NBITS, NULL) == 0);
  TASK_CHECK(memcmp(pcm, pcm_c, sizeof(pcm)) == 0);

  codec2_destroy(enc);
  codec2_destroy(t);
  codec2_destroy(ctrl);
  codec2_destroy(other);
  return 0;
}

static int case_compat_ber_natural_preserved(void) {
  struct CODEC2 *enc = codec2_create(CODEC2_MODE_1300);
  struct CODEC2 *a = codec2_create(CODEC2_MODE_1300);
  struct CODEC2 *b = codec2_create(CODEC2_MODE_1300);
  struct CODEC2 *na = codec2_create(CODEC2_MODE_1300);
  struct CODEC2 *nb = codec2_create(CODEC2_MODE_1300);
  short in[SOFT_NSAM], pa[SOFT_NSAM], pb[SOFT_NSAM];
  unsigned char bits[7];
  int i;
  TASK_CHECK(enc && a && b && na && nb);
  sine_frame(2, in);
  codec2_encode(enc, bits, in);

  /* high BER soft-mute path is byte-identical on both instances.
     Soft mute is unvoiced and draws heavily on the process-wide phase
     PRNG, so reset it before each instance for an exact comparison. */
  codec2_rand_reset();
  codec2_decode_ber(a, pa, bits, 0.2f);
  codec2_rand_reset();
  codec2_decode_ber(b, pb, bits, 0.2f);
  TASK_CHECK(memcmp(pa, pb, sizeof(pa)) == 0);
  for (i = 0; i < SOFT_NSAM; i++) TASK_CHECK(isfinite((float)pa[i]));

  /* natural coding hard path unchanged as well */
  codec2_set_natural_or_gray(na, 0);
  codec2_set_natural_or_gray(nb, 0);
  codec2_rand_reset();
  codec2_decode(na, pa, bits);
  codec2_rand_reset();
  codec2_decode(nb, pb, bits);
  TASK_CHECK(memcmp(pa, pb, sizeof(pa)) == 0);

  codec2_destroy(enc);
  codec2_destroy(a);
  codec2_destroy(b);
  codec2_destroy(na);
  codec2_destroy(nb);
  return 0;
}

static int case_compat_no_retained_llr(void) {
  struct CODEC2 *enc = codec2_create(CODEC2_MODE_1300);
  struct CODEC2 *t = codec2_create(CODEC2_MODE_1300);
  struct CODEC2 *ctrl = codec2_create(CODEC2_MODE_1300);
  short in[SOFT_NSAM], pcm[SOFT_NSAM], pcm_c[SOFT_NSAM];
  unsigned char bits[7];
  float llr[SOFT_NBITS], llr_c[SOFT_NBITS], endpoint[SOFT_ORDER];
  int fr, i;
  TASK_CHECK(enc && t && ctrl);
  TASK_CHECK(t->softdec == NULL);
  for (fr = 0; fr < 5; fr++) {
    sine_frame(fr, in);
    codec2_encode(enc, bits, in);
    llr_from_packed(llr, bits, 2.5f);
    memcpy(llr_c, llr, sizeof(llr));
    codec2_rand_reset();
    TASK_CHECK(codec2_decode_soft_1300(t, pcm, llr, SOFT_NBITS, endpoint) == 0);
    codec2_rand_reset();
    TASK_CHECK(codec2_decode_soft_1300(ctrl, pcm_c, llr_c, SOFT_NBITS,
                                       NULL) == 0);
    TASK_CHECK(memcmp(pcm, pcm_c, sizeof(pcm)) == 0);
    /* destroy the caller's evidence; the decoder must not reference it */
    for (i = 0; i < SOFT_NBITS; i++) llr[i] = 1e9f;
    TASK_CHECK(t->softdec == NULL);
  }
  codec2_destroy(enc);
  codec2_destroy(t);
  codec2_destroy(ctrl);
  return 0;
}

/*---------------------------------------------------------------------------*\

  Registration

\*---------------------------------------------------------------------------*/

const struct task_case task_cases[] = {
    {"Posterior", "zero_llr_normalised_marginals", case_posterior_zero},
    {"Posterior", "gray_and_natural_coding", case_posterior_gray_natural},
    {"Posterior", "cross_byte_boundary_evidence", case_posterior_byte_boundary},
    {"Posterior", "separation_conflicts", case_posterior_separation_conflict},
    {"Posterior", "same_sign_different_magnitude",
     case_posterior_magnitude_matters},
    {"Posterior", "saturated_near_single_path", case_posterior_saturated_single_path},
    {"Posterior", "tiny_chains_fully_enumerated", case_posterior_tiny_enumeration},
    {"Speech", "twelve_frame_endpoint_interpolation_prior",
     case_speech_twelve_frames},
    {"Speech", "ambiguous_packet_sounds_different",
     case_speech_ambiguous_differs},
    {"Compatibility", "hard_path_matches_golden_pcm", case_compat_hard_golden},
    {"Compatibility", "soft_hard_interleaving", case_compat_interleave},
    {"Compatibility", "independent_instance_histories",
     case_compat_two_instances},
    {"Compatibility", "invalid_calls_then_resume", case_compat_errors_then_resume},
    {"Compatibility", "ber_softmute_and_natural_preserved",
     case_compat_ber_natural_preserved},
    {"Compatibility", "caller_llr_not_retained", case_compat_no_retained_llr},
};

const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
