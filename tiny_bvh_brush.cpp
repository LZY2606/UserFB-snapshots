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

// Implementation of the scene brush positioning entry declared in
// tiny_bvh_brush.h. This is the single translation unit that instantiates the
// TinyBVH library templates; the regression tests include headers only.

#define TINYBVH_IMPLEMENTATION
#include "tiny_bvh.h"
#include "tiny_bvh_brush.h"

#include <cmath>
#include <cstddef>
#include <cstdint>

namespace tinybvh {
namespace brush {

namespace {

using std::uint32_t;

constexpr float PI_FAR = 1e30f;

// ----------------------------------------------------------------------------
// Small vector helpers, in addition to the ones supplied by tiny_bvh_base.h.
// ----------------------------------------------------------------------------

TINYBVH_FORCEINLINE float Dot( const bvhvec3& a, const bvhvec3& b )
{
	return tinybvh_dot( a, b );
}
TINYBVH_FORCEINLINE bvhvec3 Cross( const bvhvec3& a, const bvhvec3& b )
{
	return tinybvh_cross( a, b );
}
TINYBVH_FORCEINLINE float Length2( const bvhvec3& a )
{
	return Dot( a, a );
}
TINYBVH_FORCEINLINE float Length( const bvhvec3& a )
{
	return sqrtf( Length2( a ) );
}
TINYBVH_FORCEINLINE bool Finite( const bvhvec3& v )
{
	return std::isfinite( v.x ) && std::isfinite( v.y ) && std::isfinite( v.z );
}
TINYBVH_FORCEINLINE bvhvec3 Mul3( const float m[9], const bvhvec3& v )
{
	// Row-major 3x3 matrix times vector.
	return bvhvec3(
		m[0] * v.x + m[1] * v.y + m[2] * v.z,
		m[3] * v.x + m[4] * v.y + m[5] * v.z,
		m[6] * v.x + m[7] * v.y + m[8] * v.z );
}

// Inverse of a row-major 3x3 matrix. Returns false for a singular matrix.
bool Invert3( const float m[9], float inv[9] )
{
	const float a00 = m[0], a01 = m[1], a02 = m[2];
	const float a10 = m[3], a11 = m[4], a12 = m[5];
	const float a20 = m[6], a21 = m[7], a22 = m[8];
	const float b01 = a22 * a11 - a12 * a21;
	const float b11 = -a22 * a10 + a12 * a20;
	const float b21 = a21 * a10 - a11 * a20;
	const float det = a00 * b01 + a01 * b11 + a02 * b21;
	if (det == 0.0f || !std::isfinite( det )) return false;
	const float id = 1.0f / det;
	inv[0] = b01 * id;
	inv[1] = (a02 * a21 - a22 * a01) * id;
	inv[2] = (a12 * a01 - a02 * a11) * id;
	inv[3] = b11 * id;
	inv[4] = (a22 * a00 - a02 * a20) * id;
	inv[5] = (a02 * a10 - a12 * a00) * id;
	inv[6] = b21 * id;
	inv[7] = (a01 * a20 - a00 * a21) * id;
	inv[8] = (a11 * a00 - a01 * a10) * id;
	for (uint32_t i = 0; i < 9; i++) if (!std::isfinite( inv[i] )) return false;
	return true;
}

// ----------------------------------------------------------------------------
// Continuous sphere-vs-triangle contact.
//
// Everything below operates in a "unit sphere space": the moving brush sphere
// is the unit sphere whose center travels from the origin along velocity W,
// i.e. center(s) = s * W, s in [0,1]. For a plain BLAS this space equals world
// space shifted by the start center; for an instanced BLAS the instance-space
// ellipsoid is mapped to this unit sphere by a linear transform, so that
// non-uniform scaling and mirrors never turn the world sphere into a
// constant-radius instance-space sphere.
// ----------------------------------------------------------------------------

struct Contact
{
	float t = PI_FAR;
	bvhvec3 point{ 0, 0, 0 }; // contact point in unit sphere space
	bool strictOverlap = false; // sphere strictly overlaps this triangle at s = 0
};

constexpr float T_EPS = 1e-6f;   // segment parameter tie tolerance
constexpr float FEAT_EPS = 1e-6f;

// Smallest root of a s^2 + b s + c = 0 inside [lo, hi]. a is expected > 0.
bool FirstQuadraticRoot( float a, float b, float c, float lo, float hi, float& root )
{
	if (!(a > 1e-30f))
	{
		// Degenerate (stationary) sweep: fall back to a linear equation.
		if (fabsf( b ) <= 1e-30f) return false;
		const float s = -c / b;
		if (s < lo - FEAT_EPS || s > hi + FEAT_EPS) return false;
		root = tinybvh_clamp( s, lo, hi );
		return true;
	}
	float disc = b * b - 4.0f * a * c;
	if (disc < 0.0f)
	{
		// Silence round-off around an exact tangency (disc == 0).
		if (disc > -1e-6f * (1.0f + fabsf( b * b ) + fabsf( 4.0f * a * c ))) disc = 0.0f;
		else return false;
	}
	const float sq = sqrtf( disc );
	const float ia = 0.5f / a;
	float r1 = ( -b - sq ) * ia;
	float r2 = ( -b + sq ) * ia;
	if (r1 > r2) { const float tmp = r1; r1 = r2; r2 = tmp; }
	if (r1 >= lo - FEAT_EPS && r1 <= hi + FEAT_EPS) { root = tinybvh_clamp( r1, lo, hi ); return true; }
	if (r2 >= lo - FEAT_EPS && r2 <= hi + FEAT_EPS) { root = tinybvh_clamp( r2, lo, hi ); return true; }
	return false;
}

// Closest point on triangle (A, B, C) to P, and the squared distance.
// Ericson, "Real-Time Collision Detection", section 5.1.5.
bvhvec3 ClosestPointOnTriangle( const bvhvec3& p, const bvhvec3& a, const bvhvec3& b, const bvhvec3& c )
{
	const bvhvec3 ab = b - a, ac = c - a, ap = p - a;
	const float d1 = Dot( ab, ap ), d2 = Dot( ac, ap );
	if (d1 <= 0.0f && d2 <= 0.0f) return a;
	const bvhvec3 bp = p - b;
	const float d3 = Dot( ab, bp ), d4 = Dot( ac, bp );
	if (d3 >= 0.0f && d4 <= d3) return b;
	const float vc = d1 * d4 - d3 * d2;
	if (vc <= 0.0f && d1 >= 0.0f && d3 <= 0.0f)
	{
		const float v = d1 / (d1 - d3);
		return a + ab * v;
	}
	const bvhvec3 cp = p - c;
	const float d5 = Dot( ab, cp ), d6 = Dot( ac, cp );
	if (d6 >= 0.0f && d5 <= d6) return c;
	const float vb = d5 * d2 - d1 * d6;
	if (vb <= 0.0f && d2 >= 0.0f && d6 <= 0.0f)
	{
		const float w = d2 / (d2 - d6);
		return a + ac * w;
	}
	const float va = d3 * d6 - d5 * d4;
	if (va <= 0.0f && (d4 - d3) >= 0.0f && (d5 - d6) >= 0.0f)
	{
		const float w = (d4 - d3) / ((d4 - d3) + (d5 - d6));
		return b + (c - b) * w;
	}
	const float denom = 1.0f / (va + vb + vc);
	const float v = vb * denom, w = vc * denom;
	return a + ab * v + ac * w;
}

// Earliest contact of the moving unit sphere with the triangle interior.
// The sphere center is s * W.
bool FaceContact( const bvhvec3& A, const bvhvec3& B, const bvhvec3& C, const bvhvec3& W,
	const bvhvec3& nrm, float nrmLen2, float lo, float hi, Contact& best )
{
	const bvhvec3 n = nrm * (1.0f / sqrtf( nrmLen2 )); // unit normal
	const float nw = Dot( n, W ), na = Dot( n, A );
	// Signed plane distance of the center: h(s) = n.dot(s W - A) = s * nw - na.
	float roots[2];
	uint32_t count = 0;
	if (fabsf( nw ) > 1e-30f)
	{
		const float s1 = ( na + 1.0f ) / nw; // h(s) = +1
		const float s2 = ( na - 1.0f ) / nw; // h(s) = -1
		if (s1 >= lo - FEAT_EPS && s1 <= hi + FEAT_EPS) roots[count++] = tinybvh_clamp( s1, lo, hi );
		if (s2 >= lo - FEAT_EPS && s2 <= hi + FEAT_EPS) roots[count++] = tinybvh_clamp( s2, lo, hi );
	}
	else if (fabsf( na ) <= 1.0f + FEAT_EPS)
	{
		// Center moves parallel to the plane within reach of it.
		roots[count++] = lo;
	}
	bool found = false;
	for (uint32_t i = 0; i < count; i++)
	{
		const float s = roots[i];
		const bvhvec3 center = W * s;
		const float h = Dot( n, center - A );
		const bvhvec3 q = center - n * h; // projection onto the triangle plane
		// Interior barycentric test: weights of B and C must be non-negative and
		// sum to at most one.
		const bvhvec3 vp = q - A;
		const float wB = Dot( Cross( vp, C - A ), nrm ) / nrmLen2;
		const float wC = Dot( Cross( B - A, vp ), nrm ) / nrmLen2;
		if (wB < -FEAT_EPS || wC < -FEAT_EPS || wB + wC > 1.0f + FEAT_EPS) continue;
		if (s < best.t - T_EPS) { best.t = s; best.point = q; found = true; }
	}
	return found;
}

// Earliest contact with a finite edge P0 -> P1. The sphere center is s * W.
//
// The closest point on the edge line to the center s*W is P0 + alpha(s) E with
// alpha(s) = (s * wE - pE) / e2. Inside the segment (alpha in [0,1]) the
// squared center-to-edge distance reduces to |s U + V0|^2; the alpha = 0 and
// alpha = 1 boundary cases coincide with the vertex tests, which run separately.
bool EdgeContact( const bvhvec3& P0, const bvhvec3& P1, const bvhvec3& W, float lo, float hi, Contact& best )
{
	const bvhvec3 E = P1 - P0;
	const float e2 = Dot( E, E );
	if (!(e2 > 1e-30f)) return false;
	const float wE = Dot( W, E ), pE = Dot( P0, E );
	const bvhvec3 U = W - E * (wE / e2);
	const bvhvec3 V0 = E * (pE / e2) - P0;
	const float a = Dot( U, U );
	const float b = 2.0f * Dot( U, V0 );
	const float c = Dot( V0, V0 ) - 1.0f;
	// Segment parameter range for which the closest point stays on the segment.
	float sLo = lo, sHi = hi;
	if (fabsf( wE ) > 1e-30f)
	{
		float r1 = pE / wE, r2 = (pE + e2) / wE;
		if (r1 > r2) { const float tmp = r1; r1 = r2; r2 = tmp; }
		sLo = tinybvh_max( sLo, r1 );
		sHi = tinybvh_min( sHi, r2 );
		if (sLo > sHi + FEAT_EPS) return false;
	}
	else if (pE > FEAT_EPS || pE < -e2 - FEAT_EPS) return false;
	bool found = false;
	if (!(a > 1e-30f))
	{
		// Center travels parallel to the edge: the distance to the line is constant.
		if (fabsf( c + 1.0f ) <= FEAT_EPS)
		{
			const float s = sLo;
			if (s < best.t - T_EPS)
			{
				const float alpha = tinybvh_clamp( (s * wE - pE) / e2, 0.0f, 1.0f );
				best.t = s; best.point = P0 + E * alpha; found = true;
			}
		}
		return found;
	}
	float s;
	if (FirstQuadraticRoot( a, b, c, sLo - FEAT_EPS, sHi + FEAT_EPS, s ))
	{
		s = tinybvh_clamp( s, sLo, sHi );
		const float alpha = tinybvh_clamp( (s * wE - pE) / e2, 0.0f, 1.0f );
		if (s < best.t - T_EPS) { best.t = s; best.point = P0 + E * alpha; found = true; }
	}
	return found;
}

// Earliest contact with a triangle vertex. The sphere center is s * W.
bool VertexContact( const bvhvec3& V, const bvhvec3& W, float lo, float hi, Contact& best )
{
	const float a = Dot( W, W );
	const float b = -2.0f * Dot( W, V );
	const float c = Length2( V ) - 1.0f;
	float s;
	if (!FirstQuadraticRoot( a, b, c, lo, hi, s )) return false;
	if (s < best.t - T_EPS) { best.t = s; best.point = V; return true; }
	return false;
}

// Full continuous leaf test against one triangle in unit sphere space.
Contact TriangleContact( const bvhvec3& A, const bvhvec3& B, const bvhvec3& C, const bvhvec3& W )
{
	Contact out;
	if (!Finite( A ) || !Finite( B ) || !Finite( C )) return out;
	const bvhvec3 E0 = B - A, E1 = C - A;
	const bvhvec3 nrm = Cross( E0, E1 );
	const float nrmLen2 = Length2( nrm );
	if (!(nrmLen2 > 1e-18f) || !std::isfinite( nrmLen2 )) return out; // finite, non-degenerate triangles only
	// Sphere already in contact at the start of the segment: report t = 0,
	// distinguishing a strict overlap from a tangential touch. This also covers
	// the stationary sphere (start center == end center).
	const bvhvec3 q0 = ClosestPointOnTriangle( bvhvec3( 0 ), A, B, C );
	const float d20 = Length2( q0 );
	if (d20 <= 1.0f + FEAT_EPS)
	{
		out.t = 0.0f;
		out.point = q0;
		out.strictOverlap = d20 < 1.0f - FEAT_EPS;
		return out;
	}
	if (Dot( W, W ) <= 1e-30f) return out; // stationary sphere, no contact
	FaceContact( A, B, C, W, nrm, nrmLen2, 0.0f, 1.0f, out );
	EdgeContact( A, B, W, 0.0f, 1.0f, out );
	EdgeContact( B, C, W, 0.0f, 1.0f, out );
	EdgeContact( C, A, W, 0.0f, 1.0f, out );
	VertexContact( A, W, 0.0f, 1.0f, out );
	VertexContact( B, W, 0.0f, 1.0f, out );
	VertexContact( C, W, 0.0f, 1.0f, out );
	return out;
}

// ----------------------------------------------------------------------------
// Instance transform: map the world-space moving sphere to a moving unit
// sphere in a linearly transformed instance space.
// ----------------------------------------------------------------------------

struct SphereFrame
{
	float L[9]; // unit-sphere map: u = L * (instance point - start center)
	float M[9]; // linear part of world -> instance (for back-projection)
	bvhvec3 P0; // instance-space start center
	bvhvec3 W;  // unit-space velocity: center(s) = s * W
	float radius;
};

// Builds the unit-sphere frame for an affine instance. The world-space sphere
// condition |A (x_i - c_i)| <= r, with A the instance's linear part, maps to a
// unit sphere under u = (A / r) (x_i - c_i); this stays exact for non-uniform
// scaling and mirrors, where the instance-space brush is an ellipsoid rather
// than a constant-radius sphere. Returns false for a non-invertible matrix.
bool BuildFrame( const bvhmat4& xf, const bvhmat4& invXf, const bvhvec3& worldStart,
	const bvhvec3& worldVel, float radius, SphereFrame& frame )
{
	const float A[9] = {
		xf[0], xf[1], xf[2],
		xf[4], xf[5], xf[6],
		xf[8], xf[9], xf[10] };
	float check[9];
	if (!Invert3( A, check )) return false; // affine matrix must be invertible
	const float M[9] = {
		invXf[0], invXf[1], invXf[2],
		invXf[4], invXf[5], invXf[6],
		invXf[8], invXf[9], invXf[10] };
	for (uint32_t i = 0; i < 9; i++)
	{
		frame.M[i] = M[i];
		frame.L[i] = A[i] / radius;
	}
	frame.radius = radius;
	frame.P0 = tinybvh_transform_point( worldStart, invXf );
	frame.W = worldVel * (1.0f / radius);
	return Finite( frame.P0 ) && Finite( frame.W );
}

// Maps a unit-sphere-space point back to instance space.
bvhvec3 BackToInstance( const SphereFrame& f, const bvhvec3& u )
{
	return f.P0 + Mul3( f.M, u ) * f.radius;
}

// ----------------------------------------------------------------------------
// Swept-sphere bounds and traversal.
// ----------------------------------------------------------------------------

struct SweptBox
{
	bvhvec3 mn, mx; // bounds of every sphere center over the segment, inflated
};

bool SweptAabbInterval( const bvhvec3& p0, const bvhvec3& vel, const bvhvec3& half,
	const bvhvec3& bmin, const bvhvec3& bmax, float& tEnter, float& tExit );

SweptBox MakeSweptBox( const bvhvec3& p0, const bvhvec3& p1, float radius )
{
	SweptBox box;
	box.mn = tinybvh_min( p0, p1 ) - bvhvec3( radius );
	box.mx = tinybvh_max( p0, p1 ) + bvhvec3( radius );
	const float infl = 2e-6f * (1.0f + fabsf( radius ) +
		tinybvh_max( tinybvh_max( fabsf( box.mx.x ), fabsf( box.mn.x ) ),
			tinybvh_max( fabsf( box.mx.y ), tinybvh_max( fabsf( box.mn.y ),
				tinybvh_max( fabsf( box.mx.z ), fabsf( box.mn.z ) ) ) )));
	box.mn = box.mn - bvhvec3( infl );
	box.mx = box.mx + bvhvec3( infl );
	return box;
}

// Strict box overlap test, matching BVHNode::Intersect but callable on a node
// pointer without colliding with the ray-intersection member name.
TINYBVH_FORCEINLINE bool BoxOverlaps( const bvhvec3& bmin, const bvhvec3& bmax,
	const bvhvec3& qmin, const bvhvec3& qmax )
{
	return qmin.x < bmax.x && qmax.x > bmin.x &&
		qmin.y < bmax.y && qmax.y > bmin.y &&
		qmin.z < bmax.z && qmax.z > bmin.z;
}

// Conservative segment-parameter interval during which a swept sphere
// overlaps an AABB. Returns false when the interval is empty.
bool SweptAabbInterval( const bvhvec3& p0, const bvhvec3& vel, float radius,
	const bvhvec3& bmin, const bvhvec3& bmax, float& tEnter, float& tExit )
{
	return SweptAabbInterval( p0, vel, bvhvec3( radius ), bmin, bmax, tEnter, tExit );
}

// Per-axis half-extent variant, used for the anisotropic instance-space
// ellipsoid that represents a world-space brush sphere under an affine map.
bool SweptAabbInterval( const bvhvec3& p0, const bvhvec3& vel, const bvhvec3& half,
	const bvhvec3& bmin, const bvhvec3& bmax, float& tEnter, float& tExit )
{
	float lo = 0.0f, hi = 1.0f;
	for (uint32_t axis = 0; axis < 3; axis++)
	{
		const float o = p0[axis], v = vel[axis];
		const float loB = bmin[axis] - half[axis], hiB = bmax[axis] + half[axis];
		if (fabsf( v ) <= 1e-30f)
		{
			if (o < loB || o > hiB) return false;
		}
		else
		{
			float t1 = (loB - o) / v, t2 = (hiB - o) / v;
			if (t1 > t2) { const float tmp = t1; t1 = t2; t2 = tmp; }
			lo = tinybvh_max( lo, t1 );
			hi = tinybvh_min( hi, t2 );
			if (lo > hi + FEAT_EPS) return false;
		}
	}
	tEnter = lo;
	tExit = hi;
	return true;
}

// Fetch triangle 'tri' from a BLAS, honoring indexed geometry.
bool FetchTriangle( const BVH& bvh, uint32_t tri, bvhvec3& a, bvhvec3& b, bvhvec3& c )
{
	if (!bvh.verts) return false;
	if (!bvh.vertIdx)
	{
		const uint32_t vi = tri * 3;
		a = bvh.verts[vi];
		b = bvh.verts[vi + 1];
		c = bvh.verts[vi + 2];
	}
	else
	{
		const uint32_t vi = tri * 3;
		a = bvh.verts[bvh.vertIdx[vi]];
		b = bvh.verts[bvh.vertIdx[vi + 1]];
		c = bvh.verts[bvh.vertIdx[vi + 2]];
	}
	return Finite( a ) && Finite( b ) && Finite( c );
}

struct GlobalBest
{
	float t = PI_FAR;
	uint32_t instance = 0;
	uint32_t primitive = 0;
	bvhvec3 unitPoint{ 0, 0, 0 };
	bvhvec3 worldPoint{ 0, 0, 0 };
	bool strictAtZero = false;
	bool valid = false;
};

// Ordering: earliest parameter wins; exact ties go to the lowest instance and
// then the lowest original triangle index.
bool BetterContact( float t, uint32_t inst, uint32_t tri, const GlobalBest& best )
{
	if (!best.valid) return true;
	if (t < best.t - T_EPS) return true;
	if (t > best.t + T_EPS) return false;
	if (inst != best.instance) return inst < best.instance;
	return tri < best.primitive;
}

// Traverse one BLAS. Node AABBs are stored in instance space, so pruning and
// the conservative swept interval are evaluated there; the ellipsoid of
// instance-space semi-axis lengths frame.half represents the world sphere.
// Triangle contact itself is solved in unit sphere space for an exact test.
bool TraverseBlas( const BVH& blas, const SphereFrame& frame, const bvhmat4& worldXf,
	uint32_t instanceId, GlobalBest& best, bool& invalid )
{
	if (blas.layout != LAYOUT_BVH || !blas.bvhNode || !blas.verts) { invalid = true; return false; }
	// Instance-space trajectory of the center and ellipsoid half extents. The
	// instance-space brush is R = r * M applied to a unit ball, whose AABB half
	// width along axis i is r times the length of row i of M.
	const bvhvec3 instVel = Mul3( frame.M, frame.W ) * frame.radius;
	bvhvec3 half;
	for (uint32_t i = 0; i < 3; i++)
	{
		const float* row = &frame.M[i * 3];
		half[i] = frame.radius * sqrtf( row[0] * row[0] + row[1] * row[1] + row[2] * row[2] );
	}
	const SweptBox box = MakeSweptBox( frame.P0, frame.P0 + instVel,
		tinybvh_max( tinybvh_max( half.x, half.y ), half.z ) );
	const BVH::BVHNode* stack[TINYBVH_STACK_SIZE];
	uint32_t stackPtr = 0;
	const BVH::BVHNode* node = &blas.bvhNode[0];
	bool any = false;
	while (true)
	{
		if (node->isLeaf())
		{
			// Conservative pruning against the current earliest parameter.
			float tEnter, tExit;
			if (SweptAabbInterval( frame.P0, instVel, half, node->aabbMin, node->aabbMax, tEnter, tExit ) &&
				tEnter <= best.t + T_EPS)
			{
				for (uint32_t i = 0; i < node->triCount; i++)
				{
					const uint32_t tri = blas.primIdx[node->leftFirst + i];
					bvhvec3 iA, iB, iC;
					if (!FetchTriangle( blas, tri, iA, iB, iC )) { invalid = true; continue; }
					const bvhvec3 uA = Mul3( frame.L, iA - frame.P0 );
					const bvhvec3 uB = Mul3( frame.L, iB - frame.P0 );
					const bvhvec3 uC = Mul3( frame.L, iC - frame.P0 );
					const Contact c = TriangleContact( uA, uB, uC, frame.W );
					if (c.t >= PI_FAR) continue;
					any = true;
					// Strict overlap is a global property of the sphere at t = 0.
					if (c.strictOverlap) best.strictAtZero = true;
					if (BetterContact( c.t, instanceId, tri, best ))
					{
						const bvhvec3 instPoint = BackToInstance( frame, c.point );
						best.t = c.t;
						best.instance = instanceId;
						best.primitive = tri;
						best.unitPoint = c.point;
						best.worldPoint = tinybvh_transform_point( instPoint, worldXf );
						best.valid = true;
					}
				}
			}
			if (stackPtr == 0) break;
			node = stack[--stackPtr];
			continue;
		}
		const BVH::BVHNode* child1 = &blas.bvhNode[node->leftFirst];
		const BVH::BVHNode* child2 = &blas.bvhNode[node->leftFirst + 1];
		const bool hit1 = child1->Intersect( box.mn, box.mx );
		const bool hit2 = child2->Intersect( box.mn, box.mx );
		if (hit1 && hit2)
		{
			// Visit the potentially earlier child first; both stay on the stack.
			float e1, x1, e2, x2;
			const bool ok1 = SweptAabbInterval( frame.P0, instVel, half, child1->aabbMin, child1->aabbMax, e1, x1 );
			const bool ok2 = SweptAabbInterval( frame.P0, instVel, half, child2->aabbMin, child2->aabbMax, e2, x2 );
			if (ok1 && ok2 && e2 < e1) { stack[stackPtr++] = child1; node = child2; }
			else { stack[stackPtr++] = child2; node = child1; }
		}
		else if (hit1) node = child1;
		else if (hit2) node = child2;
		else
		{
			if (stackPtr == 0) break;
			node = stack[--stackPtr];
		}
	}
	return any;
}

// World-space barycentric coordinates of p on triangle (a, b, c).
bvhvec3 WorldBarycentric( const bvhvec3& p, const bvhvec3& a, const bvhvec3& b, const bvhvec3& c )
{
	const bvhvec3 e0 = b - a, e1 = c - a;
	const bvhvec3 n = Cross( e0, e1 );
	const float n2 = Length2( n );
	if (!(n2 > 1e-30f)) return bvhvec3( 0 );
	const bvhvec3 vp = p - a;
	const float wB = Dot( Cross( vp, e1 ), n ) / n2;
	const float wC = Dot( Cross( e0, vp ), n ) / n2;
	return bvhvec3( 1.0f - wB - wC, wB, wC );
}

} // namespace

// ----------------------------------------------------------------------------
// Public entry point.
// ----------------------------------------------------------------------------

BrushStatus SweepBrush( const BVH& scene, const bvhvec3& startCenter, const bvhvec3& endCenter,
	float radius, BrushResult* result )
{
	if (!result) return BrushStatus::InvalidArgument;
	if (!std::isfinite( radius ) || radius <= 0.0f) return BrushStatus::InvalidArgument;
	if (!Finite( startCenter ) || !Finite( endCenter )) return BrushStatus::InvalidArgument;
	if (!scene.bvhNode) return BrushStatus::InvalidArgument;

	const bvhvec3 velocity = endCenter - startCenter;
	GlobalBest best;
	bool invalid = false;

	if (!scene.isTLAS())
	{
		// Single BLAS: normalize world space by translating to the start center
		// and dividing by the radius, so the brush becomes a unit sphere. The
		// frame must scale uniformly (L = I / r) to keep triangles and sphere in
		// one consistent coordinate system.
		SphereFrame frame;
		const float I[9] = { 1, 0, 0, 0, 1, 0, 0, 0, 1 };
		for (uint32_t i = 0; i < 9; i++)
		{
			frame.M[i] = I[i];
			frame.L[i] = I[i] / radius;
		}
		frame.P0 = startCenter;
		frame.W = velocity * (1.0f / radius);
		frame.radius = radius;
		bvhmat4 identity;
		TraverseBlas( scene, frame, identity, 0, best, invalid );
		if (invalid) return BrushStatus::InvalidArgument;
	}
	else
	{
		// Single-level TLAS: prune instances with the world-space swept box, then
		// traverse each BLAS through its own anisotropic unit-sphere frame.
		if (!scene.instList || !scene.blasList) return BrushStatus::InvalidArgument;
		const SweptBox worldBox = MakeSweptBox( startCenter, endCenter, radius );
		const BVH::BVHNode* stack[TINYBVH_STACK_SIZE];
		uint32_t stackPtr = 0;
		const BVH::BVHNode* node = &scene.bvhNode[0];
		while (true)
		{
			if (node->isLeaf())
			{
				float tEnter, tExit;
				if (SweptAabbInterval( startCenter, velocity, radius, node->aabbMin, node->aabbMax, tEnter, tExit ) &&
					tEnter <= best.t + T_EPS)
				{
					for (uint32_t i = 0; i < node->triCount; i++)
					{
						const uint32_t instId = scene.primIdx[node->leftFirst + i];
						const BLASInstance& inst = scene.instList[instId];
						if (!(inst.mask & RAY_MASK_INTERSECT_ALL)) continue;
						const BVHBase* blasBase = scene.blasList[inst.blasIdx];
						if (!blasBase || blasBase->layout != LAYOUT_BVH)
						{
							invalid = true;
							continue;
						}
						const BVH* blas = static_cast<const BVH*>(blasBase);
						if (!blas->bvhNode || !blas->verts)
						{
							invalid = true;
							continue;
						}
						// inst.aabbMin/aabbMax are the world-space bounds produced by
						// BLASInstance::Update; the BLAS root bounds are local only.
						if (!BoxOverlaps( inst.aabbMin, inst.aabbMax, worldBox.mn, worldBox.mx )) continue;
						SphereFrame frame;
						if (!BuildFrame( inst.transform, inst.invTransform, startCenter, velocity, radius, frame ))
						{
							invalid = true;
							continue;
						}
						TraverseBlas( *blas, frame, inst.transform, instId, best, invalid );
					}
				}
				if (stackPtr == 0) break;
				node = stack[--stackPtr];
				continue;
			}
			const BVH::BVHNode* child1 = &scene.bvhNode[node->leftFirst];
			const BVH::BVHNode* child2 = &scene.bvhNode[node->leftFirst + 1];
			const bool hit1 = child1->Intersect( worldBox.mn, worldBox.mx );
			const bool hit2 = child2->Intersect( worldBox.mn, worldBox.mx );
			if (hit1 && hit2) { stack[stackPtr++] = child2; node = child1; }
			else if (hit1) node = child1;
			else if (hit2) node = child2;
			else
			{
				if (stackPtr == 0) break;
				node = stack[--stackPtr];
			}
		}
		if (invalid) return BrushStatus::InvalidArgument;
	}

	if (!best.valid)
	{
		BrushResult out;
		out.status = BrushStatus::NoHit;
		*result = out;
		return BrushStatus::NoHit;
	}

	// Recompute the contact point and barycentrics on the actual world-space
	// triangle that was hit, so both share one geometric source of truth.
	bvhvec3 wA, wB, wC;
	if (!scene.isTLAS())
	{
		FetchTriangle( scene, best.primitive, wA, wB, wC );
	}
	else
	{
		const BLASInstance& inst = scene.instList[best.instance];
		const BVH* blas = static_cast<const BVH*>(scene.blasList[inst.blasIdx]);
		bvhvec3 iA, iB, iC;
		FetchTriangle( *blas, best.primitive, iA, iB, iC );
		wA = tinybvh_transform_point( iA, inst.transform );
		wB = tinybvh_transform_point( iB, inst.transform );
		wC = tinybvh_transform_point( iC, inst.transform );
	}
	const bvhvec3 bary = WorldBarycentric( best.worldPoint, wA, wB, wC );
	const bvhvec3 centerAtT = startCenter + velocity * best.t;
	bvhvec3 normal( 0 );
	bool hasNormal = false;
	const bvhvec3 outward = centerAtT - best.worldPoint;
	const float dist = Length( outward );
	if (dist > 1e-7f)
	{
		normal = outward * (1.0f / dist);
		hasNormal = true;
	}

	BrushResult out;
	out.t = best.t;
	out.instance = best.instance;
	out.primitive = best.primitive;
	out.point = best.worldPoint;
	out.barycentric = bary;
	out.normal = normal;
	out.hasNormal = hasNormal;
	out.status = best.strictAtZero ? BrushStatus::Overlap : BrushStatus::Contact;
	*result = out;
	return out.status;
}

} // namespace brush
} // namespace tinybvh
