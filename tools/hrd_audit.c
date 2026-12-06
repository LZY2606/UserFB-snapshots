/*
 * hrd_audit.c - independent end-to-end H.264 HRD auditor.
 *
 * The reconstruction implemented here was derived solely from the
 * H.264/AVC syntax carried by the audited files (Annex-B start codes,
 * emulation prevention bytes, SPS/VUI HRD parameters, buffering period
 * and picture timing SEI) and from the per-AU byte cost measured on
 * disk.  No x264 internal structure or production timing value is used
 * as an expectation.
 *
 * Clock model (single CPB, NAL HRD, progressive 4:2:0 8-bit):
 *   - AU k cost C_k is the exact number of bytes its NAL units occupy
 *     in the Annex-B file (start codes, NAL headers, escaped RBSP,
 *     parameter sets, SEI and filler all included).
 *   - Arrival duration is C_k*8 / R, R = hrd.bit_rate_unscaled.
 *     CBR: arrival intervals are chained back-to-back.
 *     VBR: the arrival start is max(previous final arrival, earliest
 *     arrival) with the earliest bound rebuilt from the buffering
 *     period initial removal delays and the picture timing removal.
 *   - Removal times follow the coded cpb_removal_delay grid
 *     (nu_units_in_tick / time_scale seconds per coded unit); the first
 *     AU of the stream is anchored by the first buffering period
 *     initial_cpb_removal_delay interpreted on the 90 kHz HRD clock.
 *     A new buffering period re-anchors the running removal base at the
 *     keyframe AU's own removal time; the timeline is never reset to
 *     zero.
 *   - Display (DPB output) time is removal plus dpb_output_delay on the
 *     same grid.
 *   - The CPB is swept as an event timeline and checked for underflow at
 *     every AU removal and for overflow at every arrival boundary.
 */
#include "tools/hrd_audit.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <stdint.h>
#include <ctype.h>
#include <math.h>
#include <errno.h>

#define HRD_TIME_TOL 1e-7
#define HRD_CPB_EPS_BITS 1e-6

/* ------------------------------------------------------------------ */
/* Error reporting                                                     */
/* ------------------------------------------------------------------ */

static int hrd_mismatch( int au, const char *fmt, ... )
{
    char msg[768];
    va_list ap;
    va_start( ap, fmt );
    vsnprintf( msg, sizeof(msg), fmt, ap );
    va_end( ap );
    fprintf( stderr, "HRD_MISMATCH au=%d reason=%s\n", au, msg );
    return -1;
}

/* ------------------------------------------------------------------ */
/* File I/O                                                            */
/* ------------------------------------------------------------------ */

static int read_whole_file( const char *path, uint8_t **out_buf, size_t *out_len )
{
    FILE *f = fopen( path, "rb" );
    if( !f )
        return -1;
    size_t cap = 1u << 16;
    size_t len = 0;
    uint8_t *buf = (uint8_t *)malloc( cap );
    if( !buf )
    {
        fclose( f );
        return -2;
    }
    for( ;; )
    {
        if( len == cap )
        {
            size_t ncap = cap * 2;
            uint8_t *nb = (uint8_t *)realloc( buf, ncap );
            if( !nb )
            {
                free( buf );
                fclose( f );
                return -2;
            }
            buf = nb;
            cap = ncap;
        }
        size_t r = fread( buf + len, 1, cap - len, f );
        len += r;
        if( r == 0 )
            break;
    }
    if( ferror( f ) || fclose( f ) != 0 )
    {
        free( buf );
        return -1;
    }
    *out_buf = buf;
    *out_len = len;
    return 0;
}

/* ------------------------------------------------------------------ */
/* Exp-Golomb bit reader over a (unescaped) RBSP buffer                */
/* ------------------------------------------------------------------ */

typedef struct
{
    const uint8_t *data;
    size_t len;
    size_t bitpos;
} br_t;

static int br_bit( br_t *b, uint32_t *bit )
{
    size_t byte = b->bitpos >> 3;
    unsigned sh = 7u - (unsigned)( b->bitpos & 7u );
    if( byte >= b->len )
        return -1;
    *bit = ( b->data[byte] >> sh ) & 1u;
    b->bitpos++;
    return 0;
}

static int br_bits( br_t *b, int n, uint32_t *out )
{
    uint32_t v = 0;
    for( int i = 0; i < n; i++ )
    {
        uint32_t bit;
        if( br_bit( b, &bit ) )
            return -1;
        v = ( v << 1 ) | bit;
    }
    *out = v;
    return 0;
}

static int br_ue( br_t *b, uint64_t *out )
{
    int zeros = 0;
    uint32_t bit;
    for( ;; )
    {
        if( br_bit( b, &bit ) )
            return -1;
        if( bit )
            break;
        zeros++;
        if( zeros > 31 )
            return -1;
    }
    uint64_t suffix = 0;
    if( zeros )
    {
        uint32_t s;
        if( br_bits( b, zeros, &s ) )
            return -1;
        suffix = s;
    }
    *out = ( (uint64_t)1 << zeros ) - 1 + suffix;
    return 0;
}

static int br_se( br_t *b, int64_t *out )
{
    uint64_t v;
    if( br_ue( b, &v ) )
        return -1;
    *out = ( v & 1 ) ? (int64_t)( ( v + 1 ) >> 1 ) : -(int64_t)( v >> 1 );
    return 0;
}

static void skip_scaling_list( br_t *b, int size )
{
    int last = 8, next = 8;
    for( int j = 0; j < size; j++ )
    {
        if( next )
        {
            int64_t delta;
            if( br_se( b, &delta ) )
                return;
            next = ( last + (int)delta + 256 ) & 0xff;
        }
        if( next )
            last = next;
    }
}

/* ------------------------------------------------------------------ */
/* HRD / VUI configuration decoded from SPS                            */
/* ------------------------------------------------------------------ */

typedef struct
{
    int valid;
    int nu;                 /* num_units_in_tick */
    int ts;                 /* time_scale */
    int fixed_frame_rate;
    uint64_t R;             /* bit_rate_unscaled, bits/s */
    uint64_t B;             /* cpb_size_unscaled, bits */
    int cbr_hrd;
    int cpb_cnt;
    int L_icrd;             /* initial_cpb_removal_delay_length */
    int L_cr;               /* cpb_removal_delay_length */
    int L_dpo;              /* dpb_output_delay_length */
    int L_to;               /* time_offset_length */
    int pic_struct_present;
    int num_reorder_frames;
} hrd_cfg_t;

static int parse_vui( br_t *b, hrd_cfg_t *c, char *err, size_t errlen )
{
    uint32_t flag;
    uint64_t u;

    if( br_bit( b, &flag ) ) { snprintf( err, errlen, "vui truncated" ); return -1; }
    if( flag ) /* aspect_ratio_info_present */
    {
        uint32_t idc;
        if( br_bits( b, 8, &idc ) ) { snprintf( err, errlen, "aspect ratio truncated" ); return -1; }
        if( idc == 255 )
        {
            uint32_t w, h;
            if( br_bits( b, 16, &w ) || br_bits( b, 16, &h ) )
            { snprintf( err, errlen, "sar truncated" ); return -1; }
        }
    }
    if( br_bit( b, &flag ) ) {} /* overscan_info_present */
    if( flag && br_bit( b, &flag ) ) {} /* overscan_signal */
    if( br_bit( b, &flag ) ) { snprintf( err, errlen, "vui signal flag" ); return -1; }
    if( flag ) /* video_signal_type_present */
    {
        uint32_t fmt;
        if( br_bits( b, 3, &fmt ) || br_bit( b, &flag ) ) { snprintf( err, errlen, "video signal truncated" ); return -1; }
        uint32_t colour_desc;
        if( br_bit( b, &colour_desc ) ) { snprintf( err, errlen, "colour desc flag" ); return -1; }
        if( colour_desc )
        {
            uint32_t x;
            if( br_bits( b, 8, &x ) || br_bits( b, 8, &x ) || br_bits( b, 8, &x ) )
            { snprintf( err, errlen, "colour description truncated" ); return -1; }
        }
    }
    if( br_bit( b, &flag ) ) { snprintf( err, errlen, "chroma loc flag" ); return -1; }
    if( flag )
    {
        if( br_ue( b, &u ) || br_ue( b, &u ) ) { snprintf( err, errlen, "chroma loc truncated" ); return -1; }
    }

    if( br_bit( b, &flag ) ) { snprintf( err, errlen, "timing flag" ); return -1; }
    if( !flag )
    {
        snprintf( err, errlen, "missing timing_info in VUI" );
        return -1;
    }
    uint32_t nu32, ts32;
    if( br_bits( b, 32, &nu32 ) || br_bits( b, 32, &ts32 ) || br_bit( b, &flag ) )
    { snprintf( err, errlen, "timing_info truncated" ); return -1; }
    c->nu = (int)nu32;
    c->ts = (int)ts32;
    c->fixed_frame_rate = (int)flag;
    if( !c->fixed_frame_rate )
    {
        snprintf( err, errlen, "VFR streams are outside the supported scope" );
        return -1;
    }
    if( c->nu <= 0 || c->ts <= 0 )
    {
        snprintf( err, errlen, "invalid timing_info num_units/time_scale" );
        return -1;
    }

    if( br_bit( b, &flag ) ) { snprintf( err, errlen, "nal hrd flag" ); return -1; }
    if( !flag )
    {
        snprintf( err, errlen, "VUI does not signal NAL HRD parameters" );
        return -1;
    }
    if( br_ue( b, &u ) ) { snprintf( err, errlen, "cpb_cnt truncated" ); return -1; }
    c->cpb_cnt = (int)u + 1;
    if( c->cpb_cnt != 1 )
    {
        snprintf( err, errlen, "only a single CPB is supported (cpb_cnt=%d)", c->cpb_cnt );
        return -1;
    }
    uint32_t br_scale, sz_scale;
    if( br_bits( b, 4, &br_scale ) || br_bits( b, 4, &sz_scale ) )
    { snprintf( err, errlen, "hrd scales truncated" ); return -1; }
    uint64_t br_val_m1, sz_val_m1;
    if( br_ue( b, &br_val_m1 ) || br_ue( b, &sz_val_m1 ) )
    { snprintf( err, errlen, "hrd values truncated" ); return -1; }
    uint32_t cbr;
    if( br_bit( b, &cbr ) ) { snprintf( err, errlen, "cbr flag" ); return -1; }
    c->cbr_hrd = (int)cbr;
    uint32_t l1, lc, ld, lt;
    if( br_bits( b, 5, &l1 ) || br_bits( b, 5, &lc ) ||
        br_bits( b, 5, &ld ) || br_bits( b, 5, &lt ) )
    { snprintf( err, errlen, "hrd delay lengths truncated" ); return -1; }
    c->L_icrd = (int)l1 + 1;
    c->L_cr = (int)lc + 1;
    c->L_dpo = (int)ld + 1;
    c->L_to = (int)lt;
    if( c->L_to != 0 )
    {
        snprintf( err, errlen, "time_offset_length=%d is outside the supported scope", c->L_to );
        return -1;
    }
    c->R = ( br_val_m1 + 1 ) * ( (uint64_t)1 << ( br_scale + 6 ) );
    c->B = ( sz_val_m1 + 1 ) * ( (uint64_t)1 << ( sz_scale + 4 ) );
    if( c->R == 0 || c->B == 0 )
    {
        snprintf( err, errlen, "HRD rate/buffer size decode to zero" );
        return -1;
    }

    uint32_t vcl_hrd;
    if( br_bit( b, &vcl_hrd ) ) { snprintf( err, errlen, "vcl hrd flag" ); return -1; }
    if( vcl_hrd )
    {
        snprintf( err, errlen, "VCL HRD is not supported" );
        return -1;
    }
    uint32_t low_delay;
    if( br_bit( b, &low_delay ) ) { snprintf( err, errlen, "low_delay flag" ); return -1; }
    if( low_delay )
    {
        snprintf( err, errlen, "low_delay_hrd_flag=1 is outside the supported scope" );
        return -1;
    }
    if( br_bit( b, &flag ) ) { snprintf( err, errlen, "pic_struct flag" ); return -1; }
    c->pic_struct_present = (int)flag;
    if( c->pic_struct_present )
    {
        snprintf( err, errlen, "pic_struct timing is disabled in the supported scope" );
        return -1;
    }
    if( br_bit( b, &flag ) ) { snprintf( err, errlen, "bitstream restriction flag" ); return -1; }
    if( flag )
    {
        uint32_t mv;
        if( br_bit( b, &mv ) ) { snprintf( err, errlen, "restriction flag" ); return -1; }
        uint64_t x;
        if( br_ue( b, &x ) || br_ue( b, &x ) || br_ue( b, &x ) || br_ue( b, &x ) )
        { snprintf( err, errlen, "restriction sizes truncated" ); return -1; }
        if( br_ue( b, &u ) ) { snprintf( err, errlen, "num_reorder truncated" ); return -1; }
        c->num_reorder_frames = (int)u;
        if( br_ue( b, &u ) ) { snprintf( err, errlen, "max_dpb truncated" ); return -1; }
    }
    c->valid = 1;
    return 0;
}

static int parse_sps( const uint8_t *rbsp, size_t len, hrd_cfg_t *c, char *err, size_t errlen )
{
    br_t b = { rbsp, len, 0 };
    uint32_t profile;
    if( br_bits( &b, 8, &profile ) ) { snprintf( err, errlen, "SPS truncated" ); return -1; }
    uint32_t constraints, level;
    if( br_bits( &b, 8, &constraints ) || br_bits( &b, 8, &level ) )
    { snprintf( err, errlen, "SPS header truncated" ); return -1; }
    uint64_t sps_id;
    if( br_ue( &b, &sps_id ) ) { snprintf( err, errlen, "SPS id truncated" ); return -1; }

    if( profile == 100 || profile == 110 || profile == 122 || profile == 244 ||
        profile == 44 || profile == 83 || profile == 86 || profile == 118 ||
        profile == 128 || profile == 138 || profile == 139 || profile == 134 || profile == 135 )
    {
        uint64_t chroma;
        if( br_ue( &b, &chroma ) ) { snprintf( err, errlen, "chroma_idc truncated" ); return -1; }
        if( chroma != 1 )
        {
            snprintf( err, errlen, "only 4:2:0 (chroma_format_idc=1) is supported, got %llu",
                      (unsigned long long)chroma );
            return -1;
        }
        uint64_t bd_luma, bd_chroma;
        if( br_ue( &b, &bd_luma ) || br_ue( &b, &bd_chroma ) )
        { snprintf( err, errlen, "bit depth truncated" ); return -1; }
        if( bd_luma != 0 || bd_chroma != 0 )
        {
            snprintf( err, errlen, "only 8-bit streams are supported" );
            return -1;
        }
        uint32_t qp;
        if( br_bit( &b, &qp ) ) { snprintf( err, errlen, "qp bypass flag" ); return -1; }
        uint32_t scaling;
        if( br_bit( &b, &scaling ) ) { snprintf( err, errlen, "scaling flag" ); return -1; }
        if( scaling )
        {
            for( int i = 0; i < 8; i++ )
            {
                uint32_t present;
                if( br_bit( &b, &present ) ) { snprintf( err, errlen, "scaling list flag" ); return -1; }
                if( present )
                    skip_scaling_list( &b, i < 6 ? 16 : 64 );
            }
        }
    }
    else if( profile != 66 && profile != 77 )
    {
        /* Baseline(66) and Main(77) carry no high-profile extension. */
        snprintf( err, errlen, "unsupported SPS profile_idc=%u", profile );
        return -1;
    }

    uint64_t log2fn;
    if( br_ue( &b, &log2fn ) ) { snprintf( err, errlen, "frame_num length truncated" ); return -1; }
    uint64_t poc_type;
    if( br_ue( &b, &poc_type ) ) { snprintf( err, errlen, "poc type truncated" ); return -1; }
    if( poc_type == 0 )
    {
        uint64_t x;
        if( br_ue( &b, &x ) ) { snprintf( err, errlen, "poc lsb length truncated" ); return -1; }
    }
    else if( poc_type == 1 )
    {
        uint32_t f;
        int64_t se;
        uint64_t n;
        if( br_bit( &b, &f ) || br_se( &b, &se ) || br_se( &b, &se ) || br_ue( &b, &n ) )
        { snprintf( err, errlen, "poc type 1 truncated" ); return -1; }
        for( uint64_t i = 0; i < n; i++ )
            if( br_se( &b, &se ) ) { snprintf( err, errlen, "poc offset truncated" ); return -1; }
    }
    else if( poc_type != 2 )
    {
        snprintf( err, errlen, "unsupported pic_order_cnt_type=%llu", (unsigned long long)poc_type );
        return -1;
    }
    uint64_t max_ref;
    if( br_ue( &b, &max_ref ) ) { snprintf( err, errlen, "max ref frames truncated" ); return -1; }
    uint32_t gaps;
    if( br_bit( &b, &gaps ) ) { snprintf( err, errlen, "gaps flag" ); return -1; }
    uint64_t mb_w, mb_h;
    if( br_ue( &b, &mb_w ) || br_ue( &b, &mb_h ) )
    { snprintf( err, errlen, "picture size truncated" ); return -1; }
    uint32_t frame_mbs_only;
    if( br_bit( &b, &frame_mbs_only ) ) { snprintf( err, errlen, "frame_mbs_only flag" ); return -1; }
    if( !frame_mbs_only )
    {
        snprintf( err, errlen, "interlaced streams are outside the supported scope" );
        return -1;
    }
    uint32_t direct;
    if( br_bit( &b, &direct ) ) { snprintf( err, errlen, "direct flag" ); return -1; }
    uint32_t crop;
    if( br_bit( &b, &crop ) ) { snprintf( err, errlen, "crop flag" ); return -1; }
    if( crop )
    {
        uint64_t x;
        if( br_ue( &b, &x ) || br_ue( &b, &x ) || br_ue( &b, &x ) || br_ue( &b, &x ) )
        { snprintf( err, errlen, "crop offsets truncated" ); return -1; }
    }
    uint32_t vui_present;
    if( br_bit( &b, &vui_present ) ) { snprintf( err, errlen, "vui present flag" ); return -1; }
    if( !vui_present )
    {
        snprintf( err, errlen, "SPS has no VUI parameters" );
        return -1;
    }
    return parse_vui( &b, c, err, errlen );
}

/* ------------------------------------------------------------------ */
/* Annex-B NAL splitting and unescaping                                */
/* ------------------------------------------------------------------ */

typedef struct
{
    size_t sc_start;    /* first byte of the start code */
    size_t header;      /* NAL header byte position */
    size_t next_start;  /* start of the next start code (or file length) */
    int sc4;
    uint8_t type;
    uint8_t ref_idc;
    size_t file_bytes;  /* exact on-disk bytes attributed to this NAL */
    uint8_t *rbsp;      /* unescaped RBSP after the NAL header */
    size_t rbsp_len;
} nal_t;

static int unescape_rbsp( const uint8_t *ebsp, size_t ebsp_len, uint8_t **out, size_t *out_len )
{
    uint8_t *rbsp = (uint8_t *)malloc( ebsp_len ? ebsp_len : 1 );
    if( !rbsp )
        return -2;
    size_t n = 0;
    for( size_t i = 0; i < ebsp_len; )
    {
        if( i + 2 < ebsp_len && ebsp[i] == 0 && ebsp[i+1] == 0 && ebsp[i+2] == 3 )
        {
            rbsp[n++] = 0;
            rbsp[n++] = 0;
            i += 3; /* drop emulation_prevention_three_byte */
        }
        else
        {
            rbsp[n++] = ebsp[i++];
        }
    }
    *out = rbsp;
    *out_len = n;
    return 0;
}

typedef struct
{
    size_t start;
    size_t header;
    int sc4;
} sc_t;

static int split_nals( const uint8_t *buf, size_t len, nal_t **out_nals, size_t *out_count )
{
    sc_t *sc = NULL;
    size_t nsc = 0, cap = 0;
    for( size_t i = 0; i + 2 < len; i++ )
    {
        if( buf[i] == 0 && buf[i+1] == 0 && buf[i+2] == 1 )
        {
            int sc4 = ( i > 0 && buf[i-1] == 0 );
            size_t start = sc4 ? i - 1 : i;
            size_t header = i + 3;
            if( nsc == cap )
            {
                cap = cap ? cap * 2 : 64;
                sc_t *ns = (sc_t *)realloc( sc, cap * sizeof(sc_t) );
                if( !ns ) { free( sc ); return -2; }
                sc = ns;
            }
            sc[nsc].start = start;
            sc[nsc].header = header;
            sc[nsc].sc4 = sc4;
            nsc++;
            i += 2; /* skip the matched 00 00 01 */
        }
    }
    if( nsc == 0 )
    {
        free( sc );
        *out_nals = NULL;
        *out_count = 0;
        return 0;
    }
    nal_t *nals = (nal_t *)calloc( nsc, sizeof(nal_t) );
    if( !nals ) { free( sc ); return -2; }
    for( size_t j = 0; j < nsc; j++ )
    {
        size_t end = ( j + 1 < nsc ) ? sc[j+1].start : len;
        nal_t *n = &nals[j];
        n->sc_start = sc[j].start;
        n->header = sc[j].header;
        n->next_start = end;
        n->sc4 = sc[j].sc4;
        n->file_bytes = end - sc[j].start;
        if( sc[j].header >= len )
        {
            free( nals ); free( sc );
            return -1;
        }
        uint8_t hdr = buf[sc[j].header];
        n->type = hdr & 0x1f;
        n->ref_idc = ( hdr >> 5 ) & 3;
        const uint8_t *ebsp = buf + sc[j].header + 1;
        size_t ebsp_len = ( sc[j].header + 1 <= end ) ? end - ( sc[j].header + 1 ) : 0;
        int rc = unescape_rbsp( ebsp, ebsp_len, &n->rbsp, &n->rbsp_len );
        if( rc )
        {
            for( size_t k = 0; k < j; k++ ) free( nals[k].rbsp );
            free( nals ); free( sc );
            return rc;
        }
    }
    free( sc );
    *out_nals = nals;
    *out_count = nsc;
    return 0;
}

static void free_nals( nal_t *nals, size_t n )
{
    for( size_t i = 0; i < n; i++ )
        free( nals[i].rbsp );
    free( nals );
}

/* ------------------------------------------------------------------ */
/* Access units                                                        */
/* ------------------------------------------------------------------ */

typedef struct
{
    size_t first_nal;   /* index into the global nal array */
    size_t nnal;
    size_t bytes;       /* sum of exact on-disk NAL bytes */
    int has_aud;
    int have_bp;
    uint64_t bp_icrd;
    uint64_t bp_off;
    int have_pt;
    uint32_t pt_cr;
    uint32_t pt_dpo;
    int have_slice;
    int slice_type;     /* normalized 0=P 1=B 2=I */
} au_t;

typedef struct
{
    au_t *au;
    size_t n, cap;
} au_list_t;

static int au_push( au_list_t *l, au_t **out )
{
    if( l->n == l->cap )
    {
        size_t nc = l->cap ? l->cap * 2 : 64;
        au_t *na = (au_t *)realloc( l->au, nc * sizeof(au_t) );
        if( !na )
            return -2;
        l->au = na;
        l->cap = nc;
    }
    au_t *a = &l->au[l->n++];
    memset( a, 0, sizeof(*a) );
    *out = a;
    return 0;
}

/* Parse one SEI message body for buffering period / picture timing. */
static int parse_bp_body( const uint8_t *body, size_t blen, const hrd_cfg_t *c,
                          au_t *a, char *err, size_t errlen )
{
    br_t b = { body, blen, 0 };
    uint64_t sps_id;
    uint32_t icrd32, off32;
    if( br_ue( &b, &sps_id ) ) { snprintf( err, errlen, "buffering_period sps_id truncated" ); return -1; }
    if( br_bits( &b, c->L_icrd, &icrd32 ) || br_bits( &b, c->L_icrd, &off32 ) )
    { snprintf( err, errlen, "buffering_period delay fields truncated" ); return -1; }
    a->have_bp = 1;
    a->bp_icrd = icrd32;
    a->bp_off = off32;
    return 0;
}

static int parse_pt_body( const uint8_t *body, size_t blen, const hrd_cfg_t *c,
                          au_t *a, char *err, size_t errlen )
{
    br_t b = { body, blen, 0 };
    uint32_t cr, dpo;
    if( br_bits( &b, c->L_cr, &cr ) || br_bits( &b, c->L_dpo, &dpo ) )
    { snprintf( err, errlen, "pic_timing delay fields truncated" ); return -1; }
    a->have_pt = 1;
    a->pt_cr = cr;
    a->pt_dpo = dpo;
    return 0;
}

/* Walk the SEI RBSP (after the NAL header) and dispatch messages. */
static int process_sei( const nal_t *n, const hrd_cfg_t *cfg, au_t *a,
                        unsigned *bp_count, char *err, size_t errlen )
{
    const uint8_t *d = n->rbsp;
    size_t len = n->rbsp_len;
    size_t off = 0;
    while( off < len )
    {
        uint64_t ptype = 0;
        for( ;; )
        {
            if( off >= len ) { snprintf( err, errlen, "SEI payload_type truncated" ); return -1; }
            uint8_t x = d[off++];
            if( x != 0xff ) { ptype += x; break; }
            ptype += 255;
            if( ptype > 0x10000 ) { snprintf( err, errlen, "SEI payload_type too large" ); return -1; }
        }
        uint64_t psize = 0;
        for( ;; )
        {
            if( off >= len ) { snprintf( err, errlen, "SEI payload_size truncated" ); return -1; }
            uint8_t x = d[off++];
            if( x != 0xff ) { psize += x; break; }
            psize += 255;
        }
        if( psize > len - off )
        {
            snprintf( err, errlen, "SEI payload size %llu exceeds NAL (%zu bytes left)",
                      (unsigned long long)psize, len - off );
            return -1;
        }
        const uint8_t *body = d + off;
        size_t blen = (size_t)psize;
        off += blen;
        if( ptype == 0 )
        {
            if( !cfg->valid )
            {
                snprintf( err, errlen, "buffering_period SEI precedes any valid SPS/VUI HRD" );
                return -1;
            }
            if( parse_bp_body( body, blen, cfg, a, err, errlen ) )
                return -1;
            ( *bp_count )++;
        }
        else if( ptype == 1 )
        {
            if( !cfg->valid )
            {
                snprintf( err, errlen, "pic_timing SEI precedes any valid SPS/VUI HRD" );
                return -1;
            }
            if( parse_pt_body( body, blen, cfg, a, err, errlen ) )
                return -1;
        }
        /* Stop at the RBSP trailing byte; otherwise another message follows. */
        if( off < len && d[off] == 0x80 )
            break;
    }
    return 0;
}

static int parse_slice_type( const nal_t *n, au_t *a, char *err, size_t errlen )
{
    br_t b = { n->rbsp, n->rbsp_len, 0 };
    uint64_t first_mb, st;
    if( br_ue( &b, &first_mb ) || br_ue( &b, &st ) )
    { snprintf( err, errlen, "slice header truncated" ); return -1; }
    /* slice_type: 0 P, 1 B, 2 I, 3 SP, 4 SI; >=5 are the all-slice variants */
    int t = (int)( st % 5 );
    if( t > 2 )
    {
        snprintf( err, errlen, "unsupported slice_type=%llu", (unsigned long long)st );
        return -1;
    }
    a->have_slice = 1;
    a->slice_type = t;
    return 0;
}

/* ------------------------------------------------------------------ */
/* Trace file                                                          */
/* ------------------------------------------------------------------ */

typedef struct
{
    long long seq;
    long long pts;
    long long dts;
    double t[4];
} trace_row_t;

typedef struct
{
    trace_row_t *row;
    size_t n, cap;
    uint8_t *text;
} trace_t;

static int strict_int( const char *s, long long *out )
{
    if( !s || !*s )
        return -1;
    char *end = NULL;
    errno = 0;
    long long v = strtoll( s, &end, 10 );
    if( errno == ERANGE || end == s || *end != '\0' )
        return -1;
    *out = v;
    return 0;
}

static int strict_double( const char *s, double *out )
{
    if( !s || !*s )
        return -1;
    const char *p = s;
    if( *p == '+' || *p == '-' )
        p++;
    int digits = 0;
    while( isdigit( (unsigned char)*p ) ) { digits++; p++; }
    if( *p == '.' )
    {
        p++;
        while( isdigit( (unsigned char)*p ) ) { digits++; p++; }
    }
    if( digits == 0 )
        return -1;
    if( *p == 'e' || *p == 'E' )
    {
        p++;
        if( *p == '+' || *p == '-' )
            p++;
        int ed = 0;
        while( isdigit( (unsigned char)*p ) ) { ed++; p++; }
        if( ed == 0 )
            return -1;
    }
    if( *p != '\0' )
        return -1;
    errno = 0;
    double v = strtod( s, NULL );
    if( errno == ERANGE || !isfinite( v ) )
        return -1;
    *out = v;
    return 0;
}

static int parse_trace( const char *path, trace_t *tr, int *io_error )
{
    uint8_t *buf;
    size_t len;
    int rc = read_whole_file( path, &buf, &len );
    if( rc )
    {
        fprintf( stderr, "hrd_audit: cannot read trace file '%s': %s\n", path, strerror( errno ) );
        *io_error = 1;
        return -1;
    }
    tr->text = buf;
    /* NUL-terminate for safe token parsing. */
    uint8_t *text = (uint8_t *)malloc( len + 1 );
    if( !text )
    {
        free( buf );
        *io_error = 1;
        return -1;
    }
    memcpy( text, buf, len );
    text[len] = 0;
    free( buf );
    tr->text = text;

    size_t line_start = 0;
    size_t line_no = 0;
    for( size_t i = 0; i <= len; i++ )
    {
        if( i < len && text[i] != '\n' )
            continue;
        /* Line spans [line_start, i); strip a trailing CR. */
        size_t end = i;
        if( end > line_start && text[end-1] == '\r' )
            end--;
        if( end > line_start )
        {
            line_no++;
            char *line = (char *)( text + line_start );
            char saved = (char)text[end];
            text[end] = '\0';
            /* Tokenize on spaces/tabs. */
            char *tok[8];
            int ntok = 0;
            char *p = line;
            while( p < (char *)text + end )
            {
                while( p < (char *)text + end && ( *p == ' ' || *p == '\t' ) )
                    p++;
                if( p >= (char *)text + end )
                    break;
                if( ntok >= 8 )
                    break;
                tok[ntok++] = p;
                while( p < (char *)text + end && *p != ' ' && *p != '\t' )
                    p++;
                if( p < (char *)text + end )
                {
                    *p = '\0';
                    p++;
                }
            }
            if( ntok != 7 )
            {
                text[end] = (uint8_t)saved;
                fprintf( stderr, "HRD_MISMATCH au=%zu reason=trace line %zu has %d fields (expected 7)\n",
                         line_no - 1, line_no, ntok );
                return -1;
            }
            trace_row_t *r;
            if( tr->n == tr->cap )
            {
                size_t nc = tr->cap ? tr->cap * 2 : 128;
                trace_row_t *nr = (trace_row_t *)realloc( tr->row, nc * sizeof(*nr) );
                if( !nr ) { text[end] = (uint8_t)saved; *io_error = 1; return -1; }
                tr->row = nr;
                tr->cap = nc;
            }
            r = &tr->row[tr->n++];
            if( strict_int( tok[0], &r->seq ) || strict_int( tok[1], &r->pts ) ||
                strict_int( tok[2], &r->dts ) ||
                strict_double( tok[3], &r->t[0] ) || strict_double( tok[4], &r->t[1] ) ||
                strict_double( tok[5], &r->t[2] ) || strict_double( tok[6], &r->t[3] ) )
            {
                text[end] = (uint8_t)saved;
                fprintf( stderr, "HRD_MISMATCH au=%zu reason=trace line %zu contains an illegal number\n",
                         line_no - 1, line_no );
                return -1;
            }
            text[end] = (uint8_t)saved;
        }
        else if( i < len )
        {
            /* An empty chunk terminated by a newline is a blank line; the
             * empty chunk at EOF after a final newline is normal. */
            fprintf( stderr, "HRD_MISMATCH au=%zu reason=trace contains a blank line\n", tr->n );
            return -1;
        }
        line_start = i + 1;
        if( i == len )
            break;
    }
    return 0;
}

static void trace_free( trace_t *tr )
{
    free( tr->row );
    free( tr->text );
    memset( tr, 0, sizeof(*tr) );
}

/* ------------------------------------------------------------------ */
/* PTS ordering helper                                                 */
/* ------------------------------------------------------------------ */

typedef struct
{
    long long pts;
    size_t idx;
} pts_rank_t;

static int pts_cmp( const void *a, const void *b )
{
    const pts_rank_t *pa = (const pts_rank_t *)a;
    const pts_rank_t *pb = (const pts_rank_t *)b;
    if( pa->pts < pb->pts ) return -1;
    if( pa->pts > pb->pts ) return 1;
    return ( pa->idx > pb->idx ) - ( pa->idx < pb->idx );
}

/* ------------------------------------------------------------------ */
/* Main audit                                                          */
/* ------------------------------------------------------------------ */

int x264_hrd_audit_files( const char *annexb_path, const char *trace_path,
                          struct x264_hrd_audit_result *result )
{
    if( !result || !annexb_path || !trace_path )
        return -2;
    memset( result, 0, sizeof(*result) );

    uint8_t *stream = NULL;
    size_t stream_len = 0;
    int rc = read_whole_file( annexb_path, &stream, &stream_len );
    if( rc )
    {
        fprintf( stderr, "hrd_audit: cannot read Annex-B file '%s': %s\n",
                 annexb_path, strerror( errno ) );
        return -2;
    }

    trace_t tr;
    memset( &tr, 0, sizeof(tr) );
    int io_error = 0;
    if( parse_trace( trace_path, &tr, &io_error ) )
    {
        free( stream );
        trace_free( &tr );
        return io_error ? -2 : -1;
    }

    nal_t *nals = NULL;
    size_t nnal = 0;
    int src = split_nals( stream, stream_len, &nals, &nnal );
    free( stream );
    if( src == -2 )
    {
        trace_free( &tr );
        fprintf( stderr, "hrd_audit: out of memory while splitting Annex-B\n" );
        return -2;
    }
    if( src == -1 )
    {
        trace_free( &tr );
        return hrd_mismatch( 0, "Annex-B stream is truncated or has a corrupt start code" );
    }
    if( nnal == 0 )
    {
        trace_free( &tr );
        free_nals( nals, 0 );
        return hrd_mismatch( 0, "no Annex-B NAL units found" );
    }

    au_list_t aus;
    memset( &aus, 0, sizeof(aus) );
    unsigned filler_nals = 0;
    for( size_t i = 0; i < nnal; i++ )
    {
        nal_t *n = &nals[i];
        if( n->type == 12 )
            filler_nals++;
        au_t *cur = NULL;
        if( n->type == 9 )
        {
            if( aus.n == 0 || aus.au[aus.n-1].has_aud )
            {
                if( au_push( &aus, &cur ) )
                {
                    free_nals( nals, nnal ); trace_free( &tr );
                    fprintf( stderr, "hrd_audit: out of memory\n" );
                    return -2;
                }
            }
            cur = &aus.au[aus.n-1];
            cur->has_aud = 1;
        }
        else
        {
            if( aus.n == 0 )
            {
                if( au_push( &aus, &cur ) )
                {
                    free_nals( nals, nnal ); trace_free( &tr );
                    fprintf( stderr, "hrd_audit: out of memory\n" );
                    return -2;
                }
            }
            cur = &aus.au[aus.n-1];
        }
        cur->bytes += n->file_bytes;
        /* NAL membership is implicit via the global order; processing uses
         * the global array ranges below, so only byte totals are stored. */
        (void)cur;
    }

    hrd_cfg_t cfg;
    memset( &cfg, 0, sizeof(cfg) );
    unsigned bp_count = 0;
    int parse_failed = 0;
    int fail_au = 0;
    char reason[512] = {0};

    /* The grouping loop produced one AU per AUD boundary (a fresh AU is
     * opened by every AUD that follows an AU already carrying an AUD).
     * Re-walk the NALs with the same boundary rule and parse the syntax
     * belonging to each AU. */
    size_t au_idx = 0;
    au_t *au = &aus.au[0];
    int au_aud_seen = 0;
    for( size_t i = 0; i < nnal; i++ )
    {
        nal_t *n = &nals[i];
        if( n->type == 9 )
        {
            if( au_aud_seen )
            {
                au_idx++;
                au = &aus.au[au_idx];
            }
            au_aud_seen = 1;
        }
        if( n->type == 7 )
        {
            hrd_cfg_t local;
            memset( &local, 0, sizeof(local) );
            char err[256] = {0};
            if( parse_sps( n->rbsp, n->rbsp_len, &local, err, sizeof(err) ) )
            {
                parse_failed = 1; fail_au = (int)au_idx;
                snprintf( reason, sizeof(reason), "SPS/VUI parse failed: %s", err );
                break;
            }
            if( cfg.valid )
            {
                if( cfg.nu != local.nu || cfg.ts != local.ts ||
                    cfg.R != local.R || cfg.B != local.B ||
                    cfg.cbr_hrd != local.cbr_hrd || cfg.cpb_cnt != local.cpb_cnt ||
                    cfg.L_icrd != local.L_icrd || cfg.L_cr != local.L_cr ||
                    cfg.L_dpo != local.L_dpo )
                {
                    parse_failed = 1; fail_au = (int)au_idx;
                    snprintf( reason, sizeof(reason), "repeated SPS carries inconsistent HRD parameters" );
                    break;
                }
            }
            else
            {
                cfg = local;
            }
        }
        else if( n->type == 6 )
        {
            if( process_sei( n, &cfg, au, &bp_count, reason, sizeof(reason) ) )
            {
                parse_failed = 1; fail_au = (int)au_idx;
                break;
            }
        }
        else if( n->type == 1 || n->type == 5 )
        {
            if( !au->have_slice )
            {
                char err[256] = {0};
                if( parse_slice_type( n, au, err, sizeof(err) ) )
                {
                    parse_failed = 1; fail_au = (int)au_idx;
                    snprintf( reason, sizeof(reason), "%s", err );
                    break;
                }
            }
        }
    }

    if( parse_failed )
    {
        free_nals( nals, nnal );
        free( aus.au );
        trace_free( &tr );
        return hrd_mismatch( fail_au, "%s", reason );
    }
    if( !cfg.valid )
    {
        free_nals( nals, nnal );
        free( aus.au );
        trace_free( &tr );
        return hrd_mismatch( 0, "stream contains no SPS with VUI NAL HRD parameters" );
    }

    size_t nau = aus.n;
    if( tr.n != nau )
    {
        size_t tn = tr.n;
        size_t au_for_err = tn < nau ? tn : nau;
        int rc = hrd_mismatch( (int)au_for_err,
            "trace has %zu rows but stream has %zu access units", tn, nau );
        free_nals( nals, nnal );
        free( aus.au );
        trace_free( &tr );
        return rc;
    }

    /* Trace sequence column must follow AU/line order. */
    for( size_t k = 0; k < nau; k++ )
    {
        if( tr.row[k].seq != (long long)k )
        {
            long long seqv = tr.row[k].seq;
            int rc = hrd_mismatch( (int)k, "trace output sequence column is %lld but row index is %zu",
                                   seqv, k );
            free_nals( nals, nnal ); free( aus.au ); trace_free( &tr );
            return rc;
        }
    }

    /* Every AU needs a picture timing SEI. */
    for( size_t k = 0; k < nau; k++ )
    {
        au_t *a = &aus.au[k];
        if( !a->have_pt )
        {
            free_nals( nals, nnal ); free( aus.au ); trace_free( &tr );
            return hrd_mismatch( (int)k, "missing picture_timing SEI for access unit" );
        }
    }
    /* Every IDR AU (one containing a type-5 NAL) and the first AU must
     * carry a buffering period SEI. */
    {
        size_t bp_au_idx = 0;
        int aud_seen = 0;
        for( size_t i = 0; i < nnal; i++ )
        {
            nal_t *n = &nals[i];
            if( n->type == 9 )
            {
                if( aud_seen ) bp_au_idx++;
                aud_seen = 1;
            }
            if( n->type == 5 && !aus.au[bp_au_idx].have_bp )
            {
                free_nals( nals, nnal ); free( aus.au ); trace_free( &tr );
                return hrd_mismatch( (int)bp_au_idx, "IDR access unit is missing its buffering_period SEI" );
            }
        }
    }
    if( !aus.au[0].have_bp )
    {
        free_nals( nals, nnal ); free( aus.au ); trace_free( &tr );
        return hrd_mismatch( 0, "first access unit is missing its buffering_period SEI" );
    }

    /* ---------------- clock reconstruction ---------------- */
    double *t_init = (double *)malloc( nau * sizeof(double) );
    double *t_final = (double *)malloc( nau * sizeof(double) );
    double *t_rem = (double *)malloc( nau * sizeof(double) );
    double *t_dpb = (double *)malloc( nau * sizeof(double) );
    if( !t_init || !t_final || !t_rem || !t_dpb )
    {
        free( t_init ); free( t_final ); free( t_rem ); free( t_dpb );
        free_nals( nals, nnal ); free( aus.au ); trace_free( &tr );
        fprintf( stderr, "hrd_audit: out of memory\n" );
        return -2;
    }

    double base_rem = 0.0;
    double cur_icrd = 0.0, cur_off = 0.0;
    for( size_t k = 0; k < nau; k++ )
    {
        au_t *a = &aus.au[k];
        if( k == 0 )
        {
            t_rem[k] = (double)a->bp_icrd / 90000.0;
            base_rem = t_rem[k];
            cur_icrd = (double)a->bp_icrd;
            cur_off = (double)a->bp_off;
        }
        else
        {
            /* Match the producer's left-to-right grid arithmetic. */
            t_rem[k] = base_rem + (double)a->pt_cr * (double)cfg.nu / (double)cfg.ts;
            if( a->have_bp )
            {
                /* New buffering period re-anchors the running clock; the
                 * timeline continues instead of resetting to zero. */
                base_rem = t_rem[k];
                cur_icrd = (double)a->bp_icrd;
                cur_off = (double)a->bp_off;
            }
        }
        t_dpb[k] = (double)a->pt_dpo * (double)cfg.nu / (double)cfg.ts + t_rem[k];

        double cost_bits = (double)a->bytes * 8.0;
        if( k == 0 )
        {
            t_init[k] = 0.0;
        }
        else
        {
            int bp_here = a->have_bp;
            if( cfg.cbr_hrd )
            {
                /* CBR: continuous arrival, each AU starts where the previous
                 * one finished. */
                t_init[k] = t_final[k-1];
            }
            else
            {
                /* VBR: earliest arrival bound from the current BP delays. */
                double earliest = t_rem[k] - cur_icrd / 90000.0;
                if( !bp_here )
                    earliest -= cur_off / 90000.0;
                t_init[k] = t_final[k-1] > earliest ? t_final[k-1] : earliest;
            }
        }
        t_final[k] = t_init[k] + cost_bits / (double)cfg.R;
    }

    /* ---------------- compare the four trace times ---------------- */
    static const char *field_name[4] =
        { "cpb_initial_arrival_time", "cpb_final_arrival_time",
          "cpb_removal_time", "dpb_output_time" };
    for( size_t k = 0; k < nau; k++ )
    {
        double recon[4] = { t_init[k], t_final[k], t_rem[k], t_dpb[k] };
        for( int j = 0; j < 4; j++ )
        {
            double delta = tr.row[k].t[j] - recon[j];
            if( fabs( delta ) > HRD_TIME_TOL )
            {
                int rc = hrd_mismatch( (int)k,
                    "%s mismatch: trace=%.17g reconstructed=%.17g delta=%.9g (tol=%.0e)",
                    field_name[j], tr.row[k].t[j], recon[j], delta, HRD_TIME_TOL );
                free( t_init ); free( t_final ); free( t_rem ); free( t_dpb );
                free_nals( nals, nnal ); free( aus.au ); trace_free( &tr );
                return rc;
            }
        }
    }

    /* ---------------- PTS/DTS display-order checks ---------------- */
    for( size_t k = 1; k < nau; k++ )
    {
        if( tr.row[k].dts <= tr.row[k-1].dts )
        {
            int rc = hrd_mismatch( (int)k, "DTS is not strictly increasing in AU order" );
            free( t_init ); free( t_final ); free( t_rem ); free( t_dpb );
            free_nals( nals, nnal ); free( aus.au ); trace_free( &tr );
            return rc;
        }
    }

    pts_rank_t *rank = (pts_rank_t *)malloc( nau * sizeof(pts_rank_t) );
    if( !rank )
    {
        free( t_init ); free( t_final ); free( t_rem ); free( t_dpb );
        free_nals( nals, nnal ); free( aus.au ); trace_free( &tr );
        fprintf( stderr, "hrd_audit: out of memory\n" );
        return -2;
    }
    for( size_t k = 0; k < nau; k++ )
    {
        rank[k].pts = tr.row[k].pts;
        rank[k].idx = k;
    }
    qsort( rank, nau, sizeof(pts_rank_t), pts_cmp );
    for( size_t i = 1; i < nau; i++ )
    {
        if( rank[i].pts == rank[i-1].pts )
        {
            int au = (int)rank[i].idx;
            long long ptsv = rank[i].pts;
            int rc = hrd_mismatch( au, "duplicate PTS %lld", ptsv );
            free( rank );
            free( t_init ); free( t_final ); free( t_rem ); free( t_dpb );
            free_nals( nals, nnal ); free( aus.au ); trace_free( &tr );
            return rc;
        }
    }

    /* The display clock rebuilt from HRD must be affine in the trace PTS
     * on the fixed rational frame grid (2 HRD ticks per progressive frame,
     * matching num_units_in_tick/time_scale signalling). */
    double frame_period = 2.0 * (double)cfg.nu / (double)cfg.ts;
    double residual0 = t_dpb[rank[0].idx] - (double)rank[0].pts * frame_period;
    unsigned reordered = 0;
    int has_b_slice = 0;
    for( size_t i = 0; i < nau; i++ )
    {
        size_t k = rank[i].idx;
        double residual = t_dpb[k] - (double)tr.row[k].pts * frame_period;
        if( fabs( residual - residual0 ) > HRD_TIME_TOL )
        {
            int rc = hrd_mismatch( (int)k,
                "PTS/display-clock inconsistency: dpb=%.17g pts=%lld grid=%.17g residual=%.9g",
                t_dpb[k], tr.row[k].pts, frame_period, residual );
            free( rank );
            free( t_init ); free( t_final ); free( t_rem ); free( t_dpb );
            free_nals( nals, nnal ); free( aus.au ); trace_free( &tr );
            return rc;
        }
        if( rank[i].idx != i )
            reordered++;
        if( aus.au[k].have_slice && aus.au[k].slice_type == 1 )
            has_b_slice = 1;
    }
    if( has_b_slice && reordered == 0 )
    {
        int rc = hrd_mismatch( 0, "B slices present but PTS order shows no reordering" );
        free( rank );
        free( t_init ); free( t_final ); free( t_rem ); free( t_dpb );
        free_nals( nals, nnal ); free( aus.au ); trace_free( &tr );
        return rc;
    }
    free( rank );

    /* ---------------- CPB event sweep ---------------- */
    typedef struct
    {
        double t;
        int kind; /* 0 arrival start, 1 arrival end, 2 removal */
        size_t au;
    } event_t;
    event_t *ev = (event_t *)malloc( 3 * nau * sizeof(event_t) );
    if( !ev )
    {
        free( t_init ); free( t_final ); free( t_rem ); free( t_dpb );
        free_nals( nals, nnal ); free( aus.au ); trace_free( &tr );
        fprintf( stderr, "hrd_audit: out of memory\n" );
        return -2;
    }
    size_t nev = 0;
    for( size_t k = 0; k < nau; k++ )
    {
        ev[nev++] = (event_t){ t_init[k], 0, k };
        ev[nev++] = (event_t){ t_final[k], 1, k };
        ev[nev++] = (event_t){ t_rem[k], 2, k };
    }
    /* Sort by time, then kind (arrival start/end before removal at ties). */
    for( size_t i = 1; i < nev; i++ )
    {
        event_t e = ev[i];
        size_t j = i;
        while( j > 0 && ( ev[j-1].t > e.t ||
               ( ev[j-1].t == e.t && ev[j-1].kind > e.kind ) ) )
        {
            ev[j] = ev[j-1];
            j--;
        }
        ev[j] = e;
    }

    double fullness = 0.0;
    double t_prev = 0.0;
    int active_arrivals = 0;
    int cpb_failed = 0;
    int cpb_au = 0;
    char cpb_reason[256] = {0};
    for( size_t i = 0; i < nev && !cpb_failed; i++ )
    {
        event_t *e = &ev[i];
        if( e->t > t_prev )
            fullness += (double)active_arrivals * (double)cfg.R * ( e->t - t_prev );
        t_prev = e->t;
        double cost_bits = (double)aus.au[e->au].bytes * 8.0;
        if( e->kind == 0 )
        {
            active_arrivals++;
        }
        else if( e->kind == 1 )
        {
            if( active_arrivals > 0 )
                active_arrivals--;
        }
        else
        {
            /* Removal boundary: the AU being removed must be fully present. */
            if( fullness + HRD_CPB_EPS_BITS < cost_bits )
            {
                cpb_failed = 1; cpb_au = (int)e->au;
                snprintf( cpb_reason, sizeof(cpb_reason),
                          "CPB underflow at AU removal: fullness=%.3f bits < AU cost=%.0f bits",
                          fullness, cost_bits );
                break;
            }
            fullness -= cost_bits;
            if( fullness < -HRD_CPB_EPS_BITS )
            {
                cpb_failed = 1; cpb_au = (int)e->au;
                snprintf( cpb_reason, sizeof(cpb_reason),
                          "CPB underflow after AU removal: fullness=%.3f bits", fullness );
                break;
            }
        }
        if( fullness > (double)cfg.B + HRD_CPB_EPS_BITS )
        {
            cpb_failed = 1; cpb_au = (int)e->au;
            snprintf( cpb_reason, sizeof(cpb_reason),
                      "CPB overflow at arrival boundary: fullness=%.1f bits exceeds capacity=%.0f bits",
                      fullness, (double)cfg.B );
            break;
        }
    }
    free( ev );
    free( t_init ); free( t_final ); free( t_rem ); free( t_dpb );
    free_nals( nals, nnal );
    free( aus.au );
    trace_free( &tr );
    if( cpb_failed )
        return hrd_mismatch( cpb_au, "%s", cpb_reason );

    /* ---------------- success ---------------- */
    result->access_units = (unsigned)nau;
    result->buffering_periods = bp_count;
    result->filler_nals = filler_nals;
    result->reordered = (unsigned)reordered;
    return 0;
}
