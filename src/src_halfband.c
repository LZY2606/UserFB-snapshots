/*
** Copyright (c) 2026, libsamplerate contributors.
** All rights reserved.
**
** This code is released under 2-clause BSD license. Please see the
** file at : https://github.com/libsndfile/libsamplerate/blob/master/COPYING
*/

/*
** Streaming 2x decimation stage built around a single symmetric 63 tap
** half-band FIR. The stage is a pure building block for the multi stage
** scheduler in src_decimate.c; it never calls the legacy sinc, linear or
** zoh converters and needs no external libraries beyond libm.
**
** For an input stream x[0..N-1] the stage emits, for every
** 0 <= j < ceil (N / 2),
**
**     y[j] = sum_{d=-31}^{31} h[d] * x[2*j + d]
**
** with out of range x treated as zero. The filter has h[0] = 0.5, zero
** coefficients on the non zero even taps and symmetric odd taps, so each
** output sample only needs one centre tap and 16 symmetric pairs.
*/

#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include <assert.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "common.h"
#include "src_halfband.h"

#ifndef M_PI
#define M_PI	3.14159265358979323846
#endif

/*--------------------------------------------------------------------------------------
** Filter coefficients.
*/

static float	halfband_coeffs [SRC_HALFBAND_NCOEFF] ;
static int		halfband_coeffs_ready = 0 ;

static void
halfband_coeffs_init (void)
{
	double raw [SRC_HALFBAND_NCOEFF] ;
	double sum = 0.0 ;
	int k ;

	if (halfband_coeffs_ready)
		return ;

	/* Raw odd taps : sinc (d / 2) shaped by a Blackman style window. */
	for (k = 0 ; k < SRC_HALFBAND_NCOEFF ; k++)
	{
		double d = (double) (2 * k + 1) ;
		double sinc = sin (M_PI * d / 2.0) / (M_PI * d) ;
		double window = 0.42
			+ 0.50 * cos (M_PI * d / 31.0)
			+ 0.08 * cos (2.0 * M_PI * d / 31.0) ;

		raw [k] = sinc * window ;
		sum += raw [k] ;
	} ;

	/*
	** Scale every odd tap so that the sum of all odd positions
	** (positive and negative sides together) is 0.5.
	*/
	double scale = 0.25 / sum ;

	for (k = 0 ; k < SRC_HALFBAND_NCOEFF ; k++)
		halfband_coeffs [k] = (float) (scale * raw [k]) ;

	halfband_coeffs_ready = 1 ;
} /* halfband_coeffs_init */

const float *
src_halfband_coeffs (void)
{
	if (!halfband_coeffs_ready)
		halfband_coeffs_init () ;

	return halfband_coeffs ;
} /* src_halfband_coeffs */

/*--------------------------------------------------------------------------------------
** Life cycle.
*/

int
src_halfband_init (SRC_HALFBAND_STATE *st, int channels)
{
	assert (st != NULL) ;
	assert (channels > 0) ;

	memset (st, 0, sizeof (*st)) ;

	st->channels = channels ;
	st->hist_cap = SRC_HALFBAND_HIST_CAP ;
	st->hist = (float *) calloc (st->hist_cap * (size_t) channels, sizeof (float)) ;

	if (st->hist == NULL)
		return SRC_ERR_MALLOC_FAILED ;

	src_halfband_coeffs () ;

	return SRC_ERR_NO_ERROR ;
} /* src_halfband_init */

void
src_halfband_reset (SRC_HALFBAND_STATE *st)
{
	assert (st != NULL) ;

	if (st->hist != NULL)
		memset (st->hist, 0, st->hist_cap * (size_t) st->channels * sizeof (float)) ;

	st->hist_frames = 0 ;
	st->next_index = 0 ;
	st->out_count = 0 ;
	st->eof = 0 ;
	st->drained = 0 ;
} /* src_halfband_reset */

void
src_halfband_close (SRC_HALFBAND_STATE *st)
{
	assert (st != NULL) ;

	free (st->hist) ;
	st->hist = NULL ;
	st->hist_frames = st->hist_cap = 0 ;
} /* src_halfband_close */

/*--------------------------------------------------------------------------------------
** Streaming processing.
*/

/*
** Fetch x[q] for one channel. q is an absolute input index; frames live
** either in the retained history or in the chunk currently being presented.
** Negative or otherwise out of range indices read as zero.
*/
static inline float
halfband_get_sample (const SRC_HALFBAND_STATE *st, const float *view, size_t view_frames,
			long q, int ch)
{
	if (q < 0)
		return 0.0f ;

	if ((unsigned long) q >= st->next_index)
	{
		unsigned long local = (unsigned long) q - st->next_index ;

		if (local < view_frames)
			return view [local * st->channels + ch] ;

		return 0.0f ;
	} ;

	unsigned long span = st->next_index - (unsigned long) q ;

	if (span > st->hist_frames)
		return 0.0f ;

	return st->hist [(st->hist_frames - span) * st->channels + ch] ;
} /* halfband_get_sample */

/*
** Drop history frames that can no longer be touched by any future filter
** window. The next output frame is j = out_count, whose window reaches back
** to index 2*j - 31.
*/
static void
halfband_compact (SRC_HALFBAND_STATE *st)
{
	unsigned long base = st->next_index - (unsigned long) st->hist_frames ;
	long min_index = (long) (2 * st->out_count) - SRC_HALFBAND_EDGE ;
	unsigned long keep_from ;

	if (min_index < (long) base)
		min_index = (long) base ;
	if ((unsigned long) min_index > st->next_index)
		min_index = (long) st->next_index ;

	keep_from = (unsigned long) min_index ;

	if (keep_from > base)
	{
		size_t drop = (size_t) (keep_from - base) ;
		size_t left = st->hist_frames - drop ;

		memmove (st->hist, st->hist + drop * st->channels,
			left * (size_t) st->channels * sizeof (float)) ;
		st->hist_frames = left ;
	} ;
} /* halfband_compact */

static void
halfband_emit (SRC_HALFBAND_STATE *st, const float *view, size_t view_frames,
			float *out, size_t out_slot)
{
	const float *coeffs = src_halfband_coeffs () ;
	long centre = (long) (2 * st->out_count) ;
	int ch ;

	for (ch = 0 ; ch < st->channels ; ch++)
	{
		float acc = 0.5f * halfband_get_sample (st, view, view_frames, centre, ch) ;
		int k ;

		/* Even non centre taps are structurally zero. */
		for (k = 0 ; k < SRC_HALFBAND_NCOEFF ; k++)
		{
			long d = (long) (2 * k + 1) ;
			float left = halfband_get_sample (st, view, view_frames, centre - d, ch) ;
			float right = halfband_get_sample (st, view, view_frames, centre + d, ch) ;

			acc += coeffs [k] * (left + right) ;
		} ;

		out [out_slot * st->channels + ch] = acc ;
	} ;

	st->out_count++ ;
} /* halfband_emit */

int
src_halfband_process (SRC_HALFBAND_STATE *st, const SRC_HALFBAND_IO *io,
			SRC_HALFBAND_RESULT *result)
{
	const float *in ;
	const float *view ;
	float *out ;
	size_t in_frames, out_cap, view_frames ;
	size_t in_used = 0, out_gen = 0 ;
	int want_eof ;

	assert (st != NULL && io != NULL && result != NULL) ;

	result->in_used = 0 ;
	result->out_gen = 0 ;
	result->drained = st->drained ;

	if (st->hist == NULL)
		return SRC_ERR_NO_PRIVATE ;

	in = io->in ;
	in_frames = (size_t) io->in_frames ;
	out = io->out ;
	out_cap = (size_t) io->out_cap ;
	/* A latched EOF keeps draining even if later calls omit the flag. */
	want_eof = (io->end_of_input || st->eof) ? 1 : 0 ;

	if ((in_frames > 0 && in == NULL) || (out_cap > 0 && out == NULL))
		return SRC_ERR_BAD_DATA_PTR ;

	/* A closed stream accepts no further input. */
	if (st->eof && in_frames > 0)
		return SRC_ERR_BAD_DATA ;

	if (st->drained)
		return SRC_ERR_NO_ERROR ;

	/* Zero output capacity : consume nothing and do not latch EOF either. */
	if (out_cap == 0)
		return SRC_ERR_NO_ERROR ;

	view = in ;
	view_frames = in_frames ;

	for (;;)
	{
		/*
		** Emit every output frame whose full window is currently visible.
		** The retained history plus the remaining chunk view cover every
		** index up to next_index + view_frames.
		*/
		while (out_gen < out_cap)
		{
			unsigned long j = st->out_count ;
			unsigned long avail = st->next_index + (unsigned long) view_frames ;
			long hi = (long) (2 * j) + SRC_HALFBAND_EDGE ;

			if ((unsigned long) hi < avail)
			{
				halfband_emit (st, view, view_frames, out, out_gen) ;
				out_gen++ ;
				continue ;
			} ;

			/* Right window incomplete. Without EOF we must wait for data. */
			if (!want_eof)
				break ;

			/*
			** EOF propagation : emit the remaining valid edge frames
			** (2*j < N), zero padding the right window. Once 2*j >= N the
			** stage is fully drained.
			*/
			if ((long) (2 * j) >= (long) avail)
			{
				st->drained = 1 ;
				/* The whole stream is converted, so the chunk is consumed. */
				in_used = in_frames ;
				goto finish ;
			} ;

			halfband_emit (st, view, view_frames, out, out_gen) ;
			out_gen++ ;
		} ;

		if (in_used >= in_frames)
			break ;

		/* Retain as much of the presented chunk as the history can hold. */
		halfband_compact (st) ;

		if (st->hist_frames >= st->hist_cap)
		{
			/*
			** Retention is full; the caller has to take output frames first.
			** A full history always completes the next window, so this only
			** happens when the output capacity is exhausted.
			*/
			break ;
		} ;

		size_t room = st->hist_cap - st->hist_frames ;
		size_t take = in_frames - in_used ;

		if (take > room)
			take = room ;

		memcpy (st->hist + st->hist_frames * st->channels,
			view,
			take * (size_t) st->channels * sizeof (float)) ;

		st->hist_frames += take ;
		st->next_index += (unsigned long) take ;
		in_used += take ;

		/* The retained prefix leaves the view; its span stays unchanged. */
		view += take * st->channels ;
		view_frames -= take ;
	} ;

finish:
	/* The source only closes once the whole presented chunk was accepted. */
	if (want_eof && in_used == in_frames)
		st->eof = 1 ;

	halfband_compact (st) ;

	result->in_used = in_used ;
	result->out_gen = out_gen ;
	result->drained = st->drained ;

	return SRC_ERR_NO_ERROR ;
} /* src_halfband_process */
