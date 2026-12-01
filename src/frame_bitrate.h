#ifndef FRAME_BITRATE_H_
#define FRAME_BITRATE_H_
/*****************************************************************************
 * This file is part of Kvazaar HEVC encoder.
 *
 * Frame-by-frame target bitrate switching for the lambda rate-control chain.
 *
 * The feature is disabled unless kvz_config.frame_bitrate is set. When
 * enabled, each input kvz_picture carries an rc_bitrate command:
 *   > 0 : new effective rate in bits/s, starting with this picture
 *   0   : inherit the effective rate of the previous accepted input
 *         (the first picture inherits kvz_config.target_bitrate)
 *   < 0 : retryable error: encoder_encode returns 0 without consuming the
 *         picture or advancing the accepted-input sequence
 *
 * For input frame n (0-based) with effective rate r_n, nominal per-frame
 * target is q_n = r_n * framerate_denom / framerate_num. The feedback
 * frontier is m = max(0, n - owf). E_m is the rational prefix
 * floor(sum_{i=0..m-1} r_i * framerate_denom / framerate_num), accumulated
 * as an integer numerator prefix (no per-frame rounding). A_m is the sum of
 * the complete Annex-B output costs in bits of the first m completed frames.
 * The frame target handed to the existing lambda allocation chain is
 * T_n = max(200, q_n + (E_m - A_m) / 40.0).
 ****************************************************************************/

#include <stdint.h>

#include "kvazaar.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * \brief Accounting snapshot returned in kvz_frame_info for one output frame.
 */
typedef struct kvz_fbr_diag {
  int32_t  rc_bitrate;        /*!< Effective rate r_n bound to the frame */
  uint32_t feedback_frames;  /*!< Feedback frontier m */
  uint64_t earned_bits;      /*!< E_m: rational prefix target, in bits */
  uint64_t actual_bits;      /*!< A_m: completed AU cost prefix, in bits */
  double   target_bits;      /*!< T_n: target handed to the lambda chain */
} kvz_fbr_diag;

typedef struct kvz_frame_bitrate kvz_frame_bitrate;

/**
 * \brief Check that frame-bitrate mode supports the given configuration.
 *
 * When frame_bitrate is disabled this always returns 1.
 *
 * \return 1 if the configuration is supported, 0 otherwise.
 */
int kvz_fbr_config_supported(const kvz_config *cfg);

/**
 * \brief Create the per-encoder frame-bitrate controller.
 *
 * \param cfg  configuration with frame_bitrate enabled
 * \param owf  resolved owf value used for the feedback frontier
 * \return controller or NULL on allocation failure
 */
kvz_frame_bitrate *kvz_fbr_create(const kvz_config *cfg, int owf);

/**
 * \brief Destroy a controller created by kvz_fbr_create.
 */
void kvz_fbr_destroy(kvz_frame_bitrate *fbr);

/**
 * \brief Bind the effective rate of the next accepted input frame.
 *
 * \param fbr       controller
 * \param cmd       kvz_picture.rc_bitrate command
 * \param rate_out  receives the resolved effective rate, may be NULL
 * \return 1 on acceptance, 0 if cmd is negative (no state changed)
 */
int kvz_fbr_accept(kvz_frame_bitrate *fbr, int32_t cmd, int32_t *rate_out);

/**
 * \brief Compute and store the target snapshot for frame n.
 *
 * Called from the existing lambda/QP allocation chain while frame n is
 * being set up, on the encoder call thread.
 *
 * \return 1 and fills *out when n is a known accepted frame, 0 otherwise.
 */
int kvz_fbr_frame_target(kvz_frame_bitrate *fbr, int32_t n, kvz_fbr_diag *out);

/**
 * \brief Settle the actual complete Annex-B AU byte count of output frame n.
 *
 * Output frames are settled in input order through the encoder's existing
 * task dependencies and output ring, so only the contiguous completed
 * frontier is recorded.
 */
void kvz_fbr_set_actual_bytes(kvz_frame_bitrate *fbr, int32_t n, uint32_t bytes);

/**
 * \brief Retrieve the diagnostic snapshot stored for output frame n.
 * \return 1 if the snapshot exists, 0 otherwise.
 */
int kvz_fbr_get_diag(const kvz_frame_bitrate *fbr, int32_t n, kvz_fbr_diag *out);

/** \brief Feedback frontier m = max(0, n - owf). */
int kvz_fbr_frontier(int n, int owf);

/** \brief Nominal per-frame target q_n = rate * denom / num (floating point). */
double kvz_fbr_nominal_q(int32_t rate, int32_t fps_num, int32_t fps_denom);

/**
 * \brief Rational prefix E_m from per-frame effective rates.
 *
 * Returns floor(sum(r_i * fps_denom) / fps_num) using a single integer
 * division of the accumulated numerator.
 */
uint64_t kvz_fbr_earned_prefix(const int32_t *rates, size_t count,
                               int32_t fps_denom, int32_t fps_num);

/** \brief T_n = max(200, q_n + (E_m - A_m) / 40.0). */
double kvz_fbr_correct_target(double q_n, uint64_t earned_bits,
                               uint64_t actual_bits);

#ifdef __cplusplus
}
#endif

#endif // FRAME_BITRATE_H_
