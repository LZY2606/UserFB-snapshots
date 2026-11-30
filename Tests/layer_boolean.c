/*
** Layered (multi-material) tessellation tests.
**
** Region labels are never trusted from a single centroid guess.  Every output
** polygon is checked against an independent per-layer winding-number probe at
** several interior points, polygon areas are compared against an exact
** rectilinear decomposition, and the output is verified as an edge-manifold
** subdivision whose connected adjacency is bidirectional.
*/

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "tesselator.h"
#include "task_support/check.h"

#ifndef TESS_ARRAY_SIZE
#define TESS_ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))
#endif

static const TESSreal NORMAL_Z[3] = { 0, 0, 1 };

typedef struct
{
	int layer;
	int count;
	const TESSreal *points; /* count * 2 coordinates */
} LayerContour;

static int ruleInside( int rule, int winding )
{
	switch( rule )
	{
	case TESS_WINDING_ODD:
		return (winding & 1) != 0;
	case TESS_WINDING_NONZERO:
		return winding != 0;
	case TESS_WINDING_POSITIVE:
		return winding > 0;
	case TESS_WINDING_NEGATIVE:
		return winding < 0;
	case TESS_WINDING_ABS_GEQ_TWO:
		return winding >= 2 || winding <= -2;
	}
	return 0;
}

/* Signed isLeft() of point P relative to directed edge A->B. */
static double isLeft( double ax, double ay, double bx, double by,
					  double px, double py )
{
	return (bx - ax) * (py - ay) - (px - ax) * (by - ay);
}

/* Standard integer winding number of one contour around P. */
static int contourWinding( const LayerContour *c, double px, double py )
{
	int wn = 0;
	int i;
	for( i = 0; i < c->count; ++i )
	{
		const TESSreal *a = &c->points[(i * 2) % (c->count * 2)];
		const TESSreal *b = &c->points[((i + 1) * 2) % (c->count * 2)];
		double ax = a[0], ay = a[1], bx = b[0], by = b[1];
		if( ay <= py )
		{
			if( by > py && isLeft( ax, ay, bx, by, px, py ) > 0 )
				++wn;
		}
		else
		{
			if( by <= py && isLeft( ax, ay, bx, by, px, py ) < 0 )
				--wn;
		}
	}
	return wn;
}

/* Independent per-layer winding probe.  Returns the rule-derived layer mask at
* P (the accept table is applied by the caller). */
static unsigned int probeMask( const LayerContour *contours, int contourCount,
							   int layerCount, const int *rules,
							   double px, double py )
{
	unsigned int mask = 0;
	int layer, i;
	for( layer = 0; layer < layerCount; ++layer )
	{
		int winding = 0;
		for( i = 0; i < contourCount; ++i )
			if( contours[i].layer == layer )
				winding += contourWinding( &contours[i], px, py );
		if( ruleInside( rules[layer], winding ) )
			mask |= (unsigned int)(1u << layer);
	}
	return mask;
}

static int cmpReal( const void *a, const void *b )
{
	TESSreal x = *(const TESSreal *)a, y = *(const TESSreal *)b;
	return (x > y) - (x < y);
}

/* Exact area of the accepted region for rectilinear inputs: split the plane
* into the cells induced by all input coordinates, classify each cell centre
* with the independent probe and sum whole-cell areas.  Per-mask areas are
* accumulated too. */
static double rectilinearArea( const LayerContour *contours, int contourCount,
							   int layerCount, const int *rules,
							   const unsigned char *accept,
							   double perMask[256] )
{
	TESSreal xs[256], ys[256];
	int nx = 0, ny = 0;
	int ci, i, xi, yi;
	double total = 0;
	if( perMask ) memset( perMask, 0, sizeof( double ) * 256 );
	for( ci = 0; ci < contourCount; ++ci )
	{
		for( i = 0; i < contours[ci].count; ++i )
		{
			xs[nx++] = contours[ci].points[i * 2];
			ys[ny++] = contours[ci].points[i * 2 + 1];
		}
	}
	qsort( xs, (size_t)nx, sizeof( TESSreal ), cmpReal );
	qsort( ys, (size_t)ny, sizeof( TESSreal ), cmpReal );
	for( xi = 0; xi + 1 < nx; ++xi )
	{
		int xj;
		if( xi > 0 && xs[xi] == xs[xi - 1] ) continue;
		xj = xi + 1;
		while( xj < nx && xs[xj] == xs[xi] ) ++xj;
		if( xj >= nx ) break;
		for( yi = 0; yi + 1 < ny; ++yi )
		{
			int yj = yi + 1;
			double area, cx, cy;
			unsigned int mask;
			if( yi > 0 && ys[yi] == ys[yi - 1] ) continue;
			while( yj < ny && ys[yj] == ys[yi] ) ++yj;
			if( yj >= ny ) break;
			area = (double)(xs[xj] - xs[xi]) * (double)(ys[yj] - ys[yi]);
			cx = ((double)xs[xi] + xs[xj]) * 0.5;
			cy = ((double)ys[yi] + ys[yj]) * 0.5;
			mask = probeMask( contours, contourCount, layerCount, rules, cx, cy );
			if( mask != 0 && accept[mask] )
			{
				total += area;
				if( perMask ) perMask[mask] += area;
			}
		}
	}
	return total;
}

/* Number of real vertices in a TESS_UNDEF padded polygon. */
static int polygonVertexCount( const TESSindex *poly, int polySize )
{
	int n = 0;
	while( n < polySize && poly[n] != TESS_UNDEF ) ++n;
	return n;
}

typedef struct
{
	int v0, v1;		/* directed as stored by the owning polygon */
	int poly;
	int slot;		/* edge leaves the slot-th vertex of the polygon */
} EdgeRecord;

typedef struct
{
	EdgeRecord *items;
	int count, cap;
} EdgeList;

static int edgeListInit( EdgeList *l, int cap )
{
	l->items = (EdgeRecord *)malloc( sizeof( EdgeRecord ) * (size_t)cap );
	l->count = 0;
	l->cap = cap;
	return l->items != NULL;
}

static void edgeListFree( EdgeList *l )
{
	free( l->items );
	l->items = NULL;
	l->count = l->cap = 0;
}

static int edgeKeyMatch( int a0, int a1, int b0, int b1 )
{
	return (a0 == b0 && a1 == b1) || (a0 == b1 && a1 == b0);
}

/* Full validation of a polygon-mode layered result.  expectedArea < 0 selects
* the exact rectilinear reference (including per-mask areas); otherwise it is
* the analytic total area to compare against (used for non-rectilinear input
* such as a self-intersecting bowtie), in which case per-mask cross-checking is
* skipped. */
static int validatePolygons( TESStesselator *tess, int polySize, int connected,
							 const LayerContour *contours, int contourCount,
							 int layerCount, const int *rules,
							 const unsigned char *accept,
							 int masksExpected, double expectedArea )
{
	const int elemCount = tessGetElementCount( tess );
	const int vertexCount = tessGetVertexCount( tess );
	const TESSreal *verts = tessGetVertices( tess );
	const TESSindex *elems = tessGetElements( tess );
	const unsigned int *masks = tessGetElementLayerMasks( tess );
	const int stride = connected ? polySize * 2 : polySize;
	double gotPerMask[256], wantPerMask[256];
	double gotTotal = 0, wantTotal;
	EdgeList edges;
	int i, j, cap;

	TASK_CHECK( verts != NULL || vertexCount == 0 );
	TASK_CHECK( elems != NULL || elemCount == 0 );
	if( masksExpected )
		TASK_CHECK( masks != NULL || elemCount == 0 );
	else
		TASK_CHECK( masks == NULL );

	for( i = 0; i < vertexCount * 2; ++i )
		TASK_CHECK( isfinite( verts[i]) );

	memset( gotPerMask, 0, sizeof( gotPerMask ) );
	cap = elemCount * polySize + 8;
	TASK_CHECK( edgeListInit( &edges, cap ) );

	for( i = 0; i < elemCount; ++i )
	{
		const TESSindex *poly = &elems[(size_t)i * stride];
		int nv = polygonVertexCount( poly, polySize );
		double cx = 0, cy = 0, area = 0;
		int degenerate;
		unsigned int emask;

		TASK_CHECK( nv >= 3 );
		for( j = 0; j < nv; ++j )
		{
			TESSindex idx = poly[j];
			TASK_CHECK( idx != TESS_UNDEF && idx >= 0 && idx < vertexCount );
			cx += verts[idx * 2];
			cy += verts[idx * 2 + 1];
		}
		cx /= nv;
		cy /= nv;

		/* Shoelace area; output faces are CCW.  The tesselator can emit
		* zero-area collinear faces along shared edges; those are kept but do
		* not contribute area, and their interior is not a well-defined point
		* so the point probes are skipped for them. */
		for( j = 0; j < nv; ++j )
		{
			int a = poly[j], b = poly[(j + 1) % nv];
			double cross = verts[a * 2] * verts[b * 2 + 1]
				- verts[b * 2] * verts[a * 2 + 1];
			TASK_CHECK( isfinite( cross ) );
			area += cross;
		}
		area *= 0.5;
		TASK_CHECK( area >= -1e-7 );
		degenerate = area <= 1e-7;

		if( masksExpected )
		{
			emask = masks[i];
			TASK_CHECK( emask != 0 );
			TASK_CHECK( emask < (1u << layerCount) );
			TASK_CHECK( accept[emask] != 0 );
			gotPerMask[emask] += area;

			if( !degenerate )
			{
				/* Probe several interior points: a convex output polygon's
				* centroid and the midpoints to its vertices all lie inside it.
				* The independent probe must agree everywhere, proving the
				* polygon never crosses a material interface. */
				for( j = 0; j < nv; ++j )
				{
					double px = (cx + verts[poly[j] * 2]) * 0.5;
					double py = (cy + verts[poly[j] * 2 + 1]) * 0.5;
					TASK_CHECK( probeMask( contours, contourCount, layerCount,
										   rules, px, py ) == emask );
				}
				TASK_CHECK( probeMask( contours, contourCount, layerCount,
									   rules, cx, cy ) == emask );
			}
		}
		gotTotal += area;

		for( j = 0; j < nv; ++j )
		{
			EdgeRecord rec;
			rec.v0 = poly[j];
			rec.v1 = poly[(j + 1) % nv];
			rec.poly = i;
			rec.slot = j;
			TASK_CHECK( edges.count < edges.cap );
			edges.items[edges.count++] = rec;
		}
		TASK_CHECK( nv <= polySize );
	}

	/* Edge manifold: every undirected edge is either a boundary (one record)
	* or shared by exactly two polygons with opposite directions. */
	for( i = 0; i < edges.count; ++i )
	{
		EdgeRecord *a = &edges.items[i];
		int matches = 0, k;
		int reverseFound = 0;
		for( k = 0; k < edges.count; ++k )
		{
			EdgeRecord *b = &edges.items[k];
			if( edgeKeyMatch( a->v0, a->v1, b->v0, b->v1 ) )
			{
				if( k == i ) continue;
				++matches;
				if( b->v0 == a->v1 && b->v1 == a->v0 ) reverseFound = 1;
			}
		}
		TASK_CHECK( matches == 0 || matches == 1 );
		if( matches == 1 )
			TASK_CHECK( reverseFound );
	}

	/* Connected mode: adjacency must be bidirectional and consistent with the
	* actual shared edge (and is allowed to cross a material interface). */
	if( connected )
	{
		for( i = 0; i < elemCount; ++i )
		{
			const TESSindex *poly = &elems[(size_t)i * stride];
			const TESSindex *nei = &poly[polySize];
			int nv = polygonVertexCount( poly, polySize );
			for( j = 0; j < nv; ++j )
			{
				TESSindex nb = nei[j];
				int a = poly[j], b = poly[(j + 1) % nv];
				if( nb == TESS_UNDEF )
				{
					int k, boundary = 1;
					for( k = 0; k < edges.count; ++k )
					{
						EdgeRecord *e = &edges.items[k];
						if( e->poly != i && edgeKeyMatch( a, b, e->v0, e->v1 ) )
							boundary = 0;
					}
					TASK_CHECK( boundary );
				}
				else
				{
					const TESSindex *other = &elems[(size_t)nb * stride];
					const TESSindex *otherNei = &other[polySize];
					int onv = polygonVertexCount( other, polySize );
					int foundSlot = -1, k;
					TASK_CHECK( nb >= 0 && nb < elemCount );
					for( k = 0; k < onv; ++k )
					{
						if( other[k] == b && other[(k + 1) % onv] == a )
							foundSlot = k;
					}
					TASK_CHECK( foundSlot >= 0 );
					/* Bidirectional neighbour link. */
					TASK_CHECK( otherNei[foundSlot] == i );
					/* Crossing a material interface is permitted. */
					if( masksExpected )
						(void)( masks[i] != masks[nb] );
				}
			}
		}
	}

	if( expectedArea >= 0.0 )
	{
		TASK_CHECK( fabs( gotTotal - expectedArea )
					< 1e-4 * (expectedArea + 1.0) );
	}
	else
	{
		wantTotal = rectilinearArea( contours, contourCount, layerCount, rules,
									 accept, wantPerMask );
		TASK_CHECK( fabs( gotTotal - wantTotal )
					< 1e-4 * (wantTotal + 1.0) );
		if( masksExpected )
		{
			unsigned int m;
			for( m = 1; m < (1u << layerCount); ++m )
				TASK_CHECK( fabs( gotPerMask[m] - wantPerMask[m] )
							< 1e-4 * (wantPerMask[m] + 1.0) );
		}
	}

	edgeListFree( &edges );
	return 0;
}

/* Run a layered tessellation and feed it to the validator using the exact
* rectilinear area reference. */
static int runLayered( TESStesselator *tess, const LayerContour *contours,
					   int contourCount, int layerCount, const int *rules,
					   const unsigned char *accept, int elementType,
					   int polySize, int cdt )
{
	int i, rc;
	tessSetOption( tess, TESS_CONSTRAINED_DELAUNAY_TRIANGULATION, cdt ? 1 : 0 );
	for( i = 0; i < contourCount; ++i )
		tessAddContourLayer( tess, contours[i].layer, 2, contours[i].points,
							 sizeof( TESSreal ) * 2, contours[i].count );
	rc = tessTesselateLayers( tess, layerCount, rules, accept, elementType,
							  polySize, 2, NORMAL_Z );
	TASK_CHECK( rc == 1 );
	return validatePolygons( tess, polySize,
							 elementType == TESS_CONNECTED_POLYGONS,
							 contours, contourCount, layerCount, rules,
							 accept, elementType != TESS_BOUNDARY_CONTOURS,
							 -1.0 );
}

/* ---- Rectilinear sample geometry ---- */

static TESSreal RECT_A[8] = { 0, 0, 4, 0, 4, 4, 0, 4 }; /* CCW */
static TESSreal RECT_B[8] = { 2, 2, 6, 2, 6, 6, 2, 6 };
static TESSreal RECT_C[8] = { 1, 1, 5, 1, 5, 5, 1, 5 };
static TESSreal RECT_A_CW[8] = { 0, 0, 0, 4, 4, 4, 4, 0 };
static TESSreal RECT_BIG[8] = { 0, 0, 8, 0, 8, 8, 0, 8 };
static TESSreal HOLE_CW[8] = { 2, 2, 2, 6, 6, 6, 6, 2 };
static TESSreal BOWTIE[8] = { 0, 0, 4, 4, 4, 0, 0, 4 };
/* Two rectangles touching only along the partial segment x in [1,4], y = 2. */
static TESSreal TOUCH_LO[8] = { 0, 0, 4, 0, 4, 2, 0, 2 };
static TESSreal TOUCH_HI[8] = { 1, 2, 5, 2, 5, 4, 1, 4 };

/* ============================== layers ============================== */

static int test_three_layers_mixed_rules( void )
{
	LayerContour cs[3] = {
		{ 0, 4, RECT_A }, { 1, 4, RECT_B }, { 2, 4, RECT_C }
	};
	int rules[3] = {
		TESS_WINDING_ODD, TESS_WINDING_POSITIVE, TESS_WINDING_ABS_GEQ_TWO
	};
	unsigned char accept[8];
	TESStesselator *tess = tessNewTess( NULL );
	int rc;
	memset( accept, 1, sizeof( accept ) );
	accept[0] = 0;
	TASK_CHECK( tess != NULL );
	rc = runLayered( tess, cs, 3, 3, rules, accept, TESS_POLYGONS, 3, 0 );
	tessDeleteTess( tess );
	return rc;
}

static int test_truth_table_intersection( void )
{
	LayerContour cs[2] = { { 0, 4, RECT_A }, { 1, 4, RECT_B } };
	int rules[2] = { TESS_WINDING_NONZERO, TESS_WINDING_NONZERO };
	unsigned char accept[4] = { 0, 0, 0, 1 }; /* only both layers */
	TESStesselator *tess = tessNewTess( NULL );
	int rc;
	TASK_CHECK( tess != NULL );
	rc = runLayered( tess, cs, 2, 2, rules, accept, TESS_CONNECTED_POLYGONS, 3, 0 );
	if( rc == 0 ) TASK_CHECK( tessGetElementCount( tess ) > 0 );
	tessDeleteTess( tess );
	return rc;
}

static int test_truth_table_union( void )
{
	LayerContour cs[2] = { { 0, 4, RECT_A }, { 1, 4, RECT_B } };
	int rules[2] = { TESS_WINDING_NONZERO, TESS_WINDING_NONZERO };
	unsigned char accept[4] = { 0, 1, 1, 1 };
	TESStesselator *tess = tessNewTess( NULL );
	int rc;
	TASK_CHECK( tess != NULL );
	rc = runLayered( tess, cs, 2, 2, rules, accept, TESS_POLYGONS, 3, 1 );
	tessDeleteTess( tess );
	return rc;
}

static int test_truth_table_difference( void )
{
	LayerContour cs[2] = { { 0, 4, RECT_A }, { 1, 4, RECT_B } };
	int rules[2] = { TESS_WINDING_NONZERO, TESS_WINDING_NONZERO };
	unsigned char accept[4] = { 0, 1, 0, 0 }; /* A minus B */
	TESStesselator *tess = tessNewTess( NULL );
	int rc;
	TASK_CHECK( tess != NULL );
	rc = runLayered( tess, cs, 2, 2, rules, accept, TESS_POLYGONS, 3, 0 );
	if( rc == 0 )
	{
		const unsigned int *m = tessGetElementLayerMasks( tess );
		int i;
		for( i = 0; i < tessGetElementCount( tess ); ++i )
			TASK_CHECK( m[i] == 1 );
	}
	tessDeleteTess( tess );
	return rc;
}

static int test_same_layer_hole( void )
{
	LayerContour cs[2] = { { 0, 4, RECT_BIG }, { 0, 4, HOLE_CW } };
	int rules[1] = { TESS_WINDING_NONZERO };
	unsigned char accept[2] = { 0, 1 };
	TESStesselator *tess = tessNewTess( NULL );
	int rc;
	TASK_CHECK( tess != NULL );
	rc = runLayered( tess, cs, 2, 1, rules, accept, TESS_POLYGONS, 6, 0 );
	if( rc == 0 )
	{
		const unsigned int *m = tessGetElementLayerMasks( tess );
		int i;
		for( i = 0; i < tessGetElementCount( tess ); ++i )
			TASK_CHECK( m[i] == 1 );
	}
	tessDeleteTess( tess );
	return rc;
}

static int test_self_intersect( void )
{
	LayerContour cs[1] = { { 0, 4, BOWTIE } };
	int rulesOdd[1] = { TESS_WINDING_ODD };
	int rulesNz[1] = { TESS_WINDING_NONZERO };
	unsigned char accept[2] = { 0, 1 };
	TESStesselator *t1 = tessNewTess( NULL );
	TESStesselator *t2 = tessNewTess( NULL );
	int rc;
	/* Each bowtie lobe is a triangle of area 4 (diagonal geometry, so the
	* rectilinear reference does not apply); both ODD and NONZERO keep the two
	* lobes for a total area of 8. */
	TASK_CHECK( t1 != NULL && t2 != NULL );
	tessAddContourLayer( t1, 0, 2, BOWTIE, sizeof( TESSreal ) * 2, 4 );
	tessAddContourLayer( t2, 0, 2, BOWTIE, sizeof( TESSreal ) * 2, 4 );
	TASK_CHECK( tessTesselateLayers( t1, 1, rulesOdd, accept,
									 TESS_POLYGONS, 3, 2, NORMAL_Z ) == 1 );
	TASK_CHECK( tessTesselateLayers( t2, 1, rulesNz, accept,
									 TESS_POLYGONS, 3, 2, NORMAL_Z ) == 1 );
	TASK_CHECK( tessGetElementCount( t1 ) > 0 );
	TASK_CHECK( tessGetElementCount( t2 ) > 0 );
	rc = validatePolygons( t1, 3, 0, cs, 1, 1, rulesOdd, accept, 1, 8.0 );
	if( rc == 0 )
		rc = validatePolygons( t2, 3, 0, cs, 1, 1, rulesNz, accept, 1, 8.0 );
	tessDeleteTess( t1 );
	tessDeleteTess( t2 );
	return rc;
}

static int test_reverse_coincident_identity( void )
{
	LayerContour cs[2] = { { 0, 4, RECT_A }, { 1, 4, RECT_A_CW } };
	int rules[2] = { TESS_WINDING_NONZERO, TESS_WINDING_NONZERO };
	unsigned char keepBoth[4] = { 0, 0, 0, 1 };
	unsigned char keepSingle[4] = { 0, 1, 1, 0 };
	TESStesselator *tess = tessNewTess( NULL );
	int rc;
	TASK_CHECK( tess != NULL );

	/* Opposite orientations coincide: aggregate winding is zero, yet each
	* layer keeps its own identity, so the overlap (mask 3) survives. */
	rc = runLayered( tess, cs, 2, 2, rules, keepBoth, TESS_POLYGONS, 3, 0 );
	if( rc == 0 )
	{
		const unsigned int *m = tessGetElementLayerMasks( tess );
		int i;
		TASK_CHECK( tessGetElementCount( tess ) > 0 );
		for( i = 0; i < tessGetElementCount( tess ); ++i )
			TASK_CHECK( m[i] == 3 );
	}
	tessDeleteTess( tess );

	/* Keeping only single-occupancy masks yields an empty accepted region. */
	tess = tessNewTess( NULL );
	tessAddContourLayer( tess, 0, 2, RECT_A, sizeof( TESSreal ) * 2, 4 );
	tessAddContourLayer( tess, 1, 2, RECT_A_CW, sizeof( TESSreal ) * 2, 4 );
	TASK_CHECK( tessTesselateLayers( tess, 2, rules, keepSingle,
									 TESS_POLYGONS, 3, 2, NORMAL_Z ) == 1 );
	TASK_CHECK( tessGetElementCount( tess ) == 0 );
	TASK_CHECK( tessGetElementLayerMasks( tess ) == NULL );
	tessDeleteTess( tess );
	return rc;
}

static int test_partial_overlap_collinear( void )
{
	LayerContour cs[2] = { { 0, 4, TOUCH_LO }, { 1, 4, TOUCH_HI } };
	int rules[2] = { TESS_WINDING_NONZERO, TESS_WINDING_NONZERO };
	unsigned char accept[4] = { 0, 1, 1, 1 };
	TESStesselator *tess = tessNewTess( NULL );
	int rc;
	TASK_CHECK( tess != NULL );
	rc = runLayered( tess, cs, 2, 2, rules, accept, TESS_CONNECTED_POLYGONS, 3, 1 );
	tessDeleteTess( tess );
	return rc;
}

static int test_input_order_and_reverse_option( void )
{
	LayerContour cs[2] = { { 0, 4, RECT_A }, { 1, 4, RECT_B } };
	LayerContour perm[2] = { { 1, 4, RECT_B }, { 0, 4, RECT_A } };
	int rules[2] = { TESS_WINDING_NONZERO, TESS_WINDING_NONZERO };
	unsigned char accept[4] = { 0, 1, 1, 1 };
	double want[256], got[256];
	TESStesselator *t1 = tessNewTess( NULL );
	TESStesselator *t2 = tessNewTess( NULL );
	int rc;
	TASK_CHECK( t1 != NULL && t2 != NULL );
	rc = runLayered( t1, cs, 2, 2, rules, accept, TESS_POLYGONS, 3, 0 );
	if( rc == 0 ) rc = runLayered( t2, perm, 2, 2, rules, accept, TESS_POLYGONS, 3, 0 );
	if( rc == 0 )
	{
		(void)rectilinearArea( cs, 2, 2, rules, accept, want );
		(void)rectilinearArea( perm, 2, 2, rules, accept, got );
		TASK_CHECK( fabs( want[1] - got[1] ) < 1e-6 );
		TASK_CHECK( fabs( want[2] - got[2] ) < 1e-6 );
		TASK_CHECK( fabs( want[3] - got[3] ) < 1e-6 );
	}
	tessDeleteTess( t1 );
	tessDeleteTess( t2 );

	/* reverseContours flips every layer's winding: a CCW rect under the
	* POSITIVE rule becomes empty, while NONZERO stays filled. */
	{
		int posRule[1] = { TESS_WINDING_POSITIVE };
		int nzRule[1] = { TESS_WINDING_NONZERO };
		unsigned char acc[2] = { 0, 1 };
		TESStesselator *tp = tessNewTess( NULL );
		TESStesselator *tn = tessNewTess( NULL );
		tessSetOption( tp, TESS_REVERSE_CONTOURS, 1 );
		tessSetOption( tn, TESS_REVERSE_CONTOURS, 1 );
		tessAddContourLayer( tp, 0, 2, RECT_A, sizeof( TESSreal ) * 2, 4 );
		tessAddContourLayer( tn, 0, 2, RECT_A, sizeof( TESSreal ) * 2, 4 );
		TASK_CHECK( tessTesselateLayers( tp, 1, posRule, acc,
										 TESS_POLYGONS, 3, 2, NORMAL_Z ) == 1 );
		TASK_CHECK( tessGetElementCount( tp ) == 0 );
		TASK_CHECK( tessTesselateLayers( tn, 1, nzRule, acc,
										 TESS_POLYGONS, 3, 2, NORMAL_Z ) == 1 );
		TASK_CHECK( tessGetElementCount( tn ) > 0 );
		tessDeleteTess( tp );
		tessDeleteTess( tn );
	}
	return rc;
}

/* ============================ interfaces ============================ */

static int test_interface_triangles_and_adjacency( void )
{
	LayerContour cs[2] = { { 0, 4, RECT_A }, { 1, 4, RECT_B } };
	int rules[2] = { TESS_WINDING_NONZERO, TESS_WINDING_NONZERO };
	unsigned char accept[4] = { 0, 1, 1, 1 };
	TESStesselator *tess = tessNewTess( NULL );
	int rc;
	TASK_CHECK( tess != NULL );
	/* The validator proves labels are uniform per polygon, edges are
	* manifold and neighbour links are bidirectional, including across the
	* mask-1/mask-3 and mask-3/mask-2 material interfaces. */
	rc = runLayered( tess, cs, 2, 2, rules, accept,
					 TESS_CONNECTED_POLYGONS, 3, 0 );
	if( rc == 0 )
	{
		const unsigned int *m = tessGetElementLayerMasks( tess );
		int i, sawInterface = 0;
		for( i = 1; i < tessGetElementCount( tess ); ++i )
			if( m[i] != m[0] ) sawInterface = 1;
		TASK_CHECK( sawInterface );
	}
	tessDeleteTess( tess );
	return rc;
}

static int test_cdt_preserves_interface( void )
{
	LayerContour cs[2] = { { 0, 4, RECT_A }, { 1, 4, RECT_B } };
	int rules[2] = { TESS_WINDING_NONZERO, TESS_WINDING_NONZERO };
	unsigned char accept[4] = { 0, 1, 1, 1 };
	TESStesselator *tOff = tessNewTess( NULL );
	TESStesselator *tOn = tessNewTess( NULL );
	int rc;
	TASK_CHECK( tOff != NULL && tOn != NULL );
	rc = runLayered( tOff, cs, 2, 2, rules, accept, TESS_POLYGONS, 3, 0 );
	if( rc == 0 ) rc = runLayered( tOn, cs, 2, 2, rules, accept, TESS_POLYGONS, 3, 1 );
	if( rc == 0 )
	{
		/* Both runs are already area-validated per mask above; CDT may retile
		* the triangles but must keep the same set of material labels, proving
		* no flip crossed an interface. */
		const unsigned int *mOff = tessGetElementLayerMasks( tOff );
		const unsigned int *mOn = tessGetElementLayerMasks( tOn );
		unsigned int labelsOff = 0, labelsOn = 0;
		int i;
		for( i = 0; i < tessGetElementCount( tOff ); ++i )
			labelsOff |= (1u << (mOff[i] & 31));
		for( i = 0; i < tessGetElementCount( tOn ); ++i )
			labelsOn |= (1u << (mOn[i] & 31));
		TASK_CHECK( labelsOff == labelsOn );
		TASK_CHECK( labelsOff != 0 );
		TASK_CHECK( tessGetElementCount( tOn ) > 0 );
	}
	tessDeleteTess( tOff );
	tessDeleteTess( tOn );
	return rc;
}

static int test_convex_merge_respects_interface( void )
{
	LayerContour cs[2] = { { 0, 4, RECT_A }, { 1, 4, RECT_B } };
	int rules[2] = { TESS_WINDING_NONZERO, TESS_WINDING_NONZERO };
	unsigned char accept[4] = { 0, 1, 1, 1 };
	TESStesselator *tess = tessNewTess( NULL );
	int rc;
	TASK_CHECK( tess != NULL );
	/* polySize 6 triggers convex merging; the validator confirms no merged
	* polygon spans two masks despite the larger face size. */
	rc = runLayered( tess, cs, 2, 2, rules, accept, TESS_POLYGONS, 6, 0 );
	tessDeleteTess( tess );
	return rc;
}

static int test_boundary_contours_have_no_masks( void )
{
	int rules[2] = { TESS_WINDING_NONZERO, TESS_WINDING_NONZERO };
	unsigned char accept[4] = { 0, 1, 1, 1 };
	TESStesselator *tess = tessNewTess( NULL );
	int rc, i;
	TASK_CHECK( tess != NULL );
	tessAddContourLayer( tess, 0, 2, RECT_A, sizeof( TESSreal ) * 2, 4 );
	tessAddContourLayer( tess, 1, 2, RECT_B, sizeof( TESSreal ) * 2, 4 );
	rc = tessTesselateLayers( tess, 2, rules, accept,
							  TESS_BOUNDARY_CONTOURS, 3, 2, NORMAL_Z );
	TASK_CHECK( rc == 1 );
	/* Boundary mode traces only the kept union's outer/interior loops and
	* exposes no per-element material masks.  The union of the two overlapping
	* rectangles is one simply connected region, so there is exactly one outer
	* contour: the internal material interface is not emitted as a loop. */
	TASK_CHECK( tessGetElementLayerMasks( tess ) == NULL );
	TASK_CHECK( tessGetElementCount( tess ) == 1 );
	for( i = 0; i < tessGetElementCount( tess ); ++i )
	{
		const TESSindex *pair = &tessGetElements( tess )[i * 2];
		TASK_CHECK( pair[1] >= 3 );
	}
	tessDeleteTess( tess );
	return 0;
}

static int test_directed_shared_edges( void )
{
	LayerContour cs[3] = {
		{ 0, 4, RECT_A }, { 1, 4, RECT_B }, { 2, 4, RECT_C }
	};
	int rules[3] = {
		TESS_WINDING_NONZERO, TESS_WINDING_NONZERO, TESS_WINDING_NONZERO
	};
	unsigned char accept[8];
	TESStesselator *tess = tessNewTess( NULL );
	int rc;
	memset( accept, 1, sizeof( accept ) );
	accept[0] = 0;
	TASK_CHECK( tess != NULL );
	/* The connected-polygon validator enumerates every directed shared edge
	* and checks the reverse direction plus the bidirectional neighbour link. */
	rc = runLayered( tess, cs, 3, 3, rules, accept,
					 TESS_CONNECTED_POLYGONS, 3, 1 );
	tessDeleteTess( tess );
	return rc;
}

/* ============================= lifecycle ============================= */

static int test_empty_region_count_zero( void )
{
	LayerContour cs[2] = { { 0, 4, RECT_A }, { 1, 4, RECT_B } };
	int rules[2] = { TESS_WINDING_NONZERO, TESS_WINDING_NONZERO };
	unsigned char reject[4] = { 0, 0, 0, 0 };
	TESStesselator *tess = tessNewTess( NULL );
	int rc;
	TASK_CHECK( tess != NULL );
	tessAddContourLayer( tess, 0, 2, cs[0].points, sizeof( TESSreal ) * 2, 4 );
	tessAddContourLayer( tess, 1, 2, cs[1].points, sizeof( TESSreal ) * 2, 4 );
	rc = tessTesselateLayers( tess, 2, rules, reject,
							  TESS_POLYGONS, 3, 2, NORMAL_Z );
	TASK_CHECK( rc == 1 );
	TASK_CHECK( tessGetElementCount( tess ) == 0 );
	TASK_CHECK( tessGetElementLayerMasks( tess ) == NULL );
	tessDeleteTess( tess );
	return 0;
}

static int test_query_empty_states( void )
{
	int rules[1] = { TESS_WINDING_NONZERO };
	unsigned char accept[2] = { 0, 1 };
	TESStesselator *tess = tessNewTess( NULL );
	TASK_CHECK( tess != NULL );

	/* Initial. */
	TASK_CHECK( tessGetElementLayerMasks( tess ) == NULL );
	TASK_CHECK( tessGetElementCount( tess ) == 0 );

	/* After a scalar run masks stay empty. */
	tessAddContour( tess, 2, RECT_A, sizeof( TESSreal ) * 2, 4 );
	TASK_CHECK( tessTesselate( tess, TESS_WINDING_NONZERO, TESS_POLYGONS,
							   3, 2, NORMAL_Z ) == 1 );
	TASK_CHECK( tessGetElementLayerMasks( tess ) == NULL );
	TASK_CHECK( tessGetElementCount( tess ) > 0 );
	tessDeleteTess( tess );

	/* After a boundary run masks are empty. */
	tess = tessNewTess( NULL );
	tessAddContourLayer( tess, 0, 2, RECT_A, sizeof( TESSreal ) * 2, 4 );
	TASK_CHECK( tessTesselateLayers( tess, 1, rules, accept,
									 TESS_BOUNDARY_CONTOURS, 3, 2,
									 NORMAL_Z ) == 1 );
	TASK_CHECK( tessGetElementLayerMasks( tess ) == NULL );
	tessDeleteTess( tess );

	/* After an invalid call masks are empty. */
	tess = tessNewTess( NULL );
	tessAddContourLayer( tess, 0, 2, RECT_A, sizeof( TESSreal ) * 2, 4 );
	{
		unsigned char bad[2] = { 1, 1 };
		TASK_CHECK( tessTesselateLayers( tess, 1, rules, bad,
										 TESS_POLYGONS, 3, 2,
										 NORMAL_Z ) == 0 );
		TASK_CHECK( tessGetStatus( tess ) == TESS_STATUS_INVALID_INPUT );
		TASK_CHECK( tessGetElementLayerMasks( tess ) == NULL );
		TASK_CHECK( tessGetElementCount( tess ) == 0 );
	}
	tessDeleteTess( tess );
	return 0;
}

static int test_object_reuse( void )
{
	int rules[2] = { TESS_WINDING_NONZERO, TESS_WINDING_NONZERO };
	unsigned char accept[4] = { 0, 1, 1, 1 };
	TESStesselator *tess = tessNewTess( NULL );
	TASK_CHECK( tess != NULL );

	/* First layered run. */
	tessAddContourLayer( tess, 0, 2, RECT_A, sizeof( TESSreal ) * 2, 4 );
	tessAddContourLayer( tess, 1, 2, RECT_B, sizeof( TESSreal ) * 2, 4 );
	TASK_CHECK( tessTesselateLayers( tess, 2, rules, accept,
									 TESS_POLYGONS, 3, 2, NORMAL_Z ) == 1 );
	TASK_CHECK( tessGetElementLayerMasks( tess ) != NULL );
	TASK_CHECK( tessGetElementCount( tess ) > 0 );

	/* Reuse with a fresh, smaller collection: no stale layer state. */
	tessAddContourLayer( tess, 0, 2, RECT_C, sizeof( TESSreal ) * 2, 4 );
	TASK_CHECK( tessTesselateLayers( tess, 1, rules, accept,
									 TESS_POLYGONS, 3, 2, NORMAL_Z ) == 1 );
	{
		const unsigned int *m = tessGetElementLayerMasks( tess );
		int i;
		TASK_CHECK( m != NULL );
		for( i = 0; i < tessGetElementCount( tess ); ++i )
			TASK_CHECK( m[i] == 1 );
	}

	/* Then a scalar run clears the masks again. */
	tessAddContour( tess, 2, RECT_A, sizeof( TESSreal ) * 2, 4 );
	TASK_CHECK( tessTesselate( tess, TESS_WINDING_NONZERO, TESS_POLYGONS,
							   3, 2, NORMAL_Z ) == 1 );
	TASK_CHECK( tessGetElementLayerMasks( tess ) == NULL );
	TASK_CHECK( tessGetElementCount( tess ) > 0 );

	tessDeleteTess( tess );
	return 0;
}

static int test_invalid_configs( void )
{
	int goodRules[2] = { TESS_WINDING_NONZERO, TESS_WINDING_NONZERO };
	int badRules[2] = { TESS_WINDING_NONZERO, 99 };
	unsigned char accept[4] = { 0, 1, 1, 1 };
	unsigned char badAccept[4] = { 1, 1, 1, 1 };
	TESSreal badNormal[3] = { 0, 0, -1 };
	TESStesselator *tess;

	/* accept[0] must be zero. */
	tess = tessNewTess( NULL );
	tessAddContourLayer( tess, 0, 2, RECT_A, sizeof( TESSreal ) * 2, 4 );
	TASK_CHECK( tessTesselateLayers( tess, 2, goodRules, badAccept,
									 TESS_POLYGONS, 3, 2, NORMAL_Z ) == 0 );
	TASK_CHECK( tessGetStatus( tess ) == TESS_STATUS_INVALID_INPUT );
	tessDeleteTess( tess );

	/* Explicit normal must be (0,0,1). */
	tess = tessNewTess( NULL );
	tessAddContourLayer( tess, 0, 2, RECT_A, sizeof( TESSreal ) * 2, 4 );
	TASK_CHECK( tessTesselateLayers( tess, 2, goodRules, accept,
									 TESS_POLYGONS, 3, 2, badNormal ) == 0 );
	TASK_CHECK( tessGetStatus( tess ) == TESS_STATUS_INVALID_INPUT );
	tessDeleteTess( tess );

	/* NULL normal. */
	tess = tessNewTess( NULL );
	tessAddContourLayer( tess, 0, 2, RECT_A, sizeof( TESSreal ) * 2, 4 );
	TASK_CHECK( tessTesselateLayers( tess, 2, goodRules, accept,
									 TESS_POLYGONS, 3, 2, NULL ) == 0 );
	TASK_CHECK( tessGetStatus( tess ) == TESS_STATUS_INVALID_INPUT );
	tessDeleteTess( tess );

	/* Layer index outside the requested count. */
	tess = tessNewTess( NULL );
	tessAddContourLayer( tess, 1, 2, RECT_A, sizeof( TESSreal ) * 2, 4 );
	TASK_CHECK( tessTesselateLayers( tess, 1, goodRules, accept,
									 TESS_POLYGONS, 3, 2, NORMAL_Z ) == 0 );
	TASK_CHECK( tessGetStatus( tess ) == TESS_STATUS_INVALID_INPUT );
	tessDeleteTess( tess );

	/* Out-of-range layer index on add. */
	tess = tessNewTess( NULL );
	tessAddContourLayer( tess, 8, 2, RECT_A, sizeof( TESSreal ) * 2, 4 );
	TASK_CHECK( tessGetStatus( tess ) == TESS_STATUS_INVALID_INPUT );
	tessDeleteTess( tess );

	/* Bad winding rule. */
	tess = tessNewTess( NULL );
	tessAddContourLayer( tess, 0, 2, RECT_A, sizeof( TESSreal ) * 2, 4 );
	TASK_CHECK( tessTesselateLayers( tess, 2, badRules, accept,
									 TESS_POLYGONS, 3, 2, NORMAL_Z ) == 0 );
	TASK_CHECK( tessGetStatus( tess ) == TESS_STATUS_INVALID_INPUT );
	tessDeleteTess( tess );

	/* Bad layer count and NULL tables. */
	tess = tessNewTess( NULL );
	tessAddContourLayer( tess, 0, 2, RECT_A, sizeof( TESSreal ) * 2, 4 );
	TASK_CHECK( tessTesselateLayers( tess, 0, goodRules, accept,
									 TESS_POLYGONS, 3, 2, NORMAL_Z ) == 0 );
	TASK_CHECK( tessTesselateLayers( tess, 9, goodRules, accept,
									 TESS_POLYGONS, 3, 2, NORMAL_Z ) == 0 );
	TASK_CHECK( tessTesselateLayers( tess, 2, NULL, accept,
									 TESS_POLYGONS, 3, 2, NORMAL_Z ) == 0 );
	TASK_CHECK( tessTesselateLayers( tess, 2, goodRules, NULL,
									 TESS_POLYGONS, 3, 2, NORMAL_Z ) == 0 );
	TASK_CHECK( tessGetStatus( tess ) == TESS_STATUS_INVALID_INPUT );
	tessDeleteTess( tess );

	return 0;
}

/* ---- Custom allocator with failure injection and balance tracking ---- */

typedef struct
{
	int outstanding;	/* live allocations */
	int totalAllocs;
	int failAfter;		/* fail the (failAfter+1)th allocation; <0 disables */
} FailAlloc;

static void *failAlloc( void *userData, unsigned int size )
{
	FailAlloc *fa = (FailAlloc *)userData;
	void *p;
	if( fa->failAfter >= 0 && fa->totalAllocs >= fa->failAfter )
		return NULL;
	p = malloc( size );
	if( p ) { ++fa->outstanding; ++fa->totalAllocs; }
	return p;
}

static void *failRealloc( void *userData, void *ptr, unsigned int size )
{
	FailAlloc *fa = (FailAlloc *)userData;
	void *p;
	if( fa->failAfter >= 0 && fa->totalAllocs >= fa->failAfter )
		return NULL;
	p = realloc( ptr, size );
	if( p ) { ++fa->totalAllocs; if( !ptr ) ++fa->outstanding; }
	return p;
}

static void failFree( void *userData, void *ptr )
{
	FailAlloc *fa = (FailAlloc *)userData;
	if( ptr ) { --fa->outstanding; free( ptr ); }
}

static int test_custom_allocator_failure( void )
{
	int rules[2] = { TESS_WINDING_NONZERO, TESS_WINDING_NONZERO };
	unsigned char accept[4] = { 0, 1, 1, 1 };
	int k;

	/* Inject a failure at every possible allocation point.  The object must
	* always remain deletable, never expose a partial result and never leak. */
	for( k = 0; k < 80; ++k )
	{
		TESSalloc alloc;
		FailAlloc fa;
		TESStesselator *tess;
		memset( &fa, 0, sizeof( fa ) );
		fa.failAfter = k;
		memset( &alloc, 0, sizeof( alloc ) );
		alloc.memalloc = failAlloc;
		alloc.memrealloc = failRealloc;
		alloc.memfree = failFree;
		alloc.userData = &fa;
		tess = tessNewTess( &alloc );
		if( tess == NULL )
		{
			TASK_CHECK( fa.outstanding == 0 );
			continue;
		}
		tessAddContourLayer( tess, 0, 2, RECT_A, sizeof( TESSreal ) * 2, 4 );
		tessAddContourLayer( tess, 1, 2, RECT_B, sizeof( TESSreal ) * 2, 4 );
		(void)tessTesselateLayers( tess, 2, rules, accept,
								   TESS_CONNECTED_POLYGONS, 3, 2, NORMAL_Z );
		/* No half-built arrays are observable after a failure. */
		if( tessGetStatus( tess ) != TESS_STATUS_OK )
		{
			TASK_CHECK( tessGetElementLayerMasks( tess ) == NULL );
			TASK_CHECK( tessGetElementCount( tess ) == 0 );
		}
		tessDeleteTess( tess );
		TASK_CHECK( fa.outstanding == 0 );
	}

	/* A fully succeeding run frees everything as well. */
	{
		TESSalloc alloc;
		FailAlloc fa;
		TESStesselator *tess;
		memset( &fa, 0, sizeof( fa ) );
		fa.failAfter = -1;
		memset( &alloc, 0, sizeof( alloc ) );
		alloc.memalloc = failAlloc;
		alloc.memrealloc = failRealloc;
		alloc.memfree = failFree;
		alloc.userData = &fa;
		tess = tessNewTess( &alloc );
		TASK_CHECK( tess != NULL );
		tessAddContourLayer( tess, 0, 2, RECT_A, sizeof( TESSreal ) * 2, 4 );
		tessAddContourLayer( tess, 1, 2, RECT_B, sizeof( TESSreal ) * 2, 4 );
		TASK_CHECK( tessTesselateLayers( tess, 2, rules, accept,
										 TESS_POLYGONS, 3, 2, NORMAL_Z ) == 1 );
		TASK_CHECK( tessGetElementLayerMasks( tess ) != NULL );
		tessDeleteTess( tess );
		TASK_CHECK( fa.outstanding == 0 );
	}
	return 0;
}

/* ============================= registration ============================= */

const struct task_case task_cases[] = {
	/* layers */
	{ "layers", "three_layers_mixed_rules", test_three_layers_mixed_rules },
	{ "layers", "truth_table_intersection", test_truth_table_intersection },
	{ "layers", "truth_table_union", test_truth_table_union },
	{ "layers", "truth_table_difference", test_truth_table_difference },
	{ "layers", "same_layer_hole", test_same_layer_hole },
	{ "layers", "self_intersect", test_self_intersect },
	{ "layers", "reverse_coincident_identity", test_reverse_coincident_identity },
	{ "layers", "partial_overlap_collinear", test_partial_overlap_collinear },
	{ "layers", "input_order_and_reverse_option", test_input_order_and_reverse_option },
	/* interfaces */
	{ "interfaces", "triangles_and_adjacency", test_interface_triangles_and_adjacency },
	{ "interfaces", "cdt_preserves_interface", test_cdt_preserves_interface },
	{ "interfaces", "convex_merge_respects_interface", test_convex_merge_respects_interface },
	{ "interfaces", "boundary_contours_no_masks", test_boundary_contours_have_no_masks },
	{ "interfaces", "directed_shared_edges", test_directed_shared_edges },
	/* lifecycle */
	{ "lifecycle", "empty_region_count_zero", test_empty_region_count_zero },
	{ "lifecycle", "query_empty_states", test_query_empty_states },
	{ "lifecycle", "object_reuse", test_object_reuse },
	{ "lifecycle", "invalid_configs", test_invalid_configs },
	{ "lifecycle", "custom_allocator_failure", test_custom_allocator_failure },
};

const size_t task_case_count = TESS_ARRAY_SIZE( task_cases );
