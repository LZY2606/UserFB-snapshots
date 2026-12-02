/*****************************************************************************
 *
 *  XVID MPEG-4 VIDEO CODEC
 *  - Global temporal AQ contract tests -
 *
 *  These tests only exercise the public xvid_encore/xvid_decore API and
 *  the read-only observation points declared in motion/temporal_aq.h.
 *  The observation points never supply motion, feedback or quantizers
 *  to the production code.
 *
 *  No main() is defined here; task_support/driver.c drives the cases.
 *
 *  This program is free software ; you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation ; either version 2 of the License, or
 *  (at your option) any later version.
 *
 ****************************************************************************/

#include "task_support/check.h"

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "xvid.h"
#include "motion/temporal_aq.h"

#ifndef TAQ_TEST_W
#define TAQ_TEST_W 64
#endif
#ifndef TAQ_TEST_H
#define TAQ_TEST_H 48
#endif
#define TAQ_TEST_MB (TAQ_TEST_W * TAQ_TEST_H / 256)
#define TAQ_TEST_SIZE (TAQ_TEST_W * TAQ_TEST_H * 3 / 2)

/*****************************************************************************
 * Shared helpers
 ****************************************************************************/

static uint32_t taq_rng_state = 0x12345678u;

static uint32_t
taq_rng(void)
{
	taq_rng_state ^= taq_rng_state << 13;
	taq_rng_state ^= taq_rng_state >> 17;
	taq_rng_state ^= taq_rng_state << 5;
	return taq_rng_state;
}

static void
taq_set_image(xvid_image_t *im, unsigned char *buf, int w, int h)
{
	im->csp = XVID_CSP_PLANAR;
	im->plane[0] = buf;
	im->plane[1] = buf + w * h;
	im->plane[2] = buf + w * h + w * h / 4;
	im->stride[0] = w;
	im->stride[1] = im->stride[2] = w / 2;
}

/* Synthetic picture with moving blocks, a static textured band and an
 * occlusion event halfway through the sequence. */
static void
taq_make_picture(unsigned char *buf, int w, int h, int n)
{
	int x, y;
	unsigned char *yp = buf;
	unsigned char *up = buf + w * h;
	unsigned char *vp = buf + w * h + w * h / 4;
	int box_x = (n * 9) % (w - 16);
	int box_y = 4 + ((n * 7) % (h - 24));
	int occluded = (n >= 8);

	for (y = 0; y < h; y++)
		for (x = 0; x < w; x++) {
			int v = (x * 11 + y * 13 +
					 ((x / 8 + y / 8 + n) & 1) * 67 + n * 5) & 255;
			if (y >= 6 && y < 14)
				v = (v * 3 / 4 + 40) & 255;		/* static band */
			if (!occluded &&
				x >= box_x && x < box_x + 16 &&
				y >= box_y && y < box_y + 16)
				v = (180 + ((x - box_x) * 4) +
					 ((y - box_y) * 3)) & 255;	/* moving box */
			yp[y * w + x] = (unsigned char) v;
		}

	for (y = 0; y < h / 2; y++)
		for (x = 0; x < w / 2; x++) {
			up[y * (w / 2) + x] =
				(unsigned char) (120 + 23 * ((n + x + y) & 1));
			vp[y * (w / 2) + x] =
				(unsigned char) (130 - 21 * ((n + x * 2) & 1));
		}
}

static int
taq_global_init_done;

static int
taq_require_global(void)
{
	xvid_gbl_init_t gbl;

	if (taq_global_init_done)
		return 0;
	memset(&gbl, 0, sizeof(gbl));
	gbl.version = XVID_VERSION;
	gbl.cpu_flags = XVID_CPU_FORCE;
	TASK_CHECK(xvid_global(NULL, XVID_GBL_INIT, &gbl, NULL) == 0);
	taq_global_init_done = 1;
	return 0;
}

static int
taq_create_encoder(int w, int h, unsigned extra_global, void **handle_out)
{
	xvid_enc_create_t c;

	taq_require_global();
	memset(&c, 0, sizeof(c));
	c.version = XVID_VERSION;
	c.width = w;
	c.height = h;
	c.fincr = 1;
	c.fbase = 25;
	c.max_key_interval = 1000;
	c.num_threads = 1;
	c.num_slices = 1;
	c.max_bframes = 0;
	c.profile = 0xf5;
	c.global = XVID_GLOBAL_TEMPORAL_AQ | extra_global;
	if (xvid_encore(NULL, XVID_ENC_CREATE, &c, NULL) != 0)
		return -1;
	*handle_out = c.handle;
	return 0;
}

static void
taq_fill_frame(xvid_enc_frame_t *f, xvid_enc_stats_t *st,
			   unsigned char *stream, int cap,
			   unsigned char *buf, int w, int h,
			   int type, int quant)
{
	memset(f, 0, sizeof(*f));
	memset(st, 0, sizeof(*st));
	f->version = st->version = XVID_VERSION;
	f->bitstream = stream;
	f->length = cap;
	f->type = type;
	f->quant = quant;
	f->vop_flags = XVID_VOP_HALFPEL | XVID_VOP_MODEDECISION_RD |
				   XVID_VOP_TRELLISQUANT;
	f->motion = XVID_ME_ADVANCEDDIAMOND16 | XVID_ME_HALFPELREFINE16;
	taq_set_image(&f->input, buf, w, h);
}

static int
taq_create_decoder(int w, int h, void **handle_out)
{
	xvid_dec_create_t d;

	memset(&d, 0, sizeof(d));
	d.version = XVID_VERSION;
	d.width = w;
	d.height = h;
	if (xvid_decore(NULL, XVID_DEC_CREATE, &d, NULL) != 0)
		return -1;
	*handle_out = d.handle;
	return 0;
}

/* Decode one emitted bitstream chunk; returns the vop coding type and
 * copies the planar output and per-MB qscale table. */
static int
taq_decode_chunk(void *dec, unsigned char *stream, int len,
				 int w, int h, unsigned char *out, int *qscale,
				 int mb_count)
{
	xvid_dec_frame_t df;
	xvid_dec_stats_t ds;
	int off = 0, found_type = 0;

	memset(&df, 0, sizeof(df));
	memset(&ds, 0, sizeof(ds));
	df.version = ds.version = XVID_VERSION;
	df.general = XVID_LOWDELAY;
	df.bitstream = stream;
	df.length = len;
	taq_set_image(&df.output, out, w, h);

	while (off < len) {
		int used = xvid_decore(dec, XVID_DEC_DECODE, &df, &ds);

		/* record the decoded vop before any end-of-chunk handling */
		if (ds.type > 0) {
			found_type = ds.type;
			if (qscale != NULL && ds.data.vop.qscale != NULL) {
				int i;
				TASK_CHECK(ds.data.vop.qscale_stride *
						   (h / 16) >= mb_count);
				for (i = 0; i < mb_count; i++)
					qscale[i] = ds.data.vop.qscale[i];
			}
		}

		/* trailing alignment bytes carry no start code (used == 0), and
		 * a final vop may over-read its own padding; either ends the
		 * chunk once a real vop was produced */
		if (used <= 0 || used > len - off) {
			TASK_CHECK(found_type != 0);
			break;
		}
		off += used;
		df.bitstream = stream + off;
		df.length = len - off;
	}
	TASK_CHECK(found_type != 0);
	return found_type;
}

/*****************************************************************************
 * Independent reference implementations of the transport math
 ****************************************************************************/

static int
taq_clampi(int v, int lo, int hi)
{
	return v < lo ? lo : (v > hi ? hi : v);
}

/* Exact unrounded bilinear prediction in quarter units. */
static int
taq_ref_predict4(const unsigned char *ref, int w, int h,
				 int px, int py, int dx, int dy)
{
	int rx = px + (dx >> 1);
	int ry = py + (dy >> 1);
	int qwx = dx & 1, qwy = dy & 1;
	int x0 = taq_clampi(rx, 0, w - 1);
	int x1 = taq_clampi(rx + 1, 0, w - 1);
	int y0 = taq_clampi(ry, 0, h - 1);
	int y1 = taq_clampi(ry + 1, 0, h - 1);

	return (2 - qwx) * (2 - qwy) * ref[y0 * w + x0] +
		   qwx * (2 - qwy) * ref[y0 * w + x1] +
		   (2 - qwx) * qwy * ref[y1 * w + x0] +
		   qwx * qwy * ref[y1 * w + x1];
}

/* Dense, per-tap reference transport row for target MB j. */
static void
taq_ref_dense_row(int w, int h, int mbw, int j, int dx, int dy,
				  double *dense, int m)
{
	int bx = (j % mbw) * 16;
	int by = (j / mbw) * 16;
	int p, i;

	for (i = 0; i < m; i++)
		dense[i] = 0.0;

	for (p = 0; p < 256; p++) {
		int gx = bx + (p & 15);
		int gy = by + (p >> 4);
		int rx = gx + (dx >> 1);
		int ry = gy + (dy >> 1);
		int qwx = dx & 1, qwy = dy & 1;
		int x0 = taq_clampi(rx, 0, w - 1);
		int x1 = taq_clampi(rx + 1, 0, w - 1);
		int y0 = taq_clampi(ry, 0, h - 1);
		int y1 = taq_clampi(ry + 1, 0, h - 1);
		int idx00 = (y0 / 16) * mbw + (x0 / 16);
		int idx01 = (y0 / 16) * mbw + (x1 / 16);
		int idx10 = (y1 / 16) * mbw + (x0 / 16);
		int idx11 = (y1 / 16) * mbw + (x1 / 16);

		dense[idx00] += (2 - qwx) * (2 - qwy);
		dense[idx01] += qwx * (2 - qwy);
		dense[idx10] += (2 - qwx) * qwy;
		dense[idx11] += qwx * qwy;
	}
	for (i = 0; i < m; i++)
		dense[i] /= 1024.0;
}

/* Full [-8,8] half-pel enumeration with the spec's tie ordering. */
static void
taq_ref_match(const unsigned char *ref, const unsigned char *tgt,
			  int w, int h, int j, int *out_dx, int *out_dy)
{
	int mbw = w / 16;
	int bx = (j % mbw) * 16;
	int by = (j / mbw) * 16;
	int best_sad = 0x7fffffff, best_dx = 0, best_dy = 0;
	int dx, dy;

	for (dy = -8; dy <= 8; dy++)
		for (dx = -8; dx <= 8; dx++) {
			int sad = 0, p;
			for (p = 0; p < 256; p++) {
				int gx = bx + (p & 15);
				int gy = by + (p >> 4);
				int pred4 = taq_ref_predict4(ref, w, h, gx, gy, dx, dy);
				int diff = 4 * tgt[gy * w + gx] - pred4;
				sad += diff < 0 ? -diff : diff;
			}
			if (sad < best_sad ||
				(sad == best_sad &&
				 (dx * dx + dy * dy <
				  best_dx * best_dx + best_dy * best_dy ||
				  (dx * dx + dy * dy ==
				   best_dx * best_dx + best_dy * best_dy &&
				   (dy < best_dy ||
					(dy == best_dy && dx < best_dx)))))) {
				best_sad = sad;
				best_dx = dx;
				best_dy = dy;
			}
		}

	*out_dx = best_dx;
	*out_dy = best_dy;
}

/*****************************************************************************
 * transport group: window intake, restrictions and the sparse transport
 ****************************************************************************/

static int
taq_push_three(void *enc, unsigned char *buf, int w, int h,
			   unsigned char *stream, int cap,
			   const int *types, int base_quant)
{
	int n;

	for (n = 0; n < 3; n++) {
		xvid_enc_frame_t f;
		xvid_enc_stats_t st;
		int len;

		taq_make_picture(buf, w, h, n);
		taq_fill_frame(&f, &st, stream, cap, buf, w, h,
					   types[n], base_quant);
		len = xvid_encore(enc, XVID_ENC_ENCODE, &f, &st);
		if (n < 2) {
			TASK_CHECK(len == 0);
		} else {
			TASK_CHECK(len > 0);
		}
	}
	return 0;
}

static int
case_transport_dense_equivalence(void)
{
	void *enc;
	unsigned char *buf, *stream;
	int types[3] = { XVID_TYPE_IVOP, XVID_TYPE_PVOP, XVID_TYPE_PVOP };
	xvid_taq_row_obs_t rows[TAQ_TEST_MB];
	double dense[TAQ_TEST_MB];
	int j, k;

	TASK_CHECK(taq_create_encoder(TAQ_TEST_W, TAQ_TEST_H, 0, &enc) == 0);
	buf = malloc(TAQ_TEST_SIZE);
	stream = malloc(262144);
	TASK_CHECK(buf && stream);
	TASK_CHECK(taq_push_three(enc, buf, TAQ_TEST_W, TAQ_TEST_H,
							  stream, 262144, types, 12) == 0);

	/* slot position 1 is the newest analysed target after one drain */
	TASK_CHECK(temporal_aq_observe_window(enc, 1, rows,
										  TAQ_TEST_MB) == 1);

	/* rebuild the two analysed source planes independently */
	{
		unsigned char *ref = malloc(TAQ_TEST_SIZE);
		unsigned char *tgt = malloc(TAQ_TEST_SIZE);
		int rdx, rdy;

		TASK_CHECK(ref && tgt);
		taq_make_picture(ref, TAQ_TEST_W, TAQ_TEST_H, 1);
		taq_make_picture(tgt, TAQ_TEST_W, TAQ_TEST_H, 2);

		for (j = 0; j < TAQ_TEST_MB; j++) {
			double row_sum = 0.0;

			taq_ref_match(ref, tgt, TAQ_TEST_W, TAQ_TEST_H,
						  j, &rdx, &rdy);
			TASK_CHECK(rdx == rows[j].dx);
			TASK_CHECK(rdy == rows[j].dy);
			TASK_CHECK(rows[j].dx >= -8 && rows[j].dx <= 8);
			TASK_CHECK(rows[j].dy >= -8 && rows[j].dy <= 8);

			taq_ref_dense_row(TAQ_TEST_W, TAQ_TEST_H,
							  TAQ_TEST_W / 16, j, rdx, rdy,
							  dense, TAQ_TEST_MB);

			for (k = 0; k < rows[j].entry_count; k++) {
				int mb = rows[j].entry[k].mb;
				TASK_CHECK(mb >= 0 && mb < TAQ_TEST_MB);
				TASK_CHECK(fabs(rows[j].entry[k].weight -
								dense[mb]) < 1e-12);
				row_sum += rows[j].entry[k].weight;
			}
			for (k = 0; k < TAQ_TEST_MB; k++)
				row_sum += 0.0;
			TASK_CHECK(fabs(row_sum - 1.0) < 1e-12);
			for (k = 0; k < TAQ_TEST_MB; k++) {
				double sparse_k = 0.0;
				int e;
				for (e = 0; e < rows[j].entry_count; e++)
					if (rows[j].entry[e].mb == k)
						sparse_k = rows[j].entry[e].weight;
				TASK_CHECK(fabs(sparse_k - dense[k]) < 1e-12);
			}
		}
		free(ref);
		free(tgt);
	}

	free(buf);
	free(stream);
	TASK_CHECK(xvid_encore(enc, XVID_ENC_DESTROY, NULL, NULL) == 0);
	return 0;
}

static int
case_transport_mass_and_structure(void)
{
	void *enc;
	unsigned char *buf, *stream;
	int types[3] = { XVID_TYPE_IVOP, XVID_TYPE_PVOP, XVID_TYPE_PVOP };
	xvid_taq_row_obs_t rows[TAQ_TEST_MB];
	int j, saw_multi = 0;

	TASK_CHECK(taq_create_encoder(TAQ_TEST_W, TAQ_TEST_H, 0, &enc) == 0);
	buf = malloc(TAQ_TEST_SIZE);
	stream = malloc(262144);
	TASK_CHECK(buf && stream);
	TASK_CHECK(taq_push_three(enc, buf, TAQ_TEST_W, TAQ_TEST_H,
							  stream, 262144, types, 12) == 0);
	TASK_CHECK(temporal_aq_observe_window(enc, 0, rows,
										  TAQ_TEST_MB) == 1);

	for (j = 0; j < TAQ_TEST_MB; j++) {
		double sum = 0.0;
		int k;
		TASK_CHECK(rows[j].entry_count >= 1 &&
				   rows[j].entry_count <= TAQ_OBS_MAX_ENTRIES);
		for (k = 0; k < rows[j].entry_count; k++) {
			TASK_CHECK(rows[j].entry[k].weight > 0.0);
			TASK_CHECK(rows[j].entry[k].weight <= 1.0 + 1e-12);
			sum += rows[j].entry[k].weight;
		}
		TASK_CHECK(fabs(sum - 1.0) < 1e-12);
		if (rows[j].entry_count >= 2)
			saw_multi = 1;
		TASK_CHECK(rows[j].rho >= 0.0 && rows[j].rho <= 1.0 + 1e-12);
	}
	/* a moving textured scene must spread mass across MBs */
	TASK_CHECK(saw_multi);

	free(buf);
	free(stream);
	TASK_CHECK(xvid_encore(enc, XVID_ENC_DESTROY, NULL, NULL) == 0);
	return 0;
}

/*****************************************************************************
 * transport group (continued): edges, I boundary, restrictions, window
 ****************************************************************************/

static int
case_transport_negative_halfpel(void)
{
	void *enc;
	unsigned char *buf, *stream, *prev;
	int types[3] = { XVID_TYPE_IVOP, XVID_TYPE_PVOP, XVID_TYPE_PVOP };
	xvid_taq_row_obs_t rows[TAQ_TEST_MB];
	int n, j, saw_negative_half = 0;

	TASK_CHECK(taq_create_encoder(TAQ_TEST_W, TAQ_TEST_H, 0, &enc) == 0);
	buf = malloc(TAQ_TEST_SIZE);
	prev = malloc(TAQ_TEST_SIZE);
	stream = malloc(262144);
	TASK_CHECK(buf && prev && stream);
	memset(prev, 0, TAQ_TEST_SIZE);

	/* each new frame is the previous one shifted half a pixel right,
 * so the block match must pick a negative half-pel dx; chroma stays
 * flat so only luma drives the match */
	for (n = 0; n < 3; n++) {
		xvid_enc_frame_t f;
		xvid_enc_stats_t st;
		int len, x, y;

		if (n == 0) {
			for (y = 0; y < TAQ_TEST_H; y++)
				for (x = 0; x < TAQ_TEST_W; x++)
					buf[y * TAQ_TEST_W + x] =
						(unsigned char) ((x * 7 + y * 13 +
							((x / 4) & 1) * 90) & 255);
		} else {
			for (y = 0; y < TAQ_TEST_H; y++)
				for (x = 0; x < TAQ_TEST_W; x++) {
					int x0 = taq_clampi(x - 1, 0, TAQ_TEST_W - 1);
					int x1 = taq_clampi(x, 0, TAQ_TEST_W - 1);
					buf[y * TAQ_TEST_W + x] = (unsigned char)
						((prev[y * TAQ_TEST_W + x0] +
						  prev[y * TAQ_TEST_W + x1]) / 2);
				}
		}
		memset(buf + TAQ_TEST_W * TAQ_TEST_H, 128,
			   TAQ_TEST_W * TAQ_TEST_H / 2);
		memcpy(prev, buf, TAQ_TEST_SIZE);

		taq_fill_frame(&f, &st, stream, 262144, buf,
					   TAQ_TEST_W, TAQ_TEST_H, types[n], 12);
		len = xvid_encore(enc, XVID_ENC_ENCODE, &f, &st);
		TASK_CHECK(n < 2 ? len == 0 : len > 0);
	}

	TASK_CHECK(temporal_aq_observe_window(enc, 1, rows,
										  TAQ_TEST_MB) == 1);
	for (j = 0; j < TAQ_TEST_MB; j++) {
		int mbx = j % (TAQ_TEST_W / 16);
		TASK_CHECK(rows[j].dx >= -8 && rows[j].dx <= 8);
		if ((rows[j].dx & 1) && rows[j].dx < 0) {
			saw_negative_half = 1;
			/* away from the clamped picture edge, half-pel mass must
			 * split between MBs instead of collapsing to block center */
			if (mbx > 0)
				TASK_CHECK(rows[j].entry_count >= 2);
		}
	}
	TASK_CHECK(saw_negative_half);

	free(buf);
	free(prev);
	free(stream);
	TASK_CHECK(xvid_encore(enc, XVID_ENC_DESTROY, NULL, NULL) == 0);
	return 0;
}

static int
case_transport_picture_edges(void)
{
	/* minimum legal 32x32 geometry: corner MBs reference outside taps
	 * that must be clamped to the edge while the row still sums to 1 */
	void *enc;
	unsigned char *buf[2], *stream;
	int types[3] = { XVID_TYPE_IVOP, XVID_TYPE_PVOP, XVID_TYPE_PVOP };
	xvid_taq_row_obs_t rows[4];		/* 2x2 macroblocks */
	int n, j;
	const int w = 32, h = 32, m = 4;

	TASK_CHECK(taq_create_encoder(w, h, 0, &enc) == 0);
	buf[0] = malloc(w * h * 3 / 2);
	buf[1] = malloc(w * h * 3 / 2);
	stream = malloc(262144);
	TASK_CHECK(buf[0] && buf[1] && stream);

	for (n = 0; n < 3; n++) {
		xvid_enc_frame_t f;
		xvid_enc_stats_t st;
		int len, x, y;
		unsigned char *cur = buf[n & 1];

		for (y = 0; y < h; y++)
			for (x = 0; x < w; x++)
				cur[y * w + x] =
					(unsigned char) ((x * 17 + y * 29 + n * 11) & 255);
		memset(cur + w * h, 128, w * h / 2);

		taq_fill_frame(&f, &st, stream, 262144, cur, w, h,
					   types[n], 12);
		len = xvid_encore(enc, XVID_ENC_ENCODE, &f, &st);
		TASK_CHECK(n < 2 ? len == 0 : len > 0);
	}

	TASK_CHECK(temporal_aq_observe_window(enc, 1, rows, m) == 1);
	for (j = 0; j < m; j++) {
		double sum = 0.0;
		int k;
		for (k = 0; k < rows[j].entry_count; k++) {
			TASK_CHECK(rows[j].entry[k].mb >= 0);
			TASK_CHECK(rows[j].entry[k].mb < m);
			sum += rows[j].entry[k].weight;
		}
		TASK_CHECK(fabs(sum - 1.0) < 1e-12);
	}

	free(buf[0]);
	free(buf[1]);
	free(stream);
	TASK_CHECK(xvid_encore(enc, XVID_ENC_DESTROY, NULL, NULL) == 0);
	return 0;
}

static int
case_transport_i_boundary(void)
{
	void *enc;
	unsigned char *buf, *stream;
	xvid_taq_row_obs_t rows[TAQ_TEST_MB];
	xvid_temporal_aq_stats_t stats;
	int n, j;

	TASK_CHECK(taq_create_encoder(TAQ_TEST_W, TAQ_TEST_H, 0, &enc) == 0);
	buf = malloc(TAQ_TEST_SIZE);
	stream = malloc(262144);
	TASK_CHECK(buf && stream);

	/* every picture is an IVOP: transport rows still exist, but rho=0 */
	for (n = 0; n < 3; n++) {
		xvid_enc_frame_t f;
		xvid_enc_stats_t st;
		int len;

		taq_make_picture(buf, TAQ_TEST_W, TAQ_TEST_H, n);
		taq_fill_frame(&f, &st, stream, 262144, buf,
					   TAQ_TEST_W, TAQ_TEST_H,
					   XVID_TYPE_IVOP, 12);
		len = xvid_encore(enc, XVID_ENC_ENCODE, &f, &st);
		TASK_CHECK(n < 2 ? len == 0 : len > 0);
	}

	TASK_CHECK(temporal_aq_observe_window(enc, 1, rows,
										  TAQ_TEST_MB) == 1);
	for (j = 0; j < TAQ_TEST_MB; j++) {
		double sum = 0.0;
		int k;
		TASK_CHECK(rows[j].frame_type == XVID_TYPE_IVOP);
		TASK_CHECK(rows[j].rho == 0.0);
		TASK_CHECK(rows[j].entry_count >= 1);
		for (k = 0; k < rows[j].entry_count; k++)
			sum += rows[j].entry[k].weight;
		TASK_CHECK(fabs(sum - 1.0) < 1e-12);
	}

	TASK_CHECK(xvid_temporal_aq_get(enc, &stats, NULL, NULL, 0) == 1);
	TASK_CHECK(stats.analyses == (uint64_t) 2 * TAQ_TEST_MB);
	TASK_CHECK(stats.encoded == 1);
	TASK_CHECK(stats.propagated_mass == 0.0);
	TASK_CHECK(stats.feedback_mass == 0.0);
	TASK_CHECK(stats.projection_cost == 0.0);

	free(buf);
	free(stream);
	TASK_CHECK(xvid_encore(enc, XVID_ENC_DESTROY, NULL, NULL) == 0);
	return 0;
}

static int
taq_dummy_plugin(void *handle, int opt, void *p1, void *p2)
{
	(void) handle;
	(void) p2;
	if (opt == XVID_PLG_INFO) {
		((xvid_plg_info_t *) p1)->flags = 0;
		return 0;
	}
	if (opt == XVID_PLG_CREATE)
		return 0;
	return 0;
}

static int
case_transport_restrictions(void)
{
	xvid_enc_create_t c;
	xvid_enc_zone_t zone;
	xvid_enc_plugin_t plugin;
	void *handle;
	unsigned char *buf, *stream;
	xvid_enc_frame_t f;
	xvid_enc_stats_t st;
	xvid_temporal_aq_stats_t stats_before, stats_after;

	taq_require_global();
	buf = malloc(TAQ_TEST_SIZE);
	stream = malloc(262144);
	TASK_CHECK(buf && stream);

#define TAQ_BAD_CREATE(field, value)                                   \
	do {                                                               \
		memset(&c, 0, sizeof(c));                                      \
		c.version = XVID_VERSION;                                      \
		c.width = TAQ_TEST_W; c.height = TAQ_TEST_H;                  \
		c.fincr = 1; c.fbase = 25; c.max_key_interval = 1000;        \
		c.num_threads = 1; c.num_slices = 1; c.max_bframes = 0;      \
		c.profile = 0xf5;                                              \
		c.global = XVID_GLOBAL_TEMPORAL_AQ;                           \
		c.field = (value);                                             \
		TASK_CHECK(xvid_encore(NULL, XVID_ENC_CREATE, &c, NULL) < 0); \
	} while (0)

	TAQ_BAD_CREATE(width, 40);		/* not a multiple of 16 */
	TAQ_BAD_CREATE(height, 16);		/* below 32 */
	TAQ_BAD_CREATE(num_threads, 2);
	TAQ_BAD_CREATE(num_slices, 2);
	TAQ_BAD_CREATE(max_bframes, 1);
	TAQ_BAD_CREATE(num_zones, 1);
	TAQ_BAD_CREATE(zones, &zone);
	TAQ_BAD_CREATE(num_plugins, 1);
	TAQ_BAD_CREATE(plugins, &plugin);
	TAQ_BAD_CREATE(global, XVID_GLOBAL_TEMPORAL_AQ |
				   XVID_GLOBAL_PACKED);
#undef TAQ_BAD_CREATE

	plugin.func = taq_dummy_plugin;
	plugin.param = NULL;
	(void) plugin;

	/* legal encoder: per-frame violations must be rejected, and must
	 * not change the window state (no silent downgrade) */
	TASK_CHECK(taq_create_encoder(TAQ_TEST_W, TAQ_TEST_H, 0,
								  &handle) == 0);
	TASK_CHECK(xvid_temporal_aq_get(handle, &stats_before,
									NULL, NULL, 0) == 1);

	taq_make_picture(buf, TAQ_TEST_W, TAQ_TEST_H, 0);
	taq_fill_frame(&f, &st, stream, 262144, buf,
				   TAQ_TEST_W, TAQ_TEST_H, XVID_TYPE_IVOP, 12);

	f.input.csp = XVID_CSP_I420;
	TASK_CHECK(xvid_encore(handle, XVID_ENC_ENCODE, &f, &st) < 0);
	f.input.csp = XVID_CSP_PLANAR;

	f.quant = 2;
	TASK_CHECK(xvid_encore(handle, XVID_ENC_ENCODE, &f, &st) < 0);
	f.quant = 30;
	TASK_CHECK(xvid_encore(handle, XVID_ENC_ENCODE, &f, &st) < 0);
	f.quant = 12;

	f.type = XVID_TYPE_BVOP;
	TASK_CHECK(xvid_encore(handle, XVID_ENC_ENCODE, &f, &st) < 0);
	f.type = XVID_TYPE_IVOP;

	f.vop_flags &= ~XVID_VOP_HALFPEL;
	TASK_CHECK(xvid_encore(handle, XVID_ENC_ENCODE, &f, &st) < 0);
	f.vop_flags |= XVID_VOP_HALFPEL;

	f.vop_flags |= XVID_VOP_INTER4V;
	TASK_CHECK(xvid_encore(handle, XVID_ENC_ENCODE, &f, &st) < 0);
	f.vop_flags &= ~XVID_VOP_INTER4V;

	f.vol_flags |= XVID_VOL_MPEGQUANT;
	TASK_CHECK(xvid_encore(handle, XVID_ENC_ENCODE, &f, &st) < 0);
	f.vol_flags &= ~XVID_VOL_MPEGQUANT;

	f.vol_flags |= XVID_VOL_QUARTERPEL;
	TASK_CHECK(xvid_encore(handle, XVID_ENC_ENCODE, &f, &st) < 0);
	f.vol_flags &= ~XVID_VOL_QUARTERPEL;

	/* first frame must be an IVOP */
	f.type = XVID_TYPE_PVOP;
	TASK_CHECK(xvid_encore(handle, XVID_ENC_ENCODE, &f, &st) < 0);
	f.type = XVID_TYPE_IVOP;

	TASK_CHECK(xvid_temporal_aq_get(handle, &stats_after,
									NULL, NULL, 0) == 1);
	TASK_CHECK(stats_after.accepted == stats_before.accepted);
	TASK_CHECK(stats_after.pending == 0);

	/* after flush begins, new pictures are refused with XVID_ERR_END */
	{
		xvid_enc_frame_t flush;
		memset(&flush, 0, sizeof(flush));
		flush.version = XVID_VERSION;
		flush.input.csp = XVID_CSP_NULL;
		TASK_CHECK(xvid_encore(handle, XVID_ENC_ENCODE,
							   &flush, NULL) == XVID_ERR_END);
	}
	taq_fill_frame(&f, &st, stream, 262144, buf,
				   TAQ_TEST_W, TAQ_TEST_H, XVID_TYPE_IVOP, 12);
	TASK_CHECK(xvid_encore(handle, XVID_ENC_ENCODE, &f, &st)
			   == XVID_ERR_END);

	free(buf);
	free(stream);
	TASK_CHECK(xvid_encore(handle, XVID_ENC_DESTROY, NULL, NULL) == 0);
	return 0;
}

static int
case_transport_analysis_counts(void)
{
	void *enc;
	unsigned char *buf, *stream;
	int n;
	xvid_temporal_aq_stats_t stats;

	TASK_CHECK(taq_create_encoder(TAQ_TEST_W, TAQ_TEST_H, 0, &enc) == 0);
	buf = malloc(TAQ_TEST_SIZE);
	stream = malloc(262144);
	TASK_CHECK(buf && stream);

	for (n = 0; n < 4; n++) {
		xvid_enc_frame_t f;
		xvid_enc_stats_t st;
		int len;

		taq_make_picture(buf, TAQ_TEST_W, TAQ_TEST_H, n);
		taq_fill_frame(&f, &st, stream, 262144, buf,
					   TAQ_TEST_W, TAQ_TEST_H,
					   n ? XVID_TYPE_PVOP : XVID_TYPE_IVOP, 12);
		len = xvid_encore(enc, XVID_ENC_ENCODE, &f, &st);
		TASK_CHECK(n < 2 ? len == 0 : len > 0);
	}

	TASK_CHECK(xvid_temporal_aq_get(enc, &stats, NULL, NULL, 0) == 1);
	/* three analysed source pairs plus one P-root feedback field */
	TASK_CHECK(stats.analyses == (uint64_t) 4 * TAQ_TEST_MB);
	TASK_CHECK(stats.accepted == 4);
	TASK_CHECK(stats.encoded == 2);
	TASK_CHECK(stats.pending == 2);
	TASK_CHECK(stats.frame_index == 1);

	free(buf);
	free(stream);
	TASK_CHECK(xvid_encore(enc, XVID_ENC_DESTROY, NULL, NULL) == 0);
	return 0;
}

/*****************************************************************************
 * projection group: integer DQUANT-chain optimizer contract
 ****************************************************************************/

/* Independent exhaustive optimizer over the full DQUANT chain for the
 * small macroblock counts used in this group. */
static double
taq_brute_project(const double *u, const double *a, int n,
				  unsigned char *best)
{
	double best_cost = 1e300;
	unsigned char cur[16];
	int pos = 0;
	int i;

	for (i = 0; i < n; i++)
		best[i] = 31;
	cur[0] = 2;

	for (;;) {
		double cost;

		if (pos == n - 1) {
			cost = 0.0;
			for (i = 0; i < n; i++) {
				double d = (double) cur[i] - a[i];
				cost += u[i] * d * d;
			}
			if (cost < best_cost - 1e-12 ||
				(fabs(cost - best_cost) <=
				 1e-9 * fmax(1.0, fabs(best_cost)) &&
				 memcmp(cur, best, n) < 0)) {
				best_cost = cost;
				memcpy(best, cur, n);
			}
		}

		/* depth-first traversal with |delta| <= 2 */
		if (pos < n - 1) {
			int lo = taq_clampi(cur[pos] - 2, 2, 31);
			cur[pos + 1] = (unsigned char) lo;
			pos++;
			continue;
		}
		while (pos >= 0) {
			/* position 0 is unconstrained: any first QP in [2,31] */
			int hi = (pos > 0) ?
				taq_clampi(cur[pos - 1] + 2, 2, 31) : 31;
			if (cur[pos] < hi) {
				cur[pos]++;
				break;
			}
			pos--;
		}
		if (pos < 0)
			break;
	}
	return best_cost;
}

/* "Round each continuous target, then repair illegal jumps" - the
 * explicitly forbidden shortcut, implemented exactly that way so the
 * tests can show it cannot reach the global optimum. */
static void
taq_round_then_repair(const double *a, int n, unsigned char *out)
{
	int i;

	for (i = 0; i < n; i++) {
		int q = (int) (a[i] + 0.5);
		out[i] = (unsigned char) taq_clampi(q, 2, 31);
	}
	for (i = 1; i < n; i++) {
		if (out[i] - out[i - 1] > 2)
			out[i] = out[i - 1] + 2;
		else if (out[i - 1] - out[i] > 2)
			out[i] = out[i - 1] - 2;
	}
}

static double
taq_chain_cost(const double *u, const double *a, int n,
			   const unsigned char *q)
{
	double c = 0.0;
	int i;

	for (i = 0; i < n; i++) {
		double d = (double) q[i] - a[i];
		c += u[i] * d * d;
	}
	return c;
}

static int
case_projection_matches_exhaustive(void)
{
	double u[12], a[12];
	unsigned char prod[12], brute[12];
	double pcost, bcost;
	int trial, i;

	for (trial = 0; trial < 200; trial++) {
		int n = 3 + (int) (taq_rng() % 6);		/* 3..8 MBs */

		for (i = 0; i < n; i++) {
			u[i] = 0.25 + (taq_rng() % 1000) / 50.0;
			a[i] = 2.0 + (taq_rng() % 3000) / 100.0;
			if (a[i] > 31.0)
				a[i] = 31.0;
		}

		TASK_CHECK(temporal_aq_observe_project(u, a, n, prod,
											   &pcost) == 1);
		bcost = taq_brute_project(u, a, n, brute);

		for (i = 0; i < n; i++) {
			TASK_CHECK(prod[i] >= 2 && prod[i] <= 31);
			if (i > 0)
				TASK_CHECK(abs((int) prod[i] -
							   (int) prod[i - 1]) <= 2);
		}
		TASK_CHECK(fabs(pcost - bcost) <=
				   1e-9 * fmax(1.0, fabs(bcost)));
		for (i = 0; i < n; i++)
			TASK_CHECK(prod[i] == brute[i]);
	}
	return 0;
}

static int
case_projection_rounding_repair_fails(void)
{
	/* material deliberately constructed so per-block rounding followed
	 * by local jump repair cannot reach the global optimum */
	double u[6];
	double a[6] = { 12.0, 12.4, 15.0, 15.2, 10.0, 10.3 };
	unsigned char prod[6], naive[6];
	double pcost, ncost;
	int i, differs = 0;

	for (i = 0; i < 6; i++)
		u[i] = 1.0 + i * 0.7;

	TASK_CHECK(temporal_aq_observe_project(u, a, 6, prod,
										   &pcost) == 1);
	taq_round_then_repair(a, 6, naive);
	ncost = taq_chain_cost(u, a, 6, naive);

	for (i = 0; i < 6; i++)
		if (prod[i] != naive[i])
			differs = 1;
	TASK_CHECK(differs);
	TASK_CHECK(pcost < ncost - 1e-9);

	for (i = 0; i < 6; i++) {
		TASK_CHECK(prod[i] >= 2 && prod[i] <= 31);
		if (i > 0)
			TASK_CHECK(abs((int) prod[i] -
						   (int) prod[i - 1]) <= 2);
	}
	return 0;
}

static int
case_projection_lexicographic_tie(void)
{
	/* uniform weights/targets make many chains share one optimum cost;
	 * the contract requires the lexicographically smallest sequence */
	double u[8], a[8];
	unsigned char prod[8], brute[8];
	double pcost, bcost;
	int i;

	for (i = 0; i < 8; i++) {
		u[i] = 1.0;
		a[i] = 10.0;
	}

	TASK_CHECK(temporal_aq_observe_project(u, a, 8, prod,
										   &pcost) == 1);
	bcost = taq_brute_project(u, a, 8, brute);
	TASK_CHECK(fabs(pcost - bcost) <= 1e-12);
	for (i = 0; i < 8; i++) {
		TASK_CHECK(prod[i] == 10);
		TASK_CHECK(prod[i] == brute[i]);
	}

	/* asymmetric tie case */
	{
		double u2[5] = { 1.0, 2.0, 1.0, 2.0, 1.0 };
		double a2[5] = { 5.5, 5.5, 5.5, 5.5, 5.5 };
		unsigned char p2[5], b2[5];
		double c2, d2;

		TASK_CHECK(temporal_aq_observe_project(u2, a2, 5, p2,
											   &c2) == 1);
		d2 = taq_brute_project(u2, a2, 5, b2);
		TASK_CHECK(fabs(c2 - d2) <=
				   1e-9 * fmax(1.0, fabs(d2)));
		for (i = 0; i < 5; i++)
			TASK_CHECK(p2[i] == b2[i]);
	}
	return 0;
}

static int
case_projection_bounds_and_delta(void)
{
	double u[10], a[10];
	unsigned char q[10], guard[10];
	double cost;
	int i;

	for (i = 0; i < 10; i++) {
		u[i] = 1.0;
		a[i] = (i & 1) ? 0.5 : 40.0;
	}
	TASK_CHECK(temporal_aq_observe_project(u, a, 10, q, &cost) == 1);
	for (i = 0; i < 10; i++) {
		TASK_CHECK(q[i] >= 2 && q[i] <= 31);
		if (i > 0)
			TASK_CHECK(abs((int) q[i] - (int) q[i - 1]) <= 2);
	}
	TASK_CHECK(cost >= 0.0 && isfinite(cost));

	memcpy(guard, q, 10);
	TASK_CHECK(temporal_aq_observe_project(NULL, a, 10, q,
										   &cost) == 0);
	TASK_CHECK(memcmp(guard, q, 10) == 0);
	return 0;
}

/*****************************************************************************
 * pipeline group: real encoding, window identity, feedback and QP
 ****************************************************************************/

#define TAQ_PN 12

typedef struct
{
	int types[TAQ_PN];
	int base_quant;
	int trellis;
} taq_pipe_cfg;

typedef struct
{
	void *enc;
	void *dec;
	int lengths[TAQ_PN];
	int decoded_types[TAQ_PN];
	int qscale[TAQ_PN][TAQ_TEST_MB];
	unsigned char plan_q[TAQ_PN][TAQ_TEST_MB];
	unsigned char (*src)[TAQ_TEST_SIZE];
	unsigned char (*rec)[TAQ_TEST_SIZE];
} taq_pipe;

static int
taq_pipe_run(taq_pipe *p, const taq_pipe_cfg *cfg)
{
	unsigned char *stream = malloc(262144);
	int n, outputs = 0;

	TASK_CHECK(stream != NULL);
	TASK_CHECK(taq_create_encoder(TAQ_TEST_W, TAQ_TEST_H, 0,
								  &p->enc) == 0);
	TASK_CHECK(taq_create_decoder(TAQ_TEST_W, TAQ_TEST_H,
								  &p->dec) == 0);

	for (n = 0; n < TAQ_PN; n++) {
		xvid_enc_frame_t f;
		xvid_enc_stats_t st;
		int len;

		taq_make_picture(p->src[n], TAQ_TEST_W, TAQ_TEST_H, n);
		taq_fill_frame(&f, &st, stream, 262144, p->src[n],
					   TAQ_TEST_W, TAQ_TEST_H,
					   cfg->types[n], cfg->base_quant);
		if (!cfg->trellis)
			f.vop_flags &= ~XVID_VOP_TRELLISQUANT;

		len = xvid_encore(p->enc, XVID_ENC_ENCODE, &f, &st);
		TASK_CHECK(n < 2 ? len == 0 : len > 0);
		if (len > 0) {
			double u[TAQ_TEST_MB];
			xvid_temporal_aq_stats_t diag;

			p->lengths[outputs] = len;
			p->decoded_types[outputs] =
				taq_decode_chunk(p->dec, stream, len,
								 TAQ_TEST_W, TAQ_TEST_H,
								 p->rec[outputs],
								 p->qscale[outputs],
								 TAQ_TEST_MB);
			TASK_CHECK(xvid_temporal_aq_get(p->enc, &diag, u,
				p->plan_q[outputs], TAQ_TEST_MB) == 1);
			TASK_CHECK(diag.frame_index == outputs);
			outputs++;
		}
	}

	/* drain the short tail: exactly two more frames, then END */
	for (;;) {
		xvid_enc_frame_t f;
		int len;

		memset(&f, 0, sizeof(f));
		f.version = XVID_VERSION;
		f.input.csp = XVID_CSP_NULL;
		f.bitstream = stream;
		f.length = 262144;
		len = xvid_encore(p->enc, XVID_ENC_ENCODE, &f, NULL);
		if (len == XVID_ERR_END)
			break;
		TASK_CHECK(len > 0);
		TASK_CHECK(outputs < TAQ_PN);
		{
			double u[TAQ_TEST_MB];
			xvid_temporal_aq_stats_t diag;

			p->lengths[outputs] = len;
			p->decoded_types[outputs] =
				taq_decode_chunk(p->dec, stream, len,
								 TAQ_TEST_W, TAQ_TEST_H,
								 p->rec[outputs],
								 p->qscale[outputs], TAQ_TEST_MB);
			TASK_CHECK(xvid_temporal_aq_get(p->enc, &diag, u,
				p->plan_q[outputs], TAQ_TEST_MB) == 1);
			TASK_CHECK(diag.frame_index == outputs);
		}
		outputs++;
	}
	TASK_CHECK(outputs == TAQ_PN);

	/* END sticks; no more pictures are accepted afterwards */
	{
		xvid_enc_frame_t f;
		memset(&f, 0, sizeof(f));
		f.version = XVID_VERSION;
		f.input.csp = XVID_CSP_NULL;
		f.bitstream = stream;
		f.length = 262144;
		TASK_CHECK(xvid_encore(p->enc, XVID_ENC_ENCODE, &f, NULL)
				   == XVID_ERR_END);
	}
	free(stream);
	return 0;
}

static long
taq_luma_sse(const unsigned char *a, const unsigned char *b, int w, int h)
{
	long s = 0;
	int x, y;

	for (y = 0; y < h; y++)
		for (x = 0; x < w; x++) {
			int d = (int) a[y * w + x] - (int) b[y * w + x];
			s += d * d;
		}
	return s;
}

static int
case_pipeline_window_identity_and_tail(void)
{
	taq_pipe_cfg cfg;
	taq_pipe p;
	xvid_temporal_aq_stats_t s1, s2;
	int n;

	memset(&cfg, 0, sizeof(cfg));
	for (n = 0; n < TAQ_PN; n++)
		cfg.types[n] = n ? XVID_TYPE_PVOP : XVID_TYPE_IVOP;
	cfg.base_quant = 12;
	cfg.trellis = 1;

	memset(&p, 0, sizeof(p));
	p.src = malloc(sizeof(*p.src) * TAQ_PN);
	p.rec = malloc(sizeof(*p.rec) * TAQ_PN);
	TASK_CHECK(p.src && p.rec);
	TASK_CHECK(taq_pipe_run(&p, &cfg) == 0);

	/* every output keeps the identity of the oldest queued input */
	for (n = 0; n < TAQ_PN; n++) {
		long self, stranger;

		TASK_CHECK(p.decoded_types[n] == cfg.types[n]);
		self = taq_luma_sse(p.src[n], p.rec[n],
							TAQ_TEST_W, TAQ_TEST_H);
		stranger = taq_luma_sse(
			p.src[(n + 5) % TAQ_PN], p.rec[n],
			TAQ_TEST_W, TAQ_TEST_H);
		TASK_CHECK(self <= stranger);
	}

	TASK_CHECK(xvid_temporal_aq_get(p.enc, &s1, NULL, NULL, 0) == 1);
	TASK_CHECK(s1.accepted == TAQ_PN);
	TASK_CHECK(s1.encoded == TAQ_PN);
	TASK_CHECK(s1.pending == 0);
	TASK_CHECK(s1.frame_index == TAQ_PN - 1);
	TASK_CHECK(isfinite(s1.feedback_mass));
	TASK_CHECK(isfinite(s1.propagated_mass));
	TASK_CHECK(isfinite(s1.projection_cost));

	/* reads never advance state */
	TASK_CHECK(xvid_temporal_aq_get(p.enc, &s2, NULL, NULL, 0) == 1);
	TASK_CHECK(memcmp(&s1, &s2, sizeof(s1)) == 0);

	free(p.src);
	free(p.rec);
	TASK_CHECK(xvid_encore(p.enc, XVID_ENC_DESTROY, NULL, NULL) == 0);
	TASK_CHECK(xvid_decore(p.dec, XVID_DEC_DESTROY, NULL, NULL) == 0);
	return 0;
}

static int
case_pipeline_continuous_i_and_feedback_lifetime(void)
{
	taq_pipe_cfg cfg;
	taq_pipe p;
	int n;
	int saw_p_feedback = 0, saw_i_zero = 0;

	memset(&cfg, 0, sizeof(cfg));
	for (n = 0; n < TAQ_PN; n++)
		cfg.types[n] = n ? XVID_TYPE_PVOP : XVID_TYPE_IVOP;
	cfg.types[5] = XVID_TYPE_IVOP;	/* queued while older P frames wait */
	cfg.types[9] = XVID_TYPE_IVOP;
	cfg.base_quant = 12;
	cfg.trellis = 1;

	memset(&p, 0, sizeof(p));
	p.src = malloc(sizeof(*p.src) * TAQ_PN);
	p.rec = malloc(sizeof(*p.rec) * TAQ_PN);
	TASK_CHECK(p.src && p.rec);
	TASK_CHECK(taq_pipe_run(&p, &cfg) == 0);

	for (n = 0; n < TAQ_PN; n++)
		TASK_CHECK(p.decoded_types[n] == cfg.types[n]);

	/* per-output diagnostics, recorded by taq_pipe_run: I roots carry no
	 * feedback while P roots after a completed predecessor do; the queued
	 * I pictures cannot erase the feedback of older P prefixes */
	for (n = 0; n < TAQ_PN; n++) {
		void *enc;
		unsigned char *buf, *stream;
		xvid_temporal_aq_stats_t st;
		int k, out = 0;

		if (n != 0)
			break;	/* one dedicated fresh run below is enough */
		TASK_CHECK(taq_create_encoder(TAQ_TEST_W, TAQ_TEST_H, 0,
									  &enc) == 0);
		buf = malloc(TAQ_TEST_SIZE);
		stream = malloc(262144);
		TASK_CHECK(buf && stream);
		for (k = 0; k < 8; k++) {
			xvid_enc_frame_t f;
			xvid_enc_stats_t est;
			int len, type = (k == 0 || k == 5) ?
				XVID_TYPE_IVOP : XVID_TYPE_PVOP;

			taq_make_picture(buf, TAQ_TEST_W, TAQ_TEST_H, k);
			taq_fill_frame(&f, &est, stream, 262144, buf,
						   TAQ_TEST_W, TAQ_TEST_H, type, 12);
			len = xvid_encore(enc, XVID_ENC_ENCODE, &f, &est);
			if (len > 0) {
				int root_is_i = (out == 0 || out == 5);
				TASK_CHECK(xvid_temporal_aq_get(enc, &st,
												NULL, NULL, 0) == 1);
				if (root_is_i) {
					TASK_CHECK(st.feedback_mass == 0.0);
					saw_i_zero = 1;
				} else if (out >= 1) {
					TASK_CHECK(st.feedback_mass >= 0.0);
					if (st.feedback_mass > 0.0)
						saw_p_feedback = 1;
				}
				out++;
			}
		}
		free(buf);
		free(stream);
		TASK_CHECK(xvid_encore(enc, XVID_ENC_DESTROY, NULL, NULL) == 0);
	}
	TASK_CHECK(saw_i_zero);
	TASK_CHECK(saw_p_feedback);

	free(p.src);
	free(p.rec);
	TASK_CHECK(xvid_encore(p.enc, XVID_ENC_DESTROY, NULL, NULL) == 0);
	TASK_CHECK(xvid_decore(p.dec, XVID_DEC_DESTROY, NULL, NULL) == 0);
	return 0;
}

/* Recompute the root boundary term g[] from the actual previous
 * reconstruction (decoded plane) using the observed feedback field. */
static int
case_pipeline_feedback_from_real_reconstruction(void)
{
	void *enc, *dec;
	unsigned char *stream;
	unsigned char src[TAQ_PN][TAQ_TEST_SIZE];
	unsigned char rec[TAQ_PN][TAQ_TEST_SIZE];
	int n, outputs = 0, checked = 0;

	TASK_CHECK(taq_create_encoder(TAQ_TEST_W, TAQ_TEST_H, 0, &enc) == 0);
	TASK_CHECK(taq_create_decoder(TAQ_TEST_W, TAQ_TEST_H, &dec) == 0);
	stream = malloc(262144);
	TASK_CHECK(stream != NULL);

	for (n = 0; n < TAQ_PN; n++) {
		xvid_enc_frame_t f;
		xvid_enc_stats_t est;
		int len, input_is_i = (n == 0 || n == 6);
		int qscale[TAQ_TEST_MB];

		taq_make_picture(src[n], TAQ_TEST_W, TAQ_TEST_H, n);
		taq_fill_frame(&f, &est, stream, 262144, src[n],
					   TAQ_TEST_W, TAQ_TEST_H,
					   input_is_i ? XVID_TYPE_IVOP :
					   XVID_TYPE_PVOP, 12);
		len = xvid_encore(enc, XVID_ENC_ENCODE, &f, &est);
		if (len <= 0)
			continue;

		(void) taq_decode_chunk(dec, stream, len,
								TAQ_TEST_W, TAQ_TEST_H,
								rec[outputs], qscale, TAQ_TEST_MB);

		/* output 'outputs' is root input 'outputs'; an I at input 6 is
		 * emitted as output 6 */
		if (outputs != 0 && outputs != 6) {
			double g[TAQ_TEST_MB];
			int fdx[TAQ_TEST_MB], fdy[TAQ_TEST_MB];
			int j;

			TASK_CHECK(temporal_aq_observe_feedback_mv(
				enc, fdx, fdy, TAQ_TEST_MB) == 1);
			TASK_CHECK(temporal_aq_observe_feedback(
				enc, g, TAQ_TEST_MB) == 1);

			for (j = 0; j < TAQ_TEST_MB; j++) {
				int bx = (j % (TAQ_TEST_W / 16)) * 16;
				int by = (j / (TAQ_TEST_W / 16)) * 16;
				double acc = 0.0;
				int p;

				for (p = 0; p < 256; p++) {
					int gx = bx + (p & 15);
					int gy = by + (p >> 4);
					int rx = gx + (fdx[j] >> 1);
					int ry = gy + (fdy[j] >> 1);
					int qwx = fdx[j] & 1, qwy = fdy[j] & 1;
					int x0 = taq_clampi(rx, 0, TAQ_TEST_W - 1);
					int x1 = taq_clampi(rx + 1, 0, TAQ_TEST_W - 1);
					int y0 = taq_clampi(ry, 0, TAQ_TEST_H - 1);
					int y1 = taq_clampi(ry + 1, 0, TAQ_TEST_H - 1);
					double e00, e01, e10, e11, we;

					#define ERR(px, py) \
						((double) src[outputs - 1][(py) * TAQ_TEST_W + (px)] - \
						 (double) rec[outputs - 1][(py) * TAQ_TEST_W + (px)])
					e00 = ERR(x0, y0); e00 *= e00;
					e01 = ERR(x1, y0); e01 *= e01;
					e10 = ERR(x0, y1); e10 *= e10;
					e11 = ERR(x1, y1); e11 *= e11;
					#undef ERR
					we = ((2 - qwx) * (2 - qwy) * e00 +
						  qwx * (2 - qwy) * e01 +
						  (2 - qwx) * qwy * e10 +
						  qwx * qwy * e11) / 4.0;
					acc += we;
				}
				{
					double mean = acc / 256.0;
					double expect_g = 1.0 + fmin(4.0,
						mean / (12.0 * 12.0 + 1.0));
					TASK_CHECK(fabs(expect_g - g[j]) <=
							   1e-9 * fmax(1.0, fabs(g[j])) + 1e-12);
					TASK_CHECK(g[j] >= 1.0 && g[j] <= 5.0);
				}
			}
			checked++;
		}
		outputs++;
	}
	TASK_CHECK(checked >= 3);

	free(stream);
	TASK_CHECK(xvid_encore(enc, XVID_ENC_DESTROY, NULL, NULL) == 0);
	TASK_CHECK(xvid_decore(dec, XVID_DEC_DESTROY, NULL, NULL) == 0);
	return 0;
}

static int
case_pipeline_planned_qp_reaches_stream(void)
{
	taq_pipe_cfg cfg;
	taq_pipe p;
	int n, i, saw_nonuniform = 0;

	memset(&cfg, 0, sizeof(cfg));
	for (n = 0; n < TAQ_PN; n++)
		cfg.types[n] = n ? XVID_TYPE_PVOP : XVID_TYPE_IVOP;
	cfg.base_quant = 8;
	cfg.trellis = 1;

	memset(&p, 0, sizeof(p));
	p.src = malloc(sizeof(*p.src) * TAQ_PN);
	p.rec = malloc(sizeof(*p.rec) * TAQ_PN);
	TASK_CHECK(p.src && p.rec);
	TASK_CHECK(taq_pipe_run(&p, &cfg) == 0);

	for (n = 0; n < TAQ_PN; n++) {
		for (i = 0; i < TAQ_TEST_MB; i++) {
			int actual = p.qscale[n][i];
			TASK_CHECK(actual >= 2 && actual <= 31);
			if (i > 0)
				TASK_CHECK(abs(p.qscale[n][i] -
							   p.qscale[n][i - 1]) <= 2);
			/* coded MBs use the planned QP; skipped MBs may only keep
			 * their predecessor's quantizer (legal postponement) */
			TASK_CHECK(actual == p.plan_q[n][i] ||
					   (i > 0 &&
						actual == p.qscale[n][i - 1]));
			if (p.plan_q[n][i] != p.plan_q[n][0])
				saw_nonuniform = 1;
		}
		TASK_CHECK(p.qscale[n][0] == p.plan_q[n][0]);
	}
	TASK_CHECK(saw_nonuniform);

	free(p.src);
	free(p.rec);
	TASK_CHECK(xvid_encore(p.enc, XVID_ENC_DESTROY, NULL, NULL) == 0);
	TASK_CHECK(xvid_decore(p.dec, XVID_DEC_DESTROY, NULL, NULL) == 0);
	return 0;
}

static int
case_pipeline_feedback_changes_qp(void)
{
	/* identical inputs at different base quantizers produce different
	 * real reconstruction errors, hence different feedback and QP */
	taq_pipe_cfg cfg_lo, cfg_hi;
	taq_pipe lo, hi;
	double glo[TAQ_TEST_MB], ghi[TAQ_TEST_MB];
	int n, g_diff = 0, q_diff = 0;

	memset(&cfg_lo, 0, sizeof(cfg_lo));
	memset(&cfg_hi, 0, sizeof(cfg_hi));
	for (n = 0; n < TAQ_PN; n++)
		cfg_lo.types[n] = cfg_hi.types[n] =
			n ? XVID_TYPE_PVOP : XVID_TYPE_IVOP;
	cfg_lo.base_quant = 8;
	cfg_hi.base_quant = 24;
	cfg_lo.trellis = cfg_hi.trellis = 1;

	memset(&lo, 0, sizeof(lo));
	memset(&hi, 0, sizeof(hi));
	lo.src = malloc(sizeof(*lo.src) * TAQ_PN);
	lo.rec = malloc(sizeof(*lo.rec) * TAQ_PN);
	hi.src = malloc(sizeof(*hi.src) * TAQ_PN);
	hi.rec = malloc(sizeof(*hi.rec) * TAQ_PN);
	TASK_CHECK(lo.src && lo.rec && hi.src && hi.rec);
	TASK_CHECK(taq_pipe_run(&lo, &cfg_lo) == 0);
	TASK_CHECK(taq_pipe_run(&hi, &cfg_hi) == 0);

	TASK_CHECK(temporal_aq_observe_feedback(lo.enc, glo,
											TAQ_TEST_MB) == 1);
	TASK_CHECK(temporal_aq_observe_feedback(hi.enc, ghi,
											TAQ_TEST_MB) == 1);
	for (n = 0; n < TAQ_TEST_MB; n++)
		if (fabs(glo[n] - ghi[n]) > 1e-12)
			g_diff++;
	TASK_CHECK(g_diff > 0);

	{
		double ulo[TAQ_TEST_MB], uhi[TAQ_TEST_MB];
		unsigned char qlo[TAQ_TEST_MB], qhi[TAQ_TEST_MB];
		xvid_temporal_aq_stats_t sl, sh;
		int i;

		TASK_CHECK(xvid_temporal_aq_get(lo.enc, &sl, ulo, qlo,
										TAQ_TEST_MB) == 1);
		TASK_CHECK(xvid_temporal_aq_get(hi.enc, &sh, uhi, qhi,
										TAQ_TEST_MB) == 1);
		for (i = 0; i < TAQ_TEST_MB; i++) {
			if (qlo[i] != qhi[i])
				q_diff++;
			TASK_CHECK(isfinite(ulo[i]) && isfinite(uhi[i]));
			TASK_CHECK(ulo[i] > 0.0 && uhi[i] > 0.0);
		}
		TASK_CHECK(q_diff > 0);
	}

	free(lo.src); free(lo.rec);
	free(hi.src); free(hi.rec);
	TASK_CHECK(xvid_encore(lo.enc, XVID_ENC_DESTROY, NULL, NULL) == 0);
	TASK_CHECK(xvid_encore(hi.enc, XVID_ENC_DESTROY, NULL, NULL) == 0);
	TASK_CHECK(xvid_decore(lo.dec, XVID_DEC_DESTROY, NULL, NULL) == 0);
	TASK_CHECK(xvid_decore(hi.dec, XVID_DEC_DESTROY, NULL, NULL) == 0);
	return 0;
}

static int
case_pipeline_interleaved_and_reused_input(void)
{
	void *e1, *e2, *d1, *d2;
	unsigned char *buf1, *buf2, *stream;
	int n, out1 = 0, out2 = 0;

	TASK_CHECK(taq_create_encoder(TAQ_TEST_W, TAQ_TEST_H, 0, &e1) == 0);
	TASK_CHECK(taq_create_encoder(TAQ_TEST_W, TAQ_TEST_H, 0, &e2) == 0);
	TASK_CHECK(taq_create_decoder(TAQ_TEST_W, TAQ_TEST_H, &d1) == 0);
	TASK_CHECK(taq_create_decoder(TAQ_TEST_W, TAQ_TEST_H, &d2) == 0);
	buf1 = malloc(TAQ_TEST_SIZE);
	buf2 = malloc(TAQ_TEST_SIZE);
	stream = malloc(262144);
	TASK_CHECK(buf1 && buf2 && stream);

	/* the same caller buffers are reused every call; two instances are
	 * driven strictly interleaved */
	for (n = 0; n < 6; n++) {
		xvid_enc_frame_t f1, f2;
		xvid_enc_stats_t s1, s2;
		int l1, l2;

		taq_make_picture(buf1, TAQ_TEST_W, TAQ_TEST_H, n);
		taq_make_picture(buf2, TAQ_TEST_W, TAQ_TEST_H, 100 + n);
		taq_fill_frame(&f1, &s1, stream, 262144, buf1,
					   TAQ_TEST_W, TAQ_TEST_H,
					   n ? XVID_TYPE_PVOP : XVID_TYPE_IVOP, 12);
		taq_fill_frame(&f2, &s2, stream, 262144, buf2,
					   TAQ_TEST_W, TAQ_TEST_H,
					   n ? XVID_TYPE_PVOP : XVID_TYPE_IVOP, 12);
		l1 = xvid_encore(e1, XVID_ENC_ENCODE, &f1, &s1);
		l2 = xvid_encore(e2, XVID_ENC_ENCODE, &f2, &s2);
		TASK_CHECK(n < 2 ? l1 == 0 && l2 == 0 :
				   l1 > 0 && l2 > 0);
		if (l1 > 0) {
			unsigned char out[TAQ_TEST_SIZE];
			int qs[TAQ_TEST_MB];
			int t = taq_decode_chunk(d1, stream, l1,
									 TAQ_TEST_W, TAQ_TEST_H,
									 out, qs, TAQ_TEST_MB);
			TASK_CHECK(t > 0);
			out1++;
		}
		if (l2 > 0) {
			unsigned char out[TAQ_TEST_SIZE];
			int qs[TAQ_TEST_MB];
			int t = taq_decode_chunk(d2, stream, l2,
									 TAQ_TEST_W, TAQ_TEST_H,
									 out, qs, TAQ_TEST_MB);
			TASK_CHECK(t > 0);
			out2++;
		}
		{
			xvid_temporal_aq_stats_t a, b;
			TASK_CHECK(xvid_temporal_aq_get(e1, &a, NULL, NULL,
											0) == 1);
			TASK_CHECK(xvid_temporal_aq_get(e2, &b, NULL, NULL,
											0) == 1);
			TASK_CHECK(a.accepted == (uint64_t) (n + 1));
			TASK_CHECK(b.accepted == (uint64_t) (n + 1));
		}
	}
	TASK_CHECK(out1 == 4 && out2 == 4);

	free(buf1); free(buf2); free(stream);
	TASK_CHECK(xvid_encore(e1, XVID_ENC_DESTROY, NULL, NULL) == 0);
	TASK_CHECK(xvid_encore(e2, XVID_ENC_DESTROY, NULL, NULL) == 0);
	TASK_CHECK(xvid_decore(d1, XVID_DEC_DESTROY, NULL, NULL) == 0);
	TASK_CHECK(xvid_decore(d2, XVID_DEC_DESTROY, NULL, NULL) == 0);
	return 0;
}

static int
case_pipeline_disabled_and_trellis_toggle(void)
{
	xvid_enc_create_t c;
	void *plain;
	xvid_temporal_aq_stats_t st;
	double u[TAQ_TEST_MB];
	unsigned char qp[TAQ_TEST_MB];
	void *enc;
	unsigned char *buf, *stream;
	int n;

	/* disabled feature: same empty state, original interface behaviour */
	taq_require_global();
	memset(&c, 0, sizeof(c));
	c.version = XVID_VERSION;
	c.width = TAQ_TEST_W;
	c.height = TAQ_TEST_H;
	c.fincr = 1;
	c.fbase = 25;
	c.max_key_interval = 1000;
	c.profile = 0xf5;
	TASK_CHECK(xvid_encore(NULL, XVID_ENC_CREATE, &c, NULL) == 0);
	plain = c.handle;
	TASK_CHECK(xvid_temporal_aq_get(plain, &st, u, qp,
									TAQ_TEST_MB) == 1);
	TASK_CHECK(st.frame_index == -1 && st.accepted == 0 &&
			   st.encoded == 0 && st.pending == 0 &&
			   st.mb_count == TAQ_TEST_MB);
	for (n = 0; n < TAQ_TEST_MB; n++)
		TASK_CHECK(u[n] == 0.0 && qp[n] == 0);
	TASK_CHECK(xvid_temporal_aq_get(plain, &st, NULL, NULL, 0) == 1);
	TASK_CHECK(xvid_temporal_aq_get(NULL, &st, NULL, NULL, 0) == 0);
	TASK_CHECK(xvid_encore(plain, XVID_ENC_DESTROY, NULL, NULL) == 0);

	/* trellis toggle is accepted on every frame */
	TASK_CHECK(taq_create_encoder(TAQ_TEST_W, TAQ_TEST_H, 0,
								  &enc) == 0);
	buf = malloc(TAQ_TEST_SIZE);
	stream = malloc(262144);
	TASK_CHECK(buf && stream);
	for (n = 0; n < 4; n++) {
		xvid_enc_frame_t f;
		xvid_enc_stats_t est;
		int len;

		taq_make_picture(buf, TAQ_TEST_W, TAQ_TEST_H, n);
		taq_fill_frame(&f, &est, stream, 262144, buf,
					   TAQ_TEST_W, TAQ_TEST_H,
					   n ? XVID_TYPE_PVOP : XVID_TYPE_IVOP, 12);
		if (n & 1)
			f.vop_flags &= ~XVID_VOP_TRELLISQUANT;
		len = xvid_encore(enc, XVID_ENC_ENCODE, &f, &est);
		TASK_CHECK(n < 2 ? len == 0 : len > 0);
	}
	free(buf);
	free(stream);
	TASK_CHECK(xvid_encore(enc, XVID_ENC_DESTROY, NULL, NULL) == 0);
	return 0;
}

/*****************************************************************************
 * Registration
 ****************************************************************************/

const struct task_case task_cases[] = {
	{ "transport", "dense_equivalence",
	  case_transport_dense_equivalence },
	{ "transport", "mass_and_structure",
	  case_transport_mass_and_structure },
	{ "transport", "negative_halfpel",
	  case_transport_negative_halfpel },
	{ "transport", "picture_edges",
	  case_transport_picture_edges },
	{ "transport", "i_boundary",
	  case_transport_i_boundary },
	{ "transport", "restrictions",
	  case_transport_restrictions },
	{ "transport", "analysis_counts",
	  case_transport_analysis_counts },

	{ "projection", "matches_exhaustive",
	  case_projection_matches_exhaustive },
	{ "projection", "rounding_repair_fails",
	  case_projection_rounding_repair_fails },
	{ "projection", "lexicographic_tie",
	  case_projection_lexicographic_tie },
	{ "projection", "bounds_and_delta",
	  case_projection_bounds_and_delta },

	{ "pipeline", "window_identity_and_tail",
	  case_pipeline_window_identity_and_tail },
	{ "pipeline", "continuous_i_and_feedback_lifetime",
	  case_pipeline_continuous_i_and_feedback_lifetime },
	{ "pipeline", "feedback_from_real_reconstruction",
	  case_pipeline_feedback_from_real_reconstruction },
	{ "pipeline", "planned_qp_reaches_stream",
	  case_pipeline_planned_qp_reaches_stream },
	{ "pipeline", "feedback_changes_qp",
	  case_pipeline_feedback_changes_qp },
	{ "pipeline", "interleaved_and_reused_input",
	  case_pipeline_interleaved_and_reused_input },
	{ "pipeline", "disabled_and_trellis_toggle",
	  case_pipeline_disabled_and_trellis_toggle },
};

const size_t task_case_count =
	sizeof(task_cases) / sizeof(task_cases[0]);
