/*
 * tiny_bvh_brush.cpp - implementation of the continuous sphere-brush sweep.
 *
 * This is the only translation unit that instantiates the TinyBVH library
 * implementation. The regression TU includes tiny_bvh_brush.h (and therefore
 * tiny_bvh.h) without defining TINYBVH_IMPLEMENTATION.
 */

#define TINYBVH_IMPLEMENTATION
#include "tiny_bvh_brush.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <limits>
#include <vector>

namespace tinybvh_brush {

namespace {

// ---------------------------------------------------------------------------
// Double-precision vector math (the BVH stores float vertices; all sweep math
// runs in double so the 2e-5 accuracy target is met with wide margin).
// ---------------------------------------------------------------------------

struct D3 {
    double x = 0.0, y = 0.0, z = 0.0;
    D3() = default;
    constexpr D3( double x_, double y_, double z_ ) : x( x_ ), y( y_ ), z( z_ ) {}
    explicit D3( const tinybvh::bvhvec3& v ) : x( v.x ), y( v.y ), z( v.z ) {}
    double& operator[]( int i ) { return i == 0 ? x : ( i == 1 ? y : z ); }
    double operator[]( int i ) const { return i == 0 ? x : ( i == 1 ? y : z ); }
};

inline D3 operator+( const D3& a, const D3& b ) { return D3( a.x + b.x, a.y + b.y, a.z + b.z ); }
inline D3 operator-( const D3& a, const D3& b ) { return D3( a.x - b.x, a.y - b.y, a.z - b.z ); }
inline D3 operator*( const D3& a, double s ) { return D3( a.x * s, a.y * s, a.z * s ); }
inline D3 operator/( const D3& a, double s ) { return D3( a.x / s, a.y / s, a.z / s ); }

inline double Dot( const D3& a, const D3& b ) { return a.x * b.x + a.y * b.y + a.z * b.z; }
inline D3 Cross( const D3& a, const D3& b )
{
    return D3( a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x );
}
inline double Length( const D3& a ) { return std::sqrt( Dot( a, a ) ); }

inline bool Finite( const D3& v )
{
    return std::isfinite( v.x ) && std::isfinite( v.y ) && std::isfinite( v.z );
}

// Apply a TinyBVH 4x4 matrix. tinybvh::bvhmat4 stores 16 floats in the same
// convention as tinybvh_transform_point: cell rows are [m00 m01 m02 m03], ...
// with the translation in cells 3, 7 and 11.
inline D3 ApplyMatrix( const tinybvh::bvhmat4& m, const D3& p )
{
    const float* c = m.cell;
    return D3(
        static_cast<double>( c[0] ) * p.x + static_cast<double>( c[1] ) * p.y +
            static_cast<double>( c[2] ) * p.z + static_cast<double>( c[3] ),
        static_cast<double>( c[4] ) * p.x + static_cast<double>( c[5] ) * p.y +
            static_cast<double>( c[6] ) * p.z + static_cast<double>( c[7] ),
        static_cast<double>( c[8] ) * p.x + static_cast<double>( c[9] ) * p.y +
            static_cast<double>( c[10] ) * p.z + static_cast<double>( c[11] ) );
}

inline bool MatrixFiniteAndInvertible( const tinybvh::bvhmat4& m )
{
    for ( int i = 0; i < 16; ++i )
        if ( !std::isfinite( m.cell[i] ) ) return false;
    // Determinant of the affine 3x3 linear part (row-major cells).
    const double det =
        m.cell[0] * ( m.cell[5] * m.cell[10] - m.cell[6] * m.cell[9] ) -
        m.cell[1] * ( m.cell[4] * m.cell[10] - m.cell[6] * m.cell[8] ) +
        m.cell[2] * ( m.cell[4] * m.cell[9] - m.cell[5] * m.cell[8] );
    return det != 0.0 && std::isfinite( det );
}

// ---------------------------------------------------------------------------
// Triangle geometry helpers
// ---------------------------------------------------------------------------

struct Triangle {
    D3 a, b, c;
};

// Barycentric coordinates of a point known to lie in the plane of the
// triangle (area-ratio / cross-product formulation). Returns weights for
// vertices a, b, c respectively; they sum to (approximately) one.
inline void Barycentric( const D3& p, const Triangle& t, double w[3] )
{
    const D3 v0 = t.b - t.a;
    const D3 v1 = t.c - t.a;
    const D3 v2 = p - t.a;
    const double d00 = Dot( v0, v0 );
    const double d01 = Dot( v0, v1 );
    const double d11 = Dot( v1, v1 );
    const double d20 = Dot( v2, v0 );
    const double d21 = Dot( v2, v1 );
    const double denom = d00 * d11 - d01 * d01;
    if ( denom == 0.0 ) { w[0] = 1.0; w[1] = 0.0; w[2] = 0.0; return; }
    const double ub = ( d11 * d20 - d01 * d21 ) / denom; // weight of b
    const double vc = ( d00 * d21 - d01 * d20 ) / denom; // weight of c
    w[1] = ub;
    w[2] = vc;
    w[0] = 1.0 - ub - vc;
}

// Closest point on a closed triangle (Ericson, Real-Time Collision Detection).
// Also returns barycentric weights of the result.
inline D3 ClosestPointOnTriangle( const D3& p, const Triangle& t, double w[3] )
{
    const D3& a = t.a;
    const D3& b = t.b;
    const D3& c = t.c;
    const D3 ab = b - a;
    const D3 ac = c - a;
    const D3 ap = p - a;
    const double d1 = Dot( ab, ap );
    const double d2 = Dot( ac, ap );
    if ( d1 <= 0.0 && d2 <= 0.0 ) { w[0] = 1.0; w[1] = 0.0; w[2] = 0.0; return a; }
    const D3 bp = p - b;
    const double d3 = Dot( ab, bp );
    const double d4 = Dot( ac, bp );
    if ( d3 >= 0.0 && d4 <= d3 ) { w[0] = 0.0; w[1] = 1.0; w[2] = 0.0; return b; }
    const double vc = d1 * d4 - d3 * d2;
    if ( vc <= 0.0 && d1 >= 0.0 && d3 <= 0.0 ) {
        const double v = d1 / ( d1 - d3 );
        w[0] = 1.0 - v; w[1] = v; w[2] = 0.0;
        return a + ab * v;
    }
    const D3 cp = p - c;
    const double d5 = Dot( ab, cp );
    const double d6 = Dot( ac, cp );
    if ( d6 >= 0.0 && d5 <= d6 ) { w[0] = 0.0; w[1] = 0.0; w[2] = 1.0; return c; }
    const double vb = d5 * d2 - d1 * d6;
    if ( vb <= 0.0 && d2 >= 0.0 && d6 <= 0.0 ) {
        const double wgt = d2 / ( d2 - d6 );
        w[0] = 1.0 - wgt; w[1] = 0.0; w[2] = wgt;
        return a + ac * wgt;
    }
    const double va = d3 * d6 - d5 * d4;
    if ( va <= 0.0 ) {
        const double wgt = ( d4 - d3 ) / ( ( d4 - d3 ) + ( d5 - d6 ) );
        w[0] = 0.0; w[1] = 1.0 - wgt; w[2] = wgt;
        return b + ( c - b ) * wgt;
    }
    const double denom = 1.0 / ( va + vb + vc );
    w[1] = vb * denom;
    w[2] = vc * denom;
    w[0] = va * denom;
    return a + ab * w[1] + ac * w[2];
}

// ---------------------------------------------------------------------------
// Continuous sphere sweep against one closed triangle.
//
// The center path is C(t) = S + t D, t in [0,1]. The earliest contact with the
// closed triangle is the minimum of the analytic first-contact times of:
//   * the triangle plane (interior contact, projection must be inside),
//   * the three edge lines (edge-segment contact, line parameter in [0,1]),
//   * the three vertices (point contact).
// Every feature is solved over the whole continuous interval; no sampling.
// ---------------------------------------------------------------------------

struct TriangleContact {
    double t = 0.0;
    D3 point;                 // closest point on the triangle at t
    double bary[3] = { 1, 0, 0 };
    bool startOverlap = false; // true iff the sphere strictly overlapped at t=0
};

struct FeatureCandidate {
    double t;
    D3 point;
};

inline bool SweepOneTriangle( const Triangle& tri, const D3& s, const D3& d,
                              double radius, TriangleContact& out )
{
    const double scale = std::max( 1.0, std::max( radius,
        std::max( Length( tri.a ), std::max( Length( tri.b ), Length( tri.c ) ) ) ) );
    const double eps = 1e-11 * scale;          // equality slack for start state
    const double rangeSnap = 1e-10;           // root accepted just outside [0,1]
    const double baryEps = 1e-9;

    // --- Start state: closest point on the triangle to C(0) = S. -------------
    double w0[3];
    const D3 q0 = ClosestPointOnTriangle( s, tri, w0 );
    const double d0 = Length( s - q0 );
    if ( d0 < radius - eps ) {
        out.t = 0.0;
        out.point = q0;
        out.bary[0] = w0[0]; out.bary[1] = w0[1]; out.bary[2] = w0[2];
        out.startOverlap = true;
        return true;
    }
    if ( std::fabs( d0 - radius ) <= eps ) {
        out.t = 0.0;
        out.point = q0;
        out.bary[0] = w0[0]; out.bary[1] = w0[1]; out.bary[2] = w0[2];
        out.startOverlap = false; // exact initial touch
        return true;
    }

    // Start is strictly clear: solve the continuous entry time per feature.
    bool have = false;
    FeatureCandidate best{ 0.0, D3() };
    auto offer = [&]( double t, const D3& q ) {
        if ( !std::isfinite( t ) ) return;
        if ( t < -rangeSnap || t > 1.0 + rangeSnap ) return;
        t = std::clamp( t, 0.0, 1.0 );
        if ( !have || t < best.t ) { have = true; best = { t, q }; }
    };

    const double d2 = Dot( d, d );

    // --- Vertex contacts: |S - P + t D|^2 = r^2 (quadratic). ----------------
    const D3 verts[3] = { tri.a, tri.b, tri.c };
    for ( const D3& p : verts ) {
        const D3 x0 = s - p;
        const double a = d2;
        const double b = 2.0 * Dot( x0, d );
        const double c = Dot( x0, x0 ) - radius * radius;
        if ( a == 0.0 ) continue; // stationary path: start state already handled
        const double disc = b * b - 4.0 * a * c;
        const double discTol = 1e-12 * std::max( 1.0, std::max( b * b, std::fabs( 4.0 * a * c ) ) );
        if ( disc < -discTol ) continue;
        const double sq = std::sqrt( std::max( 0.0, disc ) );
        const double roots[2] = { ( -b - sq ) / ( 2.0 * a ), ( -b + sq ) / ( 2.0 * a ) };
        for ( double t : roots ) offer( t, p );
    }

    // --- Edge contacts: distance from C(t) to the edge's infinite line = r. --
    const D3 edges[3][2] = { { tri.a, tri.b }, { tri.b, tri.c }, { tri.c, tri.a } };
    for ( const auto& e : edges ) {
        const D3 p0 = e[0];
        const D3 evec = e[1] - e[0];
        const double e2 = Dot( evec, evec );
        if ( e2 <= 0.0 ) continue; // degenerate edge; vertex tests still apply
        const D3 x0 = s - p0;
        const double k0 = Dot( x0, evec );
        const double kd = Dot( d, evec );
        const double x02 = Dot( x0, x0 );
        // h^2(t) = |X0 + tD|^2 - dot(X0 + tD, e)^2 / |e|^2
        const double ha = d2 - kd * kd / e2;          // >= 0 by Cauchy-Schwarz
        const double hb = 2.0 * Dot( x0, d ) - 2.0 * k0 * kd / e2;
        const double hc = x02 - k0 * k0 / e2 - radius * radius;
        if ( ha > 1e-18 * std::max( 1.0, d2 ) ) {
            const double disc = hb * hb - 4.0 * ha * hc;
            const double discTol = 1e-12 * std::max( 1.0, std::max( hb * hb, std::fabs( 4.0 * ha * hc ) ) );
            if ( disc >= -discTol ) {
                const double sq = std::sqrt( std::max( 0.0, disc ) );
                const double roots[2] = { ( -hb - sq ) / ( 2.0 * ha ), ( -hb + sq ) / ( 2.0 * ha ) };
                for ( double t : roots ) {
                    if ( t < -rangeSnap || t > 1.0 + rangeSnap ) continue;
                    const D3 ct = s + d * std::clamp( t, 0.0, 1.0 );
                    const double sl = Dot( ct - p0, evec ) / e2; // unclamped line param
                    if ( sl >= -baryEps && sl <= 1.0 + baryEps ) {
                        const double sc = std::clamp( sl, 0.0, 1.0 );
                        offer( t, p0 + evec * sc );
                    }
                }
            }
        }
        // If ha ~ 0 the center path is parallel to the edge line: the line
        // distance is constant and any entry into the segment happens at an
        // endpoint, which the vertex tests cover exactly.
    }

    // --- Face / interior contacts: signed plane distance is linear in t. ----
    D3 normal = Cross( tri.b - tri.a, tri.c - tri.a );
    const double n2 = Dot( normal, normal );
    if ( n2 > 0.0 ) {
        normal = normal / std::sqrt( n2 );
        const double sd0 = Dot( s - tri.a, normal );
        const double sdD = Dot( d, normal );
        if ( std::fabs( sdD ) > 1e-15 * scale ) {
            const double targets[2] = { radius, -radius }; // both triangle sides
            for ( double target : targets ) {
                const double t = ( target - sd0 ) / sdD;
                if ( t < -rangeSnap || t > 1.0 + rangeSnap ) continue;
                const double tc = std::clamp( t, 0.0, 1.0 );
                const D3 ct = s + d * tc;
                const double sd = Dot( ct - tri.a, normal );
                const D3 qp = ct - normal * sd; // orthogonal plane projection
                double bw[3];
                Barycentric( qp, tri, bw );
                if ( bw[0] >= -baryEps && bw[1] >= -baryEps && bw[2] >= -baryEps &&
                     std::fabs( bw[0] + bw[1] + bw[2] - 1.0 ) < 1e-8 ) {
                    offer( t, qp );
                }
            }
        }
    }

    if ( !have ) return false;

    // Recompute the true closest point on the world triangle at the winning
    // parameter so that contact point and barycentrics come from the same
    // actual triangle.
    const double t = std::clamp( best.t, 0.0, 1.0 );
    const D3 ct = s + d * t;
    double bw[3];
    const D3 q = ClosestPointOnTriangle( ct, tri, bw );
    out.t = t;
    out.point = q;
    out.bary[0] = bw[0]; out.bary[1] = bw[1]; out.bary[2] = bw[2];
    out.startOverlap = false;
    return true;
}

// ---------------------------------------------------------------------------
// BVH traversal with conservative continuous sweep culling.
// ---------------------------------------------------------------------------

struct BestHit {
    bool found = false;
    BrushResult result;
};

struct TraversalState {
    D3 s, e, d;
    double radius;
    BestHit best;

    // Ordering key for tie resolution: (t, instance id, triangle id).
    void Consider( const TriangleContact& tc, int instance, int triangle, bool startOverlap )
    {
        BrushResult cand;
        cand.status = BrushStatus::Hit;
        cand.kind = startOverlap ? BrushKind::Overlap : BrushKind::Touch;
        cand.instance = instance;
        cand.triangle = triangle;
        cand.t = tc.t;
        cand.contact[0] = tc.point.x; cand.contact[1] = tc.point.y; cand.contact[2] = tc.point.z;
        cand.bary[0] = tc.bary[0]; cand.bary[1] = tc.bary[1]; cand.bary[2] = tc.bary[2];
        const D3 center = s + d * tc.t;
        const D3 q( tc.point );
        const D3 nvec = center - q;
        const double nl = Length( nvec );
        const double normalEps = 1e-12 * std::max( 1.0,
            std::max( std::fabs( center.x ), std::max( std::fabs( center.y ), std::fabs( center.z ) ) ) );
        if ( nl > normalEps ) {
            const D3 nn = nvec / nl;
            cand.normal[0] = nn.x; cand.normal[1] = nn.y; cand.normal[2] = nn.z;
            cand.hasNormal = true;
        } else {
            cand.normal[0] = 0.0; cand.normal[1] = 0.0; cand.normal[2] = 0.0;
            cand.hasNormal = false;
        }
        cand.centerDistance = nl;
        cand.radius = radius;

        if ( !best.found ) { best.found = true; best.result = cand; return; }
        const BrushResult& cur = best.result;
        constexpr double tieEps = 1e-12;
        if ( cand.t < cur.t - tieEps ) { best.result = cand; return; }
        if ( cand.t > cur.t + tieEps ) return;
        // Simultaneous contact: instance id first, then input triangle id.
        if ( cand.instance != cur.instance ) {
            if ( cand.instance < cur.instance ) best.result = cand;
            return;
        }
        if ( cand.triangle < cur.triangle ) best.result = cand;
    }
};

// Conservative cull: the center segment over t in [0, tLimit] must intersect
// the AABB expanded by the world radius (per-axis dilation is a conservative
// superset of the sphere dilation). This is the continuous swept-sphere bound
// narrowed by the current earliest parameter.
inline bool SweepAABBMayHit( const D3& mn, const D3& mx, const TraversalState& st,
                              double tLimit, D3& entryT )
{
    double t0 = 0.0;
    double t1 = tLimit;
    const double cullEps = 1e-9;
    for ( int axis = 0; axis < 3; ++axis ) {
        const double lo = mn[axis] - st.radius;
        const double hi = mx[axis] + st.radius;
        const double so = st.s[axis];
        const double dd = st.d[axis];
        if ( std::fabs( dd ) < 1e-300 ) {
            if ( so < lo - cullEps || so > hi + cullEps ) return false;
            continue;
        }
        double ta = ( lo - so ) / dd;
        double tb = ( hi - so ) / dd;
        if ( ta > tb ) std::swap( ta, tb );
        t0 = std::max( t0, ta );
        t1 = std::min( t1, tb );
        if ( t0 > t1 + cullEps ) return false;
    }
    if ( t1 < -cullEps || t0 > tLimit + cullEps ) return false;
    entryT = D3( std::max( 0.0, t0 ), 0.0, 0.0 );
    return true;
}

inline D3 NodeWorldMin( const tinybvh::BVH::BVHNode& node, const tinybvh::bvhmat4* xf )
{
    if ( xf == nullptr ) return D3( node.aabbMin.x, node.aabbMin.y, node.aabbMin.z );
    // Transform the eight corners and take the world AABB (conservative).
    D3 mn( std::numeric_limits<double>::infinity(),
           std::numeric_limits<double>::infinity(),
           std::numeric_limits<double>::infinity() );
    const D3 bmin( node.aabbMin ), bmax( node.aabbMax );
    for ( int j = 0; j < 8; ++j ) {
        const D3 p( j & 1 ? bmax.x : bmin.x, j & 2 ? bmax.y : bmin.y, j & 4 ? bmax.z : bmin.z );
        const D3 w = ApplyMatrix( *xf, p );
        mn.x = std::min( mn.x, w.x ); mn.y = std::min( mn.y, w.y ); mn.z = std::min( mn.z, w.z );
    }
    return mn;
}

inline D3 NodeWorldMax( const tinybvh::BVH::BVHNode& node, const tinybvh::bvhmat4* xf )
{
    if ( xf == nullptr ) return D3( node.aabbMax.x, node.aabbMax.y, node.aabbMax.z );
    D3 mx( -std::numeric_limits<double>::infinity(),
           -std::numeric_limits<double>::infinity(),
           -std::numeric_limits<double>::infinity() );
    const D3 bmin( node.aabbMin ), bmax( node.aabbMax );
    for ( int j = 0; j < 8; ++j ) {
        const D3 p( j & 1 ? bmax.x : bmin.x, j & 2 ? bmax.y : bmin.y, j & 4 ? bmax.z : bmin.z );
        const D3 w = ApplyMatrix( *xf, p );
        mx.x = std::max( mx.x, w.x ); mx.y = std::max( mx.y, w.y ); mx.z = std::max( mx.z, w.z );
    }
    return mx;
}

using NodePtr = const tinybvh::BVH::BVHNode*;

// Fetch the three world-space vertices of primitive `tri` in `bvh`, optionally
// applying an instance transform. Uses the same reference resolution as the
// library traversal (primIdx -> original triangle id, vertIdx for indexed).
inline Triangle FetchWorldTriangle( const tinybvh::BVH& bvh, int tri,
                                    const tinybvh::bvhmat4* xf )
{
    D3 local[3];
    if ( bvh.vertIdx != nullptr ) {
        for ( int k = 0; k < 3; ++k ) {
            const uint32_t vi = bvh.vertIdx[ static_cast<size_t>( tri ) * 3 + k ];
            local[k] = D3( tinybvh::bvhvec3( bvh.verts[vi] ) );
        }
    } else {
        for ( int k = 0; k < 3; ++k ) {
            const uint32_t vi = static_cast<uint32_t>( tri * 3 + k );
            local[k] = D3( tinybvh::bvhvec3( bvh.verts[vi] ) );
        }
    }
    if ( xf == nullptr ) return { local[0], local[1], local[2] };
    return { ApplyMatrix( *xf, local[0] ), ApplyMatrix( *xf, local[1] ), ApplyMatrix( *xf, local[2] ) };
}

// Traverse one standard CPU BVH (a plain scene BVH or a TLAS-referenced BLAS).
// `instanceId` is the TLAS instance id, or -1 for the top-level plain BVH.
inline void TraverseBLAS( const tinybvh::BVH& bvh, int instanceId,
                          const tinybvh::bvhmat4* xf, TraversalState& st )
{
    if ( bvh.bvhNode == nullptr ) return;
    std::vector<NodePtr> stack;
    stack.reserve( 64 );
    stack.push_back( &bvh.bvhNode[0] );
    while ( !stack.empty() ) {
        const NodePtr node = stack.back();
        stack.pop_back();

        const double tLimit = st.best.found ? st.best.result.t : 1.0;
        // For an instanced BLAS the node bounds are local; cull against their
        // conservative world-space image under the instance affine.
        const D3 wmn = NodeWorldMin( *node, xf );
        const D3 wmx = NodeWorldMax( *node, xf );
        D3 entryT;
        if ( !SweepAABBMayHit( wmn, wmx, st, tLimit, entryT ) ) continue;

        if ( node->isLeaf() ) {
            for ( uint32_t i = 0; i < node->triCount; ++i ) {
                const uint32_t slot = static_cast<uint32_t>( node->leftFirst ) + i;
                const int tri = static_cast<int>( bvh.primIdx[slot] );
                const Triangle worldTri = FetchWorldTriangle( bvh, tri, xf );
                TriangleContact tc;
                if ( SweepOneTriangle( worldTri, st.s, st.d, st.radius, tc ) )
                    st.Consider( tc, instanceId, tri, tc.startOverlap );
            }
            continue;
        }

        // Internal node: the existing Wald layout stores the two children at
        // leftFirst and leftFirst+1. Visit the earlier-sweep child first so the
        // current best parameter tightens the conservative cull quickly.
        const NodePtr c1 = &bvh.bvhNode[ node->leftFirst ];
        const NodePtr c2 = &bvh.bvhNode[ node->leftFirst + 1 ];
        const D3 m1n = NodeWorldMin( *c1, xf ), m1x = NodeWorldMax( *c1, xf );
        const D3 m2n = NodeWorldMin( *c2, xf ), m2x = NodeWorldMax( *c2, xf );
        D3 e1, e2;
        const bool h1 = SweepAABBMayHit( m1n, m1x, st, tLimit, e1 );
        const bool h2 = SweepAABBMayHit( m2n, m2x, st, tLimit, e2 );
        if ( h1 && h2 ) {
            if ( e1.x <= e2.x ) { stack.push_back( c2 ); stack.push_back( c1 ); }
            else { stack.push_back( c1 ); stack.push_back( c2 ); }
        } else if ( h1 ) {
            stack.push_back( c1 );
        } else if ( h2 ) {
            stack.push_back( c2 );
        }
    }
}

// Validate scene readiness and every instance affine we may traverse.
inline bool ValidateScene( const tinybvh::BVH& scene, BrushResult& out )
{
    if ( scene.bvhNode == nullptr || scene.usedNodes == 0 ) {
        out.status = BrushStatus::InvalidArguments;
        return false;
    }
    if ( !scene.isTLAS() ) return true;

    if ( scene.instList == nullptr || scene.blasList == nullptr || scene.blasCount == 0 ) {
        out.status = BrushStatus::InvalidArguments;
        return false;
    }
    const uint32_t instCount = scene.triCount; // TLAS BuildFromBounds sets triCount = instance count
    for ( uint32_t i = 0; i < instCount; ++i ) {
        const tinybvh::BLASInstance& inst = scene.instList[i];
        if ( inst.blasIdx >= scene.blasCount ) { out.status = BrushStatus::InvalidArguments; return false; }
        const tinybvh::BVHBase* blas = scene.blasList[inst.blasIdx];
        if ( blas == nullptr || blas->layout != tinybvh::LAYOUT_BVH ) {
            out.status = BrushStatus::InvalidArguments; // only standard CPU BVH BLASes are supported
            return false;
        }
        if ( !MatrixFiniteAndInvertible( inst.transform ) ) {
            out.status = BrushStatus::InvalidArguments;
            return false;
        }
        if ( static_cast<const tinybvh::BVH*>( blas )->bvhNode == nullptr ) {
            out.status = BrushStatus::InvalidArguments;
            return false;
        }
    }
    return true;
}

inline BrushResult RunSweep( const tinybvh::BVH& scene, const D3& s, const D3& e, double radius )
{
    BrushResult invalid;
    invalid.status = BrushStatus::InvalidArguments;
    invalid.radius = radius;

    if ( !std::isfinite( radius ) || radius <= 0.0 ) return invalid;
    if ( !Finite( s ) || !Finite( e ) ) return invalid;
    if ( !ValidateScene( scene, invalid ) ) return invalid;

    TraversalState st;
    st.s = s;
    st.e = e;
    st.d = e - s;
    st.radius = radius;

    if ( !scene.isTLAS() ) {
        TraverseBLAS( scene, -1, nullptr, st );
    } else {
        // Traverse the single-level TLAS node pool in world space. TLAS leaves
        // hold instance indices in primIdx; each instance then walks its own
        // standard BVH with the instance transform applied to world bounds and
        // world triangles.
        std::vector<NodePtr> stack;
        stack.reserve( 64 );
        stack.push_back( &scene.bvhNode[0] );
        while ( !stack.empty() ) {
            const NodePtr node = stack.back();
            stack.pop_back();
            const double tLimit = st.best.found ? st.best.result.t : 1.0;
            const D3 mn( node->aabbMin ), mx( node->aabbMax );
            D3 entryT;
            if ( !SweepAABBMayHit( mn, mx, st, tLimit, entryT ) ) continue;
            if ( node->isLeaf() ) {
                for ( uint32_t i = 0; i < node->triCount; ++i ) {
                    const uint32_t slot = static_cast<uint32_t>( node->leftFirst ) + i;
                    const int instId = static_cast<int>( scene.primIdx[slot] );
                    const tinybvh::BLASInstance& inst = scene.instList[instId];
                    if ( !( inst.mask & RAY_MASK_INTERSECT_ALL ) ) continue;
                    const tinybvh::BVH& blas = *static_cast<const tinybvh::BVH*>(
                        scene.blasList[inst.blasIdx] );
                    TraverseBLAS( blas, instId, &inst.transform, st );
                }
                continue;
            }
            const NodePtr c1 = &scene.bvhNode[ node->leftFirst ];
            const NodePtr c2 = &scene.bvhNode[ node->leftFirst + 1 ];
            D3 e1, e2;
            const bool h1 = SweepAABBMayHit( D3( c1->aabbMin ), D3( c1->aabbMax ), st, tLimit, e1 );
            const bool h2 = SweepAABBMayHit( D3( c2->aabbMin ), D3( c2->aabbMax ), st, tLimit, e2 );
            if ( h1 && h2 ) {
                if ( e1.x <= e2.x ) { stack.push_back( c2 ); stack.push_back( c1 ); }
                else { stack.push_back( c1 ); stack.push_back( c2 ); }
            } else if ( h1 ) stack.push_back( c1 );
            else if ( h2 ) stack.push_back( c2 );
        }
    }

    if ( st.best.found ) return st.best.result;
    BrushResult noHit;
    noHit.status = BrushStatus::NoHit;
    noHit.radius = radius;
    return noHit;
}

} // namespace

const char* BrushStatusName( BrushStatus status )
{
    switch ( status ) {
    case BrushStatus::Hit: return "Hit";
    case BrushStatus::NoHit: return "NoHit";
    case BrushStatus::InvalidArguments: return "InvalidArguments";
    }
    return "Unknown";
}

const char* BrushKindName( BrushKind kind )
{
    switch ( kind ) {
    case BrushKind::Touch: return "Touch";
    case BrushKind::Overlap: return "Overlap";
    case BrushKind::None: return "None";
    }
    return "Unknown";
}

BrushResult SweepBrush( const tinybvh::BVH& scene, const tinybvh::bvhvec3& start,
                        const tinybvh::bvhvec3& end, double radius )
{
    return RunSweep( scene, D3( start ), D3( end ), radius );
}

BrushResult SweepBrush( const tinybvh::BVH& scene,
                        double sx, double sy, double sz,
                        double ex, double ey, double ez, double radius )
{
    return RunSweep( scene, D3( sx, sy, sz ), D3( ex, ey, ez ), radius );
}

} // namespace tinybvh_brush
