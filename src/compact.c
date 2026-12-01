/*
** Copyright (c) 2026, Erik de Castro Lopo <erikd@mega-nerd.com>
** All rights reserved.
**
** This code is released under 2-clause BSD license. Please see the
** file at : https://github.com/libsndfile/libsamplerate/blob/master/COPYING
*/

/*
** Forward in-place compacting stream entry.
**
** This module is an explicit opt-in companion to src_process().  It runs
** the ordinary SINC converter (the exact same state machine and code
** paths as the non-overlapping process entry) while placing the generated
** frames back into the caller's shared workspace.  Overlap safety is not
** decided from the initial buffer ranges: every output write is gated by
** the input frontier that has actually been copied into the converter's
** own bounded staging during this call.
*/

#ifdef HAVE_CONFIG_H
#include	"config.h"
#endif

#include	<stdlib.h>
#include	<string.h>

#include	"samplerate.h"
#include	"common.h"

struct SRC_COMPACT_STATE_tag
{
	SRC_STATE	*src ;			/* Underlying SINC converter (PROCESS mode). */

	int		converter_type ;
	int		channels ;
	long	stage_frames ;		/* Bounded per-batch capacity, in frames. */

	float	*proc ;				/* stage_frames * channels: src_process output. */
	float	*held ;				/* stage_frames * channels: blocked output. */
	long	held_frames ;		/* Valid frames queued in held[]. */

	int		ratio_set ;			/* A fixed session ratio has been seen. */
	double	fixed_ratio ;
} ;

/* Return the longest prefix of 'want' output frames starting at workspace
** frame 'dest' that may be written without touching the still-live input
** interval [live_lo, live_hi) (all coordinates are workspace frames).
**
** The intervals are half open.  A write may advance up to live_lo when the
** destination starts before the live range; a destination at or after
** live_hi is completely safe; a destination inside the live range is not
** writable at all.
*/
static long
compact_safe_prefix (long dest, long want, long live_lo, long live_hi)
{
	long	k ;

	if (want <= 0)
		return 0 ;

	if (live_lo >= live_hi)
		return want ;	/* No live input remains. */

	if (dest >= live_hi)
		return want ;	/* Destination starts after the live input. */

	if (dest >= live_lo)
		return 0 ;		/* Destination starts inside live input. */

	k = live_lo - dest ;
	return (k < want) ? k : want ;
} /* compact_safe_prefix */

static const char *
compact_status_string (int status)
{
	switch (status)
	{
		case SRC_COMPACT_OK :
			return "No error." ;
		case SRC_COMPACT_NEED_OUTPUT_SPACE :
			return "Output window would overwrite live input; retry with a non-overlapping window." ;
		case SRC_COMPACT_ERR_NULL_STATE :
			return "SRC_COMPACT_STATE pointer is NULL." ;
		case SRC_COMPACT_ERR_NULL_DATA :
			return "SRC_COMPACT_DATA pointer is NULL." ;
		case SRC_COMPACT_ERR_BAD_PTR :
			return "SRC_COMPACT_DATA workspace pointer is NULL." ;
		case SRC_COMPACT_ERR_BAD_OFFSET :
			return "Frame offset or count is negative." ;
		case SRC_COMPACT_ERR_WORKSPACE_RANGE :
			return "Input or output range extends outside the workspace." ;
		case SRC_COMPACT_ERR_BAD_RATIO :
			return "Ratio outside [0.5, 1] or changed within a fixed-ratio session." ;
		case SRC_COMPACT_ERR_BAD_CONVERTER :
			return "Only SRC_SINC_BEST_QUALITY, SRC_SINC_MEDIUM_QUALITY and SRC_SINC_FASTEST are supported." ;
		case SRC_COMPACT_ERR_BAD_CHANNELS :
			return "Channel count must be between 1 and 8." ;
		case SRC_COMPACT_ERR_BAD_STAGE :
			return "Stage capacity must be at least one frame." ;
		case SRC_COMPACT_ERR_ALLOC :
			return "Memory allocation failed." ;
		case SRC_COMPACT_ERR_PROCESS :
			return "Underlying SINC converter reported an error." ;
		case SRC_COMPACT_ERR_BAD_STATE :
			return "Compact handle is in an invalid state." ;
		default :
			break ;
	}

	return "Unknown compact stream status." ;
} /* compact_status_string */


SRC_COMPACT_STATE *
src_compact_new (int converter_type, int channels, long stage_frames, int *error)
{
	SRC_COMPACT_STATE *cs ;
	SRC_STATE *src ;
	int	src_error = SRC_ERR_NO_ERROR ;

	if (error != NULL)
		*error = SRC_COMPACT_OK ;

	if (converter_type != SRC_SINC_BEST_QUALITY &&
			converter_type != SRC_SINC_MEDIUM_QUALITY &&
			converter_type != SRC_SINC_FASTEST)
	{	if (error != NULL)
			*error = SRC_COMPACT_ERR_BAD_CONVERTER ;
		return NULL ;
		} ;

	if (channels < 1 || channels > 8)
	{	if (error != NULL)
			*error = SRC_COMPACT_ERR_BAD_CHANNELS ;
		return NULL ;
		} ;

	if (stage_frames < 1)
	{	if (error != NULL)
			*error = SRC_COMPACT_ERR_BAD_STAGE ;
		return NULL ;
		} ;

	src = src_new (converter_type, channels, &src_error) ;
	if (src == NULL)
	{	if (error != NULL)
			*error = SRC_COMPACT_ERR_PROCESS ;
		return NULL ;
		} ;

	cs = (SRC_COMPACT_STATE *) calloc (1, sizeof (SRC_COMPACT_STATE)) ;
	if (cs == NULL)
	{	src_delete (src) ;
		if (error != NULL)
			*error = SRC_COMPACT_ERR_ALLOC ;
		return NULL ;
		} ;

	cs->proc = (float *) malloc (sizeof (float) * (size_t) stage_frames * (size_t) channels) ;
	cs->held = (float *) malloc (sizeof (float) * (size_t) stage_frames * (size_t) channels) ;
	if (cs->proc == NULL || cs->held == NULL)
	{	free (cs->proc) ;
		free (cs->held) ;
		free (cs) ;
		src_delete (src) ;
		if (error != NULL)
			*error = SRC_COMPACT_ERR_ALLOC ;
		return NULL ;
		} ;

	cs->src = src ;
	cs->converter_type = converter_type ;
	cs->channels = channels ;
	cs->stage_frames = stage_frames ;
	cs->held_frames = 0 ;
	cs->ratio_set = 0 ;
	cs->fixed_ratio = 0.0 ;

	return cs ;
} /* src_compact_new */


SRC_COMPACT_STATE *
src_compact_delete (SRC_COMPACT_STATE *cs)
{
	if (cs != NULL)
	{	if (cs->src != NULL)
			src_delete (cs->src) ;
		free (cs->proc) ;
		free (cs->held) ;
		free (cs) ;
		} ;

	return NULL ;
} /* src_compact_delete */


int
src_compact_reset (SRC_COMPACT_STATE *cs)
{
	if (cs == NULL)
		return SRC_COMPACT_ERR_NULL_STATE ;

	if (cs->src == NULL)
		return SRC_COMPACT_ERR_BAD_STATE ;

	src_reset (cs->src) ;

	cs->held_frames = 0 ;
	cs->ratio_set = 0 ;
	cs->fixed_ratio = 0.0 ;

	return SRC_COMPACT_OK ;
} /* src_compact_reset */


const char *
src_compact_strerror (int status)
{
	return compact_status_string (status) ;
} /* src_compact_strerror */


int
src_compact_process (SRC_COMPACT_STATE *cs, SRC_COMPACT_DATA *d)
{
	int	ch ;
	long	delivered = 0 ;	/* Frames written to d->output_offset this call. */
	long	accepted = 0 ;	/* Frames accepted from d->input_offset this call. */
	long	in_pos = 0 ;	/* Frames of the presented segment already handed on. */

	if (cs == NULL)
		return SRC_COMPACT_ERR_NULL_STATE ;

	if (d == NULL)
		return SRC_COMPACT_ERR_NULL_DATA ;

	/* Always report well defined counts/status. */
	d->input_accepted = 0 ;
	d->output_delivered = 0 ;
	d->status = SRC_COMPACT_OK ;

	if (cs->src == NULL)
	{	d->status = SRC_COMPACT_ERR_BAD_STATE ;
		return d->status ;
		} ;

	ch = cs->channels ;

	if (d->workspace == NULL)
	{	d->status = SRC_COMPACT_ERR_BAD_PTR ;
		return d->status ;
		} ;

	if (d->workspace_frames < 0 || d->input_offset < 0 || d->input_frames < 0 ||
			d->output_offset < 0 || d->output_capacity < 0)
	{	d->status = SRC_COMPACT_ERR_BAD_OFFSET ;
		return d->status ;
		} ;

	/* Every frame range named by the caller must fit inside the workspace.
	** The subtraction form avoids signed overflow for plausible values.
	*/
	if (d->input_offset > d->workspace_frames ||
			d->input_frames > d->workspace_frames - d->input_offset ||
			d->output_offset > d->workspace_frames ||
			d->output_capacity > d->workspace_frames - d->output_offset)
	{	d->status = SRC_COMPACT_ERR_WORKSPACE_RANGE ;
		return d->status ;
		} ;

	/* The compact entry is restricted to fixed downsampling ratios.
	** Comparisons against NaN/inf are false where needed: NaN fails the
	** range test and +inf fails the upper bound.
	*/
	if (!(d->src_ratio >= 0.5 && d->src_ratio <= 1.0))
	{	d->status = SRC_COMPACT_ERR_BAD_RATIO ;
		return d->status ;
		} ;

	if (cs->ratio_set && d->src_ratio != cs->fixed_ratio)
	{	d->status = SRC_COMPACT_ERR_BAD_RATIO ;
		return d->status ;
		} ;

	/* Zero output capacity is an explicit no-op: no conversion, no
	** staging advance and no writes.
	*/
	if (d->output_capacity == 0)
	{	d->status = SRC_COMPACT_OK ;
		return SRC_COMPACT_OK ;
		} ;

	/* The session ratio is fixed from the first real call onwards. */
	if (!cs->ratio_set)
	{	cs->ratio_set = 1 ;
		cs->fixed_ratio = d->src_ratio ;
		} ;

	/*--------------------------------------------------------------------
	** Phase 1: deliver output that a previous overlap block parked in
	** cs->held.  This sound is already generated and only waits for a
	** safe destination window.
	*/
	if (cs->held_frames > 0)
	{	long	live_lo = d->input_offset ;
		long	live_hi = d->input_offset + d->input_frames ;

		while (cs->held_frames > 0 && delivered < d->output_capacity)
		{	long	want = MIN (cs->held_frames, d->output_capacity - delivered) ;
			long	dest = d->output_offset + delivered ;
			long	k = compact_safe_prefix (dest, want, live_lo, live_hi) ;

			if (k <= 0)
				break ;

			memcpy (d->workspace + (size_t) dest * (size_t) ch, cs->held,
					(size_t) k * (size_t) ch * sizeof (float)) ;

			delivered += k ;
			cs->held_frames -= k ;

			if (cs->held_frames > 0)
				memmove (cs->held, cs->held + (size_t) k * (size_t) ch,
						(size_t) cs->held_frames * (size_t) ch * sizeof (float)) ;
			} ;

		if (cs->held_frames > 0)
		{	/* The new window is still blocked (or too small).  Keep the
			** queued sound and report the frames already delivered.
			*/
			d->output_delivered = delivered ;
			d->status = SRC_COMPACT_NEED_OUTPUT_SPACE ;
			return SRC_COMPACT_NEED_OUTPUT_SPACE ;
			} ;
		} ;

	/*--------------------------------------------------------------------
	** Phase 2: drive the unchanged SINC state machine in bounded batches
	** with a private, non-overlapping output buffer, then place each
	** batch into the workspace only where it cannot clobber live input.
	*/
	while (delivered < d->output_capacity)
	{	SRC_DATA	sd ;
		long		ocap = MIN (cs->stage_frames, d->output_capacity - delivered) ;
		long		used, gen ;

		if (ocap <= 0)
			break ;

		memset (&sd, 0, sizeof (sd)) ;
		sd.data_in = d->workspace + (size_t) (d->input_offset + in_pos) * (size_t) ch ;
		sd.data_out = cs->proc ;
		sd.input_frames = d->input_frames - in_pos ;
		sd.output_frames = ocap ;
		sd.end_of_input = d->end_of_input ? SRC_TRUE : SRC_FALSE ;
		sd.src_ratio = d->src_ratio ;

		{	int	error = src_process (cs->src, &sd) ;
			if (error != SRC_ERR_NO_ERROR)
			{	d->input_accepted = accepted ;
				d->output_delivered = delivered ;
				d->status = SRC_COMPACT_ERR_PROCESS ;
				return SRC_COMPACT_ERR_PROCESS ;
				} ;
			} ;

		used = sd.input_frames_used ;
		gen = sd.output_frames_gen ;

		if (used < 0 || gen < 0 ||
				used > d->input_frames - in_pos || gen > ocap)
		{	d->input_accepted = accepted ;
			d->output_delivered = delivered ;
			d->status = SRC_COMPACT_ERR_PROCESS ;
			return SRC_COMPACT_ERR_PROCESS ;
			} ;

		in_pos += used ;
		accepted += used ;

		if (gen > 0)
		{	long	dest = d->output_offset + delivered ;
			long	live_lo = d->input_offset + accepted ;
			long	live_hi = d->input_offset + d->input_frames ;
			long	k = compact_safe_prefix (dest, gen, live_lo, live_hi) ;

			if (k > 0)
			{	/* These frames are safe: every destination frame lies
				** outside the range of input still in the workspace.
				*/
				memcpy (d->workspace + (size_t) dest * (size_t) ch, cs->proc,
						(size_t) k * (size_t) ch * sizeof (float)) ;
				delivered += k ;
				} ;

			if (k < gen)
			{	/* The tail of this batch would overwrite live input.
				** Park it in the bounded held queue and ask the caller
				** for a safe window on the next call.  Converter state
				** has already advanced and is preserved.
				*/
				long	rem = gen - k ;

				memcpy (cs->held, cs->proc + (size_t) k * (size_t) ch,
						(size_t) rem * (size_t) ch * sizeof (float)) ;
				cs->held_frames = rem ;

				d->input_accepted = accepted ;
				d->output_delivered = delivered ;
				d->status = SRC_COMPACT_NEED_OUTPUT_SPACE ;
				return SRC_COMPACT_NEED_OUTPUT_SPACE ;
				} ;
			} ;

		/* No progress on either side: the converter is waiting for more
		** input or has finished the end-of-input flush.
		*/
		if (used == 0 && gen == 0)
			break ;
		} ;

	d->input_accepted = accepted ;
	d->output_delivered = delivered ;
	d->status = SRC_COMPACT_OK ;

	return SRC_COMPACT_OK ;
} /* src_compact_process */
