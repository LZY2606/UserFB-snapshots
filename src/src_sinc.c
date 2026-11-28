/*
** Copyright (c) 2002-2021, Erik de Castro Lopo <erikd@mega-nerd.com>
** All rights reserved.
**
** This code is released under 2-clause BSD license. Please see the
** file at : https://github.com/libsndfile/libsamplerate/blob/master/COPYING
*/

#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

#include "common.h"

#define	SINC_MAGIC_MARKER	MAKE_MAGIC (' ', 's', 'i', 'n', 'c', ' ')

/*========================================================================================
*/

#define MAKE_INCREMENT_T(x) 	((increment_t) (x))

#define	SHIFT_BITS				12
#define	FP_ONE					((double) (((increment_t) 1) << SHIFT_BITS))
#define	INV_FP_ONE				(1.0 / FP_ONE)

/* Customixe max channls from Kconfig. */
#ifndef CONFIG_CHAN_NR
#define MAX_CHANNELS			128
#else
#define MAX_CHANNELS 			CONFIG_CHAN_NR
#endif

/*========================================================================================
*/

typedef int32_t increment_t ;
typedef float	coeff_t ;
typedef int _CHECK_SHIFT_BITS[2 * (SHIFT_BITS < sizeof (increment_t) * 8 - 1) - 1]; /* sanity check. */

#ifdef ENABLE_SINC_FAST_CONVERTER
  #include "fastest_coeffs.h"
#endif
#ifdef ENABLE_SINC_MEDIUM_CONVERTER
  #include "mid_qual_coeffs.h"
#endif
#ifdef ENABLE_SINC_BEST_CONVERTER
  #include "high_qual_coeffs.h"
#endif

/* Parameters that fully describe one of the three sinc quality levels. */
typedef struct
{	coeff_t const	*coeffs ;
	int				coeff_half_len ;
	int				index_inc ;
} SINC_QUALITY ;

typedef struct SINC_FILTER_tag SINC_FILTER ;

/* Compute one interleaved output frame using the current quality. */
typedef void (*SINC_CALC_FRAME) (SINC_FILTER *filter, int channels, increment_t increment,
								increment_t start_filter_index, double scale, float *output) ;

/* State for continuous quality switching. Only allocated by
** src_prepare_sinc_switch() and only ever used by SINC_FILTERs whose
** quality switching has been prepared.
*/
typedef struct
{	int		prepared ;

	/* Quality currently in effect. During a fade this remains the old
	** quality; it is advanced to the target quality only once the fade
	** has completed, which is also what a reset restores. */
	int		stable_type ;

	int		fading ;
	int		from_type, to_type ;
	long	fade_frames, fade_pos ;
} SINC_SWITCH ;

struct SINC_FILTER_tag
{	int		sinc_magic_marker ;

	long	in_count, in_used ;
	long	out_count, out_gen ;

	int		coeff_half_len, index_inc ;

	double	src_ratio, input_index ;

	coeff_t const	*coeffs ;

	SINC_CALC_FRAME	calc_frame ;

	int		b_current, b_end, b_real_end, b_len ;

	/* Set to true as soon as any input has been fed since new/reset. */
	int		committed ;

	/* Sure hope noone does more than 128 channels at once. */
	double left_calc [MAX_CHANNELS], right_calc [MAX_CHANNELS] ;

	float	*buffer ;

	/* Non-NULL once continuous quality switching has been prepared. */
	SINC_SWITCH	*sw ;
} ;

static SRC_ERROR sinc_multichan_vari_process (SRC_STATE *state, SRC_DATA *data) ;
static SRC_ERROR sinc_hex_vari_process (SRC_STATE *state, SRC_DATA *data) ;
static SRC_ERROR sinc_quad_vari_process (SRC_STATE *state, SRC_DATA *data) ;
static SRC_ERROR sinc_stereo_vari_process (SRC_STATE *state, SRC_DATA *data) ;
static SRC_ERROR sinc_mono_vari_process (SRC_STATE *state, SRC_DATA *data) ;

static SRC_ERROR prepare_data (SINC_FILTER *filter, int channels, SRC_DATA *data, int half_filter_chan_len) WARN_UNUSED ;

static void sinc_reset (SRC_STATE *state) ;
static SRC_STATE *sinc_copy (SRC_STATE *state) ;
static void sinc_close (SRC_STATE *state) ;

static SRC_STATE_VT sinc_multichan_state_vt =
{
	sinc_multichan_vari_process,
	sinc_multichan_vari_process,
	sinc_reset,
	sinc_copy,
	sinc_close
} ;

static SRC_STATE_VT sinc_hex_state_vt =
{
	sinc_hex_vari_process,
	sinc_hex_vari_process,
	sinc_reset,
	sinc_copy,
	sinc_close
} ;

static SRC_STATE_VT sinc_quad_state_vt =
{
	sinc_quad_vari_process,
	sinc_quad_vari_process,
	sinc_reset,
	sinc_copy,
	sinc_close
} ;

static SRC_STATE_VT sinc_stereo_state_vt =
{
	sinc_stereo_vari_process,
	sinc_stereo_vari_process,
	sinc_reset,
	sinc_copy,
	sinc_close
} ;

static SRC_STATE_VT sinc_mono_state_vt =
{
	sinc_mono_vari_process,
	sinc_mono_vari_process,
	sinc_reset,
	sinc_copy,
	sinc_close
} ;

static inline increment_t
double_to_fp (double x)
{	return (increment_t) (psf_lrint ((x) * FP_ONE)) ;
} /* double_to_fp */

static inline increment_t
int_to_fp (int x)
{	return (((increment_t) (x)) << SHIFT_BITS) ;
} /* int_to_fp */

static inline int
fp_to_int (increment_t x)
{	return (((x) >> SHIFT_BITS)) ;
} /* fp_to_int */

static inline increment_t
fp_fraction_part (increment_t x)
{	return ((x) & ((((increment_t) 1) << SHIFT_BITS) - 1)) ;
} /* fp_fraction_part */

static inline double
fp_to_double (increment_t x)
{	return fp_fraction_part (x) * INV_FP_ONE ;
} /* fp_to_double */

static inline int
int_div_ceil (int divident, int divisor) /* == (int) ceil ((float) divident / divisor) */
{	assert (divident >= 0 && divisor > 0) ; /* For positive numbers only */
	return (divident + (divisor - 1)) / divisor ;
}

/*----------------------------------------------------------------------------------------
**	Quality selection. The three sinc qualities share the same processing code; only
**	the coefficient table and related constants differ. Anything that actually runs the
**	filter is reached through a quality independent function so that a prepared state can
**	switch between qualities without changing the code path it uses.
*/

static int
sinc_quality_params (int converter_type, SINC_QUALITY *out)
{	int ok = 0 ;

	assert (out != NULL) ;

	switch (converter_type)
	{
#ifdef ENABLE_SINC_FAST_CONVERTER
	case SRC_SINC_FASTEST :
		out->coeffs = fastest_coeffs.coeffs ;
		out->coeff_half_len = ARRAY_LEN (fastest_coeffs.coeffs) - 2 ;
		out->index_inc = fastest_coeffs.increment ;
		ok = 1 ;
		break ;
#endif
#ifdef ENABLE_SINC_MEDIUM_CONVERTER
	case SRC_SINC_MEDIUM_QUALITY :
		out->coeffs = slow_mid_qual_coeffs.coeffs ;
		out->coeff_half_len = ARRAY_LEN (slow_mid_qual_coeffs.coeffs) - 2 ;
		out->index_inc = slow_mid_qual_coeffs.increment ;
		ok = 1 ;
		break ;
#endif
#ifdef ENABLE_SINC_BEST_CONVERTER
	case SRC_SINC_BEST_QUALITY :
		out->coeffs = slow_high_qual_coeffs.coeffs ;
		out->coeff_half_len = ARRAY_LEN (slow_high_qual_coeffs.coeffs) - 2 ;
		out->index_inc = slow_high_qual_coeffs.increment ;
		ok = 1 ;
		break ;
#endif
	default :
		out->coeffs = NULL ;
		out->coeff_half_len = 0 ;
		out->index_inc = 0 ;
		break ;
	} ;

	return ok ;
} /* sinc_quality_params */

static int
sinc_is_quality (int converter_type)
{	SINC_QUALITY q ;

	return sinc_quality_params (converter_type, &q) ;
} /* sinc_is_quality */

static void
sinc_apply_quality (SINC_FILTER *filter, int converter_type)
{	SINC_QUALITY q ;

	if (!sinc_quality_params (converter_type, &q))
		return ;

	filter->coeffs = q.coeffs ;
	filter->coeff_half_len = q.coeff_half_len ;
	filter->index_inc = q.index_inc ;
} /* sinc_apply_quality */

/* The largest (coeff_half_len + 2) / index_inc over the compiled-in qualities.
** sinc_switch_buffer_len() and sinc_switch_half_len() scale this into samples per
** channel; it is an upper bound on the history any quality needs at any ratio. */
static double
sinc_max_history_ratio (void)
{	double k = 0.0 ;
	SINC_QUALITY q ;

#ifdef ENABLE_SINC_FAST_CONVERTER
	if (sinc_quality_params (SRC_SINC_FASTEST, &q))
		k = MAX (k, (q.coeff_half_len + 2.0) / q.index_inc) ;
#endif
#ifdef ENABLE_SINC_MEDIUM_CONVERTER
	if (sinc_quality_params (SRC_SINC_MEDIUM_QUALITY, &q))
		k = MAX (k, (q.coeff_half_len + 2.0) / q.index_inc) ;
#endif
#ifdef ENABLE_SINC_BEST_CONVERTER
	if (sinc_quality_params (SRC_SINC_BEST_QUALITY, &q))
		k = MAX (k, (q.coeff_half_len + 2.0) / q.index_inc) ;
#endif
	return k ;
} /* sinc_max_history_ratio */

/* Buffer length that guarantees the widest filter always has its history available
** for any allowed ratio and channel count. This is the same formula the original
** per-quality allocation uses, but evaluated at the widest quality. */
static int
sinc_switch_buffer_len (int channels)
{
	int b_len = 3 * (int) psf_lrint (sinc_max_history_ratio () * SRC_MAX_RATIO + 1) ;

	b_len = MAX (b_len, 4096) ;
	b_len *= channels ;
	b_len += 1 ;
	return b_len ;
} /* sinc_switch_buffer_len */

/* Half-filter length in interleaved samples for a prepared state: the widest
** quality's requirement at the smallest ratio currently in effect. */
static int
sinc_switch_half_len (SRC_STATE *state, SRC_DATA *data)
{	double count = sinc_max_history_ratio () ;

	if (MIN (state->last_ratio, data->src_ratio) < 1.0)
		count /= MIN (state->last_ratio, data->src_ratio) ;

	return state->channels * (int) (psf_lrint (count) + 1) ;
} /* sinc_switch_half_len */

/* Calc frame implementations, one per channel count. */
static void calc_output_mono (SINC_FILTER *filter, int channels, increment_t increment,
								increment_t start_filter_index, double scale, float *output) ;
static void calc_output_stereo (SINC_FILTER *filter, int channels, increment_t increment,
								increment_t start_filter_index, double scale, float *output) ;
static void calc_output_quad (SINC_FILTER *filter, int channels, increment_t increment,
								increment_t start_filter_index, double scale, float *output) ;
static void calc_output_hex (SINC_FILTER *filter, int channels, increment_t increment,
								increment_t start_filter_index, double scale, float *output) ;
static void calc_output_multi (SINC_FILTER *filter, increment_t increment,
								increment_t start_filter_index, int channels, double scale, float *output) ;

static void
calc_frame_multi_adapter (SINC_FILTER *filter, int channels, increment_t increment,
							increment_t start_filter_index, double scale, float *output)
{
	calc_output_multi (filter, increment, start_filter_index, channels, scale, output) ;
} /* calc_frame_multi_adapter */

static SINC_CALC_FRAME
sinc_calc_frame_for (int channels)
{	if (channels == 1)
		return calc_output_mono ;
	else if (channels == 2)
		return calc_output_stereo ;
	else if (channels == 4)
		return calc_output_quad ;
	else if (channels == 6)
		return calc_output_hex ;
	return calc_frame_multi_adapter ;
} /* sinc_calc_frame_for */

/* Compute a single interleaved output frame at the current read position. */
static inline void
sinc_calc_frame (SINC_FILTER *filter, int channels, increment_t increment,
					increment_t start_filter_index, double scale, float *output)
{
	filter->calc_frame (filter, channels, increment, start_filter_index, scale, output) ;
} /* sinc_calc_frame */

/* During a fade the primary frame has already been computed with the old quality
** and is sitting in output. Compute the new-quality frame at the very same source
** coordinate (same input_index, same ratio), blend the two with the frame's position
** in the fade, and leave the filter in whichever quality should drive the next frame.
**
** `inc_factor` is the ratio factor before it is multiplied by index_inc, so the
** new-quality increment is derived exactly as an ordinary instance of that quality
** would derive it.
*/
static void
sinc_blend_frame (SRC_STATE *state, SINC_FILTER *filter, double input_index,
					double inc_factor, float *output)
{	SINC_SWITCH *sw = filter->sw ;
	int channels = state->channels ;
	float new_frame [MAX_CHANNELS] ;
	coeff_t const	*old_coeffs ;
	int		old_coeff_half_len, old_index_inc ;
	double	new_float_increment, weight ;
	long	j ;
	int		ch ;

	/* Old quality values, to restore if the fade does not end on this frame. */
	old_coeffs = filter->coeffs ;
	old_coeff_half_len = filter->coeff_half_len ;
	old_index_inc = filter->index_inc ;

	sw->fade_pos += 1 ;
	j = sw->fade_pos ;
	weight = (double) j / (double) sw->fade_frames ;

	/* Compute the new-quality frame at this source coordinate. */
	sinc_apply_quality (filter, sw->to_type) ;
	new_float_increment = filter->index_inc * inc_factor ;
	sinc_calc_frame (filter, channels, double_to_fp (new_float_increment),
						double_to_fp (input_index * new_float_increment),
						new_float_increment / filter->index_inc, new_frame) ;

	for (ch = 0 ; ch < channels ; ch++)
		output [ch] = (float) ((1.0 - weight) * output [ch] + weight * new_frame [ch]) ;

	if (j >= sw->fade_frames)
	{	/* Fade complete: the new quality is now stable. */
		sw->fading = 0 ;
		sw->stable_type = sw->to_type ;
		sw->from_type = sw->to_type ;
		sw->fade_frames = sw->fade_pos = 0 ;
		}
	else
	{	/* Still fading: the old quality drives the primary calculation. */
		filter->coeffs = old_coeffs ;
		filter->coeff_half_len = old_coeff_half_len ;
		filter->index_inc = old_index_inc ;
		}
} /* sinc_blend_frame */

/*----------------------------------------------------------------------------------------
*/

static SINC_FILTER *
sinc_filter_new (int converter_type, int channels)
{
	SINC_QUALITY q ;

	assert (converter_type == SRC_SINC_FASTEST ||
		converter_type == SRC_SINC_MEDIUM_QUALITY ||
		converter_type == SRC_SINC_BEST_QUALITY) ;
	assert (channels > 0 && channels <= MAX_CHANNELS) ;

	if (!sinc_quality_params (converter_type, &q))
		return NULL ;

	SINC_FILTER *priv = (SINC_FILTER *) calloc (1, sizeof (SINC_FILTER)) ;
	if (priv)
	{
		priv->sinc_magic_marker = SINC_MAGIC_MARKER ;
		priv->coeffs = q.coeffs ;
		priv->coeff_half_len = q.coeff_half_len ;
		priv->index_inc = q.index_inc ;
		priv->calc_frame = sinc_calc_frame_for (channels) ;
		priv->committed = 0 ;
		priv->sw = NULL ;

		priv->b_len = 3 * (int) psf_lrint ((priv->coeff_half_len + 2.0) / priv->index_inc * SRC_MAX_RATIO + 1) ;
		priv->b_len = MAX (priv->b_len, 4096) ;
		priv->b_len *= channels ;
		priv->b_len += 1 ; // There is a <= check against samples_in_hand requiring a buffer bigger than the calculation above


		priv->buffer = (float *) calloc (priv->b_len + channels, sizeof (float)) ;
		if (!priv->buffer)
		{
			free (priv) ;
			priv = NULL ;
		}
	}

	return priv ;
}

LIBSAMPLERATE_DLL_PRIVATE const char*
sinc_get_name (int src_enum)
{
	switch (src_enum)
	{	case SRC_SINC_BEST_QUALITY :
			return "Best Sinc Interpolator" ;

		case SRC_SINC_MEDIUM_QUALITY :
			return "Medium Sinc Interpolator" ;

		case SRC_SINC_FASTEST :
			return "Fastest Sinc Interpolator" ;

		default: break ;
		} ;

	return NULL ;
} /* sinc_get_descrition */

LIBSAMPLERATE_DLL_PRIVATE const char*
sinc_get_description (int src_enum)
{
	switch (src_enum)
	{	case SRC_SINC_FASTEST :
			return "Band limited sinc interpolation, fastest, 97dB SNR, 80% BW." ;

		case SRC_SINC_MEDIUM_QUALITY :
			return "Band limited sinc interpolation, medium quality, 121dB SNR, 90% BW." ;

		case SRC_SINC_BEST_QUALITY :
			return "Band limited sinc interpolation, best quality, 144dB SNR, 96% BW." ;

		default :
			break ;
		} ;

	return NULL ;
} /* sinc_get_descrition */

LIBSAMPLERATE_DLL_PRIVATE SRC_STATE *
sinc_state_new (int converter_type, int channels, SRC_ERROR *error)
{
	assert (converter_type == SRC_SINC_FASTEST ||
		converter_type == SRC_SINC_MEDIUM_QUALITY ||
		converter_type == SRC_SINC_BEST_QUALITY) ;
	assert (channels > 0) ;
	assert (error != NULL) ;

	if (channels > MAX_CHANNELS)
	{
		*error = SRC_ERR_BAD_CHANNEL_COUNT ;
		return NULL ;
	}

	SRC_STATE *state = (SRC_STATE *) calloc (1, sizeof (SRC_STATE)) ;
	if (!state)
	{
		*error = SRC_ERR_MALLOC_FAILED ;
		return NULL ;
	}

	state->channels = channels ;
	state->converter_type = converter_type ;
	state->mode = SRC_MODE_PROCESS ;

	if (state->channels == 1)
		state->vt = &sinc_mono_state_vt ;
	else if (state->channels == 2)
		state->vt = &sinc_stereo_state_vt ;
	else if (state->channels == 4)
		state->vt = &sinc_quad_state_vt ;
	else if (state->channels == 6)
		state->vt = &sinc_hex_state_vt ;
	else
		state->vt = &sinc_multichan_state_vt ;

	state->private_data = sinc_filter_new (converter_type, state->channels) ;
	if (!state->private_data)
	{
		free (state) ;
		*error = SRC_ERR_MALLOC_FAILED ;
		return NULL ;
	}

	sinc_reset (state) ;

	*error = SRC_ERR_NO_ERROR ;

	return state ;
}

static void
sinc_reset (SRC_STATE *state)
{	SINC_FILTER *filter ;

	filter = (SINC_FILTER*) state->private_data ;
	if (filter == NULL)
		return ;

	filter->b_current = filter->b_end = 0 ;
	filter->b_real_end = -1 ;

	/* New or reset states have not accepted any input yet, so a quality
	** switch may still be prepared. */
	filter->committed = 0 ;

	filter->src_ratio = filter->input_index = 0.0 ;

	/* A reset discards any fade in progress and restores the quality that
	** was last stable. The prepared flag itself survives. */
	if (filter->sw != NULL)
	{	filter->sw->fading = 0 ;
		filter->sw->fade_frames = filter->sw->fade_pos = 0 ;
		filter->sw->from_type = filter->sw->to_type = filter->sw->stable_type ;
		sinc_apply_quality (filter, filter->sw->stable_type) ;
		}

	memset (filter->buffer, 0, filter->b_len * sizeof (filter->buffer [0])) ;

	/* Set this for a sanity check */
	memset (filter->buffer + filter->b_len, 0xAA, state->channels * sizeof (filter->buffer [0])) ;
} /* sinc_reset */

static SRC_STATE *
sinc_copy (SRC_STATE *state)
{
	assert (state != NULL) ;

	if (state->private_data == NULL)
		return NULL ;

	SRC_STATE *to = (SRC_STATE *) calloc (1, sizeof (SRC_STATE)) ;
	if (!to)
		return NULL ;
	memcpy (to, state, sizeof (SRC_STATE)) ;


	SINC_FILTER* from_filter = (SINC_FILTER*) state->private_data ;
	SINC_FILTER *to_filter = (SINC_FILTER *) calloc (1, sizeof (SINC_FILTER)) ;
	if (!to_filter)
	{
		free (to) ;
		return NULL ;
	}
	memcpy (to_filter, from_filter, sizeof (SINC_FILTER)) ;
	to_filter->buffer = (float *) malloc (sizeof (float) * (from_filter->b_len + state->channels)) ;
	if (!to_filter->buffer)
	{
		free (to) ;
		free (to_filter) ;
		return NULL ;
	}
	memcpy (to_filter->buffer, from_filter->buffer, sizeof (float) * (from_filter->b_len + state->channels)) ;

	/* The clone gets its own switch state, so it can carry on a fade
	** independently of the original. */
	to_filter->sw = NULL ;
	if (from_filter->sw != NULL)
	{	SINC_SWITCH *sw = (SINC_SWITCH *) calloc (1, sizeof (SINC_SWITCH)) ;

		if (!sw)
		{	free (to_filter->buffer) ;
			free (to_filter) ;
			free (to) ;
			return NULL ;
			}
		*sw = *from_filter->sw ;
		to_filter->sw = sw ;
		}

	to->private_data = to_filter ;

	return to ;
} /* sinc_copy */

/*========================================================================================
**	Beware all ye who dare pass this point. There be dragons here.
*/

static void
calc_output_mono (SINC_FILTER *filter, int channels, increment_t increment,
					increment_t start_filter_index, double scale, float *output)
{	double		fraction, left, right, icoeff ;
	increment_t	filter_index, max_filter_index ;
	int			data_index, coeff_count, indx ;

	(void) channels ;
	(void) scale ;

	/* Convert input parameters into fixed point. */
	max_filter_index = int_to_fp (filter->coeff_half_len) ;

	/* First apply the left half of the filter. */
	filter_index = start_filter_index ;
	coeff_count = (max_filter_index - filter_index) / increment ;
	filter_index = filter_index + coeff_count * increment ;
	data_index = filter->b_current - coeff_count ;

	if (data_index < 0) /* Avoid underflow access to filter->buffer. */
	{	int steps = -data_index ;
		/* If the assert triggers we would have to take care not to underflow/overflow */
		assert (steps <= int_div_ceil (filter_index, increment)) ;
		filter_index -= increment * steps ;
		data_index += steps ;
	}
	left = 0.0 ;
	while (filter_index >= MAKE_INCREMENT_T (0))
	{	fraction = fp_to_double (filter_index) ;
		indx = fp_to_int (filter_index) ;
		assert (indx >= 0 && indx + 1 < filter->coeff_half_len + 2) ;
		icoeff = filter->coeffs [indx] + fraction * (filter->coeffs [indx + 1] - filter->coeffs [indx]) ;
		assert (data_index >= 0 && data_index < filter->b_len) ;
		assert (data_index < filter->b_end) ;
		left += icoeff * filter->buffer [data_index] ;

		filter_index -= increment ;
		data_index = data_index + 1 ;
		} ;

	/* Now apply the right half of the filter. */
	filter_index = increment - start_filter_index ;
	coeff_count = (max_filter_index - filter_index) / increment ;
	filter_index = filter_index + coeff_count * increment ;
	data_index = filter->b_current + 1 + coeff_count ;

	right = 0.0 ;
	do
	{	fraction = fp_to_double (filter_index) ;
		indx = fp_to_int (filter_index) ;
		assert (indx < filter->coeff_half_len + 2) ;
		icoeff = filter->coeffs [indx] + fraction * (filter->coeffs [indx + 1] - filter->coeffs [indx]) ;
		assert (data_index >= 0 && data_index < filter->b_len) ;
		assert (data_index < filter->b_end) ;
		right += icoeff * filter->buffer [data_index] ;

		filter_index -= increment ;
		data_index = data_index - 1 ;
		}
	while (filter_index > MAKE_INCREMENT_T (0)) ;

	output [0] = (float) (scale * (left + right)) ;
} /* calc_output_mono */

static SRC_ERROR
sinc_mono_vari_process (SRC_STATE *state, SRC_DATA *data)
{	SINC_FILTER *filter ;
	double		input_index, src_ratio, count, float_increment, terminate, rem ;
	increment_t	increment, start_filter_index ;
	int			half_filter_chan_len, samples_in_hand ;

	if (state->private_data == NULL)
		return SRC_ERR_NO_PRIVATE ;

	filter = (SINC_FILTER*) state->private_data ;

	/* If there is not a problem, this will be optimised out. */
	if (sizeof (filter->buffer [0]) != sizeof (data->data_in [0]))
		return SRC_ERR_SIZE_INCOMPATIBILITY ;

	filter->in_count = data->input_frames * state->channels ;
	filter->out_count = data->output_frames * state->channels ;
	filter->in_used = filter->out_gen = 0 ;

	src_ratio = state->last_ratio ;

	if (is_bad_src_ratio (src_ratio))
		return SRC_ERR_BAD_INTERNAL_STATE ;

	/* Check the sample rate ratio wrt the buffer len. When switching quality has
	** been prepared, keep enough history in the buffer for whichever quality is
	** the widest at any point of a fade, so that no past sample is discarded.
	*/
	if (filter->sw != NULL)
		half_filter_chan_len = sinc_switch_half_len (state, data) ;
	else
	{	count = (filter->coeff_half_len + 2.0) / filter->index_inc ;
		if (MIN (state->last_ratio, data->src_ratio) < 1.0)
			count /= MIN (state->last_ratio, data->src_ratio) ;

		/* Maximum coefficientson either side of center point. */
		half_filter_chan_len = state->channels * (int) (psf_lrint (count) + 1) ;
		} ;

	if (data->input_frames > 0)
		filter->committed = 1 ;

	input_index = state->last_position ;

	rem = fmod_one (input_index) ;
	filter->b_current = (filter->b_current + state->channels * psf_lrint (input_index - rem)) % filter->b_len ;
	input_index = rem ;

	terminate = 1.0 / src_ratio + 1e-20 ;

	/* Main processing loop. */
	while (filter->out_gen < filter->out_count)
	{
		/* Need to reload buffer? */
		samples_in_hand = (filter->b_end - filter->b_current + filter->b_len) % filter->b_len ;

		if (samples_in_hand <= half_filter_chan_len)
		{	if ((state->error = prepare_data (filter, state->channels, data, half_filter_chan_len)) != 0)
				return state->error ;

			samples_in_hand = (filter->b_end - filter->b_current + filter->b_len) % filter->b_len ;
			if (samples_in_hand <= half_filter_chan_len)
				break ;
			} ;

		/* This is the termination condition. */
		if (filter->b_real_end >= 0)
		{	if (filter->b_current + input_index + terminate > filter->b_real_end)
				break ;
			} ;

		if (filter->out_count > 0 && fabs (state->last_ratio - data->src_ratio) > 1e-10)
			src_ratio = state->last_ratio + filter->out_gen * (data->src_ratio - state->last_ratio) / filter->out_count ;

		float_increment = filter->index_inc * (src_ratio < 1.0 ? src_ratio : 1.0) ;
		increment = double_to_fp (float_increment) ;

		start_filter_index = double_to_fp (input_index * float_increment) ;

		sinc_calc_frame (filter, state->channels, increment, start_filter_index, float_increment / filter->index_inc, data->data_out + filter->out_gen) ;
		if (filter->sw != NULL && filter->sw->fading)
			sinc_blend_frame (state, filter, input_index, (src_ratio < 1.0 ? src_ratio : 1.0), data->data_out + filter->out_gen) ;
		filter->out_gen ++ ;

		/* Figure out the next index. */
		input_index += 1.0 / src_ratio ;
		rem = fmod_one (input_index) ;

		filter->b_current = (filter->b_current + state->channels * psf_lrint (input_index - rem)) % filter->b_len ;
		input_index = rem ;
		} ;

	state->last_position = input_index ;

	/* Save current ratio rather then target ratio. */
	state->last_ratio = src_ratio ;

	data->input_frames_used = filter->in_used / state->channels ;
	data->output_frames_gen = filter->out_gen / state->channels ;

	return SRC_ERR_NO_ERROR ;
} /* sinc_mono_vari_process */

static void
calc_output_stereo (SINC_FILTER *filter, int channels, increment_t increment, increment_t start_filter_index, double scale, float * output)
{	double		fraction, left [2], right [2], icoeff ;
	increment_t	filter_index, max_filter_index ;
	int			data_index, coeff_count, indx ;

	/* Convert input parameters into fixed point. */
	max_filter_index = int_to_fp (filter->coeff_half_len) ;

	/* First apply the left half of the filter. */
	filter_index = start_filter_index ;
	coeff_count = (max_filter_index - filter_index) / increment ;
	filter_index = filter_index + coeff_count * increment ;
	data_index = filter->b_current - channels * coeff_count ;

	if (data_index < 0) /* Avoid underflow access to filter->buffer. */
	{	int steps = int_div_ceil (-data_index, 2) ;
		/* If the assert triggers we would have to take care not to underflow/overflow */
		assert (steps <= int_div_ceil (filter_index, increment)) ;
		filter_index -= increment * steps ;
		data_index += steps * 2;
	}
	left [0] = left [1] = 0.0 ;
	while (filter_index >= MAKE_INCREMENT_T (0))
	{	fraction = fp_to_double (filter_index) ;
		indx = fp_to_int (filter_index) ;
		assert (indx >= 0 && indx + 1 < filter->coeff_half_len + 2) ;
		icoeff = filter->coeffs [indx] + fraction * (filter->coeffs [indx + 1] - filter->coeffs [indx]) ;
		assert (data_index >= 0 && data_index + 1 < filter->b_len) ;
		assert (data_index + 1 < filter->b_end) ;
		for (int ch = 0; ch < 2; ch++)
			left [ch] += icoeff * filter->buffer [data_index + ch] ;

		filter_index -= increment ;
		data_index = data_index + 2 ;
		} ;

	/* Now apply the right half of the filter. */
	filter_index = increment - start_filter_index ;
	coeff_count = (max_filter_index - filter_index) / increment ;
	filter_index = filter_index + coeff_count * increment ;
	data_index = filter->b_current + channels * (1 + coeff_count) ;

	right [0] = right [1] = 0.0 ;
	do
	{	fraction = fp_to_double (filter_index) ;
		indx = fp_to_int (filter_index) ;
		assert (indx >= 0 && indx + 1 < filter->coeff_half_len + 2) ;
		icoeff = filter->coeffs [indx] + fraction * (filter->coeffs [indx + 1] - filter->coeffs [indx]) ;
		assert (data_index >= 0 && data_index + 1 < filter->b_len) ;
		assert (data_index + 1 < filter->b_end) ;
		for (int ch = 0; ch < 2; ch++)
			right [ch] += icoeff * filter->buffer [data_index + ch] ;

		filter_index -= increment ;
		data_index = data_index - 2 ;
		}
	while (filter_index > MAKE_INCREMENT_T (0)) ;

	for (int ch = 0; ch < 2; ch++)
		output [ch] = (float) (scale * (left [ch] + right [ch])) ;
} /* calc_output_stereo */

SRC_ERROR
sinc_stereo_vari_process (SRC_STATE *state, SRC_DATA *data)
{	SINC_FILTER *filter ;
	double		input_index, src_ratio, count, float_increment, terminate, rem ;
	increment_t	increment, start_filter_index ;
	int			half_filter_chan_len, samples_in_hand ;

	if (state->private_data == NULL)
		return SRC_ERR_NO_PRIVATE ;

	filter = (SINC_FILTER*) state->private_data ;

	/* If there is not a problem, this will be optimised out. */
	if (sizeof (filter->buffer [0]) != sizeof (data->data_in [0]))
		return SRC_ERR_SIZE_INCOMPATIBILITY ;

	filter->in_count = data->input_frames * state->channels ;
	filter->out_count = data->output_frames * state->channels ;
	filter->in_used = filter->out_gen = 0 ;

	src_ratio = state->last_ratio ;

	if (is_bad_src_ratio (src_ratio))
		return SRC_ERR_BAD_INTERNAL_STATE ;

	/* Check the sample rate ratio wrt the buffer len. When switching quality has
	** been prepared, keep enough history in the buffer for whichever quality is
	** the widest at any point of a fade, so that no past sample is discarded.
	*/
	if (filter->sw != NULL)
		half_filter_chan_len = sinc_switch_half_len (state, data) ;
	else
	{	count = (filter->coeff_half_len + 2.0) / filter->index_inc ;
		if (MIN (state->last_ratio, data->src_ratio) < 1.0)
			count /= MIN (state->last_ratio, data->src_ratio) ;

		/* Maximum coefficientson either side of center point. */
		half_filter_chan_len = state->channels * (int) (psf_lrint (count) + 1) ;
		} ;

	if (data->input_frames > 0)
		filter->committed = 1 ;

	input_index = state->last_position ;

	rem = fmod_one (input_index) ;
	filter->b_current = (filter->b_current + state->channels * psf_lrint (input_index - rem)) % filter->b_len ;
	input_index = rem ;

	terminate = 1.0 / src_ratio + 1e-20 ;

	/* Main processing loop. */
	while (filter->out_gen < filter->out_count)
	{
		/* Need to reload buffer? */
		samples_in_hand = (filter->b_end - filter->b_current + filter->b_len) % filter->b_len ;

		if (samples_in_hand <= half_filter_chan_len)
		{	if ((state->error = prepare_data (filter, state->channels, data, half_filter_chan_len)) != 0)
				return state->error ;

			samples_in_hand = (filter->b_end - filter->b_current + filter->b_len) % filter->b_len ;
			if (samples_in_hand <= half_filter_chan_len)
				break ;
			} ;

		/* This is the termination condition. */
		if (filter->b_real_end >= 0)
		{	if (filter->b_current + input_index + terminate >= filter->b_real_end)
				break ;
			} ;

		if (filter->out_count > 0 && fabs (state->last_ratio - data->src_ratio) > 1e-10)
			src_ratio = state->last_ratio + filter->out_gen * (data->src_ratio - state->last_ratio) / filter->out_count ;

		float_increment = filter->index_inc * (src_ratio < 1.0 ? src_ratio : 1.0) ;
		increment = double_to_fp (float_increment) ;

		start_filter_index = double_to_fp (input_index * float_increment) ;

		sinc_calc_frame (filter, state->channels, increment, start_filter_index, float_increment / filter->index_inc, data->data_out + filter->out_gen) ;
		if (filter->sw != NULL && filter->sw->fading)
			sinc_blend_frame (state, filter, input_index, (src_ratio < 1.0 ? src_ratio : 1.0), data->data_out + filter->out_gen) ;
		filter->out_gen += 2 ;

		/* Figure out the next index. */
		input_index += 1.0 / src_ratio ;
		rem = fmod_one (input_index) ;

		filter->b_current = (filter->b_current + state->channels * psf_lrint (input_index - rem)) % filter->b_len ;
		input_index = rem ;
		} ;

	state->last_position = input_index ;

	/* Save current ratio rather then target ratio. */
	state->last_ratio = src_ratio ;

	data->input_frames_used = filter->in_used / state->channels ;
	data->output_frames_gen = filter->out_gen / state->channels ;

	return SRC_ERR_NO_ERROR ;
} /* sinc_stereo_vari_process */

static void
calc_output_quad (SINC_FILTER *filter, int channels, increment_t increment, increment_t start_filter_index, double scale, float * output)
{	double		fraction, left [4], right [4], icoeff ;
	increment_t	filter_index, max_filter_index ;
	int			data_index, coeff_count, indx ;

	/* Convert input parameters into fixed point. */
	max_filter_index = int_to_fp (filter->coeff_half_len) ;

	/* First apply the left half of the filter. */
	filter_index = start_filter_index ;
	coeff_count = (max_filter_index - filter_index) / increment ;
	filter_index = filter_index + coeff_count * increment ;
	data_index = filter->b_current - channels * coeff_count ;

	if (data_index < 0) /* Avoid underflow access to filter->buffer. */
	{	int steps = int_div_ceil (-data_index, 4) ;
		/* If the assert triggers we would have to take care not to underflow/overflow */
		assert (steps <= int_div_ceil (filter_index, increment)) ;
		filter_index -= increment * steps ;
		data_index += steps * 4;
	}
	left [0] = left [1] = left [2] = left [3] = 0.0 ;
	while (filter_index >= MAKE_INCREMENT_T (0))
	{	fraction = fp_to_double (filter_index) ;
		indx = fp_to_int (filter_index) ;
		assert (indx >= 0 && indx + 1 < filter->coeff_half_len + 2) ;
		icoeff = filter->coeffs [indx] + fraction * (filter->coeffs [indx + 1] - filter->coeffs [indx]) ;
		assert (data_index >= 0 && data_index + 3 < filter->b_len) ;
		assert (data_index + 3 < filter->b_end) ;
		for (int ch = 0; ch < 4; ch++)
			left [ch] += icoeff * filter->buffer [data_index + ch] ;

		filter_index -= increment ;
		data_index = data_index + 4 ;
		} ;

	/* Now apply the right half of the filter. */
	filter_index = increment - start_filter_index ;
	coeff_count = (max_filter_index - filter_index) / increment ;
	filter_index = filter_index + coeff_count * increment ;
	data_index = filter->b_current + channels * (1 + coeff_count) ;

	right [0] = right [1] = right [2] = right [3] = 0.0 ;
	do
	{	fraction = fp_to_double (filter_index) ;
		indx = fp_to_int (filter_index) ;
		assert (indx >= 0 && indx + 1 < filter->coeff_half_len + 2) ;
		icoeff = filter->coeffs [indx] + fraction * (filter->coeffs [indx + 1] - filter->coeffs [indx]) ;
		assert (data_index >= 0 && data_index + 3 < filter->b_len) ;
		assert (data_index + 3 < filter->b_end) ;
		for (int ch = 0; ch < 4; ch++)
			right [ch] += icoeff * filter->buffer [data_index + ch] ;


		filter_index -= increment ;
		data_index = data_index - 4 ;
		}
	while (filter_index > MAKE_INCREMENT_T (0)) ;

	for (int ch = 0; ch < 4; ch++)
		output [ch] = (float) (scale * (left [ch] + right [ch])) ;
} /* calc_output_quad */

SRC_ERROR
sinc_quad_vari_process (SRC_STATE *state, SRC_DATA *data)
{	SINC_FILTER *filter ;
	double		input_index, src_ratio, count, float_increment, terminate, rem ;
	increment_t	increment, start_filter_index ;
	int			half_filter_chan_len, samples_in_hand ;

	if (state->private_data == NULL)
		return SRC_ERR_NO_PRIVATE ;

	filter = (SINC_FILTER*) state->private_data ;

	/* If there is not a problem, this will be optimised out. */
	if (sizeof (filter->buffer [0]) != sizeof (data->data_in [0]))
		return SRC_ERR_SIZE_INCOMPATIBILITY ;

	filter->in_count = data->input_frames * state->channels ;
	filter->out_count = data->output_frames * state->channels ;
	filter->in_used = filter->out_gen = 0 ;

	src_ratio = state->last_ratio ;

	if (is_bad_src_ratio (src_ratio))
		return SRC_ERR_BAD_INTERNAL_STATE ;

	/* Check the sample rate ratio wrt the buffer len. When switching quality has
	** been prepared, keep enough history in the buffer for whichever quality is
	** the widest at any point of a fade, so that no past sample is discarded.
	*/
	if (filter->sw != NULL)
		half_filter_chan_len = sinc_switch_half_len (state, data) ;
	else
	{	count = (filter->coeff_half_len + 2.0) / filter->index_inc ;
		if (MIN (state->last_ratio, data->src_ratio) < 1.0)
			count /= MIN (state->last_ratio, data->src_ratio) ;

		/* Maximum coefficientson either side of center point. */
		half_filter_chan_len = state->channels * (int) (psf_lrint (count) + 1) ;
		} ;

	if (data->input_frames > 0)
		filter->committed = 1 ;

	input_index = state->last_position ;

	rem = fmod_one (input_index) ;
	filter->b_current = (filter->b_current + state->channels * psf_lrint (input_index - rem)) % filter->b_len ;
	input_index = rem ;

	terminate = 1.0 / src_ratio + 1e-20 ;

	/* Main processing loop. */
	while (filter->out_gen < filter->out_count)
	{
		/* Need to reload buffer? */
		samples_in_hand = (filter->b_end - filter->b_current + filter->b_len) % filter->b_len ;

		if (samples_in_hand <= half_filter_chan_len)
		{	if ((state->error = prepare_data (filter, state->channels, data, half_filter_chan_len)) != 0)
				return state->error ;

			samples_in_hand = (filter->b_end - filter->b_current + filter->b_len) % filter->b_len ;
			if (samples_in_hand <= half_filter_chan_len)
				break ;
			} ;

		/* This is the termination condition. */
		if (filter->b_real_end >= 0)
		{	if (filter->b_current + input_index + terminate >= filter->b_real_end)
				break ;
			} ;

		if (filter->out_count > 0 && fabs (state->last_ratio - data->src_ratio) > 1e-10)
			src_ratio = state->last_ratio + filter->out_gen * (data->src_ratio - state->last_ratio) / filter->out_count ;

		float_increment = filter->index_inc * (src_ratio < 1.0 ? src_ratio : 1.0) ;
		increment = double_to_fp (float_increment) ;

		start_filter_index = double_to_fp (input_index * float_increment) ;

		sinc_calc_frame (filter, state->channels, increment, start_filter_index, float_increment / filter->index_inc, data->data_out + filter->out_gen) ;
		if (filter->sw != NULL && filter->sw->fading)
			sinc_blend_frame (state, filter, input_index, (src_ratio < 1.0 ? src_ratio : 1.0), data->data_out + filter->out_gen) ;
		filter->out_gen += 4 ;

		/* Figure out the next index. */
		input_index += 1.0 / src_ratio ;
		rem = fmod_one (input_index) ;

		filter->b_current = (filter->b_current + state->channels * psf_lrint (input_index - rem)) % filter->b_len ;
		input_index = rem ;
		} ;

	state->last_position = input_index ;

	/* Save current ratio rather then target ratio. */
	state->last_ratio = src_ratio ;

	data->input_frames_used = filter->in_used / state->channels ;
	data->output_frames_gen = filter->out_gen / state->channels ;

	return SRC_ERR_NO_ERROR ;
} /* sinc_quad_vari_process */

static void
calc_output_hex (SINC_FILTER *filter, int channels, increment_t increment, increment_t start_filter_index, double scale, float * output)
{	double		fraction, left [6], right [6], icoeff ;
	increment_t	filter_index, max_filter_index ;
	int			data_index, coeff_count, indx ;

	/* Convert input parameters into fixed point. */
	max_filter_index = int_to_fp (filter->coeff_half_len) ;

	/* First apply the left half of the filter. */
	filter_index = start_filter_index ;
	coeff_count = (max_filter_index - filter_index) / increment ;
	filter_index = filter_index + coeff_count * increment ;
	data_index = filter->b_current - channels * coeff_count ;

	if (data_index < 0) /* Avoid underflow access to filter->buffer. */
	{	int steps = int_div_ceil (-data_index, 6) ;
		/* If the assert triggers we would have to take care not to underflow/overflow */
		assert (steps <= int_div_ceil (filter_index, increment)) ;
		filter_index -= increment * steps ;
		data_index += steps * 6;
	}
	left [0] = left [1] = left [2] = left [3] = left [4] = left [5] = 0.0 ;
	while (filter_index >= MAKE_INCREMENT_T (0))
	{	fraction = fp_to_double (filter_index) ;
		indx = fp_to_int (filter_index) ;
		assert (indx >= 0 && indx + 1 < filter->coeff_half_len + 2) ;
		icoeff = filter->coeffs [indx] + fraction * (filter->coeffs [indx + 1] - filter->coeffs [indx]) ;
		assert (data_index >= 0 && data_index + 5 < filter->b_len) ;
		assert (data_index + 5 < filter->b_end) ;
		for (int ch = 0; ch < 6; ch++)
			left [ch] += icoeff * filter->buffer [data_index + ch] ;

		filter_index -= increment ;
		data_index = data_index + 6 ;
		} ;

	/* Now apply the right half of the filter. */
	filter_index = increment - start_filter_index ;
	coeff_count = (max_filter_index - filter_index) / increment ;
	filter_index = filter_index + coeff_count * increment ;
	data_index = filter->b_current + channels * (1 + coeff_count) ;

	right [0] = right [1] = right [2] = right [3] = right [4] = right [5] = 0.0 ;
	do
	{	fraction = fp_to_double (filter_index) ;
		indx = fp_to_int (filter_index) ;
		assert (indx >= 0 && indx + 1 < filter->coeff_half_len + 2) ;
		icoeff = filter->coeffs [indx] + fraction * (filter->coeffs [indx + 1] - filter->coeffs [indx]) ;
		assert (data_index >= 0 && data_index + 5 < filter->b_len) ;
		assert (data_index + 5 < filter->b_end) ;
		for (int ch = 0; ch < 6; ch++)
			right [ch] += icoeff * filter->buffer [data_index + ch] ;

		filter_index -= increment ;
		data_index = data_index - 6 ;
		}
	while (filter_index > MAKE_INCREMENT_T (0)) ;

	for (int ch = 0; ch < 6; ch++)
		output [ch] = (float) (scale * (left [ch] + right [ch])) ;
} /* calc_output_hex */

SRC_ERROR
sinc_hex_vari_process (SRC_STATE *state, SRC_DATA *data)
{	SINC_FILTER *filter ;
	double		input_index, src_ratio, count, float_increment, terminate, rem ;
	increment_t	increment, start_filter_index ;
	int			half_filter_chan_len, samples_in_hand ;

	if (state->private_data == NULL)
		return SRC_ERR_NO_PRIVATE ;

	filter = (SINC_FILTER*) state->private_data ;

	/* If there is not a problem, this will be optimised out. */
	if (sizeof (filter->buffer [0]) != sizeof (data->data_in [0]))
		return SRC_ERR_SIZE_INCOMPATIBILITY ;

	filter->in_count = data->input_frames * state->channels ;
	filter->out_count = data->output_frames * state->channels ;
	filter->in_used = filter->out_gen = 0 ;

	src_ratio = state->last_ratio ;

	if (is_bad_src_ratio (src_ratio))
		return SRC_ERR_BAD_INTERNAL_STATE ;

	/* Check the sample rate ratio wrt the buffer len. When switching quality has
	** been prepared, keep enough history in the buffer for whichever quality is
	** the widest at any point of a fade, so that no past sample is discarded.
	*/
	if (filter->sw != NULL)
		half_filter_chan_len = sinc_switch_half_len (state, data) ;
	else
	{	count = (filter->coeff_half_len + 2.0) / filter->index_inc ;
		if (MIN (state->last_ratio, data->src_ratio) < 1.0)
			count /= MIN (state->last_ratio, data->src_ratio) ;

		/* Maximum coefficientson either side of center point. */
		half_filter_chan_len = state->channels * (int) (psf_lrint (count) + 1) ;
		} ;

	if (data->input_frames > 0)
		filter->committed = 1 ;

	input_index = state->last_position ;

	rem = fmod_one (input_index) ;
	filter->b_current = (filter->b_current + state->channels * psf_lrint (input_index - rem)) % filter->b_len ;
	input_index = rem ;

	terminate = 1.0 / src_ratio + 1e-20 ;

	/* Main processing loop. */
	while (filter->out_gen < filter->out_count)
	{
		/* Need to reload buffer? */
		samples_in_hand = (filter->b_end - filter->b_current + filter->b_len) % filter->b_len ;

		if (samples_in_hand <= half_filter_chan_len)
		{	if ((state->error = prepare_data (filter, state->channels, data, half_filter_chan_len)) != 0)
				return state->error ;

			samples_in_hand = (filter->b_end - filter->b_current + filter->b_len) % filter->b_len ;
			if (samples_in_hand <= half_filter_chan_len)
				break ;
			} ;

		/* This is the termination condition. */
		if (filter->b_real_end >= 0)
		{	if (filter->b_current + input_index + terminate >= filter->b_real_end)
				break ;
			} ;

		if (filter->out_count > 0 && fabs (state->last_ratio - data->src_ratio) > 1e-10)
			src_ratio = state->last_ratio + filter->out_gen * (data->src_ratio - state->last_ratio) / filter->out_count ;

		float_increment = filter->index_inc * (src_ratio < 1.0 ? src_ratio : 1.0) ;
		increment = double_to_fp (float_increment) ;

		start_filter_index = double_to_fp (input_index * float_increment) ;

		sinc_calc_frame (filter, state->channels, increment, start_filter_index, float_increment / filter->index_inc, data->data_out + filter->out_gen) ;
		if (filter->sw != NULL && filter->sw->fading)
			sinc_blend_frame (state, filter, input_index, (src_ratio < 1.0 ? src_ratio : 1.0), data->data_out + filter->out_gen) ;
		filter->out_gen += 6 ;

		/* Figure out the next index. */
		input_index += 1.0 / src_ratio ;
		rem = fmod_one (input_index) ;

		filter->b_current = (filter->b_current + state->channels * psf_lrint (input_index - rem)) % filter->b_len ;
		input_index = rem ;
		} ;

	state->last_position = input_index ;

	/* Save current ratio rather then target ratio. */
	state->last_ratio = src_ratio ;

	data->input_frames_used = filter->in_used / state->channels ;
	data->output_frames_gen = filter->out_gen / state->channels ;

	return SRC_ERR_NO_ERROR ;
} /* sinc_hex_vari_process */

static inline void
calc_output_multi (SINC_FILTER *filter, increment_t increment, increment_t start_filter_index, int channels, double scale, float * output)
{	double		fraction, icoeff ;
	/* The following line is 1999 ISO Standard C. If your compiler complains, get a better compiler. */
	double		*left, *right ;
	increment_t	filter_index, max_filter_index ;
	int			data_index, coeff_count, indx ;

	left = filter->left_calc ;
	right = filter->right_calc ;

	/* Convert input parameters into fixed point. */
	max_filter_index = int_to_fp (filter->coeff_half_len) ;

	/* First apply the left half of the filter. */
	filter_index = start_filter_index ;
	coeff_count = (max_filter_index - filter_index) / increment ;
	filter_index = filter_index + coeff_count * increment ;
	data_index = filter->b_current - channels * coeff_count ;

	if (data_index < 0) /* Avoid underflow access to filter->buffer. */
	{	int steps = int_div_ceil (-data_index, channels) ;
		/* If the assert triggers we would have to take care not to underflow/overflow */
		assert (steps <= int_div_ceil (filter_index, increment)) ;
		filter_index -= increment * steps ;
		data_index += steps * channels ;
	}

	memset (left, 0, sizeof (left [0]) * channels) ;

	while (filter_index >= MAKE_INCREMENT_T (0))
	{	fraction = fp_to_double (filter_index) ;
		indx = fp_to_int (filter_index) ;
		assert (indx >= 0 && indx + 1 < filter->coeff_half_len + 2) ;
		icoeff = filter->coeffs [indx] + fraction * (filter->coeffs [indx + 1] - filter->coeffs [indx]) ;

		assert (data_index >= 0 && data_index + channels - 1 < filter->b_len) ;
		assert (data_index + channels - 1 < filter->b_end) ;
		for (int ch = 0; ch < channels; ch++)
			left [ch] += icoeff * filter->buffer [data_index + ch] ;

		filter_index -= increment ;
		data_index = data_index + channels ;
		} ;

	/* Now apply the right half of the filter. */
	filter_index = increment - start_filter_index ;
	coeff_count = (max_filter_index - filter_index) / increment ;
	filter_index = filter_index + coeff_count * increment ;
	data_index = filter->b_current + channels * (1 + coeff_count) ;

	memset (right, 0, sizeof (right [0]) * channels) ;
	do
	{	fraction = fp_to_double (filter_index) ;
		indx = fp_to_int (filter_index) ;
		assert (indx >= 0 && indx + 1 < filter->coeff_half_len + 2) ;
		icoeff = filter->coeffs [indx] + fraction * (filter->coeffs [indx + 1] - filter->coeffs [indx]) ;
		assert (data_index >= 0 && data_index + channels - 1 < filter->b_len) ;
		assert (data_index + channels - 1 < filter->b_end) ;
		for (int ch = 0; ch < channels; ch++)
			right [ch] += icoeff * filter->buffer [data_index + ch] ;

		filter_index -= increment ;
		data_index = data_index - channels ;
		}
	while (filter_index > MAKE_INCREMENT_T (0)) ;

	for(int ch = 0; ch < channels; ch++)
		output [ch] = (float) (scale * (left [ch] + right [ch])) ;

	return ;
} /* calc_output_multi */

static SRC_ERROR
sinc_multichan_vari_process (SRC_STATE *state, SRC_DATA *data)
{	SINC_FILTER *filter ;
	double		input_index, src_ratio, count, float_increment, terminate, rem ;
	increment_t	increment, start_filter_index ;
	int			half_filter_chan_len, samples_in_hand ;

	if (state->private_data == NULL)
		return SRC_ERR_NO_PRIVATE ;

	filter = (SINC_FILTER*) state->private_data ;

	/* If there is not a problem, this will be optimised out. */
	if (sizeof (filter->buffer [0]) != sizeof (data->data_in [0]))
		return SRC_ERR_SIZE_INCOMPATIBILITY ;

	filter->in_count = data->input_frames * state->channels ;
	filter->out_count = data->output_frames * state->channels ;
	filter->in_used = filter->out_gen = 0 ;

	src_ratio = state->last_ratio ;

	if (is_bad_src_ratio (src_ratio))
		return SRC_ERR_BAD_INTERNAL_STATE ;

	/* Check the sample rate ratio wrt the buffer len. When switching quality has
	** been prepared, keep enough history in the buffer for whichever quality is
	** the widest at any point of a fade, so that no past sample is discarded.
	*/
	if (filter->sw != NULL)
		half_filter_chan_len = sinc_switch_half_len (state, data) ;
	else
	{	count = (filter->coeff_half_len + 2.0) / filter->index_inc ;
		if (MIN (state->last_ratio, data->src_ratio) < 1.0)
			count /= MIN (state->last_ratio, data->src_ratio) ;

		/* Maximum coefficientson either side of center point. */
		half_filter_chan_len = state->channels * (int) (psf_lrint (count) + 1) ;
		} ;

	if (data->input_frames > 0)
		filter->committed = 1 ;

	input_index = state->last_position ;

	rem = fmod_one (input_index) ;
	filter->b_current = (filter->b_current + state->channels * psf_lrint (input_index - rem)) % filter->b_len ;
	input_index = rem ;

	terminate = 1.0 / src_ratio + 1e-20 ;

	/* Main processing loop. */
	while (filter->out_gen < filter->out_count)
	{
		/* Need to reload buffer? */
		samples_in_hand = (filter->b_end - filter->b_current + filter->b_len) % filter->b_len ;

		if (samples_in_hand <= half_filter_chan_len)
		{	if ((state->error = prepare_data (filter, state->channels, data, half_filter_chan_len)) != 0)
				return state->error ;

			samples_in_hand = (filter->b_end - filter->b_current + filter->b_len) % filter->b_len ;
			if (samples_in_hand <= half_filter_chan_len)
				break ;
			} ;

		/* This is the termination condition. */
		if (filter->b_real_end >= 0)
		{	if (filter->b_current + input_index + terminate >= filter->b_real_end)
				break ;
			} ;

		if (filter->out_count > 0 && fabs (state->last_ratio - data->src_ratio) > 1e-10)
			src_ratio = state->last_ratio + filter->out_gen * (data->src_ratio - state->last_ratio) / filter->out_count ;

		float_increment = filter->index_inc * (src_ratio < 1.0 ? src_ratio : 1.0) ;
		increment = double_to_fp (float_increment) ;

		start_filter_index = double_to_fp (input_index * float_increment) ;

		sinc_calc_frame (filter, state->channels, increment, start_filter_index, float_increment / filter->index_inc, data->data_out + filter->out_gen) ;
		if (filter->sw != NULL && filter->sw->fading)
			sinc_blend_frame (state, filter, input_index, (src_ratio < 1.0 ? src_ratio : 1.0), data->data_out + filter->out_gen) ;
		filter->out_gen += state->channels ;

		/* Figure out the next index. */
		input_index += 1.0 / src_ratio ;
		rem = fmod_one (input_index) ;

		filter->b_current = (filter->b_current + state->channels * psf_lrint (input_index - rem)) % filter->b_len ;
		input_index = rem ;
		} ;

	state->last_position = input_index ;

	/* Save current ratio rather then target ratio. */
	state->last_ratio = src_ratio ;

	data->input_frames_used = filter->in_used / state->channels ;
	data->output_frames_gen = filter->out_gen / state->channels ;

	return SRC_ERR_NO_ERROR ;
} /* sinc_multichan_vari_process */

/*----------------------------------------------------------------------------------------
*/

static SRC_ERROR
prepare_data (SINC_FILTER *filter, int channels, SRC_DATA *data, int half_filter_chan_len)
{	int len = 0 ;

	if (filter->b_real_end >= 0)
		return SRC_ERR_NO_ERROR ;	/* Should be terminating. Just return. */

	if (data->data_in == NULL)
		return SRC_ERR_NO_ERROR ;

	if (filter->b_current == 0)
	{	/* Initial state. Set up zeros at the start of the buffer and
		** then load new data after that.
		*/
		len = filter->b_len - 2 * half_filter_chan_len ;

		filter->b_current = filter->b_end = half_filter_chan_len ;
		}
	else if (filter->b_end + half_filter_chan_len + channels < filter->b_len)
	{	/*  Load data at current end position. */
		len = MAX (filter->b_len - filter->b_current - half_filter_chan_len, 0) ;
		}
	else
	{	/* Move data at end of buffer back to the start of the buffer. */
		len = filter->b_end - filter->b_current ;
		memmove (filter->buffer, filter->buffer + filter->b_current - half_filter_chan_len,
						(half_filter_chan_len + len) * sizeof (filter->buffer [0])) ;

		filter->b_current = half_filter_chan_len ;
		filter->b_end = filter->b_current + len ;

		/* Now load data at current end of buffer. */
		len = MAX (filter->b_len - filter->b_current - half_filter_chan_len, 0) ;
		} ;

	len = MIN ((int) (filter->in_count - filter->in_used), len) ;
	len -= (len % channels) ;

	if (len < 0 || filter->b_end + len > filter->b_len)
		return SRC_ERR_SINC_PREPARE_DATA_BAD_LEN ;

	memcpy (filter->buffer + filter->b_end, data->data_in + filter->in_used,
						len * sizeof (filter->buffer [0])) ;

	filter->b_end += len ;
	filter->in_used += len ;

	if (filter->in_used == filter->in_count &&
			filter->b_end - filter->b_current < 2 * half_filter_chan_len && data->end_of_input)
	{	/* Handle the case where all data in the current buffer has been
		** consumed and this is the last buffer.
		*/

		if (filter->b_len - filter->b_end < half_filter_chan_len + 5)
		{	/* If necessary, move data down to the start of the buffer. */
			len = filter->b_end - filter->b_current ;
			memmove (filter->buffer, filter->buffer + filter->b_current - half_filter_chan_len,
							(half_filter_chan_len + len) * sizeof (filter->buffer [0])) ;

			filter->b_current = half_filter_chan_len ;
			filter->b_end = filter->b_current + len ;
			} ;

		filter->b_real_end = filter->b_end ;
		len = half_filter_chan_len + 5 ;

		if (len < 0 || filter->b_end + len > filter->b_len)
			len = filter->b_len - filter->b_end ;

		memset (filter->buffer + filter->b_end, 0, len * sizeof (filter->buffer [0])) ;
		filter->b_end += len ;
		} ;

	return SRC_ERR_NO_ERROR ;
} /* prepare_data */

static void
sinc_close (SRC_STATE *state)
{
	if (state)
	{
		SINC_FILTER *sinc = (SINC_FILTER *) state->private_data ;
		if (sinc)
		{
			if (sinc->buffer)
			{
				free (sinc->buffer) ;
				sinc->buffer = NULL ;
			}
			if (sinc->sw)
			{
				free (sinc->sw) ;
				sinc->sw = NULL ;
			}
			free (sinc) ;
			sinc = NULL ;
		}
		free (state) ;
		state = NULL ;
	}
} /* sinc_close */

/*----------------------------------------------------------------------------------------
**	Continuous quality switching.
**
**	A prepared sinc state may move between the three sinc qualities without being
**	rebuilt: the internal buffer is sized for the widest of the three filters so that
**	enough past input is always retained, and a fade evaluates both qualities at the
**	same source coordinate. Nothing here allocates audio buffers after preparation.
*/

SRC_ERROR
sinc_prepare_switch (SRC_STATE *state)
{
	assert (state != NULL) ;

	SINC_FILTER *filter = (SINC_FILTER *) state->private_data ;
	if (filter == NULL || filter->sinc_magic_marker != SINC_MAGIC_MARKER)
		return SRC_ERR_BAD_PRIV_PTR ;

	/* Only allowed on a fresh or reset state that has not accepted input yet. */
	if (filter->committed || filter->b_current != 0 || filter->b_end != 0)
		return SRC_ERR_SINC_SWITCH_BAD_STATE ;

	if (filter->sw != NULL)
		return SRC_ERR_NO_ERROR ;

	int channels = state->channels ;
	int min_len = sinc_switch_buffer_len (channels) ;

	/* Never shrink; the prepared buffer must be at least as large as the
	** quality's own buffer so that all ratios that worked before still fit. */
	min_len = MAX (min_len, filter->b_len) ;

	SINC_SWITCH *sw = (SINC_SWITCH *) calloc (1, sizeof (SINC_SWITCH)) ;
	float *buffer = NULL ;

	if (sw && min_len > filter->b_len)
		buffer = (float *) calloc (min_len + channels, sizeof (float)) ;

	if (!sw || (min_len > filter->b_len && !buffer))
	{	free (sw) ;
		free (buffer) ;
		return SRC_ERR_MALLOC_FAILED ;
		}

	if (buffer != NULL)
	{	/* b_current and b_end are zero here, so there is nothing to preserve. */
		free (filter->buffer) ;
		filter->buffer = buffer ;
		filter->b_len = min_len ;
		memset (filter->buffer, 0, filter->b_len * sizeof (filter->buffer [0])) ;
		memset (filter->buffer + filter->b_len, 0xAA, channels * sizeof (filter->buffer [0])) ;
		}

	/* Prefer the quality the state was created with, falling back to one that is
	** compiled in. */
	sw->prepared = 1 ;
	sw->fading = 0 ;
	sw->fade_frames = sw->fade_pos = 0 ;
	sw->stable_type = state->converter_type ;
	if (!sinc_is_quality (sw->stable_type))
	{	int q ;
		sw->stable_type = SRC_SINC_FASTEST ;
		for (q = SRC_SINC_BEST_QUALITY ; q <= SRC_SINC_FASTEST ; q++)
			if (sinc_is_quality (q))
			{	sw->stable_type = q ;
				break ;
				} ;
		}
	sw->from_type = sw->to_type = sw->stable_type ;

	filter->sw = sw ;
	sinc_apply_quality (filter, sw->stable_type) ;

	return SRC_ERR_NO_ERROR ;
} /* sinc_prepare_switch */

SRC_ERROR
sinc_set_quality (SRC_STATE *state, int converter_type, long fade_frames)
{
	assert (state != NULL) ;

	SINC_FILTER *filter = (SINC_FILTER *) state->private_data ;
	if (filter == NULL || filter->sinc_magic_marker != SINC_MAGIC_MARKER)
		return SRC_ERR_BAD_PRIV_PTR ;

	if (filter->sw == NULL || !filter->sw->prepared)
		return SRC_ERR_SINC_SWITCH_NOT_PREPARED ;

	/* Validate without disturbing anything. */
	if (!sinc_is_quality (converter_type))
		return SRC_ERR_BAD_CONVERTER ;

	if (fade_frames < 0)
		return SRC_ERR_SINC_SWITCH_BAD_FADE ;

	/* A second switch during an unfinished fade is rejected; the original fade
	** carries on untouched. */
	if (filter->sw->fading)
		return SRC_ERR_SINC_SWITCH_IN_PROGRESS ;

	/* Same quality: no transition at all. */
	if (converter_type == filter->sw->stable_type)
	{	sinc_apply_quality (filter, filter->sw->stable_type) ;
		return SRC_ERR_NO_ERROR ;
		}

	if (fade_frames == 0)
	{	/* Switch from the next output frame on. */
		filter->sw->stable_type = converter_type ;
		filter->sw->from_type = filter->sw->to_type = converter_type ;
		sinc_apply_quality (filter, converter_type) ;
		return SRC_ERR_NO_ERROR ;
		}

	/* Start a fade. The old quality stays in effect for the primary calculation
	** until the last blended frame has been produced. */
	filter->sw->fading = 1 ;
	filter->sw->from_type = filter->sw->stable_type ;
	filter->sw->to_type = converter_type ;
	filter->sw->fade_frames = fade_frames ;
	filter->sw->fade_pos = 0 ;
	sinc_apply_quality (filter, filter->sw->from_type) ;

	return SRC_ERR_NO_ERROR ;
} /* sinc_set_quality */
