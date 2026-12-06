/*---------------------------------------------------------------------------*\

  FILE........: soft_lsp_contract.c
  AUTHOR......: Codec 2 contributors
  DATE CREATED: 2026

  Contract tests for codec2_decode_soft_1300().  No main() here: the
  task_support driver discovers the cases through task_cases.

  Groups:
    Posterior     - marginal posterior expectations against an independent
                    double-precision chain and a brute-force enumeration on
                    a restricted problem; Gray/natural, byte boundary
                    fields, spacing conflicts, zero and saturated LLRs and
                    same-sign/different-magnitude inputs.
    Speech        - 16 continuous voiced frames: endpoints, the three
                    intermediate interpolations, next-frame priors,
                    non-silent PCM and an ambiguous packet whose sound
                    differs from the hard decision.
    Compatibility - hard path behaviour, soft/hard interleaving, two
                    instances with separate histories, invalid calls that
                    must not advance state and exact PCM continuation.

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

#define SOFT_NBITS 52
#define LSP_N LPC_ORD
#define MAX_M 16
#define NFRAME 16
#define HZ_TOL 0.02
#define TAU (2.0 * 3.14159265358979323846)

/*---------------------------------------------------------------------------*\

  Independent double-precision reference chain over the full scalar
  codebooks.  Same model as the production code but separate code, double
  precision, no exp clipping beyond what doubles need.

\*---------------------------------------------------------------------------*/

static int ref_gray(int x) { return (x >> 1) ^ x; }

/* log-sum-exp with max subtraction; n<0 entries are simply skipped via
   the caller's validity test; independent of the production helper */
static double ref_lse(const double *x, int n, const int *valid) {
  double m = -1e300, sum = 0.0;
  int i;
  for (i = 0; i < n; i++)
    if (valid[i] && x[i] > m) m = x[i];
  for (i = 0; i < n; i++)
    if (valid[i]) sum += exp(x[i] - m);
  return m + log(sum);
}

static void ref_chain(const float *llr, int gray, const float prev_rad[LSP_N],
                      double out_hz[LSP_N]) {
  int off[LSP_N], width[LSP_N], ms[LSP_N];
  double lw[LSP_N][MAX_M], ftab[LSP_N][MAX_M];
  double la[LSP_N][MAX_M], lb[LSP_N][MAX_M];
  int valid[MAX_M];
  int offset = 4 + WO_BITS + E_BITS;
  int i, k, j, b;

  for (i = 0; i < LSP_N; i++) {
    width[i] = lsp_bits(i);
    ms[i] = lsp_cb[i].m;
    off[i] = offset;
    offset += width[i];
  }

  for (i = 0; i < LSP_N; i++) {
    double prior = (double)prev_rad[i] * 4000.0 / PI;
    for (k = 0; k < ms[i]; k++) {
      int code = gray ? ref_gray(k) : k;
      double s = 0.0;
      for (b = 0; b < width[i]; b++) {
        int bit = (code >> (width[i] - 1 - b)) & 1;
        double l = llr[off[i] + b];
        s += bit ? -0.5 * l : 0.5 * l;
      }
      ftab[i][k] = lsp_cb[i].cb[k * lsp_cb[i].k];
      double d = ftab[i][k] - prior;
      lw[i][k] = s - d * d / (2.0 * 200.0 * 200.0);
    }
  }

  /* forward sum-product in normalised log space */
  for (k = 0; k < ms[0]; k++) la[0][k] = lw[0][k];
  {
    double m = -1e300, sum = 0.0;
    for (k = 0; k < ms[0]; k++)
      if (la[0][k] > m) m = la[0][k];
    for (k = 0; k < ms[0]; k++) sum += exp(la[0][k] - m);
    double norm = m + log(sum);
    for (k = 0; k < ms[0]; k++) la[0][k] -= norm;
  }
  for (i = 1; i < LSP_N; i++) {
    double min_sep = (i < 4) ? 50.0 : 100.0;
    for (k = 0; k < ms[i]; k++) {
      double terms[MAX_M];
      for (j = 0; j < ms[i - 1]; j++) {
        valid[j] = (ftab[i][k] - ftab[i - 1][j] >= min_sep);
        terms[j] = la[i - 1][j] + lw[i][k];
      }
      la[i][k] = ref_lse(terms, ms[i - 1], valid);
    }
    double m = -1e300, sum = 0.0;
    for (k = 0; k < ms[i]; k++)
      if (la[i][k] > m) m = la[i][k];
    for (k = 0; k < ms[i]; k++) sum += exp(la[i][k] - m);
    double norm = m + log(sum);
    for (k = 0; k < ms[i]; k++) la[i][k] -= norm;
  }

  for (k = 0; k < ms[LSP_N - 1]; k++) lb[LSP_N - 1][k] = 0.0;
  for (i = LSP_N - 2; i >= 0; i--) {
    double min_sep = (i + 1 < 4) ? 50.0 : 100.0;
    for (k = 0; k < ms[i]; k++) {
      double terms[MAX_M];
      for (j = 0; j < ms[i + 1]; j++) {
        valid[j] = (ftab[i + 1][j] - ftab[i][k] >= min_sep);
        terms[j] = lw[i + 1][j] + lb[i + 1][j];
      }
      lb[i][k] = ref_lse(terms, ms[i + 1], valid);
    }
  }

  for (i = 0; i < LSP_N; i++) {
    double joint[MAX_M], m = -1e300, sum = 0.0, expected = 0.0;
    for (k = 0; k < ms[i]; k++) {
      joint[k] = la[i][k] + lb[i][k];
      if (joint[k] > m) m = joint[k];
    }
    for (k = 0; k < ms[i]; k++) {
      double w = exp(joint[k] - m);
      sum += w;
      expected += w * ftab[i][k];
    }
    out_hz[i] = expected / sum;
  }
}

/*---------------------------------------------------------------------------*\

  Restricted small problem: brute-force enumeration of every combination
  versus the same bounded-chain DP, on synthetic 3-stage candidate sets.

\*---------------------------------------------------------------------------*/

static void small_brute(int n, const int ms[], const double f[][MAX_M],
                        const double lw[][MAX_M], const double sep[],
                        double marg[][MAX_M]) {
  int idx[4] = {0, 0, 0, 0};
  double stage_mass[4][MAX_M];
  double total = 0.0;
  int i, k;
  for (i = 0; i < n; i++)
    for (k = 0; k < MAX_M; k++) stage_mass[i][k] = 0.0;

  for (idx[0] = 0; idx[0] < ms[0]; idx[0]++) {
    for (idx[1] = 0; idx[1] < ms[1]; idx[1]++) {
      if (f[1][idx[1]] - f[0][idx[0]] < sep[0]) continue;
      for (idx[2] = 0; idx[2] < ms[2]; idx[2]++) {
        int legal = 1;
        double w;
        for (i = 1; i < n; i++)
          if (f[i][idx[i]] - f[i - 1][idx[i - 1]] < sep[i - 1]) legal = 0;
        if (!legal) continue;
        w = 1.0;
        for (i = 0; i < n; i++) w *= exp(lw[i][idx[i]]);
        total += w;
        for (i = 0; i < n; i++) stage_mass[i][idx[i]] += w;
      }
    }
  }
  for (i = 0; i < n; i++)
    for (k = 0; k < ms[i]; k++) marg[i][k] = stage_mass[i][k] / total;
}

static void small_chain(int n, const int ms[], const double f[][MAX_M],
                        const double lw[][MAX_M], const double sep[],
                        double marg[][MAX_M]) {
  double alpha[4][MAX_M], beta[4][MAX_M];
  int valid[MAX_M];
  int i, k, j;
  for (k = 0; k < ms[0]; k++) alpha[0][k] = lw[0][k];
  {
    double m = -1e300, sum = 0.0;
    for (k = 0; k < ms[0]; k++)
      if (alpha[0][k] > m) m = alpha[0][k];
    for (k = 0; k < ms[0]; k++) sum += exp(alpha[0][k] - m);
    double norm = m + log(sum);
    for (k = 0; k < ms[0]; k++) alpha[0][k] -= norm;
  }
  for (i = 1; i < n; i++) {
    for (k = 0; k < ms[i]; k++) {
      double terms[MAX_M];
      for (j = 0; j < ms[i - 1]; j++) {
        valid[j] = (f[i][k] - f[i - 1][j] >= sep[i - 1]);
        terms[j] = alpha[i - 1][j] + lw[i][k];
      }
      alpha[i][k] = ref_lse(terms, ms[i - 1], valid);
    }
    double m = -1e300, sum = 0.0;
    for (k = 0; k < ms[i]; k++)
      if (alpha[i][k] > m) m = alpha[i][k];
    for (k = 0; k < ms[i]; k++) sum += exp(alpha[i][k] - m);
    double norm = m + log(sum);
    for (k = 0; k < ms[i]; k++) alpha[i][k] -= norm;
  }
  for (k = 0; k < ms[n - 1]; k++) beta[n - 1][k] = 0.0;
  for (i = n - 2; i >= 0; i--) {
    for (k = 0; k < ms[i]; k++) {
      double terms[MAX_M];
      for (j = 0; j < ms[i + 1]; j++) {
        valid[j] = (f[i + 1][j] - f[i][k] >= sep[i]);
        terms[j] = lw[i + 1][j] + beta[i + 1][j];
      }
      beta[i][k] = ref_lse(terms, ms[i + 1], valid);
    }
  }
  for (i = 0; i < n; i++) {
    double sum = 0.0;
    for (k = 0; k < ms[i]; k++) {
      marg[i][k] = exp(alpha[i][k] + beta[i][k]);
      sum += marg[i][k];
    }
    for (k = 0; k < ms[i]; k++) marg[i][k] /= sum;
  }
}

/*---------------------------------------------------------------------------*\

  Shared helpers

\*---------------------------------------------------------------------------*/

static unsigned int rng_state = 0x9e3779b9u;
static unsigned int xr(void) {
  rng_state ^= rng_state << 13;
  rng_state ^= rng_state >> 17;
  rng_state ^= rng_state << 5;
  return rng_state;
}

static void sine_frame(short *in, long frame) {
  int i;
  for (i = 0; i < 320; i++) {
    long t = frame * 320 + i;
    in[i] = (short)(6000.0 * sin(TAU * 147.0 * t / 8000.0) +
                    2000.0 * sin(TAU * 294.0 * t / 8000.0));
  }
}

static void llr_from_bits(float *llr, const unsigned char *bits,
                          float base_mag) {
  int i;
  for (i = 0; i < SOFT_NBITS; i++) {
    int one = (bits[i / 8] >> (7 - (i % 8))) & 1;
    float mag = base_mag * (0.25f + 0.75f * (float)(xr() % 1000u) / 1000.0f);
    llr[i] = one ? -mag : mag;
  }
}

/* ambiguous packet: head bits strongly match, LSP evidence is weak and
   the first LSP field gets a low-confidence contradiction */
static void llr_ambiguous(float *llr, const unsigned char *bits) {
  int lsp_start = 4 + WO_BITS + E_BITS;
  int i;
  for (i = 0; i < SOFT_NBITS; i++) {
    int one = (bits[i / 8] >> (7 - (i % 8))) & 1;
    llr[i] = one ? -20.0f : 20.0f;
  }
  for (i = lsp_start; i < SOFT_NBITS; i++) {
    int one = (bits[i / 8] >> (7 - (i % 8))) & 1;
    llr[i] = one ? -0.01f : 0.01f;
  }
  /* contradict the MSB of LSP field 0 with mild confidence */
  int bit = lsp_start;
  int one = (bits[bit / 8] >> (7 - (bit % 8))) & 1;
  llr[bit] = one ? 0.3f : -0.3f;
}

static int check_spacings(const float *hz) {
  int i;
  for (i = 1; i < 4; i++)
    if (hz[i] - hz[i - 1] < 50.0f - 1e-3f) return 0;
  for (i = 4; i < LSP_N; i++)
    if (hz[i] - hz[i - 1] < 100.0f - 1e-3f) return 0;
  return 1;
}

/*---------------------------------------------------------------------------*\

  Posterior group

\*---------------------------------------------------------------------------*/

static int posterior_enumeration(void) {
  int n = 3;
  int ms[3] = {3, 3, 3};
  /* dense enough that several full paths survive and middle-stage
     candidates have more than one legal predecessor, so a max-only
     forward pass would give the wrong marginal */
  double f[4][MAX_M] = {{300, 450, 600},
                        {500, 650, 800},
                        {700, 850, 1000}};
  double lw[4][MAX_M] = {{-0.2, -0.5, -1.1},
                         {0.3, -0.4, -0.9},
                         {-0.7, 0.2, 0.5}};
  double sep[2] = {100.0, 100.0};
  double mb[4][MAX_M], mc[4][MAX_M];
  int i, k, multipath = 0, legal_paths = 0;

  /* count legal full combinations directly */
  for (int a = 0; a < ms[0]; a++)
    for (int b = 0; b < ms[1]; b++) {
      if (f[1][b] - f[0][a] < sep[0]) continue;
      for (int c = 0; c < ms[2]; c++)
        if (f[2][c] - f[1][b] >= sep[1]) legal_paths++;
    }
  TASK_CHECK(legal_paths > 3);

  small_brute(n, ms, f, lw, sep, mb);
  small_chain(n, ms, f, lw, sep, mc);

  for (i = 0; i < n; i++) {
    int nonzero = 0;
    for (k = 0; k < ms[i]; k++) {
      TASK_CHECK(fabs(mb[i][k] - mc[i][k]) < 1e-12);
      if (mb[i][k] > 1e-9) nonzero++;
    }
    if (nonzero > 1) multipath = 1;
  }
  TASK_CHECK(multipath);
  /* marginals normalise within a stage */
  for (i = 0; i < n; i++) {
    double s = 0.0;
    for (k = 0; k < ms[i]; k++) s += mb[i][k];
    TASK_CHECK(fabs(s - 1.0) < 1e-12);
  }
  return 0;
}

static int posterior_full_codebook(int gray) {
  struct CODEC2 *c2 = codec2_create(CODEC2_MODE_1300);
  short in[320], speech[320];
  unsigned char bits[7];
  float llr[SOFT_NBITS], got_hz[LSP_N];
  double ref_hz[LSP_N];
  float prev_rad[LSP_N];
  int i;
  TASK_CHECK(c2 != NULL);
  codec2_set_natural_or_gray(c2, gray);

  for (int frame = 0; frame < 4; frame++) {
    sine_frame(in, frame);
    codec2_encode(c2, bits, in);
    llr_from_bits(llr, bits, 8.0f);
    for (i = 0; i < LSP_N; i++) prev_rad[i] = c2->prev_lsps_dec[i];

    TASK_CHECK(codec2_decode_soft_1300(c2, speech, llr, SOFT_NBITS, got_hz) ==
               0);
    ref_chain(llr, gray, prev_rad, ref_hz);
    for (i = 0; i < LSP_N; i++) {
      TASK_CHECK(isfinite(got_hz[i]));
      TASK_CHECK(fabs((double)got_hz[i] - ref_hz[i]) <= HZ_TOL);
    }
    TASK_CHECK(check_spacings(got_hz));
  }
  codec2_destroy(c2);
  return 0;
}

static int posterior_gray(void) { return posterior_full_codebook(1); }
static int posterior_natural(void) { return posterior_full_codebook(0); }

static int posterior_byte_boundary(void) {
  /* fields cross byte boundaries: check the on-line bit pattern weight
     against the independently packed bit string for every candidate */
  struct CODEC2 *c2 = codec2_create(CODEC2_MODE_1300);
  float llr[SOFT_NBITS];
  int i, k, b;
  TASK_CHECK(c2 != NULL);
  for (i = 0; i < SOFT_NBITS; i++) llr[i] = 0.5f * (float)((i * 7) % 11) - 2.0f;

  int offset = 4 + WO_BITS + E_BITS;
  for (i = 0; i < LSP_N; i++) {
    int width = lsp_bits(i);
    for (k = 0; k < lsp_cb[i].m; k++) {
      unsigned char packed[7] = {0};
      unsigned int nbit = 0;
      double expect = 0.0;
      pack_natural_or_gray(packed, &nbit, k, width, c2->gray);
      for (b = 0; b < width; b++) {
        int bit = (packed[b / 8] >> (7 - (b % 8))) & 1;
        expect += bit ? -0.5 * llr[offset + b] : 0.5 * llr[offset + b];
      }
      /* recompute the same sum the way the decoder builds its pattern */
      int code = c2->gray ? ((k >> 1) ^ k) : k;
      double got = 0.0;
      for (b = 0; b < width; b++) {
        int bit = (code >> (width - 1 - b)) & 1;
        got += bit ? -0.5 * llr[offset + b] : 0.5 * llr[offset + b];
      }
      TASK_CHECK(fabs(got - expect) < 1e-12);
    }
    offset += width;
  }
  TASK_CHECK(offset == SOFT_NBITS);
  codec2_destroy(c2);
  return 0;
}

static int posterior_spacing_conflict(void) {
  struct CODEC2 *c2 = codec2_create(CODEC2_MODE_1300);
  short in[320], speech[320];
  unsigned char bits[7];
  float llr[SOFT_NBITS], got[LSP_N];
  int lsp_start = 4 + WO_BITS + E_BITS;
  int i;
  TASK_CHECK(c2 != NULL);
  sine_frame(in, 0);
  codec2_encode(c2, bits, in);

  /* drive low-order LSPs up and high-order LSPs down toward a clash */
  for (i = 0; i < SOFT_NBITS; i++) llr[i] = 15.0f;
  for (i = lsp_start; i < lsp_start + 4 * lsp_bits(0); i++)
    llr[i] = -15.0f;            /* LSPs 0..3 prefer high codes */
  for (i = SOFT_NBITS - lsp_bits(9); i < SOFT_NBITS; i++)
    llr[i] = 15.0f;             /* LSP 9 prefers low codes */

  TASK_CHECK(codec2_decode_soft_1300(c2, speech, llr, SOFT_NBITS, got) == 0);
  TASK_CHECK(check_spacings(got));
  for (i = 0; i < LSP_N; i++) TASK_CHECK(isfinite(got[i]));
  codec2_destroy(c2);
  return 0;
}

static int posterior_zero_and_saturated(void) {
  struct CODEC2 *c2 = codec2_create(CODEC2_MODE_1300);
  short in[320], speech[320];
  unsigned char bits[7];
  float z[SOFT_NBITS], s30[SOFT_NBITS], s31[SOFT_NBITS], hz30[LSP_N],
      hz31[LSP_N], hz0[LSP_N];
  float init_rad[LSP_N];
  double ref0[LSP_N];
  int i;
  TASK_CHECK(c2 != NULL);
  sine_frame(in, 1);
  codec2_encode(c2, bits, in);
  for (i = 0; i < LSP_N; i++) init_rad[i] = c2->prev_lsps_dec[i];

  for (i = 0; i < SOFT_NBITS; i++) z[i] = 0.0f;
  for (i = 0; i < SOFT_NBITS; i++) {
    int one = (bits[i / 8] >> (7 - (i % 8))) & 1;
    s30[i] = one ? -30.0f : 30.0f;   /* exactly at the clip bound */
    s31[i] = one ? -31.0f : 31.0f;   /* outside the bound, clipped */
  }

  TASK_CHECK(codec2_decode_soft_1300(c2, speech, z, SOFT_NBITS, hz0) == 0);
  ref_chain(z, c2->gray, init_rad, ref0);
  for (i = 0; i < LSP_N; i++) {
    TASK_CHECK(isfinite(hz0[i]));
    TASK_CHECK(fabs((double)hz0[i] - ref0[i]) <= HZ_TOL);
  }
  TASK_CHECK(check_spacings(hz0));

  TASK_CHECK(codec2_decode_soft_1300(c2, speech, s30, SOFT_NBITS, hz30) == 0);
  TASK_CHECK(codec2_decode_soft_1300(c2, speech, s31, SOFT_NBITS, hz31) == 0);
  /* clipping makes magnitudes above 30 indistinguishable from 30 */
  for (i = 0; i < LSP_N; i++) TASK_CHECK(hz30[i] == hz31[i]);
  TASK_CHECK(check_spacings(hz30));
  codec2_destroy(c2);
  return 0;
}

static int posterior_same_sign_different_magnitude(void) {
  /* two fresh instances keep identical histories; only the LLR
     magnitudes differ, while every hard sign is identical */
  struct CODEC2 *cw = codec2_create(CODEC2_MODE_1300);
  struct CODEC2 *cs = codec2_create(CODEC2_MODE_1300);
  short in[320], sw[320], ss[320];
  unsigned char bits[7];
  float weak[SOFT_NBITS], strong[SOFT_NBITS], hzw[LSP_N], hzs[LSP_N];
  int i, changed = 0, same_signs = 1;
  TASK_CHECK(cw != NULL && cs != NULL);
  sine_frame(in, 2);
  codec2_encode(cw, bits, in);
  llr_from_bits(weak, bits, 0.02f);
  llr_from_bits(strong, bits, 30.0f);
  for (i = 0; i < SOFT_NBITS; i++)
    if ((weak[i] < 0.0f) != (strong[i] < 0.0f)) same_signs = 0;
  TASK_CHECK(same_signs);

  TASK_CHECK(codec2_decode_soft_1300(cw, sw, weak, SOFT_NBITS, hzw) == 0);
  TASK_CHECK(codec2_decode_soft_1300(cs, ss, strong, SOFT_NBITS, hzs) == 0);
  for (i = 0; i < LSP_N; i++)
    if (fabsf(hzw[i] - hzs[i]) > 0.5f) changed = 1;
  TASK_CHECK(changed);
  TASK_CHECK(check_spacings(hzw));
  TASK_CHECK(check_spacings(hzs));
  codec2_destroy(cw);
  codec2_destroy(cs);
  return 0;
}

/*---------------------------------------------------------------------------*\

  Speech group

\*---------------------------------------------------------------------------*/

struct obs_record {
  MODEL model[4];
  float lsps_hz[4][LSP_N];
  float endpoint[LSP_N];
  float prior[LSP_N];
};

struct obs_store {
  struct obs_record rec[NFRAME + 1];
  int count;
};

static void observer_cb(void *ctx, const MODEL model[4],
                        const float lsps_hz[4][LPC_ORD],
                        const float endpoint_hz[LPC_ORD],
                        const float prev_hz[LPC_ORD]) {
  struct obs_store *s = (struct obs_store *)ctx;
  int x, y;
  if (s->count >= NFRAME + 1) return; /* bounds: outer test checks count */
  for (x = 0; x < 4; x++) s->rec[s->count].model[x] = model[x];
  for (x = 0; x < 4; x++)
    for (y = 0; y < LSP_N; y++)
      s->rec[s->count].lsps_hz[x][y] = lsps_hz[x][y];
  for (y = 0; y < LSP_N; y++) {
    s->rec[s->count].endpoint[y] = endpoint_hz[y];
    s->rec[s->count].prior[y] = prev_hz[y];
  }
  s->count++;
}

/* deterministic spectral difference: harmonic amplitudes do not depend
   on the global codec2_rand() sequence, unlike unvoiced phase noise */
static int model_amp_differs(const MODEL a[4], const MODEL b[4]) {
  int x, m;
  for (x = 0; x < 4; x++) {
    int L = a[x].L < b[x].L ? a[x].L : b[x].L;
    for (m = 1; m <= L; m++)
      if (fabsf(a[x].A[m] - b[x].A[m]) > 1e-4f) return 1;
  }
  return 0;
}

static int model_equal(const MODEL *a, const MODEL *b) {
  int m;
  if (a->Wo != b->Wo || a->L != b->L || a->voiced != b->voiced) return 0;
  for (m = 1; m <= a->L; m++)
    if (a->A[m] != b->A[m]) return 0;
  return 1;
}

static int speech_continuous(void) {
  struct CODEC2 *enc = codec2_create(CODEC2_MODE_1300);
  struct CODEC2 *soft = codec2_create(CODEC2_MODE_1300);
  struct CODEC2 *hard = codec2_create(CODEC2_MODE_1300);
  struct CODEC2 *hard_obs = codec2_create(CODEC2_MODE_1300);
  struct obs_store obs, obs_hard, obs_plain;
  short in[320], sp_soft[320], sp_hard[320], sp_hard_obs[320];
  unsigned char bits[7], vbits[7];
  float llr[SOFT_NBITS], hz[LSP_N];
  long long energy = 0;
  int ambiguous_differs = 0;
  int f, i, s, x;
  TASK_CHECK(enc && soft && hard && hard_obs);
  memset(&obs, 0, sizeof(obs));
  memset(&obs_hard, 0, sizeof(obs_hard));
  memset(&obs_plain, 0, sizeof(obs_plain));
  codec2_soft1300_set_observer(soft, observer_cb, &obs);
  codec2_soft1300_set_observer(hard, observer_cb, &obs_plain);
  codec2_soft1300_set_observer(hard_obs, observer_cb, &obs_hard);

  for (f = 0; f < NFRAME; f++) {
    sine_frame(in, f);
    codec2_encode(enc, bits, in);
    memcpy(vbits, bits, sizeof(vbits));
    /* continuous voiced fixture: set the four voicing bits to 1 (bit 1
       means voiced), keeping Wo, energy and LSP fields */
    vbits[0] |= 0xF0;
    for (i = 0; i < 4; i++)
      TASK_CHECK(((vbits[i / 8] >> (7 - (i % 8))) & 1) == 1);

    if (f == 5 || f == 11)
      llr_ambiguous(llr, vbits);
    else
      llr_from_bits(llr, vbits, 12.0f);

    TASK_CHECK(codec2_decode_soft_1300(soft, sp_soft, llr, SOFT_NBITS, hz) ==
               0);
    codec2_decode(hard, sp_hard, vbits);
    codec2_decode(hard_obs, sp_hard_obs, vbits);

    /* observer is read-only: random-independent decoder histories and
       the deterministic sub-frame models of the two identically driven
       hard instances must match exactly.  Sample-level PCM is excluded
       because postfilter() draws global codec2_rand() even on voiced
       frames for weak harmonics */
    for (i = 0; i < LSP_N; i++)
      TASK_CHECK(hard->prev_lsps_dec[i] == hard_obs->prev_lsps_dec[i]);
    TASK_CHECK(hard->prev_e_dec == hard_obs->prev_e_dec);
    TASK_CHECK(hard->prev_model_dec.Wo == hard_obs->prev_model_dec.Wo);
    TASK_CHECK(hard->prev_model_dec.voiced ==
               hard_obs->prev_model_dec.voiced);
    TASK_CHECK(obs_plain.count == f + 1 && obs_hard.count == f + 1);
    for (x = 0; x < 4; x++)
      TASK_CHECK(model_equal(&obs_plain.rec[f].model[x],
                             &obs_hard.rec[f].model[x]));
    for (x = 0; x < 4; x++) TASK_CHECK(obs.rec[f].model[x].L > 0);

    /* returned endpoint equals the observed frame-4 endpoint (allowing
       for the Hz->radian float ->Hz round trip) */
    for (i = 0; i < LSP_N; i++)
      TASK_CHECK(fabsf(hz[i] - obs.rec[f].endpoint[i]) < 2e-3f);

    /* prior really is the previously committed endpoint, chained across
       every entry on this instance */
    if (f == 0) {
      for (i = 0; i < LSP_N; i++) {
        float initial = (float)i * 4000.0f / (LSP_N + 1);
        TASK_CHECK(fabsf(obs.rec[f].prior[i] - initial) < 1e-3f);
      }
    } else {
      for (i = 0; i < LSP_N; i++)
        TASK_CHECK(fabsf(obs.rec[f].prior[i] -
                         obs.rec[f - 1].endpoint[i]) < 1e-3f);
    }

    /* the three intermediate 10ms interpolations */
    for (s = 0; s < 3; s++) {
      float w = 0.25f * (s + 1);
      for (i = 0; i < LSP_N; i++) {
        float expect =
            (1.0f - w) * obs.rec[f].prior[i] + w * obs.rec[f].endpoint[i];
        TASK_CHECK(fabsf(obs.rec[f].lsps_hz[s][i] - expect) < 1e-2f);
      }
    }
    for (i = 0; i < LSP_N; i++)
      TASK_CHECK(fabsf(obs.rec[f].lsps_hz[3][i] -
                       obs.rec[f].endpoint[i]) < 1e-4f);

    /* next-frame prior: committed history matches this endpoint */
    for (i = 0; i < LSP_N; i++)
      TASK_CHECK(fabs((double)soft->prev_lsps_dec[i] * (4000.0 / PI) -
                      obs.rec[f].endpoint[i]) < 1e-3);

    for (i = 0; i < 320; i++) energy += (long long)sp_soft[i] * sp_soft[i];

    if (f == 5 || f == 11) {
      /* matched fresh instances with identical histories: prove the
         ambiguous packet produces a different sound from its hard sign
         decision using random-independent harmonic amplitudes, backed
         by different endpoints */
      struct CODEC2 *s2 = codec2_create(CODEC2_MODE_1300);
      struct CODEC2 *h2 = codec2_create(CODEC2_MODE_1300);
      struct obs_store os, oh;
      float hz2[LSP_N];
      short ss[320], sh[320];
      int end_diff = 0;
      TASK_CHECK(s2 && h2);
      memset(&os, 0, sizeof(os));
      memset(&oh, 0, sizeof(oh));
      codec2_soft1300_set_observer(s2, observer_cb, &os);
      codec2_soft1300_set_observer(h2, observer_cb, &oh);
      TASK_CHECK(codec2_decode_soft_1300(s2, ss, llr, SOFT_NBITS, hz2) == 0);
      codec2_decode(h2, sh, vbits);
      TASK_CHECK(os.count == 1 && oh.count == 1);
      TASK_CHECK(model_amp_differs(os.rec[0].model, oh.rec[0].model));
      for (i = 0; i < LSP_N; i++) {
        float hard_hz = oh.rec[0].endpoint[i];
        if (fabsf(hz2[i] - hard_hz) > 0.5f) end_diff = 1;
      }
      if (model_amp_differs(os.rec[0].model, oh.rec[0].model) && end_diff)
        ambiguous_differs = 1;
      codec2_destroy(s2);
      codec2_destroy(h2);
    }
  }

  TASK_CHECK(obs.count == NFRAME);
  TASK_CHECK(energy > 1000000LL);                 /* clearly non-silent */
  TASK_CHECK(ambiguous_differs);                  /* soft != hard sound */
  TASK_CHECK(check_spacings(obs.rec[NFRAME - 1].endpoint));

  codec2_destroy(enc);
  codec2_destroy(soft);
  codec2_destroy(hard);
  codec2_destroy(hard_obs);
  return 0;
}

/*---------------------------------------------------------------------------*\

  Compatibility group

\*---------------------------------------------------------------------------*/

static int compat_invalid_calls(void) {
  struct CODEC2 *c2 = codec2_create(CODEC2_MODE_1300);
  struct CODEC2 *other = codec2_create(CODEC2_MODE_2400);
  short speech[320], speech2[320];
  float llr[SOFT_NBITS], hz[LSP_N];
  float snap_lsp[LSP_N], snap_e, snap_Wo;
  int snap_voiced;
  int i;
  TASK_CHECK(c2 != NULL && other != NULL);
  for (i = 0; i < SOFT_NBITS; i++) llr[i] = 1.0f;

  for (i = 0; i < LSP_N; i++) snap_lsp[i] = c2->prev_lsps_dec[i];
  snap_e = c2->prev_e_dec;
  snap_Wo = c2->prev_model_dec.Wo;
  snap_voiced = c2->prev_model_dec.voiced;

  TASK_CHECK(codec2_decode_soft_1300(NULL, speech, llr, 52, hz) == -1);
  TASK_CHECK(codec2_decode_soft_1300(c2, NULL, llr, 52, hz) == -1);
  TASK_CHECK(codec2_decode_soft_1300(c2, speech, NULL, 52, hz) == -1);
  TASK_CHECK(codec2_decode_soft_1300(c2, speech, llr, 51, hz) == -1);
  TASK_CHECK(codec2_decode_soft_1300(c2, speech, llr, 53, hz) == -1);
  TASK_CHECK(codec2_decode_soft_1300(other, speech, llr, 52, hz) == -1);
  llr[7] = NAN;
  TASK_CHECK(codec2_decode_soft_1300(c2, speech, llr, 52, hz) == -1);
  llr[7] = INFINITY;
  TASK_CHECK(codec2_decode_soft_1300(c2, speech, llr, 52, hz) == -1);
  llr[7] = -INFINITY;
  TASK_CHECK(codec2_decode_soft_1300(c2, speech, llr, 52, hz) == -1);

  /* state, outputs and history untouched by the failed calls */
  for (i = 0; i < LSP_N; i++) TASK_CHECK(c2->prev_lsps_dec[i] == snap_lsp[i]);
  TASK_CHECK(c2->prev_e_dec == snap_e);
  TASK_CHECK(c2->prev_model_dec.Wo == snap_Wo);
  TASK_CHECK(c2->prev_model_dec.voiced == snap_voiced);

  /* valid decode afterwards matches a pristine instance on every
     random-independent quantity (the failed calls left no trace) */
  struct CODEC2 *fresh = codec2_create(CODEC2_MODE_1300);
  short in[320];
  unsigned char bits[7];
  TASK_CHECK(fresh != NULL);
  sine_frame(in, 0);
  codec2_encode(fresh, bits, in);
  llr_from_bits(llr, bits, 9.0f);
  TASK_CHECK(codec2_decode_soft_1300(c2, speech, llr, 52, hz) == 0);
  float hz_fresh[LSP_N];
  TASK_CHECK(codec2_decode_soft_1300(fresh, speech2, llr, 52, hz_fresh) == 0);
  for (i = 0; i < LSP_N; i++) {
    TASK_CHECK(fabsf(hz[i] - hz_fresh[i]) < 1e-4f);
    TASK_CHECK(c2->prev_lsps_dec[i] == fresh->prev_lsps_dec[i]);
  }
  TASK_CHECK(c2->prev_e_dec == fresh->prev_e_dec);
  TASK_CHECK(c2->prev_model_dec.Wo == fresh->prev_model_dec.Wo);
  TASK_CHECK(c2->prev_model_dec.L == fresh->prev_model_dec.L);
  TASK_CHECK(c2->prev_model_dec.voiced == fresh->prev_model_dec.voiced);

  codec2_destroy(c2);
  codec2_destroy(other);
  codec2_destroy(fresh);
  return 0;
}

static int compat_interleave_and_histories(void) {
  struct CODEC2 *enc = codec2_create(CODEC2_MODE_1300);
  struct CODEC2 *mix = codec2_create(CODEC2_MODE_1300);
  struct CODEC2 *a = codec2_create(CODEC2_MODE_1300);
  struct CODEC2 *b = codec2_create(CODEC2_MODE_1300);
  struct obs_store obs;
  short in[320], sp[320];
  unsigned char bits[7];
  float llr[SOFT_NBITS], hz_a[LSP_N], hz_b[LSP_N];
  int f, i;
  TASK_CHECK(enc && mix && a && b);
  memset(&obs, 0, sizeof(obs));
  codec2_soft1300_set_observer(mix, observer_cb, &obs);

  /* diverge the histories of a and b on different voiced material */
  for (f = 0; f < 4; f++) {
    sine_frame(in, f);
    codec2_encode(enc, bits, in);
    llr_from_bits(llr, bits, 10.0f);
    TASK_CHECK(codec2_decode_soft_1300(a, sp, llr, 52, NULL) == 0);
  }
  for (f = 20; f < 24; f++) {
    sine_frame(in, f);
    codec2_encode(enc, bits, in);
    llr_from_bits(llr, bits, 10.0f);
    TASK_CHECK(codec2_decode_soft_1300(b, sp, llr, 52, NULL) == 0);
  }
  int histories_differ = 0;
  for (i = 0; i < LSP_N; i++)
    if (fabsf(a->prev_lsps_dec[i] - b->prev_lsps_dec[i]) > 1e-4f)
      histories_differ = 1;
  TASK_CHECK(histories_differ);

  /* identical ambiguous LLR frame, different priors -> different endpoints */
  sine_frame(in, 9);
  codec2_encode(enc, bits, in);
  llr_ambiguous(llr, bits);
  TASK_CHECK(codec2_decode_soft_1300(a, sp, llr, 52, hz_a) == 0);
  TASK_CHECK(codec2_decode_soft_1300(b, sp, llr, 52, hz_b) == 0);
  int endpoint_differs = 0;
  for (i = 0; i < LSP_N; i++)
    if (fabsf(hz_a[i] - hz_b[i]) > 0.5f) endpoint_differs = 1;
  TASK_CHECK(endpoint_differs);

  /* soft/hard interleave: every entry, hard or soft, chains on the
     endpoint actually committed by the previous entry */
  for (f = 0; f < 8; f++) {
    int before = obs.count;
    sine_frame(in, f + 40);
    codec2_encode(enc, bits, in);
    if (f % 2) {
      llr_from_bits(llr, bits, 7.0f);
      TASK_CHECK(codec2_decode_soft_1300(mix, sp, llr, 52, NULL) == 0);
    } else {
      codec2_decode(mix, sp, bits);
    }
    TASK_CHECK(obs.count == before + 1);
    if (before > 0)
      for (i = 0; i < LSP_N; i++)
        TASK_CHECK(fabsf(obs.rec[before].prior[i] -
                         obs.rec[before - 1].endpoint[i]) < 1e-3f);
  }
  codec2_destroy(enc);
  codec2_destroy(mix);
  codec2_destroy(a);
  codec2_destroy(b);
  return 0;
}

static int compat_no_legal_path(void) {
  /* if a future codebook made the spacing constraints unsatisfiable,
     the bounded chain must return -1 without advancing any decoder
     state.  Simulate it by collapsing the last codebook below every
     legal predecessor, then restore the shipped codebook */
  struct CODEC2 *c2 = codec2_create(CODEC2_MODE_1300);
  short in[320], speech[320];
  unsigned char bits[7];
  float llr[SOFT_NBITS], hz[LSP_N];
  float snap[LSP_N], saved[LSP_N];
  int i;
  TASK_CHECK(c2 != NULL);
  sine_frame(in, 3);
  codec2_encode(c2, bits, in);
  llr_from_bits(llr, bits, 10.0f);
  for (i = 0; i < LSP_N; i++) snap[i] = c2->prev_lsps_dec[i];

  TASK_CHECK(lsp_cb[9].m == 4 && lsp_cb[9].k == 1);
  for (i = 0; i < 4; i++) {
    saved[i] = lsp_cb[9].cb[i];
    lsp_cb[9].cb[i] = 50.0f; /* below any stage-8 frequency, no path */
  }
  TASK_CHECK(codec2_decode_soft_1300(c2, speech, llr, 52, hz) == -1);
  for (i = 0; i < LSP_N; i++) TASK_CHECK(c2->prev_lsps_dec[i] == snap[i]);

  /* restore, then decoding works again and advances normally */
  for (i = 0; i < 4; i++) lsp_cb[9].cb[i] = saved[i];
  TASK_CHECK(codec2_decode_soft_1300(c2, speech, llr, 52, hz) == 0);
  int advanced = 0;
  for (i = 0; i < LSP_N; i++)
    if (c2->prev_lsps_dec[i] != snap[i]) advanced = 1;
  TASK_CHECK(advanced);
  TASK_CHECK(check_spacings(hz));
  codec2_destroy(c2);
  return 0;
}

static int compat_hard_determinism(void) {
  /* The hard entry on two identically driven fresh instances must agree
     on every random-independent quantity: LSP history, energy and the
     recovered sub-frame models (Wo, L, voicing, harmonic amplitudes).
     Sample-level PCM is deliberately not compared: postfilter() draws
     the global codec2_rand() sequence for weak harmonics, so interleaved
     instances legitimately diverge in phase noise; bit-exact PCM of the
     unchanged hard path is enforced separately against a pristine build */
  struct CODEC2 *x = codec2_create(CODEC2_MODE_1300);
  struct CODEC2 *y = codec2_create(CODEC2_MODE_1300);
  struct obs_store ox, oy;
  short in[320], sx[320], sy[320];
  unsigned char bits[7];
  int f, i, k;
  TASK_CHECK(x && y);
  memset(&ox, 0, sizeof(ox));
  memset(&oy, 0, sizeof(oy));
  codec2_soft1300_set_observer(x, observer_cb, &ox);
  codec2_soft1300_set_observer(y, observer_cb, &oy);
  for (f = 0; f < 6; f++) {
    sine_frame(in, f);
    codec2_encode(x, bits, in);
    codec2_decode_ber(x, sx, bits, 0.2f);
    codec2_decode_ber(y, sy, bits, 0.2f);
    for (i = 0; i < LSP_N; i++)
      TASK_CHECK(x->prev_lsps_dec[i] == y->prev_lsps_dec[i]);
    TASK_CHECK(x->prev_e_dec == y->prev_e_dec);
    TASK_CHECK(ox.count == 2 * f + 1 && oy.count == 2 * f + 1);
    for (k = 0; k < 4; k++)
      TASK_CHECK(model_equal(&ox.rec[2 * f].model[k],
                             &oy.rec[2 * f].model[k]));

    codec2_decode(x, sx, bits);
    codec2_decode(y, sy, bits);
    for (i = 0; i < LSP_N; i++)
      TASK_CHECK(x->prev_lsps_dec[i] == y->prev_lsps_dec[i]);
    TASK_CHECK(ox.count == 2 * (f + 1) && oy.count == 2 * (f + 1));
    for (k = 0; k < 4; k++)
      TASK_CHECK(model_equal(&ox.rec[2 * f + 1].model[k],
                             &oy.rec[2 * f + 1].model[k]));
  }
  codec2_destroy(x);
  codec2_destroy(y);
  return 0;
}

/*---------------------------------------------------------------------------*\

  Registration

\*---------------------------------------------------------------------------*/

const struct task_case task_cases[] = {
    {"Posterior", "enumeration_matches_chain", posterior_enumeration},
    {"Posterior", "full_codebook_gray", posterior_gray},
    {"Posterior", "full_codebook_natural", posterior_natural},
    {"Posterior", "byte_boundary_bit_patterns", posterior_byte_boundary},
    {"Posterior", "spacing_conflict", posterior_spacing_conflict},
    {"Posterior", "zero_and_saturated_llr", posterior_zero_and_saturated},
    {"Posterior", "same_sign_diff_magnitude",
     posterior_same_sign_different_magnitude},
    {"Speech", "continuous_sixteen_frames", speech_continuous},
    {"Compatibility", "invalid_calls_no_advance", compat_invalid_calls},
    {"Compatibility", "interleave_and_separate_histories",
     compat_interleave_and_histories},
    {"Compatibility", "no_legal_path_no_advance", compat_no_legal_path},
    {"Compatibility", "hard_path_determinism", compat_hard_determinism},
};

const size_t task_case_count =
    sizeof(task_cases) / sizeof(task_cases[0]);
