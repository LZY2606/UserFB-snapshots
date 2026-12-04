/*
Shared C texture generator for the field-pair task tests and example.

The generated frames are full size YUV 4:2:0 planes whose two parity
fields carry related but distinguishable spatial textures:

  * field parity p (0 = even frame rows / top, 1 = odd / bottom) is written
    at plane rows 2*r + p, exactly the organisation the encoder extracts;
  * the two fields of one input frame are very similar (the second field is
    a half sample shifted variant of the first), so the second field can
    profitably predict the just reconstructed first field;
  * successive input frames use a strongly different phase/identity, so
    prediction from the previous complete pair is much worse;
  * all luma/chroma values stay inside a narrow unsaturated range, which
    keeps decoder vs encoder reconstruction differences well below the
    required per byte bound.

This header is header-only and has no dependencies beyond the C library.
*/

#ifndef TASK_SUPPORT_FIELD_TEXTURE_H
#define TASK_SUPPORT_FIELD_TEXTURE_H

#include <stdint.h>
#include <math.h>
#include <string.h>

static inline int task_field_clamp( int v, int lo, int hi )
{
	if( v < lo ) return lo;
	if( v > hi ) return hi;
	return v;
}

/*
Fill a tightly packed W*H luma plane and (W/2)*(H/2) Cb/Cr planes with
frame f of the synthetic sequence.  top_first selects whether field order
0 is the top (even row) field.
*/
static inline void task_field_generate( int W, int H, int f, int top_first,
                                       uint8_t *pui8_y, uint8_t *pui8_cb, uint8_t *pui8_cr )
{
	int Hf = H / 2;          /* field luma height */
	int Cw = W / 2;
	int Ch = H / 2;          /* full chroma plane height */
	int CfH = Ch / 2;        /* field chroma height */
	int k, r, x;

	(void)Ch;

	for( k = 0; k < 2; k++ )
	{
		/* parity of the k-th coded field, matching the encoder extraction */
		int p = top_first ? k : ( k ^ 1 );
		double d_phase = f * 1.7;
		double d_shift = ( k == 1 ) ? 0.5 : 0.0;

		for( r = 0; r < Hf; r++ )
		{
			for( x = 0; x < W; x++ )
			{
				double v = 128.0
					+ 11.0 * sin( 2.0 * M_PI * ( x + 0.35 * r + d_phase ) / 16.0 )
					+ 7.0  * cos( 2.0 * M_PI * ( r - 0.5 * x + d_phase ) / 12.0 )
					+ 6.0  * sin( 2.0 * M_PI * ( x + d_shift + 0.25 * r ) / 8.0 )
					+ ( p ? 5.0 : -5.0 );
				pui8_y[ ( size_t ) ( 2 * r + p ) * W + x ] =
					( uint8_t ) task_field_clamp( ( int )( v + 0.5 ), 70, 190 );
			}
		}

		for( r = 0; r < CfH; r++ )
		{
			for( x = 0; x < Cw; x++ )
			{
				double ph0 = f * 1.3;
				/* Cb centered at 120, Cr centered at 138 (matches the
				   reference texture used to tune the proof) */
				double cb = 120.0
					+ 9.0 * sin( 2.0 * M_PI * ( x + 0.5 * r + ph0 ) / 10.0 )
					+ 5.0 * cos( 2.0 * M_PI * ( r + 0.3 * x + ph0 ) / 9.0 )
					+ ( p ? 4.0 : -4.0 ) + ( k == 1 ? 2.0 : 0.0 );
				double cr = 138.0
					+ 9.0 * sin( 2.0 * M_PI * ( x + 0.5 * r + ph0 + 2.0 ) / 10.0 )
					+ 5.0 * cos( 2.0 * M_PI * ( r + 0.3 * x + ph0 + 2.0 ) / 9.0 )
					+ ( p ? 4.0 : -4.0 ) + ( k == 1 ? 2.0 : 0.0 );
				pui8_cb[ ( size_t ) ( 2 * r + p ) * Cw + x ] =
					( uint8_t ) task_field_clamp( ( int )( cb + 0.5 ), 80, 176 );
				pui8_cr[ ( size_t ) ( 2 * r + p ) * Cw + x ] =
					( uint8_t ) task_field_clamp( ( int )( cr + 0.5 ), 80, 176 );
			}
		}
	}
}

#endif /* TASK_SUPPORT_FIELD_TEXTURE_H */
