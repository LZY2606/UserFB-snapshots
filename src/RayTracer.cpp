/*------------------------------------------------------------------------------

   MiniLight C++ : minimal global illumination renderer
   Harrison Ainsworth / HXA7241 : 2006-2011, 2013

   http://www.hxa.name/minilight

------------------------------------------------------------------------------*/


#include <cstdint>
#include <stdexcept>
#include <cmath>
#include <cstddef>

#include "Random.hpp"
#include "Vector3f.hpp"
#include "Scene.hpp"
#include "SurfacePoint.hpp"
#include "Triangle.hpp"

#ifdef HXA_MINILIGHT_DIFFUSION
#include "DiffusionOperator.hpp"
#include "SurfaceDiffusion.hpp"
#endif

#include "RayTracer.hpp"


using namespace hxa7241_minilight;




namespace
{
   const real64 PI = 3.14159265358979;

#ifdef HXA_MINILIGHT_DIFFUSION
   // cosine-weighted direction in the hemisphere around 'normal', excluding
   // directions whose cosine is at or below 'maxCosine': the cone that could
   // have been produced by the non-local move that placed the point here.
   Vector3f sampleBoundedCosine
   (
      const Vector3f& normal,
      const Vector3f& tangentHint,
      const real64    maxCosine,
      const real64    u,
      const real64    v
   )
   {
      // orthonormal tangent
      Vector3f tangent( tangentHint -
         ( normal * normal.dot( tangentHint ) ) );
      tangent = tangent.unitize();
      if( tangent.isZero() )
         tangent = Vector3f( 1.0, 0.0, 0.0 );

      const real64 _2pr1 = PI * 2.0 * u;

      real64 sr2 = ::sqrt( v );
      if( maxCosine > 0.0 )
      {
         const real64 maxSquared = 1.0 - (maxCosine * maxCosine);
         if( (sr2 * sr2) > maxSquared )
            sr2 = maxSquared > 0.0 ? ::sqrt( maxSquared ) : 0.0;
      }

      const real64 x = ::cos( _2pr1 ) * sr2;
      const real64 y = ::sin( _2pr1 ) * sr2;
      const real64 z = ::sqrt( 1.0 - (sr2 * sr2) );

      const Vector3f bitangent( normal.cross( tangent ) );
      return ((tangent * x) + (bitangent * y) + (normal * z)).unitize();
   }
#endif
}




/// standard object services ---------------------------------------------------

RayTracer::RayTracer
(
   const Scene& scene
)
 : pScene_m     ( &scene )
 , pDiffusion_m ( 0 )
 , maxDepth_m   ( -1 )
{
}


RayTracer::RayTracer
(
   const Scene&            scene,
   const SurfaceDiffusion& diffusion,
   const int               maxDepth
)
 : pScene_m     ( &scene )
 , pDiffusion_m ( &diffusion )
 , maxDepth_m   ( maxDepth )
{
#ifdef HXA_MINILIGHT_DIFFUSION
   if( (maxDepth < 0) || (maxDepth > 12) )
      throw std::invalid_argument( "diffusion maxDepth must be in 0..12" );

   if( diffusion.getScene() != &scene )
      throw std::invalid_argument( "SurfaceDiffusion is bound to a different Scene" );
#else
   (void)diffusion;
   (void)maxDepth;
#endif
}




/// queries --------------------------------------------------------------------

Vector3f RayTracer::getRadiance
(
   const Vector3f& rayOrigin,
   const Vector3f& rayDirection,
   const Random&   random,
   const void*     lastHit
) const
{
#ifdef HXA_MINILIGHT_DIFFUSION
   // finite-depth diffusion mode: same public entry, different producer
   if( 0 != pDiffusion_m )
   {
      return getDiffusionRadiance( rayOrigin, rayDirection, random, lastHit,
         maxDepth_m, false );
   }
#endif

   // intersect ray with scene
   const Triangle* pHitObject = 0;
   Vector3f        hitPosition;
   pScene_m->getIntersection( rayOrigin, rayDirection, lastHit,
      pHitObject, hitPosition );

   Vector3f radiance;
   if( 0 != pHitObject )
   {
      // make surface point of intersection
      SurfacePoint surfacePoint( *pHitObject, hitPosition );

      // local emission only for first-hit
      radiance = ( 0 != lastHit ? Vector3f::ZERO() :
         surfacePoint.getEmission( rayOrigin, -rayDirection, false ) );

      // add emitter sample
      radiance = radiance + sampleEmitters( rayDirection, surfacePoint, random);

      // add recursive reflection
      //
      // single hemisphere sample, ideal diffuse BRDF:
      //    reflected = (inradiance * pi) * (cos(in) / pi * color) *
      //       reflectance
      // -- reflectance magnitude is 'scaled' by the russian roulette,
      // cos is importance sampled (both done by SurfacePoint),
      // and the pi and 1/pi cancel out -- leaving just:
      //    inradiance * reflectance color
      Vector3f nextDirection;
      Vector3f color;
      // check surface reflects ray
      if( surfacePoint.getNextDirection( random, -rayDirection,
         nextDirection, color ) )
      {
         // recurse
         radiance = radiance + (color * getRadiance( surfacePoint.getPosition(),
            nextDirection, random, surfacePoint.getHitId() ));
      }
   }
   else
   {
      // no hit: default/background scene emission
      radiance = pScene_m->getDefaultEmission( -rayDirection );
   }

   return radiance;
}




/// implementation -------------------------------------------------------------

Vector3f RayTracer::sampleEmitters
(
   const Vector3f&     rayDirection,
   const SurfacePoint& surfacePoint,
   const Random&       random
) const
{
   Vector3f radiance;

   // single emitter sample, ideal diffuse BRDF:
   //    reflected = (emitivity * solidangle) * (emitterscount) *
   //       (cos(emitdirection) / pi * reflectivity)
   // -- SurfacePoint does the first and last parts (in separate methods)

   // get position on an emitter
   Vector3f        emitterPosition;
   const Triangle* emitterId = 0;
   pScene_m->getEmitter( random, emitterPosition, emitterId );

   // check an emitter was found
   if( 0 != emitterId )
   {
      // make direction to emit point
      const Vector3f emitDirection( (emitterPosition -
         surfacePoint.getPosition()).unitize() );

      // send shadow ray
      const Triangle* pHitObject = 0;
      Vector3f        hitPosition;
      pScene_m->getIntersection( surfacePoint.getPosition(), emitDirection,
         surfacePoint.getHitId(), pHitObject, hitPosition );

      // if unshadowed, get inward emission value
      Vector3f emissionIn;
      if( (0 == pHitObject) | (emitterId == pHitObject) )
      {
         emissionIn = SurfacePoint( *emitterId, emitterPosition ).getEmission(
            surfacePoint.getPosition(), -emitDirection, true );
      }

      // get amount reflected by surface
      radiance = surfacePoint.getReflection( emitDirection, emissionIn *
         static_cast<real64>(pScene_m->getEmittersCount()), -rayDirection );
   }

   return radiance;
}


#ifdef HXA_MINILIGHT_DIFFUSION
Vector3f RayTracer::diffuseContinuation
(
   const Triangle& exitTriangle,
   const Vector3f& exitPosition,
   const bool      frontSide,
   const Random&   random,
   const int       remaining,
   const bool      suppressSourceEmission
) const
{
   // topological side: reversed shared edges make the group's front side
   // consistent, so the entry side carries across the whole component
   Vector3f normal( exitTriangle.getNormal() );
   normal = frontSide ? normal : -normal;

   const Vector3f tangent( exitTriangle.getTangent() );

   const Vector3f nextDirection( sampleBoundedCosine( normal, tangent, 0.0,
      random.getReal64(), random.getReal64() ) );

   // raw directional estimate of integral Li*cos/pi dw; the group albedo is
   // applied exactly once by the caller
   return getDiffusionRadiance( exitPosition, nextDirection, random,
      &exitTriangle, remaining, suppressSourceEmission );
}


Vector3f RayTracer::getDiffusionRadiance
(
   const Vector3f& rayOrigin,
   const Vector3f& rayDirection,
   const Random&   random,
   const void*     lastHit,
   const int       remaining,
   const bool      suppressSourceEmission
) const
{
   const Triangle* pHitObject = 0;
   Vector3f        hitPosition;
   pScene_m->getIntersection( rayOrigin, rayDirection, lastHit,
      pHitObject, hitPosition );

   if( 0 == pHitObject )
   {
      // sky / ground is never swallowed by the emission suppression
      return pScene_m->getDefaultEmission( -rayDirection );
   }

   const SurfacePoint surfacePoint( *pHitObject, hitPosition );

   // camera first hit keeps its own emission; continued hits do not emit
   Vector3f radiance = Vector3f::ZERO();
   if( !suppressSourceEmission && (0 == lastHit) )
      radiance = surfacePoint.getEmission( rayOrigin, -rayDirection, false );

   // no material scattering left: keep only current emission / sky
   if( remaining <= 0 )
      return radiance;

   if( pDiffusion_m->contains( pHitObject ) )
   {
      const std::size_t entry = pDiffusion_m->faceIndex( pHitObject );

      // entry hemisphere side: front if light comes from the front; directed
      // shared edges carry that side across the group
      const bool frontSide = ( (-rayDirection).dot(
         pHitObject->getNormal() ) >= 0.0 );

      // one non-local material event: sample an exit position from the area
      // kernel (position move itself traces no occlusion)
      const real64 select = random.getReal64();
      const real64 u      = random.getReal64();
      const real64 v      = random.getReal64();

      const DiffusionSample exitSample = pDiffusion_m->sample( entry,
         select, u, v );

      const Triangle& exitTriangle = pScene_m->getTriangle( exitSample.face );

      Vector3f exitNormal( exitTriangle.getNormal() );
      exitNormal = frontSide ? exitNormal : -exitNormal;

      // direct light sampled at the exit
      Vector3f direct;
      {
         Vector3f        emitterPosition;
         const Triangle* emitterId = 0;
         pScene_m->getEmitter( random, emitterPosition, emitterId );

         if( 0 != emitterId )
         {
            const Vector3f emitDirection(
               (emitterPosition - exitSample.position).unitize() );

            // only the exit triangle is ignored; the entry face, other faces
            // and folded geometry still block
            const Triangle* shadowHit = 0;
            Vector3f        shadowPosition;
            pScene_m->getIntersection( exitSample.position, emitDirection,
               &exitTriangle, shadowHit, shadowPosition );

            if( (0 == shadowHit) | (emitterId == shadowHit) )
            {
               const Vector3f emissionIn = SurfacePoint( *emitterId,
                  emitterPosition ).getEmission( exitSample.position,
                  -emitDirection, true );

               const real64 cosExit = emitDirection.dot( exitNormal );
               if( cosExit > 0.0 )
               {
                  direct = direct + ((emissionIn *
                     static_cast<real64>(pScene_m->getEmittersCount())) *
                     (cosExit / PI));
               }
            }
         }
      }

      // cosine continuation from the same exit point
      const Vector3f continuation = diffuseContinuation( exitTriangle,
         exitSample.position, frontSide, random, remaining - 1, true );

      // the group albedo multiplies the whole material event exactly once
      radiance = radiance +
         ((direct + continuation) * pDiffusion_m->albedo( entry ));
   }
   else
   {
      // ordinary Lambert surface: production emitter sampling plus a
      // non-Russian-roulette cosine continuation
      radiance = radiance + sampleEmitters( rayDirection, surfacePoint, random );

      Vector3f normal( surfacePoint.getNormal() );
      normal = normal.dot( -rayDirection ) >= 0.0 ? normal : -normal;

      const Vector3f nextDirection( sampleBoundedCosine( normal,
         surfacePoint.getTangent(), 0.0, random.getReal64(),
         random.getReal64() ) );

      radiance = radiance + (surfacePoint.getReflectivity() *
         getDiffusionRadiance( hitPosition, nextDirection, random,
            pHitObject, remaining - 1, true ) );
   }

   return radiance;
}
#endif
