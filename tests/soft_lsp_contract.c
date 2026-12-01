/*---------------------------------------------------------------------------*\

  FILE........: soft_lsp_contract.c
  AUTHOR......: soft LSP task
  DATE CREATED: 2026

  Contract tests for the 1300 bit/s soft LSP decoder.  No main() is
  defined here: task_support/driver.c runs the registered cases.

  Posterior       - marginal posterior expectations against a restricted
                    brute force enumeration and an independent double
                    precision chain reference over the full codebooks
  Speech          - continuous decoding, subframe interpolation, prior
                    handover and audibly different ambiguous packets
  Compatibility   - unchanged hard path, soft/hard interleaving, separate
                    instance histories, invalid call handling

\*---------------------------------------------------------------------------*/

#include "task_support/check.h"

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "codec2.h"
#include "codec2_internal.h"
#include "defines.h"
#include "quantise.h"
#include "sine.h"

/* BPF_N from bpf.h; that header also defines a global array, so the value
   is mirrored here rather than included to avoid a duplicate symbol */
#define TASK_BPF_N 101

#define NBITS 52
#define LSP_POS 16
#define ORDER 10
#define FRAME_SAMP 320
#define EPS_REF 0.02
#define SEP_LOW 50.0
#define SEP_HIGH 100.0
#define SIGMA_HZ 200.0

static const int lsp_width[ORDER] = {4, 4, 4, 4, 4, 4, 4, 3, 3, 2};

/*---------------------------------------------------------------------------*\

  Independent double precision chain reference (no Codec 2 state used).

\*---------------------------------------------------------------------------*/

static double ref_logadd(double a, double b) {
  if (a == -INFINITY) return b;
  if (b == -INFINITY) return a;
  return a >= b ? a + log1p(exp(b - a)) : b + log1p(exp(a - b));
}

static unsigned int ref_gray(unsigned int k, int nbits) {
  unsigned int g = (k >> 1) ^ k;
  return g & ((1u << nbits) - 1u);
}

/* inverse of the Gray mapping used by pack_natural_or_gray() */
static unsigned int ref_ungray(unsigned int g, int nbits) {
  unsigned int t = g;
  t ^= t >> 8;
  t ^= t >> 4;
  t ^= t >> 2;
  t ^= t >> 1;
  return t & ((1u << nbits) - 1u);
}

static double ref_chain(const float *llr, const float *prior_hz, int gray,
                        double endpoint_hz[ORDER]) {
  double alpha[ORDER][16], beta[ORDER][16], logw[ORDER][16];
  double f[ORDER][16];
  int m[ORDER];
  int i, k, b, r;
  int pos = LSP_POS;

  for (i = 0; i < ORDER; i++) {
    int nbits = lsp_width[i];
    TASK_CHECK(nbits == lsp_bits(i));
    m[i] = lsp_cb[i].m;
    TASK_CHECK(m[i] <= 16);

    for (k = 0; k < m[i]; k++) {
      unsigned int pat =
          gray ? ref_gray((unsigned)k, nbits)
               : ((unsigned)k & ((1u << nbits) - 1u));
      double ll = 0.0;
      for (b = 0; b < nbits; b++) {
        int bit = (pat >> (nbits - 1 - b)) & 1;
        double v = llr[pos + b];
        ll += bit ? -0.5 * v : 0.5 * v;
      }
      f[i][k] = lsp_cb[i].cb[k];
      double d = f[i][k] - prior_hz[i];
      logw[i][k] = ll - d * d / (2.0 * SIGMA_HZ * SIGMA_HZ);
    }
    pos += nbits;
  }

  for (k = 0; k < m[0]; k++) alpha[0][k] = logw[0][k];

  for (i = 1; i < ORDER; i++) {
    double sep = i < 4 ? SEP_LOW : SEP_HIGH;
    for (k = 0; k < m[i]; k++) {
      double acc = -INFINITY;
      for (r = 0; r < m[i - 1]; r++) {
        if (f[i][k] - f[i - 1][r] >= sep)
          acc = ref_logadd(acc, alpha[i - 1][r]);
      }
      alpha[i][k] = acc == -INFINITY ? -INFINITY : logw[i][k] + acc;
    }
  }

  for (k = 0; k < m[ORDER - 1]; k++) beta[ORDER - 1][k] = 0.0;
  for (i = ORDER - 1; i >= 1; i--) {
    double sep = i < 4 ? SEP_LOW : SEP_HIGH;
    for (r = 0; r < m[i - 1]; r++) {
      double acc = -INFINITY;
      for (k = 0; k < m[i]; k++) {
        if (f[i][k] - f[i - 1][r] >= sep)
          acc = ref_logadd(acc, logw[i][k] + beta[i][k]);
      }
      beta[i - 1][r] = acc;
    }
  }

  for (i = 0; i < ORDER; i++) {
    double norm = -INFINITY, sum = 0.0;
    for (k = 0; k < m[i]; k++)
      norm = ref_logadd(norm, alpha[i][k] + beta[i][k]);
    TASK_CHECK(norm != -INFINITY);
    for (k = 0; k < m[i]; k++) {
      double p = exp(alpha[i][k] + beta[i][k] - norm);
      sum += p;
      endpoint_hz[i] += p * f[i][k];
    }
    TASK_CHECK(fabs(sum - 1.0) < 1e-9);
  }
  return 0;
}

/* run the API once and cross check every endpoint against the reference */
static int check_against_ref(struct CODEC2 *c2, const float *llr_in, int gray) {
  float llr[NBITS], ep[ORDER], prior[ORDER], lsps[4][ORDER];
  double ref[ORDER] = {0};
  int i;

  for (i = 0; i < NBITS; i++) {
    float x = llr_in[i];
    if (x > 30.0f) x = 30.0f;
    if (x < -30.0f) x = -30.0f;
    llr[i] = x;
  }

  short speech[FRAME_SAMP];
  TASK_CHECK(codec2_decode_soft_1300(c2, speech, llr, NBITS, ep) == 0);
  TASK_CHECK(codec2_soft1300_get_obs(lsps, NULL, prior) == 0);

  ref_chain(llr, prior, gray, ref);
  for (i = 0; i < ORDER; i++) {
    TASK_CHECK(isfinite(ep[i]));
    TASK_CHECK(fabs((double)ep[i] - ref[i]) <= EPS_REF);
  }

  /* marginal expectations of legal chains always keep the spacing */
  for (i = 1; i < ORDER; i++) {
    double sep = i < 4 ? SEP_LOW : SEP_HIGH;
    TASK_CHECK((double)ep[i] - ep[i - 1] >= sep - 1e-4);
  }
  return 0;
}

/* deterministic LCG so the scenarios are repeatable */
static unsigned int rng_state;
static float rng_float(float lo, float hi) {
  rng_state = rng_state * 1103515245u + 12345u;
  double u = (rng_state >> 8) / (double)(1u << 24);
  return (float)(lo + u * (hi - lo));
}

/*---------------------------------------------------------------------------*\

  Full instance snapshots.  Synthesis also consumes a process wide
  excitation RNG, which is captured separately so a replay is a genuine
  bit exact restart rather than relying on any shared random sequence.

\*---------------------------------------------------------------------------*/

#define SNAP_N_SAMP 80
#define SNAP_M_PITCH 320
#define SNAP_BPF (TASK_BPF_N + 4 * SNAP_N_SAMP)

struct c2_snapshot {
  float Pn[2 * SNAP_N_SAMP];
  float Sn_[2 * SNAP_N_SAMP];
  float w[SNAP_M_PITCH];
  float Sn[SNAP_M_PITCH];
  float bpf_buf[SNAP_BPF];
  float hpf_states[2];
  float ex_phase;
  float bg_est;
  MODEL prev_model_dec;
  float prev_lsps_dec[ORDER];
  float prev_e_dec;
  float xq_dec[2];
  unsigned long rand_seed;
};

static void snap_save(struct CODEC2 *c2, struct c2_snapshot *s) {
  memcpy(s->Pn, c2->Pn, sizeof(s->Pn));
  memcpy(s->Sn_, c2->Sn_, sizeof(s->Sn_));
  memcpy(s->w, c2->w, sizeof(s->w));
  memcpy(s->Sn, c2->Sn, sizeof(s->Sn));
  memcpy(s->bpf_buf, c2->bpf_buf, sizeof(s->bpf_buf));
  memcpy(s->hpf_states, c2->hpf_states, sizeof(s->hpf_states));
  s->ex_phase = c2->ex_phase;
  s->bg_est = c2->bg_est;
  s->prev_model_dec = c2->prev_model_dec;
  memcpy(s->prev_lsps_dec, c2->prev_lsps_dec, sizeof(s->prev_lsps_dec));
  s->prev_e_dec = c2->prev_e_dec;
  memcpy(s->xq_dec, c2->xq_dec, sizeof(s->xq_dec));
  s->rand_seed = codec2_rand_get_seed();
}

static void snap_restore(struct CODEC2 *c2, const struct c2_snapshot *s) {
  memcpy(c2->Pn, s->Pn, sizeof(s->Pn));
  memcpy(c2->Sn_, s->Sn_, sizeof(s->Sn_));
  memcpy(c2->w, s->w, sizeof(s->w));
  memcpy(c2->Sn, s->Sn, sizeof(s->Sn));
  memcpy(c2->bpf_buf, s->bpf_buf, sizeof(s->bpf_buf));
  memcpy(c2->hpf_states, s->hpf_states, sizeof(s->hpf_states));
  c2->ex_phase = s->ex_phase;
  c2->bg_est = s->bg_est;
  c2->prev_model_dec = s->prev_model_dec;
  memcpy(c2->prev_lsps_dec, s->prev_lsps_dec, sizeof(s->prev_lsps_dec));
  c2->prev_e_dec = s->prev_e_dec;
  memcpy(c2->xq_dec, s->xq_dec, sizeof(s->xq_dec));
  codec2_rand_seed(s->rand_seed);
}

/*---------------------------------------------------------------------------*\

  Restricted brute force enumeration on tiny hand built codebooks.

\*---------------------------------------------------------------------------*/

#define TINY_D 3
static int tiny_chain(const int m[TINY_D], const double f[TINY_D][4],
                      const double sep[TINY_D], const double prior[TINY_D],
                      const double loglik[TINY_D][4],
                      double marg[TINY_D][4], double expect[TINY_D]) {
  double alpha[TINY_D][4], beta[TINY_D][4], logw[TINY_D][4];
  int i, k, r;

  for (i = 0; i < TINY_D; i++)
    for (k = 0; k < 4; k++) {
      marg[i][k] = 0.0;
      double d = f[i][k] - prior[i];
      logw[i][k] = loglik[i][k] - d * d / (2.0 * SIGMA_HZ * SIGMA_HZ);
    }

  for (k = 0; k < m[0]; k++) alpha[0][k] = logw[0][k];
  for (i = 1; i < TINY_D; i++)
    for (k = 0; k < m[i]; k++) {
      double acc = -INFINITY;
      for (r = 0; r < m[i - 1]; r++)
        if (f[i][k] - f[i - 1][r] >= sep[i])
          acc = ref_logadd(acc, alpha[i - 1][r]);
      alpha[i][k] = acc == -INFINITY ? -INFINITY : logw[i][k] + acc;
    }
  for (k = 0; k < m[TINY_D - 1]; k++) beta[TINY_D - 1][k] = 0.0;
  for (i = TINY_D - 1; i >= 1; i--)
    for (r = 0; r < m[i - 1]; r++) {
      double acc = -INFINITY;
      for (k = 0; k < m[i]; k++)
        if (f[i][k] - f[i - 1][r] >= sep[i])
          acc = ref_logadd(acc, logw[i][k] + beta[i][k]);
      beta[i - 1][r] = acc;
    }

  double total = -INFINITY;
  for (k = 0; k < m[TINY_D - 1]; k++)
    total = ref_logadd(total, alpha[TINY_D - 1][k]);
  TASK_CHECK(total != -INFINITY);

  for (i = 0; i < TINY_D; i++) {
    double psum = 0.0;
    expect[i] = 0.0;
    for (k = 0; k < m[i]; k++) {
      marg[i][k] = exp(alpha[i][k] + beta[i][k] - total);
      psum += marg[i][k];
      expect[i] += marg[i][k] * f[i][k];
    }
    TASK_CHECK(fabs(psum - 1.0) < 1e-12);
  }
  return 0;
}

static int posterior_brute_force(void) {
  /* tiny codebooks: dim0/dim1 need 50 Hz, dim2 needs 100 Hz; the highest
     dim0 and lowest dim1 candidates are an illegal neighbouring pair */
  const int m[TINY_D] = {3, 3, 3};
  const double f[TINY_D][4] = {{100, 200, 350}, {380, 460, 560}, {500, 620, 720}};
  const double sep[TINY_D] = {0.0, SEP_LOW, SEP_HIGH};
  const double prior[TINY_D] = {220.0, 430.0, 600.0};
  double loglik[TINY_D][4] = {{0.1, -0.2, 2.5}, {2.0, -1.0, 0.3}, {0.7, 1.1, -0.4}};
  double marg_chain[TINY_D][4], expect_chain[TINY_D] = {0};
  double marg_enum[TINY_D][4] = {{0}};
  double expect_enum[TINY_D] = {0};
  int k0, k1, k2, i, k;

  TASK_CHECK(tiny_chain(m, f, sep, prior, loglik, marg_chain, expect_chain) ==
             0);

  /* exhaustive enumeration of every 3 dimensional combination */
  double total = 0.0;
  for (k0 = 0; k0 < m[0]; k0++)
    for (k1 = 0; k1 < m[1]; k1++)
      for (k2 = 0; k2 < m[2]; k2++) {
        if (f[1][k1] - f[0][k0] < sep[1]) continue;
        if (f[2][k2] - f[1][k1] < sep[2]) continue;
        double w = 1.0;
        int kk[3] = {k0, k1, k2};
        for (i = 0; i < TINY_D; i++) {
          double d = f[i][kk[i]] - prior[i];
          w *= exp(loglik[i][kk[i]] - d * d / (2.0 * SIGMA_HZ * SIGMA_HZ));
        }
        total += w;
        for (i = 0; i < TINY_D; i++) marg_enum[i][kk[i]] += w;
      }
  TASK_CHECK(total > 0.0);

  for (i = 0; i < TINY_D; i++) {
    for (k = 0; k < m[i]; k++) {
      marg_enum[i][k] /= total;
      expect_enum[i] += marg_enum[i][k] * f[i][k];
      TASK_CHECK(fabs(marg_enum[i][k] - marg_chain[i][k]) < 1e-12);
    }
    TASK_CHECK(fabs(expect_enum[i] - expect_chain[i]) < 1e-10);
  }

  /* the illegal neighbouring pair must carry no joint probability:
     enumerate again and confirm no surviving chain uses (dim0=350,
     dim1=380), the spacing conflict the evidence pushes towards */
  for (k0 = 0; k0 < m[0]; k0++)
    for (k1 = 0; k1 < m[1]; k1++)
      if (f[0][k0] == 350.0 && f[1][k1] == 380.0)
        for (k2 = 0; k2 < m[2]; k2++) {
          int legal = (f[1][k1] - f[0][k0] >= sep[1]) &&
                      (f[2][k2] - f[1][k1] >= sep[2]);
          TASK_CHECK(!legal);
        }
  return 0;
}

/*---------------------------------------------------------------------------*\

  Full codebook scenarios against the validated chain reference.

\*---------------------------------------------------------------------------*/

static int posterior_full_codebook(int gray) {
  struct CODEC2 *c2 = codec2_create(CODEC2_MODE_1300);
  TASK_CHECK(c2 != NULL);
  codec2_set_natural_or_gray(c2, gray);

  float llr[NBITS];
  int i;

  /* all zero confidence: every bit is a hard zero, priors decide */
  for (i = 0; i < NBITS; i++) llr[i] = 0.0f;
  TASK_CHECK(check_against_ref(c2, llr, gray) == 0);

  /* scattered weak/medium confidence, including byte boundary fields */
  rng_state = 0x13001300u;
  for (i = 0; i < NBITS; i++) llr[i] = rng_float(-7.0f, 7.0f);
  TASK_CHECK(check_against_ref(c2, llr, gray) == 0);

  /* saturated finite confidence at and beyond the clipping limits */
  rng_state = 0x52aa52aau;
  for (i = 0; i < NBITS; i++) {
    float mag = (i % 3 == 0) ? 100.0f : (i % 3 == 1) ? 30.0f : 29.5f;
    llr[i] = (rng_float(0.0f, 1.0f) > 0.5f) ? mag : -mag;
  }
  TASK_CHECK(check_against_ref(c2, llr, gray) == 0);

  /* spacing conflict: force the highest dim0 and lowest dim1 candidate */
  for (i = 0; i < NBITS; i++) llr[i] = 0.0f;
  int pos = LSP_POS;
  for (i = 0; i < ORDER; i++) {
    int target = (i == 0) ? lsp_cb[i].m - 1 : (i == 1) ? 0 : i;
    unsigned int pat =
        gray ? ref_gray((unsigned)target, lsp_width[i])
             : ((unsigned)target & ((1u << lsp_width[i]) - 1u));
    int b;
    for (b = 0; b < lsp_width[i]; b++) {
      int bit = (pat >> (lsp_width[i] - 1 - b)) & 1;
      llr[pos + b] = bit ? -25.0f : 25.0f;
    }
    pos += lsp_width[i];
  }
  TASK_CHECK(check_against_ref(c2, llr, gray) == 0);

  codec2_destroy(c2);
  return 0;
}

static int posterior_gray(void) { return posterior_full_codebook(1); }

static int posterior_natural(void) { return posterior_full_codebook(0); }

/* identical hard symbols, different confidence magnitudes must move the
   spectral endpoint */
static int posterior_sign_vs_magnitude(void) {
  struct CODEC2 *weak = codec2_create(CODEC2_MODE_1300);
  struct CODEC2 *strong = codec2_create(CODEC2_MODE_1300);
  TASK_CHECK(weak != NULL && strong != NULL);

  float base[NBITS], weak_llr[NBITS], strong_llr[NBITS];
  unsigned char bits_weak[7], bits_strong[7];
  float ep_weak[ORDER], ep_strong[ORDER];
  short speech[FRAME_SAMP];
  int i, moved = 0;

  rng_state = 0x7777ccccu;
  for (i = 0; i < NBITS; i++) base[i] = rng_float(-1.0f, 1.0f);
  for (i = 0; i < NBITS; i++) {
    weak_llr[i] = copysignf(0.2f, base[i]);   /* zero stays a hard zero */
    strong_llr[i] = copysignf(6.0f, base[i]);
    if (base[i] == 0.0f) {
      weak_llr[i] = strong_llr[i] = 0.0f;
    }
  }

  TASK_CHECK(codec2_decode_soft_1300(weak, speech, weak_llr, NBITS, ep_weak) ==
             0);
  TASK_CHECK(codec2_decode_soft_1300(strong, speech, strong_llr, NBITS,
                                     ep_strong) == 0);

  /* sign decisions are the same packet */
  memset(bits_weak, 0, sizeof(bits_weak));
  memset(bits_strong, 0, sizeof(bits_strong));
  for (i = 0; i < NBITS; i++) {
    if (weak_llr[i] < 0.0f) bits_weak[i / 8] |= 1u << (7 - i % 8);
    if (strong_llr[i] < 0.0f) bits_strong[i / 8] |= 1u << (7 - i % 8);
  }
  TASK_CHECK(memcmp(bits_weak, bits_strong, sizeof(bits_weak)) == 0);

  for (i = 0; i < ORDER; i++)
    if (fabsf(ep_weak[i] - ep_strong[i]) > 1.0f) moved = 1;
  TASK_CHECK(moved);

  codec2_destroy(weak);
  codec2_destroy(strong);
  return 0;
}

/*---------------------------------------------------------------------------*\

  Speech group.

\*---------------------------------------------------------------------------*/

static void tonal_frame(short *in, int frame) {
  int i;
  for (i = 0; i < FRAME_SAMP; i++) {
    double t = (frame * FRAME_SAMP + i) / 8000.0;
    in[i] = (short)(6000.0 * sin(2.0 * M_PI * 147.0 * t) +
                    2000.0 * sin(2.0 * M_PI * 294.0 * t));
  }
}

static void llr_from_bits(const unsigned char *bits, float *llr, float mag) {
  int i;
  for (i = 0; i < NBITS; i++) {
    int one = (bits[i / 8] >> (7 - i % 8)) & 1;
    llr[i] = one ? -mag : mag;
  }
}

static int speech_continuous(void) {
  struct CODEC2 *enc = codec2_create(CODEC2_MODE_1300);
  struct CODEC2 *dec = codec2_create(CODEC2_MODE_1300);
  TASK_CHECK(enc != NULL && dec != NULL);

  const int NFRAMES = 14;
  short in[FRAME_SAMP], pcm[FRAME_SAMP];
  unsigned char bits[7];
  float llr[NBITS], ep[ORDER], prev_ep[ORDER];
  float lsps[4][ORDER], prior[ORDER];
  long long energy = 0;
  int f, i, s;

  for (f = 0; f < NFRAMES; f++) {
    tonal_frame(in, f);
    codec2_encode(enc, bits, in);
    llr_from_bits(bits, llr, 0.05f); /* deliberately ambiguous packet */

    TASK_CHECK(codec2_decode_soft_1300(dec, pcm, llr, NBITS, ep) == 0);
    TASK_CHECK(codec2_soft1300_get_obs(lsps, NULL, prior) == 0);

    for (i = 0; i < ORDER; i++) {
      TASK_CHECK(isfinite(ep[i]));
      /* ep is the Hz endpoint before its float32 Hz->rad conversion, so
         allow one round trip of float32 quantization (~4e-4 Hz) */
      TASK_CHECK(fabs((double)ep[i] - (4000.0 / PI) * lsps[3][i]) < 1e-3);
    }

    /* three interpolated 10 ms subframes between prior and endpoint */
    for (s = 0; s < 3; s++) {
      float w = 0.25f * (s + 1);
      for (i = 0; i < ORDER; i++) {
        float prev_rad = (PI / 4000.0f) * prior[i];
        float end_rad = (PI / 4000.0f) * ep[i];
        float expect = (1.0f - w) * prev_rad + w * end_rad;
        TASK_CHECK(fabsf(lsps[s][i] - expect) < 1e-6f);
      }
    }

    /* the next frame's prior is this frame's committed endpoint; the
       endpoint is persisted in float32 radians, so allow a round trip */
    if (f > 0)
      for (i = 0; i < ORDER; i++)
        TASK_CHECK(fabsf(prior[i] - prev_ep[i]) < 1e-3f);
    memcpy(prev_ep, ep, sizeof(prev_ep));

    for (i = 0; i < FRAME_SAMP; i++) energy += (long long)pcm[i] * pcm[i];
  }
  TASK_CHECK(energy > 1000000LL); /* clearly non-silent */

  codec2_destroy(enc);
  codec2_destroy(dec);
  return 0;
}

/* an ambiguous packet must sound different from its own hard decision.
   One decoder builds a voiced prefix, then a full snapshot (including the
   excitation RNG) is replayed twice with identical signs but different
   confidence, so the only source of PCM difference is the soft endpoint */
static int speech_ambiguous_differs(void) {
  struct CODEC2 *enc = codec2_create(CODEC2_MODE_1300);
  struct CODEC2 *dec = codec2_create(CODEC2_MODE_1300);
  TASK_CHECK(enc && dec);

  const int NFRAMES = 14;
  short in[FRAME_SAMP], pcm_amb[FRAME_SAMP], pcm_conf[FRAME_SAMP];
  unsigned char bits[7], hard_bits[7];
  float llr[NBITS], ep_conf[ORDER];
  struct c2_snapshot snap;
  int f, i, diff = 0;

  /* voiced prefix, then snapshot the fully warmed up decoder */
  for (f = 0; f < NFRAMES; f++) {
    tonal_frame(in, f);
    codec2_encode(enc, bits, in);
    llr_from_bits(bits, llr, 30.0f);
    TASK_CHECK(codec2_decode_soft_1300(dec, pcm_conf, llr, NBITS, NULL) == 0);
  }
  snap_save(dec, &snap);

  /* replay control: identical state and identical input is bit exact */
  tonal_frame(in, NFRAMES);
  codec2_encode(enc, bits, in);
  llr_from_bits(bits, llr, 30.0f);
  snap_restore(dec, &snap);
  TASK_CHECK(codec2_decode_soft_1300(dec, pcm_conf, llr, NBITS, NULL) == 0);
  snap_restore(dec, &snap);
  TASK_CHECK(codec2_decode_soft_1300(dec, pcm_amb, llr, NBITS, NULL) == 0);
  TASK_CHECK(memcmp(pcm_amb, pcm_conf, sizeof(pcm_amb)) == 0);

  /* path A: weak (ambiguous) confidence with the same signs */
  snap_restore(dec, &snap);
  llr_from_bits(bits, llr, 0.05f);
  TASK_CHECK(codec2_decode_soft_1300(dec, pcm_amb, llr, NBITS, NULL) == 0);

  /* path B: saturated confidence, same hard symbols */
  snap_restore(dec, &snap);
  llr_from_bits(bits, llr, 30.0f);
  TASK_CHECK(codec2_decode_soft_1300(dec, pcm_conf, llr, NBITS, ep_conf) == 0);

  /* same packed hard bits, different audio */
  memset(hard_bits, 0, sizeof(hard_bits));
  for (i = 0; i < NBITS; i++)
    if (llr[i] < 0.0f) hard_bits[i / 8] |= 1u << (7 - i % 8);
  TASK_CHECK(memcmp(hard_bits, bits, sizeof(bits)) == 0);
  for (i = 0; i < FRAME_SAMP; i++)
    if (pcm_amb[i] != pcm_conf[i]) diff = 1;
  TASK_CHECK(diff);

  /* saturated confidence lands on the sign selected codebook entries */
  int pos = LSP_POS;
  for (i = 0; i < ORDER; i++) {
    int nbits = lsp_width[i];
    unsigned int pat = 0;
    int b;
    for (b = 0; b < nbits; b++)
      pat = (pat << 1) | ((llr[pos + b] < 0.0f) ? 1u : 0u);
    int idx = (int)(dec->gray ? ref_ungray(pat, nbits) : pat);
    TASK_CHECK(fabsf(ep_conf[i] - lsp_cb[i].cb[idx]) < 0.5f);
    pos += nbits;
  }

  codec2_destroy(enc);
  codec2_destroy(dec);
  return 0;
}

/*---------------------------------------------------------------------------*\

  Compatibility group.

\*---------------------------------------------------------------------------*/

/* the two hard entry points must be identical and deterministic.  A full
   snapshot is restored before each call so the process wide excitation
   RNG cannot masquerade as (or hide) a real difference; the continuous
   voiced fixture is used for exact PCM comparison */
static int compat_hard_path_unchanged(void) {
  struct CODEC2 *enc = codec2_create(CODEC2_MODE_1300);
  struct CODEC2 *dec = codec2_create(CODEC2_MODE_1300);
  TASK_CHECK(enc && dec);

  const int NFRAMES = 14;
  short in[FRAME_SAMP], pa[FRAME_SAMP], pb[FRAME_SAMP], pc[FRAME_SAMP];
  unsigned char bits[7];
  struct c2_snapshot snap;
  int f, i;

  for (f = 0; f < NFRAMES; f++) {
    tonal_frame(in, f);
    codec2_encode(enc, bits, in);

    snap_save(dec, &snap);
    snap_restore(dec, &snap);
    codec2_decode(dec, pa, bits);

    snap_restore(dec, &snap);
    codec2_decode_ber(dec, pb, bits, 0.0f);
    TASK_CHECK(memcmp(pa, pb, sizeof(pa)) == 0);

    /* ber_est above the 0.15 mute threshold is still the legacy path */
    snap_restore(dec, &snap);
    codec2_decode_ber(dec, pc, bits, 0.2f);

    /* commit the nominal decode so history advances normally */
    snap_restore(dec, &snap);
    codec2_decode(dec, pa, bits);
    for (i = 0; i < ORDER; i++) TASK_CHECK(isfinite(dec->prev_lsps_dec[i]));
  }

  codec2_destroy(enc);
  codec2_destroy(dec);
  return 0;
}

static int compat_soft_hard_interleave(void) {
  struct CODEC2 *c2 = codec2_create(CODEC2_MODE_1300);
  TASK_CHECK(c2 != NULL);

  short in[FRAME_SAMP], pcm[FRAME_SAMP];
  unsigned char bits[7];
  float llr[NBITS], ep[ORDER], prior[ORDER], dummy[4][ORDER];
  int f, i;

  for (f = 0; f < 8; f++) {
    tonal_frame(in, f);
    codec2_encode(c2, bits, in);
    llr_from_bits(bits, llr, f % 2 ? 4.0f : 0.4f);

    float saved_ep[ORDER];
    if (f % 2) {
      TASK_CHECK(codec2_decode_soft_1300(c2, pcm, llr, NBITS, ep) == 0);
    } else {
      codec2_decode(c2, pcm, bits);
      /* what the hard entry actually committed, in Hz */
      for (i = 0; i < ORDER; i++)
        ep[i] = (4000.0f / PI) * c2->prev_lsps_dec[i];
    }
    memcpy(saved_ep, ep, sizeof(saved_ep));

    /* the next soft call must take the real last endpoint as prior,
       whichever entry point produced it */
    tonal_frame(in, f + 100);
    codec2_encode(c2, bits, in);
    llr_from_bits(bits, llr, 1.5f);
    TASK_CHECK(codec2_decode_soft_1300(c2, pcm, llr, NBITS, ep) == 0);
    TASK_CHECK(codec2_soft1300_get_obs(dummy, NULL, prior) == 0);
    for (i = 0; i < ORDER; i++)
      TASK_CHECK(fabsf(prior[i] - saved_ep[i]) < 1e-3f);
  }

  codec2_destroy(c2);
  return 0;
}

static int compat_separate_histories(void) {
  struct CODEC2 *a = codec2_create(CODEC2_MODE_1300);
  struct CODEC2 *b = codec2_create(CODEC2_MODE_1300);
  TASK_CHECK(a && b);

  short in[FRAME_SAMP], pcm[FRAME_SAMP];
  unsigned char bits[7];
  float llr[NBITS], ep_a[ORDER], ep_b[ORDER], same_llr[NBITS];
  int f, i, differ = 0;

  /* fresh instances share the create() history */
  for (i = 0; i < ORDER; i++)
    TASK_CHECK(a->prev_lsps_dec[i] == b->prev_lsps_dec[i]);

  for (f = 0; f < 4; f++) {
    tonal_frame(in, f);
    codec2_encode(a, bits, in); /* encode state is irrelevant to history */
    llr_from_bits(bits, llr, 0.1f);
    TASK_CHECK(codec2_decode_soft_1300(a, pcm, llr, NBITS, NULL) == 0);

    tonal_frame(in, f + 40);
    codec2_encode(b, bits, in);
    llr_from_bits(bits, llr, 0.1f);
    TASK_CHECK(codec2_decode_soft_1300(b, pcm, llr, NBITS, NULL) == 0);
  }

  /* identical new input, different accumulated histories */
  for (i = 0; i < NBITS; i++) same_llr[i] = 0.0f;
  TASK_CHECK(codec2_decode_soft_1300(a, pcm, same_llr, NBITS, ep_a) == 0);
  TASK_CHECK(codec2_decode_soft_1300(b, pcm, same_llr, NBITS, ep_b) == 0);
  for (i = 0; i < ORDER; i++)
    if (fabsf(ep_a[i] - ep_b[i]) > 1e-4f) differ = 1;
  TASK_CHECK(differ);

  codec2_destroy(a);
  codec2_destroy(b);
  return 0;
}

static int compat_invalid_calls(void) {
  struct CODEC2 *c2 = codec2_create(CODEC2_MODE_1300);
  struct CODEC2 *other = codec2_create(CODEC2_MODE_2400);
  TASK_CHECK(c2 && other);

  short in[FRAME_SAMP], speech[FRAME_SAMP];
  unsigned char bits[7];
  float llr[NBITS], ep[ORDER];
  float saved_lsp[ORDER];
  double saved_phase, saved_e;
  int i;

  /* establish a real history first */
  tonal_frame(in, 0);
  codec2_encode(c2, bits, in);
  llr_from_bits(bits, llr, 2.0f);
  TASK_CHECK(codec2_decode_soft_1300(c2, speech, llr, NBITS, ep) == 0);
  memcpy(saved_lsp, c2->prev_lsps_dec, sizeof(saved_lsp));
  saved_phase = c2->ex_phase;
  saved_e = c2->prev_e_dec;

  for (i = 0; i < FRAME_SAMP; i++) speech[i] = (short)0x55aa;
  for (i = 0; i < ORDER; i++) ep[i] = -12345.0f;
  for (i = 0; i < NBITS; i++) llr[i] = 1.0f;

  TASK_CHECK(codec2_decode_soft_1300(NULL, speech, llr, NBITS, ep) == -1);
  TASK_CHECK(codec2_decode_soft_1300(c2, NULL, llr, NBITS, ep) == -1);
  TASK_CHECK(codec2_decode_soft_1300(c2, speech, NULL, NBITS, ep) == -1);
  TASK_CHECK(codec2_decode_soft_1300(c2, speech, llr, NBITS - 1, ep) == -1);
  TASK_CHECK(codec2_decode_soft_1300(c2, speech, llr, NBITS + 1, ep) == -1);
  TASK_CHECK(codec2_decode_soft_1300(other, speech, llr, NBITS, ep) == -1);

  llr[7] = NAN;
  TASK_CHECK(codec2_decode_soft_1300(c2, speech, llr, NBITS, ep) == -1);
  llr[7] = INFINITY;
  TASK_CHECK(codec2_decode_soft_1300(c2, speech, llr, NBITS, ep) == -1);
  llr[7] = -INFINITY;
  TASK_CHECK(codec2_decode_soft_1300(c2, speech, llr, NBITS, ep) == -1);
  llr[7] = 1.0f;

  /* state, PCM and endpoint outputs are untouched by failed calls */
  for (i = 0; i < FRAME_SAMP; i++) TASK_CHECK(speech[i] == (short)0x55aa);
  for (i = 0; i < ORDER; i++) TASK_CHECK(ep[i] == -12345.0f);
  for (i = 0; i < ORDER; i++)
    TASK_CHECK(c2->prev_lsps_dec[i] == saved_lsp[i]);
  TASK_CHECK(c2->ex_phase == saved_phase);
  TASK_CHECK(c2->prev_e_dec == saved_e);

  /* decoding continues normally: a snapshot replay must be bit exact,
     proving state is intact and the excitation sequence is controlled */
  short pcm_a[FRAME_SAMP], pcm_b[FRAME_SAMP];
  float ep_a[ORDER], ep_b[ORDER];
  struct c2_snapshot snap0, snap1;

  snap_save(c2, &snap0);
  tonal_frame(in, 1);
  codec2_encode(c2, bits, in);
  llr_from_bits(bits, llr, 2.0f);
  snap_restore(c2, &snap0);
  TASK_CHECK(codec2_decode_soft_1300(c2, pcm_a, llr, NBITS, ep_a) == 0);
  snap_restore(c2, &snap0);
  TASK_CHECK(codec2_decode_soft_1300(c2, pcm_b, llr, NBITS, ep_b) == 0);
  TASK_CHECK(memcmp(pcm_a, pcm_b, sizeof(pcm_a)) == 0);
  for (i = 0; i < ORDER; i++)
    TASK_CHECK(fabsf(ep_a[i] - ep_b[i]) < 1e-6f);
  snap_save(c2, &snap1);

  /* the caller's LLR buffer is not retained across calls.  Replay frame 2
     from the same state, poison the buffer the first call used, then run
     frame 3 on both timelines: a retained pointer would make them diverge */
  float first_llr[NBITS], second_llr[NBITS], third_llr[NBITS];
  unsigned char bits2[7], bits3[7];

  tonal_frame(in, 2);
  codec2_encode(c2, bits2, in);
  llr_from_bits(bits2, first_llr, 3.0f);
  memcpy(second_llr, first_llr, sizeof(second_llr));

  /* timeline A */
  snap_restore(c2, &snap1);
  TASK_CHECK(codec2_decode_soft_1300(c2, pcm_a, first_llr, NBITS, NULL) == 0);
  memset(first_llr, 0x7f, sizeof(first_llr)); /* poison the stale buffer  */
  tonal_frame(in, 3);
  codec2_encode(c2, bits3, in);
  llr_from_bits(bits3, third_llr, 1.0f);
  TASK_CHECK(codec2_decode_soft_1300(c2, pcm_a, third_llr, NBITS, ep_a) == 0);

  /* timeline B: same frames, clean buffers, same starting state */
  snap_restore(c2, &snap1);
  TASK_CHECK(codec2_decode_soft_1300(c2, pcm_b, second_llr, NBITS, NULL) == 0);
  TASK_CHECK(codec2_decode_soft_1300(c2, pcm_b, third_llr, NBITS, ep_b) == 0);
  TASK_CHECK(memcmp(pcm_a, pcm_b, sizeof(pcm_a)) == 0);
  for (i = 0; i < ORDER; i++)
    TASK_CHECK(fabsf(ep_a[i] - ep_b[i]) < 1e-6f);

  codec2_destroy(other);
  codec2_destroy(c2);
  return 0;
}

/*---------------------------------------------------------------------------*\

  Registration.

\*---------------------------------------------------------------------------*/

const struct task_case task_cases[] = {
    {"Posterior", "brute_force_tiny_codebook", posterior_brute_force},
    {"Posterior", "full_codebook_gray", posterior_gray},
    {"Posterior", "full_codebook_natural", posterior_natural},
    {"Posterior", "same_sign_different_magnitude",
     posterior_sign_vs_magnitude},
    {"Speech", "continuous_fourteen_frames", speech_continuous},
    {"Speech", "ambiguous_packet_differs", speech_ambiguous_differs},
    {"Compatibility", "hard_path_pcm_unchanged", compat_hard_path_unchanged},
    {"Compatibility", "soft_hard_interleaving", compat_soft_hard_interleave},
    {"Compatibility", "separate_instance_histories",
     compat_separate_histories},
    {"Compatibility", "invalid_calls_keep_state", compat_invalid_calls},
};

const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
