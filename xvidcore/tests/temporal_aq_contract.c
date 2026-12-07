/*****************************************************************************
 *
 *  temporal_aq_contract.c - contract tests for XVID_GLOBAL_TEMPORAL_AQ
 *
 *  Registered through task_support/check.h's task_cases/task_case_count and
 *  driven by task_support/driver.c (which supplies main).  Three groups:
 *
 *    transport  - independent tap-by-tap dense T vs the production sparse
 *                 transport; mass conservation, negative half-pel vectors,
 *                 cross-MB distribution, picture borders and the rho/I
 *                 boundary; exhaustive half-pel block match tie breaks.
 *    projection - independent exhaustive DFS kernel for tiny MB counts vs
 *                 the production global QP-chain solver; a fixed material
 *                 where per-block rounding plus local repair chooses wrong;
 *                 lexicographic tie break and target formula.
 *    pipeline   - real xvid encoding of >=12 moving/static/occlusion frames
 *                 through the three-frame window, identity checks against
 *                 xvid_decore plane output, short tail, continuous I,
 *                 interleaved instances and immediate input reuse; feedback
 *                 recomputed from the actual decoded reconstruction drives an
 *                 independent full-u/q oracle; illegal combinations and the
 *                 query contract.
 *
 *  The test only uses the public API plus the deterministic core declared in
 *  motion/temporal_aq.h and read-only decoder statistics.  It never feeds
 *  motion fields, feedback or QP back into the encoder.
 *
 ****************************************************************************/

#include "task_support/check.h"

#include "xvid.h"
#include "motion/temporal_aq.h"
#include "encoder.h"
#include "aq_values.h"

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* =========================================================================
 * small utilities
 * =======================================================================*/

static uint32_t
tc_rng(uint32_t *s)
{
	uint32_t x = *s;
	x ^= x << 13;
	x ^= x >> 17;
	x ^= x << 5;
	*s = x;
	return x;
}

static double
tc_bilin_byte(const unsigned char *p, int stride, int W, int H,
              double fx, double fy)
{
	int x0 = (int)floor(fx), y0 = (int)floor(fy);
	double wx = fx - x0, wy = fy - y0;
	int xa0 = x0 < 0 ? 0 : (x0 > W - 1 ? W - 1 : x0);
	int xa1 = x0 + 1 < 0 ? 0 : (x0 + 1 > W - 1 ? W - 1 : x0 + 1);
	int ya0 = y0 < 0 ? 0 : (y0 > H - 1 ? H - 1 : y0);
	int ya1 = y0 + 1 < 0 ? 0 : (y0 + 1 > H - 1 ? H - 1 : y0 + 1);
	double v00 = p[ya0 * stride + xa0], v10 = p[ya0 * stride + xa1];
	double v01 = p[ya1 * stride + xa0], v11 = p[ya1 * stride + xa1];
	return (v00 * (1 - wx) + v10 * wx) * (1 - wy) +
	       (v01 * (1 - wx) + v11 * wx) * wy;
}

/* Independent exhaustive half-pel block match (spec semantics). */
static void
tc_ind_match(const unsigned char *ref, int rs,
             const unsigned char *cur, int cs,
             int W, int H, int mbx, int mby,
             int *ox, int *oy, double *oI, double *oP)
{
	int bx = mbx * 16, by = mby * 16;
	double mean = 0, I = 0, best = 1e300;
	int bhx = 0, bhy = 0;
	int ly, lx, hx, hy;
	for (ly = 0; ly < 16; ++ly)
		for (lx = 0; lx < 16; ++lx)
			mean += cur[(by + ly) * cs + bx + lx];
	mean /= 256.0;
	for (ly = 0; ly < 16; ++ly)
		for (lx = 0; lx < 16; ++lx) {
			double d = (double)cur[(by + ly) * cs + bx + lx] - mean;
			I += fabs(d);
	}
	for (hy = -8; hy <= 8; ++hy) {
		for (hx = -8; hx <= 8; ++hx) {
			double sad = 0;
			for (ly = 0; ly < 16; ++ly) {
				int py = by + ly;
				for (lx = 0; lx < 16; ++lx) {
					int px = bx + lx;
					double pr = tc_bilin_byte(ref, rs, W, H,
					                          px + hx * 0.5,
					                          py + hy * 0.5);
					sad += fabs((double)cur[py * cs + px] - pr);
				}
			}
			{
				int len2 = hx * hx + hy * hy;
				int blen = bhx * bhx + bhy * bhy;
				if (sad < best ||
				    (sad == best &&
				     (len2 < blen ||
				      (len2 == blen &&
				       (hy < bhy || (hy == bhy && hx < bhx)))))) {
					best = sad; bhx = hx; bhy = hy;
				}
			}
		}
	}
	*ox = bhx; *oy = bhy; *oI = I; *oP = best;
}

/* Independent tap-by-tap dense transport row T[j,i]. */
static void
tc_dense_row(int W, int H, int mbw, int mbh, int mbx, int mby,
             int hx, int hy, double *T)
{
	int ly, lx, ai, aj;
	(void)mbh;
	memset(T, 0, (size_t)mbw * (H / 16) * sizeof(double));
	for (ly = 0; ly < 16; ++ly) {
		int py = mby * 16 + ly;
		for (lx = 0; lx < 16; ++lx) {
			int px = mbx * 16 + lx;
			double fx = px + hx * 0.5, fy = py + hy * 0.5;
			int x0 = (int)floor(fx), y0 = (int)floor(fy);
			double wx = fx - x0, wy = fy - y0;
			int xa[2] = { x0 < 0 ? 0 : (x0 > W - 1 ? W - 1 : x0),
			              x0 + 1 < 0 ? 0 : (x0 + 1 > W - 1 ? W - 1 : x0 + 1) };
			int ya[2] = { y0 < 0 ? 0 : (y0 > H - 1 ? H - 1 : y0),
			              y0 + 1 < 0 ? 0 : (y0 + 1 > H - 1 ? H - 1 : y0 + 1) };
			double w[2][2] = {
				{ (1 - wx) * (1 - wy), wx * (1 - wy) },
				{ (1 - wx) * wy,          wx * wy }
			};
			for (aj = 0; aj < 2; ++aj)
				for (ai = 0; ai < 2; ++ai) {
					int mb = (ya[aj] >> 4) * mbw + (xa[ai] >> 4);
					T[mb] += w[aj][ai] / 256.0;
				}
		}
	}
}

/* Independent bilinear sample of a double precision plane. */
static double
tc_bilin_double(const double *p, int stride, int W, int H,
                double fx, double fy)
{
	int x0 = (int)floor(fx), y0 = (int)floor(fy);
	double wx = fx - x0, wy = fy - y0;
	int xa0 = x0 < 0 ? 0 : (x0 > W - 1 ? W - 1 : x0);
	int xa1 = x0 + 1 < 0 ? 0 : (x0 + 1 > W - 1 ? W - 1 : x0 + 1);
	int ya0 = y0 < 0 ? 0 : (y0 > H - 1 ? H - 1 : y0);
	int ya1 = y0 + 1 < 0 ? 0 : (y0 + 1 > H - 1 ? H - 1 : y0 + 1);
	double v00 = p[ya0 * stride + xa0], v10 = p[ya0 * stride + xa1];
	double v01 = p[ya1 * stride + xa0], v11 = p[ya1 * stride + xa1];
	return (v00 * (1 - wx) + v10 * wx) * (1 - wy) +
	       (v01 * (1 - wx) + v11 * wx) * wy;
}

/* Independent exhaustive DFS over the DQUANT-chain domain (tiny M). */
typedef struct {
	const double *u, *a;
	int M;
	unsigned char q[16];
	unsigned char bestq[16];
	double best;
	int found;
} TcDfs;

static void
tc_dfs_rec(TcDfs *d, int i, int prev, double cost)
{
	int qv;
	if (i == d->M) {
		int lexsmall = 0, k;
		if (!d->found || cost < d->best - 1e-12) {
			d->found = 1; d->best = cost;
			memcpy(d->bestq, d->q, (size_t)d->M);
		} else if (fabs(cost - d->best) <= 1e-12) {
			for (k = 0; k < d->M; ++k)
				if (d->q[k] != d->bestq[k]) {
					lexsmall = d->q[k] < d->bestq[k];
					break;
				}
			if (lexsmall) memcpy(d->bestq, d->q, (size_t)d->M);
		}
		return;
	}
	for (qv = 2; qv <= 31; ++qv) {
		if (i > 0 && abs(qv - prev) > 2) continue;
		d->q[i] = (unsigned char)qv;
		tc_dfs_rec(d, i + 1, qv,
		           cost + d->u[i] * (d->a[i] - qv) * (d->a[i] - qv));
	}
}

static int
tc_exhaustive_q(const double *u, const double *a, int M,
                unsigned char *qout, double *costout)
{
	TcDfs d;
	memset(&d, 0, sizeof d);
	d.u = u; d.a = a; d.M = M; d.best = 1e300;
	tc_dfs_rec(&d, 0, -1, 0.0);
	memcpy(qout, d.bestq, (size_t)M);
	if (costout) *costout = d.best;
	return d.found;
}

/* Independent suffix DP + lexicographic reconstruction (pipeline oracle). */
static void
tc_dp_q(const double *u, const double *a, int M, unsigned char *qout)
{
	enum { QN = 30 };
	double b[64 * 30];
	double cstar, pc = 0;
	int i, qi, q, prev = -1;
	for (qi = 0; qi < QN; ++qi) {
		q = 2 + qi;
		b[(size_t)(M - 1) * QN + qi] = u[M - 1] * (a[M - 1] - q) * (a[M - 1] - q);
	}
	for (i = M - 2; i >= 0; --i) {
		for (qi = 0; qi < QN; ++qi) {
			q = 2 + qi;
			double ci = u[i] * (a[i] - q) * (a[i] - q);
			double best = 1e300;
			int p;
			for (p = 2; p <= 31; ++p)
				if (abs(p - q) <= 2)
					best = fmin(best, b[(size_t)(i + 1) * QN + (p - 2)]);
			b[(size_t)i * QN + qi] = ci + best;
		}
	}
	cstar = b[0];
	for (qi = 1; qi < QN; ++qi) cstar = fmin(cstar, b[qi]);
	for (i = 0; i < M; ++i) {
		for (q = 2; q <= 31; ++q) {
			double ci;
			if (prev >= 0 && abs(q - prev) > 2) continue;
			ci = u[i] * (a[i] - q) * (a[i] - q);
			if (fabs(pc + b[(size_t)i * QN + (q - 2)] - cstar) <=
			    1e-9 * fmax(1.0, fabs(cstar))) {
				qout[i] = (unsigned char)q;
				pc += ci; prev = q; break;
			}
		}
	}
}

/* Deterministic moving / static / occlusion texture into a tight YUV420. */
static void
tc_gen_frame(unsigned char *yuv, int W, int H, int n, uint32_t seed)
{
	unsigned char *y = yuv;
	unsigned char *u = yuv + W * H;
	unsigned char *v = yuv + W * H + (W / 2) * (H / 2);
	uint32_t r = seed + (uint32_t)n * 2654435761u;
	int x, yy;
	int bx1 = (n * 5 + 7) % (W - 20);
	int by1 = (n * 3 + 11) % (H - 20);
	int bx2 = (W - 28) - ((n * 2) % (W - 28));
	int by2 = (n * 4) % (H - 20);
	for (yy = 0; yy < H; ++yy) {
		for (x = 0; x < W; ++x) {
			int val = (x * 4 + yy * 7 + n * 13 + ((x + n) >> 1) * 3) & 255;
			val = (val * 5 + 64) >> 3;                 /* soft scroll */
			if (x >= bx1 && x < bx1 + 20 && yy >= by1 && yy < by1 + 20) {
				int cx = x - bx1, cy = yy - by1;      /* moving checker */
				val = (((cx ^ cy ^ n) & 1) ? 215 : 35);
			}
			if (x >= bx2 && x < bx2 + 12 && yy >= by2 && yy < by2 + 20) {
				int cx = x - bx2, cy = yy - by2;      /* moving stripe */
				val = ((cy + (cx >> 1) + n) & 3) * 60 + 20;
			}
			if (x >= W - 16 && yy >= H - 16) {        /* static texture */
				int cx = x - (W - 16), cy = yy - (H - 16);
				val = (val + (((cx * 7 + cy * 13) & 7) * 22)) & 255;
			}
			if (((x * 13 + yy * 29 + n * 17) & 31) == 0)
				val = (val + (int)(tc_rng(&r) & 31) - 16) & 255;
			y[yy * W + x] = (unsigned char)val;
		}
	}
	for (yy = 0; yy < H / 2; ++yy)
		for (x = 0; x < W / 2; ++x) {
			u[yy * W / 2 + x] = (unsigned char)(128 + ((x + n * 2) & 15) - 8);
			v[yy * W / 2 + x] = (unsigned char)(128 + ((yy + n) & 15) - 8);
		}
}

static void
tc_set_image(xvid_image_t *im, unsigned char *b, int W, int H)
{
	im->csp = XVID_CSP_PLANAR;
	im->plane[0] = b;
	im->plane[1] = b + W * H;
	im->plane[2] = b + W * H + (W / 2) * (H / 2);
	im->plane[3] = NULL;
	im->stride[0] = W;
	im->stride[1] = W / 2;
	im->stride[2] = W / 2;
	im->stride[3] = 0;
}

/* =========================================================================
 * group transport
 * =======================================================================*/

static int
case_transport_dense_vs_sparse(void)
{
	enum { W = 64, H = 48, MBW = 4, MBH = 3, M = 12 };
	static unsigned char ref[W * H * 3 / 2], cur[W * H * 3 / 2];
	int j;
	double total_mass = 0;
	tc_gen_frame(ref, W, H, 0, 101);
	tc_gen_frame(cur, W, H, 1, 101);

	for (j = 0; j < M; ++j) {
		int mbx = j % MBW, mby = j / MBW;
		int hx, hy, ihx, ihy;
		double I, P, iI, iP;
		xvid_taq_entry_t ent[XVID_TAQ_ROW_ENTRIES];
		double dense[12];
		int nent, k;
		double rowsum = 0;

		TASK_CHECK(xvid_taq_block_match(ref, W, cur, W, W, H,
		                               mbx, mby, &hx, &hy, &I, &P) == 0);
		tc_ind_match(ref, W, cur, W, W, H, mbx, mby,
		             &ihx, &ihy, &iI, &iP);
		/* independent matcher must agree on the selected vector */
		TASK_CHECK(hx == ihx && hy == ihy);
		TASK_CHECK(fabs(I - iI) < 1e-6 * fmax(1.0, I));
		TASK_CHECK(fabs(P - iP) < 1e-6 * fmax(1.0, P));

		nent = xvid_taq_transport_row(W, H, MBW, MBH, mbx, mby,
		                              hx, hy, ent, XVID_TAQ_ROW_ENTRIES);
		tc_dense_row(W, H, MBW, MBH, mbx, mby, hx, hy, dense);

		TASK_CHECK(nent >= 1 && nent <= XVID_TAQ_ROW_ENTRIES);
		for (k = 0; k < nent; ++k) {
			TASK_CHECK(ent[k].mb >= 0 && ent[k].mb < M);
			TASK_CHECK(fabs(ent[k].w - dense[ent[k].mb]) < 1e-12);
			rowsum += ent[k].w;
		}
		for (k = 0; k < M; ++k) {
			double dw = dense[k];
			int found = 0;
			for (int e = 0; e < nent; ++e)
				if (ent[e].mb == k) {
					TASK_CHECK(fabs(ent[e].w - dw) < 1e-12);
					found = 1;
				}
			if (dw > 1e-12) TASK_CHECK(found);
		}
		TASK_CHECK(fabs(rowsum - 1.0) < 1e-12);
		total_mass += rowsum;
	}
	TASK_CHECK(fabs(total_mass - (double)M) < 1e-9);
	return 0;
}

static int
case_transport_negative_cross_mb(void)
{
	enum { W = 64, H = 48, MBW = 4, M = 12 };
	unsigned char dummy[W * H];
	xvid_taq_entry_t ent[XVID_TAQ_ROW_ENTRIES];
	double dense[12];
	int n, k;

	memset(dummy, 128, sizeof dummy);

	/* MB (1,0): block x in [16,31], vector (-2,0) = exactly -1 px.
	 * The block's left column (16 pixels, y in 0..15) samples x=15 and
	 * lands in MB0 -> weight 16/256; the remaining 15 columns (240 px)
	 * sample x=16..30 -> MB1 -> 240/256.  A negative shift must spread
	 * across two macroblocks instead of staying on the block centre. */
	n = xvid_taq_transport_row(W, H, MBW, 3, 1, 0, -2, 0,
	                          ent, XVID_TAQ_ROW_ENTRIES);
	tc_dense_row(W, H, MBW, 3, 1, 0, -2, 0, dense);
	TASK_CHECK(n == 2);
	TASK_CHECK(ent[0].mb == 0 && ent[1].mb == 1);   /* sorted by mb */
	TASK_CHECK(fabs(ent[0].w - 16.0 / 256.0) < 1e-15);
	TASK_CHECK(fabs(ent[1].w - 240.0 / 256.0) < 1e-15);
	TASK_CHECK(fabs(dense[0] - 16.0 / 256.0) < 1e-15);
	TASK_CHECK(fabs(dense[1] - 240.0 / 256.0) < 1e-15);
	{
		double sum = 0;
		for (k = 0; k < n; ++k) sum += ent[k].w;
		TASK_CHECK(fabs(sum - 1.0) < 1e-12);
	}

	/* half-pel negative vector (-1,-1) at the same boundary: every edge
	 * pixel splits 0.5/0.5 between neighbouring MBs (four MBs possible). */
	n = xvid_taq_transport_row(W, H, MBW, 3, 1, 0, -1, -1,
	                          ent, XVID_TAQ_ROW_ENTRIES);
	tc_dense_row(W, H, MBW, 3, 1, 0, -1, -1, dense);
	{
		int mbs = 0; double sum = 0;
		for (k = 0; k < n; ++k) {
			TASK_CHECK(fabs(ent[k].w - dense[ent[k].mb]) < 1e-12);
			sum += ent[k].w;
			if (ent[k].w > 1e-12) ++mbs;
		}
		TASK_CHECK(mbs >= 2);                 /* not dumped on block centre */
		TASK_CHECK(fabs(sum - 1.0) < 1e-12);
	}

	/* full-range vector (-8,0) (= -4 px) from MB (1,0): the leftmost
	 * sample reaches x=12, i.e. MB column 0, so transport crosses the
	 * MB(0,0)/MB(1,0) boundary over the whole search range */
	n = xvid_taq_transport_row(W, H, MBW, 3, 1, 0, -8, 0,
	                          ent, XVID_TAQ_ROW_ENTRIES);
	tc_dense_row(W, H, MBW, 3, 1, 0, -8, 0, dense);
	{
		int seen0 = 0, seen1 = 0; double sum = 0;
		for (k = 0; k < n; ++k) {
			TASK_CHECK(fabs(ent[k].w - dense[ent[k].mb]) < 1e-12);
			sum += ent[k].w;
			if (ent[k].mb == 0) seen0 = 1;
			if (ent[k].mb == 1) seen1 = 1;
		}
		TASK_CHECK(seen0 && seen1);
		TASK_CHECK(fabs(sum - 1.0) < 1e-12);
	}
	(void)dummy; (void)M;
	return 0;
}

static int
case_transport_edge_clamp(void)
{
	enum { W = 32, H = 32, MBW = 2, MBH = 2, M = 4 };
	unsigned char plane[W * H];
	xvid_taq_entry_t ent[XVID_TAQ_ROW_ENTRIES];
	double dense[M];
	int n, k;

	memset(plane, 7, sizeof plane);

	/* top-left MB with maximal negative vector: all taps clamp to pixel
	 * (0,0) which belongs to MB index 0 */
	n = xvid_taq_transport_row(W, H, MBW, MBH, 0, 0, -8, -8,
	                          ent, XVID_TAQ_ROW_ENTRIES);
	tc_dense_row(W, H, MBW, MBH, 0, 0, -8, -8, dense);
	TASK_CHECK(n == 1);
	TASK_CHECK(ent[0].mb == 0);
	TASK_CHECK(fabs(ent[0].w - 1.0) < 1e-12);
	TASK_CHECK(fabs(dense[0] - 1.0) < 1e-12);

	/* bottom-right MB with maximal positive vector: clamps to (31,31),
	 * MB index (31>>4)*2 + (31>>4) = 3 */
	n = xvid_taq_transport_row(W, H, MBW, MBH, 1, 1, 8, 8,
	                          ent, XVID_TAQ_ROW_ENTRIES);
	tc_dense_row(W, H, MBW, MBH, 1, 1, 8, 8, dense);
	TASK_CHECK(n == 1);
	TASK_CHECK(ent[0].mb == 3);
	TASK_CHECK(fabs(ent[0].w - 1.0) < 1e-12);
	TASK_CHECK(fabs(dense[3] - 1.0) < 1e-12);

	/* mixed edge: MB (0,1) (y in [16,31]) vector (0,-8) shifts up 4 px;
	 * samples y in [12,27] cross the row-0/row-1 boundary -> MB indices
	 * 0 (row0,col0) and 2 (row1,col0) for W=32 (mb_width=2) */
	n = xvid_taq_transport_row(W, H, MBW, MBH, 0, 1, 0, -8,
	                          ent, XVID_TAQ_ROW_ENTRIES);
	tc_dense_row(W, H, MBW, MBH, 0, 1, 0, -8, dense);
	for (k = 0; k < n; ++k) {
		TASK_CHECK(ent[k].mb == 0 || ent[k].mb == 2);
		TASK_CHECK(fabs(ent[k].w - dense[ent[k].mb]) < 1e-12);
	}
	{
		int seen0 = 0, seen2 = 0; double sum = 0;
		for (k = 0; k < n; ++k) {
			sum += ent[k].w;
			if (ent[k].mb == 0) seen0 = 1;
			if (ent[k].mb == 2) seen2 = 1;
		}
		TASK_CHECK(seen0 && seen2);
		TASK_CHECK(fabs(sum - 1.0) < 1e-12);
	}
	return 0;
}

static int
case_transport_match_tie_and_rho(void)
{
	enum { W = 32, H = 32 };
	unsigned char flat[W * H];
	int hx, hy; double I, P;

	memset(flat, 100, sizeof flat);
	/* constant block: every vector predicts 100 exactly -> SAD 0 tie;
	 * squared-length tie break selects (0,0) */
	TASK_CHECK(xvid_taq_block_match(flat, W, flat, W, W, H, 0, 0,
	                               &hx, &hy, &I, &P) == 0);
	TASK_CHECK(hx == 0 && hy == 0);
	TASK_CHECK(I == 0.0 && P == 0.0);
	TASK_CHECK(fabs(xvid_taq_rho(I, P) - 1.0) < 1e-15);  /* I boundary */
	TASK_CHECK(xvid_taq_rho(10.0, 100.0) == 0.0);         /* clamped */
	TASK_CHECK(fabs(xvid_taq_rho(0.0, 5.0) - 0.0) < 1e-15);

	/* A real shifted pattern: cur is a gradient; ref[q] = cur[q-2] (ref is
	 * cur shifted right by 2 px, left edge clamped).  The top-left target
	 * block therefore matches vector (+4 half-pel, 0) with SAD 0. */
	{
		int y, x;
		static unsigned char grad[W * H];
		for (y = 0; y < H; ++y)
			for (x = 0; x < W; ++x)
				grad[y * W + x] = (unsigned char)((x * 9 + y * 17) & 255);
		for (y = 0; y < H; ++y)
			for (x = 0; x < W; ++x) {
				int sx = x - 2;
				if (sx < 0) sx = 0;
				flat[y * W + x] = grad[y * W + sx];
			}
		TASK_CHECK(xvid_taq_block_match(flat, W, grad, W, W, H, 0, 0,
		                               &hx, &hy, &I, &P) == 0);
		TASK_CHECK(hx == 4 && hy == 0);
		TASK_CHECK(P < I);                 /* prediction beats mean */
		TASK_CHECK(xvid_taq_rho(I, P) > 0.0 && xvid_taq_rho(I, P) <= 1.0);
	}
	return 0;
}

/* =========================================================================
 * group projection
 * =======================================================================*/

static int
case_projection_exhaustive_small(void)
{
	uint32_t seed = 777;
	int trial;
	for (trial = 0; trial < 80; ++trial) {
		int M = 1 + (int)(tc_rng(&seed) % 6);
		double u[16], a[16];
		unsigned char qp[16], qe[16];
		double cost_dp, cost_ex;
		int i;
		for (i = 0; i < M; ++i) {
			u[i] = 0.2 + (tc_rng(&seed) % 800) / 100.0;
			a[i] = 2.0 + (tc_rng(&seed) % 3000) / 100.0; /* 2..32 */
		}
		cost_dp = xvid_taq_solve_q(u, a, M, qp);
		TASK_CHECK(tc_exhaustive_q(u, a, M, qe, &cost_ex));
		for (i = 0; i < M; ++i) {
			TASK_CHECK(qp[i] >= 2 && qp[i] <= 31);
			if (i) TASK_CHECK(abs((int)qp[i] - (int)qp[i - 1]) <= 2);
			TASK_CHECK(qp[i] == qe[i]);
		}
		TASK_CHECK(fabs(cost_dp - cost_ex) <= 1e-7 * fmax(1.0, cost_ex));
	}
	return 0;
}

/* The fixed witness material: four equal-weight MBs with targets
 * [10,20,20,10].  Independent rounding gives [10,20,20,10] with jumps of
 * 10; a naive round-then-local-repair yields [10,12,14,15] (cost 125),
 * while the global chain optimum is [14,16,16,14] (cost 64). */
static int
case_projection_rounding_trap(void)
{
	const int M = 4;
	const double u[4] = { 1.0, 1.0, 1.0, 1.0 };
	const double a[4] = { 10.0, 20.0, 20.0, 10.0 };
	unsigned char qopt[4], qnaive[4], qex[4];
	double cost_opt, cost_naive, cost_ex;
	int pass, i;

	cost_opt = xvid_taq_solve_q(u, a, M, qopt);
	TASK_CHECK(qopt[0] == 14 && qopt[1] == 16 &&
	           qopt[2] == 16 && qopt[3] == 14);
	TASK_CHECK(fabs(cost_opt - 64.0) < 1e-9);
	TASK_CHECK(tc_exhaustive_q(u, a, M, qex, &cost_ex));
	TASK_CHECK(memcmp(qopt, qex, M) == 0);
	TASK_CHECK(fabs(cost_ex - 64.0) < 1e-9);

	/* the tempting wrong implementation: round each target independently,
	 * then locally walk adjacent violations away one step per pass */
	for (i = 0; i < M; ++i) {
		int q = (int)floor(a[i] + 0.5);
		qnaive[i] = (unsigned char)(q < 2 ? 2 : (q > 31 ? 31 : q));
	}
	for (pass = 0; pass < 200; ++pass) {
		int changed = 0;
		for (i = 1; i < M; ++i) {
			int d = (int)qnaive[i] - (int)qnaive[i - 1];
			if (d > 2) { --qnaive[i]; changed = 1; }
			else if (d < -2) { ++qnaive[i]; changed = 1; }
		}
		if (!changed) break;
	}
	cost_naive = 0;
	for (i = 0; i < M; ++i) {
		if (i)
			TASK_CHECK(abs((int)qnaive[i] - (int)qnaive[i - 1]) <= 2);
		cost_naive += u[i] * (qnaive[i] - a[i]) * (qnaive[i] - a[i]);
	}
	TASK_CHECK(memcmp(qnaive, qopt, M) != 0);
	TASK_CHECK(cost_naive > cost_opt + 1.0);
	TASK_CHECK(qnaive[0] == 10 && qnaive[1] == 12 &&
	           qnaive[2] == 14 && qnaive[3] == 15);

	/* second, half-integer witness (M=5): rounded repair [10,12,14,13,11]
	 * cost 2.5 vs global [10,12,14,12,10] cost 1.5 */
	{
		const int M2 = 5;
		const double u2[5] = { 1, 1, 1, 1, 1 };
		const double a2[5] = { 10.0, 12.5, 15.0, 12.5, 10.0 };
		unsigned char q2[5];
		double c2 = xvid_taq_solve_q(u2, a2, M2, q2);
		TASK_CHECK(q2[0] == 10 && q2[1] == 12 && q2[2] == 14 &&
		           q2[3] == 12 && q2[4] == 10);
		TASK_CHECK(fabs(c2 - 1.5) < 1e-9);
	}
	return 0;
}

static int
case_projection_lex_tie(void)
{
	const int M = 3;
	const double u[3] = { 1.0, 1.0, 1.0 };
	const double a[3] = { 10.5, 10.5, 10.5 };
	unsigned char q[3], qe[3];
	double c, ce;
	c = xvid_taq_solve_q(u, a, M, q);
	TASK_CHECK(q[0] == 10 && q[1] == 10 && q[2] == 10);
	TASK_CHECK(fabs(c - 0.75) < 1e-9);
	TASK_CHECK(tc_exhaustive_q(u, a, M, qe, &ce));
	TASK_CHECK(memcmp(q, qe, M) == 0);

	/* tie between two first choices with a constrained tail: u=1,
	 * a=[20.5, 20, 20]; q0 candidates 20/21 tie-ish; lex rule must pick
	 * the smallest sequence among exact minima (exhaustive is oracle) */
	{
		const double a2[3] = { 20.0, 20.0, 20.0 };
		unsigned char q2[3], qe2[3];
		xvid_taq_solve_q(u, a2, 3, q2);
		tc_exhaustive_q(u, a2, 3, qe2, &ce);
		TASK_CHECK(memcmp(q2, qe2, 3) == 0);
		TASK_CHECK(q2[0] == 20 && q2[1] == 20 && q2[2] == 20);
	}
	return 0;
}

static int
case_projection_targets(void)
{
	{
		double u[2] = { 1.0, 4.0 };
		double a[2];
		xvid_taq_targets(u, 2, 12, a);
		/* mean = 2.5 */
		TASK_CHECK(fabs(a[0] - 12.0 * sqrt(2.5)) < 1e-12);
		TASK_CHECK(fabs(a[1] - 12.0 * sqrt(0.625)) < 1e-12);
		TASK_CHECK(a[0] > a[1]);                 /* important MB gets lower q */
	}
	{
		/* clamp exercise with M=12, qbase=3: a dominant block drives its
		 * target below 2 (clamped); a near-zero block drives it above 31 */
		double u[12], a[12];
		int i;
		for (i = 0; i < 12; ++i) u[i] = 1.0;
		u[0] = 100.0;
		u[1] = 1e-9;
		xvid_taq_targets(u, 12, 3, a);
		for (i = 0; i < 12; ++i) {
			TASK_CHECK(isfinite(a[i]));
			TASK_CHECK(a[i] >= 2.0 && a[i] <= 31.0);   /* clamp */
		}
		TASK_CHECK(a[0] == 2.0 && a[1] == 31.0);
	}
	return 0;
}

/* =========================================================================
 * group pipeline
 * =======================================================================*/

#define PIPE_MAXN 16
#define PIPE_MAXM 32

typedef struct {
	int W, H, M, N, all_i, base_q;
	unsigned char *src[PIPE_MAXN];
	int input_len[PIPE_MAXN];
	int flush_len[8];
	int nflush;
	int nchunks;
	unsigned char *chunk[PIPE_MAXN];
	int chunk_len[PIPE_MAXN];
	int chunk_type[PIPE_MAXN];
	int *qscale[PIPE_MAXN];
	unsigned char *dec_y[PIPE_MAXN];
	xvid_temporal_aq_stats_t st[PIPE_MAXN];
	double uu[PIPE_MAXN][PIPE_MAXM];
	unsigned char qq[PIPE_MAXN][PIPE_MAXM];
	/* read-only observation of the production macroblock tables */
	int encq[PIPE_MAXN][PIPE_MAXM];
	unsigned enccbp[PIPE_MAXN][PIPE_MAXM];
	int encmode[PIPE_MAXN][PIPE_MAXM];
} Pipe;

static void
pipe_free(Pipe *p)
{
	int k;
	for (k = 0; k < PIPE_MAXN; ++k) {
		free(p->src[k]);
		free(p->chunk[k]);
		free(p->qscale[k]);
		free(p->dec_y[k]);
	}
}

/* Read-only observation of the encoder's final macroblock tables for the
 * just-emitted root (test hook only; never feeds the algorithm). */
static void
pipe_capture_mbs(Pipe *p, void *enc_handle, int k)
{
	Encoder *e = (Encoder *)enc_handle;
	int i;
	for (i = 0; i < p->M; ++i) {
		p->encq[k][i] = e->current->mbs[i].quant;
		p->enccbp[k][i] = (unsigned)e->current->mbs[i].cbp;
		p->encmode[k][i] = e->current->mbs[i].mode;
	}
}

/* Run the full three-window protocol plus flush and per-chunk decode. */
static int
pipe_run(Pipe *p, int W, int H, int N, int all_i, int base_q,
         int extra_vop, int extra_motion)
{
	xvid_gbl_init_t gi;
	xvid_enc_create_t c;
	xvid_dec_create_t dc;
	void *dec;
	unsigned char *inbuf, *stream, *decbuf;
	int n, k, M;
	uint32_t seed = 4242 + (uint32_t)(W * 1000 + H + N);

	memset(p, 0, sizeof(*p));
	p->W = W; p->H = H;
	M = (W / 16) * (H / 16);
	p->M = M; p->N = N;
	p->all_i = all_i; p->base_q = base_q;

	memset(&gi, 0, sizeof gi);
	gi.version = XVID_VERSION;
	gi.cpu_flags = XVID_CPU_FORCE;
	if (xvid_global(NULL, XVID_GBL_INIT, &gi, NULL) != 0) return -1;

	memset(&c, 0, sizeof c);
	c.version = XVID_VERSION;
	c.profile = 0xf5;
	c.width = W; c.height = H;
	c.fincr = 1; c.fbase = 25; c.max_key_interval = 100000;
	c.num_threads = 1; c.num_slices = 1; c.max_bframes = 0;
	c.num_plugins = 0; c.num_zones = 0;
	c.global = XVID_GLOBAL_TEMPORAL_AQ;
	if (xvid_encore(NULL, XVID_ENC_CREATE, &c, NULL) != 0) return -2;

	memset(&dc, 0, sizeof dc);
	dc.version = XVID_VERSION; dc.width = W; dc.height = H;
	if (xvid_decore(NULL, XVID_DEC_CREATE, &dc, NULL) != 0) return -3;
	dec = dc.handle;

	inbuf = (unsigned char *)malloc((size_t)W * H * 3 / 2);
	stream = (unsigned char *)malloc(1 << 20);
	decbuf = (unsigned char *)malloc((size_t)W * H * 3 / 2);
	if (!inbuf || !stream || !decbuf) return -4;

	for (n = 0; n < N; ++n) {
		p->src[n] = (unsigned char *)malloc((size_t)W * H * 3 / 2);
		tc_gen_frame(p->src[n], W, H, n, seed);
		memcpy(inbuf, p->src[n], (size_t)W * H * 3 / 2);

		{
			xvid_enc_frame_t f;
			xvid_enc_stats_t s;
			int len;
			memset(&f, 0, sizeof f);
			memset(&s, 0, sizeof s);
			f.version = XVID_VERSION;
			s.version = XVID_VERSION;
			f.bitstream = stream;
			f.length = 1 << 20;
			f.type = (all_i || n == 0) ? XVID_TYPE_IVOP : XVID_TYPE_PVOP;
			f.quant = base_q;
			f.vop_flags = XVID_VOP_HALFPEL | XVID_VOP_MODEDECISION_RD |
			              extra_vop;
			f.motion = XVID_ME_ADVANCEDDIAMOND16 |
			           XVID_ME_HALFPELREFINE16 | extra_motion;
			tc_set_image(&f.input, inbuf, W, H);
			len = xvid_encore(c.handle, XVID_ENC_ENCODE, &f, &s);
			p->input_len[n] = len;
			if (len > 0) {
				k = p->nchunks++;
				p->chunk_len[k] = len;
				p->chunk[k] = (unsigned char *)malloc((size_t)len);
				memcpy(p->chunk[k], stream, (size_t)len);

				/* decode the chunk with the library decoder, loop consume */
				{
					xvid_dec_frame_t df;
					int off = 0;
					memset(&df, 0, sizeof df);
					df.version = XVID_VERSION;
					df.general = XVID_LOWDELAY;
					tc_set_image(&df.output, decbuf, W, H);
					while (off < len) {
						xvid_dec_stats_t ds;
						xvid_dec_frame_t d2 = df;
						int used;
						memset(&ds, 0, sizeof ds);
						ds.version = XVID_VERSION;
						d2.version = XVID_VERSION;
						d2.bitstream = p->chunk[k] + off;
						d2.length = len - off;
						used = xvid_decore(dec, XVID_DEC_DECODE, &d2, &ds);
						if (used <= 0) break;
						off += used;
						if (ds.type > 0) {
							p->chunk_type[k] = ds.type;
							p->dec_y[k] = (unsigned char *)malloc((size_t)W * H);
							memcpy(p->dec_y[k], decbuf, (size_t)W * H);
							if (ds.data.vop.qscale) {
								p->qscale[k] = (int *)malloc((size_t)M * sizeof(int));
								memcpy(p->qscale[k], ds.data.vop.qscale,
								       (size_t)M * sizeof(int));
							}
						}
					}
				}

				/* save the diagnostics of this emitted root */
				{
					xvid_temporal_aq_stats_t st;
					memset(&st, 0, sizeof st);
					if (xvid_temporal_aq_get(c.handle, &st,
					                        p->uu[k], p->qq[k],
					                        (size_t)M) != 1)
						return -5;
					p->st[k] = st;
					pipe_capture_mbs(p, c.handle, k);
				}
			}
			/* caller buffer is released/reused immediately: clobber it */
			memset(inbuf, 0, (size_t)W * H * 3 / 2);
		}
	}

	/* drain the residual window */
	while (p->nflush < 8) {
		xvid_enc_frame_t f;
		xvid_enc_stats_t s;
		int len;
		memset(&f, 0, sizeof f);
		memset(&s, 0, sizeof s);
		f.version = XVID_VERSION;
		s.version = XVID_VERSION;
		f.input.csp = XVID_CSP_NULL;
		f.bitstream = stream;
		f.length = 1 << 20;
		len = xvid_encore(c.handle, XVID_ENC_ENCODE, &f, &s);
		p->flush_len[p->nflush++] = len;
		if (len == XVID_ERR_END) break;
		if (len < 0) return -6;
		{
			k = p->nchunks++;
			p->chunk_len[k] = len;
			p->chunk[k] = (unsigned char *)malloc((size_t)len);
			memcpy(p->chunk[k], stream, (size_t)len);
			{
				xvid_dec_frame_t df;
				int off = 0;
				memset(&df, 0, sizeof df);
				df.version = XVID_VERSION;
				df.general = XVID_LOWDELAY;
				tc_set_image(&df.output, decbuf, W, H);
				while (off < len) {
					xvid_dec_stats_t ds;
					xvid_dec_frame_t d2 = df;
					int used;
					memset(&ds, 0, sizeof ds);
					ds.version = XVID_VERSION;
					d2.version = XVID_VERSION;
					d2.bitstream = p->chunk[k] + off;
					d2.length = len - off;
					used = xvid_decore(dec, XVID_DEC_DECODE, &d2, &ds);
					if (used <= 0) break;
					off += used;
					if (ds.type > 0) {
						p->chunk_type[k] = ds.type;
						p->dec_y[k] = (unsigned char *)malloc((size_t)W * H);
						memcpy(p->dec_y[k], decbuf, (size_t)W * H);
						if (ds.data.vop.qscale) {
							p->qscale[k] = (int *)malloc((size_t)M * sizeof(int));
							memcpy(p->qscale[k], ds.data.vop.qscale,
							       (size_t)M * sizeof(int));
						}
					}
				}
			}
			{
				xvid_temporal_aq_stats_t st;
				memset(&st, 0, sizeof st);
				if (xvid_temporal_aq_get(c.handle, &st,
				                        p->uu[k], p->qq[k],
				                        (size_t)M) != 1)
					return -5;
				p->st[k] = st;
				pipe_capture_mbs(p, c.handle, k);
			}
		}
	}

	xvid_encore(c.handle, XVID_ENC_DESTROY, NULL, NULL);
	xvid_decore(dec, XVID_DEC_DESTROY, NULL, NULL);
	free(inbuf); free(stream); free(decbuf);
	return 0;
}

/* SSE between decoded luma and a source snapshot. */
static uint64_t
tc_y_sse(const unsigned char *a, const unsigned char *b, int W, int H)
{
	uint64_t s = 0;
	int i;
	for (i = 0; i < W * H; ++i) {
		int d = (int)a[i] - (int)b[i];
		s += (uint64_t)(d * d);
	}
	return s;
}

/* Independent full root oracle: motion/transport recurrence + feedback from
 * the decoded previous reconstruction + DP QP. */
static void
oracle_root(const Pipe *p, int k, double *u_out, unsigned char *q_out,
            double *fb_mass_out, double *prop_mass_out)
{
	int W = p->W, H = p->H, MBW = W / 16, M = p->M;
	int h = (k <= p->N - 3) ? 3 : (k == p->N - 2 ? 2 : 1);
	double unew[PIPE_MAXM], uold[PIPE_MAXM], g[PIPE_MAXM], a[PIPE_MAXM];
	double rho[PIPE_MAXM], T[PIPE_MAXM][PIPE_MAXM];
	int vx[PIPE_MAXM], vy[PIPE_MAXM];
	int t, j, i;
	double fb = 0, prop = 0;

	/* g from the previous encoded root's real decoded reconstruction */
	if (k == 0 || p->all_i) {
		for (i = 0; i < M; ++i) g[i] = 1.0;
	} else {
		const unsigned char *prev_src = p->src[k - 1];
		const unsigned char *prev_rec = p->dec_y[k - 1];
		int qprev = p->base_q;
		double *err = (double *)malloc((size_t)W * H * sizeof(double));
		int ep;
		for (ep = 0; ep < W * H; ++ep) {
			double d = (double)prev_src[ep] - (double)prev_rec[ep];
			err[ep] = d * d;
		}
		for (i = 0; i < M; ++i) {
			int mbx = i % MBW, mby = i / MBW;
			int fx, fy; double I, P;
			double mean_e = 0;
			int ly, lx;
			tc_ind_match(prev_src, W, p->src[k], W, W, H,
			             mbx, mby, &fx, &fy, &I, &P);
			for (ly = 0; ly < 16; ++ly)
				for (lx = 0; lx < 16; ++lx) {
					int px = mbx * 16 + lx, py = mby * 16 + ly;
					mean_e += tc_bilin_double(err, W, W, H,
					                         px + fx * 0.5,
					                         py + fy * 0.5);
				}
			mean_e /= 256.0;
			g[i] = 1.0 + fmin(4.0, mean_e / ((double)qprev * qprev + 1.0));
			fb += g[i] - 1.0;
		}
		free(err);
	}
	for (i = 0; i < M; ++i) unew[i] = 1.0;

	if (h == 1) {
		/* single-frame tail window: root importance is exactly g */
		memcpy(unew, g, (size_t)M * sizeof(double));
	}

	for (t = h - 1; t >= 1; --t) {
		const unsigned char *tgt = p->src[k + t];
		const unsigned char *ref = p->src[k + t - 1];
		int root_layer = (t == 1);
		for (j = 0; j < M; ++j) {
			int mbx = j % MBW, mby = j / MBW;
			double I, P;
			tc_ind_match(ref, W, tgt, W, W, H, mbx, mby,
			             &vx[j], &vy[j], &I, &P);
			rho[j] = (p->all_i || (k + t) == 0) ? 0.0
			                                    : (1.0 - P / (I + 1.0));
			if (rho[j] < 0) rho[j] = 0;
			tc_dense_row(W, H, MBW, H / 16, mbx, mby,
			             vx[j], vy[j], T[j]);
		}
		for (i = 0; i < M; ++i) uold[i] = root_layer ? g[i] : 1.0;
		for (j = 0; j < M; ++j) {
			double factor = rho[j] * unew[j];
			for (i = 0; i < M; ++i)
				uold[i] += T[j][i] * factor;
		}
		memcpy(unew, uold, (size_t)M * sizeof(double));
	}
	for (i = 0; i < M; ++i) {
		u_out[i] = unew[i];
		prop += unew[i] - g[i];
	}
	xvid_taq_targets(u_out, M, p->base_q, a);
	tc_dp_q(u_out, a, M, q_out);
	if (fb_mass_out) *fb_mass_out = fb;
	if (prop_mass_out) *prop_mass_out = prop;
}

static int
case_pipeline_window_oracle(void)
{
	enum { W = 64, H = 48, M = 12, N = 12 };
	Pipe p;
	int rc = pipe_run(&p, W, H, N, 0, 12, 0, 0);
	int k, n;
	TASK_CHECK(rc == 0);
	if (rc) return 1;

	TASK_CHECK(p.nchunks == N);
	/* two-frame wait protocol */
	for (n = 0; n < 2; ++n) TASK_CHECK(p.input_len[n] == 0);
	for (n = 2; n < N; ++n) TASK_CHECK(p.input_len[n] > 0);
	TASK_CHECK(p.nflush == 3);
	TASK_CHECK(p.flush_len[0] > 0 && p.flush_len[1] > 0 &&
	           p.flush_len[2] == XVID_ERR_END);

	/* exact analysis count: 21 window pairs + 11 feedback pairs, M matches */
	TASK_CHECK(p.st[N - 1].analyses == (uint64_t)(32 * M));
	TASK_CHECK(p.st[0].analyses == (uint64_t)(2 * M));

	for (k = 0; k < N; ++k) {
		xvid_temporal_aq_stats_t st = p.st[k];
		double uo[PIPE_MAXM]; unsigned char qo[PIPE_MAXM];
		double fbo = 0, propo = 0;
		int i;
		TASK_CHECK(st.frame_index == (int64_t)k);
		TASK_CHECK(st.encoded == (uint64_t)(k + 1));
		TASK_CHECK(st.mb_count == M);
		TASK_CHECK(st.pending == (int)(st.accepted - st.encoded));
		TASK_CHECK(task_aq_values_valid(&st, p.uu[k], p.qq[k], (size_t)M));
		TASK_CHECK(p.chunk_type[k] == (k == 0 ? XVID_TYPE_IVOP
		                                      : XVID_TYPE_PVOP));
		TASK_CHECK(p.dec_y[k] != NULL);

		/* QP chain verification.  Zero-residual MBs may legally postpone a
		 * dquant change through the production MBSetDquant syntax, so the
		 * decoder running quant can lag the plan there; every MB that actually
		 * codes residuals (encoder cbp != 0) must use the planned QP both in
		 * the production quantiser table and in xvid_decore's qscale table. */
		TASK_CHECK(p.qscale[k] != NULL);
		if (p.qscale[k]) {
			for (i = 0; i < M; ++i) {
				TASK_CHECK(p.qscale[k][i] >= 1 && p.qscale[k][i] <= 31);
				if (i)
					TASK_CHECK(abs(p.qscale[k][i] - p.qscale[k][i - 1]) <= 2);
				if (p.enccbp[k][i] != 0) {
					if (p.encq[k][i] != (int)p.qq[k][i] ||
					    p.qscale[k][i] != (int)p.qq[k][i]) {
						fprintf(stderr,
						        "CODED_QP_MISMATCH k=%d i=%d plan=%d encq=%d "
						        "cbp=%x mode=%d decq=%d\n",
						        k, i, (int)p.qq[k][i], p.encq[k][i],
						        p.enccbp[k][i], p.encmode[k][i],
						        p.qscale[k][i]);
					}
					TASK_CHECK(p.encq[k][i] == (int)p.qq[k][i]);
					TASK_CHECK(p.qscale[k][i] == (int)p.qq[k][i]);
				}
			}
		}

		/* input identity through decode: matching source is closest */
		{
			uint64_t sm = tc_y_sse(p.dec_y[k], p.src[k], W, H);
			for (int j = 0; j < N; ++j) {
				if (j == k) continue;
				uint64_t sj = tc_y_sse(p.dec_y[k], p.src[j], W, H);
				TASK_CHECK(sm < sj);
			}
		}

		/* independent motion/transport/feedback/projection oracle */
		oracle_root(&p, k, uo, qo, &fbo, &propo);
		for (i = 0; i < M; ++i) {
			TASK_CHECK(isfinite(p.uu[k][i]) && p.uu[k][i] > 0.0);
			TASK_CHECK(fabs(p.uu[k][i] - uo[i]) <=
			           1e-8 * fmax(1.0, fabs(uo[i])));
			TASK_CHECK(p.qq[k][i] == qo[i]);
		}
		TASK_CHECK(fabs(st.feedback_mass - fbo) <=
		           1e-6 * fmax(1.0, fabs(fbo)) + 1e-9);
		TASK_CHECK(fabs(st.propagated_mass - propo) <=
		           1e-6 * fmax(1.0, fabs(propo)) + 1e-9);
		TASK_CHECK(st.feedback_mass >= 0.0 && st.propagated_mass >= 0.0);
	}

	/* feedback demonstrably changes later importance / QP: some P root has
	 * nonzero feedback mass and a non-uniform planned chain */
	{
		int saw_fb = 0, saw_variation = 0;
		for (k = 1; k < N; ++k) {
			if (p.st[k].feedback_mass > 1e-6) saw_fb = 1;
			int qmin = 99, qmax = 0;
			for (int i = 0; i < M; ++i) {
				qmin = qmin < p.qq[k][i] ? qmin : p.qq[k][i];
				qmax = qmax > p.qq[k][i] ? qmax : p.qq[k][i];
			}
			if (qmax - qmin >= 1) saw_variation = 1;
		}
		TASK_CHECK(saw_fb);
		TASK_CHECK(saw_variation);
	}
	pipe_free(&p);
	return 0;
}

static int
case_pipeline_short_tail(void)
{
	/* N=1: single IVOP then one flush emits it with h=1, no analysis */
	{
		Pipe p;
		int rc = pipe_run(&p, 64, 48, 1, 0, 12, 0, 0);
		TASK_CHECK(rc == 0);
		if (rc) return 1;
		TASK_CHECK(p.nchunks == 1);
		TASK_CHECK(p.input_len[0] == 0);          /* window wait */
		TASK_CHECK(p.flush_len[0] > 0);
		TASK_CHECK(p.flush_len[1] == XVID_ERR_END);
		TASK_CHECK(p.st[0].frame_index == 0);
		TASK_CHECK(p.st[0].analyses == 0);        /* h=1 and I root */
		TASK_CHECK(p.st[0].feedback_mass == 0.0);
		for (int i = 0; i < p.M; ++i) {
			TASK_CHECK(p.qq[0][i] == 12);
			TASK_CHECK(p.uu[0][i] == 1.0);
		}
		TASK_CHECK(p.chunk_type[0] == XVID_TYPE_IVOP);
		TASK_CHECK(p.qscale[0] && p.qscale[0][0] == 12);
		{
			uint64_t sm = tc_y_sse(p.dec_y[0], p.src[0], 64, 48);
			TASK_CHECK(sm < (uint64_t)64 * 48 * 10000); /* sane reconstruction */
		}
		pipe_free(&p);
	}
	/* N=2: I+P fill the window; flush emits I (h=2) then P (h=1+feedback) */
	{
		Pipe p;
		int rc = pipe_run(&p, 64, 48, 2, 0, 10, 0, 0);
		TASK_CHECK(rc == 0);
		if (rc) return 1;
		TASK_CHECK(p.nchunks == 2);
		TASK_CHECK(p.input_len[0] == 0 && p.input_len[1] == 0);
		TASK_CHECK(p.flush_len[0] > 0 && p.flush_len[1] > 0 &&
		           p.flush_len[2] == XVID_ERR_END);
		/* window pair (12 matches) + feedback pair for root1 (12) */
		TASK_CHECK(p.st[1].analyses == (uint64_t)(2 * 12));
		TASK_CHECK(p.chunk_type[0] == XVID_TYPE_IVOP);
		TASK_CHECK(p.chunk_type[1] == XVID_TYPE_PVOP);
		TASK_CHECK(task_aq_values_valid(&p.st[0], p.uu[0], p.qq[0], 12));
		TASK_CHECK(task_aq_values_valid(&p.st[1], p.uu[1], p.qq[1], 12));
		for (int k = 0; k < 2; ++k) {
			uint64_t sm = tc_y_sse(p.dec_y[k], p.src[k], 64, 48);
			uint64_t so = tc_y_sse(p.dec_y[k], p.src[1 - k], 64, 48);
			TASK_CHECK(sm < so);
		}
		pipe_free(&p);
	}
	/* Trellis quantisation switch must remain usable with the TAQ plan:
	 * run N=4 with XVID_VOP_TRELLISQUANT and verify every coded MB still
	 * quantises at the planned QP in both the encoder table and the decode
	 * reference qscale. */
	{
		Pipe p;
		int rc = pipe_run(&p, 64, 48, 4, 0, 12, XVID_VOP_TRELLISQUANT, 0);
		TASK_CHECK(rc == 0);
		if (rc) return 1;
		TASK_CHECK(p.nchunks == 4);
		for (int k = 0; k < 4; ++k) {
			int i;
			TASK_CHECK(p.dec_y[k] != NULL && p.qscale[k] != NULL);
			for (i = 0; i < p.M; ++i) {
				if (p.enccbp[k][i] != 0) {
					TASK_CHECK(p.encq[k][i] == (int)p.qq[k][i]);
					TASK_CHECK(p.qscale[k][i] == (int)p.qq[k][i]);
				}
			}
		}
		pipe_free(&p);
	}
	return 0;
}

static int
case_pipeline_continuous_i(void)
{
	enum { W = 64, H = 48, M = 12, N = 12 };
	Pipe p;
	int k, i;
	int rc = pipe_run(&p, W, H, N, 1, 10, 0, 0);
	TASK_CHECK(rc == 0);
	if (rc) return 1;
	TASK_CHECK(p.nchunks == N);
	TASK_CHECK(p.st[N - 1].analyses == (uint64_t)(21 * M));
	for (k = 0; k < N; ++k) {
		TASK_CHECK(p.st[k].frame_index == (int64_t)k);
		TASK_CHECK(p.chunk_type[k] == XVID_TYPE_IVOP);
		TASK_CHECK(p.st[k].feedback_mass == 0.0);
		TASK_CHECK(p.st[k].propagated_mass == 0.0);
		TASK_CHECK(p.st[k].projection_cost < 1e-9);
		for (i = 0; i < M; ++i) {
			TASK_CHECK(p.qq[k][i] == 10);
			TASK_CHECK(p.uu[k][i] == 1.0);
			TASK_CHECK(p.qscale[k] && p.qscale[k][i] == 10);
		}
		uint64_t sm = tc_y_sse(p.dec_y[k], p.src[k], W, H);
		for (int j = 0; j < N; ++j)
			if (j != k)
				TASK_CHECK(sm < tc_y_sse(p.dec_y[k], p.src[j], W, H));
	}
	pipe_free(&p);
	return 0;
}

static int
case_pipeline_interleaved(void)
{
	/* Two TAQ instances of different sizes driven with one reused buffer
	 * in interleaved order; identities and diagnostics must not cross. */
	xvid_gbl_init_t gi;
	xvid_enc_create_t ca, cb;
	void *ha, *hb;
	unsigned char *shared;
	unsigned char *stream;
	enum { WA = 64, HA = 48, MA = 12, NA = 6 };
	enum { WB = 32, HB = 32, MB = 4, NB = 4 };
	int n, k;
	uint64_t accA = 0, accB = 0;

	memset(&gi, 0, sizeof gi); gi.version = XVID_VERSION; gi.cpu_flags = XVID_CPU_FORCE;
	xvid_global(NULL, XVID_GBL_INIT, &gi, NULL);

	memset(&ca, 0, sizeof ca); ca.version = XVID_VERSION; ca.profile = 0xf5;
	ca.width = WA; ca.height = HA; ca.fincr = 1; ca.fbase = 25;
	ca.num_threads = 1; ca.num_slices = 1; ca.max_bframes = 0;
	ca.global = XVID_GLOBAL_TEMPORAL_AQ;
	TASK_CHECK(xvid_encore(NULL, XVID_ENC_CREATE, &ca, NULL) == 0);
	ha = ca.handle;

	memset(&cb, 0, sizeof cb); cb.version = XVID_VERSION; cb.profile = 0xf5;
	cb.width = WB; cb.height = HB; cb.fincr = 1; cb.fbase = 25;
	cb.num_threads = 1; cb.num_slices = 1; cb.max_bframes = 0;
	cb.global = XVID_GLOBAL_TEMPORAL_AQ;
	TASK_CHECK(xvid_encore(NULL, XVID_ENC_CREATE, &cb, NULL) == 0);
	hb = cb.handle;

	shared = (unsigned char *)malloc((size_t)WA * HA * 3 / 2);
	stream = (unsigned char *)malloc(1 << 20);

	/* Interleave the two instances round by round: A_i then B_i when the
	 * instance has that frame.  Each TAQ window is private to its encoder,
	 * so an instance's emission schedule depends only on its own calls. */
	{
		int rounds = NA > NB ? NA : NB;
		int accA_out = 0, accB_out = 0;
		for (n = 0; n < rounds; ++n) {
			if (n < NA) {
				xvid_enc_frame_t f; xvid_enc_stats_t s; int len;
				tc_gen_frame(shared, WA, HA, n, 909);
				memset(&f, 0, sizeof f); memset(&s, 0, sizeof s);
				f.version = s.version = XVID_VERSION;
				f.bitstream = stream; f.length = 1 << 20;
				f.type = n == 0 ? XVID_TYPE_IVOP : XVID_TYPE_PVOP;
				f.quant = 12;
				f.vop_flags = XVID_VOP_HALFPEL | XVID_VOP_MODEDECISION_RD;
				f.motion = XVID_ME_ADVANCEDDIAMOND16 | XVID_ME_HALFPELREFINE16;
				tc_set_image(&f.input, shared, WA, HA);
				len = xvid_encore(ha, XVID_ENC_ENCODE, &f, &s);
				TASK_CHECK(len >= 0);
				if (len > 0) ++accA_out;
				memset(shared, 0, (size_t)WA * HA * 3 / 2); /* reuse */
			}
			if (n < NB) {
				xvid_enc_frame_t f; xvid_enc_stats_t s; int len;
				tc_gen_frame(shared, WB, HB, n, 707);
				memset(&f, 0, sizeof f); memset(&s, 0, sizeof s);
				f.version = s.version = XVID_VERSION;
				f.bitstream = stream; f.length = 1 << 20;
				f.type = n == 0 ? XVID_TYPE_IVOP : XVID_TYPE_PVOP;
				f.quant = 12;
				f.vop_flags = XVID_VOP_HALFPEL | XVID_VOP_MODEDECISION_RD;
				f.motion = XVID_ME_ADVANCEDDIAMOND16 | XVID_ME_HALFPELREFINE16;
				tc_set_image(&f.input, shared, WB, HB);
				len = xvid_encore(hb, XVID_ENC_ENCODE, &f, &s);
				TASK_CHECK(len >= 0);
				if (len > 0) ++accB_out;
				memset(shared, 0, (size_t)WB * HB * 3 / 2); /* reuse */
			}
		}
		/* N accepts emit N-2 roots during the accept phase (window fills);
		 * the flush drains the remaining two. */
		TASK_CHECK(accA_out == NA - 2);
		TASK_CHECK(accB_out == NB - 2);

		/* drain both fully, counting only flush-phase outputs */
		for (int inst = 0; inst < 2; ++inst) {
			void *h = inst == 0 ? ha : hb;
			int N = inst == 0 ? NA : NB;
			int acc_out = inst == 0 ? accA_out : accB_out;
			int got = 0, ended = 0;
			for (k = 0; k < N + 3; ++k) {
				xvid_enc_frame_t f; xvid_enc_stats_t s; int len;
				memset(&f, 0, sizeof f); memset(&s, 0, sizeof s);
				f.version = s.version = XVID_VERSION;
				f.input.csp = XVID_CSP_NULL;
				f.bitstream = stream; f.length = 1 << 20;
				len = xvid_encore(h, XVID_ENC_ENCODE, &f, &s);
				if (len == XVID_ERR_END) { ended = 1; break; }
				TASK_CHECK(len > 0);
				++got;
			}
			TASK_CHECK(ended);
			TASK_CHECK(got == N - acc_out);
		}
	}
	(void)accA; (void)accB;

	{
		xvid_temporal_aq_stats_t sa, sb;
		double ua[MA], ub[MB]; unsigned char qa[MA], qb[MB];
		TASK_CHECK(xvid_temporal_aq_get(ha, &sa, ua, qa, MA) == 1);
		TASK_CHECK(xvid_temporal_aq_get(hb, &sb, ub, qb, MB) == 1);
		TASK_CHECK(sa.accepted == (uint64_t)NA && sa.encoded == (uint64_t)NA);
		TASK_CHECK(sb.accepted == (uint64_t)NB && sb.encoded == (uint64_t)NB);
		TASK_CHECK(sa.mb_count == MA && sb.mb_count == MB);
		TASK_CHECK(sa.frame_index == NA - 1 && sb.frame_index == NB - 1);
		/* A: 9 window pairs + 5 feedback pairs x MA(12) = 168;
		 * B: 5 window pairs + 3 feedback pairs x MB(4) = 32 */
		TASK_CHECK(sa.analyses == (uint64_t)(14 * MA));
		TASK_CHECK(sb.analyses == (uint64_t)(8 * MB));
		for (k = 0; k < MA; ++k) {
			TASK_CHECK(isfinite(ua[k]) && qa[k] >= 2 && qa[k] <= 31);
			if (k) TASK_CHECK(abs((int)qa[k] - (int)qa[k - 1]) <= 2);
		}
		for (k = 0; k < MB; ++k) {
			TASK_CHECK(isfinite(ub[k]) && qb[k] >= 2 && qb[k] <= 31);
			if (k) TASK_CHECK(abs((int)qb[k] - (int)qb[k - 1]) <= 2);
		}
	}
	xvid_encore(ha, XVID_ENC_DESTROY, NULL, NULL);
	xvid_encore(hb, XVID_ENC_DESTROY, NULL, NULL);
	free(shared); free(stream);
	return 0;
}

static int
case_pipeline_invalid_and_query(void)
{
	/* ---- create-time illegal combinations all return a parameter error ---- */
	{
		struct { int W,H,threads,slices,bf,plugins,zones,packed; const char *name; } cfg[] = {
			{ 40, 48, 1, 1, 0, 0, 0, 0, "width not 16-aligned" },
			{ 16, 48, 1, 1, 0, 0, 0, 0, "width below 32" },
			{ 64, 24, 1, 1, 0, 0, 0, 0, "height below 32" },
			{ 64, 48, 2, 1, 0, 0, 0, 0, "two threads" },
			{ 64, 48, 1, 2, 0, 0, 0, 0, "two slices" },
			{ 64, 48, 1, 1, 1, 0, 0, 0, "bframes" },
			{ 64, 48, 1, 1, 0, 1, 0, 0, "plugin" },
			{ 64, 48, 1, 1, 0, 0, 1, 0, "zone" },
			{ 64, 48, 1, 1, 0, 0, 0, 1, "packed" },
		};
		static xvid_enc_plugin_t dummy_plugin;
		static xvid_enc_zone_t dummy_zone;
		unsigned i;
		for (i = 0; i < sizeof(cfg)/sizeof(cfg[0]); ++i) {
			xvid_enc_create_t c;
			memset(&c, 0, sizeof c);
			c.version = XVID_VERSION;
			c.width = cfg[i].W; c.height = cfg[i].H;
			c.num_threads = cfg[i].threads;
			c.num_slices = cfg[i].slices;
			c.max_bframes = cfg[i].bf;
			c.num_plugins = cfg[i].plugins;
			c.num_zones = cfg[i].zones;
			c.global = XVID_GLOBAL_TEMPORAL_AQ | (cfg[i].packed ? XVID_GLOBAL_PACKED : 0);
			if (cfg[i].plugins) { c.plugins = &dummy_plugin; }
			if (cfg[i].zones) { c.zones = &dummy_zone; }
			TASK_CHECK(xvid_encore(NULL, XVID_ENC_CREATE, &c, NULL) < 0);
			TASK_CHECK(c.handle == NULL);
		}
	}

	/* ---- first frame must be IVOP on a fresh TAQ encoder ---- */
	{
		xvid_gbl_init_t gi; xvid_enc_create_t c;
		unsigned char buf[64 * 48 * 3 / 2];
		xvid_enc_frame_t f; xvid_enc_stats_t s;
		xvid_temporal_aq_stats_t st;
		memset(&gi, 0, sizeof gi); gi.version = XVID_VERSION; gi.cpu_flags = XVID_CPU_FORCE;
		xvid_global(NULL, XVID_GBL_INIT, &gi, NULL);
		memset(&c, 0, sizeof c); c.version = XVID_VERSION;
		c.width = 64; c.height = 48; c.num_threads = 1; c.num_slices = 1;
		c.global = XVID_GLOBAL_TEMPORAL_AQ;
		TASK_CHECK(xvid_encore(NULL, XVID_ENC_CREATE, &c, NULL) == 0);
		tc_gen_frame(buf, 64, 48, 0, 5);
		memset(&f, 0, sizeof f); memset(&s, 0, sizeof s);
		f.version = s.version = XVID_VERSION;
		f.bitstream = buf; f.length = sizeof buf;
		f.type = XVID_TYPE_PVOP; f.quant = 12;
		f.vop_flags = XVID_VOP_HALFPEL;
		tc_set_image(&f.input, buf, 64, 48);
		TASK_CHECK(xvid_encore(c.handle, XVID_ENC_ENCODE, &f, &s) < 0);
		TASK_CHECK(xvid_temporal_aq_get(c.handle, &st, NULL, NULL, 0) == 1);
		TASK_CHECK(st.accepted == 0 && st.encoded == 0);
		xvid_encore(c.handle, XVID_ENC_DESTROY, NULL, NULL);
	}

	/* ---- frame-level illegal combos must error without poisoning ---- */
	{
		xvid_enc_create_t c;
		void *h;
		unsigned char in[64 * 48 * 3 / 2];
		unsigned char stream[1 << 18];
		xvid_temporal_aq_stats_t st;
		int r, n, k;
		memset(&c, 0, sizeof c); c.version = XVID_VERSION;
		c.width = 64; c.height = 48; c.fincr = 1; c.fbase = 25;
		c.num_threads = 1; c.num_slices = 1; c.max_bframes = 0;
		c.global = XVID_GLOBAL_TEMPORAL_AQ;
		TASK_CHECK(xvid_encore(NULL, XVID_ENC_CREATE, &c, NULL) == 0);
		h = c.handle;

		/* one valid first I frame queued */
		tc_gen_frame(in, 64, 48, 0, 11);
		{
			xvid_enc_frame_t f; xvid_enc_stats_t s;
			memset(&f, 0, sizeof f); memset(&s, 0, sizeof s);
			f.version = s.version = XVID_VERSION;
			f.bitstream = stream; f.length = sizeof stream;
			f.type = XVID_TYPE_IVOP; f.quant = 12;
			f.vop_flags = XVID_VOP_HALFPEL;
			tc_set_image(&f.input, in, 64, 48);
			TASK_CHECK(xvid_encore(h, XVID_ENC_ENCODE, &f, &s) == 0);
		}

		/* packed csp */
		{
			xvid_enc_frame_t f; xvid_enc_stats_t s;
			memset(&f, 0, sizeof f); memset(&s, 0, sizeof s);
			f.version = s.version = XVID_VERSION;
			f.bitstream = stream; f.length = sizeof stream;
			f.type = XVID_TYPE_PVOP; f.quant = 12;
			f.input.csp = XVID_CSP_YUY2;
			f.input.plane[0] = in; f.input.stride[0] = 128;
			TASK_CHECK(xvid_encore(h, XVID_ENC_ENCODE, &f, &s) < 0);
		}
		/* AUTO type */
		{
			xvid_enc_frame_t f; xvid_enc_stats_t s;
			memset(&f, 0, sizeof f); memset(&s, 0, sizeof s);
			f.version = s.version = XVID_VERSION;
			f.bitstream = stream; f.length = sizeof stream;
			f.type = XVID_TYPE_AUTO; f.quant = 12;
			tc_set_image(&f.input, in, 64, 48);
			TASK_CHECK(xvid_encore(h, XVID_ENC_ENCODE, &f, &s) < 0);
		}
		/* quant out of range */
		{
			xvid_enc_frame_t f; xvid_enc_stats_t s;
			int qs[] = { 2, 30, 0, -1 };
			unsigned qi;
			for (qi = 0; qi < sizeof(qs)/sizeof(qs[0]); ++qi) {
				memset(&f, 0, sizeof f); memset(&s, 0, sizeof s);
				f.version = s.version = XVID_VERSION;
				f.bitstream = stream; f.length = sizeof stream;
				f.type = XVID_TYPE_PVOP; f.quant = qs[qi];
				tc_set_image(&f.input, in, 64, 48);
				TASK_CHECK(xvid_encore(h, XVID_ENC_ENCODE, &f, &s) < 0);
			}
		}
		/* forbidden flags */
		{
			struct { int vol, vop, motion; } bad[] = {
				{ XVID_VOL_MPEGQUANT, 0, 0 },
				{ XVID_VOL_QUARTERPEL, 0, 0 },
				{ XVID_VOL_GMC, 0, 0 },
				{ XVID_VOL_INTERLACING, 0, 0 },
				{ 0, XVID_VOP_INTER4V, 0 },
				{ 0, 0, XVID_ME_QUARTERPELREFINE16 },
				{ 0, 0, XVID_ME_QUARTERPELREFINE8_RD },
			};
			unsigned bi;
			for (bi = 0; bi < sizeof(bad)/sizeof(bad[0]); ++bi) {
				xvid_enc_frame_t f; xvid_enc_stats_t s;
				memset(&f, 0, sizeof f); memset(&s, 0, sizeof s);
				f.version = s.version = XVID_VERSION;
				f.bitstream = stream; f.length = sizeof stream;
				f.type = XVID_TYPE_PVOP; f.quant = 12;
				f.vol_flags = bad[bi].vol;
				f.vop_flags = XVID_VOP_HALFPEL | bad[bi].vop;
				f.motion = bad[bi].motion;
				tc_set_image(&f.input, in, 64, 48);
				TASK_CHECK(xvid_encore(h, XVID_ENC_ENCODE, &f, &s) < 0);
			}
		}
		/* null plane */
		{
			xvid_enc_frame_t f; xvid_enc_stats_t s;
			memset(&f, 0, sizeof f); memset(&s, 0, sizeof s);
			f.version = s.version = XVID_VERSION;
			f.bitstream = stream; f.length = sizeof stream;
			f.type = XVID_TYPE_PVOP; f.quant = 12;
			f.input.csp = XVID_CSP_PLANAR;
			TASK_CHECK(xvid_encore(h, XVID_ENC_ENCODE, &f, &s) < 0);
		}

		/* rejected calls did not touch the window counters */
		TASK_CHECK(xvid_temporal_aq_get(h, &st, NULL, NULL, 0) == 1);
		TASK_CHECK(st.accepted == 1 && st.encoded == 0 && st.pending == 1);

		/* the encoder is still healthy: two valid P frames close the window
		 * and flush the remaining tail -> three outputs total */
		for (n = 1; n <= 2; ++n) {
			xvid_enc_frame_t f; xvid_enc_stats_t s;
			memset(&f, 0, sizeof f); memset(&s, 0, sizeof s);
			f.version = s.version = XVID_VERSION;
			f.bitstream = stream; f.length = sizeof stream;
			f.type = XVID_TYPE_PVOP; f.quant = 12;
			f.vop_flags = XVID_VOP_HALFPEL;
			f.motion = XVID_ME_ADVANCEDDIAMOND16 | XVID_ME_HALFPELREFINE16;
			tc_gen_frame(in, 64, 48, n, 11);
			tc_set_image(&f.input, in, 64, 48);
			r = xvid_encore(h, XVID_ENC_ENCODE, &f, &s);
			if (n == 2) TASK_CHECK(r > 0);   /* root I emitted */
			else TASK_CHECK(r == 0);
		}
		{
			int outs = 1; /* the root I above */
			for (k = 0; k < 4; ++k) {
				xvid_enc_frame_t f; xvid_enc_stats_t s;
				memset(&f, 0, sizeof f); memset(&s, 0, sizeof s);
				f.version = s.version = XVID_VERSION;
				f.input.csp = XVID_CSP_NULL;
				f.bitstream = stream; f.length = sizeof stream;
				r = xvid_encore(h, XVID_ENC_ENCODE, &f, &s);
				if (r == XVID_ERR_END) break;
				TASK_CHECK(r > 0);
				++outs;
			}
			TASK_CHECK(outs == 3);
		}
		xvid_encore(h, XVID_ENC_DESTROY, NULL, NULL);
	}

	/* ---- query argument contract on a live TAQ handle ---- */
	{
		xvid_gbl_init_t gi; xvid_enc_create_t c; void *h;
		xvid_temporal_aq_stats_t t;
		double u[12], v[12]; unsigned char q[12], r[12];
		unsigned char before[sizeof t];
		int i;
		memset(&gi, 0, sizeof gi); gi.version = XVID_VERSION; gi.cpu_flags = XVID_CPU_FORCE;
		xvid_global(NULL, XVID_GBL_INIT, &gi, NULL);
		memset(&c, 0, sizeof c); c.version = XVID_VERSION;
		c.width = 64; c.height = 48; c.num_threads = 1; c.num_slices = 1;
		c.global = XVID_GLOBAL_TEMPORAL_AQ;
		TASK_CHECK(xvid_encore(NULL, XVID_ENC_CREATE, &c, NULL) == 0);
		h = c.handle;
		TASK_CHECK(xvid_temporal_aq_get(h, &t, u, q, 12) == 1);
		memcpy(before, &t, sizeof t);
		for (i = 0; i < 12; ++i) { u[i] = 12345.0; q[i] = 200; }
		memcpy(v, u, sizeof u); memcpy(r, q, sizeof q);
		TASK_CHECK(xvid_temporal_aq_get(NULL, &t, v, r, 12) == 0);
		TASK_CHECK(xvid_temporal_aq_get(h, NULL, v, r, 12) == 0);
		TASK_CHECK(xvid_temporal_aq_get(h, &t, v, r, 11) == 0);
		TASK_CHECK(xvid_temporal_aq_get(h, &t, NULL, r, 12) == 0);
		TASK_CHECK(xvid_temporal_aq_get(h, &t, v, NULL, 12) == 0);
		TASK_CHECK(memcmp(&t, before, sizeof t) == 0);
		TASK_CHECK(memcmp(v, u, sizeof u) == 0);
		TASK_CHECK(memcmp(r, q, sizeof q) == 0);
		/* stats-only and repeated stable reads */
		{
			xvid_temporal_aq_stats_t a, b;
			TASK_CHECK(xvid_temporal_aq_get(h, &a, NULL, NULL, 0) == 1);
			TASK_CHECK(xvid_temporal_aq_get(h, &b, NULL, NULL, 0) == 1);
			TASK_CHECK(memcmp(&a, &b, sizeof a) == 0);
			TASK_CHECK(a.mb_count == 12 && a.frame_index == -1);
		}
		xvid_encore(h, XVID_ENC_DESTROY, NULL, NULL);
	}

	/* ---- flag off: original immediate behavior + empty query state ---- */
	{
		xvid_gbl_init_t gi; xvid_enc_create_t c; void *h;
		unsigned char in[64 * 48 * 3 / 2];
		unsigned char stream[1 << 18];
		xvid_enc_frame_t f; xvid_enc_stats_t s;
		xvid_temporal_aq_stats_t st;
		double u[12]; unsigned char q[12];
		int i;
		memset(&gi, 0, sizeof gi); gi.version = XVID_VERSION; gi.cpu_flags = XVID_CPU_FORCE;
		xvid_global(NULL, XVID_GBL_INIT, &gi, NULL);
		memset(&c, 0, sizeof c); c.version = XVID_VERSION;
		c.width = 64; c.height = 48; c.fincr = 1; c.fbase = 25;
		c.num_threads = 1; c.num_slices = 1; c.max_bframes = 0;
		/* c.global stays 0: feature off */
		TASK_CHECK(xvid_encore(NULL, XVID_ENC_CREATE, &c, NULL) == 0);
		h = c.handle;
		tc_gen_frame(in, 64, 48, 0, 3);
		memset(&f, 0, sizeof f); memset(&s, 0, sizeof s);
		f.version = s.version = XVID_VERSION;
		f.bitstream = stream; f.length = sizeof stream;
		f.type = XVID_TYPE_IVOP; f.quant = 12;
		f.vop_flags = XVID_VOP_HALFPEL;
		tc_set_image(&f.input, in, 64, 48);
		/* without TAQ the first call emits immediately (no two-frame wait) */
		TASK_CHECK(xvid_encore(h, XVID_ENC_ENCODE, &f, &s) > 0);
		TASK_CHECK(xvid_temporal_aq_get(h, &st, NULL, NULL, 0) == 1);
		TASK_CHECK(st.mb_count == 12 && st.frame_index == -1 &&
		           st.accepted == 0 && st.encoded == 0 && st.pending == 0);
		TASK_CHECK(xvid_temporal_aq_get(h, &st, u, q, 12) == 1);
		for (i = 0; i < 12; ++i) { TASK_CHECK(u[i] == 0.0); TASK_CHECK(q[i] == 0); }
		xvid_encore(h, XVID_ENC_DESTROY, NULL, NULL);
	}
	return 0;
}

/* =========================================================================
 * registration
 * =======================================================================*/

const struct task_case task_cases[] = {
	{ "transport", "dense_t_matches_sparse_transport", case_transport_dense_vs_sparse },
	{ "transport", "negative_halfpel_cross_mb",        case_transport_negative_cross_mb },
	{ "transport", "picture_edge_clamping",            case_transport_edge_clamp },
	{ "transport", "match_tiebreak_and_rho_boundary",  case_transport_match_tie_and_rho },

	{ "projection", "exhaustive_dfs_chain_optimum",    case_projection_exhaustive_small },
	{ "projection", "rounding_trap_material",          case_projection_rounding_trap },
	{ "projection", "lexicographic_tie_break",        case_projection_lex_tie },
	{ "projection", "target_formula_and_clamp",       case_projection_targets },

	{ "pipeline", "three_frame_window_oracle_12",     case_pipeline_window_oracle },
	{ "pipeline", "short_tail_1_and_2_frames",        case_pipeline_short_tail },
	{ "pipeline", "continuous_i_12_frames",           case_pipeline_continuous_i },
	{ "pipeline", "interleaved_two_instances",        case_pipeline_interleaved },
	{ "pipeline", "invalid_combinations_and_query",   case_pipeline_invalid_and_query },
};

const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
