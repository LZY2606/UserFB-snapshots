/*
** Copyright (c) 2026, libsamplerate contributors.
** All rights reserved.
**
** This code is released under 2-clause BSD license. Please see the
** file at : https://github.com/libsndfile/libsamplerate/blob/master/COPYING
*/

/*
** Multi stage scheduler for the SRC_HALFBAND_DECIMATE converter.
**
** A decimation by P = 2^L is a cascade of L identical 2x half-band
** decimation stages implemented in src_halfband.c. The first stage eats
** the actual source frames; every later stage consumes exactly the finite
** frame sequence produced by its predecessor. The final output is exactly
** ceil (N / P) frames long and starts at source time zero: the zero padded
** filter edges are part of the convolution, never extra valid frames, and
** no group delay silence is inserted.
**
** End of input propagates through every stage in turn: a stage that has no
** new frame still has to flush its tail once its own input is closed, so
** the chain is only finished when the last stage reports drained.
*/

#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include <assert.h>
#include <stdlib.h>
#include <string.h>

#include "common.h"
#include "src_halfband.h"

#define	DECIMATE_MAGIC_MARKER		MAKE_MAGIC ('h', 'b', 'd', 'e', 'c', 'i')

#define	DECIMATE_MAX_STAGES			8		/* log2 (256) */

/*
** Capacity of each inter-stage boundary buffer, in frames per channel.
** Backpressure keeps every boundary at or below this size. Together with the
** eight 64 frame per-stage histories (8 * 64 = 512) the seven boundary
** buffers account for at most 512 + 7 * DECIMATE_SCRATCH_CAP floats of audio
** staging per channel, which stays within the 2048 float budget.
*/
#define	DECIMATE_SCRATCH_CAP		128

typedef struct
{
	float			*buf ;
	size_t			cap ;		/* allocated frame capacity per channel */
	size_t			start ;		/* first unconsumed frame */
	size_t			len ;		/* valid frames starting at start */
	int				eof ;		/* upstream stage will not add more frames */
} DECIMATE_BUF ;

typedef struct
{
	int					decimate_magic_marker ;
	int					channels ;
	int					nstages ;	/* 0 until the factor is fixed */
	unsigned			factor ;	/* P, 0 while undecided */

	SRC_HALFBAND_STATE	stages [DECIMATE_MAX_STAGES] ;
	DECIMATE_BUF		scratch [DECIMATE_MAX_STAGES - 1] ;

	int					source_closed ;
	int					drained ;

	uint64_t			accepted ;	/* cumulative source frames accepted */
	uint64_t			generated ;	/* cumulative target frames delivered */
} DECIMATE_DATA ;

static SRC_ERROR decimate_vari_process (SRC_STATE *state, SRC_DATA *data) ;
static void decimate_reset (SRC_STATE *state) ;
static SRC_STATE *decimate_copy (SRC_STATE *state) ;
static void decimate_close (SRC_STATE *state) ;

static SRC_STATE_VT decimate_state_vt =
{
	decimate_vari_process,
	decimate_vari_process,
	decimate_reset,
	decimate_copy,
	decimate_close
} ;

/*--------------------------------------------------------------------------------------
** Factor handling.
*/

static int
decimate_factor_from_ratio (double ratio)
{
	int p ;

	for (p = 2 ; p <= SRC_MAX_RATIO ; p *= 2)
		if (ratio == 1.0 / (double) p)
			return p ;

	return 0 ;
} /* decimate_factor_from_ratio */

static int
decimate_alloc_scratch (DECIMATE_DATA *priv, int nstages)
{
	int k ;

	for (k = 0 ; k < nstages - 1 ; k++)
	{
		DECIMATE_BUF *b = &priv->scratch [k] ;

		if (b->cap == DECIMATE_SCRATCH_CAP && b->buf != NULL)
			continue ;

		free (b->buf) ;
		b->buf = (float *) calloc (DECIMATE_SCRATCH_CAP * (size_t) priv->channels,
					sizeof (float)) ;
		if (b->buf == NULL)
			return SRC_ERR_MALLOC_FAILED ;

		b->cap = DECIMATE_SCRATCH_CAP ;
		b->start = 0 ;
		b->len = 0 ;
		b->eof = 0 ;
	} ;

	return SRC_ERR_NO_ERROR ;
} /* decimate_alloc_scratch */

/*--------------------------------------------------------------------------------------
** Life cycle.
*/

LIBSAMPLERATE_DLL_PRIVATE SRC_STATE *
decimate_state_new (int channels, SRC_ERROR *error)
{
	assert (channels > 0) ;
	assert (error != NULL) ;

	SRC_STATE *state = (SRC_STATE *) calloc (1, sizeof (SRC_STATE)) ;
	if (state == NULL)
	{
		*error = SRC_ERR_MALLOC_FAILED ;
		return NULL ;
	} ;

	DECIMATE_DATA *priv = (DECIMATE_DATA *) calloc (1, sizeof (DECIMATE_DATA)) ;
	if (priv == NULL)
	{
		free (state) ;
		*error = SRC_ERR_MALLOC_FAILED ;
		return NULL ;
	} ;

	priv->decimate_magic_marker = DECIMATE_MAGIC_MARKER ;
	priv->channels = channels ;

	int k ;
	for (k = 0 ; k < DECIMATE_MAX_STAGES ; k++)
	{
		SRC_ERROR err = src_halfband_init (&priv->stages [k], channels) ;
		if (err != SRC_ERR_NO_ERROR)
		{
			int j ;
			for (j = 0 ; j < k ; j++)
				src_halfband_close (&priv->stages [j]) ;
			free (priv) ;
			free (state) ;
			*error = err ;
			return NULL ;
		} ;
	} ;

	state->channels = channels ;
	state->mode = SRC_MODE_PROCESS ;
	state->private_data = priv ;
	state->vt = &decimate_state_vt ;

	*error = SRC_ERR_NO_ERROR ;

	return state ;
} /* decimate_state_new */

static void
decimate_reset (SRC_STATE *state)
{
	DECIMATE_DATA *priv ;
	int k ;

	if (state == NULL || state->private_data == NULL)
		return ;

	priv = (DECIMATE_DATA *) state->private_data ;

	for (k = 0 ; k < DECIMATE_MAX_STAGES ; k++)
		src_halfband_reset (&priv->stages [k]) ;

	for (k = 0 ; k < DECIMATE_MAX_STAGES - 1 ; k++)
	{
		priv->scratch [k].start = 0 ;
		priv->scratch [k].len = 0 ;
		priv->scratch [k].eof = 0 ;
	} ;

	priv->nstages = 0 ;
	priv->factor = 0 ;
	priv->source_closed = 0 ;
	priv->drained = 0 ;
	priv->accepted = 0 ;
	priv->generated = 0 ;
} /* decimate_reset */

static SRC_STATE *
decimate_copy (SRC_STATE *state)
{
	assert (state != NULL) ;

	if (state->private_data == NULL)
		return NULL ;

	DECIMATE_DATA *from = (DECIMATE_DATA *) state->private_data ;

	SRC_STATE *to = (SRC_STATE *) calloc (1, sizeof (SRC_STATE)) ;
	if (to == NULL)
		return NULL ;
	memcpy (to, state, sizeof (SRC_STATE)) ;

	DECIMATE_DATA *topriv = (DECIMATE_DATA *) calloc (1, sizeof (DECIMATE_DATA)) ;
	if (topriv == NULL)
	{
		free (to) ;
		return NULL ;
	} ;

	memcpy (topriv, from, sizeof (DECIMATE_DATA)) ;

	int k ;
	for (k = 0 ; k < DECIMATE_MAX_STAGES ; k++)
	{
		SRC_HALFBAND_STATE *fs = &from->stages [k] ;
		SRC_HALFBAND_STATE *ts = &topriv->stages [k] ;

		ts->hist = (float *) malloc (fs->hist_cap * (size_t) fs->channels * sizeof (float)) ;
		if (ts->hist == NULL)
			goto copy_failed ;

		memcpy (ts->hist, fs->hist, fs->hist_cap * (size_t) fs->channels * sizeof (float)) ;
	} ;

	for (k = 0 ; k < DECIMATE_MAX_STAGES - 1 ; k++)
	{
		DECIMATE_BUF *fb = &from->scratch [k] ;
		DECIMATE_BUF *tb = &topriv->scratch [k] ;

		tb->buf = NULL ;
		if (fb->buf != NULL)
		{
			tb->buf = (float *) malloc (tb->cap * (size_t) from->channels * sizeof (float)) ;
			if (tb->buf == NULL)
				goto copy_failed ;

			memcpy (tb->buf, fb->buf, tb->cap * (size_t) from->channels * sizeof (float)) ;
		} ;
	} ;

	to->private_data = topriv ;

	return to ;

copy_failed :
	for (k = 0 ; k < DECIMATE_MAX_STAGES ; k++)
		free (topriv->stages [k].hist) ;
	for (k = 0 ; k < DECIMATE_MAX_STAGES - 1 ; k++)
		free (topriv->scratch [k].buf) ;
	free (topriv) ;
	free (to) ;

	return NULL ;
} /* decimate_copy */

static void
decimate_close (SRC_STATE *state)
{
	if (state == NULL)
		return ;

	DECIMATE_DATA *priv = (DECIMATE_DATA *) state->private_data ;
	if (priv != NULL)
	{
		int k ;

		for (k = 0 ; k < DECIMATE_MAX_STAGES ; k++)
			src_halfband_close (&priv->stages [k]) ;
		for (k = 0 ; k < DECIMATE_MAX_STAGES - 1 ; k++)
			free (priv->scratch [k].buf) ;

		free (priv) ;
	} ;

	free (state) ;
} /* decimate_close */

/*--------------------------------------------------------------------------------------
** Name and description queries.
*/

LIBSAMPLERATE_DLL_PRIVATE const char *
decimate_get_name (int src_enum)
{
	if (src_enum == SRC_HALFBAND_DECIMATE)
		return "Half-band Decimator" ;

	return NULL ;
} /* decimate_get_name */

LIBSAMPLERATE_DLL_PRIVATE const char *
decimate_get_description (int src_enum)
{
	if (src_enum == SRC_HALFBAND_DECIMATE)
		return "Cascaded 63 tap half-band FIR decimator, fixed power of two factors "
			"from 2 to 256, streaming with bounded per channel history." ;

	return NULL ;
} /* decimate_get_description */

/*--------------------------------------------------------------------------------------
** Position query.
*/

int
src_decimate_get_position (SRC_STATE *state, unsigned *factor,
			uint64_t *accepted, uint64_t *generated)
{
	if (state == NULL || factor == NULL || accepted == NULL || generated == NULL)
		return SRC_ERR_BAD_STATE ;

	if (state->private_data == NULL)
		return SRC_ERR_BAD_STATE ;

	DECIMATE_DATA *priv = (DECIMATE_DATA *) state->private_data ;

	if (priv->decimate_magic_marker != DECIMATE_MAGIC_MARKER)
		return SRC_ERR_BAD_CONVERTER ;

	*factor = priv->factor ;
	*accepted = priv->accepted ;
	*generated = priv->generated ;

	return SRC_ERR_NO_ERROR ;
} /* src_decimate_get_position */

int
decimate_check_new_ratio (SRC_STATE *state, double new_ratio)
{
	if (state == NULL || state->private_data == NULL)
		return SRC_ERR_NO_ERROR ;

	DECIMATE_DATA *priv = (DECIMATE_DATA *) state->private_data ;

	if (priv->decimate_magic_marker != DECIMATE_MAGIC_MARKER)
		return SRC_ERR_NO_ERROR ;

	/* Until P is fixed any valid 1/P ratio may be presented. */
	if (priv->factor == 0)
		return SRC_ERR_NO_ERROR ;

	if (new_ratio != 1.0 / (double) priv->factor)
		return SRC_ERR_BAD_SRC_RATIO ;

	return SRC_ERR_NO_ERROR ;
} /* decimate_check_new_ratio */

/*--------------------------------------------------------------------------------------
** Streaming cascade.
*/

static void
decimate_compact_scratch (DECIMATE_BUF *b, int channels)
{
	if (b->buf == NULL || b->len == 0)
	{
		b->start = 0 ;
		return ;
	} ;

	if (b->start == 0)
		return ;

	memmove (b->buf, b->buf + b->start * (size_t) channels,
		b->len * (size_t) channels * sizeof (float)) ;
	b->start = 0 ;
} /* decimate_compact_scratch */

static SRC_ERROR
decimate_vari_process (SRC_STATE *state, SRC_DATA *data)
{
	DECIMATE_DATA *priv = (DECIMATE_DATA *) state->private_data ;
	SRC_HALFBAND_IO io ;
	SRC_HALFBAND_RESULT res ;
	const float *in_ptr ;
	float *out_ptr ;
	long in_remain, out_remain ;
	long used_total = 0, gen_total = 0 ;
	int caller_eof, k, progress ;

	if (priv == NULL || priv->decimate_magic_marker != DECIMATE_MAGIC_MARKER)
		return SRC_ERR_NO_PRIVATE ;

	in_remain = data->input_frames ;
	out_remain = data->output_frames ;
	in_ptr = data->data_in ;
	out_ptr = data->data_out ;
	caller_eof = data->end_of_input ? 1 : 0 ;

	data->input_frames_used = 0 ;
	data->output_frames_gen = 0 ;

	if (in_remain > 0 && in_ptr == NULL)
		return SRC_ERR_BAD_DATA_PTR ;
	if (out_remain > 0 && out_ptr == NULL)
		return SRC_ERR_BAD_DATA_PTR ;

	/* Once the source is sealed, only zero input draining is allowed. */
	if (priv->source_closed && in_remain > 0)
		return SRC_ERR_BAD_DATA ;

	/*
	** Zero output capacity : consume nothing, fix no factor and latch no
	** EOF. A ratio mismatch on an already fixed factor is still rejected.
	*/
	if (out_remain == 0)
	{
		if (priv->factor != 0 && data->src_ratio != 1.0 / (double) priv->factor)
			return SRC_ERR_BAD_SRC_RATIO ;

		return SRC_ERR_NO_ERROR ;
	}

	if (priv->factor == 0)
	{
		/* No non empty input yet, so P cannot be identified. */
		if (in_remain == 0)
			return SRC_ERR_NO_ERROR ;

		int factor = decimate_factor_from_ratio (data->src_ratio) ;
		if (factor == 0)
			return SRC_ERR_BAD_SRC_RATIO ;

		int nstages = 0 ;
		while ((1 << nstages) < factor)
			nstages++ ;

		SRC_ERROR err = decimate_alloc_scratch (priv, nstages) ;
		if (err != SRC_ERR_NO_ERROR)
			return err ;

		priv->factor = (unsigned) factor ;
		priv->nstages = nstages ;
	}
	else if (data->src_ratio != 1.0 / (double) priv->factor)
		return SRC_ERR_BAD_SRC_RATIO ;

	/* Pump the whole cascade until nothing can move anymore. */
	do
	{
		progress = 0 ;

		for (k = 0 ; k < priv->nstages ; k++)
		{
			const float *stage_in ;
			size_t stage_in_frames ;
			int stage_eof ;
			float *stage_out ;
			size_t stage_out_cap ;
			DECIMATE_BUF *src_buf = NULL ;
			DECIMATE_BUF *dst_buf = NULL ;

			/* A drained stage never moves again; its EOF is already latched. */
			if (priv->stages [k].drained)
				continue ;

			if (k == 0)
			{
				stage_in = in_ptr ;
				stage_in_frames = (size_t) in_remain ;
				stage_eof = caller_eof ;
			}
			else
			{
				src_buf = &priv->scratch [k - 1] ;
				decimate_compact_scratch (src_buf, priv->channels) ;
				stage_in = src_buf->buf + src_buf->start * (size_t) priv->channels ;
				stage_in_frames = src_buf->len ;
				stage_eof = src_buf->eof ;
			} ;

			if (k == priv->nstages - 1)
			{
				stage_out = out_ptr ;
				stage_out_cap = (size_t) out_remain ;
			}
			else
			{
				dst_buf = &priv->scratch [k] ;
				decimate_compact_scratch (dst_buf, priv->channels) ;
				stage_out = dst_buf->buf + (dst_buf->start + dst_buf->len)
							* (size_t) priv->channels ;
				stage_out_cap = dst_buf->cap - dst_buf->start - dst_buf->len ;
			} ;

			if (stage_out_cap == 0)
				continue ;

			memset (&io, 0, sizeof (io)) ;
			io.in = stage_in ;
			io.in_frames = stage_in_frames ;
			io.out = stage_out ;
			io.out_cap = stage_out_cap ;
			io.end_of_input = stage_eof ;

			SRC_ERROR err = src_halfband_process (&priv->stages [k], &io, &res) ;
			if (err != SRC_ERR_NO_ERROR)
				return err ;

			if (res.in_used > 0 || res.out_gen > 0 || res.drained)
				progress = 1 ;

			if (k == 0)
			{
				in_ptr += res.in_used * (size_t) priv->channels ;
				in_remain -= (long) res.in_used ;
				used_total += (long) res.in_used ;
			}
			else
			{
				src_buf->start += res.in_used ;
				src_buf->len -= res.in_used ;
				if (src_buf->len == 0)
					src_buf->start = 0 ;
			} ;

			if (k == priv->nstages - 1)
			{
				out_ptr += res.out_gen * (size_t) priv->channels ;
				out_remain -= (long) res.out_gen ;
				gen_total += (long) res.out_gen ;
				if (res.drained)
					priv->drained = 1 ;
			}
			else
			{
				dst_buf->len += res.out_gen ;
				if (res.drained)
					dst_buf->eof = 1 ;
			} ;
		} ;
	}
	while (progress && out_remain > 0) ;

	priv->source_closed = priv->stages [0].eof ;
	priv->accepted += (uint64_t) used_total ;
	priv->generated += (uint64_t) gen_total ;

	data->input_frames_used = used_total ;
	data->output_frames_gen = gen_total ;

	return SRC_ERR_NO_ERROR ;
} /* decimate_vari_process */
