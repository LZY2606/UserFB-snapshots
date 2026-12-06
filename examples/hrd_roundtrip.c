/*
 * hrd_roundtrip.c - end-to-end HRD roundtrip example.
 *
 * Encodes a short non-zero I420 clip with the same fixed CBR / NAL-HRD
 * configuration used by task_support/baseline.c (30000/1001, three B
 * frames with a normal B-pyramid, repeated parameter sets, one AUD per
 * access unit, filler enabled) and writes, for every really output
 * access unit in output order, one trace row:
 *
 *   output_seq PTS DTS cpb_initial_arrival cpb_final_arrival
 *                     cpb_removal_time dpb_output_time
 *
 * times are seconds with %.17g precision; the first three columns are
 * integers in the encoder timebase units.  encode calls that produce no
 * NALs write nothing; the NULL flush at end of input still writes the
 * delayed pictures.
 *
 * Usage: hrd_roundtrip <prefix>
 *   writes <prefix>.264 and <prefix>.tsv
 *
 * The companion tool tools/hrd_audit (or x264_hrd_audit_files()) can then
 * independently rebuild the HRD clock from the .264 and check it against
 * the .tsv.  This example only produces the pair; it does not trust or
 * re-use the auditor.
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <assert.h>
#include <x264.h>

#define FRAMES 72
#define WIDTH  96
#define HEIGHT 64

static FILE *bits_file;
static FILE *trace_file;
static unsigned output_count;
static unsigned filler_count;
static unsigned bframe_count;
static unsigned idr_count;
static size_t total_bytes;
static double max_cost_error;

static void save_access_unit( x264_nal_t *nal, int nal_count, int length,
                               const x264_picture_t *out )
{
    int i;
    int sum = 0;
    if( !length )
    {
        /* An encode call with no output (buffer filling) writes no row. */
        assert( nal_count == 0 );
        return;
    }
    assert( length > 0 && nal_count > 0 );

    for( i = 0; i < nal_count; i++ )
    {
        assert( nal[i].i_payload > 0 );
        if( fwrite( nal[i].p_payload, 1, (size_t)nal[i].i_payload, bits_file )
            != (size_t)nal[i].i_payload )
        {
            fprintf( stderr, "hrd_roundtrip: short write to bitstream\n" );
            exit( 2 );
        }
        sum += nal[i].i_payload;
        total_bytes += (size_t)nal[i].i_payload;
        if( nal[i].i_type == 12 )
            filler_count++;
        if( nal[i].i_type == 5 )
            idr_count++;
    }
    assert( sum == length );

    fprintf( trace_file,
             "%u %lld %lld %.17g %.17g %.17g %.17g\n",
             output_count,
             (long long)out->i_pts,
             (long long)out->i_dts,
             out->hrd_timing.cpb_initial_arrival_time,
             out->hrd_timing.cpb_final_arrival_time,
             out->hrd_timing.cpb_removal_time,
             out->hrd_timing.dpb_output_time );

    /* Structural accounting check: the arrival span at the signalled CBR
     * rate must equal the exact AU byte cost on disk.  This mirrors what
     * the independent auditor reconstructs. */
    double cost_error = fabs(
        ( out->hrd_timing.cpb_final_arrival_time -
          out->hrd_timing.cpb_initial_arrival_time ) * 256000.0
        - (double)sum * 8.0 );
    if( cost_error > max_cost_error )
        max_cost_error = cost_error;

    if( IS_X264_TYPE_B( out->i_type ) )
        bframe_count++;
    output_count++;
}

/* Build one non-zero frame.  Three material sections exercise a static
 * segment (which forces CBR filler), moving texture and an abrupt scene
 * change while staying 8-bit 4:2:0 progressive. */
static void fill_frame( x264_picture_t *pic, int f )
{
    int c, y, x;
    int section = f / 24; /* 0: static pattern, 1: motion texture, 2: scene */
    for( c = 0; c < 3; c++ )
    {
        int h = c ? HEIGHT / 2 : HEIGHT;
        int w = c ? WIDTH / 2 : WIDTH;
        int stride = pic->img.i_stride[c];
        for( y = 0; y < h; y++ )
        {
            for( x = 0; x < w; x++ )
            {
                uint8_t v;
                if( c == 0 )
                {
                    if( section == 0 )
                        v = (uint8_t)( 48 + ( x * 7 + y * 11 ) & 63 ); /* fixed checker */
                    else if( section == 1 )
                        v = (uint8_t)( ( x * 13 + y * 7 + f * 11 + 71 ) & 255 );
                    else
                        v = (uint8_t)( ( ( x >> 3 ) * 24 + ( y >> 3 ) * 24 + f * 5 ) & 255 );
                }
                else
                {
                    if( section == 0 )
                        v = 128;
                    else if( section == 1 )
                        v = (uint8_t)( 128 + ( ( x + y + f ) & 15 ) - 8 );
                    else
                        v = (uint8_t)( 100 + ( ( x * 3 + y * 5 + f ) & 63 ) );
                }
                pic->img.plane[c][ y * stride + x ] = v;
            }
        }
    }
}

int main( int argc, char **argv )
{
    if( argc != 2 )
    {
        fprintf( stderr, "usage: %s <prefix>\n", argv[0] );
        return 2;
    }

    char bit_path[4096], trace_path[4096];
    if( snprintf( bit_path, sizeof(bit_path), "%s.264", argv[1] ) >= (int)sizeof(bit_path) ||
        snprintf( trace_path, sizeof(trace_path), "%s.tsv", argv[1] ) >= (int)sizeof(trace_path) )
    {
        fprintf( stderr, "hrd_roundtrip: prefix too long\n" );
        return 2;
    }

    bits_file = fopen( bit_path, "wb" );
    trace_file = fopen( trace_path, "w" );
    if( !bits_file || !trace_file )
    {
        fprintf( stderr, "hrd_roundtrip: cannot open output files\n" );
        return 2;
    }

    x264_param_t param;
    x264_picture_t pic_in, pic_out;
    x264_t *encoder;
    x264_nal_t *nals;
    int nal_count;
    int ret, f;

    /* Same fixed CBR NAL-HRD configuration as task_support/baseline.c. */
    assert( x264_param_default_preset( &param, "ultrafast", NULL ) == 0 );
    param.i_width = WIDTH;
    param.i_height = HEIGHT;
    param.i_bitdepth = 8;
    param.i_csp = X264_CSP_I420;
    param.i_fps_num = 30000;
    param.i_fps_den = 1001;
    param.i_timebase_num = 1001;
    param.i_timebase_den = 30000;
    param.b_vfr_input = 0;
    param.i_threads = 2;
    param.b_sliced_threads = 0;
    param.i_sync_lookahead = 0;
    param.rc.i_lookahead = 8;
    param.i_bframe = 3;
    param.i_bframe_adaptive = 0;
    param.i_bframe_pyramid = X264_B_PYRAMID_NORMAL;
    param.i_frame_reference = 3;
    param.i_keyint_max = 24;
    param.i_keyint_min = 24;
    param.i_scenecut_threshold = 0;
    param.b_open_gop = 0;
    param.b_aud = 1;
    param.b_repeat_headers = 1;
    param.b_annexb = 1;
    param.i_log_level = X264_LOG_ERROR;
    param.rc.i_rc_method = X264_RC_ABR;
    param.rc.i_bitrate = 256;
    param.rc.i_vbv_max_bitrate = 256;
    param.rc.i_vbv_buffer_size = 256;
    param.rc.f_vbv_buffer_init = 0.9f;
    param.rc.b_filler = 1;
    param.i_nal_hrd = X264_NAL_HRD_CBR;

    encoder = x264_encoder_open( &param );
    if( !encoder )
    {
        fprintf( stderr, "hrd_roundtrip: x264_encoder_open failed\n" );
        return 2;
    }
    if( x264_picture_alloc( &pic_in, X264_CSP_I420, WIDTH, HEIGHT ) != 0 )
    {
        fprintf( stderr, "hrd_roundtrip: picture alloc failed\n" );
        return 2;
    }

    for( f = 0; f < FRAMES; f++ )
    {
        fill_frame( &pic_in, f );
        pic_in.i_pts = f;
        pic_in.i_type = X264_TYPE_AUTO;
        ret = x264_encoder_encode( encoder, &nals, &nal_count, &pic_in, &pic_out );
        if( ret < 0 )
        {
            fprintf( stderr, "hrd_roundtrip: encode failed at frame %d\n", f );
            return 2;
        }
        save_access_unit( nals, nal_count, ret, &pic_out );
    }
    while( x264_encoder_delayed_frames( encoder ) )
    {
        ret = x264_encoder_encode( encoder, &nals, &nal_count, NULL, &pic_out );
        if( ret < 0 )
        {
            fprintf( stderr, "hrd_roundtrip: flush encode failed\n" );
            return 2;
        }
        save_access_unit( nals, nal_count, ret, &pic_out );
    }

    if( fclose( bits_file ) != 0 || fclose( trace_file ) != 0 )
    {
        fprintf( stderr, "hrd_roundtrip: close failed\n" );
        return 2;
    }
    x264_picture_clean( &pic_in );
    x264_encoder_close( encoder );

    assert( output_count >= 48 );
    assert( filler_count > 0 );
    assert( bframe_count > 0 );
    assert( idr_count >= 2 );
    assert( max_cost_error < 1e-5 );

    printf( "HRD_ROUNDTRIP_OK prefix=%s frames=%u bytes=%zu filler_nals=%u bframes=%u idr_nals=%u cost_error_bits=%.3g\n",
            argv[1], output_count, total_bytes, filler_count, bframe_count, idr_count, max_cost_error );
    return 0;
}
