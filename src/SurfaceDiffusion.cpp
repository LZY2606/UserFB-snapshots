/*------------------------------------------------------------------------------

   MiniLight C++ : minimal global illumination renderer

   Non-local diffuse material: area-mass / shared-edge diffusion over groups of
   triangles bound to one Scene.

------------------------------------------------------------------------------*/


#include <algorithm>
#include <cmath>
#include <map>
#include <memory>
#include <stdexcept>
#include <utility>

#include "Random.hpp"
#include "Scene.hpp"
#include "Triangle.hpp"

#include "DiffusionOperator.hpp"
#include "SurfaceDiffusion.hpp"


using namespace hxa7241_minilight;




struct SurfaceDiffusion::Group
{
   std::vector<std::size_t> faces;
   double                   length;
   Vector3f                 albedo;
   std::size_t              rowCapacity;
   std::unique_ptr<DiffusionOperator> operatorP;

   Group()
    : faces()
    , length( 0.0 )
    , albedo( Vector3f::ZERO() )
    , rowCapacity( 1 )
    , operatorP()
   {
   }

   Group( Group&& other )
    : faces      ( std::move( other.faces ) )
    , length     ( other.length )
    , albedo     ( other.albedo )
    , rowCapacity( other.rowCapacity )
    , operatorP  ( std::move( other.operatorP ) )
   {
   }

   Group& operator=( Group&& other )
   {
      faces       = std::move( other.faces );
      length      = other.length;
      albedo      = other.albedo;
      rowCapacity = other.rowCapacity;
      operatorP   = std::move( other.operatorP );
      return *this;
   }
};




namespace
{


struct EdgeKey
{
   // endpoint, sorted lexicographically
   double x[6];

   bool operator<( const EdgeKey& other ) const
   {
      for( int i = 0;  i < 6;  ++i )
      {
         if( x[i] < other.x[i] ) return true;
         if( other.x[i] < x[i] ) return false;
      }
      return false;
   }
};


// make the undirected key, and the direction of the traversed edge (+1 if it
// runs from the lexicographically smaller endpoint to the larger one)
EdgeKey makeEdgeKey
(
   const Vector3f& from,
   const Vector3f& to,
   int&            direction_o
)
{
   double a[3];
   double b[3];
   for( int i = 0;  i < 3;  ++i )
   {
      a[i] = from[i];
      b[i] = to[i];
   }

   bool fromIsSmaller = true;
   for( int i = 0;  i < 3;  ++i )
   {
      if( b[i] < a[i] ) { fromIsSmaller = false; break; }
      if( a[i] < b[i] ) break;
   }

   EdgeKey key;
   for( int i = 0;  i < 3;  ++i )
   {
      key.x[i]     = fromIsSmaller ? a[i] : b[i];
      key.x[3 + i] = fromIsSmaller ? b[i] : a[i];
   }
   direction_o = fromIsSmaller ? +1 : -1;
   return key;
}


}//namespace




/// standard object services ---------------------------------------------------

const std::size_t& SurfaceDiffusion_NOT_MEMBER_STORAGE()
{
   static const std::size_t value( static_cast<std::size_t>(-1) );
   return value;
}

std::size_t SurfaceDiffusion::NOT_MEMBER()
{
   return SurfaceDiffusion_NOT_MEMBER_STORAGE();
}


SurfaceDiffusion::SurfaceDiffusion
(
   const Scene&                        scene,
   const std::vector<DiffusionConfig>& configs
)
 : pScene_m       ( &scene )
 , triangleCount_m( scene.getTriangleCount() )
 , triangleToIndex_m()
 , faceToGroup_m  ( scene.getTriangleCount(), NOT_MEMBER() )
 , faceToLocal_m  ( scene.getTriangleCount(), NOT_MEMBER() )
 , groups_m       ()
{
   for( std::size_t i = 0;  i < triangleCount_m;  ++i )
      triangleToIndex_m[ &(scene.getTriangle( i )) ] = i;

   std::vector<std::size_t> seen( triangleCount_m, 0 );

   for( std::size_t g = 0;  g < configs.size();  ++g )
   {
      const DiffusionConfig& config = configs[g];

      if( !(config.length >= 0.0) || !std::isfinite( config.length ) )
         throw std::invalid_argument( "diffusion length must be finite, non-negative" );

      for( int c = 0;  c < 3;  ++c )
      {
         const double channel = config.albedo[c];
         if( !(channel >= 0.0) || !(channel <= 1.0) )
            throw std::invalid_argument( "diffusion albedo channel must be in [0,1]" );
      }

      if( config.rowCapacity < 1 )
         throw std::invalid_argument( "diffusion rowCapacity must be >= 1" );

      Group group;
      group.faces       = config.faces;
      group.length      = config.length;
      group.albedo      = config.albedo;
      group.rowCapacity = config.rowCapacity;

      // strict within-group dedupe
      std::sort( group.faces.begin(), group.faces.end() );
      for( std::size_t i = 1;  i < group.faces.size();  ++i )
      {
         if( group.faces[i] == group.faces[i - 1] )
            throw std::invalid_argument( "duplicate face in one diffusion group" );
      }

      // face validity, disjointness across groups
      for( std::size_t i = 0;  i < group.faces.size();  ++i )
      {
         const std::size_t face = group.faces[i];
         if( face >= triangleCount_m )
            throw std::invalid_argument( "diffusion face index out of range" );
         if( seen[face] != 0 )
            throw std::invalid_argument( "face belongs to more than one diffusion group" );
         seen[face] = 1;
      }

      groups_m.push_back( std::move( group ) );
   }

   // build each group's sparse operator, and the global face maps
   for( std::size_t g = 0;  g < groups_m.size();  ++g )
   {
      Group& group = groups_m[g];

      // geometry and topology are validated before the operator is made
      std::vector<double> areas( group.faces.size(), 0.0 );

      for( std::size_t i = 0;  i < group.faces.size();  ++i )
      {
         const Triangle& triangle = scene.getTriangle( group.faces[i] );

         for( int v = 0;  v < 3;  ++v )
         {
            const Vector3f vertex( triangle.getVertex( static_cast<std::size_t>(v) ) );
            for( int c = 0;  c < 3;  ++c )
            {
               if( !std::isfinite( vertex[c] ) )
                  throw std::invalid_argument( "diffusion face has non-finite vertex" );
            }
         }

         const double area = triangle.getArea();
         if( !(area > 0.0) || !std::isfinite( area ) )
            throw std::invalid_argument( "diffusion face has non-finite or zero area" );

         areas[i] = area;

         faceToGroup_m[ group.faces[i] ] = g;
         faceToLocal_m[ group.faces[i] ] = i;
      }

      // collect exact undirected edges and their incident directed traversals
      struct Incident
      {
         std::size_t localFace;
         int         direction;
      };
      struct EdgeRecord
      {
         std::vector<Incident> incidents;
         double                length;
      };

      std::map<EdgeKey, EdgeRecord> edges;

      for( std::size_t i = 0;  i < group.faces.size();  ++i )
      {
         const Triangle& triangle = scene.getTriangle( group.faces[i] );
         for( int e = 0;  e < 3;  ++e )
         {
            const Vector3f from( triangle.getVertex( static_cast<std::size_t>(e) ) );
            const Vector3f to  ( triangle.getVertex( static_cast<std::size_t>((e + 1) % 3) ) );

            int direction = 0;
            const EdgeKey key( makeEdgeKey( from, to, direction ) );

            EdgeRecord& record = edges[key];
            Incident incident;
            incident.localFace = i;
            incident.direction = direction;
            record.incidents.push_back( incident );

            // edge length from the stored key endpoints
            const double dx = key.x[3] - key.x[0];
            const double dy = key.x[4] - key.x[1];
            const double dz = key.x[5] - key.x[2];
            record.length = ::sqrt( (dx * dx) + (dy * dy) + (dz * dz) );
         }
      }

      // build adjacency from reversed shared edges; reject illegal topology
      std::vector<std::vector<DiffusionOperator::Adjacency> > adjacencies(
         group.faces.size() );

      for( std::map<EdgeKey, EdgeRecord>::const_iterator it = edges.begin();
           it != edges.end();  ++it )
      {
         const std::vector<Incident>& incidents = it->second.incidents;

         if( incidents.size() > 2 )
            throw std::invalid_argument( "three or more faces share one diffusion edge" );

         if( incidents.size() == 2 )
         {
            if( incidents[0].direction == incidents[1].direction )
               throw std::invalid_argument( "same-direction shared diffusion edge" );
            if( incidents[0].localFace == incidents[1].localFace )
               throw std::invalid_argument( "face shares an edge with itself" );

            const std::size_t i = incidents[0].localFace;
            const std::size_t j = incidents[1].localFace;

            // centroids
            Vector3f centreI = Vector3f::ZERO();
            Vector3f centreJ = Vector3f::ZERO();
            {
               const Triangle& ti = scene.getTriangle( group.faces[i] );
               const Triangle& tj = scene.getTriangle( group.faces[j] );
               for( int v = 0;  v < 3;  ++v )
               {
                  centreI = centreI + ti.getVertex( static_cast<std::size_t>(v) );
                  centreJ = centreJ + tj.getVertex( static_cast<std::size_t>(v) );
               }
               centreI = centreI / 3.0;
               centreJ = centreJ / 3.0;
            }

            const Vector3f delta( centreI - centreJ );
            const double distance = ::sqrt( delta.dot( delta ) );
            if( !(distance > 0.0) || !std::isfinite( distance ) )
               throw std::invalid_argument( "coincident diffusion face centres" );

            const double weight = it->second.length / distance;
            if( !(weight > 0.0) || !std::isfinite( weight ) )
               throw std::invalid_argument( "invalid diffusion edge conductance" );

            // adjacency is accumulated once per local pair
            bool added = false;
            for( std::size_t k = 0;  k < adjacencies[i].size();  ++k )
            {
               if( adjacencies[i][k].face == j )
               {
                  adjacencies[i][k].weight += weight;
                  added = true;
                  break;
               }
            }
            if( !added )
            {
               DiffusionOperator::Adjacency aij = { j, weight };
               DiffusionOperator::Adjacency aji = { i, weight };
               adjacencies[i].push_back( aij );
               adjacencies[j].push_back( aji );
            }
         }
      }

      group.operatorP.reset( new DiffusionOperator( group.faces.size(), areas,
         adjacencies, group.length, group.rowCapacity ) );
   }
}


SurfaceDiffusion::~SurfaceDiffusion()
{
}


SurfaceDiffusion::SurfaceDiffusion
(
   const SurfaceDiffusion&
)
 : pScene_m( 0 )
 , triangleCount_m( 0 )
 , groups_m()
{
}


SurfaceDiffusion& SurfaceDiffusion::operator=
(
   const SurfaceDiffusion&
)
{
   return *this;
}




/// queries --------------------------------------------------------------------

bool SurfaceDiffusion::contains
(
   const Triangle* pTriangle
) const
{
   return faceIndex( pTriangle ) != NOT_MEMBER();
}


std::size_t SurfaceDiffusion::faceIndex
(
   const Triangle* pTriangle
) const
{
   if( 0 == pTriangle )
      return NOT_MEMBER();

   const std::map<const Triangle*, std::size_t>::const_iterator it =
      triangleToIndex_m.find( pTriangle );
   if( it == triangleToIndex_m.end() )
      return NOT_MEMBER();

   return (faceToGroup_m[ it->second ] != NOT_MEMBER()) ?
      it->second : NOT_MEMBER();
}


DiffusionRow SurfaceDiffusion::row
(
   const std::size_t entry
) const
{
   if( entry >= triangleCount_m || faceToGroup_m[entry] == NOT_MEMBER() )
      throw std::invalid_argument( "entry is not bound to a diffusion group" );

   const Group& group = groups_m[ faceToGroup_m[entry] ];
   const DiffusionOperator::Row row = group.operatorP->row( faceToLocal_m[entry] );

   DiffusionRow result;
   result.faces       = group.faces;
   result.probability = row.probability;
   result.residual    = row.residual;
   return result;
}


DiffusionSample SurfaceDiffusion::sample
(
   const std::size_t entry,
   const double      select,
   const double      u,
   const double      v
) const
{
   if( entry >= triangleCount_m || faceToGroup_m[entry] == NOT_MEMBER() )
      throw std::invalid_argument( "entry is not bound to a diffusion group" );

   const Group&         group = groups_m[ faceToGroup_m[entry] ];
   const std::size_t    local = faceToLocal_m[entry];
   const DiffusionOperator::Row row = group.operatorP->row( local );

   // choose exit by accumulating probability over ascending original face numbers
   const double s = (select >= 0.0 && select < 1.0) ? select : 0.0;
   double       cumulative = 0.0;
   std::size_t  chosen     = 0;
   for( std::size_t i = 0;  i < row.probability.size();  ++i )
   {
      cumulative += row.probability[i];
      chosen = i;
      if( s < cumulative )
         break;
   }

   // uniform sample on the chosen triangle's true area
   const std::size_t exitFace = group.faces[chosen];
   const Triangle&   triangle = pScene_m->getTriangle( exitFace );

   const double uu = (u >= 0.0 && u < 1.0) ? u : 0.0;
   const double vv = (v >= 0.0 && v < 1.0) ? v : 0.0;

   const double r1 = ::sqrt( uu );
   const Vector3f v0( triangle.getVertex( 0 ) );
   const Vector3f v1( triangle.getVertex( 1 ) );
   const Vector3f v2( triangle.getVertex( 2 ) );

   DiffusionSample result;
   result.face     = exitFace;
   result.position = (v0 * (1.0 - r1)) + (v1 * ((1.0 - vv) * r1)) +
      (v2 * (vv * r1));

   const double exitArea = group.operatorP->getArea( chosen );
   result.areaPdf = row.probability[chosen] / exitArea;
   result.kernel  = row.probability[chosen] / exitArea;
   return result;
}


double SurfaceDiffusion::kernel
(
   const std::size_t entry,
   const std::size_t exit
) const
{
   if( entry >= triangleCount_m || faceToGroup_m[entry] == NOT_MEMBER() )
      throw std::invalid_argument( "entry is not bound to a diffusion group" );

   if( exit >= triangleCount_m || faceToGroup_m[exit] == NOT_MEMBER() )
      return 0.0;

   if( faceToGroup_m[entry] != faceToGroup_m[exit] )
      return 0.0;

   const Group&      group = groups_m[ faceToGroup_m[entry] ];
   const std::size_t local = faceToLocal_m[entry];

   // response row values are not stored densely: use the operator's row
   // (which is cached within its bounded rowCapacity)
   const DiffusionOperator::Row row = group.operatorP->row( local );
   const std::size_t exitLocal = faceToLocal_m[exit];

   const double exitArea = group.operatorP->getArea( exitLocal );
   return row.probability[ exitLocal ] / exitArea;
}


Vector3f SurfaceDiffusion::albedo
(
   const std::size_t entry
) const
{
   if( entry >= triangleCount_m || faceToGroup_m[entry] == NOT_MEMBER() )
      throw std::invalid_argument( "entry is not bound to a diffusion group" );

   return groups_m[ faceToGroup_m[entry] ].albedo;
}


DiffusionStats SurfaceDiffusion::stats() const
{
   DiffusionStats result;

   for( std::size_t g = 0;  g < groups_m.size();  ++g )
   {
      const Group& group = groups_m[g];
      result.faces        += group.faces.size();
      result.adjacencies  += group.operatorP->getAdjacencies();
      result.coefficients += group.operatorP->getCoefficients();
      result.cachedRows   += group.operatorP->getCachedRows();
      result.solves       += group.operatorP->getSolves();
   }

   return result;
}


const Scene* SurfaceDiffusion::getScene() const
{
   return pScene_m;
}


std::size_t SurfaceDiffusion::groupCount() const
{
   return groups_m.size();
}


double SurfaceDiffusion::area
(
   const std::size_t entry
) const
{
   if( entry >= triangleCount_m || faceToGroup_m[entry] == NOT_MEMBER() )
      throw std::invalid_argument( "entry is not bound to a diffusion group" );

   const Group& group = groups_m[ faceToGroup_m[entry] ];
   return group.operatorP->getArea( faceToLocal_m[entry] );
}
