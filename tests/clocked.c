/*
   Regression tests for the measured LTC bit-grid path and clocked renderer.

   This file is linked with task_support/driver.c (which provides main and
   the TASK_CHECK harness).  It registers exactly the three required task
   groups: measured_grid, relabel, queue_pairing.

   The ten-byte LTC labels and the BMC recordings below are hand written
   independently of the library encoder; every constructed frame records
   its own actual sample-axis boundaries as the reference oracle.
*/

#include "../task_support/check.h"

#include "ltc.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CK_NF 8
#define CK_MAXSAMP 65536
#define CK_RENDER_CAP 4096
#define CK_LO 38
#define CK_HI 218
#define CK_MARKER 0x5A

/* -----------------------------------------------------------------------
 * Independent reference data: hand written labels + smooth uneven widths
 * --------------------------------------------------------------------- */

/* 40-cell smooth width loop (samples per bit), range 16..32 and every
 * adjacent pair (including the loop closure) differs by at most 2. */
static const unsigned char ck_width40[40] = {
	16, 17, 19, 21, 23, 25, 27, 29, 31, 32,
	31, 30, 28, 27, 25, 23, 21, 20, 18, 17,
	16, 17, 19, 21, 23, 25, 27, 29, 31, 32,
	31, 30, 28, 27, 25, 23, 21, 20, 18, 17
};

static int ck_width(int time_cell) {
	return ck_width40[time_cell % 40];
}

/* Hand written ten-byte canonical label: tag i lives in frame_units
 * (low nibble of byte 0), user1 = 0xA (high nibble byte0) and
 * user8 = 0xB (low nibble byte 7).  Parity is corrected for the standard
 * exactly like the independent constructor in task_support/baseline.c. */
static void ck_make_raw(int tag, int standard, unsigned char raw[10]) {
	static const unsigned char base[10] = {
		0xa0, 0x50, 0x40, 0x30, 0x20, 0x10, 0x00, 0xb0, 0xfc, 0xbf
	};
	int ones = 0, b;
	memcpy(raw, base, 10);
	raw[0] |= (unsigned char)(tag & 0x0f);
	for (b = 0; b < 80; ++b) {
		ones += (raw[b / 8] >> (b % 8)) & 1;
	}
	if (standard == LTC_TV_625_50) {
		raw[7] |= (unsigned char)((ones & 1) << 3); /* bit 59 */
	} else {
		raw[3] |= (unsigned char)((ones & 1) << 3); /* bit 27 */
	}
}

typedef struct {
	unsigned char raw[10];
	ltc_off_t grid[81];
	int start_high;
} ck_ref_frame;

static unsigned char g_audio[CK_MAXSAMP];
static unsigned char g_audio_orig[CK_MAXSAMP];
static unsigned char g_render[CK_RENDER_CAP];
static unsigned char g_render2[CK_RENDER_CAP];
static unsigned char g_sentinel[CK_RENDER_CAP];

/* Parity of the 80 packed wire bits (the ten LTCFrame bytes on this
 * layout); a frame whose parity bit was corrected per standard is even. */
static int ck_wire_parity_even(const LTCFrame *f) {
	const unsigned char *p = (const unsigned char *)f;
	int parity = 0, i, b;
	for (i = 0; i < 10; ++i) {
		unsigned char x = p[i];
		for (b = 0; b < 8; ++b) parity ^= (x >> b) & 1;
	}
	return parity == 0;
}

/* Build a continuous dual-level BMC recording.
 * dir 0: chronological cells carry canonical bits 0..79 (forward).
 * dir 1: chronological cells carry canonical bits 79..0 (reverse recording).
 * invert swaps the two voltage levels (overall polarity flip).
 * The BMC level phase runs continuously across frame boundaries. */
static size_t ck_build(unsigned char *audio, ltc_off_t origin, int dir,
		int invert, int standard, ck_ref_frame ref[CK_NF], int tail) {
	size_t total = 0;
	int level = 0; /* logical BMC level context, continuous across frames */
	int i, c;

	for (i = 0; i < CK_NF; ++i) {
		unsigned char raw[10];
		ck_make_raw(i, standard, raw);
		memcpy(ref[i].raw, raw, 10);
		for (c = 0; c < 80; ++c) {
			const int canon = dir ? (79 - c) : c;
			const int w = ck_width(c);
			const int one = (raw[canon / 8] >> (canon % 8)) & 1;
			int j;
			ref[i].grid[c] = origin + (ltc_off_t)total;
			level = !level; /* bit-start flip */
			for (j = 0; j < w; ++j) {
				if (one && j == w / 2) {
					level = !level; /* mid-cell flip at floor(w/2) */
				}
				int v = level ? (invert ? CK_LO : CK_HI)
				              : (invert ? CK_HI : CK_LO);
				audio[total++] = (unsigned char)v;
			}
		}
		ref[i].grid[80] = origin + (ltc_off_t)total;
		ref[i].start_high =
			(audio[ref[i].grid[0] - origin] >= 128) ? 1 : 0;
	}
	if (tail) {
		int j;
		level = !level; /* closing boundary edge at sample `total` */
		for (j = 0; j < tail; ++j) {
			int v = level ? (invert ? CK_LO : CK_HI)
			              : (invert ? CK_HI : CK_LO);
			audio[total++] = (unsigned char)v;
		}
	}
	return total;
}

static void ck_feed(LTCDecoder *d, const unsigned char *audio, size_t n,
		ltc_off_t origin, int chunk) {
	size_t at = 0;
	while (at < n) {
		size_t c = (size_t)chunk;
		if (c > n - at) c = n - at;
		ltc_decoder_write(d, (ltcsnd_sample_t *)(audio + at), c,
				origin + (ltc_off_t)at);
		at += c;
	}
}

/* Independent field-order bit extraction (same semantic table as ltc.h,
 * written here as the test oracle rather than sharing library code). */
static void ck_label_bits(const LTCFrame *f, unsigned char b[80]) {
	int k;
	memset(b, 0, 80);
	for (k = 0; k < 4; ++k) b[k] = (f->frame_units >> k) & 1u;
	for (k = 0; k < 4; ++k) b[4 + k] = (f->user1 >> k) & 1u;
	for (k = 0; k < 2; ++k) b[8 + k] = (f->frame_tens >> k) & 1u;
	b[10] = f->dfbit & 1u;
	b[11] = f->col_frame & 1u;
	for (k = 0; k < 4; ++k) b[12 + k] = (f->user2 >> k) & 1u;
	for (k = 0; k < 4; ++k) b[16 + k] = (f->secs_units >> k) & 1u;
	for (k = 0; k < 4; ++k) b[20 + k] = (f->user3 >> k) & 1u;
	for (k = 0; k < 3; ++k) b[24 + k] = (f->secs_tens >> k) & 1u;
	b[27] = f->biphase_mark_phase_correction & 1u;
	for (k = 0; k < 4; ++k) b[28 + k] = (f->user4 >> k) & 1u;
	for (k = 0; k < 4; ++k) b[32 + k] = (f->mins_units >> k) & 1u;
	for (k = 0; k < 4; ++k) b[36 + k] = (f->user5 >> k) & 1u;
	for (k = 0; k < 3; ++k) b[40 + k] = (f->mins_tens >> k) & 1u;
	b[43] = f->binary_group_flag_bit0 & 1u;
	for (k = 0; k < 4; ++k) b[44 + k] = (f->user6 >> k) & 1u;
	for (k = 0; k < 4; ++k) b[48 + k] = (f->hours_units >> k) & 1u;
	for (k = 0; k < 4; ++k) b[52 + k] = (f->user7 >> k) & 1u;
	for (k = 0; k < 2; ++k) b[56 + k] = (f->hours_tens >> k) & 1u;
	b[58] = f->binary_group_flag_bit1 & 1u;
	b[59] = f->binary_group_flag_bit2 & 1u;
	for (k = 0; k < 4; ++k) b[60 + k] = (f->user8 >> k) & 1u;
	{
		static const unsigned char sync[16] = {
			0, 0, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 0, 1
		};
		memcpy(b + 64, sync, 16);
	}
}

/* -----------------------------------------------------------------------
 * measured_grid group
 * --------------------------------------------------------------------- */

/* Drain a scenario with read_clocked and compare every valid clock with the
 * hand-recorded reference grid of the frame's tag.  Frames 0 and CK_NF-1
 * may lack full history / closing edge; internal tags must be exact. */
static int ck_grid_scenario(const char *what, int dir, int invert,
		ltc_off_t origin, int chunk, int standard, int queue_len) {
	ck_ref_frame ref[CK_NF];
	LTCFrameExt frames[CK_NF + 2];
	LTCFrameClock clocks[CK_NF + 2];
	size_t n;
	LTCDecoder *d;
	int nr = 0, i;

	n = ck_build(g_audio, origin, dir, invert, standard, ref, 40);
	TASK_CHECK(n > 0 && n < CK_MAXSAMP);

	d = ltc_decoder_create(1920, queue_len);
	TASK_CHECK(d != NULL);
	ck_feed(d, g_audio, n, origin, chunk);

	while (ltc_decoder_read_clocked(d, &frames[nr], &clocks[nr]) > 0) {
		TASK_CHECK(nr < CK_NF + 2);
		++nr;
	}
	ltc_decoder_free(d);

	TASK_CHECK(nr >= 6); /* at least six captured frames */

	for (i = 0; i < nr; ++i) {
		const LTCFrameExt *f = &frames[i];
		const LTCFrameClock *c = &clocks[i];
		int tag = f->ltc.frame_units;
		int k;
		TASK_CHECK(tag >= 0 && tag < CK_NF);
		TASK_CHECK(f->ltc.user1 == 10);
		TASK_CHECK(f->ltc.user8 == 11);
		if (dir == 0) {
			TASK_CHECK(f->reverse == 0);
			TASK_CHECK(f->ltc.sync_word == 0xbffcu);
		} else {
			TASK_CHECK(f->reverse != 0);
			TASK_CHECK(f->ltc.sync_word == 0xfcbfu);
		}
		if (!c->valid) {
			/* Insufficient-history frames must come back zeroed. */
			int z = 0;
			for (k = 0; k < 81; ++k) if (c->edge[k] != 0) z = 1;
			TASK_CHECK(c->start_high == 0 && z == 0);
			continue;
		}
		/* Every produced grid must exactly match the independent
		 * boundary record for that tag, including polarity. */
		for (k = 0; k <= 80; ++k) {
			TASK_CHECK(c->edge[k] == ref[tag].grid[k]);
		}
		TASK_CHECK(c->start_high == (unsigned char)ref[tag].start_high);
		for (k = 0; k < 80; ++k) {
			TASK_CHECK(c->edge[k + 1] > c->edge[k]);
			TASK_CHECK(c->edge[k + 1] - c->edge[k] >= 2);
		}
	}

	/* Internal frames (all but the first/last source frame) must be
	 * captured with a valid, exact grid. */
	for (i = 1; i < CK_NF - 1; ++i) {
		int found = 0, r;
		for (r = 0; r < nr; ++r) {
			if (frames[r].ltc.frame_units == i && clocks[r].valid) {
				int k, ok = 1;
				for (k = 0; k <= 80; ++k) {
					if (clocks[r].edge[k] != ref[i].grid[k]) ok = 0;
				}
				TASK_CHECK(ok);
				TASK_CHECK(clocks[r].start_high ==
						(unsigned char)ref[i].start_high);
				found = 1;
				break;
			}
		}
		TASK_CHECK(found);
	}
	(void)what;
	return 0;
}

static int case_mg_forward(void) {
	const ltc_off_t big = ((ltc_off_t)1 << 33) + 317;
	TASK_CHECK(ck_grid_scenario("fwd/big/1", 0, 0, big, 1, LTC_TV_525_60, 16) == 0);
	TASK_CHECK(ck_grid_scenario("fwd/big/317", 0, 0, big, 317, LTC_TV_525_60, 16) == 0);
	TASK_CHECK(ck_grid_scenario("fwd/big/1025", 0, 0, big, 1025, LTC_TV_525_60, 16) == 0);
	TASK_CHECK(ck_grid_scenario("fwd/zero/317", 0, 0, 0, 317, LTC_TV_525_60, 16) == 0);
	return 0;
}

static int case_mg_invert(void) {
	const ltc_off_t big = ((ltc_off_t)1 << 33) + 17;
	TASK_CHECK(ck_grid_scenario("inv/317", 0, 1, 0, 317, LTC_TV_525_60, 16) == 0);
	TASK_CHECK(ck_grid_scenario("inv/big/1", 0, 1, big, 1, LTC_TV_625_50, 16) == 0);
	return 0;
}

static int case_mg_reverse(void) {
	TASK_CHECK(ck_grid_scenario("rev/317", 1, 0, 0, 317, LTC_TV_525_60, 16) == 0);
	TASK_CHECK(ck_grid_scenario("rev/inv/big/1025", 1, 1, ((ltc_off_t)1 << 33),
				1025, LTC_TV_625_50, 16) == 0);
	return 0;
}

/* -----------------------------------------------------------------------
 * relabel group
 * --------------------------------------------------------------------- */

/* Independent structural + sample check of a rendered waveform against the
 * clock grid and the chronological send bits. */
static int ck_check_waveform(const unsigned char *out, size_t len,
		const LTCFrameClock *clk, const unsigned char send[80],
		int low, int high) {
	unsigned char expected[CK_RENDER_CAP];
	size_t trans[200], exp_trans[200];
	int nt = 0, ne = 0, k, p;
	int level;

	TASK_CHECK(len <= CK_RENDER_CAP);
	TASK_CHECK(len == (size_t)(clk->edge[80] - clk->edge[0]));

	/* Reference sample-by-sample render written independently here. */
	level = clk->start_high ? high : low;
	for (k = 0; k < 80; ++k) {
		size_t e0 = (size_t)(clk->edge[k] - clk->edge[0]);
		size_t e1 = (size_t)(clk->edge[k + 1] - clk->edge[0]);
		size_t w = e1 - e0, half = w / 2;
		if (k != 0) level = (level == high) ? low : high;
		for (p = 0; p < (int)half; ++p) expected[e0 + p] = (unsigned char)level;
		if (send[k]) level = (level == high) ? low : high;
		for (p = (int)half; p < (int)w; ++p) expected[e0 + p] = (unsigned char)level;
	}
	TASK_CHECK(memcmp(out, expected, len) == 0);

	/* Scan actual transitions: coordinate = index of first sample of
	 * the new level. */
	for (p = 1; p < (int)len; ++p) {
		if (out[p] != out[p - 1]) {
			TASK_CHECK(nt < 200);
			trans[nt++] = (size_t)p;
		}
	}
	/* Expected internal transition coordinates: bit starts k=1..79
	 * (edge[0] is the output's first sample) plus mid flips. */
	for (k = 1; k < 80; ++k) {
		exp_trans[ne++] = (size_t)(clk->edge[k] - clk->edge[0]);
	}
	for (k = 0; k < 80; ++k) {
		if (send[k]) {
			size_t d = (size_t)(clk->edge[k] - clk->edge[0]);
			size_t w = (size_t)(clk->edge[k + 1] - clk->edge[k]);
			exp_trans[ne++] = d + w / 2;
		}
	}
	/* Sort expected (start and mid coordinates interleave by cell). */
	for (k = 0; k < ne; ++k) {
		int j;
		for (j = k + 1; j < ne; ++j) {
			if (exp_trans[j] < exp_trans[k]) {
				size_t tmp = exp_trans[k];
				exp_trans[k] = exp_trans[j];
				exp_trans[j] = tmp;
			}
		}
	}
	TASK_CHECK(nt == ne);
	for (k = 0; k < ne; ++k) {
		TASK_CHECK(trans[k] == exp_trans[k]);
	}

	/* Explicit boundary / mid polarity and run structure. */
	{
		int lvl = clk->start_high ? high : low;
		for (k = 0; k < 80; ++k) {
			size_t d = (size_t)(clk->edge[k] - clk->edge[0]);
			size_t w = (size_t)(clk->edge[k + 1] - clk->edge[k]);
			size_t mid = d + w / 2;
			if (k != 0) {
				lvl = (lvl == high) ? low : high;
				TASK_CHECK((int)out[d] == lvl);       /* boundary polarity */
				TASK_CHECK(out[d] != out[d - 1]);   /* real start edge */
			} else {
				TASK_CHECK((int)out[0] ==
						(clk->start_high ? high : low));
			}
			if (send[k]) {
				lvl = (lvl == high) ? low : high;
				TASK_CHECK((int)out[mid] == lvl);     /* mid polarity */
				TASK_CHECK(out[mid] != out[mid - 1]);  /* mid edge */
				TASK_CHECK(out[d + w - 1] == (unsigned char)lvl);
			} else {
				int q;
				for (q = 0; q < (int)w; ++q) {
					TASK_CHECK(out[d + q] == (unsigned char)lvl);
				}
			}
		}
	}
	return 0;
}

/* Build a distinctive replacement label (frame 27, user nibbles 1..8). */
static void ck_new_label(LTCFrame *l, unsigned int sync_field) {
	memset(l, 0, sizeof(*l));
	l->frame_units = 7;   /* 27 BCD units */
	l->frame_tens = 2;    /* 27 BCD tens (2 bit field, max 3) */
	l->dfbit = 0;
	l->col_frame = 1;
	l->user1 = 1;
	l->user2 = 2;
	l->secs_units = 5;
	l->secs_tens = 3;     /* 35 s */
	l->user3 = 3;
	l->user4 = 4;
	l->mins_units = 9;
	l->mins_tens = 2;     /* 29 min */
	l->user5 = 5;
	l->user6 = 6;
	l->hours_units = 1;
	l->hours_tens = 2;    /* 21 h */
	l->user7 = 7;
	l->user8 = 8;
	l->sync_word = sync_field;
}

static int ck_readback_contains_new(const unsigned char *audio, size_t n,
		ltc_off_t origin, int chunk, int expect_reverse) {
	LTCDecoder *d = ltc_decoder_create(1920, 16);
	LTCFrameExt f;
	int total = 0, found = 0;
	TASK_CHECK(d != NULL);
	ck_feed(d, audio, n, origin, chunk);
	while (ltc_decoder_read(d, &f)) {
		++total;
		if (f.ltc.user1 == 1 && f.ltc.user2 == 2 && f.ltc.user3 == 3 &&
				f.ltc.user4 == 4 && f.ltc.user5 == 5 && f.ltc.user6 == 6 &&
				f.ltc.user7 == 7 && f.ltc.user8 == 8) {
			++found;
			TASK_CHECK(f.ltc.frame_units == 7);
			TASK_CHECK(f.ltc.frame_tens == 2);
			TASK_CHECK(ck_wire_parity_even(&f.ltc));
			TASK_CHECK(f.ltc.secs_units == 5);
			TASK_CHECK(f.ltc.secs_tens == 3);
			TASK_CHECK(f.ltc.mins_units == 9);
			TASK_CHECK(f.ltc.mins_tens == 2);
			TASK_CHECK(f.ltc.hours_units == 1);
			TASK_CHECK(f.ltc.hours_tens == 2);
			TASK_CHECK(f.ltc.col_frame == 1);
			if (expect_reverse) {
				TASK_CHECK(f.reverse != 0);
				TASK_CHECK(f.ltc.sync_word == 0xfcbfu);
			} else {
				TASK_CHECK(f.reverse == 0);
				TASK_CHECK(f.ltc.sync_word == 0xbffcu);
			}
		} else {
			/* Unchanged neighbours keep their original identity. */
			TASK_CHECK(f.ltc.user1 == 10);
			TASK_CHECK(f.ltc.user8 == 11);
			TASK_CHECK(f.ltc.frame_units < CK_NF);
		}
	}
	ltc_decoder_free(d);
	TASK_CHECK(total >= 6);
	TASK_CHECK(found == 1);
	return 0;
}

static int case_rl_forward(void) {
	ck_ref_frame ref[CK_NF];
	LTCFrameExt frames[CK_NF + 2];
	LTCFrameClock clocks[CK_NF + 2];
	LTCFrameExt target_f;
	LTCFrameClock target_c;
	LTCFrame label, before;
	unsigned char bits[80], send[80];
	size_t n, span, rel0, rel1;
	ltc_off_t origin = ((ltc_off_t)1 << 33) + 317;
	LTCDecoder *d;
	int nr = 0, idx = -1, i, r;

	n = ck_build(g_audio, origin, 0, 0, LTC_TV_525_60, ref, 40);
	memcpy(g_audio_orig, g_audio, n);

	d = ltc_decoder_create(1920, 16);
	ck_feed(d, g_audio, n, origin, 317);
	while (ltc_decoder_read_clocked(d, &frames[nr], &clocks[nr]) > 0) {
		++nr;
	}
	ltc_decoder_free(d);
	/* The decoder is allowed to miss the very first lock-in frame; the
	 * internal frames (including tag 3) must all be present. */
	TASK_CHECK(nr >= 6);

	for (r = 0; r < nr; ++r) {
		if (frames[r].ltc.frame_units == 3 && clocks[r].valid) {
			int k, exact = 1;
			for (k = 0; k <= 80; ++k) {
				if (clocks[r].edge[k] != ref[3].grid[k]) exact = 0;
			}
			TASK_CHECK(exact);
			TASK_CHECK(clocks[r].start_high == (unsigned char)ref[3].start_high);
			target_f = frames[r];
			target_c = clocks[r];
			idx = r;
			break;
		}
	}
	TASK_CHECK(idx >= 0);
	(void)target_f;

	ck_new_label(&label, 0xbffcu);
	/* Deliberately leave the caller's parity bit stale/wrong: the renderer
	 * must correct parity on its private copy and never touch this object. */
	{
		LTCFrame oracle = label;
		ltc_frame_set_parity(&oracle, LTC_TV_525_60);
		label.biphase_mark_phase_correction =
			(unsigned int)(oracle.biphase_mark_phase_correction ^ 1u);
	}
	before = label;
	{
		/* Independent waveform oracle uses the same required parity
		 * correction rule applied to a copy. */
		LTCFrame oracle = label;
		ltc_frame_set_parity(&oracle, LTC_TV_525_60);
		TASK_CHECK(oracle.biphase_mark_phase_correction ==
				(unsigned int)(before.biphase_mark_phase_correction ^ 1u));
		ck_label_bits(&oracle, bits);
	}
	for (i = 0; i < 80; ++i) send[i] = bits[i]; /* forward */

	span = (size_t)(target_c.edge[80] - target_c.edge[0]);
	TASK_CHECK(span >= 160 && span <= CK_RENDER_CAP);
	TASK_CHECK(ltc_encoder_render_clocked(&label, &target_c, LTC_TV_525_60,
				0, CK_LO, CK_HI, g_render, span) == 0);
	/* Caller's object is untouched (stale parity bit and all fields). */
	TASK_CHECK(memcmp(&label, &before, sizeof(label)) == 0);

	TASK_CHECK(ck_check_waveform(g_render, span, &target_c, send, CK_LO, CK_HI) == 0);

	/* The same measured grid with the 25 fps standard: parity moves to
	 * bit 59 (binary_group_flag_bit2); the renderer must correct there
	 * too and produce a grid-exact waveform. */
	{
		LTCFrame l2, o2;
		unsigned char b2[80], s2[80];
		ck_new_label(&l2, 0xbffcu);
		o2 = l2;
		ltc_frame_set_parity(&o2, LTC_TV_625_50);
		ck_label_bits(&o2, b2);
		for (i = 0; i < 80; ++i) s2[i] = b2[i];
		TASK_CHECK(ltc_encoder_render_clocked(&l2, &target_c, LTC_TV_625_50,
					0, CK_LO, CK_HI, g_render2, span) == 0);
		TASK_CHECK(ck_check_waveform(g_render2, span, &target_c, s2, CK_LO, CK_HI) == 0);
		TASK_CHECK(ck_wire_parity_even(&o2));
	}

	/* Splice into the recording on the absolute grid coordinates. */
	rel0 = (size_t)(target_c.edge[0] - origin);
	rel1 = (size_t)(target_c.edge[80] - origin);
	TASK_CHECK(rel1 - rel0 == span);
	TASK_CHECK(rel1 <= n);
	TASK_CHECK(g_render[0] == g_audio_orig[rel0]); /* left polarity seamless */
	memcpy(g_audio + rel0, g_render, span);
	/* Right splice point keeps a boundary transition to the unchanged
	 * next frame (parity-corrected word phase). */
	TASK_CHECK(g_audio[rel1] != g_render[span - 1]);

	/* Every sample outside the replaced region is byte-identical. */
	for (i = 0; i < (int)n; ++i) {
		if (i < (int)rel0 || i >= (int)rel1) {
			TASK_CHECK(g_audio[i] == g_audio_orig[i]);
		}
	}

	TASK_CHECK(ck_readback_contains_new(g_audio, n, origin, 317, 0) == 0);
	return 0;
}

static int case_rl_reverse(void) {
	ck_ref_frame ref[CK_NF];
	LTCFrameExt frames[CK_NF + 2];
	LTCFrameClock clocks[CK_NF + 2];
	LTCFrameClock target_c;
	LTCFrame label_a, label_b;
	unsigned char bits[80], send[80], out_a[CK_RENDER_CAP], out_b[CK_RENDER_CAP];
	size_t n, span, rel0, rel1;
	ltc_off_t origin = 0;
	LTCDecoder *d;
	int nr = 0, r, i, idx = -1;

	n = ck_build(g_audio, origin, 1, 0, LTC_TV_525_60, ref, 40);
	memcpy(g_audio_orig, g_audio, n);

	d = ltc_decoder_create(1920, 16);
	ck_feed(d, g_audio, n, origin, 1);
	while (ltc_decoder_read_clocked(d, &frames[nr], &clocks[nr]) > 0) {
		++nr;
	}
	ltc_decoder_free(d);
	TASK_CHECK(nr >= 6);

	for (r = 0; r < nr; ++r) {
		if (frames[r].ltc.frame_units == 3 && clocks[r].valid &&
				frames[r].reverse != 0) {
			target_c = clocks[r];
			idx = r;
			break;
		}
	}
	TASK_CHECK(idx >= 0);

	/* The reverse-decoded representation is 0xFCBF; the renderer must
	 * accept it and normalize the sync.  Also accept 0xBFFC and prove
	 * both encodings yield the identical waveform. */
	ck_new_label(&label_a, 0xfcbfu);
	ck_new_label(&label_b, 0xbffcu);
	{
		/* Oracle bits include the parity correction the renderer must
		 * apply to its private copy (standard 525/60 -> bit 27). */
		LTCFrame oracle = label_a;
		ltc_frame_set_parity(&oracle, LTC_TV_525_60);
		TASK_CHECK(ck_wire_parity_even(&oracle));
		ck_label_bits(&oracle, bits);
	}
	for (i = 0; i < 80; ++i) send[i] = bits[79 - i]; /* reverse send order */

	span = (size_t)(target_c.edge[80] - target_c.edge[0]);
	TASK_CHECK(span >= 160 && span <= CK_RENDER_CAP);
	TASK_CHECK(ltc_encoder_render_clocked(&label_a, &target_c, LTC_TV_525_60,
				1, CK_LO, CK_HI, out_a, span) == 0);
	TASK_CHECK(ltc_encoder_render_clocked(&label_b, &target_c, LTC_TV_525_60,
				1, CK_LO, CK_HI, out_b, span) == 0);
	TASK_CHECK(memcmp(out_a, out_b, span) == 0);
	TASK_CHECK(ck_check_waveform(out_a, span, &target_c, send, CK_LO, CK_HI) == 0);

	rel0 = (size_t)(target_c.edge[0] - origin);
	rel1 = (size_t)(target_c.edge[80] - origin);
	TASK_CHECK(rel1 - rel0 == span && rel1 <= n);
	memcpy(g_audio + rel0, out_a, span);
	for (i = 0; i < (int)n; ++i) {
		if (i < (int)rel0 || i >= (int)rel1) {
			TASK_CHECK(g_audio[i] == g_audio_orig[i]);
		}
	}
	TASK_CHECK(ck_readback_contains_new(g_audio, n, origin, 317, 1) == 0);
	return 0;
}

/* Sentinel helper: every failing call must leave the whole output buffer
 * untouched and return -1. */
static int ck_expect_rejected(const LTCFrame *label, const LTCFrameClock *clk,
		enum LTC_TV_STANDARD std, int rev, ltcsnd_sample_t lo,
		ltcsnd_sample_t hi, unsigned char *out, size_t len) {
	memset(g_sentinel, CK_MARKER, sizeof(g_sentinel));
	int rc = ltc_encoder_render_clocked(label, clk, std, rev, lo, hi,
			out ? out : g_sentinel, len);
	TASK_CHECK(rc == -1);
	if (out) {
		size_t check_len = len < sizeof(g_sentinel) ? len : sizeof(g_sentinel);
		size_t i;
		for (i = 0; i < check_len; ++i) {
			TASK_CHECK(g_sentinel[i] == CK_MARKER);
		}
	}
	return 0;
}

static int case_rl_sentinels(void) {
	LTCFrame label;
	LTCFrameClock clk, bad;
	unsigned char *out = g_sentinel;
	size_t good_span = 1600; /* edge[k] = k*20 -> 80*20 */
	int k;

	ck_new_label(&label, 0xbffcu);

	memset(&clk, 0, sizeof(clk));
	clk.valid = 1;
	clk.start_high = 1;
	for (k = 0; k <= 80; ++k) clk.edge[k] = (ltc_off_t)(k * 20);

	/* Baseline valid render into a real buffer succeeds. */
	TASK_CHECK(ltc_encoder_render_clocked(&label, &clk, LTC_TV_525_60, 0,
				CK_LO, CK_HI, g_render, good_span) == 0);

	/* NULL pointers. */
	TASK_CHECK(ltc_encoder_render_clocked(NULL, &clk, LTC_TV_525_60, 0,
				CK_LO, CK_HI, out, good_span) == -1);
	TASK_CHECK(ltc_encoder_render_clocked(&label, NULL, LTC_TV_525_60, 0,
				CK_LO, CK_HI, out, good_span) == -1);
	TASK_CHECK(ltc_encoder_render_clocked(&label, &clk, LTC_TV_525_60, 0,
				CK_LO, CK_HI, NULL, good_span) == -1);

	/* Every other invalid argument leaves the sentinel untouched. */
	memset(&bad, 0, sizeof(bad));
	memcpy(&bad, &clk, sizeof(clk));
	bad.valid = 0;
	TASK_CHECK(ck_expect_rejected(&label, &bad, LTC_TV_525_60, 0,
				CK_LO, CK_HI, out, good_span) == 0);

	memcpy(&bad, &clk, sizeof(clk));
	bad.start_high = 2;
	TASK_CHECK(ck_expect_rejected(&label, &bad, LTC_TV_525_60, 0,
				CK_LO, CK_HI, out, good_span) == 0);

	memcpy(&bad, &clk, sizeof(clk));
	bad.edge[5] = bad.edge[4]; /* non-increasing */
	TASK_CHECK(ck_expect_rejected(&label, &bad, LTC_TV_525_60, 0,
				CK_LO, CK_HI, out, good_span) == 0);

	memcpy(&bad, &clk, sizeof(clk));
	bad.edge[7] = bad.edge[6] + 1; /* width 1 (< 2) */
	TASK_CHECK(ck_expect_rejected(&label, &bad, LTC_TV_525_60, 0,
				CK_LO, CK_HI, out, good_span) == 0);

	TASK_CHECK(ck_expect_rejected(&label, &clk, (enum LTC_TV_STANDARD)99, 0,
				CK_LO, CK_HI, out, good_span) == 0);
	TASK_CHECK(ck_expect_rejected(&label, &clk, LTC_TV_525_60, 2,
				CK_LO, CK_HI, out, good_span) == 0);
	TASK_CHECK(ck_expect_rejected(&label, &clk, LTC_TV_525_60, 0,
				128, CK_HI, out, good_span) == 0);  /* low not < 128 */
	TASK_CHECK(ck_expect_rejected(&label, &clk, LTC_TV_525_60, 0,
				CK_LO, 128, out, good_span) == 0);  /* high not > 128 */
	TASK_CHECK(ck_expect_rejected(&label, &clk, LTC_TV_525_60, 0,
				129, 200, out, good_span) == 0);
	TASK_CHECK(ck_expect_rejected(&label, &clk, LTC_TV_525_60, 0,
				CK_LO, 127, out, good_span) == 0);

	{
		LTCFrame weird = label;
		weird.sync_word = 0x1234;
		TASK_CHECK(ck_expect_rejected(&weird, &clk, LTC_TV_525_60, 0,
					CK_LO, CK_HI, out, good_span) == 0);
	}

	/* Length mismatch (both directions). */
	TASK_CHECK(ck_expect_rejected(&label, &clk, LTC_TV_525_60, 0,
				CK_LO, CK_HI, out, good_span - 1) == 0);
	TASK_CHECK(ck_expect_rejected(&label, &clk, LTC_TV_525_60, 0,
				CK_LO, CK_HI, out, good_span + 1) == 0);

	/* Extreme signed positions: span arithmetic must be overflow safe and
	 * the mismatched length rejects before any write. */
	memset(&bad, 0, sizeof(bad));
	bad.valid = 1;
	bad.start_high = 0;
	bad.edge[0] = (ltc_off_t)0x8000000000000000LL; /* LLONG_MIN */
	for (k = 1; k <= 79; ++k) {
		bad.edge[k] = bad.edge[0] + (ltc_off_t)k * 1000;
	}
	bad.edge[80] = (ltc_off_t)0x7fffffffffffffffLL; /* LLONG_MAX */
	TASK_CHECK(ck_expect_rejected(&label, &bad, LTC_TV_525_60, 0,
				CK_LO, CK_HI, out, 123) == 0);

	/* The sentinel buffer used across the matrix must still be fully
	 * intact after the final rejected call. */
	{
		size_t i;
		for (i = 0; i < sizeof(g_sentinel); ++i) {
			TASK_CHECK(g_sentinel[i] == CK_MARKER);
		}
	}
	return 0;
}

/* -----------------------------------------------------------------------
 * queue_pairing group
 * --------------------------------------------------------------------- */

static int case_qp_alternate(void) {
	ck_ref_frame ref[CK_NF];
	size_t n = ck_build(g_audio, 0, 0, 0, LTC_TV_525_60, ref, 40);
	LTCDecoder *d;
	LTCFrameExt f;
	LTCFrameClock c;
	size_t at = 0;
	int consumed = 0, clocked_reads = 0, plain_reads = 0;
	int use_clocked = 1; /* strictly alternate the two read entry points */
	int exp_tags[CK_NF + 2], exp_n = 0, seq = 0;

	/* Reference queue order from a plain decoder on the same recording
	 * (the first lock-in frame may be absent; order is still the stream
	 * order of the captured tags). */
	{
		LTCDecoder *rd = ltc_decoder_create(1920, 16);
		LTCFrameExt rf;
		TASK_CHECK(rd != NULL);
		ck_feed(rd, g_audio, n, 0, 317);
		while (ltc_decoder_read(rd, &rf)) {
			TASK_CHECK(exp_n < CK_NF + 2);
			exp_tags[exp_n++] = (int)rf.ltc.frame_units;
		}
		ltc_decoder_free(rd);
	}
	TASK_CHECK(exp_n >= 6);

	d = ltc_decoder_create(1920, 2); /* tiny ring -> wrap */
	TASK_CHECK(d != NULL);
	/* Feed in small chunks and drain after each one, alternating the two
	 * read APIs per call.  The tiny ring wraps many times. */
	while (at < n) {
		size_t chunk = 50;
		if (chunk > n - at) chunk = n - at;
		ltc_decoder_write(d, g_audio + at, chunk, (ltc_off_t)at);
		at += chunk;
		for (;;) {
			int rc;
			if (use_clocked) {
				rc = ltc_decoder_read_clocked(d, &f, &c);
				if (rc == 1) {
					int tag = (int)f.ltc.frame_units;
					++clocked_reads;
					TASK_CHECK(seq < exp_n);
					TASK_CHECK(tag == exp_tags[seq]);
					if (c.valid) {
						int k, ok = 1;
						for (k = 0; k <= 80; ++k) {
							if (c.edge[k] != ref[tag].grid[k]) ok = 0;
						}
						TASK_CHECK(ok);
						TASK_CHECK(c.start_high ==
								(unsigned char)ref[tag].start_high);
					}
					++seq;
					++consumed;
				}
			} else {
				rc = ltc_decoder_read(d, &f);
				if (rc == 1) {
					++plain_reads;
					TASK_CHECK(seq < exp_n);
					TASK_CHECK((int)f.ltc.frame_units == exp_tags[seq]);
					++seq;
					++consumed;
				}
			}
			use_clocked ^= 1;
			if (rc == 0) break;
			TASK_CHECK(rc == 1);
		}
	}
	ltc_decoder_free(d);
	TASK_CHECK(consumed == exp_n);
	TASK_CHECK(seq == exp_n);
	TASK_CHECK(clocked_reads > 0 && plain_reads > 0);
	/* The tiny ring and repeated wrap must not desynchronize pairing:
	 * every clocked read above matched its own frame's reference grid. */
	return 0;
}

static int case_qp_flush(void) {
	ck_ref_frame ref[CK_NF];
	size_t n = ck_build(g_audio, 0, 0, 0, LTC_TV_525_60, ref, 40);
	LTCDecoder *d = ltc_decoder_create(1920, 16);
	LTCFrameExt f;
	LTCFrameClock c;
	int total = 0;

	TASK_CHECK(d != NULL);

	/* Phase 1: only the first ~1000 samples (mid first frame) arrive;
	 * flush clears completed outputs (none) and must not lose the
	 * edges currently being collected. */
	ck_feed(d, g_audio, 1000, 0, 1000);
	TASK_CHECK(ltc_decoder_queue_length(d) == 0);
	ltc_decoder_queue_flush(d);
	TASK_CHECK(ltc_decoder_queue_length(d) == 0);

	/* Continue with the rest in varied chunks; all frames still decode
	 * with exact grids. */
	ck_feed(d, g_audio + 1000, n - 1000, 0 + 1000, 317);
	while (ltc_decoder_read_clocked(d, &f, &c) > 0) {
		int tag = f.ltc.frame_units, k;
		++total;
		if (c.valid && tag >= 1 && tag < CK_NF - 1) {
			for (k = 0; k <= 80; ++k) {
				TASK_CHECK(c.edge[k] == ref[tag].grid[k]);
			}
		}
	}
	/* Splitting the feed at the half-frame point and flushing the empty
	 * queue must still yield every internal frame with exact grids
	 * (the first lock-in frame may be absent, as elsewhere). */
	TASK_CHECK(total >= 6);
	ltc_decoder_free(d);

	/* Phase 2: queue some completed frames, consume one, flush the rest;
	 * then feed the tail and confirm the in-progress edge collection
	 * survives and decoding resumes. */
	d = ltc_decoder_create(1920, 16);
	TASK_CHECK(d != NULL);
	ck_feed(d, g_audio, 4000, 0, 4000); /* about two frames + boundary */
	{
		int ql = ltc_decoder_queue_length(d);
		TASK_CHECK(ql >= 1);
		TASK_CHECK(ltc_decoder_read_clocked(d, &f, &c) == 1);
	}
	ltc_decoder_queue_flush(d);
	TASK_CHECK(ltc_decoder_queue_length(d) == 0);
	TASK_CHECK(ltc_decoder_read(d, &f) == 0);
	ck_feed(d, g_audio + 4000, n - 4000, 4000, 1025);
	total = 0;
	while (ltc_decoder_read(d, &f)) {
		++total;
		TASK_CHECK(f.ltc.user1 == 10 && f.ltc.user8 == 11);
	}
	/* Remaining frames after the flush point are still recovered. */
	TASK_CHECK(total >= 4);
	ltc_decoder_free(d);
	return 0;
}

/* -----------------------------------------------------------------------
 * Task registration (driver.c provides main)
 * --------------------------------------------------------------------- */

const struct task_case task_cases[] = {
	{ "measured_grid", "forward_uneven_chunks_origin", case_mg_forward },
	{ "measured_grid", "polarity_inversion",          case_mg_invert },
	{ "measured_grid", "reverse_grids",               case_mg_reverse },
	{ "relabel",       "forward_splice_readback",     case_rl_forward },
	{ "relabel",       "reverse_splice_readback",     case_rl_reverse },
	{ "relabel",       "invalid_params_sentinels",    case_rl_sentinels },
	{ "queue_pairing", "alternating_reads_wrap",      case_qp_alternate },
	{ "queue_pairing", "flush_half_frame",            case_qp_flush },
};

const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
