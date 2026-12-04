/*
** Copyright (c) 2026, libsamplerate contributors.
** All rights reserved.
**
** This code is released under 2-clause BSD license. Please see the
** file at : https://github.com/libsndfile/libsamplerate/blob/master/COPYING
*/

/*
** Task test cases for the SRC_HALFBAND_DECIMATE converter. There is no
** main() here: task_support/driver.c discovers the cases below through the
** task_cases / task_case_count symbols.
**
** The reference used throughout is an independent, deliberately simple
** direct convolution implementation of the same 63 tap half-band FIR run
** stage by stage with explicit truncation to ceil (n / 2) frames.
*/

#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "samplerate.h"
#include "src/src_halfband.h"
#include "check.h"

#ifndef M_PI
#define M_PI	3.14159265358979323846
#endif

#define	TEST_FACTORS		8
#define	TEST_EPS			2e-6f

/*-------------------------------------------------------------------------------------
** Independent direct-convolution reference.
*/

static void
ref_coeffs (float coeffs [SRC_HALFBAND_NCOEFF])
{
	double raw [SRC_HALFBAND_NCOEFF] ;
	double sum = 0.0 ;
	int k ;

	for (k = 0 ; k < SRC_HALFBAND_NCOEFF ; k++)
	{
		double d = (double) (2 * k + 1) ;
		double sinc = sin (M_PI * d / 2.0) / (M_PI * d) ;
		double window = 0.42
			+ 0.50 * cos (M_PI * d / 31.0)
			+ 0.08 * cos (2.0 * M_PI * d / 31.0) ;

		raw [k] = sinc * window ;
		sum += raw [k] ;
	} ;

	double scale = 0.25 / sum ;

	for (k = 0 ; k < SRC_HALFBAND_NCOEFF ; k++)
		coeffs [k] = (float) (scale * raw [k]) ;
} /* ref_coeffs */

static float
ref_get (const float *x, long n, int ch, long q, int c)
{
	if (q < 0 || q >= n)
		return 0.0f ;

	return x [q * ch + c] ;
} /* ref_get */

/* One half-band stage: y has ceil (n / 2) frames, out of range x reads zero. */
static long
ref_stage (const float *x, long n, int ch, float *y)
{
	float coeffs [SRC_HALFBAND_NCOEFF] ;
	long m = (n + 1) / 2 ;
	long j ;
	int c, k ;

	ref_coeffs (coeffs) ;

	for (j = 0 ; j < m ; j++)
		for (c = 0 ; c < ch ; c++)
		{
			float acc = 0.5f * ref_get (x, n, ch, 2 * j, c) ;

			for (k = 0 ; k < SRC_HALFBAND_NCOEFF ; k++)
			{
				long d = 2 * k + 1 ;

				acc += coeffs [k] * (ref_get (x, n, ch, 2 * j - d, c)
							+ ref_get (x, n, ch, 2 * j + d, c)) ;
			} ;

			y [j * ch + c] = acc ;
		} ;

	return m ;
} /* ref_stage */

static long
ref_cascade (const float *in, long n, int ch, int factor, float *out)
{
	float *a = NULL, *b = NULL ;
	long cur = n ;
	int p = factor ;
	int cap_frames = (int) (n > 0 ? n : 1) ;

	a = (float *) malloc ((size_t) cap_frames * (size_t) ch * sizeof (float)) ;
	b = (float *) malloc ((size_t) cap_frames * (size_t) ch * sizeof (float)) ;
	if (a == NULL || b == NULL)
	{
		free (a) ;
		free (b) ;
		return -1 ;
	} ;

	memcpy (a, in, (size_t) n * (size_t) ch * sizeof (float)) ;

	while (p > 1)
	{
		cur = ref_stage (a, cur, ch, b) ;
		memcpy (a, b, (size_t) cur * (size_t) ch * sizeof (float)) ;
		p /= 2 ;
	} ;

	memcpy (out, a, (size_t) cur * (size_t) ch * sizeof (float)) ;

	free (a) ;
	free (b) ;

	return cur ;
} /* ref_cascade */

/*-------------------------------------------------------------------------------------
** Deterministic signal generators.
*/

static void
gen_signal (float *x, long n, int ch, int kind)
{
	long i ;
	int c ;

	for (i = 0 ; i < n ; i++)
		for (c = 0 ; c < ch ; c++)
		{
			float v ;

			switch (kind)
			{
			case 0 :	/* asymmetric broad band signal */
				v = (float) sin (0.137 * (i + 1) + 0.31 * c)
					+ 0.25f * (float) cos (0.91 * i + c)
					+ 0.11f * (float) ((i * 7 + c * 13) % 19) / 9.0f ;
				break ;

			case 1 :	/* pulse on the final source frame */
				v = (i == n - 1) ? ((c & 1) ? -0.75f : 0.75f) : 0.0f ;
				break ;

			default :	/* antiphase channel pairs */
				v = (float) sin (0.073 * i + 0.2 * c) * ((c & 1) ? -1.0f : 1.0f) ;
				break ;
			} ;

			x [i * ch + c] = v ;
		} ;
} /* gen_signal */

static int
all_factors (int idx)
{
	return 1 << (idx + 1) ;
} /* all_factors */

/*-------------------------------------------------------------------------------------
** Streaming driver around the public API.
*/

typedef struct
{
	long		used ;
	long		gen ;
	unsigned	factor ;
	uint64_t	accepted ;
	uint64_t	generated ;
} STREAM_REPORT ;

static int
run_stream (const float *in, long n, int ch, int factor, long in_chunk,
		long out_chunk, float *out, STREAM_REPORT *report)
{
	SRC_STATE *state ;
	int err ;
	long pos = 0, gen = 0, guard = 0 ;

	state = src_new (SRC_HALFBAND_DECIMATE, ch, &err) ;
	if (state == NULL)
		return 1 ;

	while (pos < n || gen < (n + factor - 1) / factor)
	{
		SRC_DATA data ;
		long take = n - pos ;

		memset (&data, 0, sizeof (data)) ;

		if (take > in_chunk)
			take = in_chunk ;

		data.data_in = (pos < n) ? in + pos * ch : NULL ;
		data.input_frames = (pos < n) ? take : 0 ;
		data.data_out = out + gen * ch ;
		data.output_frames = out_chunk ;
		data.end_of_input = (pos >= n) ;
		data.src_ratio = 1.0 / factor ;

		if (src_process (state, &data) != 0)
		{
			src_delete (state) ;
			return 1 ;
		} ;

		if (data.input_frames_used < 0 || data.input_frames_used > take
			|| data.output_frames_gen < 0 || data.output_frames_gen > out_chunk)
		{
			src_delete (state) ;
			return 1 ;
		} ;

		pos += data.input_frames_used ;
		gen += data.output_frames_gen ;

		if (++guard > 2000000L)
		{
			src_delete (state) ;
			return 1 ;
		} ;
	} ;

	if (report != NULL)
	{
		report->used = pos ;
		report->gen = gen ;
		if (src_decimate_get_position (state, &report->factor, &report->accepted,
			&report->generated) != 0)
		{
			src_delete (state) ;
			return 1 ;
		} ;
	} ;

	src_delete (state) ;

	return 0 ;
} /* run_stream */

static int
run_simple (const float *in, long n, int ch, int factor, float *out, long *gen)
{
	SRC_DATA data ;

	memset (&data, 0, sizeof (data)) ;
	data.data_in = in ;
	data.data_out = out ;
	data.input_frames = n ;
	data.output_frames = (n + factor - 1) / factor + 4 ;
	data.src_ratio = 1.0 / factor ;

	if (src_simple (&data, SRC_HALFBAND_DECIMATE, ch) != 0)
		return 1 ;

	if (data.input_frames_used != n)
		return 1 ;

	*gen = data.output_frames_gen ;

	return 0 ;
} /* run_simple */

typedef struct
{
	const float	*data ;
	long		pos ;		/* position in frames */
	long		total ;
	long		chunk ;
	int			channels ;
} CALLBACK_CTX ;

static long
callback_func (void *cb_data, float **data)
{
	CALLBACK_CTX *ctx = (CALLBACK_CTX *) cb_data ;
	long take = ctx->total - ctx->pos ;

	if (take > ctx->chunk)
		take = ctx->chunk ;

	/* The pointer is sample based; pos counts interleaved frames. */
	*data = (float *) (ctx->data + ctx->pos * ctx->channels) ;
	ctx->pos += take ;

	return take ;
} /* callback_func */

static int
run_callback (const float *in, long n, int ch, int factor, float *out, long *gen)
{
	CALLBACK_CTX ctx ;
	SRC_STATE *state ;
	int err ;
	long got = 0, guard = 0 ;

	ctx.data = in ;
	ctx.pos = 0 ;
	ctx.total = n ;
	ctx.chunk = 37 ;
	ctx.channels = ch ;

	state = src_callback_new (callback_func, SRC_HALFBAND_DECIMATE, ch, &err, &ctx) ;
	if (state == NULL)
		return 1 ;

	while (got < (n + factor - 1) / factor)
	{
		long r = src_callback_read (state, 1.0 / factor, 3, out + got * ch) ;

		if (r < 0)
		{
			src_delete (state) ;
			return 1 ;
		} ;

		got += r ;

		if (r == 0)
			break ;

		if (++guard > 2000000L)
		{
			src_delete (state) ;
			return 1 ;
		} ;
	} ;

	if (src_callback_read (state, 1.0 / factor, 2, out + got * ch) != 0)
	{
		src_delete (state) ;
		return 1 ;
	} ;

	src_delete (state) ;

	*gen = got ;

	return 0 ;
} /* run_callback */

static int
buffers_equal (const float *a, const float *b, long frames, int ch)
{
	long i ;

	for (i = 0 ; i < frames * ch ; i++)
		if (fabsf (a [i] - b [i]) > TEST_EPS)
			return 0 ;

	return 1 ;
} /* buffers_equal */

/*=====================================================================================
** kernel group : the single 2x half-band stage, exercised directly.
*/

static int
case_kernel_coefficients (void)
{
	const float *c = src_halfband_coeffs () ;
	float ref [SRC_HALFBAND_NCOEFF] ;
	double odd_sum = 0.0 ;
	int k ;

	ref_coeffs (ref) ;

	TASK_CHECK (c != NULL) ;

	for (k = 0 ; k < SRC_HALFBAND_NCOEFF ; k++)
	{
		TASK_CHECK (fabsf (c [k] - ref [k]) <= 1e-7f) ;
		TASK_CHECK (c [k] > -1.0f && c [k] < 1.0f) ;
		odd_sum += (double) c [k] ;
	} ;

	/* All odd positions (both sides of d = 0) must sum to 0.5. */
	TASK_CHECK (fabs (2.0 * odd_sum - 0.5) < 1e-6) ;

	/* Windowed sinc magnitudes fall away from the centre. */
	for (k = 1 ; k < SRC_HALFBAND_NCOEFF ; k++)
		TASK_CHECK (fabsf (c [k]) <= fabsf (c [k - 1]) + 1e-9f) ;

	return 0 ;
} /* case_kernel_coefficients */

static int
case_kernel_direct_convolution (void)
{
	static const long ns [] = { 0, 1, 3, 63, 129, 4097 } ;
	static const int chs [] = { 1, 2, 6 } ;
	unsigned ni, ci ;

	for (ni = 0 ; ni < sizeof (ns) / sizeof (ns [0]) ; ni++)
		for (ci = 0 ; ci < sizeof (chs) / sizeof (chs [0]) ; ci++)
		{
			long n = ns [ni] ;
			int ch = chs [ci] ;
			long m = (n + 1) / 2 ;
			float *in = (float *) calloc ((size_t) (n ? n : 1) * ch, sizeof (float)) ;
			float *ref = (float *) calloc ((size_t) (m ? m : 1) * ch, sizeof (float)) ;
			float *got = (float *) calloc ((size_t) (m ? m : 1) * ch, sizeof (float)) ;
			SRC_HALFBAND_STATE st ;
			SRC_HALFBAND_IO io ;
			SRC_HALFBAND_RESULT res ;
			long pos = 0, gen = 0, guard = 0 ;

			TASK_CHECK (in != NULL && ref != NULL && got != NULL) ;
			gen_signal (in, n, ch, ni % 3) ;
			TASK_CHECK (ref_stage (in, n, ch, ref) == m) ;

			TASK_CHECK (src_halfband_init (&st, ch) == 0) ;

			/* One frame in, one output slot at a time, EOF only at the end. */
			while (pos < n || gen < m)
			{
				memset (&io, 0, sizeof (io)) ;
				io.in = (pos < n) ? in + pos * ch : NULL ;
				io.in_frames = (pos < n) ? 1 : 0 ;
				io.out = got + gen * ch ;
				io.out_cap = 1 ;
				io.end_of_input = (pos >= n) ;

				TASK_CHECK (src_halfband_process (&st, &io, &res) == 0) ;
				TASK_CHECK (res.in_used == (size_t) (pos < n ? 1 : 0)) ;
				TASK_CHECK (res.out_gen <= 1) ;

				pos += (long) res.in_used ;
				gen += (long) res.out_gen ;
				TASK_CHECK (++guard < 100000L) ;
			} ;

			TASK_CHECK (gen == m) ;
			TASK_CHECK (buffers_equal (got, ref, m, ch)) ;

			/* An explicit empty EOF drain also closes an empty stream (n = 0). */
			io.in = NULL ;
			io.in_frames = 0 ;
			io.out = got ;
			io.out_cap = 4 ;
			io.end_of_input = 1 ;
			TASK_CHECK (src_halfband_process (&st, &io, &res) == 0) ;
			TASK_CHECK (res.in_used == 0 && res.out_gen == 0 && res.drained) ;
			TASK_CHECK (st.drained && st.eof) ;

			/* Non empty input after close is rejected. */
			io.in = in ;
			io.in_frames = 1 ;
			TASK_CHECK (src_halfband_process (&st, &io, &res) != 0) ;

			src_halfband_close (&st) ;
			free (in) ;
			free (ref) ;
			free (got) ;
		} ;

	return 0 ;
} /* case_kernel_direct_convolution */

static int
case_kernel_window_wait (void)
{
	SRC_HALFBAND_STATE st ;
	SRC_HALFBAND_IO io ;
	SRC_HALFBAND_RESULT res ;
	float in [200], out [8] ;
	long fed = 0, gen = 0 ;
	int i ;

	for (i = 0 ; i < 200 ; i++)
		in [i] = (float) sin (0.11 * i) ;

	TASK_CHECK (src_halfband_init (&st, 1) == 0) ;

	/* j = 0 needs x[31], so no frame may appear before 32 frames are in. */
	while (fed < 31)
	{
		memset (&io, 0, sizeof (io)) ;
		io.in = in + fed ;
		io.in_frames = 1 ;
		io.out = out ;
		io.out_cap = 1 ;
		io.end_of_input = 0 ;

		TASK_CHECK (src_halfband_process (&st, &io, &res) == 0) ;
		TASK_CHECK (res.in_used == 1 && res.out_gen == 0) ;
		fed++ ;
	} ;

	memset (&io, 0, sizeof (io)) ;
	io.in = in + fed ;
	io.in_frames = 1 ;
	io.out = out ;
	io.out_cap = 1 ;
	TASK_CHECK (src_halfband_process (&st, &io, &res) == 0) ;
	TASK_CHECK (res.in_used == 1 && res.out_gen == 1) ;
	gen = 1 ;

	/* Two more source frames unlock j = 1. */
	memset (&io, 0, sizeof (io)) ;
	io.in = in + 32 ;
	io.in_frames = 2 ;
	io.out = out + gen ;
	io.out_cap = 4 ;
	TASK_CHECK (src_halfband_process (&st, &io, &res) == 0) ;
	TASK_CHECK (res.in_used == 2 && res.out_gen == 1) ;

	/* Zero output capacity neither consumes nor closes. */
	memset (&io, 0, sizeof (io)) ;
	io.in = in + 34 ;
	io.in_frames = 5 ;
	io.out = NULL ;
	io.out_cap = 0 ;
	io.end_of_input = 1 ;
	TASK_CHECK (src_halfband_process (&st, &io, &res) == 0) ;
	TASK_CHECK (res.in_used == 0 && res.out_gen == 0) ;
	TASK_CHECK (!st.eof) ;

	src_halfband_close (&st) ;

	return 0 ;
} /* case_kernel_window_wait */

/*=====================================================================================
** cascade group : multi stage scheduling against the direct reference.
*/

static int
case_cascade_block_reference (void)
{
	static const long ns [] = { 0, 1, 3, 63, 129, 4097 } ;
	static const int chs [] = { 1, 2, 6 } ;
	unsigned ni, fi, ci, ki ;

	for (ni = 0 ; ni < sizeof (ns) / sizeof (ns [0]) ; ni++)
		for (fi = 0 ; fi < TEST_FACTORS ; fi++)
			for (ci = 0 ; ci < sizeof (chs) / sizeof (chs [0]) ; ci++)
				for (ki = 0 ; ki < 3 ; ki++)
				{
					long n = ns [ni] ;
					int ch = chs [ci] ;
					int factor = all_factors (fi) ;
					long expect = (n + factor - 1) / factor ;
					float *in = (float *) calloc ((size_t) (n ? n : 1) * ch, sizeof (float)) ;
					float *ref = (float *) calloc ((size_t) (expect ? expect : 1) * ch, sizeof (float)) ;
					float *got = (float *) calloc ((size_t) (expect ? expect : 1) * ch, sizeof (float)) ;
					SRC_STATE *state ;
					SRC_DATA data ;
					int err ;

					TASK_CHECK (in != NULL && ref != NULL && got != NULL) ;
					gen_signal (in, n, ch, ki) ;
					TASK_CHECK (ref_cascade (in, n, ch, factor, ref) == expect) ;

					state = src_new (SRC_HALFBAND_DECIMATE, ch, &err) ;
					TASK_CHECK (state != NULL && err == 0) ;

					memset (&data, 0, sizeof (data)) ;
					data.data_in = in ;
					data.data_out = got ;
					data.input_frames = n ;
					data.output_frames = expect + 4 ;
					data.end_of_input = 1 ;
					data.src_ratio = 1.0 / factor ;

					TASK_CHECK (src_process (state, &data) == 0) ;
					TASK_CHECK (data.input_frames_used == n) ;
					TASK_CHECK (data.output_frames_gen == expect) ;
					TASK_CHECK (buffers_equal (got, ref, expect, ch)) ;

					if (n > 0)
					{
						unsigned pf ;
						uint64_t pa, pg ;

						TASK_CHECK (src_decimate_get_position (state, &pf, &pa, &pg) == 0) ;
						TASK_CHECK (pf == (unsigned) factor) ;
						TASK_CHECK (pa == (uint64_t) n) ;
						TASK_CHECK (pg == (uint64_t) expect) ;
					} ;

					src_delete (state) ;
					free (in) ;
					free (ref) ;
					free (got) ;
				} ;

	return 0 ;
} /* case_cascade_block_reference */

static int
case_cascade_streaming_chunks (void)
{
	static const long ns [] = { 1, 3, 63, 129, 4097 } ;
	static const int chs [] = { 1, 2, 6 } ;
	static const long in_chunks [] = { 1, 7, 113 } ;
	static const long out_chunks [] = { 1, 3, 17 } ;
	unsigned ni, fi, ci, ii, oi ;

	for (ni = 0 ; ni < sizeof (ns) / sizeof (ns [0]) ; ni++)
		for (fi = 0 ; fi < TEST_FACTORS ; fi++)
			for (ci = 0 ; ci < sizeof (chs) / sizeof (chs [0]) ; ci++)
				for (ii = 0 ; ii < 3 ; ii++)
					for (oi = 0 ; oi < 3 ; oi++)
					{
						long n = ns [ni] ;
						int ch = chs [ci] ;
						int factor = all_factors (fi) ;
						long expect = (n + factor - 1) / factor ;
						float *in = (float *) calloc ((size_t) n * ch, sizeof (float)) ;
						float *ref = (float *) calloc ((size_t) (expect ? expect : 1) * ch, sizeof (float)) ;
						float *got = (float *) calloc ((size_t) (expect ? expect : 1) * ch, sizeof (float)) ;
						STREAM_REPORT report ;

						TASK_CHECK (in != NULL && ref != NULL && got != NULL) ;
						gen_signal (in, n, ch, (ni + ci) % 3) ;
						TASK_CHECK (ref_cascade (in, n, ch, factor, ref) == expect) ;

						TASK_CHECK (run_stream (in, n, ch, factor, in_chunks [ii],
							out_chunks [oi], got, &report) == 0) ;
						TASK_CHECK (report.used == n) ;
						TASK_CHECK (report.gen == expect) ;
						TASK_CHECK (report.factor == (unsigned) factor) ;
						TASK_CHECK (report.accepted == (uint64_t) n) ;
						TASK_CHECK (report.generated == (uint64_t) expect) ;
						TASK_CHECK (buffers_equal (got, ref, expect, ch)) ;

						free (in) ;
						free (ref) ;
						free (got) ;
					} ;

	return 0 ;
} /* case_cascade_streaming_chunks */

static int
case_cascade_simple_and_callback (void)
{
	static const long ns [] = { 3, 129, 4097 } ;
	static const int chs [] = { 1, 2 } ;
	unsigned ni, fi, ci ;

	for (ni = 0 ; ni < sizeof (ns) / sizeof (ns [0]) ; ni++)
		for (fi = 0 ; fi < TEST_FACTORS ; fi++)
			for (ci = 0 ; ci < sizeof (chs) / sizeof (chs [0]) ; ci++)
			{
				long n = ns [ni] ;
				int ch = chs [ci] ;
				int factor = all_factors (fi) ;
				long expect = (n + factor - 1) / factor ;
				float *in = (float *) calloc ((size_t) n * ch, sizeof (float)) ;
				float *ref = (float *) calloc ((size_t) expect * ch, sizeof (float)) ;
				float *simple_out = (float *) calloc ((size_t) (expect + 8) * ch, sizeof (float)) ;
				float *cb_out = (float *) calloc ((size_t) (expect + 8) * ch, sizeof (float)) ;
				long simple_gen = 0, cb_gen = 0 ;

				TASK_CHECK (in != NULL && ref != NULL && simple_out != NULL && cb_out != NULL) ;
				gen_signal (in, n, ch, 2) ;
				TASK_CHECK (ref_cascade (in, n, ch, factor, ref) == expect) ;

				TASK_CHECK (run_simple (in, n, ch, factor, simple_out, &simple_gen) == 0) ;
				TASK_CHECK (simple_gen == expect) ;
				TASK_CHECK (buffers_equal (simple_out, ref, expect, ch)) ;

				TASK_CHECK (run_callback (in, n, ch, factor, cb_out, &cb_gen) == 0) ;
				TASK_CHECK (cb_gen == expect) ;
				TASK_CHECK (buffers_equal (cb_out, ref, expect, ch)) ;
				TASK_CHECK (buffers_equal (cb_out, simple_out, expect, ch)) ;

				free (in) ;
				free (ref) ;
				free (simple_out) ;
				free (cb_out) ;
			} ;

	return 0 ;
} /* case_cascade_simple_and_callback */

static double
measure_tone (int factor, double fin, double fout, long n)
{
	float *in = (float *) malloc ((size_t) n * sizeof (float)) ;
	long m = (n + factor - 1) / factor ;
	float *out = (float *) malloc ((size_t) m * sizeof (float)) ;
	SRC_STATE *state ;
	SRC_DATA data ;
	long pos = 0, gen = 0, guard = 0, i ;
	double re = 0.0, im = 0.0 ;
	long len, start ;

	TASK_CHECK (in != NULL && out != NULL) ;

	for (i = 0 ; i < n ; i++)
		in [i] = (float) sin (2.0 * M_PI * fin * (double) i) ;

	state = src_new (SRC_HALFBAND_DECIMATE, 1, &(int) { 0 }) ;
	TASK_CHECK (state != NULL) ;

	while (pos < n || gen < m)
	{
		memset (&data, 0, sizeof (data)) ;
		data.data_in = in + pos ;
		data.input_frames = (n - pos > 53) ? 53 : (n - pos) ;
		data.data_out = out + gen ;
		data.output_frames = 7 ;
		data.end_of_input = (pos + data.input_frames == n) ;
		data.src_ratio = 1.0 / factor ;

		TASK_CHECK (src_process (state, &data) == 0) ;
		pos += data.input_frames_used ;
		gen += data.output_frames_gen ;
		TASK_CHECK (++guard < 2000000L) ;
	} ;

	src_delete (state) ;

	/* Coherent window: a multiple of 5 gives whole cycles at 0.2 and 0.4. */
	len = (m / 2) / 5 * 5 ;
	start = (m - len) / 2 ;
	TASK_CHECK (len > 10) ;

	for (i = 0 ; i < len ; i++)
	{
		double w = 2.0 * M_PI * fout * (double) (start + i) ;

		re += (double) out [start + i] * cos (w) ;
		im -= (double) out [start + i] * sin (w) ;
	} ;

	free (in) ;
	free (out) ;

	return 2.0 * sqrt (re * re + im * im) / (double) len ;
} /* measure_tone */

static int
case_cascade_frequency_response (void)
{
	long n = 81920 ;
	int fi ;

	for (fi = 0 ; fi < TEST_FACTORS ; fi++)
	{
		int factor = all_factors (fi) ;
		double pass = measure_tone (factor, 0.2 / factor, 0.2, n) ;
		double alias = measure_tone (factor, 0.6 / factor, 0.4, n) ;
		double pass_db = 20.0 * log10 (pass) ;
		double alias_db = 20.0 * log10 (alias) ;

		/* Pass band within +/- 0.1 dB of unity. */
		TASK_CHECK (pass_db >= -0.1 && pass_db <= 0.1) ;

		/* Alias component at least 60 dB down, and genuinely present so
		   the stop band requirement cannot be met by emitting silence. */
		TASK_CHECK (alias > 1e-7) ;
		TASK_CHECK (alias_db <= -60.0) ;
	} ;

	return 0 ;
} /* case_cascade_frequency_response */

/*=====================================================================================
** lifecycle group : locking, EOF, clone, reset, interleaving and query rules.
*/

static int
case_life_window_and_zero_capacity (void)
{
	SRC_STATE *state ;
	SRC_DATA data ;
	float in [128], out [16] ;
	int err, i ;
	unsigned factor = 9 ;
	uint64_t accepted = 9, generated = 9 ;

	for (i = 0 ; i < 128 ; i++)
		in [i] = (float) sin (0.09 * i) ;

	state = src_new (SRC_HALFBAND_DECIMATE, 1, &err) ;
	TASK_CHECK (state != NULL) ;

	/* Zero output capacity: no consumption, no factor lock, no EOF latch. */
	memset (&data, 0, sizeof (data)) ;
	data.data_in = in ;
	data.input_frames = 16 ;
	data.data_out = NULL ;
	data.output_frames = 0 ;
	data.end_of_input = 1 ;
	data.src_ratio = 0.5 ;
	TASK_CHECK (src_process (state, &data) == 0) ;
	TASK_CHECK (data.input_frames_used == 0 && data.output_frames_gen == 0) ;
	TASK_CHECK (src_decimate_get_position (state, &factor, &accepted, &generated) == 0) ;
	TASK_CHECK (factor == 0 && accepted == 0 && generated == 0) ;

	/* The first output still waits for the 32 sample right window. */
	memset (&data, 0, sizeof (data)) ;
	data.data_in = in ;
	data.input_frames = 31 ;
	data.data_out = out ;
	data.output_frames = 8 ;
	data.src_ratio = 0.5 ;
	TASK_CHECK (src_process (state, &data) == 0) ;
	TASK_CHECK (data.input_frames_used == 31 && data.output_frames_gen == 0) ;

	memset (&data, 0, sizeof (data)) ;
	data.data_in = in + 31 ;
	data.input_frames = 1 ;
	data.data_out = out ;
	data.output_frames = 8 ;
	data.src_ratio = 0.5 ;
	TASK_CHECK (src_process (state, &data) == 0) ;
	TASK_CHECK (data.input_frames_used == 1 && data.output_frames_gen == 1) ;

	src_delete (state) ;

	return 0 ;
} /* case_life_window_and_zero_capacity */

static int
case_life_clone_independence (void)
{
	static const int factors [] = { 2, 16, 256 } ;
	long n = 300 ;
	float *in = (float *) malloc ((size_t) n * sizeof (float)) ;
	long i ;
	unsigned fi ;

	TASK_CHECK (in != NULL) ;
	for (i = 0 ; i < n ; i++)
		in [i] = (float) sin (0.11 * i) + 0.2f ;

	for (fi = 0 ; fi < 3 ; fi++)
	{
		int factor = factors [fi] ;
		long expect = (n + factor - 1) / factor ;
		float *ref = (float *) calloc ((size_t) expect, sizeof (float)) ;
		float *out_a = (float *) calloc ((size_t) expect, sizeof (float)) ;
		float *out_b = (float *) calloc ((size_t) expect, sizeof (float)) ;
		SRC_STATE *a, *b ;
		SRC_DATA data ;
		int err ;
		long pos = 0, gen_a = 0, guard = 0, prefix ;
		unsigned f1, f2 ;
		uint64_t a1, g1, a2, g2 ;

		TASK_CHECK (ref != NULL && out_a != NULL && out_b != NULL) ;
		TASK_CHECK (ref_cascade (in, n, 1, factor, ref) == expect) ;

		a = src_new (SRC_HALFBAND_DECIMATE, 1, &err) ;
		TASK_CHECK (a != NULL) ;

		/* Feed partway with a tiny output slot so every stage holds residual. */
		memset (&data, 0, sizeof (data)) ;
		data.data_in = in ;
		data.input_frames = 120 ;
		data.data_out = out_a ;
		data.output_frames = 3 ;
		data.src_ratio = 1.0 / factor ;
		TASK_CHECK (src_process (a, &data) == 0) ;
		pos += data.input_frames_used ;
		gen_a += data.output_frames_gen ;
		prefix = gen_a ;

		b = src_clone (a, &err) ;
		TASK_CHECK (b != NULL && err == 0) ;

		/* Cloned query state must be identical. */
		TASK_CHECK (src_decimate_get_position (a, &f1, &a1, &g1) == 0) ;
		TASK_CHECK (src_decimate_get_position (b, &f2, &a2, &g2) == 0) ;
		TASK_CHECK (f1 == f2 && a1 == a2 && g1 == g2) ;
		TASK_CHECK (f1 == (unsigned) factor && a1 == (uint64_t) pos) ;

		/* Finish branch A while branch B sits untouched. */
		while (pos < n || gen_a < expect)
		{
			memset (&data, 0, sizeof (data)) ;
			data.data_in = (pos < n) ? in + pos : NULL ;
			data.input_frames = (pos < n) ? n - pos : 0 ;
			data.data_out = out_a + gen_a ;
			data.output_frames = 1 ;
			data.end_of_input = (pos >= n) ;
			data.src_ratio = 1.0 / factor ;
			TASK_CHECK (src_process (a, &data) == 0) ;
			pos += data.input_frames_used ;
			gen_a += data.output_frames_gen ;
			TASK_CHECK (++guard < 100000L) ;
		} ;
		TASK_CHECK (gen_a == expect) ;
		TASK_CHECK (buffers_equal (out_a, ref, expect, 1)) ;

		/* Resetting A must not disturb B; B still finishes identically. */
		TASK_CHECK (src_reset (a) == 0) ;

		{
			long g = 0 ;

			/* B retained the same feed point as A had at clone time. */
			TASK_CHECK (src_decimate_get_position (b, &f2, &a2, &g2) == 0) ;
			pos = (long) a2 ;

			while (pos < n || g < expect - prefix)
			{
				memset (&data, 0, sizeof (data)) ;
				data.data_in = (pos < n) ? in + pos : NULL ;
				data.input_frames = (pos < n) ? n - pos : 0 ;
				data.data_out = out_b + g ;
				data.output_frames = 1 ;
				data.end_of_input = (pos >= n) ;
				data.src_ratio = 1.0 / factor ;
				TASK_CHECK (src_process (b, &data) == 0) ;
				pos += data.input_frames_used ;
				g += data.output_frames_gen ;
				TASK_CHECK (++guard < 100000L) ;
			} ;

			TASK_CHECK (g == expect - prefix) ;
			TASK_CHECK (buffers_equal (out_b, out_a + prefix, expect - prefix, 1)) ;
		} ;

		/* Deleting A leaves B valid; deleting B then frees the clone. */
		src_delete (a) ;
		{
			unsigned pf ;
			uint64_t pa, pg ;

			TASK_CHECK (src_decimate_get_position (b, &pf, &pa, &pg) == 0) ;
			TASK_CHECK (pf == (unsigned) factor && pa == (uint64_t) n) ;
		} ;
		src_delete (b) ;

		free (ref) ;
		free (out_a) ;
		free (out_b) ;
	} ;

	free (in) ;

	return 0 ;
} /* case_life_clone_independence */

static int
case_life_reset_reselect_factor (void)
{
	SRC_STATE *state ;
	SRC_DATA data ;
	float in [128], out [128] ;
	int i ;
	unsigned factor ;
	uint64_t accepted, generated ;

	for (i = 0 ; i < 128 ; i++)
		in [i] = (float) sin (0.13 * i) ;

	state = src_new (SRC_HALFBAND_DECIMATE, 1, &(int) { 0 }) ;
	TASK_CHECK (state != NULL) ;

	memset (&data, 0, sizeof (data)) ;
	data.data_in = in ;
	data.input_frames = 64 ;
	data.data_out = out ;
	data.output_frames = 32 ;
	data.src_ratio = 0.25 ;
	TASK_CHECK (src_process (state, &data) == 0) ;

	/*
	** Without EOF the final stage never gets a complete 32 sample right
	** window, so it delivers nothing yet while every source frame is held
	** internally. P = 4 is still locked and the accepted count moved.
	*/
	TASK_CHECK (data.input_frames_used == 64 && data.output_frames_gen == 0) ;
	TASK_CHECK (src_decimate_get_position (state, &factor, &accepted, &generated) == 0) ;
	TASK_CHECK (factor == 4 && accepted == 64 && generated == 0) ;

	TASK_CHECK (src_reset (state) == 0) ;
	TASK_CHECK (src_decimate_get_position (state, &factor, &accepted, &generated) == 0) ;
	TASK_CHECK (factor == 0 && accepted == 0 && generated == 0) ;

	/* A different factor is selectable after reset. */
	memset (&data, 0, sizeof (data)) ;
	data.data_in = in ;
	data.input_frames = 128 ;
	data.data_out = out ;
	data.output_frames = 32 ;
	data.end_of_input = 1 ;
	data.src_ratio = 1.0 / 8 ;
	TASK_CHECK (src_process (state, &data) == 0) ;
	TASK_CHECK (data.input_frames_used == 128 && data.output_frames_gen == 16) ;
	TASK_CHECK (src_decimate_get_position (state, &factor, &accepted, &generated) == 0) ;
	TASK_CHECK (factor == 8 && accepted == 128 && generated == 16) ;

	src_delete (state) ;

	return 0 ;
} /* case_life_reset_reselect_factor */

static int
case_life_illegal_ratio (void)
{
	SRC_STATE *state ;
	SRC_DATA data ;
	float in [64], out [64] ;
	int i ;

	for (i = 0 ; i < 64 ; i++)
		in [i] = (float) cos (0.17 * i) ;

	state = src_new (SRC_HALFBAND_DECIMATE, 1, &(int) { 0 }) ;
	TASK_CHECK (state != NULL) ;

	/* Not an allowed 1 / P ratio at first lock: rejected, nothing moves. */
	memset (&data, 0, sizeof (data)) ;
	data.data_in = in ;
	data.input_frames = 8 ;
	data.data_out = out ;
	data.output_frames = 8 ;
	data.src_ratio = 0.3 ;
	TASK_CHECK (src_process (state, &data) != 0) ;
	TASK_CHECK (data.input_frames_used == 0 && data.output_frames_gen == 0) ;

	/* Valid ratio locks P = 4. */
	memset (&data, 0, sizeof (data)) ;
	data.data_in = in ;
	data.input_frames = 16 ;
	data.data_out = out ;
	data.output_frames = 8 ;
	data.src_ratio = 0.25 ;
	TASK_CHECK (src_process (state, &data) == 0) ;
	TASK_CHECK (data.input_frames_used == 16) ;

	/* A different ratio is rejected before any consumption or production. */
	memset (&data, 0, sizeof (data)) ;
	data.data_in = in + 16 ;
	data.input_frames = 8 ;
	data.data_out = out ;
	data.output_frames = 8 ;
	data.src_ratio = 0.5 ;
	TASK_CHECK (src_process (state, &data) != 0) ;
	TASK_CHECK (data.input_frames_used == 0 && data.output_frames_gen == 0) ;

	/* src_set_ratio() cannot bypass the lock. */
	TASK_CHECK (src_set_ratio (state, 0.5) != 0) ;
	TASK_CHECK (src_set_ratio (state, 0.25) == 0) ;

	/* The stream still advances with the locked factor after rejection. */
	memset (&data, 0, sizeof (data)) ;
	data.data_in = in + 16 ;
	data.input_frames = 16 ;
	data.data_out = out ;
	data.output_frames = 8 ;
	data.end_of_input = 1 ;
	data.src_ratio = 0.25 ;
	TASK_CHECK (src_process (state, &data) == 0) ;
	TASK_CHECK (data.input_frames_used == 16) ;

	src_delete (state) ;

	return 0 ;
} /* case_life_illegal_ratio */

static int
case_life_repeated_eof (void)
{
	SRC_STATE *state ;
	SRC_DATA data ;
	float in [50], out [50] ;
	int i ;
	long pos = 0, gen = 0, expect, guard = 0 ;

	for (i = 0 ; i < 50 ; i++)
		in [i] = (float) sin (0.21 * i) ;

	expect = 25 ;	/* P = 2 */

	state = src_new (SRC_HALFBAND_DECIMATE, 1, &(int) { 0 }) ;
	TASK_CHECK (state != NULL) ;

	/* EOF attached to a chunk the converter can only partially consume. */
	while (pos < 50 || gen < expect)
	{
		memset (&data, 0, sizeof (data)) ;
		data.data_in = (pos < 50) ? in + pos : NULL ;
		data.input_frames = (pos < 50) ? 50 - pos : 0 ;
		data.data_out = out + gen ;
		data.output_frames = 2 ;
		data.end_of_input = 1 ;
		data.src_ratio = 0.5 ;
		TASK_CHECK (src_process (state, &data) == 0) ;
		pos += data.input_frames_used ;
		gen += data.output_frames_gen ;
		TASK_CHECK (++guard < 10000L) ;
	} ;
	TASK_CHECK (pos == 50 && gen == expect) ;

	/* Repeated empty drain calls: no new output, no error, no consumption. */
	for (i = 0 ; i < 5 ; i++)
	{
		memset (&data, 0, sizeof (data)) ;
		data.data_in = NULL ;
		data.input_frames = 0 ;
		data.data_out = out ;
		data.output_frames = 8 ;
		data.src_ratio = 0.5 ;
		TASK_CHECK (src_process (state, &data) == 0) ;
		TASK_CHECK (data.input_frames_used == 0 && data.output_frames_gen == 0) ;
	} ;

	/* Fresh non empty input after the sealed source is an error. */
	memset (&data, 0, sizeof (data)) ;
	data.data_in = in ;
	data.input_frames = 1 ;
	data.data_out = out ;
	data.output_frames = 8 ;
	data.src_ratio = 0.5 ;
	TASK_CHECK (src_process (state, &data) != 0) ;

	src_delete (state) ;

	return 0 ;
} /* case_life_repeated_eof */

static int
case_life_interleaved_instances (void)
{
	SRC_STATE *s1, *s2 ;
	SRC_DATA d1, d2 ;
	long n = 200 ;
	float *in1 = (float *) calloc ((size_t) n, sizeof (float)) ;
	float *in2 = (float *) calloc ((size_t) n, sizeof (float)) ;
	float *o1 = (float *) calloc ((size_t) n, sizeof (float)) ;
	float *o2 = (float *) calloc ((size_t) n, sizeof (float)) ;
	float *r1 = (float *) calloc ((size_t) n, sizeof (float)) ;
	float *r2 = (float *) calloc ((size_t) n, sizeof (float)) ;
	long p1 = 0, p2 = 0, g1 = 0, g2 = 0, guard = 0 ;
	long e1 = (n + 15) / 16, e2 = (n + 3) / 4 ;
	long i ;

	TASK_CHECK (in1 && in2 && o1 && o2 && r1 && r2) ;

	for (i = 0 ; i < n ; i++)
	{
		in1 [i] = (float) sin (0.1 * i) ;
		in2 [i] = (float) cos (0.07 * i) ;
	} ;

	TASK_CHECK (ref_cascade (in1, n, 1, 16, r1) == e1) ;
	TASK_CHECK (ref_cascade (in2, n, 1, 4, r2) == e2) ;

	s1 = src_new (SRC_HALFBAND_DECIMATE, 1, &(int) { 0 }) ;
	s2 = src_new (SRC_HALFBAND_DECIMATE, 1, &(int) { 0 }) ;
	TASK_CHECK (s1 != NULL && s2 != NULL) ;

	while (p1 < n || p2 < n || g1 < e1 || g2 < e2)
	{
		memset (&d1, 0, sizeof (d1)) ;
		d1.data_in = (p1 < n) ? in1 + p1 : NULL ;
		d1.input_frames = (p1 < n) ? ((n - p1 < 5) ? n - p1 : 5) : 0 ;
		d1.data_out = o1 + g1 ;
		d1.output_frames = 2 ;
		d1.end_of_input = (p1 >= n) ;
		d1.src_ratio = 1.0 / 16 ;
		TASK_CHECK (src_process (s1, &d1) == 0) ;
		p1 += d1.input_frames_used ;
		g1 += d1.output_frames_gen ;

		memset (&d2, 0, sizeof (d2)) ;
		d2.data_in = (p2 < n) ? in2 + p2 : NULL ;
		d2.input_frames = (p2 < n) ? ((n - p2 < 3) ? n - p2 : 3) : 0 ;
		d2.data_out = o2 + g2 ;
		d2.output_frames = 1 ;
		d2.end_of_input = (p2 >= n) ;
		d2.src_ratio = 0.25 ;
		TASK_CHECK (src_process (s2, &d2) == 0) ;
		p2 += d2.input_frames_used ;
		g2 += d2.output_frames_gen ;

		TASK_CHECK (++guard < 100000L) ;
	} ;

	TASK_CHECK (g1 == e1 && g2 == e2) ;
	TASK_CHECK (buffers_equal (o1, r1, e1, 1)) ;
	TASK_CHECK (buffers_equal (o2, r2, e2, 1)) ;

	/* Each instance reports its own independent counters. */
	{
		unsigned f1, f2 ;
		uint64_t a1, q1, a2, q2 ;

		TASK_CHECK (src_decimate_get_position (s1, &f1, &a1, &q1) == 0) ;
		TASK_CHECK (src_decimate_get_position (s2, &f2, &a2, &q2) == 0) ;
		TASK_CHECK (f1 == 16 && a1 == (uint64_t) n && q1 == (uint64_t) e1) ;
		TASK_CHECK (f2 == 4 && a2 == (uint64_t) n && q2 == (uint64_t) e2) ;
	} ;

	src_delete (s1) ;
	src_delete (s2) ;

	free (in1) ;
	free (in2) ;
	free (o1) ;
	free (o2) ;
	free (r1) ;
	free (r2) ;

	return 0 ;
} /* case_life_interleaved_instances */

static int
case_life_position_query (void)
{
	SRC_STATE *half, *linear ;
	unsigned factor = 3 ;
	uint64_t accepted = 3, generated = 3 ;
	int err ;

	TASK_CHECK (src_decimate_get_position (NULL, &factor, &accepted, &generated) != 0) ;

	half = src_new (SRC_HALFBAND_DECIMATE, 1, &err) ;
	TASK_CHECK (half != NULL) ;

	TASK_CHECK (src_decimate_get_position (half, NULL, &accepted, &generated) != 0) ;
	TASK_CHECK (src_decimate_get_position (half, &factor, NULL, &generated) != 0) ;
	TASK_CHECK (src_decimate_get_position (half, &factor, &accepted, NULL) != 0) ;

	/* Outputs are untouched by a failed call. */
	factor = 3 ;
	accepted = 3 ;
	generated = 3 ;
	TASK_CHECK (src_decimate_get_position (half, NULL, &accepted, &generated) != 0) ;
	TASK_CHECK (factor == 3 && accepted == 3 && generated == 3) ;

	/* Undecided factor reports three zeroes. */
	TASK_CHECK (src_decimate_get_position (half, &factor, &accepted, &generated) == 0) ;
	TASK_CHECK (factor == 0 && accepted == 0 && generated == 0) ;

	/* Other converter types are rejected. */
	linear = src_new (SRC_LINEAR, 1, &err) ;
	TASK_CHECK (linear != NULL) ;
	TASK_CHECK (src_decimate_get_position (linear, &factor, &accepted, &generated) != 0) ;
	src_delete (linear) ;

	src_delete (half) ;

	return 0 ;
} /* case_life_position_query */

/*-------------------------------------------------------------------------------------
** Registration.
*/

const struct task_case task_cases [] =
{
	/* kernel */
	{ "kernel", "coefficients",			case_kernel_coefficients },
	{ "kernel", "direct_convolution",	case_kernel_direct_convolution },
	{ "kernel", "window_wait",			case_kernel_window_wait },

	/* cascade */
	{ "cascade", "block_reference",		case_cascade_block_reference },
	{ "cascade", "streaming_chunks",	case_cascade_streaming_chunks },
	{ "cascade", "simple_and_callback",	case_cascade_simple_and_callback },
	{ "cascade", "frequency_response",	case_cascade_frequency_response },

	/* lifecycle */
	{ "lifecycle", "window_and_zero_capacity",	case_life_window_and_zero_capacity },
	{ "lifecycle", "clone_independence",		case_life_clone_independence },
	{ "lifecycle", "reset_reselect_factor",		case_life_reset_reselect_factor },
	{ "lifecycle", "illegal_ratio",				case_life_illegal_ratio },
	{ "lifecycle", "repeated_eof",				case_life_repeated_eof },
	{ "lifecycle", "interleaved_instances",		case_life_interleaved_instances },
	{ "lifecycle", "position_query",			case_life_position_query },
} ;

const size_t task_case_count = sizeof (task_cases) / sizeof (task_cases [0]) ;
