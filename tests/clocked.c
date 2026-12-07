/*
 * Task regression for the measured-grid clocked LTC path:
 *   - measured_grid : hand-built independent BMC sources, exact 81-edge grids
 *   - relabel       : render a new label onto a decoded grid, independently
 *                     verify the waveform, splice it back and read with the
 *                     production decoder
 *   - queue_pairing : alternating plain/clocked reads, ring wrap, half-frame
 *                     flush
 *
 * The main recording inputs are constructed by hand (raw 10-byte labels and
 * an independent BMC writer with recorded boundaries); the library encoder
 * is never used to generate them.  This file provides task_cases only and
 * intentionally has no main() (task_support/driver.c provides it).
 */

#include "ltc.h"
#include "task_support/check.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ------------------------------------------------------------------ */
/* Hand-written independent BMC source construction                    */
/* ------------------------------------------------------------------ */

#define TC_NTAG 8
#define TC_MAX_SAMPLES 96000
#define TC_LO 38
#define TC_HI 218

typedef struct {
	ltc_off_t edge[LTC_FRAME_BIT_COUNT + 1]; /* local-axis sample offsets */
	unsigned char start_sample;               /* actual sample at edge[0] */
	int bits[LTC_FRAME_BIT_COUNT];             /* forward tx bits used */
} TcGrid;

typedef struct {
	unsigned char audio[TC_MAX_SAMPLES];
	size_t total;
	ltc_off_t origin;
	int widths[LTC_FRAME_BIT_COUNT];
	TcGrid grid[TC_NTAG];
	unsigned char raw[TC_NTAG][10];
	int invert;
} TcSource;

/* Deterministic smooth width walk in [16,32], adjacent difference <= 2,
 * deliberately including odd widths. */
static void tc_make_widths(int widths[LTC_FRAME_BIT_COUNT], unsigned seed) {
	int w = 20;
	int b;
	for (b = 0; b < LTC_FRAME_BIT_COUNT; ++b) {
		int step;
		widths[b] = w;
		step = (int)((b * 7 + seed * 13 + 3) % 5) - 2; /* -2..2 */
		w += step;
		if (w < 16) w = 16;
		if (w > 32) w = 32;
	}
}

/* Build a canonical forward on-air 10-byte label with hand-computed even
 * parity (parity bit 27 for the 30/24 fps standards, bit 59 for 25 fps). */
static void tc_make_raw(unsigned char raw[10], int tag, unsigned user,
		enum LTC_TV_STANDARD standard) {
	int pbit = (standard == LTC_TV_625_50) ? 59 : 27;
	int ones = 0;
	int b;
	memset(raw, 0, 10);

	raw[0] = (unsigned char)(tag & 0x0F) | (unsigned char)((user & 0x0F) << 4);
	raw[1] = (unsigned char)((tag / 10) & 0x03) | (unsigned char)(((user >> 4) & 0x0F) << 4);
	raw[2] = (unsigned char)(tag % 10) | (unsigned char)(((user >> 8) & 0x0F) << 4);
	raw[3] = (unsigned char)((1 + tag) % 10) | (unsigned char)(((user >> 12) & 0x0F) << 4);
	raw[4] = (unsigned char)((2 + tag) % 10) | (unsigned char)(((user >> 16) & 0x0F) << 4);
	raw[5] = (unsigned char)((tag / 10) & 0x07) | (unsigned char)(((user >> 20) & 0x0F) << 4);
	raw[6] = (unsigned char)(tag % 10) | (unsigned char)(((user >> 24) & 0x0F) << 4);
	raw[7] = (unsigned char)((1 + tag / 10) & 0x03) | (unsigned char)(((user >> 28) & 0x0F) << 4);
	raw[8] = 0xFC;
	raw[9] = 0xBF;

	raw[pbit / 8] &= (unsigned char)~(1u << (pbit % 8));
	for (b = 0; b < 80; ++b) {
		ones += (raw[b / 8] >> (b % 8)) & 1;
	}
	if (ones & 1) {
		raw[pbit / 8] |= (unsigned char)(1u << (pbit % 8));
	}
}

static unsigned tc_tag_user(int tag) {
	return (unsigned)(0x10000000u + (unsigned)tag * 0x01010101u);
}

/* Append one continuous BMC tag; the logical level carries across tags so
 * frame boundaries are shared.  Records the exact boundary grid. */
static void tc_append_tag(TcSource *s, int tag) {
	TcGrid *g = &s->grid[tag];
	const unsigned char *raw = s->raw[tag];
	int level = s->invert ? 1 : 0; /* placeholder, replaced per-cell below */
	/* The carried level is kept in s->audio history via a static-ish field;
	 * instead track it through s->total using the last sample. */
	(void)level;
	{
		int cur_level;
		int b;
		if (s->total == 0) {
			cur_level = s->invert ? 0 : 0; /* before the first boundary flip */
		} else {
			cur_level = (s->audio[s->total - 1] >= 128) ? 1 : 0;
			if (s->invert) cur_level = !cur_level; /* stored voltage -> logical */
		}
		for (b = 0; b < 80; ++b) {
			int w = s->widths[b];
			int one = (raw[b / 8] >> (b % 8)) & 1;
			int j;
			g->edge[b] = (ltc_off_t)s->total;
			g->bits[b] = one;
			cur_level = !cur_level; /* bit-start boundary flip */
			if (b == 0) {
				g->start_sample = 0; /* filled after writing sample 0 */
			}
			for (j = 0; j < w; ++j) {
				unsigned char v;
				if (one && j == w / 2) {
					cur_level = !cur_level; /* mid-bit flip at floor(w/2) */
				}
				v = (unsigned char)(cur_level ? TC_HI : TC_LO);
				if (s->invert) {
					v = (unsigned char)(cur_level ? TC_LO : TC_HI);
				}
				s->audio[s->total++] = v;
				if (b == 0 && j == 0) {
					g->start_sample = v;
				}
			}
		}
		g->edge[80] = (ltc_off_t)s->total;
	}
}

/* Build the full continuous source: NTAG tags plus a final boundary + run so
 * the last tag's end edge is present. */
static void tc_build(TcSource *s, enum LTC_TV_STANDARD standard, int invert, unsigned seed) {
	int t;
	memset(s, 0, sizeof(*s));
	s->invert = invert;
	s->origin = ((ltc_off_t)1 << 33) + 317;
	tc_make_widths(s->widths, seed);
	for (t = 0; t < TC_NTAG; ++t) {
		tc_make_raw(s->raw[t], t, tc_tag_user(t), standard);
	}
	for (t = 0; t < TC_NTAG; ++t) {
		tc_append_tag(s, t);
	}
	/* Extra boundary after the last tag and a short constant run. */
	{
		int cur_level = (s->audio[s->total - 1] >= 128) ? 1 : 0;
		int i;
		if (s->invert) cur_level = !cur_level;
		cur_level = !cur_level;
		for (i = 0; i < 24; ++i) {
			unsigned char v = (unsigned char)(cur_level ? TC_HI : TC_LO);
			if (s->invert) v = (unsigned char)(cur_level ? TC_LO : TC_HI);
			s->audio[s->total++] = v;
		}
	}
}

static void tc_feed(LTCDecoder *d, const unsigned char *buf, size_t n,
		ltc_off_t origin, size_t chunk) {
	size_t at = 0;
	while (at < n) {
		size_t cn = chunk;
		if (cn > n - at) cn = n - at;
		ltc_decoder_write(d, (ltcsnd_sample_t *)(buf + at), cn, origin + (ltc_off_t)at);
		at += cn;
	}
}

/* Reverse a source buffer into out (sample-axis reversal). */
static void tc_reverse(const TcSource *s, unsigned char *out) {
	size_t j;
	for (j = 0; j < s->total; ++j) {
		out[j] = s->audio[s->total - 1 - j];
	}
}

/* Expected R-axis grid for a reversed source: boundary sample indices map
 * E_R[b] = N - E_fwd[tag][80-b]. */
static ltc_off_t tc_rev_edge(const TcSource *s, int tag, int b) {
	return (ltc_off_t)(s->total - (size_t)s->grid[tag].edge[80 - b]);
}

/* ------------------------------------------------------------------ */
/* Independent label bits + waveform checker                           */
/* ------------------------------------------------------------------ */

/* Test-side independent mapping of an LTCFrame to forward tx bits, with
 * hand parity correction per standard.  Deliberately written from the
 * ltc.h field semantics rather than calling the library mapping. */
static void tc_expected_bits(const LTCFrame *f, enum LTC_TV_STANDARD standard, int bits[80]) {
	int pbit = (standard == LTC_TV_625_50) ? 59 : 27;
	int ones = 0;
	int b;
	memset(bits, 0, 80 * sizeof(int));

	bits[0] = f->frame_units & 1; bits[1] = (f->frame_units >> 1) & 1;
	bits[2] = (f->frame_units >> 2) & 1; bits[3] = (f->frame_units >> 3) & 1;
	bits[4] = f->user1 & 1; bits[5] = (f->user1 >> 1) & 1;
	bits[6] = (f->user1 >> 2) & 1; bits[7] = (f->user1 >> 3) & 1;
	bits[8] = f->frame_tens & 1; bits[9] = (f->frame_tens >> 1) & 1;
	bits[10] = f->dfbit & 1; bits[11] = f->col_frame & 1;
	bits[12] = f->user2 & 1; bits[13] = (f->user2 >> 1) & 1;
	bits[14] = (f->user2 >> 2) & 1; bits[15] = (f->user2 >> 3) & 1;
	bits[16] = f->secs_units & 1; bits[17] = (f->secs_units >> 1) & 1;
	bits[18] = (f->secs_units >> 2) & 1; bits[19] = (f->secs_units >> 3) & 1;
	bits[20] = f->user3 & 1; bits[21] = (f->user3 >> 1) & 1;
	bits[22] = (f->user3 >> 2) & 1; bits[23] = (f->user3 >> 3) & 1;
	bits[24] = f->secs_tens & 1; bits[25] = (f->secs_tens >> 1) & 1;
	bits[26] = (f->secs_tens >> 2) & 1;
	bits[27] = f->biphase_mark_phase_correction & 1;
	bits[28] = f->user4 & 1; bits[29] = (f->user4 >> 1) & 1;
	bits[30] = (f->user4 >> 2) & 1; bits[31] = (f->user4 >> 3) & 1;
	bits[32] = f->mins_units & 1; bits[33] = (f->mins_units >> 1) & 1;
	bits[34] = (f->mins_units >> 2) & 1; bits[35] = (f->mins_units >> 3) & 1;
	bits[36] = f->user5 & 1; bits[37] = (f->user5 >> 1) & 1;
	bits[38] = (f->user5 >> 2) & 1; bits[39] = (f->user5 >> 3) & 1;
	bits[40] = f->mins_tens & 1; bits[41] = (f->mins_tens >> 1) & 1;
	bits[42] = (f->mins_tens >> 2) & 1;
	bits[43] = f->binary_group_flag_bit0 & 1;
	bits[44] = f->user6 & 1; bits[45] = (f->user6 >> 1) & 1;
	bits[46] = (f->user6 >> 2) & 1; bits[47] = (f->user6 >> 3) & 1;
	bits[48] = f->hours_units & 1; bits[49] = (f->hours_units >> 1) & 1;
	bits[50] = (f->hours_units >> 2) & 1; bits[51] = (f->hours_units >> 3) & 1;
	bits[52] = f->user7 & 1; bits[53] = (f->user7 >> 1) & 1;
	bits[54] = (f->user7 >> 2) & 1; bits[55] = (f->user7 >> 3) & 1;
	bits[56] = f->hours_tens & 1; bits[57] = (f->hours_tens >> 1) & 1;
	bits[58] = f->binary_group_flag_bit1 & 1;
	bits[59] = f->binary_group_flag_bit2 & 1;
	bits[60] = f->user8 & 1; bits[61] = (f->user8 >> 1) & 1;
	bits[62] = (f->user8 >> 2) & 1; bits[63] = (f->user8 >> 3) & 1;
	{
		static const int sync[16] = {0,0,1,1,1,1,1,1,1,1,1,1,1,1,0,1};
		for (b = 0; b < 16; ++b) bits[64 + b] = sync[b];
	}
	/* Independent even-parity correction at the standard's parity position. */
	bits[pbit] = 0;
	for (b = 0; b < 80; ++b) ones += bits[b];
	if (ones & 1) bits[pbit] = 1;
}

/* Independent reference renderer following the stated grid/BMC rule. */
static void tc_expected_wave(const int bits[80], const LTCFrameClock *clk, int reverse,
		unsigned char *out, unsigned char hi, unsigned char lo) {
	size_t off = 0;
	int level = clk->start_high;
	int b;
	for (b = 0; b < 80; ++b) {
		size_t w = (size_t)(clk->edge[b + 1] - clk->edge[b]);
		size_t mid = w / 2;
		int bit = reverse ? bits[79 - b] : bits[b];
		size_t j;
		for (j = 0; j < w; ++j) {
			if (bit && j == mid) level = !level;
			out[off++] = (unsigned char)(level ? hi : lo);
		}
		if (b + 1 < 80) level = !level;
	}
}

/* Verify the rendered buffer against the grid: byte equality with the
 * independent reference plus an exact set of transition positions and
 * boundary/mid polarities.  Returns 0 on success. */
static int tc_verify_render(const unsigned char *rend, size_t length,
		const int bits[80], const LTCFrameClock *clk, int reverse,
		unsigned char hi, unsigned char lo) {
	static unsigned char expect[4096];
	size_t span = (size_t)(clk->edge[80] - clk->edge[0]);
	size_t k;
	int b;
	if (span != length || length > sizeof(expect)) {
		fprintf(stderr, "verify: bad span %zu length %zu\n", span, length);
		return 1;
	}
	tc_expected_wave(bits, clk, reverse, expect, hi, lo);
	if (memcmp(rend, expect, length) != 0) {
		for (k = 0; k < length; ++k) {
			if (rend[k] != expect[k]) {
				fprintf(stderr, "verify: sample %zu rend=%u expect=%u\n", k, rend[k], expect[k]);
				break;
			}
		}
		return 1;
	}
	/* First sample polarity is exactly start_high mapped to hi/lo. */
	if (rend[0] != (clk->start_high ? hi : lo)) {
		fprintf(stderr, "verify: start polarity wrong\n");
		return 1;
	}
	/* Exact transition-position set within the buffer. */
	for (k = 1; k < length; ++k) {
		int is_trans = rend[k] != rend[k - 1];
		int expected_trans = 0;
		for (b = 1; b < 80; ++b) {
			size_t base = (size_t)(clk->edge[b] - clk->edge[0]);
			if ((size_t)k == base) expected_trans = 1; /* cell b start boundary */
		}
		for (b = 0; b < 80; ++b) {
			size_t base = (size_t)(clk->edge[b] - clk->edge[0]);
			size_t w = (size_t)(clk->edge[b + 1] - clk->edge[b]);
			int bit = reverse ? bits[79 - b] : bits[b];
			if (bit && (size_t)k == base + w / 2) expected_trans = 1; /* mid */
		}
		if (is_trans != expected_trans) {
			fprintf(stderr, "verify: transition at k=%zu is=%d expected=%d\n",
					k, is_trans, expected_trans);
			return 1;
		}
	}
	/* Every boundary transition toggles and the level at each boundary
	 * matches the independent reference (boundary polarity check). */
	for (b = 1; b < 80; ++b) {
		size_t base = (size_t)(clk->edge[b] - clk->edge[0]);
		if (rend[base] == rend[base - 1]) {
			fprintf(stderr, "verify: missing boundary toggle at bit %d\n", b);
			return 1;
		}
	}
	return 0;
}

/* Build a distinctive replacement label. */
static void tc_set_user(LTCFrame *f, unsigned long data) {
	f->user1 = (unsigned int)(data & 0xF); data >>= 4;
	f->user2 = (unsigned int)(data & 0xF); data >>= 4;
	f->user3 = (unsigned int)(data & 0xF); data >>= 4;
	f->user4 = (unsigned int)(data & 0xF); data >>= 4;
	f->user5 = (unsigned int)(data & 0xF); data >>= 4;
	f->user6 = (unsigned int)(data & 0xF); data >>= 4;
	f->user7 = (unsigned int)(data & 0xF); data >>= 4;
	f->user8 = (unsigned int)(data & 0xF);
}

static void tc_new_frame(LTCFrame *f, enum LTC_TV_STANDARD standard, int reverse) {
	(void)standard;
	(void)reverse;
	memset(f, 0, sizeof(*f));
	f->frame_units = 7;
	f->frame_tens = 0;
	f->secs_units = 2;
	f->secs_tens = 1;   /* 12 s */
	f->mins_units = 5;
	f->mins_tens = 3;   /* 35 min */
	f->hours_units = 8;
	f->hours_tens = 1;  /* 18 h */
	tc_set_user(f, 0x12345678ul);
	f->sync_word = 0xBFFC;
}

/* ------------------------------------------------------------------ */
/* Group: measured_grid                                                */
/* ------------------------------------------------------------------ */

static int tc_check_forward_grid(TcSource *s, size_t chunk, int want_tag) {
	LTCDecoder *d = ltc_decoder_create(1920, 16);
	LTCFrameExt f;
	LTCFrameClock c;
	int nf = 0;
	int rc = 0;
	(void)want_tag;
	if (!d) return 1;
	tc_feed(d, s->audio, s->total, s->origin, chunk);
	while (ltc_decoder_read_clocked(d, &f, &c) == 1) {
		int tag = f.ltc.frame_units;
		int b;
		if (tag < 0 || tag >= TC_NTAG) { rc = 1; break; }
		/* Label identity against the hand-written raw label. */
		if (f.ltc.user1 != (s->raw[tag][0] & 0x0F0) >> 4 ||
				ltc_frame_get_user_bits(&f.ltc) != tc_tag_user(tag)) {
			fprintf(stderr, "grid: tag %d label mismatch user=%lu want=%u\n",
					tag, ltc_frame_get_user_bits(&f.ltc), tc_tag_user(tag));
			rc = 1;
		}
		if (tag == 0 && c.valid == 0) {
			/* Stream start with no preceding boundary sample: insufficient
			 * history, frame still delivered but clock invalid/zeroed. */
			TASK_CHECK(c.start_high == 0);
			for (b = 0; b <= 80; ++b) TASK_CHECK(c.edge[b] == 0);
		} else {
			/* Every stable frame (and tag 0 whenever the acquisition edge
			 * at sample 0 was captured) must give the exact grid. */
			unsigned char ref_sh = s->audio[s->grid[tag].edge[0]];
			TASK_CHECK(c.valid == 1);
			TASK_CHECK(c.start_high == (ref_sh >= 128 ? 1 : 0));
			for (b = 0; b <= 80; ++b) {
				ltc_off_t want = s->origin + s->grid[tag].edge[b];
				if (c.edge[b] != want) {
					fprintf(stderr, "grid: tag %d edge[%d] got=%lld want=%lld chunk=%zu\n",
							tag, b, (long long)c.edge[b], (long long)want, chunk);
					rc = 1;
				}
			}
		}
		++nf;
	}
	TASK_CHECK(nf == TC_NTAG);
	ltc_decoder_free(d);
	return rc;
}

static int case_measured_forward(void) {
	TcSource s;
	tc_build(&s, LTC_TV_525_60, 0 /* normal polarity */, 1);
	/* Huge absolute origin (well above 2^32) and 317-sample chunking. */
	s.origin = ((ltc_off_t)1 << 33) + 317;
	TASK_CHECK(tc_check_forward_grid(&s, 317, 4) == 0);
	return 0;
}

static int case_measured_chunks_polarity(void) {
	TcSource s;
	/* Polarity inversion + one-sample chunking + origin beyond 2^40. */
	tc_build(&s, LTC_TV_625_50, 1 /* inverted levels */, 7);
	s.origin = ((ltc_off_t)1 << 40) + 5;
	TASK_CHECK(tc_check_forward_grid(&s, 1, -1) == 0);

	/* 1025-sample chunking, normal polarity, another huge origin. */
	tc_build(&s, LTC_TV_525_60, 0, 23);
	s.origin = ((ltc_off_t)1 << 35) + 1025;
	TASK_CHECK(tc_check_forward_grid(&s, 1025, -1) == 0);
	return 0;
}

static int case_measured_reverse(void) {
	TcSource s;
	static unsigned char raudio[TC_MAX_SAMPLES];
	LTCDecoder *d;
	LTCFrameExt f;
	LTCFrameClock c;
	int nf = 0;
	int rc = 0;
	tc_build(&s, LTC_TV_525_60, 0, 11);
	s.origin = ((ltc_off_t)1 << 33) + 123;
	tc_reverse(&s, raudio);

	d = ltc_decoder_create(1920, 16);
	TASK_CHECK(d != NULL);
	tc_feed(d, raudio, s.total, s.origin, 317);
	while (ltc_decoder_read_clocked(d, &f, &c) == 1) {
		int tag = f.ltc.frame_units; /* decoder normalizes reversed label */
		int b;
		if (tag < 1 || tag >= TC_NTAG) {
			fprintf(stderr, "rev: unexpected normalized tag %d\n", tag);
			return 1;
		}
		TASK_CHECK(ltc_frame_get_user_bits(&f.ltc) == tc_tag_user(tag));
		TASK_CHECK(c.valid == 1);
		for (b = 0; b <= 80; ++b) {
			ltc_off_t want_local = tc_rev_edge(&s, tag, b);
			ltc_off_t want = s.origin + want_local;
			if (c.edge[b] != want) {
				fprintf(stderr, "rev: tag %d edge[%d] got=%lld want=%lld\n",
						tag, b, (long long)c.edge[b], (long long)want);
				rc = 1;
			}
		}
		{
			size_t e0 = (size_t)tc_rev_edge(&s, tag, 0);
			unsigned char ref = raudio[e0];
			TASK_CHECK(c.start_high == (ref >= 128 ? 1 : 0));
		}
		++nf;
	}
	/* Tags 7..1 are recognized (tag 0 needs the segment before it). */
	TASK_CHECK(nf == TC_NTAG - 1);
	ltc_decoder_free(d);
	return rc;
}

/* ------------------------------------------------------------------ */
/* Group: relabel                                                      */
/* ------------------------------------------------------------------ */

/* Decode a source and collect one valid clock for the requested tag. */
static int tc_collect_clock(TcSource *s, const unsigned char *buf, size_t n,
		size_t chunk, int want_tag, LTCFrameExt *out_f, LTCFrameClock *out_c) {
	LTCDecoder *d = ltc_decoder_create(1920, 16);
	LTCFrameExt f;
	LTCFrameClock c;
	int found = 0;
	if (!d) return 1;
	tc_feed(d, buf, n, s->origin, chunk);
	while (ltc_decoder_read_clocked(d, &f, &c) == 1) {
		if (f.ltc.frame_units == want_tag && c.valid) {
			*out_f = f;
			*out_c = c;
			found = 1;
		}
	}
	ltc_decoder_free(d);
	return found ? 0 : 1;
}

/* Decode a patched recording and verify identity by the unique user bits:
 * the replaced stream tag now carries new_user/new timecode; every other
 * expected original tag still carries its hand-built user word.  Keying on
 * user bits avoids collisions between the new timecode's frame number and
 * an untouched stream tag's index. */
static int tc_readback_check(const unsigned char *audio, size_t n, ltc_off_t origin,
		int replaced_tag, const LTCFrame *newf, unsigned new_user, int reverse_dir) {
	LTCDecoder *d = ltc_decoder_create(1920, 16);
	LTCFrameExt f;
	int seen_original[TC_NTAG];
	int new_seen = 0;
	int new_time_ok = 0;
	int frames = 0;
	int i;
	int rc = 0;
	for (i = 0; i < TC_NTAG; ++i) seen_original[i] = 0;
	if (!d) return 1;
	tc_feed(d, audio, n, origin, 317);
	while (ltc_decoder_read(d, &f)) {
		unsigned long u = ltc_frame_get_user_bits(&f.ltc);
		++frames;
		if (u == new_user) {
			++new_seen;
			if (f.ltc.frame_units == newf->frame_units &&
					f.ltc.secs_units == newf->secs_units && f.ltc.secs_tens == newf->secs_tens &&
					f.ltc.mins_units == newf->mins_units && f.ltc.mins_tens == newf->mins_tens &&
					f.ltc.hours_units == newf->hours_units && f.ltc.hours_tens == newf->hours_tens) {
				new_time_ok = 1;
			} else {
				fprintf(stderr, "readback: new label timecode mismatch\n");
				rc = 1;
			}
		}
		for (i = 0; i < TC_NTAG; ++i) {
			if (u == tc_tag_user(i)) {
				seen_original[i]++;
				if (i == replaced_tag) {
					fprintf(stderr, "readback: replaced tag %d original user still present\n", i);
					rc = 1;
				}
			}
		}
	}
	if (new_seen != 1 || !new_time_ok) {
		fprintf(stderr, "readback: new user seen=%d time_ok=%d\n", new_seen, new_time_ok);
		rc = 1;
	}
	/* Forward source yields all 8 tags; reversed source yields tags 1..7
	 * (tag 0 needs the segment before the buffer start). */
	for (i = 0; i < TC_NTAG; ++i) {
		int expected = 1;
		if (reverse_dir) {
			if (i == 0) expected = 0;
		}
		if (i == replaced_tag) expected = 0; /* replaced by the new label */
		if (seen_original[i] != expected) {
			fprintf(stderr, "readback: original tag %d seen=%d expected=%d\n",
					i, seen_original[i], expected);
			rc = 1;
		}
	}
	if (frames != (reverse_dir ? TC_NTAG - 1 : TC_NTAG)) {
		fprintf(stderr, "readback: total frames=%d expected=%d\n",
				frames, reverse_dir ? TC_NTAG - 1 : TC_NTAG);
		rc = 1;
	}
	ltc_decoder_free(d);
	return rc;
}

static int case_relabel_forward(void) {
	TcSource s;
	static unsigned char patched[TC_MAX_SAMPLES];
	static unsigned char rend[4096];
	LTCFrameExt of;
	LTCFrameClock clk;
	LTCFrame nf, before;
	int bits[80];
	size_t span, soff;
	int replaced = 4;

	tc_build(&s, LTC_TV_525_60, 0, 3);
	s.origin = ((ltc_off_t)1 << 33) + 317;
	TASK_CHECK(tc_collect_clock(&s, s.audio, s.total, 317, replaced, &of, &clk) == 0);
	span = (size_t)(clk.edge[80] - clk.edge[0]);
	TASK_CHECK(span >= 160 && span <= 80 * 32);

	tc_new_frame(&nf, LTC_TV_525_60, 0);
	before = nf;
	tc_expected_bits(&nf, LTC_TV_525_60, bits);

	/* Both sync representations must be accepted; 0xBFFC is the primary. */
	TASK_CHECK(ltc_encoder_render_clocked(&nf, &clk, LTC_TV_525_60, 0,
				TC_LO, TC_HI, rend, span) == 0);
	/* Caller object untouched. */
	TASK_CHECK(memcmp(&nf, &before, sizeof(nf)) == 0);
	/* Independent waveform + transition geometry check. */
	TASK_CHECK(tc_verify_render(rend, span, bits, &clk, 0, TC_HI, TC_LO) == 0);

	/* Splice into a copy of the recording at the clock's absolute origin. */
	memcpy(patched, s.audio, s.total);
	soff = (size_t)(clk.edge[0] - s.origin);
	TASK_CHECK(soff + span <= s.total);
	/* Junction polarity at the head (untouched previous sample vs render). */
	TASK_CHECK(soff > 0);
	TASK_CHECK(patched[soff - 1] != rend[0]);
	memcpy(patched + soff, rend, span);
	/* Tail junction: last rendered sample vs untouched next-frame sample at E80. */
	TASK_CHECK(patched[soff + span] != rend[span - 1]);

	/* Production decoder reads the relabeled recording; neighbors intact. */
	TASK_CHECK(tc_readback_check(patched, s.total, s.origin, replaced, &nf,
				0x12345678u, 0) == 0);

	/* The decoder's new grid for the replaced frame (identified by the new
	 * user word) must sit on the same unmoved boundaries. */
	{
		LTCDecoder *d = ltc_decoder_create(1920, 16);
		LTCFrameExt f;
		LTCFrameClock c2;
		int matched = 0;
		TASK_CHECK(d != NULL);
		tc_feed(d, patched, s.total, s.origin, 317);
		while (ltc_decoder_read_clocked(d, &f, &c2) == 1) {
			if (ltc_frame_get_user_bits(&f.ltc) == 0x12345678u && c2.valid) {
				int b;
				matched = 1;
				for (b = 0; b <= 80; ++b) {
					TASK_CHECK(c2.edge[b] == clk.edge[b]);
				}
				TASK_CHECK(c2.start_high == clk.start_high);
			}
		}
		TASK_CHECK(matched == 1);
		ltc_decoder_free(d);
	}
	return 0;
}

static int case_relabel_reverse(void) {
	TcSource s;
	static unsigned char raudio[TC_MAX_SAMPLES];
	static unsigned char patched[TC_MAX_SAMPLES];
	static unsigned char rend[4096];
	LTCFrameExt of;
	LTCFrameClock clk;
	LTCFrame nf;
	int bits[80];
	size_t span, soff;
	int replaced = 3;
	unsigned new_user = 0x9ABCDEF0u;

	tc_build(&s, LTC_TV_625_50, 0, 17); /* odd widths, 25fps parity */
	s.origin = ((ltc_off_t)1 << 34) + 71;
	tc_reverse(&s, raudio);
	TASK_CHECK(tc_collect_clock(&s, raudio, s.total, 1, replaced, &of, &clk) == 0);
	span = (size_t)(clk.edge[80] - clk.edge[0]);

	memset(&nf, 0, sizeof(nf));
	nf.frame_units = 3; nf.frame_tens = 0;
	nf.secs_units = 4; nf.secs_tens = 4; /* 44 s */
	nf.mins_units = 9; nf.mins_tens = 0;  /* 09 min */
	nf.hours_units = 6; nf.hours_tens = 0; /* 06 h */
	tc_set_user(&nf, (unsigned long)new_user);
	nf.sync_word = 0xFCBF; /* reverse-decoded representation */
	tc_expected_bits(&nf, LTC_TV_625_50, bits);

	TASK_CHECK(ltc_encoder_render_clocked(&nf, &clk, LTC_TV_625_50, 1,
				TC_LO, TC_HI, rend, span) == 0);
	TASK_CHECK(tc_verify_render(rend, span, bits, &clk, 1, TC_HI, TC_LO) == 0);

	/* 0xBFFC with reverse=1 must produce the same waveform as 0xFCBF. */
	{
		static unsigned char rend2[4096];
		LTCFrame nf2 = nf;
		nf2.sync_word = 0xBFFC;
		TASK_CHECK(ltc_encoder_render_clocked(&nf2, &clk, LTC_TV_625_50, 1,
					TC_LO, TC_HI, rend2, span) == 0);
		TASK_CHECK(memcmp(rend, rend2, span) == 0);
	}

	memcpy(patched, raudio, s.total);
	soff = (size_t)(clk.edge[0] - s.origin);
	TASK_CHECK(soff + span <= s.total);
	TASK_CHECK(patched[soff - 1] != rend[0]);
	memcpy(patched + soff, rend, span);
	TASK_CHECK(patched[soff + span] != rend[span - 1]);

	TASK_CHECK(tc_readback_check(patched, s.total, s.origin, replaced, &nf,
				new_user, 1) == 0);
	return 0;
}

/* Sentinel / parameter validation: every failed call must return -1 and
 * leave the whole destination buffer untouched. */
static int case_render_parameters(void) {
	LTCFrame label;
	LTCFrameClock clk;
	static unsigned char can[512];
	static unsigned char marker[512];
	unsigned char out[256];
	size_t i;
	int rc;

	memset(&label, 0, sizeof(label));
	label.frame_units = 1;
	tc_set_user(&label, 0x12345678ul);
	label.sync_word = 0xBFFC;

	memset(&clk, 0, sizeof(clk));
	for (i = 0; i <= 80; ++i) clk.edge[i] = (ltc_off_t)(2 * i); /* span 160 */
	clk.valid = 1;
	clk.start_high = 1;

	/* A valid render writes exactly the span and only the given levels. */
	memset(out, 0x77, sizeof(out));
	TASK_CHECK(ltc_encoder_render_clocked(&label, &clk, LTC_TV_525_60, 0,
				38, 218, out, 160) == 0);
	TASK_CHECK(out[0] == 218);
	for (i = 0; i < 160; ++i) TASK_CHECK(out[i] == 38 || out[i] == 218);

	/* Allowed sync representations both succeed. */
	label.sync_word = 0xFCBF;
	TASK_CHECK(ltc_encoder_render_clocked(&label, &clk, LTC_TV_525_60, 0,
				0, 255, out, 160) == 0);
	TASK_CHECK(out[0] == 255);
	label.sync_word = 0xBFFC;

#define BAD_CALL(desc, call, lencheck) do { \
		memset(can, 0xA5, sizeof(can)); \
		memcpy(marker, can, sizeof(can)); \
		rc = (call); \
		TASK_CHECK(rc == -1); \
		TASK_CHECK(memcmp(can, marker, sizeof(can)) == 0); \
		(void)(lencheck); \
	} while (0)

	BAD_CALL("null label", ltc_encoder_render_clocked(NULL, &clk, LTC_TV_525_60, 0, 38, 218, can, 160), 160);
	BAD_CALL("null clock", ltc_encoder_render_clocked(&label, NULL, LTC_TV_525_60, 0, 38, 218, can, 160), 160);
	/* null output cannot carry a canary; just check the return. */
	TASK_CHECK(ltc_encoder_render_clocked(&label, &clk, LTC_TV_525_60, 0, 38, 218, NULL, 160) == -1);

	clk.valid = 0;
	BAD_CALL("valid=0", ltc_encoder_render_clocked(&label, &clk, LTC_TV_525_60, 0, 38, 218, can, 160), 160);
	clk.valid = 1;

	clk.start_high = 2;
	BAD_CALL("start_high=2", ltc_encoder_render_clocked(&label, &clk, LTC_TV_525_60, 0, 38, 218, can, 160), 160);
	clk.start_high = 255;
	BAD_CALL("start_high=255", ltc_encoder_render_clocked(&label, &clk, LTC_TV_525_60, 0, 38, 218, can, 160), 160);
	clk.start_high = 1;

	clk.edge[10] = clk.edge[9]; /* not strictly increasing */
	BAD_CALL("equal edges", ltc_encoder_render_clocked(&label, &clk, LTC_TV_525_60, 0, 38, 218, can, 160), 160);
	for (i = 0; i <= 80; ++i) clk.edge[i] = (ltc_off_t)(2 * i);

	clk.edge[7] = clk.edge[6] + 1; /* 1-sample bit */
	BAD_CALL("width<2", ltc_encoder_render_clocked(&label, &clk, LTC_TV_525_60, 0, 38, 218, can, 160), 160);
	for (i = 0; i <= 80; ++i) clk.edge[i] = (ltc_off_t)(2 * i);

	BAD_CALL("bad standard", ltc_encoder_render_clocked(&label, &clk, (enum LTC_TV_STANDARD)4, 0, 38, 218, can, 160), 160);
	BAD_CALL("bad reverse", ltc_encoder_render_clocked(&label, &clk, LTC_TV_525_60, 2, 38, 218, can, 160), 160);
	BAD_CALL("low==128", ltc_encoder_render_clocked(&label, &clk, LTC_TV_525_60, 0, 128, 218, can, 160), 160);
	BAD_CALL("high==128", ltc_encoder_render_clocked(&label, &clk, LTC_TV_525_60, 0, 38, 128, can, 160), 160);
	BAD_CALL("low above center", ltc_encoder_render_clocked(&label, &clk, LTC_TV_525_60, 0, 200, 218, can, 160), 160);
	BAD_CALL("high below center", ltc_encoder_render_clocked(&label, &clk, LTC_TV_525_60, 0, 38, 127, can, 160), 160);

	label.sync_word = 0x3FFD;
	BAD_CALL("sync 0x3ffd", ltc_encoder_render_clocked(&label, &clk, LTC_TV_525_60, 0, 38, 218, can, 160), 160);
	label.sync_word = 0x1234;
	BAD_CALL("sync bad", ltc_encoder_render_clocked(&label, &clk, LTC_TV_525_60, 0, 38, 218, can, 160), 160);
	label.sync_word = 0xBFFC;

	BAD_CALL("length short", ltc_encoder_render_clocked(&label, &clk, LTC_TV_525_60, 0, 38, 218, can, 159), 159);
	BAD_CALL("length long", ltc_encoder_render_clocked(&label, &clk, LTC_TV_525_60, 0, 38, 218, can, 161), 161);
	BAD_CALL("length zero", ltc_encoder_render_clocked(&label, &clk, LTC_TV_525_60, 0, 38, 218, can, 0), 0);

	/* Overflow-shaped span: signed positions straddle the 64-bit range; the
	 * safe span check must reject it without writing. */
	clk.edge[0] = (ltc_off_t)(-6000000000000000000LL);
	for (i = 1; i < 80; ++i) clk.edge[i] = clk.edge[0] + 2 * (ltc_off_t)i;
	clk.edge[80] = (ltc_off_t)(6000000000000000000LL);
	BAD_CALL("span overflow", ltc_encoder_render_clocked(&label, &clk, LTC_TV_525_60, 0, 38, 218, can, 160), 160);
	for (i = 0; i <= 80; ++i) clk.edge[i] = (ltc_off_t)(2 * i);

#undef BAD_CALL
	return 0;
}

/* ------------------------------------------------------------------ */
/* Group: queue_pairing                                                */
/* ------------------------------------------------------------------ */

static int case_pairing_alternate(void) {
	TcSource s;
	LTCDecoder *d;
	LTCFrameExt f;
	LTCFrameClock c;
	int seen[TC_NTAG];
	int total_consumed = 0;
	int alt = 0; /* toggles the read entry point on every consumed pair */
	int used_plain = 0, used_clocked = 0;
	int i;
	for (i = 0; i < TC_NTAG; ++i) seen[i] = 0;

	tc_build(&s, LTC_TV_525_60, 0, 5);
	s.origin = ((ltc_off_t)1 << 33) + 9;
	d = ltc_decoder_create(1920, 3); /* tiny queue -> ring wrap */
	TASK_CHECK(d != NULL);

	/* Drain whatever is queued using the next read entry point.  Each
	 * consumed frame is checked for identity and (for clocked reads) for
	 * its exact grid, proving the (frame, clock) pairs stay aligned across
	 * alternating API use and queue ring wrap. */
	{
		size_t at = 0;
		const size_t chunk = 257;
		while (at < s.total) {
			size_t cn = chunk;
			if (cn > s.total - at) cn = s.total - at;
			ltc_decoder_write(d, s.audio + at, cn, s.origin + (ltc_off_t)at);
			at += cn;
			for (;;) {
				int got;
				if ((alt++ & 1) == 0) {
					got = ltc_decoder_read(d, &f);
					if (got == 1) {
						int tag = f.ltc.frame_units;
						++used_plain;
						TASK_CHECK(tag >= 0 && tag < TC_NTAG);
						TASK_CHECK(seen[tag] == 0);
						seen[tag]++;
						total_consumed++;
					}
				} else {
					got = ltc_decoder_read_clocked(d, &f, &c);
					if (got == 1) {
						int tag = f.ltc.frame_units;
						++used_clocked;
						TASK_CHECK(tag >= 0 && tag < TC_NTAG);
						TASK_CHECK(seen[tag] == 0);
						seen[tag]++;
						if (tag == 0 && c.valid == 0) {
							TASK_CHECK(c.start_high == 0);
						} else {
							TASK_CHECK(c.valid == 1);
							for (i = 0; i <= 80; ++i) {
								TASK_CHECK(c.edge[i] == s.origin + s.grid[tag].edge[i]);
							}
						}
						total_consumed++;
					}
				}
				if (got == 0) break;
			}
		}
	}
	TASK_CHECK(total_consumed == TC_NTAG);
	TASK_CHECK(used_plain >= 1 && used_clocked >= 1);
	for (i = 0; i < TC_NTAG; ++i) TASK_CHECK(seen[i] == 1);
	TASK_CHECK(ltc_decoder_read(d, &f) == 0);
	TASK_CHECK(ltc_decoder_read_clocked(d, &f, &c) == 0);
	ltc_decoder_free(d);
	return 0;
}

static int case_flush_half(void) {
	TcSource s;
	LTCDecoder *d;
	LTCFrameExt f;
	LTCFrameClock c;
	size_t cut;
	int seen_after[TC_NTAG];
	int i;
	for (i = 0; i < TC_NTAG; ++i) seen_after[i] = 0;

	tc_build(&s, LTC_TV_525_60, 0, 9);
	s.origin = ((ltc_off_t)1 << 33) + 55;
	d = ltc_decoder_create(1920, 8);
	TASK_CHECK(d != NULL);

	/* Feed roughly half way through tag 2 (past the first two frame ends). */
	cut = (size_t)s.grid[2].edge[40];
	TASK_CHECK(cut > s.grid[2].edge[0] && cut < s.total);
	ltc_decoder_write(d, s.audio, cut, s.origin);
	TASK_CHECK(ltc_decoder_queue_length(d) >= 1);
	ltc_decoder_queue_flush(d);
	TASK_CHECK(ltc_decoder_queue_length(d) == 0);
	TASK_CHECK(ltc_decoder_read(d, &f) == 0);

	/* Continue with the rest on the same monotonic sample axis.  Edges
	 * being collected for tag 2 must survive the flush. */
	ltc_decoder_write(d, s.audio + cut, s.total - cut, s.origin + (ltc_off_t)cut);
	while (ltc_decoder_read_clocked(d, &f, &c) == 1) {
		int tag = f.ltc.frame_units;
		TASK_CHECK(tag >= 0 && tag < TC_NTAG);
		seen_after[tag]++;
		/* Tag 2 is completed after the flush and its grid must be exact,
		 * proving the in-progress edge collection was not discarded. */
		if (tag >= 2) {
			TASK_CHECK(c.valid == 1);
			for (i = 0; i <= 80; ++i) {
				TASK_CHECK(c.edge[i] == s.origin + s.grid[tag].edge[i]);
			}
		}
	}
	/* Tags 2..7 complete after the cut (tag 2 straddles the flush). */
	for (i = 2; i < TC_NTAG; ++i) TASK_CHECK(seen_after[i] == 1);
	ltc_decoder_free(d);
	return 0;
}

/* ------------------------------------------------------------------ */
/* task_support/driver.c registration                                  */
/* ------------------------------------------------------------------ */

const struct task_case task_cases[] = {
	{ "measured_grid", "forward_exact_grid",        case_measured_forward },
	{ "measured_grid", "chunks_polarity_origin",    case_measured_chunks_polarity },
	{ "measured_grid", "reverse_mapped_grid",       case_measured_reverse },
	{ "relabel",      "forward_relabel_roundtrip",  case_relabel_forward },
	{ "relabel",      "reverse_relabel_roundtrip",  case_relabel_reverse },
	{ "relabel",      "render_parameter_sentinels", case_render_parameters },
	{ "queue_pairing", "alternating_reads_ring_wrap", case_pairing_alternate },
	{ "queue_pairing", "half_frame_flush",          case_flush_half },
};

const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
