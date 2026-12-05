/*
 * mixed_layout.h - public description of the MPEG-1 Layer III mixed block
 * spectral layout used by CMp3Enc::set_mixed_blocks().
 *
 * In a mixed block (window_switching_flag=1, block_type=2,
 * mixed_block_flag=1) the two lowest polyphase subbands keep the normal
 * type-0 long window while every higher subband uses the three short
 * windows. This file only contains the shared, encoder independent
 * geometry and bit accounting; the transform, quantization and packing
 * themselves live in the production modules (hwin.c, bitallos.cpp,
 * l3pack.c).
 */

#ifndef _MIXED_LAYOUT_H_
#define _MIXED_LAYOUT_H_

#ifdef __cplusplus
extern "C"
{
#endif

/* number of polyphase subbands transformed with the long window */
#define MIXED_LONG_SUBBANDS 2

/* natural frequency lines produced by the long-window subbands */
#define MIXED_LONG_LINES (18 * MIXED_LONG_SUBBANDS) /* 36 */

/* long scale factor bands that cover the long portion (44.1 kHz table) */
#define MIXED_LONG_SFB 8

/* short scale factor bands that cover the short portion. Bands 0..2 do
 * not exist in a mixed block, their lines are the long portion. */
#define MIXED_SHORT_SFB_LO 3
#define MIXED_SHORT_SFB_HI 12

#define MIXED_SHORT_WINDOWS 3
#define MIXED_SHORT_LINES 192

/* part 2 (scale factor) length of an MPEG-1 mixed block:
 *  - 8 long scale factors (long sfbs 0..7)
 *  - 9 short scale factors * 3 windows (short sfbs 3..11)
 * slen1 covers the 8 long values plus short sfbs 3..5 (9 values) = 17,
 * slen2 covers short sfbs 6..11 (6*3 values) = 18. */
int mixed_part2_bits ( int slen1, int slen2 );

/* slen table index used by scalefac_compress (MPEG-1 table) */
int mixed_slen_table ( int scalefac_compress, int which );

/* natural frequency index (0..575) of short window w, short index j
 * (0..191) after alias reduction. */
int mixed_short_natural_index ( int w, int j );

/* start of short scale factor band s (3..12) in the 192 line short
 * window space, 44.1 kHz short band table (ISO 3-A.14). */
int mixed_short_sfb_start ( int s );

/* number of frequency lines of short scale factor band s */
int mixed_short_sfb_width ( int s );

/* transmission (reorder) offset, relative to the start of the short
 * region at natural line 36, of short scale factor band s / window w. */
int mixed_short_tx_offset ( int s, int w );

/* expand the compacted 540 line short region of a mixed natural
 * spectrum (nat[36..575]) into the pure-short [3][192] view used by the
 * acoustic model; the first 12 entries of every window (short sfbs
 * 0..2, which do not exist in a mixed block) are set to zero. */
void mixed_short_unpack ( const float nat[576], float view[3][192] );

/* natural frequency line (0..575) of compacted short-window coordinate
 * w (0..2), jc (0..179 within the 180 line short window space). */
int mixed_short_compact_natural ( int w, int jc );

/* natural frequency line of transmission position tx (0..539) inside
 * the short region (sfb 3..11, sfb then window then frequency order). */
int mixed_short_tx_natural ( int tx );

#ifdef __cplusplus
}
#endif

#endif /* _MIXED_LAYOUT_H_ */
