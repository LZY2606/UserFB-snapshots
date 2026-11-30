/*
** Upwind finite-volume transport of per-face concentrations over a
** libtess2 triangle mesh.  See Include/tessadvection.h for the contract.
**
** Each sub-step is a Jacobi update: fluxes are computed from the
** concentrations at the start of the sub-step only, the upwind side of
** every directed edge donates mass, and both faces of a shared edge
** record equal and opposite mass changes.  Boundary edges (outer walls
** and hole contours) carry zero flux, so total mass is conserved.
*/

#include "tessadvection.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#define TESS_ADV_STRIDE 6 /* 3 vertex indices + 3 neighbour indices */

int tessAdvect( TESStesselator* mesh, const double* initial, const unsigned char* blocked,
				double vx, double vy, double dt, unsigned maxSteps, double* out )
{
	const TESSindex* elems;
	const TESSreal* verts;
	double* area = 0;
	double* rate = 0;
	double* cur = 0;
	double* delta = 0;
	double maxRatio = 0.0;
	double need, subDt;
	unsigned steps;
	int nelems, nverts, i, j;

	if ( !mesh || !initial || !out )
		return 0;
	if ( !isfinite( vx ) || !isfinite( vy ) || !isfinite( dt ) || dt < 0.0 )
		return 0;

	nelems = tessGetElementCount( mesh );
	nverts = tessGetVertexCount( mesh );
	if ( nelems <= 0 || nverts <= 0 )
		return 0;
	elems = tessGetElements( mesh );
	verts = tessGetVertices( mesh );
	if ( !elems || !verts )
		return 0;

	for ( i = 0; i < nelems; ++i )
	{
		if ( !isfinite( initial[i] ) || initial[i] < 0.0 )
			return 0;
	}

	area = (double*)malloc( sizeof(double) * (size_t)nelems );
	rate = (double*)malloc( sizeof(double) * (size_t)nelems * 3 );
	cur = (double*)malloc( sizeof(double) * (size_t)nelems );
	delta = (double*)malloc( sizeof(double) * (size_t)nelems );
	if ( !area || !rate || !cur || !delta )
	{
		free( area ); free( rate ); free( cur ); free( delta );
		return 0;
	}

	/* Geometry pass: face areas and signed outward flux rate per edge. */
	for ( i = 0; i < nelems; ++i )
	{
		const TESSindex* elem = &elems[(size_t)i * TESS_ADV_STRIDE];
		double x[3], y[3], area2, orient, outflow = 0.0;
		for ( j = 0; j < 3; ++j )
		{
			TESSindex vi = elem[j];
			if ( vi < 0 || vi >= nverts )
				goto fail;
			x[j] = (double)verts[(size_t)vi * 2];
			y[j] = (double)verts[(size_t)vi * 2 + 1];
		}
		area2 = ( x[1] - x[0] ) * ( y[2] - y[0] ) - ( x[2] - x[0] ) * ( y[1] - y[0] );
		area[i] = fabs( area2 ) * 0.5;
		if ( !( area[i] > 0.0 ) || !isfinite( area[i] ) )
			goto fail;
		orient = area2 > 0.0 ? 1.0 : -1.0;
		for ( j = 0; j < 3; ++j )
		{
			int jn = ( j + 1 ) % 3;
			double ex = x[jn] - x[j];
			double ey = y[jn] - y[j];
			TESSindex nb = elem[3 + j];
			double r;
			if ( nb == TESS_UNDEF )
			{
				rate[(size_t)i * 3 + j] = 0.0; /* wall or hole: zero flux */
				continue;
			}
			if ( nb < 0 || nb >= nelems || nb == i )
				goto fail;
			/* Unit outward normal of edge j is orient*(ey,-ex)/|e|; the
			** edge length cancels against the normal's denominator. */
			r = orient * ( vx * ey - vy * ex );
			if ( blocked )
			{
				const TESSindex* nelem = &elems[(size_t)nb * TESS_ADV_STRIDE];
				int k, found = 0;
				for ( k = 0; k < 3; ++k )
				{
					if ( nelem[3 + k] == i )
					{
						found = 1;
						if ( blocked[(size_t)nb * 3 + k] )
							r = 0.0;
					}
				}
				if ( !found )
					goto fail; /* adjacency not reciprocated */
				if ( blocked[(size_t)i * 3 + j] )
					r = 0.0;
			}
			rate[(size_t)i * 3 + j] = r;
			if ( r > 0.0 )
				outflow += r;
		}
		{
			double ratio = outflow / area[i];
			if ( ratio > maxRatio )
				maxRatio = ratio;
		}
	}

	/* Zero duration: copy straight through, no sub-step budget needed. */
	if ( dt == 0.0 )
	{
		memcpy( out, initial, sizeof(double) * (size_t)nelems );
		free( area ); free( rate ); free( cur ); free( delta );
		return 1;
	}

	/* Sub-step budget: max(1, ceil(dt * max(outflow rate / area))). */
	need = dt * maxRatio;
	if ( isnan( need ) || need > (double)maxSteps )
		goto fail;
	steps = need <= 1.0 ? 1u : (unsigned)ceil( need );
	if ( steps < 1u )
		steps = 1u;
	if ( steps > maxSteps )
		goto fail;

	memcpy( cur, initial, sizeof(double) * (size_t)nelems );

	subDt = dt / (double)steps;
	while ( steps-- )
	{
		memset( delta, 0, sizeof(double) * (size_t)nelems );
		for ( i = 0; i < nelems; ++i )
		{
			const TESSindex* elem = &elems[(size_t)i * TESS_ADV_STRIDE];
			for ( j = 0; j < 3; ++j )
			{
				double r = rate[(size_t)i * 3 + j];
				double flow;
				TESSindex nb;
				if ( r <= 0.0 )
					continue; /* downstream or blocked side of the edge */
				nb = elem[3 + j];
				flow = subDt * r * cur[i]; /* upwind (old) concentration */
				delta[i] -= flow;
				delta[nb] += flow;
			}
		}
		for ( i = 0; i < nelems; ++i )
		{
			double c = cur[i] + delta[i] / area[i];
			cur[i] = c > 0.0 ? c : 0.0;
		}
	}

	memcpy( out, cur, sizeof(double) * (size_t)nelems );
	free( area ); free( rate ); free( cur ); free( delta );
	return 1;

fail:
	free( area ); free( rate ); free( cur ); free( delta );
	return 0;
}
