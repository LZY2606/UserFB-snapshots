/*
** Regression for the explicit forward in-place compaction entry point
** (src_process_compact). A non-overlapping conversion produced by the real
** libsamplerate src_process() streaming API is used as the reference for every
** overlapping, retried and reused-workspace scenario.
**
** Content assertions live in TASK_CHECK; the test runner main() is supplied
** by task_review/driver.c through the review wrapper.
*/

#include "samplerate.h"
#include "src/common.h"
#include "task_review/check.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#define	EDGE_GUARD			4
#define	SENTINEL(frame)		(777.0f + (float) (frame))

static void
fill_signal (float *buf, long start_frame, long frames, int channels, unsigned seed)
{
	long f ;
	int c ;

	for (f = 0 ; f < frames ; f++)
		for (c = 0 ; c < channels ; c++)
			buf [f * channels + c] =
				0.5f * sinf ((start_frame + f) * 0.07f + c * 1.3f + seed * 0.37f)
				+ 0.25f * sinf ((start_frame + f) * 0.013f + c * 2.1f + seed) ;
} /* fill_signal */

static int
frames_close (const float *got, const float *ref, long frames, int channels)
{
	long i ;

	for (i = 0 ; i < frames * channels ; i++)
	{	float tol = 1e-6f * (1.0f + fabsf (ref [i])) ;
		if (fabsf (got [i] - ref [i]) > tol)
			return 0 ;
		} ;

	return 1 ;
} /* frames_close */

static void
paint_sentinels (float *ws, long work_frames)
{
	long i ;

	for (i = 0 ; i < work_frames ; i++)
		ws [i] = SENTINEL (i) ;
} /* paint_sentinels */

static int
edge_sentinels_intact (const float *ws, long work_frames)
{
	long i ;

	for (i = 0 ; i < EDGE_GUARD ; i++)
		if (ws [i] != SENTINEL (i) || ws [work_frames - 1 - i] != SENTINEL (work_frames - 1 - i))
			return 0 ;

	return 1 ;
} /* edge_sentinels_intact */

/* Non-overlapping reference built from the ordinary streaming entry point. */
static long
reference_convert (int converter, int channels, double ratio,
			const float *input, long input_frames, float *output, long output_cap)
{
	SRC_STATE *state ;
	SRC_DATA data ;
	long blocks [] = { 5, 37, 100, 3, 64 } ;
	int block_index = 0 ;
	long cur_in = 0, cur_out = 0 ;
	int error ;
	static float input_dummy [1] ;

	state = src_new (converter, channels, &error) ;
	if (state == NULL)
		return -1 ;

	while (1)
	{	long block = blocks [block_index++ % (int) (sizeof (blocks) / sizeof (blocks [0]))] ;
		long offer = (cur_in < input_frames) ?
			((input_frames - cur_in < block) ? input_frames - cur_in : block) : 0 ;

		memset (&data, 0, sizeof (data)) ;
		/* A private dummy keeps the exhausted-input pointer out of the
		** output array's address range (same trick as src_callback_read). */
		data.data_in = offer > 0 ? input + cur_in * channels : input_dummy ;
		data.input_frames = offer ;
		data.data_out = output + cur_out * channels ;
		data.output_frames = output_cap - cur_out ;
		data.end_of_input = (cur_in >= input_frames) ? 1 : 0 ;
		data.src_ratio = ratio ;

		if (src_process (state, &data) != 0)
		{	src_delete (state) ;
			return -1 ;
			} ;

		cur_in += data.input_frames_used ;
		cur_out += data.output_frames_gen ;

		if (data.end_of_input && data.output_frames_gen == 0)
			break ;
		} ;

	src_delete (state) ;
	return cur_out ;
} /* reference_convert */

/*
** Drive one compact call and, when asked, verify the frames that were not
** accepted still match the source and that the workspace edge sentinels are
** untouched. Returns the src_process_compact() status.
*/
static int
compact_step (SRC_STATE *state, SRC_COMPACT *cm, const float *source,
		long source_offset, long offered, int check_retained)
{
	long used, i ;
	int rc ;

	rc = src_process_compact (state, cm) ;
	used = cm->input_frames_used ;

	if (check_retained && used < offered)
	{	const float *kept_ws = cm->work_area + (cm->input_frame + used) * state->channels ;
		const float *kept_src = source + (source_offset + used) * state->channels ;
		long kept = offered - used ;

		for (i = 0 ; i < kept * state->channels ; i++)
			if (kept_ws [i] != kept_src [i])
				return -1 ;
		} ;

	return rc ;
} /* compact_step */

/*===========================================================================
** normal group
*/

/* Same-start overlap into a large workspace, one recording per call chain. */
static int
run_normal_same_start (void)
{
	int converters [] = { SRC_SINC_FASTEST, SRC_SINC_MEDIUM_QUALITY, SRC_SINC_BEST_QUALITY } ;
	int channel_list [] = { 1, 2, 8 } ;
	double ratios [] = { 0.5, 0.75, 1.0 } ;
	int ci, hi, ri ;

	for (ci = 0 ; ci < 3 ; ci++)
	for (hi = 0 ; hi < 3 ; hi++)
	for (ri = 0 ; ri < 3 ; ri++)
	{
		int converter = converters [ci], channels = channel_list [hi] ;
		double ratio = ratios [ri] ;
		long input_frames = 256 ;
		long work_frames = input_frames * 2 + 64 ;
		long in_off = 2 * EDGE_GUARD ;
		long ref_cap = (long) (input_frames * ratio) + 64 ;
		float *source = malloc ((size_t) input_frames * channels * sizeof (float)) ;
		float *reference = malloc ((size_t) ref_cap * channels * sizeof (float)) ;
		float *ws = malloc ((size_t) work_frames * channels * sizeof (float)) ;
		SRC_STATE *state ;
		SRC_COMPACT cm ;
		long total, rc ;
		int error ;

		TASK_CHECK (source != NULL && reference != NULL && ws != NULL) ;
		fill_signal (source, 0, input_frames, channels, (unsigned) (ci + 1)) ;
		total = reference_convert (converter, channels, ratio, source, input_frames, reference, ref_cap) ;
		TASK_CHECK (total > 0) ;

		paint_sentinels (ws, work_frames * channels) ;
		memcpy (ws + in_off * channels, source,
				(size_t) input_frames * channels * sizeof (float)) ;

		state = src_new (converter, channels, &error) ;
		TASK_CHECK (state != NULL) ;

		memset (&cm, 0, sizeof (cm)) ;
		cm.work_area = ws ;
		cm.work_frames = work_frames ;
		cm.input_frame = in_off ;
		cm.input_frames = input_frames ;
		cm.output_frame = in_off ;
		cm.output_frames = total + 16 ;
		cm.end_of_input = 1 ;
		cm.src_ratio = ratio ;

		rc = compact_step (state, &cm, source, 0, input_frames, 1) ;
		TASK_CHECK (rc == 0) ;
		TASK_CHECK (cm.input_frames_used == input_frames) ;
		TASK_CHECK (cm.output_frames_gen == total) ;
		TASK_CHECK (frames_close (ws + in_off * channels, reference, total, channels)) ;
		TASK_CHECK (edge_sentinels_intact (ws, work_frames * channels)) ;

		/* Finished recording: further reads stay empty without extra output. */
		memset (&cm, 0, sizeof (cm)) ;
		cm.work_area = ws ;
		cm.work_frames = work_frames ;
		cm.input_frame = in_off ;
		cm.input_frames = 0 ;
		cm.output_frame = in_off ;
		cm.output_frames = 12 ;
		cm.end_of_input = 1 ;
		cm.src_ratio = ratio ;
		TASK_CHECK (src_process_compact (state, &cm) == 0) ;
		TASK_CHECK (cm.input_frames_used == 0 && cm.output_frames_gen == 0) ;
		TASK_CHECK (edge_sentinels_intact (ws, work_frames * channels)) ;

		src_delete (state) ;
		free (source) ;
		free (reference) ;
		free (ws) ;
		} ;

	return 0 ;
} /* run_normal_same_start */

/* Output starts before the input: different-origin partial overlap. */
static int
run_normal_partial_overlap (void)
{
	int channels = 3 ;
	double ratio = 0.6 ;
	int converter = SRC_SINC_FASTEST ;
	long input_frames = 320 ;
	long work_frames = input_frames * 2 + 64 ;
	long in_off = 3 * EDGE_GUARD ;
	long out_off = in_off - EDGE_GUARD ;
	long ref_cap = (long) (input_frames * ratio) + 64 ;
	float *source = malloc ((size_t) input_frames * channels * sizeof (float)) ;
	float *reference = malloc ((size_t) ref_cap * channels * sizeof (float)) ;
	float *ws = malloc ((size_t) work_frames * channels * sizeof (float)) ;
	SRC_STATE *state ;
	SRC_COMPACT cm ;
	long total, fed = 0, delivered = 0 ;
	long out_base, split_at = -1 ;
	int error ;

	TASK_CHECK (source != NULL && reference != NULL && ws != NULL) ;
	fill_signal (source, 0, input_frames, channels, 11) ;
	total = reference_convert (converter, channels, ratio, source, input_frames, reference, ref_cap) ;
	TASK_CHECK (total > 0) ;

	paint_sentinels (ws, work_frames * channels) ;
	memcpy (ws + in_off * channels, source,
			(size_t) input_frames * channels * sizeof (float)) ;

	state = src_new (converter, channels, &error) ;
	TASK_CHECK (state != NULL) ;

	out_base = out_off ;

	while (1)
	{	long offer = (input_frames - fed < 48) ? input_frames - fed : 48 ;
		int rc ;

		memset (&cm, 0, sizeof (cm)) ;
		cm.work_area = ws ;
		cm.work_frames = work_frames ;
		cm.input_frame = in_off + fed ;
		cm.input_frames = offer ;
		cm.output_frame = out_base + delivered ;
		cm.output_frames = 24 ;
		cm.end_of_input = (fed + offer >= input_frames) ? 1 : 0 ;
		cm.src_ratio = ratio ;

		rc = compact_step (state, &cm, source, fed, offer, 1) ;
		TASK_CHECK (rc == 0 || rc == SRC_ERR_COMPACT_SPACE) ;
		TASK_CHECK (edge_sentinels_intact (ws, work_frames * channels)) ;

		if (rc == SRC_ERR_COMPACT_SPACE)
		{
			/* Account for anything accepted/delivered, remember where the
			** original window ends, then move the undelivered stream to a
			** clean, non-overlapping window and re-offer only the remainder. */
			fed += cm.input_frames_used ;
			delivered += cm.output_frames_gen ;
			split_at = delivered ;
			out_base = in_off + input_frames + EDGE_GUARD - split_at ;
			continue ;
			} ;

		fed += cm.input_frames_used ;
		delivered += cm.output_frames_gen ;

		if (cm.end_of_input && cm.output_frames_gen == 0 && cm.input_frames_used == 0)
			break ;
		} ;

	TASK_CHECK (fed == input_frames) ;
	TASK_CHECK (delivered == total) ;

	if (split_at < 0)
	{	TASK_CHECK (frames_close (ws + out_off * channels, reference, total, channels)) ;
		}
	else
	{	TASK_CHECK (frames_close (ws + out_off * channels, reference, split_at, channels)) ;
		TASK_CHECK (frames_close (ws + (out_base + split_at) * channels,
					reference + split_at * channels, total - split_at, channels)) ;
		} ;
	TASK_CHECK (edge_sentinels_intact (ws, work_frames * channels)) ;

	src_delete (state) ;
	free (source) ;
	free (reference) ;
	free (ws) ;
	return 0 ;
} /* run_normal_partial_overlap */

/*
** A small workspace reused for every chunk: each input block and each output
** block occupy the same window, and delivered frames are drained out by the
** caller between calls. Contrasts with the large one-shot workspace above.
*/
static int
run_normal_small_reused (void)
{
	int converter = SRC_SINC_MEDIUM_QUALITY ;
	int channels = 2 ;
	double ratio = 0.5 ;
	long input_frames = 420 ;
	long work_frames = 96 ;
	long in_off = 2 * EDGE_GUARD ;
	long slot = 12 ;
	long block = 24 ;
	long ref_cap = (long) (input_frames * ratio) + 64 ;
	float *source = malloc ((size_t) input_frames * channels * sizeof (float)) ;
	float *reference = malloc ((size_t) ref_cap * channels * sizeof (float)) ;
	float *host = malloc ((size_t) ref_cap * channels * sizeof (float)) ;
	float *ws = malloc ((size_t) work_frames * channels * sizeof (float)) ;
	SRC_STATE *state ;
	long total, fed = 0, delivered = 0 ;
	int error ;

	TASK_CHECK (source != NULL && reference != NULL && host != NULL && ws != NULL) ;
	fill_signal (source, 0, input_frames, channels, 17) ;
	total = reference_convert (converter, channels, ratio, source, input_frames, reference, ref_cap) ;
	TASK_CHECK (total > 0) ;

	state = src_new (converter, channels, &error) ;
	TASK_CHECK (state != NULL) ;

	while (fed < input_frames || delivered < total)
	{
		long offer = (input_frames - fed < block) ? input_frames - fed : block ;
		SRC_COMPACT cm ;
		int rc ;

		paint_sentinels (ws, work_frames * channels) ;
		memcpy (ws + in_off * channels, source + fed * channels,
				(size_t) offer * channels * sizeof (float)) ;

		memset (&cm, 0, sizeof (cm)) ;
		cm.work_area = ws ;
		cm.work_frames = work_frames ;
		cm.input_frame = in_off ;
		cm.input_frames = offer ;
		cm.output_frame = in_off ;
		cm.output_frames = slot ;
		cm.end_of_input = (fed + offer >= input_frames) ? 1 : 0 ;
		cm.src_ratio = ratio ;

		rc = compact_step (state, &cm, source, fed, offer, 1) ;
		TASK_CHECK (rc == 0) ;
		TASK_CHECK (edge_sentinels_intact (ws, work_frames * channels)) ;

		if (cm.output_frames_gen > 0)
		{	memcpy (host + delivered * channels, ws + in_off * channels,
					(size_t) cm.output_frames_gen * channels * sizeof (float)) ;
			delivered += cm.output_frames_gen ;
			} ;

		if (cm.input_frames_used == 0 && cm.output_frames_gen == 0 && cm.end_of_input)
			break ;

		fed += cm.input_frames_used ;
		} ;

	TASK_CHECK (fed == input_frames) ;
	TASK_CHECK (delivered == total) ;
	TASK_CHECK (frames_close (host, reference, total, channels)) ;

	src_delete (state) ;
	free (source) ;
	free (reference) ;
	free (host) ;
	free (ws) ;
	return 0 ;
} /* run_normal_small_reused */

/*===========================================================================
** boundary group
*/

static int
run_boundary_rejections (void)
{
	int converter = SRC_SINC_FASTEST ;
	int channels = 2 ;
	long work_frames = 256 ;
	float *ws = malloc ((size_t) work_frames * channels * sizeof (float)) ;
	SRC_STATE *state, *state9 ;
	SRC_COMPACT cm ;
	int error ;

	TASK_CHECK (ws != NULL) ;
	paint_sentinels (ws, work_frames * channels) ;
	state = src_new (converter, channels, &error) ;
	TASK_CHECK (state != NULL) ;

	/* Zero output capacity: no action, no write, no advancement. */
	memset (&cm, 0, sizeof (cm)) ;
	cm.work_area = ws ;
	cm.work_frames = work_frames ;
	cm.input_frame = 16 ;
	cm.input_frames = 64 ;
	cm.output_frame = 16 ;
	cm.output_frames = 0 ;
	cm.src_ratio = 0.5 ;
	TASK_CHECK (src_process_compact (state, &cm) == 0) ;
	TASK_CHECK (cm.input_frames_used == 0 && cm.output_frames_gen == 0) ;
	TASK_CHECK (edge_sentinels_intact (ws, work_frames * channels)) ;

	/* Ratio outside [0.5, 1]. */
	cm.output_frames = 8 ;
	cm.src_ratio = 0.49 ;
	TASK_CHECK (src_process_compact (state, &cm) == SRC_ERR_BAD_SRC_RATIO) ;
	cm.src_ratio = 1.01 ;
	TASK_CHECK (src_process_compact (state, &cm) == SRC_ERR_BAD_SRC_RATIO) ;
	cm.src_ratio = 0.5 ;

	/* Ranges exceeding the work area are rejected before writing. */
	cm.input_frame = work_frames - 4 ;
	cm.input_frames = 16 ;
	TASK_CHECK (src_process_compact (state, &cm) == SRC_ERR_BAD_DATA) ;
	cm.input_frame = 16 ;
	cm.input_frames = 64 ;
	cm.output_frame = work_frames - 2 ;
	cm.output_frames = 8 ;
	TASK_CHECK (src_process_compact (state, &cm) == SRC_ERR_BAD_DATA) ;
	cm.output_frame = 16 ;
	cm.output_frames = 8 ;

	/* Negative geometry. */
	cm.input_frame = -1 ;
	TASK_CHECK (src_process_compact (state, &cm) == SRC_ERR_BAD_DATA) ;
	cm.input_frame = 16 ;

	/* More than eight channels rejected at the compact entry itself. */
	state9 = src_new (converter, 9, &error) ;
	TASK_CHECK (state9 != NULL) ;
	TASK_CHECK (src_process_compact (state9, &cm) == SRC_ERR_BAD_CHANNEL_COUNT) ;
	src_delete (state9) ;

	TASK_CHECK (edge_sentinels_intact (ws, work_frames * channels)) ;
	src_delete (state) ;
	free (ws) ;
	return 0 ;
} /* run_boundary_rejections */

/* Forced recoverable space shortage, then a non-overlapping resume. */
static int
run_boundary_space_resume (void)
{
	int converter = SRC_SINC_FASTEST ;
	int channels = 2 ;
	double ratio = 0.5 ;
	long input_frames = 300 ;
	long work_frames = 768 ;
	long in_off = 2 * EDGE_GUARD ;
	long bad_out = in_off + 200 ;
	long resume_out ;
	long ref_cap = (long) (input_frames * ratio) + 64 ;
	float *source = malloc ((size_t) input_frames * channels * sizeof (float)) ;
	float *reference = malloc ((size_t) ref_cap * channels * sizeof (float)) ;
	float *ws = malloc ((size_t) work_frames * channels * sizeof (float)) ;
	SRC_STATE *state ;
	SRC_COMPACT cm ;
	long total, fed, delivered, rc ;
	int error ;

	TASK_CHECK (source != NULL && reference != NULL && ws != NULL) ;
	fill_signal (source, 0, input_frames, channels, 23) ;
	total = reference_convert (converter, channels, ratio, source, input_frames, reference, ref_cap) ;
	TASK_CHECK (total > 0) ;

	paint_sentinels (ws, work_frames * channels) ;
	memcpy (ws + in_off * channels, source,
			(size_t) input_frames * channels * sizeof (float)) ;

	state = src_new (converter, channels, &error) ;
	TASK_CHECK (state != NULL) ;

	memset (&cm, 0, sizeof (cm)) ;
	cm.work_area = ws ;
	cm.work_frames = work_frames ;
	cm.input_frame = in_off ;
	cm.input_frames = input_frames ;
	cm.output_frame = bad_out ;
	cm.output_frames = 16 ;
	cm.end_of_input = 1 ;
	cm.src_ratio = ratio ;

	rc = src_process_compact (state, &cm) ;
	TASK_CHECK (rc == SRC_ERR_COMPACT_SPACE) ;
	TASK_CHECK (cm.input_frames_used > 0 && cm.input_frames_used < input_frames) ;
	TASK_CHECK (cm.output_frames_gen == 0) ;

	/* Every unaccepted frame must still hold its original content. */
	TASK_CHECK (frames_close (ws + (in_off + cm.input_frames_used) * channels,
				source + cm.input_frames_used * channels,
				input_frames - cm.input_frames_used, channels)) ;
	TASK_CHECK (edge_sentinels_intact (ws, work_frames * channels)) ;

	fed = cm.input_frames_used ;
	delivered = 0 ;
	resume_out = in_off + input_frames + EDGE_GUARD ;

	while (1)
	{
		memset (&cm, 0, sizeof (cm)) ;
		cm.work_area = ws ;
		cm.work_frames = work_frames ;
		cm.input_frame = in_off + fed ;
		cm.input_frames = input_frames - fed ;
		cm.output_frame = resume_out + delivered ;
		cm.output_frames = total - delivered + 16 ;
		cm.end_of_input = 1 ;
		cm.src_ratio = ratio ;

		rc = compact_step (state, &cm, source, fed, input_frames - fed, 1) ;
		TASK_CHECK (rc == 0) ;
		fed += cm.input_frames_used ;
		delivered += cm.output_frames_gen ;
		if (cm.end_of_input && cm.output_frames_gen == 0)
			break ;
		} ;

	TASK_CHECK (fed == input_frames) ;
	TASK_CHECK (delivered == total) ;
	TASK_CHECK (frames_close (ws + resume_out * channels, reference, total, channels)) ;
	TASK_CHECK (edge_sentinels_intact (ws, work_frames * channels)) ;

	src_delete (state) ;
	free (source) ;
	free (reference) ;
	free (ws) ;
	return 0 ;
} /* run_boundary_space_resume */

/* Tail delivery through deliberately tiny output slots. */
static int
run_boundary_tail_small_slot (void)
{
	int converter = SRC_SINC_BEST_QUALITY ;
	int channels = 1 ;
	double ratio = 0.5 ;
	long input_frames = 173 ;
	long work_frames = input_frames * 2 + 64 ;
	long in_off = 2 * EDGE_GUARD ;
	long ref_cap = (long) (input_frames * ratio) + 64 ;
	float *source = malloc ((size_t) input_frames * channels * sizeof (float)) ;
	float *reference = malloc ((size_t) ref_cap * channels * sizeof (float)) ;
	float *ws = malloc ((size_t) work_frames * channels * sizeof (float)) ;
	SRC_STATE *state ;
	long total, fed = 0, delivered = 0, calls = 0 ;
	int error ;

	TASK_CHECK (source != NULL && reference != NULL && ws != NULL) ;
	fill_signal (source, 0, input_frames, channels, 29) ;
	total = reference_convert (converter, channels, ratio, source, input_frames, reference, ref_cap) ;
	TASK_CHECK (total > 0) ;

	paint_sentinels (ws, work_frames * channels) ;
	memcpy (ws + in_off * channels, source,
			(size_t) input_frames * channels * sizeof (float)) ;

	state = src_new (converter, channels, &error) ;
	TASK_CHECK (state != NULL) ;

	while (1)
	{
		SRC_COMPACT cm ;
		int rc ;

		memset (&cm, 0, sizeof (cm)) ;
		cm.work_area = ws ;
		cm.work_frames = work_frames ;
		cm.input_frame = in_off + fed ;
		cm.input_frames = input_frames - fed ;
		cm.output_frame = in_off + delivered ;
		cm.output_frames = 1 + (calls % 3) ;	/* Slots of 1, 2 or 3 frames. */
		cm.end_of_input = 1 ;
		cm.src_ratio = ratio ;

		rc = compact_step (state, &cm, source, fed, input_frames - fed, 1) ;
		TASK_CHECK (rc == 0) ;
		TASK_CHECK (cm.output_frames_gen <= cm.output_frames) ;
		TASK_CHECK (edge_sentinels_intact (ws, work_frames * channels)) ;

		fed += cm.input_frames_used ;
		delivered += cm.output_frames_gen ;
		calls++ ;

		if (cm.end_of_input && cm.output_frames_gen == 0)
			break ;
		TASK_CHECK (calls < 10000) ;
		} ;

	TASK_CHECK (calls > total / 3) ;	/* The tiny slots really forced batching. */
	TASK_CHECK (fed == input_frames) ;
	TASK_CHECK (delivered == total) ;
	TASK_CHECK (frames_close (ws + in_off * channels, reference, total, channels)) ;

	src_delete (state) ;
	free (source) ;
	free (reference) ;
	free (ws) ;
	return 0 ;
} /* run_boundary_tail_small_slot */

/* Tiny explicit scratch: input is accepted piecewise and retried. */
static int
run_boundary_small_scratch (void)
{
	int converter = SRC_SINC_FASTEST ;
	int channels = 4 ;
	double ratio = 0.7 ;
	long input_frames = 260 ;
	long scratch_frames = 8 ;
	long work_frames = input_frames * 2 + 64 ;
	long in_off = 2 * EDGE_GUARD ;
	long ref_cap = (long) (input_frames * ratio) + 64 ;
	float *source = malloc ((size_t) input_frames * channels * sizeof (float)) ;
	float *reference = malloc ((size_t) ref_cap * channels * sizeof (float)) ;
	float *ws = malloc ((size_t) work_frames * channels * sizeof (float)) ;
	SRC_STATE *state ;
	long total, fed = 0, delivered = 0 ;
	int saw_partial = 0, error ;

	TASK_CHECK (source != NULL && reference != NULL && ws != NULL) ;
	fill_signal (source, 0, input_frames, channels, 31) ;
	total = reference_convert (converter, channels, ratio, source, input_frames, reference, ref_cap) ;
	TASK_CHECK (total > 0) ;

	paint_sentinels (ws, work_frames * channels) ;
	memcpy (ws + in_off * channels, source,
			(size_t) input_frames * channels * sizeof (float)) ;

	state = src_new (converter, channels, &error) ;
	TASK_CHECK (state != NULL) ;

	while (1)
	{
		SRC_COMPACT cm ;
		int rc ;

		memset (&cm, 0, sizeof (cm)) ;
		cm.work_area = ws ;
		cm.work_frames = work_frames ;
		cm.input_frame = in_off + fed ;
		cm.input_frames = input_frames - fed ;
		cm.output_frame = in_off + delivered ;
		cm.output_frames = 10 ;
		cm.scratch_frames = scratch_frames ;
		cm.end_of_input = 1 ;
		cm.src_ratio = ratio ;

		rc = compact_step (state, &cm, source, fed, input_frames - fed, 1) ;
		TASK_CHECK (rc == 0 || rc == SRC_ERR_COMPACT_SPACE) ;
		if (cm.input_frames_used < input_frames - fed)
			saw_partial = 1 ;
		TASK_CHECK (edge_sentinels_intact (ws, work_frames * channels)) ;

		fed += cm.input_frames_used ;
		delivered += cm.output_frames_gen ;

		if (cm.end_of_input && cm.output_frames_gen == 0)
			break ;
		} ;

	TASK_CHECK (saw_partial) ;
	TASK_CHECK (fed == input_frames) ;
	TASK_CHECK (delivered == total) ;
	TASK_CHECK (frames_close (ws + in_off * channels, reference, total, channels)) ;
	TASK_CHECK (src_compact_scratch_size (state) >= scratch_frames) ;
	TASK_CHECK (edge_sentinels_intact (ws, work_frames * channels)) ;

	src_delete (state) ;
	free (source) ;
	free (reference) ;
	free (ws) ;
	return 0 ;
} /* run_boundary_small_scratch */

/*===========================================================================
** compatibility group
*/

/* src_process() keeps rejecting overlaps in both directions. */
static int
run_compat_process_overlap (void)
{
	float buffer [512] ;
	SRC_DATA data ;
	SRC_STATE *state ;
	int error ;

	memset (buffer, 0, sizeof (buffer)) ;
	state = src_new (SRC_SINC_FASTEST, 1, &error) ;
	TASK_CHECK (state != NULL) ;

	/* Output starts inside the input region. */
	memset (&data, 0, sizeof (data)) ;
	data.data_in = buffer ;
	data.input_frames = 128 ;
	data.data_out = buffer + 16 ;
	data.output_frames = 128 ;
	data.src_ratio = 1.0 ;
	TASK_CHECK (src_process (state, &data) == SRC_ERR_DATA_OVERLAP) ;

	/* Input starts inside the output region. */
	data.data_in = buffer + 16 ;
	data.input_frames = 128 ;
	data.data_out = buffer ;
	data.output_frames = 128 ;
	TASK_CHECK (src_process (state, &data) == SRC_ERR_DATA_OVERLAP) ;

	/* Non-overlapping use still succeeds. */
	data.data_in = buffer ;
	data.input_frames = 64 ;
	data.data_out = buffer + 256 ;
	data.output_frames = 64 ;
	data.end_of_input = 1 ;
	TASK_CHECK (src_process (state, &data) == 0) ;
	TASK_CHECK (data.input_frames_used == 64) ;
	TASK_CHECK (data.output_frames_gen > 0) ;

	src_delete (state) ;
	return 0 ;
} /* run_compat_process_overlap */

/* Non-SINC converters reject the compact entry; the callback API is unchanged. */
static long
compat_callback (void *cb_data, float **data)
{
	long *pos = (long *) cb_data ;
	static float chunk [32] ;
	long k ;

	for (k = 0 ; k < 32 ; k++)
		chunk [k] = 0.4f * sinf ((*pos + k) * 0.05f) ;
	*data = chunk ;
	*pos += 32 ;
	return 32 ;
} /* compat_callback */

static int
run_compat_other_entry_points (void)
{
	float buffer [256] ;
	SRC_COMPACT cm ;
	SRC_STATE *state ;
	long pos = 0, got ;
	int error ;

	memset (buffer, 0, sizeof (buffer)) ;
	memset (&cm, 0, sizeof (cm)) ;
	cm.work_area = buffer ;
	cm.work_frames = 256 ;
	cm.input_frame = 8 ;
	cm.input_frames = 64 ;
	cm.output_frame = 8 ;
	cm.output_frames = 64 ;
	cm.src_ratio = 0.5 ;

	state = src_new (SRC_ZERO_ORDER_HOLD, 1, &error) ;
	TASK_CHECK (state != NULL) ;
	TASK_CHECK (src_process_compact (state, &cm) == SRC_ERR_BAD_CONVERTER) ;
	src_delete (state) ;

	state = src_new (SRC_LINEAR, 1, &error) ;
	TASK_CHECK (state != NULL) ;
	TASK_CHECK (src_process_compact (state, &cm) == SRC_ERR_BAD_CONVERTER) ;
	src_delete (state) ;

	/* Callback entry point still converts on a separate output buffer. */
	state = src_callback_new (compat_callback, SRC_SINC_FASTEST, 1, &error, &pos) ;
	TASK_CHECK (state != NULL) ;
	got = src_callback_read (state, 0.5, 100, buffer) ;
	TASK_CHECK (got == 100) ;
	src_delete (state) ;

	return 0 ;
} /* run_compat_other_entry_points */

/* Reset leaves a clean state for a fresh recording; scratch stays bounded. */
static int
run_compat_reset_reuse (void)
{
	int converter = SRC_SINC_FASTEST ;
	int channels = 2 ;
	double ratio = 0.5 ;
	long input_frames = 200 ;
	long work_frames = input_frames * 2 + 64 ;
	long in_off = 2 * EDGE_GUARD ;
	long ref_cap = (long) (input_frames * ratio) + 64 ;
	float *source_a = malloc ((size_t) input_frames * channels * sizeof (float)) ;
	float *source_b = malloc ((size_t) input_frames * channels * sizeof (float)) ;
	float *reference = malloc ((size_t) ref_cap * channels * sizeof (float)) ;
	float *ws = malloc ((size_t) work_frames * channels * sizeof (float)) ;
	SRC_STATE *state ;
	SRC_COMPACT cm ;
	long total, scratch_after_a, scratch_after_b ;
	long fed, delivered ;
	int pass, error ;

	TASK_CHECK (source_a != NULL && source_b != NULL && reference != NULL && ws != NULL) ;
	fill_signal (source_a, 0, input_frames, channels, 41) ;
	fill_signal (source_b, 0, input_frames, channels, 73) ;
	state = src_new (converter, channels, &error) ;
	TASK_CHECK (state != NULL) ;

	for (pass = 0 ; pass < 2 ; pass++)
	{
		const float *source = (pass == 0) ? source_a : source_b ;

		total = reference_convert (converter, channels, ratio, source, input_frames, reference, ref_cap) ;
		TASK_CHECK (total > 0) ;

		if (pass == 1)
		{
			TASK_CHECK (src_reset (state) == 0) ;
			} ;

		paint_sentinels (ws, work_frames * channels) ;
		memcpy (ws + in_off * channels, source,
				(size_t) input_frames * channels * sizeof (float)) ;

		fed = 0 ;
		delivered = 0 ;
		while (1)
		{
			long offer = (input_frames - fed < 40) ? input_frames - fed : 40 ;
			int rc ;

			memset (&cm, 0, sizeof (cm)) ;
			cm.work_area = ws ;
			cm.work_frames = work_frames ;
			cm.input_frame = in_off + fed ;
			cm.input_frames = offer ;
			cm.output_frame = in_off + delivered ;
			cm.output_frames = 20 ;
			cm.end_of_input = (fed + offer >= input_frames) ? 1 : 0 ;
			cm.src_ratio = ratio ;

			rc = compact_step (state, &cm, source, fed, offer, 1) ;
			TASK_CHECK (rc == 0) ;
			TASK_CHECK (edge_sentinels_intact (ws, work_frames * channels)) ;

			fed += cm.input_frames_used ;
			delivered += cm.output_frames_gen ;

			if (cm.end_of_input && cm.output_frames_gen == 0)
				break ;
			} ;

		TASK_CHECK (fed == input_frames) ;
		TASK_CHECK (delivered == total) ;
		TASK_CHECK (frames_close (ws + in_off * channels, reference, total, channels)) ;

		/* Reading empty after the finished recording appends nothing. */
		memset (&cm, 0, sizeof (cm)) ;
		cm.work_area = ws ;
		cm.work_frames = work_frames ;
		cm.input_frame = in_off ;
		cm.input_frames = 0 ;
		cm.output_frame = in_off ;
		cm.output_frames = 16 ;
		cm.end_of_input = 1 ;
		cm.src_ratio = ratio ;
		TASK_CHECK (src_process_compact (state, &cm) == 0) ;
		TASK_CHECK (cm.output_frames_gen == 0) ;

		if (pass == 0)
			scratch_after_a = src_compact_scratch_size (state) ;
		else
			scratch_after_b = src_compact_scratch_size (state) ;
		} ;

	/* Bounded staging does not grow with recording length. */
	TASK_CHECK (scratch_after_a > 0) ;
	TASK_CHECK (scratch_after_b == scratch_after_a) ;

	src_delete (state) ;
	free (source_a) ;
	free (source_b) ;
	free (reference) ;
	free (ws) ;
	return 0 ;
} /* run_compat_reset_reuse */

/*===========================================================================
** Case registry.
*/

const struct task_case task_cases [] =
{
	{ "normal", "same_start_overlap_big_workspace",		run_normal_same_start },
	{ "normal", "different_start_partial_overlap",		run_normal_partial_overlap },
	{ "normal", "continuously_reused_small_workspace",	run_normal_small_reused },

	{ "boundary", "zero_capacity_and_illegal_ranges",	run_boundary_rejections },
	{ "boundary", "recoverable_space_then_resume",		run_boundary_space_resume },
	{ "boundary", "tail_through_tiny_output_slots",		run_boundary_tail_small_slot },
	{ "boundary", "small_scratch_partial_accept_retry",	run_boundary_small_scratch },

	{ "compatibility", "src_process_still_rejects_overlap",		run_compat_process_overlap },
	{ "compatibility", "other_converters_and_callback_unchanged",	run_compat_other_entry_points },
	{ "compatibility", "reset_clean_second_recording",			run_compat_reset_reuse },
} ;

const size_t task_case_count = sizeof (task_cases) / sizeof (task_cases [0]) ;
