/*
** Copyright (c) 2026
**
** This code is released under 2-clause BSD license. Please see the
** file at : https://github.com/libsndfile/libsamplerate/blob/master/COPYING
*/

/*
** Shared deterministic schedule and signal generator for the checkpoint
** tests. Included by both tests/checkpoint_test.c (parent process) and
** tests/checkpoint_child.c (freshly spawned resume process) so that the
** post-resume call arrangement is guaranteed to match the uninterrupted
** reference run.
*/

#ifndef CHECKPOINT_UTIL_H
#define CHECKPOINT_UTIL_H

#include <math.h>

/* Output capacities required by the task: 1, 7 and 17 frames. */
static const long CKPT_OUTPUT_CAPS [] = { 1, 7, 17 } ;

/* Small, deliberately uneven input chunk sizes in frames. */
static const long CKPT_INPUT_CHUNKS [] = { 5, 11, 7 } ;

#define CKPT_CAP_COUNT 3
#define CKPT_CHUNK_COUNT 3

/* A pulse plus an aperiodic deterministic signal, channel rotated. */
static inline float
ckpt_sample (long frame, int channel, int channels)
{
	unsigned int state ;
	double base, pulse ;
	int pulse_frame ;

	/* LCG based deterministic, non periodic over the test lengths. */
	state = (unsigned int) (frame * 2654435761u + channel * 40503u + 1u) ;
	state = state * 1664525u + 1013904223u ;
	base = ((double) (state >> 8) / (double) (1u << 24)) - 0.5 ;

	/* Insert an isolated pulse on each channel at a channel dependent spot. */
	pulse_frame = 3 + channel * 5 ;
	pulse = (frame == pulse_frame) ? 0.9 - 0.05 * channel : 0.0 ;

	/* Mild channel dependent low frequency trend keeps channels distinct. */
	return (float) (0.6 * base + pulse +
			0.1 * sin ((frame + 17 * channel) * (0.07 + 0.013 * channel) / channels)) ;
} /* ckpt_sample */

static inline void
ckpt_fill (float *buffer, long frames, int channels)
{
	long frame ;
	int channel ;

	for (frame = 0 ; frame < frames ; frame++)
		for (channel = 0 ; channel < channels ; channel++)
			buffer [frame * channels + channel] =
				ckpt_sample (frame, channel, channels) ;
} /* ckpt_fill */

#endif /* CHECKPOINT_UTIL_H */
