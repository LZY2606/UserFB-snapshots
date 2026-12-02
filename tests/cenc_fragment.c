/*
 * tests/cenc_fragment.c
 *
 * Independent validation for the CENC passthrough implementation in
 * core/cenc.{h,c}.  This file is linked with task_support/driver.c (which
 * provides main()) and registers four groups of real assertions through
 * task_cases / task_case_count and TASK_CHECK.  It deliberately contains no
 * main() of its own.
 *
 * The tests build two-track fragmented MP4 files (video avc1/encv and
 * audio mp4a/enca, distinct KIDs, recognisable ciphertext) covering
 * multi-run tracks, whole-sample and subsample records, tail and sparse
 * fragments, repeated flushes, caller-owned auxiliary arrays, description
 * switching and half-finished destruction.  The emitted boxes and addresses
 * are parsed back from the output bytes with an independent small parser
 * and every record, timestamp, flag, saio target and trun target is checked
 * against the original inputs.
 */

#include "task_support/check.h"
#include "core/cenc.h"

#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>

/* ================================================================== */
/* Small helpers                                                       */
/* ================================================================== */

#define CFC_CC( a, b, c, d ) \
    ( (uint32_t)(uint8_t)(a) << 24 | (uint32_t)(uint8_t)(b) << 16 \
    | (uint32_t)(uint8_t)(c) << 8 | (uint32_t)(uint8_t)(d) )

static uint32_t cfc_be32( const uint8_t *p )
{
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

static uint64_t cfc_be64( const uint8_t *p )
{
    return (uint64_t)cfc_be32( p ) << 32 | cfc_be32( p + 4 );
}

static uint32_t cfc_fourcc( const uint8_t *p )
{
    return cfc_be32( p );
}

static uint8_t *cfc_read_file( const char *path, size_t *out_n )
{
    FILE *fp = fopen( path, "rb" );
    if( !fp )
        return NULL;
    if( fseek( fp, 0, SEEK_END ) != 0 )
    {
        fclose( fp );
        return NULL;
    }
    long sz = ftell( fp );
    if( sz < 0 )
    {
        fclose( fp );
        return NULL;
    }
    rewind( fp );
    size_t n = (size_t)sz;
    uint8_t *b = (uint8_t *)malloc( n ? n : 1 );
    if( !b )
    {
        fclose( fp );
        return NULL;
    }
    if( fread( b, 1, n, fp ) != n )
    {
        free( b );
        fclose( fp );
        return NULL;
    }
    fclose( fp );
    *out_n = n;
    return b;
}

static int cfc_memmem( const uint8_t *hay, size_t hn, const uint8_t *needle, size_t nn )
{
    if( nn == 0 || nn > hn )
        return 0;
    for( size_t i = 0; i + nn <= hn; ++i )
        if( memcmp( hay + i, needle, nn ) == 0 )
            return 1;
    return 0;
}

/* ================================================================== */
/* Independent minimal ISO-BMFF parser                                 */
/* ================================================================== */

typedef struct
{
    uint64_t off;
    uint64_t size;
    uint32_t type;
    uint64_t header;
} cfc_box_t;

typedef struct
{
    uint32_t track_id;
    uint32_t index;          /* 1-based sample description index */
    uint32_t type;           /* fourcc as written (avc1/encv/mp4a/enca/...) */
    uint64_t off, size;
    int      has_sinf;
    uint32_t frma;
    uint32_t schm_type;
    uint32_t schm_version;
    int      has_tenc;
    uint8_t  protect_byte;
    uint8_t  iv_size;
    uint8_t  kid[16];
    int      has_avcc;
    int      has_esds;
} cfc_entry_t;

typedef struct
{
    uint32_t track_id;
    uint32_t def_desc;
    uint32_t def_dur;
    uint32_t def_size;
    uint32_t def_flags;
} cfc_trex_t;

typedef struct
{
    uint8_t  iv[8];
    uint16_t sub_count;
    uint16_t *clear;
    uint32_t *enc;
} cfc_senc_rec_t;

typedef struct
{
    uint8_t   version;
    uint32_t  flags;
    uint32_t  count;
    uint64_t  off;
    int       has_data_offset;
    int32_t   data_offset;
    int       has_first_flags;
    uint32_t  first_flags;
    uint32_t *dur;
    uint32_t *size;
    uint32_t *flags_row;
    int32_t  *cto;
} cfc_trun_t;

typedef struct
{
    uint32_t track_id;
    uint32_t tfhd_flags;
    uint32_t desc_index;
    int      desc_present;
    uint64_t base_offset;
    int      base_present;
    int      default_base_is_moof;
    uint32_t def_dur, def_size, def_flags;
    int      has_def_dur, has_def_size, has_def_flags;
    int      has_tfdt;
    uint8_t  tfdt_version;
    uint64_t tfdt;
    cfc_trun_t *runs;
    size_t      run_count;
    int         has_senc;
    uint32_t    senc_flags;
    uint32_t    senc_count;
    uint64_t    senc_off;
    cfc_senc_rec_t *recs;
    size_t          rec_count;
    int             has_saiz;
    uint8_t         saiz_default;    /* default_sample_info_size; 0 => per-sample array */
    int             saiz_uniform;    /* true when saiz_default != 0 */
    uint32_t        saiz_count;
    uint8_t        *saiz_sizes;
    int             has_saio;
    uint8_t         saio_version;
    uint32_t        saio_count;
    uint64_t       *saio_offs;
    uint64_t        saio_off;
} cfc_traf_t;

typedef struct
{
    uint64_t off, size;
    uint32_t sequence;
    cfc_traf_t *trafs;
    size_t      traf_count;
    uint64_t    mdat_off;
    uint64_t    mdat_payload;
} cfc_moof_t;

typedef struct
{
    uint8_t  *data;
    size_t    n;
    cfc_entry_t *entries;
    size_t      entry_count;
    cfc_trex_t *trex;
    size_t      trex_count;
    cfc_moof_t *moofs;
    size_t      moof_count;
    uint64_t   *mdat_offs;
    size_t      mdat_count;
    uint64_t   *mfra_offs;
    size_t      mfra_count;
} cfc_mp4_t;

static int cfc_box_at( const cfc_mp4_t *m, uint64_t off, uint64_t end, cfc_box_t *b )
{
    if( off + 8 > end || off + 8 > m->n )
        return 0;
    uint32_t sz32 = cfc_be32( m->data + off );
    b->off    = off;
    b->type   = cfc_fourcc( m->data + off + 4 );
    b->header = 8;
    if( sz32 == 1 )
    {
        if( off + 16 > end || off + 16 > m->n )
            return 0;
        b->size   = cfc_be64( m->data + off + 8 );
        b->header = 16;
    }
    else
        b->size = sz32;
    if( b->size == 0 )
        b->size = end - off;
    if( b->size < b->header || off + b->size > end || off + b->size > m->n )
        return 0;
    return 1;
}

/* Iterate direct children of [start,end). Returns 1 when a box was read,
 * 0 at end, -1 on malformed. */
static int cfc_next_box( const cfc_mp4_t *m, uint64_t *pos, uint64_t end, cfc_box_t *b )
{
    if( *pos >= end )
        return 0;
    if( !cfc_box_at( m, *pos, end, b ) )
        return -1;
    *pos += b->size;
    return 1;
}

static int cfc_find_child( const cfc_mp4_t *m, uint64_t parent_off, uint64_t parent_size,
                           uint32_t fourcc, cfc_box_t *out )
{
    uint64_t pos = parent_off + 8;
    uint64_t end = parent_off + parent_size;
    cfc_box_t b;
    int r;
    while( ( r = cfc_next_box( m, &pos, end, &b ) ) == 1 )
        if( b.type == fourcc )
        {
            *out = b;
            return 1;
        }
    return 0;
}

/* Brute-force a box inside a sample-entry byte range whose fixed fields
 * precede its child boxes. Validates the size field. */
static int cfc_scan_box( const cfc_mp4_t *m, uint64_t lo, uint64_t hi,
                         uint32_t fourcc, cfc_box_t *out )
{
    for( uint64_t o = lo; o + 8 <= hi && o + 8 <= m->n; ++o )
    {
        if( cfc_fourcc( m->data + o ) != fourcc || o < 4 )
            continue;
        uint64_t so = o - 4;
        uint32_t sz = cfc_be32( m->data + so );
        if( sz >= 8 && so + sz <= hi && so + sz <= m->n )
        {
            out->off = so;
            out->size = sz;
            out->type = fourcc;
            out->header = 8;
            return 1;
        }
    }
    return 0;
}

static void cfc_free_traf( cfc_traf_t *t )
{
    for( size_t i = 0; i < t->run_count; ++i )
    {
        free( t->runs[i].dur );
        free( t->runs[i].size );
        free( t->runs[i].flags_row );
        free( t->runs[i].cto );
    }
    free( t->runs );
    for( size_t i = 0; i < t->rec_count; ++i )
    {
        free( t->recs[i].clear );
        free( t->recs[i].enc );
    }
    free( t->recs );
    free( t->saiz_sizes );
    free( t->saio_offs );
}

static void cfc_mp4_free( cfc_mp4_t *m )
{
    if( !m )
        return;
    for( size_t i = 0; i < m->entry_count; ++i )
        ;
    free( m->entries );
    free( m->trex );
    for( size_t i = 0; i < m->moof_count; ++i )
    {
        for( size_t j = 0; j < m->moofs[i].traf_count; ++j )
            cfc_free_traf( &m->moofs[i].trafs[j] );
        free( m->moofs[i].trafs );
    }
    free( m->moofs );
    free( m->mdat_offs );
    free( m->mfra_offs );
    free( m->data );
    free( m );
}

static int cfc_parse_trex( cfc_mp4_t *m, uint64_t moov_off, uint64_t moov_size )
{
    cfc_box_t mvex;
    if( !cfc_find_child( m, moov_off, moov_size, CFC_CC( 'm', 'v', 'e', 'x' ), &mvex ) )
        return 0;
    uint64_t pos = mvex.off + 8, end = mvex.off + mvex.size;
    cfc_box_t b;
    int r;
    while( ( r = cfc_next_box( m, &pos, end, &b ) ) == 1 )
    {
        if( b.type != CFC_CC( 't', 'r', 'e', 'x' ) )
            continue;
        if( b.size < 28 || b.off + 28 > m->n )
            return -1;
        cfc_trex_t *t = (cfc_trex_t *)realloc( m->trex, ( m->trex_count + 1 ) * sizeof(*t) );
        if( !t )
            return -1;
        m->trex = t;
        cfc_trex_t *x = &m->trex[m->trex_count++];
        memset( x, 0, sizeof(*x) );
        x->track_id   = cfc_be32( m->data + b.off + 12 );
        x->def_desc   = cfc_be32( m->data + b.off + 16 );
        x->def_dur    = cfc_be32( m->data + b.off + 20 );
        x->def_size   = cfc_be32( m->data + b.off + 24 );
        x->def_flags  = cfc_be32( m->data + b.off + 28 );
    }
    return r < 0 ? -1 : 0;
}

static int cfc_parse_entries( cfc_mp4_t *m, uint64_t moov_off, uint64_t moov_size )
{
    uint64_t pos = moov_off + 8, end = moov_off + moov_size;
    cfc_box_t trak;
    int r;
    while( ( r = cfc_next_box( m, &pos, end, &trak ) ) == 1 )
    {
        if( trak.type != CFC_CC( 't', 'r', 'a', 'k' ) )
            continue;
        /* Track ID from tkhd (version 0 at +20, version 1 at +28). */
        cfc_box_t tkhd;
        uint32_t track_id = 0;
        if( cfc_find_child( m, trak.off, trak.size, CFC_CC( 't', 'k', 'h', 'd' ), &tkhd )
         && tkhd.off + 32 <= m->n )
        {
            uint8_t ver = m->data[tkhd.off + 8];
            uint64_t toff = tkhd.off + ( ver == 1 ? 28 : 20 );
            if( toff + 4 <= m->n )
                track_id = cfc_be32( m->data + toff );
        }
        cfc_box_t mdia, minf, stbl, stsd;
        if( !cfc_find_child( m, trak.off, trak.size, CFC_CC( 'm', 'd', 'i', 'a' ), &mdia ) )
            continue;
        if( !cfc_find_child( m, mdia.off, mdia.size, CFC_CC( 'm', 'i', 'n', 'f' ), &minf ) )
            continue;
        if( !cfc_find_child( m, minf.off, minf.size, CFC_CC( 's', 't', 'b', 'l' ), &stbl ) )
            continue;
        if( !cfc_find_child( m, stbl.off, stbl.size, CFC_CC( 's', 't', 's', 'd' ), &stsd ) )
            continue;
        if( stsd.off + 16 > m->n )
            return -1;
        uint32_t count = cfc_be32( m->data + stsd.off + 12 );
        (void)count;
        uint64_t epos = stsd.off + 16; /* after box header + FullBox + entry_count */
        uint64_t eend = stsd.off + stsd.size;
        cfc_box_t e;
        uint32_t ordinal = 0;
        int er;
        while( ( er = cfc_next_box( m, &epos, eend, &e ) ) == 1 )
        {
            ++ordinal;
            cfc_entry_t *en = (cfc_entry_t *)realloc( m->entries, ( m->entry_count + 1 ) * sizeof(*en) );
            if( !en )
                return -1;
            m->entries = en;
            cfc_entry_t *x = &m->entries[m->entry_count++];
            memset( x, 0, sizeof(*x) );
            x->track_id = track_id;
            x->index    = ordinal;
            x->type     = e.type;
            x->off      = e.off;
            x->size     = e.size;
            cfc_box_t sinf;
            if( cfc_scan_box( m, e.off, e.off + e.size, CFC_CC( 's', 'i', 'n', 'f' ), &sinf ) )
            {
                x->has_sinf = 1;
                cfc_box_t frma, schm, schi, tenc;
                if( cfc_find_child( m, sinf.off, sinf.size, CFC_CC( 'f', 'r', 'm', 'a' ), &frma )
                 && frma.off + 12 <= m->n )
                    x->frma = cfc_be32( m->data + frma.off + 8 );
                if( cfc_find_child( m, sinf.off, sinf.size, CFC_CC( 's', 'c', 'h', 'm' ), &schm )
                 && schm.off + 20 <= m->n )
                {
                    x->schm_type    = cfc_be32( m->data + schm.off + 12 );
                    x->schm_version = cfc_be32( m->data + schm.off + 16 );
                }
                if( cfc_find_child( m, sinf.off, sinf.size, CFC_CC( 's', 'c', 'h', 'i' ), &schi )
                 && cfc_find_child( m, schi.off, schi.size, CFC_CC( 't', 'e', 'n', 'c' ), &tenc )
                 && tenc.off + tenc.size <= m->n && tenc.size >= 30 )
                {
                    x->has_tenc     = 1;
                    x->protect_byte = m->data[tenc.off + 13];
                    x->iv_size      = (uint8_t)( x->protect_byte & 0x3f );
                    memcpy( x->kid, m->data + tenc.off + tenc.size - 16, 16 );
                }
            }
            cfc_box_t tmp;
            if( cfc_scan_box( m, e.off, e.off + e.size, CFC_CC( 'a', 'v', 'c', 'C' ), &tmp ) )
                x->has_avcc = 1;
            if( cfc_scan_box( m, e.off, e.off + e.size, CFC_CC( 'e', 's', 'd', 's' ), &tmp ) )
                x->has_esds = 1;
        }
        if( er < 0 )
            return -1;
    }
    return r < 0 ? -1 : 0;
}

static int cfc_parse_trun( cfc_mp4_t *m, cfc_traf_t *t, const cfc_box_t *b )
{
    if( b->off + 16 > m->n )
        return -1;
    cfc_trun_t *r = (cfc_trun_t *)realloc( t->runs, ( t->run_count + 1 ) * sizeof(*r) );
    if( !r )
        return -1;
    t->runs = r;
    cfc_trun_t *run = &t->runs[t->run_count++];
    memset( run, 0, sizeof(*run) );
    run->off     = b->off;
    run->version = m->data[b->off + 8];
    run->flags   = cfc_be32( m->data + b->off + 8 ) & 0xffffffu;
    run->count   = cfc_be32( m->data + b->off + 12 );
    uint64_t p = b->off + 16;
    if( run->flags & 0x1 )
    {
        if( p + 4 > m->n ) return -1;
        run->has_data_offset = 1;
        run->data_offset     = (int32_t)cfc_be32( m->data + p );
        p += 4;
    }
    if( run->flags & 0x4 )
    {
        if( p + 4 > m->n ) return -1;
        run->has_first_flags = 1;
        run->first_flags     = cfc_be32( m->data + p );
        p += 4;
    }
    uint32_t c = run->count;
    if( run->flags & 0x100 )
    {
        run->dur = (uint32_t *)calloc( c ? c : 1, sizeof(uint32_t) );
        if( !run->dur ) return -1;
    }
    if( run->flags & 0x200 )
    {
        run->size = (uint32_t *)calloc( c ? c : 1, sizeof(uint32_t) );
        if( !run->size ) return -1;
    }
    if( run->flags & 0x400 )
    {
        run->flags_row = (uint32_t *)calloc( c ? c : 1, sizeof(uint32_t) );
        if( !run->flags_row ) return -1;
    }
    if( run->flags & 0x800 )
    {
        run->cto = (int32_t *)calloc( c ? c : 1, sizeof(int32_t) );
        if( !run->cto ) return -1;
    }
    /* Rows are interleaved per sample: within each row the present fields
     * appear in the fixed order duration, size, flags, composition offset. */
    for( uint32_t i = 0; i < c; ++i )
    {
        if( run->flags & 0x100 )
        {
            if( p + 4 > m->n ) return -1;
            run->dur[i] = cfc_be32( m->data + p ); p += 4;
        }
        if( run->flags & 0x200 )
        {
            if( p + 4 > m->n ) return -1;
            run->size[i] = cfc_be32( m->data + p ); p += 4;
        }
        if( run->flags & 0x400 )
        {
            if( p + 4 > m->n ) return -1;
            run->flags_row[i] = cfc_be32( m->data + p ); p += 4;
        }
        if( run->flags & 0x800 )
        {
            if( p + 4 > m->n ) return -1;
            uint32_t v = cfc_be32( m->data + p ); p += 4;
            run->cto[i] = (int32_t)v; /* trun version 1 makes it signed; our positive offsets are identical */
        }
    }
    return 0;
}

static int cfc_parse_senc( cfc_mp4_t *m, cfc_traf_t *t, const cfc_box_t *b )
{
    if( b->off + 16 > m->n )
        return -1;
    t->has_senc   = 1;
    t->senc_off   = b->off;
    t->senc_flags = cfc_be32( m->data + b->off + 8 ) & 0xffffffu;
    t->senc_count = cfc_be32( m->data + b->off + 12 );
    uint64_t p = b->off + 16;
    uint32_t c = t->senc_count;
    t->recs = (cfc_senc_rec_t *)calloc( c ? c : 1, sizeof(*t->recs) );
    if( !t->recs )
        return -1;
    t->rec_count = c;
    for( uint32_t i = 0; i < c; ++i )
    {
        if( p + 8 > b->off + b->size || p + 8 > m->n )
            return -1;
        memcpy( t->recs[i].iv, m->data + p, 8 );
        p += 8; /* IV first (CENC wire layout used by this implementation) */
        if( t->senc_flags & 0x2 )
        {
            if( p + 2 > b->off + b->size || p + 2 > m->n )
                return -1;
            t->recs[i].sub_count = (uint16_t)( (uint32_t)m->data[p] << 8 | m->data[p + 1] );
            p += 2;
            uint16_t nsub = t->recs[i].sub_count;
            if( nsub )
            {
                t->recs[i].clear = (uint16_t *)calloc( nsub, sizeof(uint16_t) );
                t->recs[i].enc   = (uint32_t *)calloc( nsub, sizeof(uint32_t) );
                if( !t->recs[i].clear || !t->recs[i].enc )
                    return -1;
            }
            for( uint16_t j = 0; j < nsub; ++j )
            {
                if( p + 6 > b->off + b->size || p + 6 > m->n )
                    return -1;
                t->recs[i].clear[j] = (uint16_t)( (uint32_t)m->data[p] << 8 | m->data[p + 1] );
                t->recs[i].enc[j]   = cfc_be32( m->data + p + 2 );
                p += 6;
            }
        }
    }
    return 0;
}

static int cfc_parse_saiz( cfc_mp4_t *m, cfc_traf_t *t, const cfc_box_t *b )
{
    if( b->off + 17 > m->n )
        return -1;
    t->has_saiz     = 1;
    t->saiz_default = m->data[b->off + 12];
    t->saiz_uniform = ( t->saiz_default != 0 );
    t->saiz_count   = cfc_be32( m->data + b->off + 13 );
    if( !t->saiz_uniform )
    {
        /* default_sample_info_size == 0: count one-byte entries follow. */
        if( b->off + 17 + t->saiz_count > b->off + b->size || b->off + 17 + t->saiz_count > m->n )
            return -1;
        t->saiz_sizes = (uint8_t *)malloc( t->saiz_count ? t->saiz_count : 1 );
        if( !t->saiz_sizes )
            return -1;
        memcpy( t->saiz_sizes, m->data + b->off + 17, t->saiz_count );
    }
    return 0;
}

static int cfc_parse_saio( cfc_mp4_t *m, cfc_traf_t *t, const cfc_box_t *b )
{
    if( b->off + 16 > m->n )
        return -1;
    t->has_saio   = 1;
    t->saio_off   = b->off;
    t->saio_version = m->data[b->off + 8];
    t->saio_count = cfc_be32( m->data + b->off + 12 );
    t->saio_offs = (uint64_t *)calloc( t->saio_count ? t->saio_count : 1, sizeof(uint64_t) );
    if( !t->saio_offs )
        return -1;
    uint64_t p = b->off + 16;
    for( uint32_t i = 0; i < t->saio_count; ++i )
    {
        if( t->saio_version == 1 )
        {
            if( p + 8 > m->n ) return -1;
            t->saio_offs[i] = cfc_be64( m->data + p );
            p += 8;
        }
        else
        {
            if( p + 4 > m->n ) return -1;
            t->saio_offs[i] = cfc_be32( m->data + p );
            p += 4;
        }
    }
    return 0;
}

static int cfc_parse_traf( cfc_mp4_t *m, cfc_moof_t *moof, uint64_t off, uint64_t size )
{
    cfc_traf_t *t = (cfc_traf_t *)realloc( moof->trafs, ( moof->traf_count + 1 ) * sizeof(*t) );
    if( !t )
        return -1;
    moof->trafs = t;
    cfc_traf_t *tr = &moof->trafs[moof->traf_count++];
    memset( tr, 0, sizeof(*tr) );
    uint64_t pos = off + 8, end = off + size;
    cfc_box_t b;
    int r;
    while( ( r = cfc_next_box( m, &pos, end, &b ) ) == 1 )
    {
        switch( b.type )
        {
            case CFC_CC( 't', 'f', 'h', 'd' ):
            {
                if( b.off + 16 > m->n ) return -1;
                tr->tfhd_flags = cfc_be32( m->data + b.off + 8 ) & 0xffffffu;
                tr->track_id   = cfc_be32( m->data + b.off + 12 );
                uint64_t p = b.off + 16;
                if( tr->tfhd_flags & 0x1 )
                {
                    if( p + 8 > m->n ) return -1;
                    tr->base_present = 1;
                    tr->base_offset  = cfc_be64( m->data + p );
                    p += 8;
                }
                if( tr->tfhd_flags & 0x2 )
                {
                    if( p + 4 > m->n ) return -1;
                    tr->desc_present = 1;
                    tr->desc_index   = cfc_be32( m->data + p );
                    p += 4;
                }
                if( tr->tfhd_flags & 0x8 )
                {
                    if( p + 4 > m->n ) return -1;
                    tr->has_def_dur = 1;
                    tr->def_dur     = cfc_be32( m->data + p );
                    p += 4;
                }
                if( tr->tfhd_flags & 0x10 )
                {
                    if( p + 4 > m->n ) return -1;
                    tr->has_def_size = 1;
                    tr->def_size     = cfc_be32( m->data + p );
                    p += 4;
                }
                if( tr->tfhd_flags & 0x20 )
                {
                    if( p + 4 > m->n ) return -1;
                    tr->has_def_flags = 1;
                    tr->def_flags     = cfc_be32( m->data + p );
                    p += 4;
                }
                tr->default_base_is_moof = ( tr->tfhd_flags & 0x20000 ) != 0;
                break;
            }
            case CFC_CC( 't', 'f', 'd', 't' ):
                if( b.off + 12 > m->n ) return -1;
                tr->has_tfdt    = 1;
                tr->tfdt_version = m->data[b.off + 8];
                if( tr->tfdt_version == 1 )
                {
                    if( b.off + 20 > m->n ) return -1;
                    tr->tfdt = cfc_be64( m->data + b.off + 12 );
                }
                else
                    tr->tfdt = cfc_be32( m->data + b.off + 12 );
                break;
            case CFC_CC( 't', 'r', 'u', 'n' ):
                if( cfc_parse_trun( m, tr, &b ) < 0 )
                    return -1;
                break;
            case CFC_CC( 's', 'e', 'n', 'c' ):
                if( cfc_parse_senc( m, tr, &b ) < 0 )
                    return -1;
                break;
            case CFC_CC( 's', 'a', 'i', 'z' ):
                if( cfc_parse_saiz( m, tr, &b ) < 0 )
                    return -1;
                break;
            case CFC_CC( 's', 'a', 'i', 'o' ):
                if( cfc_parse_saio( m, tr, &b ) < 0 )
                    return -1;
                break;
            default:
                break;
        }
    }
    return r < 0 ? -1 : 0;
}

static cfc_mp4_t *cfc_mp4_parse( const char *path )
{
    cfc_mp4_t *m = (cfc_mp4_t *)calloc( 1, sizeof(*m) );
    if( !m )
        return NULL;
    m->data = cfc_read_file( path, &m->n );
    if( !m->data )
    {
        free( m );
        return NULL;
    }
    uint64_t pos = 0, end = m->n;
    cfc_box_t b;
    int r;
    while( ( r = cfc_next_box( m, &pos, end, &b ) ) == 1 )
    {
        switch( b.type )
        {
            case CFC_CC( 'm', 'o', 'o', 'v' ):
                if( cfc_parse_trex( m, b.off, b.size ) < 0
                 || cfc_parse_entries( m, b.off, b.size ) < 0 )
                    goto fail;
                break;
            case CFC_CC( 'm', 'o', 'o', 'f' ):
            {
                cfc_moof_t *mf = (cfc_moof_t *)realloc( m->moofs, ( m->moof_count + 1 ) * sizeof(*mf) );
                if( !mf ) goto fail;
                m->moofs = mf;
                cfc_moof_t *mo = &m->moofs[m->moof_count++];
                memset( mo, 0, sizeof(*mo) );
                mo->off = b.off;
                mo->size = b.size;
                cfc_box_t mfhd;
                if( cfc_find_child( m, b.off, b.size, CFC_CC( 'm', 'f', 'h', 'd' ), &mfhd )
                 && mfhd.off + 16 <= m->n )
                    mo->sequence = cfc_be32( m->data + mfhd.off + 12 );
                uint64_t tpos = b.off + 8, tend = b.off + b.size;
                cfc_box_t tb;
                int tr;
                while( ( tr = cfc_next_box( m, &tpos, tend, &tb ) ) == 1 )
                {
                    if( tb.type == CFC_CC( 't', 'r', 'a', 'f' )
                     && cfc_parse_traf( m, mo, tb.off, tb.size ) < 0 )
                        goto fail;
                }
                if( tr < 0 ) goto fail;
                break;
            }
            case CFC_CC( 'm', 'd', 'a', 't' ):
            {
                uint64_t *o = (uint64_t *)realloc( m->mdat_offs, ( m->mdat_count + 1 ) * sizeof(*o) );
                if( !o ) goto fail;
                m->mdat_offs = o;
                m->mdat_offs[m->mdat_count++] = b.off;
                break;
            }
            case CFC_CC( 'm', 'f', 'r', 'a' ):
            {
                uint64_t *o = (uint64_t *)realloc( m->mfra_offs, ( m->mfra_count + 1 ) * sizeof(*o) );
                if( !o ) goto fail;
                m->mfra_offs = o;
                m->mfra_offs[m->mfra_count++] = b.off;
                break;
            }
            default:
                break;
        }
    }
    if( r < 0 )
        goto fail;
    /* Pair each moof with the first mdat starting after it. */
    for( size_t i = 0; i < m->moof_count; ++i )
    {
        cfc_moof_t *mo = &m->moofs[i];
        mo->mdat_off = UINT64_MAX;
        for( size_t j = 0; j < m->mdat_count; ++j )
        {
            if( m->mdat_offs[j] > mo->off )
            {
                mo->mdat_off = m->mdat_offs[j];
                cfc_box_t mb;
                if( cfc_box_at( m, mo->mdat_off, m->n, &mb ) )
                    mo->mdat_payload = mo->mdat_off + mb.header;
                else
                    mo->mdat_payload = mo->mdat_off + 8;
                break;
            }
        }
    }
    return m;
fail:
    cfc_mp4_free( m );
    return NULL;
}

/* Resolve the effective size/flags/duration/cto of sample index i within a
 * run using trun rows, tfhd defaults and trex defaults. */
static const cfc_trex_t *cfc_find_trex( const cfc_mp4_t *m, uint32_t tid )
{
    for( size_t i = 0; i < m->trex_count; ++i )
        if( m->trex[i].track_id == tid )
            return &m->trex[i];
    return NULL;
}

static uint32_t cfc_eff_size( const cfc_trun_t *r, const cfc_traf_t *t, const cfc_mp4_t *m, uint32_t i )
{
    if( ( r->flags & 0x200 ) && r->size )
        return r->size[i];
    if( t->has_def_size )
        return t->def_size;
    const cfc_trex_t *x = cfc_find_trex( m, t->track_id );
    return x ? x->def_size : 0;
}

static uint32_t cfc_eff_dur( const cfc_trun_t *r, const cfc_traf_t *t, const cfc_mp4_t *m, uint32_t i )
{
    if( ( r->flags & 0x100 ) && r->dur )
        return r->dur[i];
    if( t->has_def_dur )
        return t->def_dur;
    const cfc_trex_t *x = cfc_find_trex( m, t->track_id );
    return x ? x->def_dur : 0;
}

static uint32_t cfc_eff_flags( const cfc_trun_t *r, const cfc_traf_t *t, const cfc_mp4_t *m, uint32_t i )
{
    if( ( r->flags & 0x400 ) && r->flags_row )
        return r->flags_row[i];
    if( i == 0 && ( r->flags & 0x4 ) )
        return r->first_flags;
    if( t->has_def_flags )
        return t->def_flags;
    const cfc_trex_t *x = cfc_find_trex( m, t->track_id );
    return x ? x->def_flags : 0;
}

static int32_t cfc_eff_cto( const cfc_trun_t *r, uint32_t i )
{
    if( ( r->flags & 0x800 ) && r->cto )
        return r->cto[i];
    return 0;
}

/* Absolute file offset of sample i (0-based within the run). */
static uint64_t cfc_sample_file_offset( const cfc_mp4_t *m, const cfc_moof_t *mo,
                                        const cfc_traf_t *t, const cfc_trun_t *r, uint32_t i )
{
    uint64_t base;
    if( t->default_base_is_moof )
        base = mo->off;
    else if( t->base_present )
        base = t->base_offset;
    else
        base = mo->off;
    uint64_t p = base + ( r->has_data_offset ? (uint64_t)(int64_t)r->data_offset : 0 );
    for( uint32_t k = 0; k < i; ++k )
        p += cfc_eff_size( r, t, m, k );
    return p;
}

/* Find the parsed traf of a moof for a track id. */
static cfc_traf_t *cfc_moof_traf( cfc_moof_t *mo, uint32_t tid )
{
    for( size_t i = 0; i < mo->traf_count; ++i )
        if( mo->trafs[i].track_id == tid )
            return &mo->trafs[i];
    return NULL;
}

static const cfc_entry_t *cfc_find_entry( const cfc_mp4_t *m, uint32_t tid, uint32_t index )
{
    for( size_t i = 0; i < m->entry_count; ++i )
        if( m->entries[i].track_id == tid && m->entries[i].index == index )
            return &m->entries[i];
    return NULL;
}

/* ================================================================== */
/* Test sink and track/sample builders                                 */
/* ================================================================== */

struct cfc_sink
{
    FILE *fp;
    unsigned calls;
    uint64_t bytes;
    int seekable;
};

static int cfc_emit( void *opaque, uint8_t *buf, int size )
{
    struct cfc_sink *s = (struct cfc_sink *)opaque;
    size_t n = fwrite( buf, 1, (size_t)size, s->fp );
    s->calls++;
    s->bytes += n;
    return n == (size_t)size ? size : -1;
}

static int cfc_read_cb( void *opaque, uint8_t *buf, int size )
{
    struct cfc_sink *s = (struct cfc_sink *)opaque;
    return (int)fread( buf, 1, (size_t)size, s->fp );
}

static int64_t cfc_seek_cb( void *opaque, int64_t offset, int whence )
{
    struct cfc_sink *s = (struct cfc_sink *)opaque;
    if( fseek( s->fp, (long)offset, whence ) != 0 )
        return -1;
    return (int64_t)ftell( s->fp );
}

static void cfc_params( lsmash_file_parameters_t *p, struct cfc_sink *s, int index, uint32_t brand )
{
    memset( p, 0, sizeof(*p) );
    p->mode = LSMASH_FILE_MODE_WRITE | LSMASH_FILE_MODE_BOX | LSMASH_FILE_MODE_FRAGMENTED
            | LSMASH_FILE_MODE_INITIALIZATION | LSMASH_FILE_MODE_MEDIA;
    if( index )
        p->mode |= LSMASH_FILE_MODE_INDEX;
    p->opaque = s;
    p->write  = cfc_emit;
    p->read   = s->seekable ? cfc_read_cb : NULL;
    p->seek   = s->seekable ? cfc_seek_cb : NULL;
    p->major_brand = (lsmash_brand_type)brand;
    p->max_chunk_duration = 0.01;
    p->max_async_tolerance = 2.0;
    p->max_chunk_size = 1048576;
    p->max_read_size = 1048576;
}

static uint32_t cfc_create_video_track( lsmash_root_t *root )
{
    uint32_t track = lsmash_create_track( root, ISOM_MEDIA_HANDLER_TYPE_VIDEO_TRACK );
    if( !track )
        return 0;
    lsmash_track_parameters_t tp;
    lsmash_initialize_track_parameters( &tp );
    tp.display_width = 16 << 16;
    tp.display_height = 16 << 16;
    if( lsmash_set_track_parameters( root, track, &tp ) < 0 )
        return 0;
    lsmash_media_parameters_t mp;
    lsmash_initialize_media_parameters( &mp );
    mp.timescale = 1000;
    if( lsmash_set_media_parameters( root, track, &mp ) < 0 )
        return 0;
    return track;
}

static uint32_t cfc_create_audio_track( lsmash_root_t *root )
{
    uint32_t track = lsmash_create_track( root, ISOM_MEDIA_HANDLER_TYPE_AUDIO_TRACK );
    if( !track )
        return 0;
    lsmash_track_parameters_t tp;
    lsmash_initialize_track_parameters( &tp );
    if( lsmash_set_track_parameters( root, track, &tp ) < 0 )
        return 0;
    lsmash_media_parameters_t mp;
    lsmash_initialize_media_parameters( &mp );
    mp.timescale = 48000;
    if( lsmash_set_media_parameters( root, track, &mp ) < 0 )
        return 0;
    return track;
}

/* Add an AVC1 entry carrying the same small SPS/PPS as the task fixture. */
static int cfc_add_avc1( lsmash_root_t *root, uint32_t track )
{
    lsmash_video_summary_t *v = (lsmash_video_summary_t *)lsmash_create_summary( LSMASH_SUMMARY_TYPE_VIDEO );
    if( !v )
        return -1;
    v->sample_type = ISOM_CODEC_TYPE_AVC1_VIDEO;
    v->width = 16;
    v->height = 16;
    lsmash_codec_specific_t *c = lsmash_create_codec_specific_data(
        LSMASH_CODEC_SPECIFIC_DATA_TYPE_ISOM_VIDEO_H264, LSMASH_CODEC_SPECIFIC_FORMAT_STRUCTURED );
    if( !c )
    {
        lsmash_cleanup_summary( (lsmash_summary_t *)v );
        return -1;
    }
    lsmash_h264_specific_parameters_t *avc = (lsmash_h264_specific_parameters_t *)c->data.structured;
    avc->lengthSizeMinusOne = 3;
    static const uint8_t sps[] = { 0x67,0x42,0xc0,0x0a,0xda,0x7b,0x01,0x10,0,0,3,0,0x10,0,0,3,3,0xc0,0xf1,0x22,0x6a };
    static const uint8_t pps[] = { 0x68,0xce,0x0f,0xc8 };
    if( lsmash_append_h264_parameter_set( avc, H264_PARAMETER_SET_TYPE_SPS, (void *)sps, sizeof(sps) ) < 0
     || lsmash_append_h264_parameter_set( avc, H264_PARAMETER_SET_TYPE_PPS, (void *)pps, sizeof(pps) ) < 0
     || lsmash_add_codec_specific_data( (lsmash_summary_t *)v, c ) < 0 )
    {
        lsmash_destroy_codec_specific_data( c );
        lsmash_cleanup_summary( (lsmash_summary_t *)v );
        return -1;
    }
    lsmash_destroy_codec_specific_data( c );
    int idx = lsmash_add_sample_entry( root, track, (lsmash_summary_t *)v );
    lsmash_cleanup_summary( (lsmash_summary_t *)v );
    return idx;
}

static int cfc_add_mp4a( lsmash_root_t *root, uint32_t track )
{
    lsmash_audio_summary_t *a = (lsmash_audio_summary_t *)lsmash_create_summary( LSMASH_SUMMARY_TYPE_AUDIO );
    if( !a )
        return -1;
    a->sample_type = ISOM_CODEC_TYPE_MP4A_AUDIO;
    a->aot = MP4A_AUDIO_OBJECT_TYPE_AAC_LC;
    a->frequency = 48000;
    a->channels = 2;
    a->sample_size = 16;
    a->samples_in_frame = 1024;
    a->max_au_length = 16;
    if( lsmash_setup_AudioSpecificConfig( a ) < 0 )
    {
        lsmash_cleanup_summary( (lsmash_summary_t *)a );
        return -1;
    }
    int idx = lsmash_add_sample_entry( root, track, (lsmash_summary_t *)a );
    lsmash_cleanup_summary( (lsmash_summary_t *)a );
    return idx;
}

static void cfc_fill_pattern( uint8_t *dst, uint32_t len, uint8_t marker, uint8_t frag, uint8_t idx )
{
    for( uint32_t k = 0; k < len; ++k )
        dst[k] = (uint8_t)( marker ^ (uint8_t)( frag * 17u + idx * 31u )
                          ^ (uint8_t)( k * 37u ) ^ (uint8_t)( ( k >> 3 ) * 13u ) );
}

static void cfc_make_iv( uint8_t iv[8], uint8_t marker, uint8_t frag, uint8_t idx )
{
    iv[0] = marker;
    iv[1] = frag;
    iv[2] = 0; iv[3] = 0; iv[4] = 0;
    iv[5] = frag;
    iv[6] = 0;
    iv[7] = idx;
}

/* ================================================================== */
/* Expected scenario model                                             */
/* ================================================================== */

typedef struct
{
    uint64_t dts, cts;
    uint32_t dur, len;
    uint8_t *data;
    uint8_t iv[8];
    uint16_t nsub;
    uint16_t *clear;
    uint32_t *enc;
    int non_sync;
} cfc_esample_t;

typedef struct
{
    uint32_t tid;
    uint32_t last_dur;   /* duration passed to the final flush of this traf */
    cfc_esample_t *s;
    size_t n;
} cfc_etraf_t;

typedef struct
{
    cfc_etraf_t *t;
    size_t n;
} cfc_efrag_t;

typedef struct
{
    uint8_t kid_v[16], kid_a[16];
    uint32_t vid, aud;
    int v_plain, v_cenc, a_plain, a_cenc;
    cfc_efrag_t frag[4];
    size_t nfrag;
} cfc_scenario_t;

static void cfc_scenario_free( cfc_scenario_t *sc )
{
    for( size_t f = 0; f < sc->nfrag && f < 4; ++f )
    {
        for( size_t t = 0; t < sc->frag[f].n; ++t )
        {
            for( size_t i = 0; i < sc->frag[f].t[t].n; ++i )
            {
                free( sc->frag[f].t[t].s[i].data );
                free( sc->frag[f].t[t].s[i].clear );
                free( sc->frag[f].t[t].s[i].enc );
            }
            free( sc->frag[f].t[t].s );
        }
        free( sc->frag[f].t );
    }
}

static void cfc_set_last_dur( cfc_scenario_t *sc, size_t fi, uint32_t tid, uint32_t dur )
{
    cfc_efrag_t *ef = &sc->frag[fi];
    for( size_t i = 0; i < ef->n; ++i )
        if( ef->t[i].tid == tid )
            ef->t[i].last_dur = dur;
}

/* Append one CENC sample driven by an explicit spec, recording the
 * expected bytes/auxiliary data in the scenario model. */
static int cfc_do_cenc( lsmash_root_t *root, uint32_t tid, uint32_t entry,
                        cfc_efrag_t *ef, uint32_t et_index,
                        uint64_t dts, uint64_t cts, uint32_t dur_unused,
                        uint32_t len, uint8_t marker, uint8_t frag, uint8_t idx,
                        const uint16_t *clear, const uint32_t *enc, uint16_t nsub,
                        int non_sync )
{
    (void)dur_unused;
    cfc_etraf_t *et = NULL;
    for( size_t i = 0; i < ef->n; ++i )
        if( ef->t[i].tid == tid ) { et = &ef->t[i]; break; }
    if( !et )
    {
        cfc_etraf_t *nt = (cfc_etraf_t *)realloc( ef->t, ( ef->n + 1 ) * sizeof(*nt) );
        if( !nt ) return -1;
        ef->t = nt;
        et = &ef->t[ef->n++];
        memset( et, 0, sizeof(*et) );
        et->tid = tid;
    }
    cfc_esample_t *es = (cfc_esample_t *)realloc( et->s, ( et->n + 1 ) * sizeof(*es) );
    if( !es ) return -1;
    et->s = es;
    cfc_esample_t *e = &et->s[et->n++];
    memset( e, 0, sizeof(*e) );
    e->dts = dts; e->cts = cts; e->len = len; e->non_sync = non_sync;
    cfc_make_iv( e->iv, marker, frag, idx );
    e->nsub = nsub;
    e->data = (uint8_t *)malloc( len ? len : 1 );
    if( !e->data ) return -1;
    cfc_fill_pattern( e->data, len, marker, frag, idx );
    if( nsub )
    {
        e->clear = (uint16_t *)malloc( nsub * sizeof(uint16_t) );
        e->enc   = (uint32_t *)malloc( nsub * sizeof(uint32_t) );
        if( !e->clear || !e->enc ) return -1;
        memcpy( e->clear, clear, nsub * sizeof(uint16_t) );
        memcpy( e->enc, enc, nsub * sizeof(uint32_t) );
    }
    lsmash_sample_t *s = lsmash_create_sample( len );
    if( !s ) return -1;
    memcpy( s->data, e->data, len );
    s->index = entry;
    s->dts = dts;
    s->cts = cts;
    s->prop.ra_flags = non_sync ? ISOM_SAMPLE_RANDOM_ACCESS_FLAG_NONE
                                : ISOM_SAMPLE_RANDOM_ACCESS_FLAG_SYNC;
    lsmash_cenc_subsample_t subs[8];
    lsmash_cenc_sample_info_t info;
    memset( &info, 0, sizeof(info) );
    memcpy( info.iv, e->iv, 8 );
    info.subsample_count = nsub;
    if( nsub )
    {
        for( uint16_t i = 0; i < nsub; ++i )
        {
            subs[i].clear_bytes = clear[i];
            subs[i].encrypted_bytes = enc[i];
        }
        info.subsamples = subs;
    }
    int ret = lsmash_append_cenc_sample( root, tid, s, &info );
    if( ret < 0 )
    {
        /* On failure the sample is still owned by us. */
        lsmash_delete_sample( s );
        return ret;
    }
    return 0;
}

/* Build the canonical three-fragment two-track scenario:
 *  frag0: video 6 samples (one 3-sample run + single runs; whole/sub mix;
 *         one positive CTO; one non-sync), audio 5 samples (5 runs; mix).
 *  frag1: video-only sparse (3 samples).
 *  frag2: audio-only tail (4 samples).
 * Both protected entries use distinct KIDs.  Returns 0 on success. */
static int cfc_build_rich( const char *path, uint32_t brand, int seekable_index,
                           cfc_scenario_t *sc )
{
    memset( sc, 0, sizeof(*sc) );
    for( int i = 0; i < 16; ++i )
    {
        sc->kid_v[i] = (uint8_t)( 0x10 + i );
        sc->kid_a[i] = (uint8_t)( 0x40 + i );
    }
    struct cfc_sink sink;
    memset( &sink, 0, sizeof(sink) );
    sink.seekable = seekable_index;
    sink.fp = fopen( path, "wb+" );
    if( !sink.fp )
        return -1;
    lsmash_root_t *root = lsmash_create_root();
    if( !root ) { fclose( sink.fp ); return -1; }
    lsmash_file_parameters_t fp;
    cfc_params( &fp, &sink, seekable_index, brand );
    if( !lsmash_set_file( root, &fp ) )
    {
        lsmash_destroy_root( root );
        fclose( sink.fp );
        return -1;
    }
    lsmash_movie_parameters_t mv;
    lsmash_initialize_movie_parameters( &mv );
    mv.timescale = 1000;
    if( lsmash_set_movie_parameters( root, &mv ) < 0 ) goto fail;

    sc->vid = cfc_create_video_track( root );
    sc->aud = cfc_create_audio_track( root );
    if( !sc->vid || !sc->aud ) goto fail;
    sc->v_plain = cfc_add_avc1( root, sc->vid );
    sc->v_cenc   = cfc_add_avc1( root, sc->vid );
    sc->a_plain = cfc_add_mp4a( root, sc->aud );
    sc->a_cenc   = cfc_add_mp4a( root, sc->aud );
    if( sc->v_plain != 1 || sc->v_cenc != 2 || sc->a_plain != 1 || sc->a_cenc != 2 )
        goto fail;
    if( lsmash_set_cenc_protection( root, sc->vid, (uint32_t)sc->v_cenc, sc->kid_v ) < 0 ) goto fail;
    if( lsmash_set_cenc_protection( root, sc->aud, (uint32_t)sc->a_cenc, sc->kid_a ) < 0 ) goto fail;
    /* Idempotent duplicate KID. */
    if( lsmash_set_cenc_protection( root, sc->vid, (uint32_t)sc->v_cenc, sc->kid_v ) < 0 ) goto fail;

    if( lsmash_create_fragment_movie( root ) < 0 ) goto fail;

    /* ---- fragment 0 ---- */
    sc->nfrag = 1;
    cfc_efrag_t *f0 = &sc->frag[0];
    /* video schedule: dts 0,5,10 (one run of 3), then 50,90,130 (single runs). */
    {
        const uint16_t cl1[1] = { 4 }; const uint32_t en1[1] = { 20 };
        const uint16_t cl2[2] = { 6, 2 }; const uint32_t en2[2] = { 10, 14 };
        const uint16_t cl5[1] = { 3 }; const uint32_t en5[1] = { 37 };
        const uint16_t cl6[3] = { 2, 2, 4 }; const uint32_t en6[3] = { 4, 6, 2 };
        if( cfc_do_cenc( root, sc->vid, (uint32_t)sc->v_cenc, f0, 0, 0, 0, 40, 16, 0xA1, 0, 0, NULL, NULL, 0, 0 ) ) goto fail;
        if( cfc_do_cenc( root, sc->vid, (uint32_t)sc->v_cenc, f0, 0, 5, 5, 5, 24, 0xA1, 0, 1, cl1, en1, 1, 0 ) ) goto fail;
        if( cfc_do_cenc( root, sc->vid, (uint32_t)sc->v_cenc, f0, 0, 10, 13, 40, 32, 0xA1, 0, 2, cl2, en2, 2, 0 ) ) goto fail; /* +3 CTO */
        if( cfc_do_cenc( root, sc->vid, (uint32_t)sc->v_cenc, f0, 0, 50, 50, 40, 12, 0xA1, 0, 3, NULL, NULL, 0, 0 ) ) goto fail;
        if( cfc_do_cenc( root, sc->vid, (uint32_t)sc->v_cenc, f0, 0, 90, 90, 40, 40, 0xA1, 0, 4, cl5, en5, 1, 1 ) ) goto fail; /* non-sync */
        if( cfc_do_cenc( root, sc->vid, (uint32_t)sc->v_cenc, f0, 0, 130, 130, 40, 20, 0xA1, 0, 5, cl6, en6, 3, 0 ) ) goto fail;
    }
    /* audio schedule: five 1024-spaced samples (each its own run). */
    {
        const uint16_t cl1[1] = { 2 }; const uint32_t en1[1] = { 10 };
        const uint16_t cl3[2] = { 1, 2 }; const uint32_t en3[2] = { 4, 3 };
        const uint16_t cl4[1] = { 4 }; const uint32_t en4[1] = { 10 };
        if( cfc_do_cenc( root, sc->aud, (uint32_t)sc->a_cenc, f0, 1, 0, 0, 1024, 8,  0xB2, 0, 0, NULL, NULL, 0, 0 ) ) goto fail;
        if( cfc_do_cenc( root, sc->aud, (uint32_t)sc->a_cenc, f0, 1, 1024, 1024, 1024, 12, 0xB2, 0, 1, cl1, en1, 1, 0 ) ) goto fail;
        if( cfc_do_cenc( root, sc->aud, (uint32_t)sc->a_cenc, f0, 1, 2048, 2048, 1024, 16, 0xB2, 0, 2, NULL, NULL, 0, 0 ) ) goto fail;
        if( cfc_do_cenc( root, sc->aud, (uint32_t)sc->a_cenc, f0, 1, 3072, 3072, 1024, 10, 0xB2, 0, 3, cl3, en3, 2, 0 ) ) goto fail;
        if( cfc_do_cenc( root, sc->aud, (uint32_t)sc->a_cenc, f0, 1, 4096, 4096, 1024, 14, 0xB2, 0, 4, cl4, en4, 1, 0 ) ) goto fail;
    }
    if( lsmash_flush_pooled_samples( root, sc->vid, 40 ) < 0 ) goto fail;
    if( lsmash_flush_pooled_samples( root, sc->aud, 1024 ) < 0 ) goto fail;
    cfc_set_last_dur( sc, 0, sc->vid, 40 );
    cfc_set_last_dur( sc, 0, sc->aud, 1024 );

    /* ---- fragment 1: video-only sparse ---- */
    if( lsmash_create_fragment_movie( root ) < 0 ) goto fail;
    sc->nfrag = 2;
    cfc_efrag_t *f1 = &sc->frag[1];
    {
        const uint16_t cl1[2] = { 4, 2 }; const uint32_t en1[2] = { 8, 14 };
        const uint16_t cl2[1] = { 2 }; const uint32_t en2[1] = { 14 };
        if( cfc_do_cenc( root, sc->vid, (uint32_t)sc->v_cenc, f1, 0, 170, 170, 40, 20, 0xA1, 1, 0, NULL, NULL, 0, 0 ) ) goto fail;
        if( cfc_do_cenc( root, sc->vid, (uint32_t)sc->v_cenc, f1, 0, 210, 210, 40, 28, 0xA1, 1, 1, cl1, en1, 2, 0 ) ) goto fail;
        if( cfc_do_cenc( root, sc->vid, (uint32_t)sc->v_cenc, f1, 0, 250, 250, 40, 16, 0xA1, 1, 2, cl2, en2, 1, 0 ) ) goto fail;
    }
    if( lsmash_flush_pooled_samples( root, sc->vid, 40 ) < 0 ) goto fail;
    cfc_set_last_dur( sc, 1, sc->vid, 40 );

    /* ---- fragment 2: audio-only tail ---- */
    if( lsmash_create_fragment_movie( root ) < 0 ) goto fail;
    sc->nfrag = 3;
    cfc_efrag_t *f2 = &sc->frag[2];
    {
        const uint16_t cl1[1] = { 2 }; const uint32_t en1[1] = { 12 };
        const uint16_t cl2[2] = { 1, 3 }; const uint32_t en2[2] = { 5, 9 };
        if( cfc_do_cenc( root, sc->aud, (uint32_t)sc->a_cenc, f2, 1, 5120, 5120, 1024, 10, 0xB2, 2, 0, NULL, NULL, 0, 0 ) ) goto fail;
        if( cfc_do_cenc( root, sc->aud, (uint32_t)sc->a_cenc, f2, 1, 6144, 6144, 1024, 14, 0xB2, 2, 1, cl1, en1, 1, 0 ) ) goto fail;
        if( cfc_do_cenc( root, sc->aud, (uint32_t)sc->a_cenc, f2, 1, 7168, 7168, 1024, 18, 0xB2, 2, 2, cl2, en2, 2, 0 ) ) goto fail;
        if( cfc_do_cenc( root, sc->aud, (uint32_t)sc->a_cenc, f2, 1, 8192, 8192, 1024, 8,  0xB2, 2, 3, NULL, NULL, 0, 0 ) ) goto fail;
    }
    if( lsmash_flush_pooled_samples( root, sc->aud, 1024 ) < 0 ) goto fail;
    cfc_set_last_dur( sc, 2, sc->aud, 1024 );

    if( lsmash_finish_movie( root, NULL ) < 0 ) goto fail;
    lsmash_destroy_root( root );
    if( fclose( sink.fp ) != 0 ) return -1;
    return 0;
fail:
    lsmash_destroy_root( root );
    fclose( sink.fp );
    cfc_scenario_free( sc );
    return -1;
}

/* ================================================================== */
/* Rich scenario verification                                         */
/* ================================================================== */

#define VCHECK( x ) do { if( !task_check( !!(x), #x, __FILE__, __LINE__ ) ) return 1; } while(0)

static int cfc_verify_rich( const cfc_mp4_t *m, const cfc_scenario_t *sc, int expect_explicit )
{
    VCHECK( m && m->moof_count == 3 );
    VCHECK( sc->nfrag == 3 );
    /* Init entries: two per track, protected ones rewritten. */
    const cfc_entry_t *vv1 = cfc_find_entry( m, sc->vid, (uint32_t)sc->v_plain );
    const cfc_entry_t *vv2 = cfc_find_entry( m, sc->vid, (uint32_t)sc->v_cenc );
    const cfc_entry_t *aa1 = cfc_find_entry( m, sc->aud, (uint32_t)sc->a_plain );
    const cfc_entry_t *aa2 = cfc_find_entry( m, sc->aud, (uint32_t)sc->a_cenc );
    VCHECK( vv1 && vv1->type == CFC_CC( 'a', 'v', 'c', '1' ) && !vv1->has_sinf );
    VCHECK( aa1 && aa1->type == CFC_CC( 'm', 'p', '4', 'a' ) && !aa1->has_sinf );
    VCHECK( vv2 && vv2->type == CFC_CC( 'e', 'n', 'c', 'v' ) && vv2->has_sinf );
    VCHECK( aa2 && aa2->type == CFC_CC( 'e', 'n', 'c', 'a' ) && aa2->has_sinf );
    VCHECK( vv2->frma == CFC_CC( 'a', 'v', 'c', '1' ) );
    VCHECK( aa2->frma == CFC_CC( 'm', 'p', '4', 'a' ) );
    VCHECK( vv2->schm_type == CFC_CC( 'c', 'e', 'n', 'c' ) );
    VCHECK( aa2->schm_type == CFC_CC( 'c', 'e', 'n', 'c' ) );
    VCHECK( vv2->schm_version == 0x00010000u && aa2->schm_version == 0x00010000u );
    VCHECK( vv2->has_tenc && aa2->has_tenc );
    VCHECK( ( vv2->protect_byte & 0x80 ) && vv2->iv_size == 8 );
    VCHECK( ( aa2->protect_byte & 0x80 ) && aa2->iv_size == 8 );
    VCHECK( memcmp( vv2->kid, sc->kid_v, 16 ) == 0 );
    VCHECK( memcmp( aa2->kid, sc->kid_a, 16 ) == 0 );
    /* Codec configuration preserved inside the protected entries. */
    {
        static const uint8_t sps[] = { 0x67,0x42,0xc0,0x0a,0xda,0x7b };
        static const uint8_t pps[] = { 0x68,0xce,0x0f,0xc8 };
        VCHECK( vv2->has_avcc );
        VCHECK( cfc_memmem( m->data + vv2->off, vv2->size, sps, sizeof(sps) ) );
        VCHECK( cfc_memmem( m->data + vv2->off, vv2->size, pps, sizeof(pps) ) );
        VCHECK( aa2->has_esds );
        static const uint8_t asc[] = { 0x11, 0x90 }; /* AAC-LC 48kHz stereo */
        VCHECK( cfc_memmem( m->data + aa2->off, aa2->size, asc, sizeof(asc) ) );
    }
    if( expect_explicit )
        VCHECK( m->trex_count >= 2 );

    for( size_t fi = 0; fi < sc->nfrag; ++fi )
    {
        VCHECK( fi < m->moof_count );
        const cfc_moof_t *mo = &m->moofs[fi];
        const cfc_efrag_t *ef = &sc->frag[fi];
        /* Every moof is immediately followed by its mdat and the pair is
         * contiguous; this proves the auxiliary box sizes are included in
         * the moof size. */
        VCHECK( mo->mdat_off != UINT64_MAX );
        VCHECK( mo->mdat_off == mo->off + mo->size );
        for( size_t ti = 0; ti < ef->n; ++ti )
        {
            const cfc_etraf_t *et = &ef->t[ti];
            cfc_traf_t *t = cfc_moof_traf( (cfc_moof_t *)mo, et->tid );
            VCHECK( t );
            VCHECK( t->has_senc && t->has_saiz && t->has_saio );
            /* Description association: protected entry index 2. */
            VCHECK( t->desc_present && t->desc_index == (uint32_t)( et->tid == sc->vid ? sc->v_cenc : sc->a_cenc ) );
            if( expect_explicit )
            {
                VCHECK( t->base_present && !t->default_base_is_moof );
                VCHECK( t->base_offset > mo->off + mo->size ); /* points into/after mdat header */
            }
            else
            {
                VCHECK( t->default_base_is_moof && !t->base_present );
            }
            uint32_t total = 0;
            for( size_t ri = 0; ri < t->run_count; ++ri )
                total += t->runs[ri].count;
            VCHECK( total == et->n );
            VCHECK( t->senc_count == et->n );
            int any_sub = 0;
            for( size_t i = 0; i < et->n; ++i )
                if( et->s[i].nsub ) any_sub = 1;
            VCHECK( ( t->senc_flags & 0x2 ) == (uint32_t)( any_sub ? 0x2 : 0 ) );
            /* saiz consistency. */
            for( size_t i = 0; i < et->n; ++i )
            {
                uint32_t rec_size = 8 + ( any_sub ? ( 2u + 6u * et->s[i].nsub ) : 0u );
                if( t->saiz_uniform )
                    VCHECK( t->saiz_default == (uint8_t)rec_size );
                else
                    VCHECK( t->saiz_sizes[i] == (uint8_t)rec_size );
            }
            /* saio: exactly one entry pointing at the first IV of senc. */
            VCHECK( t->saio_count == 1 );
            uint64_t saio_target = mo->off + t->saio_offs[0];
            VCHECK( saio_target == t->senc_off + 16 );
            VCHECK( memcmp( m->data + saio_target, et->s[0].iv, 8 ) == 0 );
            /* Walk runs in decode order and check every record, timestamp,
             * flag and the actual ciphertext at the trun-addressed position. */
            uint32_t si = 0;
            uint64_t dts_cursor = t->has_tfdt ? t->tfdt : et->s[0].dts;
            for( size_t ri = 0; ri < t->run_count; ++ri )
            {
                const cfc_trun_t *r = &t->runs[ri];
                for( uint32_t i = 0; i < r->count; ++i, ++si )
                {
                    const cfc_esample_t *e = &et->s[si];
                    VCHECK( si < t->rec_count );
                    const cfc_senc_rec_t *rec = &t->recs[si];
                    VCHECK( memcmp( rec->iv, e->iv, 8 ) == 0 );
                    VCHECK( rec->sub_count == e->nsub );
                    for( uint16_t j = 0; j < e->nsub; ++j )
                    {
                        VCHECK( rec->clear[j] == e->clear[j] );
                        VCHECK( rec->enc[j]   == e->enc[j] );
                    }
                    /* Effective size and address -> original ciphertext. */
                    uint32_t eff_size = cfc_eff_size( r, t, m, i );
                    VCHECK( eff_size == e->len );
                    uint64_t addr = cfc_sample_file_offset( m, mo, t, r, i );
                    VCHECK( addr + e->len <= m->n );
                    VCHECK( addr >= mo->mdat_payload );
                    VCHECK( memcmp( m->data + addr, e->data, e->len ) == 0 );
                    /* Timing: durations and DTS/CTS.  The expected duration
                     * of a sample is the DTS gap to the next sample in the
                     * same fragment; the last sample uses the flush delta. */
                    uint32_t eff_dur = cfc_eff_dur( r, t, m, i );
                    uint32_t want_dur = ( si + 1 < et->n )
                        ? (uint32_t)( et->s[si + 1].dts - e->dts )
                        : et->last_dur;
                    VCHECK( eff_dur == want_dur );
                    if( t->has_tfdt )
                    {
                        VCHECK( dts_cursor == e->dts );
                        dts_cursor += eff_dur;
                        int32_t cto = cfc_eff_cto( r, i );
                        VCHECK( (uint64_t)( e->cts - e->dts ) == (uint64_t)(int64_t)cto );
                    }
                    /* Sample flags: non-sync bit (bit 16 of the 32-bit flags). */
                    uint32_t eff_flags = cfc_eff_flags( r, t, m, i );
                    int parsed_non_sync = ( eff_flags >> 16 ) & 1u;
                    VCHECK( parsed_non_sync == ( e->non_sync ? 1 : 0 ) );
                }
            }
            VCHECK( si == et->n );
        }
        /* Sparse fragment: the absent track must have no traf. */
        if( fi == 1 )
            VCHECK( cfc_moof_traf( (cfc_moof_t *)mo, sc->aud ) == NULL );
        if( fi == 2 )
            VCHECK( cfc_moof_traf( (cfc_moof_t *)mo, sc->vid ) == NULL );
    }
    return 0;
}

/* ================================================================== */
/* Cases: protection group                                            */
/* ================================================================== */

static int case_protection_init_boxes( void )
{
    const char *path = ".task-build/cenc-protect.mp4";
    struct cfc_sink sink;
    memset( &sink, 0, sizeof(sink) );
    sink.fp = fopen( path, "wb" );
    TASK_CHECK( sink.fp );
    lsmash_root_t *root = lsmash_create_root();
    TASK_CHECK( root );
    lsmash_file_parameters_t fp;
    cfc_params( &fp, &sink, 0, ISOM_BRAND_TYPE_ISO6 );
    TASK_CHECK( lsmash_set_file( root, &fp ) );
    lsmash_movie_parameters_t mv;
    lsmash_initialize_movie_parameters( &mv );
    mv.timescale = 1000;
    TASK_CHECK( lsmash_set_movie_parameters( root, &mv ) == 0 );

    uint32_t vid = cfc_create_video_track( root );
    uint32_t aud = cfc_create_audio_track( root );
    TASK_CHECK( vid && aud );
    int v1 = cfc_add_avc1( root, vid );
    int v2 = cfc_add_avc1( root, vid );
    int a1 = cfc_add_mp4a( root, aud );
    int a2 = cfc_add_mp4a( root, aud );
    TASK_CHECK( v1 == 1 && v2 == 2 && a1 == 1 && a2 == 2 );

    uint8_t kv[16], ka[16], bad[16];
    for( int i = 0; i < 16; ++i ) { kv[i] = (uint8_t)( 0x30 + i ); ka[i] = (uint8_t)( 0x70 + i ); bad[i] = (uint8_t)~kv[i]; }
    /* Invalid parameters. */
    TASK_CHECK( lsmash_set_cenc_protection( NULL, vid, v2, kv ) < 0 );
    TASK_CHECK( lsmash_set_cenc_protection( root, 0, v2, kv ) < 0 );
    TASK_CHECK( lsmash_set_cenc_protection( root, vid, 0, kv ) < 0 );
    TASK_CHECK( lsmash_set_cenc_protection( root, vid, v2, NULL ) < 0 );
    TASK_CHECK( lsmash_set_cenc_protection( root, vid, 99, kv ) < 0 );
    /* Unsupported codec mode: an mp4v entry. */
    {
        lsmash_video_summary_t *mp = (lsmash_video_summary_t *)lsmash_create_summary( LSMASH_SUMMARY_TYPE_VIDEO );
        TASK_CHECK( mp );
        mp->sample_type = ISOM_CODEC_TYPE_MP4V_VIDEO;
        mp->width = 8; mp->height = 8;
        int mv_idx = lsmash_add_sample_entry( root, vid, (lsmash_summary_t *)mp );
        lsmash_cleanup_summary( (lsmash_summary_t *)mp );
        if( mv_idx > 0 )
            TASK_CHECK( lsmash_set_cenc_protection( root, vid, (uint32_t)mv_idx, kv ) < 0 );
    }
    /* Valid configuration and idempotent duplicate. */
    TASK_CHECK( lsmash_set_cenc_protection( root, vid, (uint32_t)v2, kv ) == 0 );
    TASK_CHECK( lsmash_set_cenc_protection( root, aud, (uint32_t)a2, ka ) == 0 );
    TASK_CHECK( lsmash_set_cenc_protection( root, vid, (uint32_t)v2, kv ) == 0 );
    /* Different KID must be refused and leave the original in place. */
    TASK_CHECK( lsmash_set_cenc_protection( root, vid, (uint32_t)v2, bad ) < 0 );

    TASK_CHECK( lsmash_create_fragment_movie( root ) == 0 );
    /* The initialization segment is now output: configuring even the same
     * KID afterwards must be refused. */
    TASK_CHECK( lsmash_set_cenc_protection( root, vid, (uint32_t)v2, kv ) < 0 );
    /* One protected video sample per track so the fragment chain is exercised. */
    {
        lsmash_sample_t *s = lsmash_create_sample( 8 );
        TASK_CHECK( s );
        memset( s->data, 0x5a, 8 );
        s->index = (uint32_t)v2; s->dts = 0; s->cts = 0;
        s->prop.ra_flags = ISOM_SAMPLE_RANDOM_ACCESS_FLAG_SYNC;
        lsmash_cenc_sample_info_t info;
        memset( &info, 0, sizeof(info) );
        memset( info.iv, 0x11, 8 );
        TASK_CHECK( lsmash_append_cenc_sample( root, vid, s, &info ) == 0 );
        /* The description has accepted a sample: re-configuring it is refused. */
        TASK_CHECK( lsmash_set_cenc_protection( root, vid, (uint32_t)v2, kv ) < 0 );
    }
    {
        lsmash_sample_t *s = lsmash_create_sample( 8 );
        TASK_CHECK( s );
        memset( s->data, 0x5b, 8 );
        s->index = (uint32_t)a2; s->dts = 0; s->cts = 0;
        s->prop.ra_flags = ISOM_SAMPLE_RANDOM_ACCESS_FLAG_SYNC;
        lsmash_cenc_sample_info_t info;
        memset( &info, 0, sizeof(info) );
        memset( info.iv, 0x22, 8 );
        TASK_CHECK( lsmash_append_cenc_sample( root, aud, s, &info ) == 0 );
        TASK_CHECK( lsmash_flush_pooled_samples( root, aud, 1024 ) == 0 );
    }
    TASK_CHECK( lsmash_flush_pooled_samples( root, vid, 40 ) == 0 );
    TASK_CHECK( lsmash_finish_movie( root, NULL ) == 0 );
    lsmash_destroy_root( root );
    TASK_CHECK( fclose( sink.fp ) == 0 );

    cfc_mp4_t *m = cfc_mp4_parse( path );
    TASK_CHECK( m );
    const cfc_entry_t *e = cfc_find_entry( m, vid, (uint32_t)v2 );
    TASK_CHECK( e && e->has_tenc );
    TASK_CHECK( memcmp( e->kid, kv, 16 ) == 0 ); /* refused different KID did not stick */
    const cfc_entry_t *ea = cfc_find_entry( m, aud, (uint32_t)a2 );
    TASK_CHECK( ea && memcmp( ea->kid, ka, 16 ) == 0 );
    cfc_mp4_free( m );
    return 0;
}

/* ================================================================== */
/* Cases: association group                                           */
/* ================================================================== */

static int case_association_records( void )
{
    cfc_scenario_t sc;
    TASK_CHECK( cfc_build_rich( ".task-build/cenc-assoc.mp4", ISOM_BRAND_TYPE_ISO6, 0, &sc ) == 0 );
    cfc_mp4_t *m = cfc_mp4_parse( ".task-build/cenc-assoc.mp4" );
    TASK_CHECK( m );
    int rc = cfc_verify_rich( m, &sc, 0 );
    cfc_mp4_free( m );
    cfc_scenario_free( &sc );
    TASK_CHECK( rc == 0 );
    return 0;
}

/* ================================================================== */
/* Cases: offsets group                                               */
/* ================================================================== */

static int case_offsets_iso6( void )
{
    cfc_scenario_t sc;
    TASK_CHECK( cfc_build_rich( ".task-build/cenc-off-iso6.mp4", ISOM_BRAND_TYPE_ISO6, 0, &sc ) == 0 );
    cfc_mp4_t *m = cfc_mp4_parse( ".task-build/cenc-off-iso6.mp4" );
    TASK_CHECK( m );
    /* The rich verifier already checks every saio/trun target and payload;
     * additionally assert the raw saio arithmetic the fixed consumer uses. */
    int extra = 0;
    for( size_t fi = 0; fi < m->moof_count; ++fi )
    {
        cfc_moof_t *mo = &m->moofs[fi];
        for( size_t ti = 0; ti < mo->traf_count; ++ti )
        {
            cfc_traf_t *t = &mo->trafs[ti];
            if( !t->has_saio )
                continue;
            TASK_CHECK( t->saio_count == 1 );
            uint64_t target = mo->off + t->saio_offs[0];
            TASK_CHECK( target == t->senc_off + 16 );
            TASK_CHECK( target < m->n );
            /* Every trun data offset must resolve inside its paired mdat. */
            for( size_t ri = 0; ri < t->run_count; ++ri )
            {
                const cfc_trun_t *r = &t->runs[ri];
                for( uint32_t i = 0; i < r->count; ++i )
                {
                    uint64_t a = cfc_sample_file_offset( m, mo, t, r, i );
                    uint32_t sz = cfc_eff_size( r, t, m, i );
                    TASK_CHECK( a >= mo->mdat_payload );
                    TASK_CHECK( a + sz <= m->n );
                    TASK_CHECK( a + sz <= mo->mdat_off + 8 + 0x100000 ); /* inside this mdat-ish region */
                    extra++;
                }
            }
        }
    }
    TASK_CHECK( extra == 18 ); /* 6+5 video/audio in frag0, 3 sparse video, 4 tail audio */
    int rc = cfc_verify_rich( m, &sc, 0 );
    cfc_mp4_free( m );
    cfc_scenario_free( &sc );
    TASK_CHECK( rc == 0 );
    return 0;
}

static int case_offsets_explicit_base( void )
{
    cfc_scenario_t sc;
    /* Brand 'isom' (version 1) makes L-SMASH choose explicit base data
     * offsets instead of default-base-is-moof. */
    TASK_CHECK( cfc_build_rich( ".task-build/cenc-off-explicit.mp4", ISOM_BRAND_TYPE_ISOM, 0, &sc ) == 0 );
    cfc_mp4_t *m = cfc_mp4_parse( ".task-build/cenc-off-explicit.mp4" );
    TASK_CHECK( m );
    int rc = cfc_verify_rich( m, &sc, 1 );
    /* Explicit mode has no tfdt; the verifier skips absolute DTS checks. */
    cfc_mp4_free( m );
    cfc_scenario_free( &sc );
    TASK_CHECK( rc == 0 );
    return 0;
}

static int case_offsets_indexed_random_access( void )
{
    /* Seekable output with INDEX exercises the mfra/tfra random-access
     * address bookkeeping through the same moof-size flow. */
    cfc_scenario_t sc;
    TASK_CHECK( cfc_build_rich( ".task-build/cenc-off-idx.mp4", ISOM_BRAND_TYPE_ISO6, 1, &sc ) == 0 );
    cfc_mp4_t *m = cfc_mp4_parse( ".task-build/cenc-off-idx.mp4" );
    TASK_CHECK( m );
    TASK_CHECK( m->mfra_count >= 1 );
    /* Every emitted moof start must appear as a tfra moof_offset value
     * inside the mfra box bytes. */
    for( size_t fi = 0; fi < m->moof_count; ++fi )
    {
        uint8_t pat[4];
        pat[0] = (uint8_t)( m->moofs[fi].off >> 24 );
        pat[1] = (uint8_t)( m->moofs[fi].off >> 16 );
        pat[2] = (uint8_t)( m->moofs[fi].off >> 8 );
        pat[3] = (uint8_t)m->moofs[fi].off;
        int found = 0;
        for( size_t mi = 0; mi < m->mfra_count && !found; ++mi )
        {
            uint64_t lo = m->mfra_offs[mi];
            cfc_box_t mb;
            uint64_t hi = lo + ( cfc_box_at( m, lo, m->n, &mb ) ? mb.size : 0 );
            if( hi > m->n ) hi = m->n;
            found = cfc_memmem( m->data + lo, hi - lo, pat, 4 );
        }
        TASK_CHECK( found );
    }
    int rc = cfc_verify_rich( m, &sc, 0 );
    cfc_mp4_free( m );
    cfc_scenario_free( &sc );
    TASK_CHECK( rc == 0 );
    return 0;
}

/* ================================================================== */
/* Cases: lifecycle group                                             */
/* ================================================================== */

static int case_lifecycle_reject_then_continue( void )
{
    const char *path = ".task-build/cenc-life-reject.mp4";
    struct cfc_sink sink;
    memset( &sink, 0, sizeof(sink) );
    sink.fp = fopen( path, "wb" );
    TASK_CHECK( sink.fp );
    lsmash_root_t *root = lsmash_create_root();
    TASK_CHECK( root );
    lsmash_file_parameters_t fp;
    cfc_params( &fp, &sink, 0, ISOM_BRAND_TYPE_ISO6 );
    TASK_CHECK( lsmash_set_file( root, &fp ) );
    lsmash_movie_parameters_t mv;
    lsmash_initialize_movie_parameters( &mv );
    mv.timescale = 1000;
    TASK_CHECK( lsmash_set_movie_parameters( root, &mv ) == 0 );
    uint32_t vid = cfc_create_video_track( root );
    int e1 = cfc_add_avc1( root, vid );
    int e2 = cfc_add_avc1( root, vid );
    TASK_CHECK( vid && e1 == 1 && e2 == 2 );
    uint8_t kid[16];
    for( int i = 0; i < 16; ++i ) kid[i] = (uint8_t)( 0x80 + i );
    TASK_CHECK( lsmash_set_cenc_protection( root, vid, (uint32_t)e2, kid ) == 0 );
    TASK_CHECK( lsmash_create_fragment_movie( root ) == 0 );

    /* --- a battery of invalid calls; none may take over a sample --- */
    lsmash_cenc_sample_info_t info;
    memset( &info, 0, sizeof(info) );
    lsmash_sample_t *bad = lsmash_create_sample( 8 );
    TASK_CHECK( bad );
    memset( bad->data, 0xee, 8 );
    bad->index = (uint32_t)e2; bad->dts = 0; bad->cts = 0;
    TASK_CHECK( lsmash_append_cenc_sample( root, vid, bad, NULL ) < 0 );
    /* info with subsample count but no array. */
    memset( &info, 0, sizeof(info) );
    info.subsample_count = 1;
    TASK_CHECK( lsmash_append_cenc_sample( root, vid, bad, &info ) < 0 );
    /* length sum mismatch. */
    lsmash_cenc_subsample_t ss_bad[1] = { { 100, 0 } };
    info.subsample_count = 1; info.subsamples = ss_bad;
    TASK_CHECK( lsmash_append_cenc_sample( root, vid, bad, &info ) < 0 );
    /* record too large for saiz (41 subsamples -> 256 bytes). */
    lsmash_sample_t *big = lsmash_create_sample( 246 );
    TASK_CHECK( big );
    memset( big->data, 0xdd, 246 );
    big->index = (uint32_t)e2; big->dts = 0; big->cts = 0;
    lsmash_cenc_subsample_t ss_many[41];
    for( int i = 0; i < 41; ++i ) { ss_many[i].clear_bytes = 0; ss_many[i].encrypted_bytes = 6; }
    info.subsample_count = 41; info.subsamples = ss_many;
    TASK_CHECK( lsmash_append_cenc_sample( root, vid, big, &info ) < 0 );
    lsmash_delete_sample( big ); /* rejected: ownership stayed with us */
    /* CENC entry targeting the plain description. */
    lsmash_sample_t *plain_target = lsmash_create_sample( 8 );
    TASK_CHECK( plain_target );
    memset( plain_target->data, 0xcc, 8 );
    plain_target->index = (uint32_t)e1; plain_target->dts = 0; plain_target->cts = 0;
    memset( &info, 0, sizeof(info) );
    memset( info.iv, 0x01, 8 );
    TASK_CHECK( lsmash_append_cenc_sample( root, vid, plain_target, &info ) < 0 );
    lsmash_delete_sample( plain_target );
    /* Plain append into the protected description is forbidden. */
    bad->index = (uint32_t)e2;
    TASK_CHECK( lsmash_append_sample( root, vid, bad ) < 0 );
    lsmash_delete_sample( bad ); /* the failed plain append also kept ownership */

    /* --- legal continuation: two protected samples, whole + subs --- */
    lsmash_cenc_subsample_t ss_ok[1] = { { 3, 5 } };
    lsmash_sample_t *ok1 = lsmash_create_sample( 8 );
    TASK_CHECK( ok1 );
    for( int i = 0; i < 8; ++i ) ok1->data[i] = (uint8_t)( 0x10 + i );
    ok1->index = (uint32_t)e2; ok1->dts = 0; ok1->cts = 0;
    ok1->prop.ra_flags = ISOM_SAMPLE_RANDOM_ACCESS_FLAG_SYNC;
    memset( &info, 0, sizeof(info) );
    memset( info.iv, 0x91, 8 );
    TASK_CHECK( lsmash_append_cenc_sample( root, vid, ok1, &info ) == 0 );
    lsmash_sample_t *ok2 = lsmash_create_sample( 8 );
    TASK_CHECK( ok2 );
    for( int i = 0; i < 8; ++i ) ok2->data[i] = (uint8_t)( 0x20 + i );
    ok2->index = (uint32_t)e2; ok2->dts = 40; ok2->cts = 40;
    ok2->prop.ra_flags = ISOM_SAMPLE_RANDOM_ACCESS_FLAG_SYNC;
    info.subsample_count = 1; info.subsamples = ss_ok;
    memcpy( info.iv, (uint8_t[]){ 0x92,0,0,0,0,0,0,0 }, 8 );
    TASK_CHECK( lsmash_append_cenc_sample( root, vid, ok2, &info ) == 0 );
    TASK_CHECK( lsmash_flush_pooled_samples( root, vid, 40 ) == 0 );
    TASK_CHECK( lsmash_finish_movie( root, NULL ) == 0 );
    lsmash_destroy_root( root );
    TASK_CHECK( fclose( sink.fp ) == 0 );

    size_t n = 0;
    uint8_t *file = cfc_read_file( path, &n );
    TASK_CHECK( file );
    /* Rejected payload markers must not have reached the output. */
    static const uint8_t ee[8] = { 0xee,0xee,0xee,0xee,0xee,0xee,0xee,0xee };
    static const uint8_t dd[8] = { 0xdd,0xdd,0xdd,0xdd,0xdd,0xdd,0xdd,0xdd };
    static const uint8_t cc[8] = { 0xcc,0xcc,0xcc,0xcc,0xcc,0xcc,0xcc,0xcc };
    TASK_CHECK( !cfc_memmem( file, n, ee, sizeof(ee) ) );
    TASK_CHECK( !cfc_memmem( file, n, dd, sizeof(dd) ) );
    TASK_CHECK( !cfc_memmem( file, n, cc, sizeof(cc) ) );
    /* Legal ciphertext present. */
    static const uint8_t ok1pat[8] = { 0x10,0x11,0x12,0x13,0x14,0x15,0x16,0x17 };
    static const uint8_t ok2pat[8] = { 0x20,0x21,0x22,0x23,0x24,0x25,0x26,0x27 };
    TASK_CHECK( cfc_memmem( file, n, ok1pat, sizeof(ok1pat) ) );
    TASK_CHECK( cfc_memmem( file, n, ok2pat, sizeof(ok2pat) ) );
    free( file );

    cfc_mp4_t *m = cfc_mp4_parse( path );
    TASK_CHECK( m && m->moof_count == 1 );
    cfc_traf_t *t = cfc_moof_traf( &m->moofs[0], vid );
    TASK_CHECK( t && t->senc_count == 2 && t->rec_count == 2 );
    TASK_CHECK( t->recs[0].sub_count == 0 );
    TASK_CHECK( t->recs[1].sub_count == 1 && t->recs[1].clear[0] == 3 && t->recs[1].enc[0] == 5 );
    TASK_CHECK( t->recs[0].iv[0] == 0x91 && t->recs[1].iv[0] == 0x92 );
    cfc_mp4_free( m );
    return 0;
}

static int case_lifecycle_caller_rewrite( void )
{
    const char *path = ".task-build/cenc-life-rewrite.mp4";
    struct cfc_sink sink;
    memset( &sink, 0, sizeof(sink) );
    sink.fp = fopen( path, "wb" );
    TASK_CHECK( sink.fp );
    lsmash_root_t *root = lsmash_create_root();
    TASK_CHECK( root );
    lsmash_file_parameters_t fp;
    cfc_params( &fp, &sink, 0, ISOM_BRAND_TYPE_ISO6 );
    TASK_CHECK( lsmash_set_file( root, &fp ) );
    lsmash_movie_parameters_t mv;
    lsmash_initialize_movie_parameters( &mv );
    mv.timescale = 1000;
    TASK_CHECK( lsmash_set_movie_parameters( root, &mv ) == 0 );
    uint32_t vid = cfc_create_video_track( root );
    int e2 = cfc_add_avc1( root, vid );
    TASK_CHECK( vid && e2 == 1 ); /* only one entry here */

    uint8_t kid_orig[16];
    for( int i = 0; i < 16; ++i ) kid_orig[i] = (uint8_t)( 0x60 + i );
    TASK_CHECK( lsmash_set_cenc_protection( root, vid, (uint32_t)e2, kid_orig ) == 0 );
    TASK_CHECK( lsmash_create_fragment_movie( root ) == 0 );

    uint8_t iv_orig[8] = { 0x77,0x01,0x02,0x03,0x04,0x05,0x06,0x07 };
    lsmash_cenc_subsample_t subs_orig[2] = { { 3, 5 }, { 2, 7 } };
    lsmash_cenc_subsample_t subs_copy[2];
    memcpy( subs_copy, subs_orig, sizeof(subs_orig) );
    lsmash_cenc_sample_info_t info;
    memset( &info, 0, sizeof(info) );
    memcpy( info.iv, iv_orig, 8 );
    info.subsample_count = 2;
    info.subsamples = subs_copy;
    lsmash_sample_t *s = lsmash_create_sample( 17 );
    TASK_CHECK( s );
    for( int i = 0; i < 17; ++i ) s->data[i] = (uint8_t)( 0x40 + i );
    s->index = (uint32_t)e2; s->dts = 0; s->cts = 0;
    s->prop.ra_flags = ISOM_SAMPLE_RANDOM_ACCESS_FLAG_SYNC;
    TASK_CHECK( lsmash_append_cenc_sample( root, vid, s, &info ) == 0 );

    /* Immediately rewrite every caller-owned buffer. */
    memset( kid_orig, 0x00, sizeof(kid_orig) );
    memset( info.iv, 0x00, sizeof(info.iv) );
    info.subsample_count = 0xFFFF;
    memset( subs_copy, 0xcc, sizeof(subs_copy) );
    memset( &info, 0xef, sizeof(info) );

    TASK_CHECK( lsmash_flush_pooled_samples( root, vid, 40 ) == 0 );
    TASK_CHECK( lsmash_finish_movie( root, NULL ) == 0 );
    lsmash_destroy_root( root );
    TASK_CHECK( fclose( sink.fp ) == 0 );

    cfc_mp4_t *m = cfc_mp4_parse( path );
    TASK_CHECK( m );
    const cfc_entry_t *en = cfc_find_entry( m, vid, (uint32_t)e2 );
    TASK_CHECK( en && en->has_tenc );
    uint8_t kid_want[16];
    for( int i = 0; i < 16; ++i ) kid_want[i] = (uint8_t)( 0x60 + i );
    TASK_CHECK( memcmp( en->kid, kid_want, 16 ) == 0 );
    cfc_traf_t *t = cfc_moof_traf( &m->moofs[0], vid );
    TASK_CHECK( t && t->senc_count == 1 && t->rec_count == 1 );
    TASK_CHECK( memcmp( t->recs[0].iv, iv_orig, 8 ) == 0 );
    TASK_CHECK( t->recs[0].sub_count == 2 );
    TASK_CHECK( t->recs[0].clear[0] == 3 && t->recs[0].enc[0] == 5 );
    TASK_CHECK( t->recs[0].clear[1] == 2 && t->recs[0].enc[1] == 7 );
    cfc_mp4_free( m );
    return 0;
}

static int case_lifecycle_repeated_flush_destroy( void )
{
    /* Repeated and empty flushes must not create ghost records. */
    const char *path = ".task-build/cenc-life-flush.mp4";
    struct cfc_sink sink;
    memset( &sink, 0, sizeof(sink) );
    sink.fp = fopen( path, "wb" );
    TASK_CHECK( sink.fp );
    lsmash_root_t *root = lsmash_create_root();
    TASK_CHECK( root );
    lsmash_file_parameters_t fp;
    cfc_params( &fp, &sink, 0, ISOM_BRAND_TYPE_ISO6 );
    TASK_CHECK( lsmash_set_file( root, &fp ) );
    lsmash_movie_parameters_t mv;
    lsmash_initialize_movie_parameters( &mv );
    mv.timescale = 1000;
    TASK_CHECK( lsmash_set_movie_parameters( root, &mv ) == 0 );
    uint32_t vid = cfc_create_video_track( root );
    int e = cfc_add_avc1( root, vid );
    TASK_CHECK( vid && e == 1 );
    uint8_t kid[16] = { 0x0f };
    TASK_CHECK( lsmash_set_cenc_protection( root, vid, (uint32_t)e, kid ) == 0 );
    TASK_CHECK( lsmash_create_fragment_movie( root ) == 0 );
    for( unsigned i = 0; i < 3; ++i )
    {
        lsmash_sample_t *s = lsmash_create_sample( 6 );
        TASK_CHECK( s );
        memset( s->data, (int)( 0x70 + i ), 6 );
        s->index = (uint32_t)e; s->dts = i * 40; s->cts = i * 40;
        s->prop.ra_flags = ISOM_SAMPLE_RANDOM_ACCESS_FLAG_SYNC;
        lsmash_cenc_sample_info_t info;
        memset( &info, 0, sizeof(info) );
        info.iv[0] = (uint8_t)( 0x30 + i );
        TASK_CHECK( lsmash_append_cenc_sample( root, vid, s, &info ) == 0 );
        TASK_CHECK( lsmash_flush_pooled_samples( root, vid, 40 ) == 0 );
        /* Redundant flushes with no new samples. */
        TASK_CHECK( lsmash_flush_pooled_samples( root, vid, 40 ) == 0 );
    }
    /* Flushing a track absent from this fragment is a no-op success. */
    TASK_CHECK( lsmash_flush_pooled_samples( root, 999999, 100 ) == 0 );
    TASK_CHECK( lsmash_finish_movie( root, NULL ) == 0 );
    lsmash_destroy_root( root );
    TASK_CHECK( fclose( sink.fp ) == 0 );
    cfc_mp4_t *m = cfc_mp4_parse( path );
    TASK_CHECK( m && m->moof_count == 1 );
    cfc_traf_t *t = cfc_moof_traf( &m->moofs[0], vid );
    TASK_CHECK( t && t->senc_count == 3 && t->rec_count == 3 );
    for( unsigned i = 0; i < 3; ++i )
        TASK_CHECK( t->recs[i].iv[0] == (uint8_t)( 0x30 + i ) );
    cfc_mp4_free( m );

    /* Half-finished fragment destruction must release CENC state and not
     * corrupt a subsequent independent file. */
    {
        struct cfc_sink s2;
        memset( &s2, 0, sizeof(s2) );
        s2.fp = fopen( ".task-build/cenc-life-half.mp4", "wb" );
        TASK_CHECK( s2.fp );
        lsmash_root_t *r2 = lsmash_create_root();
        TASK_CHECK( r2 );
        lsmash_file_parameters_t p2;
        cfc_params( &p2, &s2, 0, ISOM_BRAND_TYPE_ISO6 );
        TASK_CHECK( lsmash_set_file( r2, &p2 ) );
        lsmash_movie_parameters_t mv2;
        lsmash_initialize_movie_parameters( &mv2 );
        mv2.timescale = 1000;
        TASK_CHECK( lsmash_set_movie_parameters( r2, &mv2 ) == 0 );
        uint32_t v2 = cfc_create_video_track( r2 );
        int e2 = cfc_add_avc1( r2, v2 );
        TASK_CHECK( v2 && e2 == 1 );
        uint8_t k2[16] = { 0x55 };
        TASK_CHECK( lsmash_set_cenc_protection( r2, v2, (uint32_t)e2, k2 ) == 0 );
        TASK_CHECK( lsmash_create_fragment_movie( r2 ) == 0 );
        lsmash_sample_t *s = lsmash_create_sample( 4 );
        TASK_CHECK( s );
        memset( s->data, 0x42, 4 );
        s->index = (uint32_t)e2; s->dts = 0; s->cts = 0;
        lsmash_cenc_sample_info_t info;
        memset( &info, 0, sizeof(info) );
        memset( info.iv, 0x61, 8 );
        TASK_CHECK( lsmash_append_cenc_sample( r2, v2, s, &info ) == 0 );
        TASK_CHECK( lsmash_flush_pooled_samples( r2, v2, 40 ) == 0 );
        /* Destroy without finish_movie: auxiliary records and boxes are
         * released through the root teardown hook. */
        lsmash_destroy_root( r2 );
        TASK_CHECK( fclose( s2.fp ) == 0 );

        /* A fresh complete protected file in the same process. */
        cfc_scenario_t sc;
        TASK_CHECK( cfc_build_rich( ".task-build/cenc-life-after-half.mp4",
                                    ISOM_BRAND_TYPE_ISO6, 0, &sc ) == 0 );
        cfc_mp4_t *m2 = cfc_mp4_parse( ".task-build/cenc-life-after-half.mp4" );
        TASK_CHECK( m2 && m2->moof_count == 3 );
        int rc = cfc_verify_rich( m2, &sc, 0 );
        cfc_mp4_free( m2 );
        cfc_scenario_free( &sc );
        TASK_CHECK( rc == 0 );
    }
    return 0;
}

static int case_lifecycle_description_switch( void )
{
    const char *path = ".task-build/cenc-life-switch.mp4";
    struct cfc_sink sink;
    memset( &sink, 0, sizeof(sink) );
    sink.fp = fopen( path, "wb" );
    TASK_CHECK( sink.fp );
    lsmash_root_t *root = lsmash_create_root();
    TASK_CHECK( root );
    lsmash_file_parameters_t fp;
    cfc_params( &fp, &sink, 0, ISOM_BRAND_TYPE_ISO6 );
    TASK_CHECK( lsmash_set_file( root, &fp ) );
    lsmash_movie_parameters_t mv;
    lsmash_initialize_movie_parameters( &mv );
    mv.timescale = 1000;
    TASK_CHECK( lsmash_set_movie_parameters( root, &mv ) == 0 );
    uint32_t vid = cfc_create_video_track( root );
    int e_plain = cfc_add_avc1( root, vid );
    int e_cenc  = cfc_add_avc1( root, vid );
    TASK_CHECK( vid && e_plain == 1 && e_cenc == 2 );
    uint8_t kid[16];
    for( int i = 0; i < 16; ++i ) kid[i] = (uint8_t)( 0xa0 + i );
    TASK_CHECK( lsmash_set_cenc_protection( root, vid, (uint32_t)e_cenc, kid ) == 0 );
    TASK_CHECK( lsmash_create_fragment_movie( root ) == 0 );

    /* Fragment 0: plain description only (normal append path). */
    for( unsigned i = 0; i < 2; ++i )
    {
        lsmash_sample_t *s = lsmash_create_sample( 5 );
        TASK_CHECK( s );
        memset( s->data, (int)( 0x10 + i ), 5 );
        s->index = (uint32_t)e_plain;
        s->dts = i * 40; s->cts = i * 40;
        s->prop.ra_flags = ISOM_SAMPLE_RANDOM_ACCESS_FLAG_SYNC;
        TASK_CHECK( lsmash_append_sample( root, vid, s ) == 0 );
    }
    TASK_CHECK( lsmash_flush_pooled_samples( root, vid, 40 ) == 0 );
    /* Starting a new fragment resets the per-traf description lock. */
    TASK_CHECK( lsmash_create_fragment_movie( root ) == 0 );

    /* Fragment 1: protected description via the CENC entry. */
    for( unsigned i = 0; i < 2; ++i )
    {
        lsmash_sample_t *s = lsmash_create_sample( 7 );
        TASK_CHECK( s );
        for( int k = 0; k < 7; ++k ) s->data[k] = (uint8_t)( 0x60 + i * 7 + k );
        s->index = (uint32_t)e_cenc;
        s->dts = 80 + i * 40; s->cts = 80 + i * 40;
        s->prop.ra_flags = ISOM_SAMPLE_RANDOM_ACCESS_FLAG_SYNC;
        lsmash_cenc_sample_info_t info;
        memset( &info, 0, sizeof(info) );
        info.iv[0] = (uint8_t)( 0xc0 + i );
        TASK_CHECK( lsmash_append_cenc_sample( root, vid, s, &info ) == 0 );
    }
    /* In-fragment switch back to the plain description must be rejected
     * before the sample is taken over. */
    lsmash_sample_t *sw = lsmash_create_sample( 5 );
    TASK_CHECK( sw );
    memset( sw->data, 0x99, 5 );
    sw->index = (uint32_t)e_plain; sw->dts = 160; sw->cts = 160;
    TASK_CHECK( lsmash_append_sample( root, vid, sw ) < 0 );
    lsmash_delete_sample( sw );
    /* And a CENC append targeting the plain entry is rejected too. */
    lsmash_sample_t *sw2 = lsmash_create_sample( 5 );
    TASK_CHECK( sw2 );
    memset( sw2->data, 0x9a, 5 );
    sw2->index = (uint32_t)e_plain; sw2->dts = 160; sw2->cts = 160;
    lsmash_cenc_sample_info_t info;
    memset( &info, 0, sizeof(info) );
    memset( info.iv, 0x01, 8 );
    TASK_CHECK( lsmash_append_cenc_sample( root, vid, sw2, &info ) < 0 );
    lsmash_delete_sample( sw2 );
    /* A further legal protected sample keeps the fragment consistent. */
    {
        lsmash_sample_t *s = lsmash_create_sample( 7 );
        TASK_CHECK( s );
        for( int k = 0; k < 7; ++k ) s->data[k] = (uint8_t)( 0x80 + k );
        s->index = (uint32_t)e_cenc; s->dts = 160; s->cts = 160;
        s->prop.ra_flags = ISOM_SAMPLE_RANDOM_ACCESS_FLAG_SYNC;
        lsmash_cenc_sample_info_t ci;
        memset( &ci, 0, sizeof(ci) );
        ci.iv[0] = 0xc2;
        TASK_CHECK( lsmash_append_cenc_sample( root, vid, s, &ci ) == 0 );
    }
    TASK_CHECK( lsmash_flush_pooled_samples( root, vid, 40 ) == 0 );
    TASK_CHECK( lsmash_finish_movie( root, NULL ) == 0 );
    lsmash_destroy_root( root );
    TASK_CHECK( fclose( sink.fp ) == 0 );

    cfc_mp4_t *m = cfc_mp4_parse( path );
    TASK_CHECK( m && m->moof_count == 2 );
    const cfc_entry_t *ep = cfc_find_entry( m, vid, (uint32_t)e_plain );
    const cfc_entry_t *ec = cfc_find_entry( m, vid, (uint32_t)e_cenc );
    TASK_CHECK( ep && ep->type == CFC_CC( 'a', 'v', 'c', '1' ) && !ep->has_sinf );
    TASK_CHECK( ec && ec->type == CFC_CC( 'e', 'n', 'c', 'v' ) && ec->has_sinf );
    cfc_traf_t *t0 = cfc_moof_traf( &m->moofs[0], vid );
    cfc_traf_t *t1 = cfc_moof_traf( &m->moofs[1], vid );
    TASK_CHECK( t0 && !t0->has_senc && t0->desc_present == 0 ); /* uses trex default 1 */
    TASK_CHECK( t1 && t1->has_senc && t1->senc_count == 3 && t1->desc_index == (uint32_t)e_cenc );
    TASK_CHECK( t1->recs[0].iv[0] == 0xc0 && t1->recs[1].iv[0] == 0xc1 && t1->recs[2].iv[0] == 0xc2 );
    /* Plain fragment payload verifies through its trun addresses. */
    {
        uint32_t si = 0;
        for( size_t ri = 0; ri < t0->run_count; ++ri )
            for( uint32_t i = 0; i < t0->runs[ri].count; ++i, ++si )
            {
                uint64_t a = cfc_sample_file_offset( m, &m->moofs[0], t0, &t0->runs[ri], i );
                uint32_t sz = cfc_eff_size( &t0->runs[ri], t0, m, i );
                TASK_CHECK( a + sz <= m->n );
                uint8_t want = (uint8_t)( 0x10 + si );
                TASK_CHECK( m->data[a] == want );
            }
        TASK_CHECK( si == 2 );
    }
    cfc_mp4_free( m );
    return 0;
}

/* ================================================================== */
/* Registration (driver.c iterates task_cases)                         */
/* ================================================================== */

const struct task_case task_cases[] =
{
    { "protection",  "init_cenc_boxes_and_policy",        case_protection_init_boxes },
    { "association", "rich_records_and_identity",         case_association_records },
    { "offsets",     "saio_trun_iso6_addresses",          case_offsets_iso6 },
    { "offsets",     "explicit_base_addresses",           case_offsets_explicit_base },
    { "offsets",     "indexed_random_access",             case_offsets_indexed_random_access },
    { "lifecycle",   "reject_then_legal_continuation",    case_lifecycle_reject_then_continue },
    { "lifecycle",   "caller_arrays_are_copied",          case_lifecycle_caller_rewrite },
    { "lifecycle",   "repeated_flush_and_half_destroy",   case_lifecycle_repeated_flush_destroy },
    { "lifecycle",   "description_switch_across_fragments", case_lifecycle_description_switch },
};

const size_t task_case_count = sizeof( task_cases ) / sizeof( task_cases[0] );
