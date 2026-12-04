/*
** Copyright (c) 2026, libsamplerate contributors.
** All rights reserved.
**
** This code is released under 2-clause BSD license. Please see the
** file at : https://github.com/libsndfile/libsamplerate/blob/master/COPYING
*/

#ifndef SRC_HALFBAND_H
#define SRC_HALFBAND_H

#include <stddef.h>

/*
** The decimation half-band filter is a symmetric 63 tap FIR indexed by
** d in [-31, 31]. h[0] == 0.5, h[d] == 0 for non zero even d and only the
** 16 positive odd offsets d = 1, 3, ..., 31 carry stored coefficients
** (h[-d] == h[d]).
*/

#define	SRC_HALFBAND_TAPS			63
#define	SRC_HALFBAND_EDGE			31
#define	SRC_HALFBAND_NCOEFF			16

/*
** At most this many most recent input frames must be retained per channel
** while waiting for the right side of the filter window to be supplied.
** The live span never exceeds the 62 frames in [2j-31, 2j+30].
*/

#define	SRC_HALFBAND_HIST_CAP		64

/*
** One streaming 2x half-band decimation stage. The structure is owned by
** the multi stage scheduler in src_decimate.c; audio history is kept in a
** separately allocated interleaved buffer (one buffer per stage).
*/

typedef struct
{
	float			*hist ;			/* HIST_CAP * channels retained frames */
	size_t			hist_frames ;	/* valid frames at the start of hist */
	size_t			hist_cap ;		/* allocated frame capacity per channel */
	unsigned long	next_index ;	/* index of the next frame supplied */
	unsigned long	out_count ;		/* output frames already generated */
	int				channels ;
	int				eof ;			/* end of input has been presented */
	int				drained ;		/* final output frame has been generated */
} SRC_HALFBAND_STATE ;

typedef struct
{
	const float		*in ;
	size_t			in_frames ;
	float			*out ;
	size_t			out_cap ;
	int				end_of_input ;
} SRC_HALFBAND_IO ;

typedef struct
{
	size_t			in_used ;
	size_t			out_gen ;
	int				drained ;
} SRC_HALFBAND_RESULT ;

/* The 16 coefficients for positive odd d, smallest d first. */
const float *src_halfband_coeffs (void) ;

int src_halfband_init (SRC_HALFBAND_STATE *st, int channels) ;
void src_halfband_reset (SRC_HALFBAND_STATE *st) ;
void src_halfband_close (SRC_HALFBAND_STATE *st) ;

/*
** Push one chunk through a single stage. Every presented frame is either
** used immediately or retained in the history buffer, so io->in_frames is
** always fully absorbed on success. end_of_input may only be signalled once
** all frames of the stage's input stream are included in the call.
*/

int src_halfband_process (SRC_HALFBAND_STATE *st, const SRC_HALFBAND_IO *io,
				SRC_HALFBAND_RESULT *result) ;

#endif	/* SRC_HALFBAND_H */
