// Diffusion target tests: operator, sampling and transport groups.
// C++17 standard library only. No main; handled by task_support/driver.c.

#include "task_support/check.h"

#include "SurfaceDiffusion.hpp"
#include "DiffusionOperator.hpp"
#include "Scene.hpp"
#include "Triangle.hpp"
#include "RayTracer.hpp"
#include "Camera.hpp"
#include "Image.hpp"
#include "Random.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <memory>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

using namespace hxa7241_minilight;

// ---------------------------------------------------------------------------
// small helpers
// ---------------------------------------------------------------------------

static double absRelOk( double a, double b, double tol )
{
   const double d = std::fabs( a - b );
   const double m = std::max( std::fabs(a), std::fabs(b) );
   return d <= tol || d <= tol * m;
}

static const double PI_ = 3.14159265358979323846;

static void appendTriangle( std::ostringstream& out,
   double x0, double y0, double z0,
   double x1, double y1, double z1,
   double x2, double y2, double z2,
   const Vector3f& reflectivity, const Vector3f& emitivity )
{
   out << '(' << x0 << ' ' << y0 << ' ' << z0 << ") "
       << '(' << x1 << ' ' << y1 << ' ' << z1 << ") "
       << '(' << x2 << ' ' << y2 << ' ' << z2 << ") "
       << '(' << reflectivity[0] << ' ' << reflectivity[1] << ' '
       << reflectivity[2] << ") "
       << '(' << emitivity[0] << ' ' << emitivity[1] << ' '
       << emitivity[2] << ") ";
}

static std::unique_ptr<Scene> makeScene( const std::string& triangles,
   const Vector3f& eye, const Vector3f& sky = Vector3f::ZERO(),
   const Vector3f& ground = Vector3f::ZERO() )
{
   std::ostringstream body;
   body << '(' << sky[0] << ' ' << sky[1] << ' ' << sky[2] << ") "
        << '(' << ground[0] << ' ' << ground[1] << ' ' << ground[2] << ") "
        << triangles;

   std::istringstream in( body.str() );
   in.exceptions( std::ios::failbit | std::ios::badbit );
   return std::unique_ptr<Scene>( new Scene( in, eye ) );
}

static Vector3f centerOf( const Triangle& t )
{
   return (t.getVertex(0) + t.getVertex(1) + t.getVertex(2)) / 3.0;
}

// ---------------------------------------------------------------------------
// independent dense reference for a small valid group
// ---------------------------------------------------------------------------

struct DenseReference
{
   std::size_t             n;
   std::vector<double>     area;
   std::vector<double>     F;    // n*n, row major
   std::vector<double>     K;    // n*n, K(i,j) = F(i,j) / area(j)
   std::vector<std::vector<std::pair<std::size_t,double> > > adj;
};

// Gauss-Jordan inversion with partial pivoting (n is small)
static bool invertDense( std::vector<double> a, std::size_t n,
   std::vector<double>& inv )
{
   inv.assign( n * n, 0.0 );
   for( std::size_t i = 0;  i < n;  ++i ) inv[i*n+i] = 1.0;

   for( std::size_t col = 0;  col < n;  ++col )
   {
      std::size_t pivot = col;
      double best = std::fabs( a[col*n+col] );
      for( std::size_t r = col + 1;  r < n;  ++r )
      {
         if( std::fabs( a[r*n+col] ) > best )
         {
            best = std::fabs( a[r*n+col] );
            pivot = r;
         }
      }
      if( best < 1e-15 ) return false;
      if( pivot != col )
      {
         for( std::size_t c = 0;  c < n;  ++c )
         {
            std::swap( a[col*n+c], a[pivot*n+c] );
            std::swap( inv[col*n+c], inv[pivot*n+c] );
         }
      }
      const double p = a[col*n+col];
      for( std::size_t c = 0;  c < n;  ++c )
      {
         a[col*n+c] /= p;
         inv[col*n+c] /= p;
      }
      for( std::size_t r = 0;  r < n;  ++r )
      {
         if( r == col ) continue;
         const double f = a[r*n+col];
         if( f == 0.0 ) continue;
         for( std::size_t c = 0;  c < n;  ++c )
         {
            a[r*n+c] -= f * a[col*n+c];
            inv[r*n+c] -= f * inv[col*n+c];
         }
      }
   }
   return true;
}

// Recompute the shared-edge graph directly from Scene vertices (independent
// from SurfaceDiffusion internals), then invert B = M + length^2 L densely.
static DenseReference denseReference( const Scene& scene,
   const std::vector<std::size_t>& facesIn, double length )
{
   std::vector<std::size_t> faces = facesIn;
   std::sort( faces.begin(), faces.end() );

   DenseReference ref;
   ref.n = faces.size();
   ref.area.assign( ref.n, 0.0 );
   std::vector<Vector3f> centers( ref.n );
   for( std::size_t i = 0;  i < ref.n;  ++i )
   {
      ref.area[i] = scene.getTriangle( faces[i] ).getArea();
      centers[i]  = centerOf( scene.getTriangle( faces[i] ) );
   }

   struct EdgeKey
   {
      std::size_t a,b;
      bool operator<( const EdgeKey& o ) const
      { return a != o.a ? a < o.a : b < o.b; }
   };

   // map an exact vertex coordinate to a local id
   std::map<std::vector<long long>, std::size_t> vertexId;
   std::vector<Vector3f> vertexCoord;
   std::vector<std::vector<std::size_t> > triVerts( ref.n );
   for( std::size_t i = 0;  i < ref.n;  ++i )
   {
      const Triangle& t = scene.getTriangle( faces[i] );
      for( std::size_t v = 0;  v < 3;  ++v )
      {
         const Vector3f p = t.getVertex( v );
         std::vector<long long> key( 3 );
         for( int c = 0;  c < 3;  ++c )
         {
            // exact coordinate; -0.0 and +0.0 both become 0
            double q = p[c];
            if( q == 0.0 ) q = 0.0;
            key[c] = static_cast<long long>(
               std::llround( q * 1048576.0 ) );
         }
         std::size_t id;
         std::map<std::vector<long long>,std::size_t>::iterator it =
            vertexId.find( key );
         if( it == vertexId.end() )
         {
            id = vertexId.size();
            vertexId[key] = id;
            vertexCoord.push_back( p );
         }
         else id = it->second;
         triVerts[i].push_back( id );
      }
   }

   std::map<EdgeKey,std::array<std::size_t,4> > usage;
   // array: plus count, minus count, plus face, minus face
   for( std::size_t i = 0;  i < ref.n;  ++i )
   {
      for( std::size_t e = 0;  e < 3;  ++e )
      {
         const std::size_t from = triVerts[i][e];
         const std::size_t to   = triVerts[i][(e+1)%3];
         EdgeKey key;
         key.a = std::min(from,to);
         key.b = std::max(from,to);
         std::array<std::size_t,4>& u = usage[key];
         if( from < to ) { if(!u[0])u[2]=i; ++u[0]; }
         else            { if(!u[1])u[3]=i; ++u[1]; }
      }
   }

   ref.adj.assign( ref.n, std::vector<std::pair<std::size_t,double> >() );
   for( std::map<EdgeKey,std::array<std::size_t,4> >::const_iterator it =
      usage.begin();  it != usage.end();  ++it )
   {
      const std::array<std::size_t,4>& u = it->second;
      // only a complete two-face opposite-directed edge couples
      if( u[0] + u[1] != 2u || u[0] == 0u || u[1] == 0u ) continue;
      const std::size_t f = u[2], g = u[3];
      const Vector3f d( centers[f] - centers[g] );
      const double dist = std::sqrt( d.dot(d) );
      const Vector3f edge( vertexCoord[it->first.b] - vertexCoord[it->first.a] );
      const double edgeLength = std::sqrt( edge.dot(edge) );
      const double w = edgeLength / dist;
      ref.adj[f].push_back( std::make_pair( g, w ) );
      ref.adj[g].push_back( std::make_pair( f, w ) );
   }

   // B = M + length^2 L
   std::vector<double> B( ref.n * ref.n, 0.0 );
   for( std::size_t i = 0;  i < ref.n;  ++i )
   {
      double diag = ref.area[i];
      for( std::size_t s = 0;  s < ref.adj[i].size();  ++s )
      {
         const std::size_t j = ref.adj[i][s].first;
         const double w = ref.adj[i][s].second;
         diag += length * length * w;
         B[i*ref.n+j] -= length * length * w;
      }
      B[i*ref.n+i] = diag;
   }

   std::vector<double> inv;
   if( !invertDense( B, ref.n, inv ) )
   {
      throw std::runtime_error( "dense reference singular" );
   }

   ref.F.assign( ref.n * ref.n, 0.0 );
   ref.K.assign( ref.n * ref.n, 0.0 );
   for( std::size_t i = 0;  i < ref.n;  ++i )
      for( std::size_t j = 0;  j < ref.n;  ++j )
      {
         ref.F[i*ref.n+j] = inv[i*ref.n+j] * ref.area[j];
         ref.K[i*ref.n+j] = ref.F[i*ref.n+j] / ref.area[j];
      }
   return ref;
}

// ---------------------------------------------------------------------------
// shared assertion of the operator invariants against the dense reference
// ---------------------------------------------------------------------------

static int checkAgainstDense( SurfaceDiffusion& diffusion,
   const DenseReference& ref, double residualTolerance )
{
   for( std::size_t i = 0;  i < ref.n;  ++i )
   {
      const DiffusionRow r = diffusion.row( i );

      TASK_CHECK( r.faces.size() == ref.n );
      TASK_CHECK( r.probability.size() == ref.n );

      double rowSum = 0.0;
      for( std::size_t j = 0;  j < ref.n;  ++j )
      {
         TASK_CHECK( r.probability[j] >= -1e-14 );
         rowSum += r.probability[j];
         TASK_CHECK( absRelOk( r.probability[j], ref.F[i*ref.n+j], 2e-9 ) );
         TASK_CHECK( absRelOk( diffusion.kernel(i,j), ref.K[i*ref.n+j],
            2e-9 ) );
      }
      TASK_CHECK( absRelOk( rowSum, 1.0, 2e-9 ) );
      TASK_CHECK( r.residual <= residualTolerance );
   }

   // area reciprocity and constant preservation, from the public API
   for( std::size_t i = 0;  i < ref.n;  ++i )
   {
      double constant = 0.0;
      for( std::size_t j = 0;  j < ref.n;  ++j )
      {
         // K is symmetric: F(i,j)/A_j == F(j,i)/A_i
         TASK_CHECK( absRelOk( diffusion.kernel(i,j),
            diffusion.kernel(j,i), 2e-9 ) );
         constant += diffusion.kernel(i,j) * ref.area[j];
      }
      TASK_CHECK( absRelOk( constant, 1.0, 2e-9 ) );
   }
   return 0;
}

// ---------------------------------------------------------------------------
// OPERATOR group
// ---------------------------------------------------------------------------

static int op_two_face_different_area( void )
{
   std::ostringstream tris;
   appendTriangle( tris, 0,0,0,  2,0,0,  0,2,0, Vector3f(.5,.5,.5), Vector3f::ZERO() );
   // same shared edge traversed the opposite way, larger area, tilted
   appendTriangle( tris, 0,2,0,  2,0,0,  0,0,5, Vector3f(.5,.5,.5), Vector3f::ZERO() );

   std::unique_ptr<Scene> scene = makeScene( tris.str(), Vector3f(0,0,4) );
   TASK_CHECK( scene->getTriangleCount() == 2u );

   DiffusionConfig config;
   config.faces = { 0, 1 };
   config.length = 1.7;
   config.albedo = Vector3f( .4, .6, .8 );
   config.rowCapacity = 2;

   SurfaceDiffusion diffusion( *scene, { config } );

   DenseReference ref = denseReference( *scene, config.faces, config.length );
   checkAgainstDense( diffusion, ref, 1e-10 );

   TASK_CHECK( diffusion.stats().faces == 2u );
   TASK_CHECK( diffusion.stats().adjacencies == 1u );

   const double a0 = scene->getTriangle(0).getArea();
   const double a1 = scene->getTriangle(1).getArea();
   TASK_CHECK( std::fabs( a0 - a1 ) > 1e-3 );  // genuinely unequal areas
   return 0;
}

static int op_folded_shared_edge( void )
{
   // Two planes folded along the edge (0,2,0)-(0,0,0): the second face is
   // rotated out of the first's plane, sharing the edge in the opposite
   // direction. A fold this sharp must still couple.
   std::ostringstream fixed;
   appendTriangle( fixed, 0,0,0,  0,2,0,  2,0,0, Vector3f(.5,.5,.5), Vector3f::ZERO() );
   appendTriangle( fixed, 0,2,0,  0,0,0,  0,0,3, Vector3f(.5,.5,.5), Vector3f::ZERO() );

   std::unique_ptr<Scene> scene = makeScene( fixed.str(), Vector3f(3,1,3) );
   DiffusionConfig config;
   config.faces = { 0, 1 };
   config.length = 2.0;
   config.albedo = Vector3f( .5, .5, .5 );
   config.rowCapacity = 2;

   SurfaceDiffusion diffusion( *scene, { config } );
   DenseReference ref = denseReference( *scene, config.faces, config.length );

   TASK_CHECK( diffusion.kernel(0,1) > 0.0 );
   TASK_CHECK( diffusion.kernel(1,0) > 0.0 );
   checkAgainstDense( diffusion, ref, 1e-10 );
   return 0;
}

static int op_disconnected_near_neighbours( void )
{
   // Spatially close but no shared vertices/edge: no coupling at all.
   std::ostringstream tris;
   appendTriangle( tris, 0,0,0,  1,0,0,  0,1,0, Vector3f(.5,.5,.5), Vector3f::ZERO() );
   appendTriangle( tris, 0.01,0,0,  1.01,0,0,  0.01,1,0,
      Vector3f(.5,.5,.5), Vector3f::ZERO() );

   std::unique_ptr<Scene> scene = makeScene( tris.str(), Vector3f(0,0,5) );
   DiffusionConfig config;
   config.faces = { 0, 1 };
   config.length = 3.0;   // a large scale must still not blur across the gap
   config.albedo = Vector3f( .5, .5, .5 );
   config.rowCapacity = 2;

   SurfaceDiffusion diffusion( *scene, { config } );

   TASK_CHECK( diffusion.stats().adjacencies == 0u );
   TASK_CHECK( std::fabs( diffusion.kernel(0,1) ) < 1e-15 );
   TASK_CHECK( std::fabs( diffusion.kernel(1,0) ) < 1e-15 );

   const double a0 = scene->getTriangle(0).getArea();
   const DiffusionRow r0 = diffusion.row( 0 );
   TASK_CHECK( r0.probability.size() == 2u );
   TASK_CHECK( absRelOk( r0.probability[0], 1.0, 1e-12 ) );
   TASK_CHECK( std::fabs( r0.probability[1] ) < 1e-15 );
   TASK_CHECK( absRelOk( diffusion.kernel(0,0), 1.0 / a0, 1e-12 ) );
   TASK_CHECK( r0.residual <= 1e-10 );
   return 0;
}

static int op_boundary_zero_flux( void )
{
   // A chain of three faces with open outer edges: rows stay conservative.
   std::ostringstream tris;
   appendTriangle( tris, 0,0,0,  1,0,0,  0,1,0, Vector3f(.5,.5,.5), Vector3f::ZERO() );
   appendTriangle( tris, 1,0,0,  1,1,0,  0,1,0, Vector3f(.5,.5,.5), Vector3f::ZERO() );
   appendTriangle( tris, 1,1,0,  2,1,0,  1,2,0, Vector3f(.5,.5,.5), Vector3f::ZERO() );

   std::unique_ptr<Scene> scene = makeScene( tris.str(), Vector3f(0,0,5) );
   DiffusionConfig config;
   config.faces = { 0, 1, 2 };
   config.length = 1.2;
   config.albedo = Vector3f( .5, .5, .5 );
   config.rowCapacity = 3;

   SurfaceDiffusion diffusion( *scene, { config } );
   DenseReference ref = denseReference( *scene, config.faces, config.length );

   // No artificial leakage from the open boundary: row sums stay exactly 1.
   for( std::size_t i = 0;  i < 3;  ++i )
   {
      const DiffusionRow r = diffusion.row( i );
      double sum = 0.0;
      for( std::size_t j = 0;  j < r.probability.size();  ++j )
         sum += r.probability[j];
      TASK_CHECK( absRelOk( sum, 1.0, 2e-9 ) );
      TASK_CHECK( r.residual <= 1e-10 );
   }
   checkAgainstDense( diffusion, ref, 1e-10 );
   return 0;
}

static int op_zero_scale( void )
{
   // length == 0 collapses to F = I regardless of topology.
   std::ostringstream tris;
   appendTriangle( tris, 0,0,0,  2,0,0,  0,2,0, Vector3f(.5,.5,.5), Vector3f::ZERO() );
   appendTriangle( tris, 0,2,0,  2,0,0,  0,0,4, Vector3f(.5,.5,.5), Vector3f::ZERO() );

   std::unique_ptr<Scene> scene = makeScene( tris.str(), Vector3f(0,0,4) );
   DiffusionConfig config;
   config.faces = { 0, 1 };
   config.length = 0.0;
   config.albedo = Vector3f( .5, .5, .5 );
   config.rowCapacity = 2;

   SurfaceDiffusion diffusion( *scene, { config } );

   for( std::size_t i = 0;  i < 2;  ++i )
   {
      const DiffusionRow r = diffusion.row( i );
      TASK_CHECK( absRelOk( r.probability[i], 1.0, 1e-12 ) );
      TASK_CHECK( std::fabs( r.probability[1-i] ) < 1e-15 );
      TASK_CHECK( r.residual == 0.0 );
      const double area = scene->getTriangle(i).getArea();
      TASK_CHECK( absRelOk( diffusion.kernel(i,i), 1.0/area, 1e-12 ) );
      TASK_CHECK( std::fabs( diffusion.kernel(i,1-i) ) < 1e-15 );
   }
   // the graph still exists, but no off-diagonal transport is stored
   TASK_CHECK( diffusion.stats().adjacencies == 1u );
   return 0;
}

static int op_invalid_topology( void )
{
   // same-directed shared edge: both faces traverse (0,0,0)->(1,0,0)
   {
      std::ostringstream tris;
      appendTriangle( tris, 0,0,0, 1,0,0, 0,1,0, Vector3f(.5,.5,.5), Vector3f::ZERO() );
      appendTriangle( tris, 0,0,0, 1,0,0, 0,-1,0, Vector3f(.5,.5,.5), Vector3f::ZERO() );
      std::unique_ptr<Scene> scene = makeScene( tris.str(), Vector3f(0,0,5) );
      DiffusionConfig c; c.faces={0,1}; c.length=1; c.albedo=Vector3f(.5,.5,.5); c.rowCapacity=1;
      bool threw = false;
      try { SurfaceDiffusion d( *scene, { c } ); (void)d; }
      catch( const std::invalid_argument& ) { threw = true; }
      TASK_CHECK( threw );
   }

   // three faces sharing one edge
   {
      std::ostringstream tris;
      appendTriangle( tris, 0,0,0, 1,0,0, 0,1,0, Vector3f(.5,.5,.5), Vector3f::ZERO() );
      appendTriangle( tris, 0,0,0, 1,0,0, 0,-1,0, Vector3f(.5,.5,.5), Vector3f::ZERO() );
      appendTriangle( tris, 1,0,0, 0,0,0, 0,0,1, Vector3f(.5,.5,.5), Vector3f::ZERO() );
      std::unique_ptr<Scene> scene = makeScene( tris.str(), Vector3f(0,0,5) );
      DiffusionConfig c; c.faces={0,1,2}; c.length=1; c.albedo=Vector3f(.5,.5,.5); c.rowCapacity=1;
      bool threw = false;
      try { SurfaceDiffusion d( *scene, { c } ); (void)d; }
      catch( const std::invalid_argument& ) { threw = true; }
      TASK_CHECK( threw );
   }

   // duplicate face within a group
   {
      std::ostringstream tris;
      appendTriangle( tris, 0,0,0, 1,0,0, 0,1,0, Vector3f(.5,.5,.5), Vector3f::ZERO() );
      std::unique_ptr<Scene> scene = makeScene( tris.str(), Vector3f(0,0,5) );
      DiffusionConfig c; c.faces={0,0}; c.length=1; c.albedo=Vector3f(.5,.5,.5); c.rowCapacity=1;
      bool threw = false;
      try { SurfaceDiffusion d( *scene, { c } ); (void)d; }
      catch( const std::invalid_argument& ) { threw = true; }
      TASK_CHECK( threw );
   }

   // overlapping groups
   {
      std::ostringstream tris;
      appendTriangle( tris, 0,0,0, 1,0,0, 0,1,0, Vector3f(.5,.5,.5), Vector3f::ZERO() );
      std::unique_ptr<Scene> scene = makeScene( tris.str(), Vector3f(0,0,5) );
      DiffusionConfig a; a.faces={0}; a.length=1; a.albedo=Vector3f(.5,.5,.5); a.rowCapacity=1;
      DiffusionConfig b = a;
      bool threw = false;
      try { SurfaceDiffusion d( *scene, { a, b } ); (void)d; }
      catch( const std::invalid_argument& ) { threw = true; }
      TASK_CHECK( threw );
   }

   // out of range face
   {
      std::ostringstream tris;
      appendTriangle( tris, 0,0,0, 1,0,0, 0,1,0, Vector3f(.5,.5,.5), Vector3f::ZERO() );
      std::unique_ptr<Scene> scene = makeScene( tris.str(), Vector3f(0,0,5) );
      DiffusionConfig c; c.faces={7}; c.length=1; c.albedo=Vector3f(.5,.5,.5); c.rowCapacity=1;
      bool threw = false;
      try { SurfaceDiffusion d( *scene, { c } ); (void)d; }
      catch( const std::invalid_argument& ) { threw = true; }
      TASK_CHECK( threw );
   }

   // zero-area face
   {
      std::ostringstream tris;
      appendTriangle( tris, 0,0,0, 1,1,1, 2,2,2, Vector3f(.5,.5,.5), Vector3f::ZERO() );
      std::unique_ptr<Scene> scene = makeScene( tris.str(), Vector3f(0,0,5) );
      DiffusionConfig c; c.faces={0}; c.length=1; c.albedo=Vector3f(.5,.5,.5); c.rowCapacity=1;
      bool threw = false;
      try { SurfaceDiffusion d( *scene, { c } ); (void)d; }
      catch( const std::invalid_argument& ) { threw = true; }
      TASK_CHECK( threw );
   }

   // bad configuration values
   {
      std::ostringstream tris;
      appendTriangle( tris, 0,0,0, 1,0,0, 0,1,0, Vector3f(.5,.5,.5), Vector3f::ZERO() );
      std::unique_ptr<Scene> scene = makeScene( tris.str(), Vector3f(0,0,5) );
      DiffusionConfig c; c.faces={0}; c.length=-1; c.albedo=Vector3f(.5,.5,.5); c.rowCapacity=1;
      bool threw = false;
      try { SurfaceDiffusion d( *scene, { c } ); (void)d; }
      catch( const std::invalid_argument& ) { threw = true; }
      TASK_CHECK( threw );

      DiffusionConfig r; r.faces={0}; r.length=1; r.albedo=Vector3f(.5,.5,.5); r.rowCapacity=0;
      threw = false;
      try { SurfaceDiffusion d( *scene, { r } ); (void)d; }
      catch( const std::invalid_argument& ) { threw = true; }
      TASK_CHECK( threw );
   }
   return 0;
}

static int op_input_release( void )
{
   std::ostringstream tris;
   appendTriangle( tris, 0,0,0,  2,0,0,  0,2,0, Vector3f(.5,.5,.5), Vector3f::ZERO() );
   appendTriangle( tris, 0,2,0,  2,0,0,  0,0,4, Vector3f(.5,.5,.5), Vector3f::ZERO() );
   std::unique_ptr<Scene> scene = makeScene( tris.str(), Vector3f(0,0,4) );

   DenseReference expected;
   {
      std::vector<DiffusionConfig> configs( 1 );
      configs[0].faces = { 0, 1 };
      configs[0].length = 1.3;
      configs[0].albedo = Vector3f( .25, .5, .75 );
      configs[0].rowCapacity = 2;

      SurfaceDiffusion diffusion( *scene, configs );
      expected = denseReference( *scene, configs[0].faces, configs[0].length );

      // release the input containers before querying
      configs[0].faces.clear();
      configs[0].faces.shrink_to_fit();
      configs.clear();
      configs.shrink_to_fit();

      const DiffusionRow r = diffusion.row( 0 );
      TASK_CHECK( r.faces.size() == 2u );
      TASK_CHECK( r.faces[0] == 0u && r.faces[1] == 1u );
      TASK_CHECK( absRelOk( r.probability[0], expected.F[0], 2e-9 ) );
      TASK_CHECK( absRelOk( r.probability[1], expected.F[1], 2e-9 ) );
      const Vector3f albedo = diffusion.albedo( 1 );
      TASK_CHECK( absRelOk( albedo[0], .25, 1e-15 ) );
      TASK_CHECK( absRelOk( albedo[1], .50, 1e-15 ) );
      TASK_CHECK( absRelOk( albedo[2], .75, 1e-15 ) );
      TASK_CHECK( diffusion.stats().faces == 2u );
   }
   return 0;
}

static int op_sparse_scale_2048( void )
{
   // A genuinely connected 32x32 cell grid: 2048 triangles, one component.
   std::ostringstream tris;
   const int nx = 32, ny = 32;
   for( int j = 0;  j < ny;  ++j )
      for( int i = 0;  i < nx;  ++i )
      {
         appendTriangle( tris, i,j,0,  i+1,j,0,  i,j+1,0,
            Vector3f(.5,.5,.5), Vector3f::ZERO() );
         appendTriangle( tris, i+1,j,0,  i+1,j+1,0,  i,j+1,0,
            Vector3f(.5,.5,.5), Vector3f::ZERO() );
      }

   std::unique_ptr<Scene> scene = makeScene( tris.str(), Vector3f(0,0,16) );
   TASK_CHECK( scene->getTriangleCount() == 2048u );

   DiffusionConfig config;
   config.faces.reserve( 2048 );
   for( std::size_t i = 0;  i < 2048;  ++i ) config.faces.push_back( i );
   config.length = 1.0;
   config.albedo = Vector3f( .5, .5, .5 );
   config.rowCapacity = 3;

   SurfaceDiffusion diffusion( *scene, { config } );

   const DiffusionStats stats = diffusion.stats();
   TASK_CHECK( stats.faces == 2048u );
   // planar triangulated disk: V=1089, F=2048 -> E=3136; boundary=128, so
   // interior shared edges = 3008
   TASK_CHECK( stats.adjacencies == 3008u );
   // nnz of M + length^2 L: n diagonal + 2 per interior edge
   TASK_CHECK( stats.coefficients == 2048u + 2u * 3008u );
   TASK_CHECK( stats.coefficients < 2048u * 2048u / 100u );

   // real row-cache bound: query far more rows than rowCapacity
   for( std::size_t i = 0;  i < 64;  ++i )
   {
      const std::size_t e = (i * 37u) % 2048u;
      const DiffusionRow r = diffusion.row( e );
      double sum = 0.0;
      for( std::size_t j = 0;  j < r.probability.size();  ++j )
      {
         sum += r.probability[j];
         TASK_CHECK( r.probability[j] >= -1e-14 );
      }
      TASK_CHECK( absRelOk( sum, 1.0, 2e-9 ) );
      TASK_CHECK( r.residual <= 1e-10 );
      TASK_CHECK( diffusion.stats().cachedRows <= 3u );
   }

   // re-query after eviction stays correct (compare against a fresh solve)
   {
      const DiffusionRow first = diffusion.row( 17 );
      diffusion.row( 900 );
      diffusion.row( 1500 );
      diffusion.row( 2000 );
      const DiffusionRow again = diffusion.row( 17 );
      for( std::size_t j = 0;  j < first.probability.size();  ++j )
         TASK_CHECK( absRelOk( first.probability[j],
            again.probability[j], 1e-12 ) );
      TASK_CHECK( diffusion.stats().cachedRows <= 3u );
   }

   // reciprocity on sampled pairs of the large component
   for( std::size_t k = 0;  k < 12;  ++k )
   {
      const std::size_t i = (k * 149u + 3u) % 2048u;
      const std::size_t j = (k * 733u + 71u) % 2048u;
      const double ai = scene->getTriangle(i).getArea();
      const double aj = scene->getTriangle(j).getArea();
      (void)ai; (void)aj;
      // K symmetric on a genuinely connected large operator
      TASK_CHECK( absRelOk( diffusion.kernel(i,j),
         diffusion.kernel(j,i), 2e-9 ) );
   }

   // An independent small-group cross-check: a patch built with the same
   // triangle-generation code around cell (3,3), solved densely and checked
   // row-by-row against the sparse operator.
   {
      std::ostringstream patch;
      const std::vector<std::pair<int,int> > cells = {
         {3,3}, {4,3}, {3,4}, {4,4}, {5,4}, {4,5}, {2,3}, {3,2} };
      std::vector<std::size_t> localFaces;
      for( std::size_t c = 0;  c < cells.size();  ++c )
      {
         const int i = cells[c].first, j = cells[c].second;
         const std::size_t base = localFaces.size();
         appendTriangle( patch, i,j,0, i+1,j,0, i,j+1,0, Vector3f(.5,.5,.5), Vector3f::ZERO() );
         appendTriangle( patch, i+1,j,0, i+1,j+1,0, i,j+1,0, Vector3f(.5,.5,.5), Vector3f::ZERO() );
         localFaces.push_back( base );
         localFaces.push_back( base + 1 );
      }
      std::unique_ptr<Scene> patchScene = makeScene( patch.str(), Vector3f(0,0,8) );
      DiffusionConfig pc;
      pc.faces = localFaces; pc.length = config.length;
      pc.albedo = config.albedo; pc.rowCapacity = 4;
      SurfaceDiffusion patchDiffusion( *patchScene, { pc } );

      DenseReference ref = denseReference( *patchScene, localFaces, config.length );
      TASK_CHECK( checkAgainstDense( patchDiffusion, ref, 1e-10 ) == 0 );
   }

   TASK_CHECK( diffusion.stats().solves >= 64u );
   std::printf( "SCALE faces=2048 adjacencies=%zu coefficients=%zu "
      "cachedRows=%zu solves=%llu\n",
      stats.adjacencies, stats.coefficients,
      diffusion.stats().cachedRows,
      static_cast<unsigned long long>(diffusion.stats().solves) );
   return 0;
}

// ---------------------------------------------------------------------------
// SAMPLING group
// ---------------------------------------------------------------------------

static int sm_single_face_area_pdf( void )
{
   std::ostringstream tris;
   // right triangle with area 2
   appendTriangle( tris, 0,0,0,  2,0,0,  0,2,0, Vector3f(.5,.5,.5), Vector3f::ZERO() );
   std::unique_ptr<Scene> scene = makeScene( tris.str(), Vector3f(0,0,3) );

   DiffusionConfig c; c.faces={0}; c.length=1.0;
   c.albedo=Vector3f(.5,.5,.5); c.rowCapacity=1;
   SurfaceDiffusion diffusion( *scene, { c } );

   TASK_CHECK( absRelOk( diffusion.kernel(0,0), 0.5, 1e-12 ) );  // 1/area
   TASK_CHECK( absRelOk( diffusion.row(0).probability[0], 1.0, 1e-12 ) );

   const double area = scene->getTriangle(0).getArea();
   const Vector3f centroid = centerOf( scene->getTriangle(0) );

   Vector3f mean( 0,0,0 );
   const int n = 4096;
   for( int s = 0;  s < n;  ++s )
   {
      const double u = (s * 0.61803398875 + 0.11) -
         std::floor( s * 0.61803398875 + 0.11 );
      const double v = (s * 0.32471795724 + 0.37) -
         std::floor( s * 0.32471795724 + 0.37 );
      const DiffusionSample sample = diffusion.sample( 0, 0.43, u, v );
      TASK_CHECK( sample.face == 0u );
      TASK_CHECK( &diffusion.exitTriangle( sample.face ) == &scene->getTriangle(0) );
      TASK_CHECK( absRelOk( sample.areaPdf, 1.0/area, 1e-12 ) );
      TASK_CHECK( absRelOk( sample.kernel, sample.areaPdf, 1e-15 ) );

      // point must lie inside the triangle (barycentric non-negative)
      const Triangle& t = scene->getTriangle(0);
      const Vector3f e1( t.getVertex(1) - t.getVertex(0) );
      const Vector3f e2( t.getVertex(2) - t.getVertex(0) );
      const Vector3f rel( sample.position - t.getVertex(0) );
      const double d00 = e1.dot(e1), d01 = e1.dot(e2), d11 = e2.dot(e2);
      const double d20 = rel.dot(e1), d21 = rel.dot(e2);
      const double denom = d00*d11 - d01*d01;
      const double b1 = (d11*d20 - d01*d21)/denom;
      const double b2 = (d00*d21 - d01*d20)/denom;
      const double b0 = 1.0 - b1 - b2;
      TASK_CHECK( b0 >= -1e-12 && b1 >= -1e-12 && b2 >= -1e-12 );

      mean = mean + sample.position;
   }
   mean = mean / static_cast<double>(n);
   for( int c2 = 0;  c2 < 3;  ++c2 )
      TASK_CHECK( std::fabs( mean[c2] - centroid[c2] ) < 0.03 );
   return 0;
}

static int sm_frequency_matches_probability( void )
{
   std::ostringstream tris;
   appendTriangle( tris, 0,0,0,  2,0,0,  0,2,0, Vector3f(.5,.5,.5), Vector3f::ZERO() );
   appendTriangle( tris, 0,2,0,  2,0,0,  0,0,5, Vector3f(.5,.5,.5), Vector3f::ZERO() );
   std::unique_ptr<Scene> scene = makeScene( tris.str(), Vector3f(0,0,4) );

   DiffusionConfig c; c.faces={0,1}; c.length=2.0;
   c.albedo=Vector3f(.5,.5,.5); c.rowCapacity=2;
   SurfaceDiffusion diffusion( *scene, { c } );

   const DiffusionRow r = diffusion.row( 0 );
   TASK_CHECK( r.probability.size() == 2u );
   const double p0 = r.probability[0], p1 = r.probability[1];
   TASK_CHECK( p0 > 0.1 && p1 > 0.1 );  // genuinely two exits

   int count0 = 0;
   const int n = 200000;
   for( int s = 0;  s < n;  ++s )
   {
      const double select = (s + 0.5) / static_cast<double>(n);
      const DiffusionSample sample = diffusion.sample( 0, select, 0.3, 0.6 );
      if( sample.face == 0u ) ++count0;
      const double exitArea = diffusion.exitTriangle( sample.face ).getArea();
      // full area density: probability(j)/area(j)
      const double expectedPdf =
         (sample.face == 0u ? p0 : p1) / exitArea;
      TASK_CHECK( absRelOk( sample.areaPdf, expectedPdf, 1e-12 ) );
      TASK_CHECK( absRelOk( sample.kernel, sample.areaPdf, 1e-15 ) );
   }
   const double observed = static_cast<double>(count0) / n;
   TASK_CHECK( std::fabs( observed - p0 ) < 0.01 );
   std::printf( "SAMPLING_FREQ n=%d p0=%.6f observed=%.6f\n", n, p0, observed );
   return 0;
}

static int sm_bounded_response_cache( void )
{
   std::ostringstream tris;
   // four-face chain along the diagonal of a strip
   appendTriangle( tris, 0,0,0,  1,0,0,  0,1,0, Vector3f(.5,.5,.5), Vector3f::ZERO() );
   appendTriangle( tris, 1,0,0,  1,1,0,  0,1,0, Vector3f(.5,.5,.5), Vector3f::ZERO() );
   appendTriangle( tris, 1,1,0,  2,1,0,  1,2,0, Vector3f(.5,.5,.5), Vector3f::ZERO() );
   appendTriangle( tris, 2,1,0,  2,2,0,  1,2,0, Vector3f(.5,.5,.5), Vector3f::ZERO() );
   std::unique_ptr<Scene> scene = makeScene( tris.str(), Vector3f(0,0,5) );

   DiffusionConfig c; c.faces={0,1,2,3}; c.length=1.1;
   c.albedo=Vector3f(.5,.5,.5); c.rowCapacity=2;
   SurfaceDiffusion diffusion( *scene, { c } );

   // expected sparse nnz: 4 diagonal + 2 per interior edge (3 interior)
   const DiffusionStats initial = diffusion.stats();
   TASK_CHECK( initial.coefficients == 4u + 2u * initial.adjacencies );
   TASK_CHECK( initial.coefficients < 16u );  // definitely not dense n*n

   std::vector<std::vector<double> > first( 4 );
   for( std::size_t i = 0;  i < 4;  ++i ) first[i] = diffusion.row( i ).probability;
   TASK_CHECK( diffusion.stats().cachedRows <= 2u );
   TASK_CHECK( diffusion.stats().solves >= 4u );

   // evicted rows must be recomputed exactly (deterministic solve)
   TASK_CHECK( diffusion.stats().cachedRows <= 2u );
   for( std::size_t i = 0;  i < 4;  ++i )
   {
      const DiffusionRow again = diffusion.row( i );
      for( std::size_t j = 0;  j < 4;  ++j )
         TASK_CHECK( absRelOk( again.probability[j], first[i][j], 1e-12 ) );
      TASK_CHECK( diffusion.stats().cachedRows <= 2u );
   }

   // rowCapacity=1 stays bounded too
   DiffusionConfig one = c; one.rowCapacity = 1;
   SurfaceDiffusion tight( *scene, { one } );
   for( std::size_t i = 0;  i < 4;  ++i )
   {
      const DiffusionRow r = tight.row( i );
      double sum = 0.0;
      for( std::size_t j = 0;  j < r.probability.size();  ++j ) sum += r.probability[j];
      TASK_CHECK( absRelOk( sum, 1.0, 2e-9 ) );
      TASK_CHECK( tight.stats().cachedRows <= 1u );
   }
   std::printf( "CACHE capacity=2 maxObserved=%zu solves=%llu\n",
      diffusion.stats().cachedRows,
      static_cast<unsigned long long>(diffusion.stats().solves) );
   return 0;
}

static int sm_no_random_consumption( void )
{
   std::ostringstream tris;
   appendTriangle( tris, 0,0,0,  2,0,0,  0,2,0, Vector3f(.5,.5,.5), Vector3f::ZERO() );
   appendTriangle( tris, 0,2,0,  2,0,0,  0,0,4, Vector3f(.5,.5,.5), Vector3f::ZERO() );
   std::unique_ptr<Scene> scene = makeScene( tris.str(), Vector3f(0,0,4) );

   DiffusionConfig c; c.faces={0,1}; c.length=1.0;
   c.albedo=Vector3f(.5,.5,.5); c.rowCapacity=2;
   SurfaceDiffusion diffusion( *scene, { c } );

   Random random;
   Random snapshot( random );  // same internal state, copied before use

   diffusion.row( 0 );
   diffusion.sample( 1, 0.2, 0.3, 0.4 );
   diffusion.kernel( 0, 1 );
   diffusion.albedo( 0 );
   diffusion.stats();

   TASK_CHECK( random.getReal64() == snapshot.getReal64() );
   TASK_CHECK( random.getInt32u() == snapshot.getInt32u() );
   return 0;
}

static int sm_kernel_cross_group_zero( void )
{
   std::ostringstream tris;
   appendTriangle( tris, 0,0,0,  1,0,0,  0,1,0, Vector3f(.5,.5,.5), Vector3f::ZERO() );
   appendTriangle( tris, 3,0,0,  4,0,0,  3,1,0, Vector3f(.5,.5,.5), Vector3f::ZERO() );
   std::unique_ptr<Scene> scene = makeScene( tris.str(), Vector3f(0,0,6) );

   DiffusionConfig a; a.faces={0}; a.length=1; a.albedo=Vector3f(.5,.5,.5); a.rowCapacity=1;
   DiffusionConfig b; b.faces={1}; b.length=1; b.albedo=Vector3f(.5,.5,.5); b.rowCapacity=1;
   SurfaceDiffusion diffusion( *scene, { a, b } );

   TASK_CHECK( std::fabs( diffusion.kernel(0,1) ) < 1e-15 );
   TASK_CHECK( std::fabs( diffusion.kernel(1,0) ) < 1e-15 );
   TASK_CHECK( absRelOk( diffusion.kernel(0,0),
      1.0 / scene->getTriangle(0).getArea(), 1e-12 ) );
   TASK_CHECK( absRelOk( diffusion.kernel(1,1),
      1.0 / scene->getTriangle(1).getArea(), 1e-12 ) );
   return 0;
}


// ---------------------------------------------------------------------------
// TRANSPORT group
//
// Every case assembles a real Scene, a real SurfaceDiffusion and a real
// RayTracer (finite-depth overload); the camera case uses a real
// Camera::getFrame. The MiniLight Random is the only sampler. Numeric results
// are compared against independently computed area/direction integrals and
// reported with their sample counts.
// ---------------------------------------------------------------------------

// Append a triangle whose geometric normal (getNormal, right-hand rule over
// the vertex order) points along the requested axis sign. The reflectivity is
// always zero; only the diffusion albedo matters inside groups.
static void appendOriented( std::ostringstream& out,
   const Vector3f& a, const Vector3f& b, const Vector3f& c,
   const Vector3f& emitivity )
{
   out << '(' << a[0] << ' ' << a[1] << ' ' << a[2] << ") "
       << '(' << b[0] << ' ' << b[1] << ' ' << b[2] << ") "
       << '(' << c[0] << ' ' << c[1] << ' ' << c[2] << ") "
       << "(0 0 0) "
       << '(' << emitivity[0] << ' ' << emitivity[1] << ' ' << emitivity[2] << ") ";
}

// Like appendOriented but flips the vertex order when the geometric normal
// would disagree with 'wanted'.
static void appendFacing( std::ostringstream& out,
   const Vector3f& a, const Vector3f& b, const Vector3f& c,
   const Vector3f& wanted, const Vector3f& emitivity )
{
   const Vector3f raw( (b - a).cross( c - a ) );
   if( raw.dot( wanted ) >= 0.0 )
      appendOriented( out, a, b, c, emitivity );
   else
      appendOriented( out, a, c, b, emitivity );
}

static Vector3f averageRadianceFinite( const Scene& scene,
   const SurfaceDiffusion& diffusion, int maxDepth,
   const Vector3f& origin, const Vector3f& direction, int samples )
{
   Random random;
   RayTracer tracer( scene, diffusion, maxDepth );
   Vector3f sum;
   for( int i = 0;  i < samples;  ++i )
      sum = sum + tracer.getRadiance( origin, direction, random );
   return sum / static_cast<double>( samples );
}

// Exact direct diffuse radiance at a point y for a small rectangular emitter
// of radiance L, area Ae, at height ye, normal -y, integrated by uniform
// emitting-area sampling (Monte Carlo, independent of the tracer).
static Vector3f directFromQuad( const Vector3f& y, const Vector3f& surfaceNormal,
   double ye, double halfX, double halfZ, const Vector3f& radiance,
   int samples, Random& random, double emitterNormalY = -1.0 )
{
   Vector3f sum;
   for( int s = 0;  s < samples;  ++s )
   {
      const Vector3f e( (random.getReal64()*2.0-1.0)*halfX, ye,
         (random.getReal64()*2.0-1.0)*halfZ );
      const Vector3f toE( e - y );
      const double r2 = toE.dot( toE );
      if( r2 < 1e-9 ) continue;
      const double cosP = surfaceNormal.dot( toE ) / std::sqrt( r2 );
      // emitter->point direction is -toE; cosine against a (0,emitterNormalY,0)
      // emitter normal
      const double cosE = (-emitterNormalY) * toE[1] / std::sqrt( r2 );
      const double area = (2.0*halfX) * (2.0*halfZ);
      if( cosP > 0.0 && cosE > 0.0 )
      {
         sum = sum + radiance * (cosP * cosE * area / r2 / PI_);
      }
   }
   return sum / static_cast<double>( samples );
}

// ---------------------------------------------------------------------------
// remote illumination reaches a non-local exit face
// ---------------------------------------------------------------------------
static int tr_remote_face_lit( void )
{
   // Two coplanar tiles at y=0, both facing +y, sharing the diagonal edge
   // (0,0,0)-(1,0,1). Entry on tile 2; the emitter above is seen by both the
   // tile under the query point and the remote tile across the shared edge.
   // No face occludes the emitter, so an independent area/direction integral
   // is exact.
   std::ostringstream tris;
   appendFacing( tris, Vector3f(-1,2,-1), Vector3f(1,2,-1), Vector3f(1,2,1),
      Vector3f(0,-1,0), Vector3f(6,6,6) );
   appendFacing( tris, Vector3f(-1,2,-1), Vector3f(1,2,1), Vector3f(-1,2,1),
      Vector3f(0,-1,0), Vector3f(6,6,6) );
   // tile A: shares edge (0,0,0)-(1,0,1) with tile B, normal +y
   appendFacing( tris, Vector3f(0,0,0), Vector3f(0,0,1), Vector3f(1,0,0),
      Vector3f(0,1,0), Vector3f::ZERO() );
   // tile B: shares edge (1,0,0)-(0,0,1), opposite order, normal +y
   appendFacing( tris, Vector3f(1,0,0), Vector3f(0,0,1), Vector3f(1,0,1),
      Vector3f(0,1,0), Vector3f::ZERO() );

   std::unique_ptr<Scene> scene = makeScene( tris.str(), Vector3f(0,0,6) );
   TASK_CHECK( scene->getTriangle(2).getNormal().dot( Vector3f(0,1,0) ) > 0.9 );
   TASK_CHECK( scene->getTriangle(3).getNormal().dot( Vector3f(0,1,0) ) > 0.9 );

   DiffusionConfig group;
   group.faces = { 2, 3 };
   group.length = 1.0;
   group.albedo = Vector3f( .8, .8, .8 );
   group.rowCapacity = 2;
   SurfaceDiffusion diffusion( *scene, { group } );

   const DiffusionRow row2 = diffusion.row( 0 );
   TASK_CHECK( row2.probability.size() == 2u );
   // a real, non-trivial share must reach the remote tile
   TASK_CHECK( row2.probability[1] > 0.05 );

   const double k23 = diffusion.kernel( 0, 1 );
   const double k32 = diffusion.kernel( 1, 0 );
   TASK_CHECK( k23 > 0.0 );
   TASK_CHECK( absRelOk( k23, k32, 2e-9 ) );
   const double a2 = scene->getTriangle(2).getArea();
   const double a3 = scene->getTriangle(3).getArea();
   TASK_CHECK( absRelOk( k23 * a3 + diffusion.kernel(0,0) * a2, 1.0, 2e-9 ) );

   // Quantitative comparison for entry tile A.
   const int samples = 20000;
   Vector3f measured = averageRadianceFinite( *scene, diffusion, 1,
      Vector3f(0.5, 0.001, 0.5), Vector3f(0,-1,0), samples );

   Vector3f reference;
   {
      Random random;
      for( int s = 0;  s < samples;  ++s )
      {
         // exit tile selected by the published probability
         const std::size_t j =
            ( random.getReal64() < row2.probability[0] ) ? 0u : 1u;
         const Triangle& exitT = scene->getTriangle( group.faces[j] );
         // area-uniform exit point
         const double sq = std::sqrt( random.getReal64() );
         const double a = 1.0 - sq, b = (1.0 - random.getReal64()) * sq;
         const Vector3f y = exitT.getVertex(0) * a + exitT.getVertex(1) * b +
            (exitT.getVertex(2) * (1.0 - a - b));
         reference = reference + directFromQuad( y, Vector3f(0,1,0),
            2.0, 1.0, 1.0, Vector3f(6,6,6), 200, random );
      }
      reference = reference * ( group.albedo[0] / samples );
   }

   TASK_CHECK( measured[0] > 0.0 );
   std::printf( "TRANSPORT remote_face_lit k23=%.6f k32=%.6f "
      "measured=%.6f reference=%.6f samples=%d\n",
      k23, k32, measured[0], reference[0], samples );
   TASK_CHECK( absRelOk( measured[0], reference[0], 0.10 ) );

   // the remote tile's share of the kernel mass is substantial
   TASK_CHECK( row2.probability[1] * k23 * a3 > 0.05 );
   return 0;
}

// ---------------------------------------------------------------------------
// exit occlusion
// ---------------------------------------------------------------------------
static int tr_exit_occlusion( void )
{
   std::ostringstream openTris;
   appendFacing( openTris, Vector3f(-1,3,-1), Vector3f(1,3,-1), Vector3f(1,3,1),
      Vector3f(0,-1,0), Vector3f(8,8,8) );
   appendFacing( openTris, Vector3f(-1,3,-1), Vector3f(1,3,1), Vector3f(-1,3,1),
      Vector3f(0,-1,0), Vector3f(8,8,8) );
   appendFacing( openTris, Vector3f(0,0,0), Vector3f(1,0,0), Vector3f(0,0,1),
      Vector3f(0,1,0), Vector3f::ZERO() );
   std::unique_ptr<Scene> open = makeScene( openTris.str(), Vector3f(0,0,4) );

   std::ostringstream blockedTris;
   appendFacing( blockedTris, Vector3f(-1,3,-1), Vector3f(1,3,-1), Vector3f(1,3,1),
      Vector3f(0,-1,0), Vector3f(8,8,8) );
   appendFacing( blockedTris, Vector3f(-1,3,-1), Vector3f(1,3,1), Vector3f(-1,3,1),
      Vector3f(0,-1,0), Vector3f(8,8,8) );
   appendFacing( blockedTris, Vector3f(0,0,0), Vector3f(1,0,0), Vector3f(0,0,1),
      Vector3f(0,1,0), Vector3f::ZERO() );
   // opaque blocker at y=1.5 between panel and emitter
   appendFacing( blockedTris, Vector3f(-2,1.5,-2), Vector3f(2,1.5,-2),
      Vector3f(2,1.5,2), Vector3f(0,1,0), Vector3f::ZERO() );
   appendFacing( blockedTris, Vector3f(-2,1.5,-2), Vector3f(2,1.5,2),
      Vector3f(-2,1.5,2), Vector3f(0,1,0), Vector3f::ZERO() );
   std::unique_ptr<Scene> blocked = makeScene( blockedTris.str(), Vector3f(0,0,4) );

   DiffusionConfig group;
   group.faces = { 2 };
   group.length = 0.0;
   group.albedo = Vector3f( .7, .7, .7 );
   group.rowCapacity = 1;
   SurfaceDiffusion dOpen( *open, { group } );
   SurfaceDiffusion dBlocked( *blocked, { group } );

   const int samples = 8000;
   Vector3f openRad = averageRadianceFinite( *open, dOpen, 1,
      Vector3f(0.5, 1.0, 0.5), Vector3f(0,-1,0), samples );
   Vector3f blockRad = averageRadianceFinite( *blocked, dBlocked, 1,
      Vector3f(0.5, 1.0, 0.5), Vector3f(0,-1,0), samples );

   // independent reference: exact diffuse form factor of the emitter quad
   Vector3f reference;
   {
      Random random;
      reference = directFromQuad( Vector3f(0.5,0.0,0.5), Vector3f(0,1,0),
         3.0, 1.0, 1.0, Vector3f(8,8,8), 20000, random ) * 0.7;
   }
   TASK_CHECK( openRad[0] > 0.0 );
   std::printf( "TRANSPORT exit_occlusion open=%.6f reference=%.6f "
      "blocked=%.9f samples=%d\n", openRad[0], reference[0], blockRad[0],
      samples );
   TASK_CHECK( absRelOk( openRad[0], reference[0], 0.05 ) );
   TASK_CHECK( blockRad[0] < openRad[0] * 1e-6 );
   return 0;
}

// ---------------------------------------------------------------------------
// both topological sides
// ---------------------------------------------------------------------------
static int tr_two_sides( void )
{
   // One diffusion panel; a strong emitter above and a weak one below. The
   // front (normal +y) access sees the upper emitter, the back access the
   // lower one.
   std::ostringstream tris;
   appendFacing( tris, Vector3f(-1,4,-1), Vector3f(1,4,-1), Vector3f(1,4,1),
      Vector3f(0,-1,0), Vector3f(7,7,7) );
   appendFacing( tris, Vector3f(-1,4,-1), Vector3f(1,4,1), Vector3f(-1,4,1),
      Vector3f(0,-1,0), Vector3f(7,7,7) );
   appendFacing( tris, Vector3f(0,1,0), Vector3f(2,1,0), Vector3f(0,1,2),
      Vector3f(0,1,0), Vector3f::ZERO() );
   appendFacing( tris, Vector3f(-1,-2,-1), Vector3f(1,-2,1), Vector3f(-1,-2,1),
      Vector3f(0,1,0), Vector3f(2,2,2) );
   appendFacing( tris, Vector3f(-1,-2,-1), Vector3f(1,-2,-1), Vector3f(1,-2,1),
      Vector3f(0,1,0), Vector3f(2,2,2) );

   std::unique_ptr<Scene> scene = makeScene( tris.str(), Vector3f(1,3,1) );
   DiffusionConfig group;
   group.faces = { 2 };
   group.length = 0.0;
   group.albedo = Vector3f( .6, .6, .6 );
   group.rowCapacity = 1;
   SurfaceDiffusion diffusion( *scene, { group } );

   const int samples = 8000;
   Vector3f up = averageRadianceFinite( *scene, diffusion, 1,
      Vector3f(1.0, 1.02, 0.6), Vector3f(0,-1,0), samples );
   Vector3f down = averageRadianceFinite( *scene, diffusion, 1,
      Vector3f(1.0, 0.98, 0.6), Vector3f(0,1,0), samples );

   Vector3f refUp, refDown;
   {
      Random random;
      refUp = directFromQuad( Vector3f(1,1,0.6), Vector3f(0,1,0),
         4.0, 1.0, 1.0, Vector3f(7,7,7), 12000, random ) * 0.6;
      refDown = directFromQuad( Vector3f(1,1,0.6), Vector3f(0,-1,0),
         -2.0, 1.0, 1.0, Vector3f(2,2,2), 12000, random, 1.0 ) * 0.6;
   }

   TASK_CHECK( up[0] > 0.0 );
   TASK_CHECK( down[0] > 0.0 );
   TASK_CHECK( absRelOk( up[0], refUp[0], 0.10 ) );
   TASK_CHECK( absRelOk( down[0], refDown[0], 0.10 ) );
   TASK_CHECK( up[0] > down[0] );

   std::printf( "TRANSPORT two_sides front=%.6f ref=%.6f back=%.6f ref=%.6f "
      "samples=%d\n", up[0], refUp[0], down[0], refDown[0], samples );
   return 0;
}

// ---------------------------------------------------------------------------
// two material events
// ---------------------------------------------------------------------------
static int tr_two_material_events( void )
{
   // A concave L: floor at y=0 (normal +y) and wall at x=1 (normal -x), sharing
   // edge (1,0,0)-(1,0,1) in opposite directions. An emitter above faces down.
   // Depth 1 = one event then direct light. Depth 2 lets the exit continuation
   // hit the other group face (the wall is inside the floor exit's upward
   // cosine hemisphere), creating a genuine second material event, so depth 2
   // must be strictly brighter.
   std::ostringstream tris;
   appendFacing( tris, Vector3f(-1,3,-1), Vector3f(1,3,-1), Vector3f(1,3,1),
      Vector3f(0,-1,0), Vector3f(9,9,9) );
   appendFacing( tris, Vector3f(-1,3,-1), Vector3f(1,3,1), Vector3f(-1,3,1),
      Vector3f(0,-1,0), Vector3f(9,9,9) );
   // floor (0,0,0),(1,0,1),(1,0,0): normal +y; edge (1,0,1)->(1,0,0)
   appendOriented( tris, Vector3f(0,0,0), Vector3f(1,0,1), Vector3f(1,0,0),
      Vector3f::ZERO() );
   // wall (1,0,0),(1,0,1),(1,1,1): normal -x; edge (1,0,0)->(1,0,1)
   appendOriented( tris, Vector3f(1,0,0), Vector3f(1,0,1), Vector3f(1,1,1),
      Vector3f::ZERO() );

   std::unique_ptr<Scene> scene = makeScene( tris.str(), Vector3f(0,0,4) );
   TASK_CHECK( scene->getTriangle(2).getNormal().dot( Vector3f(0,1,0) ) > 0.9 );
   TASK_CHECK( scene->getTriangle(3).getNormal().dot( Vector3f(-1,0,0) ) > 0.9 );

   DiffusionConfig group;
   group.faces = { 2, 3 };
   group.length = 1.0;
   group.albedo = Vector3f( .7, .7, .7 );
   group.rowCapacity = 2;
   SurfaceDiffusion diffusion( *scene, { group } );
   TASK_CHECK( diffusion.kernel(0,1) > 0.0 );

   const Vector3f origin(0.7, 1.0, 0.2);
   const Vector3f down(0,-1,0);
   const int samples = 12000;
   Vector3f depth0 = averageRadianceFinite( *scene, diffusion, 0, origin, down, 2000 );
   Vector3f depth1 = averageRadianceFinite( *scene, diffusion, 1, origin, down, samples );
   Vector3f depth2 = averageRadianceFinite( *scene, diffusion, 2, origin, down, samples );

   TASK_CHECK( depth0[0] == 0.0 );
   TASK_CHECK( depth1[0] > 0.0 );
   std::printf( "TRANSPORT two_events d0=%.6f d1=%.6f d2=%.6f samples=%d\n",
      depth0[0], depth1[0], depth2[0], samples );
   TASK_CHECK( depth2[0] > depth1[0] );

   // depth-1 reference: one event then direct light at the exit
   const DiffusionRow row = diffusion.row( 0 );
   Vector3f reference;
   {
      Random random;
      for( int s = 0;  s < samples;  ++s )
      {
         const std::size_t j =
            ( random.getReal64() < row.probability[0] ) ? 0u : 1u;
         const Triangle& exitT = scene->getTriangle( group.faces[j] );
         const double sq = std::sqrt( random.getReal64() );
         const double a = 1.0 - sq, b = (1.0 - random.getReal64()) * sq;
         const Vector3f y = exitT.getVertex(0) * a + exitT.getVertex(1) * b +
            (exitT.getVertex(2) * (1.0 - a - b));
         reference = reference + directFromQuad( y, exitT.getNormal(),
            3.0, 1.0, 1.0, Vector3f(9,9,9), 200, random );
      }
      reference = reference * ( group.albedo[0] / samples );
   }
   TASK_CHECK( absRelOk( depth1[0], reference[0], 0.10 ) );

   std::printf( "TRANSPORT two_events d1=%.6f ref1=%.6f\n", depth1[0], reference[0] );
   return 0;
}

// ---------------------------------------------------------------------------
// emission attribution
// ---------------------------------------------------------------------------
static int tr_emission_attribution( void )
{
   // Group face 0 is itself an emitter: first hit keeps its full emission.
   std::ostringstream tris;
   appendFacing( tris, Vector3f(0,0,0), Vector3f(1,0,0), Vector3f(0,0,1),
      Vector3f(0,1,0), Vector3f(3,3,3) );
   std::unique_ptr<Scene> scene = makeScene( tris.str(), Vector3f(0,0,2) );

   DiffusionConfig group;
   group.faces = { 0 };
   group.length = 0.0;
   group.albedo = Vector3f( .5, .5, .5 );
   group.rowCapacity = 1;
   SurfaceDiffusion diffusion( *scene, { group } );

   Random random;
   RayTracer tracer( *scene, diffusion, 0 );
   const Vector3f value = tracer.getRadiance( Vector3f(0.2, 0.0, 0.2),
      Vector3f(0,-1,0), random );
   TASK_CHECK( absRelOk( value[0], 3.0, 1e-12 ) );

   // Sky background never suppressed.
   {
      std::ostringstream emptyTris;
      std::unique_ptr<Scene> skyScene = makeScene( emptyTris.str(),
         Vector3f(0,0,0), Vector3f(5,6,7), Vector3f::ZERO() );
      std::vector<DiffusionConfig> none;
      SurfaceDiffusion emptyDiffusion( *skyScene, none );
      RayTracer skyTracer( *skyScene, emptyDiffusion, 0 );
      Random skyRandom;
      const Vector3f sky = skyTracer.getRadiance( Vector3f(0,0,0),
         Vector3f(0,1,0), skyRandom );
      TASK_CHECK( absRelOk( sky[0], 5.0, 1e-12 ) );
      TASK_CHECK( absRelOk( sky[1], 6.0, 1e-12 ) );
      TASK_CHECK( absRelOk( sky[2], 7.0, 1e-12 ) );
   }

   // Adjacent non-emitting exit must not manufacture local emission: entering
   // A non-emitting exit must not manufacture emission: two coplanar tiles
   // under an external emitter. Enter on the non-emitting tile; the response
   // equals the diffuse direct light there (bounded by albedo*emission) and
   // contains no local emitter term.
   {
      std::ostringstream twoTris;
      appendFacing( twoTris, Vector3f(-1,2,-1), Vector3f(1,2,-1), Vector3f(1,2,1),
         Vector3f(0,-1,0), Vector3f(3,3,3) );
      appendFacing( twoTris, Vector3f(-1,2,-1), Vector3f(1,2,1), Vector3f(-1,2,1),
         Vector3f(0,-1,0), Vector3f(3,3,3) );
      // tile A (emitter-free), +y normal (same windings as remote_face_lit)
      appendFacing( twoTris, Vector3f(0,0,0), Vector3f(0,0,1), Vector3f(1,0,0),
         Vector3f(0,1,0), Vector3f::ZERO() );
      appendFacing( twoTris, Vector3f(1,0,0), Vector3f(0,0,1), Vector3f(1,0,1),
         Vector3f(0,1,0), Vector3f::ZERO() );
      std::unique_ptr<Scene> two = makeScene( twoTris.str(), Vector3f(0,0,2) );
      TASK_CHECK( two->getTriangle(2).getNormal().dot( Vector3f(0,1,0) ) > 0.9 );
      TASK_CHECK( two->getTriangle(3).getNormal().dot( Vector3f(0,1,0) ) > 0.9 );

      DiffusionConfig twoGroup;
      twoGroup.faces = { 2, 3 }; twoGroup.length = 1.0;
      twoGroup.albedo = Vector3f( .5, .5, .5 ); twoGroup.rowCapacity = 2;
      SurfaceDiffusion twoDiffusion( *two, { twoGroup } );

      const int samples = 8000;
      // enter on tile A (entry 0), which is not the emitter
      const Vector3f onNonEmitter = averageRadianceFinite( *two, twoDiffusion,
         1, Vector3f(0.3, 0.001, 0.2), Vector3f(0,-1,0), samples );      TASK_CHECK( onNonEmitter[0] > 0.0 );
      TASK_CHECK( onNonEmitter[0] <= 3.0 * 0.5 + 1e-9 );

      // independent reference: one event then direct light, matching albedo
      Vector3f ref;
      {
         Random random;
         const DiffusionRow row = twoDiffusion.row( 0 );
         for( int s = 0;  s < samples;  ++s )
         {
            const std::size_t j =
               ( random.getReal64() < row.probability[0] ) ? 0u : 1u;
            const Triangle& exitT = two->getTriangle( twoGroup.faces[j] );
            const double sq = std::sqrt( random.getReal64() );
            const double a = 1.0 - sq, b = (1.0 - random.getReal64()) * sq;
            const Vector3f y = exitT.getVertex(0) * a + exitT.getVertex(1) * b +
               (exitT.getVertex(2) * (1.0 - a - b));
            ref = ref + directFromQuad( y, Vector3f(0,1,0), 2.0, 1.0, 1.0,
               Vector3f(3,3,3), 200, random );
         }
         ref = ref * ( twoGroup.albedo[0] / samples );
      }
      TASK_CHECK( absRelOk( onNonEmitter[0], ref[0], 0.10 ) );

      std::printf( "TRANSPORT attribution single=%.6f nonEmitterEntry=%.6f "
         "ref=%.6f samples=%d\n", value[0], onNonEmitter[0], ref[0], samples );
   }
   return 0;
}

// ---------------------------------------------------------------------------
// empty / off modes and guards
// ---------------------------------------------------------------------------
static int tr_empty_and_off_modes( void )
{
   std::ostringstream tris;
   appendFacing( tris, Vector3f(0,0,0), Vector3f(1,0,0), Vector3f(0,0,1),
      Vector3f(0,1,0), Vector3f::ZERO() );
   std::unique_ptr<Scene> scene = makeScene( tris.str(), Vector3f(0,0,2),
      Vector3f(1,1,1), Vector3f::ZERO() );

   std::vector<DiffusionConfig> none;
   SurfaceDiffusion empty( *scene, none );
   TASK_CHECK( !empty.contains( &scene->getTriangle(0) ) );

   Random random;
   RayTracer tracer( *scene, empty, 0 );
   const Vector3f hitFirst = tracer.getRadiance( Vector3f(0.2,0,0.2),
      Vector3f(0,-1,0), random );
   TASK_CHECK( hitFirst[0] == 0.0 );

   RayTracer off( *scene, empty, 0 );
   Random r2;
   const Vector3f sky = off.getRadiance( Vector3f(5,5,5), Vector3f(0,1,0), r2 );
   TASK_CHECK( absRelOk( sky[0], 1.0, 1e-12 ) );

   {
      bool threw = false;
      try { RayTracer bad( *scene, empty, 13 ); (void)bad; }
      catch( const std::invalid_argument& ) { threw = true; }
      TASK_CHECK( threw );
      threw = false;
      try { RayTracer bad( *scene, empty, -1 ); (void)bad; }
      catch( const std::invalid_argument& ) { threw = true; }
      TASK_CHECK( threw );
   }

   {
      std::ostringstream otherTris;
      appendFacing( otherTris, Vector3f(0,0,0), Vector3f(2,0,0), Vector3f(0,0,2),
         Vector3f(0,1,0), Vector3f::ZERO() );
      std::unique_ptr<Scene> other = makeScene( otherTris.str(), Vector3f(0,0,3) );
      SurfaceDiffusion wrong( *other, none );

      bool threw = false;
      try { RayTracer bad( *scene, wrong, 2 ); (void)bad; }
      catch( const std::invalid_argument& ) { threw = true; }
      TASK_CHECK( threw );

      threw = false;
      std::istringstream camIn("(0 0 2) (0 0 -1) 60");
      std::istringstream im("2 2");
      Camera camera( camIn );
      Image image( im );
      Random rr;
      try { camera.getFrame( *scene, rr, image, wrong, 2 ); }
      catch( const std::invalid_argument& ) { threw = true; }
      TASK_CHECK( threw );
   }

   {
      bool threw = false;
      try { empty.row( 0 ); }
      catch( const std::invalid_argument& ) { threw = true; }
      TASK_CHECK( threw );
      threw = false;
      try { empty.kernel( 0, 0 ); }
      catch( const std::invalid_argument& ) { threw = true; }
      TASK_CHECK( threw );
   }
   return 0;
}

// ---------------------------------------------------------------------------
// Camera::getFrame through the real diffusion overload
// ---------------------------------------------------------------------------
static int tr_camera_frame( void )
{
   std::ostringstream tris;
   appendFacing( tris, Vector3f(-1,3,-1), Vector3f(1,3,-1), Vector3f(1,3,1),
      Vector3f(0,-1,0), Vector3f(4,4,4) );
   appendFacing( tris, Vector3f(-1,3,-1), Vector3f(1,3,1), Vector3f(-1,3,1),
      Vector3f(0,-1,0), Vector3f(4,4,4) );
   // large floor tile so the narrow camera cone stays entirely on it
   appendFacing( tris, Vector3f(-2,0,-2), Vector3f(4,0,-2), Vector3f(-2,0,4),
      Vector3f(0,1,0), Vector3f::ZERO() );
   std::unique_ptr<Scene> scene = makeScene( tris.str(), Vector3f(0,0,4) );

   DiffusionConfig group;
   group.faces = { 2 }; group.length = 0.0;
   group.albedo = Vector3f( .6, .6, .6 ); group.rowCapacity = 1;
   SurfaceDiffusion diffusion( *scene, { group } );

   std::istringstream camIn( "(0.5 2 0.5) (0 -1 0) 10" );
   std::istringstream imIn( "1 1" );
   Camera camera( camIn );
   Image image( imIn );

   const int iterations = 4096;
   Random random;
   for( int it = 0;  it < iterations;  ++it )
      camera.getFrame( *scene, random, image, diffusion, 1 );

   const Vector3f pixel = image.getLinearPixel( 0, 0, iterations );
   TASK_CHECK( pixel[0] >= 0.0 );
   TASK_CHECK( std::isfinite( pixel[0] ) );

   const Vector3f eye( 0.5, 2.0, 0.5 );
   const Vector3f traceRad = averageRadianceFinite( *scene, diffusion, 1,
      eye, Vector3f(0,-1,0), iterations );

   std::printf( "TRANSPORT camera_pixel=%.6f tracer=%.6f iterations=%d\n",
      pixel[0], traceRad[0], iterations );
   TASK_CHECK( absRelOk( pixel[0], traceRad[0], 0.08 ) );
   return 0;
}

// ---------------------------------------------------------------------------
// registry
// ---------------------------------------------------------------------------

const struct task_case task_cases[] = {
   {"operator", "two_face_different_area",  op_two_face_different_area},
   {"operator", "folded_shared_edge",        op_folded_shared_edge},
   {"operator", "disconnected_near",         op_disconnected_near_neighbours},
   {"operator", "boundary_zero_flux",        op_boundary_zero_flux},
   {"operator", "zero_scale",                op_zero_scale},
   {"operator", "invalid_topology",          op_invalid_topology},
   {"operator", "input_release",             op_input_release},
   {"operator", "sparse_scale_2048",         op_sparse_scale_2048},
   {"sampling", "single_face_area_pdf",      sm_single_face_area_pdf},
   {"sampling", "frequency_probability",     sm_frequency_matches_probability},
   {"sampling", "bounded_response_cache",    sm_bounded_response_cache},
   {"sampling", "no_random_consumption",     sm_no_random_consumption},
   {"sampling", "kernel_cross_group_zero",   sm_kernel_cross_group_zero},
   {"transport", "remote_face_lit",          tr_remote_face_lit},
   {"transport", "exit_occlusion",           tr_exit_occlusion},
   {"transport", "two_sides",                tr_two_sides},
   {"transport", "two_material_events",      tr_two_material_events},
   {"transport", "emission_attribution",     tr_emission_attribution},
   {"transport", "empty_and_off_modes",      tr_empty_and_off_modes},
   {"transport", "camera_frame",             tr_camera_frame},
};

const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
