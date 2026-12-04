/*------------------------------------------------------------------------------

   MiniLight C++ : minimal global illumination renderer

   Non-local diffuse material: area-mass / shared-edge diffusion over groups of
   triangles bound to one Scene.

------------------------------------------------------------------------------*/


#ifndef SurfaceDiffusion_h
#define SurfaceDiffusion_h

// Marks translation units that have the diffusion implementation available.
// run.sh force-includes this header for target builds; the classic baseline
// build omits it and therefore omits the diffusion transport bodies.
#define HXA_MINILIGHT_DIFFUSION 1


#include <cstddef>
#include <cstdint>
#include <iosfwd>
#include <map>
#include <vector>


#include "Vector3f.hpp"


#include "hxa7241_minilight.hpp"
namespace hxa7241_minilight
{

class Scene;
class Triangle;
class DiffusionOperator;


/**
 * Configuration copy for one diffusion group.<br/><br/>
 *
 * faces are Scene input-order face numbers; strict within-group uniqueness,
 * disjoint across groups.  length is finite and non-negative, albedo channels
 * lie in [0,1], rowCapacity is at least one.
 */
struct DiffusionConfig
{
   std::vector<std::size_t> faces;
   double                   length;
   Vector3f                 albedo;
   std::size_t              rowCapacity;

   DiffusionConfig()
    : faces()
    , length( 0.0 )
    , albedo( Vector3f::ZERO() )
    , rowCapacity( 1 )
   {
   }
};


/**
 * One response row, in original Scene face numbering, ascending.
 */
struct DiffusionRow
{
   std::vector<std::size_t> faces;
   std::vector<double>      probability;
   double                   residual;

   DiffusionRow()
    : faces()
    , probability()
    , residual( 0.0 )
   {
   }
};


/**
 * One exit sample: face, surface position, area density and kernel value.
 */
struct DiffusionSample
{
   std::size_t face;
   Vector3f    position;
   double      areaPdf;
   double      kernel;

   DiffusionSample()
    : face( 0 )
    , position( Vector3f::ZERO() )
    , areaPdf( 0.0 )
    , kernel( 0.0 )
   {
   }
};


/**
 * Counts and storage facts of the whole operator set.
 */
struct DiffusionStats
{
   std::size_t   faces;
   std::size_t   adjacencies;
   std::size_t   coefficients;
   std::size_t   cachedRows;
   std::uint64_t solves;

   DiffusionStats()
    : faces( 0 )
    , adjacencies( 0 )
    , coefficients( 0 )
    , cachedRows( 0 )
    , solves( 0 )
   {
   }
};


/**
 * Surface-diffusion material over connected face groups.<br/><br/>
 *
 * Builds, per group, the sparse mass matrix M (diagonal areas) and the sparse
 * shared-edge Laplacian L, then exposes damped response rows of
 * F = (M + length^2 L)^-1 M without forming a dense inverse.  The area kernel
 * is K(i,j) = F(i,j)/area(j), reciprocal and area-conserving.<br/><br/>
 *
 * Queries copy and validate their inputs; none consume Random.  The bound
 * Scene must be the same object used for rendering.
 */
class SurfaceDiffusion
{
public:
   static std::size_t NOT_MEMBER();

   SurfaceDiffusion( const Scene&,
                     const std::vector<DiffusionConfig>& );
   ~SurfaceDiffusion();

private:
   SurfaceDiffusion( const SurfaceDiffusion& );
   SurfaceDiffusion& operator=( const SurfaceDiffusion& );

public:

/// queries --------------------------------------------------------------------
   bool           contains( const Triangle* )                          const;
   std::size_t    faceIndex( const Triangle* )                         const;

   DiffusionRow   row( std::size_t entry )                             const;
   DiffusionSample sample( std::size_t entry,
                           double      select,
                           double      u,
                           double      v )                            const;
   double         kernel( std::size_t entry,
                          std::size_t exit )                          const;
   Vector3f       albedo( std::size_t entry )                          const;

   DiffusionStats stats()                                              const;

   const Scene*   getScene()                                           const;

   std::size_t    groupCount()                                         const;

   double         area( std::size_t entry )                            const;

/// fields ---------------------------------------------------------------------
private:
   struct Group;

   const Scene*                    pScene_m;
   std::size_t                     triangleCount_m;
   std::map<const Triangle*, std::size_t> triangleToIndex_m;
   std::vector<std::size_t>        faceToGroup_m;
   std::vector<std::size_t>        faceToLocal_m;
   std::vector<Group>              groups_m;
};


}//namespace




#endif//SurfaceDiffusion_h
