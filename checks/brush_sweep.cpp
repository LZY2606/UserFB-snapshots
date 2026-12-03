/*
Regression checks for the TinyBVH scene brush query (BrushSweep).

Registers the normal / boundary / compatibility case groups expected by
task_review/driver.c. This translation unit only uses the public declarations
from tiny_bvh_brush.h; the TinyBVH library implementation is instantiated in
tiny_bvh_brush.cpp, so TINYBVH_IMPLEMENTATION is deliberately not defined here.
*/

#include "tiny_bvh_brush.h"
#include "task_review/check.h"

#include <cmath>
#include <cstdio>
#include <cstdint>
#include <limits>

using namespace tinybvh;

namespace
{

constexpr double TOL = 2e-5; // absolute tolerance for t and contact points at unit scale

bool approx( const double a, const double b, const double tol = TOL )
{
	return std::fabs( a - b ) <= tol;
}

bool vecApprox( const bvhvec3& v, const double x, const double y, const double z, const double tol = TOL )
{
	return approx( v.x, x, tol ) && approx( v.y, y, tol ) && approx( v.z, z, tol );
}

BVH makeBvh( const bvhvec4* verts, const uint32_t triCount )
{
	BVH bvh;
	bvh.Build( verts, triCount );
	return bvh;
}

// Substitute the reported contact back into the query: the barycentrics must
// reconstruct the contact point on the actual world triangle, the world
// distance from the center at hit.t to the contact must equal the radius
// (unless the sphere started in overlap), and the normal must be a unit vector
// pointing from the surface to the center.
bool consistentHit( const BrushHit& h, const bvhvec3& p0, const bvhvec3& p1, const float r,
	const bvhvec3& A, const bvhvec3& B, const bvhvec3& C )
{
	const double qx = A.x + h.u * ( B.x - A.x ) + h.v * ( C.x - A.x );
	const double qy = A.y + h.u * ( B.y - A.y ) + h.v * ( C.y - A.y );
	const double qz = A.z + h.u * ( B.z - A.z ) + h.v * ( C.z - A.z );
	if (!approx( qx, h.point.x ) || !approx( qy, h.point.y ) || !approx( qz, h.point.z )) return false;
	const double cx = p0.x + ( p1.x - p0.x ) * h.t;
	const double cy = p0.y + ( p1.y - p0.y ) * h.t;
	const double cz = p0.z + ( p1.z - p0.z ) * h.t;
	const double dx = cx - h.point.x, dy = cy - h.point.y, dz = cz - h.point.z;
	const double dist = std::sqrt( dx * dx + dy * dy + dz * dz );
	if (!h.overlap && !approx( dist, r )) return false;
	if (h.normalValid)
	{
		const double nl = std::sqrt( (double)h.normal.x * h.normal.x + (double)h.normal.y * h.normal.y + (double)h.normal.z * h.normal.z );
		if (!approx( nl, 1.0, 1e-4 )) return false;
		if (dist > 0.0 && ( h.normal.x * dx + h.normal.y * dy + h.normal.z * dz ) <= 0.0) return false;
	}
	return true;
}

// ---------------------------------------------------------------- normal ---

// A triangle the brush center line misses entirely, while the sphere rim still
// touches an edge: the motivating decal-brush scenario.
int case_edge_contact_center_line_misses()
{
	const bvhvec4 tri[] = { bvhvec4( 0, 0, 0, 0 ), bvhvec4( 4, 0, 0, 0 ), bvhvec4( 0, 4, 0, 0 ) };
	BVH scene = makeBvh( tri, 1 );
	const bvhvec3 p0( 2.2f, 2.2f, -2.0f ), p1( 2.2f, 2.2f, 2.0f );
	const float r = 0.5f;
	// the center line really misses the triangle...
	Ray centerRay( p0, bvhvec3( 0, 0, 1 ) );
	scene.Intersect( centerRay );
	TASK_CHECK( centerRay.hit.t == BVH_FAR );
	// ...and discrete sphere queries at the path ends see nothing either
	TASK_CHECK( !scene.IntersectSphere( p0, r ) );
	TASK_CHECK( !scene.IntersectSphere( p1, r ) );
	// but the continuous sweep catches the rim contact on edge B-C
	BrushHit hit;
	TASK_CHECK( BrushSweep( scene, p0, p1, r, hit ) == BrushStatus::Hit );
	const double dz = std::sqrt( 0.25 - 0.08 ); // sqrt(r^2 - (0.2^2+0.2^2))
	const double expectT = (2.0 - dz) / 4.0;
	TASK_CHECK( approx( hit.t, expectT ) );
	TASK_CHECK( vecApprox( hit.point, 2.0, 2.0, 0.0 ) );
	TASK_CHECK( approx( hit.u, 0.5 ) && approx( hit.v, 0.5 ) );
	TASK_CHECK( hit.normalValid && !hit.overlap );
	TASK_CHECK( vecApprox( hit.normal, 0.4, 0.4, -dz / 0.5 ) );
	TASK_CHECK( hit.prim == 0 && hit.inst == 0 );
	TASK_CHECK( consistentHit( hit, p0, p1, r, bvhvec3( 0, 0, 0 ), bvhvec3( 4, 0, 0 ), bvhvec3( 0, 4, 0 ) ) );
	// discrete sphere queries around the reported contact center agree
	const bvhvec3 justBefore( 2.2f, 2.2f, (float)( -2.0 + 4.0 * ( expectT - 0.01 ) ) );
	const bvhvec3 justAfter( 2.2f, 2.2f, (float)( -2.0 + 4.0 * ( expectT + 0.01 ) ) );
	TASK_CHECK( !scene.IntersectSphere( justBefore, r ) );
	TASK_CHECK( scene.IntersectSphere( justAfter, r ) );
	return 0;
}

// Independently solvable face, edge and vertex contacts.
int case_face_edge_vertex_contact()
{
	// face interior
	{
		const bvhvec4 tri[] = { bvhvec4( -2, -2, 0, 0 ), bvhvec4( 4, -2, 0, 0 ), bvhvec4( -2, 4, 0, 0 ) };
		BVH scene = makeBvh( tri, 1 );
		const bvhvec3 p0( 0, 0, -3 ), p1( 0, 0, 3 );
		BrushHit hit;
		TASK_CHECK( BrushSweep( scene, p0, p1, 0.5f, hit ) == BrushStatus::Hit );
		TASK_CHECK( approx( hit.t, 2.5 / 6.0 ) );
		TASK_CHECK( vecApprox( hit.point, 0.0, 0.0, 0.0 ) );
		TASK_CHECK( approx( hit.u, 1.0 / 3.0 ) && approx( hit.v, 1.0 / 3.0 ) );
		TASK_CHECK( hit.normalValid && vecApprox( hit.normal, 0.0, 0.0, -1.0 ) );
		TASK_CHECK( consistentHit( hit, p0, p1, 0.5f, bvhvec3( -2, -2, 0 ), bvhvec3( 4, -2, 0 ), bvhvec3( -2, 4, 0 ) ) );
	}
	// edge: the projection of the path falls outside the triangle, so the face
	// test must not fire; the edge quadratic decides.
	{
		const bvhvec4 tri[] = { bvhvec4( 0, 0, 0, 0 ), bvhvec4( 2, 0, 0, 0 ), bvhvec4( 0, 2, 0, 0 ) };
		BVH scene = makeBvh( tri, 1 );
		const bvhvec3 p0( 1, -0.3f, -2 ), p1( 1, -0.3f, 2 );
		BrushHit hit;
		TASK_CHECK( BrushSweep( scene, p0, p1, 0.5f, hit ) == BrushStatus::Hit );
		TASK_CHECK( approx( hit.t, 0.4 ) ); // dz = sqrt(0.25 - 0.09) = 0.4
		TASK_CHECK( vecApprox( hit.point, 1.0, 0.0, 0.0 ) );
		TASK_CHECK( approx( hit.u, 0.5 ) && approx( hit.v, 0.0 ) );
		TASK_CHECK( hit.normalValid && vecApprox( hit.normal, 0.0, -0.6, -0.8 ) );
		TASK_CHECK( consistentHit( hit, p0, p1, 0.5f, bvhvec3( 0, 0, 0 ), bvhvec3( 2, 0, 0 ), bvhvec3( 0, 2, 0 ) ) );
	}
	// vertex
	{
		const bvhvec4 tri[] = { bvhvec4( 0, 0, 0, 0 ), bvhvec4( 2, 0, 0, 0 ), bvhvec4( 0, 2, 0, 0 ) };
		BVH scene = makeBvh( tri, 1 );
		const bvhvec3 p0( -0.3f, -0.4f, -2 ), p1( -0.3f, -0.4f, 2 );
		BrushHit hit;
		TASK_CHECK( BrushSweep( scene, p0, p1, 0.6f, hit ) == BrushStatus::Hit );
		const double dz = std::sqrt( 0.36 - 0.25 ); // sqrt(r^2 - (0.3^2+0.4^2))
		TASK_CHECK( approx( hit.t, ( 2.0 - dz ) / 4.0 ) );
		TASK_CHECK( vecApprox( hit.point, 0.0, 0.0, 0.0 ) );
		TASK_CHECK( approx( hit.u, 0.0 ) && approx( hit.v, 0.0 ) );
		TASK_CHECK( hit.normalValid && vecApprox( hit.normal, -0.5, -2.0 / 3.0, -dz / 0.6 ) );
		TASK_CHECK( consistentHit( hit, p0, p1, 0.6f, bvhvec3( 0, 0, 0 ), bvhvec3( 2, 0, 0 ), bvhvec3( 0, 2, 0 ) ) );
	}
	return 0;
}

// The parameter axis is normalized: t is not an arc length.
int case_non_unit_parameter_axis()
{
	const bvhvec4 tri[] = { bvhvec4( -3, -3, 0, 0 ), bvhvec4( 3, -3, 0, 0 ), bvhvec4( 0, 3, 0, 0 ) };
	BVH scene = makeBvh( tri, 1 );
	BrushHit hit;
	// segment of length 20: contact at z = -1 maps to t = 9/20
	TASK_CHECK( BrushSweep( scene, bvhvec3( 0, 0, -10 ), bvhvec3( 0, 0, 10 ), 1.0f, hit ) == BrushStatus::Hit );
	TASK_CHECK( approx( hit.t, 0.45 ) );
	TASK_CHECK( vecApprox( hit.point, 0.0, 0.0, 0.0 ) );
	TASK_CHECK( approx( hit.u, 0.25 ) && approx( hit.v, 0.5 ) );
	// segment of length 10 ending at the plane: same contact at t = 9/10
	TASK_CHECK( BrushSweep( scene, bvhvec3( 0, 0, -10 ), bvhvec3( 0, 0, 0 ), 1.0f, hit ) == BrushStatus::Hit );
	TASK_CHECK( approx( hit.t, 0.9 ) );
	TASK_CHECK( vecApprox( hit.point, 0.0, 0.0, 0.0 ) );
	return 0;
}

// Triangles can be contacted from either face.
int case_backface_contact()
{
	const bvhvec4 tri[] = { bvhvec4( -2, -2, 0, 0 ), bvhvec4( 4, -2, 0, 0 ), bvhvec4( -2, 4, 0, 0 ) };
	BVH scene = makeBvh( tri, 1 );
	const bvhvec3 p0( 0, 0, 3 ), p1( 0, 0, -3 ); // approach from +z
	BrushHit hit;
	TASK_CHECK( BrushSweep( scene, p0, p1, 0.5f, hit ) == BrushStatus::Hit );
	TASK_CHECK( approx( hit.t, 2.5 / 6.0 ) );
	TASK_CHECK( vecApprox( hit.point, 0.0, 0.0, 0.0 ) );
	TASK_CHECK( hit.normalValid && vecApprox( hit.normal, 0.0, 0.0, 1.0 ) );
	TASK_CHECK( consistentHit( hit, p0, p1, 0.5f, bvhvec3( -2, -2, 0 ), bvhvec3( 4, -2, 0 ), bvhvec3( -2, 4, 0 ) ) );
	return 0;
}

// Simultaneous contacts: analytically identical t, resolved by instance index,
// then by input triangle index. Geometry is not nudged to fake the ordering.
int case_simultaneous_contacts_tie_break()
{
	const bvhvec3 p0( 0, 0, -3 ), p1( 0, 0, 3 );
	// two triangles in one BLAS, both touched at the same parameter
	{
		const bvhvec4 tris[] = {
			bvhvec4( -2, -1, 0, 0 ), bvhvec4( 2, -1, 0, 0 ), bvhvec4( 0, 2, 0, 0 ),
			bvhvec4( -2, 1, 0, 0 ), bvhvec4( 2, 1, 0, 0 ), bvhvec4( 0, -2, 0, 0 ) };
		BVH scene = makeBvh( tris, 2 );
		BrushHit hit;
		TASK_CHECK( BrushSweep( scene, p0, p1, 0.5f, hit ) == BrushStatus::Hit );
		TASK_CHECK( approx( hit.t, 2.5 / 6.0 ) );
		TASK_CHECK( vecApprox( hit.point, 0.0, 0.0, 0.0 ) );
		TASK_CHECK( hit.prim == 0 && hit.inst == 0 );
	}
	// two identical instances of a shared mesh: identical contact, inst 0 wins
	{
		const bvhvec4 tri[] = { bvhvec4( -2, -1, 0, 0 ), bvhvec4( 2, -1, 0, 0 ), bvhvec4( 0, 2, 0, 0 ) };
		BVH blas = makeBvh( tri, 1 );
		BLASInstance instances[2];
		instances[0].blasIdx = 0, instances[1].blasIdx = 0; // identity transforms
		BVH* blasses[1] = { &blas };
		BVH tlas;
		tlas.Build( instances, 2, blasses, 1 );
		BrushHit hit;
		TASK_CHECK( BrushSweep( tlas, p0, p1, 0.5f, hit ) == BrushStatus::Hit );
		TASK_CHECK( approx( hit.t, 2.5 / 6.0 ) );
		TASK_CHECK( hit.inst == 0 && hit.prim == 0 );
		TASK_CHECK( vecApprox( hit.point, 0.0, 0.0, 0.0 ) );
	}
	return 0;
}

// -------------------------------------------------------------- boundary ---

// from == to: the stationary sphere is queried once.
int case_stationary_sphere()
{
	const bvhvec4 tri[] = { bvhvec4( -2, -2, 0, 0 ), bvhvec4( 4, -2, 0, 0 ), bvhvec4( -2, 4, 0, 0 ) };
	BVH scene = makeBvh( tri, 1 );
	BrushHit hit;
	// strictly overlapping the plane
	TASK_CHECK( BrushSweep( scene, bvhvec3( 0, 0, 0.3f ), bvhvec3( 0, 0, 0.3f ), 0.5f, hit ) == BrushStatus::Hit );
	TASK_CHECK( approx( hit.t, 0.0 ) && hit.overlap );
	TASK_CHECK( vecApprox( hit.point, 0.0, 0.0, 0.0 ) );
	TASK_CHECK( hit.normalValid && vecApprox( hit.normal, 0.0, 0.0, 1.0 ) );
	// exactly touching: contact, but not a strict overlap
	TASK_CHECK( BrushSweep( scene, bvhvec3( 0, 0, 0.5f ), bvhvec3( 0, 0, 0.5f ), 0.5f, hit ) == BrushStatus::Hit );
	TASK_CHECK( approx( hit.t, 0.0 ) && !hit.overlap );
	// out of reach: a valid miss
	TASK_CHECK( BrushSweep( scene, bvhvec3( 0, 0, 0.7f ), bvhvec3( 0, 0, 0.7f ), 0.5f, hit ) == BrushStatus::Miss );
	return 0;
}

// Contact already at t = 0: distinguish a mere touch from a strict overlap,
// and flag the missing normal direction when the center lies on the surface.
int case_start_contact_states()
{
	const bvhvec4 tri[] = { bvhvec4( -2, -2, 0, 0 ), bvhvec4( 4, -2, 0, 0 ), bvhvec4( -2, 4, 0, 0 ) };
	BVH scene = makeBvh( tri, 1 );
	BrushHit hit;
	// touching at the start
	TASK_CHECK( BrushSweep( scene, bvhvec3( 0, 0, 0.5f ), bvhvec3( 0, 0, 3 ), 0.5f, hit ) == BrushStatus::Hit );
	TASK_CHECK( approx( hit.t, 0.0 ) && !hit.overlap && hit.normalValid );
	TASK_CHECK( vecApprox( hit.normal, 0.0, 0.0, 1.0 ) );
	// strictly overlapping at the start
	TASK_CHECK( BrushSweep( scene, bvhvec3( 0, 0, 0.2f ), bvhvec3( 0, 0, 3 ), 0.5f, hit ) == BrushStatus::Hit );
	TASK_CHECK( approx( hit.t, 0.0 ) && hit.overlap && hit.normalValid );
	// center exactly on the surface: no valid normal direction
	TASK_CHECK( BrushSweep( scene, bvhvec3( 0.25f, 0.25f, 0 ), bvhvec3( 0.25f, 0.25f, 1 ), 0.5f, hit ) == BrushStatus::Hit );
	TASK_CHECK( approx( hit.t, 0.0 ) && hit.overlap && !hit.normalValid );
	TASK_CHECK( vecApprox( hit.point, 0.25, 0.25, 0.0 ) );
	TASK_CHECK( approx( hit.u, 0.375 ) && approx( hit.v, 0.375 ) );
	return 0;
}

// Invalid parameters and valid misses are distinct statuses; both preserve the
// output record.
int case_invalid_and_miss_preserve_output()
{
	const bvhvec4 tri[] = { bvhvec4( -2, -2, 0, 0 ), bvhvec4( 4, -2, 0, 0 ), bvhvec4( -2, 4, 0, 0 ) };
	BVH scene = makeBvh( tri, 1 );
	const float nan = std::numeric_limits<float>::quiet_NaN();
	const float inf = std::numeric_limits<float>::infinity();
	BrushHit hit;
	hit.t = -7.0f, hit.u = 3.5f, hit.v = -2.5f, hit.prim = 12345, hit.inst = 67;
	hit.point = bvhvec3( 9, 8, 7 ), hit.normal = bvhvec3( 1, 2, 3 );
	hit.overlap = true, hit.normalValid = true;
	const auto preserved = [&]()
	{
		return hit.t == -7.0f && hit.u == 3.5f && hit.v == -2.5f && hit.prim == 12345 && hit.inst == 67
			&& hit.point.x == 9 && hit.point.y == 8 && hit.point.z == 7
			&& hit.normal.x == 1 && hit.normal.y == 2 && hit.normal.z == 3
			&& hit.overlap && hit.normalValid;
	};
	TASK_CHECK( BrushSweep( scene, bvhvec3( 0, 0, -1 ), bvhvec3( 0, 0, 1 ), 0.0f, hit ) == BrushStatus::Invalid );
	TASK_CHECK( preserved() );
	TASK_CHECK( BrushSweep( scene, bvhvec3( 0, 0, -1 ), bvhvec3( 0, 0, 1 ), -2.0f, hit ) == BrushStatus::Invalid );
	TASK_CHECK( preserved() );
	TASK_CHECK( BrushSweep( scene, bvhvec3( 0, 0, -1 ), bvhvec3( 0, 0, 1 ), nan, hit ) == BrushStatus::Invalid );
	TASK_CHECK( preserved() );
	TASK_CHECK( BrushSweep( scene, bvhvec3( nan, 0, -1 ), bvhvec3( 0, 0, 1 ), 0.5f, hit ) == BrushStatus::Invalid );
	TASK_CHECK( preserved() );
	TASK_CHECK( BrushSweep( scene, bvhvec3( 0, 0, -1 ), bvhvec3( 0, inf, 1 ), 0.5f, hit ) == BrushStatus::Invalid );
	TASK_CHECK( preserved() );
	// an unbuilt BVH is invalid input as well
	BVH empty;
	TASK_CHECK( BrushSweep( empty, bvhvec3( 0, 0, -1 ), bvhvec3( 0, 0, 1 ), 0.5f, hit ) == BrushStatus::Invalid );
	TASK_CHECK( preserved() );
	// a valid query that simply hits nothing reports Miss and also preserves output
	TASK_CHECK( BrushSweep( scene, bvhvec3( 0, 0, 2 ), bvhvec3( 0, 0, 4 ), 0.5f, hit ) == BrushStatus::Miss );
	TASK_CHECK( preserved() );
	return 0;
}

// ---------------------------------------------------------- compatibility ---

// The pre-existing queries on the same scene keep working unchanged.
int case_existing_queries_still_work()
{
	const bvhvec4 tri[] = { bvhvec4( 0, 0, 3, 0 ), bvhvec4( 1, 0, 3, 0 ), bvhvec4( 0, 1, 3, 0 ) };
	BVH scene = makeBvh( tri, 1 );
	TASK_CHECK( !scene.IntersectSphere( bvhvec3( 1.2f, 0.0f, 0.0f ), 0.3f ) );
	TASK_CHECK( scene.IntersectSphere( bvhvec3( 1.2f, 0.0f, 3.0f ), 0.3f ) );
	TASK_CHECK( !scene.IntersectSphere( bvhvec3( 1.2f, 0.0f, 6.0f ), 0.3f ) );
	Ray centerLine( bvhvec3( 1.2f, 0.0f, 0.0f ), bvhvec3( 0, 0, 1 ) );
	centerLine.hit.t = 6.0f;
	scene.Intersect( centerLine );
	TASK_CHECK( centerLine.hit.t == 6.0f ); // center line misses
	Ray through( bvhvec3( 0.1f, 0.1f, 0.0f ), bvhvec3( 0, 0, 1 ) );
	scene.Intersect( through );
	TASK_CHECK( through.hit.t == 3.0f );
	TASK_CHECK( scene.IsOccluded( Ray( bvhvec3( 0.1f, 0.1f, 0.0f ), bvhvec3( 0, 0, 1 ) ) ) );
	// and the brush query works on the same scene: rim contact off the center line
	BrushHit hit;
	TASK_CHECK( BrushSweep( scene, bvhvec3( 1.2f, 0.0f, 0.0f ), bvhvec3( 1.2f, 0.0f, 6.0f ), 0.3f, hit ) == BrushStatus::Hit );
	TASK_CHECK( approx( hit.t, ( 3.0 - std::sqrt( 0.09 - 0.04 ) ) / 6.0 ) );
	TASK_CHECK( vecApprox( hit.point, 1.0, 0.0, 3.0 ) );
	TASK_CHECK( consistentHit( hit, bvhvec3( 1.2f, 0.0f, 0.0f ), bvhvec3( 1.2f, 0.0f, 6.0f ), 0.3f,
		bvhvec3( 0, 0, 3 ), bvhvec3( 1, 0, 3 ), bvhvec3( 0, 1, 3 ) ) );
	return 0;
}

// One shared mesh under a non-uniformly scaled and a mirrored instance. The
// world sphere must not be treated as a same-radius sphere in instance space.
int case_instanced_nonuniform_mirrored()
{
	const bvhvec4 tri[] = { bvhvec4( 0, 0, 0, 0 ), bvhvec4( 1, 0, 0, 0 ), bvhvec4( 0, 1, 0, 0 ) };
	BVH blas = makeBvh( tri, 1 );
	BLASInstance instances[2];
	instances[0].blasIdx = 0; // scale(2, 0.5, 1)
	instances[0].transform[0] = 2.0f, instances[0].transform[5] = 0.5f;
	instances[1].blasIdx = 0; // mirror x, scale y by 2, translate x by 5
	instances[1].transform[0] = -1.0f, instances[1].transform[3] = 5.0f, instances[1].transform[5] = 2.0f;
	BVH* blasses[1] = { &blas };
	BVH tlas;
	tlas.Build( instances, 2, blasses, 1 );
	// world triangles: inst0 (0,0,0)-(2,0,0)-(0,0.5,0), inst1 (5,0,0)-(4,0,0)-(5,2,0)
	const bvhvec3 w0a( 0, 0, 0 ), w0b( 2, 0, 0 ), w0c( 0, 0.5f, 0 );
	const bvhvec3 w1a( 5, 0, 0 ), w1b( 4, 0, 0 ), w1c( 5, 2, 0 );
	BrushHit hit;
	// face contact on the non-uniformly scaled instance
	TASK_CHECK( BrushSweep( tlas, bvhvec3( 1, 0.1f, -2 ), bvhvec3( 1, 0.1f, 2 ), 0.4f, hit ) == BrushStatus::Hit );
	TASK_CHECK( approx( hit.t, 0.4 ) );
	TASK_CHECK( hit.inst == 0 && hit.prim == 0 );
	TASK_CHECK( vecApprox( hit.point, 1.0, 0.1, 0.0 ) );
	TASK_CHECK( approx( hit.u, 0.5 ) && approx( hit.v, 0.2 ) );
	TASK_CHECK( hit.normalValid && vecApprox( hit.normal, 0.0, 0.0, -1.0 ) );
	TASK_CHECK( consistentHit( hit, bvhvec3( 1, 0.1f, -2 ), bvhvec3( 1, 0.1f, 2 ), 0.4f, w0a, w0b, w0c ) );
	// face contact on the mirrored instance
	TASK_CHECK( BrushSweep( tlas, bvhvec3( 4.5f, 0.5f, -2 ), bvhvec3( 4.5f, 0.5f, 2 ), 0.4f, hit ) == BrushStatus::Hit );
	TASK_CHECK( approx( hit.t, 0.4 ) );
	TASK_CHECK( hit.inst == 1 && hit.prim == 0 );
	TASK_CHECK( vecApprox( hit.point, 4.5, 0.5, 0.0 ) );
	TASK_CHECK( approx( hit.u, 0.5 ) && approx( hit.v, 0.25 ) );
	TASK_CHECK( consistentHit( hit, bvhvec3( 4.5f, 0.5f, -2 ), bvhvec3( 4.5f, 0.5f, 2 ), 0.4f, w1a, w1b, w1c ) );
	// edge contact under non-uniform scale: in instance space the path is 0.6
	// away from the edge, so a same-radius instance-space sphere would miss;
	// the world-space sweep must still report the contact.
	const double dz = std::sqrt( 0.16 - 0.09 );
	TASK_CHECK( BrushSweep( tlas, bvhvec3( 1, -0.3f, -2 ), bvhvec3( 1, -0.3f, 2 ), 0.4f, hit ) == BrushStatus::Hit );
	TASK_CHECK( approx( hit.t, ( 2.0 - dz ) / 4.0 ) );
	TASK_CHECK( hit.inst == 0 && hit.prim == 0 );
	TASK_CHECK( vecApprox( hit.point, 1.0, 0.0, 0.0 ) );
	TASK_CHECK( approx( hit.u, 0.5 ) && approx( hit.v, 0.0 ) );
	TASK_CHECK( vecApprox( hit.normal, 0.0, -0.75, -dz / 0.4 ) );
	TASK_CHECK( consistentHit( hit, bvhvec3( 1, -0.3f, -2 ), bvhvec3( 1, -0.3f, 2 ), 0.4f, w0a, w0b, w0c ) );
	// a regular ray query over the same TLAS still agrees with the brush
	Ray ray( bvhvec3( 1, 0.1f, -2 ), bvhvec3( 0, 0, 1 ) );
	tlas.Intersect( ray );
	TASK_CHECK( ray.hit.t == 2.0f && ray.hit.prim == 0 && ray.hit.inst == 0 );
	return 0;
}

// Indexed meshes: the reported triangle index is the input triangle index.
int case_indexed_geometry()
{
	const bvhvec4 verts[] = {
		bvhvec4( 0, 0, 0, 0 ), bvhvec4( 2, 0, 0, 0 ),
		bvhvec4( 0, 2, 0, 0 ), bvhvec4( 2, 2, 0, 0 ) };
	const uint32_t indices[] = { 0, 1, 2, 1, 3, 2 };
	BVH scene;
	scene.Build( verts, indices, 2 );
	BrushHit hit;
	// first triangle of the quad
	TASK_CHECK( BrushSweep( scene, bvhvec3( 0.5f, 0.5f, -2 ), bvhvec3( 0.5f, 0.5f, 2 ), 0.5f, hit ) == BrushStatus::Hit );
	TASK_CHECK( approx( hit.t, 0.375 ) && hit.prim == 0 );
	TASK_CHECK( vecApprox( hit.point, 0.5, 0.5, 0.0 ) );
	TASK_CHECK( approx( hit.u, 0.25 ) && approx( hit.v, 0.25 ) );
	// second triangle of the quad
	TASK_CHECK( BrushSweep( scene, bvhvec3( 1.5f, 1.5f, -2 ), bvhvec3( 1.5f, 1.5f, 2 ), 0.5f, hit ) == BrushStatus::Hit );
	TASK_CHECK( approx( hit.t, 0.375 ) && hit.prim == 1 );
	TASK_CHECK( vecApprox( hit.point, 1.5, 1.5, 0.0 ) );
	TASK_CHECK( approx( hit.u, 0.5 ) && approx( hit.v, 0.25 ) );
	TASK_CHECK( consistentHit( hit, bvhvec3( 1.5f, 1.5f, -2 ), bvhvec3( 1.5f, 1.5f, 2 ), 0.5f,
		bvhvec3( 2, 0, 0 ), bvhvec3( 2, 2, 0 ), bvhvec3( 0, 2, 0 ) ) );
	return 0;
}

// Write the brushed scene mesh with the brush mark colored by hit instance.
int case_brush_marks_mesh()
{
	const bvhvec4 tri[] = { bvhvec4( 0, 0, 0, 0 ), bvhvec4( 1, 0, 0, 0 ), bvhvec4( 0, 1, 0, 0 ) };
	BVH blas = makeBvh( tri, 1 );
	BLASInstance instances[2];
	instances[0].blasIdx = 0;
	instances[0].transform[0] = 2.0f, instances[0].transform[5] = 0.5f;
	instances[1].blasIdx = 0;
	instances[1].transform[0] = -1.0f, instances[1].transform[3] = 5.0f, instances[1].transform[5] = 2.0f;
	BVH* blasses[1] = { &blas };
	BVH tlas;
	tlas.Build( instances, 2, blasses, 1 );
	BrushHit hit;
	TASK_CHECK( BrushSweep( tlas, bvhvec3( 1, 0.1f, -2 ), bvhvec3( 1, 0.1f, 2 ), 0.4f, hit ) == BrushStatus::Hit );
	TASK_CHECK( hit.inst == 0 && hit.prim == 0 );
	// world-space triangles of both instances of the shared mesh
	const float world[6][3] = {
		{ 0, 0, 0 }, { 2, 0, 0 }, { 0, 0.5f, 0 },	// instance 0
		{ 5, 0, 0 }, { 4, 0, 0 }, { 5, 2, 0 } };	// instance 1
	FILE* f = std::fopen( "checks/brush_marks.ply", "w" );
	TASK_CHECK( f != 0 );
	int written = std::fprintf( f,
		"ply\nformat ascii 1.0\n"
		"comment brush sweep mark, colored by hit instance\n"
		"element vertex 6\n"
		"property float x\nproperty float y\nproperty float z\n"
		"element face 2\n"
		"property list uchar int vertex_indices\n"
		"property uchar red\nproperty uchar green\nproperty uchar blue\n"
		"end_header\n" );
	for (int i = 0; i < 6; i++)
		written += std::fprintf( f, "%g %g %g\n", world[i][0], world[i][1], world[i][2] );
	for (int i = 0; i < 2; i++)
	{
		// the brushed triangle shows which instance was hit
		const int r = (int)hit.inst == i ? 255 : 150;
		const int g = (int)hit.inst == i ? 40 : 150;
		const int b = (int)hit.inst == i ? 40 : 150;
		written += std::fprintf( f, "3 %d %d %d %d %d %d\n", i * 3, i * 3 + 1, i * 3 + 2, r, g, b );
	}
	TASK_CHECK( written > 0 );
	TASK_CHECK( std::fclose( f ) == 0 );
	return 0;
}

} // namespace

const struct task_case task_cases[] = {
	{ "normal", "edge_contact_center_line_misses", case_edge_contact_center_line_misses },
	{ "normal", "face_edge_vertex_contact", case_face_edge_vertex_contact },
	{ "normal", "non_unit_parameter_axis", case_non_unit_parameter_axis },
	{ "normal", "backface_contact", case_backface_contact },
	{ "normal", "simultaneous_contacts_tie_break", case_simultaneous_contacts_tie_break },
	{ "boundary", "stationary_sphere", case_stationary_sphere },
	{ "boundary", "start_contact_states", case_start_contact_states },
	{ "boundary", "invalid_and_miss_preserve_output", case_invalid_and_miss_preserve_output },
	{ "compatibility", "existing_queries_still_work", case_existing_queries_still_work },
	{ "compatibility", "instanced_nonuniform_mirrored", case_instanced_nonuniform_mirrored },
	{ "compatibility", "indexed_geometry", case_indexed_geometry },
	{ "compatibility", "brush_marks_mesh", case_brush_marks_mesh },
};
const size_t task_case_count = sizeof( task_cases ) / sizeof( task_cases[0] );
