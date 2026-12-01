/*****************************************************************************
 * This file is part of Kvazaar HEVC encoder.
 *
 * Per-frame target bitrate switching with a delayed, actual-AU-byte
 * feedback frontier. See frame_bitrate.h for the accounting rules.
 ****************************************************************************/

#include "frame_bitrate.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "global.h" // IWYU pragma: keep


struct kvz_frame_bitrate {
  int32_t fps_num;
  int32_t fps_denom;
  int owf;
  int32_t base_rate;

  /* Number of accepted input frames; the next accepted index is accepted. */
  size_t accepted;
  int32_t current_rate;

  int32_t *rates;          /*!< Effective rate r_n for each accepted frame */
  size_t rates_cap;

  /*! w_prefix[k] = sum_{i=0..k-1} r_i * fps_denom, w_prefix[0] = 0. */
  uint64_t *w_prefix;
  size_t w_prefix_cap;

  kvz_fbr_diag *diag;      /*!< Target snapshot indexed by frame n */
  size_t diag_cap;

  /*! a_prefix[k] = sum of actual AU bits of frames 0..k-1. */
  uint64_t *a_prefix;
  size_t a_prefix_cap;
  size_t settled;          /*!< Number of frames settled in output order */
};


int kvz_fbr_config_supported(const kvz_config *cfg)
{
  if (!cfg || !cfg->frame_bitrate) return 1;

  int ok = 1;

#if KVZ_BIT_DEPTH != 8
  fprintf(stderr, "frame-bitrate: only the 8-bit build is supported.\n");
  ok = 0;
#endif
  if (cfg->input_bitdepth != 8) {
    fprintf(stderr, "frame-bitrate: requires 8-bit input (input-bitdepth=8).\n");
    ok = 0;
  }
  if (cfg->chroma_format != KVZ_CSP_420 ||
      cfg->input_format != KVZ_FORMAT_P420) {
    fprintf(stderr, "frame-bitrate: requires progressive 4:2:0 (I420) input.\n");
    ok = 0;
  }
  if (cfg->source_scan_type != KVZ_INTERLACING_NONE) {
    fprintf(stderr, "frame-bitrate: requires progressive (non-interlaced) input.\n");
    ok = 0;
  }
  if (cfg->gop_len != 0) {
    fprintf(stderr, "frame-bitrate: requires gop=0 (GOP disabled).\n");
    ok = 0;
  }
  if (cfg->rc_algorithm != KVZ_LAMBDA) {
    fprintf(stderr, "frame-bitrate: requires the lambda rate-control algorithm.\n");
    ok = 0;
  }
  if (cfg->target_bitrate <= 0) {
    fprintf(stderr, "frame-bitrate: requires a positive target_bitrate.\n");
    ok = 0;
  }
  if (cfg->framerate_num <= 0 || cfg->framerate_denom <= 0) {
    fprintf(stderr, "frame-bitrate: requires positive framerate_num/framerate_denom.\n");
    ok = 0;
  }
  if (cfg->intra_bit_allocation) {
    fprintf(stderr, "frame-bitrate: requires intra_bit_allocation off.\n");
    ok = 0;
  }
  if (cfg->roi.file_path != NULL) {
    fprintf(stderr, "frame-bitrate: requires ROI file support disabled.\n");
    ok = 0;
  }
  if (cfg->vaq != 0) {
    fprintf(stderr, "frame-bitrate: requires VAQ (vaq=0) disabled.\n");
    ok = 0;
  }

  return ok;
}


static int fbr_grow(void **array, size_t *cap, size_t need, size_t elem_size)
{
  if (need <= *cap) return 1;
  size_t new_cap = *cap ? *cap : 64;
  while (new_cap < need) {
    if (new_cap > SIZE_MAX / 2) return 0;
    new_cap *= 2;
  }
  void *grown = realloc(*array, new_cap * elem_size);
  if (!grown) return 0;
  *array = grown;
  *cap = new_cap;
  return 1;
}


kvz_frame_bitrate *kvz_fbr_create(const kvz_config *cfg, int owf)
{
  kvz_frame_bitrate *fbr = calloc(1, sizeof(*fbr));
  if (!fbr) return NULL;

  fbr->fps_num = cfg->framerate_num;
  fbr->fps_denom = cfg->framerate_denom;
  fbr->owf = owf > 0 ? owf : 0;
  fbr->base_rate = cfg->target_bitrate;
  fbr->current_rate = cfg->target_bitrate;

  // Rational prefix starts with the empty prefix.
  if (!fbr_grow((void **)&fbr->w_prefix, &fbr->w_prefix_cap, 1, sizeof(*fbr->w_prefix))) {
    kvz_fbr_destroy(fbr);
    return NULL;
  }
  fbr->w_prefix[0] = 0;

  if (!fbr_grow((void **)&fbr->a_prefix, &fbr->a_prefix_cap, 1, sizeof(*fbr->a_prefix))) {
    kvz_fbr_destroy(fbr);
    return NULL;
  }
  fbr->a_prefix[0] = 0;

  return fbr;
}


void kvz_fbr_destroy(kvz_frame_bitrate *fbr)
{
  if (!fbr) return;
  free(fbr->rates);
  free(fbr->w_prefix);
  free(fbr->diag);
  free(fbr->a_prefix);
  free(fbr);
}


int kvz_fbr_accept(kvz_frame_bitrate *fbr, int32_t cmd, int32_t *rate_out)
{
  if (!fbr) return 0;
  if (cmd < 0) return 0;

  // A positive command sets the rate from this frame on; zero inherits the
  // last accepted effective rate (initialized to the config target bitrate).
  int32_t rate = cmd > 0 ? cmd : fbr->current_rate;
  size_t n = fbr->accepted;

  if (!fbr_grow((void **)&fbr->rates, &fbr->rates_cap, n + 1, sizeof(*fbr->rates))) {
    return 0;
  }
  if (!fbr_grow((void **)&fbr->w_prefix, &fbr->w_prefix_cap, n + 2,
                sizeof(*fbr->w_prefix))) {
    return 0;
  }
  if (!fbr_grow((void **)&fbr->diag, &fbr->diag_cap, n + 1, sizeof(*fbr->diag))) {
    return 0;
  }

  fbr->rates[n] = rate;
  // Rational prefix numerator: sum(r_i * denom). Division by num happens when
  // E_m is read, so no per-frame rounding is introduced.
  fbr->w_prefix[n + 1] =
    fbr->w_prefix[n] + (uint64_t)rate * (uint64_t)fbr->fps_denom;

  fbr->accepted = n + 1;
  fbr->current_rate = rate;

  if (rate_out) *rate_out = rate;
  return 1;
}


int kvz_fbr_frontier(int n, int owf)
{
  int m = n - owf;
  return m > 0 ? m : 0;
}


double kvz_fbr_nominal_q(int32_t rate, int32_t fps_num, int32_t fps_denom)
{
  return (double)rate * (double)fps_denom / (double)fps_num;
}


uint64_t kvz_fbr_earned_prefix(const int32_t *rates, size_t count,
                                int32_t fps_denom, int32_t fps_num)
{
  uint64_t numerator = 0;
  for (size_t i = 0; i < count; ++i) {
    numerator += (uint64_t)rates[i] * (uint64_t)fps_denom;
  }
  return numerator / (uint64_t)fps_num;
}


double kvz_fbr_correct_target(double q_n, uint64_t earned_bits,
                              uint64_t actual_bits)
{
  double target = q_n + ((double)earned_bits - (double)actual_bits) / 40.0;
  if (target < 200.0) target = 200.0;
  return target;
}


int kvz_fbr_frame_target(kvz_frame_bitrate *fbr, int32_t n, kvz_fbr_diag *out)
{
  if (!fbr || n < 0 || (size_t)n >= fbr->accepted) return 0;

  int m = kvz_fbr_frontier(n, fbr->owf);
  if ((size_t)m > fbr->accepted) return 0;

  // E_m from the rational prefix accumulated over the accepted rates.
  uint64_t earned = fbr->w_prefix[m] / (uint64_t)fbr->fps_num;

  // A_m is the settled actual-Annex-B prefix. At target-setup time the
  // encoder's output ordering guarantees that exactly the first m frames
  // have completed (m = max(0, n - owf)).
  uint64_t actual = 0;
  if ((size_t)m <= fbr->settled) {
    actual = fbr->a_prefix[m];
  }

  double q = kvz_fbr_nominal_q(fbr->rates[n], fbr->fps_num, fbr->fps_denom);
  double target = kvz_fbr_correct_target(q, earned, actual);

  kvz_fbr_diag diag;
  diag.rc_bitrate = fbr->rates[n];
  diag.feedback_frames = (uint32_t)m;
  diag.earned_bits = earned;
  diag.actual_bits = actual;
  diag.target_bits = target;

  fbr->diag[n] = diag;
  if (out) *out = diag;
  return 1;
}


void kvz_fbr_set_actual_bytes(kvz_frame_bitrate *fbr, int32_t n, uint32_t bytes)
{
  if (!fbr || n < 0) return;

  // The encoder outputs access units in input order and waits on the bitstream
  // job of each output state before returning it, so settlements arrive as
  // n = 0,1,2,... . A frame that finishes early is never settled ahead of
  // the output frontier.
  if ((size_t)n != fbr->settled) return;

  if (!fbr_grow((void **)&fbr->a_prefix, &fbr->a_prefix_cap,
                fbr->settled + 2, sizeof(*fbr->a_prefix))) {
    return;
  }

  uint64_t bits = (uint64_t)bytes * 8u;
  fbr->a_prefix[fbr->settled + 1] = fbr->a_prefix[fbr->settled] + bits;
  ++fbr->settled;
}


int kvz_fbr_get_diag(const kvz_frame_bitrate *fbr, int32_t n, kvz_fbr_diag *out)
{
  if (!fbr || !out || n < 0 || (size_t)n >= fbr->diag_cap || !fbr->diag) {
    return 0;
  }
  if (fbr->diag[n].target_bits < 200.0) return 0;
  *out = fbr->diag[n];
  return 1;
}
