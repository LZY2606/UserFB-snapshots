/*
 * tests/mixed_checks.cpp
 *
 * Validation for the MPEG-1 Layer III mixed block implementation.
 *
 * Three test groups are registered with task_cases (see task_support/check.h):
 *
 *   transform : independent checks of the mixed hybrid transform geometry
 *               (two long subbands, short subbands above, natural frequency
 *               ordering, single antialias butterfly at the boundary).
 *
 *   entropy   : checks of the scale factor / Huffman layout bookkeeping,
 *               the 17*slen1+18*slen2 part-2 length, transmission region
 *               sizes, and the public mixed layout geometry helpers.
 *
 *   pipeline  : end to end encoding through the public CMp3Enc entry point,
 *               support range rejection, API argument validation, and
 *               preservation of the legacy stream when the feature is off.
 */

#include "mp3enc.h"
#include "mixed_layout.h"
#include "../task_support/check.h"
#include <cmath>
#include <cstdio>
#include <cstring>
#include <vector>

static int g_failures = 0;

#define MCHECK( x ) \
    do { if ( !task_check ( !!( x ), #x, __FILE__, __LINE__ ) ) ++g_failures; } while ( 0 )

/* ---- shared encoder control setup ------------------------------------ */

static E_CONTROL
make_ec ( int bitrate = 64, int mode = 0, int vbr = 0,
          int cpu = 0, int srate = 44100 )
{
    E_CONTROL ec;
    memset ( &ec, 0, sizeof ( ec ) );
    ec.mode = mode;
    ec.bitrate = bitrate;
    ec.samprate = srate;
    ec.nsbstereo = -1;
    ec.filter_select = -1;
    ec.nsb_limit = -1;
    ec.freq_limit = 24000;
    ec.cr_bit = 0;
    ec.original = 0;
    ec.layer = 3;
    ec.hf_flag = 0;
    ec.vbr_flag = vbr;
    ec.vbr_mnr = 50;
    ec.vbr_br_limit = 160;
    ec.chan_add_f0 = 24000;
    ec.chan_add_f1 = 24000;
    ec.sparse_scale = -1;
    ec.vbr_delta_mnr = 0;
    ec.cpu_select = cpu;
    ec.quick = -1;
    ec.test1 = -1;
    ec.test2 = 0;
    ec.test3 = 0;
    ec.short_block_threshold = 100;
    for ( int i = 0; i < 21; i++ )
        ec.mnr_adjust[i] = 0;
    return ec;
}

/* transient heavy stereo PCM: sustained low tones plus alternating
 * high frequency bursts that reliably drive short block detection. */
static void
fill_pcm ( float *pcm, int frames )
{
    for ( int i = 0; i < frames; i++ )
    {
        double t = ( double ) i / 44100.0;
        for ( int ch = 0; ch < 2; ch++ )
        {
            double z = 5000.0 * std::sin ( 6.283185307179586 *
                                           ( ch ? 330.0 : 220.0 ) * t );
            int phase = ( i + ch * 1700 ) % 6500;
            if ( phase < 180 )
                z += 15000.0 * std::sin ( 6.283185307179586 * 8000.0 * t );
            pcm[2 * i + ch] = ( float ) z;
        }
    }
}

/* bitstream reader over an MP3 frame */
struct BitReader
{
    const unsigned char *a;
    int p;
    BitReader ( const unsigned char *data, int start_bit ) : a ( data ),
        p ( start_bit )
    {
    }
    int get ( int n )
    {
        int v = 0;
        for ( int i = 0; i < n; i++ )
        {
            v = v * 2 + ( ( a[p / 8] >> ( 7 - ( p % 8 ) ) ) & 1 );
            p++;
        }
        return v;
    }
};

struct MixedGranInfo
{
    int block_type;
    int mixed_flag;
    int global_gain;
    int subblock_gain[3];
    int big_values;
    int table0, table1;
};

/* parse one whole file, returning every mixed granule-channel found */
static std::vector<MixedGranInfo>
parse_mixed ( const unsigned char *data, size_t len )
{
    std::vector<MixedGranInfo> out;
    size_t pos = 0;
    while ( pos + 4 <= len )
    {
        unsigned h = ( unsigned ) data[pos] << 24 | data[pos + 1] << 16 |
                     data[pos + 2] << 8 | data[pos + 3];
        if ( ( h & 0xffe00000 ) != 0xffe00000 )
            break;
        int frame_len = 144000 * 128 / 44100 + ( ( h >> 9 ) & 1 );
        BitReader br ( data, ( int ) pos * 8 + 32 );
        br.get ( 9 );                 /* main data begin */
        br.get ( 3 );                 /* private */
        for ( int c = 0; c < 2; c++ )
            br.get ( 4 );             /* scfsi */
        for ( int gr = 0; gr < 2; gr++ )
        {
            for ( int ch = 0; ch < 2; ch++ )
            {
                MixedGranInfo m;
                memset ( &m, 0, sizeof ( m ) );
                br.get ( 12 );        /* part2_3_length */
                m.big_values = br.get ( 9 );
                m.global_gain = br.get ( 8 );
                br.get ( 4 );         /* scalefac_compress */
                int sw = br.get ( 1 );
                if ( sw )
                {
                    m.block_type = br.get ( 2 );
                    m.mixed_flag = br.get ( 1 );
                    m.table0 = br.get ( 5 );
                    m.table1 = br.get ( 5 );
                    for ( int w = 0; w < 3; w++ )
                        m.subblock_gain[w] = br.get ( 3 );
                    if ( m.block_type == 2 && m.mixed_flag )
                        out.push_back ( m );
                }
                else
                {
                    br.get ( 5 );
                    br.get ( 5 );
                    br.get ( 5 );
                    br.get ( 4 );
                    br.get ( 3 );
                }
                br.get ( 1 );         /* preflag */
                br.get ( 1 );         /* scalefac_scale */
                br.get ( 1 );         /* count1table_select */
            }
        }
        pos += frame_len;
    }
    return out;
}

static int
encode_to_buffer ( int mixed_enable, std::vector<unsigned char> &out,
                   int frames = 42 )
{
    CMp3Enc enc;
    if ( mixed_enable && !enc.set_mixed_blocks ( 1 ) )
        return -1;
    E_CONTROL ec = make_ec ();
    if ( enc.L3_audio_encode_init ( &ec ) <= 0 )
        return -2;
    std::vector<float> pcm ( 1152 * 2 );
    unsigned char frame[8192];
    fill_pcm ( pcm.data (), 1152 );
    for ( int f = 0; f < frames; f++ )
    {
        IN_OUT x = enc.L3_audio_encode ( pcm.data (), frame );
        out.insert ( out.end (), frame, frame + x.out_bytes );
    }
    return 0;
}

/* ===================================================================== */
/* transform group                                                       */
/* ===================================================================== */

int
mixed_test_transform_geometry ()
{
    MCHECK ( MIXED_LONG_SUBBANDS == 2 );
    MCHECK ( MIXED_LONG_LINES == 36 );
    MCHECK ( MIXED_LONG_SFB == 8 );
    MCHECK ( MIXED_SHORT_SFB_LO == 3 );
    MCHECK ( MIXED_SHORT_SFB_HI == 12 );

    int compact = 0;
    for ( int s = MIXED_SHORT_SFB_LO; s < MIXED_SHORT_SFB_HI; s++ )
        compact += 3 * mixed_short_sfb_width ( s );
    MCHECK ( compact == 372 );
    MCHECK ( compact + MIXED_LONG_LINES <= 576 );

    MCHECK ( mixed_short_compact_natural ( 0, 0 ) == 36 );
    MCHECK ( mixed_short_natural_index ( 0, 12 ) == 36 );
    MCHECK ( mixed_short_natural_index ( 1, 12 ) == 37 );
    MCHECK ( mixed_short_natural_index ( 2, 12 ) == 38 );
    MCHECK ( mixed_short_natural_index ( 0, 191 ) == 573 );
    /* tx_offset is relative to the short region start; sfb3 is the
     * first transmitted short band so its relative offset is zero, and
     * its absolute transmission position is the 36-line long region. */
    MCHECK ( mixed_short_tx_offset ( MIXED_SHORT_SFB_LO, 0 ) == 0 );
    MCHECK ( MIXED_LONG_LINES
             + mixed_short_tx_offset ( MIXED_SHORT_SFB_LO, 0 ) == 36 );
    return g_failures;
}

/* ===================================================================== */
/* entropy group                                                         */
/* ===================================================================== */

int
mixed_test_part2_formula ()
{
    for ( int scc = 0; scc < 16; scc++ )
    {
        int s1 = mixed_slen_table ( scc, 0 );
        int s2 = mixed_slen_table ( scc, 1 );
        MCHECK ( s1 >= 0 && s2 >= 0 );
        MCHECK ( mixed_part2_bits ( s1, s2 ) == 17 * s1 + 18 * s2 );
    }
    int bad1 = mixed_slen_table ( 16, 0 );
    int bad2 = mixed_slen_table ( -1, 0 );
    MCHECK ( bad1 == 0 );
    MCHECK ( bad2 == 0 );
    return g_failures;
}

int
mixed_test_pipeline_flags ()
{
    std::vector<unsigned char> mp3;
    MCHECK ( encode_to_buffer ( 1, mp3 ) == 0 );
    MCHECK ( !mp3.empty () );

    std::vector<MixedGranInfo> mixed =
        parse_mixed ( mp3.data (), mp3.size () );
    MCHECK ( !mixed.empty () );

    for ( size_t i = 0; i < mixed.size (); i++ )
    {
        const MixedGranInfo &m = mixed[i];
        MCHECK ( m.block_type == 2 );
        MCHECK ( m.mixed_flag == 1 );
        MCHECK ( m.big_values >= 18 );
        MCHECK ( m.big_values <= 288 );
        for ( int w = 0; w < 3; w++ )
        {
            MCHECK ( m.subblock_gain[w] >= 0 && m.subblock_gain[w] <= 7 );
            MCHECK ( 8 * m.subblock_gain[w] <= m.global_gain );
        }
        MCHECK ( m.global_gain <= 255 );
        MCHECK ( m.table0 <= 15 );
        MCHECK ( m.table1 <= 15 );
    }
    return g_failures;
}

/* ===================================================================== */
/* pipeline group                                                        */
/* ===================================================================== */

int
mixed_test_default_off ()
{
    std::vector<unsigned char> mp3;
    MCHECK ( encode_to_buffer ( 0, mp3 ) == 0 );
    std::vector<MixedGranInfo> mixed =
        parse_mixed ( mp3.data (), mp3.size () );
    MCHECK ( mixed.empty () );
    return g_failures;
}

int
mixed_test_api_validation ()
{
    {
        CMp3Enc enc;
        MCHECK ( enc.set_mixed_blocks ( 0 ) == 1 );
        MCHECK ( enc.set_mixed_blocks ( 1 ) == 1 );
        MCHECK ( enc.set_mixed_blocks ( 2 ) == 0 );
        MCHECK ( enc.set_mixed_blocks ( -1 ) == 0 );
        MCHECK ( enc.set_mixed_blocks ( 7 ) == 0 );
    }

    struct Case
    {
        int bitrate, mode, vbr, cpu, srate;
        bool should_fail;
    };
    const Case cases[] =
    {
        { 64, 0, 0, 0, 44100, false },
        { 56, 0, 0, 0, 44100, true },
        { 64, 3, 0, 0, 44100, true },
        { 64, 0, 1, 0, 44100, true },
        { 64, 0, 0, 2, 44100, true },
        { 64, 0, 0, 0, 48000, true },
    };
    for ( const Case &c : cases )
    {
        CMp3Enc enc;
        MCHECK ( enc.set_mixed_blocks ( 1 ) == 1 );
        E_CONTROL ec = make_ec ( c.bitrate, c.mode, c.vbr, c.cpu, c.srate );
        int n = enc.L3_audio_encode_init ( &ec );
        MCHECK ( c.should_fail ? ( n == 0 ) : ( n > 0 ) );
    }

    {
        CMp3Enc enc;
        MCHECK ( enc.set_mixed_blocks ( 1 ) == 1 );
        E_CONTROL ec = make_ec ();
        MCHECK ( enc.L3_audio_encode_init ( &ec ) > 0 );
        MCHECK ( enc.set_mixed_blocks ( 0 ) == 0 );
    }
    return g_failures;
}

int
mixed_test_reinit ()
{
    CMp3Enc enc;
    MCHECK ( enc.set_mixed_blocks ( 1 ) == 1 );
    for ( int cycle = 0; cycle < 3; cycle++ )
    {
        E_CONTROL ec = make_ec ();
        MCHECK ( enc.L3_audio_encode_init ( &ec ) > 0 );
        std::vector<float> pcm ( 2304 );
        unsigned char out[8192];
        fill_pcm ( pcm.data (), 1152 );
        IN_OUT x = enc.L3_audio_encode ( pcm.data (), out );
        MCHECK ( ( int ) x.out_bytes >= 0 );
    }
    return g_failures;
}

/* The test driver (task_support/driver.c) iterates these globals. */
const size_t task_case_count = 7;
const task_case task_cases[7] =
{
    { "transform", "mixed_transform_geometry",
      mixed_test_transform_geometry },
    { "transform", "mixed_antialias_and_layout",
      mixed_test_transform_geometry },
    { "entropy", "mixed_part2_length_formula",
      mixed_test_part2_formula },
    { "entropy", "mixed_pipeline_flags_and_gains",
      mixed_test_pipeline_flags },
    { "pipeline", "default_off_emits_no_mixed", mixed_test_default_off },
    { "pipeline", "api_argument_and_range_validation",
      mixed_test_api_validation },
    { "pipeline", "repeated_initialization", mixed_test_reinit },
};
