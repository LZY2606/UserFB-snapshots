/*
 * bridge.c
 *
 * Gap bridging for liba52.
 *
 * The bridge path splits the decoder pipeline at the spectrum boundary:
 *
 *   a52_frame()/a52_block()  ->  a52_block_parse()   (source spectra)
 *                              ->  a52_block_synthesize() (IMDCT + downmix)
 *
 * a52_bridge_frame() validates the future good frame, parses all six of its
 * blocks through a private scratch state (no IMDCT, no overlap-history
 * update on the caller's instance) and stages the per-source-channel 256
 * coefficient vectors together with each block's block-switch types.  It
 * also pre-computes the K = missing*6 interpolated bridge spectra between
 * the left endpoint (block 5 of the last complete frame decoded on the
 * instance, captured by a52_bridge_capture_left()) and the right endpoint
 * (block 0 of the staged future frame).
 *
 * a52_bridge_block() then renders, in play order: the K synthetic bridge
 * blocks (always long-block synthesis on the interpolated source spectra)
 * followed by the future frame's six real blocks (each with its original
 * long/short type).  All synthesis runs through the same instance's overlap
 * delay planes and the requested output layout is mixed with the existing
 * a52_downmix() routines; bias is added exactly once to the final PCM.
 *
 * This file is part of the liba52 distribution under the GPL; see COPYING.
 */

#include "config.h"

#include <stdlib.h>
#include <string.h>
#include <inttypes.h>

#include "a52.h"
#include "a52_internal.h"

#define BRIDGE_CHANS		6	/* 5 full-range + LFE */
#define BRIDGE_FUT_BLOCKS	6
#define BRIDGE_MAX_MISSING	2
#define BRIDGE_MAX_K		(BRIDGE_MAX_MISSING * 6)	/* 12 */

typedef struct {
    unsigned missing;
    int k;				/* number of interpolated bridge blocks */
    int total;				/* k + 6 */
    int pos;				/* blocks already produced */
    sample_t bias;

    /* Interpolated bridge spectra gen[j][ch][0..255], j = 0..k-1. */
    sample_t gen[BRIDGE_MAX_K][BRIDGE_CHANS][256];

    /* Staged future frame blocks fut[block][ch][0..255]. */
    sample_t fut[BRIDGE_FUT_BLOCKS][BRIDGE_CHANS][256];

    /* Original block-switch types per future block and coded channel
     * (channels 0..4 full-range; [][5] is the LFE long-block flag). */
    uint8_t fut_blksw[BRIDGE_FUT_BLOCKS][BRIDGE_CHANS];
} a52_bridge_t;

static const uint8_t bridge_nfchans_tbl[] = {
    2, 1, 2, 3, 3, 4, 4, 5, 1, 1, 2
};

/* ------------------------------------------------------------------ */
/* AC-3 frame CRC (CRC-16 polynomial 0x8005, MSB-first, init 0).       */
/* The crc1 field lives at bytes 2..3; a frame whose CRC is correct    */
/* leaves a zero residual when the CRC register is run over bytes      */
/* [2, length).  This is the same convention used by other AC-3        */
/* decoders and by the supplied fixtures.                              */
/* ------------------------------------------------------------------ */

static uint16_t bridge_crc_table[256];
static int bridge_crc_ready;

static void bridge_crc_init (void)
{
    int i, j;

    for (i = 0; i < 256; i++) {
	uint16_t c = (uint16_t) i << 8;

	for (j = 0; j < 8; j++)
	    c = (c & 0x8000) ? (uint16_t) ((c << 1) ^ 0x8005)
			      : (uint16_t) (c << 1);
	bridge_crc_table[i] = c;
    }
    bridge_crc_ready = 1;
}

static uint16_t bridge_crc_update (uint16_t crc, const uint8_t * p, size_t n)
{
    while (n--)
	crc = (uint16_t) ((crc << 8) ^
			  bridge_crc_table[((crc >> 8) ^ *p++) & 0xff]);
    return crc;
}

static int bridge_crc_valid (const uint8_t * frame, size_t length)
{
    if (length < 4)
	return 0;
    if (!bridge_crc_ready)
	bridge_crc_init ();
    return bridge_crc_update (0, frame + 2, length - 2) == 0;
}

/* ------------------------------------------------------------------ */
/* Plane / delay layout conventions (must match a52_block_synthesize). */
/* ------------------------------------------------------------------ */

static sample_t * bridge_plane (a52_state_t * s, int ch)
{
    if (s->output & A52_LFE)
	return s->samples + (ch == 5 ? 0 : 256 + 256 * ch);
    return s->samples + 256 * ch;	/* ch 0..4 */
}

static sample_t * bridge_delay (a52_state_t * s, int ch)
{
    if (s->output & A52_LFE)
	return s->samples + (ch == 5 ? 1536 : 1792 + 256 * ch);
    return s->samples + 1536 + 256 * ch;	/* ch 0..4 */
}

/*
 * Capture the source spectra of the block just reconstructed on the
 * normal path.  Called by a52_block() between a52_block_parse() and
 * a52_block_synthesize(), i.e. after dequantization, coupling,
 * rematrixing and the original level/DRC gains but before downmix and
 * IMDCT overwrite the coefficient planes.
 */
void a52_bridge_capture_left (a52_state_t * s, const uint8_t blksw[5])
{
    int ch;

    for (ch = 0; ch < BRIDGE_CHANS; ch++) {
	const sample_t * src;

	if (s->output & A52_LFE)
	    src = (ch == 5) ? s->samples : s->samples + 256 + 256 * ch;
	else
	    /* ch 5 aliases the scratch plane where the skipped LFE
	     * coefficients land (decoded with level 0 => all zero). */
	    src = s->samples + 256 * ch;

	memcpy (s->bridge_left[ch], src, 256 * sizeof (sample_t));
    }

    for (ch = 0; ch < 5; ch++)
	s->bridge_left_blksw[ch] = blksw[ch];
    s->bridge_left_blksw[5] = 0;	/* LFE is always a long block */
    s->bridge_left_ready = 1;
}

/* ------------------------------------------------------------------ */
/* a52_bridge_frame                                                    */
/* ------------------------------------------------------------------ */

int a52_bridge_frame (a52_state_t * s, const uint8_t * next, size_t length,
		      unsigned missing, int * flags, sample_t * level,
		      sample_t bias)
{
    int sync_flags = 0, sample_rate = 0, bit_rate = 0;
    int frame_size;
    int requested, resolved, future_flags;
    sample_t requested_level, future_level;
    a52_bridge_t * b = NULL;
    a52_state_t * fp = NULL;
    uint8_t * frame_copy = NULL;
    int blk, ch, i;

    /* All format checks happen before the instance or the caller's
     * flags/level are modified. */
    if (s == NULL || next == NULL || flags == NULL || level == NULL)
	return 1;
    if (s->bridge_phase != A52_BRIDGE_IDLE)
	return 1;			/* drain in progress: no re-staging */
    if (missing != 1 && missing != 2)
	return 1;
    if (!s->frame_complete || !s->bridge_left_ready)
	return 1;			/* previous frame never finished */

    frame_size = a52_syncinfo ((uint8_t *) next, &sync_flags,
			       &sample_rate, &bit_rate);
    if (frame_size <= 0 || (size_t) frame_size != length)
	return 1;			/* bad sync header or length mismatch */
    if (sample_rate != 48000)
	return 1;
    if ((sync_flags & A52_CHANNEL_MASK) != A52_3F2R)
	return 1;			/* only 48 kHz 3F2R is supported */

    /* The pre-gap instance must itself be a 48 kHz 3F2R stream with the
     * same LFE presence. */
    if (s->acmod != A52_3F2R || s->fscod != 0 || s->halfrate != 0)
	return 1;
    if (((sync_flags & A52_LFE) != 0) != (s->lfeon != 0))
	return 1;

    if (!bridge_crc_valid (next, length))
	return 1;			/* CRC failure */

    /* The requested output layout must resolve to exactly the layout the
     * pre-gap frames were decoded with. */
    requested = *flags;
    requested_level = *level;
    resolved = a52_downmix_init (A52_3F2R, requested, &requested_level,
				  s->clev, s->slev);
    if (resolved < 0)
	return 1;			/* unsupported output layout */
    if (s->lfeon && (requested & A52_LFE))
	resolved |= A52_LFE;
    if (resolved != s->output)
	return 1;			/* no mid-stream output layout switch */

    /* Copy the future frame: the caller may release or overwrite next
     * as soon as this call returns.  A little tail padding keeps the
     * word-at-a-time bitstream reader safe at frame end. */
    frame_copy = malloc (length + 16);
    if (frame_copy == NULL)
	return 1;
    memcpy (frame_copy, next, length);
    memset (frame_copy + length, 0, 16);

    b = calloc (1, sizeof (a52_bridge_t));
    if (b == NULL)
	goto fail;

    /* Private scratch decoder used only to parse the future frame.  It
     * never synthesizes, so the caller's overlap history is untouched. */
    fp = a52_init (0);
    if (fp == NULL)
	goto fail;

    future_flags = requested;
    future_level = *level;
    if (a52_frame (fp, frame_copy, &future_flags, &future_level, bias) != 0)
	goto fail;
    if (future_flags != s->output)
	goto fail;			/* resolved layout mismatch */

    for (blk = 0; blk < BRIDGE_FUT_BLOCKS; blk++) {
	uint8_t blksw[5];

	if (a52_block_parse (fp, blksw) != 0)
		goto fail;		/* legal framing but bad syntax */

	for (ch = 0; ch < BRIDGE_CHANS; ch++) {
	    const sample_t * src;

	    if (fp->output & A52_LFE)
		src = (ch == 5) ? fp->samples
				: fp->samples + 256 + 256 * ch;
	    else
		src = fp->samples + 256 * ch;

	    memcpy (b->fut[blk][ch], src, 256 * sizeof (sample_t));
	}
	for (ch = 0; ch < 5; ch++)
	    b->fut_blksw[blk][ch] = blksw[ch];
	b->fut_blksw[blk][5] = 0;
    }

    /* Pre-compute the K bridge spectra.  Contract formula for block
     * j = 1..K (here index p = j-1):
     *   S_j = (1 - j/(K+1)) * L + j/(K+1) * R
     * where an endpoint belonging to a short block contributes the zero
     * vector for that channel.  No energy normalization, magnitude
     * removal or phase reset is performed. */
    b->missing = missing;
    b->k = (int) missing * 6;
    b->total = b->k + BRIDGE_FUT_BLOCKS;
    b->pos = 0;
    b->bias = bias;

    for (i = 0; i < b->k; i++) {
	sample_t t = (sample_t) (i + 1) / (sample_t) (b->k + 1);
	sample_t one_minus_t = (sample_t) 1.0 - t;

	for (ch = 0; ch < BRIDGE_CHANS; ch++) {
	    int left_short = s->bridge_left_blksw[ch];
	    int right_short = b->fut_blksw[0][ch];
	    int k;

	    for (k = 0; k < 256; k++) {
		sample_t L = left_short ? (sample_t) 0.0
					 : s->bridge_left[ch][k];
		sample_t R = right_short ? (sample_t) 0.0
					  : b->fut[0][ch][k];

		b->gen[i][ch][k] = one_minus_t * L + t * R;
	    }
	}
    }

    a52_free (fp);
    fp = NULL;
    free (frame_copy);
    frame_copy = NULL;

    /* Commit only after every check and parse has succeeded. */
    s->bridge = b;
    s->bridge_phase = A52_BRIDGE_PLAY;

    /* Same results contract as a52_frame(): report the resolved layout
     * and the (possibly ADJUST_LEVEL-modified) level. */
    *flags = future_flags;
    *level = future_level;

    return 0;

fail:
    if (fp != NULL)
	a52_free (fp);
    if (frame_copy != NULL)
	free (frame_copy);
    free (b);
    return 1;
}

/* ------------------------------------------------------------------ */
/* a52_bridge_block                                                    */
/* ------------------------------------------------------------------ */

int a52_bridge_block (a52_state_t * s)
{
    a52_bridge_t * b;
    int p, ch;

    if (s == NULL)
	return 1;

    if (s->bridge_phase == A52_BRIDGE_DONE) {
	/* Terminal call: acknowledge drain completion and release the
	 * staging.  The PCM planes and overlap history are left exactly
	 * as the last producing call left them. */
	b = (a52_bridge_t *) s->bridge;
	s->bridge = NULL;
	s->bridge_phase = A52_BRIDGE_IDLE;
	free (b);
	return 1;
    }

    if (s->bridge_phase != A52_BRIDGE_PLAY || s->bridge == NULL)
	return 1;			/* no bridge staged; repeated drain */

    b = (a52_bridge_t *) s->bridge;
    p = b->pos;
    if (p >= b->total)
	return 1;

    {
	const sample_t * spec[BRIDGE_CHANS];
	const uint8_t * sw;
	uint8_t long_sw[BRIDGE_CHANS] = {0, 0, 0, 0, 0, 0};

	if (p < b->k) {
	    for (ch = 0; ch < BRIDGE_CHANS; ch++)
		spec[ch] = b->gen[p][ch];
	    sw = long_sw;		/* every bridge block is long */
	} else {
	    int blk = p - b->k;

	    for (ch = 0; ch < BRIDGE_CHANS; ch++)
		spec[ch] = b->fut[blk][ch];
	    sw = b->fut_blksw[blk];
	}

	/* Synthesize each source channel through the instance's own
	 * persistent overlap delay.  Bias is kept out of the IMDCT and
	 * added once to the final mixed PCM below. */
	for (ch = 0; ch < BRIDGE_CHANS; ch++) {
	    sample_t * plane;
	    sample_t * delay;

	    if ((s->output & A52_LFE) == 0 && ch == 5)
		continue;		/* LFE not part of this output */

	    plane = bridge_plane (s, ch);
	    delay = bridge_delay (s, ch);
	    memcpy (plane, spec[ch], 256 * sizeof (sample_t));

	    if (sw[ch])
		a52_imdct_256 (plane, delay, (sample_t) 0.0);
	    else
		a52_imdct_512 (plane, delay, (sample_t) 0.0);
	}

	if ((s->output & A52_LFE) == 0) {
	    /* Source-domain PCM -> requested output layout (additive
	     * mixing only; per-channel level gains are already baked into
	     * the staged spectra). */
	    a52_downmix (s->samples, s->acmod, s->output, (sample_t) 0.0,
			 s->clev, s->slev);

	    int nout = bridge_nfchans_tbl[s->output & A52_CHANNEL_MASK];
	    int c, i;

	    for (c = 0; c < nout; c++)
		for (i = 0; i < 256; i++)
		    s->samples[256 * c + i] += b->bias;
	} else {
	    /* Full 3F2R + LFE output: plane order is [LFE, L, C, R,
	     * SL, SR] at state->samples[0..1535]. */
	    int c, i;

	    for (c = 0; c < BRIDGE_CHANS; c++)
		for (i = 0; i < 256; i++)
		    s->samples[256 * c + i] += b->bias;
	}
    }

    b->pos++;
    if (b->pos == b->total)
	s->bridge_phase = A52_BRIDGE_DONE;

    return 0;
}

/* ------------------------------------------------------------------ */
/* A52_BRIDGE_TEST read-only observation points                        */
/* ------------------------------------------------------------------ */

#ifdef A52_BRIDGE_TEST

const sample_t * a52_bridge_test_obs_spectrum (a52_state_t * s, int ch)
{
    if (s == NULL || ch < 0 || ch >= BRIDGE_CHANS)
	return NULL;
    return s->obs_spec[ch];
}

int a52_bridge_test_obs_blksw (a52_state_t * s, int ch)
{
    if (s == NULL || ch < 0 || ch >= BRIDGE_CHANS)
	return -1;
    return s->obs_blksw[ch];
}

const sample_t * a52_bridge_test_left_spectrum (a52_state_t * s, int ch)
{
    if (s == NULL || ch < 0 || ch >= BRIDGE_CHANS || !s->bridge_left_ready)
	return NULL;
    return s->bridge_left[ch];
}

int a52_bridge_test_left_blksw (a52_state_t * s, int ch)
{
    if (s == NULL || ch < 0 || ch >= BRIDGE_CHANS || !s->bridge_left_ready)
	return -1;
    return s->bridge_left_blksw[ch];
}

const sample_t * a52_bridge_test_right_spectrum (a52_state_t * s, int ch)
{
    a52_bridge_t * b;

    if (s == NULL || ch < 0 || ch >= BRIDGE_CHANS || s->bridge == NULL)
	return NULL;
    b = (a52_bridge_t *) s->bridge;
    return b->fut[0][ch];
}

int a52_bridge_test_right_blksw (a52_state_t * s, int ch)
{
    a52_bridge_t * b;

    if (s == NULL || ch < 0 || ch >= BRIDGE_CHANS || s->bridge == NULL)
	return -1;
    b = (a52_bridge_t *) s->bridge;
    return b->fut_blksw[0][ch];
}

const sample_t * a52_bridge_test_gen_spectrum (a52_state_t * s, int j, int ch)
{
    a52_bridge_t * b;

    if (s == NULL || ch < 0 || ch >= BRIDGE_CHANS || s->bridge == NULL)
	return NULL;
    b = (a52_bridge_t *) s->bridge;
    if (j < 0 || j >= b->k)
	return NULL;
    return b->gen[j][ch];
}

const sample_t * a52_bridge_test_future_spectrum (a52_state_t * s,
						  int block, int ch)
{
    a52_bridge_t * b;

    if (s == NULL || ch < 0 || ch >= BRIDGE_CHANS || s->bridge == NULL)
	return NULL;
    b = (a52_bridge_t *) s->bridge;
    if (block < 0 || block >= BRIDGE_FUT_BLOCKS)
	return NULL;
    return b->fut[block][ch];
}

int a52_bridge_test_future_blksw (a52_state_t * s, int block, int ch)
{
    a52_bridge_t * b;

    if (s == NULL || ch < 0 || ch >= BRIDGE_CHANS || s->bridge == NULL)
	return -1;
    b = (a52_bridge_t *) s->bridge;
    if (block < 0 || block >= BRIDGE_FUT_BLOCKS)
	return -1;
    return b->fut_blksw[block][ch];
}

const sample_t * a52_bridge_test_delay (a52_state_t * s, int ch)
{
    if (s == NULL || ch < 0 || ch >= BRIDGE_CHANS)
	return NULL;
    return bridge_delay (s, ch);
}

int a52_bridge_test_phase (a52_state_t * s)
{
    return s == NULL ? -1 : s->bridge_phase;
}

int a52_bridge_test_left_ready (a52_state_t * s)
{
    return s == NULL ? 0 : s->bridge_left_ready;
}

#endif /* A52_BRIDGE_TEST */
