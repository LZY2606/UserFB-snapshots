/*
** Copyright (c) 2026
**
** This code is released under 2-clause BSD license. Please see the
** file at : https://github.com/libsndfile/libsamplerate/blob/master/COPYING
*/

/*
** Persistent checkpoint tests, registered in three groups: format, resume
** and callback. The same deterministic call schedule is used for an
** uninterrupted reference run and every resumed run, so outputs and
** consumption / production counts can be compared bit for bit.
*/

#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <stdint.h>
#include <unistd.h>

#include "samplerate.h"
#include "common.h"
#include "src_sinc.h"
#include "checkpoint_format.h"

#include "../task_support/check.h"
#include "checkpoint_util.h"

#define CKPT_CONVERTERS 3
#define CKPT_CHANNEL_TYPES 5

static const int CKPT_CHANNELS [CKPT_CHANNEL_TYPES] = { 1, 2, 4, 6, 7 } ;
static const double CKPT_RATIO = 48000.0 / 44100.0 ;
static const long CKPT_INPUT_FRAMES = 320 ;

typedef struct
{	long used ;
	long gen ;
} StepCount ;

static float *
ckpt_make_input (int channels, long frames)
{
	float *input = (float *) malloc ((size_t) frames * (size_t) channels * sizeof (float)) ;
	if (input != NULL)
		ckpt_fill (input, frames, channels) ;
	return input ;
} /* ckpt_make_input */

static void *
ckpt_checkpoint_blob (SRC_STATE *state, size_t *size_out)
{
	size_t size = src_checkpoint_size (state) ;
	void *blob ;

	if (size == 0)
		return NULL ;

	blob = malloc (size) ;
	if (blob == NULL)
		return NULL ;

	if (src_checkpoint_write (state, blob, size) != 0)
	{
		free (blob) ;
		return NULL ;
	}

	*size_out = size ;
	return blob ;
} /* ckpt_checkpoint_blob */

/*
** Drive a process mode state over schedule steps [step_begin, step_end).
** Input is offered starting at frame start_cursor (already consumed frames
** are never re-read). Records generated outputs and optional per step
** counts. Returns 1 on failure.
*/
static int
ckpt_drive_process (SRC_STATE *state, const float *input, long total_frames, int channels,
					double ratio, int step_begin, int step_end, long start_cursor,
					int always_eof,
					float *out_collect, long *out_total, long *end_cursor,
					StepCount *counts, int *nsteps)
{
	long in_cursor = start_cursor ;
	long produced = 0 ;
	int step, recorded = 0 ;
	SRC_DATA data ;
	float *scratch ;

	scratch = (float *) malloc (64 * (size_t) channels * sizeof (float)) ;
	if (scratch == NULL)
		return 1 ;

	for (step = step_begin ; step < step_end ; step++)
	{
		long offered, cap ;
		int eof ;

		offered = CKPT_INPUT_CHUNKS [step % CKPT_CHUNK_COUNT] ;
		if (offered > total_frames - in_cursor)
			offered = total_frames - in_cursor ;
		cap = CKPT_OUTPUT_CAPS [step % CKPT_CAP_COUNT] ;
		eof = always_eof || (in_cursor + offered >= total_frames) ;

		memset (&data, 0, sizeof (data)) ;
		/* With zero frames keep a valid in-buffer pointer (no reads happen). */
		data.data_in = input + (offered > 0 ? in_cursor : 0) * channels ;
		data.input_frames = offered ;
		data.data_out = scratch ;
		data.output_frames = cap ;
		data.src_ratio = ratio ;
		data.end_of_input = eof ;

		if (src_process (state, &data) != 0 || data.input_frames_used > offered)
		{
			free (scratch) ;
			return 1 ;
		}

		memcpy (out_collect + produced * channels, scratch,
				(size_t) data.output_frames_gen * (size_t) channels * sizeof (float)) ;
		produced += data.output_frames_gen ;
		in_cursor += data.input_frames_used ;

		if (counts != NULL)
		{
			if (recorded >= 2048)
			{
				free (scratch) ;
				return 1 ;
			}
			counts [recorded].used = data.input_frames_used ;
			counts [recorded].gen = data.output_frames_gen ;
		}
		recorded++ ;

		if (eof && data.output_frames_gen == 0)
			break ;
	}

	free (scratch) ;
	*out_total = produced ;
	if (end_cursor != NULL)
		*end_cursor = in_cursor ;
	if (nsteps != NULL)
		*nsteps = recorded ;
	return 0 ;
} /* ckpt_drive_process */

/* Build a live process mode state after steps 0..save_step-1. */
static SRC_STATE *
ckpt_seeded_process_state (int converter, int channels, const float *input,
							long total_frames, int save_step, double ratio,
							long *consumed_out)
{
	int error = 0 ;
	SRC_STATE *state = src_new (converter, channels, &error) ;
	float dummy_out [17 * 7] ;
	long out_total, end_cursor ;

	if (state == NULL || error != 0)
		return NULL ;

	if (ckpt_drive_process (state, input, total_frames, channels, ratio, 0, save_step, 0, 0,
							dummy_out, &out_total, &end_cursor, NULL, NULL) != 0)
	{
		src_delete (state) ;
		return NULL ;
	}

	if (consumed_out != NULL)
		*consumed_out = end_cursor ;

	return state ;
} /* ckpt_seeded_process_state */

static int saw_nonzero_phase = 0 ;

/*------------------------------------------------------------------------------
** Resume group: bit exact continuation for every sinc converter / channel.
*/

static int
ckpt_resume_one (int converter, int channels, int save_step, int force_eof)
{
	float *input ;
	SRC_STATE *work, *ref, *restored, *cloned, *probe, *fresh ;
	SINC_FILTER *filter ;
	float ref_tail [4096 * 7], rest_tail [4096 * 7], full_out [4096 * 7] ;
	float ra [256 * 7], rb [256 * 7] ;
	long ref_total = 0, rest_total = 0, consumed = 0, ra_total = 0, rb_total = 0 ;
	long full_total = 0, full_end = 0 ;
	StepCount ref_counts [2048], rest_counts [2048] ;
	int ref_steps = 0, rest_steps = 0, k, error = 0, rc = 1 ;
	size_t size_a = 0, size_b = 0 ;
	void *blob_a, *blob_b ;

	input = ckpt_make_input (channels, CKPT_INPUT_FRAMES) ;

	/* Uninterrupted full run: the natural bit exact reference. */
	{
		SRC_STATE *full = src_new (converter, channels, &error) ;
		TASK_CHECK (full != NULL) ;
		TASK_CHECK (ckpt_drive_process (full, input, CKPT_INPUT_FRAMES, channels,
							CKPT_RATIO, 0, 100000, 0, 0, full_out, &full_total,
							&full_end, NULL, NULL) == 0) ;
		src_delete (full) ;
		TASK_CHECK (full_total > 0) ;
	}

	/* Working state advanced to the save point. */
	work = ckpt_seeded_process_state (converter, channels, input, CKPT_INPUT_FRAMES,
									save_step, CKPT_RATIO, &consumed) ;
	TASK_CHECK (work != NULL && consumed > 0 && consumed < CKPT_INPUT_FRAMES) ;

	filter = (SINC_FILTER *) work->private_data ;
	TASK_CHECK (filter->sinc_magic_marker == SINC_MAGIC_MARKER) ;
	if (work->last_position != 0.0 || filter->input_index != 0.0)
		saw_nonzero_phase = 1 ;

	if (force_eof)
	{
		/* Announce EOF while the ring still holds undrained history. */
		SRC_DATA data ;
		float scratch [17 * 7] ;
		int guard ;

		for (guard = 0 ; guard < 1000 ; guard++)
		{
			memset (&data, 0, sizeof (data)) ;
			data.data_in = input ;
			data.input_frames = 0 ;
			data.data_out = scratch ;
			data.output_frames = CKPT_OUTPUT_CAPS [guard % CKPT_CAP_COUNT] ;
			data.src_ratio = CKPT_RATIO ;
			data.end_of_input = 1 ;
			TASK_CHECK (src_process (work, &data) == 0) ;
			if (filter->b_real_end >= 0)
				break ;
		}
		TASK_CHECK (filter->b_real_end >= 0) ;
	}

	/* Uninterrupted reference clone, kept pristine at the save point. */
	ref = src_clone (work, &error) ;
	TASK_CHECK (ref != NULL && error == 0) ;

	/* Repeated saves of the unchanged state must be byte identical. */
	TASK_CHECK (src_checkpoint_size (work) > 0) ;
	blob_a = ckpt_checkpoint_blob (work, &size_a) ;
	blob_b = ckpt_checkpoint_blob (work, &size_b) ;
	TASK_CHECK (blob_a != NULL && blob_b != NULL) ;
	TASK_CHECK (size_a == size_b && memcmp (blob_a, blob_b, size_a) == 0) ;

	/* Writing must not mutate the source: a step matches a fresh clone. */
	probe = src_clone (work, &error) ;
	TASK_CHECK (probe != NULL && error == 0) ;
	{
		float a_out [17 * 7], b_out [17 * 7] ;
		SRC_DATA da, db ;

		memset (&da, 0, sizeof (da)) ;
		da.data_in = input + (consumed < CKPT_INPUT_FRAMES ? consumed : 0) * channels ;
		da.input_frames = CKPT_INPUT_CHUNKS [save_step % CKPT_CHUNK_COUNT] ;
		if (da.input_frames > CKPT_INPUT_FRAMES - consumed)
			da.input_frames = CKPT_INPUT_FRAMES - consumed ;
		da.data_out = a_out ;
		da.output_frames = CKPT_OUTPUT_CAPS [save_step % CKPT_CAP_COUNT] ;
		da.src_ratio = CKPT_RATIO ;
		da.end_of_input = force_eof ;
		db = da ;
		db.data_out = b_out ;
		TASK_CHECK (src_process (work, &da) == 0) ;
		TASK_CHECK (src_process (probe, &db) == 0) ;
		TASK_CHECK (da.input_frames_used == db.input_frames_used) ;
		TASK_CHECK (da.output_frames_gen == db.output_frames_gen) ;
		TASK_CHECK (memcmp (a_out, b_out,
				(size_t) da.output_frames_gen * (size_t) channels * sizeof (float)) == 0) ;
	}
	src_delete (probe) ;

	/* Independent restored instance; process blobs use a NULL callback. */
	restored = src_checkpoint_read (blob_a, size_a, NULL, NULL, &error) ;
	TASK_CHECK (restored != NULL && error == 0 && restored != work) ;
	TASK_CHECK (src_get_channels (restored) == channels) ;

	/* Identical tail schedule from the consumed offset, on both instances. */
	TASK_CHECK (ckpt_drive_process (ref, input, CKPT_INPUT_FRAMES, channels, CKPT_RATIO,
						save_step, 100000, consumed, force_eof, ref_tail, &ref_total, NULL,
						ref_counts, &ref_steps) == 0) ;
	TASK_CHECK (ckpt_drive_process (restored, input, CKPT_INPUT_FRAMES, channels, CKPT_RATIO,
						save_step, 100000, consumed, force_eof, rest_tail, &rest_total, NULL,
						rest_counts, &rest_steps) == 0) ;

	TASK_CHECK (ref_steps == rest_steps) ;
	TASK_CHECK (ref_total == rest_total && ref_total > 0) ;
	for (k = 0 ; k < rest_steps ; k++)
	{
		TASK_CHECK (ref_counts [k].used == rest_counts [k].used) ;
		TASK_CHECK (ref_counts [k].gen == rest_counts [k].gen) ;
	}
	TASK_CHECK (memcmp (ref_tail, rest_tail,
				(size_t) rest_total * (size_t) channels * sizeof (float)) == 0) ;

	/* Without a forced early EOF the tail also matches the natural full run. */
	if (! force_eof)
	{
		TASK_CHECK (full_total >= rest_total) ;
		TASK_CHECK (memcmp (full_out + (full_total - rest_total) * channels, rest_tail,
				(size_t) rest_total * (size_t) channels * sizeof (float)) == 0) ;
	}

	/* A clone of the restored state stays independent and equivalent. */
	cloned = src_clone (restored, &error) ;
	TASK_CHECK (cloned != NULL && error == 0) ;
	{
		SRC_DATA da, db ;
		int guard ;

		for (guard = 0 ; guard < 4 ; guard++)
		{
			memset (&da, 0, sizeof (da)) ;
			da.data_in = input ; da.input_frames = 3 ;
			da.data_out = ra + ra_total * channels ;
			da.output_frames = CKPT_OUTPUT_CAPS [guard % CKPT_CAP_COUNT] ;
			da.src_ratio = CKPT_RATIO ; da.end_of_input = 1 ;
			db = da ; db.data_out = rb + rb_total * channels ;
			TASK_CHECK (src_process (restored, &da) == 0) ;
			TASK_CHECK (src_process (cloned, &db) == 0) ;
			TASK_CHECK (da.output_frames_gen == db.output_frames_gen) ;
			ra_total += da.output_frames_gen ;
			rb_total += db.output_frames_gen ;
		}
		TASK_CHECK (ra_total == rb_total) ;
		TASK_CHECK (memcmp (ra, rb, (size_t) ra_total * (size_t) channels * sizeof (float)) == 0) ;
	}
	src_delete (cloned) ;

	/* Reset clears restored audio; the state then behaves exactly as fresh. */
	TASK_CHECK (src_reset (restored) == 0) ;
	TASK_CHECK (restored->saved_frames == 0 && restored->saved_data == NULL) ;
	fresh = src_new (converter, channels, &error) ;
	TASK_CHECK (fresh != NULL) ;
	{
		long a_tot = 0, b_tot = 0 ;
		TASK_CHECK (ckpt_drive_process (restored, input, CKPT_INPUT_FRAMES, channels,
							CKPT_RATIO, 0, 6, 0, 0, ra, &a_tot, NULL, NULL, NULL) == 0) ;
		TASK_CHECK (ckpt_drive_process (fresh, input, CKPT_INPUT_FRAMES, channels,
							CKPT_RATIO, 0, 6, 0, 0, rb, &b_tot, NULL, NULL, NULL) == 0) ;
		TASK_CHECK (a_tot == b_tot) ;
		TASK_CHECK (memcmp (ra, rb, (size_t) a_tot * (size_t) channels * sizeof (float)) == 0) ;
	}
	src_delete (fresh) ;

	rc = 0 ;

	src_delete (restored) ;
	src_delete (ref) ;
	src_delete (work) ;
	free (blob_b) ;
	free (blob_a) ;
	free (input) ;
	return rc ;
} /* ckpt_resume_one */

static int
resume_midstream (void)
{
	int ci, ti ;

	for (ti = 0 ; ti < CKPT_CONVERTERS ; ti++)
		for (ci = 0 ; ci < CKPT_CHANNEL_TYPES ; ci++)
			TASK_CHECK (ckpt_resume_one (ti, CKPT_CHANNELS [ci], 3, 0) == 0) ;

	/* Fractional phase must have been non zero in at least one live state. */
	TASK_CHECK (saw_nonzero_phase) ;
	return 0 ;
} /* resume_midstream */

static int
resume_eof_drain (void)
{
	int ci, ti ;

	for (ti = 0 ; ti < CKPT_CONVERTERS ; ti++)
		for (ci = 0 ; ci < CKPT_CHANNEL_TYPES ; ci++)
			TASK_CHECK (ckpt_resume_one (ti, CKPT_CHANNELS [ci], 2, 1) == 0) ;

	return 0 ;
} /* resume_eof_drain */

/*------------------------------------------------------------------------------
** Callback group.
*/

typedef struct
{	float	*data ;
	long	total ;
	long	cursor ;
	int		channels ;
	int		calls ;
} CallbackCtx ;

static long
ckpt_callback (void *arg, float **data)
{
	CallbackCtx *ctx = (CallbackCtx *) arg ;
	long available, batch ;

	ctx->calls++ ;
	available = ctx->total - ctx->cursor ;
	if (available <= 0)
	{
		*data = ctx->data ;
		return 0 ;
	}

	/* One callback may deliver many frames; most stay as internal leftovers. */
	batch = available < 257 ? available : 257 ;
	*data = ctx->data + ctx->cursor * ctx->channels ;
	ctx->cursor += batch ;
	return batch ;
} /* ckpt_callback */

static void
ckpt_init_ctx (CallbackCtx *ctx, const float *signal, long frames, int channels, long cursor)
{
	ctx->data = (float *) malloc ((size_t) frames * (size_t) channels * sizeof (float)) ;
	if (ctx->data == NULL)
		return ;
	memcpy (ctx->data, signal, (size_t) frames * (size_t) channels * sizeof (float)) ;
	ctx->total = frames ;
	ctx->channels = channels ;
	ctx->cursor = cursor ;
	ctx->calls = 0 ;
} /* ckpt_init_ctx */

static int
callback_resume (void)
{
	int ci, ti ;

	for (ti = 0 ; ti < CKPT_CONVERTERS ; ti++)
		for (ci = 0 ; ci < CKPT_CHANNEL_TYPES ; ci++)
		{
			int channels = CKPT_CHANNELS [ci], error = 0 ;
			CallbackCtx ctx_a, ctx_ref, ctx_b ;
			SRC_STATE *work, *ref, *restored, *cloned ;
			float *full_signal ;
			long request_schedule [] = { 1, 7, 17, 7, 1, 17 } ;
			int schedule_n = (int) (sizeof (request_schedule) / sizeof (request_schedule [0])) ;
			/* pre_out holds pre-checkpoint frames; ref_out/rest_out hold the tail. */
			float pre_out [64 * 7], ref_out [4096 * 7], rest_out [4096 * 7] ;
			long ref_total = 0, rest_total = 0, pre_total = 0, resume_cursor ;
			size_t blob_size = 0 ;
			void *blob ;
			int k ;
			long got ;

			full_signal = ckpt_make_input (channels, CKPT_INPUT_FRAMES) ;

			/* Original callback owns a buffer that will be freed before resume. */
			ckpt_init_ctx (&ctx_a, full_signal, CKPT_INPUT_FRAMES, channels, 0) ;
			work = src_callback_new (ckpt_callback, ti, channels, &error, &ctx_a) ;
			TASK_CHECK (work != NULL && error == 0) ;

			for (k = 0 ; k < 3 ; k++)
			{
				got = src_callback_read (work, CKPT_RATIO, request_schedule [k],
								pre_out + pre_total * channels) ;
				TASK_CHECK (got == request_schedule [k]) ;
				pre_total += got ;
			}
			TASK_CHECK (work->saved_frames > 0) ;
			TASK_CHECK (pre_total > 0) ;

			blob = ckpt_checkpoint_blob (work, &blob_size) ;
			TASK_CHECK (blob != NULL && blob_size > SRC_CHECKPOINT_HEADER_SIZE) ;

			resume_cursor = ctx_a.cursor ;

			/*
			** The uninterrupted reference gets its own callback context, then
			** the original callback buffer is destroyed. Both the reference and
			** the restored state must keep working without it.
			*/
			ref = src_clone (work, &error) ;
			TASK_CHECK (ref != NULL && error == 0) ;
			ckpt_init_ctx (&ctx_ref, full_signal, CKPT_INPUT_FRAMES, channels, resume_cursor) ;
			ref->user_callback_data = &ctx_ref ;
			TASK_CHECK (ref->saved_frames_storage != work->saved_frames_storage) ;

			free (ctx_a.data) ;
			ctx_a.data = NULL ;

			/* New callback cursor sits at the end of the last returned data. */
			ckpt_init_ctx (&ctx_b, full_signal, CKPT_INPUT_FRAMES, channels, resume_cursor) ;
			restored = src_checkpoint_read (blob, blob_size, ckpt_callback, &ctx_b, &error) ;
			TASK_CHECK (restored != NULL && error == 0) ;
			TASK_CHECK (restored->mode == SRC_MODE_CALLBACK) ;
			{
				long expected_saved = work->saved_frames ;
				TASK_CHECK (restored->saved_frames == expected_saved) ;
			}
			TASK_CHECK (restored->saved_frames_storage != work->saved_frames_storage) ;

			/*
			** The original state, its callback buffer and the checkpoint bytes
			** are now all gone. The restored instance and the reference clone
			** must keep working with their own storage only.
			*/
			src_delete (work) ;
			work = NULL ;
			free (blob) ;
			blob = NULL ;

			/* First outputs come from stored leftovers: no new callback fires. */
			{
				float one_a [7], one_b [7] ;
				long ga = src_callback_read (restored, CKPT_RATIO, 1, one_a) ;
				long gb = src_callback_read (ref, CKPT_RATIO, 1, one_b) ;
				TASK_CHECK (ga == 1 && gb == 1) ;
				TASK_CHECK (ctx_b.calls == 0 && ctx_ref.calls == 0) ;
				TASK_CHECK (memcmp (one_a, one_b, (size_t) channels * sizeof (float)) == 0) ;
				memcpy (rest_out + rest_total * channels, one_a,
						(size_t) channels * sizeof (float)) ;
				memcpy (ref_out, one_b, (size_t) channels * sizeof (float)) ;
				rest_total += 1 ;
				ref_total += 1 ;
			}

			/* Identical continued schedule. */
			for (k = 3 ; k < schedule_n ; k++)
			{
				long rg = src_callback_read (ref, CKPT_RATIO, request_schedule [k],
								ref_out + ref_total * channels) ;
				long wg = src_callback_read (restored, CKPT_RATIO, request_schedule [k],
								rest_out + rest_total * channels) ;
				TASK_CHECK (rg == request_schedule [k] && wg == rg) ;
				ref_total += rg ;
				rest_total += wg ;
			}

			/* Drain both to EOF. */
			for (k = 0 ; k < 1000 ; k++)
			{
				long rg = src_callback_read (ref, CKPT_RATIO, 17,
								ref_out + ref_total * channels) ;
				long wg = src_callback_read (restored, CKPT_RATIO, 17,
								rest_out + rest_total * channels) ;
				TASK_CHECK (wg == rg) ;
				ref_total += rg ;
				rest_total += wg ;
				if (rg == 0)
					break ;
			}
			TASK_CHECK (ref_total == rest_total && ref_total > 0) ;
			TASK_CHECK (memcmp (ref_out, rest_out,
					(size_t) rest_total * (size_t) channels * sizeof (float)) == 0) ;

			/* Clone of a restored callback state owns independent storage. */
			cloned = src_clone (restored, &error) ;
			TASK_CHECK (cloned != NULL && error == 0) ;
			TASK_CHECK (cloned->saved_frames_storage != restored->saved_frames_storage ||
						restored->saved_frames == 0) ;
			src_delete (cloned) ;

			/* Reset drops leftovers; reuse starts from an empty callback state. */
			TASK_CHECK (src_reset (restored) == 0) ;
			TASK_CHECK (restored->saved_frames == 0 && restored->saved_data == NULL) ;

			src_delete (restored) ;
			src_delete (ref) ;
			src_delete (work) ;
			free (ctx_b.data) ;
			free (ctx_ref.data) ;
			free (blob) ;
			free (full_signal) ;
		}

	return 0 ;
} /* callback_resume */

static int
callback_mode_validation (void)
{
	int channels = 2, error = 0 ;
	CallbackCtx ctx ;
	SRC_STATE *work, *proc ;
	size_t size, psize ;
	void *blob, *pblob ;
	float *signal = ckpt_make_input (channels, CKPT_INPUT_FRAMES) ;
	float out [32] ;
	SRC_DATA data ;

	ckpt_init_ctx (&ctx, signal, CKPT_INPUT_FRAMES, channels, 0) ;
	work = src_callback_new (ckpt_callback, SRC_SINC_FASTEST, channels, &error, &ctx) ;
	TASK_CHECK (work != NULL) ;

	/* Read until at least one callback batch has frames left over. */
	{
		int reads ;
		for (reads = 0 ; reads < 64 && work->saved_frames == 0 ; reads++)
			TASK_CHECK (src_callback_read (work, CKPT_RATIO, 7, out) == 7) ;
		TASK_CHECK (work->saved_frames > 0) ;
	}

	blob = ckpt_checkpoint_blob (work, &size) ;
	TASK_CHECK (blob != NULL) ;

	/* A callback blob must be restored with a non-NULL callback. */
	TASK_CHECK (src_checkpoint_read (blob, size, NULL, NULL, &error) == NULL) ;
	TASK_CHECK (error != 0) ;

	/* A process mode blob must reject a non-NULL callback. */
	proc = src_new (SRC_SINC_FASTEST, channels, &error) ;
	TASK_CHECK (proc != NULL) ;
	memset (&data, 0, sizeof (data)) ;
	data.data_in = signal ; data.input_frames = 20 ;
	data.data_out = out ; data.output_frames = 7 ; data.src_ratio = CKPT_RATIO ;
	TASK_CHECK (src_process (proc, &data) == 0) ;
	pblob = ckpt_checkpoint_blob (proc, &psize) ;
	TASK_CHECK (pblob != NULL) ;
	TASK_CHECK (src_checkpoint_read (pblob, psize, ckpt_callback, &ctx, &error) == NULL) ;
	TASK_CHECK (error != 0) ;
	src_delete (proc) ;
	free (pblob) ;

	src_delete (work) ;
	free (blob) ;
	free (ctx.data) ;
	free (signal) ;
	return 0 ;
} /* callback_mode_validation */

/*------------------------------------------------------------------------------
** Format group.
*/

static int
format_header_layout (void)
{
	int channels = 2, error = 0 ;
	SRC_STATE *state ;
	SRC_DATA data ;
	SINC_FILTER *filter ;
	float in [64 * 2], out [32 * 2] ;
	size_t size ;
	uint8_t *blob ;
	ckpt_reader reader ;
	uint32_t magic, version, converter32, channels32, mode32, eof32 ;
	uint64_t total, history_start, window_count, saved_count ;

	ckpt_fill (in, 64, channels) ;
	state = src_new (SRC_SINC_MEDIUM_QUALITY, channels, &error) ;
	TASK_CHECK (state != NULL) ;
	memset (&data, 0, sizeof (data)) ;
	data.data_in = in ; data.input_frames = 64 ;
	data.data_out = out ; data.output_frames = 17 ; data.src_ratio = CKPT_RATIO ;
	TASK_CHECK (src_process (state, &data) == 0) ;

	filter = (SINC_FILTER *) state->private_data ;

	size = src_checkpoint_size (state) ;
	blob = (uint8_t *) malloc (size) ;
	TASK_CHECK (blob != NULL) ;
	TASK_CHECK (src_checkpoint_write (state, blob, size) == 0) ;

	ckpt_reader_init (&reader, blob, size) ;
	TASK_CHECK (ckpt_get_u32 (&reader, &magic) && magic == SRC_CHECKPOINT_MAGIC) ;
	TASK_CHECK (ckpt_get_u32 (&reader, &version) && version == SRC_CHECKPOINT_VERSION) ;
	TASK_CHECK (ckpt_get_u64 (&reader, &total) && total == size) ;
	TASK_CHECK (ckpt_get_u32 (&reader, &converter32) && converter32 == SRC_SINC_MEDIUM_QUALITY) ;
	TASK_CHECK (ckpt_get_u32 (&reader, &channels32) && (int) channels32 == channels) ;
	TASK_CHECK (ckpt_get_u32 (&reader, &mode32) && mode32 == SRC_MODE_PROCESS) ;
	TASK_CHECK (ckpt_get_u32 (&reader, &eof32) && eof32 == 0) ;

	/* Raw little endian magic bytes 'S','R','C','K'. */
	TASK_CHECK (blob [0] == 'S' && blob [1] == 'R' && blob [2] == 'C' && blob [3] == 'K') ;

	/* FIR window descriptors occupy the tail of the header. */
	reader.current = blob + 88 ;
	TASK_CHECK (ckpt_get_u64 (&reader, &history_start)) ;
	TASK_CHECK (ckpt_get_u64 (&reader, &window_count)) ;
	TASK_CHECK (ckpt_get_u64 (&reader, &saved_count)) ;
	TASK_CHECK (history_start <= (uint64_t) filter->b_current) ;
	TASK_CHECK (window_count == (uint64_t) filter->b_end - history_start) ;
	TASK_CHECK (window_count > 0 && saved_count == 0) ;
	TASK_CHECK (size == SRC_CHECKPOINT_HEADER_SIZE + 4u * window_count) ;
	TASK_CHECK (reader.current == blob + SRC_CHECKPOINT_HEADER_SIZE) ;

	/* Undersized buffer is rejected and leaves the state usable. */
	TASK_CHECK (src_checkpoint_write (state, blob, size - 1) != 0) ;
	TASK_CHECK (src_checkpoint_size (state) == size) ;

	free (blob) ;
	src_delete (state) ;
	return 0 ;
} /* format_header_layout */

static int
format_deterministic (void)
{
	int channels = 4, error = 0 ;
	SRC_STATE *state ;
	SRC_DATA data ;
	float in [128 * 4], out [64 * 4] ;
	size_t size ;
	void *a, *b ;

	ckpt_fill (in, 128, channels) ;
	state = src_new (SRC_SINC_BEST_QUALITY, channels, &error) ;
	TASK_CHECK (state != NULL) ;
	memset (&data, 0, sizeof (data)) ;
	data.data_in = in ; data.input_frames = 128 ;
	data.data_out = out ; data.output_frames = 7 ; data.src_ratio = CKPT_RATIO ;
	TASK_CHECK (src_process (state, &data) == 0) ;

	size = src_checkpoint_size (state) ;
	a = malloc (size) ;
	b = malloc (size) ;
	TASK_CHECK (a != NULL && b != NULL) ;
	TASK_CHECK (src_checkpoint_write (state, a, size) == 0) ;
	TASK_CHECK (src_checkpoint_write (state, b, size) == 0) ;
	TASK_CHECK (memcmp (a, b, size) == 0) ;

	free (a) ; free (b) ;
	src_delete (state) ;
	return 0 ;
} /* format_deterministic */

static int
format_reject_errors (void)
{
	int channels = 1, error = 0 ;
	SRC_STATE *state, *linear, *zoh ;
	SRC_DATA data ;
	float in [64], out [32] ;
	size_t size ;
	uint8_t *blob, *copy ;
	uint32_t bad_u32 ;
	uint64_t bad_u64 ;

	ckpt_fill (in, 64, 1) ;
	state = src_new (SRC_SINC_FASTEST, channels, &error) ;
	TASK_CHECK (state != NULL) ;
	memset (&data, 0, sizeof (data)) ;
	data.data_in = in ; data.input_frames = 64 ;
	data.data_out = out ; data.output_frames = 17 ; data.src_ratio = CKPT_RATIO ;
	TASK_CHECK (src_process (state, &data) == 0) ;

	size = src_checkpoint_size (state) ;
	blob = (uint8_t *) malloc (size) ;
	copy = (uint8_t *) malloc (size) ;
	TASK_CHECK (blob != NULL && copy != NULL) ;
	TASK_CHECK (src_checkpoint_write (state, blob, size) == 0) ;

	/* NULL / truncated inputs. */
	TASK_CHECK (src_checkpoint_size (NULL) == 0) ;
	TASK_CHECK (src_checkpoint_write (NULL, blob, size) != 0) ;
	TASK_CHECK (src_checkpoint_read (NULL, size, NULL, NULL, &error) == NULL && error != 0) ;
	TASK_CHECK (src_checkpoint_read (blob, size - 1, NULL, NULL, &error) == NULL && error != 0) ;
	TASK_CHECK (src_checkpoint_read (blob, SRC_CHECKPOINT_HEADER_SIZE - 1,
							NULL, NULL, &error) == NULL) ;

	/* Bad magic. */
	memcpy (copy, blob, size) ;
	bad_u32 = 0xDEADBEEFu ;
	memcpy (copy, &bad_u32, 4) ;
	TASK_CHECK (src_checkpoint_read (copy, size, NULL, NULL, &error) == NULL && error != 0) ;

	/* Unsupported version. */
	memcpy (copy, blob, size) ;
	bad_u32 = SRC_CHECKPOINT_VERSION + 7 ;
	memcpy (copy + 4, &bad_u32, 4) ;
	TASK_CHECK (src_checkpoint_read (copy, size, NULL, NULL, &error) == NULL) ;

	/* Total length contradicts the supplied byte count. */
	memcpy (copy, blob, size) ;
	bad_u64 = size + 8 ;
	memcpy (copy + 8, &bad_u64, 8) ;
	TASK_CHECK (src_checkpoint_read (copy, size, NULL, NULL, &error) == NULL) ;

	/* Unknown / disabled converter number. */
	memcpy (copy, blob, size) ;
	bad_u32 = 99 ;
	memcpy (copy + 16, &bad_u32, 4) ;
	TASK_CHECK (src_checkpoint_read (copy, size, NULL, NULL, &error) == NULL) ;

	/* ZOH (3) and LINEAR (4) are explicitly unsupported. */
	memcpy (copy, blob, size) ;
	bad_u32 = SRC_ZERO_ORDER_HOLD ;
	memcpy (copy + 16, &bad_u32, 4) ;
	TASK_CHECK (src_checkpoint_read (copy, size, NULL, NULL, &error) == NULL) ;
	memcpy (copy, blob, size) ;
	bad_u32 = SRC_LINEAR ;
	memcpy (copy + 16, &bad_u32, 4) ;
	TASK_CHECK (src_checkpoint_read (copy, size, NULL, NULL, &error) == NULL) ;

	/* Contradictory channel count. */
	memcpy (copy, blob, size) ;
	bad_u32 = 3 ;
	memcpy (copy + 20, &bad_u32, 4) ;
	TASK_CHECK (src_checkpoint_read (copy, size, NULL, NULL, &error) == NULL) ;

	/* Contradictory FIR history start (past b_current). */
	memcpy (copy, blob, size) ;
	bad_u64 = 123456 ;
	memcpy (copy + 88, &bad_u64, 8) ;
	TASK_CHECK (src_checkpoint_read (copy, size, NULL, NULL, &error) == NULL) ;

	/* Contradictory FIR window count (no longer equals b_end - start). */
	memcpy (copy, blob, size) ;
	bad_u64 = 123456 ;
	memcpy (copy + 96, &bad_u64, 8) ;
	TASK_CHECK (src_checkpoint_read (copy, size, NULL, NULL, &error) == NULL) ;

	/* Trailing garbage contradicts the declared size. */
	TASK_CHECK (src_checkpoint_read (blob, size + 4, NULL, NULL, &error) == NULL) ;

	/* Live linear and zoh converters cannot be checkpointed. */
	linear = src_new (SRC_LINEAR, channels, &error) ;
	zoh = src_new (SRC_ZERO_ORDER_HOLD, channels, &error) ;
	TASK_CHECK (linear != NULL && zoh != NULL) ;
	TASK_CHECK (src_checkpoint_size (linear) == 0) ;
	TASK_CHECK (src_checkpoint_size (zoh) == 0) ;
	TASK_CHECK (src_checkpoint_write (linear, blob, size) != 0) ;
	TASK_CHECK (src_checkpoint_write (zoh, blob, size) != 0) ;
	src_delete (linear) ;
	src_delete (zoh) ;

	free (copy) ;
	free (blob) ;
	src_delete (state) ;
	return 0 ;
} /* format_reject_errors */

/*------------------------------------------------------------------------------
** Cross process resume through the checkpoint-child helper.
*/

static int
resume_child_process (void)
{
	const char *tmp = getenv ("TMPDIR") ;
	char path_ckpt [512], path_in [512], path_out [512], path_counts [512] ;
	char cmd [2048] ;
	int channels = 2, converter = SRC_SINC_FASTEST, error = 0, save_step = 4 ;
	SRC_STATE *work, *ref ;
	float *input ;
	size_t blob_size ;
	void *blob ;
	FILE *f ;
	long consumed = 0, ref_total = 0, child_total = 0 ;
	float ref_out [4096 * 2] ;
	int system_rc, rc = 1 ;

	if (tmp == NULL || tmp [0] == '\0')
		tmp = "/tmp" ;
	snprintf (path_ckpt, sizeof (path_ckpt), "%s/ckpt_%d.blob", tmp, (int) getpid ()) ;
	snprintf (path_in, sizeof (path_in), "%s/ckpt_%d.in", tmp, (int) getpid ()) ;
	snprintf (path_out, sizeof (path_out), "%s/ckpt_%d.out", tmp, (int) getpid ()) ;
	snprintf (path_counts, sizeof (path_counts), "%s/ckpt_%d.cnt", tmp, (int) getpid ()) ;

	input = ckpt_make_input (channels, CKPT_INPUT_FRAMES) ;
	work = ckpt_seeded_process_state (converter, channels, input, CKPT_INPUT_FRAMES,
									save_step, CKPT_RATIO, &consumed) ;
	TASK_CHECK (work != NULL && consumed > 0 && consumed < CKPT_INPUT_FRAMES) ;

	blob = ckpt_checkpoint_blob (work, &blob_size) ;
	TASK_CHECK (blob != NULL) ;

	f = fopen (path_ckpt, "wb") ;
	TASK_CHECK (f != NULL) ;
	fwrite (blob, 1, blob_size, f) ;
	fclose (f) ;
	f = fopen (path_in, "wb") ;
	TASK_CHECK (f != NULL) ;
	fwrite (input + consumed * channels, sizeof (float),
			(size_t) (CKPT_INPUT_FRAMES - consumed) * (size_t) channels, f) ;
	fclose (f) ;

	/* In process uninterrupted reference for the same remaining schedule. */
	ref = src_clone (work, &error) ;
	TASK_CHECK (ref != NULL) ;
	TASK_CHECK (ckpt_drive_process (ref, input, CKPT_INPUT_FRAMES, channels, CKPT_RATIO,
						save_step, 100000, consumed, 0, ref_out, &ref_total, NULL,
						NULL, NULL) == 0) ;

	snprintf (cmd, sizeof (cmd),
			"./.task-build/checkpoint-child %s %s %s %s %d %d %.17g %ld %d",
			path_ckpt, path_in, path_out, path_counts, converter, channels,
			CKPT_RATIO, CKPT_INPUT_FRAMES - consumed, save_step) ;
	system_rc = system (cmd) ;
	TASK_CHECK (system_rc == 0) ;

	f = fopen (path_out, "rb") ;
	TASK_CHECK (f != NULL) ;
	{
		float child_out [4096 * 2] ;
		size_t samples = fread (child_out, sizeof (float),
				sizeof (child_out) / sizeof (float), f) ;
		fclose (f) ;
		child_total = (long) (samples / (size_t) channels) ;
		TASK_CHECK (child_total == ref_total && child_total > 0) ;
		TASK_CHECK (memcmp (child_out, ref_out, samples * sizeof (float)) == 0) ;
	}

	f = fopen (path_counts, "r") ;
	TASK_CHECK (f != NULL) ;
	{
		long used, gen, lines = 0, gen_sum = 0 ;
		while (fscanf (f, "%ld %ld", &used, &gen) == 2)
		{
			TASK_CHECK (used >= 0 && gen >= 0) ;
			gen_sum += gen ;
			lines++ ;
		}
		fclose (f) ;
		TASK_CHECK (lines > 0 && gen_sum == child_total) ;
	}

	rc = 0 ;
	remove (path_ckpt) ; remove (path_in) ; remove (path_out) ; remove (path_counts) ;
	src_delete (ref) ;
	src_delete (work) ;
	free (blob) ;
	free (input) ;
	return rc ;
} /* resume_child_process */

/*------------------------------------------------------------------------------
** Registration.
*/

const struct task_case task_cases [] =
{
	{ "format", "header_layout", format_header_layout },
	{ "format", "deterministic", format_deterministic },
	{ "format", "reject_errors", format_reject_errors },

	{ "resume", "midstream", resume_midstream },
	{ "resume", "eof_drain", resume_eof_drain },
	{ "resume", "child_process", resume_child_process },

	{ "callback", "resume", callback_resume },
	{ "callback", "mode_validation", callback_mode_validation },
} ;

const size_t task_case_count = sizeof (task_cases) / sizeof (task_cases [0]) ;
