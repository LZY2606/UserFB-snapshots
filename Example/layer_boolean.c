/*
** Layered fill example.
**
** Three overlapping rectangles are fed as three independent layers.  A single
** layered tessellation partitions the plane into regions labelled by the set
** of layers covering them (the layer mask).  Every accepted region is painted
** with a colour derived from its mask and rasterised into a binary P6 PPM.
**
** Usage: layer_boolean <output.ppm>
*/

#include <stdio.h>
#include <stdlib.h>

#include "tesselator.h"

#define IMG_W 96
#define IMG_H 96

/* World-space bounding box shared by the three rectangles. */
#define WORLD_MIN 0.0f
#define WORLD_MAX 6.0f

typedef struct
{
	unsigned char r, g, b;
} Rgb;

/* A distinct colour for every non-empty subset of the three layers. */
static Rgb maskColor( unsigned int mask )
{
	Rgb c;
	c.r = (unsigned char)((mask & 1u) ? 220 : 40);
	c.g = (unsigned char)((mask & 2u) ? 220 : 40);
	c.b = (unsigned char)((mask & 4u) ? 220 : 40);
	return c;
}

/* Positive (with tolerance) when P is to the left of directed edge A->B. */
static double edgeSide( const TESSreal *a, const TESSreal *b,
						double px, double py )
{
	return ((double)b[0] - a[0]) * (py - a[1])
		- (px - a[0]) * ((double)b[1] - a[1]);
}

int main( int argc, char **argv )
{
	/* Three intersecting axis-aligned rectangles, one per layer. */
	TESSreal rectA[8] = { 0, 0, 4, 0, 4, 4, 0, 4 };
	TESSreal rectB[8] = { 2, 2, 6, 2, 6, 6, 2, 6 };
	TESSreal rectC[8] = { 1, 1, 5, 1, 5, 5, 1, 5 };
	const TESSreal normal[3] = { 0, 0, 1 };
	int rules[3] = {
		TESS_WINDING_NONZERO, TESS_WINDING_NONZERO, TESS_WINDING_NONZERO
	};
	unsigned char accept[8];
	TESStesselator *tess;
	const TESSreal *verts;
	const TESSindex *elems;
	const unsigned int *masks;
	int elemCount, vertexCount, i, x, y, painted = 0;
	unsigned char *pixels;
	FILE *fp;

	if( argc < 2 )
	{
		fputs( "usage: layer_boolean <output.ppm>\n", stderr );
		return 1;
	}

	/* Keep every region that belongs to at least one layer. */
	for( i = 0; i < 8; ++i ) accept[i] = 1;
	accept[0] = 0;

	tess = tessNewTess( NULL );
	if( tess == NULL )
		return 2;

	tessAddContourLayer( tess, 0, 2, rectA, sizeof( TESSreal ) * 2, 4 );
	tessAddContourLayer( tess, 1, 2, rectB, sizeof( TESSreal ) * 2, 4 );
	tessAddContourLayer( tess, 2, 2, rectC, sizeof( TESSreal ) * 2, 4 );

	if( !tessTesselateLayers( tess, 3, rules, accept,
							  TESS_POLYGONS, 3, 2, normal ) )
	{
		tessDeleteTess( tess );
		return 3;
	}

	elemCount = tessGetElementCount( tess );
	vertexCount = tessGetVertexCount( tess );
	verts = tessGetVertices( tess );
	elems = tessGetElements( tess );
	masks = tessGetElementLayerMasks( tess );
	if( masks == NULL || elemCount <= 0 )
	{
		tessDeleteTess( tess );
		return 4;
	}

	pixels = (unsigned char *)calloc( (size_t)IMG_W * IMG_H * 3, 1 );
	if( pixels == NULL )
	{
		tessDeleteTess( tess );
		return 5;
	}

	/* Rasterise: classify each pixel centre against the labelled triangles. */
	for( y = 0; y < IMG_H; ++y )
	{
		for( x = 0; x < IMG_W; ++x )
		{
			double wx = WORLD_MIN
				+ (WORLD_MAX - WORLD_MIN) * (x + 0.5) / IMG_W;
			double wy = WORLD_MIN
				+ (WORLD_MAX - WORLD_MIN) * (y + 0.5) / IMG_H;
			unsigned int foundMask = 0;
			int k;
			for( k = 0; k < elemCount; ++k )
			{
				const TESSindex *tri = &elems[(size_t)k * 3];
				const TESSreal *a = &verts[tri[0] * 2];
				const TESSreal *b = &verts[tri[1] * 2];
				const TESSreal *c = &verts[tri[2] * 2];
				if( edgeSide( a, b, wx, wy ) >= -1e-6
					&& edgeSide( b, c, wx, wy ) >= -1e-6
					&& edgeSide( c, a, wx, wy ) >= -1e-6 )
				{
					foundMask = masks[k];
					break;
				}
			}
			if( foundMask != 0 )
			{
				Rgb col = maskColor( foundMask );
				size_t off = ((size_t)y * IMG_W + x) * 3;
				pixels[off] = col.r;
				pixels[off + 1] = col.g;
				pixels[off + 2] = col.b;
				++painted;
			}
		}
	}

	tessDeleteTess( tess );

	if( painted == 0 )
	{
		free( pixels );
		fputs( "layer_boolean: produced an empty image\n", stderr );
		return 6;
	}

	fp = fopen( argv[1], "wb" );
	if( fp == NULL )
	{
		free( pixels );
		return 7;
	}
	fprintf( fp, "P6\n%d %d\n255\n", IMG_W, IMG_H );
	fwrite( pixels, 1, (size_t)IMG_W * IMG_H * 3, fp );
	fclose( fp );
	free( pixels );

	(void)vertexCount;
	return 0;
}
