/*------------------------------------------------------------------------------

   MiniLight C++ : minimal global illumination renderer
   Harrison Ainsworth / HXA7241 : 2006-2011, 2013

   http://www.hxa.name/minilight

------------------------------------------------------------------------------*/


#include <math.h>
#include <stdexcept>

#include "Vector3f.hpp"
#include "Scene.hpp"
#include "SurfacePoint.hpp"
#include "Triangle.hpp"
#include "Random.hpp"

#ifdef MINILIGHT_DIFFUSION_PRODUCTION
#include "SurfaceDiffusion.hpp"
#endif

#include "RayTracer.hpp"


using namespace hxa7241_minilight;




/// constants ------------------------------------------------------------------

namespace
{
   const real64 PI = 3.14159265358979;

   // cosine-weighted direction in the hemisphere of the already-oriented
   // 'normal' from two independent [0,1) samples
   Vector3f cosineHemisphereDirection
   (
      const Vector3f& normal,
      const real64    azimuthSample,
      const real64    polarSample
   )
   {
      const real64 _2pr1 = 2.0 * PI * azimuthSample;
      const real64 sr2   = ::sqrt( polarSample );

      const real64 x = ::cos( _2pr1 ) * sr2;
      const real64 y = ::sin( _2pr1 ) * sr2;
      const real64 z = ::sqrt( 1.0 - (sr2 * sr2) );

      // make an orthonormal frame around 'normal'
      Vector3f tangent( (::fabs( normal[1] ) < 0.9) ?
         Vector3f( 0.0, 1.0, 0.0 ) : Vector3f( 1.0, 0.0, 0.0 ) );
      tangent = normal.cross( tangent ).unitize();
      if( tangent.isZero() )
      {
         tangent = Vector3f( 1.0, 0.0, 0.0 );
      }
      const Vector3f bitangent( normal.cross( tangent ).unitize() );

      return ((tangent * x) + (bitangent * y) + (normal * z)).unitize();
   }
}




/// standard object services ---------------------------------------------------

RayTracer::RayTracer
(
   const Scene& scene
)
 : pScene_m    ( &scene )
 , pDiffusion_m( 0 )
 , maxDepth_m  ( -1 )
{
}


RayTracer::RayTracer
(
   const Scene&            scene,
   const SurfaceDiffusion& diffusion,
   const int               maxDepth
)
 : pScene_m    ( &scene )
 , pDiffusion_m( &diffusion )
 , maxDepth_m  ( maxDepth )
{
#ifdef MINILIGHT_DIFFUSION_PRODUCTION
   if( (maxDepth < 0) | (maxDepth > MAX_DEPTH_LIMIT()) )
   {
      throw std::invalid_argument( "RayTracer maxDepth" );
   }
   if( !diffusion.isBoundTo( scene ) )
   {
      throw std::invalid_argument( "RayTracer diffusion is bound to another scene" );
   }
#endif
}


int RayTracer::MAX_DEPTH_LIMIT()
{
   return 12;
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
   // finite scattering mode
#ifdef MINILIGHT_DIFFUSION_PRODUCTION
   if( 0 != pDiffusion_m )
   {
      return traceFinite( rayOrigin, rayDirection, random, lastHit,
         maxDepth_m );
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


#ifdef MINILIGHT_DIFFUSION_PRODUCTION
Vector3f RayTracer::traceFinite
(
   const Vector3f& rayOrigin,
   const Vector3f& rayDirection,
   const Random&   random,
   const void*     lastHit,
   const int       remaining
) const
{
   // intersect ray with scene
   const Triangle* pHitObject = 0;
   Vector3f        hitPosition;
   pScene_m->getIntersection( rayOrigin, rayDirection, lastHit,
      pHitObject, hitPosition );

   Vector3f radiance;
   if( 0 == pHitObject )
   {
      // no hit: default/background scene emission (never suppressed)
      return pScene_m->getDefaultEmission( -rayDirection );
   }

   // camera first hit: local emission is fully kept
   const bool isFirstHit = (0 == lastHit);

   SurfacePoint surfacePoint( *pHitObject, hitPosition );

   radiance = isFirstHit ? surfacePoint.getEmission( rayOrigin, -rayDirection,
      false ) : Vector3f::ZERO();

   // no scattering budget left: keep current emission/sky only
   if( remaining <= 0 )
   {
      return radiance;
   }

   std::size_t entry = 0u;
   if( pDiffusion_m->entryOf( pHitObject, entry ) )
   {
      // the group replaces the local Lambertian response: no entry-local NEE,
      // one non-local move + one exit continuation = one material event
      return radiance + diffusionEvent( *pHitObject, hitPosition, rayDirection,
         random, remaining - 1 );
   }

   // ordinary Lambertian face: emitter sampling plus one cosine-weighted
   // hemisphere continuation. No Russian roulette in the finite mode: the
   // cosine-weighted sample already carries the cos/pi factor with the pi/1
   // cancelation, and the full reflectivity is applied once.
   radiance = radiance + sampleEmitters( rayDirection, surfacePoint, random );
   {
      const Vector3f reflectivity( pHitObject->getReflectivity() );
      if( !reflectivity.isZero() )
      {
         // orient the normal onto the incoming side (no transmission)
         Vector3f normal( pHitObject->getNormal() );
         if( normal.dot( -rayDirection ) < 0.0 ) normal = -normal;

         const Vector3f nextDirection( cosineHemisphereDirection( normal,
            random.getReal64(), random.getReal64() ) );

         radiance = radiance + (reflectivity * traceFinite(
            surfacePoint.getPosition(), nextDirection, random,
            surfacePoint.getHitId(), remaining - 1 ));
      }
   }

   return radiance;
}


Vector3f RayTracer::diffusionEvent
(
   const Triangle& hitTriangle,
   const Vector3f& hitPosition,
   const Vector3f& rayDirection,
   const Random&   random,
   const int       remaining
) const
{
   (void)hitPosition;
   std::size_t entry = 0u;
   if( !pDiffusion_m->entryOf( &hitTriangle, entry ) )
   {
      return Vector3f::ZERO();
   }

   // side of the entry face the light comes from establishes, through the
   // edge-consistent group orientation, the side used on the exit face
   const Vector3f entryNormal( hitTriangle.getNormal() );
   const bool entrySide = entryNormal.dot( -rayDirection ) >= 0.0;

   // sample the exit face
   const DiffusionSample sampled = pDiffusion_m->sample( entry,
      random.getReal64(), random.getReal64(), random.getReal64() );

   const Triangle& exitTriangle = pDiffusion_m->exitTriangle( sampled.face );;

   // exit normal: shared-edge oriented consistency makes front sides agree
   // across the whole connected component, so the entry's side carries over
   // directly (no dot-product comparison, which would fail across folds)
   Vector3f exitNormal( exitTriangle.getNormal() );
   if( !entrySide )
   {
      exitNormal = -exitNormal;
   }

   const Vector3f albedo( pDiffusion_m->albedo( entry ) );

   // direct lighting at the exit
   Vector3f radiance = exitDirectLighting( exitTriangle, sampled.position,
      exitNormal, albedo, random );

   // cosine-weighted continuation from the exit; lastHit ignores only the
   // exit triangle, so the entry face and folded geometry can still occlude
   const Vector3f nextDirection( cosineHemisphereDirection( exitNormal,
      random.getReal64(), random.getReal64() ) );

   radiance = radiance + (albedo * traceFinite( sampled.position,
      nextDirection, random, &exitTriangle, remaining ));

   return radiance;
}


Vector3f RayTracer::exitDirectLighting
(
   const Triangle& exitTriangle,
   const Vector3f& exitPosition,
   const Vector3f& exitNormal,
   const Vector3f& albedo,
   const Random&   random
) const
{
   Vector3f radiance;

   Vector3f        emitterPosition;
   const Triangle* emitterId = 0;
   pScene_m->getEmitter( random, emitterPosition, emitterId );

   if( 0 != emitterId )
   {
      const Vector3f emitDirection(
         (emitterPosition - exitPosition).unitize() );

      // outward shadow ray: the exit's own face is ignored, everything else
      // (including the entry face and folded geometry) can occlude
      const Triangle* pHitObject = 0;
      Vector3f        hitPosition;
      pScene_m->getIntersection( exitPosition, emitDirection, &exitTriangle,
         pHitObject, hitPosition );

      Vector3f emissionIn;
      if( (0 == pHitObject) | (emitterId == pHitObject) )
      {
         emissionIn = SurfacePoint( *emitterId, emitterPosition ).getEmission(
            exitPosition, -emitDirection, true );
      }

      const real64 cosine = exitNormal.dot( emitDirection );
      if( cosine > 0.0 )
      {
         // diffuse BRDF: albedo * cos / pi, emitter count factored in
         radiance = albedo * ( emissionIn * ( cosine / PI ) *
            static_cast<real64>(pScene_m->getEmittersCount()) );
      }
   }

   return radiance;
}
#endif
