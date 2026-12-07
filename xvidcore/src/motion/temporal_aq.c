/*****************************************************************************
 *
 *  XVID MPEG-4 VIDEO CODEC
 *  - Global temporal AQ implementation (XVID_GLOBAL_TEMPORAL_AQ) -
 *
 *  Bounded three-frame lookahead window.  For every adjacent pair of copied
 *  original frames each 16x16 luma macroblock gets an exhaustive half-pel
 *  vector (components in [-8,8], unrounded bilinear, per-tap edge clamp).
 *  The resulting sparse transport T carries future importance back to the
 *  oldest (root) frame; a feedback term built from the previous *encoded*
 *  frame's real reconstruction error seeds the root base importance.
 *  A suffix dynamic program projects the continuous targets onto an integer
 *  QP chain (2..31, adjacent difference <= 2) with lexicographic tie break.
 *  The planned chain is injected into the production quant/dquant tables;
 *  mode decision, quantisation and reconstruction all run the normal path.
 *
 *  This module never encodes or probes candidate frames / QP candidates.
 *
 ****************************************************************************/

#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <stdint.h>

#include "temporal_aq.h"
#include "xvid.h"
#include "encoder.h"

/* -------------------------------------------------------------------------
 * small helpers
 * ---------------------------------------------------------------------- */

typedef struct {
	int mb;
	double w;
} taq_agg_t;

static __inline int
taq_clamp_int(int v, int lo, int hi)
{
	return v < lo ? lo : (v > hi ? hi : v);
}

static __inline double
taq_clamp_d(double v, double lo, double hi)
{
	return v < lo ? lo : (v > hi ? hi : v);
}

/* Unrounded bilinear sample of an 8-bit plane.  Each of the four integer
 * taps is clamped to the picture border independently. */
static double
taq_bilinear_byte(const unsigned char *plane, int stride,
                  int width, int height, double fx, double fy)
{
	int x0 = (int)floor(fx);
	int y0 = (int)floor(fy);
	double wx = fx - (double)x0;
	double wy = fy - (double)y0;
	int xa0 = taq_clamp_int(x0,     0, width - 1);
	int xa1 = taq_clamp_int(x0 + 1, 0, width - 1);
	int ya0 = taq_clamp_int(y0,     0, height - 1);
	int ya1 = taq_clamp_int(y0 + 1, 0, height - 1);

	double v00 = (double)plane[ya0 * stride + xa0];
	double v10 = (double)plane[ya0 * stride + xa1];
	double v01 = (double)plane[ya1 * stride + xa0];
	double v11 = (double)plane[ya1 * stride + xa1];

	double top = v00 * (1.0 - wx) + v10 * wx;
	double bot = v01 * (1.0 - wx) + v11 * wx;
	return top * (1.0 - wy) + bot * wy;
}

/* Bilinear sample of a double precision plane (the per-pixel squared error
 * field), same clamping rules. */
static double
taq_bilinear_double(const double *plane, int stride,
                    int width, int height, double fx, double fy)
{
	int x0 = (int)floor(fx);
	int y0 = (int)floor(fy);
	double wx = fx - (double)x0;
	double wy = fy - (double)y0;
	int xa0 = taq_clamp_int(x0,     0, width - 1);
	int xa1 = taq_clamp_int(x0 + 1, 0, width - 1);
	int ya0 = taq_clamp_int(y0,     0, height - 1);
	int ya1 = taq_clamp_int(y0 + 1, 0, height - 1);

	double v00 = plane[ya0 * stride + xa0];
	double v10 = plane[ya0 * stride + xa1];
	double v01 = plane[ya1 * stride + xa0];
	double v11 = plane[ya1 * stride + xa1];

	double top = v00 * (1.0 - wx) + v10 * wx;
	double bot = v01 * (1.0 - wx) + v11 * wx;
	return top * (1.0 - wy) + bot * wy;
}

double
xvid_taq_rho(double I, double P)
{
	double rho = 1.0 - P / (I + 1.0);
	return rho > 0.0 ? rho : 0.0;
}

int
xvid_taq_block_match(const unsigned char *ref_y, int ref_stride,
                     const unsigned char *cur_y, int cur_stride,
                     int width, int height,
                     int mb_x, int mb_y,
                     int *hx_out, int *hy_out,
                     double *I_out, double *P_out)
{
	const int bx = mb_x * 16;
	const int by = mb_y * 16;
	double sum = 0.0;
	double I;
	double best_sad = 1e300;
	int best_hx = 0, best_hy = 0;
	int best_len2 = 0;
	int hx, hy;
	int ly, lx;

	/* exact mean of the 256 target samples */
	for (ly = 0; ly < 16; ++ly) {
		const unsigned char *row = cur_y + (by + ly) * cur_stride + bx;
		for (lx = 0; lx < 16; ++lx)
			sum += (double)row[lx];
	}
	{
		double mean = sum / 256.0;
		I = 0.0;
		for (ly = 0; ly < 16; ++ly) {
			const unsigned char *row = cur_y + (by + ly) * cur_stride + bx;
			for (lx = 0; lx < 16; ++lx) {
				double d = (double)row[lx] - mean;
				I += fabs(d);
			}
		}
	}

	for (hy = -XVID_TAQ_VEC_RANGE; hy <= XVID_TAQ_VEC_RANGE; ++hy) {
		for (hx = -XVID_TAQ_VEC_RANGE; hx <= XVID_TAQ_VEC_RANGE; ++hx) {
			double sad = 0.0;
			double ox = hx * 0.5;
			double oy = hy * 0.5;
			for (ly = 0; ly < 16; ++ly) {
				int py = by + ly;
				const unsigned char *crow = cur_y + py * cur_stride + bx;
				for (lx = 0; lx < 16; ++lx) {
					int px = bx + lx;
					double pred = taq_bilinear_byte(ref_y, ref_stride,
					                                 width, height,
					                                 (double)px + ox,
					                                 (double)py + oy);
					sad += fabs((double)crow[lx] - pred);
				}
			}
			{
				int len2 = hx * hx + hy * hy;
				if (sad < best_sad ||
				    (sad == best_sad &&
				     (len2 < best_len2 ||
				      (len2 == best_len2 &&
				       (hy < best_hy ||
				        (hy == best_hy && hx < best_hx)))))) {
					best_sad = sad;
					best_hx = hx;
					best_hy = hy;
					best_len2 = len2;
				}
			}
		}
	}

	if (hx_out) *hx_out = best_hx;
	if (hy_out) *hy_out = best_hy;
	if (I_out)  *I_out = I;
	if (P_out)  *P_out = best_sad;
	return 0;
}

int
xvid_taq_transport_row(int width, int height, int mb_width, int mb_height,
                        int mb_x, int mb_y, int hx, int hy,
                        xvid_taq_entry_t *out, int max_entries)
{
	/* at most 3x3 reference macroblocks can be touched by a 16x16 block
	 * with vectors in [-8,8] half-pel plus bilinear support */
	taq_agg_t agg[16];
	int nagg = 0;
	int ly, lx, k;
	(void)mb_height;

	for (ly = 0; ly < 16; ++ly) {
		int py = mb_y * 16 + ly;
		for (lx = 0; lx < 16; ++lx) {
			int px = mb_x * 16 + lx;
			double fx = (double)px + hx * 0.5;
			double fy = (double)py + hy * 0.5;
			int x0 = (int)floor(fx);
			int y0 = (int)floor(fy);
			double wx = fx - (double)x0;
			double wy = fy - (double)y0;
			int xa[2] = { taq_clamp_int(x0,     0, width - 1),
			              taq_clamp_int(x0 + 1, 0, width - 1) };
			int ya[2] = { taq_clamp_int(y0,     0, height - 1),
			              taq_clamp_int(y0 + 1, 0, height - 1) };
			double w[2][2] = {
				{ (1.0 - wx) * (1.0 - wy), wx * (1.0 - wy) },
				{ (1.0 - wx) * wy,          wx * wy }
			};
			int ai, aj;
			for (aj = 0; aj < 2; ++aj) {
				for (ai = 0; ai < 2; ++ai) {
					int cx = xa[ai];
					int cy = ya[aj];
					int mb = (cy >> 4) * mb_width + (cx >> 4);
					double add = w[aj][ai] / 256.0;
					if (add == 0.0)
						continue;   /* zero bilinear weight: no T contribution */
					int found = -1;
					for (k = 0; k < nagg; ++k) {
						if (agg[k].mb == mb) { found = k; break; }
					}
					if (found >= 0) {
						agg[found].w += add;
					} else if (nagg < 16) {
						agg[nagg].mb = mb;
						agg[nagg].w = add;
						++nagg;
					}
				}
			}
		}
	}

	/* insertion sort by macroblock index */
	for (k = 1; k < nagg; ++k) {
		taq_agg_t key = agg[k];
		int j = k - 1;
		while (j >= 0 && agg[j].mb > key.mb) {
			agg[j + 1] = agg[j];
			--j;
		}
		agg[j + 1] = key;
	}

	{
		int n = nagg < max_entries ? nagg : max_entries;
		for (k = 0; k < n; ++k) {
			out[k].mb = agg[k].mb;
			out[k].w = agg[k].w;
		}
		return n;
	}
}

void
xvid_taq_targets(const double *u, int count, int q_base, double *a_out)
{
	double sum = 0.0;
	double mean_u;
	int i;
	for (i = 0; i < count; ++i)
		sum += u[i];
	mean_u = sum / (double)count;
	for (i = 0; i < count; ++i) {
		double a = (double)q_base * sqrt(mean_u / u[i]);
		a_out[i] = taq_clamp_d(a, 2.0, 31.0);
	}
}

double
xvid_taq_solve_q(const double *u, const double *a, int count,
                 unsigned char *q_out)
{
	enum { QMIN = 2, QMAX = 31, QN = QMAX - QMIN + 1 };
	double *b;
	double cstar;
	double pcost = 0.0;
	int i, qi, q;
	int prev = -1;

	if (count <= 0 || !u || !a || !q_out)
		return 0.0;

	b = (double *)malloc((size_t)count * QN * sizeof(double));
	if (!b)
		return 0.0;

	for (qi = 0; qi < QN; ++qi) {
		q = QMIN + qi;
		b[(size_t)(count - 1) * QN + qi] =
			u[count - 1] * (a[count - 1] - (double)q) *
		                 (a[count - 1] - (double)q);
	}

	for (i = count - 2; i >= 0; --i) {
		for (qi = 0; qi < QN; ++qi) {
			q = QMIN + qi;
			{
				double ci = u[i] * (a[i] - (double)q) *
				                  (a[i] - (double)q);
				double best = 1e300;
				int p;
				for (p = QMIN; p <= QMAX; ++p) {
					if (abs(p - q) <= 2) {
						double v = b[(size_t)(i + 1) * QN + (p - QMIN)];
						if (v < best)
							best = v;
					}
				}
				b[(size_t)i * QN + qi] = ci + best;
			}
		}
	}

	cstar = 1e300;
	for (qi = 0; qi < QN; ++qi) {
		if (b[qi] < cstar)
			cstar = b[qi];
	}

	/* forward greedy reconstruction of the lexicographically smallest
	 * optimal chain, using the suffix DP values */
	for (i = 0; i < count; ++i) {
		int chosen = -1;
		for (q = QMIN; q <= QMAX; ++q) {
			double ci;
			double check;
			if (prev >= 0 && abs(q - prev) > 2)
				continue;
			ci = u[i] * (a[i] - (double)q) * (a[i] - (double)q);
			check = pcost + b[(size_t)i * QN + (q - QMIN)];
			if (fabs(check - cstar) <= 1e-9 * fmax(1.0, fabs(cstar))) {
				chosen = q;
				pcost += ci;
				break;
			}
		}
		if (chosen < 0) {
			/* should never happen; fall back to the DP best at this row */
			double best = 1e300;
			for (q = QMIN; q <= QMAX; ++q) {
				if (prev >= 0 && abs(q - prev) > 2)
					continue;
				if (b[(size_t)i * QN + (q - QMIN)] < best) {
					best = b[(size_t)i * QN + (q - QMIN)];
					chosen = q;
				}
			}
		}
		q_out[i] = (unsigned char)chosen;
		prev = chosen;
	}

	free(b);
	return cstar;
}

/* -------------------------------------------------------------------------
 * pipeline context
 * ---------------------------------------------------------------------- */

typedef struct {
	uint8_t *y;
	uint8_t *u;
	uint8_t *v;
	unsigned char mi[64];
	unsigned char mm[64];
	xvid_enc_frame_t f;
	int64_t seq;
} TaqFrame;

typedef struct TaqCtx {
	int width, height;
	int mb_width, mb_height, mb_count;

	uint64_t accepted;
	uint64_t encoded;
	uint64_t analyses;
	int64_t frame_index;     /* -1 until the first output root */

	/* stable pool of three copied frames; the bounded window is the ring
	 * segment frames[head .. head+qcount-1] (mod 3).  Pool buffers are
	 * owned by their slot and are only reused after the frame is drained,
	 * so moving logical positions never aliases pixel storage. */
	TaqFrame frames[3];
	int head;
	int qcount;

	/* feedback state of the last encoded root */
	uint8_t *prev_src;       /* width*height luma of that source */
	double  *prev_err;       /* width*height squared error vs reconstruction */
	int      prev_q;
	int      prev_valid;

	/* published root diagnostics */
	double  *pub_u;
	unsigned char *pub_q;
	double   feedback_mass;
	double   propagated_mass;
	double   projection_cost;

	/* scratch */
	double  *work_u_a;
	double  *work_u_b;
	double  *work_g;
	double  *work_a;
	double  *work_rho;
	int     *work_vx;
	int     *work_vy;

	/* plan currently injected into the production encoder */
	int plan_active;
} TaqCtx;

int
xvid_temporal_aq_check_create(const void *create)
{
	const xvid_enc_create_t *c = (const xvid_enc_create_t *)create;

	if (!c)
		return XVID_ERR_FAIL;
	if (XVID_VERSION_MAJOR(c->version) != 1)
		return XVID_ERR_VERSION;

	/* geometry: 8-bit 4:2:0, dimensions multiples of 16 and at least 32 */
	if (c->width < 32 || c->height < 32)
		return XVID_ERR_FAIL;
	if ((c->width & 15) != 0 || (c->height & 15) != 0)
		return XVID_ERR_FAIL;

	/* single thread, single slice, no B-frames */
	if (c->num_threads > 1)
		return XVID_ERR_FAIL;
	if (c->num_slices > 1)
		return XVID_ERR_FAIL;
	if (c->max_bframes > 0)
		return XVID_ERR_FAIL;

	/* no plugins / zones / packed bitstream */
	if (c->num_plugins != 0 || c->plugins != NULL)
		return XVID_ERR_FAIL;
	if (c->num_zones != 0 || c->zones != NULL)
		return XVID_ERR_FAIL;
	if (c->global & XVID_GLOBAL_PACKED)
		return XVID_ERR_FAIL;

	return 0;
}

void *
xvid_temporal_aq_create(int width, int height)
{
	TaqCtx *ctx = (TaqCtx *)calloc(1, sizeof(TaqCtx));
	int i;
	int M;

	if (!ctx)
		return NULL;

	ctx->width = width;
	ctx->height = height;
	ctx->mb_width = width / 16;
	ctx->mb_height = height / 16;
	ctx->mb_count = ctx->mb_width * ctx->mb_height;
	M = ctx->mb_count;
	ctx->frame_index = -1;
	ctx->head = 0;
	ctx->qcount = 0;

	for (i = 0; i < 3; ++i) {
		ctx->frames[i].y = (uint8_t *)malloc((size_t)width * height);
		ctx->frames[i].u = (uint8_t *)malloc((size_t)(width / 2) * (height / 2));
		ctx->frames[i].v = (uint8_t *)malloc((size_t)(width / 2) * (height / 2));
		if (!ctx->frames[i].y || !ctx->frames[i].u || !ctx->frames[i].v)
			goto fail;
	}

	ctx->prev_src = (uint8_t *)malloc((size_t)width * height);
	ctx->prev_err = (double *)malloc((size_t)width * height * sizeof(double));
	ctx->pub_u = (double *)calloc((size_t)M, sizeof(double));
	ctx->pub_q = (unsigned char *)calloc((size_t)M, 1);
	ctx->work_u_a = (double *)malloc((size_t)M * sizeof(double));
	ctx->work_u_b = (double *)malloc((size_t)M * sizeof(double));
	ctx->work_g = (double *)malloc((size_t)M * sizeof(double));
	ctx->work_a = (double *)malloc((size_t)M * sizeof(double));
	ctx->work_rho = (double *)malloc((size_t)M * sizeof(double));
	ctx->work_vx = (int *)malloc((size_t)M * sizeof(int));
	ctx->work_vy = (int *)malloc((size_t)M * sizeof(int));

	if (!ctx->prev_src || !ctx->prev_err || !ctx->pub_u || !ctx->pub_q ||
	    !ctx->work_u_a || !ctx->work_u_b || !ctx->work_g || !ctx->work_a ||
	    !ctx->work_rho || !ctx->work_vx || !ctx->work_vy)
		goto fail;

	return ctx;

fail:
	xvid_temporal_aq_destroy(ctx);
	return NULL;
}

void
xvid_temporal_aq_destroy(void *taq)
{
	TaqCtx *ctx = (TaqCtx *)taq;
	int i;
	if (!ctx)
		return;
	for (i = 0; i < 3; ++i) {
		free(ctx->frames[i].y);
		free(ctx->frames[i].u);
		free(ctx->frames[i].v);
	}
	free(ctx->prev_src);
	free(ctx->prev_err);
	free(ctx->pub_u);
	free(ctx->pub_q);
	free(ctx->work_u_a);
	free(ctx->work_u_b);
	free(ctx->work_g);
	free(ctx->work_a);
	free(ctx->work_rho);
	free(ctx->work_vx);
	free(ctx->work_vy);
	free(ctx);
}

/* -------------------------------------------------------------------------
 * per-frame validation and copying
 * ---------------------------------------------------------------------- */

static int
taq_validate_frame(const TaqCtx *ctx, const xvid_enc_frame_t *xf)
{
	const xvid_image_t *im = &xf->input;

	if (XVID_VERSION_MAJOR(xf->version) != 1)
		return XVID_ERR_VERSION;

	/* only tightly described planar 8-bit 4:2:0 */
	if (im->csp != XVID_CSP_PLANAR)
		return XVID_ERR_FORMAT;
	if (!im->plane[0] || !im->plane[1] || !im->plane[2])
		return XVID_ERR_FORMAT;
	if (im->stride[0] < ctx->width ||
	    im->stride[1] < ctx->width / 2 ||
	    im->stride[2] < ctx->width / 2)
		return XVID_ERR_FORMAT;

	/* explicit I/P only; the very first accepted input must be an IVOP */
	if (xf->type != XVID_TYPE_IVOP && xf->type != XVID_TYPE_PVOP)
		return XVID_ERR_FAIL;
	if (ctx->accepted == 0 && xf->type != XVID_TYPE_IVOP)
		return XVID_ERR_FAIL;

	/* base quantiser is an explicit 3..29 value */
	if (xf->quant < 3 || xf->quant > 29)
		return XVID_ERR_FAIL;

	/* H.263 quantization, half-pel P prediction only: forbid MPEG quant,
	 * quarterpel, GMC and interlacing at VOL level */
	if (xf->vol_flags & (XVID_VOL_MPEGQUANT | XVID_VOL_QUARTERPEL |
	                     XVID_VOL_GMC | XVID_VOL_INTERLACING))
		return XVID_ERR_FAIL;

	/* no 4 MV per MB and no quarter-pel refinement */
	if (xf->vop_flags & XVID_VOP_INTER4V)
		return XVID_ERR_FAIL;
	if (xf->motion & (XVID_ME_QUARTERPELREFINE16 |
	                  XVID_ME_QUARTERPELREFINE8 |
	                  XVID_ME_QUARTERPELREFINE16_RD |
	                  XVID_ME_QUARTERPELREFINE8_RD))
		return XVID_ERR_FAIL;

	return 0;
}

static void
taq_copy_frame(TaqCtx *ctx, const xvid_enc_frame_t *xf)
{
	int target = (ctx->head + ctx->qcount) % 3;
	TaqFrame *sf = &ctx->frames[target];
	const xvid_image_t *im = &xf->input;
	int w = ctx->width, h = ctx->height;
	int w2 = w / 2, h2 = h / 2;
	int y;

	sf->seq = (int64_t)ctx->accepted;
	sf->f = *xf;

	/* own copies of optional quant matrices (64 bytes each) */
	if (xf->quant_intra_matrix) {
		memcpy(sf->mi, xf->quant_intra_matrix, 64);
		sf->f.quant_intra_matrix = sf->mi;
	} else {
		sf->f.quant_intra_matrix = NULL;
	}
	if (xf->quant_inter_matrix) {
		memcpy(sf->mm, xf->quant_inter_matrix, 64);
		sf->f.quant_inter_matrix = sf->mm;
	} else {
		sf->f.quant_inter_matrix = NULL;
	}

	/* copy luma row by row so caller strides / buffer reuse cannot alias */
	for (y = 0; y < h; ++y)
		memcpy(sf->y + y * w,
		       (const unsigned char *)im->plane[0] + y * im->stride[0],
		       (size_t)w);
	for (y = 0; y < h2; ++y) {
		memcpy(sf->u + y * w2,
		       (const unsigned char *)im->plane[1] + y * im->stride[1],
		       (size_t)w2);
		memcpy(sf->v + y * w2,
		       (const unsigned char *)im->plane[2] + y * im->stride[2],
		       (size_t)w2);
	}

	/* redirect the saved frame at our private tight planar copies */
	sf->f.input.csp = XVID_CSP_PLANAR;
	sf->f.input.plane[0] = sf->y;
	sf->f.input.plane[1] = sf->u;
	sf->f.input.plane[2] = sf->v;
	sf->f.input.plane[3] = NULL;
	sf->f.input.stride[0] = w;
	sf->f.input.stride[1] = w2;
	sf->f.input.stride[2] = w2;
	sf->f.input.stride[3] = 0;

	++ctx->accepted;
	++ctx->qcount;
}

/* -------------------------------------------------------------------------
 * root analysis: feedback g, window propagation u, target a and QP plan
 * ---------------------------------------------------------------------- */

static void
taq_build_feedback(TaqCtx *ctx, const TaqFrame *root, double *g)
{
	int M = ctx->mb_count;
	int i;

	if (root->f.type == XVID_TYPE_IVOP || !ctx->prev_valid) {
		for (i = 0; i < M; ++i)
			g[i] = 1.0;
		return;
	}

	for (i = 0; i < M; ++i) {
		int mbx = i % ctx->mb_width;
		int mby = i / ctx->mb_width;
		int fx, fy;
		double I, P;
		double mean_e = 0.0;
		int ly, lx;

		/* same-rule motion field from the root original to the previous
		 * encoded frame's real source */
		xvid_taq_block_match(ctx->prev_src, ctx->width,
		                      root->y, ctx->width,
		                      ctx->width, ctx->height,
		                      mbx, mby, &fx, &fy, &I, &P);
		++ctx->analyses;

		for (ly = 0; ly < 16; ++ly) {
			int py = mby * 16 + ly;
			for (lx = 0; lx < 16; ++lx) {
				int px = mbx * 16 + lx;
				mean_e += taq_bilinear_double(ctx->prev_err, ctx->width,
				                              ctx->width, ctx->height,
				                              (double)px + fx * 0.5,
				                              (double)py + fy * 0.5);
			}
		}
		mean_e /= 256.0;
		g[i] = 1.0 + fmin(4.0, mean_e /
		                          ((double)ctx->prev_q * ctx->prev_q + 1.0));
	}
}

/* Analyse the queued window with slot 0 as root and fill ctx->pub_u /
 * ctx->pub_q plus the mass/cost diagnostics. */
static void
taq_plan_root(TaqCtx *ctx)
{
	TaqFrame *root = &ctx->frames[ctx->head];
	int h = ctx->qcount;
	int M = ctx->mb_count;
	double *u_new = ctx->work_u_a;
	double *u_old = ctx->work_u_b;
	double *g = ctx->work_g;
	double *a = ctx->work_a;
	double *rho = ctx->work_rho;
	int *vx = ctx->work_vx;
	int *vy = ctx->work_vy;
	int t, i, j;
	double fb_mass = 0.0;
	double prop_mass = 0.0;

	/* past-frame reconstruction feedback seeds the root base */
	taq_build_feedback(ctx, root, g);
	for (i = 0; i < M; ++i)
		fb_mass += g[i] - 1.0;

	if (h == 1) {
		for (i = 0; i < M; ++i)
			u_new[i] = g[i];
	} else {
		/* newest layer u[h-1] is uniformly 1 */
		for (i = 0; i < M; ++i)
			u_new[i] = 1.0;

		for (t = h - 1; t >= 1; --t) {
			TaqFrame *target = &ctx->frames[(ctx->head + t) % 3];
			TaqFrame *ref = &ctx->frames[(ctx->head + t - 1) % 3];
			int root_layer = (t == 1);

			/* motion + rho for pair (t -> t-1) */
			for (j = 0; j < M; ++j) {
				int mbx = j % ctx->mb_width;
				int mby = j / ctx->mb_width;
				double I, P;
				xvid_taq_block_match(ref->y, ctx->width,
				                     target->y, ctx->width,
				                     ctx->width, ctx->height,
				                     mbx, mby,
				                     &vx[j], &vy[j], &I, &P);
				++ctx->analyses;
				rho[j] = (target->f.type == XVID_TYPE_IVOP)
				         ? 0.0 : xvid_taq_rho(I, P);
			}

			/* destination layer base: root gets g, every other layer 1 */
			for (i = 0; i < M; ++i)
				u_old[i] = root_layer ? g[i] : 1.0;

			/* T transpose transport accumulation:
			 * u[t-1,i] = base_i + sum_j T[t,j,i] rho[t,j] u[t,j] */
			for (j = 0; j < M; ++j) {
				xvid_taq_entry_t entries[XVID_TAQ_ROW_ENTRIES];
				int nent;
				double factor = rho[j] * u_new[j];
				int mbx = j % ctx->mb_width;
				int mby = j / ctx->mb_width;
				int k;
				if (factor == 0.0)
					continue;
				nent = xvid_taq_transport_row(ctx->width, ctx->height,
				                              ctx->mb_width, ctx->mb_height,
				                              mbx, mby, vx[j], vy[j],
				                              entries,
				                              XVID_TAQ_ROW_ENTRIES);
				for (k = 0; k < nent; ++k)
					u_old[entries[k].mb] += entries[k].w * factor;
			}

			/* swap roles: u_old now holds layer t-1 */
			{
				double *tmp = u_new;
				u_new = u_old;
				u_old = tmp;
			}
		}
	}

	/* u_new is the root importance u[0] */
	for (i = 0; i < M; ++i) {
		ctx->pub_u[i] = u_new[i];
		prop_mass += u_new[i] - g[i];
	}

	xvid_taq_targets(ctx->pub_u, M, root->f.quant, a);
	ctx->projection_cost = xvid_taq_solve_q(ctx->pub_u, a, M, ctx->pub_q);
	ctx->feedback_mass = fb_mass;
	ctx->propagated_mass = prop_mass;
	ctx->plan_active = 1;
}

/* After a successful production encode, fold the real reconstruction error
 * of the root into the feedback state used by the next root. */
static void
taq_update_feedback(TaqCtx *ctx, const Encoder *pEnc, const TaqFrame *root)
{
	const IMAGE *img = &pEnc->current->image;
	int stride = pEnc->mbParam.edged_width;
	int w = ctx->width, h = ctx->height;
	int y, x;

	for (y = 0; y < h; ++y) {
		const unsigned char *src = root->y + y * w;
		const unsigned char *rec = img->y + y * stride;
		double *errrow = ctx->prev_err + y * w;
		for (x = 0; x < w; ++x) {
			double d = (double)src[x] - (double)rec[x];
			errrow[x] = d * d;
		}
	}
	memcpy(ctx->prev_src, root->y, (size_t)w * h);
	ctx->prev_q = root->f.quant;
	ctx->prev_valid = 1;
}

/* Encode the oldest queued root through the untouched production chain,
 * using the CURRENT call's bitstream buffer and stats destination. */
static int
taq_drain_root(TaqCtx *ctx, Encoder *pEnc,
                xvid_enc_frame_t *outer, xvid_enc_stats_t *stats)
{
	TaqFrame *root = &ctx->frames[ctx->head];
	xvid_enc_frame_t sf;
	int len;

	taq_plan_root(ctx);

	sf = root->f;                 /* copied params + private input planes */
	sf.bitstream = outer->bitstream;   /* current call's output address */
	sf.length = outer->length;
	sf.out_flags = 0;

	len = enc_encode_native(pEnc, &sf, stats);

	ctx->plan_active = 0;

	if (len > 0) {
		++ctx->encoded;
		ctx->frame_index = (int64_t)ctx->encoded - 1;
		taq_update_feedback(ctx, pEnc, root);
		outer->out_flags = sf.out_flags;
	}

	/* advance the ring: the drained pool slot becomes a future append
	 * target only after its pixels have been consumed */
	ctx->head = (ctx->head + 1) % 3;
	ctx->qcount -= 1;

	return len;
}

/* -------------------------------------------------------------------------
 * public entry points
 * ---------------------------------------------------------------------- */

int
xvid_temporal_aq_encode(void *enc, void *frame, void *stats)
{
	Encoder *pEnc = (Encoder *)enc;
	xvid_enc_frame_t *xf = (xvid_enc_frame_t *)frame;
	xvid_enc_stats_t *st = (xvid_enc_stats_t *)stats;
	TaqCtx *ctx;

	if (!pEnc || !xf)
		return XVID_ERR_FAIL;

	ctx = (TaqCtx *)pEnc->temporal_aq;
	if (!ctx)
		return enc_encode_native(pEnc, xf, st);

	if (XVID_VERSION_MAJOR(xf->version) != 1 ||
	    (st && XVID_VERSION_MAJOR(st->version) != 1))
		return XVID_ERR_VERSION;

	if (xf->input.csp == XVID_CSP_NULL) {
		/* drain the remaining window only; never accept new images */
		if (ctx->qcount == 0)
			return XVID_ERR_END;
		return taq_drain_root(ctx, pEnc, xf, st);
	}

	{
		int rc = taq_validate_frame(ctx, xf);
		if (rc)
			return rc;
	}

	taq_copy_frame(ctx, xf);

	/* three copied inputs form the full bounded window: emit the oldest */
	if (ctx->qcount == 3)
		return taq_drain_root(ctx, pEnc, xf, st);

	return 0;   /* window still filling: no output for the first two calls */
}

void
xvid_temporal_aq_apply_quants(void *enc, void *cur)
{
	Encoder *pEnc = (Encoder *)enc;
	FRAMEINFO *fr = (FRAMEINFO *)cur;
	TaqCtx *ctx;
	int i;

	if (!pEnc || !fr)
		return;
	ctx = (TaqCtx *)pEnc->temporal_aq;
	if (!ctx || !ctx->plan_active)
		return;

	/* first QP is the planned q[0]; the dquant chain carries q[i]-q[i-1].
	 * SetMacroblockQuants() rebuilds every pMB->quant from these values
	 * and the normal ME/quant/reconstruct chain consumes them. */
	fr->quant = (uint32_t)ctx->pub_q[0];
	fr->mbs[0].quant = (int)ctx->pub_q[0];
	for (i = 0; i < ctx->mb_count; ++i)
		fr->mbs[i].dquant = (i == 0)
		                     ? 0
		                     : (int)ctx->pub_q[i] - (int)ctx->pub_q[i - 1];
	fr->mbs[0].dquant = 0;
}

int
xvid_temporal_aq_get(void *handle,
                     xvid_temporal_aq_stats_t *stats,
                     double *importance,
                     unsigned char *qp,
                     size_t count)
{
	Encoder *pEnc = (Encoder *)handle;
	TaqCtx *ctx;

	if (!stats)
		return 0;
	if (!handle)
		return 0;

	ctx = (TaqCtx *)pEnc->temporal_aq;

	if (!ctx) {
		/* encoder created with the flag off: answer the empty state */
		int M = pEnc->mbParam.mb_width * pEnc->mbParam.mb_height;
		if ((importance == NULL) != (qp == NULL))
			return 0;
		if (importance && qp && count < (size_t)M)
			return 0;

		memset(stats, 0, sizeof(*stats));
		stats->mb_count = M;
		stats->frame_index = -1;
		if (importance && qp) {
			memset(importance, 0, count * sizeof(double));
			memset(qp, 0, count);
		}
		return 1;
	}

	/* argument contract: stats-only is (NULL,NULL,0); otherwise both
	 * arrays and a count covering the macroblock total are required */
	if ((importance == NULL) != (qp == NULL))
		return 0;
	if (importance && qp && count < (size_t)ctx->mb_count)
		return 0;
	if ((importance == NULL) ^ (count == 0))
		return 0;

	/* all validation passed: publish the live snapshot */
	stats->accepted = ctx->accepted;
	stats->encoded = ctx->encoded;
	stats->analyses = ctx->analyses;
	stats->pending = ctx->qcount;
	stats->mb_count = ctx->mb_count;
	stats->frame_index = ctx->frame_index;
	stats->feedback_mass = ctx->feedback_mass;
	stats->propagated_mass = ctx->propagated_mass;
	stats->projection_cost = ctx->projection_cost;

	if (importance && qp) {
		memcpy(importance, ctx->pub_u,
		       (size_t)ctx->mb_count * sizeof(double));
		memcpy(qp, ctx->pub_q, (size_t)ctx->mb_count);
	}
	return 1;
}
