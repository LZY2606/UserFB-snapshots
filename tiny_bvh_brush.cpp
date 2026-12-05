/*
 * tiny_bvh_brush.cpp - implementation of the continuous sphere-brush sweep.
 *
 * This is the only translation unit that instantiates the TinyBVH library
 * implementation (TINYBVH_IMPLEMENTATION). The public entry is declared in
 * tiny_bvh_brush.h; checks/brush_sweep.cpp includes only the declaration header.
 *
 * Strategy
 * --------
 * The existing tinybvh::BVH node pools / primIdx reference ids /
 * BLASInstance transforms are traversed directly. No acceleration structure
 * is rebuilt.
 *
 *  - A standalone BVH is traversed with an identity frame: brush coordinates
 *    are the BVH vertex space (the editor world for a plain mesh).
 *  - A TLAS is traversed at the top level (world-space node AABBs). At a TLAS
 *    leaf each referenced instance's BLAS is traversed with the instance
 *    transform: every local triangle vertex is mapped to world space and the
 *    exact sweep is solved against the world triangle with the true world
 *    radius. A non-uniform scale or mirror therefore never turns the world
 *    sphere into a same-radius sphere in instance space.
 *
 * Branch pruning uses a conservative continuous bound: for a node AABB the
 * radius-expanded componentwise box contains every center position at which
 * the sphere can touch a triangle inside the node; the slab entry parameter
 * into that box is a lower bound on the node's earliest contact. Nodes whose
 * lower bound is past the current best parameter are skipped (with a small
 * numeric margin).
 *
 * Leaf test: for one triangle the earliest contact over t in [0,1] is found
 * by solving the distance-to-feature equations of the whole triangle:
 *   - supporting plane (interior contact, linear signed-distance equation),
 *   - the three edges as infinite lines with quadratic distance equations
 *     (the closest-point-on-triangle validation enforces the segment region),
 *   - the three vertices (quadratic sphere/point equation).
 * Every candidate root is checked against the actual closest point on the
 * triangle at that parameter, so supporting-line roots outside the feature
 * region are rejected. Roots are tried in increasing order.
 *
 * At t == 0 the true distance from the start center to the closed triangle
 * decides between an already-overlapping sphere (status Overlap, t = 0) and an
 * exact start tangency (Touch, t = 0).
 */

#define TINYBVH_IMPLEMENTATION
#include "tiny_bvh_brush.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <vector>

namespace {

constexpr double kTimeEps = 1e-9;       // parameter tie / pruning margin
constexpr int kRootCount = 32;

struct D3
{
    double x = 0.0, y = 0.0, z = 0.0;
    D3() = default;
    constexpr D3( double ax, double ay, double az ) : x( ax ), y( ay ), z( az ) {}
    explicit D3( const tinybvh::bvhvec3& v ) : x( double( v.x ) ), y( double( v.y ) ), z( double( v.z ) ) {}
    explicit D3( const tinybvh::bvhvec4& v ) : x( double( v.x ) ), y( double( v.y ) ), z( double( v.z ) ) {}
    double& operator[]( int i ) { return i == 0 ? x : ( i == 1 ? y : z ); }
    double operator[]( int i ) const { return i == 0 ? x : ( i == 1 ? y : z ); }
};

inline D3 operator+( const D3& a, const D3& b ) { return D3( a.x + b.x, a.y + b.y, a.z + b.z ); }
inline D3 operator-( const D3& a, const D3& b ) { return D3( a.x - b.x, a.y - b.y, a.z - b.z ); }
inline D3 operator*( const D3& a, double s ) { return D3( a.x * s, a.y * s, a.z * s ); }
inline double Dot( const D3& a, const D3& b ) { return a.x * b.x + a.y * b.y + a.z * b.z; }
inline D3 Cross( const D3& a, const D3& b )
{
    return D3( a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x );
}
inline double Length( const D3& a ) { return std::sqrt( Dot( a, a ) ); }
inline bool Finite( const D3& a ) { return std::isfinite( a.x ) && std::isfinite( a.y ) && std::isfinite( a.z ); }

// Row-major affine 4x4 (the layout used by tinybvh::bvhmat4 /
// tinybvh_transform_point): element m[r][c] = m[4*r+c], translation in
// m[3], m[7], m[11].
struct DMat4
{
    double m[16] = { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1 };
};

inline DMat4 MakeMatrix( const tinybvh::bvhmat4& src )
{
    DMat4 r;
    for ( int i = 0; i < 16; ++i ) r.m[i] = double( src.cell[i] );
    return r;
}

inline D3 TransformPoint( const DMat4& M, const D3& v )
{
    const double* t = M.m;
    D3 r( t[0] * v.x + t[1] * v.y + t[2] * v.z + t[3],
          t[4] * v.x + t[5] * v.y + t[6] * v.z + t[7],
          t[8] * v.x + t[9] * v.y + t[10] * v.z + t[11] );
    const double w = t[12] * v.x + t[13] * v.y + t[14] * v.z + t[15];
    if ( w != 1.0 && w != 0.0 ) r = r * ( 1.0 / w );
    return r;
}

// Axis-aligned world bounds of an axis-aligned local box under an affine map.
inline void TransformAABB( const DMat4& M, const D3& bmin, const D3& bmax, D3& outMin, D3& outMax )
{
    const double* t = M.m;
    outMin = D3( std::numeric_limits<double>::infinity(),
                 std::numeric_limits<double>::infinity(),
                 std::numeric_limits<double>::infinity() );
    outMax = D3( -std::numeric_limits<double>::infinity(),
                 -std::numeric_limits<double>::infinity(),
                 -std::numeric_limits<double>::infinity() );
    for ( int r = 0; r < 3; ++r )
    {
        double lo = t[4 * r + 3], hi = t[4 * r + 3];
        for ( int c = 0; c < 3; ++c )
        {
            const double a = t[4 * r + c];
            const double p = a * bmin[c], q = a * bmax[c];
            lo += std::min( p, q );
            hi += std::max( p, q );
        }
        outMin[r] = lo;
        outMax[r] = hi;
    }
}

inline bool MatrixUsable( const DMat4& M )
{
    for ( double v : M.m ) if ( !std::isfinite( v ) ) return false;
    // Determinant of the linear 3x3 part: the affine map is reversible iff it
    // is non-zero (translation does not affect invertibility).
    const double* t = M.m;
    const double det =
        t[0] * ( t[5] * t[10] - t[6] * t[9] ) -
        t[1] * ( t[4] * t[10] - t[6] * t[8] ) +
        t[2] * ( t[4] * t[9] - t[5] * t[8] );
    return std::isfinite( det ) && det != 0.0;
}

// Closest point on a closed triangle to p (Ericson, Real-Time Collision
// Detection), together with barycentric weights (w0,w1,w2) for vertices
// A,B,C such that q = w0*A + w1*B + w2*C.
inline double ClosestPointTriangle( const D3& p, const D3& a, const D3& b, const D3& c,
                                    D3& q, std::array<double, 3>& bary )
{
    const D3 ab = b - a, ac = c - a, ap = p - a;
    const double d1 = Dot( ab, ap ), d2 = Dot( ac, ap );
    if ( d1 <= 0.0 && d2 <= 0.0 )
    {
        q = a; bary = { 1.0, 0.0, 0.0 };
        return Dot( p - a, p - a );
    }
    const D3 bp = p - b;
    const double d3 = Dot( ab, bp ), d4 = Dot( ac, bp );
    if ( d3 >= 0.0 && d4 <= d3 )
    {
        q = b; bary = { 0.0, 1.0, 0.0 };
        return Dot( p - b, p - b );
    }
    const double vc = d1 * d4 - d3 * d2;
    if ( vc <= 0.0 && d1 >= 0.0 && d3 <= 0.0 )
    {
        const double v = d1 / ( d1 - d3 );
        q = a + ab * v; bary = { 1.0 - v, v, 0.0 };
        return Dot( p - q, p - q );
    }
    const D3 cp = p - c;
    const double d5 = Dot( ab, cp ), d6 = Dot( ac, cp );
    if ( d6 >= 0.0 && d5 <= d6 )
    {
        q = c; bary = { 0.0, 0.0, 1.0 };
        return Dot( p - c, p - c );
    }
    const double vb = d5 * d2 - d1 * d6;
    if ( vb <= 0.0 && d2 >= 0.0 && d6 <= 0.0 )
    {
        const double w = d2 / ( d2 - d6 );
        q = a + ac * w; bary = { 1.0 - w, 0.0, w };
        return Dot( p - q, p - q );
    }
    const double va = d3 * d6 - d5 * d4;
    if ( va <= 0.0 && ( d4 - d3 ) >= 0.0 && ( d5 - d6 ) >= 0.0 )
    {
        const double w = ( d4 - d3 ) / ( ( d4 - d3 ) + ( d5 - d6 ) );
        q = b + ( c - b ) * w; bary = { 0.0, 1.0 - w, w };
        return Dot( p - q, p - q );
    }
    const double denom = 1.0 / ( va + vb + vc );
    const double v = vb * denom, w = vc * denom;
    q = a + ab * v + ac * w;
    bary = { 1.0 - v - w, v, w };
    return Dot( p - q, p - q );
}

struct TriContact
{
    bool valid = false;
    tinybvh::BrushContactKind kind = tinybvh::BrushContactKind::None;
    double t = 0.0;
    D3 point;
    std::array<double, 3> bary = { 0.0, 0.0, 0.0 };
    D3 normal;
    bool normalValid = false;
    double centerDistance = 0.0;
};

inline void AddRoot( std::array<double, kRootCount>& roots, int& count, double t )
{
    if ( !std::isfinite( t ) ) return;
    if ( t < -1e-12 || t > 1.0 + 1e-12 ) return;
    t = std::clamp( t, 0.0, 1.0 );
    if ( count < int( roots.size() ) ) roots[count++] = t;
}

// Append the real roots of a*t^2 + b*t + c = 0 inside [0,1].
inline void AddQuadraticRoots( double a, double b, double c,
                               std::array<double, kRootCount>& roots, int& count )
{
    if ( !( std::isfinite( a ) && std::isfinite( b ) && std::isfinite( c ) ) ) return;
    const double scale = std::max( 1.0, std::max( std::fabs( b ), std::fabs( c ) ) );
    if ( std::fabs( a ) < 1e-18 * scale )
    {
        if ( std::fabs( b ) > 1e-300 ) AddRoot( roots, count, -c / b );
        return;
    }
    const double disc = b * b - 4.0 * a * c;
    const double discScale = b * b + std::fabs( 4.0 * a * c ) + 1e-300;
    if ( disc < -1e-12 * discScale ) return;
    const double sq = std::sqrt( std::max( 0.0, disc ) );
    // Stable quadratic formula (q-form), avoiding cancellation.
    const double q = -0.5 * ( b + ( b >= 0.0 ? sq : -sq ) );
    if ( std::fabs( q ) < 1e-300 )
    {
        AddRoot( roots, count, -b / ( 2.0 * a ) );
        return;
    }
    AddRoot( roots, count, q / a );
    AddRoot( roots, count, c / q );
}

// Earliest continuous sphere/triangle contact for one world-space triangle.
inline TriContact SweepTriangle( const D3& O, const D3& D, double R,
                                 const D3& A, const D3& B, const D3& C )
{
    TriContact result;
    if ( !( Finite( O ) && Finite( D ) && Finite( A ) && Finite( B ) && Finite( C ) &&
            std::isfinite( R ) && R > 0.0 ) )
        return result;

    const D3 ab = B - A, ac = C - A;
    const D3 faceN = Cross( ab, ac );
    const double area2 = Dot( faceN, faceN ); // twice the area squared
    if ( !( area2 > 0.0 ) ) return result;     // finite, non-degenerate triangles only

    double coordScale = std::max( 1.0, R );
    for ( const D3* p : { &O, &A, &B, &C } )
        coordScale = std::max( coordScale, std::max( std::fabs( p->x ), std::max( std::fabs( p->y ), std::fabs( p->z ) ) ) );
    const double startTol = 1e-10 * coordScale;
    const double rootTol = 1e-9 * coordScale;

    // Relation at the interval start.
    D3 q0;
    std::array<double, 3> bary0;
    const double d0sq = ClosestPointTriangle( O, A, B, C, q0, bary0 );
    const double d0 = std::sqrt( d0sq );
    if ( d0 < R - startTol )
    {
        result.valid = true;
        result.kind = tinybvh::BrushContactKind::Overlap;
        result.t = 0.0;
        result.point = q0;
        result.bary = bary0;
        result.centerDistance = d0;
        const D3 delta = O - q0;
        const double dl = Length( delta );
        if ( dl > 1e-12 * coordScale ) { result.normal = delta * ( 1.0 / dl ); result.normalValid = true; }
        return result;
    }
    if ( std::fabs( d0 - R ) <= startTol )
    {
        result.valid = true;
        result.kind = tinybvh::BrushContactKind::Touch;
        result.t = 0.0;
        result.point = q0;
        result.bary = bary0;
        result.centerDistance = d0;
        const D3 delta = O - q0;
        const double dl = Length( delta );
        if ( dl > 1e-12 * coordScale ) { result.normal = delta * ( 1.0 / dl ); result.normalValid = true; }
        return result;
    }

    // Start is strictly outside: enumerate every feature boundary time.
    std::array<double, kRootCount> roots{};
    int nr = 0;

    // 1) Supporting plane: unit normal, signed distance s(t) = k0 + kd*t.
    const D3 n = faceN * ( 1.0 / std::sqrt( area2 ) );
    const double k0 = Dot( n, O - A );
    const double kd = Dot( n, D );
    if ( std::fabs( kd ) > 1e-300 )
    {
        AddRoot( roots, nr, ( R - k0 ) / kd );
        AddRoot( roots, nr, ( -R - k0 ) / kd );
    }

    // 2) Edges: squared distance from C(t) to the edge's supporting line.
    const D3 edges[3][2] = { { A, B }, { B, C }, { C, A } };
    for ( const auto& e : edges )
    {
        const D3 e0 = e[0], e1 = e[1];
        const D3 ed = e1 - e0;
        const double elen2 = Dot( ed, ed );
        if ( !( elen2 > 0.0 ) ) continue;
        const D3 w = O - e0;
        const double dd = Dot( D, D );
        const double de = Dot( D, ed );
        const double we = Dot( w, ed );
        const double wd = Dot( w, D );
        const double ww = Dot( w, w );
        const double Aq = dd - de * de / elen2;
        const double Bq = 2.0 * ( wd - we * de / elen2 );
        const double Cq = ww - we * we / elen2 - R * R;
        AddQuadraticRoots( Aq, Bq, Cq, roots, nr );
    }

    // 3) Vertices: |C(t) - V|^2 = R^2.
    const D3 verts[3] = { A, B, C };
    for ( const D3& v : verts )
    {
        const D3 w = O - v;
        AddQuadraticRoots( Dot( D, D ), 2.0 * Dot( D, w ), Dot( w, w ) - R * R, roots, nr );
    }

    std::sort( roots.begin(), roots.begin() + nr );
    for ( int i = 0; i < nr; ++i )
    {
        const double t = roots[i];
        const D3 center = O + D * t;
        D3 q;
        std::array<double, 3> bary;
        const double dsq = ClosestPointTriangle( center, A, B, C, q, bary );
        const double d = std::sqrt( dsq );
        // The root belongs to a supporting element; the true triangle distance
        // must equal R (within numeric noise). This also rejects roots of
        // supporting lines whose closest point is outside the feature region.
        if ( std::fabs( d - R ) > rootTol ) continue;

        result.valid = true;
        result.kind = tinybvh::BrushContactKind::Touch;
        result.t = t;
        result.point = q;
        result.bary = bary;
        result.centerDistance = d;
        const D3 delta = center - q;
        const double dl = Length( delta );
        if ( dl > 1e-12 * coordScale ) { result.normal = delta * ( 1.0 / dl ); result.normalValid = true; }
        return result;
    }
    return result;
}

// Earliest t in [0,1] at which the moving center enters the AABB expanded by
// R on every side (a conservative superset of the R-neighbourhood of the box).
// Returns +infinity when the segment never enters the expanded box.
inline double AABBEntryTime( const D3& bmin, const D3& bmax, const D3& O, const D3& D, double R )
{
    const D3 lo = bmin - D3( R, R, R );
    const D3 hi = bmax + D3( R, R, R );
    double tEnter = 0.0, tExit = 1.0;
    for ( int a = 0; a < 3; ++a )
    {
        const double o = O[a], d = D[a], l = lo[a], h = hi[a];
        if ( std::fabs( d ) < 1e-300 )
        {
            if ( o < l || o > h ) return std::numeric_limits<double>::infinity();
        }
        else
        {
            double ta = ( l - o ) / d, tb = ( h - o ) / d;
            if ( ta > tb ) std::swap( ta, tb );
            tEnter = std::max( tEnter, ta );
            tExit = std::min( tExit, tb );
            if ( tEnter > tExit + 1e-12 ) return std::numeric_limits<double>::infinity();
        }
    }
    if ( tExit < 0.0 || tEnter > 1.0 ) return std::numeric_limits<double>::infinity();
    return std::clamp( tEnter, 0.0, 1.0 );
}

struct BestCandidate
{
    TriContact contact;
    int32_t instance = -1;
    int32_t triangle = -1;
    bool exists = false;
};

struct BrushContext
{
    D3 O, D;
    double R = 1.0;
    BestCandidate best;
};

inline void Consider( BrushContext& ctx, const TriContact& tc, int32_t instance, int32_t triangle )
{
    if ( !tc.valid ) return;
    if ( !ctx.best.exists )
    {
        ctx.best = BestCandidate{ tc, instance, triangle, true };
        return;
    }
    const double dt = tc.t - ctx.best.contact.t;
    if ( dt < -kTimeEps )
    {
        ctx.best = BestCandidate{ tc, instance, triangle, true };
    }
    else if ( dt <= kTimeEps )
    {
        // Simultaneous contact: smallest instance id, then input triangle id.
        if ( instance < ctx.best.instance ||
             ( instance == ctx.best.instance && triangle < ctx.best.triangle ) )
        {
            ctx.best = BestCandidate{ tc, instance, triangle, true };
        }
    }
}

struct StackEntry
{
    uint32_t node;
    double tLo;
};

// Walk a standard Wald-layout CPU BVH whose leaves reference triangles.
// M == nullptr means the pool is already in world/brush space (standalone BVH);
// otherwise every node bound and triangle is mapped through M (an instance).
inline void WalkTrianglePool( const tinybvh::BVH& pool, const DMat4* M, int32_t instanceId,
                              BrushContext& ctx )
{
    if ( pool.bvhNode == nullptr ) return;
    std::vector<StackEntry> stack;
    stack.reserve( 256 );

    auto nodeWorldBounds = [&]( const tinybvh::BVH::BVHNode& node, D3& mn, D3& mx )
    {
        const D3 lmn( node.aabbMin.x, node.aabbMin.y, node.aabbMin.z );
        const D3 lmx( node.aabbMax.x, node.aabbMax.y, node.aabbMax.z );
        if ( M != nullptr ) TransformAABB( *M, lmn, lmx, mn, mx );
        else { mn = lmn; mx = lmx; }
    };

    D3 rootMin, rootMax;
    nodeWorldBounds( pool.bvhNode[0], rootMin, rootMax );
    const double rootLo = AABBEntryTime( rootMin, rootMax, ctx.O, ctx.D, ctx.R );
    if ( std::isfinite( rootLo ) ) stack.push_back( { 0, rootLo } );

    while ( !stack.empty() )
    {
        const StackEntry entry = stack.back();
        stack.pop_back();
        const uint32_t ni = entry.node;
        if ( ctx.best.exists && entry.tLo > ctx.best.contact.t + kTimeEps ) continue;

        const tinybvh::BVH::BVHNode& node = pool.bvhNode[ni];
        if ( node.isLeaf() )
        {
            for ( uint32_t i = 0; i < uint32_t( node.triCount ); ++i )
            {
                const uint32_t pi = pool.primIdx[node.leftFirst + i];
                D3 worldV[3];
                const tinybvh::bvhvec4* raw[3];
                if ( pool.vertIdx != nullptr )
                {
                    const uint32_t i0 = pool.vertIdx[pi * 3 + 0];
                    const uint32_t i1 = pool.vertIdx[pi * 3 + 1];
                    const uint32_t i2 = pool.vertIdx[pi * 3 + 2];
                    raw[0] = &pool.verts[i0];
                    raw[1] = &pool.verts[i1];
                    raw[2] = &pool.verts[i2];
                }
                else
                {
                    raw[0] = &pool.verts[pi * 3 + 0];
                    raw[1] = &pool.verts[pi * 3 + 1];
                    raw[2] = &pool.verts[pi * 3 + 2];
                }
                for ( int k = 0; k < 3; ++k )
                {
                    const D3 local( *raw[k] );
                    worldV[k] = ( M != nullptr ) ? TransformPoint( *M, local ) : local;
                }
                const TriContact tc = SweepTriangle( ctx.O, ctx.D, ctx.R, worldV[0], worldV[1], worldV[2] );
                Consider( ctx, tc, instanceId, int32_t( pi ) );
            }
            continue;
        }

        const uint32_t c1 = uint32_t( node.leftFirst );
        const uint32_t c2 = c1 + 1;
        D3 b1min, b1max, b2min, b2max;
        nodeWorldBounds( pool.bvhNode[c1], b1min, b1max );
        nodeWorldBounds( pool.bvhNode[c2], b2min, b2max );
        const double t1 = AABBEntryTime( b1min, b1max, ctx.O, ctx.D, ctx.R );
        const double t2 = AABBEntryTime( b2min, b2max, ctx.O, ctx.D, ctx.R );
        // Push the farther bound first so the nearer child is popped first.
        if ( t2 > t1 )
        {
            if ( std::isfinite( t2 ) ) stack.push_back( { c2, t2 } );
            if ( std::isfinite( t1 ) ) stack.push_back( { c1, t1 } );
        }
        else
        {
            if ( std::isfinite( t1 ) ) stack.push_back( { c1, t1 } );
            if ( std::isfinite( t2 ) ) stack.push_back( { c2, t2 } );
        }
    }
}

// Walk a single-level TLAS whose leaves reference BLAS instances.
inline void WalkTLAS( const tinybvh::BVH& tlas, BrushContext& ctx )
{
    if ( tlas.bvhNode == nullptr || tlas.instList == nullptr || tlas.blasList == nullptr ) return;
    std::vector<StackEntry> stack;
    stack.reserve( 256 );

    auto worldBounds = [&]( const tinybvh::BVH::BVHNode& node, D3& mn, D3& mx )
    {
        mn = D3( node.aabbMin.x, node.aabbMin.y, node.aabbMin.z );
        mx = D3( node.aabbMax.x, node.aabbMax.y, node.aabbMax.z );
    };

    D3 rootMin, rootMax;
    worldBounds( tlas.bvhNode[0], rootMin, rootMax );
    const double rootLo = AABBEntryTime( rootMin, rootMax, ctx.O, ctx.D, ctx.R );
    if ( std::isfinite( rootLo ) ) stack.push_back( { 0, rootLo } );

    while ( !stack.empty() )
    {
        const StackEntry entry = stack.back();
        stack.pop_back();
        const uint32_t ni = entry.node;
        if ( ctx.best.exists && entry.tLo > ctx.best.contact.t + kTimeEps ) continue;

        const tinybvh::BVH::BVHNode& node = tlas.bvhNode[ni];
        if ( node.isLeaf() )
        {
            for ( uint32_t i = 0; i < uint32_t( node.triCount ); ++i )
            {
                const uint32_t instIdx = tlas.primIdx[node.leftFirst + i];
                const tinybvh::BLASInstance& inst = tlas.instList[instIdx];
                if ( ( inst.mask & 0xFFFFu ) == 0 ) continue;
                const tinybvh::BVHBase* blasBase = tlas.blasList[inst.blasIdx];
                if ( blasBase == nullptr ) continue;
                // The task scope is the standard CPU BVH layout; its node pool
                // (bvhNode/primIdx/verts) is accessed after the down-cast.
                if ( blasBase->layout != tinybvh::LAYOUT_BVH ) continue;
                const DMat4 M = MakeMatrix( inst.transform );
                if ( !MatrixUsable( M ) ) continue; // only reversible affine maps are supported
                const tinybvh::BVH& blas = *static_cast<const tinybvh::BVH*>( blasBase );
                WalkTrianglePool( blas, &M, int32_t( instIdx ), ctx );
            }
            continue;
        }

        const uint32_t c1 = uint32_t( node.leftFirst );
        const uint32_t c2 = c1 + 1;
        D3 b1min, b1max, b2min, b2max;
        worldBounds( tlas.bvhNode[c1], b1min, b1max );
        worldBounds( tlas.bvhNode[c2], b2min, b2max );
        const double t1 = AABBEntryTime( b1min, b1max, ctx.O, ctx.D, ctx.R );
        const double t2 = AABBEntryTime( b2min, b2max, ctx.O, ctx.D, ctx.R );
        if ( t2 > t1 )
        {
            if ( std::isfinite( t2 ) ) stack.push_back( { c2, t2 } );
            if ( std::isfinite( t1 ) ) stack.push_back( { c1, t1 } );
        }
        else
        {
            if ( std::isfinite( t1 ) ) stack.push_back( { c1, t1 } );
            if ( std::isfinite( t2 ) ) stack.push_back( { c2, t2 } );
        }
    }
}

inline void FillResult( tinybvh::BrushHit& out, const BestCandidate& best )
{
    const TriContact& tc = best.contact;
    out = tinybvh::BrushHit{};
    out.status = tinybvh::BrushStatus::Contact;
    out.kind = tc.kind;
    out.t = tc.t;
    out.instanceId = best.instance;
    out.triangleId = best.triangle;
    out.contact[0] = tc.point.x;
    out.contact[1] = tc.point.y;
    out.contact[2] = tc.point.z;
    out.barycentric[0] = tc.bary[0];
    out.barycentric[1] = tc.bary[1];
    out.barycentric[2] = tc.bary[2];
    out.normal[0] = tc.normal.x;
    out.normal[1] = tc.normal.y;
    out.normal[2] = tc.normal.z;
    out.normalValid = tc.normalValid;
    out.centerDistance = tc.centerDistance;
}

} // namespace

namespace tinybvh {

BrushStatus BrushSweep( const BVH& scene, const bvhvec3& start, const bvhvec3& end,
                        float worldRadius, BrushHit& out )
{
    const auto reject = [&]() -> BrushStatus
    {
        out = BrushHit{};
        out.status = BrushStatus::InvalidArguments;
        return BrushStatus::InvalidArguments;
    };

    if ( !std::isfinite( start.x ) || !std::isfinite( start.y ) || !std::isfinite( start.z ) ||
         !std::isfinite( end.x ) || !std::isfinite( end.y ) || !std::isfinite( end.z ) ||
         !std::isfinite( worldRadius ) || !( worldRadius > 0.0f ) )
    {
        return reject();
    }
    if ( scene.bvhNode == nullptr ) return reject();

    BrushContext ctx;
    ctx.O = D3( start );
    ctx.D = D3( end ) - ctx.O;
    ctx.R = double( worldRadius );

    if ( scene.isTLAS() )
    {
        if ( scene.instList == nullptr || scene.blasList == nullptr || scene.blasCount == 0 )
            return reject();
        WalkTLAS( scene, ctx );
    }
    else
    {
        WalkTrianglePool( scene, nullptr, -1, ctx );
    }

    if ( !ctx.best.exists )
    {
        out = BrushHit{};
        out.status = BrushStatus::NoContact;
        return BrushStatus::NoContact;
    }
    FillResult( out, ctx.best );
    return BrushStatus::Contact;
}

BrushHit BrushSweep( const BVH& scene, const bvhvec3& start, const bvhvec3& end, float worldRadius )
{
    BrushHit result;
    BrushSweep( scene, start, end, worldRadius, result );
    return result;
}

} // namespace tinybvh
