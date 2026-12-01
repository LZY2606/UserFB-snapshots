/*
 * a52_internal.h
 * Copyright (C) 2000-2002 Michel Lespinasse <walken@zoy.org>
 * Copyright (C) 1999-2000 Aaron Holtzman <aholtzma@ess.engr.uvic.ca>
 *
 * This file is part of a52dec, a free ATSC A-52 stream decoder.
 * See http://liba52.sourceforge.net/ for updates.
 *
 * a52dec is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 *
 * a52dec is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program; if not, write to the Free Software
 * Foundation, Inc., 59 Temple Place, Suite 330, Boston, MA  02111-1307  USA
 */

typedef struct {
    uint8_t bai;		/* fine SNR offset, fast gain */
    uint8_t deltbae;		/* delta bit allocation exists */
    int8_t deltba[50];		/* per-band delta bit allocation */
} ba_t;

typedef struct {
    uint8_t exp[256];		/* decoded channel exponents */
    int8_t bap[256];		/* derived channel bit allocation */
} expbap_t;

/*
 * One captured source-channel spectrum, taken after dequantization,
 * coupling, rematrixing and the frame's level/DRC gain, but before any
 * downmix or IMDCT.  blksw records the transform that produced it; short
 * (block-switched) endpoints are stored with blksw=1 and zeroed spectra,
 * since the two interleaved short transforms must not be read as one long
 * spectrum.  LFE channels always use blksw=0 (long transform).
 */
typedef struct {
    sample_t coeff[256];
    uint8_t blksw;
} a52_bridge_ch_t;

#define A52_BRIDGE_NCH 6	/* 5 full-bandwidth channels + LFE */

/* A bridge endpoint: one block's worth of source channels. */
typedef struct {
    a52_bridge_ch_t ch[A52_BRIDGE_NCH]; /* 0..4 full-bandwidth, 5 = LFE */
} a52_bridge_endpoint_t;

/* One fully parsed but not yet synthesized future block. */
typedef struct {
    sample_t spec[A52_BRIDGE_NCH][256]; /* gain/DRC-scaled source spectra */
    sample_t coeff[5];			/* synth per-channel gain */
    uint8_t blksw[5];			/* full-bandwidth block switches */
    uint8_t chanbias;			/* synth bias mask */
} a52_bridge_block_t;

struct a52_bridge;

struct a52_state_s {
    uint8_t fscod;		/* sample rate */
    uint8_t halfrate;		/* halfrate factor */
    uint8_t acmod;		/* coded channels */
    uint8_t lfeon;		/* coded lfe channel */
    sample_t clev;		/* centre channel mix level */
    sample_t slev;		/* surround channels mix level */

    int output;			/* type of output */
    sample_t level;		/* output level */
    sample_t bias;		/* output bias */

    int dynrnge;		/* apply dynamic range */
    sample_t dynrng;		/* dynamic range */
    void * dynrngdata;		/* dynamic range callback funtion and data */
    sample_t (* dynrngcall) (sample_t range, void * dynrngdata);

    uint8_t chincpl;		/* channel coupled */
    uint8_t phsflginu;		/* phase flags in use (stereo only) */
    uint8_t cplstrtmant;	/* coupling channel start mantissa */
    uint8_t cplendmant;		/* coupling channel end mantissa */
    uint32_t cplbndstrc;	/* coupling band structure */
    sample_t cplco[5][18];	/* coupling coordinates */

    /* derived information */
    uint8_t cplstrtbnd;		/* coupling start band (for bit allocation) */
    uint8_t ncplbnd;		/* number of coupling bands */

    uint8_t rematflg;		/* stereo rematrixing */

    uint8_t endmant[5];		/* channel end mantissa */

    uint16_t bai;		/* bit allocation information */

    uint32_t * buffer_start;
    uint16_t lfsr_state;	/* dither state */
    uint32_t bits_left;
    uint32_t current_word;

    uint8_t csnroffst;		/* coarse SNR offset */
    ba_t cplba;			/* coupling bit allocation parameters */
    ba_t ba[5];			/* channel bit allocation parameters */
    ba_t lfeba;			/* lfe bit allocation parameters */

    uint8_t cplfleak;		/* coupling fast leak init */
    uint8_t cplsleak;		/* coupling slow leak init */

    expbap_t cpl_expbap;
    expbap_t fbw_expbap[5];
    expbap_t lfe_expbap;

    sample_t * samples;
    int downmixed;

    /* --- block parse / synthesis split (see parse.c, bridge.c) --- */
    /* a52_block_parse() leaves the dequantized, coupled, rematrixed and
     * gain/DRC-scaled source spectra in samples[] and records the metadata
     * a52_block_synth() needs for the downmix + IMDCT half. */
    uint8_t cur_blksw[5];	/* per full-bandwidth channel block switch */
    sample_t cur_coeff[5];	/* per-channel gain used by the synth half */
    int cur_chanbias;		/* channels that must not receive bias */
    int frame_block_count;	/* blocks decoded since the last a52_frame */

    /* --- gap bridging state --- */
    int bridge_mode;		/* 0 = idle, 1 = bridge queued/draining */
    int bridge_have_left;	/* a full prior frame supplied a left end */
    int bridge_index;		/* next block to drain (0 .. total + 5) */
    int bridge_total;		/* K = missing * 6 interpolated blocks */
    a52_bridge_endpoint_t left_endpoint; /* last block of last good frame */
    struct a52_bridge * bridge;	/* bounded staging workspace (malloc'd) */

#ifdef A52_BRIDGE_TEST
    /* raw spectrum of the most recently parsed block (test builds only) */
    sample_t test_spec[A52_BRIDGE_NCH][256];
    uint8_t test_blksw[5];
    int test_chanbias;
    /* most recently synthesized interpolated (fill) block spectra */
    sample_t test_fill_spec[A52_BRIDGE_NCH][256];
    int test_fill_valid;
#endif
};

struct a52_bridge {
    unsigned missing;		/* 1 or 2 missing frames */
    int lfeon;			/* source LFE present */
    int acmod;			/* source acoustic mode */
    int output;			/* effective output layout (incl. LFE) */
    sample_t clev, slev;
    sample_t bias;
    a52_bridge_endpoint_t right;/* first block of the future frame */
    a52_bridge_block_t future[6];
};

/* split of the old monolithic a52_block() */
int a52_block_parse (a52_state_t * state);
void a52_block_synth (a52_state_t * state);

/* capture the current block's source spectra as a bridge left endpoint */
void a52_bridge_capture_left (a52_state_t * state);

/* ATSC A/52 end-of-frame CRC; returns 1 when the frame passes. */
int a52_crc_check (const uint8_t * buf, int length);

/* bounded bridge workspace lifecycle */
struct a52_bridge * a52_bridge_alloc (void);
void a52_bridge_reset (a52_state_t * state);

#ifdef A52_BRIDGE_TEST
/* read-only observers for tests/bridge_contract.c; not built normally. */
const sample_t * a52_test_endpoint_spec (a52_state_t * state, int which,
					 int ch);
int a52_test_endpoint_blksw (a52_state_t * state, int which, int ch);
const sample_t * a52_test_future_spec (a52_state_t * state, int blk,
				       int ch);
int a52_test_future_blksw (a52_state_t * state, int blk, int ch);
int a52_test_future_chanbias (a52_state_t * state, int blk);
sample_t a52_test_future_coeff (a52_state_t * state, int blk, int ch);
int a52_test_bridge_mode (a52_state_t * state);
int a52_test_bridge_index (a52_state_t * state);
int a52_test_bridge_total (a52_state_t * state);
/* raw, post-gain spectrum/type of the most recently parsed block */
const sample_t * a52_test_last_spec (a52_state_t * state, int ch);
int a52_test_last_blksw (a52_state_t * state, int ch);
int a52_test_last_chanbias (a52_state_t * state);
sample_t a52_test_last_coeff (a52_state_t * state, int ch);
sample_t a52_test_slev (a52_state_t * state);
const sample_t * a52_test_fill_spec (a52_state_t * state, int ch);
void a52_test_stash_block (a52_state_t * state);
#endif

#define LEVEL_PLUS6DB 2.0
#define LEVEL_PLUS3DB 1.4142135623730951
#define LEVEL_3DB 0.7071067811865476
#define LEVEL_45DB 0.5946035575013605
#define LEVEL_6DB 0.5

#define EXP_REUSE (0)
#define EXP_D15   (1)
#define EXP_D25   (2)
#define EXP_D45   (3)

#define DELTA_BIT_REUSE (0)
#define DELTA_BIT_NEW (1)
#define DELTA_BIT_NONE (2)
#define DELTA_BIT_RESERVED (3)

void a52_bit_allocate (a52_state_t * state, ba_t * ba, int bndstart,
		       int start, int end, int fastleak, int slowleak,
		       expbap_t * expbap);

int a52_downmix_init (int input, int flags, sample_t * level,
		      sample_t clev, sample_t slev);
int a52_downmix_coeff (sample_t * coeff, int acmod, int output, sample_t level,
		       sample_t clev, sample_t slev);
void a52_downmix (sample_t * samples, int acmod, int output, sample_t bias,
		  sample_t clev, sample_t slev);
void a52_upmix (sample_t * samples, int acmod, int output);

void a52_imdct_init (uint32_t mm_accel);
void a52_imdct_256 (sample_t * data, sample_t * delay, sample_t bias);
void a52_imdct_512 (sample_t * data, sample_t * delay, sample_t bias);
