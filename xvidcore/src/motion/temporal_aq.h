/*****************************************************************************
 *
 *  XVID MPEG-4 VIDEO CODEC
 *  - Global temporal adaptive quantization -
 *
 *  This program is free software ; you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation ; either version 2 of the License, or
 *  (at your option) any later version.
 *
 *  This program is distributed in the hope that it will be useful,
 *  but WITHOUT ANY WARRANTY ; without even the implied warranty of
 *  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 *  GNU General Public License for more details.
 *
 *  You should have received a copy of the GNU General Public License
 *  along with this program ; if not, write to the Free Software
 *  Foundation, Inc., 59 Temple Place, Suite 330, Boston, MA  02111-1307 USA
 *
 ****************************************************************************/

#ifndef _TEMPORAL_AQ_H_
#define _TEMPORAL_AQ_H_

#include <stddef.h>
#include <stdint.h>

#include "xvid.h"

/* Diagnostics exported by the global temporal AQ feature.
 *
 * accepted         inputs accepted into the bounded window
 * encoded          frames really emitted by the encoder
 * analyses         completed 16x16 block matches (one per macroblock
 *                  per analysed adjacent source pair)
 * pending          current window occupancy (accepted - encoded)
 * mb_count         configured total number of macroblocks
 * frame_index      display-order index of the last emitted root frame,
 *                  -1 before the first output
 * feedback_mass    sum(g[i] - 1) over the last emitted root frame
 * propagated_mass  sum(u[i] - g[i]) over the last emitted root frame
 * projection_cost  minimum weighted squared projection error of the
 *                  planned integer quantizer sequence
 */
typedef struct
{
	uint64_t accepted;
	uint64_t encoded;
	uint64_t analyses;

	int pending;
	int mb_count;
	int64_t frame_index;

	double feedback_mass;
	double propagated_mass;
	double projection_cost;
} xvid_temporal_aq_stats_t;

/*
 * Query the temporal AQ state attached to an encoder handle.
 *
 * Returns 1 when the query succeeds, 0 otherwise (outputs are left
 * untouched on failure).
 *
 * - stats is mandatory.
 * - importance == NULL && qp == NULL && count == 0 only fills stats.
 * - otherwise both arrays must be non-NULL and count must be at least
 *   the configured macroblock count; the importance u[] of the most
 *   recently emitted root frame and its planned quantizer sequence are
 *   copied (zeroes before the first output).
 *
 * Reading diagnostics never advances the encoder state. The same empty
 * state (frame_index == -1, zeroed counters and arrays) is reported when
 * XVID_GLOBAL_TEMPORAL_AQ was not enabled at creation time.
 */
int xvid_temporal_aq_get(void *handle,
						 xvid_temporal_aq_stats_t *stats,
						 double *importance,
						 unsigned char *qp,
						 size_t count);

/* Opaque context owned by the encoder. */
typedef struct TemporalAQ TemporalAQ;

/* Create-time restriction check; returns 0 when the configuration is
 * legal for XVID_GLOBAL_TEMPORAL_AQ, an XVID_ERR_* code otherwise. */
int temporal_aq_validate_create(const xvid_enc_create_t *create);

/* Allocate the context. Returns NULL on allocation failure. */
TemporalAQ *temporal_aq_create(int width, int height);

void temporal_aq_destroy(TemporalAQ *taq);

/* Per-frame restriction check for a non-NULL input; returns 0 or an
 * XVID_ERR_* code. Illegal combinations are rejected, never silently
 * downgraded. */
int temporal_aq_validate_frame(TemporalAQ *taq, const xvid_enc_frame_t *frame);

/* Accept a non-NULL input: pixels and frame parameters are copied, so
 * the caller may release or reuse its buffers immediately. */
int temporal_aq_accept(TemporalAQ *taq, const xvid_enc_frame_t *frame);

/* Stop accepting inputs; only window draining remains. */
void temporal_aq_begin_flush(TemporalAQ *taq);

int temporal_aq_flushing(const TemporalAQ *taq);

/* Number of frames currently held in the bounded window. */
int temporal_aq_pending(const TemporalAQ *taq);

/* Remove the oldest window frame when one is ready to be encoded and
 * fill frame_out with its copied parameters. The bitstream destination
 * is always supplied by the calling enc_encode() afterwards.
 * Returns 1 when a frame was produced, 0 while the window is filling. */
int temporal_aq_drain(TemporalAQ *taq, xvid_enc_frame_t *frame_out);

/* Install the planned per-macroblock quantizers on the frame currently
 * being encoded (first QP and DQUANT chain, |delta| <= 2). Called from
 * the production frame coders, before SetMacroblockQuants(). The
 * opaque handle is the encoder's Encoder structure. */
void temporal_aq_apply_mb_quant(void *encoder_handle);

/* Record the real reconstruction of the frame that just finished
 * encoding, so the next root can be corrected with actual coded error.
 * recon_y has stride recon_stride and covers width x height luma
 * samples; frame_quant is the base quantizer of that frame. */
void temporal_aq_after_encode(TemporalAQ *taq,
							  const uint8_t *recon_y,
							  int recon_stride,
							  int frame_quant);

/* Fill the empty (feature-disabled or pre-output) diagnostics. */
void temporal_aq_empty_stats(int mb_count, xvid_temporal_aq_stats_t *stats);

/* Snapshot accessor used by the encoder-side get() implementation. */
int temporal_aq_query(const TemporalAQ *taq,
					  xvid_temporal_aq_stats_t *stats,
					  double *importance,
					  unsigned char *qp,
					  size_t count);

/* ------------------------------------------------------------------ */
/* Read-only observation points used by the contract tests.           */
/* They never fill motion, feedback or quantizer state.               */
/* ------------------------------------------------------------------ */

#define TAQ_OBS_MAX_ENTRIES 8

typedef struct
{
	int dx, dy;               /* chosen vector, half-pel units */
	int frame_type;           /* XVID_TYPE_IVOP / XVID_TYPE_PVOP */
	double rho;
	int entry_count;
	struct
	{
		int mb;
		double weight;
	} entry[TAQ_OBS_MAX_ENTRIES];
} xvid_taq_row_obs_t;

/* Copy the transport rows of the window slot at 'position'
 * (0 = oldest pending frame). Fails when the slot pair has not been
 * analysed yet or the arguments do not match the macroblock count. */
int temporal_aq_observe_window(void *handle, int position,
							   xvid_taq_row_obs_t *rows, int count);

/* Copy the root boundary term g[] of the last emitted frame. */
int temporal_aq_observe_feedback(void *handle, double *g, int count);

/* Copy the feedback motion field (half-pel units) used to build the
 * root boundary term of the last emitted frame. Fails when that root
 * was an IVOP or had no completed predecessor. */
int temporal_aq_observe_feedback_mv(void *handle, int *dx, int *dy,
									int count);

/* Run the production integer DQUANT-chain projection on caller-supplied
 * weights u[] and continuous targets a[]. Encoder state is untouched. */
int temporal_aq_observe_project(const double *u, const double *a, int n,
								unsigned char *q, double *cost);

#endif /* _TEMPORAL_AQ_H_ */
