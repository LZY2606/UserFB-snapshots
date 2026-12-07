/*
   libltc - en+decode linear timecode

   Copyright (C) 2006-2012 Robin Gareus <robin@gareus.org>

   This program is free software; you can redistribute it and/or modify
   it under the terms of the GNU Lesser General Public License as
   published by the Free Software Foundation, either version 3 of the
   License, or (at your option) any later version.

   This program is distributed in the hope that it will be useful,
   but WITHOUT ANY WARRANTY; without even the implied warranty of
   MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
   GNU Lesser General Public License for more details.

   You should have received a copy of the GNU Lesser General Public
   License along with this library.
   If not, see <http://www.gnu.org/licenses/>.
*/

#include "ltc.h"
#ifndef SAMPLE_CENTER // also defined in encoder.h
#define SAMPLE_CENTER 128 // unsigned 8 bit.
#endif

/* Bounded sliding window of exact detected BMC transition positions.
 * It holds raw measured edges only (never smoothed periods), enough to
 * reconstruct one tag's 81 boundaries plus the reverse-direction sync lag. */
#define LTC_CLOCK_EDGE_RING 1024

struct ltc_clock_edge {
	ltc_off_t pos;          /* absolute sample index of the first sample of the new level */
	unsigned char sample;   /* the sample value at that position */
};

/* One queued decoded frame together with its measured clock grid. */
struct LTCDecoderQueueEntry {
	LTCFrameExt ext;
	LTCFrameClock clock;
};

struct LTCDecoder {
	struct LTCDecoderQueueEntry* queue;
	int queue_len;
	int queue_read_off;
	int queue_write_off;

	unsigned char biphase_state;
	unsigned char biphase_prev;
	unsigned char snd_to_biphase_state;
	int snd_to_biphase_cnt;		///< counts the samples in the current period
	int snd_to_biphase_lmt;	///< specifies when a state-change is considered biphase-clock or 2*biphase-clock
	double snd_to_biphase_period;	///< track length of a period - used to set snd_to_biphase_lmt

	ltcsnd_sample_t snd_to_biphase_min;
	ltcsnd_sample_t snd_to_biphase_max;

	unsigned short decoder_sync_word;
	LTCFrame ltc_frame;
	int bit_cnt;

	ltc_off_t frame_start_off;
	ltc_off_t frame_start_prev;

	float biphase_tics[LTC_FRAME_BIT_COUNT];
	int biphase_tic;

	/* exact measured-edge ring for LTCFrameClock reconstruction */
	struct ltc_clock_edge clock_ring[LTC_CLOCK_EDGE_RING];
	int clock_ring_head;   /* next write slot */
	int clock_ring_count;  /* number of valid entries (<= LTC_CLOCK_EDGE_RING) */
	ltc_off_t clock_trigger; /* raw edge position that triggered the current parse event */
};


void decode_ltc(LTCDecoder *d, ltcsnd_sample_t *sound, size_t size, ltc_off_t posinfo);

/* Record one exactly detected sound transition on the recording sample axis. */
void ltc_clock_note_edge(LTCDecoder *d, ltc_off_t abs_pos, unsigned char sample);

/* Build the measured grid for a just-queued frame from the edge ring.
 * is_reverse is 0 for a forward sync match and 1 for a reversed one.
 * On failure the clock is zeroed with valid == 0. */
void ltc_clock_build(LTCDecoder *d, LTCFrameClock *clock, const LTCFrame *frame, int is_reverse);
