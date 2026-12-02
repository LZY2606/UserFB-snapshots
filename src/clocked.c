/*
   libltc - measured bit-grid path and clocked label rendering

   Copyright (C) 2026 Robin Gareus <robin@gareus.org>

   This program is free software; you can redistribute it and/or modify
   it under the terms of the GNU Lesser General Public License as
   published by the Free Software Foundation; either version 2 of the
   License, or (at your option) any later version.

   This program is distributed in the hope that it will be useful,
   but WITHOUT ANY WARRANTY; without even the implied warranty of
   MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
   GNU Lesser General Public License for more details.

   You should have received a copy of the GNU Lesser General Public
   License along with this library; if not, see <http://www.gnu.org/licenses/>.
*/

#include <string.h>
#include <stdint.h>

#include "decoder.h"

/* -----------------------------------------------------------------------
 * Overflow-safe span arithmetic
 *
 * ltc_off_t is a signed 64 bit type and absolute positions are allowed
 * beyond 2^32.  All boundary differences are evaluated in 128 bit where
 * available so that no signed subtraction can overflow.
 * --------------------------------------------------------------------- */

#if defined(__SIZEOF_INT128__)
typedef __int128 ltc_clock_i128;
#else
typedef long long ltc_clock_i128;
#endif

/* -----------------------------------------------------------------------
 * Canonical 80 bit LTC wire order, built from the LTCFrame field meanings
 * (never from the host bitfield memory layout).
 *
 * Bits 0..63 follow the field order documented in ltc.h; bits 64..79 are
 * the fixed forward sync word send order 0011111111111101.
 * --------------------------------------------------------------------- */

static const unsigned char ltc_clock_sync_bits[LTC_FRAME_BIT_COUNT - 64] = {
	0, 0, 1, 1, 1, 1, 1, 1,
	1, 1, 1, 1, 1, 1, 0, 1
};

static void ltc_clock_put_bits(unsigned char *b, int pos, unsigned int value, int nbits) {
	int i;
	for (i = 0; i < nbits; ++i) {
		b[pos + i] = (unsigned char)((value >> i) & 1u);
	}
}

static void ltc_clock_canonical_bits(const LTCFrame *f, unsigned char b[LTC_FRAME_BIT_COUNT]) {
	memset(b, 0, (size_t)LTC_FRAME_BIT_COUNT);

	ltc_clock_put_bits(b,  0, f->frame_units, 4);
	ltc_clock_put_bits(b,  4, f->user1, 4);

	ltc_clock_put_bits(b,  8, f->frame_tens, 2);
	b[10] = (unsigned char)(f->dfbit & 1u);
	b[11] = (unsigned char)(f->col_frame & 1u);
	ltc_clock_put_bits(b, 12, f->user2, 4);

	ltc_clock_put_bits(b, 16, f->secs_units, 4);
	ltc_clock_put_bits(b, 20, f->user3, 4);

	ltc_clock_put_bits(b, 24, f->secs_tens, 3);
	b[27] = (unsigned char)(f->biphase_mark_phase_correction & 1u);
	ltc_clock_put_bits(b, 28, f->user4, 4);

	ltc_clock_put_bits(b, 32, f->mins_units, 4);
	ltc_clock_put_bits(b, 36, f->user5, 4);

	ltc_clock_put_bits(b, 40, f->mins_tens, 3);
	b[43] = (unsigned char)(f->binary_group_flag_bit0 & 1u);
	ltc_clock_put_bits(b, 44, f->user6, 4);

	ltc_clock_put_bits(b, 48, f->hours_units, 4);
	ltc_clock_put_bits(b, 52, f->user7, 4);

	ltc_clock_put_bits(b, 56, f->hours_tens, 2);
	b[58] = (unsigned char)(f->binary_group_flag_bit1 & 1u);
	b[59] = (unsigned char)(f->binary_group_flag_bit2 & 1u);
	ltc_clock_put_bits(b, 60, f->user8, 4);

	memcpy(b + 64, ltc_clock_sync_bits, sizeof(ltc_clock_sync_bits));
}

/* Chronological cell bits for a grid measured in recording time order.
 * Forward recordings send canonical bits 0..79; reverse recordings place
 * canonical bit 79 first. */
static void ltc_clock_send_order(const unsigned char canonical[LTC_FRAME_BIT_COUNT],
		int reverse, unsigned char out[LTC_FRAME_BIT_COUNT]) {
	int k;
	for (k = 0; k < LTC_FRAME_BIT_COUNT; ++k) {
		out[k] = canonical[reverse ? (LTC_FRAME_BIT_COUNT - 1 - k) : k];
	}
}

static void ltc_clock_clear(LTCFrameClock *c) {
	memset(c, 0, sizeof(*c));
	c->valid = 0;
	c->start_high = 0;
}

/* -----------------------------------------------------------------------
 * Raw edge ring feeding
 * --------------------------------------------------------------------- */

void ltc_clock_note_edge(LTCDecoder *d, ltc_off_t pos, int high) {
	struct ltc_clock_edge *e;
	if (!d) return;
	e = &d->clock_ring[d->clock_ring_head];
	e->pos = pos;
	e->high = (unsigned char)(high ? 1 : 0);
	d->clock_ring_head = (d->clock_ring_head + 1) % LTC_CLOCK_EDGE_RING;
	if (d->clock_ring_count < LTC_CLOCK_EDGE_RING) {
		d->clock_ring_count++;
	}
}

/* -----------------------------------------------------------------------
 * Grid reconstruction
 *
 * In bi-phase-mark each bit cell starts with a transition (a bit-start
 * edge); a set bit has exactly one additional mid-cell transition.  Hence,
 * given the 80 chronological cell bits B[k], the ring index distance from
 * one bit-start boundary to the next is exactly (1 + B[k]):
 *
 *   B[k] == 0 : E[k+1] is the very next raw edge,
 *   B[k] == 1 : the next raw edge is the mid transition and E[k+1] the one
 *               after that.
 *
 * The matcher therefore only has to choose the ring offset of E[0]; the
 * full 81-boundary grid follows deterministically.  Candidate offsets are
 * scored by how symmetrically the predicted mid edges split their cell
 * (the source constructor places the mid flip at floor(width/2), so the
 * two halves differ by at most one sample for the true alignment).  The
 * sync word makes the alignment unique for real LTC frames, including
 * reverse recordings whose sync event is detected a few cells into the
 * following label.
 * --------------------------------------------------------------------- */

void ltc_clock_attach(LTCDecoder *d, int slot, int reverse) {
	LTCFrameClock *clock;
	unsigned char canonical[LTC_FRAME_BIT_COUNT];
	unsigned char bits[LTC_FRAME_BIT_COUNT];
	ltc_off_t pos[LTC_CLOCK_EDGE_RING];
	unsigned char high[LTC_CLOCK_EDGE_RING];
	int n, oldest, i, k, ones;
	int best_s = -1;
	long long best_score = 0;
	int best_max_imbalance = 0;
	int anchor_s = -1;
	long long anchor_score = 0;
	int anchor_max_imbalance = 0;

	if (!d || !d->clock_queue || slot < 0 || slot >= d->queue_len) {
		return;
	}
	clock = &d->clock_queue[slot];
	ltc_clock_clear(clock);

	ltc_clock_canonical_bits(&d->ltc_frame, canonical);
	ltc_clock_send_order(canonical, reverse ? 1 : 0, bits);

	n = d->clock_ring_count;
	if (n < 2) {
		return;
	}

	oldest = (n < LTC_CLOCK_EDGE_RING) ? 0 : d->clock_ring_head;
	for (i = 0; i < n; ++i) {
		const int idx = (oldest + i) % LTC_CLOCK_EDGE_RING;
		pos[i] = d->clock_ring[idx].pos;
		high[i] = d->clock_ring[idx].high;
	}

	/* Raw detector coordinates must be monotonic on the sample axis. */
	for (i = 1; i < n; ++i) {
		if (pos[i] <= pos[i - 1]) {
			return;
		}
	}

	ones = 0;
	for (k = 0; k < LTC_FRAME_BIT_COUNT; ++k) {
		ones += bits[k];
	}
	/* Ring steps from E[0] to E[80]: 80 start steps plus one mid step
	 * for every set bit. */
	{
		const int span_steps = LTC_FRAME_BIT_COUNT + ones;

		for (i = 0; i + span_steps < n; ++i) {
			int bi[LTC_FRAME_BIT_COUNT + 1];
			int hard_ok = 1;
			int max_imbalance = 0;
			long long score = 0;

			bi[0] = i;
			for (k = 0; k < LTC_FRAME_BIT_COUNT; ++k) {
				bi[k + 1] = bi[k] + 1 + bits[k];
			}
			if (bi[LTC_FRAME_BIT_COUNT] >= n) {
				continue;
			}

			for (k = 0; k < LTC_FRAME_BIT_COUNT; ++k) {
				const ltc_clock_i128 w =
					(ltc_clock_i128)pos[bi[k + 1]] - pos[bi[k]];
				if (w < 2) {
					hard_ok = 0;
					break;
				}
				if (bits[k]) {
					const int mid = bi[k] + 1;
					const ltc_clock_i128 a =
						(ltc_clock_i128)pos[mid] - pos[bi[k]];
					const ltc_clock_i128 b =
						(ltc_clock_i128)pos[bi[k + 1]] - pos[mid];
					ltc_clock_i128 imb;
					if (a < 1 || b < 1) {
						hard_ok = 0;
						break;
					}
					imb = (a > b) ? (a - b) : (b - a);
					if (imb > max_imbalance) {
						max_imbalance = (imb > 1000000) ? 1000000 : (int)imb;
					}
					score += (long long)imb;
					/* A clean floor/ceil mid split is never more than
					 * a sample or two off even with detector rounding. */
					if (imb > 3) {
						hard_ok = 0;
						break;
					}
				}
			}

			if (!hard_ok) {
				continue;
			}
			/* Global choice: best midpoint fit; on equal score prefer the
			 * later candidate (the frame being attached is the most
			 * recent complete grid in the ring). */
			if (best_s < 0 || score < best_score ||
					(score == best_score &&
					 (max_imbalance < best_max_imbalance || i > best_s))) {
				best_s = i;
				best_score = score;
				best_max_imbalance = max_imbalance;
			}
			/* Contiguity anchor: the next frame's edge[0] is exactly the
			 * previous attached frame's edge[80] (the same raw edge).
			 * This disambiguates near-identical labels whose bit pattern
			 * also fits an older frame's edge span. */
			if (d->clock_anchor_valid && pos[i] == d->clock_last_e80) {
				if (anchor_s < 0 || score < anchor_score ||
						(score == anchor_score &&
						 (max_imbalance < anchor_max_imbalance || i > anchor_s))) {
					anchor_s = i;
					anchor_score = score;
					anchor_max_imbalance = max_imbalance;
				}
			}
		}
	}

	if (d->clock_anchor_valid && anchor_s >= 0) {
		best_s = anchor_s;
		best_score = anchor_score;
		best_max_imbalance = anchor_max_imbalance;
	}

	if (best_s < 0) {
		/* Not enough exact observed history to anchor the grid; the
		 * queued frame is returned with clock.valid == 0. */
		return;
	}

	{
		int bi[LTC_FRAME_BIT_COUNT + 1];
		bi[0] = best_s;
		for (k = 0; k < LTC_FRAME_BIT_COUNT; ++k) {
			bi[k + 1] = bi[k] + 1 + bits[k];
		}
		for (k = 0; k <= LTC_FRAME_BIT_COUNT; ++k) {
			clock->edge[k] = pos[bi[k]];
		}
		clock->start_high = high[best_s];
		clock->valid = 1;

		/* Chain the contiguity anchor to the next enqueued frame. */
		d->clock_last_e80 = clock->edge[LTC_FRAME_BIT_COUNT];
		d->clock_anchor_valid = 1;
	}
}

/* -----------------------------------------------------------------------
 * Paired queue read
 * --------------------------------------------------------------------- */

int ltc_decoder_read_clocked(LTCDecoder *d, LTCFrameExt *frame, LTCFrameClock *clock) {
	int slot;
	if (!d || !frame || !clock) {
		return -1;
	}
	if (d->queue_read_off == d->queue_write_off) {
		return 0;
	}
	if (d->queue_read_off == d->queue_len) {
		d->queue_read_off = 0;
	}
	slot = d->queue_read_off;
	memcpy(frame, &d->queue[slot], sizeof(LTCFrameExt));
	memcpy(clock, &d->clock_queue[slot], sizeof(LTCFrameClock));
	d->queue_read_off++;
	return 1;
}

/* -----------------------------------------------------------------------
 * Clocked renderer
 * --------------------------------------------------------------------- */

int ltc_encoder_render_clocked(const LTCFrame *label, const LTCFrameClock *clock,
		enum LTC_TV_STANDARD standard, int reverse,
		ltcsnd_sample_t low, ltcsnd_sample_t high,
		ltcsnd_sample_t *output, size_t length) {
	LTCFrame label_copy;
	unsigned char canonical[LTC_FRAME_BIT_COUNT];
	unsigned char bits[LTC_FRAME_BIT_COUNT];
	ltc_clock_i128 span;
	size_t span_size;
	int k;
	ltcsnd_sample_t level;

	/* ---- argument validation (nothing is written on failure) ---- */
	if (!label || !clock || !output) {
		return -1;
	}
	if (clock->valid != 1) {
		return -1;
	}
	if (clock->start_high > 1u) {
		return -1;
	}
	if ((int)standard < (int)LTC_TV_525_60 || (int)standard > (int)LTC_TV_FILM_24) {
		return -1;
	}
	if (reverse != 0 && reverse != 1) {
		return -1;
	}
	if (low >= SAMPLE_CENTER || high <= SAMPLE_CENTER) {
		return -1;
	}
	if (label->sync_word != 0xBFFCu && label->sync_word != 0xFCBFu) {
		return -1;
	}

	for (k = 0; k < LTC_FRAME_BIT_COUNT; ++k) {
		const ltc_clock_i128 w =
			(ltc_clock_i128)clock->edge[k + 1] - clock->edge[k];
		if (clock->edge[k + 1] <= clock->edge[k] || w < 2) {
			return -1;
		}
	}

	span = (ltc_clock_i128)clock->edge[LTC_FRAME_BIT_COUNT] - clock->edge[0];
	if (span < (ltc_clock_i128)(LTC_FRAME_BIT_COUNT * 2)) {
		return -1;
	}
	if (span > (ltc_clock_i128)((size_t)-1)) {
		return -1;
	}
	span_size = (size_t)span;
	if (length != span_size) {
		return -1;
	}

	/* ---- private label copy with standard-correct parity ---- */
	label_copy = *label;
	ltc_frame_set_parity(&label_copy, standard);

	ltc_clock_canonical_bits(&label_copy, canonical);
	ltc_clock_send_order(canonical, reverse, bits);

	/* ---- render unfiltered two-level BMC onto the exact grid ---- */
	level = clock->start_high ? high : low;
	for (k = 0; k < LTC_FRAME_BIT_COUNT; ++k) {
		const ltc_clock_i128 rel0 =
			(ltc_clock_i128)clock->edge[k] - clock->edge[0];
		const ltc_clock_i128 rel1 =
			(ltc_clock_i128)clock->edge[k + 1] - clock->edge[0];
		const size_t e0 = (size_t)rel0;
		const size_t e1 = (size_t)rel1;
		const size_t w = e1 - e0;
		const size_t half = w / 2; /* floor(width / 2) */

		/* Every bit start toggles the level; edge[0]'s level is
		 * given directly by start_high. */
		if (k != 0) {
			level = (level == high) ? low : high;
		}

		memset(output + e0, level, half);
		if (bits[k]) {
			/* Extra mid-cell toggle for a set bit, at the first
			 * sample of offset floor(width/2). */
			level = (level == high) ? low : high;
		}
		memset(output + e0 + half, level, w - half);
	}

	return 0;
}
