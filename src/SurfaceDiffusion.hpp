/*------------------------------------------------------------------------------

   MiniLight C++ : minimal global illumination renderer
   Non-local surface diffusion material : binding, sampling and materials

   http://www.hxa.name/minilight

------------------------------------------------------------------------------*/


#ifndef SurfaceDiffusion_h
#define SurfaceDiffusion_h

// The target build compiles every production file with
// '-include src/SurfaceDiffusion.hpp'. Presence of this marker is how the
// diffusion-aware code paths in RayTracer.cpp/Camera.cpp are enabled, while
// the original baseline build stays free of any diffusion symbol reference.
#ifndef MINILIGHT_DIFFUSION_PRODUCTION
#define MINILIGHT_DIFFUSION_PRODUCTION 1
#endif


#include <cstddef>
#include <cstdint>
#include <map>
#include <vector>

#include "Vector3f.hpp"
#include "DiffusionOperator.hpp"




#include "hxa7241_minilight.hpp"
namespace hxa7241_minilight
{

   class Scene;
   class Triangle;


/**
 * Configuration for one non-local diffusion group.<br/><br/>
 *
 * Copied at construction; the input vector may be released afterwards.
 */
struct DiffusionConfig
{
   std::vector<std::size_t> faces;
   double                   length;
   Vector3f                 albedo;
   std::size_t              rowCapacity;
};


/**
 * One diffusion operator response row.<br/><br/>
 *
 * faces are the group's original (ascending) Scene face numbers. probability
 * is the exit-face probability F(i,j) in the same order.
 */
struct DiffusionRow
{
   std::vector<std::size_t> faces;
   std::vector<double>      probability;
   double                   residual;
};


/**
 * One sampled exit.<br/><br/>
 *
 * face is the global entry index of the exit (the same identifier accepted by
 * kernel(), albedo() and exitTriangle(); entryTriangle(face) gives the
 * triangle). position is an area-uniform point on the exit triangle, areaPdf
 * is probability/area(exit), and kernel equals areaPdf.
 */
struct DiffusionSample
{
   std::size_t face;
   Vector3f    position;
   double      areaPdf;
   double      kernel;
};


struct DiffusionStats
{
   std::size_t    faces;
   std::size_t    adjacencies;
   std::size_t    coefficients;
   std::size_t    cachedRows;
   std::uint64_t  solves;
};


/**
 * Non-local diffuse material groups over a bound Scene.<br/><br/>
 *
 * Faces are grouped by exact shared edges. Transport is defined by
 * F = (M + length^2 L)^-1 M with M the diagonal area mass matrix and L the
 * shared-edge conductance Laplacian, so the area kernel K(i,j)=F(i,j)/area(j)
 * is area-reciprocal and conservative. Rows are solved sparsely and cached up
 * to each group's rowCapacity.<br/><br/>
 *
 * Entries are the flattened group members in configuration order, locally in
 * ascending original Scene face order. The Scene must outlive this object.
 *
 * @invariants
 * * every entry maps to one Scene face, and groups do not overlap
 * * albedos are finite in [0,1]
 * * length is finite and >= 0
 */
class SurfaceDiffusion
{
/// standard object services ---------------------------------------------------
public:
            SurfaceDiffusion( const Scene&,
                              const std::vector<DiffusionConfig>& );

           ~SurfaceDiffusion();

   SurfaceDiffusion( SurfaceDiffusion&& ) noexcept;
   SurfaceDiffusion& operator=( SurfaceDiffusion&& ) noexcept;

private:
            SurfaceDiffusion( const SurfaceDiffusion& );
   SurfaceDiffusion& operator=( const SurfaceDiffusion& );
public:


/// queries --------------------------------------------------------------------
           bool        contains( const Triangle* )                        const;

           DiffusionRow row( std::size_t entry )                          const;
           DiffusionSample sample( std::size_t entry,
                                   double    select,
                                   double    u,
                                   double    v )                          const;
           double      kernel( std::size_t entry,
                               std::size_t exit )                         const;
           Vector3f    albedo( std::size_t entry )                        const;
           DiffusionStats stats()                                         const;

           std::size_t getEntryCount()                                    const;
           bool        isBoundTo( const Scene& )                          const;

           // internal transport helpers (also valid public architecture)
           bool        entryOf( const Triangle*, std::size_t& entry_o )   const;
           const Scene& getScene()                                        const;
           const Triangle& entryTriangle( std::size_t entry )             const;
           const Triangle& exitTriangle( std::size_t exit )               const;


/// implementation -------------------------------------------------------------
protected:
   struct Entry
   {
      std::size_t group;
      std::size_t local;
   };

   struct Group
   {
      std::vector<std::size_t> faces;   // ascending original face numbers
      std::size_t              base;    // global entry index of faces[0]
      Vector3f                 albedo;
      DiffusionOperator        op;
   };

           void validateConfigs( const std::vector<DiffusionConfig>& )     const;
           void checkEntry( std::size_t entry )                           const;


/// fields ---------------------------------------------------------------------
private:
   const Scene*                    pScene_m;
   std::vector<Group>              groups_m;
   std::vector<Entry>              entries_m;
   std::map<const Triangle*,std::size_t> triangleToEntry_m;
};


}//namespace




#endif//SurfaceDiffusion_h
