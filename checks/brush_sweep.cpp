// checks/brush_sweep.cpp - regression for tiny_bvh_brush continuous sweep.
//
// Registered with task_review/check.h through task_cases / task_case_count;
// task_review/driver.c supplies main(). This TU only sees the library
// declarations: TINYBVH_IMPLEMENTATION is defined solely in tiny_bvh_brush.cpp.

#include "task_review/check.h"
#include "tiny_bvh_brush.h"

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iomanip>
#include <iterator>
#include <limits>
#include <sstream>
#include <string>
#include <vector>

namespace {

using tinybvh_brush::BrushKind;
using tinybvh_brush::BrushResult;
using tinybvh_brush::BrushStatus;

constexpr double kAbsTol = 2e-5; // mandated ordinary unit-scale accuracy

struct V3 {
    double x = 0.0, y = 0.0, z = 0.0;
    V3() = default;
    V3( double x_, double y_, double z_ ) : x( x_ ), y( y_ ), z( z_ ) {}
    explicit V3( const double a[3] ) : x( a[0] ), y( a[1] ), z( a[2] ) {}
    V3( const tinybvh::bvhvec3& v ) : x( v.x ), y( v.y ), z( v.z ) {}
    double& operator[]( int i ) { return i == 0 ? x : ( i == 1 ? y : z ); }
    double operator[]( int i ) const { return i == 0 ? x : ( i == 1 ? y : z ); }
};
inline V3 operator+( const V3& a, const V3& b ) { return V3( a.x + b.x, a.y + b.y, a.z + b.z ); }
inline V3 operator-( const V3& a, const V3& b ) { return V3( a.x - b.x, a.y - b.y, a.z - b.z ); }
inline V3 operator*( const V3& a, double s ) { return V3( a.x * s, a.y * s, a.z * s ); }
inline V3 operator/( const V3& a, double s ) { return V3( a.x / s, a.y / s, a.z / s ); }
inline double Dot( const V3& a, const V3& b ) { return a.x * b.x + a.y * b.y + a.z * b.z; }
inline V3 Cross( const V3& a, const V3& b )
{
    return V3( a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x );
}
inline double Len( const V3& a ) { return std::sqrt( Dot( a, a ) ); }
inline V3 Norm( const V3& a ) { const double l = Len( a ); return l > 0 ? a / l : V3(); }
inline double Dist( const V3& a, const V3& b ) { return Len( a - b ); }

static tinybvh::bvhvec3 BV3( double x, double y, double z )
{
    return tinybvh::bvhvec3( static_cast<float>( x ), static_cast<float>( y ), static_cast<float>( z ) );
}
static tinybvh::bvhvec4 BV4( const V3& p )
{
    return tinybvh::bvhvec4( static_cast<float>( p.x ), static_cast<float>( p.y ),
                             static_cast<float>( p.z ), 0.0f );
}

struct Mesh {
    std::vector<tinybvh::bvhvec4> v;
    uint32_t tris() const { return static_cast<uint32_t>( v.size() / 3 ); }
    void tri( const V3& a, const V3& b, const V3& c ) { v.push_back( BV4( a ) ); v.push_back( BV4( b ) ); v.push_back( BV4( c ) ); }
};

// Affine matrix in TinyBVH's bvhmat4 cell convention (rows, translation in
// cells 3/7/11). Negative scales encode mirroring.
static tinybvh::bvhmat4 Affine( double sx, double sy, double sz, double tx, double ty, double tz )
{
    tinybvh::bvhmat4 m; // identity by default member initializers
    m.cell[0] = static_cast<float>( sx );
    m.cell[5] = static_cast<float>( sy );
    m.cell[10] = static_cast<float>( sz );
    m.cell[3] = static_cast<float>( tx );
    m.cell[7] = static_cast<float>( ty );
    m.cell[11] = static_cast<float>( tz );
    return m;
}

static V3 ApplyM( const tinybvh::bvhmat4& m, const V3& p )
{
    const float* c = m.cell;
    return V3(
        static_cast<double>( c[0] ) * p.x + static_cast<double>( c[1] ) * p.y +
            static_cast<double>( c[2] ) * p.z + static_cast<double>( c[3] ),
        static_cast<double>( c[4] ) * p.x + static_cast<double>( c[5] ) * p.y +
            static_cast<double>( c[6] ) * p.z + static_cast<double>( c[7] ),
        static_cast<double>( c[8] ) * p.x + static_cast<double>( c[9] ) * p.y +
            static_cast<double>( c[10] ) * p.z + static_cast<double>( c[11] ) );
}

// Resolve the world-space triangle of a result, using the same reference ids
// and instance transforms as the production traversal.
static bool WorldTriangle( const tinybvh::BVH& scene, const BrushResult& h, V3 w[3] )
{
    const tinybvh::BVH* blas = &scene;
    const tinybvh::bvhmat4* xf = nullptr;
    if ( h.instance >= 0 ) {
        if ( !scene.isTLAS() || h.instance >= static_cast<int>( scene.triCount ) ) return false;
        const tinybvh::BLASInstance& inst = scene.instList[h.instance];
        if ( inst.blasIdx >= scene.blasCount ) return false;
        blas = static_cast<const tinybvh::BVH*>( scene.blasList[inst.blasIdx] );
        xf = &inst.transform;
    }
    if ( h.triangle < 0 || h.triangle >= static_cast<int>( blas->triCount ) ) return false;
    for ( int k = 0; k < 3; ++k ) {
        V3 local;
        if ( blas->vertIdx != nullptr ) {
            const uint32_t vi = blas->vertIdx[static_cast<size_t>( h.triangle ) * 3 + k];
            local = V3( tinybvh::bvhvec3( blas->verts[vi] ) );
        } else {
            const uint32_t vi = static_cast<uint32_t>( h.triangle * 3 + k );
            local = V3( tinybvh::bvhvec3( blas->verts[vi] ) );
        }
        w[k] = xf ? ApplyM( *xf, local ) : local;
    }
    return true;
}

// ---------------------------------------------------------------------------
// Independent test-side oracle: closest-point distance to the closed triangle
// evaluated on a dense t scan followed by bisection on the first crossing.
// This does not share the production feature-equation code path.
// ---------------------------------------------------------------------------

struct Tri3 { V3 a, b, c; };

static V3 ClosestTri( const V3& p, const Tri3& t, double w[3] )
{
    const V3 ab = t.b - t.a, ac = t.c - t.a, ap = p - t.a;
    const double d1 = Dot( ab, ap ), d2 = Dot( ac, ap );
    if ( d1 <= 0.0 && d2 <= 0.0 ) { w[0] = 1; w[1] = w[2] = 0; return t.a; }
    const V3 bp = p - t.b;
    const double d3 = Dot( ab, bp ), d4 = Dot( ac, bp );
    if ( d3 >= 0.0 && d4 <= d3 ) { w[1] = 1; w[0] = w[2] = 0; return t.b; }
    const double vc = d1 * d4 - d3 * d2;
    if ( vc <= 0.0 && d1 >= 0.0 && d3 <= 0.0 ) {
        const double v = d1 / ( d1 - d3 );
        w[0] = 1 - v; w[1] = v; w[2] = 0; return t.a + ab * v;
    }
    const V3 cp = p - t.c;
    const double d5 = Dot( ab, cp ), d6 = Dot( ac, cp );
    if ( d6 >= 0.0 && d5 <= d6 ) { w[2] = 1; w[0] = w[1] = 0; return t.c; }
    const double vb = d5 * d2 - d1 * d6;
    if ( vb <= 0.0 && d2 >= 0.0 && d6 <= 0.0 ) {
        const double wgt = d2 / ( d2 - d6 );
        w[0] = 1 - wgt; w[2] = wgt; w[1] = 0; return t.a + ac * wgt;
    }
    const double va = d3 * d6 - d5 * d4;
    if ( va <= 0.0 ) {
        const double wgt = ( d4 - d3 ) / ( ( d4 - d3 ) + ( d5 - d6 ) );
        w[1] = 1 - wgt; w[2] = wgt; w[0] = 0; return t.b + ( t.c - t.b ) * wgt;
    }
    const double denom = 1.0 / ( va + vb + vc );
    w[1] = vb * denom; w[2] = vc * denom; w[0] = va * denom;
    return t.a + ab * w[1] + ac * w[2];
}

struct Oracle {
    bool found = false;
    double t = 0.0;
    V3 q;
    bool overlap = false;
};

static Oracle ReferenceSweep( const V3& a, const V3& b, const V3& c,
                               const V3& s, const V3& e, double r )
{
    const Tri3 tri{ a, b, c };
    auto distanceAt = [&]( double t, V3& qout ) {
        const V3 center = s + ( e - s ) * t;
        double w[3];
        qout = ClosestTri( center, tri, w );
        return Dist( center, qout );
    };
    V3 q0;
    const double d0 = distanceAt( 0.0, q0 );
    if ( d0 <= r + 1e-12 ) return Oracle{ true, 0.0, q0, d0 < r - 1e-12 };
    const int N = 60000;
    double prevT = 0.0;
    for ( int i = 1; i <= N; ++i ) {
        const double t = static_cast<double>( i ) / N;
        V3 q;
        const double d = distanceAt( t, q );
        if ( d <= r ) {
            double lo = prevT, hi = t;
            for ( int it = 0; it < 80; ++it ) {
                const double mid = 0.5 * ( lo + hi );
                V3 qm;
                const double dm = distanceAt( mid, qm );
                if ( dm <= r ) hi = mid; else lo = mid;
            }
            V3 qh;
            distanceAt( hi, qh );
            return Oracle{ true, hi, qh, false };
        }
        prevT = t;
    }
    return Oracle{};
}

// Full back-substitution + independent oracle cross-check. Returns false with
// a stderr diagnostic on any inconsistency.
static bool VerifyPhysics( const char* tag, const BrushResult& h,
                           const tinybvh::BVH& scene, const V3& s, const V3& e, double r )
{
    if ( h.status != BrushStatus::Hit ) { std::fprintf( stderr, "[%s] expected Hit, status=%s\n", tag, tinybvh_brush::BrushStatusName( h.status ) ); return false; }
    if ( h.t < 0.0 || h.t > 1.0 ) { std::fprintf( stderr, "[%s] t out of range: %.12g\n", tag, h.t ); return false; }
    V3 w[3];
    if ( !WorldTriangle( scene, h, w ) ) { std::fprintf( stderr, "[%s] could not resolve world triangle\n", tag ); return false; }

    const V3 q( h.contact );
    double wsum = 0.0;
    for ( int k = 0; k < 3; ++k ) {
        wsum += h.bary[k];
        if ( h.bary[k] < -1e-9 || h.bary[k] > 1.0 + 1e-9 ) {
            std::fprintf( stderr, "[%s] bary[%d]=%.12g out of [0,1]\n", tag, k, h.bary[k] ); return false;
        }
    }
    if ( std::fabs( wsum - 1.0 ) > 1e-9 ) { std::fprintf( stderr, "[%s] bary sum=%.12g\n", tag, wsum ); return false; }
    const V3 reconstructed = w[0] * h.bary[0] + w[1] * h.bary[1] + w[2] * h.bary[2];
    if ( Dist( reconstructed, q ) > kAbsTol ) {
        std::fprintf( stderr, "[%s] bary reconstruction error %.3g: recon=(%.9f,%.9f,%.9f) contact=(%.9f,%.9f,%.9f)\n",
                      tag, Dist( reconstructed, q ), reconstructed.x, reconstructed.y, reconstructed.z, q.x, q.y, q.z );
        return false;
    }
    // The reported contact must be the closest point on the world triangle.
    double cw[3];
    const V3 closest = ClosestTri( s + ( e - s ) * h.t, Tri3{ w[0], w[1], w[2] }, cw );
    if ( Dist( closest, q ) > kAbsTol ) {
        std::fprintf( stderr, "[%s] contact not closest point, err=%.3g\n", tag, Dist( closest, q ) ); return false;
    }

    const V3 centerAtT = s + ( e - s ) * h.t;
    const double backDist = Dist( centerAtT, q );
    if ( h.kind == BrushKind::Touch ) {
        if ( std::fabs( backDist - r ) > kAbsTol ) {
            std::fprintf( stderr, "[%s] touch back-sub distance %.12g != r %.12g\n", tag, backDist, r ); return false;
        }
    } else if ( h.kind == BrushKind::Overlap ) {
        if ( backDist > r + kAbsTol ) {
            std::fprintf( stderr, "[%s] overlap back-sub distance %.12g > r %.12g\n", tag, backDist, r ); return false;
        }
        if ( h.t != 0.0 ) { std::fprintf( stderr, "[%s] overlap must report t=0, got %.12g\n", tag, h.t ); return false; }
    } else {
        std::fprintf( stderr, "[%s] Hit without Touch/Overlap kind\n", tag ); return false;
    }

    if ( h.hasNormal ) {
        const V3 n( h.normal );
        if ( std::fabs( Len( n ) - 1.0 ) > 1e-6 ) { std::fprintf( stderr, "[%s] normal not unit: %.12g\n", tag, Len( n ) ); return false; }
        const V3 delta = centerAtT - q;
        const double dl = Len( delta );
        if ( dl > 1e-9 ) {
            const V3 expectedN = delta / dl;
            if ( Dot( n, expectedN ) < 1.0 - 1e-6 ) {
                std::fprintf( stderr, "[%s] normal %.6f,%.6f,%.6f != surface->center %.6f,%.6f,%.6f\n",
                              tag, n.x, n.y, n.z, expectedN.x, expectedN.y, expectedN.z );
                return false;
            }
        }
    } else if ( Len( centerAtT - q ) > 1e-7 ) {
        std::fprintf( stderr, "[%s] hasNormal=false but center is %.3g from contact\n", tag, Len( centerAtT - q ) );
        return false;
    }

    // Independent oracle agreement on t and contact point.
    const Oracle o = ReferenceSweep( w[0], w[1], w[2], s, e, r );
    if ( !o.found ) { std::fprintf( stderr, "[%s] oracle found no contact\n", tag ); return false; }
    if ( std::fabs( o.t - h.t ) > kAbsTol ) {
        std::fprintf( stderr, "[%s] t mismatch: api=%.12g oracle=%.12g\n", tag, h.t, o.t ); return false;
    }
    if ( Dist( o.q, q ) > kAbsTol ) {
        std::fprintf( stderr, "[%s] contact mismatch: api q=(%.9f,%.9f,%.9f) oracle=(%.9f,%.9f,%.9f)\n",
                      tag, q.x, q.y, q.z, o.q.x, o.q.y, o.q.z );
        return false;
    }
    return true;
}

static std::string MarkedPath( const std::string& name )
{
    if ( const char* td = std::getenv( "TMPDIR" ) ) {
        if ( *td ) return std::string( td ) + "/" + name;
    }
    return name;
}

// Write the whole scene in world space as OBJ with per-instance/per-triangle
// groups, a material marking the winning instance/triangle and a brush-mark
// disc at the reported contact. Returns the path or empty string on failure.
static std::string WriteMarkedOBJ( const std::string& path, const tinybvh::BVH& scene, const BrushResult& h )
{
    std::ofstream f( path, std::ios::out | std::ios::trunc );
    if ( !f ) return std::string();
    f << std::fixed << std::setprecision( 9 );
    f << "# tinybvh brush sweep marked output\n";
    f << "# hit_instance=" << h.instance << " hit_triangle=" << h.triangle
      << " t=" << h.t << " kind=" << tinybvh_brush::BrushKindName( h.kind ) << "\n";
    long vertexBase = 1;
    auto emitTri = [&]( const V3& a, const V3& b, const V3& c, int inst, int tri, bool marked ) {
        f << "g instance_" << inst << "_triangle_" << tri << "\n";
        f << "usemtl " << ( marked ? "brush_hit_instance" : "scene_mesh" ) << "\n";
        f << "v " << a.x << ' ' << a.y << ' ' << a.z << '\n';
        f << "v " << b.x << ' ' << b.y << ' ' << b.z << '\n';
        f << "v " << c.x << ' ' << c.y << ' ' << c.z << '\n';
        f << "f " << vertexBase << ' ' << vertexBase + 1 << ' ' << vertexBase + 2 << '\n';
        vertexBase += 3;
    };
    if ( !scene.isTLAS() ) {
        for ( uint32_t tri = 0; tri < scene.triCount; ++tri ) {
            BrushResult probe;
            probe.status = BrushStatus::Hit;
            probe.triangle = static_cast<int>( tri );
            V3 w[3];
            if ( !WorldTriangle( scene, probe, w ) ) return std::string();
            emitTri( w[0], w[1], w[2], -1, static_cast<int>( tri ), h.triangle == static_cast<int>( tri ) );
        }
    } else {
        for ( uint32_t i = 0; i < scene.triCount; ++i ) {
            const tinybvh::BLASInstance& inst = scene.instList[i];
            const tinybvh::BVH* blas = static_cast<const tinybvh::BVH*>( scene.blasList[inst.blasIdx] );
            for ( uint32_t tri = 0; tri < blas->triCount; ++tri ) {
                BrushResult probe;
                probe.status = BrushStatus::Hit;
                probe.instance = static_cast<int>( i );
                probe.triangle = static_cast<int>( tri );
                V3 w[3];
                if ( !WorldTriangle( scene, probe, w ) ) return std::string();
                const bool marked = ( static_cast<int>( i ) == h.instance && static_cast<int>( tri ) == h.triangle );
                emitTri( w[0], w[1], w[2], static_cast<int>( i ), static_cast<int>( tri ), marked );
            }
        }
    }
    // Brush stamp: a radius-r disc in the plane perpendicular to the contact
    // normal (fallback: segment direction / +z when no normal is available).
    V3 center( h.contact );
    V3 n = h.hasNormal ? V3( h.normal ) : V3( 0, 0, 1 );
    if ( Len( n ) < 0.5 ) n = V3( 0, 0, 1 );
    n = Norm( n );
    V3 u = std::fabs( n.z ) < 0.9 ? Norm( Cross( n, V3( 0, 0, 1 ) ) ) : Norm( Cross( n, V3( 1, 0, 0 ) ) );
    V3 v = Cross( n, u );
    const double rr = h.radius > 0.0 ? h.radius : 1.0;
    constexpr int kSeg = 24;
    f << "g brush_mark\nusemtl brush_stamp\n";
    f << "v " << center.x << ' ' << center.y << ' ' << center.z << '\n';
    const long centerIdx = vertexBase++;
    const long ringStart = vertexBase;
    for ( int k = 0; k < kSeg; ++k ) {
        const double ang = 6.2831853071795864769 * k / kSeg;
        const V3 p = center + u * ( std::cos( ang ) * rr ) + v * ( std::sin( ang ) * rr );
        f << "v " << p.x << ' ' << p.y << ' ' << p.z << '\n';
        ++vertexBase;
    }
    for ( int k = 0; k < kSeg; ++k )
        f << "f " << centerIdx << ' ' << ringStart + k << ' ' << ringStart + ( k + 1 ) % kSeg << '\n';
    f.close();
    return path;
}

static bool FileContains( const std::string& path, const std::string& needle )
{
    std::ifstream f( path );
    if ( !f ) return false;
    std::string content( ( std::istreambuf_iterator<char>( f ) ), std::istreambuf_iterator<char>() );
    return content.find( needle ) != std::string::npos;
}

// Read back the OBJ and confirm a vertex sits at the reported contact.
static bool MarkedOBJShowsHit( const std::string& path, const BrushResult& h )
{
    std::ifstream f( path );
    if ( !f ) return false;
    const V3 target( h.contact );
    bool foundContactVertex = false;
    std::string line;
    while ( std::getline( f, line ) ) {
        if ( line.size() < 2 || line[0] != 'v' || line[1] != ' ' ) continue;
        std::istringstream iss( line );
        char tag;
        double x, y, z;
        if ( iss >> tag >> x >> y >> z ) {
            if ( Dist( V3( x, y, z ), target ) < 1e-6 ) foundContactVertex = true;
        }
    }
    return foundContactVertex;
}

} // namespace

// ===========================================================================
// normal group: ordinary unit-scale scenes with analytically solvable contacts
// ===========================================================================

static int CaseNormalEdgeMissedCenterline( void )
{
    // The center line at (x,y)=(1.5,-0.5) pierces z=0 outside the triangle
    // (y<0), but the r=0.5 sphere reaches edge AB at (1.5,0,0) exactly at
    // t=0.5 while the center is at (1.5,-0.5,0).
    Mesh mesh;
    mesh.tri( V3( 0, 0, 0 ), V3( 2, 0, 0 ), V3( 0, 2, 0 ) );
    tinybvh::BVH scene;
    scene.Build( mesh.v.data(), mesh.tris() );

    const V3 S( 1.5, -0.5, -2.0 ), E( 1.5, -0.5, 2.0 );
    const double R = 0.5;
    const BrushResult h = tinybvh_brush::SweepBrush( scene, BV3( S.x, S.y, S.z ), BV3( E.x, E.y, E.z ), R );

    TASK_CHECK( h.status == BrushStatus::Hit );
    TASK_CHECK( h.kind == BrushKind::Touch );
    TASK_CHECK( h.instance == -1 );
    TASK_CHECK( h.triangle == 0 );
    TASK_CHECK( std::fabs( h.t - 0.5 ) <= kAbsTol );
    TASK_CHECK( std::fabs( h.contact[0] - 1.5 ) <= kAbsTol );
    TASK_CHECK( std::fabs( h.contact[1] - 0.0 ) <= kAbsTol );
    TASK_CHECK( std::fabs( h.contact[2] - 0.0 ) <= kAbsTol );
    TASK_CHECK( std::fabs( h.bary[0] - 0.25 ) <= kAbsTol );
    TASK_CHECK( std::fabs( h.bary[1] - 0.75 ) <= kAbsTol );
    TASK_CHECK( std::fabs( h.bary[2] - 0.0 ) <= kAbsTol );
    TASK_CHECK( h.hasNormal );
    TASK_CHECK( std::fabs( h.normal[0] - 0.0 ) <= 1e-6 );
    TASK_CHECK( std::fabs( h.normal[1] - -1.0 ) <= 1e-6 );
    TASK_CHECK( std::fabs( h.normal[2] - 0.0 ) <= 1e-6 );
    TASK_CHECK( VerifyPhysics( "normal-edge-missed-centerline", h, scene, S, E, R ) );

    // The original center ray indeed misses the triangle, while the sphere at
    // the contact center overlaps the edge: the exact bug being regression-ted.
    tinybvh::Ray centerRay( tinybvh::bvhvec3( 1.5f, -0.5f, -2.0f ), tinybvh::bvhvec3( 0, 0, 1 ) );
    centerRay.hit.t = 6.0f;
    scene.Intersect( centerRay );
    TASK_CHECK( centerRay.hit.t == 6.0f );
    TASK_CHECK( scene.IntersectSphere( tinybvh::bvhvec3( 1.5f, -0.5f, 0.0f ), 0.5f ) == true );
    TASK_CHECK( scene.IntersectSphere( tinybvh::bvhvec3( 1.5f, -0.5f, -2.0f ), 0.5f ) == false );
    std::printf( "CASE_DETAIL normal/edge_missed_centerline t=%.9f contact=(%.6f,%.6f,%.6f)\n",
                  h.t, h.contact[0], h.contact[1], h.contact[2] );
    return 0;
}

static int CaseNormalFaceInterior( void )
{
    // Path footprint (1,1) is inside the z=0 triangle; first face touch is the
    // lower plane side at z=-r=-0.5: t = (-0.5+3)/6 = 5/12.
    Mesh mesh;
    mesh.tri( V3( 0, 0, 0 ), V3( 4, 0, 0 ), V3( 0, 4, 0 ) );
    tinybvh::BVH scene;
    scene.Build( mesh.v.data(), mesh.tris() );

    const V3 S( 1, 1, -3 ), E( 1, 1, 3 );
    const double R = 0.5;
    const BrushResult h = tinybvh_brush::SweepBrush( scene, BV3( S.x, S.y, S.z ), BV3( E.x, E.y, E.z ), R );

    TASK_CHECK( h.status == BrushStatus::Hit );
    TASK_CHECK( h.kind == BrushKind::Touch );
    TASK_CHECK( h.triangle == 0 );
    TASK_CHECK( std::fabs( h.t - 5.0 / 12.0 ) <= kAbsTol );
    TASK_CHECK( std::fabs( h.contact[0] - 1.0 ) <= kAbsTol );
    TASK_CHECK( std::fabs( h.contact[1] - 1.0 ) <= kAbsTol );
    TASK_CHECK( std::fabs( h.contact[2] - 0.0 ) <= kAbsTol );
    TASK_CHECK( std::fabs( h.bary[0] - 0.5 ) <= kAbsTol );
    TASK_CHECK( std::fabs( h.bary[1] - 0.25 ) <= kAbsTol );
    TASK_CHECK( std::fabs( h.bary[2] - 0.25 ) <= kAbsTol );
    TASK_CHECK( h.hasNormal && std::fabs( h.normal[2] - -1.0 ) <= 1e-6 );
    TASK_CHECK( VerifyPhysics( "normal-face-interior", h, scene, S, E, R ) );
    return 0;
}

static int CaseNormalEdgeDiagonal( void )
{
    // Hypotenuse BC x+y=4; path footprint (3,3) is sqrt(2) from its midpoint
    // (2,2). With r=sqrt(2) and a z-axis path, the edge is first touched at
    // z=0, t=0.5, with a diagonal in-plane normal.
    Mesh mesh;
    mesh.tri( V3( 0, 0, 0 ), V3( 4, 0, 0 ), V3( 0, 4, 0 ) );
    tinybvh::BVH scene;
    scene.Build( mesh.v.data(), mesh.tris() );

    const double r = std::sqrt( 2.0 );
    const V3 S( 3, 3, -4 ), E( 3, 3, 4 );
    const BrushResult h = tinybvh_brush::SweepBrush( scene, BV3( S.x, S.y, S.z ), BV3( E.x, E.y, E.z ), r );

    TASK_CHECK( h.status == BrushStatus::Hit );
    TASK_CHECK( h.kind == BrushKind::Touch );
    TASK_CHECK( h.triangle == 0 );
    TASK_CHECK( std::fabs( h.t - 0.5 ) <= kAbsTol );
    TASK_CHECK( Dist( V3( h.contact ), V3( 2, 2, 0 ) ) <= kAbsTol );
    TASK_CHECK( std::fabs( h.bary[0] - 0.0 ) <= kAbsTol );
    TASK_CHECK( std::fabs( h.bary[1] - 0.5 ) <= kAbsTol );
    TASK_CHECK( std::fabs( h.bary[2] - 0.5 ) <= kAbsTol );
    TASK_CHECK( h.hasNormal );
    const V3 n( h.normal );
    TASK_CHECK( Dist( n, Norm( V3( 1, 1, 0 ) ) ) <= 1e-6 );
    TASK_CHECK( VerifyPhysics( "normal-edge-diagonal", h, scene, S, E, r ) );
    return 0;
}

static int CaseNormalVertexCorner( void )
{
    // Path runs through vertex B=(2,0,0); r=0.5 along z from -4 to 4 touches
    // the corner first at z=-0.5 -> t=3.5/8=0.4375.
    Mesh mesh;
    mesh.tri( V3( 0, 0, 0 ), V3( 2, 0, 0 ), V3( 0, 2, 0 ) );
    tinybvh::BVH scene;
    scene.Build( mesh.v.data(), mesh.tris() );

    const V3 S( 2, 0, -4 ), E( 2, 0, 4 );
    const double R = 0.5;
    const BrushResult h = tinybvh_brush::SweepBrush( scene, BV3( S.x, S.y, S.z ), BV3( E.x, E.y, E.z ), R );

    TASK_CHECK( h.status == BrushStatus::Hit );
    TASK_CHECK( h.kind == BrushKind::Touch );
    TASK_CHECK( h.triangle == 0 );
    TASK_CHECK( std::fabs( h.t - 0.4375 ) <= kAbsTol );
    TASK_CHECK( Dist( V3( h.contact ), V3( 2, 0, 0 ) ) <= kAbsTol );
    TASK_CHECK( std::fabs( h.bary[1] - 1.0 ) <= kAbsTol );
    TASK_CHECK( h.hasNormal && std::fabs( h.normal[2] - -1.0 ) <= 1e-6 );
    TASK_CHECK( VerifyPhysics( "normal-vertex-corner", h, scene, S, E, R ) );
    return 0;
}

static int CaseNormalNonUnitParameterAxis( void )
{
    // Segment axis length is 10 (z from -2 to 8); t remains the normalized
    // [0,1] parameter. Face contact at z=-0.5 -> t = 1.5/10 = 0.15.
    Mesh mesh;
    mesh.tri( V3( 0, 0, 0 ), V3( 4, 0, 0 ), V3( 0, 4, 0 ) );
    tinybvh::BVH scene;
    scene.Build( mesh.v.data(), mesh.tris() );

    const V3 S( 1, 1, -2 ), E( 1, 1, 8 );
    const double R = 0.5;
    const BrushResult h = tinybvh_brush::SweepBrush( scene, BV3( S.x, S.y, S.z ), BV3( E.x, E.y, E.z ), R );

    TASK_CHECK( h.status == BrushStatus::Hit );
    TASK_CHECK( h.kind == BrushKind::Touch );
    TASK_CHECK( std::fabs( h.t - 0.15 ) <= kAbsTol );
    const V3 centerAtT = S + ( E - S ) * h.t;
    TASK_CHECK( std::fabs( centerAtT.z - -0.5 ) <= kAbsTol );
    TASK_CHECK( Dist( V3( h.contact ), V3( 1, 1, 0 ) ) <= kAbsTol );
    TASK_CHECK( VerifyPhysics( "normal-nonunit-axis", h, scene, S, E, R ) );
    return 0;
}

static int CaseNormalMultiTriangleSelection( void )
{
    // Four triangles; the path only reaches triangle id 2's interior. The BVH
    // may reorder leaves internally, but the returned original triangle id
    // must be 2 and the analytic time is 7/15.
    Mesh mesh;
    mesh.tri( V3( 0, 0, 0 ), V3( 2, 0, 0 ), V3( 0, 2, 0 ) );          // 0, far
    mesh.tri( V3( 4, 0, 0 ), V3( 6, 0, 0 ), V3( 4, 2, 0 ) );         // 1, far
    mesh.tri( V3( 0, 4, 0 ), V3( 2, 4, 0 ), V3( 0, 6, 0 ) );         // 2, hit region at (0.5,4.5)
    mesh.tri( V3( 4, 4, 0 ), V3( 6, 4, 0 ), V3( 4, 6, 0 ) );         // 3, far
    tinybvh::BVH scene;
    scene.Build( mesh.v.data(), mesh.tris() );

    const V3 S( 0.5, 4.5, -3 ), E( 0.5, 4.5, 3 );
    const double R = 0.2;
    const BrushResult h = tinybvh_brush::SweepBrush( scene, BV3( S.x, S.y, S.z ), BV3( E.x, E.y, E.z ), R );

    TASK_CHECK( h.status == BrushStatus::Hit );
    TASK_CHECK( h.instance == -1 );
    TASK_CHECK( h.triangle == 2 );
    TASK_CHECK( std::fabs( h.t - ( 3.0 - 0.2 ) / 6.0 ) <= kAbsTol ); // 7/15
    TASK_CHECK( Dist( V3( h.contact ), V3( 0.5, 4.5, 0 ) ) <= kAbsTol );
    TASK_CHECK( VerifyPhysics( "normal-multi-tri", h, scene, S, E, R ) );

    // The double-coordinate overload must agree with the bvhvec3 entry.
    const BrushResult h2 = tinybvh_brush::SweepBrush( scene, S.x, S.y, S.z, E.x, E.y, E.z, R );
    TASK_CHECK( h2.status == BrushStatus::Hit && h2.triangle == 2 );
    TASK_CHECK( std::fabs( h2.t - h.t ) <= 1e-12 );
    return 0;
}

// ===========================================================================
// boundary group: overlap, degenerate-time (stationary), tie ordering, statuses
// ===========================================================================

static int CaseBoundaryStartOverlap( void )
{
    // At t=0 the center is 0.25 above the triangle interior with r=1: strict
    // overlap -> t=0, Overlap, normal points from surface to center (+z).
    Mesh mesh;
    mesh.tri( V3( 0, 0, 0 ), V3( 4, 0, 0 ), V3( 0, 4, 0 ) );
    tinybvh::BVH scene;
    scene.Build( mesh.v.data(), mesh.tris() );

    const V3 S( 1, 1, 0.25 ), E( 1, 1, 5 );
    const double R = 1.0;
    const BrushResult h = tinybvh_brush::SweepBrush( scene, BV3( S.x, S.y, S.z ), BV3( E.x, E.y, E.z ), R );

    TASK_CHECK( h.status == BrushStatus::Hit );
    TASK_CHECK( h.kind == BrushKind::Overlap );
    TASK_CHECK( h.triangle == 0 );
    TASK_CHECK( h.t == 0.0 );
    TASK_CHECK( Dist( V3( h.contact ), V3( 1, 1, 0 ) ) <= kAbsTol );
    TASK_CHECK( h.hasNormal && std::fabs( h.normal[2] - 1.0 ) <= 1e-6 );
    TASK_CHECK( std::fabs( h.centerDistance - 0.25 ) <= kAbsTol );
    TASK_CHECK( VerifyPhysics( "boundary-start-overlap", h, scene, S, E, R ) );
    return 0;
}

static int CaseBoundaryCenterOnSurfaceNoNormal( void )
{
    // Center starts exactly on the triangle surface (inside): zero
    // surface->center direction, so hasNormal must be false and the result is
    // still an Overlap at t=0 with a preserved contact point.
    Mesh mesh;
    mesh.tri( V3( 0, 0, 0 ), V3( 4, 0, 0 ), V3( 0, 4, 0 ) );
    tinybvh::BVH scene;
    scene.Build( mesh.v.data(), mesh.tris() );

    const V3 S( 1, 1, 0 ), E( 1, 1, 3 );
    const double R = 0.7;
    const BrushResult h = tinybvh_brush::SweepBrush( scene, BV3( S.x, S.y, S.z ), BV3( E.x, E.y, E.z ), R );

    TASK_CHECK( h.status == BrushStatus::Hit );
    TASK_CHECK( h.kind == BrushKind::Overlap );
    TASK_CHECK( h.t == 0.0 );
    TASK_CHECK( Dist( V3( h.contact ), V3( 1, 1, 0 ) ) <= kAbsTol );
    TASK_CHECK( !h.hasNormal );
    TASK_CHECK( h.normal[0] == 0.0 && h.normal[1] == 0.0 && h.normal[2] == 0.0 );
    TASK_CHECK( VerifyPhysics( "boundary-on-surface", h, scene, S, E, R ) );
    return 0;
}

static int CaseBoundaryStationarySphere( void )
{
    // start == end: one stationary-sphere query. Exact edge touch.
    Mesh mesh;
    mesh.tri( V3( 0, 0, 0 ), V3( 2, 0, 0 ), V3( 0, 2, 0 ) );
    tinybvh::BVH scene;
    scene.Build( mesh.v.data(), mesh.tris() );

    const V3 P( 1.5, -0.5, 0 );
    const double R = 0.5;
    const BrushResult touch = tinybvh_brush::SweepBrush( scene, BV3( P.x, P.y, P.z ), BV3( P.x, P.y, P.z ), R );
    TASK_CHECK( touch.status == BrushStatus::Hit );
    TASK_CHECK( touch.kind == BrushKind::Touch );
    TASK_CHECK( touch.t == 0.0 );
    TASK_CHECK( touch.triangle == 0 );
    TASK_CHECK( Dist( V3( touch.contact ), V3( 1.5, 0, 0 ) ) <= kAbsTol );
    TASK_CHECK( touch.hasNormal && std::fabs( touch.normal[1] - -1.0 ) <= 1e-6 );
    TASK_CHECK( VerifyPhysics( "boundary-stationary-touch", touch, scene, P, P, R ) );

    // Stationary sphere far away: distinct NoHit state.
    const V3 Q( 10, 10, 10 );
    const BrushResult miss = tinybvh_brush::SweepBrush( scene, BV3( Q.x, Q.y, Q.z ), BV3( Q.x, Q.y, Q.z ), 1.0 );
    TASK_CHECK( miss.status == BrushStatus::NoHit );
    TASK_CHECK( miss.kind == BrushKind::None );
    TASK_CHECK( miss.instance == -1 && miss.triangle == -1 );

    // Stationary sphere whose center is inside the triangle plane region.
    const V3 O( 1, 1, 0 );
    const BrushResult inside = tinybvh_brush::SweepBrush( scene, BV3( O.x, O.y, O.z ), BV3( O.x, O.y, O.z ), 0.5 );
    TASK_CHECK( inside.status == BrushStatus::Hit );
    TASK_CHECK( inside.kind == BrushKind::Overlap );
    TASK_CHECK( !inside.hasNormal );
    return 0;
}

static int CaseBoundaryInvalidArguments( void )
{
    Mesh mesh;
    mesh.tri( V3( 0, 0, 0 ), V3( 1, 0, 0 ), V3( 0, 1, 0 ) );
    tinybvh::BVH scene;
    scene.Build( mesh.v.data(), mesh.tris() );
    const V3 S( 0, 0, -1 ), E( 0, 0, 1 );

    // Non-positive / non-finite radius must be InvalidArguments, not NoHit.
    TASK_CHECK( tinybvh_brush::SweepBrush( scene, BV3( S.x, S.y, S.z ), BV3( E.x, E.y, E.z ), 0.0 ).status == BrushStatus::InvalidArguments );
    TASK_CHECK( tinybvh_brush::SweepBrush( scene, BV3( S.x, S.y, S.z ), BV3( E.x, E.y, E.z ), -1.0 ).status == BrushStatus::InvalidArguments );
    TASK_CHECK( tinybvh_brush::SweepBrush( scene, BV3( S.x, S.y, S.z ), BV3( E.x, E.y, E.z ), std::nan( "1" ) ).status == BrushStatus::InvalidArguments );
    TASK_CHECK( tinybvh_brush::SweepBrush( scene, BV3( S.x, S.y, S.z ), BV3( E.x, E.y, E.z ), std::numeric_limits<double>::infinity() ).status == BrushStatus::InvalidArguments );
    // Non-finite endpoints.
    TASK_CHECK( tinybvh_brush::SweepBrush( scene, BV3( std::nan( "1" ), 0, 0 ), BV3( E.x, E.y, E.z ), 0.5 ).status == BrushStatus::InvalidArguments );
    TASK_CHECK( tinybvh_brush::SweepBrush( scene, BV3( S.x, S.y, S.z ), BV3( 0, std::numeric_limits<double>::infinity(), 0 ), 0.5 ).status == BrushStatus::InvalidArguments );
    // An unbuilt scene is an invalid scene, distinct from a valid NoHit query.
    tinybvh::BVH empty;
    TASK_CHECK( tinybvh_brush::SweepBrush( empty, BV3( S.x, S.y, S.z ), BV3( E.x, E.y, E.z ), 0.5 ).status == BrushStatus::InvalidArguments );
    // A TLAS instance with a singular (non-reversible) affine matrix is invalid.
    {
        Mesh smesh;
        smesh.tri( V3( 0, 0, 0 ), V3( 1, 0, 0 ), V3( 0, 1, 0 ) );
        tinybvh::BVH sblas;
        sblas.Build( smesh.v.data(), smesh.tris() );
        tinybvh::BLASInstance badInst;
        badInst.blasIdx = 0;
        for ( int i = 0; i < 16; ++i ) badInst.transform.cell[i] = 0.0f;
        tinybvh::BVH* sptrs[] = { &sblas };
        tinybvh::BVH stlas;
        stlas.Build( &badInst, 1, sptrs, 1 );
        TASK_CHECK( tinybvh_brush::SweepBrush( stlas, BV3( S.x, S.y, S.z ), BV3( E.x, E.y, E.z ), 0.5 ).status
                    == BrushStatus::InvalidArguments );
    }
    // A valid query on the built scene with a path that misses everything is NoHit.
    const V3 farS( 50, 50, -1 ), farE( 50, 50, 1 );
    TASK_CHECK( tinybvh_brush::SweepBrush( scene, BV3( farS.x, farS.y, farS.z ), BV3( farE.x, farE.y, farE.z ), 0.5 ).status == BrushStatus::NoHit );
    return 0;
}

static int CaseBoundaryTieTriangleIds( void )
{
    // Two analytically identical corner contacts at t=0.5: tri 0's contact
    // vertex is at (+0.5,0,0), tri 1's mirror at (-0.5,0,0). Geometry is
    // symmetric and not shifted to influence numbering.
    Mesh mesh;
    mesh.tri( V3( 0.5, 0, 0 ), V3( 2.5, 1, 2 ), V3( 2.5, -1, 2 ) );   // id 0
    mesh.tri( V3( -0.5, 0, 0 ), V3( -2.5, 1, 2 ), V3( -2.5, -1, 2 ) ); // id 1
    tinybvh::BVH scene;
    scene.Build( mesh.v.data(), mesh.tris() );

    const V3 S( 0, 0, -4 ), E( 0, 0, 4 );
    const double R = 0.5;
    const BrushResult h = tinybvh_brush::SweepBrush( scene, BV3( S.x, S.y, S.z ), BV3( E.x, E.y, E.z ), R );
    TASK_CHECK( h.status == BrushStatus::Hit );
    TASK_CHECK( h.instance == -1 );
    TASK_CHECK( h.triangle == 0 ); // smaller input triangle id wins the tie
    TASK_CHECK( std::fabs( h.t - 0.5 ) <= kAbsTol );
    TASK_CHECK( Dist( V3( h.contact ), V3( 0.5, 0, 0 ) ) <= kAbsTol );
    TASK_CHECK( h.hasNormal );
    TASK_CHECK( Dist( V3( h.normal ), Norm( V3( -1, 0, 0 ) ) ) <= 1e-6 );
    TASK_CHECK( VerifyPhysics( "boundary-tie-tri", h, scene, S, E, R ) );

    // The mirrored triangle alone yields the analytically identical contact on
    // its own id 0, proving the tie is geometrically exact.
    Mesh mirrorOnly;
    mirrorOnly.tri( V3( -0.5, 0, 0 ), V3( -2.5, 1, 2 ), V3( -2.5, -1, 2 ) );
    tinybvh::BVH mirrorScene;
    mirrorScene.Build( mirrorOnly.v.data(), mirrorOnly.tris() );
    const BrushResult hm = tinybvh_brush::SweepBrush( mirrorScene, BV3( S.x, S.y, S.z ), BV3( E.x, E.y, E.z ), R );
    TASK_CHECK( hm.status == BrushStatus::Hit && hm.triangle == 0 );
    TASK_CHECK( std::fabs( hm.t - 0.5 ) <= kAbsTol );
    TASK_CHECK( Dist( V3( hm.contact ), V3( -0.5, 0, 0 ) ) <= kAbsTol );
    return 0;
}

static int CaseBoundaryTieInstanceIds( void )
{
    // One shared BLAS (contact vertex at local +0.5) used by two TLAS
    // instances: instance 0 identity -> +0.5; instance 1 x-mirror -> -0.5.
    // Both contacts are analytically simultaneous; instance id 0 must win.
    Mesh shared;
    shared.tri( V3( 0.5, 0, 0 ), V3( 2.5, 1, 2 ), V3( 2.5, -1, 2 ) );
    tinybvh::BVH blas;
    blas.Build( shared.v.data(), shared.tris() );

    tinybvh::BLASInstance inst[2];
    inst[0].blasIdx = 0;
    inst[0].transform = Affine( 1, 1, 1, 0, 0, 0 );
    inst[1].blasIdx = 0;
    inst[1].transform = Affine( -1, 1, 1, 0, 0, 0 );
    tinybvh::BVH* blasPtrs[] = { &blas };
    tinybvh::BVH tlas;
    tlas.Build( inst, 2, blasPtrs, 1 );

    const V3 S( 0, 0, -4 ), E( 0, 0, 4 );
    const double R = 0.5;
    const BrushResult h = tinybvh_brush::SweepBrush( tlas, BV3( S.x, S.y, S.z ), BV3( E.x, E.y, E.z ), R );
    TASK_CHECK( h.status == BrushStatus::Hit );
    TASK_CHECK( h.kind == BrushKind::Touch );
    TASK_CHECK( h.instance == 0 ); // smaller instance id wins
    TASK_CHECK( h.triangle == 0 );
    TASK_CHECK( std::fabs( h.t - 0.5 ) <= kAbsTol );
    TASK_CHECK( Dist( V3( h.contact ), V3( 0.5, 0, 0 ) ) <= kAbsTol );
    TASK_CHECK( VerifyPhysics( "boundary-tie-instance", h, tlas, S, E, R ) );

    // Marked output mesh must show both instances and the winning one.
    const std::string path = MarkedPath( "tinybvh_brush_tie_instances.obj" );
    TASK_CHECK( !WriteMarkedOBJ( path, tlas, h ).empty() );
    TASK_CHECK( FileContains( path, "g instance_0_triangle_0" ) );
    TASK_CHECK( FileContains( path, "g instance_1_triangle_0" ) );
    TASK_CHECK( FileContains( path, "usemtl brush_hit_instance" ) );
    TASK_CHECK( FileContains( path, "g brush_mark" ) );
    TASK_CHECK( MarkedOBJShowsHit( path, h ) );
    std::printf( "BRUSH_MARK_OUTPUT %s hit_instance=%d\n", path.c_str(), h.instance );
    return 0;
}

// ===========================================================================
// compatibility group: preserved legacy API + affine TLAS regression
// ===========================================================================

static int CaseCompatibilityLegacyAPI( void )
{
    // Same geometry as checks/source_probe.cpp: center line at x=1.2 misses the
    // z=3 triangle, while a r=0.3 sphere reaches its edge/vertex region.
    const tinybvh::bvhvec4 tri[] = {
        tinybvh::bvhvec4( 0, 0, 3, 0 ), tinybvh::bvhvec4( 1, 0, 3, 0 ), tinybvh::bvhvec4( 0, 1, 3, 0 ) };
    tinybvh::BVH scene;
    scene.Build( tri, 1 );

    TASK_CHECK( scene.IntersectSphere( tinybvh::bvhvec3( 1.2f, 0.0f, 0.0f ), 0.3f ) == false );
    TASK_CHECK( scene.IntersectSphere( tinybvh::bvhvec3( 1.2f, 0.0f, 3.0f ), 0.3f ) == true );
    TASK_CHECK( scene.IntersectSphere( tinybvh::bvhvec3( 1.2f, 0.0f, 6.0f ), 0.3f ) == false );

    tinybvh::Ray centerLine( tinybvh::bvhvec3( 1.2f, 0.0f, 0.0f ), tinybvh::bvhvec3( 0, 0, 1 ) );
    centerLine.hit.t = 6.0f;
    scene.Intersect( centerLine );
    TASK_CHECK( centerLine.hit.t == 6.0f );

    tinybvh::Ray hitRay( tinybvh::bvhvec3( 0.2f, 0.2f, 0.0f ), tinybvh::bvhvec3( 0, 0, 1 ) );
    scene.Intersect( hitRay );
    TASK_CHECK( hitRay.hit.t > 2.9f && hitRay.hit.t < 3.1f );
    TASK_CHECK( scene.IsOccluded( tinybvh::Ray( tinybvh::bvhvec3( 0.2f, 0.2f, 0.0f ),
                                                  tinybvh::bvhvec3( 0, 0, 1 ) ) ) == true );
    TASK_CHECK( scene.IsOccluded( tinybvh::Ray( tinybvh::bvhvec3( 1.2f, 0.0f, 0.0f ),
                                                  tinybvh::bvhvec3( 0, 0, 1 ) ) ) == false );
    return 0;
}

static int CaseCompatibilityNonUniformMirrorTLAS( void )
{
    // One shared unit triangle BLAS used by two instances:
    //   instance 0: identity (mesh at the origin, far from the brush path);
    //   instance 1: non-uniform scale (-2, 3, 1) + mirror X + translation
    //               (10, 10, 0), mapping the local triangle to world
    //               A=(10,10,0), B=(8,10,0), C=(10,13,0).
    // The world brush r=0.5 runs along z through P=(9,11), whose inverse-affine
    // local coordinates are (0.5, 1/3): an interior face contact at
    // z=-0.5, t=7/16, Q=(9,11,0), bary (1/6, 1/2, 1/3). A naive instance-space
    // same-radius sphere would not produce this answer.
    Mesh shared;
    shared.tri( V3( 0, 0, 0 ), V3( 1, 0, 0 ), V3( 0, 1, 0 ) );
    tinybvh::BVH blas;
    blas.Build( shared.v.data(), shared.tris() );

    tinybvh::BLASInstance inst[2];
    inst[0].blasIdx = 0;
    inst[0].transform = Affine( 1, 1, 1, 0, 0, 0 );
    inst[1].blasIdx = 0;
    inst[1].transform = Affine( -2, 3, 1, 10, 10, 0 );
    tinybvh::BVH* blasPtrs[] = { &blas };
    tinybvh::BVH tlas;
    tlas.Build( inst, 2, blasPtrs, 1 );

    // Cross-check our matrix convention against the library's own transform.
    const tinybvh::bvhvec3 localB( 1.0f, 0.0f, 0.0f );
    const tinybvh::bvhvec3 libWorldB = tinybvh::tinybvh_transform_point( localB, inst[1].transform );
    const V3 ourWorldB = ApplyM( inst[1].transform, V3( 1, 0, 0 ) );
    TASK_CHECK( std::fabs( libWorldB.x - ourWorldB.x ) <= 1e-6 );
    TASK_CHECK( std::fabs( libWorldB.y - ourWorldB.y ) <= 1e-6 );
    TASK_CHECK( std::fabs( libWorldB.z - ourWorldB.z ) <= 1e-6 );
    TASK_CHECK( std::fabs( ourWorldB.x - 8.0 ) <= 1e-6 );
    TASK_CHECK( std::fabs( ourWorldB.y - 10.0 ) <= 1e-6 );

    const V3 S( 9, 11, -4 ), E( 9, 11, 4 );
    const double R = 0.5;
    const BrushResult h = tinybvh_brush::SweepBrush( tlas, BV3( S.x, S.y, S.z ), BV3( E.x, E.y, E.z ), R );

    TASK_CHECK( h.status == BrushStatus::Hit );
    TASK_CHECK( h.kind == BrushKind::Touch );
    TASK_CHECK( h.instance == 1 ); // the non-uniform mirrored instance
    TASK_CHECK( h.triangle == 0 ); // shared mesh's only (original) triangle
    TASK_CHECK( std::fabs( h.t - 7.0 / 16.0 ) <= kAbsTol );
    TASK_CHECK( Dist( V3( h.contact ), V3( 9, 11, 0 ) ) <= kAbsTol );
    TASK_CHECK( std::fabs( h.bary[0] - 1.0 / 6.0 ) <= kAbsTol );
    TASK_CHECK( std::fabs( h.bary[1] - 0.5 ) <= kAbsTol );
    TASK_CHECK( std::fabs( h.bary[2] - 1.0 / 3.0 ) <= kAbsTol );
    TASK_CHECK( h.hasNormal && std::fabs( h.normal[2] - -1.0 ) <= 1e-6 );
    TASK_CHECK( VerifyPhysics( "compat-mirror-nonuniform", h, tlas, S, E, R ) );

    // The marked output mesh must display the hit instance (group + material +
    // brush stamp at the real contact), and both shared-mesh instances appear.
    const std::string path = MarkedPath( "tinybvh_brush_marked.obj" );
    TASK_CHECK( !WriteMarkedOBJ( path, tlas, h ).empty() );
    TASK_CHECK( FileContains( path, "# hit_instance=1 hit_triangle=0" ) );
    TASK_CHECK( FileContains( path, "g instance_0_triangle_0" ) );
    TASK_CHECK( FileContains( path, "g instance_1_triangle_0" ) );
    TASK_CHECK( FileContains( path, "usemtl brush_hit_instance" ) );
    TASK_CHECK( FileContains( path, "g brush_mark" ) );
    TASK_CHECK( MarkedOBJShowsHit( path, h ) );
    std::printf( "BRUSH_MARK_OUTPUT %s hit_instance=%d hit_triangle=%d t=%.9f\n",
                  path.c_str(), h.instance, h.triangle, h.t );
    return 0;
}

// ===========================================================================
// Registration: exactly the three review groups, no main() in this TU.
// ===========================================================================

extern "C" const struct task_case task_cases[] = {
    { "normal",       "edge_contact_beyond_centerline",        CaseNormalEdgeMissedCenterline },
    { "normal",       "face_interior_analytic",                CaseNormalFaceInterior },
    { "normal",       "edge_diagonal_analytic",                CaseNormalEdgeDiagonal },
    { "normal",       "vertex_corner_analytic",                CaseNormalVertexCorner },
    { "normal",       "nonunit_parameter_axis",                CaseNormalNonUnitParameterAxis },
    { "normal",       "multi_triangle_original_id",             CaseNormalMultiTriangleSelection },
    { "boundary",     "start_overlap_face",                    CaseBoundaryStartOverlap },
    { "boundary",     "center_on_surface_no_normal",           CaseBoundaryCenterOnSurfaceNoNormal },
    { "boundary",     "stationary_sphere",                     CaseBoundaryStationarySphere },
    { "boundary",     "invalid_arguments_distinct_from_nohit", CaseBoundaryInvalidArguments },
    { "boundary",     "tie_triangle_ids",                      CaseBoundaryTieTriangleIds },
    { "boundary",     "tie_instance_ids",                      CaseBoundaryTieInstanceIds },
    { "compatibility","legacy_intersect_api_preserved",        CaseCompatibilityLegacyAPI },
    { "compatibility","tlas_nonuniform_mirror_marked_output",  CaseCompatibilityNonUniformMirrorTLAS },
};

extern "C" const size_t task_case_count = sizeof( task_cases ) / sizeof( task_cases[0] );
