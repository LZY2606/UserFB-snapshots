/*
The MIT License (MIT)

Copyright (c) 2024-2026, Jacco Bikker / Breda University of Applied Sciences.

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in
all copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN
THE SOFTWARE.
*/

// Scene brush positioning for TinyBVH.
//
// A sphere of fixed world-space radius moves with constant velocity along the
// line segment from startCenter to endCenter. The segment parameter t in [0,1]
// maps to center(t) = startCenter + t * (endCenter - startCenter). This header
// provides the first contact of the swept sphere with the triangles of an
// existing standard CPU BVH (LAYOUT_BVH), either a single BLAS or a single-level
// TLAS built over BLASInstance records.
//
// The leaf test is fully continuous: for every triangle it finds the earliest
// contact over the whole segment against the triangle interior, its three
// edges and its three vertices; it never samples the sweep at discrete centers.
// Instance transforms are handled by mapping the moving world sphere to a
// moving, anisotropically scaled ellipsoid in instance space, so non-uniform
// scaling and mirrored instances are supported.

#ifndef TINY_BVH_BRUSH_H_
#define TINY_BVH_BRUSH_H_

#include "tiny_bvh.h"
#include <cstdint>

namespace tinybvh {
namespace brush {

// Result status of a brush sweep. Invalid arguments never leave the output
// structure unmodified; on such a failure the caller-provided result is kept.
enum class BrushStatus : uint32_t
{
	NoHit = 0,          // valid query; the swept sphere stays clear of geometry
	Contact = 1,        // first contact is tangential: the sphere only touches the surface
	Overlap = 2,        // the sphere already strictly overlaps the geometry at t = 0
	InvalidArgument = 3 // null BVH, non-positive radius, non-finite parameters, ...
};

struct BrushResult
{
	BrushStatus status = BrushStatus::NoHit;
	uint32_t instance = 0;   // instance index; always 0 for a plain BLAS query
	uint32_t primitive = 0;  // original triangle index as passed to the BVH build
	float t = 0.0f;          // segment parameter of first contact, in [0,1]
	bvhvec3 point{ 0, 0, 0 };       // contact point on the actual world-space triangle
	bvhvec3 barycentric{ 0, 0, 0 }; // barycentric coords of point: w.r.t. vertex 0, 1, 2
	bvhvec3 normal{ 0, 0, 0 };      // unit direction from the surface toward the sphere center
	bool hasNormal = false;         // false when the center lies exactly on the surface
};

// Sweeps a sphere over a BVH. For a TLAS the instance field of the result
// identifies the BLASInstance; for a BLAS it is always zero. 'result' is only
// overwritten when the arguments are valid, so a failed validation preserves
// the previous contents. Returns the same status that is stored in *result.
BrushStatus SweepBrush( const BVH& scene, const bvhvec3& startCenter, const bvhvec3& endCenter,
	float radius, BrushResult* result );

} // namespace brush
} // namespace tinybvh

#endif // TINY_BVH_BRUSH_H_
