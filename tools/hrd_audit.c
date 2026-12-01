/* hrd_audit.c - independent H.264 NAL HRD auditor.
 *
 * Everything here is derived solely from the delivered Annex-B byte stream and
 * the encoder trace: NAL splitting, emulation-prevention removal, SPS/VUI and
 * SEI parsing, access-unit delimiting, and the HRD arrival/removal/display
 * equations of ITU-T H.264 Annex C.  No x264 header, internal structure or
 * encoder bitstream helper is referenced.
 *
 * Return codes: 0 = full conformance; -1 = HRD mismatch / malformed input;
 * -2 = operational error (I/O, memory, usage).  Every failure prints
 * "HRD_MISMATCH au=N reason=..." on stderr.
 */
#include "hrd_audit.h"

#include <ctype.h>
#include <math.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define TIME_TOL 1e-7
#define MAX_NALS 65536
#define MAX_AUS  65536
#define MAX_TRACE 65536

/* ----------------------------- error reporting ---------------------------- */

static int audit_fail( unsigned au, const char *fmt, ... )
{
    char reason[256];
    va_list ap;
    va_start( ap, fmt );
    vsnprintf( reason, sizeof reason, fmt, ap );
    va_end( ap );
    fprintf( stderr, "HRD_MISMATCH au=%u reason=%s\n", au, reason );
    return -1;
}

static int audit_runtime( unsigned au, const char *fmt, ... )
{
    char reason[256];
    va_list ap;
    va_start( ap, fmt );
    vsnprintf( reason, sizeof reason, fmt, ap );
    va_end( ap );
    fprintf( stderr, "HRD_MISMATCH au=%u reason=%s\n", au, reason );
    return -2;
}

/* ------------------------------- bit reader ------------------------------- */

typedef struct
{
    const uint8_t *p;
    size_t n;          /* bytes */
    size_t pos;        /* bits  */
    int err;
} br_t;

static void br_init( br_t *b, const uint8_t *p, size_t n )
{
    b->p = p; b->n = n; b->pos = 0; b->err = 0;
}

static unsigned br_bit( br_t *b )
{
    if( b->err || b->pos >= b->n * 8 ) { b->err = 1; return 0; }
    unsigned v = ( b->p[b->pos >> 3] >> ( 7 - ( b->pos & 7 ) ) ) & 1;
    ++b->pos;
    return v;
}

static uint32_t br_bits( br_t *b, int n )
{
    uint32_t v = 0;
    int i;
    if( n < 0 || n > 32 ) { b->err = 1; return 0; }
    for( i = 0; i < n; ++i )
        v = ( v << 1 ) | br_bit( b );
    return v;
}

static uint32_t br_u8( br_t *b )  { return br_bits( b, 8 ); }
static uint32_t br_u16( br_t *b ) { return br_bits( b, 16 ); }
static uint32_t br_u32( br_t *b ) { return br_bits( b, 32 ); }

static unsigned br_ue( br_t *b )
{
    int zeros = 0;
    while( !b->err && !br_bit( b ) )
    {
        ++zeros;
        if( zeros > 31 ) { b->err = 1; return 0; }
    }
    if( b->err ) return 0;
    if( zeros == 0 ) return 0;
    uint64_t v = 1;
    int i;
    for( i = 0; i < zeros; ++i )
        v = ( v << 1 ) | br_bit( b );
    if( v > UINT32_MAX ) b->err = 1;
    return (unsigned)( v - 1 );
}

static int br_se( br_t *b )
{
    unsigned code = br_ue( b );
    if( code & 1 ) return (int)( ( code + 1 ) >> 1 );
    return -(int)( code >> 1 );
}

/* rbsp_stop_one_bit followed only by zero alignment bits, ending on a byte. */
static int br_rbsp_trailing_ok( br_t *b )
{
    if( b->err || b->pos >= b->n * 8 || !br_bit( b ) ) return 0;
    while( b->pos < b->n * 8 )
        if( br_bit( b ) ) return 0;
    return ( b->pos & 7 ) == 0 && !b->err;
}

/* SEI payload alignment: one bit then zero padding to the next byte. */
static int br_sei_align_ok( br_t *b )
{
    if( b->err || b->pos >= b->n * 8 || !br_bit( b ) ) return 0;
    while( b->pos & 7 )
        if( br_bit( b ) ) return 0;
    return !b->err;
}

/* --------------------------------- files ---------------------------------- */

static uint8_t *load_file( const char *path, size_t *out_len )
{
    FILE *f = fopen( path, "rb" );
    long sz;
    uint8_t *buf;
    size_t got;
    if( !f ) return NULL;
    if( fseek( f, 0, SEEK_END ) || ( sz = ftell( f ) ) < 0 || fseek( f, 0, SEEK_SET ) )
    {
        fclose( f );
        return NULL;
    }
    buf = malloc( (size_t)sz + 1 );
    if( !buf ) { fclose( f ); return NULL; }
    got = fread( buf, 1, (size_t)sz, f );
    fclose( f );
    if( got != (size_t)sz ) { free( buf ); return NULL; }
    *out_len = got;
    return buf;
}

/* ------------------------------ Annex-B parse ----------------------------- */

typedef struct
{
    size_t start;       /* first byte of the start code prefix */
    size_t header;      /* NAL header byte offset              */
    size_t end;         /* one past the last NAL byte          */
    int long_sc;        /* 4-byte start code prefix            */
    int nal_type;
    int nal_ref_idc;
    uint8_t *rbsp;      /* de-escaped payload (header excluded) */
    size_t rbsp_len;
    int au;             /* access unit index, assigned later    */
} nal_t;

static uint8_t *deescape( const uint8_t *src, size_t n, size_t *out_len )
{
    uint8_t *dst = malloc( n ? n : 1 );
    size_t i, o = 0;
    if( !dst ) return NULL;
    for( i = 0; i < n; ++i )
    {
        if( i >= 2 && src[i] == 0x03 && src[i-1] == 0x00 && src[i-2] == 0x00 )
            continue; /* drop emulation prevention byte */
        dst[o++] = src[i];
    }
    *out_len = o;
    return dst;
}

/* An RBSP ends with rbsp_trailing_bits: a stop one bit followed by zero
 * padding, so the final byte must contain at least one set bit. */
static int rbsp_framing_ok( const nal_t *nl )
{
    if( !nl->rbsp_len ) return 0;
    return nl->rbsp[nl->rbsp_len-1] != 0;
}

static int split_nals( const uint8_t *buf, size_t len, nal_t *nals, int *out_count )
{
    size_t i;
    int count = 0, k;
    for( i = 0; i + 2 < len; )
    {
        size_t prefix, header;
        int long_sc;
        if( buf[i] == 0x00 && buf[i+1] == 0x00 && i + 3 < len &&
            buf[i+2] == 0x00 && buf[i+3] == 0x01 )
        {
            prefix = i; header = i + 4; long_sc = 1;
        }
        else if( buf[i] == 0x00 && buf[i+1] == 0x00 && buf[i+2] == 0x01 )
        {
            prefix = i; header = i + 3; long_sc = 0;
        }
        else
        {
            ++i;
            continue;
        }
        if( count == 0 )
        {
            size_t j;
            for( j = 0; j < prefix; ++j )
                if( buf[j] != 0x00 )
                {
                    for( k = 0; k < count; ++k ) free( nals[k].rbsp );
                    return -1; /* leading garbage */
                }
        }
        if( count >= MAX_NALS )
        {
            for( k = 0; k < count; ++k ) free( nals[k].rbsp );
            return -1;
        }
        nals[count].start = prefix;
        nals[count].header = header;
        nals[count].long_sc = long_sc;
        nals[count].rbsp = NULL;
        i = header;
        ++count;
    }
    if( !count ) return -1;
    for( i = 0; i < (size_t)count; ++i )
    {
        size_t next = ( i + 1 < (size_t)count ) ? nals[i+1].start : len;
        if( nals[i].header >= next )
        {
            for( k = 0; k < count; ++k ) free( nals[k].rbsp );
            return -1;
        }
        nals[i].end = next;
        unsigned hdr = buf[nals[i].header];
        if( hdr & 0x80 )
        {
            for( k = 0; k < count; ++k ) free( nals[k].rbsp );
            return -1; /* forbidden_zero_bit */
        }
        nals[i].nal_ref_idc = ( hdr >> 5 ) & 3;
        nals[i].nal_type = hdr & 0x1f;
        nals[i].rbsp = deescape( buf + nals[i].header + 1,
                                 next - nals[i].header - 1,
                                 &nals[i].rbsp_len );
        if( !nals[i].rbsp || !nals[i].rbsp_len )
        {
            for( k = 0; k < count; ++k ) free( nals[k].rbsp );
            return -1;
        }
    }
    /* Only Annex-B trailing_zero_8bits may follow the last NAL. */
    for( i = nals[count-1].end; i < len; ++i )
        if( buf[i] != 0x00 )
        {
            for( k = 0; k < count; ++k ) free( nals[k].rbsp );
            return -1;
        }
    *out_count = count;
    return 0;
}

/* ----------------------------- SPS / VUI parse ---------------------------- */

typedef struct
{
    int sps_id;
    uint32_t num_units_in_tick;
    uint32_t time_scale;
    int cbr_flag;
    uint64_t bit_rate;     /* bits/s, unscaled */
    uint64_t cpb_size;     /* bits,   unscaled */
    int init_delay_len;
    int cpb_delay_len;
    int dpb_delay_len;
    uint8_t *raw;
    size_t raw_len;
} sps_info_t;

static int skip_scaling_lists( br_t *b, int chroma_format_idc )
{
    int nlists = chroma_format_idc == 3 ? 12 : 8;
    int i;
    for( i = 0; i < nlists; ++i )
    {
        if( !br_bit( b ) ) continue;
        int size = i < 6 ? 16 : 64;
        int last = 8, next = 8, j;
        for( j = 0; j < size; ++j )
        {
            if( next )
            {
                int delta = br_se( b );
                next = ( last + delta + 256 ) % 256;
            }
            if( next ) last = next;
        }
    }
    return !b->err;
}

static int parse_sps( const nal_t *nal, sps_info_t *s )
{
    br_t b;
    int profile, chroma = 1, poc_type;
    memset( s, 0, sizeof *s );
    br_init( &b, nal->rbsp, nal->rbsp_len );
    profile = br_u8( &b );
    br_u8( &b ); /* constraint flags + reserved zero bits */
    br_u8( &b ); /* level_idc */
    s->sps_id = (int)br_ue( &b );
    if( s->sps_id < 0 || s->sps_id >= 32 ) return -1;
    if( profile >= 100 )
    {
        chroma = (int)br_ue( &b );
        if( chroma != 1 ) return -1;                 /* I420 only */
        if( chroma == 3 && br_bit( &b ) ) return -1;
        if( br_ue( &b ) != 0 ) return -1;            /* 8-bit luma */
        if( br_ue( &b ) != 0 ) return -1;            /* 8-bit chroma */
        br_bit( &b );                                /* qpprime_y_zero_transform_bypass */
        if( br_bit( &b ) && !skip_scaling_lists( &b, chroma ) ) return -1;
    }
    br_ue( &b );                                    /* log2_max_frame_num_minus4 */
    poc_type = (int)br_ue( &b );
    if( poc_type != 0 ) return -1;                  /* fixed poc type 0 only */
    br_ue( &b );                                    /* log2_max_pic_lsb_minus4 */
    br_ue( &b );                                    /* max_num_ref_frames */
    if( br_bit( &b ) ) return -1;                   /* gaps_in_frame_num not allowed */
    br_ue( &b );                                    /* pic_width_in_mbs_minus1 */
    br_ue( &b );                                    /* pic_height_in_map_units_minus1 */
    if( !br_bit( &b ) ) return -1;                  /* frame_mbs_only_flag: progressive */
    br_bit( &b );                                   /* direct_8x8_inference_flag */
    if( br_bit( &b ) )
    {
        if( br_ue( &b ) || br_ue( &b ) || br_ue( &b ) || br_ue( &b ) )
            return -1;                              /* cropping not supported */
    }
    if( !br_bit( &b ) ) return -1;                  /* vui_parameters_present */

    /* VUI */
    if( br_bit( &b ) )                              /* aspect_ratio_info_present */
    {
        unsigned idc = br_u8( &b );
        if( idc == 255 ) { br_u16( &b ); br_u16( &b ); }
    }
    if( br_bit( &b ) ) br_bit( &b );               /* overscan_info_present */
    if( br_bit( &b ) )                             /* video_signal_type_present */
    {
        br_bits( &b, 3 ); br_bit( &b );
        if( br_bit( &b ) ) { br_u8( &b ); br_u8( &b ); br_u8( &b ); }
    }
    if( br_bit( &b ) ) { br_ue( &b ); br_ue( &b ); } /* chroma_loc_info_present */
    if( !br_bit( &b ) ) return -1;                 /* timing_info_present_flag */
    s->num_units_in_tick = br_u32( &b );
    s->time_scale = br_u32( &b );
    if( !s->num_units_in_tick || !s->time_scale ) return -1;
    if( !br_bit( &b ) ) return -1;                 /* fixed_frame_rate_flag */

    if( !br_bit( &b ) ) return -1;                 /* nal_hrd_parameters_present */
    if( br_ue( &b ) != 0 ) return -1;              /* single CPB only */
    unsigned bit_rate_scale = br_bits( &b, 4 );
    unsigned cpb_size_scale = br_bits( &b, 4 );
    uint64_t bit_rate_value = (uint64_t)br_ue( &b ) + 1;
    uint64_t cpb_size_value = (uint64_t)br_ue( &b ) + 1;
    s->cbr_flag = (int)br_bit( &b );
    s->init_delay_len = (int)br_bits( &b, 5 ) + 1;
    s->cpb_delay_len = (int)br_bits( &b, 5 ) + 1;
    s->dpb_delay_len = (int)br_bits( &b, 5 ) + 1;
    if( br_bits( &b, 5 ) != 0 ) return -1;         /* time_offset_length = 0 */
    s->bit_rate = bit_rate_value << ( bit_rate_scale + 6 );
    s->cpb_size = cpb_size_value << ( cpb_size_scale + 4 );
    if( !s->bit_rate || !s->cpb_size ) return -1;

    if( br_bit( &b ) ) return -1;                  /* no VCL HRD */
    if( br_bit( &b ) ) return -1;                  /* low_delay_hrd_flag must be 0 */
    if( br_bit( &b ) ) return -1;                  /* pic_struct_present must be 0 */
    if( br_bit( &b ) )                             /* bitstream_restriction */
    {
        br_bit( &b );                             /* motion_vectors_over_pic_boundaries */
        br_ue( &b );                              /* max_bytes_per_pic_denom */
        br_ue( &b );                              /* max_bits_per_mb_denom */
        br_ue( &b );                              /* log2_max_mv_length_horizontal */
        br_ue( &b );                              /* log2_max_mv_length_vertical */
        br_ue( &b );                              /* num_reorder_frames */
        br_ue( &b );                              /* max_dec_frame_buffering */
    }
    if( b.err || !br_rbsp_trailing_ok( &b ) ) return -1;
    s->raw = malloc( nal->rbsp_len ? nal->rbsp_len : 1 );
    if( !s->raw ) return -2;
    memcpy( s->raw, nal->rbsp, nal->rbsp_len );
    s->raw_len = nal->rbsp_len;
    return 0;
}

/* --------------------------------- SEI ------------------------------------ */

typedef struct
{
    int has_bp;
    uint64_t init_cpb_removal_delay;
    uint64_t init_cpb_removal_delay_offset;
    int has_pt;
    uint64_t cpb_removal_delay;
    uint64_t dpb_output_delay;
} sei_info_t;

static int parse_buffering_period( const uint8_t *p, size_t n, const sps_info_t *sps,
                                   sei_info_t *sei )
{
    br_t b;
    br_init( &b, p, n );
    if( (int)br_ue( &b ) != sps->sps_id ) return -1;
    sei->init_cpb_removal_delay = br_bits( &b, sps->init_delay_len );
    sei->init_cpb_removal_delay_offset = br_bits( &b, sps->init_delay_len );
    if( b.err || !br_sei_align_ok( &b ) || b.pos != n * 8 ) return -1;
    sei->has_bp = 1;
    return 0;
}

static int parse_pic_timing( const uint8_t *p, size_t n, const sps_info_t *sps,
                             sei_info_t *sei )
{
    br_t b;
    br_init( &b, p, n );
    sei->cpb_removal_delay = br_bits( &b, sps->cpb_delay_len );
    sei->dpb_output_delay = br_bits( &b, sps->dpb_delay_len );
    if( b.err || !br_sei_align_ok( &b ) || b.pos != n * 8 ) return -1;
    sei->has_pt = 1;
    return 0;
}

/* Parse every SEI message in one NAL unit.  Unknown message types are accepted
 * but their payload boundaries are still validated. */
static int parse_sei_nal( const nal_t *nal, const sps_info_t *sps, sei_info_t *sei )
{
    br_t b;
    br_init( &b, nal->rbsp, nal->rbsp_len );
    while( !b.err && b.pos < b.n * 8 )
    {
        unsigned payload_type = 0, payload_size = 0, byte;
        do
        {
            byte = br_u8( &b );
            payload_type += byte;
        } while( !b.err && byte == 255 );
        do
        {
            byte = br_u8( &b );
            payload_size += byte;
        } while( !b.err && byte == 255 );
        if( b.err ) return -1;
        size_t payload_bit_start = b.pos;
        if( b.pos + payload_size * 8 > b.n * 8 ) return -1;
        if( payload_type == 0 )
        {
            if( parse_buffering_period( b.p + ( b.pos >> 3 ), payload_size, sps, sei ) )
                return -1;
        }
        else if( payload_type == 1 )
        {
            if( parse_pic_timing( b.p + ( b.pos >> 3 ), payload_size, sps, sei ) )
                return -1;
        }
        b.pos = payload_bit_start + payload_size * 8;
        if( !br_sei_align_ok( &b ) ) return -1;
    }
    return b.err ? -1 : 0;
}

/* ------------------------------- trace rows ------------------------------- */

typedef struct
{
    long long idx;
    long long pts;
    long long dts;
    double tai, taf, tr, to;
} trace_row_t;

static int parse_ll( const char *s, long long *out )
{
    char *end;
    long long v;
    if( !*s ) return -1;
    v = strtoll( s, &end, 10 );
    while( *end && isspace( (unsigned char)*end ) ) ++end;
    if( *end ) return -1;
    *out = v;
    return 0;
}

static int parse_d( const char *s, double *out )
{
    char *end;
    double v;
    if( !*s ) return -1;
    v = strtod( s, &end );
    while( *end && isspace( (unsigned char)*end ) ) ++end;
    if( *end || !isfinite( v ) ) return -1;
    *out = v;
    return 0;
}

static int read_trace( const char *path, trace_row_t *rows, int *out_count )
{
    FILE *f = fopen( path, "rb" );
    char *line = NULL;
    size_t cap = 0, len = 0;
    int c, count = 0;
    if( !f ) return -2;
    for(;;)
    {
        char *tok[8], *p;
        int ntok = 0;
        len = 0;
        c = fgetc( f );
        if( c == EOF ) break;
        do
        {
            if( len + 1 >= cap )
            {
                cap = cap ? cap * 2 : 256;
                char *nl = realloc( line, cap );
                if( !nl ) { free( line ); fclose( f ); return -2; }
                line = nl;
            }
            line[len++] = (char)c;
            c = fgetc( f );
        } while( c != EOF && c != '\n' );
        line[len] = 0;
        while( len && ( line[len-1] == '\r' || line[len-1] == '\n' ) )
            line[--len] = 0;
        p = line;
        while( *p && isspace( (unsigned char)*p ) ) ++p;
        if( !*p ) { free( line ); fclose( f ); return -1; } /* blank line */
        while( *p )
        {
            char *start;
            while( *p && isspace( (unsigned char)*p ) ) ++p;
            if( !*p ) break;
            start = p;
            while( *p && !isspace( (unsigned char)*p ) ) ++p;
            if( *p ) *p++ = 0;
            if( ntok < 8 ) tok[ntok++] = start;
            else ++ntok;
        }
        if( ntok != 7 || count >= MAX_TRACE ) { free( line ); fclose( f ); return -1; }
        if( parse_ll( tok[0], &rows[count].idx ) ||
            parse_ll( tok[1], &rows[count].pts ) ||
            parse_ll( tok[2], &rows[count].dts ) ||
            parse_d( tok[3], &rows[count].tai ) ||
            parse_d( tok[4], &rows[count].taf ) ||
            parse_d( tok[5], &rows[count].tr ) ||
            parse_d( tok[6], &rows[count].to ) )
        {
            free( line ); fclose( f ); return -1;
        }
        ++count;
    }
    free( line );
    fclose( f );
    *out_count = count;
    return count ? 0 : -1;
}

/* ------------------------------- access units ----------------------------- */

typedef struct
{
    int first_nal;
    int nals;
    int vcl_count;
    int has_idr;
    int aud_pic_type;    /* AUD primary_pic_type, -1 when absent */
    int slice_type;      /* VCL slice_type, -1 when absent */
    sei_info_t sei;
    uint64_t wire_bits;
} au_t;

static int near_eq( double a, double b )
{
    return fabs( a - b ) <= TIME_TOL;
}

int x264_hrd_audit_files( const char *annexb, const char *trace,
                          struct x264_hrd_audit_result *result )
{
    uint8_t *buf = NULL;
    size_t buf_len = 0;
    nal_t *nals = NULL;
    au_t *aus = NULL;
    trace_row_t *rows = NULL;
    sps_info_t sps;
    int nnal = 0, nau = 0, nrows = 0;
    int rc = -1;
    unsigned filler_nals = 0, bp_count = 0, reordered = 0;
    int i, n;
    double tick, prev_final = 0.0, nrt = 0.0;
    double init_icrd = 0.0, init_offset = 0.0;
    double *rec_tai = NULL, *rec_taf = NULL, *rec_tr = NULL, *rec_to = NULL;
    unsigned char *seen = NULL;

    if( result ) memset( result, 0, sizeof *result );
    memset( &sps, 0, sizeof sps );

    nals = calloc( MAX_NALS, sizeof *nals );
    aus = calloc( MAX_AUS, sizeof *aus );
    rows = calloc( MAX_TRACE, sizeof *rows );
    rec_tai = calloc( MAX_AUS, sizeof *rec_tai );
    rec_taf = calloc( MAX_AUS, sizeof *rec_taf );
    rec_tr  = calloc( MAX_AUS, sizeof *rec_tr );
    rec_to  = calloc( MAX_AUS, sizeof *rec_to );
    if( !nals || !aus || !rows || !rec_tai || !rec_taf || !rec_tr || !rec_to )
    { rc = audit_runtime( 0, "out of memory" ); goto done; }

    buf = load_file( annexb, &buf_len );
    if( !buf ) { rc = audit_runtime( 0, "cannot read bitstream file" ); goto done; }
    if( split_nals( buf, buf_len, nals, &nnal ) )
    {
        rc = audit_fail( 0, "corrupt Annex-B start codes or truncated NAL unit" );
        goto done;
    }

    /* First NAL must be an AUD; access units are delimited by AUD NALs and the
     * final AU is closed by end of file. */
    if( nals[0].nal_type != 9 )
    {
        rc = audit_fail( 0, "bitstream does not start with an AUD NAL" );
        goto done;
    }
    for( i = 0; i < nnal; ++i )
    {
        nal_t *nl = &nals[i];
        if( nl->nal_type == 9 )
        {
            br_t ab;
            unsigned pic_type;
            if( nau >= MAX_AUS ) { rc = audit_fail( 0, "too many access units" ); goto done; }
            br_init( &ab, nl->rbsp, nl->rbsp_len );
            pic_type = br_bits( &ab, 3 );
            if( pic_type > 2 || !br_rbsp_trailing_ok( &ab ) )
            { rc = audit_fail( (unsigned)nau, "malformed AUD NAL" ); goto done; }
            nl->au = nau;
            aus[nau].first_nal = i;
            aus[nau].nals = 1;
            aus[nau].aud_pic_type = (int)pic_type;
            ++nau;
            continue;
        }
        if( !nau ) { rc = audit_fail( 0, "NAL data before first AUD" ); goto done; }
        nl->au = nau - 1;
        ++aus[nau-1].nals;
    }

    /* Parse parameter sets and SEIs; validate every NAL's RBSP framing. */
    for( i = 0; i < nnal; ++i )
    {
        nal_t *nl = &nals[i];
        au_t *au = &aus[nl->au];
        au->wire_bits += ( nl->end - nl->start ) * 8;
        switch( nl->nal_type )
        {
        case 1:
        {
            br_t sb;
            au->vcl_count++;
            br_init( &sb, nl->rbsp, nl->rbsp_len );
            if( br_ue( &sb ) != 0 )            /* first_mb_in_slice: single slice */
            { rc = audit_fail( (unsigned)nl->au, "unsupported multi-slice access unit" ); goto done; }
            au->slice_type = (int)br_ue( &sb );
            if( !rbsp_framing_ok( nl ) )
            { rc = audit_fail( (unsigned)nl->au, "truncated slice NAL" ); goto done; }
            break;
        }
        case 5:
        {
            br_t sb;
            au->vcl_count++;
            au->has_idr = 1;
            br_init( &sb, nl->rbsp, nl->rbsp_len );
            if( br_ue( &sb ) != 0 )
            { rc = audit_fail( (unsigned)nl->au, "unsupported multi-slice access unit" ); goto done; }
            au->slice_type = (int)br_ue( &sb );
            if( !rbsp_framing_ok( nl ) )
            { rc = audit_fail( (unsigned)nl->au, "truncated IDR NAL" ); goto done; }
            break;
        }
        case 6:
            if( parse_sei_nal( nl, &sps, &au->sei ) )
            { rc = audit_fail( (unsigned)nl->au, "malformed or unsupported SEI NAL" ); goto done; }
            break;
        case 7:
        {
            sps_info_t candidate;
            int pr = parse_sps( nl, &candidate );
            if( pr < 0 )
            { rc = audit_fail( (unsigned)nl->au, "unsupported or malformed SPS/VUI" ); goto done; }
            if( pr == -2 ) { rc = audit_runtime( (unsigned)nl->au, "out of memory" ); goto done; }
            if( !sps.raw )
            {
                sps = candidate;
            }
            else
            {
                if( candidate.raw_len != sps.raw_len ||
                    memcmp( candidate.raw, sps.raw, sps.raw_len ) )
                {
                    free( candidate.raw );
                    rc = audit_fail( (unsigned)nl->au, "SPS parameters change mid-stream" );
                    goto done;
                }
                free( candidate.raw );
            }
            break;
        }
        case 8: /* PPS: framing only */
            if( !rbsp_framing_ok( nl ) )
            { rc = audit_fail( (unsigned)nl->au, "truncated PPS NAL" ); goto done; }
            break;
        case 12: /* filler data: 0xFF payload then rbsp stop byte */
            ++filler_nals;
            if( nl->rbsp_len < 1 || nl->rbsp[nl->rbsp_len-1] != 0x80 )
            { rc = audit_fail( (unsigned)nl->au, "truncated or corrupt filler NAL" ); goto done; }
            {
                size_t k;
                for( k = 0; k + 1 < nl->rbsp_len; ++k )
                    if( nl->rbsp[k] != 0xFF )
                    { rc = audit_fail( (unsigned)nl->au, "corrupt filler NAL payload" ); goto done; }
            }
            break;
        case 9:
            break;
        default:
            rc = audit_fail( (unsigned)nl->au, "unsupported NAL unit type" );
            goto done;
        }
    }
    if( !sps.raw ) { rc = audit_fail( 0, "stream contains no SPS" ); goto done; }

    int trc = read_trace( trace, rows, &nrows );
    if( trc == -2 ) { rc = audit_runtime( 0, "cannot read trace file" ); goto done; }
    if( trc )
    { rc = audit_fail( 0, "trace missing, truncated or contains illegal fields" ); goto done; }
    if( nrows != nau )
    {
        rc = audit_fail( 0, nrows < nau ? "trace has fewer rows than access units"
                                        : "trace has more rows than access units" );
        goto done;
    }

    /* Trace identity: consecutive output index and DTS, PTS is a permutation. */
    seen = calloc( (size_t)nau, 1 );
    if( !seen ) { rc = audit_runtime( 0, "out of memory" ); goto done; }
    for( n = 0; n < nau; ++n )
    {
        if( rows[n].idx != n )
        { rc = audit_fail( (unsigned)n, "trace output index is not consecutive" ); goto done; }
        if( n > 0 && rows[n].dts != rows[n-1].dts + 1 )
        { rc = audit_fail( (unsigned)n, "trace DTS is not consecutive in output order" ); goto done; }
        if( rows[n].pts < 0 || rows[n].pts >= nau || seen[rows[n].pts] )
        { rc = audit_fail( (unsigned)n, "trace PTS is missing, duplicated or out of range" ); goto done; }
        seen[rows[n].pts] = 1;
        if( rows[n].pts != rows[n].dts ) ++reordered;
        /* AUD primary_pic_type must match the actual VCL slice_type.  The
         * encoder emits 0/1/2 for I/P/B respectively; slice_type 5..7 are the
         * "all macroblocks" aliases of P/B/I. */
        {
            int st = aus[n].slice_type;
            int want;
            if( st == 2 || st == 7 ) want = 0;       /* I */
            else if( st == 0 || st == 5 ) want = 1;  /* P */
            else if( st == 1 || st == 6 ) want = 2;  /* B */
            else { rc = audit_fail( (unsigned)n, "unsupported VCL slice_type" ); goto done; }
            if( aus[n].aud_pic_type != want )
            { rc = audit_fail( (unsigned)n, "AUD primary_pic_type disagrees with slice_type" ); goto done; }
            if( aus[n].has_idr && want != 0 )
            { rc = audit_fail( (unsigned)n, "IDR NAL placement disagrees with slice type" ); goto done; }
        }
    }

    tick = (double)sps.num_units_in_tick / (double)sps.time_scale;
    double tol_bits = TIME_TOL * (double)sps.bit_rate + 1.0;

    /* Rebuild the H.264 HRD clocks (Annex C) from SEI syntax alone. */
    for( n = 0; n < nau; ++n )
    {
        au_t *au = &aus[n];
        trace_row_t *tr = &rows[n];
        double tai, taf, removal, dout, earliest;
        if( au->vcl_count != 1 )
        { rc = audit_fail( (unsigned)n, "access unit must contain exactly one VCL NAL" ); goto done; }
        if( !au->sei.has_pt )
        { rc = audit_fail( (unsigned)n, "missing pic_timing SEI" ); goto done; }
        if( au->has_idr && !au->sei.has_bp )
        { rc = audit_fail( (unsigned)n, "IDR access unit missing buffering_period SEI" ); goto done; }
        if( !au->has_idr && au->sei.has_bp )
        { rc = audit_fail( (unsigned)n, "unexpected buffering_period on non-IDR access unit" ); goto done; }

        if( n == 0 )
        {
            if( !au->sei.has_bp )
            { rc = audit_fail( 0, "first access unit missing buffering_period SEI" ); goto done; }
            init_icrd = (double)au->sei.init_cpb_removal_delay / 90000.0;
            init_offset = (double)au->sei.init_cpb_removal_delay_offset / 90000.0;
            nrt = init_icrd;
            tai = 0.0;
        }
        else
        {
            if( au->sei.has_bp )
            {
                /* New buffering period: the timeline continues, it is not reset. */
                init_icrd = (double)au->sei.init_cpb_removal_delay / 90000.0;
                init_offset = (double)au->sei.init_cpb_removal_delay_offset / 90000.0;
            }
            removal = nrt + (double)au->sei.cpb_removal_delay * tick;
            earliest = removal - init_icrd - ( au->has_idr ? 0.0 : init_offset );
            if( sps.cbr_flag )
                tai = prev_final;
            else
                tai = prev_final > earliest ? prev_final : earliest;
        }
        removal = nrt + (double)au->sei.cpb_removal_delay * tick;
        if( au->sei.has_bp ) nrt = removal;
        taf = tai + (double)au->wire_bits / (double)sps.bit_rate;
        dout = removal + (double)au->sei.dpb_output_delay * tick;

        rec_tai[n] = tai; rec_taf[n] = taf; rec_tr[n] = removal; rec_to[n] = dout;

        if( !near_eq( tai, tr->tai ) || !near_eq( taf, tr->taf ) ||
            !near_eq( removal, tr->tr ) || !near_eq( dout, tr->to ) )
        {
            rc = audit_fail( (unsigned)n,
                             "reconstructed HRD clocks do not match trace" );
            goto done;
        }
        if( taf < tai - TIME_TOL )
        { rc = audit_fail( (unsigned)n, "final arrival precedes initial arrival" ); goto done; }
        if( n > 0 && tai + TIME_TOL < prev_final )
        { rc = audit_fail( (unsigned)n, "access unit arrival starts before previous finished" ); goto done; }
        if( sps.cbr_flag && n > 0 && !near_eq( tai, prev_final ) )
        { rc = audit_fail( (unsigned)n, "CBR arrival is not continuous between access units" ); goto done; }
        if( !sps.cbr_flag && n > 0 && tai + TIME_TOL < earliest )
        { rc = audit_fail( (unsigned)n, "VBR earliest arrival time constraint violated" ); goto done; }
        if( taf > removal + TIME_TOL )
        { rc = audit_fail( (unsigned)n, "CPB underflow: AU still arriving at removal time" ); goto done; }
        if( n > 0 && removal <= rec_tr[n-1] )
        { rc = audit_fail( (unsigned)n, "CPB removal times are not strictly increasing" ); goto done; }
        if( n > 0 && fabs( ( removal - rec_tr[n-1] ) - 2.0 * tick ) > TIME_TOL )
        { rc = audit_fail( (unsigned)n, "removal times do not follow the fixed frame rate" ); goto done; }
        if( au->sei.has_bp )
        {
            double delay_cap = (double)sps.cpb_size / (double)sps.bit_rate;
            if( init_icrd + init_offset > delay_cap + TIME_TOL )
            { rc = audit_fail( (unsigned)n, "buffering period delay plus offset exceeds CPB capacity" ); goto done; }
            ++bp_count;
        }
        prev_final = taf;
    }

    /* CPB occupancy at every arrival peak and removal boundary. */
    {
        double arrived = 0.0, removed = 0.0;
        int rm = 0;
        for( n = 0; n < nau; ++n )
        {
            double bits = (double)aus[n].wire_bits;
            arrived += bits;
            while( rm < nau && rec_tr[rm] <= rec_taf[n] + TIME_TOL )
            {
                removed += (double)aus[rm].wire_bits;
                ++rm;
            }
            double occ = arrived - removed;
            if( occ > (double)sps.cpb_size + tol_bits )
            { rc = audit_fail( (unsigned)n, "CPB overflow at arrival boundary" ); goto done; }
            if( occ < -tol_bits )
            { rc = audit_fail( (unsigned)n, "CPB underflow at arrival boundary" ); goto done; }
        }
    }

    /* Display order: fixed frame rate mapped through the actual PTS.  Coded
     * order is not display order, so dpb_output_time is intentionally compared
     * against the PTS permutation rather than required to be monotonic here. */
    for( n = 0; n < nau; ++n )
    {
        double expect = rec_to[0] + (double)rows[n].pts * 2.0 * tick;
        if( !near_eq( rec_to[n], expect ) )
        { rc = audit_fail( (unsigned)n, "PTS display timing disagrees with dpb_output_time" ); goto done; }
        /* The removal clock is the coded-order timeline and must line up with
         * the actual DTS, stepping by one fixed frame-clock per access unit. */
        expect = rec_tr[0] + (double)( rows[n].dts - rows[0].dts ) * 2.0 * tick;
        if( !near_eq( rec_tr[n], expect ) )
        { rc = audit_fail( (unsigned)n, "trace DTS does not match the CPB removal clock" ); goto done; }
    }

    if( result )
    {
        result->access_units = (unsigned)nau;
        result->buffering_periods = bp_count;
        result->filler_nals = filler_nals;
        result->reordered = reordered;
    }
    rc = 0;
done:
    if( nals )
        for( i = 0; i < nnal; ++i ) free( nals[i].rbsp );
    free( nals );
    free( aus );
    free( rows );
    free( rec_tai ); free( rec_taf ); free( rec_tr ); free( rec_to );
    free( seen );
    free( sps.raw );
    free( buf );
    return rc;
}
