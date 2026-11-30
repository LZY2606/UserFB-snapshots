// Regression tests for the TinyBVH scene brush sweep (tiny_bvh_brush.h).
//
// This translation unit never defines TINYBVH_IMPLEMENTATION: it only consumes
// the declarations. The library implementation is instantiated once, in
// tiny_bvh_brush.cpp. The task_review driver supplies main() and task_check().

#include "tiny_bvh_brush.h"
#include "task_review/check.h"

#include <cmath>
#include <cstddef>
#include <vector>

using namespace tinybvh;
using namespace tinybvh::brush;

namespace {

constexpr float EPS = 2e-5f;

bool Near( float a, float b ) { return fabsf( a - b ) <= EPS; }
bool Near3( const bvhvec3& a, const bvhvec3& b )
{
	return Near( a.x, b.x ) && Near( a.y, b.y ) && Near( a.z, b.z );
}

// Builds a standard CPU BVH over a triangle soup: three bvhvec4 vertices per
// triangle, in input order.
BVH MakeBVH( const std::vector<bvhvec4>& tris )
{
	BVH bvh;
	bvh.Build( tris.data(), static_cast<uint32_t>( tris.size() / 3 ) );
	return bvh;
}

// Recomputes the contact from the reported point and barycentrics against the
// actual world triangle, the way a decal painter would validate a brush mark.
int CheckContactGeometry( const BrushResult& r, const bvhvec3& a, const bvhvec3& b, const bvhvec3& c,
	const bvhvec3& start, const bvhvec3& end, float radius )
{
	TASK_CHECK( r.barycentric.x >= -EPS && r.barycentric.y >= -EPS && r.barycentric.z >= -EPS );
	TASK_CHECK( Near( r.barycentric.x + r.barycentric.y + r.barycentric.z, 1.0f ) );
	const bvhvec3 reconstructed = a * r.barycentric.x + b * r.barycentric.y + c * r.barycentric.z;
	TASK_CHECK( Near3( reconstructed, r.point ) );
	const bvhvec3 center = start + (end - start) * r.t;
	TASK_CHECK( Near( tinybvh_length( center - r.point ), radius ) );
	return 0;
}

// Large triangle in the z = 0 plane with an interior region around the origin.
std::vector<bvhvec4> FloorTriangle()
{
	return { bvhvec4( -2, -2, 0, 0 ), bvhvec4( 2, -2, 0, 0 ), bvhvec4( -2, 2, 0, 0 ) };
}

// ----------------------------------------------------------------------------
// normal group: independently solvable face / edge / vertex contacts, the
// center-line-miss rim scenario, analytic ties and non-unit segment lengths.
// ----------------------------------------------------------------------------

int FaceContact()
{
	auto tris = FloorTriangle();
	BVH bvh = MakeBVH( tris );
	const bvhvec3 start( 0, 0, 4 ), end( 0, 0, 0 );
	BrushResult r;
	const BrushStatus st = SweepBrush( bvh, start, end, 1.0f, &r );
	TASK_CHECK( st == BrushStatus::Contact );
	TASK_CHECK( r.status == BrushStatus::Contact );
	TASK_CHECK( Near( r.t, 0.75f ) ); // center reaches z = 1 after 3/4 of the segment
	TASK_CHECK( Near3( r.point, bvhvec3( 0, 0, 0 ) ) );
	TASK_CHECK( Near3( r.barycentric, bvhvec3( 0, 0.5f, 0.5f ) ) );
	TASK_CHECK( r.hasNormal && Near3( r.normal, bvhvec3( 0, 0, 1 ) ) );
	TASK_CHECK( r.instance == 0 && r.primitive == 0 );
	TASK_CHECK( CheckContactGeometry( r, bvhvec3( tris[0] ), bvhvec3( tris[1] ), bvhvec3( tris[2] ), start, end, 1.0f ) == 0 );
	return 0;
}

int EdgeContact()
{
	// Triangle extends to +x; the swept sphere reaches the x = 0 edge first.
	const std::vector<bvhvec4> tris = {
		bvhvec4( 0, 0, 0, 0 ), bvhvec4( 0, 2, 0, 0 ), bvhvec4( 1, 1, 0, 0 ) };
	BVH bvh = MakeBVH( tris );
	const bvhvec3 start( -4, 1, 0.3f ), end( 4, 1, 0.3f );
	BrushResult r;
	const BrushStatus st = SweepBrush( bvh, start, end, 1.0f, &r );
	const float expectedT = (4.0f - sqrtf( 0.91f )) / 8.0f; // dx^2 + 0.3^2 = 1
	TASK_CHECK( st == BrushStatus::Contact );
	TASK_CHECK( Near( r.t, expectedT ) );
	TASK_CHECK( Near3( r.point, bvhvec3( 0, 1, 0 ) ) );
	TASK_CHECK( Near3( r.barycentric, bvhvec3( 0.5f, 0.5f, 0 ) ) );
	TASK_CHECK( r.hasNormal );
	TASK_CHECK( Near3( r.normal, bvhvec3( -sqrtf( 0.91f ), 0, 0.3f ) ) );
	TASK_CHECK( CheckContactGeometry( r, bvhvec3( tris[0] ), bvhvec3( tris[1] ), bvhvec3( tris[2] ), start, end, 1.0f ) == 0 );
	return 0;
}

int VertexContactWithMissedCenterRay()
{
	// The center ray never reaches the triangle plane; only the sphere rim
	// catches the triangle corner inside the brush radius.
	const std::vector<bvhvec4> tris = {
		bvhvec4( 0, 0, 0, 0 ), bvhvec4( 1, 0, 0, 0 ), bvhvec4( 0, 1, 0, 0 ) };
	BVH bvh = MakeBVH( tris );
	const bvhvec3 start( -4, 1.5f, 0.2f ), end( 4, 1.5f, 0.2f );
	// Sanity: the classic ray cast down the center line reports no triangle.
	Ray centerRay( start, end - start );
	centerRay.hit.t = BVH_FAR;
	bvh.Intersect( centerRay );
	TASK_CHECK( centerRay.hit.t == BVH_FAR );
	TASK_CHECK( !bvh.IsOccluded( Ray( start, end - start ) ) );
	// The swept sphere still finds the (0,1,0) corner first.
	BrushResult r;
	const BrushStatus st = SweepBrush( bvh, start, end, 1.0f, &r );
	const float expectedT = (4.0f - sqrtf( 0.71f )) / 8.0f; // dx^2 + 0.5^2 + 0.2^2 = 1
	TASK_CHECK( st == BrushStatus::Contact );
	TASK_CHECK( Near( r.t, expectedT ) );
	TASK_CHECK( Near3( r.point, bvhvec3( 0, 1, 0 ) ) );
	TASK_CHECK( Near3( r.barycentric, bvhvec3( 0, 0, 1 ) ) );
	TASK_CHECK( r.hasNormal );
	TASK_CHECK( Near3( r.normal, bvhvec3( -sqrtf( 0.71f ), 0.5f, 0.2f ) ) );
	TASK_CHECK( CheckContactGeometry( r, bvhvec3( tris[0] ), bvhvec3( tris[1] ), bvhvec3( tris[2] ), start, end, 1.0f ) == 0 );
	return 0;
}

int AnalyticTieUsesLowestTriangle()
{
	// Two triangles share one edge; a perpendicular sweep reaches the shared
	// edge midpoint on both triangles at the exact same instant and point. The
	// geometry is symmetric - nothing is moved to favor a triangle number.
	const std::vector<bvhvec4> tris = {
		bvhvec4( -1, 0, 0, 0 ), bvhvec4( 1, 0, 0, 0 ), bvhvec4( 0, -1, 0, 0 ),
		bvhvec4( -1, 0, 0, 0 ), bvhvec4( 1, 0, 0, 0 ), bvhvec4( 0, 1, 0, 0 ) };
	BVH bvh = MakeBVH( tris );
	const bvhvec3 start( 0, 0, 4 ), end( 0, 0, 0 );
	BrushResult r;
	const BrushStatus st = SweepBrush( bvh, start, end, 1.0f, &r );
	TASK_CHECK( st == BrushStatus::Contact );
	TASK_CHECK( Near( r.t, 0.75f ) );
	TASK_CHECK( r.instance == 0 && r.primitive == 0 ); // tie resolved by input triangle id
	TASK_CHECK( Near3( r.point, bvhvec3( 0, 0, 0 ) ) );
	TASK_CHECK( Near3( r.barycentric, bvhvec3( 0.5f, 0.5f, 0 ) ) );
	return 0;
}

int NonUnitSegmentAxis()
{
	// Segment length 3 (not a unit axis): t remains the normalized parameter.
	auto tris = FloorTriangle();
	BVH bvh = MakeBVH( tris );
	const bvhvec3 start( 0, 0, 3.5f ), end( 0, 0, 0.5f );
	BrushResult r;
	const BrushStatus st = SweepBrush( bvh, start, end, 1.0f, &r );
	TASK_CHECK( st == BrushStatus::Contact );
	TASK_CHECK( Near( r.t, 2.5f / 3.0f ) ); // center reaches z = 1 at t = 2.5/3
	TASK_CHECK( Near3( r.point, bvhvec3( 0, 0, 0 ) ) );
	return 0;
}

// ----------------------------------------------------------------------------
// boundary group: t = 0 / t = 1 contacts, stationary queries, touch versus
// strict overlap, missing normals, no-hit and invalid-argument states.
// ----------------------------------------------------------------------------

int OverlapAtStart()
{
	auto tris = FloorTriangle();
	BVH bvh = MakeBVH( tris );
	BrushResult r;
	const BrushStatus st = SweepBrush( bvh, bvhvec3( 0, 0, 0.5f ), bvhvec3( 2, 2, 0.5f ), 1.0f, &r );
	TASK_CHECK( st == BrushStatus::Overlap );
	TASK_CHECK( r.t == 0.0f );
	TASK_CHECK( Near3( r.point, bvhvec3( 0, 0, 0 ) ) );
	TASK_CHECK( r.hasNormal && Near3( r.normal, bvhvec3( 0, 0, 1 ) ) );
	return 0;
}

int TangentialTouchAtStart()
{
	auto tris = FloorTriangle();
	BVH bvh = MakeBVH( tris );
	BrushResult r;
	// Center exactly one radius above the plane: contact, not strict overlap.
	const BrushStatus st = SweepBrush( bvh, bvhvec3( 0, 0, 1 ), bvhvec3( 0, 0, 0.25f ), 1.0f, &r );
	TASK_CHECK( st == BrushStatus::Contact );
	TASK_CHECK( r.t == 0.0f );
	TASK_CHECK( r.hasNormal && Near3( r.normal, bvhvec3( 0, 0, 1 ) ) );
	return 0;
}

int ContactAtEndOnly()
{
	auto tris = FloorTriangle();
	BVH bvh = MakeBVH( tris );
	BrushResult r;
	const BrushStatus st = SweepBrush( bvh, bvhvec3( 0, 0, 2 ), bvhvec3( 0, 0, 1 ), 1.0f, &r );
	TASK_CHECK( st == BrushStatus::Contact );
	TASK_CHECK( Near( r.t, 1.0f ) );
	TASK_CHECK( Near3( r.point, bvhvec3( 0, 0, 0 ) ) );
	return 0;
}

int StationarySphere()
{
	auto tris = FloorTriangle();
	BVH bvh = MakeBVH( tris );
	BrushResult touch;
	TASK_CHECK( SweepBrush( bvh, bvhvec3( 0, 0, 1 ), bvhvec3( 0, 0, 1 ), 1.0f, &touch ) == BrushStatus::Contact );
	TASK_CHECK( touch.t == 0.0f && touch.hasNormal );
	BrushResult overlap;
	TASK_CHECK( SweepBrush( bvh, bvhvec3( 0, 0, 0.5f ), bvhvec3( 0, 0, 0.5f ), 1.0f, &overlap ) == BrushStatus::Overlap );
	TASK_CHECK( overlap.t == 0.0f );
	BrushResult miss;
	TASK_CHECK( SweepBrush( bvh, bvhvec3( 0, 0, 5 ), bvhvec3( 0, 0, 5 ), 1.0f, &miss ) == BrushStatus::NoHit );
	// Center sitting exactly on the surface: the contact normal is undefined.
	BrushResult onSurface;
	TASK_CHECK( SweepBrush( bvh, bvhvec3( 0, 0, 0 ), bvhvec3( 0, 0, 0 ), 1.0f, &onSurface ) == BrushStatus::Overlap );
	TASK_CHECK( onSurface.t == 0.0f && !onSurface.hasNormal );
	TASK_CHECK( Near3( onSurface.normal, bvhvec3( 0, 0, 0 ) ) );
	TASK_CHECK( Near3( onSurface.point, bvhvec3( 0, 0, 0 ) ) );
	return 0;
}

int NoHitAndInvalidArguments()
{
	auto tris = FloorTriangle();
	BVH bvh = MakeBVH( tris );
	BrushResult miss;
	miss.t = 123.0f;
	const BrushStatus st = SweepBrush( bvh, bvhvec3( 10, 10, 10 ), bvhvec3( 12, 12, 10 ), 0.25f, &miss );
	TASK_CHECK( st == BrushStatus::NoHit );
	TASK_CHECK( miss.status == BrushStatus::NoHit ); // a valid miss still refreshes the output
	TASK_CHECK( miss.t == 0.0f );
	// Invalid parameters must not touch the caller-provided result.
	BrushResult preserved;
	preserved.status = static_cast<BrushStatus>( 99 );
	preserved.t = -777.0f;
	BrushResult sink = preserved;
	TASK_CHECK( SweepBrush( bvh, bvhvec3( 0, 0, 2 ), bvhvec3( 0, 0, 1 ), 0.0f, &sink ) == BrushStatus::InvalidArgument );
	TASK_CHECK( SweepBrush( bvh, bvhvec3( 0, 0, 2 ), bvhvec3( 0, 0, 1 ), -1.0f, &sink ) == BrushStatus::InvalidArgument );
	TASK_CHECK( SweepBrush( bvh, bvhvec3( NAN, 0, 2 ), bvhvec3( 0, 0, 1 ), 1.0f, &sink ) == BrushStatus::InvalidArgument );
	TASK_CHECK( SweepBrush( bvh, bvhvec3( 0, 0, 2 ), bvhvec3( 0, 0, 1 ), NAN, &sink ) == BrushStatus::InvalidArgument );
	TASK_CHECK( sink.status == static_cast<BrushStatus>( 99 ) && sink.t == -777.0f );
	BVH unbuilt;
	TASK_CHECK( SweepBrush( unbuilt, bvhvec3( 0, 0, 2 ), bvhvec3( 0, 0, 1 ), 1.0f, &sink ) == BrushStatus::InvalidArgument );
	TASK_CHECK( sink.t == -777.0f );
	TASK_CHECK( SweepBrush( bvh, bvhvec3( 0, 0, 2 ), bvhvec3( 0, 0, 1 ), 1.0f, nullptr ) == BrushStatus::InvalidArgument );
	return 0;
}

// ----------------------------------------------------------------------------
// compatibility group: legacy entry points survive, and a single-level TLAS
// shares one mesh between an identity instance and a non-uniform, mirrored
// instance.
// ----------------------------------------------------------------------------

int LegacyIntersectionApi()
{
	const bvhvec4 triangle[] = { bvhvec4( 0, 0, 3, 0 ), bvhvec4( 1, 0, 3, 0 ), bvhvec4( 0, 1, 3, 0 ) };
	BVH scene;
	scene.Build( triangle, 1 );
	TASK_CHECK( !scene.IntersectSphere( bvhvec3( 1.2f, 0, 0 ), 0.3f ) );
	TASK_CHECK( scene.IntersectSphere( bvhvec3( 1.2f, 0, 3.0f ), 0.3f ) );
	TASK_CHECK( !scene.IntersectSphere( bvhvec3( 1.2f, 0, 6.0f ), 0.3f ) );
	Ray centerLine( bvhvec3( 1.2f, 0, 0 ), bvhvec3( 0, 0, 1 ) );
	centerLine.hit.t = 6.0f;
	scene.Intersect( centerLine );
	TASK_CHECK( centerLine.hit.t == 6.0f );
	Ray hitRay( bvhvec3( 0.2f, 0.2f, 0 ), bvhvec3( 0, 0, 1 ) );
	scene.Intersect( hitRay );
	TASK_CHECK( Near( hitRay.hit.t, 3.0f ) );
	TASK_CHECK( scene.IsOccluded( Ray( bvhvec3( 0.2f, 0.2f, 0 ), bvhvec3( 0, 0, 1 ) ) ) );
	TASK_CHECK( !scene.IsOccluded( Ray( bvhvec3( 1.2f, 0, 0 ), bvhvec3( 0, 0, 1 ) ) ) );
	return 0;
}

int TlasNonUniformMirrorInstances()
{
	// One shared BLAS mesh, instanced twice. Instance 1 scales by (2, 0.5, -1)
	// and translates: a non-uniform, mirrored affine transform.
	const std::vector<bvhvec4> mesh = {
		bvhvec4( 0, 0, 0, 0 ), bvhvec4( 4, 0, 0, 0 ), bvhvec4( 0, 0, 4, 0 ) };
	BVH blas;
	blas.Build( mesh.data(), 1 );
	BLASInstance instances[2] = { BLASInstance( 0 ), BLASInstance( 0 ) };
	instances[1].transform[0] = 2.0f;
	instances[1].transform[5] = 0.5f;
	instances[1].transform[10] = -1.0f;
	instances[1].transform[3] = 5.0f;
	instances[0].Update( &blas );
	instances[1].Update( &blas );
	BVH* blasses[1] = { &blas };
	BVH tlas;
	tlas.Build( instances, 2, blasses, 1 );
	TASK_CHECK( tlas.isTLAS() );

	// Output "paint marks": a brush hit records which instance got painted.
	int painted[2] = { 0, 0 };

	// Instance 0 face hit through the identity transform. Every edge is farther
	// away than the radius, so the face must be reported first.
	{
		const bvhvec3 start( 1, 1, 1 ), end( 1, -2, 1 );
		BrushResult r;
		const BrushStatus st = SweepBrush( tlas, start, end, 0.3f, &r );
		TASK_CHECK( st == BrushStatus::Contact );
		TASK_CHECK( r.instance == 0 && r.primitive == 0 );
		TASK_CHECK( Near( r.t, 0.7f / 3.0f ) );
		TASK_CHECK( Near3( r.point, bvhvec3( 1, 0, 1 ) ) );
		TASK_CHECK( Near3( r.barycentric, bvhvec3( 0.5f, 0.25f, 0.25f ) ) );
		TASK_CHECK( r.hasNormal && Near3( r.normal, bvhvec3( 0, 1, 0 ) ) );
		TASK_CHECK( CheckContactGeometry( r, bvhvec3( 0, 0, 0 ), bvhvec3( 4, 0, 0 ), bvhvec3( 0, 0, 4 ), start, end, 0.3f ) == 0 );
		painted[r.instance] = 1;
	}

	// Instance 1 face: the world sphere keeps its world radius 0.3; in instance
	// space it is an ellipsoid with y semi-axis 0.6. A naive implementation that
	// uses a constant 0.3 instance-space radius would stop at t = 0.45 instead
	// of the correct t = 0.4.
	{
		const bvhvec3 start( 8, 1.5f, -1 ), end( 8, -1.5f, -1 );
		BrushResult r;
		const BrushStatus st = SweepBrush( tlas, start, end, 0.3f, &r );
		TASK_CHECK( st == BrushStatus::Contact );
		TASK_CHECK( r.instance == 1 && r.primitive == 0 );
		TASK_CHECK( Near( r.t, 0.4f ) );
		TASK_CHECK( Near3( r.point, bvhvec3( 8, 0, -1 ) ) );
		// World triangle vertices of instance 1.
		const bvhvec3 a( 5, 0, 0 ), b( 13, 0, 0 ), c( 5, 0, -4 );
		TASK_CHECK( Near3( r.barycentric, bvhvec3( 0.375f, 0.375f, 0.25f ) ) );
		TASK_CHECK( CheckContactGeometry( r, a, b, c, start, end, 0.3f ) == 0 );
		TASK_CHECK( r.hasNormal && Near3( r.normal, bvhvec3( 0, 1, 0 ) ) );
		painted[r.instance] = 1;
	}

	// Instance 1 edge AC, approached from outside the triangle. The instance-
	// space x semi-axis is 0.15 (r * 0.5); a constant-radius 0.3 instance sphere
	// would place the contact on the wrong side of the edge at t = 0.9.
	{
		const bvhvec3 start( 2, 0, -1 ), end( 6, 0, -1 );
		BrushResult r;
		const BrushStatus st = SweepBrush( tlas, start, end, 0.3f, &r );
		TASK_CHECK( st == BrushStatus::Contact );
		TASK_CHECK( r.instance == 1 && r.primitive == 0 );
		TASK_CHECK( Near( r.t, 0.675f ) );
		TASK_CHECK( Near3( r.point, bvhvec3( 5, 0, -1 ) ) );
		TASK_CHECK( Near3( r.barycentric, bvhvec3( 0.75f, 0, 0.25f ) ) );
		TASK_CHECK( r.hasNormal && Near3( r.normal, bvhvec3( -1, 0, 0 ) ) );
		const bvhvec3 center = start + (end - start) * r.t;
		TASK_CHECK( Near( tinybvh_length( center - r.point ), 0.3f ) );
		painted[r.instance] = 1;
	}

	// A mirrored-instance vertex hit, approached along the negated z axis.
	{
		const bvhvec3 start( 5, 0, -8 ), end( 5, 0, 0 );
		BrushResult r;
		const BrushStatus st = SweepBrush( tlas, start, end, 0.3f, &r );
		TASK_CHECK( st == BrushStatus::Contact );
		TASK_CHECK( r.instance == 1 );
		TASK_CHECK( Near( r.t, 3.7f / 8.0f ) );
		TASK_CHECK( Near3( r.point, bvhvec3( 5, 0, -4 ) ) );
		TASK_CHECK( Near3( r.barycentric, bvhvec3( 0, 0, 1 ) ) );
		const bvhvec3 center = start + (end - start) * r.t;
		TASK_CHECK( Near( tinybvh_length( center - r.point ), 0.3f ) );
		painted[r.instance] = 1;
	}

	// The painted output mesh shows both instances carrying brush marks.
	TASK_CHECK( painted[0] == 1 && painted[1] == 1 );
	return 0;
}

} // namespace

extern "C" const struct task_case task_cases[] = {
	{ "normal", "face_contact", FaceContact },
	{ "normal", "edge_contact", EdgeContact },
	{ "normal", "vertex_rim_contact_center_ray_miss", VertexContactWithMissedCenterRay },
	{ "normal", "analytic_tie_lowest_triangle", AnalyticTieUsesLowestTriangle },
	{ "normal", "non_unit_segment_axis", NonUnitSegmentAxis },
	{ "boundary", "overlap_at_start", OverlapAtStart },
	{ "boundary", "tangential_touch_at_start", TangentialTouchAtStart },
	{ "boundary", "contact_at_end", ContactAtEndOnly },
	{ "boundary", "stationary_sphere", StationarySphere },
	{ "boundary", "no_hit_and_invalid_arguments", NoHitAndInvalidArguments },
	{ "compatibility", "legacy_intersection_api", LegacyIntersectionApi },
	{ "compatibility", "tlas_nonuniform_mirror", TlasNonUniformMirrorInstances },
};

extern "C" const size_t task_case_count = sizeof( task_cases ) / sizeof( task_cases[0] );
