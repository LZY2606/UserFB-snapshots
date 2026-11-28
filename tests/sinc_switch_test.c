/*
** Copyright (c) 2002-2026, Erik de Castro Lopo <erikd@mega-nerd.com>
** All rights reserved.
**
** This code is released under 2-clause BSD license. Please see the
** file at : https://github.com/libsndfile/libsamplerate/blob/master/COPYING
*/

/*
** Tests for continuous sinc quality switching:
**   src_prepare_sinc_switch(), src_set_sinc_quality()
**
** A switching state is compared against ordinary instances that always run a
** single quality. The source position advanced for a given ratio and input is
** independent of the quality, so those plain instances give the exact old- and
** new-quality values at every source position; the cross-fade can then be
** checked sample by sample.
*/

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <samplerate.h>

#include "../task_support/check.h"

#define FIXED_RATIO 0.75
#define BLEND_TOL   2.0e-6

/*----------------------------------------------------------------------------------------
** Helpers.
*/

static float *
make_input (long frames, int channels)
{	float *input = (float *) malloc (sizeof (float) * frames * channels) ;
	long i ;
	int ch ;

	if (input == NULL)
		return NULL ;

	for (i = 0 ; i < frames ; i++)
	{	double base = 0.4 * sin (0.131 * i) + 0.2 * cos (0.373 * i) + 0.1 * sin (1.7 * i) ;
		for (ch = 0 ; ch < channels ; ch++)
		{	double v ;
			switch (ch)
			{	case 0 : v = base ; break ;
				case 1 : v = 0.3 * cos (0.091 * i) - 0.15 * sin (0.53 * i) ; break ;
				case 2 : v = 0.25 * sin (0.211 * i + 1.0) ; break ;
				default : v = 0.2 * cos (0.311 * i + 0.5) ; break ;
				} ;
			input [i * channels + ch] = (float) v ;
			} ;
		} ;

	return input ;
} /* make_input */

static double
max_abs_diff (const float *a, const float *b, long count)
{	double worst = 0.0 ;
	long i ;

	for (i = 0 ; i < count ; i++)
	{	double diff = fabs ((double) a [i] - (double) b [i]) ;
		if (diff > worst)
			worst = diff ;
		} ;

	return worst ;
} /* max_abs_diff */

/* One ordinary instance over one buffer, always one quality. */
static long
plain_run (int converter, int channels, const float *input, long in_frames,
			double ratio, float *output, long out_cap)
{	int error ;
	SRC_STATE *state ;
	SRC_DATA data ;
	long frames ;

	if ((state = src_new (converter, channels, &error)) == NULL)
		return -1 ;

	memset (&data, 0, sizeof (data)) ;
	data.data_in = input ;
	data.data_out = output ;
	data.input_frames = in_frames ;
	data.output_frames = out_cap ;
	data.end_of_input = 1 ;
	data.src_ratio = ratio ;

	if (src_process (state, &data) != 0)
		frames = -1 ;
	else
		frames = data.output_frames_gen ;

	src_delete (state) ;
	return frames ;
} /* plain_run */

/* A prepared instance over one buffer, optionally switching before any output.
** to_type < 0 means no switch. */
static long
prepared_whole_run (int from_type, int to_type, long fade, int channels,
					const float *input, long in_frames, double ratio,
					float *output, long out_cap)
{	int error ;
	SRC_STATE *state ;
	SRC_DATA data ;
	long frames ;

	if ((state = src_new (from_type, channels, &error)) == NULL)
		return -1 ;
	if (src_prepare_sinc_switch (state) != 0)
	{	src_delete (state) ;
		return -1 ;
		} ;
	if (to_type >= 0 && src_set_sinc_quality (state, to_type, fade) != 0)
	{	src_delete (state) ;
		return -1 ;
		} ;

	memset (&data, 0, sizeof (data)) ;
	data.data_in = input ;
	data.data_out = output ;
	data.input_frames = in_frames ;
	data.output_frames = out_cap ;
	data.end_of_input = 1 ;
	data.src_ratio = ratio ;

	if (src_process (state, &data) != 0)
		frames = -1 ;
	else
		frames = data.output_frames_gen ;

	src_delete (state) ;
	return frames ;
} /* prepared_whole_run */

/* Expected output: frames before `at` use old, frames at .. at+fade-1 use the
** weight (idx-at+1)/fade, the rest use new. With fade == 0 every frame from
** `at` on uses new. Returns the largest absolute error, or a huge value if a
** reference run is too short. */
static double
blend_error (const float *out, long out_frames, int channels,
				const float *old_out, long old_frames,
				const float *new_out, long new_frames,
				long at, long fade)
{	double worst = 0.0 ;
	long idx ;
	int ch ;

	if (old_frames < out_frames || new_frames < out_frames)
		return 1.0e30 ;

	for (idx = 0 ; idx < out_frames ; idx++)
	{	double weight ;

		if (idx < at)
			weight = 0.0 ;
		else if (fade == 0)
			weight = 1.0 ;
		else if (idx < at + fade)
			weight = (double) (idx - at + 1) / (double) fade ;
		else
			weight = 1.0 ;

		for (ch = 0 ; ch < channels ; ch++)
		{	long i = idx * channels + ch ;
			double expected = (1.0 - weight) * (double) old_out [i] + weight * (double) new_out [i] ;
			double diff = fabs ((double) out [i] - expected) ;
			if (diff > worst)
				worst = diff ;
			} ;
		} ;

	return worst ;
} /* blend_error */

/* Drive a state in chunks. If switch_at >= 0, src_set_sinc_quality is called
** when the output position first reaches switch_at; because a call can only be
** made between src_process invocations, the switch takes effect at a chunk
** boundary. *switch_result receives the call's return value (9999 if unused)
** and *actual_switch the output position at which the switch was requested.
** in_chunk / out_cap of 0 mean "all remaining". Returns output frames or -1. */
static long
drive_chunked (SRC_STATE *state, int channels, const float *input, long in_frames,
				double ratio, int in_chunk, long out_cap,
				float *output, long out_max,
				long switch_at, int to_type, long fade,
				int *switch_result, long *actual_switch)
{	long in_pos = 0, out_pos = 0 ;
	int switched = 0 ;

	if (switch_result != NULL)
		*switch_result = 9999 ;
	if (actual_switch != NULL)
		*actual_switch = -1 ;

	for (;;)
	{	SRC_DATA data ;
		long avail, room ;
		int error ;

		if (out_pos >= out_max)
			break ;

		memset (&data, 0, sizeof (data)) ;

		avail = in_frames - in_pos ;
		if (avail < 0)
			avail = 0 ;
		if (in_chunk > 0 && avail > in_chunk)
			avail = in_chunk ;

		room = out_max - out_pos ;
		if (out_cap > 0 && out_cap < room)
			room = out_cap ;

		/* A pending switch must take effect at exactly switch_at regardless of
		** the output capacity, so do not let this call overshoot it. */
		if (!switched && switch_at >= 0 && to_type >= 0 && out_pos < switch_at && out_pos + room > switch_at)
			room = switch_at - out_pos ;

		data.data_in = input + in_pos * channels ;
		data.input_frames = avail ;
		data.data_out = output + out_pos * channels ;
		data.output_frames = room ;
		data.end_of_input = (in_pos + avail >= in_frames) ;
		data.src_ratio = ratio ;

		if (!switched && switch_at >= 0 && out_pos >= switch_at && to_type >= 0)
		{	int result = src_set_sinc_quality (state, to_type, fade) ;
			if (switch_result != NULL)
				*switch_result = result ;
			if (actual_switch != NULL)
				*actual_switch = out_pos ;
			switched = 1 ;
			} ;

		error = src_process (state, &data) ;
		if (error != 0)
			return -1 ;

		in_pos += data.input_frames_used ;
		out_pos += data.output_frames_gen ;

		if (data.end_of_input && data.output_frames_gen == 0 && data.input_frames_used == 0)
			break ;
		} ;

	return out_pos ;
} /* drive_chunked */

/* A resumable chunked feeder. Unlike drive_chunked it remembers where it is, so
** a caller can stop part-way through the stream, make a quality request, and
** then continue from exactly the same point. */
struct feed_state
{	const float	*input ;
	float		*output ;
	long		in_frames, in_pos ;
	long		out_max, out_pos ;
	int			channels, in_chunk ;
	long		out_cap ;
	double		ratio ;
	int			done ;
} ;

/* Feed until out_pos reaches stop_out (stop_out < 0 means until EOF) or the
** stream ends. Returns 1 when more output remains, 0 at EOF, -1 on error. */
static int
feed_until (SRC_STATE *state, struct feed_state *f, long stop_out)
{	while (!f->done)
	{	SRC_DATA data ;
		long avail, room ;
		int error ;

		if (stop_out >= 0 && f->out_pos >= stop_out)
			return 1 ;
		if (f->out_pos >= f->out_max)
			{	f->done = 1 ;
			return 0 ;
			} ;

		memset (&data, 0, sizeof (data)) ;

		avail = f->in_frames - f->in_pos ;
		if (avail < 0)
			avail = 0 ;
		if (f->in_chunk > 0 && avail > f->in_chunk)
			avail = f->in_chunk ;

		room = f->out_max - f->out_pos ;
		if (f->out_cap > 0 && f->out_cap < room)
			room = f->out_cap ;

		data.data_in = f->input + f->in_pos * f->channels ;
		data.input_frames = avail ;
		data.data_out = f->output + f->out_pos * f->channels ;
		data.output_frames = room ;
		data.end_of_input = (f->in_pos + avail >= f->in_frames) ;
		data.src_ratio = f->ratio ;

		error = src_process (state, &data) ;
		if (error != 0)
			return -1 ;

		f->in_pos += data.input_frames_used ;
		f->out_pos += data.output_frames_gen ;

		if (data.end_of_input && data.output_frames_gen == 0 && data.input_frames_used == 0)
			f->done = 1 ;
		} ;

	return 0 ;
} /* feed_until */

/*----------------------------------------------------------------------------------------
** Blend group.
*/

static int
case_blend_fast_to_best (void)
{	const long in_frames = 8192 ;
	const int channels = 2, fade = 512 ;
	float *input, *old_out, *new_out, *out ;
	long n_old, n_new, n_out ;

	input = make_input (in_frames, channels) ;
	old_out = (float *) malloc (sizeof (float) * in_frames * 4 * channels) ;
	new_out = (float *) malloc (sizeof (float) * in_frames * 4 * channels) ;
	out = (float *) malloc (sizeof (float) * in_frames * 4 * channels) ;
	TASK_CHECK (input && old_out && new_out && out) ;

	n_old = plain_run (SRC_SINC_FASTEST, channels, input, in_frames, FIXED_RATIO, old_out, in_frames * 4) ;
	n_new = plain_run (SRC_SINC_BEST_QUALITY, channels, input, in_frames, FIXED_RATIO, new_out, in_frames * 4) ;
	n_out = prepared_whole_run (SRC_SINC_FASTEST, SRC_SINC_BEST_QUALITY, fade, channels,
								input, in_frames, FIXED_RATIO, out, in_frames * 4) ;

	TASK_CHECK (n_old > 0 && n_new == n_old && n_out == n_old) ;
	TASK_CHECK (blend_error (out, n_out, channels, old_out, n_old, new_out, n_new, 0, fade) <= BLEND_TOL) ;

	free (input) ; free (old_out) ; free (new_out) ; free (out) ;
	return 0 ;
} /* case_blend_fast_to_best */

static int
case_blend_best_to_fast (void)
{	const long in_frames = 4096 ;
	const int channels = 2, fade = 333 ;
	float *input, *old_out, *new_out, *out ;
	long n_old, n_new, n_out ;

	input = make_input (in_frames, channels) ;
	old_out = (float *) malloc (sizeof (float) * in_frames * 4 * channels) ;
	new_out = (float *) malloc (sizeof (float) * in_frames * 4 * channels) ;
	out = (float *) malloc (sizeof (float) * in_frames * 4 * channels) ;
	TASK_CHECK (input && old_out && new_out && out) ;

	n_old = plain_run (SRC_SINC_BEST_QUALITY, channels, input, in_frames, FIXED_RATIO, old_out, in_frames * 4) ;
	n_new = plain_run (SRC_SINC_FASTEST, channels, input, in_frames, FIXED_RATIO, new_out, in_frames * 4) ;
	n_out = prepared_whole_run (SRC_SINC_BEST_QUALITY, SRC_SINC_FASTEST, fade, channels,
								input, in_frames, FIXED_RATIO, out, in_frames * 4) ;

	TASK_CHECK (n_old > 0 && n_new == n_old && n_out == n_old) ;
	TASK_CHECK (blend_error (out, n_out, channels, old_out, n_old, new_out, n_new, 0, fade) <= BLEND_TOL) ;

	free (input) ; free (old_out) ; free (new_out) ; free (out) ;
	return 0 ;
} /* case_blend_best_to_fast */

static int
case_blend_medium_to_best_mono (void)
{	const long in_frames = 4096 ;
	const int channels = 1, fade = 100 ;
	float *input, *old_out, *new_out, *out ;
	long n_old, n_new, n_out ;

	input = make_input (in_frames, channels) ;
	old_out = (float *) malloc (sizeof (float) * in_frames * 4 * channels) ;
	new_out = (float *) malloc (sizeof (float) * in_frames * 4 * channels) ;
	out = (float *) malloc (sizeof (float) * in_frames * 4 * channels) ;
	TASK_CHECK (input && old_out && new_out && out) ;

	n_old = plain_run (SRC_SINC_MEDIUM_QUALITY, channels, input, in_frames, FIXED_RATIO, old_out, in_frames * 4) ;
	n_new = plain_run (SRC_SINC_BEST_QUALITY, channels, input, in_frames, FIXED_RATIO, new_out, in_frames * 4) ;
	n_out = prepared_whole_run (SRC_SINC_MEDIUM_QUALITY, SRC_SINC_BEST_QUALITY, fade, channels,
								input, in_frames, FIXED_RATIO, out, in_frames * 4) ;

	TASK_CHECK (n_old > 0 && n_new == n_old && n_out == n_old) ;
	TASK_CHECK (blend_error (out, n_out, channels, old_out, n_old, new_out, n_new, 0, fade) <= BLEND_TOL) ;

	free (input) ; free (old_out) ; free (new_out) ; free (out) ;
	return 0 ;
} /* case_blend_medium_to_best_mono */

static int
case_blend_step_all_pairs (void)
{	const long in_frames = 2048 ;
	const int channels = 2 ;
	const int qualities [3] = { SRC_SINC_BEST_QUALITY, SRC_SINC_MEDIUM_QUALITY, SRC_SINC_FASTEST } ;
	float *input, *target, *out ;
	long n_target, n_out ;
	int a, b ;

	input = make_input (in_frames, channels) ;
	target = (float *) malloc (sizeof (float) * in_frames * 4 * channels) ;
	out = (float *) malloc (sizeof (float) * in_frames * 4 * channels) ;
	TASK_CHECK (input && target && out) ;

	for (a = 0 ; a < 3 ; a++)
	{	for (b = 0 ; b < 3 ; b++)
		{	n_target = plain_run (qualities [b], channels, input, in_frames, FIXED_RATIO, target, in_frames * 4) ;
			/* fade_frames == 0: the new quality takes effect on the next frame. */
			n_out = prepared_whole_run (qualities [a], qualities [b], 0, channels,
										input, in_frames, FIXED_RATIO, out, in_frames * 4) ;
			TASK_CHECK (n_target > 0 && n_out == n_target) ;
			TASK_CHECK (max_abs_diff (out, target, n_target * channels) <= BLEND_TOL) ;
			} ;
		} ;

	free (input) ; free (target) ; free (out) ;
	return 0 ;
} /* case_blend_step_all_pairs */

static int
case_blend_same_quality_no_transition (void)
{	const long in_frames = 4096 ;
	const int channels = 2, fade = 1000 ;
	float *input, *ref, *out ;
	long n_ref, n_out ;

	input = make_input (in_frames, channels) ;
	ref = (float *) malloc (sizeof (float) * in_frames * 4 * channels) ;
	out = (float *) malloc (sizeof (float) * in_frames * 4 * channels) ;
	TASK_CHECK (input && ref && out) ;

	n_ref = plain_run (SRC_SINC_MEDIUM_QUALITY, channels, input, in_frames, FIXED_RATIO, ref, in_frames * 4) ;
	n_out = prepared_whole_run (SRC_SINC_MEDIUM_QUALITY, SRC_SINC_MEDIUM_QUALITY, fade, channels,
								input, in_frames, FIXED_RATIO, out, in_frames * 4) ;
	TASK_CHECK (n_ref > 0 && n_out == n_ref) ;
	TASK_CHECK (max_abs_diff (out, ref, n_ref * channels) <= BLEND_TOL) ;

	free (input) ; free (ref) ; free (out) ;
	return 0 ;
} /* case_blend_same_quality_no_transition */

static int
case_blend_multichannel_shared_weights (void)
{	const long in_frames = 4096 ;
	const int channels = 4, fade = 257 ;
	float *input, *old_out, *new_out, *out ;
	long n_old, n_new, n_out ;

	input = make_input (in_frames, channels) ;
	old_out = (float *) malloc (sizeof (float) * in_frames * 4 * channels) ;
	new_out = (float *) malloc (sizeof (float) * in_frames * 4 * channels) ;
	out = (float *) malloc (sizeof (float) * in_frames * 4 * channels) ;
	TASK_CHECK (input && old_out && new_out && out) ;

	n_old = plain_run (SRC_SINC_FASTEST, channels, input, in_frames, FIXED_RATIO, old_out, in_frames * 4) ;
	n_new = plain_run (SRC_SINC_MEDIUM_QUALITY, channels, input, in_frames, FIXED_RATIO, new_out, in_frames * 4) ;
	n_out = prepared_whole_run (SRC_SINC_FASTEST, SRC_SINC_MEDIUM_QUALITY, fade, channels,
								input, in_frames, FIXED_RATIO, out, in_frames * 4) ;

	TASK_CHECK (n_old > 0 && n_new == n_old && n_out == n_old) ;
	/* blend_error applies the same j/fade weight on every channel. */
	TASK_CHECK (blend_error (out, n_out, channels, old_out, n_old, new_out, n_new, 0, fade) <= BLEND_TOL) ;

	free (input) ; free (old_out) ; free (new_out) ; free (out) ;
	return 0 ;
} /* case_blend_multichannel_shared_weights */

/*----------------------------------------------------------------------------------------
** Streaming group.
*/

static int
case_streaming_chunk_invariance (void)
{	const long in_frames = 4096 ;
	const int channels = 2, fade = 300 ;
	const int chunks [4] = { 1, 17, 257, 4096 } ;
	const long caps [4] = { 1000000, 13, 1, 777 } ;
	float *input, *old_out, *new_out, *out ;
	long n_old, n_new, n_out ;
	int ci, oi ;

	input = make_input (in_frames, channels) ;
	old_out = (float *) malloc (sizeof (float) * in_frames * 4 * channels) ;
	new_out = (float *) malloc (sizeof (float) * in_frames * 4 * channels) ;
	out = (float *) malloc (sizeof (float) * in_frames * 4 * channels) ;
	TASK_CHECK (input && old_out && new_out && out) ;

	n_old = plain_run (SRC_SINC_FASTEST, channels, input, in_frames, FIXED_RATIO, old_out, in_frames * 4) ;
	n_new = plain_run (SRC_SINC_BEST_QUALITY, channels, input, in_frames, FIXED_RATIO, new_out, in_frames * 4) ;
	TASK_CHECK (n_old > 0 && n_new == n_old) ;

	for (ci = 0 ; ci < 4 ; ci++)
	{	for (oi = 0 ; oi < 4 ; oi++)
		{	SRC_STATE *state ;
			int error ;

			state = src_new (SRC_SINC_FASTEST, channels, &error) ;
			TASK_CHECK (state != NULL) ;
			TASK_CHECK (src_prepare_sinc_switch (state) == 0) ;
			TASK_CHECK (src_set_sinc_quality (state, SRC_SINC_BEST_QUALITY, fade) == 0) ;

			n_out = drive_chunked (state, channels, input, in_frames, FIXED_RATIO,
									chunks [ci], caps [oi], out, in_frames * 4,
									-1, -1, 0, NULL, NULL) ;
			src_delete (state) ;

			TASK_CHECK (n_out == n_old) ;
			TASK_CHECK (blend_error (out, n_out, channels, old_out, n_old,
										new_out, n_new, 0, fade) <= BLEND_TOL) ;
			} ;
		} ;

	free (input) ; free (old_out) ; free (new_out) ; free (out) ;
	return 0 ;
} /* case_streaming_chunk_invariance */

static int
case_streaming_switch_not_at_start (void)
{	const long in_frames = 8192 ;
	const int channels = 2, fade = 333 ;
	const long at = 1500 ;
	float *input, *old_out, *new_out, *out ;
	long n_old, n_new, n_out, actual_switch ;
	SRC_STATE *state ;
	int error, switch_result ;

	input = make_input (in_frames, channels) ;
	old_out = (float *) malloc (sizeof (float) * in_frames * 4 * channels) ;
	new_out = (float *) malloc (sizeof (float) * in_frames * 4 * channels) ;
	out = (float *) malloc (sizeof (float) * in_frames * 4 * channels) ;
	TASK_CHECK (input && old_out && new_out && out) ;

	n_old = plain_run (SRC_SINC_MEDIUM_QUALITY, channels, input, in_frames, FIXED_RATIO, old_out, in_frames * 4) ;
	n_new = plain_run (SRC_SINC_FASTEST, channels, input, in_frames, FIXED_RATIO, new_out, in_frames * 4) ;
	TASK_CHECK (n_old > 0 && n_new == n_old) ;

	state = src_new (SRC_SINC_MEDIUM_QUALITY, channels, &error) ;
	TASK_CHECK (state != NULL) ;
	TASK_CHECK (src_prepare_sinc_switch (state) == 0) ;

	n_out = drive_chunked (state, channels, input, in_frames, FIXED_RATIO,
							257, 64, out, in_frames * 4, at, SRC_SINC_FASTEST, fade, &switch_result, &actual_switch) ;
	src_delete (state) ;

	TASK_CHECK (switch_result == 0) ;
	TASK_CHECK (n_out == n_old) ;
	/* The driver stops output exactly at `at`, so the switch takes effect on the
	** very next frame regardless of the output capacity, and the blend is
	** measured from `at`. */
	TASK_CHECK (actual_switch == at) ;
	TASK_CHECK (blend_error (out, n_out, channels, old_out, n_old, new_out, n_new, at, fade) <= BLEND_TOL) ;
	/* Frames before the switch are still exactly the old quality. */
	TASK_CHECK (max_abs_diff (out, old_out, at * channels) <= BLEND_TOL) ;

	free (input) ; free (old_out) ; free (new_out) ; free (out) ;
	return 0 ;
} /* case_streaming_switch_not_at_start */

struct callback_feed
{	const float	*data ;
	long		pos, frames ;
	int			channels, chunk ;
} ;

static long
callback_feed_fn (void *v, float **data)
{	struct callback_feed *f = (struct callback_feed *) v ;
	long n = f->frames - f->pos ;

	if (n <= 0)
		return 0 ;
	if (n > f->chunk)
		n = f->chunk ;
	*data = (float *) f->data + f->pos * f->channels ;
	f->pos += n ;
	return n ;
} /* callback_feed_fn */

static int
case_streaming_callback (void)
{	const long in_frames = 6000 ;
	const int channels = 2, fade = 400 ;
	float *input, *old_out, *new_out, *ref, *cb_out ;
	long n_old, n_new, n_ref, n_cb ;
	int error ;

	input = make_input (in_frames, channels) ;
	old_out = (float *) malloc (sizeof (float) * in_frames * 4 * channels) ;
	new_out = (float *) malloc (sizeof (float) * in_frames * 4 * channels) ;
	ref = (float *) malloc (sizeof (float) * in_frames * 4 * channels) ;
	cb_out = (float *) malloc (sizeof (float) * in_frames * 4 * channels) ;
	TASK_CHECK (input && old_out && new_out && ref && cb_out) ;

	n_old = plain_run (SRC_SINC_FASTEST, channels, input, in_frames, FIXED_RATIO, old_out, in_frames * 4) ;
	n_new = plain_run (SRC_SINC_BEST_QUALITY, channels, input, in_frames, FIXED_RATIO, new_out, in_frames * 4) ;
	n_ref = prepared_whole_run (SRC_SINC_FASTEST, SRC_SINC_BEST_QUALITY, fade, channels,
								input, in_frames, FIXED_RATIO, ref, in_frames * 4) ;
	TASK_CHECK (n_old > 0 && n_new == n_old && n_ref == n_old) ;

	/* Drive the real callback processing path with a small, uneven feed. */
	{
		struct callback_feed f ;
		SRC_STATE *state ;
		long got = 0 ;

		f.data = input ; f.pos = 0 ; f.frames = in_frames ;
		f.channels = channels ; f.chunk = 131 ;

		state = src_callback_new (callback_feed_fn, SRC_SINC_FASTEST, channels, &error, &f) ;
		TASK_CHECK (state != NULL) ;
		TASK_CHECK (src_prepare_sinc_switch (state) == 0) ;
		TASK_CHECK (src_set_sinc_quality (state, SRC_SINC_BEST_QUALITY, fade) == 0) ;

		while (got < n_ref)
		{	long r = src_callback_read (state, FIXED_RATIO, n_ref - got, cb_out + got * channels) ;
			if (r <= 0)
				break ;
			got += r ;
			} ;
		src_delete (state) ;

		n_cb = got ;
		TASK_CHECK (n_cb == n_ref) ;
		TASK_CHECK (max_abs_diff (cb_out, ref, n_cb * channels) <= BLEND_TOL) ;
		TASK_CHECK (blend_error (cb_out, n_cb, channels, old_out, n_old, new_out, n_new, 0, fade) <= BLEND_TOL) ;
		} ;

	free (input) ; free (old_out) ; free (new_out) ; free (ref) ; free (cb_out) ;
	return 0 ;
} /* case_streaming_callback */

static int
case_streaming_long_prefix_upgrade (void)
{	const long in_frames = 48000 ;
	const int channels = 2, fade = 1024 ;
	const long at = 20000 ;
	float *input, *old_out, *new_out, *out ;
	long n_old, n_new, n_out, actual_switch ;
	SRC_STATE *state ;
	int error, switch_result ;

	input = make_input (in_frames, channels) ;
	old_out = (float *) malloc (sizeof (float) * in_frames * 4 * channels) ;
	new_out = (float *) malloc (sizeof (float) * in_frames * 4 * channels) ;
	out = (float *) malloc (sizeof (float) * in_frames * 4 * channels) ;
	TASK_CHECK (input && old_out && new_out && out) ;

	n_old = plain_run (SRC_SINC_FASTEST, channels, input, in_frames, FIXED_RATIO, old_out, in_frames * 4) ;
	n_new = plain_run (SRC_SINC_BEST_QUALITY, channels, input, in_frames, FIXED_RATIO, new_out, in_frames * 4) ;
	TASK_CHECK (n_old > at + fade && n_new == n_old) ;

	/* Run fast for a long prefix - long enough that a plain fast instance would
	** have cycled its ring buffer many times - then upgrade to best. The wider
	** filter must still see the real past samples, not zeros. */
	state = src_new (SRC_SINC_FASTEST, channels, &error) ;
	TASK_CHECK (state != NULL) ;
	TASK_CHECK (src_prepare_sinc_switch (state) == 0) ;

	n_out = drive_chunked (state, channels, input, in_frames, FIXED_RATIO,
							301, 4000, out, in_frames * 4, at, SRC_SINC_BEST_QUALITY, fade, &switch_result, &actual_switch) ;
	src_delete (state) ;

	TASK_CHECK (switch_result == 0) ;
	TASK_CHECK (n_out == n_old) ;
	TASK_CHECK (actual_switch == at) ;
	TASK_CHECK (blend_error (out, n_out, channels, old_out, n_old, new_out, n_new, at, fade) <= BLEND_TOL) ;

	free (input) ; free (old_out) ; free (new_out) ; free (out) ;
	return 0 ;
} /* case_streaming_long_prefix_upgrade */

static int
case_streaming_ratio_changes (void)
{	const long in_frames = 24000 ;
	const int channels = 2 ;
	const long at = 5000 ;
	const double ratios [4] = { 0.9, 0.75, 1.1, 0.6 } ;
	float *input, *a_out, *b_out ;
	SRC_STATE *a, *b ;
	long a_pos = 0, b_pos = 0, a_in = 0, b_in = 0 ;
	int error, call = 0, switched = 0 ;

	input = make_input (in_frames, channels) ;
	a_out = (float *) malloc (sizeof (float) * in_frames * 8 * channels) ;
	b_out = (float *) malloc (sizeof (float) * in_frames * 8 * channels) ;
	TASK_CHECK (input && a_out && b_out) ;

	a = src_new (SRC_SINC_FASTEST, channels, &error) ;
	b = src_new (SRC_SINC_FASTEST, channels, &error) ;
	TASK_CHECK (a != NULL && b != NULL) ;
	TASK_CHECK (src_prepare_sinc_switch (a) == 0) ;
	TASK_CHECK (src_prepare_sinc_switch (b) == 0) ;

	/* Both prepared states see the same varying-ratio schedule; b also switches
	** quality part-way through. A switch must not alter the ratio handling or
	** the output timeline. */
	while (a_in < in_frames || b_in < in_frames)
	{	SRC_DATA da, db ;
		long chunk = 700 ;
		double r = ratios [(call / 3) % 4] ;
		long aa = in_frames - a_in, bb = in_frames - b_in ;

		if (aa > chunk) aa = chunk ;
		if (bb > chunk) bb = chunk ;

		memset (&da, 0, sizeof (da)) ;
		memset (&db, 0, sizeof (db)) ;

		da.data_in = input + a_in * channels ; da.input_frames = aa ;
		da.data_out = a_out + a_pos * channels ; da.output_frames = 3000 ;
		da.end_of_input = (a_in + aa >= in_frames) ; da.src_ratio = r ;

		db.data_in = input + b_in * channels ; db.input_frames = bb ;
		db.data_out = b_out + b_pos * channels ; db.output_frames = 3000 ;
		db.end_of_input = (b_in + bb >= in_frames) ; db.src_ratio = r ;

		/* a is a plain reference; b is prepared and switches once. */
		TASK_CHECK (src_process (a, &da) == 0) ;
		if (!switched && b_pos >= at)
		{	TASK_CHECK (src_set_sinc_quality (b, SRC_SINC_MEDIUM_QUALITY, 400) == 0) ;
			switched = 1 ;
			} ;
		TASK_CHECK (src_process (b, &db) == 0) ;

		a_in += da.input_frames_used ; a_pos += da.output_frames_gen ;
		b_in += db.input_frames_used ; b_pos += db.output_frames_gen ;
		call ++ ;

		if (da.end_of_input && da.output_frames_gen == 0 && da.input_frames_used == 0 &&
				db.end_of_input && db.output_frames_gen == 0 && db.input_frames_used == 0)
			break ;
		} ;

	TASK_CHECK (switched == 1) ;
	TASK_CHECK (a_in == b_in) ;
	TASK_CHECK (a_pos == b_pos) ;
	TASK_CHECK (a_pos > 0) ;
	/* Before the switch the two are bit-identical. */
	TASK_CHECK (max_abs_diff (a_out, b_out, (at < a_pos ? at : a_pos) * channels) == 0.0) ;

	src_delete (a) ;
	src_delete (b) ;
	free (input) ; free (a_out) ; free (b_out) ;
	return 0 ;
} /* case_streaming_ratio_changes */

/*----------------------------------------------------------------------------------------
** Lifecycle group.
*/

static int
case_lifecycle_prepare_requires_fresh (void)
{	const long in_frames = 2048 ;
	const int channels = 2 ;
	float *input, *scratch ;
	SRC_STATE *state ;
	int error ;

	input = make_input (in_frames, channels) ;
	scratch = (float *) malloc (sizeof (float) * in_frames * 4 * channels) ;
	TASK_CHECK (input && scratch) ;

	/* Preparing twice on a fresh state is harmless; reset keeps it prepared. */
	state = src_new (SRC_SINC_FASTEST, channels, &error) ;
	TASK_CHECK (state != NULL) ;
	TASK_CHECK (src_prepare_sinc_switch (state) == 0) ;
	TASK_CHECK (src_prepare_sinc_switch (state) == 0) ;
	TASK_CHECK (src_reset (state) == 0) ;
	TASK_CHECK (src_prepare_sinc_switch (state) == 0) ;
	src_delete (state) ;

	/* Once input has been submitted, preparation is refused; the converter
	** keeps working normally and quality switching stays unavailable. */
	state = src_new (SRC_SINC_FASTEST, channels, &error) ;
	TASK_CHECK (state != NULL) ;
	{
		SRC_DATA data ;
		memset (&data, 0, sizeof (data)) ;
		data.data_in = input ;
		data.input_frames = 256 ;
		data.data_out = scratch ;
		data.output_frames = 1024 ;
		data.end_of_input = 0 ;
		data.src_ratio = FIXED_RATIO ;
		TASK_CHECK (src_process (state, &data) == 0) ;
		TASK_CHECK (data.output_frames_gen > 0) ;
		} ;
	TASK_CHECK (src_prepare_sinc_switch (state) != 0) ;
	TASK_CHECK (src_set_sinc_quality (state, SRC_SINC_BEST_QUALITY, 0) != 0) ;
	/* It still processes further input. */
	{
		SRC_DATA data ;
		memset (&data, 0, sizeof (data)) ;
		data.data_in = input + 256 * channels ;
		data.input_frames = in_frames - 256 ;
		data.data_out = scratch ;
		data.output_frames = in_frames * 4 ;
		data.end_of_input = 1 ;
		data.src_ratio = FIXED_RATIO ;
		TASK_CHECK (src_process (state, &data) == 0) ;
		TASK_CHECK (data.output_frames_gen > 0) ;
		} ;
	src_delete (state) ;

	free (input) ; free (scratch) ;
	return 0 ;
} /* case_lifecycle_prepare_requires_fresh */

static int
case_lifecycle_unprepared_and_non_sinc (void)
{	const long in_frames = 2048 ;
	const int channels = 2 ;
	float *input, *ref, *out ;
	long n_ref, n_out ;
	SRC_STATE *state ;
	int error ;

	input = make_input (in_frames, channels) ;
	ref = (float *) malloc (sizeof (float) * in_frames * 4 * channels) ;
	out = (float *) malloc (sizeof (float) * in_frames * 4 * channels) ;
	TASK_CHECK (input && ref && out) ;

	/* A switch on an unprepared sinc state fails and leaves it untouched. */
	n_ref = plain_run (SRC_SINC_FASTEST, channels, input, in_frames, FIXED_RATIO, ref, in_frames * 4) ;
	state = src_new (SRC_SINC_FASTEST, channels, &error) ;
	TASK_CHECK (state != NULL) ;
	TASK_CHECK (src_set_sinc_quality (state, SRC_SINC_BEST_QUALITY, 100) != 0) ;
	n_out = drive_chunked (state, channels, input, in_frames, FIXED_RATIO, 0, 0, out, in_frames * 4, -1, -1, 0, NULL, NULL) ;
	src_delete (state) ;
	TASK_CHECK (n_out == n_ref) ;
	TASK_CHECK (max_abs_diff (out, ref, n_ref * channels) <= BLEND_TOL) ;

	/* Linear and zero order hold do not participate. */
	state = src_new (SRC_LINEAR, channels, &error) ;
	TASK_CHECK (state != NULL) ;
	TASK_CHECK (src_prepare_sinc_switch (state) != 0) ;
	TASK_CHECK (src_set_sinc_quality (state, SRC_SINC_FASTEST, 10) != 0) ;
	src_delete (state) ;

	state = src_new (SRC_ZERO_ORDER_HOLD, channels, &error) ;
	TASK_CHECK (state != NULL) ;
	TASK_CHECK (src_prepare_sinc_switch (state) != 0) ;
	TASK_CHECK (src_set_sinc_quality (state, SRC_SINC_FASTEST, 10) != 0) ;
	src_delete (state) ;

	free (input) ; free (ref) ; free (out) ;
	return 0 ;
} /* case_lifecycle_unprepared_and_non_sinc */

static int
case_lifecycle_invalid_requests_preserve_state (void)
{	const long in_frames = 4096 ;
	const int channels = 2, fade = 250 ;
	float *input, *old_out, *new_out, *out ;
	long n_old, n_new, n_out ;
	SRC_STATE *state ;
	int error ;

	input = make_input (in_frames, channels) ;
	old_out = (float *) malloc (sizeof (float) * in_frames * 4 * channels) ;
	new_out = (float *) malloc (sizeof (float) * in_frames * 4 * channels) ;
	out = (float *) malloc (sizeof (float) * in_frames * 4 * channels) ;
	TASK_CHECK (input && old_out && new_out && out) ;

	n_old = plain_run (SRC_SINC_FASTEST, channels, input, in_frames, FIXED_RATIO, old_out, in_frames * 4) ;
	n_new = plain_run (SRC_SINC_BEST_QUALITY, channels, input, in_frames, FIXED_RATIO, new_out, in_frames * 4) ;
	TASK_CHECK (n_old > 0 && n_new == n_old) ;

	state = src_new (SRC_SINC_FASTEST, channels, &error) ;
	TASK_CHECK (state != NULL) ;
	TASK_CHECK (src_prepare_sinc_switch (state) == 0) ;

	/* All rejected without disturbing the prepared state. */
	TASK_CHECK (src_set_sinc_quality (state, 12345, 10) != 0) ;
	TASK_CHECK (src_set_sinc_quality (state, SRC_LINEAR, 10) != 0) ;
	TASK_CHECK (src_set_sinc_quality (state, SRC_ZERO_ORDER_HOLD, 10) != 0) ;
	TASK_CHECK (src_set_sinc_quality (state, SRC_SINC_BEST_QUALITY, -1) != 0) ;

	/* The one valid request behaves as if it were the only one. */
	TASK_CHECK (src_set_sinc_quality (state, SRC_SINC_BEST_QUALITY, fade) == 0) ;
	n_out = drive_chunked (state, channels, input, in_frames, FIXED_RATIO, 0, 0, out, in_frames * 4,
							-1, -1, 0, NULL, NULL) ;
	src_delete (state) ;

	TASK_CHECK (n_out == n_old) ;
	TASK_CHECK (blend_error (out, n_out, channels, old_out, n_old, new_out, n_new, 0, fade) <= BLEND_TOL) ;

	free (input) ; free (old_out) ; free (new_out) ; free (out) ;
	return 0 ;
} /* case_lifecycle_invalid_requests_preserve_state */

static int
case_lifecycle_second_switch_during_fade (void)
{	const long in_frames = 6000 ;
	const int channels = 2, fade = 1000 ;
	float *input, *out_a, *out_b ;
	struct feed_state fa, fb ;
	SRC_STATE *a, *b ;
	long part ;
	int error, rejected, rc ;

	input = make_input (in_frames, channels) ;
	out_a = (float *) malloc (sizeof (float) * in_frames * 4 * channels) ;
	out_b = (float *) malloc (sizeof (float) * in_frames * 4 * channels) ;
	TASK_CHECK (input && out_a && out_b) ;

	/* a and b run the same fade from the same start. a receives a rejected
	** second request part-way through; b does not. If the rejection preserved
	** the fade, their outputs stay identical. */
	a = src_new (SRC_SINC_FASTEST, channels, &error) ;
	b = src_new (SRC_SINC_FASTEST, channels, &error) ;
	TASK_CHECK (a != NULL && b != NULL) ;
	TASK_CHECK (src_prepare_sinc_switch (a) == 0) ;
	TASK_CHECK (src_prepare_sinc_switch (b) == 0) ;
	TASK_CHECK (src_set_sinc_quality (a, SRC_SINC_BEST_QUALITY, fade) == 0) ;
	TASK_CHECK (src_set_sinc_quality (b, SRC_SINC_BEST_QUALITY, fade) == 0) ;

	memset (&fa, 0, sizeof (fa)) ;
	fa.input = input ; fa.output = out_a ; fa.in_frames = in_frames ;
	fa.out_max = in_frames * 4 ; fa.channels = channels ;
	fa.in_chunk = 113 ; fa.out_cap = 61 ; fa.ratio = FIXED_RATIO ;
	fb = fa ;
	fb.output = out_b ;
	fb.in_pos = fb.out_pos = 0 ;
	fb.done = 0 ;

	/* Advance both to the same point of the fade. fa and fb each keep their
	** own stream positions. */
	part = 400 ;
	rc = feed_until (a, &fa, part) ;
	TASK_CHECK (rc == 1) ;
	rc = feed_until (b, &fb, part) ;
	TASK_CHECK (rc == 1) ;
	TASK_CHECK (fa.out_pos == fb.out_pos) ;
	TASK_CHECK (fa.out_pos >= part && fa.out_pos < fade) ;

	/* A second request on a during the unfinished fade is rejected and changes
	** nothing. */
	rejected = src_set_sinc_quality (a, SRC_SINC_MEDIUM_QUALITY, 0) ;
	TASK_CHECK (rejected != 0) ;

	/* Finish both; they must still match exactly. */
	TASK_CHECK (feed_until (a, &fa, -1) == 0) ;
	TASK_CHECK (feed_until (b, &fb, -1) == 0) ;

	TASK_CHECK (fa.out_pos == fb.out_pos) ;
	TASK_CHECK (max_abs_diff (out_a, out_b, fa.out_pos * channels) == 0.0) ;
	TASK_CHECK (fa.out_pos > fade) ;	/* the request happened inside the fade */

	src_delete (a) ;
	src_delete (b) ;
	free (input) ; free (out_a) ; free (out_b) ;
	return 0 ;
} /* case_lifecycle_second_switch_during_fade */

static int
case_lifecycle_reset (void)
{	const long in_frames = 6000 ;
	const int channels = 2 ;
	float *input, *ref_old, *ref_new, *out ;
	long n_old, n_new, n_out ;
	SRC_STATE *state ;
	int error ;

	input = make_input (in_frames, channels) ;
	ref_old = (float *) malloc (sizeof (float) * in_frames * 4 * channels) ;
	ref_new = (float *) malloc (sizeof (float) * in_frames * 4 * channels) ;
	out = (float *) malloc (sizeof (float) * in_frames * 4 * channels) ;
	TASK_CHECK (input && ref_old && ref_new && out) ;

	n_old = plain_run (SRC_SINC_FASTEST, channels, input, in_frames, FIXED_RATIO, ref_old, in_frames * 4) ;
	n_new = plain_run (SRC_SINC_BEST_QUALITY, channels, input, in_frames, FIXED_RATIO, ref_new, in_frames * 4) ;
	TASK_CHECK (n_old > 0 && n_new == n_old) ;

	/* 1. Reset mid-fade restores the old quality; the state stays prepared. */
	state = src_new (SRC_SINC_FASTEST, channels, &error) ;
	TASK_CHECK (state != NULL) ;
	TASK_CHECK (src_prepare_sinc_switch (state) == 0) ;
	TASK_CHECK (src_set_sinc_quality (state, SRC_SINC_BEST_QUALITY, 1000000L) == 0) ;
	n_out = drive_chunked (state, channels, input, in_frames, FIXED_RATIO,
							500, 2000, out, in_frames * 4, -1, -1, 0, NULL, NULL) ;
	TASK_CHECK (n_out > 0) ;
	TASK_CHECK (src_reset (state) == 0) ;
	n_out = drive_chunked (state, channels, input, in_frames, FIXED_RATIO,
							500, 2000, out, in_frames * 4, -1, -1, 0, NULL, NULL) ;
	TASK_CHECK (n_out == n_old) ;
	TASK_CHECK (max_abs_diff (out, ref_old, n_out * channels) <= BLEND_TOL) ;

	/* Still prepared after the reset: a new switch works, including a step. */
	TASK_CHECK (src_reset (state) == 0) ;
	TASK_CHECK (src_set_sinc_quality (state, SRC_SINC_BEST_QUALITY, 0) == 0) ;
	n_out = drive_chunked (state, channels, input, in_frames, FIXED_RATIO,
							500, 2000, out, in_frames * 4, -1, -1, 0, NULL, NULL) ;
	TASK_CHECK (n_out == n_new) ;
	TASK_CHECK (max_abs_diff (out, ref_new, n_out * channels) <= BLEND_TOL) ;
	src_delete (state) ;

	/* 2. Reset after the fade completed keeps the new quality. */
	state = src_new (SRC_SINC_FASTEST, channels, &error) ;
	TASK_CHECK (state != NULL) ;
	TASK_CHECK (src_prepare_sinc_switch (state) == 0) ;
	{
		SRC_DATA data ;
		memset (&data, 0, sizeof (data)) ;
		data.data_in = input ; data.input_frames = in_frames ;
		data.data_out = out ; data.output_frames = in_frames * 4 ;
		data.end_of_input = 0 ; data.src_ratio = FIXED_RATIO ;
		TASK_CHECK (src_set_sinc_quality (state, SRC_SINC_BEST_QUALITY, 50) == 0) ;
		TASK_CHECK (src_process (state, &data) == 0) ;
		TASK_CHECK (data.output_frames_gen > 50) ;
		} ;
	TASK_CHECK (src_reset (state) == 0) ;
	n_out = drive_chunked (state, channels, input, in_frames, FIXED_RATIO,
							500, 2000, out, in_frames * 4, -1, -1, 0, NULL, NULL) ;
	TASK_CHECK (n_out == n_new) ;
	TASK_CHECK (max_abs_diff (out, ref_new, n_out * channels) <= BLEND_TOL) ;
	src_delete (state) ;

	free (input) ; free (ref_old) ; free (ref_new) ; free (out) ;
	return 0 ;
} /* case_lifecycle_reset */

static int
case_lifecycle_clone (void)
{	const long in_frames = 6000 ;
	const int channels = 2, fade = 800 ;
	float *input, *a_out, *b_out ;
	struct feed_state fa, fb ;
	SRC_STATE *state, *clone ;
	int error, rc ;

	input = make_input (in_frames, channels) ;
	a_out = (float *) malloc (sizeof (float) * in_frames * 4 * channels) ;
	b_out = (float *) malloc (sizeof (float) * in_frames * 4 * channels) ;
	TASK_CHECK (input && a_out && b_out) ;

	state = src_new (SRC_SINC_FASTEST, channels, &error) ;
	TASK_CHECK (state != NULL) ;
	TASK_CHECK (src_prepare_sinc_switch (state) == 0) ;
	TASK_CHECK (src_set_sinc_quality (state, SRC_SINC_BEST_QUALITY, fade) == 0) ;

	memset (&fa, 0, sizeof (fa)) ;
	fa.input = input ; fa.output = a_out ; fa.in_frames = in_frames ;
	fa.out_max = in_frames * 4 ; fa.channels = channels ;
	fa.in_chunk = 179 ; fa.out_cap = 53 ; fa.ratio = FIXED_RATIO ;

	/* Get well into the fade, then clone. The clone shares the fade state. */
	rc = feed_until (state, &fa, 300) ;
	TASK_CHECK (rc == 1) ;
	TASK_CHECK (fa.out_pos >= 300 && fa.out_pos < fade) ;

	clone = src_clone (state, &error) ;
	TASK_CHECK (clone != NULL) ;

	/* Both continue with the same remaining input; record the continuation
	** outputs separately. */
	{
		long start_out = fa.out_pos ;
		long start_in = fa.in_pos ;

		fb = fa ;
		fb.output = b_out ;
		fb.in_pos = start_in ;
		fb.out_pos = 0 ;
		fb.out_max = in_frames * 4 ;
		fb.done = 0 ;

		TASK_CHECK (feed_until (state, &fa, -1) == 0) ;
		TASK_CHECK (feed_until (clone, &fb, -1) == 0) ;
		TASK_CHECK (fa.out_pos - start_out == fb.out_pos) ;
		TASK_CHECK (max_abs_diff (a_out + start_out * channels, b_out, fb.out_pos * channels) == 0.0) ;
		TASK_CHECK (fa.out_pos > fade) ;
		} ;

	src_delete (state) ;
	src_delete (clone) ;

	free (input) ; free (a_out) ; free (b_out) ;
	return 0 ;
} /* case_lifecycle_clone */

static int
case_lifecycle_eof_not_extended (void)
{	const long in_frames = 5000 ;
	const int channels = 1 ;
	float *input, *ref_old, *ref_new, *out ;
	long n_old, n_new, n_out ;

	input = make_input (in_frames, channels) ;
	ref_old = (float *) malloc (sizeof (float) * in_frames * 4 * channels) ;
	ref_new = (float *) malloc (sizeof (float) * in_frames * 4 * channels) ;
	out = (float *) malloc (sizeof (float) * in_frames * 4 * channels) ;
	TASK_CHECK (input && ref_old && ref_new && out) ;

	n_old = plain_run (SRC_SINC_FASTEST, channels, input, in_frames, FIXED_RATIO, ref_old, in_frames * 4) ;
	n_new = plain_run (SRC_SINC_BEST_QUALITY, channels, input, in_frames, FIXED_RATIO, ref_new, in_frames * 4) ;
	TASK_CHECK (n_old > 0 && n_new == n_old) ;

	/* A fade far longer than the remaining stream must not add frames at EOF:
	** the program ends where the source ends, not when the fade would. */
	n_out = prepared_whole_run (SRC_SINC_FASTEST, SRC_SINC_BEST_QUALITY, 100000000L, channels,
								input, in_frames, FIXED_RATIO, out, in_frames * 4) ;
	TASK_CHECK (n_out == n_old) ;
	TASK_CHECK (n_out == n_new) ;
	TASK_CHECK (blend_error (out, n_out, channels, ref_old, n_old, ref_new, n_new, 0, 100000000L) <= BLEND_TOL) ;

	free (input) ; free (ref_old) ; free (ref_new) ; free (out) ;
	return 0 ;
} /* case_lifecycle_eof_not_extended */

/*----------------------------------------------------------------------------------------
** Case registry.
*/

const struct task_case task_cases [] =
{
	/* blend */
	{ "blend", "fast_to_best", case_blend_fast_to_best },
	{ "blend", "best_to_fast", case_blend_best_to_fast },
	{ "blend", "medium_to_best_mono", case_blend_medium_to_best_mono },
	{ "blend", "step_all_pairs", case_blend_step_all_pairs },
	{ "blend", "same_quality_no_transition", case_blend_same_quality_no_transition },
	{ "blend", "multichannel_shared_weights", case_blend_multichannel_shared_weights },

	/* streaming */
	{ "streaming", "chunk_invariance", case_streaming_chunk_invariance },
	{ "streaming", "switch_not_at_start", case_streaming_switch_not_at_start },
	{ "streaming", "callback", case_streaming_callback },
	{ "streaming", "long_prefix_upgrade", case_streaming_long_prefix_upgrade },
	{ "streaming", "ratio_changes", case_streaming_ratio_changes },

	/* lifecycle */
	{ "lifecycle", "prepare_requires_fresh", case_lifecycle_prepare_requires_fresh },
	{ "lifecycle", "unprepared_and_non_sinc", case_lifecycle_unprepared_and_non_sinc },
	{ "lifecycle", "invalid_requests_preserve_state", case_lifecycle_invalid_requests_preserve_state },
	{ "lifecycle", "second_switch_during_fade", case_lifecycle_second_switch_during_fade },
	{ "lifecycle", "reset", case_lifecycle_reset },
	{ "lifecycle", "clone", case_lifecycle_clone },
	{ "lifecycle", "eof_not_extended", case_lifecycle_eof_not_extended },
} ;

const size_t task_case_count = sizeof (task_cases) / sizeof (task_cases [0]) ;
