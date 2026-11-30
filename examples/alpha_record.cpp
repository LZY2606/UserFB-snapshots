// alpha_record -- generate a small drawing with two shared alpha parameters
// and write out the captured tape (capture.bin) plus a display copy
// (record.ppm).
//
// Built with CANVAS_ITY_ALPHA_CAPTURE so the canvas can record.  Usage:
//     alpha_record <output-directory>

#define CANVAS_ITY_IMPLEMENTATION
#ifndef CANVAS_ITY_ALPHA_CAPTURE
#define CANVAS_ITY_ALPHA_CAPTURE
#endif
#include "src/canvas_ity.hpp"

#include <cmath>
#include <cstdio>
#include <fstream>
#include <string>
#include <vector>

namespace
{

// Convert one linear (not premultiplied) component to display sRGB, then to a
// byte with the canvas's own ordered dither so the result is nonuniform.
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
            double component = image[ pixel * 4 + static_cast< std::size_t >(
                channel ) ];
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
        std::fprintf( stderr, "usage: alpha_record <output-directory>\n" );
        return 2;
    }
    std::string directory = argv[ 1 ];
    int const width = 64;
    int const height = 48;
    canvas_ity::canvas target( width, height );

    // Seed an opaque textured background so the replay has real backdrop
    // values flowing under every later composite.
    std::vector< unsigned char > background(
        static_cast< std::size_t >( width ) * height * 4 );
    for ( int y = 0; y < height; ++y )
        for ( int x = 0; x < width; ++x )
        {
            std::size_t index = static_cast< std::size_t >( y * width + x ) * 4;
            background[ index + 0 ] =
                static_cast< unsigned char >( 40 + ( x * 3 ) % 160 );
            background[ index + 1 ] =
                static_cast< unsigned char >( 60 + ( y * 5 ) % 150 );
            background[ index + 2 ] =
                static_cast< unsigned char >( 90 + ( ( x + y ) * 2 ) % 120 );
            background[ index + 3 ] = 255;
        }
    target.put_image_data( background.data(), width, height, width * 4, 0, 0 );

    std::vector< double > parameters = { 0.35, 0.72 };
    if ( !target.begin_alpha_capture( parameters ) )
        return 1;

    // Parameter 0: a blurred drop shadow and an opaque gradient bar.
    target.set_alpha_parameter( 0 );
    target.shadow_offset_x = 4.0f;
    target.shadow_offset_y = 5.0f;
    target.set_shadow_blur( 3.0f );
    target.set_shadow_color( 0.05f, 0.1f, 0.2f, 0.6f );
    target.set_linear_gradient( canvas_ity::fill_style,
        8.0f, 6.0f, 52.0f, 30.0f );
    target.add_color_stop( canvas_ity::fill_style, 0.0f, 0.9f, 0.2f, 0.2f, 1.0f );
    target.add_color_stop( canvas_ity::fill_style, 1.0f, 0.1f, 0.3f, 0.9f, 0.85f );
    target.fill_rectangle( 8.0f, 6.0f, 34.0f, 24.0f );

    // Parameter 1: a semi-transparent circle and rectangle that overlap it.
    target.set_alpha_parameter( 1 );
    target.set_shadow_color( 0.0f, 0.0f, 0.0f, 0.0f );
    target.set_shadow_blur( 0.0f );
    target.shadow_offset_x = 0.0f;
    target.shadow_offset_y = 0.0f;
    target.set_color( canvas_ity::fill_style, 0.1f, 0.9f, 0.6f, 0.55f );
    target.begin_path();
    target.arc( 36.0f, 26.0f, 16.0f, 0.0f, 6.2831853f, false );
    target.fill();
    target.set_color( canvas_ity::fill_style, 0.95f, 0.6f, 0.05f, 0.7f );
    target.fill_rectangle( 20.0f, 18.0f, 30.0f, 20.0f );

    // Finally an unbound opaque wipe on the left edge: it stays constant.
    target.set_alpha_parameter( -1 );
    target.set_color( canvas_ity::fill_style, 0.85f, 0.85f, 0.9f, 1.0f );
    target.fill_rectangle( 0.0f, 0.0f, 3.0f, 48.0f );

    canvas_ity::AlphaTape tape;
    if ( !target.end_alpha_capture( tape ) )
        return 1;

    std::ofstream capture( ( directory + "/capture.bin" ).c_str(),
                           std::ios::binary );
    if ( !capture )
        return 1;
    tape.save( capture );
    if ( !capture )
        return 1;
    capture.close();

    // The recorded display image, replayed at the original parameters.
    std::vector< double > adjoint(
        static_cast< std::size_t >( width ) * height * 4, 0.0 );
    canvas_ity::AlphaResult result = tape.evaluate( parameters, adjoint );
    if ( !write_ppm( directory + "/record.ppm", tape.width(), tape.height(),
                     result.image ) )
        return 1;

    std::printf( "ALPHA_RECORD_OK %zux%zu writes=%zu shadow=%zu\n",
                 tape.width(), tape.height(), tape.stats().writes,
                 tape.stats().shadow_writes );
    return 0;
}
