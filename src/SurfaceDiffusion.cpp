/*------------------------------------------------------------------------------

   MiniLight C++ : minimal global illumination renderer
   Non-local surface diffusion material : binding, sampling and materials

   http://www.hxa.name/minilight

------------------------------------------------------------------------------*/


#include <algorithm>
#include <cmath>
#include <cstddef>
#include <stdexcept>
#include <utility>

#include "Scene.hpp"
#include "Triangle.hpp"

#include "SurfaceDiffusion.hpp"


using namespace hxa7241_minilight;




/// constants ------------------------------------------------------------------

namespace
{
   bool finiteAlbedo( const Vector3f& albedo )
   {
      for( int c = 0;  c < 3;  ++c )
      {
         if( !(std::isfinite( albedo[c] ) && albedo[c] >= 0.0 &&
            albedo[c] <= 1.0) )
         {
            return false;
         }
      }
      return true;
   }

   // uniform point on the triangle from two fixed [0,1) samples
   Vector3f areaUniformPoint
   (
      const Triangle& triangle,
      const double    u,
      const double    v
   )
   {
      const double su = std::sqrt( u );
      const double a  = 1.0 - su;
      const double b  = v * su;
      const double c  = (1.0 - v) * su;

      return (triangle.getVertex(0) * a) + (triangle.getVertex(1) * b) +
         (triangle.getVertex(2) * c);
   }
}




/// standard object services ---------------------------------------------------

SurfaceDiffusion::SurfaceDiffusion
(
   const Scene&                         scene,
   const std::vector<DiffusionConfig>&  configs
)
 : pScene_m( &scene )
{
   validateConfigs( configs );

   // build one operator per group, in configuration order
   groups_m.resize( configs.size() );

   for( std::size_t g = 0;  g < configs.size();  ++g )
   {
      Group& group = groups_m[g];

      // copy and canonically order the group's faces
      group.faces = configs[g].faces;
      std::sort( group.faces.begin(), group.faces.end() );
      group.albedo = configs[g].albedo;
      group.base   = entries_m.size();

      group.op = DiffusionOperator( scene, group.faces, configs[g].length,
         configs[g].rowCapacity );

      // register entries in ascending original-face order
      for( std::size_t local = 0;  local < group.faces.size();  ++local )
      {
         Entry entry;
         entry.group = g;
         entry.local = local;

         const std::size_t entryIndex = entries_m.size();
         entries_m.push_back( entry );

         const Triangle& triangle = scene.getTriangle( group.faces[local] );
         triangleToEntry_m[ &triangle ] = entryIndex;
      }
   }
}


SurfaceDiffusion::~SurfaceDiffusion()
{
}


SurfaceDiffusion::SurfaceDiffusion
(
   SurfaceDiffusion&& other
) noexcept
 : pScene_m       ( other.pScene_m )
 , groups_m       ( std::move(other.groups_m) )
 , entries_m      ( std::move(other.entries_m) )
 , triangleToEntry_m( std::move(other.triangleToEntry_m) )
{
   other.pScene_m = 0;
}


SurfaceDiffusion& SurfaceDiffusion::operator=
(
   SurfaceDiffusion&& other
) noexcept
{
   if( this != &other )
   {
      pScene_m       = other.pScene_m;
      groups_m       = std::move(other.groups_m);
      entries_m      = std::move(other.entries_m);
      triangleToEntry_m = std::move(other.triangleToEntry_m);

      other.pScene_m = 0;
   }

   return *this;
}




/// queries --------------------------------------------------------------------

bool SurfaceDiffusion::contains
(
   const Triangle* triangle
) const
{
   return triangleToEntry_m.find( triangle ) != triangleToEntry_m.end();
}


DiffusionRow SurfaceDiffusion::row
(
   const std::size_t entry
) const
{
   checkEntry( entry );

   const Entry&  e     = entries_m[ entry ];
   const Group&  group = groups_m[ e.group ];

   real64 residual = 0.0;
   const std::vector<double>& probability =
      group.op.getResponseRow( e.local, residual );

   DiffusionRow result;
   result.faces       = group.faces;
   result.probability = probability;
   result.residual    = residual;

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
   checkEntry( entry );

   const Entry& e     = entries_m[ entry ];
   const Group& group = groups_m[ e.group ];

   real64 residual = 0.0;
   const std::vector<double>& probability =
      group.op.getResponseRow( e.local, residual );

   // select exit by cumulative probability in ascending original-face order
   std::size_t exit = 0u;
   {
      const double target = (select >= 0.0 && select < 1.0) ? select : 0.0;
      double cumulative = 0.0;
      for( std::size_t j = 0;  j < probability.size();  ++j )
      {
         cumulative += probability[j];
         exit = j;
         if( cumulative > target ) break;
      }
   }

   const Triangle& exitTriangle = pScene_m->getTriangle(
      group.faces[exit] );
   const double    exitArea     = exitTriangle.getArea();

   const double su = (u >= 0.0 && u < 1.0) ? u : 0.0;
   const double sv = (v >= 0.0 && v < 1.0) ? v : 0.0;

   // the sampled exit is reported by its global entry index, the same
   // identifier accepted by kernel(), albedo() and exitTriangle()
   const std::size_t exitEntry = groups_m[ e.group ].base + exit;

   DiffusionSample result;
   result.face     = exitEntry;
   result.position = areaUniformPoint( exitTriangle, su, sv );
   result.areaPdf  = probability[ exit ] / exitArea;
   result.kernel   = result.areaPdf;

   return result;
}


double SurfaceDiffusion::kernel
(
   const std::size_t entry,
   const std::size_t exit
) const
{
   checkEntry( entry );
   if( exit >= entries_m.size() )
   {
      throw std::invalid_argument( "SurfaceDiffusion::kernel exit" );
   }

   const Entry& a = entries_m[ entry ];
   const Entry& b = entries_m[ exit ];

   // distinct groups are uncoupled: the kernel is exactly zero
   if( a.group != b.group )
   {
      return 0.0;
   }

   const Group& group = groups_m[ a.group ];

   real64 residual = 0.0;
   const std::vector<double>& probability =
      group.op.getResponseRow( a.local, residual );

   const double exitArea = group.op.getArea( b.local );

   return probability[ b.local ] / exitArea;}


Vector3f SurfaceDiffusion::albedo
(
   const std::size_t entry
) const
{
   checkEntry( entry );

   return groups_m[ entries_m[ entry ].group ].albedo;
}


DiffusionStats SurfaceDiffusion::stats() const
{
   DiffusionStats result;
   result.faces        = entries_m.size();
   result.adjacencies  = 0u;
   result.coefficients = 0u;
   result.cachedRows   = 0u;
   result.solves       = 0u;

   for( std::size_t g = 0;  g < groups_m.size();  ++g )
   {
      result.adjacencies  += groups_m[g].op.getAdjacencyCount();
      result.coefficients += groups_m[g].op.getCoefficientCount();
      result.cachedRows   += groups_m[g].op.getCachedRowCount();
      result.solves       += groups_m[g].op.getSolveCount();
   }

   return result;
}


std::size_t SurfaceDiffusion::getEntryCount() const
{
   return entries_m.size();
}


bool SurfaceDiffusion::isBoundTo
(
   const Scene& scene
) const
{
   return pScene_m == &scene;
}


bool SurfaceDiffusion::entryOf
(
   const Triangle* triangle,
   std::size_t&    entry_o
) const
{
   std::map<const Triangle*,std::size_t>::const_iterator it =
      triangleToEntry_m.find( triangle );

   if( it == triangleToEntry_m.end() )
   {
      return false;
   }

   entry_o = it->second;
   return true;
}


const Scene& SurfaceDiffusion::getScene() const
{
   return *pScene_m;
}


const Triangle& SurfaceDiffusion::entryTriangle
(
   const std::size_t entry
) const
{
   checkEntry( entry );

   return pScene_m->getTriangle(
      groups_m[ entries_m[entry].group ].faces[ entries_m[entry].local ] );
}


const Triangle& SurfaceDiffusion::exitTriangle
(
   const std::size_t exit
) const
{
   if( exit >= entries_m.size() )
   {
      throw std::invalid_argument( "SurfaceDiffusion::exitTriangle" );
   }

   return pScene_m->getTriangle(
      groups_m[ entries_m[exit].group ].faces[ entries_m[exit].local ] );
}




/// implementation -------------------------------------------------------------

void SurfaceDiffusion::validateConfigs
(
   const std::vector<DiffusionConfig>& configs
) const
{
   std::vector<std::size_t> seen;

   for( std::size_t g = 0;  g < configs.size();  ++g )
   {
      const DiffusionConfig& config = configs[g];

      if( !(std::isfinite( config.length ) && config.length >= 0.0) )
      {
         throw std::invalid_argument( "DiffusionConfig length" );
      }
      if( !(config.rowCapacity >= 1u) )
      {
         throw std::invalid_argument( "DiffusionConfig rowCapacity" );
      }
      if( !finiteAlbedo( config.albedo ) )
      {
         throw std::invalid_argument( "DiffusionConfig albedo" );
      }

      // duplicate within group, valid index
      std::vector<std::size_t> faces = config.faces;
      std::sort( faces.begin(), faces.end() );
      for( std::size_t i = 0;  i < faces.size();  ++i )
      {
         if( faces[i] >= pScene_m->getTriangleCount() )
         {
            throw std::invalid_argument( "DiffusionConfig face index" );
         }
         if( i && (faces[i] == faces[i-1]) )
         {
            throw std::invalid_argument( "DiffusionConfig duplicate face" );
         }
         seen.push_back( faces[i] );
      }
   }

   // no overlap between groups (and duplicate within a group covered above)
   std::sort( seen.begin(), seen.end() );
   for( std::size_t i = 1;  i < seen.size();  ++i )
   {
      if( seen[i] == seen[i-1] )
      {
         throw std::invalid_argument( "DiffusionConfig overlapping groups" );
      }
   }
}


void SurfaceDiffusion::checkEntry
(
   const std::size_t entry
) const
{
   if( entry >= entries_m.size() )
   {
      throw std::invalid_argument( "SurfaceDiffusion entry" );
   }
}
