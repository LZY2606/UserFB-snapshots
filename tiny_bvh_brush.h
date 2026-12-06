/*
 * tiny_bvh_brush.h - continuous sphere-brush placement query for TinyBVH.
 *
 * The brush is a sphere of positive world radius whose center moves at constant
 * speed along the segment from `start` to `end`. The segment parameter t is
 * normalized to [0,1] (t = 0 at `start`, t = 1 at `end`), so a non-unit-length
 * segment axis is handled correctly.
 *
 * The query is evaluated against the existing standard CPU BVH
 * (tinybvh::BVH built from triangle vertices) and against a single-level TLAS
 * (a tinybvh::BVH built from tinybvh::BLASInstance entries over standard BVH
 * BLASes). No additional triangle acceleration structure is created: the existing
 * Wald node pool (BVH::bvhNode), primitive reference indices (BVH::primIdx /
 * BVH::vertIdx) and instance transforms (BLASInstance::transform) are traversed
 * directly.
 *
 * The leaf test solves the continuous sphere/triangle sweep over the whole
 * [0,1] interval (triangle interior plane, the three edge segments and the
 * three vertices analytically); it is not a sequence of discrete
 * IntersectSphere samples. Instance transforms are applied to the triangles in
 * world space, so non-uniform scale and mirroring are handled correctly: the
 * world-space brush sphere is never treated as a same-radius sphere in
 * instance space.
 *
 * This header is declaration-only. Include tiny_bvh.h (as this header does)
 * without defining TINYBVH_IMPLEMENTATION; the library implementation is
 * instantiated once, in tiny_bvh_brush.cpp.
 */

#ifndef TINY_BVH_BRUSH_H
#define TINY_BVH_BRUSH_H

#include "tiny_bvh.h"

#include <cstdint>

namespace tinybvh_brush {

// Outcome of a brush query. InvalidArguments and NoHit are deliberately distinct
// states so callers can tell a bad query (non-positive/non-finite radius,
// non-finite endpoints, missing/unsupported scene data or a non-invertible
// instance affine matrix) from a valid sweep that found nothing.
enum class BrushStatus : int {
    InvalidArguments = -1,
    NoHit = 0,
    Hit = 1
};

// Nature of the earliest contact.
enum class BrushKind : int {
    None = 0,
    // First contact is a tangential equality: distance from the sphere center to
    // the (closed) world triangle equals the brush radius at the reported t.
    Touch = 1,
    // The sphere already strictly intersects the triangle at t = 0
    // (center-to-triangle distance < radius). t is reported as 0.
    Overlap = 2
};

struct BrushResult {
    BrushStatus status = BrushStatus::NoHit;
    BrushKind kind = BrushKind::None;

    // TLAS instance index (index into the TLAS instList). -1 for a plain BVH.
    int32_t instance = -1;
    // Original input triangle index inside the referenced BLAS
    // (the primitive id stored by the BVH, i.e. the Build() triangle order).
    int32_t triangle = -1;

    // Normalized segment parameter of the first contact, in [0,1].
    double t = 0.0;

    // Contact point on the actual world-space triangle and its barycentric
    // weights (bary[0] corresponds to vertex 0, bary[1] to vertex 1 and
    // bary[2] to vertex 2; the weights sum to 1). Contact point and barycentric
    // coordinates are derived from the same transformed world triangle.
    double contact[3] = { 0.0, 0.0, 0.0 };
    double bary[3] = { 1.0, 0.0, 0.0 };

    // Unit contact normal pointing from the triangle surface toward the sphere
    // center, i.e. normalize(center(t) - contact). When the center lies exactly
    // on the surface at the reported contact (possible for a t=0 overlap with
    // the center on the triangle), hasNormal is false and normal stays zero.
    double normal[3] = { 0.0, 0.0, 0.0 };
    bool hasNormal = false;

    // |center(t) - contact| and the queried radius, for back-substitution.
    double centerDistance = 0.0;
    double radius = 0.0;
};

// Primary entry point. `scene` is a built tinybvh::BVH, either a triangle BLAS
// or a single-level TLAS. `start`/`end` are world-space sphere centers;
// `radius` is the positive world-space brush radius. A zero-length segment
// (start == end) performs one stationary-sphere query.
BrushResult SweepBrush( const tinybvh::BVH& scene,
                         const tinybvh::bvhvec3& start,
                         const tinybvh::bvhvec3& end,
                         double radius );

// Double-coordinate convenience overload with identical semantics.
BrushResult SweepBrush( const tinybvh::BVH& scene,
                         double sx, double sy, double sz,
                         double ex, double ey, double ez,
                         double radius );

// Stable diagnostic names; never return null.
const char* BrushStatusName( BrushStatus status );
const char* BrushKindName( BrushKind kind );

} // namespace tinybvh_brush

#endif // TINY_BVH_BRUSH_H
