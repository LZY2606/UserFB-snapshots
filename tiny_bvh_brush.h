/*
TinyBVH scene brush query - public interface.

A "brush" is a sphere of a positive world-space radius whose center moves at
constant speed along a segment. BrushSweep locates the first contact between
the moving sphere and the scene triangles on the parameter interval [0,1].
It works on a plain CPU BVH (BLAS) and on a single-level TLAS built over
BLASInstance records, reusing the existing BVH nodes, primitive/instance
index arrays and instance transforms; no separate acceleration structure is
built for the triangles.

The implementation lives in tiny_bvh_brush.cpp, which is also the single
translation unit that instantiates the TinyBVH library implementation.
Include this header (without defining TINYBVH_IMPLEMENTATION) to use it.
*/

#ifndef TINY_BVH_BRUSH_H_
#define TINY_BVH_BRUSH_H_

#include "tiny_bvh.h"

namespace tinybvh
{

// Outcome of a brush sweep query.
struct BrushHit
{
	float t = 0.0f;				// segment parameter in [0,1] of the first contact
	bvhvec3 point = {};			// world-space contact point on the triangle
	bvhvec3 normal = {};		// unit direction from the surface to the sphere center; valid only if normalValid
	float u = 0.0f, v = 0.0f;	// barycentric coordinates of 'point' on the hit triangle
	uint32_t prim = 0;			// input triangle index of the hit triangle
	uint32_t inst = 0;			// instance index of the hit triangle (0 for a plain BLAS)
	bool overlap = false;		// t == 0 only: sphere strictly overlaps the triangle (vs. merely touching it)
	bool normalValid = false;	// false when the sphere center lies exactly on the surface at contact
};

// Status of a brush sweep query. Miss and Invalid are distinct outcomes; in
// both cases the BrushHit output is left untouched.
enum class BrushStatus : uint32_t
{
	Hit = 0,	// a contact was found; 'hit' describes it
	Miss,		// valid query, but no contact within t in [0,1]; 'hit' is preserved
	Invalid		// invalid parameters or unsupported scene data; 'hit' is preserved
};

// Sweep a sphere of world-space 'radius' (must be positive and finite) whose
// center moves uniformly from 'from' (t = 0) to 'to' (t = 1), and find the
// first contact with the triangle scene in 'scene' over t in [0,1].
// - 'scene' is a regular CPU BVH over triangles, or a single-level TLAS over
//   BLASInstance records whose BLASses are regular CPU BVHs.
// - to may equal from: the query then tests the stationary sphere once.
// - If the sphere already touches the scene at t = 0 the returned t is 0 and
//   hit.overlap tells a strict overlap (center closer than radius) apart from
//   a mere touch (center exactly at radius).
// - Contacts at equal t are ordered by instance index, then by input
//   triangle index; the smallest pair wins.
// - Instance transforms may be any invertible affine maps, including
//   non-uniform scaling and mirroring; the sphere is never approximated by a
//   same-radius sphere in instance space.
// - Only finite, non-degenerate triangles and invertible affine instance
//   transforms are supported; anything else yields BrushStatus::Invalid.
BrushStatus BrushSweep( const BVH& scene, const bvhvec3& from, const bvhvec3& to, const float radius, BrushHit& hit );

} // namespace tinybvh

#endif // TINY_BVH_BRUSH_H_
