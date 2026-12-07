/*
   libltc - measured-grid (clocked) decode grid extraction and rendering

   Copyright (C) 2026 Robin Gareus <robin@gareus.org>

   This program is free software; you can redistribute it and/or modify
   it under the terms of the GNU Lesser General Public License as
   published by the Free Software Foundation; either version 3 of the
   License, or (at your option) any later version.

   This program is distributed in the hope that it will be useful,
   but WITHOUT ANY WARRANTY; without even the implied warranty of
   MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
   GNU Lesser General Public License for more details.

   You should have received a copy of the GNU Lesser General Public
   License along with this library.
   If not, see <http://www.gnu.org/licenses/>.
*/

#include <stdint.h>
#include <string.h>

#include "ltc.h"
#include "decoder.h"

/* The fixed forward sync word in transmission (bit 64..79) order:
 * 0011 1111 1111 1101 */
static const int ltc_clock_sync_bits[LTC_FRAME_BIT_COUNT - 64] = {
	0, 0, 1, 1, 1, 1, 1, 1,
	1, 1, 1, 1, 1, 1, 0, 1
};

/* Map an LTCFrame to its 80 transmission bits using the semantic field
 * meanings from ltc.h.  This deliberately does not cast the struct to bytes
 * and therefore does not depend on the native bitfield/memory layout.
 * Bit b is the b-th bit sent on air in forward direction (bit 0 first). */
static void ltc_frame_forward_bits(const LTCFrame *f, int bits[LTC_FRAME_BIT_COUNT]) {
	int b;
	for (b = 0; b < LTC_FRAME_BIT_COUNT; ++b) {
		bits[b] = 0;
	}

	/* byte 0: frame units (bits 0..3), user group 1 (bits 4..7) */
	bits[0]  = (f->frame_units >> 0) & 1;
	bits[1]  = (f->frame_units >> 1) & 1;
	bits[2]  = (f->frame_units >> 2) & 1;
	bits[3]  = (f->frame_units >> 3) & 1;
	bits[4]  = (f->user1 >> 0) & 1;
	bits[5]  = (f->user1 >> 1) & 1;
	bits[6]  = (f->user1 >> 2) & 1;
	bits[7]  = (f->user1 >> 3) & 1;

	/* byte 1: frame tens (8..9), drop-frame (10), colour frame (11), user 2 (12..15) */
	bits[8]  = (f->frame_tens >> 0) & 1;
	bits[9]  = (f->frame_tens >> 1) & 1;
	bits[10] = f->dfbit & 1;
	bits[11] = f->col_frame & 1;
	bits[12] = (f->user2 >> 0) & 1;
	bits[13] = (f->user2 >> 1) & 1;
	bits[14] = (f->user2 >> 2) & 1;
	bits[15] = (f->user2 >> 3) & 1;

	/* byte 2: seconds units (16..19), user 3 (20..23) */
	bits[16] = (f->secs_units >> 0) & 1;
	bits[17] = (f->secs_units >> 1) & 1;
	bits[18] = (f->secs_units >> 2) & 1;
	bits[19] = (f->secs_units >> 3) & 1;
	bits[20] = (f->user3 >> 0) & 1;
	bits[21] = (f->user3 >> 1) & 1;
	bits[22] = (f->user3 >> 2) & 1;
	bits[23] = (f->user3 >> 3) & 1;

	/* byte 3: seconds tens (24..26), parity / phase correction bit 27, user 4 (28..31) */
	bits[24] = (f->secs_tens >> 0) & 1;
	bits[25] = (f->secs_tens >> 1) & 1;
	bits[26] = (f->secs_tens >> 2) & 1;
	bits[27] = f->biphase_mark_phase_correction & 1;
	bits[28] = (f->user4 >> 0) & 1;
	bits[29] = (f->user4 >> 1) & 1;
	bits[30] = (f->user4 >> 2) & 1;
	bits[31] = (f->user4 >> 3) & 1;

	/* byte 4: minutes units (32..35), user 5 (36..39) */
	bits[32] = (f->mins_units >> 0) & 1;
	bits[33] = (f->mins_units >> 1) & 1;
	bits[34] = (f->mins_units >> 2) & 1;
	bits[35] = (f->mins_units >> 3) & 1;
	bits[36] = (f->user5 >> 0) & 1;
	bits[37] = (f->user5 >> 1) & 1;
	bits[38] = (f->user5 >> 2) & 1;
	bits[39] = (f->user5 >> 3) & 1;

	/* byte 5: minutes tens (40..42), BGF0 bit 43, user 6 (44..47) */
	bits[40] = (f->mins_tens >> 0) & 1;
	bits[41] = (f->mins_tens >> 1) & 1;
	bits[42] = (f->mins_tens >> 2) & 1;
	bits[43] = f->binary_group_flag_bit0 & 1;
	bits[44] = (f->user6 >> 0) & 1;
	bits[45] = (f->user6 >> 1) & 1;
	bits[46] = (f->user6 >> 2) & 1;
	bits[47] = (f->user6 >> 3) & 1;

	/* byte 6: hours units (48..51), user 7 (52..55) */
	bits[48] = (f->hours_units >> 0) & 1;
	bits[49] = (f->hours_units >> 1) & 1;
	bits[50] = (f->hours_units >> 2) & 1;
	bits[51] = (f->hours_units >> 3) & 1;
	bits[52] = (f->user7 >> 0) & 1;
	bits[53] = (f->user7 >> 1) & 1;
	bits[54] = (f->user7 >> 2) & 1;
	bits[55] = (f->user7 >> 3) & 1;

	/* byte 7: hours tens (56..57), BGF1 bit 58, BGF2/25fps parity bit 59, user 8 (60..63) */
	bits[56] = (f->hours_tens >> 0) & 1;
	bits[57] = (f->hours_tens >> 1) & 1;
	bits[58] = f->binary_group_flag_bit1 & 1;
	bits[59] = f->binary_group_flag_bit2 & 1;
	bits[60] = (f->user8 >> 0) & 1;
	bits[61] = (f->user8 >> 1) & 1;
	bits[62] = (f->user8 >> 2) & 1;
	bits[63] = (f->user8 >> 3) & 1;

	/* bytes 8..9: fixed sync word in forward transmission order */
	for (b = 0; b < LTC_FRAME_BIT_COUNT - 64; ++b) {
		bits[64 + b] = ltc_clock_sync_bits[b];
	}
}

/* Exact non-negative distance between two signed 64-bit positions with
 * a > b ordering (caller ensures left is the later position).  Unsigned
 * subtraction modulo 2^64 yields the exact mathematical gap, including
 * across the signed range boundary, without invoking signed overflow. */
static unsigned long long clock_gap(ltc_off_t earlier, ltc_off_t later) {
	return (unsigned long long)(uint64_t)later - (unsigned long long)(uint64_t)earlier;
}

void ltc_clock_note_edge(LTCDecoder *d, ltc_off_t abs_pos, unsigned char sample) {
	if (!d) return;
	d->clock_ring[d->clock_ring_head].pos = abs_pos;
	d->clock_ring[d->clock_ring_head].sample = sample;
	d->clock_ring_head = (d->clock_ring_head + 1) % LTC_CLOCK_EDGE_RING;
	if (d->clock_ring_count < LTC_CLOCK_EDGE_RING) {
		++d->clock_ring_count;
	}
	d->clock_trigger = abs_pos;
}

static const struct ltc_clock_edge *clock_ring_at_back(const LTCDecoder *d, int back) {
	int idx;
	if (back < 0 || back >= d->clock_ring_count) return NULL;
	idx = (d->clock_ring_head - 1 - back + 2 * LTC_CLOCK_EDGE_RING) % LTC_CLOCK_EDGE_RING;
	return &d->clock_ring[idx];
}

/* Newest recorded edge whose position is strictly earlier than pos. */
static const struct ltc_clock_edge *clock_prev_before(const LTCDecoder *d, ltc_off_t pos) {
	int back;
	for (back = 0; back < d->clock_ring_count; ++back) {
		const struct ltc_clock_edge *e = clock_ring_at_back(d, back);
		if (e->pos < pos) return e;
	}
	return NULL;
}

/* Reconstruct n bit cells in recording-time order.
 * edges[n] is the known exclusive end boundary (end_pos); on success
 * edges[b] receives the start boundary of cell b for 0 <= b < n.
 * The BMC structure is verified exactly: every cell starts with a boundary
 * edge and a 1-bit has its mid transition at floor(width/2).  The sample of
 * the very first reconstructed boundary is optionally reported. */
static int clock_walk_grid(const LTCDecoder *d, ltc_off_t end_pos,
		const int *axis_bits, int n, ltc_off_t *edges,
		unsigned char *start_sample) {
	int b;
	ltc_off_t cur_end = end_pos;
	edges[n] = end_pos;

	for (b = n - 1; b >= 0; --b) {
		const struct ltc_clock_edge *start;

		if (axis_bits[b]) {
			const struct ltc_clock_edge *mid = clock_prev_before(d, cur_end);
			if (!mid) return 0;
			start = clock_prev_before(d, mid->pos);
			if (!start) return 0;

			const unsigned long long width = clock_gap(start->pos, cur_end);
			const unsigned long long to_mid = clock_gap(start->pos, mid->pos);
			const unsigned long long mid_to_end = clock_gap(mid->pos, cur_end);
			const unsigned long long half_lo = width / 2;       /* floor(width/2) */
			const unsigned long long half_hi = width - half_lo; /* ceil(width/2)  */
			if (width < 2) return 0;
			/* The mid transition splits the cell into the two BMC halves.
			 * Directly constructed grid uses floor() at the start; a sample
			 * reversed recording swaps the halves for odd widths.  Either
			 * ordering still pins the exact boundary grid. */
			if (!((to_mid == half_lo && mid_to_end == half_hi)
				|| (to_mid == half_hi && mid_to_end == half_lo))) {
				return 0;
			}
		} else {
			start = clock_prev_before(d, cur_end);
			if (!start) return 0;
			if (clock_gap(start->pos, cur_end) < 2) return 0;
		}

		edges[b] = start->pos;
		cur_end = start->pos;
		if (b == 0 && start_sample) {
			*start_sample = start->sample;
		}
	}
	return 1;
}

void ltc_clock_build(LTCDecoder *d, LTCFrameClock *clock, const LTCFrame *frame, int is_reverse) {
	int fwd[LTC_FRAME_BIT_COUNT];
	ltc_off_t grid[LTC_FRAME_BIT_COUNT + 1];
	unsigned char start_sample = 0;
	int ok = 0;
	int b;

	memset(clock, 0, sizeof(*clock));
	if (!d || !clock || !frame) return;
	if (d->clock_ring_count <= 0) return;

	ltc_frame_forward_bits(frame, fwd);

	if (!is_reverse) {
		/* Forward sync match completes exactly at the tag's end boundary. */
		ok = clock_walk_grid(d, d->clock_trigger, fwd, LTC_FRAME_BIT_COUNT,
				grid, &start_sample);
		if (!ok) {
			/* Bounded fallback: allow the triggering edge to sit one event
			 * off in unusual chunking/timing while keeping strict matching. */
			int back;
			for (back = 0; back < d->clock_ring_count && back < 64; ++back) {
				const struct ltc_clock_edge *cand = clock_ring_at_back(d, back);
				if (cand->pos >= d->clock_trigger) continue;
				start_sample = 0;
				if (clock_walk_grid(d, cand->pos, fwd, LTC_FRAME_BIT_COUNT,
							grid, &start_sample)) {
					ok = 1;
					break;
				}
			}
		}
	} else {
		/* Reverse playback is recognised only after the following segment's
		 * sync word has been parsed: the trigger is the end of the next tag's
		 * first 16 axis cells (its reversed sync).  Walk those 16 cells in
		 * reverse-sync order to reach THIS tag's own end boundary, then walk
		 * the tag's 80 cells in recording order (label bits 79..0). */
		int skip_bits[16];
		int axis_bits[LTC_FRAME_BIT_COUNT];
		ltc_off_t skip_edges[17];
		for (b = 0; b < 16; ++b) {
			skip_bits[b] = ltc_clock_sync_bits[15 - b];
		}
		for (b = 0; b < LTC_FRAME_BIT_COUNT; ++b) {
			axis_bits[b] = fwd[LTC_FRAME_BIT_COUNT - 1 - b];
		}
		if (clock_walk_grid(d, d->clock_trigger, skip_bits, 16,
					skip_edges, NULL)
			&& clock_walk_grid(d, skip_edges[0], axis_bits, LTC_FRAME_BIT_COUNT,
					grid, &start_sample)) {
			ok = 1;
		}
		if (!ok) {
			/* Fallback: locate the tag grid directly among recent end candidates. */
			int back;
			for (back = 0; back < d->clock_ring_count && back < 160; ++back) {
				const struct ltc_clock_edge *cand = clock_ring_at_back(d, back);
				start_sample = 0;
				if (clock_walk_grid(d, cand->pos, axis_bits, LTC_FRAME_BIT_COUNT,
							grid, &start_sample)) {
					ok = 1;
					break;
				}
			}
		}
	}

	if (!ok) {
		/* Keep clock zeroed with valid == 0. */
		return;
	}

	for (b = 0; b <= LTC_FRAME_BIT_COUNT; ++b) {
		clock->edge[b] = grid[b];
	}
	clock->start_high = (start_sample >= SAMPLE_CENTER) ? 1 : 0;
	clock->valid = 1;
}

int ltc_encoder_render_clocked(const LTCFrame *label, const LTCFrameClock *clock,
		enum LTC_TV_STANDARD standard, int reverse,
		ltcsnd_sample_t low, ltcsnd_sample_t high,
		ltcsnd_sample_t *output, size_t length) {
	LTCFrame tmp;
	int fwd[LTC_FRAME_BIT_COUNT];
	size_t off = 0;
	int level;
	int b;

	/* ---- parameter validation; output is untouched on any failure ---- */
	if (!label || !clock || !output) return -1;
	if (clock->valid != 1) return -1;
	if (clock->start_high != 0 && clock->start_high != 1) return -1;
	if (standard < LTC_TV_525_60 || standard > LTC_TV_FILM_24) return -1;
	if (reverse != 0 && reverse != 1) return -1;
	if (!(low < SAMPLE_CENTER && high > SAMPLE_CENTER)) return -1;
	if (label->sync_word != 0xBFFC && label->sync_word != 0xFCBF) return -1;

	/* Strictly increasing boundaries and per-bit minimum width.  Unsigned
	 * differences give the exact gap without signed overflow. */
	{
		unsigned long long span = clock_gap(clock->edge[0], clock->edge[LTC_FRAME_BIT_COUNT]);
		if (span == 0) return -1;
		for (b = 0; b < LTC_FRAME_BIT_COUNT; ++b) {
			if (clock->edge[b + 1] <= clock->edge[b]) return -1;
			if (clock_gap(clock->edge[b], clock->edge[b + 1]) < 2) return -1;
		}
		if (span != (unsigned long long)length) return -1;
	}

	/* ---- build the corrected forward label on a private copy ---- */
	memcpy(&tmp, label, sizeof(LTCFrame));
	/* Canonical forward on-air sync representation so parity is computed
	 * over the exact sync bits that will be emitted. */
	tmp.sync_word = 0xBFFC;
	ltc_frame_set_parity(&tmp, standard);
	ltc_frame_forward_bits(&tmp, fwd);

	/* ---- render unfiltered square BMC onto the measured grid ---- */
	level = clock->start_high; /* level of output sample 0 (edge[0]) */
	for (b = 0; b < LTC_FRAME_BIT_COUNT; ++b) {
		const unsigned long long w = clock_gap(clock->edge[b], clock->edge[b + 1]);
		const size_t width = (size_t)w;
		const size_t mid = width / 2;
		const int bit = reverse ? fwd[LTC_FRAME_BIT_COUNT - 1 - b] : fwd[b];
		size_t j;

		for (j = 0; j < width; ++j) {
			if (bit && j == mid) {
				level = !level;
			}
			output[off++] = level ? high : low;
		}
		/* Boundary transition at the start of the next cell.  For cell 0
		 * the post-boundary level is already given by start_high. */
		if (b + 1 < LTC_FRAME_BIT_COUNT) {
			level = !level;
		}
	}

	return 0;
}
