/*
 * examples/mixed_block_example.cpp
 *
 * Minimal demonstration of the CMp3Enc mixed block API.
 *
 * The encoder is configured for the only fully supported mixed block
 * configuration: MPEG-1 Layer III, 44.1 kHz stereo, CBR 64 kbps per
 * channel (128 kbps total), generic (non accelerated) CPU path.
 *
 * set_mixed_blocks(1) must be called before L3_audio_encode_init();
 * calling it with anything other than 0 or 1 returns 0 and leaves the
 * setting unchanged, and calling it after a successful init is rejected.
 *
 * Build (from the repository root):
 *   c++ -std=c++11 -Ihmp3/src/pub examples/mixed_block_example.cpp \
 *       builds/release/*.o -lm -lstdc++ -o mixed_block_example
 */

#include "mp3enc.h"

#include <cstdio>
#include <cstring>
#include <cmath>

static E_CONTROL
supported_configuration ()
{
    E_CONTROL ec;
    std::memset ( &ec, 0, sizeof ( ec ) );
    ec.mode = 0;                 /* plain stereo, no joint stereo */
    ec.bitrate = 64;             /* kbps per channel */
    ec.samprate = 44100;
    ec.nsbstereo = -1;
    ec.filter_select = -1;
    ec.nsb_limit = -1;
    ec.freq_limit = 24000;
    ec.cr_bit = 0;
    ec.original = 0;
    ec.layer = 3;
    ec.hf_flag = 0;
    ec.vbr_flag = 0;             /* CBR only */
    ec.vbr_mnr = 50;
    ec.vbr_br_limit = 160;
    ec.chan_add_f0 = 24000;
    ec.chan_add_f1 = 24000;
    ec.sparse_scale = -1;
    ec.vbr_delta_mnr = 0;
    ec.cpu_select = 0;           /* generic FPU path */
    ec.quick = -1;
    ec.test1 = -1;
    ec.test2 = 0;
    ec.test3 = 0;
    ec.short_block_threshold = 100;
    for ( int i = 0; i < 21; i++ )
        ec.mnr_adjust[i] = 0;
    return ec;
}

int
main ( int argc, char **argv )
{
    const char *out_path = ( argc > 1 ) ? argv[1] : "mixed_example.mp3";
    FILE *out = std::fopen ( out_path, "wb" );
    if ( !out )
    {
        std::fprintf ( stderr, "cannot open %s\n", out_path );
        return 1;
    }

    CMp3Enc encoder;

    /* enable mixed blocks before initialization */
    if ( encoder.set_mixed_blocks ( 1 ) != 1 )
    {
        std::fprintf ( stderr, "set_mixed_blocks(1) rejected\n" );
        return 1;
    }

    E_CONTROL ec = supported_configuration ();
    int frame_bytes = encoder.L3_audio_encode_init ( &ec );
    if ( frame_bytes <= 0 )
    {
        std::fprintf ( stderr,
                      "mixed block configuration is not supported by this build\n" );
        return 1;
    }

    /* encode a short synthetic signal: a steady low tone plus periodic
     * high frequency bursts that trigger transient (short) blocks. */
    float pcm[2304];
    unsigned char mp3_frame[8192];
    for ( int frame = 0; frame < 60; frame++ )
    {
        for ( int i = 0; i < 1152; i++ )
        {
            double t = ( double ) ( frame * 1152 + i ) / 44100.0;
            for ( int ch = 0; ch < 2; ch++ )
            {
                double s = 3000.0 * std::sin (
                    6.283185307179586 * ( ch ? 330.0 : 220.0 ) * t );
                if ( ( i % 4096 ) < 180 )
                    s += 6000.0 * std::sin (
                        6.283185307179586 * 8000.0 * t );
                pcm[2 * i + ch] = ( float ) s;
            }
        }
        IN_OUT r = encoder.L3_audio_encode ( pcm, mp3_frame );
        if ( r.out_bytes > 0 )
            std::fwrite ( mp3_frame, 1, r.out_bytes, out );
    }

    std::fclose ( out );
    std::printf ( "wrote mixed block MP3 to %s\n", out_path );
    return 0;
}
