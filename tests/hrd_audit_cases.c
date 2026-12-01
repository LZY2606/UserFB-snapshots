/* hrd_audit_cases.c - end-to-end HRD regression cases.
 *
 * Three groups are registered through task_support/check.h:
 *   Syntax     - bitstream and trace damage must be rejected, never skipped.
 *   Clock      - real encoder streams (CBR/VBR, threading, B-pyramid, repeated
 *                IDR, 30000/1001 timing) must reconcile with the HRD clocks.
 *   Production - separately built mutated encoder copies must build, encode and
 *                be caught at runtime by the standalone audit process.
 *
 * All streams are produced with the public x264 ABI inside this file; the
 * production group additionally drives real external encode/audit processes.
 */
#include "task_support/check.h"
#include "tools/hrd_audit.h"

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <x264.h>
#define WORKDIR ".task-build/hrd-test-work"
#define AUDIT_BIN ".task-build/hrd_audit"
#define BASELINE_PRODUCER ".task-build/baseline"
#define MUTANT_PRODUCER ".task-build/mutants/kind%d/producer"
#define W 96
#define H 64

static void setup_workdir( void );

enum content_e { CONTENT_STATIC = 0, CONTENT_MOTION = 1, CONTENT_SCENECUT = 2 };

struct gen_cfg
{
    int frames;
    int fps_num, fps_den;
    int threads;
    int hrd;             /* X264_NAL_HRD_CBR / X264_NAL_HRD_VBR */
    int bframes;
    int pyramid;
    int keyint;
    int content;
    int bitrate, vbv_max, vbv_buf;
    int filler;
};

static void default_cfg( struct gen_cfg *cfg )
{
    memset( cfg, 0, sizeof *cfg );
    cfg->frames = 60;
    cfg->fps_num = 30000;
    cfg->fps_den = 1001;
    cfg->threads = 2;
    cfg->hrd = X264_NAL_HRD_CBR;
    cfg->bframes = 3;
    cfg->pyramid = X264_B_PYRAMID_NORMAL;
    cfg->keyint = 24;
    cfg->content = CONTENT_MOTION;
    cfg->bitrate = 256;
    cfg->vbv_max = 256;
    cfg->vbv_buf = 256;
    cfg->filler = 1;
}

static void draw_plane( uint8_t *plane, int stride, int width, int height,
                        int frame, int chroma, int content )
{
    int x, y;
    for( y = 0; y < height; ++y )
        for( x = 0; x < width; ++x )
        {
            uint8_t value;
            if( content == CONTENT_STATIC ||
                ( content == CONTENT_SCENECUT && frame < 30 ) )
                value = chroma ? 128 : 40;
            else if( chroma )
                value = (uint8_t)( 128 + ( ( x + y + frame ) & 15 ) );
            else
                value = (uint8_t)( ( x * 13 + y * 7 + frame * 11 + 71 ) & 255 );
            plane[y * stride + x] = value;
        }
}

/* Encode one stream + trace pair.  Returns 0 on success. */
static int generate( const char *prefix, const struct gen_cfg *cfg )
{
    char stream_path[512], trace_path[512];
    FILE *bits, *trace;
    x264_param_t param;
    x264_picture_t in, out;
    x264_t *encoder;
    x264_nal_t *nals;
    int nal_count, ret, frame, outputs = 0;

    setup_workdir();
    snprintf( stream_path, sizeof stream_path, "%s.264", prefix );
    snprintf( trace_path, sizeof trace_path, "%s.tsv", prefix );
    bits = fopen( stream_path, "wb" );
    trace = fopen( trace_path, "w" );
    if( !bits || !trace ) return 1;

    if( x264_param_default_preset( &param, "ultrafast", NULL ) ) return 1;
    param.i_width = W;
    param.i_height = H;
    param.i_bitdepth = 8;
    param.i_csp = X264_CSP_I420;
    param.i_fps_num = cfg->fps_num;
    param.i_fps_den = cfg->fps_den;
    param.i_timebase_num = cfg->fps_den;
    param.i_timebase_den = cfg->fps_num;
    param.b_vfr_input = 0;
    param.i_threads = cfg->threads;
    param.b_sliced_threads = 0;
    param.i_sync_lookahead = 0;
    param.rc.i_lookahead = 8;
    param.i_bframe = cfg->bframes;
    param.i_bframe_adaptive = 0;
    param.i_bframe_pyramid = cfg->pyramid;
    param.i_frame_reference = 3;
    param.i_keyint_max = cfg->keyint;
    param.i_keyint_min = cfg->keyint;
    param.i_scenecut_threshold = 0;
    param.b_open_gop = 0;
    param.b_aud = 1;
    param.b_repeat_headers = 1;
    param.b_annexb = 1;
    param.i_log_level = X264_LOG_ERROR;
    param.rc.i_rc_method = X264_RC_ABR;
    param.rc.i_bitrate = cfg->bitrate;
    param.rc.i_vbv_max_bitrate = cfg->vbv_max;
    param.rc.i_vbv_buffer_size = cfg->vbv_buf;
    param.rc.f_vbv_buffer_init = 0.9;
    param.rc.b_filler = cfg->filler;
    param.i_nal_hrd = cfg->hrd;

    encoder = x264_encoder_open( &param );
    if( !encoder ) return 1;
    if( x264_picture_alloc( &in, X264_CSP_I420, W, H ) ) return 1;

    for( frame = 0; frame < cfg->frames; ++frame )
    {
        draw_plane( in.img.plane[0], in.img.i_stride[0], W, H, frame, 0, cfg->content );
        draw_plane( in.img.plane[1], in.img.i_stride[1], W / 2, H / 2, frame, 1, cfg->content );
        draw_plane( in.img.plane[2], in.img.i_stride[2], W / 2, H / 2, frame, 1, cfg->content );
        in.i_pts = frame;
        in.i_type = X264_TYPE_AUTO;
        ret = x264_encoder_encode( encoder, &nals, &nal_count, &in, &out );
        if( ret < 0 ) return 1;
        if( ret > 0 )
        {
            int i, sum = 0;
            for( i = 0; i < nal_count; ++i )
            {
                sum += nals[i].i_payload;
                if( fwrite( nals[i].p_payload, 1, nals[i].i_payload, bits )
                    != (size_t)nals[i].i_payload ) return 1;
            }
            if( sum != ret ) return 1;
            fprintf( trace, "%d %lld %lld %.17g %.17g %.17g %.17g\n",
                     outputs, (long long)out.i_pts, (long long)out.i_dts,
                     out.hrd_timing.cpb_initial_arrival_time,
                     out.hrd_timing.cpb_final_arrival_time,
                     out.hrd_timing.cpb_removal_time,
                     out.hrd_timing.dpb_output_time );
            ++outputs;
        }
    }
    while( x264_encoder_delayed_frames( encoder ) )
    {
        ret = x264_encoder_encode( encoder, &nals, &nal_count, NULL, &out );
        if( ret < 0 ) return 1;
        if( ret > 0 )
        {
            int i;
            for( i = 0; i < nal_count; ++i )
                if( fwrite( nals[i].p_payload, 1, nals[i].i_payload, bits )
                    != (size_t)nals[i].i_payload ) return 1;
            fprintf( trace, "%d %lld %lld %.17g %.17g %.17g %.17g\n",
                     outputs, (long long)out.i_pts, (long long)out.i_dts,
                     out.hrd_timing.cpb_initial_arrival_time,
                     out.hrd_timing.cpb_final_arrival_time,
                     out.hrd_timing.cpb_removal_time,
                     out.hrd_timing.dpb_output_time );
            ++outputs;
        }
    }

    x264_picture_clean( &in );
    x264_encoder_close( encoder );
    if( fclose( bits ) || fclose( trace ) ) return 1;
    return outputs == cfg->frames ? 0 : 1;
}

/* ----------------------------- file utilities ----------------------------- */

static long file_size( const char *path )
{
    FILE *f = fopen( path, "rb" );
    long size;
    if( !f ) return -1;
    if( fseek( f, 0, SEEK_END ) ) { fclose( f ); return -1; }
    size = ftell( f );
    fclose( f );
    return size;
}

static int write_full( const char *path, const uint8_t *data, size_t len )
{
    FILE *f = fopen( path, "wb" );
    if( !f ) return 1;
    if( fwrite( data, 1, len, f ) != len ) { fclose( f ); return 1; }
    fclose( f );
    return 0;
}

static int read_uint8_file( const char *path, uint8_t **out, size_t *out_len )
{
    long size = file_size( path );
    FILE *f;
    uint8_t *buf;
    if( size <= 0 ) return 1;
    buf = malloc( (size_t)size );
    if( !buf ) return 1;
    f = fopen( path, "rb" );
    if( !f || fread( buf, 1, (size_t)size, f ) != (size_t)size )
    { free( buf ); return 1; }
    fclose( f );
    *out = buf;
    *out_len = (size_t)size;
    return 0;
}

/* Locate NAL unit byte spans in an Annex-B buffer. */
static int find_nals( const uint8_t *buf, size_t len, size_t *starts,
                      size_t *headers, size_t *ends, int *types, int max )
{
    size_t i;
    int count = 0;
    for( i = 0; i + 2 < len; )
    {
        size_t header;
        if( buf[i] == 0 && buf[i+1] == 0 && i + 3 < len &&
            buf[i+2] == 0 && buf[i+3] == 1 )
            header = i + 4;
        else if( buf[i] == 0 && buf[i+1] == 0 && buf[i+2] == 1 )
            header = i + 3;
        else { ++i; continue; }
        if( count >= max ) return -1;
        starts[count] = i;
        headers[count] = header;
        types[count] = buf[header] & 0x1f;
        ++count;
        i = header;
    }
    for( i = 0; i < (size_t)count; ++i )
        ends[i] = i + 1 < (size_t)count ? starts[i+1] : len;
    return count;
}

static int remove_nal( const char *dst, const char *src, int nal_type,
                       int occurrence )
{
    uint8_t *buf;
    size_t len, starts[256], headers[256], ends[256];
    int types[256], n, seen = 0, k;
    FILE *out;
    if( read_uint8_file( src, &buf, &len ) ) return 1;
    n = find_nals( buf, len, starts, headers, ends, types, 256 );
    if( n <= 0 ) { free( buf ); return 1; }
    for( k = 0; k < n; ++k )
        if( types[k] == nal_type && occurrence == seen++ ) break;
    if( k >= n ) { free( buf ); return 1; }
    out = fopen( dst, "wb" );
    if( !out ) { free( buf ); return 1; }
    if( fwrite( buf, 1, starts[k], out ) != starts[k] ) return 1;
    if( fwrite( buf + ends[k], 1, len - ends[k], out ) != len - ends[k] ) return 1;
    fclose( out );
    free( buf );
    return 0;
}

static int truncate_copy( const char *dst, const char *src, long keep )
{
    uint8_t *buf;
    size_t len;
    int rc;
    if( read_uint8_file( src, &buf, &len ) ) return 1;
    if( keep < 0 || (size_t)keep >= len ) { free( buf ); return 1; }
    rc = write_full( dst, buf, (size_t)keep );
    free( buf );
    return rc;
}

static int corrupt_sps( const char *dst, const char *src )
{
    uint8_t *buf;
    size_t len, starts[256], headers[256], ends[256];
    int types[256], n, k, rc;
    uint8_t last;
    if( read_uint8_file( src, &buf, &len ) ) return 1;
    n = find_nals( buf, len, starts, headers, ends, types, 256 );
    if( n <= 0 ) { free( buf ); return 1; }
    for( k = 0; k < n; ++k )
        if( types[k] == 7 ) break;
    if( k >= n || ends[k] <= headers[k] + 2 ) { free( buf ); return 1; }
    /* rbsp_trailing_bits end the byte in a single stop one followed by zeros.
     * Either clear the stop bit (when it sits in bit 0) or set a guaranteed
     * zero padding bit, both of which deterministically fail trailing checks. */
    last = buf[ends[k] - 1];
    if( last & 1 )
        buf[ends[k] - 1] = last ^ 0x01;
    else
        buf[ends[k] - 1] = last | 0x01;
    rc = write_full( dst, buf, len );
    free( buf );
    return rc;
}

/* ------------------------------ trace editing ----------------------------- */

#define TRACE_FIELDS 7
#define MAX_TRACE_ROWS 1024

static char *xstrdup( const char *s )
{
    size_t n = strlen( s ) + 1;
    char *p = malloc( n );
    if( p ) memcpy( p, s, n );
    return p;
}

struct trace_doc
{
    int nrows;
    char *cell[MAX_TRACE_ROWS][TRACE_FIELDS];
};

static void trace_doc_free( struct trace_doc *doc )
{
    int r, c;
    for( r = 0; r < doc->nrows; ++r )
        for( c = 0; c < TRACE_FIELDS; ++c )
            free( doc->cell[r][c] );
    memset( doc, 0, sizeof *doc );
}

static int trace_doc_read( const char *path, struct trace_doc *doc )
{
    FILE *f = fopen( path, "rb" );
    char line[1024];
    memset( doc, 0, sizeof *doc );
    if( !f ) return 1;
    while( fgets( line, sizeof line, f ) )
    {
        char *tok, *rest = line;
        int col = 0;
        if( doc->nrows >= MAX_TRACE_ROWS ) { trace_doc_free( doc ); fclose( f ); return 1; }
        while( col < TRACE_FIELDS )
        {
            while( *rest == ' ' || *rest == '\t' || *rest == '\r' || *rest == '\n' )
                ++rest;
            if( !*rest ) break;
            tok = rest;
            while( *rest && *rest != ' ' && *rest != '\t' &&
                   *rest != '\r' && *rest != '\n' )
                ++rest;
            if( *rest ) *rest++ = 0;
            doc->cell[doc->nrows][col] = xstrdup( tok );
            if( !doc->cell[doc->nrows][col] ) { trace_doc_free( doc ); fclose( f ); return 1; }
            ++col;
        }
        if( col != TRACE_FIELDS ) { trace_doc_free( doc ); fclose( f ); return 1; }
        while( *rest == ' ' || *rest == '\t' || *rest == '\r' || *rest == '\n' )
            ++rest;
        if( *rest ) { trace_doc_free( doc ); fclose( f ); return 1; }
        ++doc->nrows;
    }
    fclose( f );
    return doc->nrows ? 0 : 1;
}

static int trace_doc_write( const char *path, const struct trace_doc *doc )
{
    FILE *f = fopen( path, "wb" );
    int r;
    if( !f ) return 1;
    for( r = 0; r < doc->nrows; ++r )
        if( fprintf( f, "%s %s %s %s %s %s %s\n",
                     doc->cell[r][0], doc->cell[r][1], doc->cell[r][2],
                     doc->cell[r][3], doc->cell[r][4], doc->cell[r][5],
                     doc->cell[r][6] ) < 0 )
        { fclose( f ); return 1; }
    fclose( f );
    return 0;
}

static int trace_cell_set( struct trace_doc *doc, int row, int col,
                           const char *value )
{
    char *dup;
    if( row < 0 || row >= doc->nrows || col < 0 || col >= TRACE_FIELDS )
        return 1;
    dup = xstrdup( value );
    if( !dup ) return 1;
    free( doc->cell[row][col] );
    doc->cell[row][col] = dup;
    return 0;
}

static int trace_swap_cells( struct trace_doc *doc, int r1, int c1, int r2, int c2 )
{
    char *tmp;
    if( r1 >= doc->nrows || r2 >= doc->nrows ) return 1;
    tmp = doc->cell[r1][c1];
    doc->cell[r1][c1] = doc->cell[r2][c2];
    doc->cell[r2][c2] = tmp;
    return 0;
}

static int trace_perturb( struct trace_doc *doc, int row, int col, double delta )
{
    char rendered[64];
    char *end;
    double v;
    if( row >= doc->nrows ) return 1;
    v = strtod( doc->cell[row][col], &end );
    if( *end ) return 1;
    snprintf( rendered, sizeof rendered, "%.17g", v + delta );
    return trace_cell_set( doc, row, col, rendered );
}

static int trace_duplicate_row( struct trace_doc *doc, int row )
{
    int c;
    if( doc->nrows >= MAX_TRACE_ROWS || row >= doc->nrows ) return 1;
    for( c = 0; c < TRACE_FIELDS; ++c )
    {
        doc->cell[doc->nrows][c] = xstrdup( doc->cell[row][c] );
        if( !doc->cell[doc->nrows][c] ) return 1;
    }
    ++doc->nrows;
    return 0;
}


/* --------------------------------- cases ---------------------------------- */

static int expect_pass( const char *prefix )
{
    char sp[512], tp[512];
    struct x264_hrd_audit_result result;
    snprintf( sp, sizeof sp, "%s.264", prefix );
    snprintf( tp, sizeof tp, "%s.tsv", prefix );
    TASK_CHECK( file_size( sp ) > 0 );
    TASK_CHECK( file_size( tp ) > 0 );
    TASK_CHECK( x264_hrd_audit_files( sp, tp, &result ) == 0 );
    TASK_CHECK( result.access_units >= 48 );
    return 0;
}

static int expect_fail( const char *stream, const char *trace )
{
    struct x264_hrd_audit_result result;
    TASK_CHECK( x264_hrd_audit_files( stream, trace, &result ) < 0 );
    TASK_CHECK( result.access_units == 0 && result.filler_nals == 0 );
    return 0;
}

/* ---- Syntax group ---- */

static int syntax_valid_stream( void )
{
    struct gen_cfg cfg;
    default_cfg( &cfg );
    cfg.content = CONTENT_SCENECUT;
    TASK_CHECK( generate( WORKDIR "/syn_valid", &cfg ) == 0 );
    return expect_pass( WORKDIR "/syn_valid" );
}

static int syntax_truncated_tail( void )
{
    struct gen_cfg cfg;
    long size;
    default_cfg( &cfg );
    TASK_CHECK( generate( WORKDIR "/syn_trunc", &cfg ) == 0 );
    size = file_size( WORKDIR "/syn_trunc.264" );
    TASK_CHECK( size > 100 );
    TASK_CHECK( truncate_copy( WORKDIR "/syn_trunc_bad.264",
                               WORKDIR "/syn_trunc.264", size - 40 ) == 0 );
    return expect_fail( WORKDIR "/syn_trunc_bad.264", WORKDIR "/syn_trunc.tsv" );
}

static int syntax_filler_removed( void )
{
    struct gen_cfg cfg;
    default_cfg( &cfg );
    cfg.content = CONTENT_STATIC;
    TASK_CHECK( generate( WORKDIR "/syn_nofill", &cfg ) == 0 );
    TASK_CHECK( remove_nal( WORKDIR "/syn_nofill_bad.264",
                            WORKDIR "/syn_nofill.264", 12, 0 ) == 0 );
    return expect_fail( WORKDIR "/syn_nofill_bad.264",
                        WORKDIR "/syn_nofill.tsv" );
}

static int syntax_missing_pic_timing( void )
{
    struct gen_cfg cfg;
    default_cfg( &cfg );
    TASK_CHECK( generate( WORKDIR "/syn_nopt", &cfg ) == 0 );
    /* First AU carries BP/version SEIs; remove a later AU's sole SEI NAL. */
    TASK_CHECK( remove_nal( WORKDIR "/syn_nopt_bad.264",
                            WORKDIR "/syn_nopt.264", 6, 2 ) == 0 );
    return expect_fail( WORKDIR "/syn_nopt_bad.264", WORKDIR "/syn_nopt.tsv" );
}

static int syntax_corrupt_sps( void )
{
    struct gen_cfg cfg;
    default_cfg( &cfg );
    TASK_CHECK( generate( WORKDIR "/syn_sps", &cfg ) == 0 );
    TASK_CHECK( corrupt_sps( WORKDIR "/syn_sps_bad.264",
                             WORKDIR "/syn_sps.264" ) == 0 );
    return expect_fail( WORKDIR "/syn_sps_bad.264", WORKDIR "/syn_sps.tsv" );
}

static int syntax_trace_times_swapped( void )
{
    struct gen_cfg cfg;
    struct trace_doc doc;
    default_cfg( &cfg );
    TASK_CHECK( generate( WORKDIR "/syn_swap", &cfg ) == 0 );
    TASK_CHECK( trace_doc_read( WORKDIR "/syn_swap.tsv", &doc ) == 0 );
    /* Exchange the initial and final arrival times of two different rows. */
    TASK_CHECK( trace_swap_cells( &doc, 3, 3, 4, 4 ) == 0 );
    TASK_CHECK( trace_doc_write( WORKDIR "/syn_swap_bad.tsv", &doc ) == 0 );
    trace_doc_free( &doc );
    return expect_fail( WORKDIR "/syn_swap.264", WORKDIR "/syn_swap_bad.tsv" );
}

static int syntax_trace_modified( void )
{
    struct gen_cfg cfg;
    struct trace_doc doc;
    default_cfg( &cfg );
    TASK_CHECK( generate( WORKDIR "/syn_mod", &cfg ) == 0 );
    TASK_CHECK( trace_doc_read( WORKDIR "/syn_mod.tsv", &doc ) == 0 );
    /* 2e-7 s perturbation exceeds the 1e-7 s audit tolerance. */
    TASK_CHECK( trace_perturb( &doc, 5, 4, 2e-7 ) == 0 );
    TASK_CHECK( trace_doc_write( WORKDIR "/syn_mod_bad.tsv", &doc ) == 0 );
    trace_doc_free( &doc );
    return expect_fail( WORKDIR "/syn_mod.264", WORKDIR "/syn_mod_bad.tsv" );
}

static int syntax_trace_missing_and_extra( void )
{
    struct gen_cfg cfg;
    struct trace_doc doc;
    default_cfg( &cfg );
    TASK_CHECK( generate( WORKDIR "/syn_rows", &cfg ) == 0 );

    TASK_CHECK( trace_doc_read( WORKDIR "/syn_rows.tsv", &doc ) == 0 );
    {
        int original = doc.nrows;
        struct trace_doc fewer;
        TASK_CHECK( original > 1 );
        fewer = doc;
        fewer.nrows = original - 1;
        TASK_CHECK( trace_doc_write( WORKDIR "/syn_rows_few.tsv", &fewer ) == 0 );
    }
    TASK_CHECK( expect_fail( WORKDIR "/syn_rows.264",
                             WORKDIR "/syn_rows_few.tsv" ) == 0 );

    TASK_CHECK( trace_duplicate_row( &doc, 0 ) == 0 );
    TASK_CHECK( trace_doc_write( WORKDIR "/syn_rows_many.tsv", &doc ) == 0 );
    trace_doc_free( &doc );
    return expect_fail( WORKDIR "/syn_rows.264", WORKDIR "/syn_rows_many.tsv" );
}

static int syntax_trace_illegal_number( void )
{
    struct gen_cfg cfg;
    struct trace_doc doc;
    default_cfg( &cfg );
    TASK_CHECK( generate( WORKDIR "/syn_ill", &cfg ) == 0 );
    TASK_CHECK( trace_doc_read( WORKDIR "/syn_ill.tsv", &doc ) == 0 );
    TASK_CHECK( trace_cell_set( &doc, 2, 3, "NaN_bad" ) == 0 );
    TASK_CHECK( trace_doc_write( WORKDIR "/syn_ill_bad.tsv", &doc ) == 0 );
    trace_doc_free( &doc );
    return expect_fail( WORKDIR "/syn_ill.264", WORKDIR "/syn_ill_bad.tsv" );
}

/* ---- Clock group ---- */

static int clock_cbr_threaded_bpyramid( void )
{
    struct gen_cfg cfg;
    struct x264_hrd_audit_result result;
    char sp[512], tp[512];
    default_cfg( &cfg );
    cfg.threads = 2;
    cfg.content = CONTENT_MOTION;
    TASK_CHECK( generate( WORKDIR "/clk_cbr2", &cfg ) == 0 );
    snprintf( sp, sizeof sp, "%s.264", WORKDIR "/clk_cbr2" );
    snprintf( tp, sizeof tp, "%s.tsv", WORKDIR "/clk_cbr2" );
    TASK_CHECK( x264_hrd_audit_files( sp, tp, &result ) == 0 );
    TASK_CHECK( result.reordered > 0 );
    TASK_CHECK( result.buffering_periods >= 2 );
    return 0;
}

static int clock_cbr_single_thread( void )
{
    struct gen_cfg cfg;
    struct x264_hrd_audit_result result;
    default_cfg( &cfg );
    cfg.threads = 1;
    cfg.content = CONTENT_STATIC;
    TASK_CHECK( generate( WORKDIR "/clk_cbr1", &cfg ) == 0 );
    TASK_CHECK( x264_hrd_audit_files( WORKDIR "/clk_cbr1.264",
                                      WORKDIR "/clk_cbr1.tsv", &result ) == 0 );
    TASK_CHECK( result.filler_nals > 0 );
    TASK_CHECK( result.reordered > 0 );
    return 0;
}

static int clock_vbr_earliest_arrival( void )
{
    struct gen_cfg cfg;
    struct x264_hrd_audit_result result;
    default_cfg( &cfg );
    cfg.hrd = X264_NAL_HRD_VBR;
    cfg.filler = 0;
    cfg.vbv_max = 800;
    cfg.bitrate = 400;
    cfg.content = CONTENT_MOTION;
    TASK_CHECK( generate( WORKDIR "/clk_vbr", &cfg ) == 0 );
    TASK_CHECK( x264_hrd_audit_files( WORKDIR "/clk_vbr.264",
                                      WORKDIR "/clk_vbr.tsv", &result ) == 0 );
    TASK_CHECK( result.filler_nals == 0 );
    TASK_CHECK( result.reordered > 0 );
    return 0;
}

static int clock_multiple_idr( void )
{
    struct gen_cfg cfg;
    struct x264_hrd_audit_result result;
    default_cfg( &cfg );
    cfg.frames = 60;
    cfg.keyint = 24;
    cfg.content = CONTENT_SCENECUT;
    TASK_CHECK( generate( WORKDIR "/clk_idr", &cfg ) == 0 );
    TASK_CHECK( x264_hrd_audit_files( WORKDIR "/clk_idr.264",
                                      WORKDIR "/clk_idr.tsv", &result ) == 0 );
    TASK_CHECK( result.buffering_periods >= 3 );
    TASK_CHECK( result.access_units == 60 );
    return 0;
}

static int clock_alternate_framerate( void )
{
    struct gen_cfg cfg;
    struct x264_hrd_audit_result result;
    default_cfg( &cfg );
    cfg.fps_num = 24000;
    cfg.fps_den = 1001;
    cfg.content = CONTENT_MOTION;
    TASK_CHECK( generate( WORKDIR "/clk_fps", &cfg ) == 0 );
    TASK_CHECK( x264_hrd_audit_files( WORKDIR "/clk_fps.264",
                                      WORKDIR "/clk_fps.tsv", &result ) == 0 );
    TASK_CHECK( result.access_units == 60 );
    return 0;
}

static int clock_tolerance_boundary( void )
{
    struct gen_cfg cfg;
    struct trace_doc doc;
    struct x264_hrd_audit_result result;
    default_cfg( &cfg );
    TASK_CHECK( generate( WORKDIR "/clk_tol", &cfg ) == 0 );
    TASK_CHECK( trace_doc_read( WORKDIR "/clk_tol.tsv", &doc ) == 0 );
    /* 5e-8 s stays within the 1e-7 s tolerance; 2e-7 s crosses it. */
    TASK_CHECK( trace_perturb( &doc, 6, 5, 5e-8 ) == 0 );
    TASK_CHECK( trace_doc_write( WORKDIR "/clk_tol_in.tsv", &doc ) == 0 );
    TASK_CHECK( x264_hrd_audit_files( WORKDIR "/clk_tol.264",
                                      WORKDIR "/clk_tol_in.tsv",
                                      &result ) == 0 );
    TASK_CHECK( trace_perturb( &doc, 6, 5, 1.5e-7 ) == 0 );
    TASK_CHECK( trace_doc_write( WORKDIR "/clk_tol_out.tsv", &doc ) == 0 );
    TASK_CHECK( x264_hrd_audit_files( WORKDIR "/clk_tol.264",
                                      WORKDIR "/clk_tol_out.tsv",
                                      &result ) < 0 );
    trace_doc_free( &doc );
    return 0;
}

static int clock_static_filler( void )
{
    struct gen_cfg cfg;
    struct x264_hrd_audit_result result;
    default_cfg( &cfg );
    cfg.content = CONTENT_STATIC;
    cfg.frames = 60;
    TASK_CHECK( generate( WORKDIR "/clk_static", &cfg ) == 0 );
    TASK_CHECK( x264_hrd_audit_files( WORKDIR "/clk_static.264",
                                      WORKDIR "/clk_static.tsv",
                                      &result ) == 0 );
    TASK_CHECK( result.filler_nals > 0 );
    return 0;
}

/* ---- Production group ---- */

static int read_status_file( const char *path, int *status )
{
    FILE *f = fopen( path, "rb" );
    int v;
    if( !f ) return 1;
    if( fscanf( f, "%d", &v ) != 1 ) { fclose( f ); return 1; }
    fclose( f );
    *status = v;
    return 0;
}

static int first_line_contains( const char *path, const char *needle )
{
    FILE *f = fopen( path, "rb" );
    char buf[512];
    int found = 0;
    if( !f ) return 0;
    if( fgets( buf, sizeof buf, f ) ) found = strstr( buf, needle ) != NULL;
    fclose( f );
    return found;
}

static int production_external_audit( int kind, int expect_reject )
{
    char producer[256], prefix[256], cmd[2048];
    char encode_status_path[512], audit_status_path[512];
    char audit_log[512], stream_path[512], trace_path[512];
    int encode_status, audit_status;
    if( kind > 0 )
        snprintf( producer, sizeof producer, MUTANT_PRODUCER, kind );
    else
        snprintf( producer, sizeof producer, "%s", BASELINE_PRODUCER );
    snprintf( prefix, sizeof prefix, "%s/prod_%d", WORKDIR, kind );
    snprintf( encode_status_path, sizeof encode_status_path,
              "%s.encode.status", prefix );
    snprintf( audit_status_path, sizeof audit_status_path,
              "%s.audit.status", prefix );
    snprintf( audit_log, sizeof audit_log, "%s.audit.log", prefix );
    snprintf( stream_path, sizeof stream_path, "%s.264", prefix );
    snprintf( trace_path, sizeof trace_path, "%s.tsv", prefix );

    TASK_CHECK( file_size( producer ) > 0 );
    snprintf( cmd, sizeof cmd,
              "%s %s observe >%s.encode.log 2>&1; echo $? >%s",
              producer, prefix, prefix, encode_status_path );
    TASK_CHECK( system( cmd ) != -1 );
    TASK_CHECK( read_status_file( encode_status_path, &encode_status ) == 0 );
    TASK_CHECK( encode_status == 0 );
    TASK_CHECK( file_size( stream_path ) > 0 );
    TASK_CHECK( file_size( trace_path ) > 0 );

    snprintf( cmd, sizeof cmd,
              "%s %s %s >%s 2>&1; echo $? >%s",
              AUDIT_BIN, stream_path, trace_path, audit_log, audit_status_path );
    TASK_CHECK( system( cmd ) != -1 );
    TASK_CHECK( read_status_file( audit_status_path, &audit_status ) == 0 );
    if( expect_reject )
    {
        TASK_CHECK( audit_status == 1 );
        TASK_CHECK( first_line_contains( audit_log, "HRD_MISMATCH au=" ) );
    }
    else
    {
        TASK_CHECK( audit_status == 0 );
        TASK_CHECK( first_line_contains( audit_log, "HRD_AUDIT_OK" ) );
    }
    return 0;
}

static int production_baseline_passes( void )
{
    return production_external_audit( 0, 0 );
}

static int production_mutant_filler_cost( void )
{
    return production_external_audit( 1, 1 );
}

static int production_mutant_refill_doubled( void )
{
    return production_external_audit( 2, 1 );
}

static int production_mutant_stale_timing( void )
{
    return production_external_audit( 3, 1 );
}

/* ------------------------------ registration ------------------------------ */

static void setup_workdir( void )
{
    char cmd[256];
    static int done;
    if( done ) return;
    snprintf( cmd, sizeof cmd, "mkdir -p %s", WORKDIR );
    (void)system( cmd );
    done = 1;
}

const struct task_case task_cases[] =
{
    { "Syntax", "valid_stream_passes",        syntax_valid_stream },
    { "Syntax", "truncated_tail_fails",       syntax_truncated_tail },
    { "Syntax", "filler_removal_fails",       syntax_filler_removed },
    { "Syntax", "missing_pic_timing_fails",   syntax_missing_pic_timing },
    { "Syntax", "corrupt_sps_fails",          syntax_corrupt_sps },
    { "Syntax", "trace_times_swapped_fails",  syntax_trace_times_swapped },
    { "Syntax", "trace_modified_fails",       syntax_trace_modified },
    { "Syntax", "trace_missing_extra_fails",  syntax_trace_missing_and_extra },
    { "Syntax", "trace_illegal_number_fails", syntax_trace_illegal_number },

    { "Clock", "cbr_two_threads_bpyramid",    clock_cbr_threaded_bpyramid },
    { "Clock", "cbr_single_thread",           clock_cbr_single_thread },
    { "Clock", "vbr_earliest_arrival",        clock_vbr_earliest_arrival },
    { "Clock", "multiple_idr_periods",        clock_multiple_idr },
    { "Clock", "alternate_framerate",         clock_alternate_framerate },
    { "Clock", "tolerance_boundary",          clock_tolerance_boundary },
    { "Clock", "static_content_filler",       clock_static_filler },

    { "Production", "baseline_producer_passes",   production_baseline_passes },
    { "Production", "mutant_filler_cost_rejected", production_mutant_filler_cost },
    { "Production", "mutant_refill_doubled_rejected", production_mutant_refill_doubled },
    { "Production", "mutant_stale_timing_rejected", production_mutant_stale_timing },
};
const size_t task_case_count = sizeof( task_cases ) / sizeof( task_cases[0] );
