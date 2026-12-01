/*
** task_support/compact_stream_test.c
**
** Regression coverage for the explicit forward in-place compact stream
** entry added to libsamplerate (src_compact_new / src_compact_process /
** src_compact_reset / src_compact_delete).
**
** The file only registers the task_cases[] / task_case_count table consumed
** by task_review/driver.c (which supplies main()); all content assertions
** go through TASK_CHECK from task_review/check.h.
**
** Every compact run is compared against a non-overlapping reference
** produced by the real libsamplerate (src_simple) for the same converter,
** channel count, ratio and frames.  Guard zones around the workspace and
** the exact bytes of input frames that were not accepted are checked after
** every call.
*/

#include "samplerate.h"
#include "../src/common.h"	/* SRC_ERR_DATA_OVERLAP / SRC_ERR_NO_ERROR */
#include "../task_review/check.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

#define CST_GUARD_FRAMES	16
#define CST_GUARD_MARKER	(1234567.25f)
#define CST_CANARY			(-98765.4321f)

/*---------------------------------------------------------------------------
** Deterministic interleaved signal.  Smooth multi-tone content so the
** SINC filters exercise their full window while results stay reproducible
** and exactly comparable across runs.
*/
static float
cst_wave (long frame, int ch, int seed)
{	double x = (double) frame ;
	double v ;

	v = 0.52 * sin (2.0 * M_PI * (0.0067 * x + 0.0013 * (ch + 1) + 0.0007 * seed)) ;
	v += 0.27 * sin (2.0 * M_PI * (0.0203 * x + 0.0029 * (ch + 1) + 0.0011 * seed)) ;
	v += 0.13 * cos (2.0 * M_PI * (0.0417 * x + 0.0041 * (ch + 1))) ;

	return (float) v ;
}

static void
cst_fill_recording (float *in, long frames, int ch, int seed)
{	long i ;
	int c ;

	for (i = 0 ; i < frames ; i++)
		for (c = 0 ; c < ch ; c++)
			in [(size_t) i * ch + c] = cst_wave (i, c, seed) ;
}

/*---------------------------------------------------------------------------
** Non-overlapping reference through the real library.  Returns the number
** of generated frames; *err receives the src_simple result.
*/
static long
cst_reference (int conv, int ch, double ratio, const float *in, long n,
				float *out, long out_cap, long *err)
{	SRC_DATA d ;

	memset (&d, 0, sizeof (d)) ;
	d.data_in = (float *) in ;
	d.data_out = out ;
	d.input_frames = n ;
	d.output_frames = out_cap ;
	d.src_ratio = ratio ;
	d.end_of_input = 1 ;

	*err = (long) src_simple (&d, conv, ch) ;
	return d.output_frames_gen ;
}

/* Exact sample comparison over the first `frames` frames.  Returns 1 on
** success and records every mismatch through task_check().
*/
static int
cst_compare_exact (const float *got, long got_frames, const float *ref,
					long ref_frames, int ch, const char *tag)
{	long n, bad = 0, i ;
	double maxdiff = 0.0 ;

	if (!task_check (got_frames == ref_frames, "output frame count matches reference",
						__FILE__, __LINE__))
		return 0 ;

	n = got_frames < ref_frames ? got_frames : ref_frames ;
	for (i = 0 ; i < n * ch ; i++)
	{	double dd = fabs ((double) got [i] - (double) ref [i]) ;
		if (dd > maxdiff)
			maxdiff = dd ;
		if (got [i] != ref [i])
			bad++ ;
	}

	if (!task_check (bad == 0, tag, __FILE__, __LINE__))
	{	fprintf (stderr, "    [%s] mismatching floats=%ld maxdiff=%.3g "
					"got=%ld ref=%ld ch=%d\n", tag, bad, maxdiff, got_frames, ref_frames, ch) ;
		return 0 ;
		} ;

	return 1 ;
}

/*---------------------------------------------------------------------------
** Guarded workspace: the caller sees `ws` with `ws_frames` usable frames;
** CST_GUARD_FRAMES frames of marker float on each side must never change.
*/
typedef struct
{	float	*storage ;	/* full allocation */
	float	*ws ;		/* usable base */
	long	ws_frames ;
	int		ch ;
} CstWs ;

static int
cst_ws_alloc (CstWs *g, long ws_frames, int ch)
{	size_t total = (size_t) (CST_GUARD_FRAMES + ws_frames + CST_GUARD_FRAMES) * (size_t) ch ;
	size_t i ;

	g->storage = (float *) malloc (total * sizeof (float)) ;
	if (g->storage == NULL)
		return 0 ;
	for (i = 0 ; i < total ; i++)
		g->storage [i] = CST_GUARD_MARKER ;

	g->ws = g->storage + (size_t) CST_GUARD_FRAMES * (size_t) ch ;
	g->ws_frames = ws_frames ;
	g->ch = ch ;
	return 1 ;
}

static void
cst_ws_free (CstWs *g)
{	free (g->storage) ;
	g->storage = NULL ;
	g->ws = NULL ;
}

/* Count corrupted guard floats on both boundaries. */
static long
cst_guard_bad (const CstWs *g)
{	long bad = 0, i ;
	const float *tail = g->ws + (size_t) g->ws_frames * (size_t) g->ch ;

	for (i = 0 ; i < (long) CST_GUARD_FRAMES * g->ch ; i++)
	{	if (g->storage [i] != CST_GUARD_MARKER)
			bad++ ;
		if (tail [i] != CST_GUARD_MARKER)
			bad++ ;
	}
	return bad ;
}

/* Verify that workspace frames [off, off+frames) equal the expected
** interleaved array.  Returns the number of differing floats.
*/
static long
cst_region_mismatch (const float *ws, long off, long frames, int ch,
						const float *expected)
{	long i, bad = 0 ;
	for (i = 0 ; i < frames * ch ; i++)
		if (ws [(size_t) off * ch + i] != expected [i])
			bad++ ;
	return bad ;
}

/*---------------------------------------------------------------------------
** Streaming driver.
**
** Drives a whole recording through one compact handle using a guarded
** workspace.  Recording frames are presented in `chunk`-sized pieces at
** `in_off`; output is offered in `slot`-frame windows at `out_off`
** (these ranges are allowed to overlap).  A SRC_COMPACT_NEED_OUTPUT_SPACE
** result triggers a retry that re-presents the unaccepted remainder at
** its advanced offset and uses a non-overlapping safe window located
** just after the presented segment.  Every delivered frame is copied into
** `got` in stream order.  Guard and unaccepted-input sentinels are
** checked after every compact call.
*/
typedef struct
{	int		conv ;
	int		ch ;
	int		seed ;
	double	ratio ;
	const float	*in ;
	long	n ;

	long	stage ;		/* compact handle staging capacity (frames) */
	long	ws_frames ;	/* usable workspace capacity */
	long	chunk ;		/* max recording frames per presented segment (0 => all) */
	long	slot ;		/* primary output capacity per call (0 => all room) */
	long	in_off ;	/* primary input offset */
	long	out_off ;	/* primary output offset */

	SRC_COMPACT_STATE *external_cs ; /* if non-NULL, reuse and do not delete */

	float	*got ;
	long	got_cap ;
	long	got_n ;

	long	need_events ;
	long	calls ;
	long	max_primary_delivered ;
	long	guard_bad ;
	long	live_bad ;
	long	retry_events ;
	int		rc_last ;
} CstRun ;

static int
cst_run_session (CstRun *r)
{	CstWs	g ;
	SRC_COMPACT_STATE *cs ;
	int		cs_err = 0 ;
	long	pos = 0 ;			/* recording frames accepted so far */
	long	iter = 0 ;
	int		owns_cs ;

	memset (&g, 0, sizeof (g)) ;
	if (!cst_ws_alloc (&g, r->ws_frames, r->ch))
		return 2 ;

	if (r->external_cs != NULL)
	{	cs = r->external_cs ;
		owns_cs = 0 ;
	}
	else
	{	cs = src_compact_new (r->conv, r->ch, r->stage, &cs_err) ;
		if (cs == NULL)
		{	cst_ws_free (&g) ;
			return 3 ;
		} ;
		owns_cs = 1 ;
		} ;

	r->got_n = 0 ;
	r->need_events = 0 ;
	r->calls = 0 ;
	r->max_primary_delivered = 0 ;
	r->guard_bad = 0 ;
	r->live_bad = 0 ;
	r->retry_events = 0 ;
	r->rc_last = SRC_COMPACT_OK ;

	for (iter = 0 ; iter < 200000 ; iter++)
	{	long	clen ;
		int		eof ;
		int		drain_round ;
		SRC_COMPACT_DATA d ;
		long	accepted_total ;

		drain_round = (pos >= r->n) ;
		if (drain_round)
		{	/* Drain the converter after the final segment was submitted. */
			clen = 0 ;
			eof = 1 ;
		}
		else
		{	clen = (r->chunk > 0) ? r->chunk : (r->n - pos) ;
			if (clen > r->n - pos)
				clen = r->n - pos ;
			memcpy (g.ws + (size_t) r->in_off * r->ch,
					r->in + (size_t) pos * r->ch,
					(size_t) clen * r->ch * sizeof (float)) ;
			eof = (pos + clen >= r->n) ? 1 : 0 ;
		} ;

		memset (&d, 0, sizeof (d)) ;
		d.workspace = g.ws ;
		d.workspace_frames = r->ws_frames ;
		d.input_offset = r->in_off ;
		d.input_frames = clen ;
		d.output_offset = r->out_off ;
		{	long room = r->ws_frames - r->out_off ;
			long want_slot = drain_round ? ((r->slot > 0) ? r->slot : 32) : r->slot ;
			d.output_capacity = (want_slot > 0 && want_slot < room) ? want_slot : room ;
		} ;
		d.src_ratio = r->ratio ;
		d.end_of_input = eof ;

		r->rc_last = src_compact_process (cs, &d) ;
		r->calls++ ;
		if (d.output_delivered > r->max_primary_delivered)
			r->max_primary_delivered = d.output_delivered ;
		if (r->rc_last != SRC_COMPACT_OK &&
				r->rc_last != SRC_COMPACT_NEED_OUTPUT_SPACE)
		{	if (owns_cs)
				src_compact_delete (cs) ;
			cst_ws_free (&g) ;
			return 4 ;
		} ;

		if (d.output_delivered > 0)
		{	if (!task_check (r->got_n + d.output_delivered <= r->got_cap,
					"accumulator capacity", __FILE__, __LINE__))
			{	if (owns_cs) src_compact_delete (cs) ; cst_ws_free (&g) ; return 1 ; } ;
			memcpy (r->got + (size_t) r->got_n * r->ch,
					g.ws + (size_t) d.output_offset * r->ch,
					(size_t) d.output_delivered * r->ch * sizeof (float)) ;
			r->got_n += d.output_delivered ;
		} ;

		/* Sentinels: boundary guards and the unaccepted input suffix. */
		r->guard_bad += cst_guard_bad (&g) ;
		if (clen > 0 && d.input_accepted < clen)
		{	const float *exp = r->in + (size_t) (pos + d.input_accepted) * r->ch ;
			r->live_bad += cst_region_mismatch (g.ws,
					r->in_off + d.input_accepted,
					clen - d.input_accepted, r->ch, exp) ;
		} ;

		accepted_total = d.input_accepted ;

		if (r->rc_last == SRC_COMPACT_NEED_OUTPUT_SPACE)
		{	long	A = d.input_accepted ;
			long	safe_off = r->in_off + clen ;
			SRC_COMPACT_DATA d2 ;
			long	safe_cap = r->ws_frames - safe_off ;

			r->need_events++ ;

			if (A < clen && safe_cap > 0)
			{	r->retry_events++ ;
				memset (&d2, 0, sizeof (d2)) ;
				d2.workspace = g.ws ;
				d2.workspace_frames = r->ws_frames ;
				d2.input_offset = r->in_off + A ;
				d2.input_frames = clen - A ;
				d2.output_offset = safe_off ;
				d2.output_capacity = safe_cap ;
				d2.src_ratio = r->ratio ;
				d2.end_of_input = eof ;

				r->rc_last = src_compact_process (cs, &d2) ;
				r->calls++ ;
				if (r->rc_last != SRC_COMPACT_OK &&
						r->rc_last != SRC_COMPACT_NEED_OUTPUT_SPACE)
				{	if (owns_cs) src_compact_delete (cs) ; cst_ws_free (&g) ; return 5 ; } ;

				if (d2.output_delivered > 0)
				{	if (!task_check (r->got_n + d2.output_delivered <= r->got_cap,
						"retry accumulator capacity", __FILE__, __LINE__))
					{	if (owns_cs) src_compact_delete (cs) ; cst_ws_free (&g) ; return 1 ; } ;
					memcpy (r->got + (size_t) r->got_n * r->ch,
							g.ws + (size_t) d2.output_offset * r->ch,
							(size_t) d2.output_delivered * r->ch * sizeof (float)) ;
					r->got_n += d2.output_delivered ;
				} ;

				r->guard_bad += cst_guard_bad (&g) ;
				if (d2.input_accepted < clen - A)
				{	const float *exp = r->in + (size_t) (pos + A + d2.input_accepted) * r->ch ;
					r->live_bad += cst_region_mismatch (g.ws,
							r->in_off + A + d2.input_accepted,
							(clen - A) - d2.input_accepted, r->ch, exp) ;
				} ;

				accepted_total += d2.input_accepted ;

				/* A second block on the safe window would be a driver bug;
				** record it as a sentinel failure via live/guard counters. */
				if (r->rc_last == SRC_COMPACT_NEED_OUTPUT_SPACE)
					r->guard_bad += 1000000 ;
			} ;
		} ;

		pos += accepted_total ;

		/* Only an idle zero-input drain round marks completion; feed rounds
		** may have filled a small slot with output still pending. */
		if (drain_round && r->rc_last == SRC_COMPACT_OK && d.output_delivered == 0)
			break ;
	} ;

	if (iter >= 200000)
		return 6 ;

	if (owns_cs)
		src_compact_delete (cs) ;
	cst_ws_free (&g) ;
	return 0 ;
}

/*---------------------------------------------------------------------------
** Small helpers shared by cases.
*/
static float *
cst_alloc_recording (long n, int ch, int seed)
{	float *in = (float *) malloc ((size_t) n * ch * sizeof (float)) ;
	if (in != NULL)
		cst_fill_recording (in, n, ch, seed) ;
	return in ;
}

/* Run a CstRun and assert the universal sentinel invariants. */
static int
cst_run_and_check (CstRun *r, const char *tag, long refn, const float *ref)
{	TASK_CHECK (cst_run_session (r) == 0) ;
	TASK_CHECK (r->guard_bad == 0) ;
	TASK_CHECK (r->live_bad == 0) ;
	TASK_CHECK (cst_compare_exact (r->got, r->got_n, ref, refn, r->ch, tag)) ;
	return 0 ;
}

/*===========================================================================
** normal group
*/

static int
case_normal_same_start_big (void)
{	enum { CH = 2, N = 512 } ;
	const double ratio = 0.75 ;
	long ref_cap = N + 1024, refn = 0, err = -1 ;
	float *in = cst_alloc_recording (N, CH, 11) ;
	float *ref = (float *) malloc ((size_t) ref_cap * CH * sizeof (float)) ;
	float *got = (float *) malloc ((size_t) ref_cap * CH * sizeof (float)) ;
	CstRun r ;

	TASK_CHECK (in != NULL && ref != NULL && got != NULL) ;
	refn = cst_reference (SRC_SINC_FASTEST, CH, ratio, in, N, ref, ref_cap, &err) ;
	TASK_CHECK (err == 0) ;
	TASK_CHECK (refn > 0 && refn <= ref_cap) ;

	memset (&r, 0, sizeof (r)) ;
	r.conv = SRC_SINC_FASTEST ; r.ch = CH ; r.seed = 11 ; r.ratio = ratio ;
	r.in = in ; r.n = N ;
	r.stage = 128 ; r.ws_frames = N + 128 ;
	r.chunk = 0 ; r.slot = 0 ; r.in_off = 0 ; r.out_off = 0 ;
	r.got_cap = ref_cap ; r.got = got ;

	TASK_CHECK (cst_run_and_check (&r, "normal-same-start-big", refn, ref) == 0) ;
	TASK_CHECK (r.need_events == 0) ;
	TASK_CHECK (r.calls >= 2) ;

	free (got) ; free (ref) ; free (in) ;
	return 0 ;
}

static int
case_normal_offset_partial_overlap (void)
{	enum { CH = 2, N = 384, IN_OFF = 40 } ;
	const double ratio = 0.5 ;
	long ref_cap = N + 1024, refn = 0, err = -1 ;
	float *in = cst_alloc_recording (N, CH, 12) ;
	float *ref = (float *) malloc ((size_t) ref_cap * CH * sizeof (float)) ;
	float *got = (float *) malloc ((size_t) ref_cap * CH * sizeof (float)) ;
	CstRun r ;

	TASK_CHECK (in != NULL && ref != NULL && got != NULL) ;
	refn = cst_reference (SRC_SINC_FASTEST, CH, ratio, in, N, ref, ref_cap, &err) ;
	TASK_CHECK (err == 0 && refn > 0) ;

	/* Output starts at frame 0, input at frame 40: the output slot range
	** physically overlaps the input segment, but every input frame is
	** accepted into the filter staging before output is written. */
	memset (&r, 0, sizeof (r)) ;
	r.conv = SRC_SINC_FASTEST ; r.ch = CH ; r.seed = 12 ; r.ratio = ratio ;
	r.in = in ; r.n = N ;
	r.stage = 96 ; r.ws_frames = IN_OFF + N + 128 ;
	r.chunk = 0 ; r.slot = 0 ; r.in_off = IN_OFF ; r.out_off = 0 ;
	r.got_cap = ref_cap ; r.got = got ;

	TASK_CHECK (cst_run_and_check (&r, "normal-offset-partial-overlap", refn, ref) == 0) ;
	TASK_CHECK (r.need_events == 0) ;

	free (got) ; free (ref) ; free (in) ;
	return 0 ;
}

static int
case_normal_converter_channel_ratio_matrix (void)
{	static const int convs [] =
	{	SRC_SINC_BEST_QUALITY, SRC_SINC_MEDIUM_QUALITY, SRC_SINC_FASTEST } ;
	static const int chs [] = { 1, 2, 3, 4, 6, 8 } ;
	static const double ratios [] = { 0.5, 0.75, 1.0 } ;
	enum { N = 192 } ;
	unsigned ci, chi, ri ;

	for (ci = 0 ; ci < sizeof (convs) / sizeof (convs [0]) ; ci++)
		for (chi = 0 ; chi < sizeof (chs) / sizeof (chs [0]) ; chi++)
			for (ri = 0 ; ri < sizeof (ratios) / sizeof (ratios [0]) ; ri++)
			{	int conv = convs [ci], ch = chs [chi] ;
				double ratio = ratios [ri] ;
				long cap = N + 1024, refn = 0, err = -1 ;
				int seed = 100 + (int) ci * 7 + (int) chi * 13 + (int) ri * 17 ;
				float *in = cst_alloc_recording (N, ch, seed) ;
				float *ref = (float *) malloc ((size_t) cap * ch * sizeof (float)) ;
				float *got = (float *) malloc ((size_t) cap * ch * sizeof (float)) ;
				CstRun r ;

				TASK_CHECK (in != NULL && ref != NULL && got != NULL) ;
				refn = cst_reference (conv, ch, ratio, in, N, ref, cap, &err) ;
				TASK_CHECK (err == 0) ;
				TASK_CHECK (refn > 0 && refn <= cap) ;

				memset (&r, 0, sizeof (r)) ;
				r.conv = conv ; r.ch = ch ; r.seed = seed ; r.ratio = ratio ;
				r.in = in ; r.n = N ;
				r.stage = 64 ; r.ws_frames = N + 256 ;
				r.chunk = 0 ; r.slot = 0 ; r.in_off = 0 ; r.out_off = 0 ;
				r.got_cap = cap ; r.got = got ;

				TASK_CHECK (cst_run_session (&r) == 0) ;
				TASK_CHECK (r.guard_bad == 0) ;
				TASK_CHECK (r.live_bad == 0) ;
				TASK_CHECK (cst_compare_exact (got, r.got_n, ref, refn, ch,
							"matrix-conv-ch-ratio")) ;

				free (got) ; free (ref) ; free (in) ;
			} ;

	return 0 ;
}

static int
case_normal_big_workspace_vs_reused_small (void)
{	enum { CH = 2, N = 600 } ;
	const double ratio = 0.75 ;
	long cap = N + 1024, refn = 0, err = -1 ;
	float *in = cst_alloc_recording (N, CH, 23) ;
	float *ref = (float *) malloc ((size_t) cap * CH * sizeof (float)) ;
	float *big_got = (float *) malloc ((size_t) cap * CH * sizeof (float)) ;
	float *small_over_got = (float *) malloc ((size_t) cap * CH * sizeof (float)) ;
	float *small_sep_got = (float *) malloc ((size_t) cap * CH * sizeof (float)) ;
	CstRun rb, rs1, rs2 ;

	TASK_CHECK (in && ref && big_got && small_over_got && small_sep_got) ;
	refn = cst_reference (SRC_SINC_FASTEST, CH, ratio, in, N, ref, cap, &err) ;
	TASK_CHECK (err == 0 && refn > 0) ;

	/* (a) One large workspace handed to the entry with a big slot. */
	memset (&rb, 0, sizeof (rb)) ;
	rb.conv = SRC_SINC_FASTEST ; rb.ch = CH ; rb.ratio = ratio ; rb.in = in ; rb.n = N ;
	rb.stage = 256 ; rb.ws_frames = N + 256 ;
	rb.chunk = 0 ; rb.slot = 0 ; rb.in_off = 0 ; rb.out_off = 0 ;
	rb.got_cap = cap ; rb.got = big_got ;
	TASK_CHECK (cst_run_and_check (&rb, "big-workspace", refn, ref) == 0) ;

	/* (b) Small workspace continuously reused with tiny chunks/slots and
	** overlapping same-start geometry; the engine must recover from
	** SRC_COMPACT_NEED_OUTPUT_SPACE via a non-overlapping window. */
	memset (&rs1, 0, sizeof (rs1)) ;
	rs1.conv = SRC_SINC_FASTEST ; rs1.ch = CH ; rs1.ratio = ratio ; rs1.in = in ; rs1.n = N ;
	rs1.stage = 4 ; rs1.ws_frames = 192 ;
	rs1.chunk = 24 ; rs1.slot = 5 ; rs1.in_off = 0 ; rs1.out_off = 0 ;
	rs1.got_cap = cap ; rs1.got = small_over_got ;
	TASK_CHECK (cst_run_and_check (&rs1, "small-reuse-overlap", refn, ref) == 0) ;
	TASK_CHECK (rs1.need_events >= 1) ;
	TASK_CHECK (rs1.retry_events >= 1) ;
	TASK_CHECK (rs1.calls > N / 24) ;

	/* (c) Same small reuse but with separate input/output regions. */
	memset (&rs2, 0, sizeof (rs2)) ;
	rs2.conv = SRC_SINC_FASTEST ; rs2.ch = CH ; rs2.ratio = ratio ; rs2.in = in ; rs2.n = N ;
	rs2.stage = 3 ; rs2.ws_frames = 128 ;
	rs2.chunk = 16 ; rs2.slot = 4 ; rs2.in_off = 0 ; rs2.out_off = 64 ;
	rs2.got_cap = cap ; rs2.got = small_sep_got ;
	TASK_CHECK (cst_run_and_check (&rs2, "small-reuse-separated", refn, ref) == 0) ;
	TASK_CHECK (rs2.need_events == 0) ;

	/* The three independent runs must agree sample for sample. */
	TASK_CHECK (cst_compare_exact (small_over_got, rs1.got_n, big_got, rb.got_n, CH,
				"small-overlap-vs-big")) ;
	TASK_CHECK (cst_compare_exact (small_sep_got, rs2.got_n, big_got, rb.got_n, CH,
				"small-separated-vs-big")) ;

	free (small_sep_got) ; free (small_over_got) ; free (big_got) ;
	free (ref) ; free (in) ;
	return 0 ;
}

/*===========================================================================
** boundary group
*/

static int
case_boundary_zero_output_capacity (void)
{	enum { CH = 1, N = 64, WS = 128 } ;
	const double ratio = 1.0 ;
	long cap = N + 1024, refn = 0, err = -1 ;
	float *in = cst_alloc_recording (N, CH, 31) ;
	float *ref = (float *) malloc ((size_t) cap * CH * sizeof (float)) ;
	float *got = (float *) malloc ((size_t) cap * CH * sizeof (float)) ;
	CstWs g ;
	SRC_COMPACT_STATE *cs ;
	SRC_COMPACT_DATA d ;
	float *snap ;
	int cerr = 0 ;
	CstRun r ;

	TASK_CHECK (in && ref && got) ;
	refn = cst_reference (SRC_SINC_FASTEST, CH, ratio, in, N, ref, cap, &err) ;
	TASK_CHECK (err == 0 && refn > 0) ;

	TASK_CHECK (cst_ws_alloc (&g, WS, CH)) ;
	memcpy (g.ws, in, (size_t) N * CH * sizeof (float)) ;
	snap = (float *) malloc ((size_t) WS * CH * sizeof (float)) ;
	TASK_CHECK (snap != NULL) ;
	memcpy (snap, g.ws, (size_t) WS * CH * sizeof (float)) ;

	cs = src_compact_new (SRC_SINC_FASTEST, CH, 16, &cerr) ;
	TASK_CHECK (cs != NULL && cerr == SRC_COMPACT_OK) ;

	memset (&d, 0, sizeof (d)) ;
	d.workspace = g.ws ; d.workspace_frames = WS ;
	d.input_offset = 0 ; d.input_frames = N ;
	d.output_offset = 0 ; d.output_capacity = 0 ;
	d.src_ratio = ratio ; d.end_of_input = 0 ;
	TASK_CHECK (src_compact_process (cs, &d) == SRC_COMPACT_OK) ;
	TASK_CHECK (d.status == SRC_COMPACT_OK) ;
	TASK_CHECK (d.input_accepted == 0 && d.output_delivered == 0) ;
	TASK_CHECK (memcmp (snap, g.ws, (size_t) WS * CH * sizeof (float)) == 0) ;
	TASK_CHECK (cst_guard_bad (&g) == 0) ;

	/* The zero-cap call must not have advanced state: a full session on the
	** same handle still matches the reference. */
	memset (&r, 0, sizeof (r)) ;
	r.conv = SRC_SINC_FASTEST ; r.ch = CH ; r.ratio = ratio ; r.in = in ; r.n = N ;
	r.stage = 16 ; r.ws_frames = WS ; r.chunk = 0 ; r.slot = 0 ;
	r.in_off = 0 ; r.out_off = 0 ; r.got_cap = cap ; r.got = got ;
	r.external_cs = cs ;
	TASK_CHECK (cst_run_and_check (&r, "after-zero-cap", refn, ref) == 0) ;

	src_compact_delete (cs) ;
	free (snap) ; cst_ws_free (&g) ;
	free (got) ; free (ref) ; free (in) ;
	return 0 ;
}

static int
case_boundary_illegal_parameters (void)
{	CstWs g ;
	SRC_COMPACT_STATE *cs ;
	SRC_COMPACT_DATA d ;
	float *snap ;
	int cerr = 0 ;
	long i ;

	/* ---- creation-time rejection ---- */
	TASK_CHECK (src_compact_new (SRC_ZERO_ORDER_HOLD, 1, 8, &cerr) == NULL) ;
	TASK_CHECK (cerr == SRC_COMPACT_ERR_BAD_CONVERTER) ;
	TASK_CHECK (src_compact_new (SRC_LINEAR, 2, 8, &cerr) == NULL) ;
	TASK_CHECK (cerr == SRC_COMPACT_ERR_BAD_CONVERTER) ;
	TASK_CHECK (src_compact_new (99, 1, 8, &cerr) == NULL) ;
	TASK_CHECK (cerr == SRC_COMPACT_ERR_BAD_CONVERTER) ;
	TASK_CHECK (src_compact_new (SRC_SINC_FASTEST, 0, 8, &cerr) == NULL) ;
	TASK_CHECK (cerr == SRC_COMPACT_ERR_BAD_CHANNELS) ;
	TASK_CHECK (src_compact_new (SRC_SINC_FASTEST, 9, 8, &cerr) == NULL) ;
	TASK_CHECK (cerr == SRC_COMPACT_ERR_BAD_CHANNELS) ;
	TASK_CHECK (src_compact_new (SRC_SINC_FASTEST, -1, 8, &cerr) == NULL) ;
	TASK_CHECK (cerr == SRC_COMPACT_ERR_BAD_CHANNELS) ;
	TASK_CHECK (src_compact_new (SRC_SINC_FASTEST, 2, 0, &cerr) == NULL) ;
	TASK_CHECK (cerr == SRC_COMPACT_ERR_BAD_STAGE) ;
	TASK_CHECK (src_compact_new (SRC_SINC_FASTEST, 2, -4, &cerr) == NULL) ;
	TASK_CHECK (cerr == SRC_COMPACT_ERR_BAD_STAGE) ;

	cs = src_compact_new (SRC_SINC_FASTEST, 2, 8, &cerr) ;
	TASK_CHECK (cs != NULL && cerr == SRC_COMPACT_OK) ;

	/* ---- null pointers ---- */
	TASK_CHECK (src_compact_process (NULL, &d) == SRC_COMPACT_ERR_NULL_STATE) ;
	TASK_CHECK (src_compact_process (cs, NULL) == SRC_COMPACT_ERR_NULL_DATA) ;

	/* ---- no-write battery on a canary workspace ---- */
	TASK_CHECK (cst_ws_alloc (&g, 128, 2)) ;
	for (i = 0 ; i < 128 * 2 ; i++)
		g.ws [i] = CST_CANARY ;
	snap = (float *) malloc ((size_t) 128 * 2 * sizeof (float)) ;
	TASK_CHECK (snap != NULL) ;
	memcpy (snap, g.ws, (size_t) 128 * 2 * sizeof (float)) ;

	memset (&d, 0, sizeof (d)) ;
	d.workspace = NULL ; d.workspace_frames = 128 ;
	d.input_offset = 0 ; d.input_frames = 16 ;
	d.output_offset = 0 ; d.output_capacity = 16 ;
	d.src_ratio = 0.75 ;
	TASK_CHECK (src_compact_process (cs, &d) == SRC_COMPACT_ERR_BAD_PTR) ;

	d.workspace = g.ws ;
	d.workspace_frames = -1 ;
	TASK_CHECK (src_compact_process (cs, &d) == SRC_COMPACT_ERR_BAD_OFFSET) ;
	d.workspace_frames = 128 ;
	d.input_offset = -1 ;
	TASK_CHECK (src_compact_process (cs, &d) == SRC_COMPACT_ERR_BAD_OFFSET) ;
	d.input_offset = 0 ; d.input_frames = -1 ;
	TASK_CHECK (src_compact_process (cs, &d) == SRC_COMPACT_ERR_BAD_OFFSET) ;
	d.input_frames = 16 ;
	d.output_offset = -2 ;
	TASK_CHECK (src_compact_process (cs, &d) == SRC_COMPACT_ERR_BAD_OFFSET) ;
	d.output_offset = 0 ; d.output_capacity = -3 ;
	TASK_CHECK (src_compact_process (cs, &d) == SRC_COMPACT_ERR_BAD_OFFSET) ;
	d.output_capacity = 16 ;

	d.input_offset = 60 ; d.input_frames = 10 ; /* 70 > 128? no: 70<=128 */
	d.input_offset = 120 ; d.input_frames = 10 ;  /* 130 > 128 */
	TASK_CHECK (src_compact_process (cs, &d) == SRC_COMPACT_ERR_WORKSPACE_RANGE) ;
	d.input_offset = 0 ; d.input_frames = 16 ;
	d.output_offset = 120 ; d.output_capacity = 10 ; /* 130 > 128 */
	TASK_CHECK (src_compact_process (cs, &d) == SRC_COMPACT_ERR_WORKSPACE_RANGE) ;
	d.output_offset = 0 ; d.output_capacity = 16 ;
	d.input_offset = 1000 ; d.input_frames = 1 ;
	TASK_CHECK (src_compact_process (cs, &d) == SRC_COMPACT_ERR_WORKSPACE_RANGE) ;
	d.input_offset = 0 ; d.input_frames = 16 ;

	d.src_ratio = 0.49 ;
	TASK_CHECK (src_compact_process (cs, &d) == SRC_COMPACT_ERR_BAD_RATIO) ;
	d.src_ratio = 1.01 ;
	TASK_CHECK (src_compact_process (cs, &d) == SRC_COMPACT_ERR_BAD_RATIO) ;
	d.src_ratio = -0.5 ;
	TASK_CHECK (src_compact_process (cs, &d) == SRC_COMPACT_ERR_BAD_RATIO) ;
	d.src_ratio = 0.0 / 0.0 ; /* NaN */
	TASK_CHECK (src_compact_process (cs, &d) == SRC_COMPACT_ERR_BAD_RATIO) ;
	d.src_ratio = 1.0 / 0.0 ; /* +inf */
	TASK_CHECK (src_compact_process (cs, &d) == SRC_COMPACT_ERR_BAD_RATIO) ;
	d.src_ratio = 0.75 ;

	/* Nothing rejected above may have touched the workspace or guards. */
	TASK_CHECK (memcmp (snap, g.ws, (size_t) 128 * 2 * sizeof (float)) == 0) ;
	TASK_CHECK (cst_guard_bad (&g) == 0) ;
	free (snap) ;
	cst_ws_free (&g) ;

	/* Error strings are available. */
	TASK_CHECK (src_compact_strerror (SRC_COMPACT_OK) != NULL) ;
	TASK_CHECK (src_compact_strerror (SRC_COMPACT_NEED_OUTPUT_SPACE) != NULL) ;
	TASK_CHECK (src_compact_strerror (SRC_COMPACT_ERR_WORKSPACE_RANGE) != NULL) ;

	/* The pristine handle still runs a valid session and matches reference. */
	{	enum { CH = 2, N = 96 } ;
		long cap = N + 1024, refn = 0, err = -1 ;
		float *in = cst_alloc_recording (N, CH, 41) ;
		float *ref = (float *) malloc ((size_t) cap * CH * sizeof (float)) ;
		float *got = (float *) malloc ((size_t) cap * CH * sizeof (float)) ;
		CstRun r ;
		TASK_CHECK (in && ref && got) ;
		refn = cst_reference (SRC_SINC_FASTEST, CH, 0.75, in, N, ref, cap, &err) ;
		TASK_CHECK (err == 0 && refn > 0) ;
		memset (&r, 0, sizeof (r)) ;
		r.ch = CH ; r.ratio = 0.75 ; r.in = in ; r.n = N ;
		r.stage = 8 ; r.ws_frames = N + 64 ; r.chunk = 0 ; r.slot = 0 ;
		r.in_off = 0 ; r.out_off = 0 ; r.got_cap = cap ; r.got = got ;
		r.external_cs = cs ;
		TASK_CHECK (cst_run_and_check (&r, "after-rejections", refn, ref) == 0) ;
		free (got) ; free (ref) ; free (in) ;
	} ;

	src_compact_delete (cs) ;

	/* A ratio change inside one fixed-ratio session is rejected. */
	{	CstWs g2 ;
		SRC_COMPACT_STATE *cs2 = src_compact_new (SRC_SINC_FASTEST, 1, 8, &cerr) ;
		SRC_COMPACT_DATA d2 ;
		float in [64] ;
		long k ;
		TASK_CHECK (cs2 != NULL) ;
		for (k = 0 ; k < 64 ; k++)
			in [k] = cst_wave (k, 0, 3) ;
		TASK_CHECK (cst_ws_alloc (&g2, 128, 1)) ;
		memcpy (g2.ws, in, sizeof (in)) ;
		memset (&d2, 0, sizeof (d2)) ;
		d2.workspace = g2.ws ; d2.workspace_frames = 128 ;
		d2.input_offset = 0 ; d2.input_frames = 64 ;
		d2.output_offset = 0 ; d2.output_capacity = 64 ;
		d2.src_ratio = 0.75 ; d2.end_of_input = 1 ;
		TASK_CHECK (src_compact_process (cs2, &d2) == SRC_COMPACT_OK) ;
		d2.src_ratio = 0.5 ;
		TASK_CHECK (src_compact_process (cs2, &d2) == SRC_COMPACT_ERR_BAD_RATIO) ;
		cst_ws_free (&g2) ;
		src_compact_delete (cs2) ;
	} ;

	return 0 ;
}

static int
case_boundary_need_space_retry (void)
{	enum { CH = 1, N = 200, WS = 160 } ;
	const double ratio = 0.75 ;
	long cap = N + 1024, refn = 0, err = -1 ;
	float *in = cst_alloc_recording (N, CH, 51) ;
	float *ref = (float *) malloc ((size_t) cap * CH * sizeof (float)) ;
	float *got = (float *) malloc ((size_t) cap * CH * sizeof (float)) ;
	CstWs g ;
	SRC_COMPACT_STATE *cs ;
	SRC_COMPACT_DATA d ;
	float snap [16] ;
	int cerr = 0 ;
	CstRun r ;

	TASK_CHECK (in && ref && got) ;
	refn = cst_reference (SRC_SINC_FASTEST, CH, ratio, in, N, ref, cap, &err) ;
	TASK_CHECK (err == 0 && refn == 150) ; /* N * 0.75 for this signal length */

	TASK_CHECK (cst_ws_alloc (&g, WS, CH)) ;
	cs = src_compact_new (SRC_SINC_FASTEST, CH, 8, &cerr) ;
	TASK_CHECK (cs != NULL && cerr == 0) ;

	/* Call 1: prime the filter with 120 frames behind an 8-frame slot. */
	memcpy (g.ws, in, 120 * CH * sizeof (float)) ;
	memset (&d, 0, sizeof (d)) ;
	d.workspace = g.ws ; d.workspace_frames = WS ;
	d.input_offset = 0 ; d.input_frames = 120 ;
	d.output_offset = 0 ; d.output_capacity = 8 ;
	d.src_ratio = ratio ; d.end_of_input = 0 ;
	TASK_CHECK (src_compact_process (cs, &d) == SRC_COMPACT_OK) ;
	TASK_CHECK (d.input_accepted == 120) ;
	TASK_CHECK (d.output_delivered == 8) ;
	TASK_CHECK (memcmp (g.ws, ref, 8 * CH * sizeof (float)) == 0) ;

	/* Call 2: a fresh 16-frame chunk at the same overlapping start while
	** the filter still holds rich staging.  The layout cannot extend
	** without clobbering live input -> recoverable space status, nothing
	** accepted or delivered, and the retained chunk stays untouched. */
	memcpy (g.ws, in + 120 * CH, 16 * CH * sizeof (float)) ;
	memcpy (snap, g.ws, sizeof (snap)) ;
	d.input_frames = 16 ;
	TASK_CHECK (src_compact_process (cs, &d) == SRC_COMPACT_NEED_OUTPUT_SPACE) ;
	TASK_CHECK (d.status == SRC_COMPACT_NEED_OUTPUT_SPACE) ;
	TASK_CHECK (d.input_accepted == 0) ;
	TASK_CHECK (d.output_delivered == 0) ;
	TASK_CHECK (memcmp (g.ws, snap, sizeof (snap)) == 0) ;
	/* Call 1's eight output frames were already verified against ref[0..8)
	** before the new chunk reused this same workspace prefix. */
	TASK_CHECK (cst_guard_bad (&g) == 0) ;

	/* Call 3: retry the same retained segment through a non-overlapping
	** window at frame 16.  The eight parked frames are delivered first and
	** must equal reference frames 8..15. */
	d.input_offset = 0 ; d.input_frames = 16 ;
	d.output_offset = 16 ; d.output_capacity = 64 ;
	d.end_of_input = 1 ;
	TASK_CHECK (src_compact_process (cs, &d) == SRC_COMPACT_OK) ;
	TASK_CHECK (d.input_accepted == 16) ;
	TASK_CHECK (d.output_delivered >= 8) ;
	TASK_CHECK (memcmp (g.ws + 16 * CH, ref + 8 * CH, 8 * CH * sizeof (float)) == 0) ;
	TASK_CHECK (cst_guard_bad (&g) == 0) ;

	src_compact_delete (cs) ;
	cst_ws_free (&g) ;

	/* End-to-end recovery on the same recording through the chunked engine:
	** it must observe the space shortage, recover and produce the exact
	** non-overlapping reference stream. */
	memset (&r, 0, sizeof (r)) ;
	r.conv = SRC_SINC_FASTEST ; r.ch = CH ; r.ratio = ratio ; r.in = in ; r.n = N ;
	r.stage = 8 ; r.ws_frames = WS ;
	r.chunk = 24 ; r.slot = 8 ; r.in_off = 0 ; r.out_off = 0 ;
	r.got_cap = cap ; r.got = got ;
	TASK_CHECK (cst_run_and_check (&r, "need-space-e2e", refn, ref) == 0) ;
	TASK_CHECK (r.need_events >= 1) ;
	TASK_CHECK (r.retry_events >= 1) ;

	free (got) ; free (ref) ; free (in) ;
	return 0 ;
}

static int
case_boundary_tail_small_slots (void)
{	enum { CH = 2, N = 333 } ;
	const double ratio = 0.5 ;
	long cap = N + 1024, refn = 0, err = -1 ;
	float *in = cst_alloc_recording (N, CH, 61) ;
	float *ref = (float *) malloc ((size_t) cap * CH * sizeof (float)) ;
	float *got = (float *) malloc ((size_t) cap * CH * sizeof (float)) ;
	CstRun r ;

	TASK_CHECK (in && ref && got) ;
	refn = cst_reference (SRC_SINC_MEDIUM_QUALITY, CH, ratio, in, N, ref, cap, &err) ;
	TASK_CHECK (err == 0 && refn > 0) ;

	/* One-frame output slots and a one-frame staging batch: many calls,
	** including the end-of-input zero tail. */
	memset (&r, 0, sizeof (r)) ;
	r.conv = SRC_SINC_MEDIUM_QUALITY ; r.ch = CH ; r.ratio = ratio ;
	r.in = in ; r.n = N ;
	r.stage = 1 ; r.ws_frames = 256 ;
	r.chunk = 11 ; r.slot = 1 ; r.in_off = 0 ; r.out_off = 0 ;
	r.got_cap = cap ; r.got = got ;
	TASK_CHECK (cst_run_and_check (&r, "tail-tiny-slots", refn, ref) == 0) ;
	/* Every primary call respected the one-frame output slot. */
	TASK_CHECK (r.max_primary_delivered >= 1) ;
	TASK_CHECK (r.max_primary_delivered <= r.slot) ;
	TASK_CHECK (r.calls > 10) ;

	/* After completion, further reads with end_of_input set append nothing. */
	{	CstWs g ;
		int tail_err = 0 ;
		SRC_COMPACT_STATE *cs = src_compact_new (SRC_SINC_MEDIUM_QUALITY, CH, 4, &tail_err) ;
		SRC_COMPACT_DATA d ;
		long k ;
		TASK_CHECK (cs != NULL) ;
		TASK_CHECK (cst_ws_alloc (&g, N + 64, CH)) ;
		memcpy (g.ws, in, (size_t) N * CH * sizeof (float)) ;
		memset (&d, 0, sizeof (d)) ;
		d.workspace = g.ws ; d.workspace_frames = N + 64 ;
		d.input_offset = 0 ; d.input_frames = N ;
		d.output_offset = 0 ; d.output_capacity = N + 64 ;
		d.src_ratio = ratio ; d.end_of_input = 1 ;
		TASK_CHECK (src_compact_process (cs, &d) == SRC_COMPACT_OK) ;
		TASK_CHECK (d.output_delivered == refn) ;
		for (k = 0 ; k < 3 ; k++)
		{	d.input_offset = 0 ; d.input_frames = 0 ;
			d.output_offset = 0 ; d.output_capacity = 16 ;
			d.end_of_input = 1 ;
			TASK_CHECK (src_compact_process (cs, &d) == SRC_COMPACT_OK) ;
			TASK_CHECK (d.input_accepted == 0) ;
			TASK_CHECK (d.output_delivered == 0) ;
		} ;
		src_compact_delete (cs) ;
		cst_ws_free (&g) ;
	} ;

	free (got) ; free (ref) ; free (in) ;
	return 0 ;
}

static int
case_boundary_sentinels_every_call (void)
{	/* Two aggressive configurations: many channels with tiny batches and
	** best quality mono with tiny slots.  The driver checks boundary
	** guards and every unaccepted input suffix after each call. */
	{	enum { CH = 8, N = 120 } ;
		const double ratio = 0.5 ;
		long cap = N + 1024, refn = 0, err = -1 ;
		float *in = cst_alloc_recording (N, CH, 71) ;
		float *ref = (float *) malloc ((size_t) cap * CH * sizeof (float)) ;
		float *got = (float *) malloc ((size_t) cap * CH * sizeof (float)) ;
		CstRun r ;
		TASK_CHECK (in && ref && got) ;
		refn = cst_reference (SRC_SINC_FASTEST, CH, ratio, in, N, ref, cap, &err) ;
		TASK_CHECK (err == 0 && refn > 0) ;
		memset (&r, 0, sizeof (r)) ;
		r.conv = SRC_SINC_FASTEST ; r.ch = CH ; r.ratio = ratio ; r.in = in ; r.n = N ;
		r.stage = 2 ; r.ws_frames = 128 ;
		r.chunk = 5 ; r.slot = 3 ; r.in_off = 0 ; r.out_off = 0 ;
		r.got_cap = cap ; r.got = got ;
		TASK_CHECK (cst_run_and_check (&r, "sentinels-ch8", refn, ref) == 0) ;
		TASK_CHECK (r.calls > 0) ;
		free (got) ; free (ref) ; free (in) ;
	} ;
	{	enum { CH = 1, N = 180 } ;
		const double ratio = 0.75 ;
		long cap = N + 1024, refn = 0, err = -1 ;
		float *in = cst_alloc_recording (N, CH, 72) ;
		float *ref = (float *) malloc ((size_t) cap * CH * sizeof (float)) ;
		float *got = (float *) malloc ((size_t) cap * CH * sizeof (float)) ;
		CstRun r ;
		TASK_CHECK (in && ref && got) ;
		refn = cst_reference (SRC_SINC_BEST_QUALITY, CH, ratio, in, N, ref, cap, &err) ;
		TASK_CHECK (err == 0 && refn > 0) ;
		memset (&r, 0, sizeof (r)) ;
		r.conv = SRC_SINC_BEST_QUALITY ; r.ch = CH ; r.ratio = ratio ; r.in = in ; r.n = N ;
		r.stage = 4 ; r.ws_frames = 200 ;
		r.chunk = 13 ; r.slot = 2 ; r.in_off = 0 ; r.out_off = 0 ;
		r.got_cap = cap ; r.got = got ;
		TASK_CHECK (cst_run_and_check (&r, "sentinels-best-mono", refn, ref) == 0) ;
		TASK_CHECK (r.calls > 0) ;
		free (got) ; free (ref) ; free (in) ;
	} ;
	return 0 ;
}

/*===========================================================================
** compatibility group
*/

static int
case_compatibility_src_process_overlap_rule (void)
{	enum { CH = 1, N = 256 } ;
	const double ratio = 0.75 ;
	long cap = N + 1024, refn = 0, err = -1 ;
	float *in = cst_alloc_recording (N, CH, 17) ;
	float *ref = (float *) malloc ((size_t) cap * CH * sizeof (float)) ;
	float *out = (float *) malloc ((size_t) cap * CH * sizeof (float)) ;
	SRC_STATE *st ;
	SRC_DATA d ;
	float scratch [512] ;
	int serr = 0 ;

	TASK_CHECK (in && ref && out) ;
	refn = cst_reference (SRC_SINC_FASTEST, CH, ratio, in, N, ref, cap, &err) ;
	TASK_CHECK (err == 0 && refn > 0) ;

	st = src_new (SRC_SINC_FASTEST, CH, &serr) ;
	TASK_CHECK (st != NULL && serr == 0) ;

	/* Original src_process still rejects both overlap directions. */
	memset (&d, 0, sizeof (d)) ;
	d.src_ratio = ratio ;
	d.data_in = scratch ; d.input_frames = 128 ;
	d.data_out = scratch + 8 ; d.output_frames = 128 ;
	TASK_CHECK (src_process (st, &d) == SRC_ERR_DATA_OVERLAP) ;

	d.data_in = scratch + 8 ; d.input_frames = 128 ;
	d.data_out = scratch ; d.output_frames = 128 ;
	TASK_CHECK (src_process (st, &d) == SRC_ERR_DATA_OVERLAP) ;

	/* And a normal non-overlapping call on the same state is unchanged and
	** bit-identical to the src_simple reference. */
	memset (&d, 0, sizeof (d)) ;
	d.data_in = in ; d.data_out = out ;
	d.input_frames = N ; d.output_frames = cap ;
	d.src_ratio = ratio ; d.end_of_input = 1 ;
	TASK_CHECK (src_process (st, &d) == SRC_ERR_NO_ERROR) ;
	TASK_CHECK (d.output_frames_gen == refn) ;
	TASK_CHECK (cst_compare_exact (out, d.output_frames_gen, ref, refn, CH,
				"src-process-nonoverlap")) ;

	src_delete (st) ;
	free (out) ; free (ref) ; free (in) ;
	return 0 ;
}

typedef struct
{	const float *in ;
	long n ;
	long pos ;
} CstCallback ;

static long
cst_callback_feed (void *opaque, float **data)
{	CstCallback *cb = (CstCallback *) opaque ;
	long take = cb->n - cb->pos ;
	if (take > 37)
		take = 37 ;
	if (take <= 0)
	{	/* EOF: still hand back a valid pointer (the library's prepare_data
		** uses data_in only when input_frames == 0 for the tail flush). */
		*data = (float *) cb->in ;
		return 0 ;
		} ;
	*data = (float *) (cb->in + cb->pos) ;
	cb->pos += take ;
	return take ;
}

static int
case_compatibility_other_converters_and_callback (void)
{	enum { CH = 1, N = 256 } ;
	const double ratio = 0.75 ;
	long cap = N + 1024, refn = 0, err = -1 ;
	float *in = cst_alloc_recording (N, CH, 19) ;
	float *ref = (float *) malloc ((size_t) cap * CH * sizeof (float)) ;
	float *cb_out = (float *) malloc ((size_t) cap * CH * sizeof (float)) ;
	CstCallback cb ;
	SRC_STATE *cst ;
	long got ;
	int cerr = 0 ;

	TASK_CHECK (in && ref && cb_out) ;
	refn = cst_reference (SRC_SINC_FASTEST, CH, ratio, in, N, ref, cap, &err) ;
	TASK_CHECK (err == 0 && refn > 0) ;

	/* The other converters keep working through the unchanged simple entry
	** and the compact entry refuses them. */
	{	int convs [2] = { SRC_ZERO_ORDER_HOLD, SRC_LINEAR } ;
		unsigned k ;
		for (k = 0 ; k < 2 ; k++)
		{	long gn = 0, e2 = -1 ;
			float *o = (float *) malloc ((size_t) cap * CH * sizeof (float)) ;
			TASK_CHECK (o != NULL) ;
			gn = cst_reference (convs [k], CH, ratio, in, N, o, cap, &e2) ;
			TASK_CHECK (e2 == 0) ;
			TASK_CHECK (gn > N / 2) ;
			free (o) ;
			TASK_CHECK (src_compact_new (convs [k], CH, 8, &cerr) == NULL) ;
			TASK_CHECK (cerr == SRC_COMPACT_ERR_BAD_CONVERTER) ;
		} ;
	} ;

	/* Callback entry still produces the same SINC stream. */
	cb.in = in ; cb.n = N ; cb.pos = 0 ;
	cst = src_callback_new (cst_callback_feed, SRC_SINC_FASTEST, CH, &cerr, &cb) ;
	TASK_CHECK (cst != NULL && cerr == SRC_ERR_NO_ERROR) ;
	got = src_callback_read (cst, ratio, cap, cb_out) ;
	TASK_CHECK (got > 0) ;
	TASK_CHECK (cst_compare_exact (cb_out, got, ref, refn, CH, "callback-fastest")) ;
	src_delete (cst) ;

	free (cb_out) ; free (ref) ; free (in) ;
	return 0 ;
}

static int
case_compatibility_reset_second_recording (void)
{	enum { CH = 2, NA = 300, NB = 257 } ;
	const double ratioA = 0.75, ratioB = 1.0 ;
	long capA = NA + 1024, capB = NB + 1024 ;
	long refnA = 0, errA = -1, refnB = 0, errB = -1 ;
	float *inA = cst_alloc_recording (NA, CH, 31) ;
	float *inB = cst_alloc_recording (NB, CH, 47) ;
	float *refA = (float *) malloc ((size_t) capA * CH * sizeof (float)) ;
	float *refB = (float *) malloc ((size_t) capB * CH * sizeof (float)) ;
	float *gotA = (float *) malloc ((size_t) capA * CH * sizeof (float)) ;
	float *gotB = (float *) malloc ((size_t) capB * CH * sizeof (float)) ;
	float *gotA2 = (float *) malloc ((size_t) capA * CH * sizeof (float)) ;
	SRC_COMPACT_STATE *cs ;
	int cerr = 0 ;
	CstRun r ;

	TASK_CHECK (inA && inB && refA && refB && gotA && gotB && gotA2) ;
	refnA = cst_reference (SRC_SINC_FASTEST, CH, ratioA, inA, NA, refA, capA, &errA) ;
	refnB = cst_reference (SRC_SINC_FASTEST, CH, ratioB, inB, NB, refB, capB, &errB) ;
	TASK_CHECK (errA == 0 && refnA > 0) ;
	TASK_CHECK (errB == 0 && refnB > 0) ;

	cs = src_compact_new (SRC_SINC_FASTEST, CH, 16, &cerr) ;
	TASK_CHECK (cs != NULL && cerr == 0) ;

	/* Recording A through a small overlapping reuse layout. */
	memset (&r, 0, sizeof (r)) ;
	r.ch = CH ; r.ratio = ratioA ; r.in = inA ; r.n = NA ;
	r.stage = 4 ; r.ws_frames = 160 ;
	r.chunk = 20 ; r.slot = 4 ; r.in_off = 0 ; r.out_off = 0 ;
	r.got_cap = capA ; r.got = gotA ; r.external_cs = cs ;
	TASK_CHECK (cst_run_and_check (&r, "reset-recording-A", refnA, refA) == 0) ;
	TASK_CHECK (r.need_events >= 1) ;

	/* Reset and take a different recording at a different in-range ratio. */
	TASK_CHECK (src_compact_reset (cs) == SRC_COMPACT_OK) ;
	memset (&r, 0, sizeof (r)) ;
	r.ch = CH ; r.ratio = ratioB ; r.in = inB ; r.n = NB ;
	r.stage = 64 ; r.ws_frames = NB + 128 ;
	r.chunk = 0 ; r.slot = 0 ; r.in_off = 0 ; r.out_off = 0 ;
	r.got_cap = capB ; r.got = gotB ; r.external_cs = cs ;
	TASK_CHECK (cst_run_and_check (&r, "reset-recording-B", refnB, refB) == 0) ;
	TASK_CHECK (r.need_events == 0) ;

	/* Reset again and replay A: deterministic clean-state output. */
	TASK_CHECK (src_compact_reset (cs) == SRC_COMPACT_OK) ;
	memset (&r, 0, sizeof (r)) ;
	r.ch = CH ; r.ratio = ratioA ; r.in = inA ; r.n = NA ;
	r.stage = 16 ; r.ws_frames = NA + 128 ;
	r.chunk = 0 ; r.slot = 0 ; r.in_off = 0 ; r.out_off = 0 ;
	r.got_cap = capA ; r.got = gotA2 ; r.external_cs = cs ;
	TASK_CHECK (cst_run_and_check (&r, "reset-replay-A", refnA, refA) == 0) ;

	src_compact_delete (cs) ;

	/* Reset while output is parked by a space shortage clears the queue. */
	{	CstWs g ;
		SRC_COMPACT_STATE *cs2 = src_compact_new (SRC_SINC_FASTEST, 1, 8, &cerr) ;
		SRC_COMPACT_DATA d ;
		float inC [128] ;
		long k ;
		long capC = 256, refnC = 0, errC = -1 ;
		float *inCbuf = cst_alloc_recording (128, 1, 53) ;
		float *refC = (float *) malloc (capC * sizeof (float)) ;
		float *gotC = (float *) malloc (capC * sizeof (float)) ;
		CstRun rc2 ;
		TASK_CHECK (cs2 && inCbuf && refC && gotC) ;
		refnC = cst_reference (SRC_SINC_FASTEST, 1, 0.5, inCbuf, 128, refC, capC, &errC) ;
		TASK_CHECK (errC == 0 && refnC > 0) ;
		for (k = 0 ; k < 128 ; k++)
			inC [k] = cst_wave (k, 0, 9) ;
		TASK_CHECK (cst_ws_alloc (&g, 160, 1)) ;
		memcpy (g.ws, inC, sizeof (inC)) ;
		memset (&d, 0, sizeof (d)) ;
		d.workspace = g.ws ; d.workspace_frames = 160 ;
		d.src_ratio = 0.75 ;
		d.input_offset = 0 ; d.input_frames = 120 ;
		d.output_offset = 0 ; d.output_capacity = 8 ; d.end_of_input = 0 ;
		TASK_CHECK (src_compact_process (cs2, &d) == SRC_COMPACT_OK) ;
		memcpy (g.ws, inCbuf + 120, 8 * sizeof (float)) ;
		d.input_frames = 8 ;
		TASK_CHECK (src_compact_process (cs2, &d) == SRC_COMPACT_NEED_OUTPUT_SPACE) ;
		TASK_CHECK (src_compact_reset (cs2) == SRC_COMPACT_OK) ;
		cst_ws_free (&g) ;

		memset (&rc2, 0, sizeof (rc2)) ;
		rc2.ch = 1 ; rc2.ratio = 0.5 ; rc2.in = inCbuf ; rc2.n = 128 ;
		rc2.stage = 8 ; rc2.ws_frames = 256 ; rc2.chunk = 0 ; rc2.slot = 0 ;
		rc2.in_off = 0 ; rc2.out_off = 0 ; rc2.got_cap = capC ; rc2.got = gotC ;
		rc2.external_cs = cs2 ;
		TASK_CHECK (cst_run_and_check (&rc2, "reset-clears-held", refnC, refC) == 0) ;
		src_compact_delete (cs2) ;
		free (gotC) ; free (refC) ; free (inCbuf) ;
	} ;

	free (gotA2) ; free (gotB) ; free (gotA) ;
	free (refB) ; free (refA) ; free (inB) ; free (inA) ;
	return 0 ;
}

/*---------------------------------------------------------------------------
** Case registry: exactly the three groups required by task_review/driver.c.
** The driver iterates task_cases[] and checks task_case_count.
*/
const struct task_case task_cases [] =
{
	{ "normal",			"same_start_big_workspace",				case_normal_same_start_big },
	{ "normal",			"offset_partial_overlap",				case_normal_offset_partial_overlap },
	{ "normal",			"converter_channel_ratio_matrix",		case_normal_converter_channel_ratio_matrix },
	{ "normal",			"big_workspace_vs_reused_small",		case_normal_big_workspace_vs_reused_small },

	{ "boundary",		"zero_output_capacity_noop",			case_boundary_zero_output_capacity },
	{ "boundary",		"illegal_parameters_rejected",			case_boundary_illegal_parameters },
	{ "boundary",		"need_space_retry_preserves_stream",	case_boundary_need_space_retry },
	{ "boundary",		"tail_small_slots_and_end",				case_boundary_tail_small_slots },
	{ "boundary",		"sentinels_after_every_call",			case_boundary_sentinels_every_call },

	{ "compatibility",	"src_process_overlap_rule_unchanged",	case_compatibility_src_process_overlap_rule },
	{ "compatibility",	"other_converters_and_callback",		case_compatibility_other_converters_and_callback },
	{ "compatibility",	"reset_starts_clean_recording",			case_compatibility_reset_second_recording },
} ;

const size_t task_case_count = sizeof (task_cases) / sizeof (task_cases [0]) ;

