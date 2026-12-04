/*
Field picture pair mode for y262.

See fieldpair.h for the overall behaviour.  This file turns each full
interlaced input frame into two half height field pictures that share one
temporal reference, with pair aware reference management and one woven
full frame reconstruction callback per input.

The coding primitives (DCT/IDCT, quantization, motion compensation,
SAD/SATD and the MPEG-2 VLC tables/writers) are the ones used by the
legacy frame picture path; only the field geometry, the field picture
syntax and the pair/reference/callback orchestration are new here.
*/

#include "y262.h"
#include "fieldpair.h"

#include <math.h>
#include <stdlib.h>

/* helpers implemented in y262.c but not declared in a header */
void y262_slice_reset_predictors_intra( y262_t *ps_y262, y262_slice_t *ps_slice );
void y262_slice_reset_predictors_inter( y262_t *ps_y262, y262_slice_t *ps_slice );
void y262_encode_macroblock_intra( y262_t *ps_y262, y262_slice_t *ps_slice, bool_t b_interlaced );
bool_t y262_encode_macroblock_inter( y262_t *ps_y262, y262_slice_t *ps_slice, int32_t i_mbmode );
void y262_write_intra_block( y262_t *ps_y262, y262_slice_t *ps_slice, int32_t i_plane_idx, int32_t i_blk_idx );
void y262_write_inter_block( y262_t *ps_y262, y262_slice_t *ps_slice, int32_t i_plane_idx, int32_t i_blk_idx );
void y262_write_motion_vector_delta( y262_t *ps_y262, y262_slice_t *ps_slice, int32_t i_fcode, int32_t i_mv );
void y262_get_frame_psnr( y262_t *ps_y262, y262_picture_t *ps_original, y262_reference_picture_t *ps_recon, double *pd_psnr );


typedef struct {
	/* allocation returned by y262_alloc (kept for y262_dealloc) */
	uint8_t *pui8_alloc_y;
	uint8_t *pui8_alloc_cb;
	uint8_t *pui8_alloc_cr;
	/* picture origin inside the edge padded allocation */
	uint8_t *pui8_y;
	uint8_t *pui8_cb;
	uint8_t *pui8_cr;
	int32_t i_stride_y;
	int32_t i_stride_c;
} fp_field_planes_t;

typedef struct {
	fp_field_planes_t s_field[ 2 ];
} fp_pair_slot_t;

/* edge padding so half pel MC at picture borders never leaves the plane */
#define FP_EDGE_PAD 8

struct y262_field_pair_s {
	y262_t *ps_y262;

	int32_t i_width;       /* full frame coded width  (sequence width) */
	int32_t i_height;      /* full frame coded height (sequence height, multiple of 32) */
	int32_t i_field_h;     /* field luma height = i_height / 2 */
	int32_t i_chroma_w;    /* chroma width  = i_width / 2 */
	int32_t i_chroma_h;    /* chroma height = i_height / 2 */
	int32_t i_field_chroma_h; /* field chroma height = i_height / 4 */
	int32_t i_mb_w;        /* macroblock columns per field = i_width / 16 */
	int32_t i_mb_h;        /* macroblock rows per field  = i_height / 32 */

	int32_t i_fcode_x;
	int32_t i_fcode_y;
	int32_t i_qcode;
	int32_t i_qtype;
	int32_t b_top_first;
	int32_t b_closed_gop;

	int32_t i_frame_count; /* accepted input frames (pairs) */
	int32_t i_temporal_reference;
	int32_t b_flushed;

	fp_pair_slot_t s_slot[ 2 ]; /* alternating completed / current pair references */

	/* extracted source fields of the frame currently being encoded */
	uint8_t *pui8_src_y[ 2 ];
	uint8_t *pui8_src_cb[ 2 ];
	uint8_t *pui8_src_cr[ 2 ];

	/* woven full frame reconstruction delivered with the RECON callback */
	uint8_t *pui8_recon_y;
	uint8_t *pui8_recon_cb;
	uint8_t *pui8_recon_cr;

	/* emulation prevention scratch for callback units */
	uint8_t *pui8_ep;
	size_t s_ep_capacity;

	/* read-only test observation point */
	int32_t i_obs_pairs;
	int32_t i_obs_fields;
	int32_t i_obs_recons;
	int32_t i_obs_last_pon;
	int32_t i_obs_last_don;
	int64_t i64_obs_pair_clock;
	int32_t i_obs_num_mb;
	y262_field_pair_mb_obs_t s_obs_mb[ Y262_FP_OBS_MB_MAX ];
};

static void fp_obs_add( y262_field_pair_t *fp, int32_t i_frame, int32_t i_field, int32_t i_structure,
                        int32_t i_mb_x, int32_t i_mb_y, int32_t b_intra,
                        int32_t i_field_select, int32_t i_mv_x, int32_t i_mv_y, int32_t i_ref_kind )
{
	y262_field_pair_mb_obs_t *ps_obs;
	if( fp->i_obs_num_mb >= Y262_FP_OBS_MB_MAX )
	{
		return;
	}
	ps_obs = &fp->s_obs_mb[ fp->i_obs_num_mb++ ];
	ps_obs->i_frame = i_frame;
	ps_obs->i_field = i_field;
	ps_obs->i_structure = i_structure;
	ps_obs->i_mb_x = i_mb_x;
	ps_obs->i_mb_y = i_mb_y;
	ps_obs->b_intra = b_intra;
	ps_obs->i_field_select = i_field_select;
	ps_obs->i_mv_x = i_mv_x;
	ps_obs->i_mv_y = i_mv_y;
	ps_obs->i_ref_kind = i_ref_kind;
}

int32_t y262_field_pair_observe( void *p_y262, y262_field_pair_obs_t *ps_obs )
{
	y262_t *ps_y262 = ( y262_t * ) p_y262;
	y262_field_pair_t *fp;
	if( ps_y262 == NULL || ps_obs == NULL || ps_y262->p_field_pair == NULL )
	{
		return -1;
	}
	fp = ( y262_field_pair_t * ) ps_y262->p_field_pair;
	memset( ps_obs, 0, sizeof( *ps_obs ) );
	ps_obs->i_pairs = fp->i_obs_pairs;
	ps_obs->i_fields = fp->i_obs_fields;
	ps_obs->i_recons = fp->i_obs_recons;
	ps_obs->i_last_pon = fp->i_obs_last_pon;
	ps_obs->i_last_don = fp->i_obs_last_don;
	ps_obs->i64_pair_clock = fp->i64_obs_pair_clock;
	ps_obs->i_num_mb = fp->i_obs_num_mb;
	if( fp->i_obs_num_mb > 0 )
	{
		memcpy( ps_obs->s_mb, fp->s_obs_mb,
		        ( size_t ) fp->i_obs_num_mb * sizeof( y262_field_pair_mb_obs_t ) );
	}
	return 0;
}


static void *fp_alloc( size_t s_size )
{
	void *p_ptr = y262_alloc( s_size ? s_size : 1 );
	if( p_ptr == NULL )
	{
		return NULL;
	}
	memset( p_ptr, 0, s_size );
	return p_ptr;
}

static void fp_free( void *p_ptr )
{
	if( p_ptr )
	{
		y262_dealloc( p_ptr );
	}
}


/* allocate the three padded planes of one reconstructed field */
static int32_t fp_alloc_field_planes( fp_field_planes_t *ps_field,
                                     int32_t i_luma_w, int32_t i_luma_h,
                                     int32_t i_chroma_w, int32_t i_chroma_h )
{
	int32_t i_luma_stride = i_luma_w + 2 * FP_EDGE_PAD;
	int32_t i_chroma_stride = i_chroma_w + 2 * FP_EDGE_PAD;
	size_t s_luma_size = ( size_t ) i_luma_stride * ( i_luma_h + 2 * FP_EDGE_PAD );
	size_t s_chroma_size = ( size_t ) i_chroma_stride * ( i_chroma_h + 2 * FP_EDGE_PAD );

	memset( ps_field, 0, sizeof( *ps_field ) );

	ps_field->i_stride_y = i_luma_stride;
	ps_field->i_stride_c = i_chroma_stride;

	ps_field->pui8_alloc_y = ( uint8_t * ) fp_alloc( s_luma_size );
	ps_field->pui8_alloc_cb = ( uint8_t * ) fp_alloc( s_chroma_size );
	ps_field->pui8_alloc_cr = ( uint8_t * ) fp_alloc( s_chroma_size );
	if( ps_field->pui8_alloc_y == NULL || ps_field->pui8_alloc_cb == NULL || ps_field->pui8_alloc_cr == NULL )
	{
		return -1;
	}
	ps_field->pui8_y = ps_field->pui8_alloc_y + FP_EDGE_PAD + ( size_t ) FP_EDGE_PAD * i_luma_stride;
	ps_field->pui8_cb = ps_field->pui8_alloc_cb + FP_EDGE_PAD + ( size_t ) FP_EDGE_PAD * i_chroma_stride;
	ps_field->pui8_cr = ps_field->pui8_alloc_cr + FP_EDGE_PAD + ( size_t ) FP_EDGE_PAD * i_chroma_stride;
	return 0;
}

/* replicate the picture edge pixels into the padding ring */
static void fp_pad_field_borders( const fp_field_planes_t *ps_field,
                                int32_t i_luma_w, int32_t i_luma_h,
                                int32_t i_chroma_w, int32_t i_chroma_h )
{
	int32_t i_row, i_pad;

	/* luma */
	for( i_row = 0; i_row < i_luma_h; i_row++ )
	{
		uint8_t *pui8_row = ps_field->pui8_y + ( size_t ) i_row * ps_field->i_stride_y;
		memset( pui8_row - FP_EDGE_PAD, pui8_row[ 0 ], FP_EDGE_PAD );
		memset( pui8_row + i_luma_w, pui8_row[ i_luma_w - 1 ], FP_EDGE_PAD );
	}
	for( i_pad = 1; i_pad <= FP_EDGE_PAD; i_pad++ )
	{
		memcpy( ps_field->pui8_y - ( size_t ) i_pad * ps_field->i_stride_y - FP_EDGE_PAD,
		        ps_field->pui8_y - FP_EDGE_PAD,
		        ( size_t ) ( i_luma_w + 2 * FP_EDGE_PAD ) );
		memcpy( ps_field->pui8_y + ( size_t ) ( i_luma_h + i_pad - 1 ) * ps_field->i_stride_y - FP_EDGE_PAD,
		        ps_field->pui8_y + ( size_t ) ( i_luma_h - 1 ) * ps_field->i_stride_y - FP_EDGE_PAD,
		        ( size_t ) ( i_luma_w + 2 * FP_EDGE_PAD ) );
	}

	/* chroma */
	for( i_row = 0; i_row < i_chroma_h; i_row++ )
	{
		uint8_t *pui8_row = ps_field->pui8_cb + ( size_t ) i_row * ps_field->i_stride_c;
		memset( pui8_row - FP_EDGE_PAD, pui8_row[ 0 ], FP_EDGE_PAD );
		memset( pui8_row + i_chroma_w, pui8_row[ i_chroma_w - 1 ], FP_EDGE_PAD );
	}
	for( i_pad = 1; i_pad <= FP_EDGE_PAD; i_pad++ )
	{
		memcpy( ps_field->pui8_cb - ( size_t ) i_pad * ps_field->i_stride_c - FP_EDGE_PAD,
		        ps_field->pui8_cb - FP_EDGE_PAD,
		        ( size_t ) ( i_chroma_w + 2 * FP_EDGE_PAD ) );
		memcpy( ps_field->pui8_cb + ( size_t ) ( i_chroma_h + i_pad - 1 ) * ps_field->i_stride_c - FP_EDGE_PAD,
		        ps_field->pui8_cb + ( size_t ) ( i_chroma_h - 1 ) * ps_field->i_stride_c - FP_EDGE_PAD,
		        ( size_t ) ( i_chroma_w + 2 * FP_EDGE_PAD ) );
	}
	/* Cr has identical geometry and content-independent padding */
	for( i_row = 0; i_row < i_chroma_h; i_row++ )
	{
		uint8_t *pui8_row = ps_field->pui8_cr + ( size_t ) i_row * ps_field->i_stride_c;
		memset( pui8_row - FP_EDGE_PAD, pui8_row[ 0 ], FP_EDGE_PAD );
		memset( pui8_row + i_chroma_w, pui8_row[ i_chroma_w - 1 ], FP_EDGE_PAD );
	}
	for( i_pad = 1; i_pad <= FP_EDGE_PAD; i_pad++ )
	{
		memcpy( ps_field->pui8_cr - ( size_t ) i_pad * ps_field->i_stride_c - FP_EDGE_PAD,
		        ps_field->pui8_cr - FP_EDGE_PAD,
		        ( size_t ) ( i_chroma_w + 2 * FP_EDGE_PAD ) );
		memcpy( ps_field->pui8_cr + ( size_t ) ( i_chroma_h + i_pad - 1 ) * ps_field->i_stride_c - FP_EDGE_PAD,
		        ps_field->pui8_cr + ( size_t ) ( i_chroma_h - 1 ) * ps_field->i_stride_c - FP_EDGE_PAD,
		        ( size_t ) ( i_chroma_w + 2 * FP_EDGE_PAD ) );
	}
}

y262_field_pair_t *y262_field_pair_create( y262_t *ps_y262 )
{
	y262_field_pair_t *fp;
	int32_t i_slot, i_field;

	if( ps_y262 == NULL )
	{
		return NULL;
	}

	fp = ( y262_field_pair_t * ) fp_alloc( sizeof( y262_field_pair_t ) );
	if( fp == NULL )
	{
		return NULL;
	}

	fp->ps_y262 = ps_y262;
	fp->i_width = ps_y262->i_sequence_width;
	fp->i_height = ps_y262->i_sequence_height;
	fp->i_field_h = fp->i_height >> 1;
	fp->i_chroma_w = fp->i_width >> 1;
	fp->i_chroma_h = fp->i_height >> 1;
	fp->i_field_chroma_h = fp->i_chroma_h >> 1;
	fp->i_mb_w = fp->i_width >> 4;
	fp->i_mb_h = fp->i_height >> 5;

	fp->i_fcode_x = ps_y262->rgi_fcode[ PICTURE_CODING_FORWARD ][ PICTURE_CODING_HORIZONTAL ];
	fp->i_fcode_y = ps_y262->rgi_fcode[ PICTURE_CODING_FORWARD ][ PICTURE_CODING_VERTICAL ];
	if( fp->i_fcode_x < 1 ) fp->i_fcode_x = 1;
	if( fp->i_fcode_y < 1 ) fp->i_fcode_y = 1;
	fp->i_qcode = ps_y262->i_quantizer;
	if( fp->i_qcode < 1 ) fp->i_qcode = 1;
	if( fp->i_qcode > 31 ) fp->i_qcode = 31;
	fp->i_qtype = ps_y262->b_qscale_type ? 1 : 0;
	fp->b_top_first = ps_y262->b_field_top_first ? 1 : 0;
	fp->b_closed_gop = ps_y262->b_closed_gop ? 1 : 0;

	for( i_slot = 0; i_slot < 2; i_slot++ )
	{
		for( i_field = 0; i_field < 2; i_field++ )
		{
			if( fp_alloc_field_planes( &fp->s_slot[ i_slot ].s_field[ i_field ],
			                          fp->i_width, fp->i_field_h,
			                          fp->i_chroma_w, fp->i_field_chroma_h ) != 0 )
			{
				y262_field_pair_destroy( fp );
				return NULL;
			}
		}
	}

	for( i_field = 0; i_field < 2; i_field++ )
	{
		fp->pui8_src_y[ i_field ] = ( uint8_t * ) fp_alloc( ( size_t ) fp->i_width * fp->i_field_h );
		fp->pui8_src_cb[ i_field ] = ( uint8_t * ) fp_alloc( ( size_t ) fp->i_chroma_w * fp->i_field_chroma_h );
		fp->pui8_src_cr[ i_field ] = ( uint8_t * ) fp_alloc( ( size_t ) fp->i_chroma_w * fp->i_field_chroma_h );
		if( fp->pui8_src_y[ i_field ] == NULL || fp->pui8_src_cb[ i_field ] == NULL || fp->pui8_src_cr[ i_field ] == NULL )
		{
			y262_field_pair_destroy( fp );
			return NULL;
		}
	}

	fp->pui8_recon_y = ( uint8_t * ) fp_alloc( ( size_t ) fp->i_width * fp->i_height );
	fp->pui8_recon_cb = ( uint8_t * ) fp_alloc( ( size_t ) fp->i_chroma_w * fp->i_chroma_h );
	fp->pui8_recon_cr = ( uint8_t * ) fp_alloc( ( size_t ) fp->i_chroma_w * fp->i_chroma_h );
	if( fp->pui8_recon_y == NULL || fp->pui8_recon_cb == NULL || fp->pui8_recon_cr == NULL )
	{
		y262_field_pair_destroy( fp );
		return NULL;
	}

	fp->pui8_ep = ( uint8_t * ) malloc( 1 << 16 );
	if( fp->pui8_ep == NULL )
	{
		y262_field_pair_destroy( fp );
		return NULL;
	}
	fp->s_ep_capacity = 1 << 16;

	return fp;
}

void y262_field_pair_destroy( y262_field_pair_t *fp )
{
	int32_t i_slot, i_field;

	if( fp == NULL )
	{
		return;
	}

	for( i_slot = 0; i_slot < 2; i_slot++ )
	{
		for( i_field = 0; i_field < 2; i_field++ )
		{
			fp_free( fp->s_slot[ i_slot ].s_field[ i_field ].pui8_alloc_y );
			fp_free( fp->s_slot[ i_slot ].s_field[ i_field ].pui8_alloc_cb );
			fp_free( fp->s_slot[ i_slot ].s_field[ i_field ].pui8_alloc_cr );
		}
	}
	for( i_field = 0; i_field < 2; i_field++ )
	{
		fp_free( fp->pui8_src_y[ i_field ] );
		fp_free( fp->pui8_src_cb[ i_field ] );
		fp_free( fp->pui8_src_cr[ i_field ] );
	}
	fp_free( fp->pui8_recon_y );
	fp_free( fp->pui8_recon_cb );
	fp_free( fp->pui8_recon_cr );
	free( fp->pui8_ep );

	fp_free( fp );
}


/*
Apply MPEG-2 start code emulation prevention to a complete callback unit.
The leading four byte start code (00 00 01 XX) is copied verbatim; the
payload following it is escaped so that no 00 00 00/01/02/03 sequence
can appear.
*/
static uint32_t fp_emulation_prevent( y262_field_pair_t *fp, const uint8_t *pui8_in, uint32_t ui_len )
{
	uint32_t ui_out = 0;
	uint32_t i;
	int32_t i_zero_run = 0;
	size_t s_needed;

	/* conservative upper bound: at most one inserted pair per input byte */
	s_needed = ( size_t ) ui_len * 2 + 64;
	if( s_needed > fp->s_ep_capacity )
	{
		uint8_t *pui8_new = ( uint8_t * ) realloc( fp->pui8_ep, s_needed );
		if( pui8_new == NULL )
		{
			return 0;
		}
		fp->pui8_ep = pui8_new;
		fp->s_ep_capacity = s_needed;
	}

	if( ui_len < 4 )
	{
		memcpy( fp->pui8_ep, pui8_in, ui_len );
		return ui_len;
	}

	fp->pui8_ep[ ui_out++ ] = pui8_in[ 0 ];
	fp->pui8_ep[ ui_out++ ] = pui8_in[ 1 ];
	fp->pui8_ep[ ui_out++ ] = pui8_in[ 2 ];
	fp->pui8_ep[ ui_out++ ] = pui8_in[ 3 ];

	for( i = 4; i < ui_len; i++ )
	{
		uint8_t ui8_byte = pui8_in[ i ];

		if( i_zero_run == 2 && ui8_byte <= 0x03 )
		{
			fp->pui8_ep[ ui_out++ ] = 0x00;
			fp->pui8_ep[ ui_out++ ] = 0x03;
			i_zero_run = 0;
		}
		fp->pui8_ep[ ui_out++ ] = ui8_byte;
		if( ui8_byte == 0x00 )
		{
			i_zero_run++;
		}
		else
		{
			i_zero_run = 0;
		}
	}

	return ui_out;
}

/* flush the current bitstream unit, apply emulation prevention and deliver it */
static void fp_emit_unit( y262_field_pair_t *fp, int32_t i_unit_type, int32_t i_don, int32_t i_pon )
{
	y262_t *ps_y262 = fp->ps_y262;
	uint8_t *pui8_raw;
	uint32_t ui_len;
	uint32_t ui_ep_len;
	y262_result_t s_result;

	y262_bitstream_flush( &ps_y262->s_bitstream, &pui8_raw, &ui_len );

	ui_ep_len = fp_emulation_prevent( fp, pui8_raw, ui_len );
	if( ui_ep_len == 0 )
	{
		y262_error( ps_y262, Y262_ERROR_MEMORY, ( int8_t * ) "field pair emulation buffer failure" );
		return;
	}

	if( ps_y262->s_funcs.pf_result_callback != NULL )
	{
		memset( &s_result, 0, sizeof( s_result ) );
		s_result.bitstream_unit.i_type = Y262_RESULT_BITSTREAM;
		s_result.bitstream_unit.i_don = i_don;
		s_result.bitstream_unit.i_pon = i_pon;
		s_result.bitstream_unit.i_unit_type = i_unit_type;
		s_result.bitstream_unit.pui8_unit = fp->pui8_ep;
		s_result.bitstream_unit.i_unit_length = ( int32_t ) ui_ep_len;
		ps_y262->s_funcs.pf_result_callback( ps_y262->p_cb_handle, Y262_RESULT_BITSTREAM, &s_result );
	}
}

static void fp_begin_unit( y262_field_pair_t *fp )
{
	y262_bitstream_reset( &fp->ps_y262->s_bitstream );
}


/* ---- above sequence layer headers (field pair specific) ---- */

static void fp_write_gop_header( y262_field_pair_t *fp )
{
	y262_bitstream_t *ps_bs = &fp->ps_y262->s_bitstream;

	y262_bitstream_write( ps_bs, 1, 24 );
	y262_bitstream_write( ps_bs, STARTCODE_GROUP, 8 );

	/* time code is zero; the frame count advances one per input pair */
	y262_bitstream_write( ps_bs, 0, 1 ); /* drop frame flag */
	y262_bitstream_write( ps_bs, 0, 5 ); /* hours */
	y262_bitstream_write( ps_bs, 0, 6 ); /* minutes */
	y262_bitstream_write( ps_bs, 1, 1 ); /* marker bit */
	y262_bitstream_write( ps_bs, 0, 6 ); /* seconds */
	y262_bitstream_write( ps_bs, fp->i_frame_count & 0x3f, 6 ); /* frames */
	y262_bitstream_write( ps_bs, fp->b_closed_gop ? 1 : 0, 1 ); /* closed gop */
	y262_bitstream_write( ps_bs, 0, 1 ); /* broken link */
}

static void fp_write_picture_header( y262_field_pair_t *fp, int32_t i_picture_type, int32_t i_temporal_reference )
{
	y262_bitstream_t *ps_bs = &fp->ps_y262->s_bitstream;

	y262_bitstream_write( ps_bs, 1, 24 );
	y262_bitstream_write( ps_bs, STARTCODE_PICTURE, 8 );

	y262_bitstream_write( ps_bs, i_temporal_reference & 0x3ff, 10 );
	y262_bitstream_write( ps_bs, i_picture_type, 3 );
	y262_bitstream_write( ps_bs, 0, 16 ); /* vbv delay */

	if( i_picture_type == PICTURE_CODING_TYPE_P || i_picture_type == PICTURE_CODING_TYPE_B )
	{
		y262_bitstream_write( ps_bs, 0, 1 ); /* full_pel_forward_vector */
		y262_bitstream_write( ps_bs, 0x7, 3 ); /* forward f code in picture header (MPEG-2 uses extension f codes) */
	}
	y262_bitstream_write( ps_bs, 0, 1 ); /* extra bit picture */
}

/*
Picture coding extension for a field picture.  picture_structure is
PICTURE_CODING_STRUCTURE_TOP (1) or PICTURE_CODING_STRUCTURE_BOTTOM (2);
repeat_first_field is always 0 and no dct_type syntax exists below for
field pictures.
*/
static void fp_write_picture_coding_extension( y262_field_pair_t *fp, int32_t i_picture_structure )
{
	y262_bitstream_t *ps_bs = &fp->ps_y262->s_bitstream;
	int32_t i_dc_precision = fp->ps_y262->i_intra_dc_precision;

	y262_bitstream_write( ps_bs, 1, 24 );
	y262_bitstream_write( ps_bs, STARTCODE_EXTENSION, 8 );
	y262_bitstream_write( ps_bs, H262_PICTURE_CODING_EXTENSION_ID, 4 );

	y262_bitstream_write( ps_bs, fp->i_fcode_x & 0xf, 4 );
	y262_bitstream_write( ps_bs, fp->i_fcode_y & 0xf, 4 );
	y262_bitstream_write( ps_bs, fp->i_fcode_x & 0xf, 4 );
	y262_bitstream_write( ps_bs, fp->i_fcode_y & 0xf, 4 );

	y262_bitstream_write( ps_bs, i_dc_precision & 0x3, 2 );
	y262_bitstream_write( ps_bs, i_picture_structure & 0x3, 2 );
	y262_bitstream_write( ps_bs, fp->b_top_first ? 1 : 0, 1 ); /* top_field_first / pair order */
	y262_bitstream_write( ps_bs, 0, 1 ); /* frame_pred_frame_dct (frame pictures only) */
	y262_bitstream_write( ps_bs, 0, 1 ); /* concealment_motion_vectors */
	y262_bitstream_write( ps_bs, fp->i_qtype & 1, 1 ); /* q_scale_type */
	y262_bitstream_write( ps_bs, 0, 1 ); /* intra_vlc_format */
	y262_bitstream_write( ps_bs, 0, 1 ); /* alternate_scan */
	y262_bitstream_write( ps_bs, 0, 1 ); /* repeat_first_field */
	y262_bitstream_write( ps_bs, 0, 1 ); /* chroma_420_type (not a progressive frame) */
	y262_bitstream_write( ps_bs, 0, 1 ); /* progressive_frame */
	y262_bitstream_write( ps_bs, 0, 1 ); /* composite_display_flag */
}

static void fp_write_user_data( y262_field_pair_t *fp, const uint8_t *pui8_data, int32_t i_len )
{
	y262_bitstream_t *ps_bs = &fp->ps_y262->s_bitstream;
	int32_t i_idx;

	y262_bitstream_write( ps_bs, 1, 24 );
	y262_bitstream_write( ps_bs, STARTCODE_USER_DATA, 8 );
	for( i_idx = 0; i_idx < i_len; i_idx++ )
	{
		y262_bitstream_write( ps_bs, pui8_data[ i_idx ], 8 );
	}
}

/* emit all user data payloads of one location exactly once (first field attribution) */
static void fp_emit_user_data_where( y262_field_pair_t *fp, const y262_input_picture_t *ps_picture,
                                    int32_t i_where, int32_t i_don, int32_t i_pon )
{
	int32_t i_idx;

	for( i_idx = 0; i_idx < ps_picture->i_num_user_data && i_idx < Y262_MAX_NUM_USER_DATA; i_idx++ )
	{
		if( ps_picture->rgi_user_data_where[ i_idx ] != i_where )
		{
			continue;
		}
		if( ps_picture->rgpui8_user_data[ i_idx ] == NULL || ps_picture->rgi_user_data_len[ i_idx ] <= 0 )
		{
			continue;
		}
		fp_begin_unit( fp );
		fp_write_user_data( fp, ps_picture->rgpui8_user_data[ i_idx ],
		                    ps_picture->rgi_user_data_len[ i_idx ] );
		fp_emit_unit( fp, STARTCODE_USER_DATA, i_don, i_pon );
	}
}


/* ---- parity field extraction and weaving ---- */

/*
Field parity p (0 = even frame rows / top field, 1 = odd frame rows /
bottom field): field row r is original plane row 2r + p.  This is applied
to every plane, including chroma (no per line chroma resampling).
*/
static void fp_extract_field( y262_field_pair_t *fp, const y262_input_picture_t *ps_picture,
                              int32_t i_field_index, int32_t i_parity )
{
	int32_t i_row;

	for( i_row = 0; i_row < fp->i_field_h; i_row++ )
	{
		memcpy( fp->pui8_src_y[ i_field_index ] + ( size_t ) i_row * fp->i_width,
		        ps_picture->pui8_luma + ( size_t ) ( 2 * i_row + i_parity ) * fp->i_width,
		        ( size_t ) fp->i_width );
	}
	for( i_row = 0; i_row < fp->i_field_chroma_h; i_row++ )
	{
		memcpy( fp->pui8_src_cb[ i_field_index ] + ( size_t ) i_row * fp->i_chroma_w,
		        ps_picture->pui8_cb + ( size_t ) ( 2 * i_row + i_parity ) * fp->i_chroma_w,
		        ( size_t ) fp->i_chroma_w );
		memcpy( fp->pui8_src_cr[ i_field_index ] + ( size_t ) i_row * fp->i_chroma_w,
		        ps_picture->pui8_cr + ( size_t ) ( 2 * i_row + i_parity ) * fp->i_chroma_w,
		        ( size_t ) fp->i_chroma_w );
	}
}

/* weave a reconstructed field back into the full frame recon planes */
static void fp_weave_field( y262_field_pair_t *fp, int32_t i_slot, int32_t i_field_index, int32_t i_parity )
{
	fp_field_planes_t *ps_dst = &fp->s_slot[ i_slot ].s_field[ i_field_index ];
	int32_t i_row;

	for( i_row = 0; i_row < fp->i_field_h; i_row++ )
	{
		uint8_t *pui8_dst_row = fp->pui8_recon_y + ( size_t ) ( 2 * i_row + i_parity ) * fp->i_width;
		const uint8_t *pui8_src_row = ps_dst->pui8_y + ( size_t ) i_row * ps_dst->i_stride_y;
		memcpy( pui8_dst_row, pui8_src_row, ( size_t ) fp->i_width );
	}
	for( i_row = 0; i_row < fp->i_field_chroma_h; i_row++ )
	{
		uint8_t *pui8_dst_cb = fp->pui8_recon_cb + ( size_t ) ( 2 * i_row + i_parity ) * fp->i_chroma_w;
		uint8_t *pui8_dst_cr = fp->pui8_recon_cr + ( size_t ) ( 2 * i_row + i_parity ) * fp->i_chroma_w;
		const uint8_t *pui8_src_cb = ps_dst->pui8_cb + ( size_t ) i_row * ps_dst->i_stride_c;
		const uint8_t *pui8_src_cr = ps_dst->pui8_cr + ( size_t ) i_row * ps_dst->i_stride_c;
		memcpy( pui8_dst_cb, pui8_src_cb, ( size_t ) fp->i_chroma_w );
		memcpy( pui8_dst_cr, pui8_src_cr, ( size_t ) fp->i_chroma_w );
	}
}


/* ---- macroblock setup and field syntax writing ---- */

static void fp_setup_macroblock( y262_field_pair_t *fp, y262_slice_t *ps_slice,
                                 int32_t i_bx, int32_t i_by,
                                 const uint8_t *pui8_src_y, const uint8_t *pui8_src_cb, const uint8_t *pui8_src_cr,
                                 fp_field_planes_t *ps_dst )
{
	y262_macroblock_t *ps_mb = &ps_slice->s_macroblock;
	int32_t i_mx = i_bx << 4;
	int32_t i_my = i_by << 4;
	float f_lambda;

	memset( ps_mb, 0, sizeof( y262_macroblock_t ) );

	ps_mb->i_mb_x = i_mx;
	ps_mb->i_mb_y = i_my;
	ps_mb->i_mb_addr = i_by * fp->i_mb_w + i_bx;

	ps_mb->pui8_src_luma = ( uint8_t * ) pui8_src_y + i_mx + ( size_t ) i_my * fp->i_width;
	ps_mb->i_src_luma_stride = fp->i_width;
	ps_mb->pui8_src_cb = ( uint8_t * ) pui8_src_cb + ( i_mx >> 1 ) + ( size_t ) ( i_by << 3 ) * fp->i_chroma_w;
	ps_mb->pui8_src_cr = ( uint8_t * ) pui8_src_cr + ( i_mx >> 1 ) + ( size_t ) ( i_by << 3 ) * fp->i_chroma_w;
	ps_mb->i_src_chroma_stride = fp->i_chroma_w;

	ps_mb->pui8_dst_luma = ps_dst->pui8_y + i_mx + ( size_t ) i_my * ps_dst->i_stride_y;
	ps_mb->i_dst_luma_stride = ps_dst->i_stride_y;
	ps_mb->pui8_dst_cb = ps_dst->pui8_cb + ( i_mx >> 1 ) + ( size_t ) ( i_by << 3 ) * ps_dst->i_stride_c;
	ps_mb->pui8_dst_cr = ps_dst->pui8_cr + ( i_mx >> 1 ) + ( size_t ) ( i_by << 3 ) * ps_dst->i_stride_c;
	ps_mb->i_dst_chroma_stride = ps_dst->i_stride_c;

	ps_mb->i_quantizer = fp->i_qcode;
	ps_mb->i_scaled_quantizer = rgi8_y262_quantiser_scale_table[ fp->i_qtype ][ fp->i_qcode ];

	f_lambda = ( float ) ps_mb->i_scaled_quantizer * ps_mb->i_scaled_quantizer * 0.16f * 0.16f;
	ps_mb->i_lambda = ( int32_t ) floorf( MAX( 1.0f, f_lambda + 0.5f ) * ( float ) ( 1 << Y262_LAMBDA_BITS ) );
	ps_mb->i_lambda_sqr = ( int32_t ) floorf( MAX( 1.0f, sqrtf( f_lambda ) + 0.5f ) );
}

/*
Write one field picture macroblock using field picture syntax:
  macroblock_address_increment (always 1 here)
  macroblock_type VLC
  [P inter] motion_type = 01 (MT_FIELD, 2 bits)
  [P inter] field_select (1 bit) + one 16x16 field motion vector
  [cbp] coded_block_pattern + blocks / [intra] all intra blocks
No dct_type is ever written (field pictures imply field DCT blocks).
Returns the number of bits written.
*/
static int32_t fp_write_macroblock_field( y262_field_pair_t *fp, y262_slice_t *ps_slice,
                                         int32_t b_intra, int32_t i_field_select,
                                         int32_t i_mv_x, int32_t i_mv_y )
{
	y262_t *ps_y262 = fp->ps_y262;
	y262_bitstream_t *ps_bs = &ps_y262->s_bitstream;
	y262_macroblock_t *ps_mb = &ps_slice->s_macroblock;
	int32_t i_bits_start = y262_bitstream_bits( ps_bs );
	int32_t i_mb_type_flags;
	int32_t i_vlc_idx;
	uint32_t ui_pattern;

	/* macroblock_address_increment = 1 (every MB is coded, raster order) */
	y262_bitstream_write( ps_bs, rgs_y262_macroblock_address_increment_table[ 0 ].i_code,
	                      rgs_y262_macroblock_address_increment_table[ 0 ].i_length );

	if( ps_slice->i_picture_type == PICTURE_CODING_TYPE_I )
	{
		/* I field: plain intra (quantizer is constant for the slice) */
		i_vlc_idx = 0; /* rgs_y262_macroblock_type_i_picture_table[0] == INTRA */
		y262_bitstream_write( ps_bs, rgs_y262_macroblock_type_i_picture_table[ i_vlc_idx ].i_code,
		                      rgs_y262_macroblock_type_i_picture_table[ i_vlc_idx ].i_length );
		b_intra = 1;
	}
	else if( b_intra )
	{
		i_mb_type_flags = MACROBLOCK_INTRA;
		for( i_vlc_idx = 0; rgs_y262_macroblock_type_p_picture_table[ i_vlc_idx ].i_code != VLC_SENTINEL; i_vlc_idx++ )
		{
			if( rgui_y262_macroblock_type_p_picture_flags_table[ i_vlc_idx ] == i_mb_type_flags )
			{
				break;
			}
		}
		assert( rgs_y262_macroblock_type_p_picture_table[ i_vlc_idx ].i_code != VLC_SENTINEL );
		y262_bitstream_write( ps_bs, rgs_y262_macroblock_type_p_picture_table[ i_vlc_idx ].i_code,
		                      rgs_y262_macroblock_type_p_picture_table[ i_vlc_idx ].i_length );
	}
	else
	{
		i_mb_type_flags = MACROBLOCK_MOTION_FORWARD;
		if( ps_mb->i_cbp )
		{
			i_mb_type_flags |= MACROBLOCK_PATTERN;
		}
		for( i_vlc_idx = 0; rgs_y262_macroblock_type_p_picture_table[ i_vlc_idx ].i_code != VLC_SENTINEL; i_vlc_idx++ )
		{
			if( rgui_y262_macroblock_type_p_picture_flags_table[ i_vlc_idx ] == i_mb_type_flags )
			{
				break;
			}
		}
		assert( rgs_y262_macroblock_type_p_picture_table[ i_vlc_idx ].i_code != VLC_SENTINEL );
		y262_bitstream_write( ps_bs, rgs_y262_macroblock_type_p_picture_table[ i_vlc_idx ].i_code,
		                      rgs_y262_macroblock_type_p_picture_table[ i_vlc_idx ].i_length );

		/* motion_type = MT_FIELD (1) in a field picture: 2 bits */
		y262_bitstream_write( ps_bs, FIELD_MOTION_TYPE_FIELD, 2 );

		/* field_select selects the reference parity field (0 top, 1 bottom) */
		y262_bitstream_write( ps_bs, i_field_select & 1, 1 );

		/* one 16x16 field motion vector, half sample units, predictor per slice */
		y262_write_motion_vector_delta( ps_y262, ps_slice, fp->i_fcode_x,
		                                i_mv_x - ps_slice->rgi_pmv[ 0 ][ PICTURE_CODING_FORWARD ][ 0 ] );
		y262_write_motion_vector_delta( ps_y262, ps_slice, fp->i_fcode_y,
		                                i_mv_y - ps_slice->rgi_pmv[ 0 ][ PICTURE_CODING_FORWARD ][ 1 ] );
		ps_slice->rgi_pmv[ 0 ][ PICTURE_CODING_FORWARD ][ 0 ] = i_mv_x;
		ps_slice->rgi_pmv[ 0 ][ PICTURE_CODING_FORWARD ][ 1 ] = i_mv_y;
		ps_slice->rgi_pmv[ 1 ][ PICTURE_CODING_FORWARD ][ 0 ] = i_mv_x;
		ps_slice->rgi_pmv[ 1 ][ PICTURE_CODING_FORWARD ][ 1 ] = i_mv_y;
	}

	if( b_intra )
	{
		int32_t i_blk;
		for( i_blk = 0; i_blk < 4; i_blk++ )
		{
			y262_write_intra_block( ps_y262, ps_slice, 0, i_blk );
		}
		y262_write_intra_block( ps_y262, ps_slice, 1, 0 );
		y262_write_intra_block( ps_y262, ps_slice, 2, 0 );

		/* intra MB resets the motion vector predictor */
		y262_slice_reset_predictors_inter( ps_y262, ps_slice );
	}
	else if( ps_mb->i_cbp )
	{
		ui_pattern = ( uint32_t ) ps_mb->rgb_cbp[ 0 ][ 0 ] << 5;
		ui_pattern |= ( uint32_t ) ps_mb->rgb_cbp[ 0 ][ 1 ] << 4;
		ui_pattern |= ( uint32_t ) ps_mb->rgb_cbp[ 0 ][ 2 ] << 3;
		ui_pattern |= ( uint32_t ) ps_mb->rgb_cbp[ 0 ][ 3 ] << 2;
		ui_pattern |= ( uint32_t ) ps_mb->rgb_cbp[ 1 ][ 0 ] << 1;
		ui_pattern |= ( uint32_t ) ps_mb->rgb_cbp[ 2 ][ 0 ] << 0;

		for( i_vlc_idx = 0; rgs_y262_coded_block_pattern_table[ i_vlc_idx ].i_code != VLC_SENTINEL; i_vlc_idx++ )
		{
			if( rgi_y262_coded_block_pattern_lookup_table[ i_vlc_idx ] == ( int32_t ) ui_pattern )
			{
				break;
			}
		}
		assert( rgs_y262_coded_block_pattern_table[ i_vlc_idx ].i_code != VLC_SENTINEL );
		y262_bitstream_write( ps_bs, rgs_y262_coded_block_pattern_table[ i_vlc_idx ].i_code,
		                      rgs_y262_coded_block_pattern_table[ i_vlc_idx ].i_length );

		if( ps_mb->rgb_cbp[ 0 ][ 0 ] ) y262_write_inter_block( ps_y262, ps_slice, 0, 0 );
		if( ps_mb->rgb_cbp[ 0 ][ 1 ] ) y262_write_inter_block( ps_y262, ps_slice, 0, 1 );
		if( ps_mb->rgb_cbp[ 0 ][ 2 ] ) y262_write_inter_block( ps_y262, ps_slice, 0, 2 );
		if( ps_mb->rgb_cbp[ 0 ][ 3 ] ) y262_write_inter_block( ps_y262, ps_slice, 0, 3 );
		if( ps_mb->rgb_cbp[ 1 ][ 0 ] ) y262_write_inter_block( ps_y262, ps_slice, 1, 0 );
		if( ps_mb->rgb_cbp[ 2 ][ 0 ] ) y262_write_inter_block( ps_y262, ps_slice, 2, 0 );

		/* inter MB resets the intra DC predictor */
		y262_slice_reset_predictors_intra( ps_y262, ps_slice );
	}
	else
	{
		/* motion only MB without residual: still reset DC predictor */
		y262_slice_reset_predictors_intra( ps_y262, ps_slice );
	}

	return y262_bitstream_bits( ps_bs ) - i_bits_start;
}


/* ---- per macroblock mode decision ---- */

typedef struct {
	const uint8_t *pui8_y;
	const uint8_t *pui8_cb;
	const uint8_t *pui8_cr;
	int32_t i_stride_y;
	int32_t i_stride_c;
	int32_t i_field_select; /* parity of this reference field in the woven model */
	int32_t i_ref_kind;     /* observation identity */
} fp_ref_candidate_t;

static int32_t fp_mb_ssd( y262_field_pair_t *fp, y262_slice_t *ps_slice )
{
	y262_t *ps_y262 = fp->ps_y262;
	y262_macroblock_t *ps_mb = &ps_slice->s_macroblock;
	int32_t i_ssd;

	i_ssd = ps_y262->s_funcs.f_ssd_16x16( ps_mb->pui8_src_luma, ps_mb->i_src_luma_stride,
	                                      ps_mb->pui8_dst_luma, ps_mb->i_dst_luma_stride );
	i_ssd += ps_y262->s_funcs.f_ssd_8x8( ps_mb->pui8_src_cb, ps_mb->i_src_chroma_stride,
	                                     ps_mb->pui8_dst_cb, ps_mb->i_dst_chroma_stride );
	i_ssd += ps_y262->s_funcs.f_ssd_8x8( ps_mb->pui8_src_cr, ps_mb->i_src_chroma_stride,
	                                     ps_mb->pui8_dst_cr, ps_mb->i_dst_chroma_stride );
	return i_ssd;
}

/*
Evaluate one macroblock in a P field: intra vs every field reference
candidate (real field motion search + full encode/reconstruct + trial
field syntax bit count).  The winning mode is re-encoded so the macroblock
state and the reconstructed field are left in the winning configuration;
the caller then writes the MB for real.
*/
static void fp_encode_p_macroblock( y262_field_pair_t *fp, y262_slice_t *ps_slice,
                                    int32_t i_bx, int32_t i_by,
                                    fp_field_planes_t *ps_dst,
                                    const fp_ref_candidate_t *ps_cands, int32_t i_num_cands,
                                    int32_t i_frame, int32_t i_field, int32_t i_structure )
{
	y262_t *ps_y262 = fp->ps_y262;
	y262_macroblock_t *ps_mb = &ps_slice->s_macroblock;
	int32_t i_cand;
	int32_t i_best_cost = MAX_COST;
	int32_t i_best_intra = 0;
	int32_t i_best_cand = -1;
	int32_t i_best_mv_x = 0, i_best_mv_y = 0, i_best_fs = 0;

	/* predictor / bitstream state saved around trial syntax writes */
	y262_bitstream_t s_bs_saved;
	int32_t ai_pmv_saved[ 2 ][ 2 ][ 2 ];
	int32_t ai_dc_saved[ 3 ];

	memcpy( ai_pmv_saved, ps_slice->rgi_pmv, sizeof( ai_pmv_saved ) );
	memcpy( ai_dc_saved, ps_slice->rgi_dc_dct_pred, sizeof( ai_dc_saved ) );

	/* ---- intra candidate ---- */
	{
		int32_t i_ssd, i_bits, i_cost;

		y262_encode_macroblock_intra( ps_y262, ps_slice, FALSE );
		i_ssd = fp_mb_ssd( fp, ps_slice );

		s_bs_saved = ps_y262->s_bitstream;
		memcpy( ai_pmv_saved, ps_slice->rgi_pmv, sizeof( ai_pmv_saved ) );
		memcpy( ai_dc_saved, ps_slice->rgi_dc_dct_pred, sizeof( ai_dc_saved ) );
		i_bits = fp_write_macroblock_field( fp, ps_slice, 1, 0, 0, 0 );
		ps_y262->s_bitstream = s_bs_saved;
		memcpy( ps_slice->rgi_pmv, ai_pmv_saved, sizeof( ai_pmv_saved ) );
		memcpy( ps_slice->rgi_dc_dct_pred, ai_dc_saved, sizeof( ai_dc_saved ) );

		i_cost = i_ssd + ( ( int64_t ) i_bits * ps_mb->i_lambda >> Y262_LAMBDA_BITS );
		if( i_cost < i_best_cost )
		{
			i_best_cost = i_cost;
			i_best_intra = 1;
			i_best_cand = -1;
		}
	}

	/* ---- inter candidates ---- */
	for( i_cand = 0; i_cand < i_num_cands; i_cand++ )
	{
		y262_me_context_t s_me;
		int32_t i_ssd, i_bits, i_cost;
		y262_reference_picture_t s_ref_desc;
		y262_reference_picture_t s_dst_desc;

		memset( &s_me, 0, sizeof( s_me ) );
		s_me.i_me_call = MECALL_MAIN;
		s_me.i_blk_type = BLOCK_TYPE_16x16;
		s_me.pui8_blk = ps_mb->pui8_src_luma;
		s_me.i_blk_stride = ps_mb->i_src_luma_stride;
		s_me.pui8_ref = ( uint8_t * ) ps_cands[ i_cand ].pui8_y;
		s_me.i_ref_stride = ps_cands[ i_cand ].i_stride_y;
		s_me.i_ref_width = fp->i_width;
		s_me.i_ref_height = fp->i_field_h;
		s_me.i_x_offset = ps_mb->i_mb_x;
		s_me.i_y_offset = ps_mb->i_mb_y;
		s_me.i_min_mv_x = -( 1 << ( 3 + fp->i_fcode_x - 1 ) );
		s_me.i_min_mv_y = -( 1 << ( 3 + fp->i_fcode_y - 1 ) );
		s_me.i_max_mv_x = ( 1 << ( 3 + fp->i_fcode_x - 1 ) ) - 1;
		s_me.i_max_mv_y = ( 1 << ( 3 + fp->i_fcode_y - 1 ) ) - 1;
		s_me.i_pred_mv_x = ps_slice->rgi_pmv[ 0 ][ PICTURE_CODING_FORWARD ][ 0 ];
		s_me.i_pred_mv_y = ps_slice->rgi_pmv[ 0 ][ PICTURE_CODING_FORWARD ][ 1 ];
		s_me.i_lambda = ps_mb->i_lambda_sqr;
		s_me.i_num_candidates_fp = 0;

		y262_motion_search( ps_y262, &s_me );

		/* encode the chosen prediction + residual into the field recon */
		s_ref_desc.pui8_luma = ( uint8_t * ) ps_cands[ i_cand ].pui8_y;
		s_ref_desc.i_stride_luma = ps_cands[ i_cand ].i_stride_y;
		s_ref_desc.pui8_cb = ( uint8_t * ) ps_cands[ i_cand ].pui8_cb;
		s_ref_desc.pui8_cr = ( uint8_t * ) ps_cands[ i_cand ].pui8_cr;
		s_ref_desc.i_stride_chroma = ps_cands[ i_cand ].i_stride_c;

		s_dst_desc.pui8_luma = ps_dst->pui8_y;
		s_dst_desc.i_stride_luma = ps_dst->i_stride_y;
		s_dst_desc.pui8_cb = ps_dst->pui8_cb;
		s_dst_desc.pui8_cr = ps_dst->pui8_cr;
		s_dst_desc.i_stride_chroma = ps_dst->i_stride_c;

		ps_y262->ps_refpic_forward = &s_ref_desc;
		ps_y262->ps_refpic_dst = &s_dst_desc;

		ps_slice->s_mode_decision.s_fw_mv.i_x = s_me.i_best_mv_x;
		ps_slice->s_mode_decision.s_fw_mv.i_y = s_me.i_best_mv_y;
		ps_slice->s_mode_decision.s_fw_mv.i_field = ps_cands[ i_cand ].i_field_select;
		ps_slice->s_mode_decision.s_fw_mv.i_cost = s_me.i_best_mv_sad;

		y262_encode_macroblock_inter( ps_y262, ps_slice, Y262_MBMODE_FW );
		i_ssd = fp_mb_ssd( fp, ps_slice );

		s_bs_saved = ps_y262->s_bitstream;
		memcpy( ai_pmv_saved, ps_slice->rgi_pmv, sizeof( ai_pmv_saved ) );
		memcpy( ai_dc_saved, ps_slice->rgi_dc_dct_pred, sizeof( ai_dc_saved ) );
		i_bits = fp_write_macroblock_field( fp, ps_slice, 0, ps_cands[ i_cand ].i_field_select,
		                                    s_me.i_best_mv_x, s_me.i_best_mv_y );
		ps_y262->s_bitstream = s_bs_saved;
		memcpy( ps_slice->rgi_pmv, ai_pmv_saved, sizeof( ai_pmv_saved ) );
		memcpy( ps_slice->rgi_dc_dct_pred, ai_dc_saved, sizeof( ai_dc_saved ) );

		i_cost = i_ssd + ( ( int64_t ) i_bits * ps_mb->i_lambda >> Y262_LAMBDA_BITS );
		if( i_cost < i_best_cost )
		{
			i_best_cost = i_cost;
			i_best_intra = 0;
			i_best_cand = i_cand;
			i_best_mv_x = s_me.i_best_mv_x;
			i_best_mv_y = s_me.i_best_mv_y;
			i_best_fs = ps_cands[ i_cand ].i_field_select;
		}
	}

	/* restore predictor state as it was before this MB */
	memcpy( ps_slice->rgi_pmv, ai_pmv_saved, sizeof( ai_pmv_saved ) );
	memcpy( ps_slice->rgi_dc_dct_pred, ai_dc_saved, sizeof( ai_dc_saved ) );

	/* re-encode the winner so coeffs and recon are the winning ones */
	if( i_best_intra || i_best_cand < 0 )
	{
		y262_encode_macroblock_intra( ps_y262, ps_slice, FALSE );
		fp_write_macroblock_field( fp, ps_slice, 1, 0, 0, 0 );
	}
	else
	{
		const fp_ref_candidate_t *ps_win = &ps_cands[ i_best_cand ];
		y262_reference_picture_t s_ref_desc;
		y262_reference_picture_t s_dst_desc;

		s_ref_desc.pui8_luma = ( uint8_t * ) ps_win->pui8_y;
		s_ref_desc.i_stride_luma = ps_win->i_stride_y;
		s_ref_desc.pui8_cb = ( uint8_t * ) ps_win->pui8_cb;
		s_ref_desc.pui8_cr = ( uint8_t * ) ps_win->pui8_cr;
		s_ref_desc.i_stride_chroma = ps_win->i_stride_c;

		s_dst_desc.pui8_luma = ps_dst->pui8_y;
		s_dst_desc.i_stride_luma = ps_dst->i_stride_y;
		s_dst_desc.pui8_cb = ps_dst->pui8_cb;
		s_dst_desc.pui8_cr = ps_dst->pui8_cr;
		s_dst_desc.i_stride_chroma = ps_dst->i_stride_c;

		ps_y262->ps_refpic_forward = &s_ref_desc;
		ps_y262->ps_refpic_dst = &s_dst_desc;

		ps_slice->s_mode_decision.s_fw_mv.i_x = i_best_mv_x;
		ps_slice->s_mode_decision.s_fw_mv.i_y = i_best_mv_y;
		ps_slice->s_mode_decision.s_fw_mv.i_field = i_best_fs;

		y262_encode_macroblock_inter( ps_y262, ps_slice, Y262_MBMODE_FW );
		fp_write_macroblock_field( fp, ps_slice, 0, i_best_fs, i_best_mv_x, i_best_mv_y );
	}

	if( i_best_intra || i_best_cand < 0 )
	{
		fp_obs_add( fp, i_frame, i_field, i_structure, i_bx, i_by, 1, 0, 0, 0, -1 );
	}
	else
	{
		fp_obs_add( fp, i_frame, i_field, i_structure, i_bx, i_by, 0,
		            i_best_fs, i_best_mv_x, i_best_mv_y, ps_cands[ i_best_cand ].i_ref_kind );
	}
}

/* encode an I field: every macroblock is intra */
static void fp_encode_i_macroblock( y262_field_pair_t *fp, y262_slice_t *ps_slice,
                                   int32_t i_bx, int32_t i_by,
                                   int32_t i_frame, int32_t i_field, int32_t i_structure )
{
	y262_encode_macroblock_intra( fp->ps_y262, ps_slice, FALSE );
	fp_write_macroblock_field( fp, ps_slice, 1, 0, 0, 0 );
	fp_obs_add( fp, i_frame, i_field, i_structure, i_bx, i_by, 1, 0, 0, 0, -1 );
}


/* ---- encode one field of the current pair ---- */

static void fp_encode_field( y262_field_pair_t *fp, const y262_input_picture_t *ps_picture,
                             int32_t i_field_index, int32_t i_parity, int32_t i_picture_structure,
                             int32_t i_picture_type, int32_t i_slot, int32_t i_prev_slot,
                             int32_t i_don, int32_t i_pon, int32_t b_gop_start )
{
	y262_t *ps_y262 = fp->ps_y262;
	fp_field_planes_t *ps_dst = &fp->s_slot[ i_slot ].s_field[ i_field_index ];
	int32_t i_by, i_bx;

	/* extract this parity field from the full input frame */
	fp_extract_field( fp, ps_picture, i_field_index, i_parity );

	/* picture header (both fields of a pair share the temporal reference) */
	fp_begin_unit( fp );
	fp_write_picture_header( fp, i_picture_type, fp->i_temporal_reference );
	fp_emit_unit( fp, STARTCODE_PICTURE, i_don, i_pon );

	/* picture coding extension with the real field structure */
	fp_begin_unit( fp );
	fp_write_picture_coding_extension( fp, i_picture_structure );
	fp_emit_unit( fp, STARTCODE_EXTENSION, i_don, i_pon );

	/* before slices user data is emitted once, attributed to the first field */
	if( i_field_index == 0 )
	{
		fp_emit_user_data_where( fp, ps_picture, Y262_USER_DATA_BEFORE_SLICES, i_don, i_pon );
	}

	for( i_by = 0; i_by < fp->i_mb_h; i_by++ )
	{
		y262_slice_t s_slice;

		memset( &s_slice, 0, sizeof( s_slice ) );
		s_slice.i_picture_type = i_picture_type;
		s_slice.i_quantizer = fp->i_qcode;
		y262_slice_reset_predictors_intra( ps_y262, &s_slice );
		y262_slice_reset_predictors_inter( ps_y262, &s_slice );

		/* one slice per field macroblock row; slice numbering starts at the field first row */
		fp_begin_unit( fp );
		y262_bitstream_write( &ps_y262->s_bitstream, 1, 24 );
		y262_bitstream_write( &ps_y262->s_bitstream, STARTCODE_SLICE_START + i_by, 8 );
		y262_bitstream_write( &ps_y262->s_bitstream, fp->i_qcode & 0x1f, 5 );
		y262_bitstream_write( &ps_y262->s_bitstream, 0, 1 ); /* intra_slice_flag */

		for( i_bx = 0; i_bx < fp->i_mb_w; i_bx++ )
		{
			fp_setup_macroblock( fp, &s_slice, i_bx, i_by,
			                    fp->pui8_src_y[ i_field_index ],
			                    fp->pui8_src_cb[ i_field_index ],
			                    fp->pui8_src_cr[ i_field_index ],
			                    ps_dst );

			if( i_picture_type == PICTURE_CODING_TYPE_I )
			{
				fp_encode_i_macroblock( fp, &s_slice, i_bx, i_by, i_don / 2, i_field_index, i_picture_structure );
			}
			else
			{
				fp_ref_candidate_t s_cands[ 3 ];
				int32_t i_num_cands = 0;

				if( i_field_index == 0 )
				{
					/*
					First field: only fields of the previous complete pair.
					The decoder keeps first_field=1 for this picture, so every
					field_select addresses the previous reference frame; both
					parities of that pair are legal candidates.
					*/
					if( i_prev_slot >= 0 && !b_gop_start )
					{
						fp_pair_slot_t *ps_prev = &fp->s_slot[ i_prev_slot ];

						/* same parity field of the previous pair */
						s_cands[ i_num_cands ].pui8_y = ps_prev->s_field[ i_field_index ].pui8_y;
						s_cands[ i_num_cands ].pui8_cb = ps_prev->s_field[ i_field_index ].pui8_cb;
						s_cands[ i_num_cands ].pui8_cr = ps_prev->s_field[ i_field_index ].pui8_cr;
						s_cands[ i_num_cands ].i_stride_y = ps_prev->s_field[ i_field_index ].i_stride_y;
						s_cands[ i_num_cands ].i_stride_c = ps_prev->s_field[ i_field_index ].i_stride_c;
						s_cands[ i_num_cands ].i_field_select = i_parity;
						s_cands[ i_num_cands ].i_ref_kind = 0; /* previous pair, same parity field */
						i_num_cands++;

						/* opposite parity field of the previous pair */
						{
							int32_t i_opp_index = i_field_index ^ 1;
							int32_t i_opp_parity = i_parity ^ 1;
							s_cands[ i_num_cands ].pui8_y = ps_prev->s_field[ i_opp_index ].pui8_y;
							s_cands[ i_num_cands ].pui8_cb = ps_prev->s_field[ i_opp_index ].pui8_cb;
							s_cands[ i_num_cands ].pui8_cr = ps_prev->s_field[ i_opp_index ].pui8_cr;
							s_cands[ i_num_cands ].i_stride_y = ps_prev->s_field[ i_opp_index ].i_stride_y;
							s_cands[ i_num_cands ].i_stride_c = ps_prev->s_field[ i_opp_index ].i_stride_c;
							s_cands[ i_num_cands ].i_field_select = i_opp_parity;
							s_cands[ i_num_cands ].i_ref_kind = 1; /* previous pair, opposite parity field */
							i_num_cands++;
						}
					}
				}
				else
				{
					/*
					Second field: the same parity field of the previous complete
					pair plus the just reconstructed first field of this pair.
					The latter is selected with the opposite parity field_select;
					the decoder then uses the current frame (its already decoded
					first field) as the reference.
					*/
					if( i_prev_slot >= 0 )
					{
						fp_pair_slot_t *ps_prev = &fp->s_slot[ i_prev_slot ];
						s_cands[ i_num_cands ].pui8_y = ps_prev->s_field[ 1 ].pui8_y;
						s_cands[ i_num_cands ].pui8_cb = ps_prev->s_field[ 1 ].pui8_cb;
						s_cands[ i_num_cands ].pui8_cr = ps_prev->s_field[ 1 ].pui8_cr;
						s_cands[ i_num_cands ].i_stride_y = ps_prev->s_field[ 1 ].i_stride_y;
						s_cands[ i_num_cands ].i_stride_c = ps_prev->s_field[ 1 ].i_stride_c;
						s_cands[ i_num_cands ].i_field_select = i_parity; /* same parity as this field */
						s_cands[ i_num_cands ].i_ref_kind = 0; /* previous pair, same parity field */
						i_num_cands++;
					}
					{
						fp_field_planes_t *ps_first = &fp->s_slot[ i_slot ].s_field[ 0 ];
						int32_t i_first_parity = fp->b_top_first ? 0 : 1;
						s_cands[ i_num_cands ].pui8_y = ps_first->pui8_y;
						s_cands[ i_num_cands ].pui8_cb = ps_first->pui8_cb;
						s_cands[ i_num_cands ].pui8_cr = ps_first->pui8_cr;
						s_cands[ i_num_cands ].i_stride_y = ps_first->i_stride_y;
						s_cands[ i_num_cands ].i_stride_c = ps_first->i_stride_c;
						s_cands[ i_num_cands ].i_field_select = i_first_parity; /* opposite to this field */
						s_cands[ i_num_cands ].i_ref_kind = 2; /* current pair first field */
						i_num_cands++;
					}
				}

				fp_encode_p_macroblock( fp, &s_slice, i_bx, i_by, ps_dst, s_cands, i_num_cands,
				                        i_don / 2, i_field_index, i_picture_structure );
			}
		}

		y262_bitstream_bytealign( &ps_y262->s_bitstream );
		fp_emit_unit( fp, STARTCODE_SLICE_START, i_don, i_pon );
	}

	/* replicate edges so later motion compensation stays inside the planes */
	fp_pad_field_borders( ps_dst, fp->i_width, fp->i_field_h, fp->i_chroma_w, fp->i_field_chroma_h );

	/* weave this reconstructed field into the full frame recon */
	fp_weave_field( fp, i_slot, i_field_index, i_parity );
}


/* ---- public entry point ---- */

int32_t y262_field_pair_push( y262_field_pair_t *fp, y262_input_picture_t *ps_picture, int32_t i_pon )
{
	y262_t *ps_y262;
	int32_t i_frame;
	int32_t b_gop_start;
	int32_t i_parity0, i_parity1;
	int32_t i_structure0, i_structure1;
	int32_t i_slot, i_prev_slot;
	int32_t i_don0, i_don1;
	int32_t i_type0;

	if( fp == NULL )
	{
		return Y262_PUSH_INPUT_ERR_STATE;
	}
	ps_y262 = fp->ps_y262;

	if( ps_picture == NULL )
	{
		/* all pairs were encoded synchronously on their push; flush is complete */
		fp->b_flushed = 1;
		ps_y262->i_current_eof_pon = fp->i_frame_count;
		return Y262_PUSH_INPUT_FLUSHED;
	}

	/* argument validation happens before any state or reference is touched */
	if( ps_picture->i_frame_structure != Y262_INPUT_PICTURE_FRAME_INTERLACED )
	{
		return Y262_PUSH_INPUT_ERR_ARG;
	}
	if( ps_picture->pui8_luma == NULL || ps_picture->pui8_cb == NULL || ps_picture->pui8_cr == NULL )
	{
		return Y262_PUSH_INPUT_ERR_ARG;
	}
	if( fp->b_flushed )
	{
		return Y262_PUSH_INPUT_ERR_STATE;
	}

	i_frame = fp->i_frame_count;
	b_gop_start = ( i_frame == 0 ) || ( ps_picture->b_start_new_gop != 0 );

	i_parity0 = fp->b_top_first ? 0 : 1;
	i_parity1 = i_parity0 ^ 1;
	i_structure0 = i_parity0 + PICTURE_CODING_STRUCTURE_TOP; /* parity 0 -> TOP(1), parity 1 -> BOTTOM(2) */
	i_structure1 = i_parity1 + PICTURE_CODING_STRUCTURE_TOP;

	i_don0 = 2 * i_frame;
	i_don1 = i_don0 + 1;

	/* alternate pair slots so the previous complete pair stays intact while
	   the new pair is built; the slot two pairs back may be overwritten */
	i_slot = i_frame & 1;
	i_prev_slot = ( i_frame == 0 ) ? -1 : ( i_frame & 1 ) ^ 1;

	if( b_gop_start )
	{
		fp->i_temporal_reference = 0;

		/* sequence header + extensions, once per GOP/pair start */
		fp_begin_unit( fp );
		y262_write_sequence_header( ps_y262 );
		fp_emit_unit( fp, STARTCODE_SEQUENCE_HEADER, i_don0, i_pon );

		fp_begin_unit( fp );
		y262_write_sequence_extension( ps_y262 );
		fp_emit_unit( fp, STARTCODE_EXTENSION, i_don0, i_pon );

		fp_begin_unit( fp );
		y262_write_sequence_display_extension( ps_y262 );
		fp_emit_unit( fp, STARTCODE_EXTENSION, i_don0, i_pon );

		fp_emit_user_data_where( fp, ps_picture, Y262_USER_DATA_AFTER_SEQUENCE, i_don0, i_pon );

		fp_begin_unit( fp );
		fp_write_gop_header( fp );
		fp_emit_unit( fp, STARTCODE_GROUP, i_don0, i_pon );

		fp_emit_user_data_where( fp, ps_picture, Y262_USER_DATA_AFTER_GOP, i_don0, i_pon );

		i_type0 = PICTURE_CODING_TYPE_I;
	}
	else
	{
		i_type0 = PICTURE_CODING_TYPE_P;
	}

	/* first field of the pair (I for a GOP start, otherwise P) */
	fp_encode_field( fp, ps_picture, 0, i_parity0, i_structure0, i_type0,
	                 i_slot, i_prev_slot, i_don0, i_pon, b_gop_start );

	/* second field: always P, may predict the just reconstructed first field */
	fp_encode_field( fp, ps_picture, 1, i_parity1, i_structure1, PICTURE_CODING_TYPE_P,
	                 i_slot, i_prev_slot, i_don1, i_pon, b_gop_start );

	/* one full height woven reconstruction callback per input frame,
	   numbered with the second field decode order and the first field type */
	if( ps_y262->s_funcs.pf_result_callback != NULL )
	{
		y262_result_t s_result;
		y262_picture_t s_original;
		y262_reference_picture_t s_recon;

		memset( &s_result, 0, sizeof( s_result ) );
		memset( &s_original, 0, sizeof( s_original ) );
		memset( &s_recon, 0, sizeof( s_recon ) );

		s_original.pui8_luma = ps_picture->pui8_luma;
		s_original.pui8_cb = ps_picture->pui8_cb;
		s_original.pui8_cr = ps_picture->pui8_cr;

		s_recon.pui8_luma = fp->pui8_recon_y;
		s_recon.i_stride_luma = fp->i_width;
		s_recon.pui8_cb = fp->pui8_recon_cb;
		s_recon.pui8_cr = fp->pui8_recon_cr;
		s_recon.i_stride_chroma = fp->i_chroma_w;

		y262_get_frame_psnr( ps_y262, &s_original, &s_recon, s_result.recon.f64_psnr );

		s_result.recon.i_type = Y262_RESULT_RECON;
		s_result.recon.i_don = i_don1;
		s_result.recon.i_pon = i_pon;
		s_result.recon.i_frame_type = i_type0;
		s_result.recon.pui8_luma = fp->pui8_recon_y;
		s_result.recon.pui8_cb = fp->pui8_recon_cb;
		s_result.recon.pui8_cr = fp->pui8_recon_cr;

		ps_y262->s_funcs.pf_result_callback( ps_y262->p_cb_handle, Y262_RESULT_RECON, &s_result );
	}

	fp->i_frame_count++;
	fp->i_temporal_reference = ( fp->i_temporal_reference + 1 ) & 0x3ff;

	/* observation clock advances by exactly one original frame period per pair */
	fp->i_obs_pairs = fp->i_frame_count;
	fp->i_obs_fields = 2 * fp->i_frame_count;
	fp->i_obs_recons = fp->i_frame_count;
	fp->i_obs_last_pon = i_pon;
	fp->i_obs_last_don = i_don1;
	fp->i64_obs_pair_clock = fp->i_frame_count;

	return Y262_PUSH_INPUT_CONTINUE;
}
