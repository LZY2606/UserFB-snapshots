// alpha_replay -- read a captured tape with the independent module only and
// write a replayed display image (replay.ppm) plus the analytic parameter
// gradient (gradients.txt).
//
// This translation unit deliberately does not include canvas_ity.hpp and does
// not link any rendering code.  Usage:
//     alpha_replay <directory-containing-capture.bin>

#include "src/alpha_tape.hpp"

#include <cmath>
#include <cstdio>
#include <fstream>
#include <iomanip>
#include <string>
#include <vector>

namespace
{

unsigned char to_byte( double linear, int x, int y, int channel )
{
    static double const bayer[ 4 ][ 4 ] = {
        { 0.03125, 0.53125, 0.15625, 0.65625 },
        { 0.78125, 0.28125, 0.90625, 0.40625 },
        { 0.21875, 0.71875, 0.09375, 0.59375 },
        { 0.96875, 0.46875, 0.84375, 0.34375 } };
    double value = linear < 0.0031308 ? 12.92 * linear :
        1.055 * std::pow( linear, 1.0 / 2.4 ) - 0.055;
    value = std::min( std::max( value, 0.0 ), 1.0 );
    double dither = bayer[ ( y + channel ) & 3 ][ x & 3 ];
    double byte = 255.0 * value + dither;
    if ( byte < 0.0 )
        byte = 0.0;
    if ( byte > 255.0 )
        byte = 255.0;
    return static_cast< unsigned char >( byte );
}

bool write_ppm( std::string const &path, std::size_t width, std::size_t height,
                std::vector< double > const &image )
{
    std::ofstream stream( path.c_str(), std::ios::binary );
    if ( !stream )
        return false;
    stream << "P6\n" << width << " " << height << "\n255\n";
    for ( std::size_t pixel = 0; pixel < width * height; ++pixel )
    {
        int x = static_cast< int >( pixel % width );
        int y = static_cast< int >( pixel / width );
        double alpha = image[ pixel * 4 + 3 ];
        for ( int channel = 0; channel < 3; ++channel )
        {
            double component = image[ pixel * 4 +
                static_cast< std::size_t >( channel ) ];
            double linear = alpha > 0.0 ? component / alpha : 0.0;
            char byte = static_cast< char >(
                to_byte( linear, x, y, channel ) );
            stream.write( &byte, 1 );
        }
    }
    return static_cast< bool >( stream );
}

}

int main( int argc, char **argv )
{
    if ( argc != 2 )
    {
        std::fprintf( stderr, "usage: alpha_replay <directory>\n" );
        return 2;
    }
    std::string directory = argv[ 1 ];
    std::ifstream capture( ( directory + "/capture.bin" ).c_str(),
                           std::ios::binary );
    if ( !capture )
        return 1;
    canvas_ity::AlphaTape tape = canvas_ity::AlphaTape::load( capture );
    if ( !capture )
        return 1;

    std::size_t count = tape.width() * tape.height() * 4;
    std::vector< double > adjoint( count, 1.0 );
    canvas_ity::AlphaResult result =
        tape.evaluate( tape.parameters(), adjoint );

    if ( result.image.size() != count )
        return 1;
    if ( !write_ppm( directory + "/replay.ppm", tape.width(), tape.height(),
                     result.image ) )
        return 1;

    std::ofstream gradients( ( directory + "/gradients.txt" ).c_str() );
    if ( !gradients )
        return 1;
    gradients << std::setprecision( 17 );
    for ( std::size_t index = 0; index < result.gradient.size(); ++index )
    {
        if ( !std::isfinite( result.gradient[ index ] ) )
            return 1;
        if ( index )
            gradients << ' ';
        gradients << result.gradient[ index ];
    }
    gradients << '\n';
    if ( !gradients )
        return 1;

    std::printf( "ALPHA_REPLAY_OK %zux%zu parameters=%zu\n",
                 tape.width(), tape.height(), result.gradient.size() );
    return 0;
}
