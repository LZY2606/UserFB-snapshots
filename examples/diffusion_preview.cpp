/*------------------------------------------------------------------------------

   MiniLight C++ : minimal global illumination renderer
   Non-local surface diffusion preview

   http://www.hxa.name/minilight

   Renders a folded triangle mesh with a SurfaceDiffusion material group and
   writes diffusion.ppm into argv[1] (the output directory). The image comes
   from the real Camera::getFrame diffusion overload.

------------------------------------------------------------------------------*/


#include <cmath>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

#include "Camera.hpp"
#include "Image.hpp"
#include "Random.hpp"
#include "Scene.hpp"
#include "SurfaceDiffusion.hpp"
#include "Vector3f.hpp"


using namespace hxa7241_minilight;


/// helpers --------------------------------------------------------------------

namespace
{
   // append one triangle: coordinates, then reflectivity and emitivity
   void appendTriangle( std::ostringstream& out,
      double x0, double y0, double z0,
      double x1, double y1, double z1,
      double x2, double y2, double z2,
      double r, double g, double b,
      double e0, double e1, double e2 )
   {
      out << '(' << x0 << ' ' << y0 << ' ' << z0 << ") "
          << '(' << x1 << ' ' << y1 << ' ' << z1 << ") "
          << '(' << x2 << ' ' << y2 << ' ' << z2 << ") "
          << '(' << r << ' ' << g << ' ' << b << ") "
          << '(' << e0 << ' ' << e1 << ' ' << e2 << ") ";
   }


   // A folded, connected ribbon: a triangle strip whose vertices alternate
   // between y=0 and y=1, so neighbouring triangles share edges with opposite
   // traversal and the whole strip is one consistently oriented surface. An
   // emitter quad hangs above it.
   std::string buildModel()
   {
      std::ostringstream tris;

      const int strips = 10;

      struct Vertex
      {
         double x, y, z;
      };
      std::vector<Vertex> vertex( 2 * strips + 2 );
      for( int i = 0;  i < static_cast<int>(vertex.size());  ++i )
      {
         vertex[i].x = 0.4 * i;
         vertex[i].y = (i % 2) ? 0.9 : 0.0;
         vertex[i].z = 0.0;
      }

      // ceiling emitter facing down (-y), above the ribbon
      appendTriangle( tris,
         -1.0,3.0,-2.0,  -1.0,3.0,4.0,  5.0,3.0,4.0,
         0.0,0.0,0.0,   8.0,8.0,8.0 );
      appendTriangle( tris,
         -1.0,3.0,-2.0,   5.0,3.0,4.0,  5.0,3.0,-2.0,
         0.0,0.0,0.0,   8.0,8.0,8.0 );

      // alternating-winding strip (all triangles face -z)
      for( int k = 0;  k < strips;  ++k )
      {
         const Vertex& a = (k % 2) ? vertex[k+1] : vertex[k];
         const Vertex& b = (k % 2) ? vertex[k]   : vertex[k+1];
         const Vertex& c = vertex[k+2];
         appendTriangle( tris,
            a.x,a.y,a.z,  b.x,b.y,b.z,  c.x,c.y,c.z,
            0.5,0.5,0.5,   0.0,0.0,0.0 );
      }

      return tris.str();
   }


   // triangle indices of the diffusion group: the emitter occupies 0 and 1,
   // the ribbon is the following `strips` faces
   std::vector<std::size_t> groupFaces( int strips )
   {
      std::vector<std::size_t> faces;
      for( int i = 0;  i < strips;  ++i )
         faces.push_back( 2u + static_cast<std::size_t>(i) );
      return faces;
   }
}


/// entry point ////////////////////////////////////////////////////////////////

int main( int argc, char* argv[] )
{
   try
   {
      if( argc < 2 )
      {
         std::cerr << "usage: diffusion_preview <output-directory>\n";
         return EXIT_FAILURE;
      }

      const std::string outputDirectory( argv[1] );
      const std::string outputPath( outputDirectory + "/diffusion.ppm" );

      // assemble the model: sky/ground, image size, camera, geometry
      std::ostringstream model;
      model << "(2 2 2) (0.4 0.4 0.4)\n";
      model << buildModel();

      std::istringstream modelIn( model.str() );
      modelIn.exceptions( std::ios::failbit | std::ios::badbit );

      const Vector3f eyePosition( 2.0, 1.2, -4.0 );
      Scene scene( modelIn, eyePosition );

      // bind the diffusion material to the connected ribbon
      DiffusionConfig config;
      config.faces = groupFaces( 10 );
      config.length = 0.5;
      config.albedo = Vector3f( 0.55, 0.55, 0.55 );
      config.rowCapacity = 8;

      SurfaceDiffusion diffusion( scene, { config } );

      std::istringstream cameraIn( "(2.0 1.2 -4.0) (0 -0.25 1) 40" );
      std::istringstream imageIn( "160 120" );

      Camera camera( cameraIn );
      Image  image( imageIn );

      // progressive refinement with the finite diffusion depth
      const int iterations = 512;
      Random random;
      for( int frame = 0;  frame < iterations;  ++frame )
      {
         camera.getFrame( scene, random, image, diffusion, 3 );
      }

      // write the P6 PPM through the real tone-mapped formatter
      std::ofstream outFile( outputPath.c_str(), std::ios::binary );
      outFile.exceptions( std::ios::badbit | std::ios::failbit );
      image.getFormatted( outFile, iterations );
      outFile.close();

      std::cout << "wrote " << outputPath << " ("
         << image.getWidth() << 'x' << image.getHeight() << ", "
         << iterations << " iterations, "
         << diffusion.stats().faces << " diffusion faces, "
         << diffusion.stats().coefficients << " sparse coefficients)\n";

      return EXIT_SUCCESS;
   }
   catch( const std::exception& e )
   {
      std::cerr << "diffusion_preview failed: " << e.what() << '\n';
      return EXIT_FAILURE;
   }
}
