/*------------------------------------------------------------------------------

   MiniLight C++ : minimal global illumination renderer
   Harrison Ainsworth / HXA7241 : 2006-2011, 2013

   http://www.hxa.name/minilight

------------------------------------------------------------------------------*/


#ifndef RayTracer_h
#define RayTracer_h




#include "hxa7241_minilight.hpp"
namespace hxa7241_minilight
{


/**
 * Ray tracer for general light transport.<br/><br/>
 *
 * Traces a path with emitter sampling each step: A single chain of ray-steps
 * advances from the eye into the scene with one sampling of emitters at each
 * node.<br/><br/>
 *
 * A second constructor binds a SurfaceDiffusion and a finite scattering depth:
 * faces inside a diffusion group perform one non-local surface move plus an
 * exit-direction continuation per material event, while ordinary faces stay
 * Lambertian. No Russian roulette is used in that mode. The original
 * constructor keeps the original unbounded, roulette-based behaviour.
 *
 * Constant.
 *
 * @invariants
 * * pScene_m points to a Scene (is not 0)
 * * if pDiffusion_m is not 0, it is bound to the same Scene and maxDepth_m
 *   is in [0,12]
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


/// constants ------------------------------------------------------------------
   static  int MAX_DEPTH_LIMIT();


/// implementation -------------------------------------------------------------
protected:
           Vector3f sampleEmitters( const Vector3f&     rayDirection,
                                    const SurfacePoint& surfacePoint,
                                    const Random&       random )          const;

           Vector3f traceFinite( const Vector3f& rayOrigin,
                                 const Vector3f& rayDirection,
                                 const Random&   random,
                                 const void*     lastHit,
                                 int             remaining )              const;

           Vector3f diffusionEvent( const Triangle& hitTriangle,
                                    const Vector3f& hitPosition,
                                    const Vector3f& rayDirection,
                                    const Random&   random,
                                    int             remaining )          const;
           Vector3f exitDirectLighting( const Triangle& exitTriangle,
                                        const Vector3f& exitPosition,
                                        const Vector3f& exitNormal,
                                        const Vector3f& albedo,
                                        const Random&   random )          const;


/// fields ---------------------------------------------------------------------
private:
   const Scene*            pScene_m;
   const SurfaceDiffusion* pDiffusion_m;
   int                     maxDepth_m;
};


}//namespace




#endif//RayTracer_h
