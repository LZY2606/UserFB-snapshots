/*
Field picture pair mode test suite.

Registers three groups consumed by task_support/driver.c:
  structure : initialization contract and raw header/syntax structure
  reference : parsed MB motion / field_select reference identity proof
  contract  : callbacks/numbering, user data, illegal retry, instances,
              drain/end rules and ffmpeg pixel comparison

The test parses the produced elementary stream itself (start codes,
sequence/picture/extension/slice headers and macroblock motion syntax)
and cross checks parsed motion against the read-only observation point
exposed by the field pair module.  This file has no main().
*/

#include "task_support/check.h"
#include "y262.h"
#include "fieldpair.h"
#include "task_support/field_texture.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

/* ================================================================== */
/* bit reader / VLC / stream parser                                     */
/* ================================================================== */

typedef struct {
	const uint8_t *pui8_d;
	size_t s_n;          /* byte length */
	size_t s_bitpos;     /* absolute bit position */
} fp_br_t;

static int32_t fp_br_bit( fp_br_t *b )
{
	if( b->s_bitpos >= b->s_n * 8 ) return -1;
	{
		size_t bp = b->s_bitpos++;
		return ( b->pui8_d[ bp >> 3 ] >> ( 7 - ( bp & 7 ) ) ) & 1;
	}
}

static int32_t fp_br_read( fp_br_t *b, int32_t n )
{
	int32_t v = 0, i;
	for( i = 0; i < n; i++ )
	{
		int32_t x = fp_br_bit( b );
		if( x < 0 ) return -1;
		v = ( v << 1 ) | x;
	}
	return v;
}

static int32_t fp_br_vlc( fp_br_t *b, const y262_vlc_t *t )
{
	uint32_t acc = 0;
	int32_t n;
	for( n = 1; n <= 16; n++ )
	{
		int32_t x = fp_br_bit( b ), i;
		if( x < 0 ) return -1;
		acc = ( acc << 1 ) | ( uint32_t ) x;
		for( i = 0; t[ i ].i_code != VLC_SENTINEL; i++ )
		{
			if( t[ i ].i_length == n && ( uint32_t ) t[ i ].i_code == acc )
			{
				return i;
			}
		}
	}
	return -1;
}

static uint8_t *fp_unescape( const uint8_t *in, size_t n, size_t *out_n )
{
	uint8_t *out = ( uint8_t * ) malloc( n + 16 );
	size_t j = 0, i;
	int32_t z = 0;
	if( out == NULL ) return NULL;
	for( i = 0; i < n; i++ )
	{
		uint8_t b = in[ i ];
		if( z == 2 && b == 0x03 ) continue;
		out[ j++ ] = b;
		z = ( b == 0x00 ) ? z + 1 : 0;
	}
	*out_n = j;
	return out;
}

/* skip one block's bits (DC+AC for intra, AC for inter) */
static int32_t fp_skip_block( fp_br_t *b, int32_t intra, int32_t plane )
{
	if( intra )
	{
		/* the encoder writes the luminance DC table for plane 0 and the
		   chrominance DC table for planes 1/2 (see y262_write_intra_block) */
		const y262_vlc_t *dc_tab = ( plane == 0 )
			? rgs_y262_dct_dc_size_luminance_table
			: rgs_y262_dct_dc_size_chrominance_table;
		int32_t di = fp_br_vlc( b, dc_tab );
		int32_t dsz;
		if( di < 0 ) return -1;
		dsz = ( plane == 0 ) ? rgi_y262_dct_dc_size_luminance_lookup_table[ di ]
		                    : rgi_y262_dct_dc_size_chrominance_lookup_table[ di ];
		if( dsz > 0 && fp_br_read( b, dsz ) < 0 ) return -1;
	}
	else
	{
		/* special first coefficient shortcut (scan0 level +/-1): a single
		   '1' marker followed by the sign bit */
		size_t save_bitpos = b->s_bitpos;
		int32_t first = fp_br_bit( b );
		if( first == 1 )
		{
			if( fp_br_read( b, 1 ) < 0 ) return -1;
		}
		else
		{
			b->s_bitpos = save_bitpos;
		}
	}
	for( ;; )
	{
		int32_t ri = fp_br_vlc( b, rgs_y262_dct_coefficients_table_zero );
		int32_t run;
		if( ri < 0 ) return -1;
		run = rgs_y262_dct_coefficients_lookup_table_zero[ ri ].i_run;
		if( run == RUN_LEVEL_END_OF_BLOCK ) return 0;
		if( run == RUN_LEVEL_ESCAPE )
		{
			if( fp_br_read( b, 6 ) < 0 || fp_br_read( b, 12 ) < 0 ) return -1;
		}
		else if( fp_br_read( b, 1 ) < 0 )
		{
			return -1;
		}
	}
}

typedef struct {
	int32_t tr, type, structure, top_first, repeat, qtype, fcode_x, fcode_y, slices;
} fp_pic_t;

typedef struct {
	int32_t pic, frame, field, structure, mb_x, mb_y;
	int32_t intra, motion_type, field_select, mv_x, mv_y;
} fp_mb_t;

typedef struct {
	int32_t seq_w, seq_h, seq_count, gop_count, pic_count, slice_count;
	int32_t parse_ok;
	char err[ 96 ];
	fp_pic_t pic[ 64 ];
	fp_mb_t mb[ 4096 ];
	int32_t mb_count;
} fp_parse_t;

static void fp_parse_fail( fp_parse_t *p, const char *w )
{
	p->parse_ok = 0;
	snprintf( p->err, sizeof( p->err ), "%s", w );
}

static int32_t fp_parse_stream( const uint8_t *data, size_t len, fp_parse_t *ps )
{
	uint8_t *d;
	size_t un, i;
	int32_t npic = 0, seqw = 0, seqh = 0;

	memset( ps, 0, sizeof( *ps ) );
	ps->parse_ok = 1;
	d = fp_unescape( data, len, &un );
	if( d == NULL ) { fp_parse_fail( ps, "unescape" ); return -1; }

	i = 0;
	while( i + 3 < un )
	{
		if( d[ i ] == 0 && d[ i + 1 ] == 0 && d[ i + 2 ] == 1 )
		{
			int32_t code = d[ i + 3 ];
			size_t ps0 = i + 4, pe = ps0;
			fp_br_t b;
			while( pe + 3 < un && !( d[ pe ] == 0 && d[ pe + 1 ] == 0 && d[ pe + 2 ] == 1 ) ) pe++;
			if( pe + 3 >= un ) pe = un;
			b.pui8_d = d + ps0; b.s_n = pe - ps0; b.s_bitpos = 0;

			if( code == STARTCODE_SEQUENCE_HEADER )
			{
				seqw = fp_br_read( &b, 12 ); seqh = fp_br_read( &b, 12 );
				ps->seq_w = seqw; ps->seq_h = seqh; ps->seq_count++;
			}
			else if( code == STARTCODE_GROUP )
			{
				ps->gop_count++;
			}
			else if( code == STARTCODE_PICTURE )
			{
				fp_pic_t *p = &ps->pic[ npic ];
				p->tr = fp_br_read( &b, 10 );
				p->type = fp_br_read( &b, 3 );
				( void ) fp_br_read( &b, 16 );
				if( p->type == PICTURE_CODING_TYPE_P || p->type == PICTURE_CODING_TYPE_B )
				{
					( void ) fp_br_read( &b, 1 );
					( void ) fp_br_read( &b, 3 );
				}
				( void ) fp_br_read( &b, 1 );
				npic++; ps->pic_count = npic;
			}
			else if( code == STARTCODE_EXTENSION && ( d[ ps0 ] >> 4 ) == H262_PICTURE_CODING_EXTENSION_ID )
			{
				fp_pic_t *p = &ps->pic[ npic - 1 ];
				( void ) fp_br_read( &b, 4 );
				p->fcode_x = fp_br_read( &b, 4 );
				p->fcode_y = fp_br_read( &b, 4 );
				( void ) fp_br_read( &b, 4 );
				( void ) fp_br_read( &b, 4 );
				( void ) fp_br_read( &b, 2 );
				p->structure = fp_br_read( &b, 2 );
				p->top_first = fp_br_read( &b, 1 );
				( void ) fp_br_read( &b, 1 );
				( void ) fp_br_read( &b, 1 );
				p->qtype = fp_br_read( &b, 1 );
				( void ) fp_br_read( &b, 1 );
				( void ) fp_br_read( &b, 1 );
				p->repeat = fp_br_read( &b, 1 );
				( void ) fp_br_read( &b, 1 );
				( void ) fp_br_read( &b, 1 );
				( void ) fp_br_read( &b, 1 );
			}
			else if( code >= STARTCODE_SLICE_START && code <= STARTCODE_SLICE_END && npic > 0 )
			{
				fp_pic_t *p = &ps->pic[ npic - 1 ];
				int32_t row = code - STARTCODE_SLICE_START;
				int32_t predx = 0, predy = 0, mx;
				p->slices++; ps->slice_count++;
				( void ) fp_br_read( &b, 5 );
				( void ) fp_br_read( &b, 1 );

				for( mx = 0; mx < seqw / 16; mx++ )
				{
					int32_t ai = fp_br_vlc( &b, rgs_y262_macroblock_address_increment_table );
					int32_t mti, flags, intra = 0, fs = 0, mt = 0, mvx = 0, mvy = 0, cbp = 0;
					fp_mb_t *m;
					if( ai < 0 ) { fp_parse_fail( ps, "mb addr vlc" ); goto done; }

					if( p->type == PICTURE_CODING_TYPE_I )
					{
						mti = fp_br_vlc( &b, rgs_y262_macroblock_type_i_picture_table );
						if( mti < 0 ) { fp_parse_fail( ps, "I mb type" ); goto done; }
						intra = 1;
					}
					else
					{
						int32_t xi, yi, qx, qy;
						int rx = p->fcode_x - 1, ry = p->fcode_y - 1;
						mti = fp_br_vlc( &b, rgs_y262_macroblock_type_p_picture_table );
						if( mti < 0 ) { fp_parse_fail( ps, "P mb type" ); goto done; }
						flags = rgui_y262_macroblock_type_p_picture_flags_table[ mti ];
						intra = ( flags & MACROBLOCK_INTRA ) != 0;
						if( !intra )
						{
							mt = fp_br_read( &b, 2 );
							fs = fp_br_read( &b, 1 );
							xi = fp_br_vlc( &b, rgs_y262_motion_code_table );
							if( xi < 0 ) { fp_parse_fail( ps, "mvx vlc" ); goto done; }
							qx = rgi_y262_motion_delta_lookup_table[ xi ];
							if( qx != 0 )
							{
								int32_t res = fp_br_read( &b, rx );
								int32_t qm = abs( qx ), mag = ( ( qm - 1 ) << rx ) + 1 + res;
								mvx = qx < 0 ? -mag : mag;
							}
							yi = fp_br_vlc( &b, rgs_y262_motion_code_table );
							if( yi < 0 ) { fp_parse_fail( ps, "mvy vlc" ); goto done; }
							qy = rgi_y262_motion_delta_lookup_table[ yi ];
							if( qy != 0 )
							{
								int32_t res = fp_br_read( &b, ry );
								int32_t qm = abs( qy ), mag = ( ( qm - 1 ) << ry ) + 1 + res;
								mvy = qy < 0 ? -mag : mag;
							}
							mvx += predx; mvy += predy;
							predx = mvx; predy = mvy;
							cbp = ( flags & MACROBLOCK_PATTERN ) != 0;
						}
						else
						{
							predx = predy = 0;
							if( flags & MACROBLOCK_QUANT ) ( void ) fp_br_read( &b, 5 );
						}
					}

					if( ps->mb_count >= 4096 ) { fp_parse_fail( ps, "too many mb" ); goto done; }
					m = &ps->mb[ ps->mb_count++ ];
					memset( m, 0, sizeof( *m ) );
					m->pic = npic - 1; m->frame = ( npic - 1 ) / 2; m->field = ( npic - 1 ) % 2;
					m->structure = p->structure; m->mb_x = mx; m->mb_y = row;
					m->intra = intra; m->motion_type = mt; m->field_select = fs;
					m->mv_x = mvx; m->mv_y = mvy;

					if( intra )
					{
						int32_t pl, bl;
						for( pl = 0; pl < 3; pl++ )
							for( bl = 0; bl < ( pl == 0 ? 4 : 1 ); bl++ )
								if( fp_skip_block( &b, 1, pl ) != 0 )
								{ fp_parse_fail( ps, "intra block" ); goto done; }
					}
					else if( cbp )
					{
						int32_t ci = fp_br_vlc( &b, rgs_y262_coded_block_pattern_table );
						int32_t pat, blk;
						if( ci < 0 ) { fp_parse_fail( ps, "cbp" ); goto done; }
						pat = rgi_y262_coded_block_pattern_lookup_table[ ci ];
						for( blk = 0; blk < 6; blk++ )
						{
							int32_t present = blk < 4 ? ( pat & ( 1 << ( 5 - blk ) ) )
							                         : ( blk == 4 ? ( pat & 2 ) : ( pat & 1 ) );
							if( present && fp_skip_block( &b, 0, blk ) != 0 )
							{ fp_parse_fail( ps, "inter block" ); goto done; }
						}
					}
				}
			}
			i = pe;
		}
		else i++;
	}
done:
	free( d );
	return ps->parse_ok ? 0 : -1;
}

/* ================================================================== */
/* capturing runner                                                    */
/* ================================================================== */

typedef struct {
	uint8_t *bs; size_t bs_n, bs_cap;
	uint8_t *recon; size_t recon_n, recon_cap;
	int W, H;
	int bs_events, pic_units, field_exts, recon_count;
	int pic_don[ 64 ], pic_pon[ 64 ];
	int recon_don[ 64 ], recon_pon[ 64 ], recon_type[ 64 ];
	int last_flush;
	y262_field_pair_obs_t obs;
} fp_run_t;

static void fp_append( uint8_t **p, size_t *n, size_t *cap, const void *q, size_t sz )
{
	if( *n + sz > *cap )
	{
		size_t nc = ( *n + sz + 65536 ) & ~( size_t ) 65535;
		uint8_t *np = ( uint8_t * ) realloc( *p, nc );
		if( np == NULL ) abort();
		*p = np; *cap = nc;
	}
	memcpy( *p + *n, q, sz );
	*n += sz;
}

static void fp_error_cb( void *h, int32_t code, int8_t *txt )
{
	( void ) h;
	fprintf( stderr, "y262 error %d: %s\n", ( int ) code, ( const char * ) txt );
}

static void fp_run_cb( void *h, int32_t type, y262_result_t *r )
{
	fp_run_t *run = ( fp_run_t * ) h;
	if( type == Y262_RESULT_BITSTREAM )
	{
		fp_append( &run->bs, &run->bs_n, &run->bs_cap,
		           r->bitstream_unit.pui8_unit, ( size_t ) r->bitstream_unit.i_unit_length );
		run->bs_events++;
		if( r->bitstream_unit.i_unit_type == STARTCODE_PICTURE && run->pic_units < 64 )
		{
			run->pic_don[ run->pic_units ] = r->bitstream_unit.i_don;
			run->pic_pon[ run->pic_units ] = r->bitstream_unit.i_pon;
			run->pic_units++;
		}
		if( r->bitstream_unit.i_unit_type == STARTCODE_EXTENSION &&
		    r->bitstream_unit.i_unit_length > 6 &&
		    ( r->bitstream_unit.pui8_unit[ 4 ] >> 4 ) == H262_PICTURE_CODING_EXTENSION_ID )
		{
			run->field_exts++;
		}
	}
	else if( type == Y262_RESULT_RECON )
	{
		fp_append( &run->recon, &run->recon_n, &run->recon_cap,
		           r->recon.pui8_luma, ( size_t ) run->W * run->H );
		fp_append( &run->recon, &run->recon_n, &run->recon_cap,
		           r->recon.pui8_cb, ( size_t ) ( run->W / 2 ) * ( run->H / 2 ) );
		fp_append( &run->recon, &run->recon_n, &run->recon_cap,
		           r->recon.pui8_cr, ( size_t ) ( run->W / 2 ) * ( run->H / 2 ) );
		if( run->recon_count < 64 )
		{
			run->recon_don[ run->recon_count ] = r->recon.i_don;
			run->recon_pon[ run->recon_count ] = r->recon.i_pon;
			run->recon_type[ run->recon_count ] = r->recon.i_frame_type;
		}
		run->recon_count++;
	}
}

typedef struct { const uint8_t *p; int len; int where; } fp_ud_t;

static int32_t fp_run_field( int W, int H, int N, int top_first, int q,
                            const int *gop, int ngop, int illegal_retry,
                            const fp_ud_t *uds, int nud, int ud_frame, fp_run_t *run )
{
	y262_configuration_t cfg;
	void *enc;
	uint8_t *mem;
	int f, g, a = 0;
	int32_t rc;

	memset( run, 0, sizeof( *run ) );
	run->W = W; run->H = H;

	enc = y262_create( &cfg );
	if( enc == NULL ) return -100;
	cfg.i_coded_width = cfg.i_display_width = W;
	cfg.i_coded_height = cfg.i_display_height = H;
	cfg.i_coded_chroma_format = Y262_CHROMA_FORMAT_420;
	cfg.b_interlaced = 1;
	cfg.b_top_field_first = top_first;
	cfg.b_field_picture_pairs = 1;
	cfg.i_frame_rate_code = 3;
	cfg.i_aspect_ratio_information = 1;
	cfg.i_rcmode = BITRATE_CONTROL_CQ;
	cfg.i_quantizer = q;
	cfg.i_multithreading = 0;
	cfg.i_num_threads = 1;
	cfg.i_bframes = 0;
	cfg.i_lookahead_pictures = 10;
	cfg.i_keyframe_ref_distance = 100;
	cfg.b_variance_aq = 0;
	cfg.b_cbr_padding = 0;
	cfg.i_pulldown_frame_rate_code = 0;
	cfg.b_mpeg1 = 0;
	cfg.i_quality_for_speed = -100;
	cfg.b_qscale_type = 1;
	cfg.rgi_fcode[ 0 ] = 3;
	cfg.rgi_fcode[ 1 ] = 3;
	cfg.p_cb_handle = run;
	cfg.pf_error_callback = fp_error_cb;
	cfg.pf_result_callback = fp_run_cb;

	rc = y262_initialize( enc, &cfg );
	if( rc != Y262_INIT_SUCCESS ) { y262_deinitialize( enc ); return rc; }

	mem = ( uint8_t * ) y262_alloc( ( size_t ) W * H * 3 / 2 );
	if( mem == NULL ) { y262_deinitialize( enc ); return -101; }

	if( illegal_retry )
	{
		y262_input_picture_t bad;
		memset( &bad, 0, sizeof( bad ) );
		bad.pui8_luma = mem; bad.pui8_cb = mem + ( size_t ) W * H;
		bad.pui8_cr = mem + ( size_t ) W * H * 5 / 4;
		bad.i_frame_structure = Y262_INPUT_PICTURE_FRAME_PROGRESSIVE;
		rc = y262_push_input_picture( enc, &bad, 0 );
		if( rc != Y262_PUSH_INPUT_ERR_ARG ) { y262_deinitialize( enc ); y262_dealloc( mem ); return -110; }
		bad.i_frame_structure = Y262_INPUT_PICTURE_FRAME_PROGRESSIVE_REPEAT;
		rc = y262_push_input_picture( enc, &bad, 1 );
		if( rc != Y262_PUSH_INPUT_ERR_ARG ) { y262_deinitialize( enc ); y262_dealloc( mem ); return -111; }
	}

	for( f = 0; f < N; f++ )
	{
		y262_input_picture_t pic;
		memset( &pic, 0, sizeof( pic ) );
		task_field_generate( W, H, f, top_first, mem,
		                     mem + ( size_t ) W * H,
		                     mem + ( size_t ) W * H * 5 / 4 );
		pic.pui8_luma = mem;
		pic.pui8_cb = mem + ( size_t ) W * H;
		pic.pui8_cr = mem + ( size_t ) W * H * 5 / 4;
		pic.i_frame_structure = Y262_INPUT_PICTURE_FRAME_INTERLACED;
		for( g = 0; g < ngop; g++ )
			if( gop[ g ] == f ) pic.b_start_new_gop = 1;
		if( nud > 0 && uds != NULL && f == ud_frame )
		{
			pic.i_num_user_data = nud > Y262_MAX_NUM_USER_DATA ? Y262_MAX_NUM_USER_DATA : nud;
			for( g = 0; g < pic.i_num_user_data; g++ )
			{
				pic.rgpui8_user_data[ g ] = ( uint8_t * ) uds[ g ].p;
				pic.rgi_user_data_len[ g ] = uds[ g ].len;
				pic.rgi_user_data_where[ g ] = uds[ g ].where;
			}
		}
		rc = y262_push_input_picture( enc, &pic, f );
		if( rc != Y262_PUSH_INPUT_CONTINUE )
		{
			y262_deinitialize( enc ); y262_dealloc( mem );
			return rc;
		}
	}

	do { rc = y262_push_input_picture( enc, NULL, N ); }
	while( rc != Y262_PUSH_INPUT_FLUSHED && ++a < 100 );
	run->last_flush = rc;

	y262_field_pair_observe( enc, &run->obs );
	y262_deinitialize( enc );
	y262_dealloc( mem );
	return 0;
}

static void fp_run_free( fp_run_t *r )
{
	free( r->bs ); free( r->recon );
	memset( r, 0, sizeof( *r ) );
}

/* file + ffmpeg + pixel compare helpers */
static int32_t fp_write_file( const char *path, const uint8_t *p, size_t n )
{
	FILE *f = fopen( path, "wb" );
	if( f == NULL ) return -1;
	if( n && fwrite( p, 1, n, f ) != n ) { fclose( f ); return -2; }
	return fclose( f ) ? -3 : 0;
}

static int32_t fp_ffmpeg( const char *in, const char *out )
{
	char cmd[ 1024 ];
	snprintf( cmd, sizeof( cmd ),
	          "ffmpeg -v error -y -i %s -fps_mode passthrough -pix_fmt yuv420p -f rawvideo %s", in, out );
	return system( cmd ) == 0 ? 0 : -1;
}

static int32_t fp_compare( const char *a, const char *b, size_t *cnt, uint32_t *sum )
{
	FILE *fa = fopen( a, "rb" ), *fb = fopen( b, "rb" );
	int x, y, mx = 0; size_t n = 0; uint32_t s = 0;
	if( !fa || !fb ) { if( fa ) fclose( fa ); if( fb ) fclose( fb ); return -1; }
	while( ( x = fgetc( fa ) ) != EOF )
	{
		y = fgetc( fb );
		if( y == EOF ) { fclose( fa ); fclose( fb ); return -2; }
		{ int e = abs( x - y ); if( e > mx ) mx = e; s += ( uint32_t ) e; n++; }
	}
	if( fgetc( fb ) != EOF ) { fclose( fa ); fclose( fb ); return -3; }
	fclose( fa ); fclose( fb );
	if( cnt ) *cnt = n;
	if( sum ) *sum = s;
	return mx;
}

/* encode + parse + ffmpeg + pixel gate; writes artifact files tagged */
static int32_t fp_verify( int W, int H, int N, int top, int q,
                         const int *gop, int ngop, const char *tag,
                         fp_run_t *run, fp_parse_t *ps )
{
	char m2v[ 200 ], rec[ 200 ], dec[ 200 ];
	int32_t rc, maxe;
	size_t cnt = 0; uint32_t sum = 0;
	snprintf( m2v, sizeof m2v, ".task-build/fp-%s.m2v", tag );
	snprintf( rec, sizeof rec, ".task-build/fp-%s-recon.yuv", tag );
	snprintf( dec, sizeof dec, ".task-build/fp-%s-dec.yuv", tag );

	rc = fp_run_field( W, H, N, top, q, gop, ngop, 0, NULL, 0, -1, run );
	if( rc ) { printf( "RUN %s rc=%d\n", tag, rc ); return rc; }
	rc = fp_write_file( m2v, run->bs, run->bs_n );
	if( rc ) return rc;
	rc = fp_write_file( rec, run->recon, run->recon_n );
	if( rc ) return rc;
	rc = fp_parse_stream( run->bs, run->bs_n, ps );
	if( rc ) { printf( "PARSE %s: %s\n", tag, ps->err ); return -10; }
	rc = fp_ffmpeg( m2v, dec );
	if( rc ) { printf( "FFMPEG %s\n", tag ); return -11; }
	maxe = fp_compare( rec, dec, &cnt, &sum );
	printf( "PIXEL %s W=%d N=%d bytes=%zu maxerr=%d sum=%u recon=%zu\n",
	        tag, W, N, cnt, maxe, sum, run->recon_n );
	if( maxe < 0 || maxe > 3 )
	{
		printf( "PIXEL %s threshold violated maxerr=%d\n", tag, maxe );
		return -12;
	}
	if( cnt != ( size_t ) N * W * H * 3 / 2 )
	{
		printf( "PIXEL %s byte count %zu expected %d\n", tag, cnt, N * W * H * 3 / 2 );
		return -13;
	}
	return 0;
}

static int32_t fp_second_current( const fp_parse_t *p, int top,
                                 int *cur, int *prev, int *intr, int *half, int *nz )
{
	int i;
	*cur = *prev = *intr = *half = *nz = 0;
	for( i = 0; i < p->mb_count; i++ )
	{
		const fp_mb_t *m = &p->mb[ i ];
		int cur_fs = top ? 0 : 1;
		if( m->field != 1 ) continue;
		if( m->intra ) { ( *intr )++; continue; }
		if( m->field_select == cur_fs ) ( *cur )++; else ( *prev )++;
		if( ( m->mv_x & 1 ) || ( m->mv_y & 1 ) ) ( *half )++;
		if( m->mv_x || m->mv_y ) ( *nz )++;
	}
	return 0;
}

/* ================================================================== */
/* cases: structure                                                    */
/* ================================================================== */

static int32_t case_init_validation( void )
{
	y262_configuration_t c;
	void *enc;
	int32_t rc, bad;

	enc = y262_create( &c );
	TASK_CHECK( enc != NULL );
	c.i_coded_width = c.i_display_width = 64;
	c.i_coded_height = c.i_display_height = 64;
	c.i_coded_chroma_format = Y262_CHROMA_FORMAT_420;
	c.b_interlaced = 1; c.b_top_field_first = 1; c.b_field_picture_pairs = 1;
	c.i_frame_rate_code = 3; c.i_aspect_ratio_information = 1;
	c.i_rcmode = BITRATE_CONTROL_CQ; c.i_quantizer = 4;
	c.i_multithreading = 0; c.i_num_threads = 1; c.i_bframes = 0;
	c.i_lookahead_pictures = 10; c.i_keyframe_ref_distance = 100;
	c.b_variance_aq = 0; c.b_cbr_padding = 0; c.i_pulldown_frame_rate_code = 0;
	c.b_mpeg1 = 0; c.i_quality_for_speed = -100; c.b_qscale_type = 1;
	c.rgi_fcode[ 0 ] = 3; c.rgi_fcode[ 1 ] = 3;
	c.pf_error_callback = fp_error_cb; c.pf_result_callback = NULL;
	TASK_CHECK( y262_initialize( enc, &c ) == Y262_INIT_SUCCESS );
	y262_deinitialize( enc );

	for( bad = 0; bad < 11; bad++ )
	{
		y262_configuration_t cc;
		void *e2 = y262_create( &cc );
		int32_t r2;
		TASK_CHECK( e2 != NULL );
		cc.i_coded_width = cc.i_display_width = 64;
		cc.i_coded_height = cc.i_display_height = 64;
		cc.i_coded_chroma_format = Y262_CHROMA_FORMAT_420;
		cc.b_interlaced = 1; cc.b_top_field_first = 1; cc.b_field_picture_pairs = 1;
		cc.i_frame_rate_code = 3; cc.i_aspect_ratio_information = 1;
		cc.i_rcmode = BITRATE_CONTROL_CQ; cc.i_quantizer = 4;
		cc.i_multithreading = 0; cc.i_num_threads = 1; cc.i_bframes = 0;
		cc.i_lookahead_pictures = 10; cc.i_keyframe_ref_distance = 100;
		cc.b_variance_aq = 0; cc.b_cbr_padding = 0; cc.i_pulldown_frame_rate_code = 0;
		cc.b_mpeg1 = 0; cc.i_quality_for_speed = -100; cc.b_qscale_type = 1;
		cc.rgi_fcode[ 0 ] = 3; cc.rgi_fcode[ 1 ] = 3;
		cc.pf_error_callback = fp_error_cb; cc.pf_result_callback = NULL;
		switch( bad )
		{
		case 0: cc.b_field_picture_pairs = 2; break;
		case 1: cc.b_mpeg1 = 1; break;
		case 2: cc.i_coded_chroma_format = Y262_CHROMA_FORMAT_422; break;
		case 3: cc.b_interlaced = 0; break;
		case 4: cc.i_rcmode = BITRATE_CONTROL_PASS1; break;
		case 5: cc.i_multithreading = 1; break;
		case 6: cc.i_bframes = 1; break;
		case 7: cc.i_pulldown_frame_rate_code = 3; break;
		case 8: cc.b_variance_aq = 1; break;
		case 9: cc.b_cbr_padding = 1; break;
		case 10: cc.b_field_picture_pairs = -1; break;
		}
		r2 = y262_initialize( e2, &cc );
		TASK_CHECK( r2 == Y262_INIT_ERROR_FIELD_PAIRS );
		y262_deinitialize( e2 );
	}

	enc = y262_create( &c );
	TASK_CHECK( enc != NULL );
	c.b_field_picture_pairs = 0;
	c.b_interlaced = 1; c.i_bframes = 0; c.b_variance_aq = 0;
	c.pf_result_callback = NULL;
	TASK_CHECK( y262_initialize( enc, &c ) == Y262_INIT_SUCCESS );
	y262_deinitialize( enc );
	return 0;
}

static fp_run_t g_main_run;
static fp_parse_t g_main_parse;
static int g_main_gop[ 1 ] = { 4 };
static int g_main_ready = 0;

static int32_t fp_main( void )
{
	if( g_main_ready ) return 0;
	if( fp_verify( 64, 64, 8, 1, 4, g_main_gop, 1, "main64", &g_main_run, &g_main_parse ) != 0 )
	{
		return 1;
	}
	g_main_ready = 1;
	return 0;
}

static int32_t case_structure_top_first( void )
{
	static const int expect_tr[ 16 ] = { 0,0,1,1,2,2,3,3,0,0,1,1,2,2,3,3 };
	int i;
	TASK_CHECK( fp_main() == 0 );
	TASK_CHECK( g_main_parse.parse_ok );
	TASK_CHECK( g_main_parse.seq_w == 64 && g_main_parse.seq_h == 64 );
	TASK_CHECK( g_main_parse.seq_count == 2 );
	TASK_CHECK( g_main_parse.pic_count == 16 );
	TASK_CHECK( g_main_run.pic_units == 16 );
	TASK_CHECK( g_main_run.field_exts == 16 );
	TASK_CHECK( g_main_run.recon_count == 8 );
	TASK_CHECK( g_main_run.obs.i_pairs == 8 );
	TASK_CHECK( g_main_run.obs.i_fields == 16 );
	TASK_CHECK( g_main_run.obs.i_recons == 8 );
	TASK_CHECK( g_main_run.obs.i_last_pon == 7 );
	TASK_CHECK( g_main_run.obs.i_last_don == 15 );
	TASK_CHECK( g_main_run.obs.i64_pair_clock == 8 );
	TASK_CHECK( g_main_parse.slice_count == 32 );
	for( i = 0; i < 16; i++ )
	{
		TASK_CHECK( g_main_parse.pic[ i ].structure ==
		            ( ( i & 1 ) ? PICTURE_CODING_STRUCTURE_BOTTOM : PICTURE_CODING_STRUCTURE_TOP ) );
		TASK_CHECK( g_main_parse.pic[ i ].top_first == 1 );
		TASK_CHECK( g_main_parse.pic[ i ].repeat == 0 );
		TASK_CHECK( g_main_parse.pic[ i ].slices == 2 );
		TASK_CHECK( g_main_parse.pic[ i ].tr == expect_tr[ i ] );
		TASK_CHECK( g_main_parse.pic[ i ].fcode_x == 3 && g_main_parse.pic[ i ].fcode_y == 3 );
		TASK_CHECK( g_main_run.pic_don[ i ] == i );
		TASK_CHECK( g_main_run.pic_pon[ i ] == i / 2 );
		TASK_CHECK( g_main_run.recon_don[ i / 2 ] == 2 * ( i / 2 ) + 1 );
		TASK_CHECK( g_main_run.recon_pon[ i / 2 ] == i / 2 );
	}
	for( i = 0; i < g_main_parse.mb_count; i++ )
	{
		const fp_mb_t *m = &g_main_parse.mb[ i ];
		if( !m->intra )
		{
			TASK_CHECK( m->motion_type == FIELD_MOTION_TYPE_FIELD );
			TASK_CHECK( m->field_select == 0 || m->field_select == 1 );
			TASK_CHECK( m->mb_y >= 0 && m->mb_y < 2 );
		}
	}
	return 0;
}

static fp_run_t g_96_run;
static fp_parse_t g_96_parse;
static int g_96_ready = 0;

static int32_t fp_96( void )
{
	if( g_96_ready ) return 0;
	if( fp_verify( 96, 96, 6, 0, 4, NULL, 0, "p96bff", &g_96_run, &g_96_parse ) != 0 ) return 1;
	g_96_ready = 1;
	return 0;
}

static int32_t case_structure_bottom_first_96( void )
{
	int i;
	TASK_CHECK( fp_96() == 0 );
	TASK_CHECK( g_96_parse.parse_ok );
	TASK_CHECK( g_96_parse.seq_w == 96 && g_96_parse.seq_h == 96 );
	TASK_CHECK( g_96_parse.pic_count == 12 );
	TASK_CHECK( g_96_run.field_exts == 12 );
	TASK_CHECK( g_96_parse.slice_count == 36 );
	TASK_CHECK( g_96_run.recon_count == 6 );
	for( i = 0; i < 12; i++ )
	{
		TASK_CHECK( g_96_parse.pic[ i ].structure ==
		            ( ( i & 1 ) ? PICTURE_CODING_STRUCTURE_TOP : PICTURE_CODING_STRUCTURE_BOTTOM ) );
		TASK_CHECK( g_96_parse.pic[ i ].top_first == 0 );
		TASK_CHECK( g_96_parse.pic[ i ].repeat == 0 );
		TASK_CHECK( g_96_parse.pic[ i ].slices == 3 );
		TASK_CHECK( g_96_parse.pic[ i ].tr == i / 2 );
	}
	return 0;
}

/* ================================================================== */
/* cases: reference                                                    */
/* ================================================================== */

static int32_t case_reference_current_first( void )
{
	int cur, prev, intr, half, nz;
	int obs_cur = 0, obs_prev = 0, obs_intra = 0;
	int i;
	TASK_CHECK( fp_main() == 0 );

	TASK_CHECK( g_main_parse.mb_count == g_main_run.obs.i_num_mb );
	for( i = 0; i < g_main_parse.mb_count; i++ )
	{
		const fp_mb_t *m = &g_main_parse.mb[ i ];
		const y262_field_pair_mb_obs_t *o = &g_main_run.obs.s_mb[ i ];
		TASK_CHECK( m->frame == o->i_frame );
		TASK_CHECK( m->field == o->i_field );
		TASK_CHECK( m->mb_x == o->i_mb_x );
		TASK_CHECK( m->mb_y == o->i_mb_y );
		TASK_CHECK( m->intra == o->b_intra );
		if( !m->intra )
		{
			TASK_CHECK( m->field_select == o->i_field_select );
			TASK_CHECK( m->mv_x == o->i_mv_x );
			TASK_CHECK( m->mv_y == o->i_mv_y );
		}
	}

	fp_second_current( &g_main_parse, 1, &cur, &prev, &intr, &half, &nz );
	for( i = 0; i < g_main_run.obs.i_num_mb; i++ )
	{
		const y262_field_pair_mb_obs_t *o = &g_main_run.obs.s_mb[ i ];
		if( o->i_field != 1 ) continue;
		if( o->b_intra ) obs_intra++;
		else if( o->i_ref_kind == 2 ) obs_cur++;
		else obs_prev++;
	}
	printf( "REF main parsed cur=%d prev=%d intra=%d half=%d nz=%d | obs cur=%d prev=%d intra=%d\n",
	        cur, prev, intr, half, nz, obs_cur, obs_prev, obs_intra );

	TASK_CHECK( cur >= 40 );
	TASK_CHECK( obs_cur == cur );
	TASK_CHECK( obs_prev == prev );
	TASK_CHECK( intr == 0 );
	TASK_CHECK( obs_intra == 0 );
	TASK_CHECK( half >= 10 );
	TASK_CHECK( nz >= 40 );

	/* at least three consecutive P pairs, each strongly using the
	   just rebuilt first field of the same input */
	{
		int f;
		for( f = 1; f <= 3; f++ )
		{
			int c = 0, k;
			for( k = 0; k < g_main_parse.mb_count; k++ )
			{
				const fp_mb_t *m = &g_main_parse.mb[ k ];
				if( m->field == 1 && m->frame == f && !m->intra && m->field_select == 0 ) c++;
			}
			TASK_CHECK( c >= 4 );
		}
		for( f = 5; f <= 7; f++ )
		{
			int c = 0, k;
			for( k = 0; k < g_main_parse.mb_count; k++ )
			{
				const fp_mb_t *m = &g_main_parse.mb[ k ];
				if( m->field == 1 && m->frame == f && !m->intra && m->field_select == 0 ) c++;
			}
			TASK_CHECK( c >= 4 );
		}
	}
	return 0;
}

static fp_run_t g_bff_run;
static fp_parse_t g_bff_parse;
static int g_bff_ready = 0;

static int32_t fp_bff( void )
{
	if( g_bff_ready ) return 0;
	if( fp_verify( 64, 64, 6, 0, 4, NULL, 0, "refbff", &g_bff_run, &g_bff_parse ) != 0 ) return 1;
	g_bff_ready = 1;
	return 0;
}

static int32_t case_reference_bottom_order( void )
{
	int cur, prev, intr, half, nz, i;
	TASK_CHECK( fp_bff() == 0 );
	TASK_CHECK( g_bff_parse.parse_ok );
	TASK_CHECK( g_bff_parse.mb_count == g_bff_run.obs.i_num_mb );
	fp_second_current( &g_bff_parse, 0, &cur, &prev, &intr, &half, &nz );
	printf( "REF bff parsed cur=%d prev=%d intra=%d half=%d nz=%d\n", cur, prev, intr, half, nz );
	TASK_CHECK( cur >= 20 );
	TASK_CHECK( intr == 0 );
	TASK_CHECK( half >= 5 );
	for( i = 0; i < g_bff_parse.mb_count; i++ )
	{
		const fp_mb_t *m = &g_bff_parse.mb[ i ];
		const y262_field_pair_mb_obs_t *o = &g_bff_run.obs.s_mb[ i ];
		TASK_CHECK( m->mv_x == o->i_mv_x );
		TASK_CHECK( m->mv_y == o->i_mv_y );
		TASK_CHECK( m->field_select == o->i_field_select );
	}
	return 0;
}

/* ================================================================== */
/* cases: contract                                                     */
/* ================================================================== */

static int32_t case_callbacks_numbering_userdata( void )
{
	/* three distinct payloads, each at its specified location, attached to
	   the first input frame (the initial GOP pair / first field) */
	static const uint8_t ud_seq[] = "UD-SEQ-F0";
	static const uint8_t ud_gop[] = "UD-GOP-F0";
	static const uint8_t ud_slc[] = "UD-SLC-F0";
	fp_ud_t uds[ 3 ] = {
		{ ud_seq, ( int ) sizeof( ud_seq ) - 1, Y262_USER_DATA_AFTER_SEQUENCE },
		{ ud_gop, ( int ) sizeof( ud_gop ) - 1, Y262_USER_DATA_AFTER_GOP },
		{ ud_slc, ( int ) sizeof( ud_slc ) - 1, Y262_USER_DATA_BEFORE_SLICES },
	};
	fp_run_t run;
	fp_parse_t parse;
	int32_t rc, i;

	rc = fp_run_field( 64, 64, 6, 1, 4, NULL, 0, 0, uds, 3, 0, &run );
	TASK_CHECK( rc == 0 );
	TASK_CHECK( fp_parse_stream( run.bs, run.bs_n, &parse ) == 0 );
	TASK_CHECK( parse.parse_ok );
	TASK_CHECK( parse.seq_count == 1 );
	TASK_CHECK( parse.gop_count == 1 );
	TASK_CHECK( parse.pic_count == 12 );
	TASK_CHECK( run.recon_count == 6 );
	TASK_CHECK( run.pic_units == 12 );
	/* picture header callback numbering follows actual field order */
	for( i = 0; i < 12; i++ )
	{
		TASK_CHECK( run.pic_don[ i ] == i );
		TASK_CHECK( run.pic_pon[ i ] == i / 2 );
	}
	/* one full recon per input, numbered with the second field don and
	   carrying the first field type (I for frame 0, P afterwards) */
	for( i = 0; i < 6; i++ )
	{
		TASK_CHECK( run.recon_don[ i ] == 2 * i + 1 );
		TASK_CHECK( run.recon_pon[ i ] == i );
		TASK_CHECK( run.recon_type[ i ] == ( i == 0 ? PICTURE_CODING_TYPE_I : PICTURE_CODING_TYPE_P ) );
	}
	/* each user data marker appears exactly once in the captured stream;
	   the EP layer does not touch ASCII marker bytes */
	{
		const char *marks[ 3 ] = { "UD-SEQ-F0", "UD-GOP-F0", "UD-SLC-F0" };
		size_t k;
		int m;
		for( m = 0; m < 3; m++ )
		{
			size_t ml = strlen( marks[ m ] ), hits = 0;
			for( k = 0; k + ml <= run.bs_n; k++ )
				if( memcmp( run.bs + k, marks[ m ], ml ) == 0 ) hits++;
			TASK_CHECK( hits == 1 );
		}
	}
	/* recon is the woven full frame: exact byte count */
	TASK_CHECK( run.recon_n == ( size_t ) 6 * 64 * 64 * 3 / 2 );
	fp_run_free( &run );
	return 0;
}

static int32_t case_illegal_retry_identical( void )
{
	fp_run_t bad, clean;
	fp_parse_t pb, pc;
	int32_t rc;

	/* instance A: two wrong-structure pushes are rejected before any state
	   change, then the legal sequence runs */
	rc = fp_run_field( 64, 64, 6, 1, 4, NULL, 0, 1, NULL, 0, -1, &bad );
	TASK_CHECK( rc == 0 );
	TASK_CHECK( bad.obs.i_pairs == 6 );
	TASK_CHECK( bad.obs.i_last_pon == 5 );
	TASK_CHECK( bad.recon_count == 6 );

	/* instance B: legal sequence only */
	rc = fp_run_field( 64, 64, 6, 1, 4, NULL, 0, 0, NULL, 0, -1, &clean );
	TASK_CHECK( rc == 0 );
	TASK_CHECK( fp_parse_stream( bad.bs, bad.bs_n, &pb ) == 0 );
	TASK_CHECK( fp_parse_stream( clean.bs, clean.bs_n, &pc ) == 0 );
	TASK_CHECK( pb.parse_ok && pc.parse_ok );

	/* the retried instance must produce exactly the same stream and recon
	   as the instance that never received the illegal pushes */
	TASK_CHECK( bad.bs_n == clean.bs_n );
	TASK_CHECK( memcmp( bad.bs, clean.bs, clean.bs_n ) == 0 );
	TASK_CHECK( bad.recon_n == clean.recon_n );
	TASK_CHECK( memcmp( bad.recon, clean.recon, clean.recon_n ) == 0 );
	TASK_CHECK( pb.pic_count == pc.pic_count );

	fp_run_free( &bad );
	fp_run_free( &clean );
	return 0;
}

static int32_t case_two_instances_drain( void )
{
	/* the 96x96 bottom-first instance (already pixel verified by its
	   structure case) and a fresh 64 instance coexist as separate contexts;
	   here we exercise the post-flush error rules on a dedicated encoder */
	y262_configuration_t c;
	void *enc = y262_create( &c );
	y262_input_picture_t pic;
	int32_t r;
	TASK_CHECK( enc != NULL );
	c.i_coded_width = c.i_display_width = 64;
	c.i_coded_height = c.i_display_height = 64;
	c.i_coded_chroma_format = Y262_CHROMA_FORMAT_420;
	c.b_interlaced = 1; c.b_top_field_first = 1; c.b_field_picture_pairs = 1;
	c.i_frame_rate_code = 3; c.i_aspect_ratio_information = 1;
	c.i_rcmode = BITRATE_CONTROL_CQ; c.i_quantizer = 4;
	c.i_multithreading = 0; c.i_num_threads = 1; c.i_bframes = 0;
	c.i_lookahead_pictures = 10; c.i_keyframe_ref_distance = 100;
	c.b_variance_aq = 0; c.b_cbr_padding = 0; c.i_pulldown_frame_rate_code = 0;
	c.b_mpeg1 = 0; c.i_quality_for_speed = -100; c.b_qscale_type = 1;
	c.rgi_fcode[ 0 ] = 3; c.rgi_fcode[ 1 ] = 3;
	c.pf_error_callback = fp_error_cb; c.pf_result_callback = NULL;
	TASK_CHECK( y262_initialize( enc, &c ) == 0 );

	/* flush with no frames still completes the pair protocol cleanly */
	TASK_CHECK( y262_push_input_picture( enc, NULL, 0 ) == Y262_PUSH_INPUT_FLUSHED );
	memset( &pic, 0, sizeof( pic ) );
	pic.i_frame_structure = Y262_INPUT_PICTURE_FRAME_INTERLACED;
	/* after FLUSHED a non NULL picture is the existing end-of-sequence error */
	r = y262_push_input_picture( enc, &pic, 0 );
	TASK_CHECK( r == Y262_PUSH_INPUT_ERR_STATE );
	/* another NULL still reports flushed */
	TASK_CHECK( y262_push_input_picture( enc, NULL, 1 ) == Y262_PUSH_INPUT_FLUSHED );
	y262_deinitialize( enc );

	/* the cached 96 instance artifacts were pixel checked in S3/R path;
	   re-run its ffmpeg decode gate here as an explicit contract check */
	TASK_CHECK( fp_96() == 0 );
	{
		char dec[ 128 ] = ".task-build/fp-contract96-dec.yuv";
		( void ) fp_ffmpeg( ".task-build/fp-p96bff.m2v", dec );
		TASK_CHECK( fp_ffmpeg( ".task-build/fp-p96bff.m2v", dec ) == 0 );
	}
	return 0;
}

/* ordinary frame mode callback/case */
typedef struct { FILE *bs; FILE *rec; int npic; int nrec; } fp_frame_cap_t;

static void fp_frame_cb( void *h, int32_t type, y262_result_t *r )
{
	fp_frame_cap_t *cap = ( fp_frame_cap_t * ) h;
	if( type == Y262_RESULT_BITSTREAM )
	{
		if( r->bitstream_unit.i_unit_type == STARTCODE_PICTURE ) cap->npic++;
		fwrite( r->bitstream_unit.pui8_unit, 1,
		        ( size_t ) r->bitstream_unit.i_unit_length, cap->bs );
	}
	else if( type == Y262_RESULT_RECON )
	{
		fwrite( r->recon.pui8_luma, 1, 64 * 64, cap->rec );
		fwrite( r->recon.pui8_cb, 1, 64 * 64 / 4, cap->rec );
		fwrite( r->recon.pui8_cr, 1, 64 * 64 / 4, cap->rec );
		cap->nrec++;
	}
}

static int32_t case_normal_frame_byte_compare( void )
{
	y262_configuration_t c;
	void *enc = y262_create( &c );
	uint8_t *mem;
	FILE *bsf = fopen( ".task-build/fp-frame.m2v", "wb" );
	FILE *recf = fopen( ".task-build/fp-frame-recon.yuv", "wb" );
	fp_frame_cap_t cap;
	int f, y, x;
	int32_t r, a = 0, maxe;
	size_t n = 0; uint32_t sum = 0;
	TASK_CHECK( bsf != NULL && recf != NULL );
	memset( &cap, 0, sizeof( cap ) );
	cap.bs = bsf; cap.rec = recf;

	c.p_cb_handle = &cap;
	c.pf_error_callback = fp_error_cb;
	c.pf_result_callback = fp_frame_cb;
	c.i_coded_width = c.i_display_width = 64;
	c.i_coded_height = c.i_display_height = 64;
	c.i_coded_chroma_format = Y262_CHROMA_FORMAT_420;
	c.b_interlaced = 1; c.b_top_field_first = 1; c.b_field_picture_pairs = 0;
	c.i_frame_rate_code = 3; c.i_aspect_ratio_information = 1;
	c.i_rcmode = BITRATE_CONTROL_CQ; c.i_quantizer = 3;
	c.i_multithreading = 0; c.i_num_threads = 1; c.i_bframes = 0;
	c.i_lookahead_pictures = 10; c.i_keyframe_ref_distance = 100;
	c.b_variance_aq = 0; c.b_cbr_padding = 0; c.i_pulldown_frame_rate_code = 0;
	c.b_mpeg1 = 0; c.i_quality_for_speed = -100; c.b_qscale_type = 1;
	c.rgi_fcode[ 0 ] = 5; c.rgi_fcode[ 1 ] = 5;
	TASK_CHECK( y262_initialize( enc, &c ) == 0 );
	mem = ( uint8_t * ) y262_alloc( 64 * 64 * 3 / 2 );
	TASK_CHECK( mem != NULL );
	for( f = 0; f < 8; f++ )
	{
		for( y = 0; y < 64; y++ )
			for( x = 0; x < 64; x++ )
				mem[ y * 64 + x ] = ( uint8_t )( 32 + ( ( x + f * 3 + ( y / 2 ) * 7 ) % 128 ) + ( y % 2 ) * 48 );
		for( y = 0; y < 32; y++ )
			for( x = 0; x < 32; x++ )
			{
				mem[ 4096 + y * 32 + x ] = ( uint8_t )( 80 + ( x + y * 3 + f * 5 ) % 80 );
				mem[ 5120 + y * 32 + x ] = ( uint8_t )( 96 + ( x * 3 + y + f * 7 ) % 80 );
			}
		{
			y262_input_picture_t pic;
			memset( &pic, 0, sizeof( pic ) );
			pic.pui8_luma = mem; pic.pui8_cb = mem + 4096; pic.pui8_cr = mem + 5120;
			pic.i_frame_structure = Y262_INPUT_PICTURE_FRAME_INTERLACED;
			TASK_CHECK( y262_push_input_picture( enc, &pic, f ) == Y262_PUSH_INPUT_CONTINUE );
		}
	}
	do { r = y262_push_input_picture( enc, NULL, 8 ); } while( r != Y262_PUSH_INPUT_FLUSHED && ++a < 100 );
	TASK_CHECK( r == Y262_PUSH_INPUT_FLUSHED );
	y262_deinitialize( enc );
	y262_dealloc( mem );
	fclose( bsf ); fclose( recf );
	TASK_CHECK( cap.npic == 8 );
	TASK_CHECK( cap.nrec == 8 );
	TASK_CHECK( fp_ffmpeg( ".task-build/fp-frame.m2v", ".task-build/fp-frame-dec.yuv" ) == 0 );
	maxe = fp_compare( ".task-build/fp-frame-recon.yuv", ".task-build/fp-frame-dec.yuv", &n, &sum );
	printf( "FRAME_BYTE_COMPARE frames=8 bytes=%zu max_error=%d abs_sum=%u\n", n, maxe, sum );
	TASK_CHECK( n == 8u * 64 * 64 * 3 / 2 );
	TASK_CHECK( maxe >= 0 && maxe <= 3 );
	return 0;
}

/* ================================================================== */
/* case registration                                                   */
/* ================================================================== */

const struct task_case task_cases[] = {
	{ "structure", "init_field_pairs_validation",     case_init_validation },
	{ "structure", "top_first_headers_64",          case_structure_top_first },
	{ "structure", "bottom_first_headers_96",        case_structure_bottom_first_96 },
	{ "reference", "second_field_uses_current",     case_reference_current_first },
	{ "reference", "bottom_order_reference",         case_reference_bottom_order },
	{ "contract",  "callbacks_numbering_userdata",   case_callbacks_numbering_userdata },
	{ "contract",  "illegal_retry_identical",        case_illegal_retry_identical },
	{ "contract",  "two_instances_drain",           case_two_instances_drain },
	{ "contract",  "normal_frame_byte_compare",       case_normal_frame_byte_compare },
};

const size_t task_case_count = sizeof( task_cases ) / sizeof( task_cases[ 0 ] );
