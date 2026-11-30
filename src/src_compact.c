/*
** Copyright (c) 2002-2021, Erik de Castro Lopo <erikd@mega-nerd.com>
** All rights reserved.
**
** This code is released under 2-clause BSD license. Please see the
** file at : https://github.com/libsndfile/libsamplerate/blob/master/COPYING
*/

#ifdef HAVE_CONFIG_H
#include	"config.h"
#endif

#include	<stdlib.h>
#include	<string.h>

#include	"samplerate.h"
#include	"common.h"

/*
** Forward in-place compaction.
**
** The caller keeps interleaved float PCM in one mutable work area and wants
** the converted result written back into the same area, the output slot being
** allowed to start at or before the input. This module drives the ordinary,
** non-overlapping converter through private buffers, so the generated frames
** are exactly those of a sequence of src_process() calls, while every write
** into the shared work area is ordered against the input frames still needed.
**
** Bounded per-instance storage:
**   staging - frames accepted from the work area but not yet consumed by the
**             converter; once copied here the work area no longer has to keep
**             those frames.
**   work    - private output slot; frames are copied out of it into the work
**             area only up to the first still-live input frame.
** The sizes depend solely on the channel count, the SINC filter window and
** the scratch capacity requested at preparation time, never on the number of
** frames presented in one call or on the recording length.
*/

/* Minimum number of frames the private output work buffer must hold. */
#define	COMPACT_MIN_WORK_FRAMES		8

/* Extra room kept in the staging area above the filter window. */
#define	COMPACT_STAGING_MARGIN		4

static long compact_half_window (SRC_STATE *state, double src_ratio) ;
static long compact_safe_room (const SRC_COMPACT *compact, long live_input_frame) ;
static long compact_drain_work (SRC_STATE *state, SRC_COMPACT *compact, long live_input_frame) ;
static void compact_shift_staging (SRC_STATE *state, long frames) ;

/*==========================================================================
** Bounded staging lifecycle.
*/

SRC_ERROR
compact_ctx_prepare (SRC_STATE *state, long scratch_frames)
{
	SRC_COMPACT_CTX *ctx ;
	long half_window, work_cap, staging_cap ;
	float *ptr ;

	if (state == NULL)
		return SRC_ERR_BAD_STATE ;

	half_window = compact_half_window (state, 1.0) ;
	work_cap = MAX (COMPACT_MIN_WORK_FRAMES, 2 * half_window + COMPACT_STAGING_MARGIN) ;
	staging_cap = 2 * half_window + COMPACT_STAGING_MARGIN ;

	if (scratch_frames > staging_cap)
		staging_cap = scratch_frames ;

	if ((ctx = state->compact) == NULL)
	{
		ctx = (SRC_COMPACT_CTX *) calloc (1, sizeof (SRC_COMPACT_CTX)) ;
		if (ctx == NULL)
			return SRC_ERR_MALLOC_FAILED ;
		state->compact = ctx ;
	} ;

	if (staging_cap > ctx->staging_cap)
	{
		ptr = (float *) realloc (ctx->staging,
					(size_t) staging_cap * (size_t) state->channels * sizeof (float)) ;
		if (ptr == NULL)
			return SRC_ERR_MALLOC_FAILED ;
		ctx->staging = ptr ;
		ctx->staging_cap = staging_cap ;
	} ;

	if (work_cap > ctx->work_cap)
	{
		ptr = (float *) realloc (ctx->work,
					(size_t) work_cap * (size_t) state->channels * sizeof (float)) ;
		if (ptr == NULL)
			return SRC_ERR_MALLOC_FAILED ;
		ctx->work = ptr ;
		ctx->work_cap = work_cap ;
	} ;

	return SRC_ERR_NO_ERROR ;
} /* compact_ctx_prepare */

void
compact_ctx_reset (SRC_STATE *state)
{
	SRC_COMPACT_CTX *ctx ;

	if (state == NULL || (ctx = state->compact) == NULL)
		return ;

	ctx->staging_len = 0 ;
	ctx->work_len = 0 ;
	ctx->work_pos = 0 ;
	ctx->done = SRC_FALSE ;
} /* compact_ctx_reset */

void
compact_ctx_release (SRC_STATE *state)
{
	SRC_COMPACT_CTX *ctx ;

	if (state == NULL || (ctx = state->compact) == NULL)
		return ;

	free (ctx->staging) ;
	free (ctx->work) ;
	free (ctx) ;
	state->compact = NULL ;
} /* compact_ctx_release */

/*==========================================================================
** Helpers.
*/

/*
** Half of the filter working window in interleaved frames for the given
** ratio, matching the half_filter_chan_len / channels computation used by
** the SINC process functions.
*/
static long
compact_half_window (SRC_STATE *state, double src_ratio)
{
	long half ;

	half = sinc_half_filter_frames (state) ;
	if (src_ratio < 1.0)
		half = (long) ((double) half / src_ratio + 0.5) ;

	return half ;
} /* compact_half_window */

/*
** Number of output frames that can be written contiguously from the slot
** start without touching the unaccepted input region
** [live_input_frame, input_frame + input_frames).
*/
static long
compact_safe_room (const SRC_COMPACT *compact, long live_input_frame)
{
	long input_end, out_start, out_end, room ;

	out_start = compact->output_frame ;
	out_end = out_start + compact->output_frames ;
	input_end = compact->input_frame + compact->input_frames ;

	/* Slot entirely before or entirely after the forbidden region. */
	if (out_end <= live_input_frame || out_start >= input_end)
		return compact->output_frames ;

	if (out_start >= live_input_frame)
		return 0 ;

	room = live_input_frame - out_start ;

	return room < compact->output_frames ? room : compact->output_frames ;
} /* compact_safe_room */

/*
** Copy generated frames from the private work buffer into the work area
** output slot, stopping at the first frame that would overwrite live input.
*/
static long
compact_drain_work (SRC_STATE *state, SRC_COMPACT *compact, long live_input_frame)
{
	SRC_COMPACT_CTX *ctx = state->compact ;
	long available, room, deliver ;

	available = ctx->work_len - ctx->work_pos ;
	if (available <= 0)
		return 0 ;

	room = compact_safe_room (compact, live_input_frame) - compact->output_frames_gen ;
	if (room <= 0)
		return 0 ;

	deliver = MIN (available, room) ;
	memcpy (compact->work_area + (compact->output_frame + compact->output_frames_gen) * state->channels,
			ctx->work + ctx->work_pos * state->channels,
			(size_t) deliver * (size_t) state->channels * sizeof (float)) ;

	ctx->work_pos += deliver ;
	compact->output_frames_gen += deliver ;

	return deliver ;
} /* compact_drain_work */

static void
compact_shift_staging (SRC_STATE *state, long frames)
{
	SRC_COMPACT_CTX *ctx = state->compact ;

	if (frames <= 0)
		return ;

	ctx->staging_len -= frames ;
	if (ctx->staging_len > 0)
		memmove (ctx->staging, ctx->staging + frames * state->channels,
				(size_t) ctx->staging_len * (size_t) state->channels * sizeof (float)) ;
} /* compact_shift_staging */

/*==========================================================================
** Public entry points.
*/

long
src_compact_scratch_size (SRC_STATE *state)
{
	if (state == NULL)
		return -SRC_ERR_BAD_STATE ;

	if (state->compact == NULL)
		return 0 ;

	return state->compact->staging_cap ;
} /* src_compact_scratch_size */

int
src_process_compact (SRC_STATE *state, SRC_COMPACT *compact)
{
	SRC_COMPACT_CTX *ctx ;
	SRC_DATA data ;
	int error ;
	long channels, total_in, total_out, base_input_frame ;
	long live_input_frame, staged_here ;
	int finished ;

	if (state == NULL)
		return SRC_ERR_BAD_STATE ;

	if (state->mode != SRC_MODE_PROCESS)
		return SRC_ERR_BAD_MODE ;

	if (compact == NULL)
		return SRC_ERR_BAD_DATA ;

	if (!state->compact_capable)
		return SRC_ERR_BAD_CONVERTER ;

	if (compact->work_area == NULL)
		return SRC_ERR_BAD_DATA_PTR ;

	if (compact->work_frames <= 0 || compact->input_frame < 0 || compact->output_frame < 0 ||
			compact->input_frames < 0 || compact->output_frames < 0 || compact->scratch_frames < 0)
		return SRC_ERR_BAD_DATA ;

	/* Fixed ratio restricted to [0.5, 1]. */
	if (compact->src_ratio < 0.5 || compact->src_ratio > 1.0)
		return SRC_ERR_BAD_SRC_RATIO ;

	channels = state->channels ;
	if (channels < 1 || channels > 8)
		return SRC_ERR_BAD_CHANNEL_COUNT ;

	/* Ranges must fit inside the work area before anything is written. */
	if (compact->input_frame + compact->input_frames > compact->work_frames ||
			compact->output_frame + compact->output_frames > compact->work_frames)
		return SRC_ERR_BAD_DATA ;

	/* All checks above happen before any write or state advancement. */
	compact->input_frames_used = 0 ;
	compact->output_frames_gen = 0 ;

	/* Zero output capacity: no action, no state change. */
	if (compact->output_frames == 0)
		return SRC_ERR_NO_ERROR ;

	if ((error = compact_ctx_prepare (state, compact->scratch_frames)) != 0)
		return error ;

	ctx = state->compact ;

	/* A finished recording keeps reading empty without adding output. */
	if (ctx->done)
		return SRC_ERR_NO_ERROR ;

	total_in = compact->input_frames ;
	total_out = compact->output_frames ;
	base_input_frame = compact->input_frame ;
	staged_here = 0 ;

	memset (&data, 0, sizeof (data)) ;
	data.src_ratio = compact->src_ratio ;

	while (1)
	{
		long pending, room_in_staging, take, safe ;

		/*
		** Accept as much of the remaining input as private staging can hold.
		** Every counted frame is copied before the work area is touched, so it
		** never has to be presented again.
		*/
		room_in_staging = ctx->staging_cap - ctx->staging_len ;
		take = MIN (total_in - staged_here, room_in_staging) ;
		if (take > 0)
		{
			memcpy (ctx->staging + ctx->staging_len * channels,
					compact->work_area + (base_input_frame + staged_here) * channels,
					(size_t) take * (size_t) channels * sizeof (float)) ;
			ctx->staging_len += take ;
			staged_here += take ;
			compact->input_frames_used = staged_here ;
		} ;

		/* The tail is armed only once every real frame of the final segment is in. */
		finished = compact->end_of_input && staged_here == total_in ;

		/*
		** Absolute index of the first work-area frame that was not accepted.
		** Staged frames are private as soon as the memcpy completes, so the
		** boundary does not move when the converter later consumes staging.
		*/
		live_input_frame = base_input_frame + staged_here ;

		compact_drain_work (state, compact, live_input_frame) ;

		if (compact->output_frames_gen >= total_out)
			return SRC_ERR_NO_ERROR ;

		pending = ctx->work_len - ctx->work_pos ;
		safe = compact_safe_room (compact, live_input_frame) - compact->output_frames_gen ;
		if (pending > 0 && safe <= 0)
		{
			/* Generated audio is retained; resume with a non-overlapping window. */
			return SRC_ERR_COMPACT_SPACE ;
		} ;

		if (ctx->staging_len == 0)
		{
			if (!finished)
			{
				/* All accepted input is converted; wait for the next call. */
				return SRC_ERR_NO_ERROR ;
			} ;

			/* Final segment fully accepted: let the filter emit its zero tail. */
			/* Keep a non-NULL input pointer so prepare_data() arms b_real_end. */
			data.data_in = ctx->staging ;
			data.input_frames = 0 ;
			data.data_out = ctx->work ;
			data.output_frames = ctx->work_cap ;
			data.end_of_input = 1 ;

			if ((error = src_process (state, &data)) != 0)
				return error ;

			ctx->work_len = data.output_frames_gen ;
			ctx->work_pos = 0 ;
			compact_drain_work (state, compact, live_input_frame) ;

			if (data.output_frames_gen == 0)
			{
				ctx->done = SRC_TRUE ;
				return SRC_ERR_NO_ERROR ;
			} ;

			/*
			** If the generated tail could not be placed, the pending/safe guard
			** at the top of the loop reports the recoverable space shortage;
			** otherwise keep pulling the tail until the converter returns zero.
			*/
			continue ;
		} ;

		/*
		** Drive the ordinary converter from private staging into the private
		** output buffer. The work area is only written by compact_drain_work().
		*/
		data.data_in = ctx->staging ;
		data.input_frames = ctx->staging_len ;
		data.data_out = ctx->work ;
		data.output_frames = ctx->work_cap ;
		data.end_of_input = finished ? 1 : 0 ;

		if ((error = src_process (state, &data)) != 0)
			return error ;

		compact_shift_staging (state, data.input_frames_used) ;

		ctx->work_len = data.output_frames_gen ;
		ctx->work_pos = 0 ;

		if (data.input_frames_used == 0 && data.output_frames_gen == 0)
		{
			if (finished)
				continue ;
			return SRC_ERR_COMPACT_SPACE ;
		} ;
	} ;
} /* src_process_compact */
