/*
 * tiny_bvh_brush.h - callable continuous sphere-brush sweep for TinyBVH.
 *
 * The brush is a sphere of positive world radius whose center moves at constant
 * speed along the segment [start, end]; the segment parameter t is normalized
 * to [0, 1] (t = 0 at 'start', t = 1 at 'end'), so a non-unit segment vector
 * does not change the meaning of t.
 *
 * The query is evaluated against the existing standard CPU BVH
 * (tinybvh::BVH, layout LAYOUT_BVH) or a single-level TLAS built from such
 * BVHs. The BVH nodes, primitive reference ids and BLASInstance transforms are
 * reused directly; no second triangle acceleration structure is created.
 *
 * The leaf test solves the earliest continuous contact over the whole interval
 * for the triangle interior (supporting plane), its three edges and its three
 * vertices; it is not a sequence of discrete IntersectSphere samples.
 *
 * For TLAS instances the exact sweep is evaluated in world space against the
 * affine-transformed world triangle, so non-uniform scaling and mirroring do
 * not turn the world sphere into a same-radius sphere in instance space.
 * Node pruning uses conservative continuous sweep bounds (expanded node AABBs
 * and the current best parameter).
 *
 * Only finite, non-degenerate triangles and finite, invertible affine instance
 * matrices are supported. Both triangle sides are contactable.
 *
 * The library implementation is instantiated once in tiny_bvh_brush.cpp
 * (define TINYBVH_IMPLEMENTATION there only). Other translation units include
 * this header and link against that object; they must not define
 * TINYBVH_IMPLEMENTATION.
 */
#ifndef TINY_BVH_BRUSH_H
#define TINY_BVH_BRUSH_H

#include <cstdint>
#include "tiny_bvh.h"

namespace tinybvh {

// Distinct query outcomes. InvalidArguments covers a non-positive / non-finite
// world radius or non-finite endpoints, and a scene without a built node pool.
enum class BrushStatus : int
{
    InvalidArguments = -1,
    NoContact = 0,
    Contact = 1
};

// How the reported contact relates to the interval start.
// Touch: the sphere first reaches the surface at the reported t (an exact
// tangency, including t == 0 when the start sphere is exactly on the surface).
// Overlap: the sphere already strictly penetrates the triangle at t == 0 and
// the earliest reportable parameter is 0.
enum class BrushContactKind : int
{
    None = 0,
    Touch = 1,
    Overlap = 2
};

// Full brush query result. All geometry fields are in world space and refer to
// the same actual (possibly instance-transformed) world triangle.
struct BrushHit
{
    BrushStatus status = BrushStatus::NoContact;
    BrushContactKind kind = BrushContactKind::None;
    double t = 0.0;                  // first-contact segment parameter in [0, 1]
    int32_t instanceId = -1;         // TLAS instance index; -1 for a standalone BVH
    int32_t triangleId = -1;         // input triangle / primitive reference id
    double contact[3] = { 0.0, 0.0, 0.0 }; // contact point on the world triangle
    double barycentric[3] = { 0.0, 0.0, 0.0 }; // weights for triangle verts 0,1,2
    double normal[3] = { 0.0, 0.0, 0.0 };     // unit normal: surface -> sphere center
    bool normalValid = false;        // false when the center is exactly on the surface
    double centerDistance = 0.0;      // |center(t) - contact| in world units
};

// Run the brush sweep against 'scene' (a built CPU BVH or single-level TLAS).
// Always assigns 'out' with a coherent result and returns the same status.
// Ties at the same parameter are resolved by smallest instance id, then smallest
// input triangle id.
BrushStatus BrushSweep( const BVH& scene, const bvhvec3& start, const bvhvec3& end,
                        float worldRadius, BrushHit& out );

// Convenience overload returning the result by value (status inside).
BrushHit BrushSweep( const BVH& scene, const bvhvec3& start, const bvhvec3& end,
                     float worldRadius );

} // namespace tinybvh

#endif // TINY_BVH_BRUSH_H
