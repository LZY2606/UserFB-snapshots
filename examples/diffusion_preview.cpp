/*------------------------------------------------------------------------------

   MiniLight C++ : minimal global illumination renderer

   Diffusion preview: renders a folded triangle grid through the real
   Camera::getFrame diffusion overload and writes diffusion.ppm.

   Usage: diffusion_preview <output-directory>

------------------------------------------------------------------------------*/


#include <cmath>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>

#include "Vector3f.hpp"
#include "Scene.hpp"
#include "Camera.hpp"
#include "Image.hpp"
#include "Random.hpp"
#include "SurfaceDiffusion.hpp"


using namespace hxa7241_minilight;
using namespace hxa7241_graphics;
using namespace hxa7241_general;
using namespace hxa7241;


namespace
{


std::string vectorText( const Vector3f& v )
{
   std::ostringstream out;
   out.precision( 17 );
   out << '(' << v[0] << ' ' << v[1] << ' ' << v[2] << ')';
   return out.str();
}


// A folded strip of quads: two rows sharing a ridge edge, each quad split into
// two mirrored triangles so that every interior edge is a real fold, not a
// coplanar seam.  A large emitting quad hangs above the fold.
std::string makeModel()
{
   std::ostringstream out;
   out.precision( 17 );

   // sky and ground
   out << "(0.35 0.45 0.6) (0.1 0.1 0.1)\n";

   const int columns = 8;
   const double step = 0.55;
   const double ridgeHeight = 0.35;

   // Folded surface: left half rises to the ridge, right half falls away.
   for( int i = 0;  i < columns;  ++i )
   {
      const double x0 = -static_cast<double>( columns ) * step * 0.5 +
         static_cast<double>( i ) * step;
      const double x1 = x0 + step;
      const double r0 = ridgeHeight - std::fabs( x0 ) * 0.06;
      const double r1 = ridgeHeight - std::fabs( x1 ) * 0.06;

      // quad (x0,z0) .. (x1,z1), split along its diagonal
      out << vectorText( Vector3f( x0, r0, -1.0 ) ) << ' '
          << vectorText( Vector3f( x1, r1, -1.0 ) ) << ' '
          << vectorText( Vector3f( x1, r1,  1.0 ) ) << ' '
          << "(0.68 0.68 0.7) (0 0 0)\n";

      out << vectorText( Vector3f( x0, r0, -1.0 ) ) << ' '
          << vectorText( Vector3f( x1, r1,  1.0 ) ) << ' '
          << vectorText( Vector3f( x0, r0,  1.0 ) ) << ' '
          << "(0.68 0.68 0.7) (0 0 0)\n";
   }

   // Emitting quad above the fold, facing down.
   out << "(-1.6 2.4 -1.2) ( 1.6 2.4 -1.2) ( 1.6 2.4 1.2) "
       << "(0.5 0.5 0.5) (6 5.6 5)\n";
   out << "(-1.6 2.4 -1.2) ( 1.6 2.4  1.2) (-1.6 2.4 1.2) "
       << "(0.5 0.5 0.5) (6 5.6 5)\n";

   // one ordinary Lambert blocker to show local transport is still traced
   out << "( 0.0 0.6 -0.05) ( 0.0 0.6 0.05) ( 0.0 1.6 0.0) "
       << "(0.3 0.3 0.3) (0 0 0)\n";

   return out.str();
}


}//namespace




int main
(
   int   argc,
   char* argv[]
)
{
   try
   {
      if( argc < 2 )
      {
         std::cout << "usage: diffusion_preview <output-directory>\n";
         return 1;
      }

      const std::string directory( argv[1] );
      const std::string filePath( directory + "/diffusion.ppm" );

      // Build the scene from the same textual model format.
      std::istringstream model( makeModel() );
      model.exceptions( std::ios::failbit | std::ios::badbit );

      // view: the same eye point seeds the spatial index
      std::istringstream camIn( "(0 3.2 -3.4) (0 -0.55 1) 60" );
      camIn.exceptions( std::ios::failbit | std::ios::badbit );
      const Camera camera( camIn );

      // the scene also carries a diffusion group over every folded face
      const Scene scene( model, camera.getEyePoint() );

      // Every folded-surface triangle forms the diffusion group; the emitter
      // quads and the ordinary blocker are appended after them.
      DiffusionConfig config;
      const std::size_t groupFaces = 2 * 8;   // two triangles per column
      for( std::size_t i = 0;  i < groupFaces;  ++i )
         config.faces.push_back( i );
      config.length = 0.9;
      config.albedo = Vector3f( 0.72, 0.72, 0.74 );
      config.rowCapacity = 12;

      const SurfaceDiffusion diffusion( scene,
         std::vector<DiffusionConfig>( 1, config ) );


      std::istringstream imageIn( "160 120" );
      imageIn.exceptions( std::ios::failbit | std::ios::badbit );
      Image image( imageIn );

      // render several iterations through the real diffusion overload
      Random random;
      const int iterations = 64;
      for( int i = 0;  i < iterations;  ++i )
         camera.getFrame( scene, random, image, diffusion, 4 );

      std::ofstream out( filePath.c_str(), std::ios::binary );
      out.exceptions( std::ios::badbit | std::ios::failbit );

      image.getFormatted( out, iterations * image.getWidth() *
         image.getHeight() );

      out.close();

      std::cout << "wrote " << filePath << " ("
        << image.getWidth() << 'x' << image.getHeight() << ", "
        << iterations << " frames, depth 4)\n";

      return 0;
   }
   catch( const std::exception& e )
   {
      std::cout << "diffusion_preview failed: " << e.what() << '\n';
      return 1;
   }
}
