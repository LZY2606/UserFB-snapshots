// alpha_record.cpp -- ISC license
//
// Generates a small scene whose vector layers are driven by two shared
// alpha parameters, records the actual pixel composites into an AlphaTape,
// and writes the tape (capture.bin) together with a PPM rendering of the
// recorded image (record.ppm) into the directory given by argv[1].

#define CANVAS_ITY_IMPLEMENTATION
#include "src/canvas_ity.hpp"
#include "src/alpha_tape.hpp"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <string>
#include <vector>

namespace
{

// Linear premultiplied RGBA -> unpremultiplied sRGB byte.  This is the
// documented display mapping shared by both example programs.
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
    return static_cast< unsigned char >(
        0.5 + 255.0 * value );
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
    using namespace canvas_ity;
    if ( argc != 2 )
    {
        std::fprintf( stderr, "usage: %s output-directory\n", argv[ 0 ] );
        return 2;
    }
    std::string directory = argv[ 1 ];
    int const width = 64;
    int const height = 48;

    std::vector< double > const parameters = { 0.8, 0.45 };
    AlphaTape tape;
    {
        canvas c( width, height );
        if ( !c.begin_alpha_capture( parameters ) )
        {
            std::fputs( "begin_alpha_capture failed\n", stderr );
            return 3;
        }

        // First layer: a blurred, offset drop shadow behind a red disc,
        // entirely governed by parameter 0.
        if ( !c.set_alpha_parameter( 0 ) )
            return 4;
        c.set_shadow_color( 0.0f, 0.0f, 0.0f, 0.8f );
        c.shadow_offset_x = 4.0f;
        c.shadow_offset_y = 3.0f;
        c.set_shadow_blur( 2.5f );
        c.set_color( fill_style, 0.9f, 0.1f, 0.1f, 1.0f );
        c.begin_path();
        c.arc( 22.0f, 20.0f, 14.0f, 0.0f, 6.2831853f );
        c.fill();

        // Second layer: a blue-to-green gradient rectangle with its own
        // shadow contribution, governed by parameter 1.
        if ( !c.set_alpha_parameter( 1 ) )
            return 4;
        c.set_linear_gradient( fill_style, 0.0f, 0.0f, 30.0f, 24.0f );
        c.add_color_stop( fill_style, 0.0f, 0.1f, 0.2f, 0.9f, 1.0f );
        c.add_color_stop( fill_style, 1.0f, 0.1f, 0.8f, 0.3f, 1.0f );
        c.set_shadow_color( 0.1f, 0.0f, 0.2f, 0.7f );
        c.shadow_offset_x = -3.0f;
        c.shadow_offset_y = 2.0f;
        c.set_shadow_blur( 1.5f );
        c.begin_path();
        c.rectangle( 26.0f, 14.0f, 30.0f, 22.0f );
        c.fill();

        // Unbound layer: the stored global_alpha stays in charge and is
        // captured as a constant-alpha write.
        if ( !c.set_alpha_parameter( -1 ) )
            return 4;
        c.set_global_alpha( 0.6f );
        c.set_shadow_color( 0.0f, 0.0f, 0.0f, 0.0f );
        c.set_color( fill_style, 0.95f, 0.85f, 0.2f, 1.0f );
        c.begin_path();
        c.arc( 40.0f, 33.0f, 8.0f, 0.0f, 6.2831853f );
        c.fill();

        // A direct pixel replacement (barrier write) followed by a clear,
        // which is an ordinary constant-alpha composite.
        unsigned char tile[ 4 ] = { 200, 220, 255, 255 };
        c.put_image_data( tile, 1, 1, 4, 2, 2 );
        c.clear_rectangle( 54.0f, 38.0f, 8.0f, 8.0f );

        if ( !c.end_alpha_capture( tape ) )
        {
            std::fputs( "end_alpha_capture failed\n", stderr );
            return 5;
        }
    }

    std::ofstream capture( directory + "/capture.bin", std::ios::binary );
    tape.save( capture );
    if ( !capture )
    {
        std::fputs( "failed to write capture.bin\n", stderr );
        return 6;
    }

    std::size_t pixels = tape.width() * tape.height();
    AlphaResult rendered = tape.evaluate(
        tape.parameters(), std::vector< double >( pixels * 4, 1.0 ) );
    write_ppm( directory + "/record.ppm", tape.width(), tape.height(),
               rendered.image );

    std::printf(
        "alpha_record: %zux%zu, %zu parameters, %zu writes\n",
        tape.width(), tape.height(), tape.parameters().size(),
        tape.stats().writes );
    return 0;
}
