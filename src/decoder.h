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

/* Bounded ring of raw detected biphase transitions used to reconstruct
 * the exact measured bit-grid for queued frames.  One frame holds at most
 * 80 bit-start edges plus one mid edge per set bit (<= 160 edges); the
 * ring only keeps recent transitions, never the whole recording. */
#define LTC_CLOCK_EDGE_RING 1024

struct ltc_clock_edge {
	ltc_off_t pos;        /* absolute sample coordinate of the transition
	                       * (index of the first sample of the new level) */
	unsigned char high;   /* 1 if the new level is the high sample level */
};

struct LTCDecoder {
	LTCFrameExt* queue;
	LTCFrameClock* clock_queue; /* parallel to queue[], same ring slots */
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

	/* measured-clock extraction state */
	struct ltc_clock_edge clock_ring[LTC_CLOCK_EDGE_RING];
	int clock_ring_head;   /* next ring write index */
	int clock_ring_count;  /* number of valid ring entries (<= LTC_CLOCK_EDGE_RING) */

	/* Contiguity anchor for grid matching: consecutive LTC frames are
	 * back-to-back, so the previous attached frame's edge[80] is the
	 * next frame's edge[0].  Attach runs in stream/enqueue order. */
	int clock_anchor_valid;
	ltc_off_t clock_last_e80;
};


void decode_ltc(LTCDecoder *d, ltcsnd_sample_t *sound, size_t size, ltc_off_t posinfo);

/* Record one raw detected transition at absolute sample position pos.
 * Called once per physical signal-level change from decode_ltc(). */
void ltc_clock_note_edge(LTCDecoder *d, ltc_off_t pos, int high);

/* Build the exact LTCFrameClock for the frame just enqueued in ring slot
 * \a slot (parallel to d->queue[slot]) and store it in d->clock_queue[slot].
 * \a reverse is 0 for a forward-synced frame and 1 for a reverse-synced
 * frame.  If the grid cannot be anchored exactly, the slot clock is cleared
 * with valid = 0. */
void ltc_clock_attach(LTCDecoder *d, int slot, int reverse);
