// alpha_replay.cpp -- ISC license
//
// Rasterizer-free consumer of an alpha tape.  It links only alpha_tape.cpp,
// never includes canvas_ity.hpp, reads capture.bin from the directory given
// by argv[1], replays it under the recorded parameters with an all-ones
// RGBA adjoint, and writes replay.ppm plus the analytic gradients.

#include "src/alpha_tape.hpp"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iomanip>
#include <string>
#include <vector>

namespace
{

// Linear premultiplied RGBA -> unpremultiplied sRGB byte.  Kept identical to
// the recording example so both PPMs share one documented display mapping.
unsigned char to_srgb_byte(
    double linear,
    double alpha )
{
    if ( alpha <= 0.0 )
        return 0;
    double value = linear / alpha;
    value = value < 0.0031308 ? 12.92 * value :
        1.055 * std::pow( value, 1.0 / 2.4 ) - 0.055;
    if ( value < 0.0 )
        value = 0.0;
    if ( value > 1.0 )
        value = 1.0;
    return static_cast< unsigned char >( 0.5 + 255.0 * value );
}

void write_ppm(
    std::string const &path,
    std::size_t width,
    std::size_t height,
    std::vector< double > const &image )
{
    std::ofstream stream( path, std::ios::binary );
    stream << "P6\n" << width << ' ' << height << "\n255\n";
    for ( std::size_t pixel = 0; pixel < width * height; ++pixel )
    {
        double const *rgba = &image[ pixel * 4 ];
        unsigned char bytes[ 3 ] = {
            to_srgb_byte( rgba[ 0 ], rgba[ 3 ] ),
            to_srgb_byte( rgba[ 1 ], rgba[ 3 ] ),
            to_srgb_byte( rgba[ 2 ], rgba[ 3 ] ) };
        stream.write( reinterpret_cast< char * >( bytes ), 3 );
    }
    if ( !stream )
    {
        std::fprintf( stderr, "failed to write %s\n", path.c_str() );
        std::exit( 1 );
    }
}

} // namespace

int main(
    int argc,
    char **argv )
{
    if ( argc != 2 )
    {
        std::fprintf( stderr, "usage: %s input-directory\n", argv[ 0 ] );
        return 2;
    }
    std::string directory = argv[ 1 ];

    canvas_ity::AlphaTape tape;
    {
        std::ifstream capture(
            directory + "/capture.bin", std::ios::binary );
        if ( !capture )
        {
            std::fputs( "failed to open capture.bin\n", stderr );
            return 3;
        }
        tape = canvas_ity::AlphaTape::load( capture );
    }

    std::size_t pixels = tape.width() * tape.height();
    canvas_ity::AlphaResult result = tape.evaluate(
        tape.parameters(), std::vector< double >( pixels * 4, 1.0 ) );

    write_ppm( directory + "/replay.ppm", tape.width(), tape.height(),
               result.image );

    std::ofstream gradients( directory + "/gradients.txt" );
    gradients << std::setprecision( 17 );
    for ( std::size_t index = 0; index < result.gradient.size(); ++index )
    {
        if ( index != 0 )
            gradients << ' ';
        gradients << result.gradient[ index ];
    }
    gradients << '\n';
    if ( !gradients )
    {
        std::fputs( "failed to write gradients.txt\n", stderr );
        return 4;
    }

    std::printf(
        "alpha_replay: %zux%zu, %zu gradients\n",
        tape.width(), tape.height(), result.gradient.size() );
    return 0;
}
