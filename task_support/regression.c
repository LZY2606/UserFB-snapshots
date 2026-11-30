#include "check.h"
#include "tesselator.h"
#include "tessadvection.h"
#include <math.h>
#include <stddef.h>
#include <string.h>

/*
** Regression cases for the concentration-only transport. All meshes are
** produced by the real libtess2 tesselator: a unit square (two triangles)
** and a 4x4 square with a 2x2 shaft hole (eight triangles), both emitted
** as TESS_CONNECTED_POLYGONS.
*/

static TESStesselator *makeSquare( void )
{
	static const TESSreal box[] = { 0, 0, 1, 0, 1, 1, 0, 1 };
	TESStesselator *mesh = tessNewTess( 0 );
	if( !mesh )
		return 0;
	tessAddContour( mesh, 2, box, 2 * sizeof(TESSreal), 4 );
	if( !tessTesselate( mesh, TESS_WINDING_ODD, TESS_CONNECTED_POLYGONS, 3, 2, 0 ) )
	{
		tessDeleteTess( mesh );
		return 0;
	}
	return mesh;
}

static TESStesselator *makeHoledSquare( void )
{
	static const TESSreal outer[] = { 0, 0, 4, 0, 4, 4, 0, 4 };
	static const TESSreal hole[] = { 1, 1, 3, 1, 3, 3, 1, 3 };
	TESStesselator *mesh = tessNewTess( 0 );
	if( !mesh )
		return 0;
	tessAddContour( mesh, 2, outer, 2 * sizeof(TESSreal), 4 );
	tessAddContour( mesh, 2, hole, 2 * sizeof(TESSreal), 4 );
	if( !tessTesselate( mesh, TESS_WINDING_ODD, TESS_CONNECTED_POLYGONS, 3, 2, 0 ) )
	{
		tessDeleteTess( mesh );
		return 0;
	}
	return mesh;
}

static double faceArea( const TESSreal *v, const TESSindex *poly )
{
	double ax = v[2 * poly[0]], ay = v[2 * poly[0] + 1];
	double bx = v[2 * poly[1]], by = v[2 * poly[1] + 1];
	double cx = v[2 * poly[2]], cy = v[2 * poly[2] + 1];
	return fabs( 0.5 * ( ( bx - ax ) * ( cy - ay ) - ( by - ay ) * ( cx - ax ) ) );
}

static double totalMass( const TESSreal *v, const TESSindex *e, int nf, const double *c )
{
	double m = 0.0;
	int f;
	for( f = 0; f < nf; ++f )
		m += c[f] * faceArea( v, &e[6 * f] );
	return m;
}

/* ------------------------------------------------------------------ */
/* transportDirection: flux follows the velocity sign on shared edges */
/* ------------------------------------------------------------------ */

static int directionRight( void )
{
	TESStesselator *mesh = makeSquare();
	const TESSindex *e;
	const TESSreal *v;
	int nf, left, right, f;
	double in[2], out[2] = { 13, 13 };

	TASK_CHECK( mesh );
	nf = tessGetElementCount( mesh );
	e = tessGetElements( mesh );
	v = tessGetVertices( mesh );
	TASK_CHECK( nf == 2 );

	/* Pick the donor by centroid so the case does not depend on face order. */
	left = right = -1;
	for( f = 0; f < nf; ++f )
	{
		double cx = ( v[2 * e[6 * f]] + v[2 * e[6 * f + 1]] + v[2 * e[6 * f + 2]] ) / 3.0;
		if( cx < 0.5 )
			left = f;
		else
			right = f;
	}
	TASK_CHECK( left >= 0 && right >= 0 && left != right );

	in[left] = 1.0;
	in[right] = 0.0;
	/* One CFL step on the unit square moves half of the donor mass. */
	TASK_CHECK( tessAdvect( mesh, in, 0, 1, 0, 0.25, 1, out ) );
	TASK_CHECK( fabs( out[left] - 0.5 ) < 1e-12 );
	TASK_CHECK( fabs( out[right] - 0.5 ) < 1e-12 );
	TASK_CHECK( fabs( totalMass( v, e, nf, out ) - 0.5 ) < 1e-12 );

	/* Two sub-steps over 0.75 give the textbook 1/16 and 15/16 split. */
	TASK_CHECK( tessAdvect( mesh, in, 0, 1, 0, 0.75, 2, out ) );
	TASK_CHECK( fabs( out[left] - 0.0625 ) < 1e-12 );
	TASK_CHECK( fabs( out[right] - 0.9375 ) < 1e-12 );
	tessDeleteTess( mesh );
	return 0;
}

static int directionReversed( void )
{
	TESStesselator *mesh = makeSquare();
	const TESSindex *e;
	const TESSreal *v;
	int nf, left, right, f;
	double in[2], out[2];

	TASK_CHECK( mesh );
	nf = tessGetElementCount( mesh );
	e = tessGetElements( mesh );
	v = tessGetVertices( mesh );
	left = right = -1;
	for( f = 0; f < nf; ++f )
	{
		double cx = ( v[2 * e[6 * f]] + v[2 * e[6 * f + 1]] + v[2 * e[6 * f + 2]] ) / 3.0;
		if( cx < 0.5 )
			left = f;
		else
			right = f;
	}
	TASK_CHECK( left >= 0 && right >= 0 );

	/* Velocity flipped: the right-hand triangle is now the upwind donor. */
	in[left] = 0.0;
	in[right] = 1.0;
	TASK_CHECK( tessAdvect( mesh, in, 0, -1, 0, 0.25, 1, out ) );
	TASK_CHECK( fabs( out[left] - 0.5 ) < 1e-12 );
	TASK_CHECK( fabs( out[right] - 0.5 ) < 1e-12 );

	/* Same donor with the original velocity points into a zero-flux wall. */
	in[left] = 1.0;
	in[right] = 0.0;
	TASK_CHECK( tessAdvect( mesh, in, 0, -1, 0, 0.25, 1, out ) );
	TASK_CHECK( out[left] == 1.0 && out[right] == 0.0 );
	tessDeleteTess( mesh );
	return 0;
}

/* ------------------------------------------------------------------ */
/* transportSealed: holes, blocked edges, dt=0, aliasing and fill      */
/* ------------------------------------------------------------------ */

static int sealedDomainConservation( void )
{
	TESStesselator *mesh = makeHoledSquare();
	const TESSindex *e;
	const TESSreal *v;
	int nf, f, changed = 0;
	double in[64], out[64], before, after;

	TASK_CHECK( mesh );
	nf = tessGetElementCount( mesh );
	e = tessGetElements( mesh );
	v = tessGetVertices( mesh );
	TASK_CHECK( nf == 8 );
	{
		double domainArea = 0.0;
		for( f = 0; f < nf; ++f )
			domainArea += faceArea( v, &e[6 * f] );
		TASK_CHECK( fabs( domainArea - 12.0 ) < 1e-9 );	/* 4x4 minus 2x2 hole */
	}
	for( f = 0; f < nf; ++f )
		in[f] = (double)( f + 1 );

	before = totalMass( v, e, nf, in );
	TASK_CHECK( tessAdvect( mesh, in, 0, 1, 1, 3.0, 100000, out ) );
	after = totalMass( v, e, nf, out );
	TASK_CHECK( fabs( after - before ) < 1e-10 * ( 1.0 + before ) );
	for( f = 0; f < nf; ++f )
	{
		TASK_CHECK( out[f] >= -1e-12 );
		if( out[f] != 1.0 )
			changed = 1;
	}
	TASK_CHECK( changed );	/* transport actually happened, nothing escaped */

	/*
	** With zero-flux boundaries the sealed network settles into a stationary
	** (generally non-uniform) distribution: two long runs must agree, while
	** the total mass and non-negativity still hold.
	*/
	{
		double later[64], drift = 0.0;
		TASK_CHECK( tessAdvect( mesh, in, 0, 1, 1, 100.0, 100000, out ) );
		TASK_CHECK( tessAdvect( mesh, in, 0, 1, 1, 200.0, 100000, later ) );
		TASK_CHECK( fabs( totalMass( v, e, nf, later ) - before ) < 1e-9 * ( 1.0 + before ) );
		for( f = 0; f < nf; ++f )
		{
			TASK_CHECK( later[f] >= -1e-12 );
			{
				double d = fabs( later[f] - out[f] );
				if( d > drift )
					drift = d;
			}
		}
		TASK_CHECK( drift < 1e-8 );
	}
	tessDeleteTess( mesh );
	return 0;
}

static int sealedAllBlocked( void )
{
	TESStesselator *mesh = makeHoledSquare();
	const TESSindex *e;
	int nf, f, k;
	unsigned char blocked[64 * 3];
	double in[64], out[64];

	TASK_CHECK( mesh );
	nf = tessGetElementCount( mesh );
	e = tessGetElements( mesh );
	TASK_CHECK( nf == 8 );
	memset( blocked, 0, sizeof(blocked) );
	for( f = 0; f < nf; ++f )
		for( k = 0; k < 3; ++k )
			if( e[6 * f + 3 + k] != TESS_UNDEF )
				blocked[3 * f + k] = 1;
	for( f = 0; f < nf; ++f )
		in[f] = (double)( f + 1 ) * 0.375;

	TASK_CHECK( tessAdvect( mesh, in, blocked, 2, -3, 2.0, 1, out ) );
	for( f = 0; f < nf; ++f )
		TASK_CHECK( fabs( out[f] - in[f] ) < 1e-12 * ( 1.0 + in[f] ) );
	tessDeleteTess( mesh );
	return 0;
}

/* A flag set only on the neighbour side of an edge must seal it too. */
static int sealedNeighbourSideFlag( void )
{
	TESStesselator *mesh = makeHoledSquare();
	const TESSindex *e;
	const TESSreal *v;
	int nf = 0, f, k, j;
	unsigned char blocked[64 * 3];
	double in[64], out[64], before, after;

	TASK_CHECK( mesh );
	nf = tessGetElementCount( mesh );
	e = tessGetElements( mesh );
	v = tessGetVertices( mesh );
	TASK_CHECK( nf == 8 );
	memset( blocked, 0, sizeof(blocked) );

	/* Seal face 0 entirely, touching only the flags on its neighbours. */
	for( k = 0; k < 3; ++k )
	{
		int nb = e[3 + k];
		if( nb == TESS_UNDEF )
			continue;
		for( j = 0; j < 3; ++j )
		{
			if( e[6 * nb + 3 + j] == 0 )
			{
				blocked[3 * nb + j] = 1;
				break;
			}
		}
	}
	for( f = 0; f < nf; ++f )
		in[f] = 0.0;
	in[0] = 1.0;
	before = totalMass( v, e, nf, in );

	TASK_CHECK( tessAdvect( mesh, in, blocked, 1, 1, 5.0, 100000, out ) );
	TASK_CHECK( fabs( out[0] - 1.0 ) < 1e-12 );
	for( f = 1; f < nf; ++f )
		TASK_CHECK( fabs( out[f] ) < 1e-12 );
	after = totalMass( v, e, nf, out );
	TASK_CHECK( fabs( after - before ) < 1e-12 );
	tessDeleteTess( mesh );
	return 0;
}

static int sealedZeroDurationAndAlias( void )
{
	TESStesselator *mesh = makeHoledSquare();
	int nf, f;
	double in[64], out[64];

	TASK_CHECK( mesh );
	nf = tessGetElementCount( mesh );
	for( f = 0; f < nf; ++f )
	{
		in[f] = 0.5 + 0.25 * f;
		out[f] = -99.0;
	}
	/* dt == 0 copies regardless of velocity or budget. */
	TASK_CHECK( tessAdvect( mesh, in, 0, 7, -7, 0.0, 0, out ) );
	for( f = 0; f < nf; ++f )
		TASK_CHECK( out[f] == in[f] );

	/* in and out may alias. */
	TASK_CHECK( tessAdvect( mesh, in, 0, 1, 0, 0.0, 0, in ) );
	for( f = 0; f < nf; ++f )
		TASK_CHECK( in[f] == 0.5 + 0.25 * f );
	tessDeleteTess( mesh );
	return 0;
}

/*
** End-to-end drawing use: derive the actual per-face fill value (8-bit
** alpha) from the transported concentrations of the holed floor plan.
*/
static int sealedShadingValues( void )
{
	TESStesselator *mesh = makeHoledSquare();
	const TESSindex *e;
	const TESSreal *v;
	int nf, f;
	double in[64], out[64], cmax, shade[64];
	unsigned char alpha[64];

	TASK_CHECK( mesh );
	nf = tessGetElementCount( mesh );
	e = tessGetElements( mesh );
	v = tessGetVertices( mesh );
	for( f = 0; f < nf; ++f )
		in[f] = 0.0;
	in[0] = 2.0;
	TASK_CHECK( tessAdvect( mesh, in, 0, 1, 0, 1.0, 100000, out ) );

	cmax = 0.0;
	for( f = 0; f < nf; ++f )
		if( out[f] > cmax )
			cmax = out[f];
	TASK_CHECK( cmax > 0.0 && cmax <= 2.0 );
	for( f = 0; f < nf; ++f )
	{
		double s = 255.0 * out[f] / cmax;
		if( s < 0.0 )
			s = 0.0;
		if( s > 255.0 )
			s = 255.0;
		shade[f] = s;
		alpha[f] = (unsigned char)( s + 0.5 );
		TASK_CHECK( alpha[f] <= 255 );
	}
	TASK_CHECK( alpha[0] > 0 );	/* the donor region stays visibly inked */
	for( f = 0; f < nf; ++f )
		TASK_CHECK( fabs( shade[f] - alpha[f] ) <= 0.5 );
	TASK_CHECK( fabs( totalMass( v, e, nf, out ) - 2.0 * faceArea( v, &e[0] ) ) < 1e-10 );
	tessDeleteTess( mesh );
	return 0;
}

/* ------------------------------------------------------------------ */
/* transportBudget: CFL sub-step count and long-duration rejection     */
/* ------------------------------------------------------------------ */

static int budgetStepBoundary( void )
{
	TESStesselator *mesh = makeSquare();
	const TESSreal *v;
	const TESSindex *e;
	int nf, left, right, f;
	double in[2], out[2];

	TASK_CHECK( mesh );
	nf = tessGetElementCount( mesh );
	e = tessGetElements( mesh );
	v = tessGetVertices( mesh );
	left = right = -1;
	for( f = 0; f < nf; ++f )
	{
		double cx = ( v[2 * e[6 * f]] + v[2 * e[6 * f + 1]] + v[2 * e[6 * f + 2]] ) / 3.0;
		if( cx < 0.5 )
			left = f;
		else
			right = f;
	}
	in[left] = 1.0;
	in[right] = 0.0;

	/* Rate/area = 2, so dt = 0.5 needs exactly one sub-step. */
	out[0] = out[1] = 12345.0;
	TASK_CHECK( tessAdvect( mesh, in, 0, 1, 0, 0.5, 1, out ) );
	TASK_CHECK( fabs( out[left] ) < 1e-12 && fabs( out[right] - 1.0 ) < 1e-12 );

	/* Anything past the CFL boundary needs two steps and must refuse one. */
	out[0] = out[1] = 12345.0;
	TASK_CHECK( !tessAdvect( mesh, in, 0, 1, 0, 0.5001, 1, out ) );
	TASK_CHECK( out[0] == 12345.0 && out[1] == 12345.0 );	/* out untouched */
	TASK_CHECK( tessAdvect( mesh, in, 0, 1, 0, 0.5001, 2, out ) );
	TASK_CHECK( out[left] >= 0.0 && out[right] >= 0.0 );
	tessDeleteTess( mesh );
	return 0;
}

static int budgetLongRunRefused( void )
{
	TESStesselator *mesh = makeSquare();
	const TESSreal *v;
	const TESSindex *e;
	int nf;
	double in[2], out[2], massBefore, massAfter;

	TASK_CHECK( mesh );
	nf = tessGetElementCount( mesh );
	e = tessGetElements( mesh );
	v = tessGetVertices( mesh );
	in[0] = 1.0;
	in[1] = 0.0;
	massBefore = totalMass( v, e, nf, in );

	/* dt = 50 asks for ceil(50 * 2) = 100 sub-steps. */
	out[0] = out[1] = 777.0;
	TASK_CHECK( !tessAdvect( mesh, in, 0, 1, 0, 50.0, 99, out ) );
	TASK_CHECK( out[0] == 777.0 && out[1] == 777.0 );
	TASK_CHECK( tessAdvect( mesh, in, 0, 1, 0, 50.0, 100, out ) );
	TASK_CHECK( out[0] >= -1e-12 && out[1] >= -1e-12 );
	massAfter = totalMass( v, e, nf, out );
	TASK_CHECK( fabs( massAfter - massBefore ) < 1e-10 * ( 1.0 + massBefore ) );
	tessDeleteTess( mesh );
	return 0;
}

static int budgetZeroFluxIsCheap( void )
{
	TESStesselator *mesh = makeHoledSquare();
	const TESSindex *e;
	int nf, f, k;
	unsigned char blocked[64 * 3];
	double in[64], out[64];

	TASK_CHECK( mesh );
	nf = tessGetElementCount( mesh );
	e = tessGetElements( mesh );
	for( f = 0; f < nf; ++f )
		in[f] = ( f == 2 ) ? 3.0 : 0.5;

	/* Zero velocity: no outflow, one step must cover any duration. */
	TASK_CHECK( tessAdvect( mesh, in, 0, 0, 0, 1000.0, 1, out ) );
	for( f = 0; f < nf; ++f )
		TASK_CHECK( fabs( out[f] - in[f] ) < 1e-12 );

	/* Sealing every shared edge drives the required step count to one too. */
	memset( blocked, 0, sizeof(blocked) );
	for( f = 0; f < nf; ++f )
		for( k = 0; k < 3; ++k )
			if( e[6 * f + 3 + k] != TESS_UNDEF )
				blocked[3 * f + k] = 1;
	TASK_CHECK( tessAdvect( mesh, in, blocked, 9, 9, 1000.0, 1, out ) );
	for( f = 0; f < nf; ++f )
		TASK_CHECK( fabs( out[f] - in[f] ) < 1e-12 );
	tessDeleteTess( mesh );
	return 0;
}

static int budgetInvalidArguments( void )
{
	TESStesselator *mesh = makeSquare();
	int nf, f;
	double in[2], bad[2], out[2];

	TASK_CHECK( mesh );
	nf = tessGetElementCount( mesh );
	TASK_CHECK( nf == 2 );
	in[0] = 1.0;
	in[1] = 0.0;

	out[0] = out[1] = 555.0;
	TASK_CHECK( !tessAdvect( mesh, in, 0, 1, 0, -1.0, 10, out ) );
	TASK_CHECK( !tessAdvect( mesh, in, 0, 1, 0, (double)INFINITY, 10, out ) );
	TASK_CHECK( !tessAdvect( mesh, in, 0, (double)NAN, 0, 1.0, 10, out ) );
	TASK_CHECK( !tessAdvect( mesh, in, 0, 1, 0, 1.0, 0, out ) );
	TASK_CHECK( !tessAdvect( 0, in, 0, 1, 0, 1.0, 10, out ) );
	TASK_CHECK( !tessAdvect( mesh, 0, 0, 1, 0, 1.0, 10, out ) );
	TASK_CHECK( !tessAdvect( mesh, in, 0, 1, 0, 1.0, 10, 0 ) );

	bad[0] = -0.1;
	bad[1] = 0.0;
	TASK_CHECK( !tessAdvect( mesh, bad, 0, 1, 0, 0.25, 10, out ) );
	bad[0] = (double)INFINITY;
	TASK_CHECK( !tessAdvect( mesh, bad, 0, 1, 0, 0.25, 10, out ) );
	TASK_CHECK( out[0] == 555.0 && out[1] == 555.0 );	/* never partially advanced */

	for( f = 0; f < nf; ++f )
		TASK_CHECK( in[f] == ( f == 0 ? 1.0 : 0.0 ) );	/* inputs untouched */
	tessDeleteTess( mesh );
	return 0;
}

const struct task_case task_cases[] = {
	{ "transportDirection", "fluxFollowsVelocity",	directionRight },
	{ "transportDirection", "reversedVelocity",		directionReversed },
	{ "transportSealed", "holedDomainMassBudget",	sealedDomainConservation },
	{ "transportSealed", "allEdgesBlocked",			sealedAllBlocked },
	{ "transportSealed", "neighbourSideFlag",		sealedNeighbourSideFlag },
	{ "transportSealed", "zeroDurationAndAlias",	sealedZeroDurationAndAlias },
	{ "transportSealed", "perFaceShadingValues",	sealedShadingValues },
	{ "transportBudget", "cflStepBoundary",			budgetStepBoundary },
	{ "transportBudget", "longDurationRefused",		budgetLongRunRefused },
	{ "transportBudget", "zeroFluxOneStep",			budgetZeroFluxIsCheap },
	{ "transportBudget", "invalidArgumentsRejected",budgetInvalidArguments },
};
const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
