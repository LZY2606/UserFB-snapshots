/*
TinyBVH scene brush query - implementation.

This translation unit instantiates the TinyBVH library implementation and
provides BrushSweep, a continuous swept-sphere ("brush") query over the
existing CPU BVH / single-level TLAS structures. The sweep is resolved
analytically per triangle (interior, edges and vertices) over the whole
parameter interval; it never samples IntersectSphere at discrete centers.
*/

#define TINYBVH_IMPLEMENTATION
#include "tiny_bvh_brush.h"

#include <cmath>

namespace tinybvh
{

namespace brush
{

// Contacts within this window of the current earliest parameter are considered
// simultaneous; ties are then broken by (instance, triangle) index.
static constexpr double TIE_EPS = 1e-6;
// Validity slack for feature tests (barycentric / edge parameter), in double.
static constexpr double FEATURE_EPS = 1e-9;

struct dvec3
{
	double x = 0, y = 0, z = 0;
	dvec3() = default;
	dvec3( const double a, const double b, const double c ) : x( a ), y( b ), z( c ) {}
	dvec3( const bvhvec3& v ) : x( v.x ), y( v.y ), z( v.z ) {}
	double operator[]( const int32_t i ) const { return i == 0 ? x : (i == 1 ? y : z); }
};
static inline dvec3 operator+( const dvec3& a, const dvec3& b ) { return dvec3( a.x + b.x, a.y + b.y, a.z + b.z ); }
static inline dvec3 operator-( const dvec3& a, const dvec3& b ) { return dvec3( a.x - b.x, a.y - b.y, a.z - b.z ); }
static inline dvec3 operator*( const dvec3& a, const double s ) { return dvec3( a.x * s, a.y * s, a.z * s ); }
static inline double dot( const dvec3& a, const dvec3& b ) { return a.x * b.x + a.y * b.y + a.z * b.z; }
static inline dvec3 cross( const dvec3& a, const dvec3& b )
{
	return dvec3( a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x );
}
static inline double length( const dvec3& a ) { return sqrt( dot( a, a ) ); }
static inline bool finite( const dvec3& a ) { return std::isfinite( a.x ) && std::isfinite( a.y ) && std::isfinite( a.z ); }
static inline dvec3 transformPoint( const dvec3& v, const bvhmat4& T )
{
	const float* m = (const float*)&T;
	const dvec3 r(
		m[0] * v.x + m[1] * v.y + m[2] * v.z + m[3],
		m[4] * v.x + m[5] * v.y + m[6] * v.z + m[7],
		m[8] * v.x + m[9] * v.y + m[10] * v.z + m[11] );
	const double w = m[12] * v.x + m[13] * v.y + m[14] * v.z + m[15];
	return w == 1.0 ? r : r * (1.0 / w);
}

// State of a sweep in progress: the query and the best contact so far.
struct Sweep
{
	dvec3 p0, d;		// center path p0 + t * d, t in [0,1]
	double r;			// world radius
	// best contact so far
	double t = 0;
	uint32_t inst = 0, prim = 0;
	dvec3 point, normal;
	double u = 0, v = 0;
	bool overlap = false, normalValid = false, have = false;
};

static inline bool better( const Sweep& s, const double t, const uint32_t inst, const uint32_t prim )
{
	if (!s.have) return true;
	if (t < s.t - TIE_EPS) return true;
	if (t <= s.t + TIE_EPS && (inst < s.inst || (inst == s.inst && prim < s.prim))) return true;
	return false;
}

static inline void consider( Sweep& s, const double t, const dvec3& q, const double u, const double v,
	const uint32_t inst, const uint32_t prim, const bool overlap )
{
	if (t < 0.0 || t > 1.0 || !better( s, t, inst, prim )) return;
	const dvec3 n = (s.p0 + s.d * t) - q; // from the surface to the sphere center
	const double len = length( n );
	s.t = t, s.inst = inst, s.prim = prim, s.point = q, s.u = u, s.v = v;
	s.overlap = overlap, s.have = true;
	if (len > 0.0) s.normal = n * (1.0 / len), s.normalValid = true;
	else s.normal = dvec3(), s.normalValid = false; // center exactly on the surface: no valid direction
}

// Barycentric coordinates of q on the non-degenerate triangle (a, ab, ac).
static inline void barycentric( const dvec3& q, const dvec3& a, const dvec3& ab, const dvec3& ac, double& u, double& v )
{
	const dvec3 aq = q - a;
	const double d00 = dot( ab, ab ), d01 = dot( ab, ac ), d11 = dot( ac, ac );
	const double d20 = dot( aq, ab ), d21 = dot( aq, ac );
	const double denom = d00 * d11 - d01 * d01; // > 0 for a non-degenerate triangle
	u = (d11 * d20 - d01 * d21) / denom;
	v = (d00 * d21 - d01 * d20) / denom;
}

// Closest point on triangle abc to p (Christer Ericson, RTCD 5.1.5).
static dvec3 closestPointTriangle( const dvec3& p, const dvec3& a, const dvec3& b, const dvec3& c )
{
	const dvec3 ab = b - a, ac = c - a, ap = p - a;
	const double d1 = dot( ab, ap ), d2 = dot( ac, ap );
	if (d1 <= 0.0 && d2 <= 0.0) return a;
	const dvec3 bp = p - b;
	const double d3 = dot( ab, bp ), d4 = dot( ac, bp );
	if (d3 >= 0.0 && d4 <= d3) return b;
	const double vc = d1 * d4 - d3 * d2;
	if (vc <= 0.0 && d1 >= 0.0 && d3 <= 0.0) return a + ab * (d1 / (d1 - d3));
	const dvec3 cp = p - c;
	const double d5 = dot( ab, cp ), d6 = dot( ac, cp );
	if (d6 >= 0.0 && d5 <= d6) return c;
	const double vb = d5 * d2 - d1 * d6;
	if (vb <= 0.0 && d2 >= 0.0 && d6 <= 0.0) return a + ac * (d2 / (d2 - d6));
	const double va = d3 * d6 - d5 * d4;
	if (va <= 0.0 && (d4 - d3) >= 0.0 && (d5 - d6) >= 0.0)
	{
		const double w = (d4 - d3) / ((d4 - d3) + (d5 - d6));
		return b + (c - b) * w;
	}
	const double denom = 1.0 / (va + vb + vc);
	return a + ab * (vb * denom) + ac * (vc * denom);
}

// Roots of a t^2 + b t + c = 0 in [0, tMax], reported through 'accept'.
template <typename F>
static void solveQuad( const double a, const double b, const double c, const double tMax, F&& accept )
{
	if (a == 0.0)
	{
		if (b != 0.0)
		{
			const double t = -c / b;
			if (t >= 0.0 && t <= tMax) accept( t );
		}
		return;
	}
	double disc = b * b - 4.0 * a * c;
	if (disc < 0.0)
	{
		// tolerate a slightly negative discriminant: a tangent contact
		if (disc >= -1e-9 * (b * b + fabs( 4.0 * a * c ))) disc = 0.0;
		else return;
	}
	const double root = sqrt( disc );
	const double q = -0.5 * (b + (b >= 0.0 ? root : -root));
	double t0, t1;
	if (q != 0.0) t0 = q / a, t1 = c / q;
	else t0 = t1 = -0.5 * b / a;
	if (t0 >= 0.0 && t0 <= tMax) accept( t0 );
	if (t1 != t0 && t1 >= 0.0 && t1 <= tMax) accept( t1 );
}

// Earliest contact of the moving sphere with a single world-space triangle,
// continuous over the whole interval: interior, edges and vertices.
static void sweepTriangle( Sweep& s, const dvec3& A, const dvec3& B, const dvec3& C,
	const uint32_t inst, const uint32_t prim )
{
	if (!finite( A ) || !finite( B ) || !finite( C )) return; // only finite triangles are supported
	const dvec3 ab = B - A, ac = C - A;
	const dvec3 N = cross( ab, ac );
	const double lenN = length( N );
	if (lenN == 0.0) return; // degenerate triangle: unsupported, skipped
	const dvec3 n = N * (1.0 / lenN);
	const double r = s.r;
	// Already in contact at t = 0? Then nothing can be earlier.
	const dvec3 q0 = closestPointTriangle( s.p0, A, B, C );
	const double dist0 = length( s.p0 - q0 );
	if (dist0 <= r)
	{
		double u, v;
		barycentric( q0, A, ab, ac, u, v );
		consider( s, 0.0, q0, u, v, inst, prim, dist0 < r /* strict overlap vs. mere touch */ );
		return;
	}
	const double dd = dot( s.d, s.d );
	if (dd == 0.0) return; // stationary sphere, and it did not touch
	const double tMax = s.have ? (s.t + TIE_EPS < 1.0 ? s.t + TIE_EPS : 1.0) : 1.0;
	// Triangle interior: contact when the (signed) plane distance equals +/-r. Both
	// faces can be contacted.
	const double s0 = dot( n, s.p0 - A ), dn = dot( n, s.d );
	if (dn != 0.0)
	{
		for (int sign = -1; sign <= 1; sign += 2)
		{
			const double t = ((double)sign * r - s0) / dn;
			if (t < 0.0 || t > tMax) continue;
			const dvec3 q = (s.p0 + s.d * t) - n * ((double)sign * r);
			double u, v;
			barycentric( q, A, ab, ac, u, v );
			if (u >= -FEATURE_EPS && v >= -FEATURE_EPS && u + v <= 1.0 + FEATURE_EPS)
				consider( s, t, q, u, v, inst, prim, false );
		}
	}
	// Edges: distance between the moving center and the edge segment equals r.
	const dvec3 V[3] = { A, B, C };
	for (int e = 0; e < 3; e++)
	{
		const dvec3 E = V[(e + 1) % 3] - V[e];
		const double ee = dot( E, E );
		if (ee == 0.0) continue;
		const dvec3 w0 = s.p0 - V[e];
		const double dE = dot( s.d, E ), wE = dot( w0, E );
		const double a = dd - dE * dE / ee;
		const double b = 2.0 * (dot( w0, s.d ) - wE * dE / ee);
		const double c = dot( w0, w0 ) - wE * wE / ee - r * r;
		solveQuad( a, b, c, tMax, [&]( const double t )
		{
			double h = (wE + t * dE) / ee; // edge parameter at time t
			if (h < -FEATURE_EPS || h > 1.0 + FEATURE_EPS) return;
			h = h < 0.0 ? 0.0 : (h > 1.0 ? 1.0 : h);
			const dvec3 q = V[e] + E * h;
			double u, v;
			barycentric( q, A, ab, ac, u, v );
			consider( s, t, q, u, v, inst, prim, false );
		} );
	}
	// Vertices: distance between the moving center and the vertex equals r.
	for (int i = 0; i < 3; i++)
	{
		const dvec3 w0 = s.p0 - V[i];
		const double b = 2.0 * dot( w0, s.d );
		const double c = dot( w0, w0 ) - r * r;
		solveQuad( dd, b, c, tMax, [&]( const double t )
		{
			double u, v;
			barycentric( V[i], A, ab, ac, u, v );
			consider( s, t, V[i], u, v, inst, prim, false );
		} );
	}
}

// Entry parameter of the segment p0 + t d, t in [0, tMax], into an AABB, or -1.
// Conservative continuous bound for the swept sphere against a node: the sphere
// can only touch content of a box while the center is inside the box grown by r.
static double segmentBoxEntry( const dvec3& p0, const dvec3& d, const dvec3& mn, const dvec3& mx, const double tMax )
{
	double t0 = 0.0, t1 = tMax;
	for (int32_t a = 0; a < 3; a++)
	{
		const double o = p0[a], dd = d[a];
		if (dd == 0.0)
		{
			if (o < mn[a] || o > mx[a]) return -1.0;
			continue;
		}
		const double inv = 1.0 / dd;
		double ta = (mn[a] - o) * inv, tb = (mx[a] - o) * inv;
		if (ta > tb) { const double tmp = ta; ta = tb; tb = tmp; }
		if (ta > t0) t0 = ta;
		if (tb < t1) t1 = tb;
		if (t0 > t1) return -1.0;
	}
	return t0;
}

// World-space bounds of a BLAS node, under the optional instance transform.
static inline void nodeWorldBounds( const BVH::BVHNode& node, const bvhmat4* xf, dvec3& mn, dvec3& mx )
{
	if (!xf)
	{
		mn = dvec3( node.aabbMin ), mx = dvec3( node.aabbMax );
		return;
	}
	mn = dvec3( 1e300, 1e300, 1e300 ), mx = dvec3( -1e300, -1e300, -1e300 );
	for (int32_t i = 0; i < 8; i++)
	{
		const dvec3 corner(
			i & 1 ? node.aabbMax.x : node.aabbMin.x,
			i & 2 ? node.aabbMax.y : node.aabbMin.y,
			i & 4 ? node.aabbMax.z : node.aabbMin.z );
		const dvec3 w = transformPoint( corner, *xf );
		mn.x = mn.x < w.x ? mn.x : w.x, mn.y = mn.y < w.y ? mn.y : w.y, mn.z = mn.z < w.z ? mn.z : w.z;
		mx.x = mx.x > w.x ? mx.x : w.x, mx.y = mx.y > w.y ? mx.y : w.y, mx.z = mx.z > w.z ? mx.z : w.z;
	}
}

static inline double nodeEntry( const BVH::BVHNode& node, const bvhmat4* xf, const Sweep& s )
{
	dvec3 mn, mx;
	nodeWorldBounds( node, xf, mn, mx );
	const double tMax = s.have ? (s.t + TIE_EPS < 1.0 ? s.t + TIE_EPS : 1.0) : 1.0;
	const dvec3 r( s.r, s.r, s.r );
	return segmentBoxEntry( s.p0, s.d, mn - r, mx + r, tMax );
}

// Sweep one BLAS; 'xf' is the instance transform (nullptr for a plain scene BVH).
static void sweepBlas( const BVH& blas, const bvhmat4* xf, const uint32_t inst, Sweep& s )
{
	const BVH::BVHNode* nodes = blas.bvhNode;
	if (nodeEntry( nodes[0], xf, s ) < 0.0) return;
	const BVH::BVHNode* stack[TINYBVH_STACK_SIZE];
	uint32_t stackPtr = 0;
	const BVH::BVHNode* node = &nodes[0];
	while (1)
	{
		if (node->isLeaf())
		{
			for (uint32_t i = 0; i < node->triCount; i++)
			{
				const uint32_t pi = blas.primIdx[node->leftFirst + i];
				bvhvec3 a, b, c;
				if (!blas.vertIdx)
				{
					const uint32_t v = pi * 3;
					a = blas.verts[v], b = blas.verts[v + 1], c = blas.verts[v + 2];
				}
				else
				{
					const uint32_t v = pi * 3;
					a = blas.verts[blas.vertIdx[v]], b = blas.verts[blas.vertIdx[v + 1]], c = blas.verts[blas.vertIdx[v + 2]];
				}
				dvec3 A( a ), B( b ), C( c );
				if (xf) A = transformPoint( A, *xf ), B = transformPoint( B, *xf ), C = transformPoint( C, *xf );
				sweepTriangle( s, A, B, C, inst, pi );
			}
			if (stackPtr == 0) break;
			node = stack[--stackPtr];
			continue;
		}
		const BVH::BVHNode* child1 = &nodes[node->leftFirst];
		const BVH::BVHNode* child2 = &nodes[node->leftFirst + 1];
		const double e1 = nodeEntry( *child1, xf, s );
		const double e2 = nodeEntry( *child2, xf, s );
		if (e1 >= 0.0 && e2 >= 0.0)
		{
			if (e1 <= e2) { stack[stackPtr++] = child2; node = child1; }
			else { stack[stackPtr++] = child1; node = child2; }
		}
		else if (e1 >= 0.0) node = child1;
		else if (e2 >= 0.0) node = child2;
		else
		{
			if (stackPtr == 0) break;
			node = stack[--stackPtr];
		}
	}
}

static bool finiteVec( const bvhvec3& v )
{
	return tinybvh_isfinite( v.x ) && tinybvh_isfinite( v.y ) && tinybvh_isfinite( v.z );
}

// Determinant of the linear part of an affine matrix; 0 means non-invertible.
static double linearDet( const bvhmat4& T )
{
	const float* m = (const float*)&T;
	return (double)m[0] * ((double)m[5] * m[10] - (double)m[6] * m[9])
		- (double)m[1] * ((double)m[4] * m[10] - (double)m[6] * m[8])
		+ (double)m[2] * ((double)m[4] * m[9] - (double)m[5] * m[8]);
}

static bool validTransform( const bvhmat4& T )
{
	const float* m = (const float*)&T;
	for (int i = 0; i < 16; i++) if (!tinybvh_isfinite( m[i] )) return false;
	return linearDet( T ) != 0.0;
}

} // namespace brush

BrushStatus BrushSweep( const BVH& scene, const bvhvec3& from, const bvhvec3& to, const float radius, BrushHit& hit )
{
	using namespace brush;
	// Parameter validation: invalid input is distinct from a valid miss.
	if (!tinybvh_isfinite( radius ) || !(radius > 0.0f)) return BrushStatus::Invalid;
	if (!finiteVec( from ) || !finiteVec( to )) return BrushStatus::Invalid;
	if (!scene.bvhNode) return BrushStatus::Invalid;
	Sweep s;
	s.p0 = dvec3( from ), s.d = dvec3( to ) - dvec3( from ), s.r = radius;
	if (scene.isTLAS())
	{
		// Single-level TLAS: traverse world-space instance bounds, then sweep each
		// reached BLAS under its instance transform. The world sphere is never
		// recast as a same-radius sphere in instance space: triangles and node
		// bounds are mapped to world space instead, which stays correct for
		// non-uniform scaling and mirroring.
		if (!scene.instList || !scene.blasList) return BrushStatus::Invalid;
		if (nodeEntry( scene.bvhNode[0], nullptr, s ) < 0.0) return BrushStatus::Miss;
		const BVH::BVHNode* stack[TINYBVH_STACK_SIZE];
		uint32_t stackPtr = 0;
		const BVH::BVHNode* node = &scene.bvhNode[0];
		while (1)
		{
			if (node->isLeaf())
			{
				for (uint32_t i = 0; i < node->triCount; i++)
				{
					const uint32_t instIdx = scene.primIdx[node->leftFirst + i];
					const BLASInstance& inst = scene.instList[instIdx];
					const BVHBase* blasBase = scene.blasList[inst.blasIdx];
					if (!blasBase || blasBase->layout != LAYOUT_BVH) return BrushStatus::Invalid;
					if (!validTransform( inst.transform )) return BrushStatus::Invalid;
					const BVH* blas = (const BVH*)blasBase;
					if (!blas->verts || !blas->bvhNode) return BrushStatus::Invalid;
					// conservative per-instance cull on its stored world bounds
					const double tMax = s.have ? (s.t + TIE_EPS < 1.0 ? s.t + TIE_EPS : 1.0) : 1.0;
					const dvec3 r( s.r, s.r, s.r );
					if (segmentBoxEntry( s.p0, s.d, dvec3( inst.aabbMin ) - r, dvec3( inst.aabbMax ) + r, tMax ) < 0.0) continue;
					sweepBlas( *blas, &inst.transform, instIdx, s );
				}
				if (stackPtr == 0) break;
				node = stack[--stackPtr];
				continue;
			}
			const BVH::BVHNode* child1 = &scene.bvhNode[node->leftFirst];
			const BVH::BVHNode* child2 = &scene.bvhNode[node->leftFirst + 1];
			const double e1 = nodeEntry( *child1, nullptr, s );
			const double e2 = nodeEntry( *child2, nullptr, s );
			if (e1 >= 0.0 && e2 >= 0.0)
			{
				if (e1 <= e2) { stack[stackPtr++] = child2; node = child1; }
				else { stack[stackPtr++] = child1; node = child2; }
			}
			else if (e1 >= 0.0) node = child1;
			else if (e2 >= 0.0) node = child2;
			else
			{
				if (stackPtr == 0) break;
				node = stack[--stackPtr];
			}
		}
	}
	else
	{
		if (!scene.verts) return BrushStatus::Invalid;
		sweepBlas( scene, nullptr, 0, s );
	}
	if (!s.have) return BrushStatus::Miss;
	hit.t = (float)s.t;
	hit.point = bvhvec3( (float)s.point.x, (float)s.point.y, (float)s.point.z );
	hit.normal = bvhvec3( (float)s.normal.x, (float)s.normal.y, (float)s.normal.z );
	hit.u = (float)s.u, hit.v = (float)s.v;
	hit.prim = s.prim, hit.inst = s.inst;
	hit.overlap = s.overlap, hit.normalValid = s.normalValid;
	return BrushStatus::Hit;
}

} // namespace tinybvh
