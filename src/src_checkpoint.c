/*
** Copyright (c) 2026
**
** This code is released under 2-clause BSD license. Please see the
** file at : https://github.com/libsndfile/libsamplerate/blob/master/COPYING
*/

#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "common.h"
#include "src_sinc.h"
#include "checkpoint_format.h"

/*
** Persistent checkpoint implementation for the three sinc converters.
**
** A checkpoint captures everything that influences future output:
**   - the public SRC_STATE ratio and fractional input position,
**   - the full sinc FIR window: the not-yet-consumed samples from
**     b_current to b_end plus the band limited history kept before
**     b_current that the left half of the filter still reads,
**   - the filter private ratio / input index and its buffer indices,
**   - whether end of input has already been announced,
**   - in callback mode, the frames the callback delivered but which have
**     not yet entered the filter.
** Already consumed audio older than the FIR window is not stored.
**
** The live window is always a contiguous, non wrapping range in buffer
** index terms (prepare_data() guarantees b_end + margin <= b_len before it
** wraps), so it is serialised at its original absolute indices without any
** modular ring arithmetic.
*/

static SINC_FILTER *
sinc_filter_from_state (SRC_STATE *state)
{
	SINC_FILTER *filter ;

	if (state == NULL || state->private_data == NULL)
		return NULL ;

	filter = (SINC_FILTER *) state->private_data ;

	/* Only the sinc converters carry this marker; linear and zoh differ. */
	if (filter->sinc_magic_marker != SINC_MAGIC_MARKER)
		return NULL ;

	return filter ;
} /* sinc_filter_from_state */

/* Worst case number of float samples the filter keeps before b_current. */
static long
sinc_window_margin (const SINC_FILTER *filter, int channels)
{
	double count = (filter->coeff_half_len + 2.0) / filter->index_inc ;

	return (long) channels * (psf_lrint (count * SRC_MAX_RATIO) + 1) ;
} /* sinc_window_margin */

static long
sinc_history_start (const SINC_FILTER *filter, long margin)
{
	long start = filter->b_current - margin ;

	return start < 0 ? 0 : start ;
} /* sinc_history_start */

static uint64_t
sinc_checkpoint_total (const SRC_STATE *state, long window_count)
{
	uint64_t saved_samples ;

	saved_samples = (state->mode == SRC_MODE_CALLBACK)
		? (uint64_t) state->saved_frames * (uint64_t) state->channels : 0 ;

	return (uint64_t) SRC_CHECKPOINT_HEADER_SIZE
		+ 4u * ((uint64_t) window_count + saved_samples) ;
} /* sinc_checkpoint_total */

static int
sinc_state_looks_consistent (const SRC_STATE *state, const SINC_FILTER *filter)
{
	if (state->channels < 1 || state->channels > MAX_CHANNELS)
		return 0 ;

	if (state->mode != SRC_MODE_PROCESS && state->mode != SRC_MODE_CALLBACK)
		return 0 ;

	if (filter->b_len <= 0 || filter->b_current < 0 || filter->b_end < 0 ||
			filter->b_current >= filter->b_len || filter->b_end > filter->b_len ||
			filter->b_current > filter->b_end)
		return 0 ;

	if (state->mode == SRC_MODE_CALLBACK && state->saved_frames < 0)
		return 0 ;

	if (state->mode == SRC_MODE_CALLBACK && state->saved_frames > 0 &&
			state->saved_data == NULL)
		return 0 ;

	return 1 ;
} /* sinc_state_looks_consistent */

size_t
sinc_checkpoint_size (SRC_STATE *state)
{
	SINC_FILTER *filter ;
	long margin, history_start, window_count ;
	uint64_t total ;

	if ((filter = sinc_filter_from_state (state)) == NULL)
		return 0 ;

	if (! sinc_state_looks_consistent (state, filter))
		return 0 ;

	margin = sinc_window_margin (filter, state->channels) ;
	history_start = sinc_history_start (filter, margin) ;
	window_count = filter->b_end - history_start ;

	if (window_count < 0)
		return 0 ;

	total = sinc_checkpoint_total (state, window_count) ;

	if (total > SIZE_MAX)
		return 0 ;

	return (size_t) total ;
} /* sinc_checkpoint_size */

SRC_ERROR
sinc_checkpoint_write (SRC_STATE *state, void *buffer, size_t bytes)
{
	SINC_FILTER *filter ;
	uint8_t *p, *start ;
	long margin, history_start, window_count, k, saved_frames, sample_count ;
	uint64_t total ;
	int eof, converter ;

	if (buffer == NULL)
		return SRC_ERR_BAD_CHECKPOINT ;

	if ((filter = sinc_filter_from_state (state)) == NULL)
		return SRC_ERR_BAD_CHECKPOINT ;

	if (! sinc_state_looks_consistent (state, filter))
		return SRC_ERR_BAD_CHECKPOINT ;

	converter = sinc_converter_type_of (filter) ;
	if (converter < 0)
		return SRC_ERR_BAD_CHECKPOINT ;

	margin = sinc_window_margin (filter, state->channels) ;
	history_start = sinc_history_start (filter, margin) ;
	window_count = filter->b_end - history_start ;
	if (window_count < 0)
		return SRC_ERR_BAD_CHECKPOINT ;

	saved_frames = (state->mode == SRC_MODE_CALLBACK) ? state->saved_frames : 0 ;
	total = sinc_checkpoint_total (state, window_count) ;

	if (total > SIZE_MAX || bytes < (size_t) total)
		return SRC_ERR_BAD_CHECKPOINT ;

	eof = (filter->b_real_end >= 0) ? 1 : 0 ;

	start = p = (uint8_t *) buffer ;

	/* Fixed 112 byte header, field order documented in checkpoint_format.h. */
	p = ckpt_put_u32 (p, SRC_CHECKPOINT_MAGIC) ;
	p = ckpt_put_u32 (p, SRC_CHECKPOINT_VERSION) ;
	p = ckpt_put_u64 (p, total) ;
	p = ckpt_put_u32 (p, (uint32_t) converter) ;
	p = ckpt_put_u32 (p, (uint32_t) state->channels) ;
	p = ckpt_put_u32 (p, (uint32_t) state->mode) ;
	p = ckpt_put_u32 (p, (uint32_t) eof) ;
	p = ckpt_put_f64 (p, state->last_ratio) ;
	p = ckpt_put_f64 (p, state->last_position) ;
	p = ckpt_put_u32 (p, (uint32_t) filter->coeff_half_len) ;
	p = ckpt_put_u32 (p, (uint32_t) filter->index_inc) ;
	p = ckpt_put_u32 (p, (uint32_t) filter->b_current) ;
	p = ckpt_put_u32 (p, (uint32_t) filter->b_end) ;
	p = ckpt_put_u32 (p, (uint32_t) (eof ? (uint32_t) filter->b_real_end : 0u)) ;
	p = ckpt_put_u32 (p, (uint32_t) filter->b_len) ;
	p = ckpt_put_f64 (p, filter->src_ratio) ;
	p = ckpt_put_f64 (p, filter->input_index) ;
	p = ckpt_put_u64 (p, (uint64_t) history_start) ;
	p = ckpt_put_u64 (p, (uint64_t) window_count) ;
	p = ckpt_put_u64 (p, (uint64_t) saved_frames) ;

	/* FIR window samples at their original absolute buffer indices. */
	for (k = 0 ; k < window_count ; k++)
		p = ckpt_put_f32 (p, filter->buffer [history_start + k]) ;

	/* Callback leftover frames that have not entered the filter. */
	if (state->mode == SRC_MODE_CALLBACK && saved_frames > 0)
	{
		sample_count = saved_frames * state->channels ;
		for (k = 0 ; k < sample_count ; k++)
			p = ckpt_put_f32 (p, state->saved_data [k]) ;
	}

	if ((size_t) (p - start) != (size_t) total)
		return SRC_ERR_BAD_INTERNAL_STATE ;

	return SRC_ERR_NO_ERROR ;
} /* sinc_checkpoint_write */

/*
** Validate that the stored coefficient description matches the named
** converter as built into this library.
*/
static int
sinc_coeffs_match (int converter, int coeff_half_len, int index_inc)
{
	return sinc_converter_is_enabled (converter) &&
		coeff_half_len == sinc_coeff_half_len_of (converter) &&
		index_inc == sinc_coeff_increment_of (converter) ;
} /* sinc_coeffs_match */

static int
sinc_valid_ratio (double ratio)
{
	return ratio == 0.0 || ! is_bad_src_ratio (ratio) ;
} /* sinc_valid_ratio */

SRC_STATE *
sinc_checkpoint_read (const void *buffer, size_t bytes,
					src_callback_t callback, void *cb_data, SRC_ERROR *error)
{
	ckpt_reader reader ;
	uint32_t magic, version ;
	uint64_t total, history_start64, window_count64, saved_frames64 ;
	int32_t converter32, channels32, mode32, eof32 ;
	int32_t coeff_half_len, index_inc, b_current, b_end, b_real_end_raw, b_len ;
	double last_ratio, last_position, filter_ratio, input_index ;
	SINC_FILTER *filter ;
	SRC_STATE *state ;
	SRC_ERROR temp_error ;
	int converter, eof, saved_frames, k ;
	long margin, history_start, window_count ;
	float sample ;

	if (error != NULL)
		*error = SRC_ERR_NO_ERROR ;

	if (buffer == NULL || bytes < SRC_CHECKPOINT_HEADER_SIZE)
	{
		if (error != NULL)
			*error = SRC_ERR_BAD_CHECKPOINT ;
		return NULL ;
	}

	ckpt_reader_init (&reader, buffer, bytes) ;

	if (! ckpt_get_u32 (&reader, &magic) || magic != SRC_CHECKPOINT_MAGIC ||
			! ckpt_get_u32 (&reader, &version) || version != SRC_CHECKPOINT_VERSION ||
			! ckpt_get_u64 (&reader, &total) || total != (uint64_t) bytes)
		goto bad_checkpoint ;

	if (! ckpt_get_i32 (&reader, &converter32) ||
			! ckpt_get_i32 (&reader, &channels32) ||
			! ckpt_get_i32 (&reader, &mode32) ||
			! ckpt_get_i32 (&reader, &eof32) ||
			! ckpt_get_f64 (&reader, &last_ratio) ||
			! ckpt_get_f64 (&reader, &last_position) ||
			! ckpt_get_i32 (&reader, &coeff_half_len) ||
			! ckpt_get_i32 (&reader, &index_inc) ||
			! ckpt_get_i32 (&reader, &b_current) ||
			! ckpt_get_i32 (&reader, &b_end) ||
			! ckpt_get_i32 (&reader, &b_real_end_raw) ||
			! ckpt_get_i32 (&reader, &b_len) ||
			! ckpt_get_f64 (&reader, &filter_ratio) ||
			! ckpt_get_f64 (&reader, &input_index) ||
			! ckpt_get_u64 (&reader, &history_start64) ||
			! ckpt_get_u64 (&reader, &window_count64) ||
			! ckpt_get_u64 (&reader, &saved_frames64))
		goto bad_checkpoint ;

	converter = converter32 ;
	if (! sinc_converter_is_enabled (converter))
		goto bad_checkpoint ;

	if (! sinc_coeffs_match (converter, coeff_half_len, index_inc))
		goto bad_checkpoint ;

	if (channels32 < 1 || channels32 > MAX_CHANNELS)
		goto bad_checkpoint ;

	if (mode32 != SRC_MODE_PROCESS && mode32 != SRC_MODE_CALLBACK)
		goto bad_checkpoint ;

	if (eof32 != 0 && eof32 != 1)
		goto bad_checkpoint ;

	if (! sinc_valid_ratio (last_ratio) || ! sinc_valid_ratio (filter_ratio))
		goto bad_checkpoint ;

	if (isnan (last_position) || last_position < 0.0 || last_position >= 1.0)
		goto bad_checkpoint ;

	if (isnan (input_index) || input_index < 0.0 || input_index >= 1.0)
		goto bad_checkpoint ;

	if (b_len <= 0 || b_current < 0 || b_current >= b_len ||
			b_end < 0 || b_end > b_len || b_current > b_end)
		goto bad_checkpoint ;

	if (window_count64 > (uint64_t) INT32_MAX ||
			saved_frames64 > (uint64_t) INT32_MAX ||
			history_start64 > (uint64_t) INT32_MAX)
		goto bad_checkpoint ;

	history_start = (long) history_start64 ;
	window_count = (long) window_count64 ;
	saved_frames = (int) saved_frames64 ;

	if (history_start < 0 || history_start > b_current ||
			window_count != b_end - history_start || window_count < 0)
		goto bad_checkpoint ;

	/*
	** b_current and the history start are always frame aligned; b_end need
	** not be, because end of input zero padding appends half_filter_chan_len
	** plus five extra samples. Channel count consistency is enforced below
	** through the channel dependent buffer capacity b_len.
	*/
	if (b_current % channels32 != 0 || history_start % channels32 != 0)
		goto bad_checkpoint ;

	eof = eof32 ;
	if (eof)
	{
		if (b_real_end_raw < b_current || b_real_end_raw > b_end)
			goto bad_checkpoint ;
	}
	else if (b_real_end_raw != 0)
		goto bad_checkpoint ;

	if (mode32 == SRC_MODE_PROCESS)
	{
		if (callback != NULL || saved_frames != 0)
			goto bad_checkpoint ;
	}
	else if (callback == NULL || saved_frames < 0)
		goto bad_checkpoint ;

	/* Cross check the declared payload size against the exact blob length. */
	{
		uint64_t expect = (uint64_t) SRC_CHECKPOINT_HEADER_SIZE +
			4u * (window_count64 + saved_frames64 * (uint64_t) channels32) ;
		if (expect != total)
			goto bad_checkpoint ;
	}

	state = sinc_state_new (converter, channels32, &temp_error) ;
	if (state == NULL)
	{
		if (error != NULL)
			*error = temp_error ;
		return NULL ;
	}

	filter = (SINC_FILTER *) state->private_data ;

	/* Buffer capacity and coefficient description are fully determined by
	** the converter and channel count; reject any mismatch. */
	if (filter->b_len != b_len ||
			filter->coeff_half_len != coeff_half_len ||
			filter->index_inc != index_inc)
		goto bad_state ;

	/*
	** The history window must start exactly where a live state's worst case
	** filter margin places it (the zero clamp is the only allowed deviation,
	** and only when the buffer genuinely starts there).
	*/
	margin = sinc_window_margin (filter, channels32) ;
	{
		long expected_start = b_current - margin ;
		if (expected_start < 0)
			expected_start = 0 ;
		if (history_start != expected_start)
			goto bad_state ;
	}

	/* Restore the FIR window at its original absolute indices. Audio
	** samples round trip as raw IEEE-754 bit patterns, including NaN/Inf. */
	for (k = 0 ; k < window_count ; k++)
	{
		if (! ckpt_get_f32 (&reader, &sample))
			goto bad_state ;
		filter->buffer [history_start + k] = sample ;
	}

	filter->b_current = b_current ;
	filter->b_end = b_end ;
	filter->b_real_end = eof ? b_real_end_raw : -1 ;
	filter->src_ratio = filter_ratio ;
	filter->input_index = input_index ;

	/* Keep the reset sentinel used by internal sanity checks intact. */
	memset (filter->buffer + filter->b_len, 0xAA,
				sizeof (filter->buffer [0]) * (size_t) channels32) ;

	state->last_ratio = last_ratio ;
	state->last_position = last_position ;
	state->error = SRC_ERR_NO_ERROR ;

	if (mode32 == SRC_MODE_CALLBACK)
	{
		long sample_count = (long) saved_frames * channels32 ;

		state->mode = SRC_MODE_CALLBACK ;
		state->callback_func = callback ;
		state->user_callback_data = cb_data ;
		state->saved_frames = saved_frames ;

		if (saved_frames > 0)
		{
			float *storage = (float *) malloc ((size_t) sample_count * sizeof (float)) ;
			if (storage == NULL)
			{
				state->vt->close (state) ;
				if (error != NULL)
					*error = SRC_ERR_MALLOC_FAILED ;
				return NULL ;
			}
			for (k = 0 ; k < sample_count ; k++)
			{
				if (! ckpt_get_f32 (&reader, &storage [k]))
				{
					free (storage) ;
					goto bad_state ;
				}
			}
			state->saved_frames_storage = storage ;
			state->saved_frames_capacity = saved_frames ;
			state->saved_data = storage ;
		}
		else
		{
			state->saved_frames_storage = NULL ;
			state->saved_frames_capacity = 0 ;
			state->saved_data = NULL ;
		}
	}
	else
	{
		state->mode = SRC_MODE_PROCESS ;
		state->callback_func = NULL ;
		state->user_callback_data = NULL ;
		state->saved_data = NULL ;
		state->saved_frames = 0 ;
		state->saved_frames_storage = NULL ;
		state->saved_frames_capacity = 0 ;
	}

	/* Every declared byte must have been consumed. */
	if (reader.current != reader.end)
		goto bad_state ;

	return state ;

bad_state :
	state->vt->close (state) ;
bad_checkpoint :
	if (error != NULL)
		*error = SRC_ERR_BAD_CHECKPOINT ;
	return NULL ;
} /* sinc_checkpoint_read */
