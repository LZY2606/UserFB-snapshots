/*****************************************************************************
 *
 *  XVID MPEG-4 VIDEO CODEC
 *  - Global temporal AQ (XVID_GLOBAL_TEMPORAL_AQ) -
 *
 *  Forward-looking three-frame importance window, half-pel block transport
 *  and a globally optimal constrained per-MB QP projection.
 *
 *  This header is self contained: it only exposes the diagnostics query and
 *  the small deterministic core used by the production module and the
 *  contract tests.  The encoder integration hooks take the opaque encoder
 *  handle so that this header never depends on the internal Encoder type.
 *
 ****************************************************************************/

#ifndef _XVID_TEMPORAL_AQ_H_
#define _XVID_TEMPORAL_AQ_H_

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* -------------------------------------------------------------------------
 * Diagnostics snapshot returned by xvid_temporal_aq_get().
 *
 * The counters describe the TAQ pipeline attached to one xvid encoder
 * handle.  Before the first real output the root diagnostics stay empty
 * (frame_index == -1, arrays zeroed, scalar masses/cost == 0); the live
 * accepted/encoded/pending counters are still reported.
 * ---------------------------------------------------------------------- */

typedef struct {
	uint64_t accepted;          /* accepted input frames (copied)          */
	uint64_t encoded;           /* frames actually emitted by the library   */
	uint64_t analyses;          /* completed 16x16 block matchings           */
	int pending;                /* frames currently held in the window       */
	int mb_count;               /* configured macroblock total (mbw*mbh)    */
	int64_t frame_index;        /* index of the last output root, from 0    */
	double feedback_mass;       /* sum_i (g[i] - 1)                         */
	double propagated_mass;    /* sum_i (u_root[i] - g[i])                 */
	double projection_cost;     /* minimum of the constrained QP objective */
} xvid_temporal_aq_stats_t;

/* Query the most recently output root.
 *
 * Returns 1 on success, 0 on any invalid argument; on failure the stats
 * structure and the caller arrays are left untouched.
 *
 * stats is mandatory.  When both importance and qp are NULL and count is 0
 * only the stats snapshot is copied.  Otherwise both arrays must be non
 * NULL and count must be >= the configured macroblock count; the routine
 * copies the last output root importance u[i] and planned integer q[i] for
 * the first mb_count entries.  Reading never advances the pipeline.
 *
 * A plain encoder created without XVID_GLOBAL_TEMPORAL_AQ also answers with
 * the empty initial state (mb_count taken from its dimensions).
 */
int xvid_temporal_aq_get(void *handle,
                        xvid_temporal_aq_stats_t *stats,
                        double *importance,
                        unsigned char *qp,
                        size_t count);

/* -------------------------------------------------------------------------
 * Encoder integration hooks (called from encoder.c / enc_create)
 * ---------------------------------------------------------------------- */

/* Validate the create-time constraints of the TAQ profile.
 * create is a const xvid_enc_create_t * (kept opaque here).
 * Returns 0 when accepted, otherwise a negative XVID error code. */
int xvid_temporal_aq_check_create(const void *create);

/* Create the per-encoder TAQ context for a W x H (16 aligned) picture.
 * Returns NULL on allocation failure. */
void *xvid_temporal_aq_create(int width, int height);

/* Release a context created by xvid_temporal_aq_create(). */
void xvid_temporal_aq_destroy(void *taq);

/* enc_encode() wrapper entry: runs the bounded window and drives the
 * production encoder once per emitted root.  Arguments are the original
 * xvid_enc_frame_t / xvid_enc_stats_t pointers.  Returns the encoded byte
 * count, 0 while the window is still filling, or XVID_ERR_END on flush
 * exhaustion / a negative error code. */
int xvid_temporal_aq_encode(void *enc, void *frame, void *stats);

/* Inject the planned q sequence into the frame macroblocks right after the
 * XVID_PLG_FRAME plugin callback and before SetMacroblockQuants().
 * enc is the internal Encoder *, cur is the internal FRAMEINFO *. */
void xvid_temporal_aq_apply_quants(void *enc, void *cur);

/* -------------------------------------------------------------------------
 * Deterministic core (shared by production and the contract tests)
 *
 * Coordinate convention for the block matcher:
 *   target pixel (px,py) (absolute luma coordinates) with candidate vector
 *   (hx,hy) in half-pel units samples the reference at
 *       fx = px + hx/2,  fy = py + hy/2
 *   using unrounded bilinear weights; each of the four integer taps is
 *   clamped independently to [0,W-1] / [0,H-1].
 * Candidates are hx,hy in [-8,8]; the chosen vector minimises
 *   (SAD, hx*hx+hy*hy, hy, hx)
 * i.e. SAD first, then squared length, then dy, then dx.
 * I is the target block SAD against its exact 256-sample mean;
 * P is the best prediction SAD; rho = max(0, 1 - P/(I+1)).
 * ---------------------------------------------------------------------- */

#define XVID_TAQ_VEC_RANGE      8    /* half-pel component range [-8,8] */
#define XVID_TAQ_TAPS           4
#define XVID_TAQ_ROW_ENTRIES    32   /* max aggregated reference MBs/row */

typedef struct {
	int mb;          /* reference macroblock index (raster order) */
	double w;        /* aggregated transport weight (row sums to 1) */
} xvid_taq_entry_t;

/* Exhaustive half-pel block match for one 16x16 luma block.
 * ref_y/cur_y are W x H luma planes with the given byte strides.
 * mb_x/mb_y are the macroblock coordinates of the TARGET block.
 * Fills hx/hy/I/P and returns 0. */
int xvid_taq_block_match(const unsigned char *ref_y, int ref_stride,
                          const unsigned char *cur_y, int cur_stride,
                          int width, int height,
                          int mb_x, int mb_y,
                          int *hx, int *hy,
                          double *I, double *P);

/* Build the sparse transport row T[j,*] for target MB (mb_x,mb_y) and the
 * already chosen vector (hx,hy).  Each of the block's 256 pixels splits its
 * bilinear weights over the reference pixels' macroblocks and the whole row
 * is divided by 256.  Entries are aggregated by macroblock and sorted by mb
 * index; returns the number of entries (<= max_entries). */
int xvid_taq_transport_row(int width, int height, int mb_width, int mb_height,
                           int mb_x, int mb_y, int hx, int hy,
                           xvid_taq_entry_t *out, int max_entries);

/* rho from the block mean SAD I and best prediction SAD P. */
double xvid_taq_rho(double I, double P);

/* Continuous target quantisers:
 *   a[i] = clamp(q_base * sqrt(mean(u) / u[i]), 2, 31).
 * u has count positive finite entries; a_out may alias u? No: separate. */
void xvid_taq_targets(const double *u, int count, int q_base, double *a_out);

/* Global minimiser of
 *   sum_i u[i] * (q[i] - a[i])^2
 * over integer q[i] in [2,31] with |q[i]-q[i-1]| <= 2.
 * Uses a suffix dynamic program (never enumerates sequences); on equal cost
 * returns the lexicographically smallest sequence.  Returns the minimum
 * cost.  q_out must hold count bytes. */
double xvid_taq_solve_q(const double *u, const double *a, int count,
                        unsigned char *q_out);

#ifdef __cplusplus
}
#endif

#endif /* _XVID_TEMPORAL_AQ_H_ */
