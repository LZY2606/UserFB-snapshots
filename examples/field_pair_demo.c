/*
field_pair_demo.c - minimal end-to-end demonstration of the y262 field
picture pair mode (y262_configuration_t.b_field_picture_pairs).

It generates eight 64x64 interlaced frames with the shared C texture
generator, initializes the encoder with the restricted field-pair
configuration, pushes each full three-plane frame through the public
API, flushes, and writes:

  .task-build/field-pairs.m2v        the elementary stream (16 field pictures)
  .task-build/field-pairs-recon.yuv  the eight woven full-frame reconstructions

The success line is printed only after the callback accounting has
actually observed 16 legal field picture headers (alternating
TOP_FIELD/BOTTOM_FIELD) and 8 complete full-frame reconstructions.

Build/run via:  bash task_support/demo.sh
(or: cc -std=c99 -O2 -Isrc/y262 examples/field_pair_demo.c \
        .task-build/liby262.a -pthread -lm -o .task-build/field-pair-demo)
*/

#include "y262.h"
#include "../task_support/field_texture.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#define DEMO_W 64
#define DEMO_H 64
#define DEMO_N 8

typedef struct {
	FILE *bs;
	FILE *recon;
	int pic_units;
	int field_exts;
	int recon_count;
	int prev_structure;
	int structure_ok;
} demo_ctx_t;

static void demo_error_cb( void *p_handle, int32_t i_code, int8_t *pi8_text )
{
	( void ) p_handle;
	fprintf( stderr, "field-pair-demo: encoder error %d: %s\n",
	         ( int ) i_code, ( const char * ) pi8_text );
}

static void demo_result_cb( void *p_handle, int32_t i_result_type, y262_result_t *ps_result )
{
	demo_ctx_t *ctx = ( demo_ctx_t * ) p_handle;

	if( i_result_type == Y262_RESULT_BITSTREAM )
	{
		const y262_result_t *r = ps_result;
		if( ctx->bs != NULL && r->bitstream_unit.i_unit_length > 0 )
		{
			fwrite( r->bitstream_unit.pui8_unit, 1,
			        ( size_t ) r->bitstream_unit.i_unit_length, ctx->bs );
		}
		if( r->bitstream_unit.i_unit_type == STARTCODE_PICTURE )
		{
			ctx->pic_units++;
		}
		/* picture coding extension: start code 0xB5 with extension id 8
		   in the high nibble of the first payload byte; picture_structure
		   is the low two bits of the third payload byte (unit[6]). */
		if( r->bitstream_unit.i_unit_type == STARTCODE_EXTENSION &&
		    r->bitstream_unit.i_unit_length > 6 &&
		    ( r->bitstream_unit.pui8_unit[ 4 ] >> 4 ) == 8 )
		{
			int structure = r->bitstream_unit.pui8_unit[ 6 ] & 0x03;
			ctx->field_exts++;
			if( structure != 1 && structure != 2 )
			{
				ctx->structure_ok = 0;
			}
			/* pairs must alternate top(1)/bottom(2) according to order */
			if( ctx->field_exts > 1 && structure == ctx->prev_structure )
			{
				ctx->structure_ok = 0;
			}
			ctx->prev_structure = structure;
		}
	}
	else if( i_result_type == Y262_RESULT_RECON )
	{
		if( ctx->recon != NULL )
		{
			fwrite( ps_result->recon.pui8_luma, 1, ( size_t ) DEMO_W * DEMO_H, ctx->recon );
			fwrite( ps_result->recon.pui8_cb, 1, ( size_t ) ( DEMO_W / 2 ) * ( DEMO_H / 2 ), ctx->recon );
			fwrite( ps_result->recon.pui8_cr, 1, ( size_t ) ( DEMO_W / 2 ) * ( DEMO_H / 2 ), ctx->recon );
		}
		ctx->recon_count++;
	}
}

int main( void )
{
	y262_configuration_t cfg;
	void *enc;
	uint8_t *mem;
	demo_ctx_t ctx;
	int f;
	int32_t rc, flush_rc, attempts = 0;

	memset( &ctx, 0, sizeof( ctx ) );
	ctx.structure_ok = 1;
	(void) mkdir( ".task-build", 0755 );

	enc = y262_create( &cfg );
	if( enc == NULL )
	{
		fprintf( stderr, "field-pair-demo: y262_create failed\n" );
		return 1;
	}

	/* New public switch, defaulted to 0 by y262_create; enable the pair
	   mode together with the supported restricted configuration. */
	cfg.i_coded_width = cfg.i_display_width = DEMO_W;
	cfg.i_coded_height = cfg.i_display_height = DEMO_H;
	cfg.i_coded_chroma_format = Y262_CHROMA_FORMAT_420;
	cfg.b_interlaced = 1;
	cfg.b_top_field_first = 1;
	cfg.b_field_picture_pairs = 1;
	cfg.i_frame_rate_code = 3;       /* 25 fps code */
	cfg.i_aspect_ratio_information = 1;
	cfg.i_rcmode = BITRATE_CONTROL_CQ;
	cfg.i_quantizer = 4;
	cfg.i_multithreading = 0;        /* single threaded */
	cfg.i_num_threads = 1;
	cfg.i_bframes = 0;                /* no B frames */
	cfg.i_lookahead_pictures = 10;
	cfg.i_keyframe_ref_distance = 100;
	cfg.b_variance_aq = 0;            /* variance AQ disabled */
	cfg.b_cbr_padding = 0;           /* CBR padding disabled */
	cfg.i_pulldown_frame_rate_code = 0; /* no pulldown */
	cfg.b_mpeg1 = 0;                 /* MPEG-2 only */
	cfg.i_quality_for_speed = -100;
	cfg.b_qscale_type = 1;
	cfg.rgi_fcode[ 0 ] = 3;
	cfg.rgi_fcode[ 1 ] = 3;
	cfg.p_cb_handle = &ctx;
	cfg.pf_error_callback = demo_error_cb;
	cfg.pf_result_callback = demo_result_cb;

	rc = y262_initialize( enc, &cfg );
	if( rc != Y262_INIT_SUCCESS )
	{
		fprintf( stderr, "field-pair-demo: y262_initialize failed rc=%d\n", ( int ) rc );
		y262_deinitialize( enc );
		return 1;
	}

	ctx.bs = fopen( ".task-build/field-pairs.m2v", "wb" );
	ctx.recon = fopen( ".task-build/field-pairs-recon.yuv", "wb" );
	if( ctx.bs == NULL || ctx.recon == NULL )
	{
		fprintf( stderr, "field-pair-demo: cannot open output files\n" );
		y262_deinitialize( enc );
		return 1;
	}

	mem = ( uint8_t * ) y262_alloc( ( size_t ) DEMO_W * DEMO_H * 3 / 2 );
	if( mem == NULL )
	{
		fprintf( stderr, "field-pair-demo: input allocation failed\n" );
		fclose( ctx.bs ); fclose( ctx.recon );
		y262_deinitialize( enc );
		return 1;
	}

	for( f = 0; f < DEMO_N; f++ )
	{
		y262_input_picture_t pic;
		memset( &pic, 0, sizeof( pic ) );
		task_field_generate( DEMO_W, DEMO_H, f, 1, mem,
		                     mem + ( size_t ) DEMO_W * DEMO_H,
		                     mem + ( size_t ) DEMO_W * DEMO_H * 5 / 4 );
		pic.pui8_luma = mem;
		pic.pui8_cb = mem + ( size_t ) DEMO_W * DEMO_H;
		pic.pui8_cr = mem + ( size_t ) DEMO_W * DEMO_H * 5 / 4;
		/* every submission is a full interlaced three plane frame */
		pic.i_frame_structure = Y262_INPUT_PICTURE_FRAME_INTERLACED;
		/* exercise a mid-sequence new GOP on frame 4 (whole pair becomes I/P) */
		pic.b_start_new_gop = ( f == 4 );

		rc = y262_push_input_picture( enc, &pic, f );
		if( rc != Y262_PUSH_INPUT_CONTINUE )
		{
			fprintf( stderr, "field-pair-demo: push frame %d failed rc=%d\n", f, ( int ) rc );
			y262_dealloc( mem );
			fclose( ctx.bs ); fclose( ctx.recon );
			y262_deinitialize( enc );
			return 1;
		}
	}

	do
	{
		flush_rc = y262_push_input_picture( enc, NULL, DEMO_N );
		attempts++;
	} while( flush_rc != Y262_PUSH_INPUT_FLUSHED && attempts < 100 );

	y262_deinitialize( enc );
	y262_dealloc( mem );
	fclose( ctx.bs );
	fclose( ctx.recon );

	if( flush_rc != Y262_PUSH_INPUT_FLUSHED )
	{
		fprintf( stderr, "field-pair-demo: flush did not complete rc=%d\n", ( int ) flush_rc );
		return 1;
	}
	if( ctx.pic_units != 16 || ctx.field_exts != 16 || ctx.recon_count != 8 || !ctx.structure_ok )
	{
		fprintf( stderr,
		         "field-pair-demo: incomplete output pic=%d fields=%d recons=%d structure_ok=%d\n",
		         ctx.pic_units, ctx.field_exts, ctx.recon_count, ctx.structure_ok );
		return 1;
	}

	printf( "FIELD_PAIR_DEMO pairs=%d fields=%d\n", DEMO_N, ctx.field_exts );
	return 0;
}
