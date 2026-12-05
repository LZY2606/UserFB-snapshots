// checks/brush_sweep.cpp - regression for the continuous sphere-brush entry.
//
// Registered with task_review/check.h as the three review groups:
//   normal        - face / edge / vertex contacts, long parameter axis,
//                   start overlap, multi-node scene and the marked output mesh
//   boundary      - static sphere, invalid vs no-contact statuses, id ties,
//                   start touch / end parameter / center-on-surface normal
//   compatibility - the original Intersect / IsOccluded / IntersectSphere APIs
//                   still work, and TLAS instances with non-uniform scale and
//                   mirroring of a shared mesh
//
// This TU only includes the public declaration header; TINYBVH_IMPLEMENTATION
// is defined solely in tiny_bvh_brush.cpp. There is no main() here:
// task_review/driver.c supplies it and runs task_cases.

#include "task_review/check.h"
#include "tiny_bvh_brush.h"

#include <array>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <limits>
#include <string>
#include <vector>

using namespace tinybvh;

namespace {

constexpr double kTol = 2e-5; // required absolute accuracy for unit-scale cases

bvhvec4 V4( double x, double y, double z )
{
    return bvhvec4( static_cast<float>( x ), static_cast<float>( y ), static_cast<float>( z ), 0.0f );
}

bool Near( double a, double b, double tol = kTol ) { return std::fabs( a - b ) <= tol; }

// Build a standalone standard CPU BVH from an array of triangles (3 verts each).
BVH MakeBVH( const std::vector<bvhvec4>& tris )
{
    BVH scene;
    scene.Build( tris.data(), static_cast<uint32_t>( tris.size() / 3 ) );
    return scene;
}

// Extract the actual world triangle referenced by a BrushHit through the
// existing BVH / TLAS instance data.
void WorldTriangle( const BVH& scene, const BrushHit& h, double W[3][3] )
{
    if ( h.instanceId < 0 )
    {
        for ( int k = 0; k < 3; ++k )
        {
            const bvhvec4& v = scene.verts[static_cast<uint32_t>( h.triangleId ) * 3 + k];
            W[k][0] = v.x; W[k][1] = v.y; W[k][2] = v.z;
        }
        return;
    }
    const BLASInstance& inst = scene.instList[static_cast<uint32_t>( h.instanceId )];
    const BVH& blas = *static_cast<const BVH*>( scene.blasList[inst.blasIdx] );
    for ( int k = 0; k < 3; ++k )
    {
        const bvhvec4& lv = blas.verts[static_cast<uint32_t>( h.triangleId ) * 3 + k];
        const float* c = inst.transform.cell;
        const double x = lv.x, y = lv.y, z = lv.z;
        W[k][0] = c[0] * x + c[1] * y + c[2] * z + c[3];
        W[k][1] = c[4] * x + c[5] * y + c[6] * z + c[7];
        W[k][2] = c[8] * x + c[9] * y + c[10] * z + c[11];
    }
}

struct BackSubReport
{
    double centerDistance = 0.0;
    double resultDistanceErr = 0.0;
    double distanceToRadiusErr = 0.0;
    double baryReconstructErr = 0.0;
    double barySum = 0.0;
    double baryMin = 0.0;
    double normalErr = 0.0;
    double normalLength = 0.0;
    bool normalChecked = false;
};

// Back-substitute the reported t / contact / barycentrics / normal against the
// actual world triangle and the segment definition.
BackSubReport VerifyBackSub( const BVH& scene, const BrushHit& h,
                             const bvhvec3& p0, const bvhvec3& p1, float radius )
{
    BackSubReport r;
    const double t = h.t;
    const double cx = p0.x + ( p1.x - p0.x ) * t;
    const double cy = p0.y + ( p1.y - p0.y ) * t;
    const double cz = p0.z + ( p1.z - p0.z ) * t;
    const double dx = cx - h.contact[0], dy = cy - h.contact[1], dz = cz - h.contact[2];
    r.centerDistance = std::sqrt( dx * dx + dy * dy + dz * dz );
    r.resultDistanceErr = std::fabs( r.centerDistance - h.centerDistance );
    r.distanceToRadiusErr = std::fabs( r.centerDistance - static_cast<double>( radius ) );

    double W[3][3];
    WorldTriangle( scene, h, W );
    const double px = h.barycentric[0] * W[0][0] + h.barycentric[1] * W[1][0] + h.barycentric[2] * W[2][0];
    const double py = h.barycentric[0] * W[0][1] + h.barycentric[1] * W[1][1] + h.barycentric[2] * W[2][1];
    const double pz = h.barycentric[0] * W[0][2] + h.barycentric[1] * W[1][2] + h.barycentric[2] * W[2][2];
    r.baryReconstructErr = std::max( { std::fabs( px - h.contact[0] ),
                                       std::fabs( py - h.contact[1] ),
                                       std::fabs( pz - h.contact[2] ) } );
    r.barySum = h.barycentric[0] + h.barycentric[1] + h.barycentric[2];
    r.baryMin = std::min( { h.barycentric[0], h.barycentric[1], h.barycentric[2] } );

    if ( h.normalValid )
    {
        r.normalChecked = true;
        const double inv = 1.0 / r.centerDistance;
        const double nx = dx * inv, ny = dy * inv, nz = dz * inv;
        r.normalErr = std::max( { std::fabs( nx - h.normal[0] ),
                                  std::fabs( ny - h.normal[1] ),
                                  std::fabs( nz - h.normal[2] ) } );
        r.normalLength = std::sqrt( h.normal[0] * h.normal[0] +
                                     h.normal[1] * h.normal[1] +
                                     h.normal[2] * h.normal[2] );
    }
    return r;
}

void PrintHit( const char* tag, const BrushHit& h )
{
    std::printf( "    %s status=%d kind=%d t=%.9f inst=%d tri=%d point=(%.6f,%.6f,%.6f) "
                 "bary=(%.4f,%.4f,%.4f) nValid=%d dist=%.6f\n",
                 tag, static_cast<int>( h.status ), static_cast<int>( h.kind ), h.t,
                 h.instanceId, h.triangleId, h.contact[0], h.contact[1], h.contact[2],
                 h.barycentric[0], h.barycentric[1], h.barycentric[2],
                 static_cast<int>( h.normalValid ), h.centerDistance );
}

// ---- marked output mesh (the editor's brush-stroke result) -----------------

struct MarkedTriangle
{
    double w[3][3];
    int32_t instance = -1;
    int32_t triangle = -1;
    double t = 0.0;
    int kind = 0;
    double contact[3] = { 0, 0, 0 };
};

void PaintMark( const BVH& scene, const BrushHit& h, std::vector<MarkedTriangle>& mesh )
{
    MarkedTriangle m{};
    WorldTriangle( scene, h, m.w );
    m.instance = h.instanceId;
    m.triangle = h.triangleId;
    m.t = h.t;
    m.kind = static_cast<int>( h.kind );
    for ( int k = 0; k < 3; ++k ) m.contact[k] = h.contact[k];
    mesh.push_back( m );
}

void WriteMarkedOBJ( const std::vector<MarkedTriangle>& mesh, const std::string& path )
{
    std::ofstream out( path );
    out << "# TinyBVH brush sweep regression - brush-marked output mesh\n";
    out << "# Each face is the actual world triangle selected by a brush query;\n";
    out << "# the group name carries the hit instance and input triangle id.\n";
    out << "o brush_marked_mesh\n";
    int vertexBase = 1;
    for ( size_t i = 0; i < mesh.size(); ++i )
    {
        const MarkedTriangle& m = mesh[i];
        out << "# mark[" << i << "] instance=" << m.instance << " triangle=" << m.triangle
            << " t=" << m.t << " kind=" << m.kind
            << " contact=(" << m.contact[0] << ',' << m.contact[1] << ',' << m.contact[2] << ")\n";
        out << "g brush_inst_" << m.instance << "_tri_" << m.triangle << "\n";
        for ( int k = 0; k < 3; ++k )
            out << "v " << m.w[k][0] << ' ' << m.w[k][1] << ' ' << m.w[k][2] << '\n';
        out << "f " << vertexBase << ' ' << ( vertexBase + 1 ) << ' ' << ( vertexBase + 2 ) << '\n';
        vertexBase += 3;
    }
}

// Two instances sharing one BLAS:
//  inst 0: non-uniform scale (2,4,1), no translation
//  inst 1: mirror x (-1) plus translation (20,0,0)
// The vertex array is owned by this scene and outlives the BLAS: TinyBVH
// references the caller's triangle storage instead of copying it.
struct MirrorScene
{
    std::vector<bvhvec4> mesh;
    BVH blas;
    std::vector<BLASInstance> insts;
    BVH tlas;
    BVH* blasPtrs[1];
    MirrorScene()
        : mesh{ V4( 0, 0, 0 ), V4( 1, 0, 0 ), V4( 0, 1, 0 ) },
          blas(), insts( 2 ), blasPtrs{ &blas }
    {
        blas.Build( mesh.data(), 1 );
        for ( int i = 0; i < 16; ++i ) insts[0].transform.cell[i] = 0.0f;
        insts[0].transform.cell[0] = 2.0f;   // sx
        insts[0].transform.cell[5] = 4.0f;   // sy
        insts[0].transform.cell[10] = 1.0f;   // sz
        insts[0].transform.cell[15] = 1.0f;
        insts[0].blasIdx = 0;
        insts[0].InvertTransform();
        insts[0].Update( &blas );

        for ( int i = 0; i < 16; ++i ) insts[1].transform.cell[i] = 0.0f;
        insts[1].transform.cell[0] = -1.0f;  // mirror x
        insts[1].transform.cell[5] = 1.0f;
        insts[1].transform.cell[10] = 1.0f;
        insts[1].transform.cell[3] = 20.0f;  // tx
        insts[1].transform.cell[15] = 1.0f;
        insts[1].blasIdx = 0;
        insts[1].InvertTransform();
        insts[1].Update( &blas );

        tlas.Build( insts.data(), 2, blasPtrs, 1 );
    }
};

} // namespace

// ============================================================================
// NORMAL group
// ============================================================================

// The motivating case: the center ray at (3,-0.5) along z misses the triangle
// (its z=0 crossing is outside), but radius 1 reaches the interior of edge AB
// at (3,0,0). The first contact is the edge, analytically at
// t = 0.5 - sqrt(3)/8.
static int case_normal_edge_center_miss( void )
{
    std::vector<bvhvec4> tris = { V4( 0, 0, 0 ), V4( 4, 0, 0 ), V4( 0, 4, 0 ) };
    BVH scene = MakeBVH( tris );
    const bvhvec3 p0( 3.0f, -0.5f, -2.0f ), p1( 3.0f, -0.5f, 2.0f );
    BrushHit h;
    const BrushStatus st = BrushSweep( scene, p0, p1, 1.0f, h );
    PrintHit( "edge-center-miss", h );
    const double expT = 0.5 - std::sqrt( 3.0 ) / 8.0;

    TASK_CHECK( st == BrushStatus::Contact );
    TASK_CHECK( h.status == BrushStatus::Contact );
    TASK_CHECK( h.kind == BrushContactKind::Touch );
    TASK_CHECK( h.instanceId == -1 );
    TASK_CHECK( h.triangleId == 0 );
    TASK_CHECK( Near( h.t, expT ) );
    TASK_CHECK( Near( h.contact[0], 3.0 ) && Near( h.contact[1], 0.0 ) && Near( h.contact[2], 0.0 ) );
    TASK_CHECK( Near( h.barycentric[0], 0.25 ) );
    TASK_CHECK( Near( h.barycentric[1], 0.75 ) );
    TASK_CHECK( Near( h.barycentric[2], 0.0 ) );
    TASK_CHECK( h.normalValid );
    TASK_CHECK( Near( h.normal[0], 0.0 ) );
    TASK_CHECK( Near( h.normal[1], -0.5 ) );
    TASK_CHECK( Near( h.normal[2], -std::sqrt( 3.0 ) / 2.0 ) );

    const BackSubReport bs = VerifyBackSub( scene, h, p0, p1, 1.0f );
    TASK_CHECK( bs.resultDistanceErr < 1e-9 );
    TASK_CHECK( bs.distanceToRadiusErr < kTol );
    TASK_CHECK( bs.baryReconstructErr < kTol );
    TASK_CHECK( std::fabs( bs.barySum - 1.0 ) < 1e-9 && bs.baryMin >= -1e-9 );
    TASK_CHECK( bs.normalChecked && bs.normalErr < kTol && std::fabs( bs.normalLength - 1.0 ) < 1e-9 );

    // The original center ray genuinely misses the triangle.
    Ray ray( bvhvec3( 3.0f, -0.5f, -2.0f ), bvhvec3( 0.0f, 0.0f, 1.0f ) );
    ray.hit.t = 6.0f;
    scene.Intersect( ray );
    TASK_CHECK( ray.hit.t == 6.0f );
    return 0;
}

// Independently solvable face (interior) contact: vertical path through
// (1,1), first plane touch at z=-1 -> t = 1/3, bary (0.5,0.25,0.25).
static int case_normal_face_interior( void )
{
    std::vector<bvhvec4> tris = { V4( 0, 0, 0 ), V4( 4, 0, 0 ), V4( 0, 4, 0 ) };
    BVH scene = MakeBVH( tris );
    const bvhvec3 p0( 1.0f, 1.0f, -3.0f ), p1( 1.0f, 1.0f, 3.0f );
    BrushHit h;
    TASK_CHECK( BrushSweep( scene, p0, p1, 1.0f, h ) == BrushStatus::Contact );
    PrintHit( "face", h );
    TASK_CHECK( h.kind == BrushContactKind::Touch );
    TASK_CHECK( Near( h.t, 1.0 / 3.0 ) );
    TASK_CHECK( Near( h.contact[0], 1.0 ) && Near( h.contact[1], 1.0 ) && Near( h.contact[2], 0.0 ) );
    TASK_CHECK( Near( h.barycentric[0], 0.5 ) && Near( h.barycentric[1], 0.25 ) && Near( h.barycentric[2], 0.25 ) );
    TASK_CHECK( h.normalValid && Near( h.normal[0], 0.0 ) && Near( h.normal[1], 0.0 ) && Near( h.normal[2], -1.0 ) );
    const BackSubReport bs = VerifyBackSub( scene, h, p0, p1, 1.0f );
    TASK_CHECK( bs.distanceToRadiusErr < kTol && bs.baryReconstructErr < kTol && bs.normalErr < kTol );
    return 0;
}

// Independently solvable edge contact: the path runs inside the triangle
// plane along +y at x=0; the first touch is the midpoint of base edge
// V0=(-2,0,0)..V1=(2,0,0) at y=-0.5, t=5/12, normal (0,-1,0).
static int case_normal_edge_independent( void )
{
    std::vector<bvhvec4> tris = { V4( -2, 0, 0 ), V4( 2, 0, 0 ), V4( 0, 2, 0 ) };
    BVH scene = MakeBVH( tris );
    const bvhvec3 p0( 0.0f, -3.0f, 0.0f ), p1( 0.0f, 3.0f, 0.0f );
    BrushHit h;
    TASK_CHECK( BrushSweep( scene, p0, p1, 0.5f, h ) == BrushStatus::Contact );
    PrintHit( "edge", h );
    const double expT = ( -0.5 - ( -3.0 ) ) / 6.0;
    TASK_CHECK( Near( h.t, expT ) );
    TASK_CHECK( Near( h.contact[0], 0.0 ) && Near( h.contact[1], 0.0 ) && Near( h.contact[2], 0.0 ) );
    TASK_CHECK( Near( h.barycentric[0], 0.5 ) && Near( h.barycentric[1], 0.5 ) && Near( h.barycentric[2], 0.0 ) );
    TASK_CHECK( h.normalValid && Near( h.normal[1], -1.0 ) );
    const BackSubReport bs = VerifyBackSub( scene, h, p0, p1, 0.5f );
    TASK_CHECK( bs.distanceToRadiusErr < kTol && bs.baryReconstructErr < kTol && bs.normalErr < kTol );
    return 0;
}

// Independently solvable vertex (corner) contact: the path stays in the
// corner Voronoi region of V0=(0,0,0) at xy=(-0.3,-0.4) (horizontal distance
// 0.5); radius 1 gives z*=-sqrt(0.75), t=(z*+3)/6, contact exactly V0.
static int case_normal_vertex_corner( void )
{
    std::vector<bvhvec4> tris = { V4( 0, 0, 0 ), V4( 2, 0, 0 ), V4( 0, 2, 0 ) };
    BVH scene = MakeBVH( tris );
    const bvhvec3 p0( -0.3f, -0.4f, -3.0f ), p1( -0.3f, -0.4f, 3.0f );
    BrushHit h;
    TASK_CHECK( BrushSweep( scene, p0, p1, 1.0f, h ) == BrushStatus::Contact );
    PrintHit( "vertex", h );
    const double zs = -std::sqrt( 0.75 );
    const double expT = ( zs + 3.0 ) / 6.0;
    TASK_CHECK( h.triangleId == 0 );
    TASK_CHECK( Near( h.t, expT ) );
    TASK_CHECK( Near( h.contact[0], 0.0 ) && Near( h.contact[1], 0.0 ) && Near( h.contact[2], 0.0 ) );
    TASK_CHECK( Near( h.barycentric[0], 1.0 ) && Near( h.barycentric[1], 0.0 ) && Near( h.barycentric[2], 0.0 ) );
    TASK_CHECK( h.normalValid );
    TASK_CHECK( Near( h.normal[0], -0.3 ) && Near( h.normal[1], -0.4 ) && Near( h.normal[2], zs ) );
    const BackSubReport bs = VerifyBackSub( scene, h, p0, p1, 1.0f );
    TASK_CHECK( bs.distanceToRadiusErr < kTol && bs.baryReconstructErr < kTol && bs.normalErr < kTol );
    return 0;
}

// The segment vector is 100 units long: t must remain the normalized segment
// parameter (first face touch at z=-2 -> t=0.48), not arc length.
static int case_normal_nonunit_parameter_axis( void )
{
    std::vector<bvhvec4> tris = { V4( 0, 0, 0 ), V4( 4, 0, 0 ), V4( 0, 4, 0 ) };
    BVH scene = MakeBVH( tris );
    const bvhvec3 p0( 1.0f, 1.0f, -50.0f ), p1( 1.0f, 1.0f, 50.0f );
    BrushHit h;
    TASK_CHECK( BrushSweep( scene, p0, p1, 2.0f, h ) == BrushStatus::Contact );
    PrintHit( "long-axis", h );
    TASK_CHECK( Near( h.t, 0.48 ) );
    TASK_CHECK( Near( h.contact[0], 1.0 ) && Near( h.contact[1], 1.0 ) && Near( h.contact[2], 0.0 ) );
    // Arc-length travel to the contact equals t * |end-start|.
    const double travel = h.t * 100.0;
    TASK_CHECK( Near( travel, 48.0, 1e-6 ) );
    const BackSubReport bs = VerifyBackSub( scene, h, p0, p1, 2.0f );
    TASK_CHECK( bs.distanceToRadiusErr < kTol && bs.baryReconstructErr < kTol );

    // A short axis with a fractional t as well.
    const bvhvec3 q0( 0.5f, 0.2f, -0.3f ), q1( 0.5f, 0.2f, 0.3f );
    BrushHit h2;
    TASK_CHECK( BrushSweep( scene, q0, q1, 0.1f, h2 ) == BrushStatus::Contact );
    TASK_CHECK( Near( h2.t, 1.0 / 3.0, 1e-5 ) );
    TASK_CHECK( Near( h2.contact[2], 0.0, 1e-5 ) );
    return 0;
}

// Start center is strictly inside the radius above the triangle interior:
// report t=0 with Overlap and the closest surface point / bary / normal.
static int case_normal_start_overlap( void )
{
    std::vector<bvhvec4> tris = { V4( 0, 0, 0 ), V4( 4, 0, 0 ), V4( 0, 4, 0 ) };
    BVH scene = MakeBVH( tris );
    const bvhvec3 p0( 1.0f, 1.0f, 0.5f ), p1( 1.0f, 1.0f, 2.0f );
    BrushHit h;
    TASK_CHECK( BrushSweep( scene, p0, p1, 1.0f, h ) == BrushStatus::Contact );
    PrintHit( "start-overlap", h );
    TASK_CHECK( h.t == 0.0 );
    TASK_CHECK( h.kind == BrushContactKind::Overlap );
    TASK_CHECK( Near( h.contact[0], 1.0 ) && Near( h.contact[1], 1.0 ) && Near( h.contact[2], 0.0 ) );
    TASK_CHECK( Near( h.barycentric[0], 0.5 ) && Near( h.barycentric[1], 0.25 ) && Near( h.barycentric[2], 0.25 ) );
    TASK_CHECK( Near( h.centerDistance, 0.5, 1e-12 ) );
    TASK_CHECK( h.normalValid && Near( h.normal[2], 1.0 ) );
    const BackSubReport bs = VerifyBackSub( scene, h, p0, p1, 1.0f );
    TASK_CHECK( bs.resultDistanceErr < 1e-9 && bs.baryReconstructErr < kTol && bs.normalErr < kTol );
    return 0;
}

// A 5x5 grid of disjoint triangles exercises a multi-node BVH: the brush must
// return the exact input triangle id (12) whose edge is hit, not a neighbor.
static int case_normal_grid_triangle_id( void )
{
    std::vector<bvhvec4> tris;
    for ( int j = 0; j < 5; ++j )
        for ( int i = 0; i < 5; ++i )
        {
            const double ox = i * 3.0, oy = j * 3.0;
            tris.push_back( V4( ox, oy, 0 ) );
            tris.push_back( V4( ox + 1.0, oy, 0 ) );
            tris.push_back( V4( ox, oy + 1.0, 0 ) );
        }
    const uint32_t targetId = 12; // i=2,j=2 -> offset (6,6)
    TASK_CHECK( tris.size() / 3 == 25 && targetId < tris.size() / 3 );
    BVH scene = MakeBVH( tris );
    const bvhvec3 p0( 6.5f, 5.7f, -2.0f ), p1( 6.5f, 5.7f, 2.0f );
    BrushHit h;
    TASK_CHECK( BrushSweep( scene, p0, p1, 0.5f, h ) == BrushStatus::Contact );
    PrintHit( "grid", h );
    TASK_CHECK( h.triangleId == static_cast<int32_t>( targetId ) );
    TASK_CHECK( h.instanceId == -1 );
    TASK_CHECK( Near( h.t, 0.4, 2e-5 ) );
    TASK_CHECK( Near( h.contact[0], 6.5 ) && Near( h.contact[1], 6.0 ) && Near( h.contact[2], 0.0 ) );
    TASK_CHECK( Near( h.barycentric[0], 0.5 ) && Near( h.barycentric[1], 0.5 ) );
    const BackSubReport bs = VerifyBackSub( scene, h, p0, p1, 0.5f );
    TASK_CHECK( bs.distanceToRadiusErr < kTol && bs.baryReconstructErr < kTol );
    return 0;
}

// End-to-end brush painting: run strokes over the shared-mesh non-uniform /
// mirror TLAS and record the marked output mesh. The written OBJ groups expose
// the hit instance ids; every mark is back-substitution verified.
static int case_normal_marked_output_mesh( void )
{
    MirrorScene ms;
    std::vector<MarkedTriangle> marked;

    const bvhvec3 a0( 1.0f, -0.6f, -3.0f ), a1( 1.0f, -0.6f, 3.0f );
    BrushHit h0;
    TASK_CHECK( BrushSweep( ms.tlas, a0, a1, 1.0f, h0 ) == BrushStatus::Contact );
    PrintHit( "mark-inst0", h0 );
    TASK_CHECK( h0.instanceId == 0 && h0.triangleId == 0 );
    TASK_CHECK( Near( h0.t, ( -0.8 + 3.0 ) / 6.0 ) );
    PaintMark( ms.tlas, h0, marked );
    BackSubReport b0 = VerifyBackSub( ms.tlas, h0, a0, a1, 1.0f );
    TASK_CHECK( b0.distanceToRadiusErr < kTol && b0.baryReconstructErr < kTol && b0.normalErr < kTol );

    const bvhvec3 b0p( 19.5f, -0.6f, -3.0f ), b1p( 19.5f, -0.6f, 3.0f );
    BrushHit h1;
    TASK_CHECK( BrushSweep( ms.tlas, b0p, b1p, 1.0f, h1 ) == BrushStatus::Contact );
    PrintHit( "mark-inst1", h1 );
    TASK_CHECK( h1.instanceId == 1 && h1.triangleId == 0 );
    TASK_CHECK( Near( h1.t, ( -0.8 + 3.0 ) / 6.0 ) );
    PaintMark( ms.tlas, h1, marked );
    BackSubReport b1 = VerifyBackSub( ms.tlas, h1, b0p, b1p, 1.0f );
    TASK_CHECK( b1.distanceToRadiusErr < kTol && b1.baryReconstructErr < kTol && b1.normalErr < kTol );

    TASK_CHECK( marked.size() == 2 );
    TASK_CHECK( marked[0].instance == 0 && marked[1].instance == 1 );
    TASK_CHECK( Near( marked[0].w[1][0], 2.0 ) && Near( marked[0].w[2][1], 4.0 ) ); // scaled world tri
    TASK_CHECK( Near( marked[1].w[0][0], 20.0 ) && Near( marked[1].w[1][0], 19.0 ) );  // mirrored world tri

    const std::string outPath = "brush_marked_output.obj";
    WriteMarkedOBJ( marked, outPath );
    std::FILE* f = std::fopen( outPath.c_str(), "rb" );
    TASK_CHECK( f != nullptr );
    if ( f ) std::fclose( f );
    std::printf( "    BRUSH_MARK_OUTPUT file=%s abs=%s marks=%zu instances=%d,%d\n",
                 outPath.c_str(), std::filesystem::current_path().string().c_str(),
                 marked.size(), marked[0].instance, marked[1].instance );
    return 0;
}

// ============================================================================
// BOUNDARY group
// ============================================================================

// Start == end: one stationary sphere query. Touch / overlap / no-hit must all
// be handled, and a center exactly on the surface must report no valid normal.
static int case_boundary_static_sphere( void )
{
    std::vector<bvhvec4> tris = { V4( 0, 0, 0 ), V4( 4, 0, 0 ), V4( 0, 4, 0 ) };
    BVH scene = MakeBVH( tris );

    BrushHit touch;
    TASK_CHECK( BrushSweep( scene, bvhvec3( 1, 1, 1 ), bvhvec3( 1, 1, 1 ), 1.0f, touch ) == BrushStatus::Contact );
    PrintHit( "static-touch", touch );
    TASK_CHECK( touch.t == 0.0 && touch.kind == BrushContactKind::Touch );
    TASK_CHECK( Near( touch.contact[0], 1.0 ) && Near( touch.contact[1], 1.0 ) );
    TASK_CHECK( touch.normalValid && Near( touch.normal[2], 1.0 ) );

    BrushHit overlap;
    TASK_CHECK( BrushSweep( scene, bvhvec3( 1, 1, 0.3f ), bvhvec3( 1, 1, 0.3f ), 1.0f, overlap ) == BrushStatus::Contact );
    PrintHit( "static-overlap", overlap );
    TASK_CHECK( overlap.t == 0.0 && overlap.kind == BrushContactKind::Overlap );
    // 0.3 is stored as float; compare against the promoted float value.
    TASK_CHECK( Near( overlap.centerDistance, static_cast<double>( 0.3f ), 1e-9 ) );

    // Center exactly on the triangle surface (interior point): strict overlap
    // with zero center-to-surface direction -> normal explicitly invalid.
    BrushHit onSurface;
    TASK_CHECK( BrushSweep( scene, bvhvec3( 1, 1, 0 ), bvhvec3( 1, 1, 0 ), 1.0f, onSurface ) == BrushStatus::Contact );
    PrintHit( "static-on-surface", onSurface );
    TASK_CHECK( onSurface.kind == BrushContactKind::Overlap && onSurface.t == 0.0 );
    TASK_CHECK( !onSurface.normalValid );
    TASK_CHECK( onSurface.normal[0] == 0.0 && onSurface.normal[1] == 0.0 && onSurface.normal[2] == 0.0 );

    BrushHit far;
    TASK_CHECK( BrushSweep( scene, bvhvec3( 0, 0, 10 ), bvhvec3( 0, 0, 10 ), 1.0f, far ) == BrushStatus::NoContact );
    TASK_CHECK( far.status == BrushStatus::NoContact && far.triangleId == -1 && far.instanceId == -1 );

    // Convenience by-value overload returns the same distinction.
    const BrushHit v = BrushSweep( scene, bvhvec3( 1, 1, 1 ), bvhvec3( 1, 1, 1 ), 1.0f );
    TASK_CHECK( v.status == BrushStatus::Contact && v.kind == BrushContactKind::Touch );
    return 0;
}

// Illegal parameters and genuine no-hit must be distinct statuses; the output
// is always assigned coherently and a valid query after an invalid one works.
static int case_boundary_invalid_vs_no_contact( void )
{
    std::vector<bvhvec4> tris = { V4( 0, 0, 0 ), V4( 1, 0, 0 ), V4( 0, 1, 0 ) };
    BVH scene = MakeBVH( tris );
    BrushHit h;

    TASK_CHECK( BrushSweep( scene, bvhvec3( 0, 0, -1 ), bvhvec3( 0, 0, 1 ), 0.0f, h ) == BrushStatus::InvalidArguments );
    TASK_CHECK( h.status == BrushStatus::InvalidArguments );
    TASK_CHECK( BrushSweep( scene, bvhvec3( 0, 0, -1 ), bvhvec3( 0, 0, 1 ), -1.0f, h ) == BrushStatus::InvalidArguments );
    TASK_CHECK( BrushSweep( scene, bvhvec3( NAN, 0, 0 ), bvhvec3( 0, 0, 1 ), 1.0f, h ) == BrushStatus::InvalidArguments );
    TASK_CHECK( BrushSweep( scene, bvhvec3( 0, 0, -1 ), bvhvec3( INFINITY, 0, 0 ), 1.0f, h ) == BrushStatus::InvalidArguments );
    TASK_CHECK( BrushSweep( scene, bvhvec3( 0, 0, -1 ), bvhvec3( 0, 0, 1 ), std::numeric_limits<float>::quiet_NaN(), h )
                == BrushStatus::InvalidArguments );

    BVH empty;
    TASK_CHECK( BrushSweep( empty, bvhvec3( 0, 0, -1 ), bvhvec3( 0, 0, 1 ), 1.0f, h )
                == BrushStatus::InvalidArguments );

    TASK_CHECK( BrushSweep( scene, bvhvec3( 5, 5, 5 ), bvhvec3( 6, 6, 6 ), 1.0f, h ) == BrushStatus::NoContact );
    TASK_CHECK( h.status == BrushStatus::NoContact && h.kind == BrushContactKind::None );
    TASK_CHECK( h.triangleId == -1 && h.instanceId == -1 );

    // The scene and entry remain usable after rejected calls.
    BrushHit ok;
    TASK_CHECK( BrushSweep( scene, bvhvec3( 0.5f, 0.2f, -1 ), bvhvec3( 0.5f, 0.2f, 1 ), 0.3f, ok )
                == BrushStatus::Contact );
    PrintHit( "after-invalid", ok );
    TASK_CHECK( ok.triangleId == 0 );
    return 0;
}

// Two input triangles share edge AB=(0,0)-(4,0); the brush touches that edge
// at t=0.25 with analytically identical geometry for both. The tie must pick
// the smaller input triangle number (0), without moving any geometry.
static int case_boundary_tie_triangle_id( void )
{
    std::vector<bvhvec4> tris = {
        V4( 0, 0, 0 ), V4( 4, 0, 0 ), V4( 0, 3, 0 ),
        V4( 0, 0, 0 ), V4( 4, 0, 0 ), V4( 0, -3, 0 )
    };
    BVH scene = MakeBVH( tris );
    const bvhvec3 p0( 2.0f, 0.0f, -2.0f ), p1( 2.0f, 0.0f, 2.0f );
    BrushHit h;
    TASK_CHECK( BrushSweep( scene, p0, p1, 1.0f, h ) == BrushStatus::Contact );
    PrintHit( "tie-tri", h );
    TASK_CHECK( Near( h.t, 0.25 ) );
    TASK_CHECK( h.triangleId == 0 );
    TASK_CHECK( h.instanceId == -1 );
    TASK_CHECK( Near( h.contact[0], 2.0 ) && Near( h.contact[1], 0.0 ) && Near( h.contact[2], 0.0 ) );
    TASK_CHECK( Near( h.barycentric[0], 0.5 ) && Near( h.barycentric[1], 0.5 ) && Near( h.barycentric[2], 0.0 ) );
    const BackSubReport bs = VerifyBackSub( scene, h, p0, p1, 1.0f );
    TASK_CHECK( bs.distanceToRadiusErr < kTol && bs.baryReconstructErr < kTol );
    return 0;
}

// Two identity instances of one BLAS occupy the same world geometry and are
// contacted at the same parameter; the tie must pick instance number 0.
static int case_boundary_tie_instance_id( void )
{
    std::vector<bvhvec4> mesh = { V4( 0, 0, 0 ), V4( 4, 0, 0 ), V4( 0, 4, 0 ) };
    BVH blas = MakeBVH( mesh );
    std::vector<BLASInstance> insts( 2 );
    insts[0].blasIdx = 0;
    insts[1].blasIdx = 0;
    insts[0].InvertTransform();
    insts[1].InvertTransform();
    insts[0].Update( &blas );
    insts[1].Update( &blas );
    BVH* ptrs[1] = { &blas };
    BVH tlas;
    tlas.Build( insts.data(), 2, ptrs, 1 );

    const bvhvec3 p0( 3.0f, -0.5f, -2.0f ), p1( 3.0f, -0.5f, 2.0f );
    BrushHit h;
    TASK_CHECK( BrushSweep( tlas, p0, p1, 1.0f, h ) == BrushStatus::Contact );
    PrintHit( "tie-inst", h );
    const double expT = 0.5 - std::sqrt( 3.0 ) / 8.0;
    TASK_CHECK( Near( h.t, expT ) );
    TASK_CHECK( h.instanceId == 0 );
    TASK_CHECK( h.triangleId == 0 );
    TASK_CHECK( Near( h.contact[0], 3.0 ) && Near( h.contact[1], 0.0 ) );
    const BackSubReport bs = VerifyBackSub( tlas, h, p0, p1, 1.0f );
    TASK_CHECK( bs.distanceToRadiusErr < kTol && bs.baryReconstructErr < kTol );
    return 0;
}

// Exact start tangency (t=0 Touch) and a first contact exactly at the end
// parameter t=1.
static int case_boundary_start_touch_and_endpoint( void )
{
    std::vector<bvhvec4> tris = { V4( 0, 0, 0 ), V4( 4, 0, 0 ), V4( 0, 4, 0 ) };
    BVH scene = MakeBVH( tris );

    // Start exactly one radius above the interior: t=0 Touch, normal +z.
    {
        const bvhvec3 p0( 1.0f, 1.0f, 1.0f ), p1( 1.0f, 1.0f, 3.0f );
        BrushHit h;
        TASK_CHECK( BrushSweep( scene, p0, p1, 1.0f, h ) == BrushStatus::Contact );
        PrintHit( "start-touch", h );
        TASK_CHECK( h.t == 0.0 && h.kind == BrushContactKind::Touch );
        TASK_CHECK( h.normalValid && Near( h.normal[2], 1.0 ) );
        const BackSubReport bs = VerifyBackSub( scene, h, p0, p1, 1.0f );
        TASK_CHECK( bs.distanceToRadiusErr < kTol );
    }
    // End center sits exactly one radius above the face; the whole preceding
    // segment is farther, so the first contact is at t=1.
    {
        const bvhvec3 p0( 1.0f, 1.0f, 3.0f ), p1( 1.0f, 1.0f, 1.0f );
        BrushHit h;
        TASK_CHECK( BrushSweep( scene, p0, p1, 1.0f, h ) == BrushStatus::Contact );
        PrintHit( "endpoint-t1", h );
        TASK_CHECK( Near( h.t, 1.0, 1e-12 ) );
        TASK_CHECK( h.kind == BrushContactKind::Touch );
        TASK_CHECK( Near( h.contact[0], 1.0 ) && Near( h.contact[1], 1.0 ) && Near( h.contact[2], 0.0 ) );
        TASK_CHECK( h.normalValid && Near( h.normal[2], 1.0 ) );
        const BackSubReport bs = VerifyBackSub( scene, h, p0, p1, 1.0f );
        TASK_CHECK( bs.distanceToRadiusErr < kTol && bs.baryReconstructErr < kTol );
    }
    return 0;
}

// ============================================================================
// COMPATIBILITY group
// ============================================================================

// The original TinyBVH queries must remain available and behave exactly as
// before; the new brush entry is additive.
static int case_compatibility_original_queries( void )
{
    const bvhvec4 triangle[] = {
        bvhvec4( 0, 0, 3, 0 ), bvhvec4( 1, 0, 3, 0 ), bvhvec4( 0, 1, 3, 0 )
    };
    BVH scene;
    scene.Build( triangle, 1 );

    const bool start = scene.IntersectSphere( bvhvec3( 1.2f, 0.0f, 0.0f ), 0.3f );
    const bool middle = scene.IntersectSphere( bvhvec3( 1.2f, 0.0f, 3.0f ), 0.3f );
    const bool end = scene.IntersectSphere( bvhvec3( 1.2f, 0.0f, 6.0f ), 0.3f );
    TASK_CHECK( !start && middle && !end );

    Ray centerLine( bvhvec3( 1.2f, 0.0f, 0.0f ), bvhvec3( 0, 0, 1 ) );
    centerLine.hit.t = 6.0f;
    scene.Intersect( centerLine );
    TASK_CHECK( centerLine.hit.t == 6.0f );

    Ray hitRay( bvhvec3( 0.5f, 0.2f, 0.0f ), bvhvec3( 0, 0, 1 ) );
    TASK_CHECK( scene.IsOccluded( hitRay ) );
    Ray missRay( bvhvec3( 1.2f, 0.0f, 0.0f ), bvhvec3( 0, 0, 1 ) );
    TASK_CHECK( !scene.IsOccluded( missRay ) );

    // Brush query coexists with the original traversal on the same BVH.
    BrushHit h;
    TASK_CHECK( BrushSweep( scene, bvhvec3( 0.5f, 0.2f, -1.0f ), bvhvec3( 0.5f, 0.2f, 5.0f ), 0.5f, h )
                == BrushStatus::Contact );
    PrintHit( "compat-brush-on-original-scene", h );
    TASK_CHECK( h.triangleId == 0 && h.instanceId == -1 );
    return 0;
}

// Shared-mesh TLAS with a non-uniformly scaled instance and a mirrored
// instance: the world sphere stays a world sphere; analytic world contacts
// must be recovered with the correct instance id and world bary/normal.
static int case_compatibility_shared_mesh_transforms( void )
{
    MirrorScene ms;

    // Instance 0: world triangle A=(0,0), B=(2,0), C=(0,4); edge AB hit at
    // Q=(1,0,0), z*=-0.8 with in-plane offset 0.6, t=11/30.
    {
        const bvhvec3 p0( 1.0f, -0.6f, -3.0f ), p1( 1.0f, -0.6f, 3.0f );
        BrushHit h;
        TASK_CHECK( BrushSweep( ms.tlas, p0, p1, 1.0f, h ) == BrushStatus::Contact );
        PrintHit( "compat-scale", h );
        TASK_CHECK( h.instanceId == 0 && h.triangleId == 0 );
        TASK_CHECK( Near( h.t, 11.0 / 30.0 ) );
        TASK_CHECK( Near( h.contact[0], 1.0 ) && Near( h.contact[1], 0.0 ) && Near( h.contact[2], 0.0 ) );
        TASK_CHECK( Near( h.barycentric[0], 0.5 ) && Near( h.barycentric[1], 0.5 ) && Near( h.barycentric[2], 0.0 ) );
        TASK_CHECK( h.normalValid );
        TASK_CHECK( Near( h.normal[1], -0.6 ) && Near( h.normal[2], -0.8 ) );
        const BackSubReport bs = VerifyBackSub( ms.tlas, h, p0, p1, 1.0f );
        TASK_CHECK( bs.resultDistanceErr < 1e-9 );
        TASK_CHECK( bs.distanceToRadiusErr < kTol );
        TASK_CHECK( bs.baryReconstructErr < kTol );
        TASK_CHECK( bs.normalErr < kTol );
    }

    // Instance 1: mirrored world triangle W0=(20,0), W1=(19,0), W2=(20,1);
    // edge W0W1 midpoint (19.5,0) hit with the same analytic parameter.
    {
        const bvhvec3 p0( 19.5f, -0.6f, -3.0f ), p1( 19.5f, -0.6f, 3.0f );
        BrushHit h;
        TASK_CHECK( BrushSweep( ms.tlas, p0, p1, 1.0f, h ) == BrushStatus::Contact );
        PrintHit( "compat-mirror", h );
        TASK_CHECK( h.instanceId == 1 && h.triangleId == 0 );
        TASK_CHECK( Near( h.t, 11.0 / 30.0 ) );
        TASK_CHECK( Near( h.contact[0], 19.5 ) && Near( h.contact[1], 0.0 ) && Near( h.contact[2], 0.0 ) );
        TASK_CHECK( Near( h.barycentric[0], 0.5 ) && Near( h.barycentric[1], 0.5 ) && Near( h.barycentric[2], 0.0 ) );
        TASK_CHECK( h.normalValid );
        TASK_CHECK( Near( h.normal[0], 0.0 ) && Near( h.normal[1], -0.6 ) && Near( h.normal[2], -0.8 ) );
        const BackSubReport bs = VerifyBackSub( ms.tlas, h, p0, p1, 1.0f );
        TASK_CHECK( bs.resultDistanceErr < 1e-9 );
        TASK_CHECK( bs.distanceToRadiusErr < kTol );
        TASK_CHECK( bs.baryReconstructErr < kTol );
        TASK_CHECK( bs.normalErr < kTol );
    }

    // A stroke in empty world space hits nothing on the TLAS.
    {
        BrushHit h;
        TASK_CHECK( BrushSweep( ms.tlas, bvhvec3( 100, 100, -1 ), bvhvec3( 100, 100, 1 ), 1.0f, h )
                    == BrushStatus::NoContact );
        TASK_CHECK( h.instanceId == -1 && h.triangleId == -1 );
    }
    return 0;
}

const struct task_case task_cases[] = {
    { "normal", "edge_center_miss_but_edge_contact", case_normal_edge_center_miss },
    { "normal", "face_interior_analytic", case_normal_face_interior },
    { "normal", "edge_independent_solve", case_normal_edge_independent },
    { "normal", "vertex_corner_analytic", case_normal_vertex_corner },
    { "normal", "nonunit_parameter_axis", case_normal_nonunit_parameter_axis },
    { "normal", "start_strict_overlap", case_normal_start_overlap },
    { "normal", "grid_multi_node_triangle_id", case_normal_grid_triangle_id },
    { "normal", "marked_output_mesh_shows_instance", case_normal_marked_output_mesh },
    { "boundary", "static_sphere_start_equals_end", case_boundary_static_sphere },
    { "boundary", "invalid_parameters_vs_no_contact", case_boundary_invalid_vs_no_contact },
    { "boundary", "simultaneous_tie_triangle_id", case_boundary_tie_triangle_id },
    { "boundary", "simultaneous_tie_instance_id", case_boundary_tie_instance_id },
    { "boundary", "start_touch_and_end_parameter", case_boundary_start_touch_and_endpoint },
    { "compatibility", "original_intersect_occluded_sphere_preserved", case_compatibility_original_queries },
    { "compatibility", "shared_mesh_nonuniform_mirror_instances", case_compatibility_shared_mesh_transforms },
};

extern const size_t task_case_count = sizeof( task_cases ) / sizeof( task_cases[0] );
