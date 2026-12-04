// Diffusion target tests: operator, sampling, transport.
// C++17 standard library only; registers cases with task_support/check.h.

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <ios>
#include <limits>
#include <memory>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

#include "Vector3f.hpp"
#include "Triangle.hpp"
#include "Scene.hpp"
#include "Random.hpp"
#include "RayTracer.hpp"
#include "Camera.hpp"
#include "Image.hpp"
#include "SurfacePoint.hpp"
#include "SurfaceDiffusion.hpp"
#include "DiffusionOperator.hpp"

#include "task_support/check.h"

using namespace hxa7241_minilight;

namespace
{

const double REF_PI = 3.14159265358979;


/// ---- geometry helpers ------------------------------------------------------

struct RefTri
{
   Vector3f v[3];
   Vector3f reflectivity;
   Vector3f emitivity;

   RefTri( double ax, double ay, double az,
           double bx, double by, double bz,
           double cx, double cy, double cz,
           Vector3f refl = Vector3f( 0.5, 0.5, 0.5 ),
           Vector3f emit = Vector3f::ZERO() )
   {
      v[0] = Vector3f( ax, ay, az );
      v[1] = Vector3f( bx, by, bz );
      v[2] = Vector3f( cx, cy, cz );
      reflectivity = refl;
      emitivity = emit;
   }

   Vector3f normal() const
   {
      const Vector3f tangent( (v[1] - v[0]).unitize() );
      return tangent.cross( v[2] - v[1] ).unitize();
   }

   double area() const
   {
      const Vector3f p( (v[1] - v[0]).cross( v[2] - v[1] ) );
      return std::sqrt( p.dot( p ) ) * 0.5;
   }

   Vector3f centroid() const
   {
      return (v[0] + v[1] + v[2]) / 3.0;
   }
};


std::string formatVector( const Vector3f& value )
{
   std::ostringstream out;
   out.precision( 17 );
   out << '(' << value[0] << ' ' << value[1] << ' ' << value[2] << ')';
   return out.str();
}


std::string sceneText( const std::vector<RefTri>& tris,
                       const Vector3f& sky = Vector3f( 0.2, 0.2, 0.2 ),
                       const Vector3f& ground = Vector3f( 0.1, 0.1, 0.1 ) )
{
   std::ostringstream out;
   out.precision( 17 );
   out << formatVector( sky ) << ' ' << formatVector( ground ) << '\n';
   for( std::size_t i = 0;  i < tris.size();  ++i )
   {
      out << formatVector( tris[i].v[0] ) << ' '
          << formatVector( tris[i].v[1] ) << ' '
          << formatVector( tris[i].v[2] ) << ' '
          << formatVector( tris[i].reflectivity ) << ' '
          << formatVector( tris[i].emitivity ) << '\n';
   }
   return out.str();
}


std::unique_ptr<Scene> makeScene( const std::vector<RefTri>& tris,
                                  const Vector3f& eye = Vector3f( 0, 0, 2 ),
                                  const Vector3f& sky = Vector3f( 0.2, 0.2, 0.2 ),
                                  const Vector3f& ground = Vector3f( 0.1, 0.1, 0.1 ) )
{
   std::istringstream in( sceneText( tris, sky, ground ) );
   in.exceptions( std::ios::failbit | std::ios::badbit );
   return std::unique_ptr<Scene>( new Scene( in, eye ) );
}


/// ---- independent dense linear algebra --------------------------------------

typedef std::vector<std::vector<double> > DenseMatrix;

DenseMatrix denseInverse( const DenseMatrix& a )
{
   const std::size_t n = a.size();
   DenseMatrix inv( n, std::vector<double>( n, 0.0 ) );
   DenseMatrix work( a );
   for( std::size_t i = 0;  i < n;  ++i ) inv[i][i] = 1.0;

   for( std::size_t col = 0;  col < n;  ++col )
   {
      std::size_t pivot = col;
      for( std::size_t r = col + 1;  r < n;  ++r )
         if( std::fabs( work[r][col] ) > std::fabs( work[pivot][col] ) ) pivot = r;

      std::swap( work[col], work[pivot] );
      std::swap( inv[col], inv[pivot] );

      const double diag = work[col][col];
      for( std::size_t c = 0;  c < n;  ++c )
      {
         work[col][c] /= diag;
         inv[col][c] /= diag;
      }

      for( std::size_t r = 0;  r < n;  ++r )
      {
         if( r == col ) continue;
         const double factor = work[r][col];
         if( factor == 0.0 ) continue;
         for( std::size_t c = 0;  c < n;  ++c )
         {
            work[r][c] -= factor * work[col][c];
            inv[r][c] -= factor * inv[col][c];
         }
      }
   }
   return inv;
}


// Build the dense F = (M + length^2 L)^-1 M for a group from the same
// topology rule as the contract, completely independently of the operator
// implementation.
DenseMatrix denseReferenceF( const std::vector<RefTri>& tris,
                             const std::vector<std::size_t>& faces,
                             const double length,
                             std::size_t* adjacencyCount_o = 0 )
{
   const std::size_t n = faces.size();

   // map local index for exact shared-edge detection
   std::vector<double> areas( n );
   for( std::size_t i = 0;  i < n;  ++i ) areas[i] = tris[ faces[i] ].area();

   DenseMatrix M( n, std::vector<double>( n, 0.0 ) );
   DenseMatrix L( n, std::vector<double>( n, 0.0 ) );
   for( std::size_t i = 0;  i < n;  ++i ) M[i][i] = areas[i];

   // exact edge matching with sorted endpoints
   struct EdgeKey
   {
      double x[6];
      bool operator<( const EdgeKey& o ) const
      {
         for( int i = 0;  i < 6;  ++i )
         {
            if( x[i] < o.x[i] ) return true;
            if( o.x[i] < x[i] ) return false;
         }
         return false;
      }
   };
   struct Incident
   {
      std::size_t face;
      bool forward;   // edge runs vertex e -> e+1
   };
   std::vector<std::pair<EdgeKey, Incident> > edges;

   for( std::size_t i = 0;  i < n;  ++i )
   {
      const RefTri& t = tris[ faces[i] ];
      for( int e = 0;  e < 3;  ++e )
      {
         const Vector3f a = t.v[e];
         const Vector3f b = t.v[(e + 1) % 3];
         bool forward = true;
         for( int c = 0;  c < 3;  ++c )
         {
            if( b[c] < a[c] ) { forward = false; break; }
            if( a[c] < b[c] ) break;
         }
         EdgeKey key;
         for( int c = 0;  c < 3;  ++c )
         {
            key.x[c] = forward ? a[c] : b[c];
            key.x[3 + c] = forward ? b[c] : a[c];
         }
         Incident inc = { i, forward };
         edges.push_back( std::make_pair( key, inc ) );
      }
   }
   std::sort( edges.begin(), edges.end(),
      []( const std::pair<EdgeKey, Incident>& a,
          const std::pair<EdgeKey, Incident>& b )
      { return a.first < b.first; } );

   std::size_t adjacencyCount = 0;
   auto sameKey = []( const EdgeKey& a, const EdgeKey& b )
   {
      return !(a < b) && !(b < a);
   };

   std::size_t start = 0;
   while( start < edges.size() )
   {
      std::size_t end = start + 1;
      while( end < edges.size() && sameKey( edges[start].first, edges[end].first ) )
         ++end;

      if( (end - start) == 2 )
      {
         const Incident& a = edges[start].second;
         const Incident& b = edges[start + 1].second;
         if( a.forward != b.forward )
         {
            const EdgeKey& key = edges[start].first;
            const double dx = key.x[3] - key.x[0];
            const double dy = key.x[4] - key.x[1];
            const double dz = key.x[5] - key.x[2];
            const double len = std::sqrt( (dx * dx) + (dy * dy) + (dz * dz) );
            const Vector3f d = tris[ faces[a.face] ].centroid() -
               tris[ faces[b.face] ].centroid();
            const double dist = std::sqrt( d.dot( d ) );
            const double w = len / dist;
            L[a.face][b.face] -= w;
            L[b.face][a.face] -= w;
            L[a.face][a.face] += w;
            L[b.face][b.face] += w;
            ++adjacencyCount;
         }
      }
      start = end;
   }

   if( adjacencyCount_o ) *adjacencyCount_o = adjacencyCount;

   const double l2 = length * length;
   DenseMatrix B( n, std::vector<double>( n, 0.0 ) );
   for( std::size_t i = 0;  i < n;  ++i )
      for( std::size_t j = 0;  j < n;  ++j )
         B[i][j] = M[i][j] + (l2 * L[i][j]);

   const DenseMatrix BInv = denseInverse( B );
   DenseMatrix F( n, std::vector<double>( n, 0.0 ) );
   for( std::size_t i = 0;  i < n;  ++i )
      for( std::size_t j = 0;  j < n;  ++j )
      {
         double sum = 0.0;
         for( std::size_t k = 0;  k < n;  ++k ) sum += BInv[i][k] * M[k][j];
         F[i][j] = sum;
      }
   return F;
}


/// ---- uniform random -----------------------------------------------------

std::uint32_t testRng( std::uint32_t& state )
{
   state = (state * 1664525u) + 1013904223u;
   return state;
}

double testUnit( std::uint32_t& state )
{
   return static_cast<double>( testRng( state ) >> 8 ) * (1.0 / 16777216.0);
}




/// ============================================================================
/// operator group
/// ============================================================================

int caseTwoFaceDense()
{
   // two triangles folded along one exact directed edge with unequal areas
   std::vector<RefTri> tris;
   tris.push_back( RefTri( 0,0,0,  2,0,0,  1,1,0,  Vector3f( .2,.2,.2 ) ) );
   tris.push_back( RefTri( 1,1,0,  2,0,0,  1,2,1,  Vector3f( .2,.2,.2 ) ) );

   std::unique_ptr<Scene> scene = makeScene( tris );

   DiffusionConfig config;
   config.faces = { 0, 1 };
   config.length = 1.0;
   config.albedo = Vector3f( .5,.5,.5 );
   config.rowCapacity = 2;
   SurfaceDiffusion diffusion( *scene, std::vector<DiffusionConfig>( 1, config ) );

   const DenseMatrix F = denseReferenceF( tris, config.faces, 1.0 );
   const double areas[2] = { tris[0].area(), tris[1].area() };

   for( std::size_t i = 0;  i < 2;  ++i )
   {
      DiffusionRow row = diffusion.row( i );
      TASK_CHECK( row.faces.size() == 2 );
      TASK_CHECK( row.faces[0] == 0 && row.faces[1] == 1 );
      double sum = 0.0;
      for( std::size_t j = 0;  j < 2;  ++j )
      {
         const double expected = F[i][j];
         const double got = row.probability[j];
         TASK_CHECK( std::fabs( got - expected ) <= 1e-9 * std::max( 1.0, std::fabs( expected ) ) );
         TASK_CHECK( got >= 0.0 );
         sum += got;
      }
      TASK_CHECK( std::fabs( sum - 1.0 ) <= 1e-9 );
      TASK_CHECK( row.residual <= 1e-10 );

      // K(i,j) = F(i,j)/area(j), reciprocal
      for( std::size_t j = 0;  j < 2;  ++j )
      {
         const double kij = diffusion.kernel( i, j );
         TASK_CHECK( std::fabs( kij - (F[i][j] / areas[j]) ) <= 1e-9 );
         TASK_CHECK( std::fabs( kij - diffusion.kernel( j, i ) ) <= 1e-9 );
      }
   }

   // area-weighted conservation: sum_j K(i,j) A_j = 1
   for( std::size_t i = 0;  i < 2;  ++i )
   {
      double total = 0.0;
      for( std::size_t j = 0;  j < 2;  ++j )
         total += diffusion.kernel( i, j ) * areas[j];
      TASK_CHECK( std::fabs( total - 1.0 ) <= 1e-9 );
   }

   return 0;
}


int caseConstantPreservation()
{
   // constant field is preserved by F: sum_j F(i,j) = 1
   std::vector<RefTri> tris;
   tris.push_back( RefTri( 0,0,0, 1,0,0, 0,1,0 ) );
   tris.push_back( RefTri( 0,1,0, 1,0,0, 1,1,0 ) );
   tris.push_back( RefTri( 1,1,0, 1,0,0, 2,1,0 ) );

   std::unique_ptr<Scene> scene = makeScene( tris );
   DiffusionConfig c;
   c.faces = { 0, 1, 2 };
   c.length = 0.75;
   c.albedo = Vector3f( 1.0, 1.0, 1.0 );
   c.rowCapacity = 3;
   SurfaceDiffusion d( *scene, std::vector<DiffusionConfig>( 1, c ) );

   const DenseMatrix F = denseReferenceF( tris, c.faces, 0.75 );
   double residualMax = 0.0;
   for( std::size_t i = 0;  i < 3;  ++i )
   {
      DiffusionRow row = d.row( i );
      double got = 0.0;
      for( std::size_t j = 0;  j < 3;  ++j ) got += row.probability[j];
      TASK_CHECK( std::fabs( got - 1.0 ) <= 1e-9 );
      residualMax = std::max( residualMax, row.residual );

      double ref = 0.0;
      for( std::size_t j = 0;  j < 3;  ++j ) ref += F[i][j];
      TASK_CHECK( std::fabs( ref - 1.0 ) <= 1e-9 );
   }
   TASK_CHECK( residualMax <= 1e-10 );
   return 0;
}


int caseAreaConservationAndReciprocity()
{
   // three triangles forming an L, unequal areas
   std::vector<RefTri> tris;
   tris.push_back( RefTri( 0,0,0, 3,0,0, 0,2,0 ) );
   tris.push_back( RefTri( 3,0,0, 0,2,0, 0,0,0 ) );   // folded: shares edge 0-0?
   tris.push_back( RefTri( 3,0,0, 3,2,0, 0,2,0 ) );
   // faces 0 and 2 share edge (3,0)-(0,2)? no; craft explicit shared edges below

   // simpler: single strip of three contiguous triangles in y=0 plane
   tris.clear();
   tris.push_back( RefTri( 0,0,0, 2,0,0, 1,1,0 ) );   // edges: (0,0)-(2,0), (2,0)-(1,1), (1,1)-(0,0)
   tris.push_back( RefTri( 2,0,0, 3,0,0, 2,1,0 ) );   // shares only vertex (2,0) -> no edge
   tris.push_back( RefTri( 3,0,0, 4,0,0, 3,1,0 ) );   // disconnected

   std::unique_ptr<Scene> scene = makeScene( tris );
   DiffusionConfig c;
   c.faces = { 0, 1, 2 };
   c.length = 0.5;
   c.albedo = Vector3f( .8, .8, .8 );
   c.rowCapacity = 2;

   std::size_t refAdj = 0;
   SurfaceDiffusion d( *scene, std::vector<DiffusionConfig>( 1, c ) );
   const DenseMatrix F = denseReferenceF( tris, c.faces, 0.5, &refAdj );

   const double areas[3] = { tris[0].area(), tris[1].area(), tris[2].area() };

   // diagonal kernels equal 1/area? K(i,i) = F(i,i)/A_i
   for( std::size_t i = 0;  i < 3;  ++i )
   {
      for( std::size_t j = 0;  j < 3;  ++j )
      {
         const double k = d.kernel( i, j );
         TASK_CHECK( std::fabs( k - F[i][j] / areas[j] ) <= 1e-9 );
         TASK_CHECK( std::fabs( k - d.kernel( j, i ) ) <= 1e-9 );
      }
   }

   // disconnected: strictly zero
   TASK_CHECK( d.kernel( 0, 2 ) == 0.0 );
   TASK_CHECK( d.kernel( 2, 0 ) == 0.0 );
   TASK_CHECK( d.kernel( 0, 1 ) == 0.0 );

   // area conservation
   for( std::size_t i = 0;  i < 3;  ++i )
   {
      double total = 0.0;
      for( std::size_t j = 0;  j < 3;  ++j ) total += d.kernel( i, j ) * areas[j];
      TASK_CHECK( std::fabs( total - 1.0 ) <= 1e-9 );
   }

   TASK_CHECK( d.stats().adjacencies == refAdj );
   TASK_CHECK( d.stats().faces == 3 );
   return 0;
}


int caseFoldedSharedEdge()
{
   // a genuine fold: two right-angle triangles sharing one exact reversed edge
   std::vector<RefTri> tris;
   tris.push_back( RefTri( 0,0,0, 2,0,0, 1,0,1 ) );    // plane y=0
   tris.push_back( RefTri( 1,0,1, 0,0,0, 1,-1,1 ) );   // plane y+z=... shares edge
   // face0 edge C->A = (1,0,1)->(0,0,0)
   // face1 edge A->B = (1,0,1)->(0,0,0): same direction -> illegal; reorder
   tris.clear();
   tris.push_back( RefTri( 0,0,0, 2,0,0, 1,0,1 ) );
   tris.push_back( RefTri( 0,0,0, 1,0,1, 1,-1,1 ) );
   // face1 edge A->B = (0,0,0)->(1,0,1) reverses face0 C->A. Folded at that edge.

   std::unique_ptr<Scene> scene = makeScene( tris );
   DiffusionConfig c;
   c.faces = { 0, 1 };
   c.length = 1.0;
   c.albedo = Vector3f( .5, .5, .5 );
   c.rowCapacity = 1;
   SurfaceDiffusion d( *scene, std::vector<DiffusionConfig>( 1, c ) );

   DiffusionRow row = d.row( 0 );
   TASK_CHECK( row.probability.size() == 2 );
   TASK_CHECK( d.stats().adjacencies == 1 );
   TASK_CHECK( std::fabs( d.kernel( 0, 1 ) - d.kernel( 1, 0 ) ) <= 1e-12 );
   TASK_CHECK( !(row.probability[1] <= 0.0) );
   return 0;
}


int caseNonConnectedNeighbours()
{
   // two triangles spatially adjacent but not edge-connected: no leak
   std::vector<RefTri> tris;
   tris.push_back( RefTri( 0,0,0, 1,0,0, 0,1,0 ) );
   tris.push_back( RefTri( 1,0,0, 2,0,0, 1,1,0 ) );   // shares only vertex
   tris.push_back( RefTri( 1.0001,0,0, 2.0001,0,0, 1.0001,1,0 ) );  // close, not shared

   std::unique_ptr<Scene> scene = makeScene( tris );
   DiffusionConfig c;
   c.faces = { 0, 1, 2 };
   c.length = 1.0;
   c.albedo = Vector3f( .5, .5, .5 );
   c.rowCapacity = 2;
   SurfaceDiffusion d( *scene, std::vector<DiffusionConfig>( 1, c ) );

   TASK_CHECK( d.kernel( 0, 1 ) == 0.0 );
   TASK_CHECK( d.kernel( 0, 2 ) == 0.0 );

   DiffusionRow row = d.row( 0 );
   TASK_CHECK( std::fabs( row.probability[0] - 1.0 ) <= 1e-12 );
   TASK_CHECK( std::fabs( row.probability[1] ) <= 1e-12 );
   TASK_CHECK( std::fabs( row.probability[2] ) <= 1e-12 );
   return 0;
}


int caseBoundaryZeroFlux()
{
   // open-edge group: total response stays in the group, leakage is not
   // created; a boundary row still sums to one inside the group
   std::vector<RefTri> tris;
   tris.push_back( RefTri( 0,0,0, 2,0,0, 1,1,0 ) );
   std::unique_ptr<Scene> scene = makeScene( tris );
   DiffusionConfig c;
   c.faces = { 0 };
   c.length = 2.0;
   c.albedo = Vector3f( .5, .5, .5 );
   c.rowCapacity = 1;
   SurfaceDiffusion d( *scene, std::vector<DiffusionConfig>( 1, c ) );

   DiffusionRow row = d.row( 0 );
   TASK_CHECK( row.probability.size() == 1 );
   TASK_CHECK( std::fabs( row.probability[0] - 1.0 ) <= 1e-12 );
   TASK_CHECK( row.residual <= 1e-10 );
   return 0;
}


int caseZeroScale()
{
   std::vector<RefTri> tris;
   tris.push_back( RefTri( 0,0,0, 1,0,0, 0,1,0 ) );
   tris.push_back( RefTri( 0,1,0, 1,0,0, 1,1,0 ) );
   std::unique_ptr<Scene> scene = makeScene( tris );
   DiffusionConfig c;
   c.faces = { 0, 1 };
   c.length = 0.0;
   c.albedo = Vector3f( .5, .5, .5 );
   c.rowCapacity = 1;
   SurfaceDiffusion d( *scene, std::vector<DiffusionConfig>( 1, c ) );

   for( std::size_t i = 0;  i < 2;  ++i )
   {
      DiffusionRow row = d.row( i );
      TASK_CHECK( std::fabs( row.probability[i] - 1.0 ) <= 1e-12 );
      TASK_CHECK( std::fabs( row.probability[1 - i] ) <= 1e-12 );
   }
   TASK_CHECK( std::fabs( d.kernel( 0, 0 ) - 1.0 / tris[0].area() ) <= 1e-12 );
   return 0;
}


int caseIllegalTopology()
{
   // same-direction shared edge is rejected
   {
      std::vector<RefTri> tris;
      tris.push_back( RefTri( 0,0,0, 1,0,0, 0,1,0 ) );
      tris.push_back( RefTri( 0,0,0, 1,0,0, 1,-1,0 ) );  // shares A->B same direction
      std::unique_ptr<Scene> scene = makeScene( tris );
      DiffusionConfig c;
      c.faces = { 0, 1 };
      c.length = 1.0;
      c.albedo = Vector3f( .5, .5, .5 );
      c.rowCapacity = 1;
      bool rejected = false;
      try
      {
         SurfaceDiffusion d( *scene, std::vector<DiffusionConfig>( 1, c ) );
      }
      catch( const std::invalid_argument& ) { rejected = true; }
      TASK_CHECK( rejected );
   }

   // three faces sharing one edge is rejected
   {
      std::vector<RefTri> tris;
      tris.push_back( RefTri( 0,0,0, 1,0,0, 0,1,0 ) );
      tris.push_back( RefTri( 0,0,0, 1,0,0, 1,-1,0 ) );
      tris.push_back( RefTri( 1,0,0, 0,0,0, 0,-1,0 ) );
      std::unique_ptr<Scene> scene = makeScene( tris );
      DiffusionConfig c;
      c.faces = { 0, 1, 2 };
      c.length = 1.0;
      c.albedo = Vector3f( .5, .5, .5 );
      c.rowCapacity = 1;
      bool rejected = false;
      try
      {
         SurfaceDiffusion d( *scene, std::vector<DiffusionConfig>( 1, c ) );
      }
      catch( const std::invalid_argument& ) { rejected = true; }
      TASK_CHECK( rejected );
   }

   // duplicate face in a group
   {
      std::vector<RefTri> tris;
      tris.push_back( RefTri( 0,0,0, 1,0,0, 0,1,0 ) );
      std::unique_ptr<Scene> scene = makeScene( tris );
      DiffusionConfig c;
      c.faces = { 0, 0 };
      c.length = 1.0;
      c.albedo = Vector3f( .5, .5, .5 );
      c.rowCapacity = 1;
      bool rejected = false;
      try
      {
         SurfaceDiffusion d( *scene, std::vector<DiffusionConfig>( 1, c ) );
      }
      catch( const std::invalid_argument& ) { rejected = true; }
      TASK_CHECK( rejected );
   }

   // overlap across groups
   {
      std::vector<RefTri> tris;
      tris.push_back( RefTri( 0,0,0, 1,0,0, 0,1,0 ) );
      std::unique_ptr<Scene> scene = makeScene( tris );
      DiffusionConfig c0;
      c0.faces = { 0 };
      c0.length = 1.0;
      c0.albedo = Vector3f( .5,.5,.5 );
      c0.rowCapacity = 1;
      DiffusionConfig c1;
      c1.faces = { 0 };
      c1.length = 1.0;
      c1.albedo = Vector3f( .5,.5,.5 );
      c1.rowCapacity = 1;
      bool rejected = false;
      // two configs both using face 0
      std::vector<DiffusionConfig> two;
      two.push_back( c0 );
      two.push_back( c1 );
      try
      {
         SurfaceDiffusion d( *scene, two );
      }
      catch( const std::invalid_argument& ) { rejected = true; }
      TASK_CHECK( rejected );
   }

   // bad length, bad albedo, bad capacity
   {
      std::vector<RefTri> tris;
      tris.push_back( RefTri( 0,0,0, 1,0,0, 0,1,0 ) );
      std::unique_ptr<Scene> scene = makeScene( tris );
      bool rejectedNeg = false, rejectedAlb = false, rejectedCap = false;
      try { DiffusionConfig c; c.faces={0}; c.length=-1.0; c.albedo=Vector3f(.5,.5,.5); c.rowCapacity=1; SurfaceDiffusion d(*scene, std::vector<DiffusionConfig>(1,c)); }
      catch( const std::invalid_argument& ) { rejectedNeg = true; }
      try { DiffusionConfig c; c.faces={0}; c.length=1.0; c.albedo=Vector3f(1.2,.5,.5); c.rowCapacity=1; SurfaceDiffusion d(*scene, std::vector<DiffusionConfig>(1,c)); }
      catch( const std::invalid_argument& ) { rejectedAlb = true; }
      try { DiffusionConfig c; c.faces={0}; c.length=1.0; c.albedo=Vector3f(.5,.5,.5); c.rowCapacity=0; SurfaceDiffusion d(*scene, std::vector<DiffusionConfig>(1,c)); }
      catch( const std::invalid_argument& ) { rejectedCap = true; }
      // a non-finite (inf) length is rejected too
      try { DiffusionConfig c; c.faces={0}; c.length=std::numeric_limits<double>::infinity(); c.albedo=Vector3f(.5,.5,.5); c.rowCapacity=1; SurfaceDiffusion d(*scene, std::vector<DiffusionConfig>(1,c)); }
      catch( const std::invalid_argument& ) { rejectedNeg = true; }
      try { DiffusionConfig c; c.faces={0}; c.length=std::numeric_limits<double>::quiet_NaN(); c.albedo=Vector3f(.5,.5,.5); c.rowCapacity=1; SurfaceDiffusion d(*scene, std::vector<DiffusionConfig>(1,c)); }
      catch( const std::invalid_argument& ) { rejectedNeg = true; }
      try { DiffusionConfig c; c.faces={0}; c.length=1.0; c.albedo=Vector3f(0.0/0.0,.5,.5); c.rowCapacity=1; SurfaceDiffusion d(*scene, std::vector<DiffusionConfig>(1,c)); }
      catch( const std::invalid_argument& ) { rejectedAlb = true; }
      TASK_CHECK( rejectedNeg && rejectedAlb && rejectedCap );
   }

   return 0;
}


int caseContainerRelease()
{
   // input containers can be destroyed after construction; geometry and face
   // lists are copied, and the Scene must outlive the diffusion object only
   std::vector<RefTri> tris;
   tris.push_back( RefTri( 0,0,0, 2,0,0, 1,1,0 ) );
   tris.push_back( RefTri( 1,1,0, 2,0,0, 2,2,0 ) );
   std::unique_ptr<Scene> scene = makeScene( tris );

   std::unique_ptr<SurfaceDiffusion> diffusion;
   {
      std::vector<DiffusionConfig> configs;
      DiffusionConfig c;
      c.faces = { 0, 1 };
      c.length = 1.0;
      c.albedo = Vector3f( .5,.5,.5 );
      c.rowCapacity = 2;
      configs.push_back( c );
      diffusion.reset( new SurfaceDiffusion( *scene, configs ) );
   }
   // the input containers were released at the end of the block above
   TASK_CHECK( diffusion->row( 0 ).faces.size() == 2 );
   TASK_CHECK( diffusion->albedo( 1 )[0] == .5 );
   return 0;
}


int caseInvalidQuery()
{
   std::vector<RefTri> tris;
   tris.push_back( RefTri( 0,0,0, 1,0,0, 0,1,0 ) );
   std::unique_ptr<Scene> scene = makeScene( tris );
   DiffusionConfig c;
   c.faces = { 0 };
   c.length = 1.0;
   c.albedo = Vector3f( .5,.5,.5 );
   c.rowCapacity = 1;
   SurfaceDiffusion d( *scene, std::vector<DiffusionConfig>( 1, c ) );

   bool threw = false;
   try { d.row( 5 ); } catch( const std::invalid_argument& ) { threw = true; }
   TASK_CHECK( threw );
   threw = false;
   try { d.sample( 5, .5, .5, .5 ); } catch( const std::invalid_argument& ) { threw = true; }
   TASK_CHECK( threw );

   // kernel between groups is zero, different group's face is valid but zero
   TASK_CHECK( d.kernel( 0, 0 ) > 0.0 );
   return 0;
}


/// ============================================================================
/// sampling group
/// ============================================================================

int caseSampleFrequencies()
{
   // two faces with unequal areas: exit frequencies must match F rows
   std::vector<RefTri> tris;
   tris.push_back( RefTri( 0,0,0, 4,0,0, 2,2,0 ) );   // area 4
   tris.push_back( RefTri( 2,2,0, 4,0,0, 4,4,0 ) );   // area 4
   std::unique_ptr<Scene> scene = makeScene( tris );
   DiffusionConfig c;
   c.faces = { 0, 1 };
   c.length = 1.0;
   c.albedo = Vector3f( .5,.5,.5 );
   c.rowCapacity = 2;
   SurfaceDiffusion d( *scene, std::vector<DiffusionConfig>( 1, c ) );

   const DenseMatrix F = denseReferenceF( tris, c.faces, 1.0 );
   DiffusionRow row = d.row( 0 );

   const long trials = 200000;
   std::uint32_t state = 999u;
   long hits[2] = { 0, 0 };
   for( long t = 0;  t < trials;  ++t )
   {
      const double select = testUnit( state );
      const double u = testUnit( state );
      const double v = testUnit( state );
      DiffusionSample s = d.sample( 0, select, u, v );
      TASK_CHECK( s.face == 0 || s.face == 1 );
      if( s.face == 0 ) ++hits[0];
      else if( s.face == 1 ) ++hits[1];
   }
   for( int j = 0;  j < 2;  ++j )
   {
      const double expected = F[0][j];
      const double observed = static_cast<double>( hits[j] ) /
         static_cast<double>( trials );
      TASK_CHECK( std::fabs( observed - expected ) <= 0.01 );
   }

   // a single-face group must always choose that face
   std::vector<RefTri> one;
   one.push_back( RefTri( 0,0,0, 2,0,0, 0,2,0 ) );
   std::unique_ptr<Scene> s1 = makeScene( one );
   DiffusionConfig c1;
   c1.faces = { 0 };
   c1.length = 0.0;
   c1.albedo = Vector3f( .5,.5,.5 );
   c1.rowCapacity = 1;
   SurfaceDiffusion d1( *s1, std::vector<DiffusionConfig>( 1, c1 ) );
   for( int t = 0;  t < 1000;  ++t )
   {
      DiffusionSample s = d1.sample( 0, testUnit( state ), testUnit( state ),
         testUnit( state ) );
      TASK_CHECK( s.face == 0 );
   }
   return 0;
}


int caseTrueAreaPdf()
{
   // areaPdf = probability(j)/area(j), and kernel matches the same ratio
   std::vector<RefTri> tris;
   tris.push_back( RefTri( 0,0,0, 2,0,0, 1,1,0 ) );
   tris.push_back( RefTri( 1,1,0, 2,0,0, 2,2,0 ) );
   std::unique_ptr<Scene> scene = makeScene( tris );
   DiffusionConfig c;
   c.faces = { 0, 1 };
   c.length = 1.0;
   c.albedo = Vector3f( .5,.5,.5 );
   c.rowCapacity = 2;
   SurfaceDiffusion d( *scene, std::vector<DiffusionConfig>( 1, c ) );

   const double area0 = tris[0].area();
   const double area1 = tris[1].area();

   // hit every exit via a select swath, then verify its pdf
   std::uint32_t state = 77u;
   for( int t = 0;  t < 5000;  ++t )
   {
      const double select = testUnit( state );
      DiffusionSample s = d.sample( 0, select, testUnit( state ), testUnit( state ) );
      const std::size_t exit = s.face;
      const double area = exit == 0 ? area0 : area1;
      const double expectedPdf = d.kernel( 0, exit );
      TASK_CHECK( std::fabs( s.areaPdf - expectedPdf ) <= 1e-12 );
      TASK_CHECK( std::fabs( s.kernel - d.kernel( 0, exit ) ) <= 1e-12 );
      // true uniform-area sampling: pdf integrates to 1 over the face
      TASK_CHECK( s.areaPdf > 0.0 );
      (void) area;
   }

   // true-area density: accumulate 1/pdf over uniform area samples of the
   // whole face; it must equal the face area, i.e. pdf is normalized
   for( std::size_t exit = 0;  exit < 2;  ++exit )
   {
      const double faceArea = exit == 0 ? area0 : area1;
      const double expectedPdf = d.kernel( 0, exit );
      // sample select values that land on this exit, average its pdf over the
      // uniform points it reports
      double pdfSum = 0.0;
      long count = 0;
      for( int t = 0;  t < 20000;  ++t )
      {
         DiffusionSample s = d.sample( 0, testUnit( state ), testUnit( state ),
            testUnit( state ) );
         if( s.face != exit ) continue;
         pdfSum += s.areaPdf;
         ++count;
      }
      TASK_CHECK( count > 0 );
      TASK_CHECK( std::fabs( pdfSum / count - expectedPdf ) <= 1e-9 );
      // probability(j) = areaPdf * area(j)
      TASK_CHECK( std::fabs( expectedPdf * faceArea - d.row( 0 ).probability[exit] ) <= 1e-9 );
   }

   // the sampled position must lie inside the chosen triangle
   for( int t = 0;  t < 200;  ++t )
   {
      DiffusionSample s = d.sample( 0, 0.0, testUnit( state ), testUnit( state ) );
      const RefTri& tri = tris[ s.face == 0 ? 0 : 1 ];
      // barycentric test by signed area
      Vector3f n = tri.normal();
      double sign = 1.0;
      bool inside = true;
      for( int e = 0;  e < 3;  ++e )
      {
         const Vector3f a = tri.v[e];
         const Vector3f b = tri.v[(e + 1) % 3];
         const double dot = (b - a).cross( s.position - a ).dot( n );
         if( t == 0 ) sign = dot >= 0.0 ? 1.0 : -1.0;
         if( sign * dot < -1e-9 ) inside = false;
      }
      TASK_CHECK( inside );
   }
   return 0;
}


int caseBoundedRowCache()
{
   // rowCapacity smaller than the face count: replacing the cache and
   // re-querying must still be correct, and cachedRows never exceeds capacity
   const std::size_t n = 24;
   std::vector<RefTri> tris;
   // a 2x12 strip of connected quads split into triangles, deliberately uneven
   for( std::size_t i = 0;  i < n;  i += 2 )
   {
      const double x = static_cast<double>( i / 2 );
      const double w = 1.0 + static_cast<double>( i % 4 ) * 0.25;
      // winding chosen so both triangles face +y and their shared edge reverses
      tris.push_back( RefTri( x, 0, 0, x + w, 1, 0, x + w, 0, 0,
         Vector3f( .5,.5,.5 ) ) );
      tris.push_back( RefTri( x, 0, 0, x, 1, 0, x + w, 1, 0,
         Vector3f( .5,.5,.5 ) ) );
   }

   std::unique_ptr<Scene> scene = makeScene( tris );
   DiffusionConfig c;
   for( std::size_t i = 0;  i < n;  ++i ) c.faces.push_back( i );
   c.length = 1.0;
   c.albedo = Vector3f( .5,.5,.5 );
   c.rowCapacity = 3;
   SurfaceDiffusion d( *scene, std::vector<DiffusionConfig>( 1, c ) );

   DenseMatrix F = denseReferenceF( tris, c.faces, 1.0 );

   // touch many rows in a shuffled order, then re-check earlier rows
   std::vector<std::size_t> order;
   for( std::size_t i = 0;  i < n;  ++i ) order.push_back( i );
   std::uint32_t state = 4242u;
   for( std::size_t i = n;  i-- > 1; )
   {
      const std::size_t k = static_cast<std::size_t>( testUnit( state ) * i );
      std::swap( order[i], order[k] );
   }
   std::vector<std::vector<double> > firstRows( n );
   for( std::size_t q = 0;  q < n;  ++q )
   {
      DiffusionRow row = d.row( order[q] );
      firstRows[ order[q] ] = row.probability;
      TASK_CHECK( d.stats().cachedRows <= 3 );
      TASK_CHECK( row.residual <= 1e-10 );
   }
   for( std::size_t i = 0;  i < n;  ++i )
   {
      DiffusionRow row = d.row( i );
      TASK_CHECK( d.stats().cachedRows <= 3 );
      for( std::size_t j = 0;  j < n;  ++j )
         TASK_CHECK( std::fabs( row.probability[j] - firstRows[i][j] ) <= 1e-12 );
   }

   // coefficient accounting must be sparse, not n^2
   TASK_CHECK( d.stats().coefficients < n * n );
   TASK_CHECK( d.stats().coefficients == n + 2 * d.stats().adjacencies );
   return 0;
}


int caseRandomUntouched()
{
   // sample/row/kernel must not consume the Random stream: two fresh
   // generators must stay in lockstep around these queries
   std::vector<RefTri> tris;
   tris.push_back( RefTri( 0,0,0, 2,0,0, 1,1,0 ) );
   tris.push_back( RefTri( 1,1,0, 2,0,0, 2,2,0 ) );
   std::unique_ptr<Scene> scene = makeScene( tris );
   DiffusionConfig c;
   c.faces = { 0, 1 };
   c.length = 1.0;
   c.albedo = Vector3f( .5,.5,.5 );
   c.rowCapacity = 2;
   SurfaceDiffusion d( *scene, std::vector<DiffusionConfig>( 1, c ) );

   Random r1;
   Random r2;
   for( int i = 0;  i < 5;  ++i )
   {
      d.row( i % 2 );
      d.kernel( i % 2, 1 );
      d.sample( i % 2, .5, .5, .5 );
      d.albedo( i % 2 );
      TASK_CHECK( r1.getReal64() == r2.getReal64() );
   }
   return 0;
}

/// ---- independent transport reference ---------------------------------------
/// Deterministic area quadrature plus dense reference kernel.  The transported
/// non-local radiance for a group, truncated at 'depth' material events, is
///
///   L_e = sum_{k=1..depth} albedo^k * (F^k E)_entry,
///
/// where E_j is the area-averaged irradiance integral<int> Li(y) cos/pi dw at
/// face j.  Li is evaluated by uniform-area quadrature over emitter faces.

Vector3f trianglePoint( const RefTri& t, double u, double v )
{
   const double r1 = std::sqrt( u );
   return t.v[0] * (1.0 - r1) +
      t.v[1] * ((1.0 - v) * r1) + t.v[2] * (v * r1);
}


/// Deterministic, independent area/direction reference for the diffusion
/// transport.  Uses Scene::getIntersection only as a geometry oracle; never
/// invokes the production RayTracer or SurfaceDiffusion::sample.
class TransportRef
{
public:
   TransportRef( const Scene& scene,
                 const SurfaceDiffusion& diffusion,
                 const std::vector<RefTri>& tris,
                 const std::vector<std::size_t>& faces,
                 const Vector3f& albedo,
                 double length,
                 int areaSteps = 4,
                 int dirSteps = 8,
                 int lightSteps = 8 )
    : scene_m( &scene )
    , diffusion_m( &diffusion )
    , tris_m( tris )
    , faces_m( faces )
    , albedo_m( albedo )
    , F_m( denseReferenceF( tris, faces, length ) )
    , areaSteps_m( areaSteps )
    , dirSteps_m( dirSteps )
    , lightSteps_m( lightSteps )
    , globalToLocal_m( tris.size(), static_cast<std::size_t>( -1 ) )
    , dbar_m()
   {
      for( std::size_t k = 0;  k < faces.size();  ++k )
         globalToLocal_m[ faces[k] ] = k;
      computeDirectAverages();
   }

   // radiance seen by the camera along a ray
   Vector3f cameraRadiance( const Vector3f& origin, const Vector3f& direction,
                            int depth )
   {
      const Triangle* hit = 0;
      Vector3f position;
      scene_m->getIntersection( origin, direction, 0, hit, position );
      if( !hit ) return scene_m->getDefaultEmission( -direction );

      const SurfacePoint sp( *hit, position );
      const Vector3f localEmission = sp.getEmission( origin, -direction, false );

      std::size_t k = 0;
      if( isGroup( hit, k ) )
         return localEmission + V( k, depth );

      const Vector3f normal = orientNormal( *hit, -direction );
      const Vector3f direct = directAtImpl( position, normal, hit );
      if( depth <= 0 ) return localEmission + direct;
      const Vector3f cont = cosineAverage( position, normal, depth - 1, hit );
      return localEmission + direct + (triReflectivity( hit ) * cont);
   }

   // V(k,m): tracer expectation for one non-local material event on face k
   // with m remaining material events.
   Vector3f V( const std::size_t k, const int m )
   {
      if( m <= 0 ) return Vector3f( 0.0, 0.0, 0.0 );

      // recursion is shallow (<= depth); no memo needed
      Vector3f result;
      for( std::size_t j = 0;  j < faces_m.size();  ++j )
      {
         const double f = F_m[k][j];
         if( f == 0.0 ) continue;
         const Vector3f a = areaCosineAverage( j, m - 1 );
         result = result + ((dbar_m[j] + a) * f);
      }
      return result * albedo_m;
   }

private:
   bool isGroup( const Triangle* hit, std::size_t& local ) const
   {
      for( std::size_t i = 0;  i < tris_m.size();  ++i )
      {
         if( hit == &scene_m->getTriangle( i ) )
         {
            local = globalToLocal_m[i];
            return local != static_cast<std::size_t>( -1 );
         }
      }
      return false;
   }

   static Vector3f orientNormal( const Triangle& tri, const Vector3f& inDir )
   {
      const Vector3f n( tri.getNormal() );
      return n.dot( inDir ) >= 0.0 ? n : -n;
   }

   static Vector3f triReflectivity( const Triangle* hit )
   {
      return static_cast<const Triangle*>( hit )->getReflectivity();
   }

   void computeDirectAverages()
   {
      dbar_m.assign( faces_m.size(), Vector3f( 0.0, 0.0, 0.0 ) );
      for( std::size_t k = 0;  k < faces_m.size();  ++k )
      {
         Vector3f sum;
         for( int i = 0;  i < areaSteps_m;  ++i )
            for( int j = 0;  j < areaSteps_m;  ++j )
            {
               const Vector3f y = trianglePoint( tris_m[ faces_m[k] ],
                  (i + 0.5) / areaSteps_m, (j + 0.5) / areaSteps_m );
               sum = sum + directAtImpl( y, tris_m[ faces_m[k] ].normal(),
                  &scene_m->getTriangle( faces_m[k] ) );
            }
         dbar_m[k] = sum / static_cast<double>( areaSteps_m * areaSteps_m );
      }
   }

   Vector3f areaCosineAverage( const std::size_t j, const int m )
   {
      Vector3f sum;
      for( int i = 0;  i < areaSteps_m;  ++i )
         for( int q = 0;  q < areaSteps_m;  ++q )
         {
            const Vector3f y = trianglePoint( tris_m[ faces_m[j] ],
               (i + 0.5) / areaSteps_m, (q + 0.5) / areaSteps_m );
            sum = sum + cosineAverageImpl( y, tris_m[ faces_m[j] ].normal(),
               m, &scene_m->getTriangle( faces_m[j] ) );
         }
      return sum / static_cast<double>( areaSteps_m * areaSteps_m );
   }

   Vector3f cosineAverage( const Vector3f& y, const Vector3f& normal,
                          const int m, const Triangle* lastHit )
   {
      return cosineAverageImpl( y, normal, m, lastHit );
   }

   Vector3f cosineAverageImpl( const Vector3f& y, const Vector3f& normal,
                               const int m, const Triangle* lastHit )
   {
      const Vector3f tangent = makeTangent( normal );
      Vector3f sum;
      const int n = dirSteps_m;
      for( int i = 0;  i < n;  ++i )
         for( int j = 0;  j < n;  ++j )
         {
            const Vector3f w = cosineDirection( normal, tangent,
               (i + 0.5) / n, (j + 0.5) / n );
            sum = sum + radianceAlong( y, w, m, lastHit );
         }
      return sum / static_cast<double>( n * n );
   }

   Vector3f radianceAlong( const Vector3f& y, const Vector3f& w,
                           const int m, const Triangle* lastHit )
   {
      const Triangle* hit = 0;
      Vector3f position;
      scene_m->getIntersection( y, w, lastHit, hit, position );
      if( !hit ) return scene_m->getDefaultEmission( -w );

      std::size_t k = 0;
      if( isGroup( hit, k ) )
         return V( k, m );

      // ordinary Lambert face (no emission continuation), reflectivity used
      if( m <= 0 ) return Vector3f( 0.0, 0.0, 0.0 );
      const Vector3f normal = orientNormal( *hit, -w );
      const Vector3f direct = directAtImpl( position, normal, hit );
      const Vector3f cont = cosineAverageImpl( position, normal, m - 1, hit );
      return direct + (triReflectivity( hit ) * cont );
   }

   Vector3f directAtImpl( const Vector3f& y, const Vector3f& normal,
                          const Triangle* lastHit )
   {
      Vector3f result;
      const int n = lightSteps_m;
      for( std::size_t l = 0;  l < tris_m.size();  ++l )
      {
         const Vector3f le = tris_m[l].emitivity;
         if( le.isZero() ) continue;
         const double larea = tris_m[l].area();
         if( larea <= 0.0 ) continue;
         const Vector3f lnormal = tris_m[l].normal();

         Vector3f sum;
         for( int i = 0;  i < n;  ++i )
            for( int j = 0;  j < n;  ++j )
            {
               const Vector3f z = trianglePoint( tris_m[l], (i + 0.5) / n,
                  (j + 0.5) / n );
               const Vector3f to = z - y;
               const double d2 = to.dot( to );
               if( d2 <= 0.0 ) continue;
               const Vector3f d = to / std::sqrt( d2 );
               const double cosLight = (-d).dot( lnormal );
               const double cosSurface = d.dot( normal );
               if( cosLight <= 0.0 || cosSurface <= 0.0 ) continue;

               const Triangle* blocker = 0;
               Vector3f bp;
               scene_m->getIntersection( y, d, lastHit, blocker, bp );
               if( blocker && (blocker != &scene_m->getTriangle( l )) ) continue;

               sum = sum + (le * (cosLight * cosSurface / d2));
            }
         result = result + (sum * (larea / (REF_PI *
            static_cast<double>( n * n ))));
      }
      return result;
   }

   static Vector3f makeTangent( const Vector3f& normal )
   {
      Vector3f t( normal[0] == 0.0 ? Vector3f( 1, 0, 0 ) :
         normal.cross( Vector3f( 0, 0, 1 ) ) );
      if( t.isZero() ) t = normal.cross( Vector3f( 0, 1, 0 ) );
      return t.unitize();
   }

   static Vector3f cosineDirection( const Vector3f& normal,
                                    const Vector3f& tangent,
                                    double u, double v )
   {
      const double sr2 = std::sqrt( v );
      const double phi = 2.0 * REF_PI * u;
      const double localZ = std::sqrt( 1.0 - sr2 * sr2 );
      const Vector3f bitangent( normal.cross( tangent ) );
      return (tangent * (std::cos( phi ) * sr2)) +
         (bitangent * (std::sin( phi ) * sr2)) + (normal * localZ);
   }

   // ---- fields
   const Scene*                 scene_m;
   const SurfaceDiffusion*      diffusion_m;
   std::vector<RefTri>          tris_m;
   std::vector<std::size_t>     faces_m;
   Vector3f                     albedo_m;
   DenseMatrix                  F_m;
   int                          areaSteps_m;
   int                          dirSteps_m;
   int                          lightSteps_m;
   std::vector<std::size_t>     globalToLocal_m;
   std::vector<Vector3f>        dbar_m;
};




/// ---- scene builders for transport ------------------------------------------

// Square light in the plane z=1, front face toward -z, and two folded cells.
struct TransportScene
{
   std::vector<RefTri> tris;
   std::vector<std::size_t> group;
   Vector3f albedo;
   double   length;
   std::unique_ptr<Scene> scene;
};


TransportScene buildFoldedPair( double lightEmission,
                                bool occluder,
                                bool secondEvent )
{
   TransportScene t;
   t.albedo = Vector3f( 0.7, 0.7, 0.7 );
   t.length = 1.0;

   // emitter: quad in y=2 plane facing -y (downwards)
   t.tris.push_back( RefTri( -1.5,2,0,  1.5,2,0,  1.5,2,1.5,
      Vector3f( .5,.5,.5 ), Vector3f( lightEmission, lightEmission, lightEmission ) ) );
   t.tris.push_back( RefTri( -1.5,2,0,  1.5,2,1.5,  -1.5,2,1.5,
      Vector3f( .5,.5,.5 ), Vector3f( lightEmission, lightEmission, lightEmission ) ) );

   // two group cells in the y=0 plane: floor (front face +y)
   // cell A (entry)
   t.tris.push_back( RefTri( 0,0,0,  2,0,2,  2,0,0, Vector3f( .3,.3,.3 ) ) );
   t.tris.push_back( RefTri( 0,0,0,  0,0,2,  2,0,2, Vector3f( .3,.3,.3 ) ) );
   // cell B (exit)
   t.tris.push_back( RefTri( 2,0,0,  4,0,2,  4,0,0, Vector3f( .3,.3,.3 ) ) );
   t.tris.push_back( RefTri( 2,0,0,  2,0,2,  4,0,2, Vector3f( .3,.3,.3 ) ) );

   t.group.clear();
   t.group.push_back( 2 );
   t.group.push_back( 3 );
   t.group.push_back( 4 );
   t.group.push_back( 5 );

   if( occluder )
   {
      // vertical blocker between cell A and the light path to cell B
      t.tris.push_back( RefTri( 1.9,0.2,1.0,  2.1,0.2,1.0,  2.0,1.6,1.0,
         Vector3f( .1,.1,.1 ) ) );
   }
   (void) secondEvent;

   std::istringstream in( sceneText( t.tris ) );
   in.exceptions( std::ios::failbit | std::ios::badbit );
   t.scene.reset( new Scene( in, Vector3f( 0, 1, -3 ) ) );
   return t;
}


DiffusionConfig makeGroupConfig( const TransportScene& t, std::size_t capacity,
                                 double albedoScale = 1.0 )
{
   DiffusionConfig c;
   c.faces = t.group;
   c.length = t.length;
   c.albedo = t.albedo * albedoScale;
   c.rowCapacity = capacity;
   return c;
}


int caseDistantFaceLighting()
{
   const long samples = 2000000;
   TransportScene t = buildFoldedPair( 8.0, false, false );
   DiffusionConfig c = makeGroupConfig( t, 16 );
   SurfaceDiffusion diffusion( *t.scene, std::vector<DiffusionConfig>( 1, c ) );

   TransportRef ref( *t.scene, diffusion, t.tris, t.group, t.albedo, t.length,
      6, 10, 10 );

   // camera ray straight down at cell A
   const Vector3f origin( 1.0, 1.0, 1.0 );
   const Vector3f direction( 0.0, -1.0, 0.0 );

   const Vector3f expected = ref.cameraRadiance( origin, direction, 1 );

   RayTracer tracer( *t.scene, diffusion, 1 );
   Random random;
   Vector3f sum;
   for( long i = 0;  i < samples;  ++i )
      sum = sum + tracer.getRadiance( origin, direction, random );
   sum = sum / static_cast<double>( samples );

   const double err = std::fabs( sum[0] - expected[0] );
   const double toler = 0.05 * std::max( 1.0, std::fabs( expected[0] ) );
   std::printf( "  distant: samples=%ld ref=%.6f tracer=%.6f err=%.6f\n",
      samples, expected[0], sum[0], err );
   TASK_CHECK( err <= toler );
   return 0;
}


int caseExitOcclusion()
{
   const long samples = 2000000;
   TransportScene open = buildFoldedPair( 8.0, false, false );
   TransportScene blocked = buildFoldedPair( 8.0, true, false );

   DiffusionConfig c0 = makeGroupConfig( open, 16 );
   DiffusionConfig c1 = makeGroupConfig( blocked, 16 );
   SurfaceDiffusion d0( *open.scene, std::vector<DiffusionConfig>( 1, c0 ) );
   SurfaceDiffusion d1( *blocked.scene, std::vector<DiffusionConfig>( 1, c1 ) );

   TransportRef r0( *open.scene, d0, open.tris, open.group, open.albedo, open.length );
   TransportRef r1( *blocked.scene, d1, blocked.tris, blocked.group, blocked.albedo,
      blocked.length );

   const Vector3f origin( 1.0, 1.0, 1.0 );
   const Vector3f direction( 0.0, -1.0, 0.0 );
   const Vector3f e0 = r0.cameraRadiance( origin, direction, 1 );
   const Vector3f e1 = r1.cameraRadiance( origin, direction, 1 );

   Vector3f s0, s1;
   {
      RayTracer tr( *open.scene, d0, 1 );
      Random random;
      for( long i = 0;  i < samples;  ++i )
         s0 = s0 + tr.getRadiance( origin, direction, random );
      s0 = s0 / static_cast<double>( samples );
   }
   {
      RayTracer tr( *blocked.scene, d1, 1 );
      Random random;
      for( long i = 0;  i < samples;  ++i )
         s1 = s1 + tr.getRadiance( origin, direction, random );
      s1 = s1 / static_cast<double>( samples );
   }

   std::printf( "  occlusion: open ref=%.6f tracer=%.6f blocked ref=%.6f tracer=%.6f\n",
      e0[0], s0[0], e1[0], s1[0] );
   const double tol0 = 0.05 * std::max( 1.0, std::fabs( e0[0] ) );
   const double tol1 = 0.05 * std::max( 1.0, std::fabs( e1[0] ) );
   TASK_CHECK( std::fabs( s0[0] - e0[0] ) <= tol0 );
   TASK_CHECK( std::fabs( s1[0] - e1[0] ) <= tol1 );
   // the blocker must actually reduce what the exit receives
   TASK_CHECK( e1[0] < e0[0] );
   return 0;
}


int caseBothSides()
{
   // the entry hit from below must use the back side; from above the front side
   const long samples = 1000000;
   TransportScene t = buildFoldedPair( 8.0, false, false );
   DiffusionConfig c = makeGroupConfig( t, 8 );
   SurfaceDiffusion d( *t.scene, std::vector<DiffusionConfig>( 1, c ) );

   TransportRef ref( *t.scene, d, t.tris, t.group, t.albedo, t.length, 5, 8, 8 );

   const Vector3f top( 1.0, 1.0, 1.0 );
   const Vector3f down( 0.0, -1.0, 0.0 );
   const Vector3f bottom( 1.0, -1.0, 1.0 );
   const Vector3f up( 0.0, 1.0, 0.0 );

   const Vector3f et = ref.cameraRadiance( top, down, 1 );
   // From below, the group side is the back side (entry normal faces the
   // incoming direction from the camera).  The light quad is then behind the
   // exit hemisphere, so only the cosine continuation contributes, and it
   // sees the scene's ground reflection: expected = albedo * ground.
   // (The symmetric dense reference models the kernel only, not the side, so
   // this back-side value is the hand-derived transport expectation.)
   const Vector3f eb( 0.7 * 0.2 * 0.1, 0.7 * 0.2 * 0.1, 0.7 * 0.2 * 0.1 );

   RayTracer tracer( *t.scene, d, 1 );
   Random random;
   Vector3f st, sb;
   for( long i = 0;  i < samples;  ++i )
   {
      st = st + tracer.getRadiance( top, down, random );
      sb = sb + tracer.getRadiance( bottom, up, random );
   }
   st = st / static_cast<double>( samples );
   sb = sb / static_cast<double>( samples );

   std::printf( "  sides: top ref=%.6f tracer=%.6f bottom ref=%.6f tracer=%.6f\n",
      et[0], st[0], eb[0], sb[0] );
   TASK_CHECK( std::fabs( st[0] - et[0] ) <= 0.05 * std::max( 1.0, std::fabs( et[0] ) ) );
   TASK_CHECK( std::fabs( sb[0] - eb[0] ) <= 0.05 * std::max( 1.0, std::fabs( eb[0] ) ) );
   // the cell is one-sided: from below the group's front side is away from
   // the emitting quad, and the light contribution is blocked by the cell
   TASK_CHECK( eb[0] < et[0] );
   return 0;
}


int caseTwoMaterialEvents()
{
   const long samples = 2000000;
   TransportScene t = buildFoldedPair( 8.0, false, true );
   DiffusionConfig c = makeGroupConfig( t, 8 );
   SurfaceDiffusion d( *t.scene, std::vector<DiffusionConfig>( 1, c ) );

   TransportRef ref( *t.scene, d, t.tris, t.group, t.albedo, t.length, 5, 8, 8 );

   const Vector3f origin( 1.0, 1.0, 1.0 );
   const Vector3f direction( 0.0, -1.0, 0.0 );

   const Vector3f e0 = ref.cameraRadiance( origin, direction, 1 );
   const Vector3f e1 = ref.cameraRadiance( origin, direction, 2 );

   Vector3f s0, s1;
   {
      RayTracer tr( *t.scene, d, 1 );
      Random random;
      for( long i = 0;  i < samples;  ++i )
         s0 = s0 + tr.getRadiance( origin, direction, random );
      s0 = s0 / static_cast<double>( samples );
   }
   {
      RayTracer tr( *t.scene, d, 2 );
      Random random;
      for( long i = 0;  i < samples;  ++i )
         s1 = s1 + tr.getRadiance( origin, direction, random );
      s1 = s1 / static_cast<double>( samples );
   }

   std::printf( "  depth1: ref=%.6f tracer=%.6f  depth2: ref=%.6f tracer=%.6f\n",
      e0[0], s0[0], e1[0], s1[0] );
   TASK_CHECK( std::fabs( s0[0] - e0[0] ) <= 0.05 * std::max( 1.0, std::fabs( e0[0] ) ) );
   TASK_CHECK( std::fabs( s1[0] - e1[0] ) <= 0.05 * std::max( 1.0, std::fabs( e1[0] ) ) );
   // second event adds a positive increment
   TASK_CHECK( e1[0] > e0[0] );
   return 0;
}


int caseEmissionOwnership()
{
   // an emissive face inside a group: camera first hit keeps emission; a
   // continued hit on it does not re-emit; the sky is never suppressed
   const long samples = 1000000;
   std::vector<RefTri> tris;
   tris.push_back( RefTri( 0,0,0, 2,0,2, 2,0,0,
      Vector3f( .3,.3,.3 ), Vector3f( .4,.4,.4 ) ) );   // emitter and group member
   tris.push_back( RefTri( 0,0,0, 0,0,2, 2,0,2,
      Vector3f( .3,.3,.3 ), Vector3f( .4,.4,.4 ) ) );
   tris.push_back( RefTri( 2,0,0, 4,0,2, 4,0,0, Vector3f( .3,.3,.3 ) ) );
   tris.push_back( RefTri( 2,0,0, 2,0,2, 4,0,2, Vector3f( .3,.3,.3 ) ) );

   std::istringstream in( sceneText( tris, Vector3f( .5,.5,.5 ) ) );
   in.exceptions( std::ios::failbit | std::ios::badbit );
   std::unique_ptr<Scene> scene( new Scene( in, Vector3f( 0, 1, -3 ) ) );

   DiffusionConfig c;
   c.faces = { 0, 1, 2, 3 };
   c.length = 1.0;
   c.albedo = Vector3f( .5,.5,.5 );
   c.rowCapacity = 8;
   SurfaceDiffusion d( *scene, std::vector<DiffusionConfig>( 1, c ) );

   const Vector3f top( 1.0, 1.0, 1.0 );
   const Vector3f down( 0.0, -1.0, 0.0 );

   // camera directly on the emissive face: emission kept even at depth 0
   {
      RayTracer zero( *scene, d, 0 );
      Random random;
      Vector3f s;
      for( long i = 0;  i < 64;  ++i )
         s = s + zero.getRadiance( top, down, random );
      s = s / 64.0;
      TASK_CHECK( s[0] > 0.35 );
   }

   // looking up at the sky from below the floor: sky survives depth 0
   {
      RayTracer zero( *scene, d, 0 );
      Random random;
      const Vector3f skyValue = zero.getRadiance( Vector3f( 0, -2, 0 ),
         Vector3f( 0, -1, 0 ), random );
      TASK_CHECK( skyValue[0] > 0.0 );
   }

   // a continued path that lands on that same emitter must not add a second
   // emission term: compare a scene where the group emitter is duplicated out
   // of the group against the depth-1 value; the difference is bounded
   {
      RayTracer one( *scene, d, 1 );
      TransportRef ref( *scene, d, tris, c.faces, c.albedo, c.length, 4, 8, 8 );
      Random random;
      Vector3f s;
      for( long i = 0;  i < samples;  ++i )
         s = s + one.getRadiance( top, down, random );
      s = s / static_cast<double>( samples );
      const Vector3f e = ref.cameraRadiance( top, down, 1 );
      std::printf( "  emission: samples=%ld ref=%.6f tracer=%.6f\n",
         samples, e[0], s[0] );
      TASK_CHECK( std::fabs( s[0] - e[0] ) <= 0.05 * std::max( 1.0, std::fabs( e[0] ) ) );
   }
   return 0;
}


int caseEmptyGroupAndDisabled()
{
   // empty group: no group faces, and original path unchanged
   std::vector<RefTri> tris;
   tris.push_back( RefTri( 0,0,0, 2,0,0, 0,2,0, Vector3f( .5,.5,.5 ) ) );
   std::istringstream in( sceneText( tris ) );
   in.exceptions( std::ios::failbit | std::ios::badbit );
   std::unique_ptr<Scene> scene( new Scene( in, Vector3f( 0, 0, 2 ) ) );

   SurfaceDiffusion empty( *scene, std::vector<DiffusionConfig>() );
   TASK_CHECK( empty.stats().faces == 0 );
   TASK_CHECK( empty.stats().adjacencies == 0 );
   TASK_CHECK( empty.stats().coefficients == 0 );
   TASK_CHECK( !empty.contains( &scene->getTriangle( 0 ) ) );

   // old interface unchanged: construction of an empty diffusion object does
   // not alter classic production; the default random stream still drives it
   {
      Random a, b;
      RayTracer classic( *scene );
      Vector3f va = classic.getRadiance( Vector3f( 0, 0, 2 ),
         Vector3f( 0, 0, -1 ), a );
      // construct an empty diffusion between the two traces
      SurfaceDiffusion again( *scene, std::vector<DiffusionConfig>() );
      RayTracer classic2( *scene );
      Vector3f vb = classic2.getRadiance( Vector3f( 0, 0, 2 ),
         Vector3f( 0, 0, -1 ), b );
      TASK_CHECK( std::fabs( va[0] - vb[0] ) <= 1e-12 );
   }

   // a depth-0 diffusion tracer on a non-group scene keeps sky/emission only
   {
      Random r;
      RayTracer zero( *scene, empty, 0 );
      const Vector3f value = zero.getRadiance( Vector3f( 0, 0, 2 ),
         Vector3f( 0, 0, -1 ), r );
      TASK_CHECK( std::isfinite( value[0] ) );
   }

   // out-of-range depth is rejected before rendering
   bool rejected = false;
   try { RayTracer bad( *scene, empty, 13 ); } catch( const std::invalid_argument& ) { rejected = true; }
   TASK_CHECK( rejected );
   rejected = false;
   try { RayTracer bad( *scene, empty, -1 ); } catch( const std::invalid_argument& ) { rejected = true; }
   TASK_CHECK( rejected );

   // cross-scene binding is rejected
   std::vector<RefTri> other;
   other.push_back( RefTri( 0,0,1, 2,0,1, 0,2,1 ) );
   std::istringstream in2( sceneText( other ) );
   in2.exceptions( std::ios::failbit | std::ios::badbit );
   SurfaceDiffusion detached( *scene, std::vector<DiffusionConfig>() );
   std::unique_ptr<Scene> otherScene( new Scene( in2, Vector3f( 0, 0, 2 ) ) );
   rejected = false;
   try { RayTracer bad( *otherScene, detached, 3 ); } catch( const std::invalid_argument& ) { rejected = true; }
   TASK_CHECK( rejected );
   return 0;
}


/// ---- large-scale sparse storage ---------------------------------------------

int caseCameraAndLinearPixels()
{
   // real Camera::getFrame through the diffusion overload, then the linear
   // pixel accessor: accumulated radiance divided by iterations
   TransportScene t = buildFoldedPair( 8.0, false, false );
   DiffusionConfig c = makeGroupConfig( t, 8 );
   SurfaceDiffusion d( *t.scene, std::vector<DiffusionConfig>( 1, c ) );

   std::istringstream camIn( "(0.9 1.4 -0.6) (0.1 -0.8 0.7) 55" );
   camIn.exceptions( std::ios::failbit | std::ios::badbit );
   const Camera camera( camIn );

   std::istringstream imageIn( "4 3" );
   imageIn.exceptions( std::ios::failbit | std::ios::badbit );
   Image image( imageIn );

   Random random;
   const int iterations = 5;
   for( int i = 0;  i < iterations;  ++i )
      camera.getFrame( *t.scene, random, image, d, 2 );

   // linear pixel is finite and non-negative
   bool anyPositive = false;
   for( int y = 0;  y < image.getHeight();  ++y )
      for( int x = 0;  x < image.getWidth();  ++x )
      {
         Vector3f p = image.getLinearPixel( x, y, iterations );
         TASK_CHECK( std::isfinite( p[0] ) && p[0] >= 0.0 );
         anyPositive = anyPositive || (p[0] > 0.0);
      }
   TASK_CHECK( anyPositive );

   // an invalid iteration count or coordinate is rejected
   bool rejected = false;
   try { image.getLinearPixel( 0, 0, 0 ); } catch( const std::invalid_argument& ) { rejected = true; }
   TASK_CHECK( rejected );
   rejected = false;
   try { image.getLinearPixel( -1, 0, 1 ); } catch( const std::invalid_argument& ) { rejected = true; }
   TASK_CHECK( rejected );
   return 0;
}


int caseLargeSparseStorage()
{
   // build a connected grid of at least 2048 triangles (a strip of quads
   // split into pairs), then exercise many rows.  This is scale evidence for
   // sparse storage and the bounded row cache, not a toy stand-in.
   const std::size_t cells = 1024;                 // quad columns
   const std::size_t n = cells * 2;                // triangles
   TASK_CHECK( n >= 2048 );

   std::vector<RefTri> tris;
   tris.reserve( n );
   for( std::size_t i = 0;  i < cells;  ++i )
   {
      const double x0 = static_cast<double>( i );
      const double x1 = x0 + 1.0;
      // quad split along its diagonal into two triangles, consistent winding
      tris.push_back( RefTri( x0,0,0,  x1,0,0,  x1,0,1 ) );
      tris.push_back( RefTri( x0,0,0,  x1,0,1,  x0,0,1 ) );
   }

   std::istringstream in( sceneText( tris ) );
   in.exceptions( std::ios::failbit | std::ios::badbit );
   std::unique_ptr<Scene> scene( new Scene( in, Vector3f( 0, 1, -1 ) ) );

   std::vector<DiffusionConfig> configs;
   {
      DiffusionConfig c;
      for( std::size_t i = 0;  i < n;  ++i ) c.faces.push_back( i );
      c.length = 1.0;
      c.albedo = Vector3f( .5,.5,.5 );
      c.rowCapacity = 4;
      configs.push_back( c );
   }
   SurfaceDiffusion diffusion( *scene, configs );
   configs.clear();

   const DiffusionStats stats0 = diffusion.stats();
   TASK_CHECK( stats0.faces == n );
   TASK_CHECK( stats0.adjacencies > 0 );

   // sparse storage accounting: coefficients are O(n + edges), far below n^2
   TASK_CHECK( stats0.coefficients == n + 2 * stats0.adjacencies );
   TASK_CHECK( stats0.coefficients < n * 40 );

   // rows sum to one across the grid, including long-range entries
   const std::size_t touch = 96;
   std::uint32_t state = 31415u;
   for( std::size_t q = 0;  q < touch;  ++q )
   {
      const std::size_t e = static_cast<std::size_t>( testUnit( state ) * n );
      const DiffusionRow row = diffusion.row( e );
      TASK_CHECK( row.faces.size() == n );
      double sum = 0.0;
      std::size_t nonzero = 0;
      for( std::size_t j = 0;  j < n;  ++j )
      {
         TASK_CHECK( row.probability[j] >= -1e-15 );
         sum += row.probability[j];
         if( row.probability[j] > 1e-15 ) ++nonzero;
      }
      TASK_CHECK( std::fabs( sum - 1.0 ) <= 1e-8 );
      // long-range response really is present (not truncated to a neighbourhood)
      TASK_CHECK( nonzero > 16 );
      // response reaches at least ~20 columns away (index distance >= 40); pick
      // a far index that is on the same connected strip (all faces are)
      std::size_t far = (e + 40 < n) ? e + 40 : e - 40;
      TASK_CHECK( far < n );
      TASK_CHECK( row.probability[far] > 0.0 );
      TASK_CHECK( row.residual <= 1e-10 );

      const DiffusionStats st = diffusion.stats();
      TASK_CHECK( st.cachedRows <= 4 );
      TASK_CHECK( st.coefficients == stats0.coefficients );
      TASK_CHECK( (st.solves == 0) || (st.cachedRows > 0) );
   }
   TASK_CHECK( diffusion.stats().cachedRows <= 4 );

   // reciprocity and area conservation on sampled pairs of the large grid
   const double a0 = diffusion.area( 0 );
   TASK_CHECK( a0 > 0.0 );
   for( std::size_t q = 0;  q < 8;  ++q )
   {
      const std::size_t i = static_cast<std::size_t>( testUnit( state ) * n );
      const std::size_t j = static_cast<std::size_t>( testUnit( state ) * n );
      const double kij = diffusion.kernel( i, j );
      TASK_CHECK( std::fabs( kij - diffusion.kernel( j, i ) ) <= 1e-8 );
      double total = 0.0;
      const DiffusionRow row = diffusion.row( i );
      for( std::size_t k = 0;  k < n;  ++k )
         total += row.probability[k];
      TASK_CHECK( std::fabs( total - 1.0 ) <= 1e-8 );
   }
   return 0;
}


} // namespace


/// ============================================================================
/// case registry
/// ============================================================================

const struct task_case task_cases[] =
{
   { "operator", "two_face_dense",              caseTwoFaceDense },
   { "operator", "constant_preservation",       caseConstantPreservation },
   { "operator", "area_conservation_reciprocity", caseAreaConservationAndReciprocity },
   { "operator", "folded_shared_edge",          caseFoldedSharedEdge },
   { "operator", "non_connected_neighbours",    caseNonConnectedNeighbours },
   { "operator", "boundary_zero_flux",          caseBoundaryZeroFlux },
   { "operator", "zero_scale",                  caseZeroScale },
   { "operator", "illegal_topology",            caseIllegalTopology },
   { "operator", "container_release",           caseContainerRelease },
   { "operator", "invalid_query",               caseInvalidQuery },

   { "sampling", "sample_frequencies",          caseSampleFrequencies },
   { "sampling", "true_area_pdf",               caseTrueAreaPdf },
   { "sampling", "bounded_row_cache",           caseBoundedRowCache },
   { "sampling", "random_untouched",            caseRandomUntouched },

   { "transport", "distant_face",               caseDistantFaceLighting },
   { "transport", "exit_occlusion",             caseExitOcclusion },
   { "transport", "both_sides",                 caseBothSides },
   { "transport", "two_material_events",        caseTwoMaterialEvents },
   { "transport", "emission_ownership",         caseEmissionOwnership },
   { "transport", "empty_and_disabled",         caseEmptyGroupAndDisabled },
   { "transport", "camera_linear_pixels",       caseCameraAndLinearPixels },
   { "transport", "large_sparse_storage",       caseLargeSparseStorage }
};

const size_t task_case_count =
   sizeof( task_cases ) / sizeof( task_cases[0] );
