/*
** Copyright (c) 2002-2016, Erik de Castro Lopo <erikd@mega-nerd.com>
** All rights reserved.
**
** This code is released under 2-clause BSD license. Please see the
** file at : https://github.com/libsndfile/libsamplerate/blob/master/COPYING
*/

/*
** API documentation is available here:
**     http://libsndfile.github.io/libsamplerate/api.html
*/

#ifndef SAMPLERATE_H
#define SAMPLERATE_H

#ifdef __cplusplus
extern "C" {
#endif	/* __cplusplus */


/* Opaque data type SRC_STATE. */
typedef struct SRC_STATE_tag SRC_STATE ;

/* SRC_DATA is used to pass data to src_simple() and src_process(). */
typedef struct
{	const float	*data_in ;
	float	*data_out ;

	long	input_frames, output_frames ;
	long	input_frames_used, output_frames_gen ;

	int		end_of_input ;

	double	src_ratio ;
} SRC_DATA ;

/*
** User supplied callback function type for use with src_callback_new()
** and src_callback_read(). First parameter is the same pointer that was
** passed into src_callback_new(). Second parameter is pointer to a
** pointer. The user supplied callback function must modify *data to
** point to the start of the user supplied float array. The user supplied
** function must return the number of frames that **data points to.
*/

typedef long (*src_callback_t) (void *cb_data, float **data) ;

/*
**	Standard initialisation function : return an anonymous pointer to the
**	internal state of the converter. Choose a converter from the enums below.
**	Error returned in *error.
*/

SRC_STATE* src_new (int converter_type, int channels, int *error) ;

/*
** Clone a handle : return an anonymous pointer to a new converter
** containing the same internal state as orig. Error returned in *error.
*/
SRC_STATE* src_clone (SRC_STATE* orig, int *error) ;

/*
**	Initilisation for callback based API : return an anonymous pointer to the
**	internal state of the converter. Choose a converter from the enums below.
**	The cb_data pointer can point to any data or be set to NULL. Whatever the
**	value, when processing, user supplied function "func" gets called with
**	cb_data as first parameter.
*/

SRC_STATE* src_callback_new (src_callback_t func, int converter_type, int channels,
				int *error, void* cb_data) ;

/*
**	Cleanup all internal allocations.
**	Always returns NULL.
*/

SRC_STATE* src_delete (SRC_STATE *state) ;

/*
**	Standard processing function.
**	Returns non zero on error.
*/

int src_process (SRC_STATE *state, SRC_DATA *data) ;

/*
**	Callback based processing function. Read up to frames worth of data from
**	the converter int *data and return frames read or -1 on error.
*/
long src_callback_read (SRC_STATE *state, double src_ratio, long frames, float *data) ;

/*
**	Simple interface for performing a single conversion from input buffer to
**	output buffer at a fixed conversion ratio.
**	Simple interface does not require initialisation as it can only operate on
**	a single buffer worth of audio.
*/

int src_simple (SRC_DATA *data, int converter_type, int channels) ;

/*
** This library contains a number of different sample rate converters,
** numbered 0 through N.
**
** Return a string giving either a name or a more full description of each
** sample rate converter or NULL if no sample rate converter exists for
** the given value. The converters are sequentially numbered from 0 to N.
*/

const char *src_get_name (int converter_type) ;
const char *src_get_description (int converter_type) ;
const char *src_get_version (void) ;

/*
**	Set a new SRC ratio. This allows step responses
**	in the conversion ratio.
**	Returns non zero on error.
*/

int src_set_ratio (SRC_STATE *state, double new_ratio) ;

/*
**	Get the current channel count.
**	Returns negative on error, positive channel count otherwise
*/

int src_get_channels (SRC_STATE *state) ;

/*
**	Reset the internal SRC state.
**	Does not modify the quality settings.
**	Does not free any memory allocations.
**	Returns non zero on error.
*/

int src_reset (SRC_STATE *state) ;

/*
** Return TRUE if ratio is a valid conversion ratio, FALSE
** otherwise.
*/

int src_is_valid_ratio (double ratio) ;

/*
**	Return an error number.
*/

int src_error (SRC_STATE *state) ;

/*
**	Convert the error number into a string.
*/
const char* src_strerror (int error) ;

/*
** The following enums can be used to set the interpolator type
** using the function src_set_converter().
*/

enum
{
	SRC_SINC_BEST_QUALITY		= 0,
	SRC_SINC_MEDIUM_QUALITY		= 1,
	SRC_SINC_FASTEST			= 2,
	SRC_ZERO_ORDER_HOLD			= 3,
	SRC_LINEAR					= 4,
} ;

/*
** Extra helper functions for converting from short to float and
** back again.
*/

void src_short_to_float_array (const short *in, float *out, int len) ;
void src_float_to_short_array (const float *in, short *out, int len) ;

void src_int_to_float_array (const int *in, float *out, int len) ;
void src_float_to_int_array (const float *in, int *out, int len) ;

/*==========================================================================
** Forward in-place compacting stream entry (explicitly opt-in).
**
** The regular src_process() entry never allows its input and output
** arrays to overlap and rejects such a call with SRC_ERR_DATA_OVERLAP.
** The compact entry below is a separate, explicitly selected way of
** running a downsampling SINC stream inside one caller-owned workspace:
** both the input segment and the output slot are described by frame
** offsets and frame capacities into the SAME interleaved float array.
** The output slot is allowed to start at the input start or earlier.
**
** Scope (enforced by the compact entry):
**   - converter_type is one of SRC_SINC_BEST_QUALITY,
**     SRC_SINC_MEDIUM_QUALITY or SRC_SINC_FASTEST ;
**   - channels is between 1 and 8 ;
**   - src_ratio is a fixed ratio in [0.5, 1] (downsampling by at most
**     a factor of two).  The same ratio must be supplied on every call
**     of a session; src_compact_reset() starts a fresh session.
**
** The sound produced is exactly the stream that the ordinary,
** non-overlapping src_process() conversion would generate for the same
** frames in the same order.  The compact handle owns bounded, reusable
** staging: the SINC filter work buffer (sized from the converter, the
** channel count and the filter window) plus two batch buffers of
** stage_frames frames each given to src_compact_new().  Its memory use
** never grows with the number of frames submitted over the life of the
** handle.
**
** A call reports, in SRC_COMPACT_DATA.input_accepted, how many frames
** were copied from the presented input segment into the instance
** staging (and therefore need not be submitted again) and, in
** output_delivered, how many output frames were actually written into
** the output slot.  Frames already accepted are dead in the workspace
** and may be overwritten; the caller must advance the input offset by
** input_accepted before presenting the retained remainder again.
**
** Before returning, the entry only writes the output frames that were
** actually generated and only overwrites workspace frames whose input
** has already been accepted.  If the current output layout cannot be
** extended without clobbering input that is still live, the call
** returns SRC_COMPACT_NEED_OUTPUT_SPACE: converter progress and any
** undelivered sound are preserved in the handle.  The next call may
** use a non-overlapping output window and the retained sound is
** delivered first.
**
** A zero output capacity is a no-op (counts are zero, no state is
** advanced and nothing is written).  Illegal parameters, a ratio
** outside [0.5, 1] or an offset/capacity range that leaves the
** workspace are rejected before any write or state advance.
*/

typedef struct SRC_COMPACT_STATE_tag SRC_COMPACT_STATE ;

/* Status / error codes returned by src_compact_process() and stored in
** SRC_COMPACT_DATA.status.  Non-negative values are outcomes (the call
** is always well formed); negative values are hard parameter or
** internal errors and leave the session state unchanged where noted.
*/
enum
{
	SRC_COMPACT_OK					= 0,
	SRC_COMPACT_NEED_OUTPUT_SPACE	= 1,

	SRC_COMPACT_ERR_NULL_STATE		= -1,
	SRC_COMPACT_ERR_NULL_DATA		= -2,
	SRC_COMPACT_ERR_BAD_PTR			= -3,
	SRC_COMPACT_ERR_BAD_OFFSET		= -4,
	SRC_COMPACT_ERR_WORKSPACE_RANGE	= -5,
	SRC_COMPACT_ERR_BAD_RATIO		= -6,
	SRC_COMPACT_ERR_BAD_CONVERTER	= -7,
	SRC_COMPACT_ERR_BAD_CHANNELS	= -8,
	SRC_COMPACT_ERR_BAD_STAGE		= -9,
	SRC_COMPACT_ERR_ALLOC			= -10,
	SRC_COMPACT_ERR_PROCESS			= -11,
	SRC_COMPACT_ERR_BAD_STATE		= -12,
} ;

typedef struct
{
	/* Shared interleaved workspace (channels floats per frame). */
	float	*workspace ;
	long	workspace_frames ;	/* Total frame capacity of workspace. */

	/* Current input segment inside the workspace. */
	long	input_offset ;		/* Frame offset of the segment start. */
	long	input_frames ;		/* Frames currently valid at input_offset. */

	/* Output slot inside the same workspace.  output_offset may be
	** equal to or smaller than input_offset. */
	long	output_offset ;		/* Frame offset where output starts. */
	long	output_capacity ;	/* Maximum frames writable at output_offset. */

	/* Fixed conversion ratio in [0.5, 1] and the final-segment flag. */
	double	src_ratio ;
	int		end_of_input ;

	/* Results filled by src_compact_process(). */
	long	input_accepted ;	/* Frames accepted from input_offset this call. */
	long	output_delivered ;	/* Frames written at output_offset this call. */
	int		status ;			/* One of the SRC_COMPACT_* codes. */
} SRC_COMPACT_DATA ;

/*
** Create a compact in-place stream handle.  converter_type must be one
** of the three SINC modes, channels in [1, 8] and stage_frames >= 1
** bounds the reusable per-batch staging (in frames).  Error is written
** to *error when non-NULL; returns NULL on failure.
*/
SRC_COMPACT_STATE *src_compact_new (int converter_type, int channels,
					long stage_frames, int *error) ;

/*
** Destroy a compact handle and all of its bounded staging.  Always
** returns NULL.
*/
SRC_COMPACT_STATE *src_compact_delete (SRC_COMPACT_STATE *cs) ;

/*
** Reset a compact handle to a clean state for another recording:
** clears the converter history, the fixed ratio and any output held
** back by a space shortage.  All allocated staging is retained.
** Returns SRC_COMPACT_OK or SRC_COMPACT_ERR_NULL_STATE.
*/
int src_compact_reset (SRC_COMPACT_STATE *cs) ;

/*
** Run one compact stream step.  Returns the same code that is stored
** in data->status: SRC_COMPACT_OK, the recoverable
** SRC_COMPACT_NEED_OUTPUT_SPACE, or a negative SRC_COMPACT_ERR_*.
*/
int src_compact_process (SRC_COMPACT_STATE *cs, SRC_COMPACT_DATA *data) ;

/*
** Translate a SRC_COMPACT_* status code into a human readable string.
*/
const char *src_compact_strerror (int status) ;


#ifdef __cplusplus
}		/* extern "C" */
#endif	/* __cplusplus */

#endif	/* SAMPLERATE_H */

