/*
** Concentration-only transport over a fixed libtess2 triangle mesh.
**
** The tessellated floor plan is treated as an immutable finite volume grid:
** every triangle is a cell carrying a scalar concentration, and mass is
** exchanged across shared edges with an upwind flux. Walls and shaft holes
** show up as boundary edges (neighbour TESS_UNDEF) or caller supplied
** blocked flags, both of which force zero flux. The mesh is never modified.
*/
#include "tessadvection.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

/* Per-edge transport record, three per element in element order. */
typedef struct
{
	int neighbour;	/* neighbour element index, or -1 for a sealed edge */
	int backSlot;	/* edge slot of this edge inside the neighbour element */
	double rate;	/* edge length times v dot outward unit normal (area/time) */
} TessEdge;

int tessAdvect( TESStesselator* mesh, const double* initial, const unsigned char* blocked,
				double vx, double vy, double dt, unsigned maxSteps, double* out )
{
	int faceCount, vertexCount, f, k;
	const TESSindex *elements;
	const TESSreal *vertices;
	double *area = 0;
	double *mass = 0;
	double *nextMass = 0;
	TessEdge *edges = 0;
	double maxRatio, stepTime;
	unsigned long long stepCount, step;
	int ok = 0;

	/* Parameter validation. Nothing touches out before every check passes. */
	if( mesh == 0 || initial == 0 || out == 0 )
		return 0;
	if( !isfinite( dt ) || dt < 0.0 || !isfinite( vx ) || !isfinite( vy ) )
		return 0;

	faceCount = tessGetElementCount( mesh );
	vertexCount = tessGetVertexCount( mesh );
	elements = tessGetElements( mesh );
	vertices = tessGetVertices( mesh );
	if( faceCount <= 0 || vertexCount <= 0 || elements == 0 || vertices == 0 )
		return 0;

	area = (double*)malloc( sizeof(double) * (size_t)faceCount );
	mass = (double*)malloc( sizeof(double) * (size_t)faceCount );
	nextMass = (double*)malloc( sizeof(double) * (size_t)faceCount );
	edges = (TessEdge*)malloc( sizeof(TessEdge) * (size_t)faceCount * 3u );
	if( area == 0 || mass == 0 || nextMass == 0 || edges == 0 )
		goto done;

	for( f = 0; f < faceCount; ++f )
	{
		const TESSindex *poly = &elements[(size_t)f * 6u];
		for( k = 0; k < 3; ++k )
		{
			if( poly[k] == TESS_UNDEF || poly[k] >= vertexCount )
				goto done;
		}
		if( !isfinite( initial[f] ) || initial[f] < 0.0 )
			goto done;

		{
			double ax = vertices[(size_t)poly[0] * 2u];
			double ay = vertices[(size_t)poly[0] * 2u + 1u];
			double bx = vertices[(size_t)poly[1] * 2u];
			double by = vertices[(size_t)poly[1] * 2u + 1u];
			double cx = vertices[(size_t)poly[2] * 2u];
			double cy = vertices[(size_t)poly[2] * 2u + 1u];
			double signedArea = 0.5 * ( ( bx - ax ) * ( cy - ay ) - ( by - ay ) * ( cx - ax ) );
			if( !isfinite( signedArea ) || signedArea == 0.0 )
				goto done;
			area[f] = signedArea < 0.0 ? -signedArea : signedArea;
		}
	}

	/*
	** Build the edge table and validate adjacency. A shared edge must be
	** referenced from both sides, the back reference must exist, and the two
	** slots must name the same pair of vertices.
	*/
	for( f = 0; f < faceCount; ++f )
	{
		const TESSindex *poly = &elements[(size_t)f * 6u];
		double ax = vertices[(size_t)poly[0] * 2u];
		double ay = vertices[(size_t)poly[0] * 2u + 1u];
		double bx = vertices[(size_t)poly[1] * 2u];
		double by = vertices[(size_t)poly[1] * 2u + 1u];
		double cx = vertices[(size_t)poly[2] * 2u];
		double cy = vertices[(size_t)poly[2] * 2u + 1u];
		const double fx[3] = { ax, bx, cx };
		const double fy[3] = { ay, by, cy };
		double signedArea = 0.5 * ( ( bx - ax ) * ( cy - ay ) - ( by - ay ) * ( cx - ax ) );
		double orient = signedArea > 0.0 ? 1.0 : -1.0;

		for( k = 0; k < 3; ++k )
		{
			TessEdge *rec = &edges[(size_t)f * 3u + k];
			int nb = poly[3 + k];
			int k2 = ( k + 1 ) % 3;
			double dx = fx[k2] - fx[k];
			double dy = fy[k2] - fy[k];
			int j, backSlot = -1;

			if( nb == TESS_UNDEF )
			{
				rec->neighbour = -1;	/* wall / hole boundary: zero flux */
				rec->backSlot = -1;
				rec->rate = 0.0;
				continue;
			}
			if( nb < 0 || nb >= faceCount || nb == f )
				goto done;

			for( j = 0; j < 3; ++j )
			{
				if( elements[(size_t)nb * 6u + 3u + j] == f )
				{
					backSlot = j;
					break;
				}
			}
			if( backSlot < 0 )
				goto done;
			{
				const TESSindex *nbPoly = &elements[(size_t)nb * 6u];
				TESSindex u0 = poly[k], u1 = poly[k2];
				TESSindex w0 = nbPoly[backSlot];
				TESSindex w1 = nbPoly[( backSlot + 1 ) % 3];
				if( w0 == TESS_UNDEF || w1 == TESS_UNDEF ||
					!( ( w0 == u1 && w1 == u0 ) || ( w0 == u0 && w1 == u1 ) ) )
					goto done;
			}

			if( dx == 0.0 && dy == 0.0 )
				goto done;
			rec->neighbour = nb;
			rec->backSlot = backSlot;
			/* Outward flux rate = edge length * (v . n_out). */
			rec->rate = orient * ( vx * dy - vy * dx );
		}
	}

	/* A flag on either side of a shared edge seals it for both directions. */
	if( blocked != 0 )
	{
		for( f = 0; f < faceCount; ++f )
		{
			for( k = 0; k < 3; ++k )
			{
				TessEdge *rec = &edges[(size_t)f * 3u + k];
				if( rec->neighbour < 0 )
					continue;
				if( blocked[(size_t)f * 3u + (unsigned)k] ||
					blocked[(size_t)rec->neighbour * 3u + (unsigned)rec->backSlot] )
					rec->rate = 0.0;
			}
		}
	}

	/* CFL ratio: largest total outward rate divided by cell area. */
	maxRatio = 0.0;
	for( f = 0; f < faceCount; ++f )
	{
		double outflow = 0.0;
		for( k = 0; k < 3; ++k )
		{
			double r = edges[(size_t)f * 3u + k].rate;
			if( r > 0.0 )
				outflow += r;
		}
		{
			double ratio = outflow / area[f];
			if( ratio > maxRatio )
				maxRatio = ratio;
		}
	}

	/* Zero duration: concentrations are simply copied. */
	if( dt == 0.0 )
	{
		memcpy( out, initial, sizeof(double) * (size_t)faceCount );
		ok = 1;
		goto done;
	}

	{
		double needed = ceil( dt * maxRatio );
		if( needed < 1.0 )
			needed = 1.0;
		if( !isfinite( needed ) || needed > (double)maxSteps )
			goto done;	/* budget refused: do not advance anything */
		stepCount = (unsigned long long)needed;
	}
	stepTime = dt / (double)stepCount;

	for( f = 0; f < faceCount; ++f )
		mass[f] = initial[f] * area[f];

	for( step = 0; step < stepCount; ++step )
	{
		memcpy( nextMass, mass, sizeof(double) * (size_t)faceCount );
		/*
		** Every flux is evaluated from the old sub-step masses; nextMass is
		** the only array mutated while this loop runs. Each physical edge
		** fires once, on the side whose outward rate is positive, and the
		** same amount is subtracted and added, so the budget is conserved.
		*/
		for( f = 0; f < faceCount; ++f )
		{
			for( k = 0; k < 3; ++k )
			{
				TessEdge *rec = &edges[(size_t)f * 3u + k];
				double moved;
				if( rec->neighbour < 0 || rec->rate <= 0.0 )
					continue;
				/* Upwind donor: the face the flux leaves from. */
				moved = stepTime * rec->rate * ( mass[f] / area[f] );
				nextMass[f] -= moved;
				nextMass[rec->neighbour] += moved;
			}
		}
		{
			double *tmp = mass;
			mass = nextMass;
			nextMass = tmp;
		}
	}

	for( f = 0; f < faceCount; ++f )
	{
		double c = mass[f] / area[f];
		/* The CFL bound makes the exact update non-negative; any sign slip
		** is rounding, so clamp regardless of the concentration's scale. */
		if( c < 0.0 )
			c = 0.0;
		out[f] = c;
	}
	ok = 1;

done:
	free( edges );
	free( nextMass );
	free( mass );
	free( area );
	return ok;
}
