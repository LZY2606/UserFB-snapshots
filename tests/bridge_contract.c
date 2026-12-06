/*
 * bridge_contract.c
 *
 * Contract tests for the liba52 gap-bridging API (a52_bridge_frame /
 * a52_bridge_block).  Registered with task_support/check.h in the
 * "spectral", "playout" and "lifecycle" groups; this file intentionally
 * defines no main() (task_support/driver.c provides it).
 *
 * The playout reference is independent of the bridge implementation:
 *   - bridge spectra are rebuilt here from the observed endpoints using the
 *     contract interpolation formula (short endpoint -> zero vector);
 *   - the task_support/reference.h copies of the long/short IMDCT are used
 *     with this test's own persistent per-channel overlap delay, seeded
 *     from the instance's real delay planes;
 *   - the output layout mix is re-implemented here for the supported
 *     layouts and bias is added once to the final PCM.
 *
 * The real decoding entry points (a52_frame/a52_block and the bridge API)
 * are exercised throughout against the shipped non-silent 5.1 fixtures and
 * in-process mutated/CRC-fixed frames.
 */

#include "../task_support/check.h"
#include "../task_support/reference.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

#include "a52.h"
#include "a52_internal.h"

#define BRIDGE_TOL		3.0e-5f
#define FRAME_SIZE		1536
#define FRAME_COUNT		13
#define MAX_CHANNELS		6

/* ------------------------------------------------------------------ */
/* Small utilities                                                     */
/* ------------------------------------------------------------------ */

static uint8_t * read_file (const char * path, long * length)
{
    FILE * f = fopen (path, "rb");
    long n;
    uint8_t * buf;

    if (f == NULL)
	return NULL;
    if (fseek (f, 0, SEEK_END) != 0) {
	fclose (f);
	return NULL;
    }
    n = ftell (f);
    if (n <= 0) {
	fclose (f);
	return NULL;
    }
    rewind (f);
    buf = malloc ((size_t) n + 16);
    if (buf == NULL) {
	fclose (f);
	return NULL;
    }
    if (fread (buf, 1, (size_t) n, f) != (size_t) n) {
	free (buf);
	fclose (f);
	return NULL;
    }
    fclose (f);
    *length = n;
    return buf;
}

/* AC-3 CRC-16 (poly 0x8005, MSB first, init 0), same convention as the
 * library's bridge CRC check: a correct frame leaves residual 0 over the
 * bytes [2, frame_size). */
static uint16_t crc_table[256];
static int crc_table_ready;

static void crc_init (void)
{
    int i, j;

    for (i = 0; i < 256; i++) {
	uint16_t c = (uint16_t) i << 8;

	for (j = 0; j < 8; j++)
	    c = (c & 0x8000) ? (uint16_t) ((c << 1) ^ 0x8005)
			      : (uint16_t) (c << 1);
	crc_table[i] = c;
    }
    crc_table_ready = 1;
}

static uint16_t crc_update (uint16_t crc, const uint8_t * p, size_t n)
{
    while (n--)
	crc = (uint16_t) ((crc << 8) ^
			  crc_table[((crc >> 8) ^ *p++) & 0xff]);
    return crc;
}

/* Rewrite the crc1 field (bytes 2..3) so the frame passes the residual
 * check.  Used to build CRC-valid but syntax-corrupted test frames. */
static void crc_fix_frame (uint8_t * frame, size_t length)
{
    unsigned candidate;

    if (!crc_table_ready)
	crc_init ();
    for (candidate = 0; candidate < 65536; candidate++) {
	frame[2] = (uint8_t) (candidate >> 8);
	frame[3] = (uint8_t) candidate;
	if (crc_update (0, frame + 2, length - 2) == 0)
	    return;
    }
}

static void reference_ensure_init (void)
{
    static int done;

    if (!done) {
	task_reference_init (0);
	done = 1;
    }
}

/* ------------------------------------------------------------------ */
/* Independent reference synthesis + mixing                            */
/* ------------------------------------------------------------------ */

typedef struct {
    sample_t delay[MAX_CHANNELS][256];
} ref_delay_t;

static void ref_render_block (const sample_t * const spec[MAX_CHANNELS],
			      const uint8_t sw[MAX_CHANNELS],
			      ref_delay_t * rd,
			      sample_t src[MAX_CHANNELS][256])
{
    int ch;

    reference_ensure_init ();
    for (ch = 0; ch < MAX_CHANNELS; ch++) {
	memcpy (src[ch], spec[ch], 256 * sizeof (sample_t));
	if (sw[ch])
	    task_reference_short (src[ch], rd->delay[ch], (sample_t) 0.0);
	else
	    task_reference_long (src[ch], rd->delay[ch], (sample_t) 0.0);
    }
}

/* Re-implementation of the acmod=7 output mixes used by liba52's
 * a52_downmix(), writing export-plane order:
 *   A52_3F2R|A52_LFE -> [LFE, L, C, R, SL, SR]
 *   A52_MONO         -> [M]
 *   A52_STEREO/DOLBY -> [L, R]
 * Bias is added once to every exported final PCM plane. */
static void ref_mix_layout (const sample_t src[MAX_CHANNELS][256], int layout,
			    sample_t slev, sample_t bias,
			    sample_t exp[MAX_CHANNELS][256])
{
    int i;

    memset (exp, 0, sizeof (sample_t) * MAX_CHANNELS * 256);

    if (layout & A52_LFE) {
	for (i = 0; i < 256; i++) {
	    exp[0][i] = src[5][i] + bias;	/* LFE */
	    exp[1][i] = src[0][i] + bias;	/* L   */
	    exp[2][i] = src[1][i] + bias;	/* C   */
	    exp[3][i] = src[2][i] + bias;	/* R   */
	    exp[4][i] = src[3][i] + bias;	/* SL  */
	    exp[5][i] = src[4][i] + bias;	/* SR  */
	}
	return;
    }

    switch (layout & A52_CHANNEL_MASK) {
    case A52_MONO:
	for (i = 0; i < 256; i++) {
	    sample_t v = src[0][i] + src[1][i] + src[2][i];

	    if (slev != (sample_t) 0.0)
		v += src[3][i] + src[4][i];
	    exp[0][i] = v + bias;
	}
	break;

    case A52_STEREO:
	for (i = 0; i < 256; i++) {
	    sample_t common = src[1][i];	/* centre */

	    if (slev == (sample_t) 0.0) {
		exp[0][i] = src[0][i] + common + bias;
		exp[1][i] = src[2][i] + common + bias;
	    } else {
		exp[0][i] = src[0][i] + common + src[3][i] + bias;
		exp[1][i] = common + src[2][i] + src[4][i] + bias;
	    }
	}
	break;

    case A52_DOLBY:
	for (i = 0; i < 256; i++) {
	    sample_t common = src[1][i];
	    sample_t surround = src[3][i] + src[4][i];

	    exp[0][i] = src[0][i] + common - surround + bias;
	    exp[1][i] = src[2][i] + common + surround + bias;
	}
	break;

    default:
	/* Plain 3F2R / 3F passthrough (not a matrix layout but kept
	 * complete). */
	{
	    int nout = ((layout & A52_CHANNEL_MASK) == A52_3F) ? 3 : 5;
	    int c;

	    for (c = 0; c < nout; c++)
		for (i = 0; i < 256; i++)
		    exp[c][i] = src[c][i] + bias;
	}
	break;
    }
}

static float compare_planes (const sample_t * pcm,
			    const sample_t exp[MAX_CHANNELS][256],
			    int layout)
{
    int planes = (layout & A52_LFE) ? 6
		 : (layout == A52_MONO) ? 1 : 2;
    int c, i;
    float worst = 0.0f;

    for (c = 0; c < planes; c++)
	for (i = 0; i < 256; i++) {
	    float err = fabsf ((float) pcm[256 * c + i] - (float) exp[c][i]);

	    if (err > worst)
		worst = err;
	}
    return worst;
}

/* Build the independent expected output for drain position p (0-based)
 * and advance the test-owned reference delay.  For bridge blocks the
 * spectra are recomputed with the contract formula; for the six real
 * future blocks the observed staged spectra and types are used. */
static void oracle_position (a52_state_t * s, int p, int K, int layout,
			     sample_t bias, ref_delay_t * rd,
			     sample_t exp[MAX_CHANNELS][256])
{
    const sample_t * spec[MAX_CHANNELS];
    uint8_t sw[MAX_CHANNELS] = {0, 0, 0, 0, 0, 0};
    sample_t spec_buf[MAX_CHANNELS][256];
    sample_t src[MAX_CHANNELS][256];
    int ch;

    if (p < K) {
	sample_t t = (sample_t) (p + 1) / (sample_t) (K + 1);
	sample_t one_minus_t = (sample_t) 1.0 - t;

	for (ch = 0; ch < MAX_CHANNELS; ch++) {
	    const sample_t * left = a52_bridge_test_left_spectrum (s, ch);
	    const sample_t * right = a52_bridge_test_right_spectrum (s, ch);
	    int left_short = a52_bridge_test_left_blksw (s, ch);
	    int right_short = a52_bridge_test_right_blksw (s, ch);
	    int i;

	    for (i = 0; i < 256; i++) {
		sample_t L = left_short ? (sample_t) 0.0 : left[i];
		sample_t R = right_short ? (sample_t) 0.0 : right[i];

		spec_buf[ch][i] = one_minus_t * L + t * R;
	    }
	    spec[ch] = spec_buf[ch];
	}
	/* All synthetic bridge blocks use long synthesis. */
    } else {
	int block = p - K;

	for (ch = 0; ch < MAX_CHANNELS; ch++) {
	    spec[ch] = a52_bridge_test_future_spectrum (s, block, ch);
	    sw[ch] = (uint8_t) a52_bridge_test_future_blksw (s, block, ch);
	}
    }

    ref_render_block (spec, sw, rd, src);
    ref_mix_layout (src, layout, s->slev, bias, exp);
}

/* Drain a staged bridge with the oracle, asserting every produced block
 * against the independent reference and consuming the terminal call.
 * Returns 0 when all blocks matched within BRIDGE_TOL. */
static int drain_oracle (a52_state_t * s, int K, int total, int layout,
			 sample_t bias, ref_delay_t * rd,
			 float * worst_all, float * worst_future,
			 float * worst_first_recovery)
{
    int p;

    *worst_all = 0.0f;
    *worst_future = 0.0f;
    *worst_first_recovery = 0.0f;

    for (p = 0; p < total; p++) {
	sample_t exp[MAX_CHANNELS][256];
	int rc;
	float err;

	oracle_position (s, p, K, layout, bias, rd, exp);

	rc = a52_bridge_block (s);
	if (rc != 0) {
	    fprintf (stderr, "drain: block %d returned %d\n", p, rc);
	    TASK_CHECK (rc == 0);
	    return 1;
	}

	err = compare_planes (a52_samples (s), exp, layout);
	if (err > *worst_all)
	    *worst_all = err;
	if (p >= K) {
	    if (err > *worst_future)
		*worst_future = err;
	    if (p == K)
		*worst_first_recovery = err;
	}
	if (err > BRIDGE_TOL) {
	    fprintf (stderr, "drain tolerance failure p=%d layout=%d err=%.3e\n",
		     p, layout, err);
	    TASK_CHECK (err <= BRIDGE_TOL);
	    return 1;
	}
    }

    TASK_CHECK (a52_bridge_block (s) == 1);
    return 0;
}

static void seed_reference_delay (a52_state_t * s, ref_delay_t * rd, int layout)
{
    int ch;
    int channels = (layout & A52_LFE) ? MAX_CHANNELS : 5;

    memset (rd, 0, sizeof (*rd));
    for (ch = 0; ch < channels; ch++)
	memcpy (rd->delay[ch], a52_bridge_test_delay (s, ch),
		256 * sizeof (sample_t));
}

/* Decode frames [0, nframes) from data with the ordinary API. */
static a52_state_t * predecode (const uint8_t * data, int nframes, int layout,
			       sample_t level, sample_t bias)
{
    a52_state_t * s = a52_init (0);
    int f, b;

    if (s == NULL)
	return NULL;
    for (f = 0; f < nframes; f++) {
	int flags = layout;
	sample_t lv = level;

	if (a52_frame (s, (uint8_t *) (data + (size_t) f * FRAME_SIZE),
		       &flags, &lv, bias) != 0) {
	    a52_free (s);
	    return NULL;
	}
	for (b = 0; b < 6; b++) {
	    if (a52_block (s) != 0) {
		a52_free (s);
		return NULL;
	    }
	}
    }
    return s;
}

static int pcm_finite_and_loud (a52_state_t * s, int channels)
{
    sample_t * pcm = a52_samples (s);
    double energy = 0.0;
    int c, i;

    for (c = 0; c < channels; c++)
	for (i = 0; i < 256; i++) {
	    float v = pcm[256 * c + i];

	    if (!isfinite (v))
		return 0;
	    energy += (double) v * v;
	}
    return energy > 1.0;
}

/* ------------------------------------------------------------------ */
/* spectral group                                                      */
/* ------------------------------------------------------------------ */

static int case_spectral_fixture_properties (void)
{
    long sn = 0, mn = 0;
    uint8_t * sur = read_file ("fixtures/surround.ac3", &sn);
    uint8_t * mix = read_file ("fixtures/surround-mixed.ac3", &mn);
    int f, ch;

    TASK_CHECK (sur != NULL && mix != NULL);
    TASK_CHECK (sn == (long) FRAME_COUNT * FRAME_SIZE);
    TASK_CHECK (mn == (long) FRAME_COUNT * FRAME_SIZE);
    crc_init ();

    for (f = 0; f < FRAME_COUNT; f++) {
	a52_state_t * s = a52_init (0);
	int flags = A52_3F2R | A52_LFE;
	sample_t level = 1.0f;
	int b;

	TASK_CHECK (s != NULL);
	TASK_CHECK (a52_frame (s, sur + (size_t) f * FRAME_SIZE,
			      &flags, &level, 0.0f) == 0);
	TASK_CHECK (flags == (A52_3F2R | A52_LFE));
	for (b = 0; b < 6; b++)
	    TASK_CHECK (a52_block (s) == 0);

	/* The plain fixture is an all-long-block stream. */
	for (ch = 0; ch < 6; ch++)
	    TASK_CHECK (a52_bridge_test_left_blksw (s, ch) == 0);
	for (ch = 0; ch < 6; ch++)
	    TASK_CHECK (memcmp (a52_bridge_test_left_spectrum (s, ch),
				a52_bridge_test_obs_spectrum (s, ch),
				256 * sizeof (sample_t)) == 0);
	a52_free (s);

	s = a52_init (0);
	flags = A52_3F2R | A52_LFE;
	level = 1.0f;
	TASK_CHECK (a52_frame (s, mix + (size_t) f * FRAME_SIZE,
			      &flags, &level, 0.0f) == 0);
	for (b = 0; b < 6; b++)
	    TASK_CHECK (a52_block (s) == 0);

	/* Derived mixed fixture: block 5 (the gap left endpoint) carries
	 * short blocks on channels C (1) and SR (4), deterministically in
	 * every frame. */
	TASK_CHECK (a52_bridge_test_left_blksw (s, 0) == 0);
	TASK_CHECK (a52_bridge_test_left_blksw (s, 1) == 1);
	TASK_CHECK (a52_bridge_test_left_blksw (s, 2) == 0);
	TASK_CHECK (a52_bridge_test_left_blksw (s, 3) == 0);
	TASK_CHECK (a52_bridge_test_left_blksw (s, 4) == 1);
	TASK_CHECK (a52_bridge_test_left_blksw (s, 5) == 0);
	for (ch = 0; ch < 6; ch++)
	    TASK_CHECK (memcmp (a52_bridge_test_left_spectrum (s, ch),
				a52_bridge_test_obs_spectrum (s, ch),
				256 * sizeof (sample_t)) == 0);
	a52_free (s);
    }

    /* The future frame's first block (right endpoint) of mixed F4/F5 uses
     * short blocks on L (0) and SL (3), and every endpoint has real
     * bipolar coefficients plus LFE energy. */
    for (f = 4; f <= 5; f++) {
	a52_state_t * s = a52_init (0);
	int flags = A52_3F2R | A52_LFE;
	sample_t level = 1.0f;
	int total_pos = 0, total_neg = 0, lfe_nz = 0;
	float lfe_max = 0.0f;

	TASK_CHECK (a52_frame (s, mix + (size_t) f * FRAME_SIZE,
			      &flags, &level, 0.0f) == 0);
	TASK_CHECK (a52_block (s) == 0);	/* block 0 only */
	TASK_CHECK (a52_bridge_test_obs_blksw (s, 0) == 1);
	TASK_CHECK (a52_bridge_test_obs_blksw (s, 1) == 0);
	TASK_CHECK (a52_bridge_test_obs_blksw (s, 2) == 0);
	TASK_CHECK (a52_bridge_test_obs_blksw (s, 3) == 1);
	TASK_CHECK (a52_bridge_test_obs_blksw (s, 4) == 0);
	for (ch = 0; ch < 5; ch++) {
	    const sample_t * sp = a52_bridge_test_obs_spectrum (s, ch);
	    int i;
	    float mx = 0.0f;

	    for (i = 0; i < 256; i++) {
		float v = (float) sp[i];

		if (v > 0.0f) total_pos++;
		if (v < 0.0f) total_neg++;
		if (fabsf (v) > mx) mx = fabsf (v);
	    }
	    TASK_CHECK (mx > 0.01f);
	}
	{
	    const sample_t * lfe = a52_bridge_test_obs_spectrum (s, 5);
	    int i;

	    for (i = 0; i < 256; i++) {
		if (lfe[i] != 0.0f) lfe_nz++;
		if (fabsf ((float) lfe[i]) > lfe_max)
		    lfe_max = fabsf ((float) lfe[i]);
	    }
	}
	TASK_CHECK (total_pos > 100 && total_neg > 100);
	TASK_CHECK (lfe_nz >= 7 && lfe_max > 0.01f);
	printf ("  material F%d: bipolar coeffs +%d/-%d LFE nz=%d max=%.4f\n",
		f, total_pos, total_neg, lfe_nz, lfe_max);
	a52_free (s);
    }

    free (sur);
    free (mix);
    return 0;
}

/* Verify the staged bridge spectra equal the independent contract formula
 * for every interpolated block and channel, including the short-endpoint
 * zeroing rule.  missing selects 1 (mixed F4) or 2 (mixed F5, level 0.5). */
static int spectral_formula_case (unsigned missing, int future_frame,
				  sample_t future_level, int check_level_scale)
{
    long mn = 0;
    uint8_t * mix = read_file ("fixtures/surround-mixed.ac3", &mn);
    a52_state_t * s;
    int flags = A52_3F2R | A52_LFE;
    sample_t level = 1.0f;
    int K = (int) missing * 6;
    int j, ch, i;
    float worst = 0.0f;

    TASK_CHECK (mix != NULL && mn == (long) FRAME_COUNT * FRAME_SIZE);
    s = predecode (mix, 3, A52_3F2R | A52_LFE, 1.0f, 0.0f);
    TASK_CHECK (s != NULL);

    flags = A52_3F2R | A52_LFE;
    level = future_level;
    TASK_CHECK (a52_bridge_frame (s, mix + (size_t) future_frame * FRAME_SIZE,
				  FRAME_SIZE, missing, &flags, &level,
				  0.0f) == 0);
    TASK_CHECK (flags == (A52_3F2R | A52_LFE));
    TASK_CHECK (level == future_level);
    TASK_CHECK (a52_bridge_test_phase (s) == A52_BRIDGE_PLAY);
    TASK_CHECK (a52_bridge_test_left_ready (s) == 1);

    for (j = 0; j < K; j++) {
	sample_t t = (sample_t) (j + 1) / (sample_t) (K + 1);
	sample_t omt = (sample_t) 1.0 - t;

	for (ch = 0; ch < MAX_CHANNELS; ch++) {
	    const sample_t * L = a52_bridge_test_left_spectrum (s, ch);
	    const sample_t * R = a52_bridge_test_right_spectrum (s, ch);
	    int ls = a52_bridge_test_left_blksw (s, ch);
	    int rs = a52_bridge_test_right_blksw (s, ch);
	    const sample_t * got = a52_bridge_test_gen_spectrum (s, j, ch);
	    float vecmax = 0.0f;

	    TASK_CHECK (L != NULL && R != NULL && got != NULL);
	    for (i = 0; i < 256; i++) {
		sample_t expect = omt * (ls ? (sample_t) 0.0 : L[i])
				+ t * (rs ? (sample_t) 0.0 : R[i]);
		float err = fabsf ((float) got[i] - (float) expect);

		if (err > vecmax) vecmax = err;
		if (err > worst) worst = err;
	    }
	    TASK_CHECK (vecmax <= 1.0e-6f);
	}
    }
    printf ("  formula missing=%u F%d level=%.2f K=%d spectrum worst=%.2e\n",
	    missing, future_frame, (double) future_level, K, worst);

    if (check_level_scale) {
	/* The future frame is parsed at future_level while the left
	 * endpoint keeps the old level-1 gain: the staged right endpoint
	 * must scale by future_level relative to a level-1 decode of the
	 * same frame's first block. */
	a52_state_t * ctl = a52_init (0);
	int cflags = A52_3F2R | A52_LFE;
	sample_t clevel = 1.0f;
	float scale_worst = 0.0f;

	TASK_CHECK (ctl != NULL);
	TASK_CHECK (a52_frame (ctl, mix + (size_t) future_frame * FRAME_SIZE,
			      &cflags, &clevel, 0.0f) == 0);
	TASK_CHECK (a52_block (ctl) == 0);
	for (ch = 0; ch < MAX_CHANNELS; ch++) {
	    const sample_t * right = a52_bridge_test_right_spectrum (s, ch);
	    const sample_t * ref = a52_bridge_test_obs_spectrum (ctl, ch);

	    for (i = 0; i < 256; i++) {
		float expect = (float) future_level * (float) ref[i];
		float err = fabsf ((float) right[i] - expect);

		if (err > scale_worst) scale_worst = err;
	    }
	}
	printf ("  level scale %.2f vs level-1 decode worst=%.2e\n",
		(double) future_level, scale_worst);
	TASK_CHECK (scale_worst <= 1.0e-5f);
	a52_free (ctl);
    }

    /* Drain and release the staging before freeing. */
    while (a52_bridge_block (s) == 0) {
    }
    TASK_CHECK (a52_bridge_block (s) == 1);
    a52_free (s);
    free (mix);
    return 0;
}

static int case_spectral_formula_m1 (void)
{
    return spectral_formula_case (1, 4, 1.0f, 0);
}

static int case_spectral_formula_m2_levels (void)
{
    return spectral_formula_case (2, 5, 0.5f, 1);
}

/* ------------------------------------------------------------------ */
/* playout group                                                       */
/* ------------------------------------------------------------------ */

static int case_playout_matrix (void)
{
    long sn = 0, mn = 0;
    uint8_t * files[2];
    const char * names[2] = {"fixtures/surround.ac3",
			     "fixtures/surround-mixed.ac3"};
    int layouts[4] = {A52_3F2R | A52_LFE, A52_MONO, A52_STEREO, A52_DOLBY};
    float levels[2] = {1.0f, 0.75f};
    float biases[2] = {0.0f, 0.01f};
    int fi, li, mi, lvi, bi;
    float global_worst = 0.0f;
    int scenarios = 0;

    files[0] = read_file (names[0], &sn);
    files[1] = read_file (names[1], &mn);
    TASK_CHECK (files[0] != NULL && files[1] != NULL);
    TASK_CHECK (sn == mn && sn == (long) FRAME_COUNT * FRAME_SIZE);
    reference_ensure_init ();

    for (fi = 0; fi < 2; fi++) {
	for (li = 0; li < 4; li++) {
	    for (mi = 1; mi <= 2; mi++) {
		for (lvi = 0; lvi < 2; lvi++) {
		    for (bi = 0; bi < 2; bi++) {
			int layout = layouts[li];
			unsigned missing = (unsigned) mi;
			sample_t flevel = levels[lvi];
			sample_t bias = biases[bi];
			int future_frame = 3 + mi;	/* pre F0..F2 */
			int K = mi * 6;
			int total = K + 6;
			a52_state_t * s = predecode (files[fi], 3, layout,
						     1.0f, 0.0f);
			ref_delay_t rd;
			int flags = layout;
			sample_t level = flevel;
			float worst = 0.0f, wfut = 0.0f, wfirst = 0.0f;

			TASK_CHECK (s != NULL);
			seed_reference_delay (s, &rd, layout);

			TASK_CHECK (a52_bridge_frame (
				    s, files[fi] + (size_t) future_frame * FRAME_SIZE,
				    FRAME_SIZE, missing, &flags, &level,
				    bias) == 0);
			TASK_CHECK (flags == layout);
			TASK_CHECK (level == flevel);
			TASK_CHECK (a52_bridge_test_phase (s) == A52_BRIDGE_PLAY);

			if (drain_oracle (s, K, total, layout, bias, &rd,
					  &worst, &wfut, &wfirst) != 0)
			    return 1;
			if (worst > global_worst)
			    global_worst = worst;
			printf ("  playout %-22s layout=%2d m=%d lvl=%.2f "
				"bias=%.2f worst=%.2e future=%.2e "
				"firstRec=%.2e\n",
				names[fi], layout, mi, (double) flevel,
				(double) bias, worst, wfut, wfirst);
			TASK_CHECK (worst <= BRIDGE_TOL);
			TASK_CHECK (wfut <= BRIDGE_TOL);
			TASK_CHECK (wfirst <= BRIDGE_TOL);
			a52_free (s);
			scenarios++;
		    }
		}
	    }
	}
    }
    printf ("  matrix scenarios=%d global_max=%.3e (tol %.0e)\n",
	    scenarios, global_worst, BRIDGE_TOL);
    TASK_CHECK (scenarios == 64);
    TASK_CHECK (global_worst <= BRIDGE_TOL);
    free (files[0]);
    free (files[1]);
    return 0;
}

/* Deep playout case: missing=2 on the mixed 5.1 stream with a different
 * future level and nonzero bias; checks the first recovery block and the
 * following two ordinary frames against the continuing reference delay. */
static int case_playout_recovery_and_post (void)
{
    long mn = 0;
    uint8_t * mix = read_file ("fixtures/surround-mixed.ac3", &mn);
    a52_state_t * s;
    ref_delay_t rd;
    int layout = A52_3F2R | A52_LFE;
    unsigned missing = 2;
    int future_frame = 5;
    int K = 12, total = 18;
    int flags = layout;
    sample_t level = 0.5f;
    sample_t bias = 0.01f;
    float worst = 0.0f, wfut = 0.0f, wfirst = 0.0f;
    int pf, b;

    TASK_CHECK (mix != NULL && mn == (long) FRAME_COUNT * FRAME_SIZE);
    reference_ensure_init ();
    s = predecode (mix, 3, layout, 1.0f, 0.0f);
    TASK_CHECK (s != NULL);
    seed_reference_delay (s, &rd, layout);

    TASK_CHECK (a52_bridge_frame (s, mix + (size_t) future_frame * FRAME_SIZE,
				  FRAME_SIZE, missing, &flags, &level,
				  bias) == 0);
    TASK_CHECK (flags == layout);
    TASK_CHECK (drain_oracle (s, K, total, layout, bias, &rd,
			      &worst, &wfut, &wfirst) == 0);
    printf ("  recovery bridge: worst=%.3e future6=%.3e firstRecovery=%.3e\n",
	    worst, wfut, wfirst);
    TASK_CHECK (worst <= BRIDGE_TOL);
    TASK_CHECK (wfirst <= BRIDGE_TOL);

    /* Two frames after the staged future frame, decoded through the
     * ordinary entry points; the reference delay keeps evolving from the
     * bridge sequence's own persistent history. */
    for (pf = future_frame + 1; pf <= future_frame + 2; pf++) {
	int fflags = layout;
	sample_t flevel = 1.0f;

	TASK_CHECK (a52_frame (s, mix + (size_t) pf * FRAME_SIZE,
			      &fflags, &flevel, 0.0f) == 0);
	TASK_CHECK (fflags == layout);
	for (b = 0; b < 6; b++) {
	    const sample_t * spec[MAX_CHANNELS];
	    uint8_t sw[MAX_CHANNELS] = {0, 0, 0, 0, 0, 0};
	    sample_t src[MAX_CHANNELS][256];
	    sample_t exp[MAX_CHANNELS][256];
	    int ch;
	    float err;

	    TASK_CHECK (a52_block (s) == 0);
	    for (ch = 0; ch < MAX_CHANNELS; ch++) {
		spec[ch] = a52_bridge_test_obs_spectrum (s, ch);
		sw[ch] = (uint8_t) a52_bridge_test_obs_blksw (s, ch);
		TASK_CHECK (spec[ch] != NULL);
	    }
	    ref_render_block (spec, sw, &rd, src);
	    ref_mix_layout (src, layout, s->slev, 0.0f, exp);
	    err = compare_planes (a52_samples (s), exp, layout);
	    if (err > worst) worst = err;
	    if (err > BRIDGE_TOL)
		fprintf (stderr, "post frame %d block %d err=%.3e\n",
			 pf, b, err);
	    TASK_CHECK (err <= BRIDGE_TOL);
	}
	TASK_CHECK (pcm_finite_and_loud (s, 6));
	printf ("  post frame F%d decoded and matched (running worst=%.3e)\n",
		pf, worst);
    }
    TASK_CHECK (worst <= BRIDGE_TOL);
    a52_free (s);
    free (mix);
    return 0;
}

/* ------------------------------------------------------------------ */
/* lifecycle group                                                     */
/* ------------------------------------------------------------------ */

/* Overwrite the caller buffer after staging, hammer re-entry while the
 * drain is pending, compare every drained block to the oracle, then check
 * repeated terminal drains leave the PCM state untouched and ordinary
 * decoding resumes. */
static int case_lifecycle_reentry_overwrite (void)
{
    long mn = 0;
    uint8_t * mix = read_file ("fixtures/surround-mixed.ac3", &mn);
    uint8_t * nextbuf;
    a52_state_t * s;
    ref_delay_t rd;
    int layout = A52_3F2R | A52_LFE;
    int flags = layout;
    sample_t level = 1.0f;
    float worst = 0.0f, wfut = 0.0f, wfirst = 0.0f;
    float * snapshot;
    int i;

    TASK_CHECK (mix != NULL && mn == (long) FRAME_COUNT * FRAME_SIZE);
    reference_ensure_init ();
    s = predecode (mix, 3, layout, 1.0f, 0.0f);
    TASK_CHECK (s != NULL);
    seed_reference_delay (s, &rd, layout);

    nextbuf = malloc (FRAME_SIZE);
    TASK_CHECK (nextbuf != NULL);
    memcpy (nextbuf, mix + 4 * FRAME_SIZE, FRAME_SIZE);

    TASK_CHECK (a52_bridge_frame (s, nextbuf, FRAME_SIZE, 1,
				  &flags, &level, 0.0f) == 0);
    TASK_CHECK (flags == layout);

    /* The contract allows the caller to overwrite/release next once the
     * frame is staged; do it before producing any block. */
    memset (nextbuf, 0xCC, FRAME_SIZE);

    /* Re-entry during the drain must fail and must not replace content. */
    {
	int rf = layout;
	sample_t rl = 1.0f;

	TASK_CHECK (a52_bridge_frame (s, mix + 5 * FRAME_SIZE, FRAME_SIZE, 1,
				      &rf, &rl, 0.0f) != 0);
	TASK_CHECK (a52_frame (s, mix + 5 * FRAME_SIZE, &rf, &rl, 0.0f) != 0);
	TASK_CHECK (a52_block (s) != 0);
	TASK_CHECK (a52_bridge_frame (s, NULL, 0, 1, &rf, &rl, 0.0f) != 0);
	TASK_CHECK (a52_bridge_test_phase (s) == A52_BRIDGE_PLAY);
    }

    TASK_CHECK (drain_oracle (s, 6, 12, layout, 0.0f, &rd,
			      &worst, &wfut, &wfirst) == 0);
    printf ("  overwrite+reentry drain worst=%.3e\n", worst);
    TASK_CHECK (worst <= BRIDGE_TOL);
    TASK_CHECK (a52_bridge_test_phase (s) == A52_BRIDGE_IDLE);

    /* Repeated terminal drains return 1 and do not change the PCM planes
     * (or anything else in samples). */
    snapshot = malloc ((size_t) 256 * 12 * sizeof (sample_t));
    TASK_CHECK (snapshot != NULL);
    memcpy (snapshot, s->samples, (size_t) 256 * 12 * sizeof (sample_t));
    for (i = 0; i < 3; i++)
	TASK_CHECK (a52_bridge_block (s) == 1);
    TASK_CHECK (memcmp (snapshot, s->samples,
			(size_t) 256 * 12 * sizeof (sample_t)) == 0);
    TASK_CHECK (a52_bridge_test_phase (s) == A52_BRIDGE_IDLE);
    free (snapshot);
    free (nextbuf);

    /* Ordinary playback resumes on the same instance. */
    for (i = 5; i <= 6; i++) {
	int fflags = layout;
	sample_t flevel = 1.0f;
	int b;

	TASK_CHECK (a52_frame (s, mix + (size_t) i * FRAME_SIZE,
			      &fflags, &flevel, 0.0f) == 0);
	for (b = 0; b < 6; b++)
	    TASK_CHECK (a52_block (s) == 0);
	TASK_CHECK (pcm_finite_and_loud (s, 6));
    }

    a52_free (s);
    free (mix);
    return 0;
}

/* Exhaustive validation/rejection table with flags/level preservation. */
static int case_lifecycle_rejections (void)
{
    long mn = 0;
    uint8_t * mix = read_file ("fixtures/surround-mixed.ac3", &mn);
    a52_state_t * s;
    uint8_t * tmp;
    int flags;
    sample_t level;
    int b;

    TASK_CHECK (mix != NULL && mn == (long) FRAME_COUNT * FRAME_SIZE);
    crc_init ();
    s = predecode (mix, 1, A52_3F2R | A52_LFE, 1.0f, 0.0f);	/* F0 only */
    TASK_CHECK (s != NULL);
    tmp = malloc (FRAME_SIZE);
    TASK_CHECK (tmp != NULL);

    /* Null pointers. */
    flags = A52_3F2R | A52_LFE; level = 1.0f;
    TASK_CHECK (a52_bridge_frame (NULL, mix + FRAME_SIZE, FRAME_SIZE, 1,
				 &flags, &level, 0) != 0);
    TASK_CHECK (a52_bridge_frame (s, NULL, FRAME_SIZE, 1,
				 &flags, &level, 0) != 0);
    TASK_CHECK (a52_bridge_frame (s, mix + FRAME_SIZE, FRAME_SIZE, 1,
				 NULL, &level, 0) != 0);
    TASK_CHECK (a52_bridge_frame (s, mix + FRAME_SIZE, FRAME_SIZE, 1,
				 &flags, NULL, 0) != 0);

    /* missing out of range. */
    TASK_CHECK (a52_bridge_frame (s, mix + FRAME_SIZE, FRAME_SIZE, 0,
				 &flags, &level, 0) != 0);
    TASK_CHECK (a52_bridge_frame (s, mix + FRAME_SIZE, FRAME_SIZE, 3,
				 &flags, &level, 0) != 0);

    /* length / sync header mismatches. */
    TASK_CHECK (a52_bridge_frame (s, mix + FRAME_SIZE, FRAME_SIZE - 1, 1,
				 &flags, &level, 0) != 0);
    TASK_CHECK (a52_bridge_frame (s, mix + FRAME_SIZE, FRAME_SIZE + 1, 1,
				 &flags, &level, 0) != 0);
    TASK_CHECK (a52_bridge_frame (s, mix + FRAME_SIZE, 0, 1,
				 &flags, &level, 0) != 0);
    memcpy (tmp, mix + FRAME_SIZE, FRAME_SIZE);
    tmp[0] = 0x00;
    tmp[1] = 0x00;
    TASK_CHECK (a52_bridge_frame (s, tmp, FRAME_SIZE, 1,
				 &flags, &level, 0) != 0);

    /* CRC failure must reject and leave flags/level untouched. */
    memcpy (tmp, mix + 4 * FRAME_SIZE, FRAME_SIZE);
    tmp[100] ^= 0xFF;
    flags = A52_3F2R | A52_LFE;
    level = 0.424242f;
    TASK_CHECK (a52_bridge_frame (s, tmp, FRAME_SIZE, 1,
				 &flags, &level, 0) != 0);
    TASK_CHECK (flags == (A52_3F2R | A52_LFE));
    TASK_CHECK (level == 0.424242f);

    /* Unsupported / mismatched output layouts; flags must not change. */
    memcpy (tmp, mix + 4 * FRAME_SIZE, FRAME_SIZE);
    crc_fix_frame (tmp, FRAME_SIZE);	/* valid CRC, valid frame */
    flags = 15;				/* raw mask > A52_DOLBY */
    level = 1.0f;
    TASK_CHECK (a52_bridge_frame (s, tmp, FRAME_SIZE, 1,
				 &flags, &level, 0) != 0);
    TASK_CHECK (flags == 15);
    flags = A52_MONO;			/* pre-gap instance is 5.1 */
    TASK_CHECK (a52_bridge_frame (s, tmp, FRAME_SIZE, 1,
				 &flags, &level, 0) != 0);
    TASK_CHECK (flags == A52_MONO);
    flags = A52_STEREO;
    TASK_CHECK (a52_bridge_frame (s, tmp, FRAME_SIZE, 1,
				 &flags, &level, 0) != 0);
    TASK_CHECK (flags == A52_STEREO);
    flags = A52_DOLBY;
    TASK_CHECK (a52_bridge_frame (s, tmp, FRAME_SIZE, 1,
				 &flags, &level, 0) != 0);
    TASK_CHECK (flags == A52_DOLBY);

    /* Legal framing + CRC but corrupted block syntax -> parse failure. */
    memcpy (tmp, mix + 4 * FRAME_SIZE, FRAME_SIZE);
    tmp[10] ^= 0xFF;
    crc_fix_frame (tmp, FRAME_SIZE);
    flags = A52_3F2R | A52_LFE;
    level = 1.0f;
    TASK_CHECK (a52_bridge_frame (s, tmp, FRAME_SIZE, 1,
				 &flags, &level, 0) != 0);
    TASK_CHECK (flags == (A52_3F2R | A52_LFE));
    TASK_CHECK (a52_bridge_test_phase (s) == A52_BRIDGE_IDLE);

    /* Previous frame not complete: fresh state, header only, three blocks. */
    {
	a52_state_t * fresh = a52_init (0);
	int ff = A52_3F2R | A52_LFE;
	sample_t fl = 1.0f;

	TASK_CHECK (fresh != NULL);
	TASK_CHECK (a52_bridge_frame (fresh, mix + FRAME_SIZE, FRAME_SIZE, 1,
				      &ff, &fl, 0) != 0);
	TASK_CHECK (a52_frame (fresh, mix + FRAME_SIZE, &ff, &fl, 0) == 0);
	TASK_CHECK (a52_bridge_frame (fresh, mix + FRAME_SIZE, FRAME_SIZE, 1,
				      &ff, &fl, 0) != 0);
	for (b = 0; b < 3; b++)
	    TASK_CHECK (a52_block (fresh) == 0);
	TASK_CHECK (a52_bridge_frame (fresh, mix + FRAME_SIZE, FRAME_SIZE, 1,
				      &ff, &fl, 0) != 0);
	a52_free (fresh);
    }

    /* The rejected attempts must not have broken normal playback. */
    flags = A52_3F2R | A52_LFE;
    level = 1.0f;
    TASK_CHECK (a52_frame (s, mix + FRAME_SIZE, &flags, &level, 0) == 0);
    for (b = 0; b < 6; b++)
	TASK_CHECK (a52_block (s) == 0);
    TASK_CHECK (pcm_finite_and_loud (s, 6));

    free (tmp);
    a52_free (s);
    free (mix);
    return 0;
}

/* Failed bridge calls (bad CRC and CRC-valid parse failure) followed by
 * ordinary decoding must produce PCM identical to an uninterrupted
 * control decode of the same frames. */
static int case_lifecycle_failed_then_continue_pcm (void)
{
    long mn = 0;
    uint8_t * mix = read_file ("fixtures/surround-mixed.ac3", &mn);
    a52_state_t * ctl, * s;
    uint8_t * badcrc, * badsyntax;
    float * store;
    int f, b, ch, i;
    float maxdiff = 0.0f;

    TASK_CHECK (mix != NULL && mn == (long) FRAME_COUNT * FRAME_SIZE);
    crc_init ();

    ctl = a52_init (0);
    s = predecode (mix, 3, A52_3F2R | A52_LFE, 1.0f, 0.0f);
    TASK_CHECK (ctl != NULL && s != NULL);

    badcrc = malloc (FRAME_SIZE);
    badsyntax = malloc (FRAME_SIZE);
    store = malloc ((size_t) 5 * 6 * MAX_CHANNELS * 256 * sizeof (float));
    TASK_CHECK (badcrc != NULL && badsyntax != NULL && store != NULL);

    /* Control warms up through F0..F2 exactly like the test instance, so
     * the cross-frame parser/overlap state matches before F3. */
    for (f = 0; f < 3; f++) {
	int flags = A52_3F2R | A52_LFE;
	sample_t level = 1.0f;
	int b;

	TASK_CHECK (a52_frame (ctl, mix + (size_t) f * FRAME_SIZE,
			      &flags, &level, 0) == 0);
	for (b = 0; b < 6; b++)
	    TASK_CHECK (a52_block (ctl) == 0);
    }

    /* Control: decode F3..F7 and store every block's six planes. */
    for (f = 3; f <= 7; f++) {
	int flags = A52_3F2R | A52_LFE;
	sample_t level = 1.0f;
	int b;

	TASK_CHECK (a52_frame (ctl, mix + (size_t) f * FRAME_SIZE,
			      &flags, &level, 0) == 0);
	for (b = 0; b < 6; b++) {
	    int idx = ((f - 3) * 6 + b) * MAX_CHANNELS * 256;

	    TASK_CHECK (a52_block (ctl) == 0);
	    memcpy (store + idx, a52_samples (ctl),
		    MAX_CHANNELS * 256 * sizeof (sample_t));
	}
    }

    /* Two failed bridge attempts against the recovered instance. */
    memcpy (badcrc, mix + 4 * FRAME_SIZE, FRAME_SIZE);
    badcrc[100] ^= 0xFF;
    {
	int flags = A52_3F2R | A52_LFE;
	sample_t level = 1.0f;

	TASK_CHECK (a52_bridge_frame (s, badcrc, FRAME_SIZE, 1,
				     &flags, &level, 0) != 0);
    }
    memcpy (badsyntax, mix + 4 * FRAME_SIZE, FRAME_SIZE);
    badsyntax[10] ^= 0xFF;
    crc_fix_frame (badsyntax, FRAME_SIZE);
    {
	int flags = A52_3F2R | A52_LFE;
	sample_t level = 1.0f;

	TASK_CHECK (a52_bridge_frame (s, badsyntax, FRAME_SIZE, 1,
				     &flags, &level, 0) != 0);
    }
    TASK_CHECK (a52_bridge_test_phase (s) == A52_BRIDGE_IDLE);

    /* Continue the real stream F3..F7 and compare block-by-block. */
    for (f = 3; f <= 7; f++) {
	int flags = A52_3F2R | A52_LFE;
	sample_t level = 1.0f;

	TASK_CHECK (a52_frame (s, mix + (size_t) f * FRAME_SIZE,
			      &flags, &level, 0) == 0);
	for (b = 0; b < 6; b++) {
	    int idx = ((f - 3) * 6 + b) * MAX_CHANNELS * 256;

	    TASK_CHECK (a52_block (s) == 0);
	    for (ch = 0; ch < MAX_CHANNELS; ch++)
		for (i = 0; i < 256; i++) {
		    float d = fabsf ((float) a52_samples (s)[256 * ch + i]
				     - store[idx + ch * 256 + i]);

		    if (d > maxdiff) maxdiff = d;
		}
	}
	TASK_CHECK (pcm_finite_and_loud (s, 6));
    }
    printf ("  post-error normal decode vs uninterrupted control maxdiff=%.3e\n",
	    maxdiff);
    TASK_CHECK (maxdiff <= 1.0e-6f);

    free (store);
    free (badsyntax);
    free (badcrc);
    a52_free (ctl);
    a52_free (s);
    free (mix);
    return 0;
}

/* After a drained bridge and two ordinary frames, another gap can be
 * bridged using the newly captured left endpoint. */
static int case_lifecycle_second_bridge (void)
{
    long mn = 0;
    uint8_t * mix = read_file ("fixtures/surround-mixed.ac3", &mn);
    a52_state_t * s;
    ref_delay_t rd;
    int layout = A52_3F2R | A52_LFE;
    float worst = 0.0f, wfut = 0.0f, wfirst = 0.0f;
    int f;

    TASK_CHECK (mix != NULL && mn == (long) FRAME_COUNT * FRAME_SIZE);
    reference_ensure_init ();
    s = predecode (mix, 3, layout, 1.0f, 0.0f);
    TASK_CHECK (s != NULL);

    /* First bridge: missing=1, future F4. */
    seed_reference_delay (s, &rd, layout);
    {
	int flags = layout;
	sample_t level = 1.0f;

	TASK_CHECK (a52_bridge_frame (s, mix + 4 * FRAME_SIZE, FRAME_SIZE, 1,
				      &flags, &level, 0.0f) == 0);
	TASK_CHECK (drain_oracle (s, 6, 12, layout, 0.0f, &rd,
				  &worst, &wfut, &wfirst) == 0);
	TASK_CHECK (worst <= BRIDGE_TOL);
    }

    /* Two ordinary frames establish a fresh pre-gap endpoint at F6 B5. */
    for (f = 5; f <= 6; f++) {
	int flags = layout;
	sample_t level = 1.0f;
	int b;

	TASK_CHECK (a52_frame (s, mix + (size_t) f * FRAME_SIZE,
			      &flags, &level, 0.0f) == 0);
	for (b = 0; b < 6; b++)
	    TASK_CHECK (a52_block (s) == 0);
    }
    TASK_CHECK (a52_bridge_test_left_ready (s) == 1);
    TASK_CHECK (a52_bridge_test_left_blksw (s, 1) == 1); /* mixed B5 pattern */

    /* Second bridge: missing=2 (gap F7,F8), future F9, new level/bias. */
    seed_reference_delay (s, &rd, layout);
    {
	int flags = layout;
	sample_t level = 0.9f;
	sample_t bias = 0.005f;

	TASK_CHECK (a52_bridge_frame (s, mix + 9 * FRAME_SIZE, FRAME_SIZE, 2,
				      &flags, &level, bias) == 0);
	TASK_CHECK (flags == layout);
	TASK_CHECK (drain_oracle (s, 12, 18, layout, bias, &rd,
				  &worst, &wfut, &wfirst) == 0);
	printf ("  second bridge worst=%.3e firstRecovery=%.3e\n",
		worst, wfirst);
	TASK_CHECK (worst <= BRIDGE_TOL);
	TASK_CHECK (wfirst <= BRIDGE_TOL);
    }
    TASK_CHECK (a52_bridge_block (s) == 1);	/* already consumed by drain */
    a52_free (s);
    free (mix);
    return 0;
}

/* A bridge may follow exactly one complete pre-gap frame, and the caller
 * may free the future-frame buffer as soon as bridge_frame returns. */
static int case_lifecycle_one_pre_frame_free_buffer (void)
{
    long mn = 0;
    uint8_t * mix = read_file ("fixtures/surround-mixed.ac3", &mn);
    uint8_t * nextbuf;
    a52_state_t * s;
    ref_delay_t rd;
    int layout = A52_3F2R | A52_LFE;
    int flags = layout;
    sample_t level = 1.0f;
    float worst = 0.0f, wfut = 0.0f, wfirst = 0.0f;
    int b;

    TASK_CHECK (mix != NULL && mn == (long) FRAME_COUNT * FRAME_SIZE);
    reference_ensure_init ();

    /* Exactly one fully decoded frame (F0); its block 5 is the left
     * endpoint.  missing=1 skips F1; the future good frame is F2. */
    s = predecode (mix, 1, layout, 1.0f, 0.0f);
    TASK_CHECK (s != NULL);
    TASK_CHECK (a52_bridge_test_left_ready (s) == 1);
    seed_reference_delay (s, &rd, layout);

    nextbuf = malloc (FRAME_SIZE);
    TASK_CHECK (nextbuf != NULL);
    memcpy (nextbuf, mix + 2 * FRAME_SIZE, FRAME_SIZE);

    TASK_CHECK (a52_bridge_frame (s, nextbuf, FRAME_SIZE, 1,
				  &flags, &level, 0.0f) == 0);
    TASK_CHECK (flags == layout);
    free (nextbuf);			/* contract: caller may release now */

    TASK_CHECK (drain_oracle (s, 6, 12, layout, 0.0f, &rd,
			      &worst, &wfut, &wfirst) == 0);
    printf ("  one pre-frame + freed next buffer drain worst=%.3e\n", worst);
    TASK_CHECK (worst <= BRIDGE_TOL);

    /* Resume ordinary decoding at F3 (the frame after the staged F2). */
    flags = layout;
    level = 1.0f;
    TASK_CHECK (a52_frame (s, mix + 3 * FRAME_SIZE, &flags, &level, 0.0f) == 0);
    for (b = 0; b < 6; b++)
	TASK_CHECK (a52_block (s) == 0);
    TASK_CHECK (pcm_finite_and_loud (s, 6));

    a52_free (s);
    free (mix);
    return 0;
}

/* ------------------------------------------------------------------ */
/* Registration (no main; task_support/driver.c supplies it)           */
/* ------------------------------------------------------------------ */

const struct task_case task_cases[] = {
    {"spectral", "fixture_endpoint_material",
     case_spectral_fixture_properties},
    {"spectral", "interpolation_formula_missing1",
     case_spectral_formula_m1},
    {"spectral", "interpolation_formula_missing2_levels",
     case_spectral_formula_m2_levels},
    {"playout", "full_matrix_fixtures_layouts_gaps_levels",
     case_playout_matrix},
    {"playout", "first_recovery_and_next_two_frames",
     case_playout_recovery_and_post},
    {"lifecycle", "overwrite_reentry_repeat_drain_resume",
     case_lifecycle_reentry_overwrite},
    {"lifecycle", "validation_rejection_table",
     case_lifecycle_rejections},
    {"lifecycle", "failed_calls_then_continue_pcm",
     case_lifecycle_failed_then_continue_pcm},
    {"lifecycle", "second_gap_after_normal_playback",
     case_lifecycle_second_bridge},
    {"lifecycle", "one_pre_frame_and_free_next_buffer",
     case_lifecycle_one_pre_frame_free_buffer},
};

const size_t task_case_count =
    sizeof (task_cases) / sizeof (task_cases[0]);
