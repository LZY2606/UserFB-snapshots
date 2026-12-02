/*****************************************************************************
 * core/cenc.c
 *****************************************************************************
 * CENC passthrough encapsulation for L-SMASH fragmented MP4 muxing.
 *
 * This module is deliberately a thin encapsulation layer on top of the
 * existing multi-track append / pool / flush / fragment output chain:
 *
 *   - lsmash_set_cenc_protection() records the CENC configuration of one
 *     avc1/mp4a sample description (KID and the original codec fourcc).
 *   - lsmash_append_cenc_sample() validates and copies the per-sample
 *     auxiliary information, then hands the sample to the ordinary
 *     lsmash_append_sample() chain (ownership semantics are unchanged).
 *   - lsmash_cenc_prepare_initial_movie() rewrites the protected sample
 *     entries of the initialization segment into encv/enca and attaches
 *     the sinf/frma/schm/schi/tenc boxes.
 *   - lsmash_cenc_prepare_moof() builds senc/saiz/saio boxes for every
 *     protected non-empty track fragment immediately before the moof is
 *     written, computes the saio offset relative to the moof start and
 *     shifts trun/tfhd addressing by the inserted auxiliary box size so
 *     that the existing offset calculations stay valid.
 *
 * No encryption, decryption, licensing, key rotation, constant IV or CBCS
 * handling is performed here.
 *
 * This file is available under the same ISC license as the rest of L-SMASH.
 *****************************************************************************/

#include "common/internal.h" /* must be placed first */

#include <string.h>

#include "box.h"
#include "cenc.h"

/* ------------------------------------------------------------------ */
/* Local fourccs (the repository already defines sinf/schm/schi but not */
/* senc/saiz/saio/tenc/encv/enca as named box types).                */
/* ------------------------------------------------------------------ */

#define CENC_4CC( a, b, c, d ) LSMASH_4CC( a, b, c, d )

static const uint32_t cenc_fourcc_senc = CENC_4CC( 's', 'e', 'n', 'c' );
static const uint32_t cenc_fourcc_saiz = CENC_4CC( 's', 'a', 'i', 'z' );
static const uint32_t cenc_fourcc_saio = CENC_4CC( 's', 'a', 'i', 'o' );
static const uint32_t cenc_fourcc_tenc = CENC_4CC( 't', 'e', 'n', 'c' );
static const uint32_t cenc_fourcc_sinf = CENC_4CC( 's', 'i', 'n', 'f' );
static const uint32_t cenc_fourcc_schm = CENC_4CC( 's', 'c', 'h', 'm' );
static const uint32_t cenc_fourcc_schi = CENC_4CC( 's', 'c', 'h', 'i' );
static const uint32_t cenc_fourcc_frma = CENC_4CC( 'f', 'r', 'm', 'a' );
static const uint32_t cenc_fourcc_cenc = CENC_4CC( 'c', 'e', 'n', 'c' );
static const uint32_t cenc_fourcc_encv = CENC_4CC( 'e', 'n', 'c', 'v' );
static const uint32_t cenc_fourcc_enca = CENC_4CC( 'e', 'n', 'c', 'a' );
static const uint32_t cenc_fourcc_avc1 = CENC_4CC( 'a', 'v', 'c', '1' );
static const uint32_t cenc_fourcc_mp4a = CENC_4CC( 'm', 'p', '4', 'a' );

/* Place the auxiliary boxes at the very tail of a track fragment, after
 * every standard child (tfhd/tfdt/trun/sgpd/sbgp/...).  Higher precedence
 * is written earlier by the box framework. */
#define CENC_PREC_SAIZ ( LSMASH_BOX_PRECEDENCE_L + 3 * LSMASH_BOX_PRECEDENCE_S )
#define CENC_PREC_SAIO ( LSMASH_BOX_PRECEDENCE_L + 2 * LSMASH_BOX_PRECEDENCE_S )
#define CENC_PREC_SENC ( LSMASH_BOX_PRECEDENCE_L + 1 * LSMASH_BOX_PRECEDENCE_S )
#define CENC_PREC_SINF  LSMASH_BOX_PRECEDENCE_L

/* A saiz sample_info_size is one byte; the largest senc record with the
 * subsample flag set is 8 (IV) + 2 (count) + 6 * subsample_count. */
#define CENC_MAX_SUBSAMPLES_PER_RECORD 40

/* ------------------------------------------------------------------ */
/* Per-root private state                                              */
/* ------------------------------------------------------------------ */

typedef struct cenc_entry
{
    uint32_t             track_ID;
    uint32_t             entry_index;
    uint32_t             original_type; /* 'avc1' or 'mp4a' */
    uint8_t              kid[16];
    struct cenc_entry   *next;
} cenc_entry_t;

typedef struct cenc_used_entry
{
    uint32_t              track_ID;
    uint32_t              entry_index;
    struct cenc_used_entry *next;
} cenc_used_entry_t;

typedef struct cenc_record
{
    uint32_t                  track_ID;
    uint32_t                  entry_index;
    uint8_t                   iv[8];
    uint16_t                  subsample_count;
    lsmash_cenc_subsample_t  *subsamples; /* copied array; NULL when count == 0 */
} cenc_record_t;

typedef struct cenc_manager
{
    cenc_entry_t          *entries;       /* configured protected descriptions */
    cenc_used_entry_t     *used;          /* descriptions that accepted a sample */
    lsmash_entry_list_t  *records;        /* cenc_record_t for the open fragment */
    int                    init_locked;   /* initialization segment prepared/output */
    int                    dispatch_cenc; /* inside lsmash_append_cenc_sample() */
} cenc_manager_t;

static void cenc_record_destroy( void *data )
{
    cenc_record_t *record = (cenc_record_t *)data;
    if( !record )
        return;
    lsmash_free( record->subsamples );
    lsmash_free( record );
}

static cenc_manager_t *cenc_manager_get( lsmash_root_t *root, int create )
{
    if( !root )
        return NULL;
    cenc_manager_t *m = (cenc_manager_t *)root->cenc_private;
    if( m || !create )
        return m;
    m = (cenc_manager_t *)lsmash_malloc_zero( sizeof(*m) );
    if( !m )
        return NULL;
    m->records = lsmash_list_create( cenc_record_destroy );
    if( !m->records )
    {
        lsmash_free( m );
        return NULL;
    }
    root->cenc_private = m;
    return m;
}

/* Hook called from lsmash_destroy_root().  Releases every copied piece of
 * CENC state, including auxiliary records of a half-finished fragment. */
int lsmash_cenc_destroy_root( lsmash_root_t *root )
{
    if( !root )
        return 0;
    cenc_manager_t *m = (cenc_manager_t *)root->cenc_private;
    if( !m )
        return 0;
    cenc_entry_t *entry = m->entries;
    while( entry )
    {
        cenc_entry_t *next = entry->next;
        lsmash_free( entry );
        entry = next;
    }
    cenc_used_entry_t *used = m->used;
    while( used )
    {
        cenc_used_entry_t *next = used->next;
        lsmash_free( used );
        used = next;
    }
    if( m->records )
        lsmash_list_destroy( m->records );
    lsmash_free( m );
    root->cenc_private = NULL;
    return 0;
}

static cenc_entry_t *cenc_find_entry( cenc_manager_t *m, uint32_t track_ID, uint32_t entry_index )
{
    for( cenc_entry_t *e = m->entries; e; e = e->next )
        if( e->track_ID == track_ID && e->entry_index == entry_index )
            return e;
    return NULL;
}

static int cenc_used_contains( cenc_manager_t *m, uint32_t track_ID, uint32_t entry_index )
{
    for( cenc_used_entry_t *u = m->used; u; u = u->next )
        if( u->track_ID == track_ID && u->entry_index == entry_index )
            return 1;
    return 0;
}

/* Hook called after any successful lsmash_append_sample() so that set
 * protection can be refused once a description has accepted a sample. */
void lsmash_cenc_note_entry_used( lsmash_root_t *root, uint32_t track_ID, uint32_t entry_index )
{
    cenc_manager_t *m = cenc_manager_get( root, 0 );
    if( !m || cenc_used_contains( m, track_ID, entry_index ) )
        return;
    cenc_used_entry_t *u = (cenc_used_entry_t *)lsmash_malloc_zero( sizeof(*u) );
    if( !u )
        return; /* Accounting only; allocation failure must not break muxing. */
    u->track_ID      = track_ID;
    u->entry_index   = entry_index;
    u->next          = m->used;
    m->used          = u;
}

/* ------------------------------------------------------------------ */
/* Small big-endian byte writers for self-contained box buffers       */
/* ------------------------------------------------------------------ */

static void cenc_put_be16( uint8_t *p, uint16_t v )
{
    LSMASH_SET_BE16( p, v );
}

static void cenc_put_be32( uint8_t *p, uint32_t v )
{
    LSMASH_SET_BE32( p, v );
}

static void cenc_put_be64( uint8_t *p, uint64_t v )
{
    LSMASH_SET_BE64( p, v );
}

static lsmash_box_type_t cenc_box_type( uint32_t fourcc )
{
    return lsmash_form_iso_box_type( fourcc );
}

/* ------------------------------------------------------------------ */
/* Public API: protection configuration                                */
/* ------------------------------------------------------------------ */

int lsmash_set_cenc_protection
(
    lsmash_root_t   *root,
    uint32_t         track_ID,
    uint32_t         entry_index,
    const uint8_t   *kid
)
{
    if( LSMASH_IS_NON_EXISTING_BOX( root )
     || track_ID == 0
     || entry_index == 0
     || !kid )
        return LSMASH_ERR_FUNCTION_PARAM;
    lsmash_file_t *file = root->file;
    if( LSMASH_IS_NON_EXISTING_BOX( file )
     || LSMASH_IS_NON_EXISTING_BOX( file->moov ) )
        return LSMASH_ERR_FUNCTION_PARAM;
    cenc_manager_t *m = cenc_manager_get( root, 1 );
    if( !m )
        return LSMASH_ERR_MEMORY_ALLOC;
    /* The initialization segment must not have been output yet and the
     * description must not have accepted any sample. */
    if( m->init_locked
     || (file->moov->manager & LSMASH_WRITTEN_BOX)
     || cenc_used_contains( m, track_ID, entry_index ) )
        return LSMASH_ERR_FUNCTION_PARAM;
    /* Validate that the referenced description exists and is avc1/mp4a. */
    lsmash_file_t *initializer = LSMASH_IS_EXISTING_BOX( file->initializer )
                               ? file->initializer : file;
    isom_trak_t *trak = isom_get_trak( initializer, track_ID );
    if( LSMASH_IS_NON_EXISTING_BOX( trak )
     || LSMASH_IS_NON_EXISTING_BOX( trak->mdia )
     || LSMASH_IS_NON_EXISTING_BOX( trak->mdia->minf )
     || LSMASH_IS_NON_EXISTING_BOX( trak->mdia->minf->stbl )
     || LSMASH_IS_NON_EXISTING_BOX( trak->mdia->minf->stbl->stsd ) )
        return LSMASH_ERR_FUNCTION_PARAM;
    isom_box_t *entry_box = (isom_box_t *)lsmash_list_get_entry_data( &trak->mdia->minf->stbl->stsd->list,
                                                                      entry_index );
    if( LSMASH_IS_NON_EXISTING_BOX( entry_box ) )
        return LSMASH_ERR_FUNCTION_PARAM;
    uint32_t original_type = entry_box->type.fourcc;
    if( original_type != cenc_fourcc_avc1 && original_type != cenc_fourcc_mp4a )
        return LSMASH_ERR_FUNCTION_PARAM; /* Only avc1/mp4a modes are supported. */
    /* Idempotent re-configuration with the same KID. */
    cenc_entry_t *existing = cenc_find_entry( m, track_ID, entry_index );
    if( existing )
    {
        if( memcmp( existing->kid, kid, 16 ) != 0 )
            return LSMASH_ERR_FUNCTION_PARAM; /* Different KID: refuse, keep old. */
        return 0;
    }
    cenc_entry_t *cfg = (cenc_entry_t *)lsmash_malloc_zero( sizeof(*cfg) );
    if( !cfg )
        return LSMASH_ERR_MEMORY_ALLOC;
    cfg->track_ID      = track_ID;
    cfg->entry_index   = entry_index;
    cfg->original_type = original_type;
    memcpy( cfg->kid, kid, 16 );
    cfg->next          = m->entries;
    m->entries         = cfg;
    return 0;
}

/* ------------------------------------------------------------------ */
/* Hook: plain lsmash_append_sample() must not target a protected     */
/* description and a track fragment must not switch descriptions.     */
/* ------------------------------------------------------------------ */

int lsmash_cenc_check_plain_append
(
    lsmash_root_t   *root,
    uint32_t         track_ID,
    lsmash_sample_t *sample
)
{
    if( LSMASH_IS_NON_EXISTING_BOX( root ) || !sample )
        return LSMASH_ERR_FUNCTION_PARAM;
    cenc_manager_t *m = (cenc_manager_t *)root->cenc_private;
    if( !m || m->dispatch_cenc )
        return 0; /* No CENC configuration, or the CENC entry itself dispatching. */
    /* A plain append has no auxiliary information, so it may never write
     * into a description that was configured as protected. */
    if( cenc_find_entry( m, track_ID, sample->index ) )
        return LSMASH_ERR_FUNCTION_PARAM;
    /* Every non-empty track fragment uses exactly one description. */
    lsmash_file_t *file = root->file;
    if( LSMASH_IS_EXISTING_BOX( file )
     && file->fragment
     && LSMASH_IS_EXISTING_BOX( file->fragment->movie ) )
    {
        isom_traf_t *traf = isom_get_traf( file->fragment->movie, track_ID );
        if( LSMASH_IS_EXISTING_BOX( traf ) && traf->trun_list.entry_count > 0 )
        {
            if( traf->tfhd->sample_description_index != sample->index )
                return LSMASH_ERR_FUNCTION_PARAM;
        }
    }
    return 0;
}

/* ------------------------------------------------------------------ */
/* Public API: append a CENC sample                                   */
/* ------------------------------------------------------------------ */

int lsmash_append_cenc_sample
(
    lsmash_root_t                    *root,
    uint32_t                          track_ID,
    lsmash_sample_t                  *sample,
    const lsmash_cenc_sample_info_t  *info
)
{
    if( LSMASH_IS_NON_EXISTING_BOX( root )
     || track_ID == 0
     || !sample
     || !sample->data
     || sample->dts == LSMASH_TIMESTAMP_UNDEFINED
     || !info )
        return LSMASH_ERR_FUNCTION_PARAM;
    cenc_manager_t *m = cenc_manager_get( root, 0 );
    if( !m )
        return LSMASH_ERR_FUNCTION_PARAM; /* No protected description configured. */
    uint32_t entry_index = sample->index; /* The sample is freed by the append chain on success. */
    cenc_entry_t *cfg = cenc_find_entry( m, track_ID, entry_index );
    if( !cfg )
        return LSMASH_ERR_FUNCTION_PARAM; /* CENC entry must target a protected description. */
    /* CENC auxiliary boxes are emitted per track fragment; require the
     * fragment movie (opened by lsmash_create_fragment_movie after the
     * initialization segment) to exist. */
    lsmash_file_t *file = root->file;
    if( LSMASH_IS_NON_EXISTING_BOX( file )
     || !file->fragment
     || LSMASH_IS_NON_EXISTING_BOX( file->fragment->movie ) )
        return LSMASH_ERR_FUNCTION_PARAM;
    /* Validate the subsample ranges against the sample length.  Zero
     * subsamples means the whole sample is protected, so no range sum is
     * involved in that case. */
    uint16_t count = info->subsample_count;
    if( count > 0 && !info->subsamples )
        return LSMASH_ERR_FUNCTION_PARAM;
    if( count > 0 )
    {
        uint64_t range_total = 0;
        for( uint16_t i = 0; i < count; ++i )
        {
            uint64_t part = (uint64_t)info->subsamples[i].clear_bytes
                          + (uint64_t)info->subsamples[i].encrypted_bytes;
            range_total += part;
        }
        if( range_total != (uint64_t)sample->length )
            return LSMASH_ERR_INVALID_DATA;
    }
    /* The encoded record (IV + optional count/ranges) must fit one byte
     * in saiz.  A sample carrying subsamples forces the flags=2 layout for
     * its whole traf, where its own record is 10 + 6*count bytes. */
    if( count > CENC_MAX_SUBSAMPLES_PER_RECORD )
        return LSMASH_ERR_FUNCTION_PARAM;
    /* Reject a description switch inside the open track fragment before
     * the sample is taken over by the muxer. */
    isom_traf_t *traf = isom_get_traf( file->fragment->movie, track_ID );
    if( LSMASH_IS_EXISTING_BOX( traf ) && traf->trun_list.entry_count > 0
     && traf->tfhd->sample_description_index != entry_index )
        return LSMASH_ERR_FUNCTION_PARAM;
    /* Copy the auxiliary information now, so the caller may rewrite its
     * arrays immediately after the call. */
    cenc_record_t *record = (cenc_record_t *)lsmash_malloc_zero( sizeof(*record) );
    if( !record )
        return LSMASH_ERR_MEMORY_ALLOC;
    record->track_ID        = track_ID;
    record->entry_index     = entry_index;
    memcpy( record->iv, info->iv, sizeof(record->iv) );
    record->subsample_count = count;
    if( count )
    {
        record->subsamples = (lsmash_cenc_subsample_t *)
            lsmash_malloc( count * sizeof(*record->subsamples) );
        if( !record->subsamples )
        {
            lsmash_free( record );
            return LSMASH_ERR_MEMORY_ALLOC;
        }
        memcpy( record->subsamples, info->subsamples,
                count * sizeof(*record->subsamples) );
    }
    if( lsmash_list_add_entry( m->records, record ) < 0 )
    {
        cenc_record_destroy( record );
        return LSMASH_ERR_MEMORY_ALLOC;
    }
    /* Hand the sample to the ordinary chain.  On success the sample is
     * owned (and eventually freed) by L-SMASH exactly as for
     * lsmash_append_sample(). */
    m->dispatch_cenc = 1;
    int ret = lsmash_append_sample( root, track_ID, sample );
    m->dispatch_cenc = 0;
    if( ret < 0 )
    {
        /* The sample was not taken over; drop our staged auxiliary record. */
        lsmash_entry_t *entry = m->records->head;
        while( entry && entry->data != record )
            entry = entry->next;
        if( entry )
            lsmash_list_remove_entry_direct( m->records, entry );
        else
            cenc_record_destroy( record );
        return ret;
    }
    lsmash_cenc_note_entry_used( root, track_ID, entry_index );
    return 0;
}

/* ------------------------------------------------------------------ */
/* Initialization segment: encv/enca + sinf/frma/schm/schi/tenc       */
/* ------------------------------------------------------------------ */

static uint8_t *cenc_build_sinf( const cenc_entry_t *cfg, uint32_t *out_size )
{
    const uint32_t frma_size   = 12; /* header(8) + data_format(4) */
    const uint32_t schm_size   = 20; /* header(8) + version/flags(4) + scheme_type(4) + version(4) */
    const uint32_t tenc_size   = 30; /* header(8) + version/flags(4) + reserved(1)
                                      * + protected/IV-size(1) + default_KID(16) */
    const uint32_t schi_size   = 8 + tenc_size;
    const uint32_t sinf_size   = 8 + frma_size + schm_size + schi_size;
    uint8_t *b = (uint8_t *)lsmash_malloc( sinf_size );
    if( !b )
        return NULL;
    uint32_t p = 0;
    cenc_put_be32( b + p, sinf_size );
    cenc_put_be32( b + p + 4, cenc_fourcc_sinf );
    p += 8;
    /* frma: original sample format. */
    cenc_put_be32( b + p, frma_size );
    cenc_put_be32( b + p + 4, cenc_fourcc_frma );
    cenc_put_be32( b + p + 8, cfg->original_type );
    p += frma_size;
    /* schm: scheme_type='cenc', scheme_version=0x00010000. */
    cenc_put_be32( b + p, schm_size );
    cenc_put_be32( b + p + 4, cenc_fourcc_schm );
    b[p + 8]  = 0; /* version = 0 */
    b[p + 9]  = 0;
    b[p + 10] = 0;
    b[p + 11] = 0; /* flags = 0 */
    cenc_put_be32( b + p + 12, cenc_fourcc_cenc );
    cenc_put_be32( b + p + 16, 0x00010000u );
    p += schm_size;
    /* schi container. */
    cenc_put_be32( b + p, schi_size );
    cenc_put_be32( b + p + 4, cenc_fourcc_schi );
    p += 8;
    /* tenc version 0: IsProtected=1, Per_Sample_IV_Size=8, default_KID.
     * The protection/IV byte uses the de-facto CENC wire convention
     * (protected flag in the top bit, IV size in the low six bits). */
    cenc_put_be32( b + p, tenc_size );
    cenc_put_be32( b + p + 4, cenc_fourcc_tenc );
    b[p + 8]  = 0; /* tenc version = 0 */
    b[p + 9]  = 0;
    b[p + 10] = 0;
    b[p + 11] = 0; /* flags = 0 */
    b[p + 12] = 0; /* reserved */
    b[p + 13] = (uint8_t)( 0x80u | ( 8u & 0x3fu ) );
    memcpy( b + p + 14, cfg->kid, 16 );
    p += tenc_size;
    if( p != sinf_size )
    {
        lsmash_free( b );
        return NULL;
    }
    *out_size = sinf_size;
    return b;
}

/* Hook invoked from isom_finish_fragment_initial_movie() before the moov
 * box is established and written.  Transforms every configured sample
 * entry in the initialization movie. */
int lsmash_cenc_prepare_initial_movie( lsmash_file_t *file )
{
    if( LSMASH_IS_NON_EXISTING_BOX( file ) || !file->root )
        return 0;
    cenc_manager_t *m = (cenc_manager_t *)file->root->cenc_private;
    if( !m )
        return 0;
    m->init_locked = 1;
    isom_moov_t *moov = file->moov;
    if( LSMASH_IS_NON_EXISTING_BOX( moov ) )
        return LSMASH_ERR_NAMELESS;
    for( lsmash_entry_t *trak_entry = moov->trak_list.head; trak_entry; trak_entry = trak_entry->next )
    {
        isom_trak_t *trak = (isom_trak_t *)trak_entry->data;
        if( LSMASH_IS_NON_EXISTING_BOX( trak )
         || LSMASH_IS_NON_EXISTING_BOX( trak->tkhd )
         || LSMASH_IS_NON_EXISTING_BOX( trak->mdia )
         || LSMASH_IS_NON_EXISTING_BOX( trak->mdia->minf )
         || LSMASH_IS_NON_EXISTING_BOX( trak->mdia->minf->stbl )
         || LSMASH_IS_NON_EXISTING_BOX( trak->mdia->minf->stbl->stsd ) )
            return LSMASH_ERR_NAMELESS;
        uint32_t track_ID = trak->tkhd->track_ID;
        isom_stsd_t *stsd = trak->mdia->minf->stbl->stsd;
        for( cenc_entry_t *cfg = m->entries; cfg; cfg = cfg->next )
        {
            if( cfg->track_ID != track_ID )
                continue;
            isom_box_t *entry_box = (isom_box_t *)lsmash_list_get_entry_data( &stsd->list,
                                                                              cfg->entry_index );
            if( LSMASH_IS_NON_EXISTING_BOX( entry_box ) )
                return LSMASH_ERR_NAMELESS;
            /* Idempotent: a previously transformed entry is left alone. */
            if( entry_box->type.fourcc == cenc_fourcc_encv
             || entry_box->type.fourcc == cenc_fourcc_enca )
                continue;
            if( entry_box->type.fourcc != cfg->original_type )
                return LSMASH_ERR_INVALID_DATA;
            entry_box->type.fourcc = ( cfg->original_type == cenc_fourcc_avc1 )
                                   ? cenc_fourcc_encv : cenc_fourcc_enca;
            uint32_t sinf_size = 0;
            uint8_t *sinf = cenc_build_sinf( cfg, &sinf_size );
            if( !sinf )
                return LSMASH_ERR_MEMORY_ALLOC;
            if( isom_add_extension_binary( entry_box, cenc_box_type( cenc_fourcc_sinf ),
                                           CENC_PREC_SINF, sinf, sinf_size ) < 0 )
            {
                lsmash_free( sinf );
                return LSMASH_ERR_MEMORY_ALLOC;
            }
        }
    }
    return 0;
}

/* ------------------------------------------------------------------ */
/* Movie fragment: senc / saiz / saio                                 */
/* ------------------------------------------------------------------ */

/* Build the complete senc box.  The record layout is the CENC wire
 * layout used by mainstream encoders: the fixed-size IV first, followed
 * (only when senc flags & 0x2) by subsample_count and the subsample
 * ranges.  When any sample carries subsamples every record carries its
 * count (whole samples use count 0); otherwise only IVs are written. */
static uint8_t *cenc_build_senc( const cenc_record_t **records, uint32_t count,
                                int flags2, uint32_t *out_size )
{
    uint32_t payload = 4; /* sample_count */
    for( uint32_t i = 0; i < count; ++i )
        payload += 8 + ( flags2 ? ( 2u + 6u * records[i]->subsample_count ) : 0u );
    uint32_t size = 8 + 4 + payload; /* box header + FullBox version/flags */
    uint8_t *b = (uint8_t *)lsmash_malloc( size );
    if( !b )
        return NULL;
    cenc_put_be32( b + 0, size );
    cenc_put_be32( b + 4, cenc_fourcc_senc );
    b[8]  = 0; /* version 0 */
    b[9]  = 0;
    b[10] = 0;
    b[11] = (uint8_t)( flags2 ? 0x02 : 0x00 ); /* flags = 2: per-sample subsample counts */
    cenc_put_be32( b + 12, count );
    uint32_t p = 16;
    for( uint32_t i = 0; i < count; ++i )
    {
        memcpy( b + p, records[i]->iv, 8 );
        p += 8;
        if( flags2 )
        {
            cenc_put_be16( b + p, records[i]->subsample_count );
            p += 2;
            for( uint16_t j = 0; j < records[i]->subsample_count; ++j )
            {
                cenc_put_be16( b + p, records[i]->subsamples[j].clear_bytes );
                cenc_put_be32( b + p + 2, records[i]->subsamples[j].encrypted_bytes );
                p += 6;
            }
        }
    }
    if( p != size )
    {
        lsmash_free( b );
        return NULL;
    }
    *out_size = size;
    return b;
}

static uint8_t *cenc_build_saiz( const uint8_t *info_sizes, uint32_t count,
                                 int uniform, uint8_t default_size, uint32_t *out_size )
{
    uint32_t size = 8 + 4 + 1 + 4 + ( uniform ? 0u : count );
    uint8_t *b = (uint8_t *)lsmash_malloc( size );
    if( !b )
        return NULL;
    cenc_put_be32( b + 0, size );
    cenc_put_be32( b + 4, cenc_fourcc_saiz );
    b[8]  = 0; /* version 0 */
    b[9]  = 0;
    b[10] = 0;
    b[11] = 0; /* flags 0 */
    b[12] = uniform ? default_size : 0; /* default_sample_info_size */
    cenc_put_be32( b + 13, count );
    if( !uniform )
        memcpy( b + 17, info_sizes, count );
    *out_size = size;
    return b;
}

/* saio with exactly one entry pointing at the first IV of senc, offset
 * relative to the start of the enclosing moof.  Version 0 stores a
 * 32-bit offset; version 1 stores 64-bit and is selected by range so no
 * truncation can occur. */
static uint8_t *cenc_build_saio( uint64_t offset, uint32_t *out_size )
{
    int version1 = offset > UINT32_MAX;
    uint32_t size = version1 ? ( 8 + 4 + 4 + 8 ) : ( 8 + 4 + 4 + 4 );
    uint8_t *b = (uint8_t *)lsmash_malloc( size );
    if( !b )
        return NULL;
    cenc_put_be32( b + 0, size );
    cenc_put_be32( b + 4, cenc_fourcc_saio );
    b[8]  = (uint8_t)( version1 ? 1 : 0 );
    b[9]  = 0;
    b[10] = 0;
    b[11] = 0; /* flags 0 */
    cenc_put_be32( b + 12, 1 ); /* entry_count */
    if( version1 )
        cenc_put_be64( b + 16, offset );
    else
        cenc_put_be32( b + 16, (uint32_t)offset );
    *out_size = size;
    return b;
}

/* Hook invoked from isom_finish_fragment_movie() after tfhd/trun flags
 * and addressing have been finalized but before the moof is written.
 * Returns 0 when this movie fragment contains no protected traf. */
int lsmash_cenc_prepare_moof( lsmash_file_t *file )
{
    if( LSMASH_IS_NON_EXISTING_BOX( file ) || !file->root || !file->fragment )
        return 0;
    cenc_manager_t *m = (cenc_manager_t *)file->root->cenc_private;
    if( !m || !m->entries || !m->records )
        return 0;
    isom_moof_t *moof = file->fragment->movie;
    if( LSMASH_IS_NON_EXISTING_BOX( moof ) || !moof->traf_list.head )
        return 0;
    /* Finalize the sizes of every pre-existing box.  The addressing branch
     * in fragment.c has already run its own update; this is the same
     * deterministic calculation and gives us the exact layout. */
    uint64_t size_before = isom_update_box_size( moof );
    if( size_before == 0 )
        return LSMASH_ERR_NAMELESS;
    /* Layout cursor relative to the first byte of the moof box. */
    uint64_t cursor = ISOM_BASEBOX_COMMON_SIZE;
    if( LSMASH_IS_EXISTING_BOX( moof->mfhd ) )
        cursor += moof->mfhd->size;
    uint64_t added_total = 0;
    for( lsmash_entry_t *traf_entry = moof->traf_list.head; traf_entry; traf_entry = traf_entry->next )
    {
        isom_traf_t *traf = (isom_traf_t *)traf_entry->data;
        if( LSMASH_IS_NON_EXISTING_BOX( traf ) || LSMASH_IS_NON_EXISTING_BOX( traf->tfhd ) )
            return LSMASH_ERR_NAMELESS;
        uint32_t track_ID = traf->tfhd->track_ID;
        uint32_t description_index;
        if( traf->tfhd->flags & ISOM_TF_FLAGS_SAMPLE_DESCRIPTION_INDEX_PRESENT )
            description_index = traf->tfhd->sample_description_index;
        else
        {
            isom_trex_t *trex = isom_get_trex( file->initializer->moov->mvex, track_ID );
            if( LSMASH_IS_NON_EXISTING_BOX( trex ) )
                return LSMASH_ERR_NAMELESS;
            description_index = trex->default_sample_description_index;
        }
        uint64_t traf_start        = cursor;
        uint64_t existing_traf_size = traf->size;
        cursor += existing_traf_size;
        cenc_entry_t *cfg = cenc_find_entry( m, track_ID, description_index );
        if( !cfg )
            continue; /* Plain track fragment: no auxiliary boxes. */
        uint32_t sample_total = 0;
        for( lsmash_entry_t *run_entry = traf->trun_list.head; run_entry; run_entry = run_entry->next )
        {
            isom_trun_t *trun = (isom_trun_t *)run_entry->data;
            if( LSMASH_IS_NON_EXISTING_BOX( trun ) || trun->sample_count == 0 )
                return LSMASH_ERR_NAMELESS;
            sample_total += trun->sample_count;
        }
        if( sample_total == 0 )
            continue; /* Empty (duration-only) protected traf: no records. */
        /* Collect this traf's records in global append order filtered by
         * track, which is exactly the decode order across its truns. */
        cenc_record_t      **records  = (cenc_record_t **)lsmash_malloc( sample_total * sizeof(*records) );
        lsmash_entry_t     **rentries = (lsmash_entry_t **)lsmash_malloc( sample_total * sizeof(*rentries) );
        uint8_t             *info_sizes = (uint8_t *)lsmash_malloc( sample_total );
        if( !records || !rentries || !info_sizes )
        {
            lsmash_free( records );
            lsmash_free( rentries );
            lsmash_free( info_sizes );
            return LSMASH_ERR_MEMORY_ALLOC;
        }
        uint32_t got = 0;
        for( lsmash_entry_t *re = m->records->head; re && got < sample_total; re = re->next )
        {
            cenc_record_t *record = (cenc_record_t *)re->data;
            if( record && record->track_ID == track_ID )
            {
                records[got]  = record;
                rentries[got] = re;
                ++got;
            }
        }
        if( got != sample_total )
        {
            lsmash_free( records );
            lsmash_free( rentries );
            lsmash_free( info_sizes );
            return LSMASH_ERR_INVALID_DATA; /* Auxiliary queue/traf mismatch. */
        }
        int flags2 = 0;
        for( uint32_t i = 0; i < sample_total; ++i )
            if( records[i]->subsample_count > 0 )
            {
                flags2 = 1;
                break;
            }
        int uniform = 1;
        for( uint32_t i = 0; i < sample_total; ++i )
        {
            uint32_t record_size = 8 + ( flags2 ? ( 2u + 6u * records[i]->subsample_count ) : 0u );
            if( record_size > 255 )
            {
                lsmash_free( records );
                lsmash_free( rentries );
                lsmash_free( info_sizes );
                return LSMASH_ERR_INVALID_DATA;
            }
            info_sizes[i] = (uint8_t)record_size;
            if( i > 0 && info_sizes[i] != info_sizes[0] )
                uniform = 0;
        }
        uint32_t senc_size = 0, saiz_size = 0, saio_size = 0;
        uint8_t *senc = cenc_build_senc( (const cenc_record_t **)records, sample_total, flags2, &senc_size );
        uint8_t *saiz = cenc_build_saiz( info_sizes, sample_total, uniform, info_sizes[0], &saiz_size );
        if( !senc || !saiz )
        {
            lsmash_free( senc );
            lsmash_free( saiz );
            lsmash_free( records );
            lsmash_free( rentries );
            lsmash_free( info_sizes );
            return LSMASH_ERR_MEMORY_ALLOC;
        }
        /* The auxiliary boxes are placed after all existing traf children
         * in the order saiz, saio, senc (precedence enforced below).
         * Resolve the saio target (first IV of senc) with the correct
         * saio version width. */
        uint64_t aux_start      = traf_start + existing_traf_size;
        uint64_t senc_start_v0  = aux_start + saiz_size + 20; /* v0 saio size */
        uint64_t first_iv_v0    = senc_start_v0 + 16;          /* senc header+vf+count */
        int      saio_version1  = first_iv_v0 > UINT32_MAX;
        saio_size               = saio_version1 ? 24 : 20;
        uint64_t senc_start    = aux_start + saiz_size + saio_size;
        uint64_t first_iv_offset = senc_start + 16;
        uint8_t *saio = cenc_build_saio( first_iv_offset, &saio_size );
        if( !saio )
        {
            lsmash_free( senc );
            lsmash_free( saiz );
            lsmash_free( records );
            lsmash_free( rentries );
            lsmash_free( info_sizes );
            return LSMASH_ERR_MEMORY_ALLOC;
        }
        /* Attach as binary-coded boxes so the fully encoded bytes (with
         * correct sizes and offsets) are emitted verbatim.  On success the
         * box framework owns and later frees the buffers. */
        if( isom_add_extension_binary( traf, cenc_box_type( cenc_fourcc_saiz ),
                                       CENC_PREC_SAIZ, saiz, saiz_size ) < 0
         || isom_add_extension_binary( traf, cenc_box_type( cenc_fourcc_saio ),
                                       CENC_PREC_SAIO, saio, saio_size ) < 0
         || isom_add_extension_binary( traf, cenc_box_type( cenc_fourcc_senc ),
                                       CENC_PREC_SENC, senc, senc_size ) < 0 )
        {
            lsmash_free( saiz );
            lsmash_free( saio );
            lsmash_free( senc );
            lsmash_free( records );
            lsmash_free( rentries );
            lsmash_free( info_sizes );
            return LSMASH_ERR_MEMORY_ALLOC;
        }
        added_total += (uint64_t)saiz_size + saio_size + senc_size;
        cursor = aux_start + (uint64_t)saiz_size + saio_size + senc_size;
        /* The records of this fragment are consumed; remove them from the
         * queue (the list eliminator frees the copied auxiliary data). */
        for( uint32_t i = 0; i < sample_total; ++i )
            lsmash_list_remove_entry_direct( m->records, rentries[i] );
        lsmash_free( records );
        lsmash_free( rentries );
        lsmash_free( info_sizes );
    }
    if( added_total == 0 )
        return 0;
    /* Recompute the moof size including the auxiliary boxes.  The growth
     * shifts the mdat payload anchor; fold it into the addressing that
     * the fragment finalization just established so trun data offsets
     * (default-base-is-moof) or the tfhd explicit base data offset keep
     * pointing at the sample data. */
    uint64_t size_after = isom_update_box_size( moof );
    if( size_after == 0 || size_after < size_before )
        return LSMASH_ERR_NAMELESS;
    int64_t growth = (int64_t)( size_after - size_before );
    if( file->allow_moof_base )
    {
        for( lsmash_entry_t *traf_entry = moof->traf_list.head; traf_entry; traf_entry = traf_entry->next )
        {
            isom_traf_t *traf = (isom_traf_t *)traf_entry->data;
            if( LSMASH_IS_NON_EXISTING_BOX( traf ) )
                return LSMASH_ERR_NAMELESS;
            for( lsmash_entry_t *run_entry = traf->trun_list.head; run_entry; run_entry = run_entry->next )
            {
                isom_trun_t *trun = (isom_trun_t *)run_entry->data;
                if( LSMASH_IS_NON_EXISTING_BOX( trun ) )
                    return LSMASH_ERR_NAMELESS;
                trun->data_offset = (int32_t)( (int64_t)trun->data_offset + growth );
            }
        }
    }
    else
    {
        for( lsmash_entry_t *traf_entry = moof->traf_list.head; traf_entry; traf_entry = traf_entry->next )
        {
            isom_traf_t *traf = (isom_traf_t *)traf_entry->data;
            if( LSMASH_IS_NON_EXISTING_BOX( traf ) || LSMASH_IS_NON_EXISTING_BOX( traf->tfhd ) )
                return LSMASH_ERR_NAMELESS;
            traf->tfhd->base_data_offset += (uint64_t)growth;
        }
    }
    return 0;
}
