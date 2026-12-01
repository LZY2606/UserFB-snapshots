/* hrd_roundtrip.c - produce a stream plus its HRD trace for end-to-end audit.
 *
 * Encodes non-zero synthetic I420 content with the public x264 ABI using the
 * fixed CBR NAL-HRD configuration of the project baseline, writes the Annex-B
 * stream to <prefix>.264 and one trace row per delivered access unit to
 * <prefix>.tsv.  Rows are emitted for every real output, including the pictures
 * returned while draining with a NULL input; encode calls that output nothing
 * write no row.
 *
 * Usage: hrd_roundtrip <prefix>
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <assert.h>
#include <x264.h>

#define WIDTH 96
#define HEIGHT 64
#define FRAMES 72

static FILE *bits_file, *trace_file;
static unsigned outputs, fillers, bframes, idrs;

static void save_access_unit( x264_nal_t *nals, int count, int length,
                              const x264_picture_t *out )
{
    int i, sum = 0;
    if( !length )
    {
        assert( !count );
        return;
    }
    assert( length > 0 && count > 0 );
    for( i = 0; i < count; ++i )
    {
        assert( nals[i].i_payload > 0 );
        sum += nals[i].i_payload;
        assert( fwrite( nals[i].p_payload, 1, nals[i].i_payload,
                        bits_file ) == (size_t)nals[i].i_payload );
        fillers += nals[i].i_type == 12;
        idrs += nals[i].i_type == 5;
    }
    assert( sum == length );
    /* Headerless trace, one row per actually output access unit. */
    fprintf( trace_file, "%u %lld %lld %.17g %.17g %.17g %.17g\n",
             outputs,
             (long long)out->i_pts, (long long)out->i_dts,
             out->hrd_timing.cpb_initial_arrival_time,
             out->hrd_timing.cpb_final_arrival_time,
             out->hrd_timing.cpb_removal_time,
             out->hrd_timing.dpb_output_time );
    bframes += IS_X264_TYPE_B( out->i_type );
    ++outputs;
}

int main( int argc, char **argv )
{
    x264_param_t param;
    x264_picture_t in, out;
    x264_t *encoder;
    x264_nal_t *nals;
    int nal_count, ret, frame, x, y, c;
    char stream_path[4096], trace_path[4096];

    assert( argc == 2 );
    assert( snprintf( stream_path, sizeof stream_path, "%s.264", argv[1] ) > 0 );
    assert( snprintf( trace_path, sizeof trace_path, "%s.tsv", argv[1] ) > 0 );
    bits_file = fopen( stream_path, "wb" );
    trace_file = fopen( trace_path, "w" );
    assert( bits_file && trace_file );

    assert( x264_param_default_preset( &param, "ultrafast", NULL ) == 0 );
    /* 8-bit progressive I420, fixed rational frame rate, single-CPB NAL HRD. */
    param.i_width = WIDTH;
    param.i_height = HEIGHT;
    param.i_bitdepth = 8;
    param.i_csp = X264_CSP_I420;
    param.i_fps_num = 30000;
    param.i_fps_den = 1001;
    param.i_timebase_num = 1001;
    param.i_timebase_den = 30000;
    param.b_vfr_input = 0;
    /* Two frame threads exercises the threaded buffering-period path. */
    param.i_threads = 2;
    param.b_sliced_threads = 0;
    param.i_sync_lookahead = 0;
    param.rc.i_lookahead = 8;
    /* Three B frames with a normal B-pyramid force real reordering. */
    param.i_bframe = 3;
    param.i_bframe_adaptive = 0;
    param.i_bframe_pyramid = X264_B_PYRAMID_NORMAL;
    param.i_frame_reference = 3;
    /* Fixed key interval yields repeated IDRs and repeated parameter sets. */
    param.i_keyint_max = 24;
    param.i_keyint_min = 24;
    param.i_scenecut_threshold = 0;
    param.b_open_gop = 0;
    param.b_aud = 1;
    param.b_repeat_headers = 1;
    param.b_annexb = 1;
    param.i_log_level = X264_LOG_ERROR;
    /* CBR NAL HRD with filler so static scenes still emit non-zero filler. */
    param.rc.i_rc_method = X264_RC_ABR;
    param.rc.i_bitrate = 256;
    param.rc.i_vbv_max_bitrate = 256;
    param.rc.i_vbv_buffer_size = 256;
    param.rc.f_vbv_buffer_init = 0.9;
    param.rc.b_filler = 1;
    param.i_nal_hrd = X264_NAL_HRD_CBR;

    encoder = x264_encoder_open( &param );
    assert( encoder );
    assert( x264_picture_alloc( &in, X264_CSP_I420, WIDTH, HEIGHT ) == 0 );

    /* Non-zero content: a static flat head, then moving texture, then a hard
     * scene cut so the stream contains I/P/B, reordering and filler. */
    for( frame = 0; frame < FRAMES; ++frame )
    {
        for( c = 0; c < 3; ++c )
        {
            int plane_h = c ? HEIGHT / 2 : HEIGHT;
            int plane_w = c ? WIDTH / 2 : WIDTH;
            for( y = 0; y < plane_h; ++y )
                for( x = 0; x < plane_w; ++x )
                {
                    uint8_t value;
                    if( frame < 48 )
                        value = c ? 128 : 40;
                    else
                        value = c ? (uint8_t)( 128 + ( ( x + y + frame ) & 15 ) )
                                  : (uint8_t)( ( x * 13 + y * 7 + frame * 11 + 71 ) & 255 );
                    in.img.plane[c][y * in.img.i_stride[c] + x] = value;
                }
        }
        in.i_pts = frame;
        in.i_type = X264_TYPE_AUTO;
        ret = x264_encoder_encode( encoder, &nals, &nal_count, &in, &out );
        assert( ret >= 0 );
        save_access_unit( nals, nal_count, ret, &out );
    }
    /* NULL draining: every picture flushed here is still written as a row. */
    while( x264_encoder_delayed_frames( encoder ) )
    {
        ret = x264_encoder_encode( encoder, &nals, &nal_count, NULL, &out );
        assert( ret >= 0 );
        save_access_unit( nals, nal_count, ret, &out );
    }

    assert( outputs >= 48 );
    assert( fillers > 0 );
    assert( bframes > 0 );
    assert( idrs >= 2 );

    assert( fclose( bits_file ) == 0 );
    assert( fclose( trace_file ) == 0 );
    x264_picture_clean( &in );
    x264_encoder_close( encoder );
    printf( "HRD_ROUNDTRIP_OK frames=%u filler_nals=%u bframes=%u idr_slices=%u\n",
            outputs, fillers, bframes, idrs );
    return 0;
}
