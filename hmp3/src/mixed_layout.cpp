/*
 * mixed_layout.cpp - shared geometry/bit accounting for MPEG-1 mixed
 * blocks. See mixed_layout.h.
 */

#include "mixed_layout.h"

/* MPEG-1 scalefac_compress -> (slen1, slen2), ISO 2.4.2.2 */
static const int slen_table[16][2] = {
    0, 0, 0, 1,
    0, 2, 0, 3,
    3, 0, 1, 1,
    1, 2, 1, 3,
    2, 1, 2, 2,
    2, 3, 3, 1,
    3, 2, 3, 3,
    4, 2, 4, 3,
};

/* 44.1 kHz short scale factor band starts (ISO 3-A.14), index 0..13 */
static const int short_sfb_start[14] = {
    0, 4, 8, 12, 16, 22, 30, 40, 52, 66, 84, 106, 136, 192
};

extern "C" int
mixed_part2_bits ( int slen1, int slen2 )
{
    /* MPEG-1 mixed block part 2 layout:
     *   slen1 covers the 8 long sfbs (0..7) plus short sfbs 3..5 for
     *          all three windows (3 sfbs * 3 windows = 9) -> 17 values
     *   slen2 covers short sfbs 6..11 for all three windows
     *          (6 sfbs * 3 windows = 18 values)
     */
    return ( MIXED_LONG_SFB
             + ( 6 - MIXED_SHORT_SFB_LO ) * MIXED_SHORT_WINDOWS )
             * slen1
        + ( MIXED_SHORT_SFB_HI - 6 ) * MIXED_SHORT_WINDOWS * slen2;
}

extern "C" int
mixed_slen_table ( int scalefac_compress, int which )
{
    if ( scalefac_compress < 0 || scalefac_compress > 15 )
        return 0;
    return slen_table[scalefac_compress][which ? 1 : 0];
}

extern "C" int
mixed_short_sfb_start ( int s )
{
    if ( s < 0 )
        s = 0;
    if ( s > 13 )
        s = 13;
    return short_sfb_start[s];
}

extern "C" int
mixed_short_sfb_width ( int s )
{
    if ( s < 0 || s >= 13 )
        return 0;
    return short_sfb_start[s + 1] - short_sfb_start[s];
}

extern "C" int
mixed_short_natural_index ( int w, int j )
{
    /* MP3 short reorder: natural = 3*window_frequency + window.
     * j runs 0..191 inside one short window. */
    return 3 * j + w;
}

extern "C" int
mixed_short_tx_offset ( int s, int w )
{
    /* short scale factors/huffman data are sent in sfb then window
     * order; the offset counts short-region lines before this group. */
    int bands_before;
    if ( s < MIXED_SHORT_SFB_LO )
        s = MIXED_SHORT_SFB_LO;
    bands_before = short_sfb_start[s] - short_sfb_start[MIXED_SHORT_SFB_LO];
    return ( bands_before * MIXED_SHORT_WINDOWS )
        + w * mixed_short_sfb_width ( s );
}

extern "C" int
mixed_short_compact_natural ( int w, int jc )
{
    /* compacted window coordinate jc is full short index j-12;
     * natural index 3*j+w already starts at line 36 for j=12. */
    return mixed_short_natural_index ( w, jc + 12 );
}

extern "C" int
mixed_short_tx_natural ( int tx )
{
    int s, w, k, acc = 0;
    for ( s = MIXED_SHORT_SFB_LO; s < MIXED_SHORT_SFB_HI; s++ )
    {
        int width = mixed_short_sfb_width ( s );
        for ( w = 0; w < MIXED_SHORT_WINDOWS; w++ )
        {
            for ( k = 0; k < width; k++ )
            {
                if ( acc == tx )
                    return mixed_short_compact_natural (
                        w, short_sfb_start[s] - 12 + k );
                acc++;
            }
        }
    }
    return 575;
}

extern "C" void
mixed_short_unpack ( const float nat[576], float view[3][192] )
{
    int w, j;
    for ( w = 0; w < MIXED_SHORT_WINDOWS; w++ )
    {
        for ( j = 0; j < 12; j++ )
            view[w][j] = 0.0f;       /* short sfbs 0..2 do not exist */
        for ( ; j < MIXED_SHORT_LINES; j++ )
            view[w][j] = nat[mixed_short_natural_index ( w, j )];
    }
}
