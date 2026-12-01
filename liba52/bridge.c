/*
 * bridge.c
 *
 * Gap bridging for short (1 or 2 frame) dropouts.  The compressed future
 * frame is fully parsed up front - without running any IMDCT, so the
 * overlap/add delay history is never touched - and its source spectra are
 * staged in a bounded workspace.  The missing blocks are then synthesized
 * on demand by linearly interpolating between the source spectrum of the
 * last good block (left endpoint) and the first future block (right
 * endpoint), after which the six real future blocks play out through the
 * same instance and the same delay history.
 *
 * See doc/bridge.txt for the content contract and the entry-point rules.
 */

#include "config.h"

#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#include "a52.h"
#include "a52_internal.h"
#include "bitstream.h"

static const uint8_t nfchans_tbl[] = {2, 1, 2, 3, 3, 4, 4, 5, 1, 1, 2};

struct a52_bridge * a52_bridge_alloc (void)
{
    struct a52_bridge * br;

    br = malloc (sizeof (struct a52_bridge));
    if (br)
	memset (br, 0, sizeof (*br));
    return br;
}

void a52_bridge_reset (a52_state_t * state)
{
    if (state->bridge) {
	free (state->bridge);
	state->bridge = NULL;
    }
    state->bridge_mode = 0;
    state->bridge_index = 0;
    state->bridge_total = 0;
}

/*
 * Copy the post-gain source spectra of the block just parsed into an
 * endpoint record.  Full-bandwidth channels that used a short transform
 * are stored zeroed with blksw=1: the two interleaved short transforms are
 * not a valid long spectrum, so that endpoint contributes nothing.  LFE is
 * always a long transform.
 */
static void capture_endpoint (a52_state_t * st, a52_bridge_endpoint_t * ep)
{
    int outlfe = (st->output & A52_LFE) != 0;
    int nfchans = nfchans_tbl[st->acmod];
    int base = outlfe ? 256 : 0;
    int c;

    if (outlfe && st->lfeon) {
	ep->ch[5].blksw = 0;
	memcpy (ep->ch[5].coeff, st->samples, 256 * sizeof (sample_t));
    } else {
	ep->ch[5].blksw = 0;
	memset (ep->ch[5].coeff, 0, 256 * sizeof (sample_t));
    }

    for (c = 0; c < 5; c++) {
	sample_t * src = st->samples + base + 256 * c;
	if (c < nfchans && !st->cur_blksw[c]) {
	    ep->ch[c].blksw = 0;
	    memcpy (ep->ch[c].coeff, src, 256 * sizeof (sample_t));
	} else {
	    ep->ch[c].blksw = (c < nfchans) ? 1 : 0;
	    memset (ep->ch[c].coeff, 0, 256 * sizeof (sample_t));
	}
    }
}

/*
 * Snapshot a parsed future block.  Unlike an endpoint, short-transform
 * channels are kept verbatim together with their block-switch flag, since
 * the real future block must be synthesized with its original transform.
 */
static void capture_future (a52_state_t * st, a52_bridge_block_t * fb)
{
    int outlfe = (st->output & A52_LFE) != 0;
    int nfchans = nfchans_tbl[st->acmod];
    int base = outlfe ? 256 : 0;
    int c;

    if (outlfe && st->lfeon)
	memcpy (fb->spec[5], st->samples, 256 * sizeof (sample_t));
    else
	memset (fb->spec[5], 0, 256 * sizeof (sample_t));

    for (c = 0; c < 5; c++) {
	if (c < nfchans)
	    memcpy (fb->spec[c], st->samples + base + 256 * c,
		    256 * sizeof (sample_t));
	else
	    memset (fb->spec[c], 0, 256 * sizeof (sample_t));
	fb->blksw[c] = st->cur_blksw[c];
	fb->coeff[c] = st->cur_coeff[c];
    }
    fb->chanbias = (uint8_t) st->cur_chanbias;
}

void a52_bridge_capture_left (a52_state_t * state)
{
    capture_endpoint (state, &state->left_endpoint);
}

/* Load a staged future block's spectra back into the synthesis buffer. */
static void load_future_spectra (a52_state_t * st,
				 const a52_bridge_block_t * fb)
{
    int outlfe = (st->output & A52_LFE) != 0;
    int base = outlfe ? 256 : 0;
    int c;

    if (outlfe && st->lfeon)
	memcpy (st->samples, fb->spec[5], 256 * sizeof (sample_t));
    for (c = 0; c < 5; c++)
	memcpy (st->samples + base + 256 * c, fb->spec[c],
		256 * sizeof (sample_t));
}

/*
 * Build one interpolated (fill) block.  j runs 1..K, K = missing*6.
 * Every fill block is a long block; endpoint short channels already read
 * as zero, which implements the "short endpoint contributes nothing" rule.
 */
static void build_fill_spectra (a52_state_t * st,
				const struct a52_bridge * br, int j, int K)
{
    int outlfe = (st->output & A52_LFE) != 0;
    int base = outlfe ? 256 : 0;
    sample_t wl = (sample_t) (1.0 - (double) j / (K + 1));
    sample_t wr = (sample_t) ((double) j / (K + 1));
    int c, k;

    if (outlfe && st->lfeon) {
	sample_t * dst = st->samples;
	const sample_t * l = st->left_endpoint.ch[5].coeff;
	const sample_t * r = br->right.ch[5].coeff;
	for (k = 0; k < 256; k++)
	    dst[k] = wl * l[k] + wr * r[k];
    }

    for (c = 0; c < 5; c++) {
	sample_t * dst = st->samples + base + 256 * c;
	const sample_t * l = st->left_endpoint.ch[c].coeff;
	const sample_t * r = br->right.ch[c].coeff;
	for (k = 0; k < 256; k++)
	    dst[k] = wl * l[k] + wr * r[k];
	st->cur_blksw[c] = 0;
	/* nonzero so a52_block_synth runs the IMDCT rather than the
	 * coeff==0 bias-fill shortcut; spectra are already gain-scaled. */
	st->cur_coeff[c] = 1;
    }
    st->cur_chanbias = br->future[0].chanbias;

#ifdef A52_BRIDGE_TEST
    if (outlfe && st->lfeon)
	memcpy (st->test_fill_spec[5], st->samples,
		256 * sizeof (sample_t));
    else
	memset (st->test_fill_spec[5], 0, 256 * sizeof (sample_t));
    for (c = 0; c < 5; c++)
	memcpy (st->test_fill_spec[c], st->samples + base + 256 * c,
		256 * sizeof (sample_t));
    st->test_fill_valid = 1;
#endif
}

static void apply_bridge_config (a52_state_t * st,
				 const struct a52_bridge * br)
{
    st->acmod = br->acmod;
    st->lfeon = br->lfeon;
    st->output = br->output;
    st->clev = br->clev;
    st->slev = br->slev;
    st->bias = br->bias;
}

int a52_bridge_frame (a52_state_t * state, const uint8_t * next,
		      size_t length, unsigned missing, int * flags,
		      sample_t * level, sample_t bias)
{
    int tmpflags, sr, br_rate, frame_size, b;
    sample_t tmplevel;
    a52_state_t * save;
    struct a52_bridge * br, * old_bridge;

    /* --- cheap, non-mutating validation --- */
    if (state == NULL || next == NULL || flags == NULL || level == NULL)
	return 1;
    if (missing != 1 && missing != 2)
	return 1;
    if (state->bridge_mode)
	return 1;
    /* need one fully decoded frame, and it must be complete */
    if (!state->bridge_have_left || state->frame_block_count != 6)
	return 1;

    frame_size = a52_syncinfo ((uint8_t *) next, &tmpflags, &sr, &br_rate);
    if (frame_size <= 0 || (size_t) frame_size != length)
	return 1;
    if (sr != 48000 || (tmpflags & A52_CHANNEL_MASK) != A52_3F2R)
	return 1;
    if (!a52_crc_check (next, frame_size))
	return 1;

    /* From here a failure must still leave the instance untouched, so work
     * on the live state but keep a full snapshot to roll back to. */
    save = malloc (sizeof (a52_state_t));
    if (save == NULL)
	return 1;
    memcpy (save, state, sizeof (a52_state_t));
    old_bridge = state->bridge;

    /* a52_frame() applies the stock dynamic-range policy (dynrnge=1, no
     * custom callback), which is exactly the policy the bridge must use.
     * The caller's own DRC state is restored verbatim from save below. */
    tmpflags = *flags;
    tmplevel = *level;
    if (a52_frame (state, (uint8_t *) next, &tmpflags, &tmplevel, bias))
	goto fail;

    /* same source layout / sample rate and the same requested output */
    if (state->acmod != save->acmod || state->lfeon != save->lfeon ||
	state->fscod != save->fscod || state->output != save->output)
	goto fail;
    switch (state->output & A52_CHANNEL_MASK) {
    case A52_3F2R:
    case A52_MONO:
    case A52_STEREO:
    case A52_DOLBY:
	break;
    default:
	goto fail;
    }

    if (state->bridge == NULL) {
	state->bridge = a52_bridge_alloc ();
	if (state->bridge == NULL)
	    goto fail;
    }
    br = state->bridge;

    /* parse all six future blocks without synthesizing any of them */
    for (b = 0; b < 6; b++) {
	if (a52_block_parse (state))
	    goto fail;
	if (b == 0)
	    capture_endpoint (state, &br->right);
	capture_future (state, &br->future[b]);
    }

    /* stage the bridge description */
    br->missing = missing;
    br->lfeon = state->lfeon;
    br->acmod = state->acmod;
    br->output = state->output;
    br->clev = state->clev;
    br->slev = state->slev;
    br->bias = bias;

    /* roll the parser/delay state back to exactly where the caller was */
    memcpy (state, save, sizeof (a52_state_t));
    free (save);

    /* the left endpoint already lives in state->left_endpoint */
    state->bridge = br;
    state->bridge_mode = 1;
    state->bridge_total = (int) missing * 6;
    state->bridge_index = 0;

    *flags = tmpflags;
    *level = tmplevel;
    return 0;

fail:
    if (state->bridge != old_bridge)
	free (state->bridge);
    memcpy (state, save, sizeof (a52_state_t));
    free (save);
    return 1;
}

int a52_bridge_block (a52_state_t * state)
{
    struct a52_bridge * br;
    int K, idx;

    if (state == NULL)
	return 1;
    if (!state->bridge_mode)
	return 1;			/* nothing queued, or already drained */

    br = state->bridge;
    K = state->bridge_total;
    idx = state->bridge_index;
    if (idx >= K + 6) {
	state->bridge_mode = 0;		/* idempotent drain */
	return 1;
    }

    if (idx == 0)
	apply_bridge_config (state, br);

    if (idx < K) {
	build_fill_spectra (state, br, idx + 1, K);
    } else {
	const a52_bridge_block_t * fb = &br->future[idx - K];
	load_future_spectra (state, fb);
	memcpy (state->cur_blksw, fb->blksw, sizeof (fb->blksw));
	memcpy (state->cur_coeff, fb->coeff, sizeof (fb->coeff));
	state->cur_chanbias = fb->chanbias;
	/* the last real block becomes the left endpoint for any gap that
	 * is bridged immediately after this one has drained */
	if (idx == K + 5)
	    a52_bridge_capture_left (state);
    }

    a52_block_synth (state);

    state->bridge_index++;
    if (state->bridge_index >= K + 6) {
	state->bridge_mode = 0;		/* fully drained */
	/* the six future blocks have now been synthesized, so the instance
	 * presents a complete frame to the next a52_frame/bridge call */
	state->frame_block_count = 6;
    }

    return 0;
}

#ifdef A52_BRIDGE_TEST
const sample_t * a52_test_endpoint_spec (a52_state_t * state, int which,
					 int ch)
{
    const a52_bridge_endpoint_t * ep;
    if (ch < 0 || ch >= A52_BRIDGE_NCH)
	return NULL;
    if (which == 0)
	ep = &state->left_endpoint;
    else if (state->bridge)
	ep = &state->bridge->right;
    else
	return NULL;
    return ep->ch[ch].coeff;
}

int a52_test_endpoint_blksw (a52_state_t * state, int which, int ch)
{
    const a52_bridge_endpoint_t * ep;
    if (ch < 0 || ch >= A52_BRIDGE_NCH)
	return -1;
    if (which == 0)
	ep = &state->left_endpoint;
    else if (state->bridge)
	ep = &state->bridge->right;
    else
	return -1;
    return ep->ch[ch].blksw;
}

const sample_t * a52_test_future_spec (a52_state_t * state, int blk,
				       int ch)
{
    if (!state->bridge || (unsigned) blk >= 6 ||
	(unsigned) ch >= A52_BRIDGE_NCH)
	return NULL;
    return state->bridge->future[blk].spec[ch];
}

int a52_test_future_blksw (a52_state_t * state, int blk, int ch)
{
    if (!state->bridge || (unsigned) blk >= 6 || (unsigned) ch >= 5)
	return -1;
    return state->bridge->future[blk].blksw[ch];
}

int a52_test_future_chanbias (a52_state_t * state, int blk)
{
    if (!state->bridge || (unsigned) blk >= 6)
	return -1;
    return state->bridge->future[blk].chanbias;
}

sample_t a52_test_future_coeff (a52_state_t * state, int blk, int ch)
{
    if (!state->bridge || (unsigned) blk >= 6 || (unsigned) ch >= 5)
	return 0;
    return state->bridge->future[blk].coeff[ch];
}

int a52_test_bridge_mode (a52_state_t * state)
{
    return state->bridge_mode;
}

int a52_test_bridge_index (a52_state_t * state)
{
    return state->bridge_index;
}

int a52_test_bridge_total (a52_state_t * state)
{
    return state->bridge_total;
}

void a52_test_stash_block (a52_state_t * st)
{
    int outlfe = (st->output & A52_LFE) != 0;
    int nfchans = nfchans_tbl[st->acmod];
    int base = outlfe ? 256 : 0;
    int c;

    if (outlfe && st->lfeon)
	memcpy (st->test_spec[5], st->samples, 256 * sizeof (sample_t));
    else
	memset (st->test_spec[5], 0, 256 * sizeof (sample_t));
    for (c = 0; c < 5; c++) {
	if (c < nfchans)
	    memcpy (st->test_spec[c], st->samples + base + 256 * c,
		    256 * sizeof (sample_t));
	else
	    memset (st->test_spec[c], 0, 256 * sizeof (sample_t));
	st->test_blksw[c] = st->cur_blksw[c];
    }
    st->test_chanbias = st->cur_chanbias;
}

const sample_t * a52_test_last_spec (a52_state_t * state, int ch)
{
    if ((unsigned) ch >= A52_BRIDGE_NCH)
	return NULL;
    return state->test_spec[ch];
}

int a52_test_last_blksw (a52_state_t * state, int ch)
{
    if ((unsigned) ch >= 5)
	return -1;
    return state->test_blksw[ch];
}

int a52_test_last_chanbias (a52_state_t * state)
{
    return state->test_chanbias;
}

sample_t a52_test_last_coeff (a52_state_t * state, int ch)
{
    if ((unsigned) ch >= 5)
	return 0;
    return state->cur_coeff[ch];
}

sample_t a52_test_slev (a52_state_t * state)
{
    return state->slev;
}

const sample_t * a52_test_fill_spec (a52_state_t * state, int ch)
{
    if ((unsigned) ch >= A52_BRIDGE_NCH || !state->test_fill_valid)
	return NULL;
    return state->test_fill_spec[ch];
}
#endif
