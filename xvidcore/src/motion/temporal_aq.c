/*****************************************************************************
 *
 *  XVID MPEG-4 VIDEO CODEC
 *  - Global temporal adaptive quantization implementation -
 *
 *  The feature keeps a bounded three-input window of copied source
 *  frames.  Whenever three inputs are held, the oldest one is encoded
 *  with per-macroblock quantizers planned from a forward importance
 *  propagation over an explicit, sparse bilinear transport matrix.
 *
 *  No candidate frame or quantizer is trial-encoded: the lookahead only
 *  runs full-pel block matching with unrounded half-pel bilinear
 *  sampling, and the root frame is corrected from the previous frame's
 *  real reconstruction error once that frame has finished coding.
 *
 *  This program is free software ; you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation ; either version 2 of the License, or
 *  (at your option) any later version.
 *
 ****************************************************************************/

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "temporal_aq.h"

#include "encoder.h"
#include "utils/mem_align.h"

#define TAQ_WINDOW        3        /* bounded window size */
#define TAQ_MAX_ENTRIES   8        /* sparse T rows: <= 4 tapped MBs */
#define TAQ_QMIN          2
#define TAQ_QMAX          31
#define TAQ_BASE_MIN      3
#define TAQ_BASE_MAX      29

typedef struct
{
	int mb;                   /* reference macroblock index */
	double weight;            /* share of the row's 256 pixels */
} TAQEntry;

typedef struct
{
	int dx, dy;               /* selected vector, half-pel units */
	double rho;               /* prediction efficiency */
	int entry_count;
	TAQEntry entries[TAQ_MAX_ENTRIES];
} TAQRow;

typedef struct
{
	uint8_t *y;               /* packed luma copy, width*height */
	uint8_t *u;               /* packed chroma copies */
	uint8_t *v;
	int type;                 /* XVID_TYPE_IVOP / XVID_TYPE_PVOP */
	int quant;                /* base quantizer */
	xvid_enc_frame_t frame;   /* copied per-frame parameters */
	int pair_valid;           /* rows describe the pair (previous, this) */
	TAQRow *rows;             /* one transport row per macroblock */
} TAQSlot;

struct TemporalAQ
{
	int width, height;
	int mbw, mbh, mb_count;

	TAQSlot slot[TAQ_WINDOW];
	int head;                 /* ring index of the oldest window frame */
	int count;                /* current window occupancy */
	int flushing;

	uint64_t accepted;
	uint64_t encoded;
	uint64_t analyses;

	/* feedback state of the last frame that finished encoding */
	uint8_t *prev_src;
	uint8_t *prev_recon;
	int prev_quant;
	int have_prev;

	/* feedback motion field captured while building the last root g[] */
	int *fb_dx;
	int *fb_dy;
	int fb_valid;

	/* per-drain work arrays */
	double *u_older;
	double *u_newer;
	double *g;
	unsigned char *plan_q;
	double *plan_suf;           /* suffix DP table, mb_count * 32 */

	/* snapshot of the most recently emitted root frame */
	int have_snapshot;
	double *last_u;
	double *last_g;
	unsigned char *last_q;
	int *last_fb_dx;
	int *last_fb_dy;
	int last_fb_valid;
	xvid_temporal_aq_stats_t snap;
};

/*****************************************************************************
 * Small helpers
 ****************************************************************************/

static int
taq_clamp_int(int v, int lo, int hi)
{
	return v < lo ? lo : (v > hi ? hi : v);
}

static double
taq_clamp_double(double v, double lo, double hi)
{
	return v < lo ? lo : (v > hi ? hi : v);
}

void
temporal_aq_empty_stats(int mb_count, xvid_temporal_aq_stats_t *stats)
{
	memset(stats, 0, sizeof(*stats));
	stats->mb_count = mb_count;
	stats->frame_index = -1;
}

/*****************************************************************************
 * Create-time and per-frame restriction checks
 ****************************************************************************/

int
temporal_aq_validate_create(const xvid_enc_create_t *create)
{
	if (create->width < 32 || create->height < 32 ||
		(create->width & 15) || (create->height & 15))
		return XVID_ERR_FAIL;

	if (create->num_threads > 1)
		return XVID_ERR_FAIL;

	if (create->num_slices > 1)
		return XVID_ERR_FAIL;

	if (create->max_bframes != 0)
		return XVID_ERR_FAIL;

	if (create->num_plugins != 0 || create->plugins != NULL)
		return XVID_ERR_FAIL;

	if (create->num_zones != 0 || create->zones != NULL)
		return XVID_ERR_FAIL;

	/* frame dropping would break the one-output-per-input window
	 * contract, so it is rejected rather than downgraded */
	if (create->frame_drop_ratio != 0)
		return XVID_ERR_FAIL;

	if (create->global & XVID_GLOBAL_PACKED)
		return XVID_ERR_FAIL;

	return 0;
}

int
temporal_aq_validate_frame(TemporalAQ *taq, const xvid_enc_frame_t *frame)
{
	if (frame->input.csp != XVID_CSP_PLANAR)
		return XVID_ERR_FORMAT;

	if (frame->input.plane[0] == NULL || frame->input.plane[1] == NULL ||
		frame->input.plane[2] == NULL)
		return XVID_ERR_FAIL;

	if (frame->input.stride[0] < taq->width ||
		frame->input.stride[1] < taq->width / 2 ||
		frame->input.stride[2] < taq->width / 2)
		return XVID_ERR_FAIL;

	if (frame->quant < TAQ_BASE_MIN || frame->quant > TAQ_BASE_MAX)
		return XVID_ERR_FAIL;

	if (frame->type != XVID_TYPE_IVOP && frame->type != XVID_TYPE_PVOP)
		return XVID_ERR_FAIL;

	if (taq->accepted == 0 && frame->type != XVID_TYPE_IVOP)
		return XVID_ERR_FAIL;

	/* H.263 quantization only */
	if (frame->vol_flags &
		(XVID_VOL_MPEGQUANT | XVID_VOL_QUARTERPEL |
		 XVID_VOL_GMC | XVID_VOL_INTERLACING))
		return XVID_ERR_FAIL;

	/* half-pel P prediction required, INTER4V unsupported */
	if (!(frame->vop_flags & XVID_VOP_HALFPEL))
		return XVID_ERR_FAIL;

	if (frame->vop_flags & XVID_VOP_INTER4V)
		return XVID_ERR_FAIL;

	return 0;
}

/*****************************************************************************
 * Allocation
 ****************************************************************************/

TemporalAQ *
temporal_aq_create(int width, int height)
{
	int k, m;
	TemporalAQ *taq;

	if (width < 32 || height < 32 || (width & 15) || (height & 15))
		return NULL;

	taq = (TemporalAQ *) xvid_malloc(sizeof(TemporalAQ), CACHE_LINE);
	if (taq == NULL)
		return NULL;
	memset(taq, 0, sizeof(*taq));

	taq->width = width;
	taq->height = height;
	taq->mbw = width / 16;
	taq->mbh = height / 16;
	taq->mb_count = taq->mbw * taq->mbh;
	m = taq->mb_count;
	taq->head = 0;
	taq->snap.frame_index = -1;
	taq->snap.mb_count = m;

	for (k = 0; k < TAQ_WINDOW; k++) {
		taq->slot[k].y = (uint8_t *) xvid_malloc(width * height, CACHE_LINE);
		taq->slot[k].u =
			(uint8_t *) xvid_malloc(width * height / 4, CACHE_LINE);
		taq->slot[k].v =
			(uint8_t *) xvid_malloc(width * height / 4, CACHE_LINE);
		taq->slot[k].rows =
			(TAQRow *) xvid_malloc(sizeof(TAQRow) * m, CACHE_LINE);
		if (taq->slot[k].y == NULL || taq->slot[k].u == NULL ||
			taq->slot[k].v == NULL || taq->slot[k].rows == NULL)
			goto fail;
		memset(taq->slot[k].rows, 0, sizeof(TAQRow) * m);
	}

	taq->prev_src = (uint8_t *) xvid_malloc(width * height, CACHE_LINE);
	taq->prev_recon = (uint8_t *) xvid_malloc(width * height, CACHE_LINE);
	taq->u_older = (double *) xvid_malloc(sizeof(double) * m, CACHE_LINE);
	taq->u_newer = (double *) xvid_malloc(sizeof(double) * m, CACHE_LINE);
	taq->g = (double *) xvid_malloc(sizeof(double) * m, CACHE_LINE);
	taq->plan_q = (unsigned char *) xvid_malloc(m, CACHE_LINE);
	taq->plan_suf = (double *)
		xvid_malloc((size_t) m * (TAQ_QMAX + 1) * sizeof(double),
					CACHE_LINE);
	taq->last_u = (double *) xvid_malloc(sizeof(double) * m, CACHE_LINE);
	taq->last_g = (double *) xvid_malloc(sizeof(double) * m, CACHE_LINE);
	taq->last_q = (unsigned char *) xvid_malloc(m, CACHE_LINE);
	taq->fb_dx = (int *) xvid_malloc(sizeof(int) * m, CACHE_LINE);
	taq->fb_dy = (int *) xvid_malloc(sizeof(int) * m, CACHE_LINE);
	taq->last_fb_dx = (int *) xvid_malloc(sizeof(int) * m, CACHE_LINE);
	taq->last_fb_dy = (int *) xvid_malloc(sizeof(int) * m, CACHE_LINE);

	if (taq->prev_src == NULL || taq->prev_recon == NULL ||
		taq->u_older == NULL || taq->u_newer == NULL || taq->g == NULL ||
		taq->plan_q == NULL || taq->plan_suf == NULL ||
		taq->last_u == NULL || taq->last_g == NULL ||
		taq->last_q == NULL || taq->fb_dx == NULL || taq->fb_dy == NULL ||
		taq->last_fb_dx == NULL || taq->last_fb_dy == NULL)
		goto fail;

	memset(taq->last_q, 0, m);
	return taq;

fail:
	temporal_aq_destroy(taq);
	return NULL;
}

void
temporal_aq_destroy(TemporalAQ *taq)
{
	int k;

	if (taq == NULL)
		return;

	for (k = 0; k < TAQ_WINDOW; k++) {
		if (taq->slot[k].y)
			xvid_free(taq->slot[k].y);
		if (taq->slot[k].u)
			xvid_free(taq->slot[k].u);
		if (taq->slot[k].v)
			xvid_free(taq->slot[k].v);
		if (taq->slot[k].rows)
			xvid_free(taq->slot[k].rows);
	}
	if (taq->prev_src)
		xvid_free(taq->prev_src);
	if (taq->prev_recon)
		xvid_free(taq->prev_recon);
	if (taq->u_older)
		xvid_free(taq->u_older);
	if (taq->u_newer)
		xvid_free(taq->u_newer);
	if (taq->g)
		xvid_free(taq->g);
	if (taq->plan_q)
		xvid_free(taq->plan_q);
	if (taq->plan_suf)
		xvid_free(taq->plan_suf);
	if (taq->last_u)
		xvid_free(taq->last_u);
	if (taq->last_g)
		xvid_free(taq->last_g);
	if (taq->last_q)
		xvid_free(taq->last_q);
	if (taq->fb_dx)
		xvid_free(taq->fb_dx);
	if (taq->fb_dy)
		xvid_free(taq->fb_dy);
	if (taq->last_fb_dx)
		xvid_free(taq->last_fb_dx);
	if (taq->last_fb_dy)
		xvid_free(taq->last_fb_dy);
	xvid_free(taq);
}

/*****************************************************************************
 * Window intake
 ****************************************************************************/

static void
taq_copy_plane(uint8_t *dst, int dst_stride,
			   const uint8_t *src, int src_stride, int w, int h)
{
	int y;

	for (y = 0; y < h; y++)
		memcpy(dst + y * dst_stride, src + y * src_stride, w);
}

int
temporal_aq_accept(TemporalAQ *taq, const xvid_enc_frame_t *frame)
{
	int slot_index;
	TAQSlot *slot;

	if (taq->flushing || taq->count >= TAQ_WINDOW)
		return XVID_ERR_FAIL;

	slot_index = (taq->head + taq->count) % TAQ_WINDOW;
	slot = &taq->slot[slot_index];

	taq_copy_plane(slot->y, taq->width, frame->input.plane[0],
				   frame->input.stride[0], taq->width, taq->height);
	taq_copy_plane(slot->u, taq->width / 2, frame->input.plane[1],
				   frame->input.stride[1],
				   taq->width / 2, taq->height / 2);
	taq_copy_plane(slot->v, taq->width / 2, frame->input.plane[2],
				   frame->input.stride[2],
				   taq->width / 2, taq->height / 2);

	slot->frame = *frame;
	slot->frame.input.plane[0] = slot->y;
	slot->frame.input.plane[1] = slot->u;
	slot->frame.input.plane[2] = slot->v;
	slot->frame.input.stride[0] = taq->width;
	slot->frame.input.stride[1] = taq->width / 2;
	slot->frame.input.stride[2] = taq->width / 2;
	slot->frame.input.csp = XVID_CSP_PLANAR;
	slot->type = frame->type;
	slot->quant = frame->quant;
	slot->pair_valid = 0;

	taq->count++;
	taq->accepted++;
	return 0;
}

void
temporal_aq_begin_flush(TemporalAQ *taq)
{
	taq->flushing = 1;
}

int
temporal_aq_flushing(const TemporalAQ *taq)
{
	return taq->flushing;
}

int
temporal_aq_pending(const TemporalAQ *taq)
{
	return taq->count;
}

/*****************************************************************************
 * Block matching on the copied source luma planes
 *
 * Vectors use half-pel units in [-8, 8] on both axes.  Prediction uses
 * unrounded bilinear interpolation with every tap clamped to the picture
 * edge independently, so all arithmetic stays in exact quarter units.
 ****************************************************************************/

typedef struct
{
	int dx, dy;
	int sad4;                 /* SAD on the 4x scaled prediction */
} TAQVector;

static TAQVector
taq_match_block(const uint8_t *ref, int w, int h,
				const uint8_t *tgt, int ox, int oy)
{
	TAQVector best;
	int dx, dy, p;

	best.dx = 0;
	best.dy = 0;
	best.sad4 = 0x7fffffff;

	for (dy = -8; dy <= 8; dy++) {
		for (dx = -8; dx <= 8; dx++) {
			int sad4 = 0;
			int ix = dx >> 1;
			int iy = dy >> 1;
			int qwx = dx & 1;          /* 0 or 1 half weight */
			int qwy = dy & 1;

			for (p = 0; p < 256; p++) {
				int gx = ox + (p & 15);
				int gy = oy + (p >> 4);
				int rx = gx + ix;
				int ry = gy + iy;
				int x0 = taq_clamp_int(rx, 0, w - 1);
				int x1 = taq_clamp_int(rx + 1, 0, w - 1);
				int y0 = taq_clamp_int(ry, 0, h - 1);
				int y1 = taq_clamp_int(ry + 1, 0, h - 1);
				int pred4;
				int diff;

				pred4 =
					(2 - qwx) * (2 - qwy) * ref[y0 * w + x0] +
					qwx * (2 - qwy) * ref[y0 * w + x1] +
					(2 - qwx) * qwy * ref[y1 * w + x0] +
					qwx * qwy * ref[y1 * w + x1];

				diff = 4 * tgt[gy * w + gx] - pred4;
				sad4 += diff < 0 ? -diff : diff;
			}

			if (sad4 < best.sad4 ||
				(sad4 == best.sad4 &&
				 (dx * dx + dy * dy <
				  best.dx * best.dx + best.dy * best.dy ||
				  (dx * dx + dy * dy ==
				   best.dx * best.dx + best.dy * best.dy &&
				   (dy < best.dy || (dy == best.dy && dx < best.dx)))))) {
				best.sad4 = sad4;
				best.dx = dx;
				best.dy = dy;
			}
		}
	}
	return best;
}

/* Add one bilinear tap contribution to a sparse transport row. */
static void
taq_row_add(TAQRow *row, int mb, int weight)
{
	int k;

	for (k = 0; k < row->entry_count; k++) {
		if (row->entries[k].mb == mb) {
			row->entries[k].weight += weight;
			return;
		}
	}
	row->entries[row->entry_count].mb = mb;
	row->entries[row->entry_count].weight = (double) weight;
	row->entry_count++;
}

/* Analyse the pair (older source, newer target); fills the target rows. */
static void
taq_analyze_pair(TemporalAQ *taq, const TAQSlot *older, TAQSlot *target)
{
	int m, j;
	const uint8_t *ref = older->y;
	const uint8_t *tgt = target->y;

	m = taq->mb_count;
	for (j = 0; j < m; j++) {
		int bx = j % taq->mbw;
		int by = j / taq->mbw;
		int ox = 16 * bx;
		int oy = 16 * by;
		int p, sum = 0;
		double mean, intra, pred_sad;
		TAQVector vec;
		TAQRow *row = &target->rows[j];

		for (p = 0; p < 256; p++)
			sum += tgt[(oy + (p >> 4)) * taq->width + ox + (p & 15)];
		mean = (double) sum / 256.0;

		intra = 0.0;
		for (p = 0; p < 256; p++) {
			double d = (double) tgt[(oy + (p >> 4)) * taq->width +
									ox + (p & 15)] - mean;
			intra += d < 0 ? -d : d;
		}

		vec = taq_match_block(ref, taq->width, taq->height, tgt, ox, oy);
		row->dx = vec.dx;
		row->dy = vec.dy;
		row->entry_count = 0;
		pred_sad = (double) vec.sad4 / 4.0;

		/* Build the sparse transport: every target pixel distributes its
		 * bilinear weights over the macroblocks owning its reference taps. */
		{
			int ix = vec.dx >> 1;
			int iy = vec.dy >> 1;
			int qwx = vec.dx & 1;
			int qwy = vec.dy & 1;

			for (p = 0; p < 256; p++) {
				int gx = ox + (p & 15);
				int gy = oy + (p >> 4);
				int rx = gx + ix;
				int ry = gy + iy;
				int x0 = taq_clamp_int(rx, 0, taq->width - 1);
				int x1 = taq_clamp_int(rx + 1, 0, taq->width - 1);
				int y0 = taq_clamp_int(ry, 0, taq->height - 1);
				int y1 = taq_clamp_int(ry + 1, 0, taq->height - 1);
				int mb00 = (y0 / 16) * taq->mbw + (x0 / 16);
				int mb01 = (y0 / 16) * taq->mbw + (x1 / 16);
				int mb10 = (y1 / 16) * taq->mbw + (x0 / 16);
				int mb11 = (y1 / 16) * taq->mbw + (x1 / 16);

				taq_row_add(row, mb00, (2 - qwx) * (2 - qwy));
				taq_row_add(row, mb01, qwx * (2 - qwy));
				taq_row_add(row, mb10, (2 - qwx) * qwy);
				taq_row_add(row, mb11, qwx * qwy);
			}
		}

		for (p = 0; p < row->entry_count; p++)
			row->entries[p].weight /= 1024.0; /* 256 pixels * weight 4 */

		if (target->type == XVID_TYPE_IVOP)
			row->rho = 0.0;
		else {
			double rho = 1.0 - pred_sad / (intra + 1.0);
			row->rho = rho > 0.0 ? rho : 0.0;
		}
	}

	target->pair_valid = 1;
	taq->analyses += (uint64_t) m;
}

/*****************************************************************************
 * Root feedback from the real previous reconstruction
 ****************************************************************************/

static void
taq_compute_feedback(TemporalAQ *taq, const TAQSlot *root)
{
	int j;

	for (j = 0; j < taq->mb_count; j++) {
		int bx = j % taq->mbw;
		int by = j / taq->mbw;
		int ox = 16 * bx;
		int oy = 16 * by;
		TAQVector vec;
		int p;
		double mean_we;

		vec = taq_match_block(taq->prev_src, taq->width, taq->height,
							  root->y, ox, oy);
		taq->fb_dx[j] = vec.dx;
		taq->fb_dy[j] = vec.dy;

		mean_we = 0.0;
		for (p = 0; p < 256; p++) {
			int gx = ox + (p & 15);
			int gy = oy + (p >> 4);
			int rx = gx + (vec.dx >> 1);
			int ry = gy + (vec.dy >> 1);
			int qwx = vec.dx & 1;
			int qwy = vec.dy & 1;
			int x0 = taq_clamp_int(rx, 0, taq->width - 1);
			int x1 = taq_clamp_int(rx + 1, 0, taq->width - 1);
			int y0 = taq_clamp_int(ry, 0, taq->height - 1);
			int y1 = taq_clamp_int(ry + 1, 0, taq->height - 1);
			double e00, e01, e10, e11;

			#define TAQ_ERR(px, py) \
				(((double) taq->prev_src[(py) * taq->width + (px)] - \
				  (double) taq->prev_recon[(py) * taq->width + (px)]))
			e00 = TAQ_ERR(x0, y0); e00 *= e00;
			e01 = TAQ_ERR(x1, y0); e01 *= e01;
			e10 = TAQ_ERR(x0, y1); e10 *= e10;
			e11 = TAQ_ERR(x1, y1); e11 *= e11;
			#undef TAQ_ERR

			mean_we +=
				((2 - qwx) * (2 - qwy) * e00 +
				 qwx * (2 - qwy) * e01 +
				 (2 - qwx) * qwy * e10 +
				 qwx * qwy * e11) / 4.0;
		}
		mean_we /= 256.0;
		taq->g[j] = 1.0 +
			taq_clamp_double(mean_we /
							 ((double) taq->prev_quant *
							  taq->prev_quant + 1.0), 0.0, 4.0);
	}
	taq->analyses += (uint64_t) taq->mb_count;
}

/*****************************************************************************
 * Integer DQUANT-chain projection
 *
 * Global minimum of sum u[i]*(q[i]-a[i])^2 over raster order with
 * |q[i]-q[i-1]| <= 2; ties resolve to the lexicographically smaller
 * sequence.  One DP pass over the 30 legal quantizer values.
 ****************************************************************************/

static double
taq_project_n(const double *u, const double *a, int n,
			  unsigned char *out, double *suf)
{
	double opt;
	int i, q, prev;

	/* Suffix dynamic program: suf[i*(R)+q] is the minimum achievable
	 * cost for positions i..n-1 when q[i] == q.  No whole-sequence
	 * enumeration is involved: n * 30 states, 5 predecessors each. */
	for (q = TAQ_QMIN; q <= TAQ_QMAX; q++) {
		double d = (double) q - a[n - 1];
		suf[(n - 1) * (TAQ_QMAX + 1) + q] = u[n - 1] * d * d;
	}
	for (i = n - 2; i >= 0; i--) {
		for (q = TAQ_QMIN; q <= TAQ_QMAX; q++) {
			int lo = taq_clamp_int(q - 2, TAQ_QMIN, TAQ_QMAX);
			int hi = taq_clamp_int(q + 2, TAQ_QMIN, TAQ_QMAX);
			double best = suf[(i + 1) * (TAQ_QMAX + 1) + lo];
			int qp;
			double d = (double) q - a[i];

			for (qp = lo + 1; qp <= hi; qp++) {
				double v = suf[(i + 1) * (TAQ_QMAX + 1) + qp];
				if (v < best)
					best = v;
			}
			suf[i * (TAQ_QMAX + 1) + q] = u[i] * d * d + best;
		}
	}

	/* Greedy reconstruction in raster order: at every position pick the
	 * smallest feasible quantizer whose prefix cost plus the optimal
	 * suffix still reaches the global optimum.  That uniquely yields the
	 * lexicographically smallest minimizer, without enumerating any
	 * sequence. */
	opt = suf[TAQ_QMIN];
	for (q = TAQ_QMIN + 1; q <= TAQ_QMAX; q++) {
		if (suf[q] < opt)
			opt = suf[q];
	}

	{
		const double tol = 1e-12 * fmax(1.0, fabs(opt));
		double prefix = 0.0;

		for (q = TAQ_QMIN; q <= TAQ_QMAX; q++) {
			if (suf[q] <= opt + tol) {
				out[0] = (unsigned char) q;
				break;
			}
		}
		prev = out[0];
		prefix = u[0] * ((double) prev - a[0]) *
			((double) prev - a[0]);

		for (i = 1; i < n; i++) {
			int lo = taq_clamp_int(prev - 2, TAQ_QMIN, TAQ_QMAX);
			int hi = taq_clamp_int(prev + 2, TAQ_QMIN, TAQ_QMAX);
			double best_total = 0.0;
			int chosen = lo, qp, first = 1;

			/* suf[i,qp] already contains the local cost of position i,
			 * so only the prefix spent so far is added. */
			for (qp = lo; qp <= hi; qp++) {
				double total = prefix +
					suf[i * (TAQ_QMAX + 1) + qp];
				if (first || total < best_total) {
					best_total = total;
					chosen = qp;
					first = 0;
				}
			}
			for (qp = lo; qp <= hi; qp++) {
				double total = prefix +
					suf[i * (TAQ_QMAX + 1) + qp];
				if (total <= best_total + tol) {
					chosen = qp;
					break;
				}
			}
			out[i] = (unsigned char) chosen;
			{
				double d = (double) chosen - a[i];
				prefix += u[i] * d * d;
			}
			prev = chosen;
		}
	}

	return opt;
}

static double
taq_project(TemporalAQ *taq, const double *u, const double *a,
			unsigned char *out)
{
	return taq_project_n(u, a, taq->mb_count, out, taq->plan_suf);
}

static TAQSlot *
taq_window_slot(TemporalAQ *taq, int position)
{
	return &taq->slot[(taq->head + position) % TAQ_WINDOW];
}

int
temporal_aq_drain(TemporalAQ *taq, xvid_enc_frame_t *frame_out)
{
	TAQSlot *root;
	int k, j, m;
	double mean_u, feedback_mass, propagated_mass, projection_cost;

	if (taq->count == 0)
		return 0;

	/* The window only emits once it is full, unless the caller is
	 * draining the short tail after XVID_CSP_NULL. */
	if (!taq->flushing && taq->count < TAQ_WINDOW)
		return 0;

	m = taq->mb_count;
	root = taq_window_slot(taq, 0);

	/* Every adjacent source pair is analysed at most once. */
	for (k = 1; k < taq->count; k++) {
		TAQSlot *older = taq_window_slot(taq, k - 1);
		TAQSlot *target = taq_window_slot(taq, k);
		if (!target->pair_valid)
			taq_analyze_pair(taq, older, target);
	}

	/* Root boundary term: unity, or real coded-error feedback. */
	if (root->type == XVID_TYPE_IVOP || !taq->have_prev) {
		for (j = 0; j < m; j++)
			taq->g[j] = 1.0;
		taq->fb_valid = 0;
	} else {
		taq_compute_feedback(taq, root);
		taq->fb_valid = 1;
	}

	/* Backward importance propagation through the window. */
	for (j = 0; j < m; j++)
		taq->u_newer[j] = 1.0;

	for (k = taq->count - 1; k >= 1; k--) {
		const TAQSlot *target = taq_window_slot(taq, k);
		const double *base = (k == 1) ? taq->g : NULL;

		for (j = 0; j < m; j++)
			taq->u_older[j] = base ? base[j] : 1.0;

		for (j = 0; j < m; j++) {
			const TAQRow *row = &target->rows[j];
			double carry = row->rho * taq->u_newer[j];
			int e;

			if (carry == 0.0)
				continue;
			for (e = 0; e < row->entry_count; e++)
				taq->u_older[row->entries[e].mb] +=
					row->entries[e].weight * carry;
		}
		memcpy(taq->u_newer, taq->u_older, sizeof(double) * m);
	}

	if (taq->count == 1) {
		/* Single-frame tail: importance reduces to the root term. */
		memcpy(taq->u_newer, taq->g, sizeof(double) * m);
	}

	mean_u = 0.0;
	for (j = 0; j < m; j++)
		mean_u += taq->u_newer[j];
	mean_u /= (double) m;

	{
		double *a = taq->u_older;      /* scratch reuse */
		for (j = 0; j < m; j++) {
			double v = (double) root->quant *
				sqrt(mean_u / taq->u_newer[j]);
			a[j] = taq_clamp_double(v, TAQ_QMIN, TAQ_QMAX);
		}
		projection_cost =
			taq_project(taq, taq->u_newer, a, taq->plan_q);
	}

	/* Snapshot the diagnostics of the root being emitted. */
	feedback_mass = 0.0;
	propagated_mass = 0.0;
	for (j = 0; j < m; j++) {
		feedback_mass += taq->g[j] - 1.0;
		propagated_mass += taq->u_newer[j] - taq->g[j];
		taq->last_u[j] = taq->u_newer[j];
		taq->last_g[j] = taq->g[j];
		taq->last_q[j] = taq->plan_q[j];
	}
	if (taq->fb_valid) {
		memcpy(taq->last_fb_dx, taq->fb_dx, sizeof(int) * m);
		memcpy(taq->last_fb_dy, taq->fb_dy, sizeof(int) * m);
	}
	taq->last_fb_valid = taq->fb_valid;

	taq->encoded++;
	taq->have_snapshot = 1;
	taq->snap.accepted = taq->accepted;
	taq->snap.encoded = taq->encoded;
	taq->snap.analyses = taq->analyses;
	taq->snap.pending = taq->count - 1;
	taq->snap.mb_count = m;
	taq->snap.frame_index = (int64_t) taq->encoded - 1;
	taq->snap.feedback_mass = feedback_mass;
	taq->snap.propagated_mass = propagated_mass;
	taq->snap.projection_cost = projection_cost;

	*frame_out = root->frame;

	/* Retain the root source now: its window slot becomes recyclable as
	 * soon as the next input is accepted.  The reconstruction is supplied
	 * after the production encode of this same frame finishes. */
	memcpy(taq->prev_src, root->y,
		   (size_t) taq->width * taq->height);

	root->pair_valid = 0;
	taq->head = (taq->head + 1) % TAQ_WINDOW;
	taq->count--;
	return 1;
}

void
temporal_aq_after_encode(TemporalAQ *taq,
						 const uint8_t *recon_y, int recon_stride,
						 int frame_quant)
{
	int y;

	if (taq == NULL || recon_y == NULL)
		return;

	for (y = 0; y < taq->height; y++)
		memcpy(taq->prev_recon + y * taq->width,
			   recon_y + y * recon_stride, taq->width);

	taq->prev_quant = frame_quant;
	taq->have_prev = 1;
}

void
temporal_aq_apply_mb_quant(void *encoder_handle)
{
	Encoder *pEnc = (Encoder *) encoder_handle;
	TemporalAQ *taq = (TemporalAQ *) pEnc->temporal_aq;
	int j, m, prev;

	if (taq == NULL)
		return;

	m = taq->mb_count;
	prev = taq->plan_q[0];
	for (j = 0; j < m; j++) {
		int q = taq->plan_q[j];
		pEnc->current->mbs[j].quant = q;
		pEnc->current->mbs[j].dquant = (j == 0) ? 0 : q - prev;
		prev = q;
	}
	pEnc->current->quant = taq->plan_q[0];
}

/*****************************************************************************
 * Diagnostics query
 ****************************************************************************/

int
temporal_aq_query(const TemporalAQ *taq,
				  xvid_temporal_aq_stats_t *stats,
				  double *importance, unsigned char *qp, size_t count)
{
	size_t j;

	if (taq == NULL || stats == NULL)
		return 0;

	if ((importance == NULL) != (qp == NULL) ||
		(importance != NULL && count < (size_t) taq->mb_count))
		return 0;

	if (importance == NULL && count != 0)
		return 0;

	if (taq->have_snapshot) {
		*stats = taq->snap;
		stats->pending = taq->count;
	} else {
		/* pre-output: empty root diagnostics, but live counters */
		temporal_aq_empty_stats(taq->mb_count, stats);
		stats->accepted = taq->accepted;
		stats->analyses = taq->analyses;
		stats->pending = taq->count;
	}

	if (importance != NULL) {
		if (taq->have_snapshot) {
			for (j = 0; j < (size_t) taq->mb_count; j++) {
				importance[j] = taq->last_u[j];
				qp[j] = taq->last_q[j];
			}
		} else {
			memset(importance, 0, sizeof(double) * taq->mb_count);
			memset(qp, 0, taq->mb_count);
		}
	}
	return 1;
}

int
xvid_temporal_aq_get(void *handle,
					 xvid_temporal_aq_stats_t *stats,
					 double *importance, unsigned char *qp, size_t count)
{
	Encoder *pEnc;
	TemporalAQ *taq;
	int mb_count;

	if (handle == NULL || stats == NULL)
		return 0;

	pEnc = (Encoder *) handle;
	mb_count = (int) pEnc->mbParam.mb_width * (int) pEnc->mbParam.mb_height;
	taq = (TemporalAQ *) pEnc->temporal_aq;

	if (taq == NULL) {
		/* Feature disabled: the same empty state. */
		if ((importance == NULL) != (qp == NULL))
			return 0;
		if (importance == NULL) {
			if (count != 0)
				return 0;
		} else if (count < (size_t) mb_count) {
			return 0;
		}
		temporal_aq_empty_stats(mb_count, stats);
		if (importance != NULL) {
			memset(importance, 0, sizeof(double) * mb_count);
			memset(qp, 0, mb_count);
		}
		return 1;
	}

	return temporal_aq_query(taq, stats, importance, qp, count);
}

/*****************************************************************************
 * Read-only observation points (contract tests only; never mutate state)
 ****************************************************************************/

int
temporal_aq_observe_window(void *handle, int position,
						   xvid_taq_row_obs_t *rows, int count)
{
	Encoder *pEnc = (Encoder *) handle;
	TemporalAQ *taq;
	int j, k;

	if (handle == NULL || rows == NULL || count <= 0)
		return 0;
	taq = (TemporalAQ *) pEnc->temporal_aq;
	if (taq == NULL || position < 0 || position >= taq->count)
		return 0;
	if (count != taq->mb_count)
		return 0;

	{
		TAQSlot *slot = &taq->slot[(taq->head + position) % TAQ_WINDOW];
		if (!slot->pair_valid)
			return 0;
		for (j = 0; j < count; j++) {
			const TAQRow *row = &slot->rows[j];
			rows[j].dx = row->dx;
			rows[j].dy = row->dy;
			rows[j].frame_type = slot->type;
			rows[j].rho = row->rho;
			rows[j].entry_count = row->entry_count;
			for (k = 0; k < row->entry_count; k++) {
				rows[j].entry[k].mb = row->entries[k].mb;
				rows[j].entry[k].weight = row->entries[k].weight;
			}
		}
	}
	return 1;
}

int
temporal_aq_observe_feedback(void *handle, double *g, int count)
{
	Encoder *pEnc = (Encoder *) handle;
	TemporalAQ *taq;
	int j;

	if (handle == NULL || g == NULL || count <= 0)
		return 0;
	taq = (TemporalAQ *) pEnc->temporal_aq;
	if (taq == NULL || !taq->have_snapshot || count != taq->mb_count)
		return 0;

	for (j = 0; j < count; j++)
		g[j] = taq->last_g[j];
	return 1;
}

int
temporal_aq_observe_feedback_mv(void *handle, int *dx, int *dy, int count)
{
	Encoder *pEnc = (Encoder *) handle;
	TemporalAQ *taq;
	int j;

	if (handle == NULL || dx == NULL || dy == NULL || count <= 0)
		return 0;
	taq = (TemporalAQ *) pEnc->temporal_aq;
	if (taq == NULL || !taq->have_snapshot || !taq->last_fb_valid ||
		count != taq->mb_count)
		return 0;

	for (j = 0; j < count; j++) {
		dx[j] = taq->last_fb_dx[j];
		dy[j] = taq->last_fb_dy[j];
	}
	return 1;
}

int
temporal_aq_observe_project(const double *u, const double *a, int n,
							unsigned char *q, double *cost)
{
	double *suf;
	int i;

	if (u == NULL || a == NULL || q == NULL || n <= 0)
		return 0;
	for (i = 0; i < n; i++) {
		if (!isfinite(u[i]) || !isfinite(a[i]) || u[i] <= 0.0)
			return 0;
	}

	suf = (double *) malloc((size_t) n * 32 * sizeof(double));
	if (suf == NULL)
		return 0;

	*cost = taq_project_n(u, a, n, q, suf);
	free(suf);
	return 1;
}
