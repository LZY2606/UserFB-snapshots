/*------------------------------------------------------------------------------

   MiniLight C++ : minimal global illumination renderer
   Non-local surface diffusion operator : sparse operator and response rows

   http://www.hxa.name/minilight

------------------------------------------------------------------------------*/


#include <algorithm>
#include <cmath>
#include <cstddef>
#include <map>
#include <stdexcept>
#include <utility>

#include "Scene.hpp"
#include "Triangle.hpp"

#include "DiffusionOperator.hpp"


using namespace hxa7241_minilight;




/// constants ------------------------------------------------------------------

namespace
{
   // vertex identity: exact coordinates, with -0.0 equal to +0.0 (ordinary
   // IEEE comparison already gives that).
   struct VertexKey
   {
      real64 v[3];

      bool operator<( const VertexKey& other ) const
      {
         for( int i = 0;  i < 3;  ++i )
         {
            if( v[i] < other.v[i] ) return true;
            if( other.v[i] < v[i] ) return false;
         }
         return false;
      }
   };

   struct EdgeUsage
   {
      std::size_t plus;
      std::size_t minus;
      std::size_t facePlus;
      std::size_t faceMinus;

      EdgeUsage() : plus(0), minus(0), facePlus(0), faceMinus(0) {}
   };

   struct UndirectedEdge
   {
      VertexKey a;
      VertexKey b;   // a < b canonically
      real64    length;

      bool operator<( const UndirectedEdge& other ) const
      {
         if( a < other.a ) return true;
         if( other.a < a ) return false;
         return b < other.b;
      }
   };

   bool finiteVector( const Vector3f& p )
   {
      return std::isfinite( p[0] ) && std::isfinite( p[1] ) &&
         std::isfinite( p[2] );
   }

   Vector3f triangleCenter( const Triangle& triangle )
   {
      return (triangle.getVertex(0) + triangle.getVertex(1) +
         triangle.getVertex(2)) / 3.0;
   }
}




/// standard object services ---------------------------------------------------

DiffusionOperator::DiffusionOperator()
 : length2_m( 0.0 )
 , adjacencyCount_m( 0u )
 , coefficientCount_m( 0u )
 , rowCapacity_m( 1u )
 , preconditionerOk_m( false )
 , solveCount_m( 0u )
{
}


DiffusionOperator::DiffusionOperator
(
   const Scene&                    scene,
   const std::vector<std::size_t>& faces,
   const real64                    length,
   const std::size_t               rowCapacity
)
 : length2_m( length * length )
 , adjacencyCount_m( 0u )
 , coefficientCount_m( 0u )
 , rowCapacity_m( rowCapacity )
 , preconditionerOk_m( false )
 , solveCount_m( 0u )
{
   if( !(rowCapacity >= 1u) )
   {
      throw std::invalid_argument( "DiffusionOperator rowCapacity" );
   }
   if( !(std::isfinite( length ) && length >= 0.0) )
   {
      throw std::invalid_argument( "DiffusionOperator length" );
   }

   buildTopology( scene, faces );
   buildPreconditioner();
}


DiffusionOperator::~DiffusionOperator()
{
}


DiffusionOperator::DiffusionOperator
(
   DiffusionOperator&& other
) noexcept
 : faces_m      ( std::move(other.faces_m) )
 , areas_m      ( std::move(other.areas_m) )
 , centers_m    ( std::move(other.centers_m) )
 , adj_m        ( std::move(other.adj_m) )
 , diag_m       ( std::move(other.diag_m) )
 , componentOf_m( std::move(other.componentOf_m) )
 , components_m ( std::move(other.components_m) )
 , length2_m    ( other.length2_m )
 , adjacencyCount_m( other.adjacencyCount_m )
 , coefficientCount_m( other.coefficientCount_m )
 , rowCapacity_m( other.rowCapacity_m )
 , factor_m     ( std::move(other.factor_m) )
 , diagFactor_m ( std::move(other.diagFactor_m) )
 , preconditionerOk_m( other.preconditionerOk_m )
 , cache_m      ( std::move(other.cache_m) )
 , cacheOrder_m ( std::move(other.cacheOrder_m) )
 , solveCount_m ( other.solveCount_m )
{
   other.length2_m = 0.0;
}


DiffusionOperator& DiffusionOperator::operator=
(
   DiffusionOperator&& other
) noexcept
{
   if( this != &other )
   {
      faces_m       = std::move(other.faces_m);
      areas_m       = std::move(other.areas_m);
      centers_m     = std::move(other.centers_m);
      adj_m         = std::move(other.adj_m);
      diag_m        = std::move(other.diag_m);
      componentOf_m = std::move(other.componentOf_m);
      components_m  = std::move(other.components_m);
      length2_m     = other.length2_m;
      adjacencyCount_m = other.adjacencyCount_m;
      coefficientCount_m = other.coefficientCount_m;
      rowCapacity_m = other.rowCapacity_m;
      factor_m      = std::move(other.factor_m);
      diagFactor_m  = std::move(other.diagFactor_m);
      preconditionerOk_m = other.preconditionerOk_m;
      cache_m       = std::move(other.cache_m);
      cacheOrder_m  = std::move(other.cacheOrder_m);
      solveCount_m  = other.solveCount_m;

      other.length2_m = 0.0;
   }

   return *this;
}




/// queries --------------------------------------------------------------------

std::size_t DiffusionOperator::getFaceCount() const
{
   return faces_m.size();
}


std::size_t DiffusionOperator::getAdjacencyCount() const
{
   return adjacencyCount_m;
}


std::size_t DiffusionOperator::getCoefficientCount() const
{
   return coefficientCount_m;
}


std::size_t DiffusionOperator::getRowCapacity() const
{
   return rowCapacity_m;
}


std::size_t DiffusionOperator::getCachedRowCount() const
{
   return cache_m.size();
}


std::size_t DiffusionOperator::getSolveCount() const
{
   return solveCount_m;
}


std::size_t DiffusionOperator::getOriginalFace
(
   const std::size_t local
) const
{
   return faces_m[ local ];
}


real64 DiffusionOperator::getArea
(
   const std::size_t local
) const
{
   return areas_m[ local ];
}


const Vector3f& DiffusionOperator::getCenter
(
   const std::size_t local
) const
{
   return centers_m[ local ];
}


const std::vector<double>& DiffusionOperator::getResponseRow
(
   const std::size_t local,
   real64&           residual_o
) const
{
   // cache hit: refresh LRU and return stored data
   {
      std::map<std::size_t,CachedRow>::iterator found = cache_m.find( local );
      if( found != cache_m.end() )
      {
         cacheOrder_m.remove( local );
         cacheOrder_m.push_front( local );
         residual_o = found->second.residual;
         return found->second.probability;
      }
   }

   std::vector<double> row;
   real64 residual = 0.0;
   solveRow( local, row, residual );

   ++solveCount_m;

   // insert and evict if over capacity
   CachedRow cached;
   cached.probability = row;
   cached.residual    = residual;
   cache_m[ local ]   = cached;
   cacheOrder_m.push_front( local );

   while( cache_m.size() > rowCapacity_m )
   {
      const std::size_t victim = cacheOrder_m.back();
      cacheOrder_m.pop_back();
      cache_m.erase( victim );
   }

   residual_o = residual;
   return cache_m[ local ].probability;
}




/// implementation -------------------------------------------------------------

void DiffusionOperator::buildTopology
(
   const Scene&                    scene,
   const std::vector<std::size_t>& inputFaces
)
{
   // ------------------------------------------------------------------
   // copy, validate and order the group's faces
   // ------------------------------------------------------------------
   if( inputFaces.size() > scene.getTriangleCount() )
   {
      throw std::invalid_argument( "DiffusionOperator too many faces" );
   }

   faces_m = inputFaces;
   std::sort( faces_m.begin(), faces_m.end() );

   for( std::size_t i = 0;  i < faces_m.size();  ++i )
   {
      if( faces_m[i] >= scene.getTriangleCount() )
      {
         throw std::invalid_argument( "DiffusionOperator face index" );
      }
      if( i && (faces_m[i] == faces_m[i-1]) )
      {
         throw std::invalid_argument( "DiffusionOperator duplicate face" );
      }
   }

   areas_m.resize( faces_m.size() );
   centers_m.resize( faces_m.size() );
   for( std::size_t i = 0;  i < faces_m.size();  ++i )
   {
      const Triangle& triangle = scene.getTriangle( faces_m[i] );

      for( int v = 0;  v < 3;  ++v )
      {
         if( !finiteVector( triangle.getVertex( static_cast<std::size_t>(v) ) ) )
         {
            throw std::invalid_argument( "DiffusionOperator non-finite vertex" );
         }
      }

      const real64 area = triangle.getArea();
      if( !(std::isfinite( area ) && area > 0.0) )
      {
         throw std::invalid_argument( "DiffusionOperator zero or bad area" );
      }

      areas_m[i]   = area;
      centers_m[i] = triangleCenter( triangle );
      if( !finiteVector( centers_m[i] ) )
      {
         throw std::invalid_argument( "DiffusionOperator non-finite center" );
      }
   }

   // ------------------------------------------------------------------
   // exact shared-edge topology
   // ------------------------------------------------------------------
   adj_m.assign( faces_m.size(), std::vector<Edge>() );

   std::map<UndirectedEdge,EdgeUsage> usage;

   for( std::size_t f = 0;  f < faces_m.size();  ++f )
   {
      const Triangle& triangle = scene.getTriangle( faces_m[f] );

      VertexKey vertex[3];
      for( int v = 0;  v < 3;  ++v )
      {
         const Vector3f p = triangle.getVertex( static_cast<std::size_t>(v) );
         vertex[v].v[0] = p[0];
         vertex[v].v[1] = p[1];
         vertex[v].v[2] = p[2];
      }

      for( int e = 0;  e < 3;  ++e )
      {
         const VertexKey& from = vertex[ e ];
         const VertexKey& to   = vertex[ (e + 1) % 3 ];

         UndirectedEdge key;
         bool forward;
         if( from < to )
         {
            key.a = from;  key.b = to;  forward = true;
         }
         else
         {
            key.a = to;    key.b = from; forward = false;
         }

         // edge length (canonical endpoints)
         {
            const Vector3f pa( key.a.v[0], key.a.v[1], key.a.v[2] );
            const Vector3f pb( key.b.v[0], key.b.v[1], key.b.v[2] );
            const Vector3f d( pb - pa );
            key.length = std::sqrt( d.dot( d ) );
         }

         EdgeUsage& u = usage[ key ];
         if( forward )
         {
            if( 0u == u.plus ) u.facePlus = f;
            ++u.plus;
         }
         else
         {
            if( 0u == u.minus ) u.faceMinus = f;
            ++u.minus;
         }
      }
   }

   std::size_t edgeCount = 0u;

   for( std::map<UndirectedEdge,EdgeUsage>::const_iterator it = usage.begin();
      it != usage.end();  ++it )
   {
      const EdgeUsage& u = it->second;
      const std::size_t total = u.plus + u.minus;

      if( total >= 3u )
      {
         throw std::invalid_argument(
            "DiffusionOperator three or more faces share an edge" );
      }
      if( (u.plus >= 2u) || (u.minus >= 2u) )
      {
         throw std::invalid_argument(
            "DiffusionOperator same-directed shared edge" );
      }

      if( total == 2u )
      {
         const std::size_t f = u.facePlus;
         const std::size_t g = u.faceMinus;
         if( (f == g) || (0u == u.plus) || (0u == u.minus) )
         {
            throw std::invalid_argument( "DiffusionOperator bad edge pair" );
         }

         const Vector3f delta( centers_m[f] - centers_m[g] );
         const real64   distance = std::sqrt( delta.dot( delta ) );
         if( !(std::isfinite( distance ) && distance > 0.0) )
         {
            throw std::invalid_argument(
               "DiffusionOperator coincident face centers" );
         }

         const real64 weight = it->first.length / distance;
         if( !(std::isfinite( weight ) && weight > 0.0) )
         {
            throw std::invalid_argument( "DiffusionOperator bad weight" );
         }

         // add symmetric adjacency (merge in the impossible duplicate case)
         bool merged = false;
         for( std::size_t s = 0;  s < adj_m[f].size();  ++s )
         {
            if( adj_m[f][s].other == g )
            {
               adj_m[f][s].weight += weight;
               merged = true;
               break;
            }
         }
         if( !merged )
         {
            Edge ef; ef.other = g; ef.weight = weight;
            Edge eg; eg.other = f; eg.weight = weight;
            adj_m[f].push_back( ef );
            adj_m[g].push_back( eg );
         }

         ++edgeCount;
      }
      // total == 1 is an open boundary edge: zero flux
   }

   for( std::size_t i = 0;  i < adj_m.size();  ++i )
   {
      std::sort( adj_m[i].begin(), adj_m[i].end(),
         []( const Edge& l, const Edge& r ){ return l.other < r.other; } );
   }

   adjacencyCount_m = edgeCount;
   coefficientCount_m = faces_m.size() +
      (length2_m > 0.0 ? 2u * edgeCount : 0u);

   // diagonal of B = M + length^2 L
   diag_m.assign( faces_m.size(), 0.0 );
   for( std::size_t i = 0;  i < faces_m.size();  ++i )
   {
      real64 weightSum = 0.0;
      for( std::size_t s = 0;  s < adj_m[i].size();  ++s )
      {
         weightSum += adj_m[i][s].weight;
      }
      diag_m[i] = areas_m[i] + (length2_m * weightSum);
      if( !(std::isfinite( diag_m[i] ) && diag_m[i] > 0.0) )
      {
         throw std::invalid_argument( "DiffusionOperator bad diagonal" );
      }
   }

   // connected components (strictly zero coupling between them)
   {
      componentOf_m.assign( faces_m.size(), static_cast<std::size_t>(-1) );
      components_m.clear();

      for( std::size_t seed = 0;  seed < faces_m.size();  ++seed )
      {
         if( componentOf_m[seed] != static_cast<std::size_t>(-1) )
            continue;

         const std::size_t component = components_m.size();
         components_m.push_back( std::vector<std::size_t>() );

         std::vector<std::size_t> stack( 1u, seed );
         componentOf_m[seed] = component;
         while( !stack.empty() )
         {
            const std::size_t i = stack.back();
            stack.pop_back();
            components_m[component].push_back( i );

            for( std::size_t s = 0;  s < adj_m[i].size();  ++s )
            {
               const std::size_t j = adj_m[i][s].other;
               if( componentOf_m[j] == static_cast<std::size_t>(-1) )
               {
                  componentOf_m[j] = component;
                  stack.push_back( j );
               }
            }
         }

         std::sort( components_m[component].begin(),
            components_m[component].end() );
      }
   }
}


void DiffusionOperator::buildPreconditioner()
{
   const std::size_t n = faces_m.size();

   factor_m.assign( n, std::vector<real64>() );
   for( std::size_t i = 0;  i < n;  ++i )
   {
      factor_m[i].assign( adj_m[i].size(), 0.0 );
   }
   diagFactor_m.assign( n, 0.0 );
   preconditionerOk_m = true;

   if( length2_m == 0.0 )
   {
      // B is diagonal: Cholesky factor is just sqrt of the diagonal
      for( std::size_t i = 0;  i < n;  ++i )
      {
         diagFactor_m[i] = std::sqrt( diag_m[i] );
         if( !(std::isfinite( diagFactor_m[i] ) && diagFactor_m[i] > 0.0) )
         {
            preconditionerOk_m = false;
         }
      }
      return;
   }

   // incomplete Cholesky (level 0), B is a symmetric M-matrix
   for( std::size_t i = 0;  i < n;  ++i )
   {
      real64 diagonalSum = 0.0;

      // compute L(i,j) for all neighbours j < i
      for( std::size_t s = 0;  s < adj_m[i].size();  ++s )
      {
         const std::size_t j = adj_m[i][s].other;
         if( !(j < i) ) continue;

         real64 sum = 0.0;
         // sum over common neighbours k < j of L(i,k) * L(j,k)
         for( std::size_t t = 0;  t < adj_m[i].size();  ++t )
         {
            const std::size_t k = adj_m[i][t].other;
            if( !(k < j) ) continue;

            real64 ljk = 0.0;
            for( std::size_t u = 0;  u < adj_m[j].size();  ++u )
            {
               if( adj_m[j][u].other == k )
               {
                  ljk = factor_m[j][u];
                  break;
               }
            }
            sum += factor_m[i][t] * ljk;
         }

         const real64 bij = -(length2_m * adj_m[i][s].weight);
         const real64 ljj = diagFactor_m[j];
         if( !(std::isfinite( ljj ) && ljj > 0.0) )
         {
            preconditionerOk_m = false;
            break;
         }

         const real64 lij = (bij - sum) / ljj;
         factor_m[i][s] = lij;

         // mirror L(j,i) into row j's slot for i (for row j's forward solve)
         // and into row i's slot for j (for row i's backward solve)
         for( std::size_t u = 0;  u < adj_m[j].size();  ++u )
         {
            if( adj_m[j][u].other == i )
            {
               factor_m[j][u] = lij;
               break;
            }
         }
         for( std::size_t t = 0;  t < adj_m[i].size();  ++t )
         {
            if( adj_m[i][t].other == j )
            {
               factor_m[i][t] = lij;
               break;
            }
         }

         diagonalSum += lij * lij;
      }

      if( !preconditionerOk_m ) break;

      diagFactor_m[i] = std::sqrt( diag_m[i] - diagonalSum );
      if( !(std::isfinite( diagFactor_m[i] ) && diagFactor_m[i] > 0.0) )
      {
         preconditionerOk_m = false;
         break;
      }
   }

   if( !preconditionerOk_m )
   {
      // diagonal (Jacobi) fallback
      factor_m.assign( n, std::vector<real64>() );
      for( std::size_t i = 0;  i < n;  ++i )
      {
         factor_m[i].assign( adj_m[i].size(), 0.0 );
         diagFactor_m[i] = std::sqrt( diag_m[i] );
      }
      preconditionerOk_m = true;
   }
}


void DiffusionOperator::multiply
(
   const std::vector<double>& x,
   std::vector<double>&       y
) const
{
   const std::size_t n = faces_m.size();
   y.assign( n, 0.0 );

   for( std::size_t i = 0;  i < n;  ++i )
   {
      real64 value = diag_m[i] * x[i];
      for( std::size_t s = 0;  s < adj_m[i].size();  ++s )
      {
         value -= (length2_m * adj_m[i][s].weight) * x[ adj_m[i][s].other ];
      }
      y[i] = value;
   }
}


bool DiffusionOperator::applyPreconditioner
(
   const std::vector<double>& r,
   std::vector<double>&       z
) const
{
   const std::size_t n = faces_m.size();
   z.assign( n, 0.0 );

   if( length2_m == 0.0 )
   {
      for( std::size_t i = 0;  i < n;  ++i )
      {
         z[i] = r[i] / (diag_m[i]);
      }
      return true;
   }

   // forward: L z = r
   for( std::size_t i = 0;  i < n;  ++i )
   {
      real64 value = r[i];
      for( std::size_t s = 0;  s < adj_m[i].size();  ++s )
      {
         const std::size_t j = adj_m[i][s].other;
         if( j < i ) value -= factor_m[i][s] * z[j];
      }
      z[i] = value / diagFactor_m[i];
   }

   // backward: L^T z = z
   for( std::size_t i = n;  i-- > 0u; )
   {
      real64 value = z[i];
      for( std::size_t s = 0;  s < adj_m[i].size();  ++s )
      {
         const std::size_t j = adj_m[i][s].other;
         if( j > i ) value -= factor_m[i][s] * z[j];
      }
      z[i] = value / diagFactor_m[i];
   }

   return true;
}


void DiffusionOperator::solveRow
(
   const std::size_t    local,
   std::vector<double>& row_o,
   real64&              residual_o
) const
{
   const std::size_t n = faces_m.size();
   const std::size_t componentIndex = componentOf_m[ local ];
   const std::vector<std::size_t>& members = components_m[ componentIndex ];

   row_o.assign( n, 0.0 );

   if( length2_m == 0.0 )
   {
      // F = I exactly
      row_o[local] = 1.0;
      residual_o   = 0.0;
      return;
   }

   // right hand side e_local, restricted to the component
   std::vector<double> x( n, 0.0 );
   std::vector<double> r( n, 0.0 );
   std::vector<double> z( n, 0.0 );
   std::vector<double> p( n, 0.0 );
   std::vector<double> ap( n, 0.0 );

   r[local] = 1.0;

   applyPreconditioner( r, z );
   p = z;

   real64 rz = 0.0;
   for( std::size_t m = 0;  m < members.size();  ++m )
   {
      rz += r[ members[m] ] * z[ members[m] ];
   }

   const real64 tolerance = 1e-13;
   const std::size_t maxIterations = std::min<std::size_t>(
      4000u, (4u * members.size()) + 100u );

   for( std::size_t iteration = 0;  iteration < maxIterations;  ++iteration )
   {
      multiply( p, ap );

      real64 pap = 0.0;
      for( std::size_t m = 0;  m < members.size();  ++m )
      {
         const std::size_t i = members[m];
         pap += p[i] * ap[i];
      }
      if( !(std::isfinite( pap ) && pap > 0.0) )
      {
         break;
      }

      const real64 alpha = rz / pap;

      real64 maxResidual = 0.0;
      for( std::size_t m = 0;  m < members.size();  ++m )
      {
         const std::size_t i = members[m];
         x[i] += alpha * p[i];
         r[i] -= alpha * ap[i];
         const real64 absolute = std::fabs( r[i] );
         if( absolute > maxResidual ) maxResidual = absolute;
      }

      if( maxResidual <= tolerance )
      {
         break;
      }

      applyPreconditioner( r, z );

      real64 rzNew = 0.0;
      for( std::size_t m = 0;  m < members.size();  ++m )
      {
         rzNew += r[ members[m] ] * z[ members[m] ];
      }
      if( !(std::isfinite( rzNew ) && rzNew > 0.0) )
      {
         break;
      }

      const real64 beta = rzNew / rz;
      for( std::size_t m = 0;  m < members.size();  ++m )
      {
         const std::size_t i = members[m];
         p[i] = z[i] + (beta * p[i]);
      }
      rz = rzNew;
   }

   // F row = M z, then measure the true residual ||B z - e_i||_inf
   {
      std::vector<double> bz;
      multiply( x, bz );

      real64 maxResidual = 0.0;
      for( std::size_t m = 0;  m < members.size();  ++m )
      {
         const std::size_t i = members[m];
         const real64 value = std::fabs( bz[i] - (i == local ? 1.0 : 0.0) );
         if( value > maxResidual ) maxResidual = value;
      }
      residual_o = maxResidual;

      for( std::size_t i = 0;  i < n;  ++i )
      {
         row_o[i] = areas_m[i] * x[i];
      }
   }
}
