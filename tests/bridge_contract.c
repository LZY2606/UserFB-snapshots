/*
 * bridge_contract.c
 *
 * Contract tests for the AC-3 gap-bridging entry points.  Built only with
 * -DA52_BRIDGE_TEST (see task_support/run.sh); it has no main() - the
 * driver in task_support/driver.c runs the registered cases.
 *
 * The library is checked against an independently driven reference:
 *   - fill-block spectra are recomputed here from the two endpoint spectra
 *     using exactly spec = (1-j/(K+1))*left + j/(K+1)*right;
 *   - every block is synthesized with the reference long/short IMDCT from
 *     task_support/reference.h, through a privately maintained overlap
 *     delay, while reusing liba52's own a52_downmix/a52_upmix so the mix
 *     coefficients under test are the production ones.
 */

#include "config.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <stdint.h>

#include "a52.h"
#include "a52_internal.h"
#include "check.h"
#include "reference.h"

#define TOL 3.0e-5
#define NCH 6

static const uint8_t nfchans_tbl[] = {2, 1, 2, 3, 3, 4, 4, 5, 1, 1, 2};

static int out_slots (int output)
{
    int n = nfchans_tbl[output & A52_CHANNEL_MASK];
    if (output & A52_LFE)
	n++;
    return n;
}

/* --- independent synthesis reference -------------------------------- */

typedef struct {
    sample_t delay[12][256];	/* slots 6..11 hold the overlap history */
    int downmixed;
    int inited;
} ref_t;

static void ref_reset (ref_t * r)
{
    memset (r, 0, sizeof (*r));
    r->downmixed = 1;
    r->inited = 1;
    task_reference_init (0);
}

/* Mirror of a52_block_synth() using the reference IMDCT and local delay. */
static void ref_synth (ref_t * r, a52_state_t * st,
		       const sample_t spec[NCH][256], const uint8_t blksw[5],
		       const sample_t coeff[5], int chanbias,
		       sample_t out[6][256])
{
    sample_t data[6][256];
    int outlfe = (st->output & A52_LFE) != 0;
    int nfchans = nfchans_tbl[st->acmod];
    int i, c;

    memset (data, 0, sizeof (data));
    if (outlfe && st->lfeon)
	memcpy (data[0], spec[5], 256 * sizeof (sample_t));
    for (c = 0; c < 5; c++)
	memcpy (data[outlfe ? 1 + c : c], spec[c],
		256 * sizeof (sample_t));

    if (outlfe && st->lfeon)
	task_reference_long (data[0], r->delay[6], st->bias);

    i = 0;
    if (nfchans_tbl[st->output & A52_CHANNEL_MASK] < nfchans)
	for (i = 1; i < nfchans; i++)
	    if (blksw[i] != blksw[0])
		break;

    if (i < nfchans) {
	if (r->downmixed) {
	    r->downmixed = 0;
	    a52_upmix (&r->delay[6][0], st->acmod, st->output);
	}
	for (i = 0; i < nfchans; i++) {
	    int slot = outlfe ? 1 + i : i;
	    sample_t bias = (chanbias & (1 << i)) ? 0 : st->bias;
	    if (coeff[i]) {
		if (blksw[i])
		    task_reference_short (data[slot], r->delay[slot + 6], bias);
		else
		    task_reference_long (data[slot], r->delay[slot + 6], bias);
	    } else
		for (c = 0; c < 256; c++)
		    data[slot][c] = bias;
	}
	a52_downmix (&data[0][0], st->acmod, st->output, st->bias,
		     st->clev, st->slev);
    } else {
	int n = nfchans_tbl[st->output & A52_CHANNEL_MASK];
	a52_downmix (&data[0][0], st->acmod, st->output, 0,
		     st->clev, st->slev);
	if (!r->downmixed) {
	    r->downmixed = 1;
	    a52_downmix (&r->delay[6][0], st->acmod, st->output, 0,
			 st->clev, st->slev);
	}
	if (blksw[0])
	    for (i = 0; i < n; i++)
		task_reference_short (data[i], r->delay[i + 6], st->bias);
	else
	    for (i = 0; i < n; i++)
		task_reference_long (data[i], r->delay[i + 6], st->bias);
    }

    memset (out, 0, 6 * 256 * sizeof (sample_t));
    for (i = 0; i < out_slots (st->output); i++)
	memcpy (out[i], data[i], 256 * sizeof (sample_t));
}

/* --- fixture helpers ------------------------------------------------- */

typedef struct {
    uint8_t * buf;
    long size;
    int frame_size[64];
    int frames;
} stream_t;

static int stream_load (stream_t * s, const char * path)
{
    FILE * f = fopen (path, "rb");
    long pos = 0;
    if (!f)
	return 0;
    if (fseek (f, 0, SEEK_END)) { fclose (f); return 0; }
    s->size = ftell (f);
    rewind (f);
    s->buf = malloc ((size_t) s->size + 16);
    if (!s->buf || fread (s->buf, 1, (size_t) s->size, f) != (size_t) s->size) {
	free (s->buf); fclose (f); return 0;
    }
    fclose (f);
    s->frames = 0;
    while (pos < s->size && s->frames < 64) {
	int fl, sr, br;
	int sz = a52_syncinfo (s->buf + pos, &fl, &sr, &br);
	if (sz <= 0)
	    return 0;
	s->frame_size[s->frames++] = sz;
	pos += sz;
    }
    return s->frames >= 8;
}

static long stream_offset (const stream_t * s, int frame)
{
    long off = 0;
    int i;
    for (i = 0; i < frame; i++)
	off += s->frame_size[i];
    return off;
}

/* Read the current block's post-gain spectra through the test observers. */
static void last_spec (a52_state_t * st, sample_t spec[NCH][256],
		       uint8_t blksw[5], sample_t coeff[5], int * chanbias)
{
    int c;
    for (c = 0; c < NCH; c++)
	memcpy (spec[c], a52_test_last_spec (st, c),
		256 * sizeof (sample_t));
    for (c = 0; c < 5; c++) {
	blksw[c] = (uint8_t) a52_test_last_blksw (st, c);
	coeff[c] = a52_test_last_coeff (st, c);
    }
    *chanbias = a52_test_last_chanbias (st);
}

static void future_spec (a52_state_t * st, int b, sample_t spec[NCH][256],
			 uint8_t blksw[5], sample_t coeff[5], int * chanbias)
{
    int c;
    for (c = 0; c < NCH; c++)
	memcpy (spec[c], a52_test_future_spec (st, b, c),
		256 * sizeof (sample_t));
    for (c = 0; c < 5; c++) {
	blksw[c] = (uint8_t) a52_test_future_blksw (st, b, c);
	coeff[c] = a52_test_future_coeff (st, b, c);
    }
    *chanbias = a52_test_future_chanbias (st, b);
}

/* Independent interpolation between two endpoint channel spectra. */
static void interp_spec (sample_t dst[NCH][256],
			 const sample_t left[NCH][256],
			 const sample_t right[NCH][256], int j, int K)
{
    double wl = 1.0 - (double) j / (K + 1);
    double wr = (double) j / (K + 1);
    int c, k;
    for (c = 0; c < NCH; c++)
	for (k = 0; k < 256; k++)
	    dst[c][k] = (sample_t) (wl * left[c][k] + wr * right[c][k]);
}

static double max_pcm_error (a52_state_t * st, const sample_t ref[6][256])
{
    sample_t * pcm = a52_samples (st);
    int slots = out_slots (st->output);
    double worst = 0, d;
    int c, k;
    for (c = 0; c < slots; c++)
	for (k = 0; k < 256; k++) {
	    d = fabs ((double) pcm[256 * c + k] - (double) ref[c][k]);
	    if (d > worst)
		worst = d;
	}
    return worst;
}

static void gather_endpoints (a52_state_t * st, sample_t left[NCH][256],
			      uint8_t lb[5], sample_t right[NCH][256],
			      uint8_t rb[5])
{
    int c;
    for (c = 0; c < NCH; c++) {
	memcpy (left[c], a52_test_endpoint_spec (st, 0, c),
		256 * sizeof (sample_t));
	memcpy (right[c], a52_test_endpoint_spec (st, 1, c),
		256 * sizeof (sample_t));
    }
    for (c = 0; c < 5; c++) {
	lb[c] = (uint8_t) a52_test_endpoint_blksw (st, 0, c);
	rb[c] = (uint8_t) a52_test_endpoint_blksw (st, 1, c);
    }
}

/*
 * Full playout scenario: decode "prefix" frames normally, bridge a gap of
 * "missing" frames, then decode two more frames.  The reference runs in
 * lock-step and every produced block is compared within TOL.
 */
static int run_playout (const char * path, int layout, unsigned missing,
			sample_t prefix_level, sample_t bridge_level,
			sample_t bias)
{
    stream_t s;
    a52_state_t * st;
    ref_t ref;
    const int prefix = 4;
    int future_frame = prefix + (int) missing;
    int K = (int) missing * 6;
    int f, b, c, k;
    double worst = 0;

    TASK_CHECK (stream_load (&s, path));
    TASK_CHECK (future_frame + 2 < s.frames);
    st = a52_init (0);
    TASK_CHECK (st != NULL);
    ref_reset (&ref);

    /* normal prefix frames, reference kept in lock-step */
    for (f = 0; f < prefix; f++) {
	int flags = layout;
	sample_t level = prefix_level;
	sample_t spec[NCH][256], got[6][256];
	uint8_t blksw[5];
	sample_t coeff[5];
	int chanbias;
	TASK_CHECK (a52_frame (st, s.buf + stream_offset (&s, f),
			       &flags, &level, bias) == 0);
	TASK_CHECK (flags == layout);
	for (b = 0; b < 6; b++) {
	    TASK_CHECK (a52_block (st) == 0);
	    last_spec (st, spec, blksw, coeff, &chanbias);
	    ref_synth (&ref, st, (const sample_t (*)[256]) spec, blksw,
		       coeff, chanbias, got);
	    worst = fmax (worst, max_pcm_error (st, got));
	}
    }

    /* stage the future frame, then verify every drained block */
    {
	int flags = layout;
	sample_t level = bridge_level;
	sample_t left[NCH][256], right[NCH][256], es[NCH][256], got[6][256];
	uint8_t lb[5], rb[5], blksw[5];
	sample_t coeff[5];
	int chanbias;
	long off = stream_offset (&s, future_frame);
	TASK_CHECK (a52_bridge_frame (st, s.buf + off,
				     (size_t) s.frame_size[future_frame],
				     missing, &flags, &level, bias) == 0);
	TASK_CHECK (flags == layout);
	TASK_CHECK (a52_test_bridge_total (st) == K);
	gather_endpoints (st, left, lb, right, rb);

	for (b = 0; b < K + 6; b++) {
	    TASK_CHECK (a52_bridge_block (st) == 0);
	    if (b < K) {
		interp_spec (es, (const sample_t (*)[256]) left,
			     (const sample_t (*)[256]) right, b + 1, K);
		for (c = 0; c < 5; c++)
		    blksw[c] = 0;
		for (c = 0; c < 5; c++)
		    coeff[c] = 1;
		chanbias = a52_test_future_chanbias (st, 0);
		/* LFE is always a long block; mark its gain slot by using
		 * the long path implicitly via ref_synth. */
	    } else {
		future_spec (st, b - K, es, blksw, coeff, &chanbias);
	    }
	    ref_synth (&ref, st, (const sample_t (*)[256]) es, blksw,
		       coeff, chanbias, got);
	    worst = fmax (worst, max_pcm_error (st, got));
	    (void) k;
	}
	TASK_CHECK (a52_bridge_block (st) == 1);	/* drained */
    }

    /* two further ordinary frames through the same instance/history */
    for (f = future_frame + 1; f < future_frame + 3; f++) {
	int flags = layout;
	sample_t level = bridge_level;
	sample_t spec[NCH][256], got[6][256];
	uint8_t blksw[5];
	sample_t coeff[5];
	int chanbias;
	TASK_CHECK (a52_frame (st, s.buf + stream_offset (&s, f),
			       &flags, &level, bias) == 0);
	for (b = 0; b < 6; b++) {
	    TASK_CHECK (a52_block (st) == 0);
	    last_spec (st, spec, blksw, coeff, &chanbias);
	    ref_synth (&ref, st, (const sample_t (*)[256]) spec, blksw,
		       coeff, chanbias, got);
	    worst = fmax (worst, max_pcm_error (st, got));
	}
    }

    TASK_CHECK (worst <= TOL);
    a52_free (st);
    free (s.buf);
    return 0;
}

/* ============================ spectral ============================== */

static int spec_interpolation_long (void)
{
    stream_t s;
    a52_state_t * st;
    const int layout = A52_3F2R | A52_LFE;
    const unsigned missing = 2;
    const int K = (int) missing * 6;
    int future_frame = 4 + (int) missing;
    sample_t left[NCH][256], right[NCH][256], expect[NCH][256];
    uint8_t lb[5], rb[5];
    int f, b, c, k, j;

    TASK_CHECK (stream_load (&s, "fixtures/surround.ac3"));
    st = a52_init (0);
    TASK_CHECK (st);
    for (f = 0; f < 4; f++) {
	int flags = layout;
	sample_t level = 1;
	TASK_CHECK (a52_frame (st, s.buf + stream_offset (&s, f),
			       &flags, &level, 0) == 0);
	for (b = 0; b < 6; b++)
	    TASK_CHECK (a52_block (st) == 0);
    }
    {
	int flags = layout;
	sample_t level = 1;
	TASK_CHECK (a52_bridge_frame (st, s.buf +
				      stream_offset (&s, future_frame),
				      (size_t) s.frame_size[future_frame],
				      missing, &flags, &level, 0) == 0);
    }
    gather_endpoints (st, left, lb, right, rb);

    /* all-long fixture: every full-bandwidth endpoint is a long block */
    for (c = 0; c < 5; c++) {
	TASK_CHECK (lb[c] == 0);
	TASK_CHECK (rb[c] == 0);
    }
    TASK_CHECK (a52_test_endpoint_blksw (st, 0, 5) == 0);
    TASK_CHECK (a52_test_endpoint_blksw (st, 1, 5) == 0);

    /* signed and non-silent spectra, including LFE */
    int pos = 0, neg = 0, lfe = 0;
    for (c = 0; c < 5; c++)
	for (k = 0; k < 256; k++) {
	    if (left[c][k] > 0) pos++;
	    if (left[c][k] < 0) neg++;
	}
    for (k = 0; k < 7; k++)
	if (left[5][k] != 0 || right[5][k] != 0) lfe++;
    TASK_CHECK (pos > 0 && neg > 0);
    TASK_CHECK (lfe > 0);

    for (j = 1; j <= K; j++) {
	const sample_t * fill;
	interp_spec (expect, (const sample_t (*)[256]) left,
		     (const sample_t (*)[256]) right, j, K);
	TASK_CHECK (a52_bridge_block (st) == 0);
	for (c = 0; c < NCH; c++) {
	    fill = a52_test_fill_spec (st, c);
	    TASK_CHECK (fill != NULL);
	    for (k = 0; k < 256; k++)
		TASK_CHECK (fabs ((double) fill[k] -
				  (double) expect[c][k]) <= 1e-6);
	}
    }
    a52_free (st);
    free (s.buf);
    return 0;
}

static int spec_short_endpoint_zero (void)
{
    stream_t s;
    a52_state_t * st;
    const int layout = A52_3F2R | A52_LFE;
    const unsigned missing = 1;
    int future_frame = 4 + (int) missing;
    sample_t left[NCH][256], right[NCH][256], expect[NCH][256];
    uint8_t lb[5], rb[5];
    int f, b, c, k, j;
    int saw_short = 0;

    TASK_CHECK (stream_load (&s, "fixtures/surround-mixed.ac3"));
    st = a52_init (0);
    TASK_CHECK (st);
    for (f = 0; f < 4; f++) {
	int flags = layout;
	sample_t level = 1;
	TASK_CHECK (a52_frame (st, s.buf + stream_offset (&s, f),
			       &flags, &level, 0) == 0);
	for (b = 0; b < 6; b++)
	    TASK_CHECK (a52_block (st) == 0);
    }
    {
	int flags = layout;
	sample_t level = 1;
	TASK_CHECK (a52_bridge_frame (st, s.buf +
				      stream_offset (&s, future_frame),
				      (size_t) s.frame_size[future_frame],
				      missing, &flags, &level, 0) == 0);
    }
    gather_endpoints (st, left, lb, right, rb);

    for (c = 0; c < 5; c++) {
	if (rb[c] == 1 || lb[c] == 1) {
	    saw_short = 1;
	    if (rb[c] == 1)
		for (k = 0; k < 256; k++)
		    TASK_CHECK (right[c][k] == 0);
	    if (lb[c] == 1)
		for (k = 0; k < 256; k++)
		    TASK_CHECK (left[c][k] == 0);
	}
    }
    TASK_CHECK (saw_short);
    /* LFE is always treated as a long block even in the mixed fixture */
    TASK_CHECK (a52_test_endpoint_blksw (st, 1, 5) == 0);

    for (j = 1; j <= (int) missing * 6; j++) {
	const sample_t * fill;
	interp_spec (expect, (const sample_t (*)[256]) left,
		     (const sample_t (*)[256]) right, j,
		     (int) missing * 6);
	TASK_CHECK (a52_bridge_block (st) == 0);
	for (c = 0; c < NCH; c++) {
	    fill = a52_test_fill_spec (st, c);
	    TASK_CHECK (fill != NULL);
	    for (k = 0; k < 256; k++)
		TASK_CHECK (fabs ((double) fill[k] -
				  (double) expect[c][k]) <= 1e-6);
	}
    }
    a52_free (st);
    free (s.buf);
    return 0;
}

static int spec_future_types_preserved (void)
{
    stream_t s;
    a52_state_t * st;
    const int layout = A52_3F2R | A52_LFE;
    const unsigned missing = 1;
    int future_frame = 4 + (int) missing;
    int f, b, c;

    TASK_CHECK (stream_load (&s, "fixtures/surround-mixed.ac3"));
    st = a52_init (0);
    TASK_CHECK (st);
    for (f = 0; f < 4; f++) {
	int flags = layout;
	sample_t level = 1;
	TASK_CHECK (a52_frame (st, s.buf + stream_offset (&s, f),
			       &flags, &level, 0) == 0);
	for (b = 0; b < 6; b++)
	    TASK_CHECK (a52_block (st) == 0);
    }
    {
	int flags = layout;
	sample_t level = 1;
	TASK_CHECK (a52_bridge_frame (st, s.buf +
				      stream_offset (&s, future_frame),
				      (size_t) s.frame_size[future_frame],
				      missing, &flags, &level, 0) == 0);
    }
    /* drain the fills first; future blocks must keep their own blksw */
    for (b = 0; b < (int) missing * 6; b++)
	TASK_CHECK (a52_bridge_block (st) == 0);
    for (b = 0; b < 6; b++) {
	int any = 0;
	TASK_CHECK (a52_bridge_block (st) == 0);
	for (c = 0; c < 5; c++)
	    if (a52_test_future_blksw (st, b, c))
		any = 1;
	TASK_CHECK (any);	/* mixed fixture future blocks are short */
    }
    TASK_CHECK (a52_bridge_block (st) == 1);
    a52_free (st);
    free (s.buf);
    return 0;
}

/* ============================ playout =============================== */

static int play_all_layouts_one_frame (void)
{
    static const int layouts[] = {
	A52_3F2R | A52_LFE, A52_MONO, A52_STEREO, A52_DOLBY
    };
    size_t i;
    for (i = 0; i < sizeof (layouts) / sizeof (layouts[0]); i++)
	TASK_CHECK (run_playout ("fixtures/surround.ac3", layouts[i], 1,
				 1.0f, 1.0f, 0.0f) == 0);
    return 0;
}

static int play_two_frame_gap (void)
{
    return run_playout ("fixtures/surround.ac3", A52_3F2R | A52_LFE, 2,
			1.0f, 1.0f, 0.0f);
}

static int play_mixed_short_gap (void)
{
    return run_playout ("fixtures/surround-mixed.ac3", A52_STEREO, 1,
			1.0f, 1.0f, 0.0f);
}

static int play_distinct_endpoint_levels (void)
{
    return run_playout ("fixtures/surround.ac3", A52_3F2R | A52_LFE, 1,
			1.0f, 0.5f, 0.0f);
}

static int play_with_bias (void)
{
    return run_playout ("fixtures/surround-mixed.ac3", A52_MONO, 2,
			0.8f, 1.25f, 0.03125f);
}

/* ============================ lifecycle ============================= */

static int life_overwrite_then_drain (void)
{
    stream_t s;
    a52_state_t * st;
    const int layout = A52_STEREO;
    const unsigned missing = 1;
    int future_frame = 4 + (int) missing;
    uint8_t * copy;
    int flags = layout, f, b, got;
    sample_t level = 1, before[256 * 2], after[256 * 2];

    TASK_CHECK (stream_load (&s, "fixtures/surround.ac3"));
    st = a52_init (0);
    TASK_CHECK (st);
    for (f = 0; f < 4; f++) {
	int fl = layout;
	sample_t lv = 1;
	TASK_CHECK (a52_frame (st, s.buf + stream_offset (&s, f),
			       &fl, &lv, 0) == 0);
	for (b = 0; b < 6; b++)
	    TASK_CHECK (a52_block (st) == 0);
    }
    copy = malloc ((size_t) s.frame_size[future_frame]);
    TASK_CHECK (copy != NULL);
    memcpy (copy, s.buf + stream_offset (&s, future_frame),
	    (size_t) s.frame_size[future_frame]);
    TASK_CHECK (a52_bridge_frame (st, copy,
				 (size_t) s.frame_size[future_frame],
				 missing, &flags, &level, 0) == 0);
    memset (copy, 0xAB, (size_t) s.frame_size[future_frame]); /* clobber */
    free (copy);

    got = 0;
    do {
	int r = a52_bridge_block (st);
	if (r == 1)
	    break;
	TASK_CHECK (r == 0);
	got++;
    } while (got < (int) missing * 6 + 6);
    TASK_CHECK (got == (int) missing * 6 + 6);

    /* drained state is stable and a repeated drain changes nothing */
    memcpy (before, a52_samples (st), sizeof (before));
    TASK_CHECK (a52_bridge_block (st) == 1);
    memcpy (after, a52_samples (st), sizeof (after));
    TASK_CHECK (memcmp (before, after, sizeof (before)) == 0);
    a52_free (st);
    free (s.buf);
    return 0;
}

static int life_reentry_blocked (void)
{
    stream_t s;
    a52_state_t * st;
    const int layout = A52_3F2R | A52_LFE;
    const unsigned missing = 1;
    int future_frame = 4 + (int) missing;
    int flags = layout, f, b;
    sample_t level = 1;

    TASK_CHECK (stream_load (&s, "fixtures/surround.ac3"));
    st = a52_init (0);
    TASK_CHECK (st);
    for (f = 0; f < 4; f++) {
	int fl = layout;
	sample_t lv = 1;
	TASK_CHECK (a52_frame (st, s.buf + stream_offset (&s, f),
			       &fl, &lv, 0) == 0);
	for (b = 0; b < 6; b++)
	    TASK_CHECK (a52_block (st) == 0);
    }
    TASK_CHECK (a52_bridge_frame (st, s.buf +
				  stream_offset (&s, future_frame),
				  (size_t) s.frame_size[future_frame],
				  missing, &flags, &level, 0) == 0);

    /* drain half, then every competing entry point must refuse */
    for (b = 0; b < 3; b++)
	TASK_CHECK (a52_bridge_block (st) == 0);
    TASK_CHECK (a52_test_bridge_index (st) == 3);

    TASK_CHECK (a52_block (st) != 0);
    {
	int fl2 = layout;
	sample_t lv2 = 1;
	TASK_CHECK (a52_frame (st, s.buf + stream_offset (&s, future_frame),
			       &fl2, &lv2, 0) != 0);
    }
    TASK_CHECK (a52_bridge_frame (st, s.buf +
				  stream_offset (&s, future_frame),
				  (size_t) s.frame_size[future_frame],
				  missing, &flags, &level, 0) != 0);
    /* queue position and content untouched */
    TASK_CHECK (a52_test_bridge_index (st) == 3);
    for (b = 3; b < (int) missing * 6 + 6; b++)
	TASK_CHECK (a52_bridge_block (st) == 0);
    TASK_CHECK (a52_bridge_block (st) == 1);
    a52_free (st);
    free (s.buf);
    return 0;
}

static int life_errors_then_continue (void)
{
    stream_t s;
    a52_state_t * st;
    const int layout = A52_STEREO;
    int future_frame = 5;
    int flags = layout, f, b;
    sample_t level = 1;
    uint8_t * corrupt;

    TASK_CHECK (stream_load (&s, "fixtures/surround.ac3"));
    st = a52_init (0);
    TASK_CHECK (st);
    for (f = 0; f < 4; f++) {
	int fl = layout;
	sample_t lv = 1;
	TASK_CHECK (a52_frame (st, s.buf + stream_offset (&s, f),
			       &fl, &lv, 0) == 0);
	for (b = 0; b < 6; b++)
	    TASK_CHECK (a52_block (st) == 0);
    }

    /* null pointers */
    TASK_CHECK (a52_bridge_frame (NULL, s.buf, 100, 1, &flags, &level, 0));
    TASK_CHECK (a52_bridge_frame (st, NULL, 100, 1, &flags, &level, 0));
    /* missing out of range */
    TASK_CHECK (a52_bridge_frame (st, s.buf +
				  stream_offset (&s, future_frame),
				  (size_t) s.frame_size[future_frame],
				  0, &flags, &level, 0) != 0);
    TASK_CHECK (a52_bridge_frame (st, s.buf +
				  stream_offset (&s, future_frame),
				  (size_t) s.frame_size[future_frame],
				  3, &flags, &level, 0) != 0);
    /* length mismatch with the sync header */
    TASK_CHECK (a52_bridge_frame (st, s.buf +
				  stream_offset (&s, future_frame),
				  (size_t) s.frame_size[future_frame] - 2,
				  1, &flags, &level, 0) != 0);
    /* CRC failure from a flipped payload byte in the last 3/8 region */
    corrupt = malloc ((size_t) s.frame_size[future_frame]);
    TASK_CHECK (corrupt != NULL);
    memcpy (corrupt, s.buf + stream_offset (&s, future_frame),
	    (size_t) s.frame_size[future_frame]);
    corrupt[s.frame_size[future_frame] - 8] ^= 0x40;
    TASK_CHECK (a52_bridge_frame (st, corrupt,
				 (size_t) s.frame_size[future_frame],
				 1, &flags, &level, 0) != 0);
    free (corrupt);

    /* flags/level untouched by the failures */
    TASK_CHECK (flags == layout);
    TASK_CHECK (level == 1);
    /* instance still idle and normal playback continues */
    TASK_CHECK (a52_test_bridge_mode (st) == 0);
    TASK_CHECK (a52_frame (st, s.buf + stream_offset (&s, future_frame),
			   &flags, &level, 0) == 0);
    for (b = 0; b < 6; b++) {
	sample_t * pcm;
	TASK_CHECK (a52_block (st) == 0);
	pcm = a52_samples (st);
	TASK_CHECK (isfinite (pcm[0]) && isfinite (pcm[256]));
    }
    a52_free (st);
    free (s.buf);
    return 0;
}

static int life_bridge_requires_full_frame (void)
{
    stream_t s;
    a52_state_t * st;
    const int layout = A52_STEREO;
    int flags = layout;
    sample_t level = 1;

    TASK_CHECK (stream_load (&s, "fixtures/surround.ac3"));
    st = a52_init (0);
    TASK_CHECK (st);
    /* no frame decoded yet */
    TASK_CHECK (a52_bridge_frame (st, s.buf, (size_t) s.frame_size[0], 1,
				  &flags, &level, 0) != 0);
    /* decode only part of a frame: still not a valid left endpoint */
    {
	int fl = layout;
	sample_t lv = 1;
	TASK_CHECK (a52_frame (st, s.buf, &fl, &lv, 0) == 0);
	TASK_CHECK (a52_block (st) == 0);
	TASK_CHECK (a52_block (st) == 0);
    }
    TASK_CHECK (a52_bridge_frame (st, s.buf + s.frame_size[0],
				  (size_t) s.frame_size[1], 1,
				  &flags, &level, 0) != 0);
    /* finishing the frame makes the next bridge legal */
    {
	int b;
	for (b = 0; b < 4; b++)
	    TASK_CHECK (a52_block (st) == 0);
    }
    TASK_CHECK (a52_bridge_frame (st, s.buf + s.frame_size[0] +
				  s.frame_size[1],
				  (size_t) s.frame_size[2], 1,
				  &flags, &level, 0) == 0);
    TASK_CHECK (a52_test_bridge_mode (st) == 1);
    a52_free (st);
    free (s.buf);
    return 0;
}

static int life_second_gap_after_drain (void)
{
    stream_t s;
    a52_state_t * st;
    const int layout = A52_3F2R | A52_LFE;
    int f, b;

    TASK_CHECK (stream_load (&s, "fixtures/surround.ac3"));
    st = a52_init (0);
    TASK_CHECK (st);
    for (f = 0; f < 4; f++) {
	int fl = layout;
	sample_t lv = 1;
	TASK_CHECK (a52_frame (st, s.buf + stream_offset (&s, f),
			       &fl, &lv, 0) == 0);
	for (b = 0; b < 6; b++)
	    TASK_CHECK (a52_block (st) == 0);
    }

    /* first gap: missing frame 4 */
    {
	int fl = layout;
	sample_t lv = 1;
	TASK_CHECK (a52_bridge_frame (st, s.buf + stream_offset (&s, 5),
				      (size_t) s.frame_size[5], 1,
				      &fl, &lv, 0) == 0);
    }
    for (b = 0; b < 12; b++)
	TASK_CHECK (a52_bridge_block (st) == 0);
    TASK_CHECK (a52_bridge_block (st) == 1);

    /* play frame 6 normally, then bridge a second gap (frame 7) */
    {
	int fl = layout;
	sample_t lv = 1;
	TASK_CHECK (a52_frame (st, s.buf + stream_offset (&s, 6),
			       &fl, &lv, 0) == 0);
	for (b = 0; b < 6; b++)
	    TASK_CHECK (a52_block (st) == 0);
    }
    {
	int fl = layout;
	sample_t lv = 1;
	TASK_CHECK (a52_bridge_frame (st, s.buf + stream_offset (&s, 8),
				      (size_t) s.frame_size[8], 1,
				      &fl, &lv, 0) == 0);
    }
    for (b = 0; b < 12; b++)
	TASK_CHECK (a52_bridge_block (st) == 0);
    TASK_CHECK (a52_bridge_block (st) == 1);
    a52_free (st);
    free (s.buf);
    return 0;
}

static int life_output_layout_switch_rejected (void)
{
    stream_t s;
    a52_state_t * st;
    int f, b;
    int future_frame = 5;

    TASK_CHECK (stream_load (&s, "fixtures/surround.ac3"));
    st = a52_init (0);
    TASK_CHECK (st);
    /* establish a STEREO history */
    for (f = 0; f < 4; f++) {
	int fl = A52_STEREO;
	sample_t lv = 1;
	TASK_CHECK (a52_frame (st, s.buf + stream_offset (&s, f),
			       &fl, &lv, 0) == 0);
	TASK_CHECK (fl == A52_STEREO);
	for (b = 0; b < 6; b++)
	    TASK_CHECK (a52_block (st) == 0);
    }
    /* requesting a different output layout mid-stream must be refused */
    {
	int fl = A52_MONO;
	sample_t lv = 1;
	TASK_CHECK (a52_bridge_frame (st, s.buf +
				      stream_offset (&s, future_frame),
				      (size_t) s.frame_size[future_frame],
				      1, &fl, &lv, 0) != 0);
	TASK_CHECK (fl == A52_MONO);	/* flags untouched on failure */
    }
    /* the instance is still idle and the same-layout bridge now works */
    TASK_CHECK (a52_test_bridge_mode (st) == 0);
    {
	int fl = A52_STEREO;
	sample_t lv = 1;
	TASK_CHECK (a52_bridge_frame (st, s.buf +
				      stream_offset (&s, future_frame),
				      (size_t) s.frame_size[future_frame],
				      1, &fl, &lv, 0) == 0);
    }
    for (b = 0; b < 12; b++)
	TASK_CHECK (a52_bridge_block (st) == 0);
    TASK_CHECK (a52_bridge_block (st) == 1);
    a52_free (st);
    free (s.buf);
    return 0;
}

static int life_staging_does_not_touch_delay (void)
{
    stream_t s;
    a52_state_t * st;
    const int layout = A52_3F2R | A52_LFE;
    int f, b;
    sample_t delay_before[6 * 256];
    const int future_frame = 5;

    TASK_CHECK (stream_load (&s, "fixtures/surround.ac3"));
    st = a52_init (0);
    TASK_CHECK (st);
    for (f = 0; f < 4; f++) {
	int fl = layout;
	sample_t lv = 1;
	TASK_CHECK (a52_frame (st, s.buf + stream_offset (&s, f),
			       &fl, &lv, 0) == 0);
	for (b = 0; b < 6; b++)
	    TASK_CHECK (a52_block (st) == 0);
    }
    /* overlap/add delay history lives in the six slots at offset 1536 */
    memcpy (delay_before, a52_samples (st) + 1536, sizeof (delay_before));

    {
	int fl = layout;
	sample_t lv = 1;
	TASK_CHECK (a52_bridge_frame (st, s.buf +
				      stream_offset (&s, future_frame),
				      (size_t) s.frame_size[future_frame],
				      1, &fl, &lv, 0) == 0);
    }
    /* staging must not have synthesized anything: delay is untouched */
    TASK_CHECK (memcmp (delay_before, a52_samples (st) + 1536,
			sizeof (delay_before)) == 0);
    TASK_CHECK (a52_test_bridge_index (st) == 0);

    for (b = 0; b < 12; b++)
	TASK_CHECK (a52_bridge_block (st) == 0);
    TASK_CHECK (a52_bridge_block (st) == 1);
    a52_free (st);
    free (s.buf);
    return 0;
}

static int life_back_to_back_bridges (void)
{
    stream_t s;
    a52_state_t * st, * ref_st;
    const int layout = A52_3F2R | A52_LFE;
    int f, b, c, k;

    TASK_CHECK (stream_load (&s, "fixtures/surround.ac3"));
    st = a52_init (0);
    ref_st = a52_init (0);
    TASK_CHECK (st && ref_st);

    for (f = 0; f < 4; f++) {
	int fl = layout;
	sample_t lv = 1;
	TASK_CHECK (a52_frame (st, s.buf + stream_offset (&s, f),
			       &fl, &lv, 0) == 0);
	for (b = 0; b < 6; b++)
	    TASK_CHECK (a52_block (st) == 0);
    }

    /* first bridge: missing frame 4, future = frame 5 */
    {
	int fl = layout;
	sample_t lv = 1;
	TASK_CHECK (a52_bridge_frame (st, s.buf + stream_offset (&s, 5),
				      (size_t) s.frame_size[5], 1,
				      &fl, &lv, 0) == 0);
    }
    for (b = 0; b < 12; b++)
	TASK_CHECK (a52_bridge_block (st) == 0);
    TASK_CHECK (a52_bridge_block (st) == 1);
    TASK_CHECK (a52_test_bridge_mode (st) == 0);

    /* independently replay frames 0..3 then frame 5 (skipping the missing
     * frame 4) so the dither LFSR state matches how the bridge staged frame
     * 5; frame 5's last block must now be the advanced left endpoint. */
    for (f = 0; f <= 5; f++) {
	if (f == 4)
	    continue;			/* missing frame */
	{
	    int fl = layout;
	    sample_t lv = 1;
	    TASK_CHECK (a52_frame (ref_st, s.buf + stream_offset (&s, f),
				   &fl, &lv, 0) == 0);
	    for (b = 0; b < 6; b++)
		TASK_CHECK (a52_block (ref_st) == 0);
	}
    }
    for (c = 0; c < NCH; c++)
	for (k = 0; k < 256; k++)
	    TASK_CHECK (fabs ((double) a52_test_endpoint_spec (st, 0, c)[k]
			      - (double) a52_test_last_spec (ref_st, c)[k])
			<= 1e-6);

    /* second bridge immediately, no normal frame: missing frame 6,
     * future = frame 7 */
    {
	int fl = layout;
	sample_t lv = 1;
	TASK_CHECK (a52_bridge_frame (st, s.buf + stream_offset (&s, 7),
				      (size_t) s.frame_size[7], 1,
				      &fl, &lv, 0) == 0);
    }
    for (b = 0; b < 12; b++)
	TASK_CHECK (a52_bridge_block (st) == 0);
    TASK_CHECK (a52_bridge_block (st) == 1);

    a52_free (st);
    a52_free (ref_st);
    free (s.buf);
    return 0;
}

const struct task_case task_cases[] = {
    {"spectral", "interpolation_formula_long", spec_interpolation_long},
    {"spectral", "short_endpoint_zeroed", spec_short_endpoint_zero},
    {"spectral", "future_block_types_preserved", spec_future_types_preserved},
    {"playout", "all_layouts_one_frame_gap", play_all_layouts_one_frame},
    {"playout", "two_frame_gap", play_two_frame_gap},
    {"playout", "mixed_short_gap", play_mixed_short_gap},
    {"playout", "distinct_endpoint_levels", play_distinct_endpoint_levels},
    {"playout", "bias_applied_once", play_with_bias},
    {"lifecycle", "overwrite_buffer_then_drain", life_overwrite_then_drain},
    {"lifecycle", "reentry_blocked_while_draining", life_reentry_blocked},
    {"lifecycle", "staging_does_not_touch_delay",
     life_staging_does_not_touch_delay},
    {"lifecycle", "errors_then_normal_playback", life_errors_then_continue},
    {"lifecycle", "requires_complete_prior_frame",
     life_bridge_requires_full_frame},
    {"lifecycle", "output_layout_switch_rejected",
     life_output_layout_switch_rejected},
    {"lifecycle", "back_to_back_bridges", life_back_to_back_bridges},
    {"lifecycle", "second_gap_after_drain", life_second_gap_after_drain},
};
const size_t task_case_count =
    sizeof (task_cases) / sizeof (task_cases[0]);
