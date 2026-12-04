/*------------------------------------------------------------------------------

   MiniLight C++ : minimal global illumination renderer
   Harrison Ainsworth / HXA7241 : 2006-2011, 2013

   http://www.hxa.name/minilight

------------------------------------------------------------------------------*/


#ifndef RayTracer_h
#define RayTracer_h




#include "Vector3f.hpp"

#include "hxa7241_minilight.hpp"
namespace hxa7241_minilight
{

class SurfaceDiffusion;


/**
 * Ray tracer for general light transport.<br/><br/>
 *
 * Traces a path with emitter sampling each step: A single chain of ray-steps
 * advances from the eye into the scene with one sampling of emitters at each
 * node.<br/><br/>
 *
 * The diffusion overload instead lets a hit on a diffusion-group face make one
 * non-local material move: an exit face and exit position are sampled from the
 * area kernel, and direct light plus the cosine continuation are evaluated
 * from that exit.  maxDepth is the number of remaining material scattering
 * events (0..12); 0 keeps only current emission/sky.  No Russian roulette is
 * used, and positions are never blurred by Euclidean distance.<br/><br/>
 *
 * Constant.
 *
 * @invariants
 * * pScene_m points to a Scene (is not 0)
 */
class RayTracer
{
/// standard object services ---------------------------------------------------
public:
   explicit RayTracer( const Scene& );
           RayTracer( const Scene&,
                      const SurfaceDiffusion&,
                      int maxDepth );

// use defaults
//         ~RayTracer();
//          RayTracer( const RayTracer& );
// RayTracer& operator=( const RayTracer& );


/// commands -------------------------------------------------------------------


/// queries --------------------------------------------------------------------
           Vector3f getRadiance( const Vector3f& rayOrigin,
                                 const Vector3f& rayDirection,
                                 const Random&   random,
                                 const void*     lastHit = 0 )            const;


/// implementation -------------------------------------------------------------
protected:
           Vector3f sampleEmitters( const Vector3f&     rayDirection,
                                    const SurfacePoint& surfacePoint,
                                    const Random&       random )          const;

           Vector3f getDiffusionRadiance( const Vector3f& rayOrigin,
                                          const Vector3f& rayDirection,
                                          const Random&   random,
                                          const void*     lastHit,
                                          int             remaining,
                                          bool            suppressSourceEmission ) const;

           Vector3f diffuseContinuation( const Triangle& exitTriangle,
                                          const Vector3f& exitPosition,
                                          bool            frontSide,
                                          const Random&   random,
                                          int             remaining,
                                          bool            suppressSourceEmission ) const;


/// fields ---------------------------------------------------------------------
private:
   const Scene*                  pScene_m;
   const SurfaceDiffusion*       pDiffusion_m;
   int                           maxDepth_m;
};


}//namespace




#endif//RayTracer_h
