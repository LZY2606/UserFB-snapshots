// Regression tests for the canvas_ity separable blend modes (color, hue,
// saturation, luminosity).  Each test renders with the library (float,
// premultiplied linear) and compares against an independent double-
// precision reference implementation of the same W3C compositing-and-
// blending model, including the ordered output dither.  The final test
// also writes a small transparent demo image (blend_sample.pam) and
// prints its reference numbers so the result can be compared offline.
#include "task_support/check.h"
#define CANVAS_ITY_IMPLEMENTATION
#include "canvas_ity.hpp"
#include <algorithm>
#include <cmath>
#include <cstdio>

namespace reference
{

struct pixel { double r, g, b, a; };

static double linearized( double value )
{
    return value < 0.04045 ? value / 12.92 :
        std::pow( ( value + 0.055 ) / 1.055, 2.4 );
}

static double delinearized( double value )
{
    return value < 0.0031308 ? 12.92 * value :
        1.055 * std::pow( value, 1.0 / 2.4 ) - 0.055;
}

static double clamped( double value )
{
    return value < 0.0 ? 0.0 : value > 1.0 ? 1.0 : value;
}

// Premultiplied linear pixel from unpremultiplied 8-bit sRGB input.
static pixel from_bytes( int r, int g, int b, int a )
{
    pixel p;
    p.a = a / 255.0;
    p.r = linearized( r / 255.0 ) * p.a;
    p.g = linearized( g / 255.0 ) * p.a;
    p.b = linearized( b / 255.0 ) * p.a;
    return p;
}

// Premultiplied linear pixel from unpremultiplied float sRGB input.
static pixel from_floats( double r, double g, double b, double a )
{
    pixel p;
    p.a = a;
    p.r = linearized( r ) * a;
    p.g = linearized( g ) * a;
    p.b = linearized( b ) * a;
    return p;
}

static double luminosity( pixel c )
{
    return 0.30 * c.r + 0.59 * c.g + 0.11 * c.b;
}

static pixel set_luminosity( pixel c, double target )
{
    double delta = target - luminosity( c );
    c.r += delta; c.g += delta; c.b += delta;
    double low = std::min( c.r, std::min( c.g, c.b ) );
    double high = std::max( c.r, std::max( c.g, c.b ) );
    double lum = luminosity( c );
    if ( low < 0.0 )
    {
        double scale = lum / ( lum - low );
        c.r = lum + ( c.r - lum ) * scale;
        c.g = lum + ( c.g - lum ) * scale;
        c.b = lum + ( c.b - lum ) * scale;
    }
    if ( high > 1.0 )
    {
        double scale = ( 1.0 - lum ) / ( high - lum );
        c.r = lum + ( c.r - lum ) * scale;
        c.g = lum + ( c.g - lum ) * scale;
        c.b = lum + ( c.b - lum ) * scale;
    }
    return c;
}

static pixel set_saturation( pixel c, double target )
{
    double low = std::min( c.r, std::min( c.g, c.b ) );
    double high = std::max( c.r, std::max( c.g, c.b ) );
    double scale = high > low ? target / ( high - low ) : 0.0;
    pixel out = { ( c.r - low ) * scale, ( c.g - low ) * scale,
                  ( c.b - low ) * scale, c.a };
    return out;
}

static double saturation( pixel c )
{
    return ( std::max( c.r, std::max( c.g, c.b ) ) -
             std::min( c.r, std::min( c.g, c.b ) ) );
}

static pixel blend( pixel back, pixel fore, canvas_ity::blend_mode mode )
{
    if ( mode == canvas_ity::color )
        return set_luminosity( fore, luminosity( back ) );
    if ( mode == canvas_ity::hue )
        return set_luminosity(
            set_saturation( fore, saturation( back ) ),
            luminosity( back ) );
    if ( mode == canvas_ity::saturation )
        return set_luminosity(
            set_saturation( back, saturation( fore ) ),
            luminosity( back ) );
    return set_luminosity( back, luminosity( fore ) );
}

// Full pipeline for one pixel: blend, source-over composite, and partial
// clip coverage, all on premultiplied linear values.
static pixel render( pixel back, pixel fore, canvas_ity::blend_mode mode,
                     double visibility )
{
    if ( mode != canvas_ity::normal && fore.a > 0.0 && back.a > 0.0 )
    {
        pixel cs = { fore.r / fore.a, fore.g / fore.a, fore.b / fore.a, 1 };
        pixel cb = { back.r / back.a, back.g / back.a, back.b / back.a, 1 };
        pixel b = blend( cb, cs, mode );
        fore.r = fore.a * ( ( 1.0 - back.a ) * cs.r + back.a * b.r );
        fore.g = fore.a * ( ( 1.0 - back.a ) * cs.g + back.a * b.g );
        fore.b = fore.a * ( ( 1.0 - back.a ) * cs.b + back.a * b.b );
    }
    pixel out;
    out.r = fore.r + ( 1.0 - fore.a ) * back.r;
    out.g = fore.g + ( 1.0 - fore.a ) * back.g;
    out.b = fore.b + ( 1.0 - fore.a ) * back.b;
    out.a = fore.a + ( 1.0 - fore.a ) * back.a;
    if ( out.a > 1.0 )
        out.a = 1.0;
    out.r = visibility * out.r + ( 1.0 - visibility ) * back.r;
    out.g = visibility * out.g + ( 1.0 - visibility ) * back.g;
    out.b = visibility * out.b + ( 1.0 - visibility ) * back.b;
    out.a = visibility * out.a + ( 1.0 - visibility ) * back.a;
    return out;
}

// Expected 8-bit output of a premultiplied linear pixel, including the
// ordered dither that get_image_data applies at canvas position (x, y).
static int output_byte( pixel p, int channel, int x, int y )
{
    static const double bayer[ 4 ][ 4 ] = {
        { 0.03125, 0.53125, 0.15625, 0.65625 },
        { 0.78125, 0.28125, 0.90625, 0.40625 },
        { 0.21875, 0.71875, 0.09375, 0.59375 },
        { 0.96875, 0.46875, 0.84375, 0.34375 } };
    double value = 0.0;
    if ( p.a >= 1.0 / 8160.0 )
    {
        if ( channel == 3 )
            value = clamped( p.a );
        else
        {
            double c = channel == 0 ? p.r : channel == 1 ? p.g : p.b;
            value = delinearized( clamped( c / p.a ) );
        }
    }
    int byte = static_cast< int >( bayer[ y & 3 ][ x & 3 ] + 255.0 * value );
    return byte < 0 ? 0 : byte > 255 ? 255 : byte;
}

}

static int check_pixel( canvas_ity::canvas &canvas, int x, int y,
                        reference::pixel expected )
{
    unsigned char got[ 4 ];
    canvas.get_image_data( got, 1, 1, 4, x, y );
    for ( int channel = 0; channel < 4; ++channel )
    {
        int want = reference::output_byte( expected, channel, x, y );
        int diff = static_cast< int >( got[ channel ] ) - want;
        TASK_CHECK( -1 <= diff && diff <= 1 );
    }
    return 0;
}

// Draw one opaque float-colored pixel over an 8-bit background pixel with
// the given blend mode and check both the drawn and the untouched pixel.
static int check_blend_pair( canvas_ity::blend_mode mode,
                             int back_r, int back_g, int back_b,
                             int keep_r, int keep_g, int keep_b,
                             double fore_r, double fore_g, double fore_b )
{
    canvas_ity::canvas canvas( 2, 1 );
    unsigned char background[ 8 ] = {
        static_cast< unsigned char >( back_r ),
        static_cast< unsigned char >( back_g ),
        static_cast< unsigned char >( back_b ), 255,
        static_cast< unsigned char >( keep_r ),
        static_cast< unsigned char >( keep_g ),
        static_cast< unsigned char >( keep_b ), 255 };
    canvas.put_image_data( background, 2, 1, 8, 0, 0 );
    canvas.global_blend_mode = mode;
    canvas.set_color( canvas_ity::fill_style, static_cast< float >( fore_r ),
                      static_cast< float >( fore_g ),
                      static_cast< float >( fore_b ), 1.0f );
    canvas.fill_rectangle( 0, 0, 1, 1 );
    if ( check_pixel( canvas, 0, 0, reference::render(
            reference::from_bytes( back_r, back_g, back_b, 255 ),
            reference::from_floats( fore_r, fore_g, fore_b, 1.0 ),
            mode, 1.0 ) ) )
        return 1;
    if ( check_pixel( canvas, 1, 0,
            reference::from_bytes( keep_r, keep_g, keep_b, 255 ) ) )
        return 1;
    return 0;
}

static int case_hue()
{
    return check_blend_pair( canvas_ity::hue,
                             51, 128, 204, 200, 60, 90,
                             0.9, 0.3, 0.1 );
}

static int case_color()
{
    return check_blend_pair( canvas_ity::color,
                             200, 60, 90, 51, 128, 204,
                             0.2, 0.8, 0.4 );
}

static int case_saturation()
{
    return check_blend_pair( canvas_ity::saturation,
                             120, 30, 200, 40, 200, 120,
                             0.5, 0.5, 0.9 );
}

static int case_luminosity()
{
    // Bright saturated source over a bright red backdrop forces the
    // out-of-gamut compression in the luminosity adjustment.
    return check_blend_pair( canvas_ity::luminosity,
                             230, 51, 51, 60, 120, 200,
                             1.0, 0.9, 0.1 );
}

static int case_backdrop_alpha()
{
    // Same background RGB with different alphas: the blend color must be
    // interpolated toward the original source as the backdrop fades out.
    canvas_ity::canvas canvas( 3, 1 );
    unsigned char background[ 12 ] = {
        128, 64, 200, 64, 128, 64, 200, 128, 128, 64, 200, 255 };
    canvas.put_image_data( background, 3, 1, 12, 0, 0 );
    canvas.global_blend_mode = canvas_ity::luminosity;
    canvas.set_color( canvas_ity::fill_style, 0.8f, 0.7f, 0.2f, 1.0f );
    canvas.fill_rectangle( 0, 0, 3, 1 );
    int alphas[ 3 ] = { 64, 128, 255 };
    for ( int x = 0; x < 3; ++x )
        if ( check_pixel( canvas, x, 0, reference::render(
                reference::from_bytes( 128, 64, 200, alphas[ x ] ),
                reference::from_floats( 0.8, 0.7, 0.2, 1.0 ),
                canvas_ity::luminosity, 1.0 ) ) )
            return 1;
    return 0;
}

static int case_transparent_texels()
{
    // An image with a transparent texel: the transparent texel has no
    // color and must leave the backdrop pixel untouched.
    canvas_ity::canvas canvas( 2, 1 );
    unsigned char background[ 8 ] = {
        40, 200, 120, 255, 40, 200, 120, 255 };
    canvas.put_image_data( background, 2, 1, 8, 0, 0 );
    canvas.global_blend_mode = canvas_ity::hue;
    unsigned char image[ 8 ] = { 255, 0, 0, 255, 0, 0, 0, 0 };
    canvas.draw_image( image, 2, 1, 8, 0, 0, 2, 1 );
    if ( check_pixel( canvas, 0, 0, reference::render(
            reference::from_bytes( 40, 200, 120, 255 ),
            reference::from_bytes( 255, 0, 0, 255 ),
            canvas_ity::hue, 1.0 ) ) )
        return 1;
    if ( check_pixel( canvas, 1, 0,
            reference::from_bytes( 40, 200, 120, 255 ) ) )
        return 1;
    return 0;
}

static int case_semitransparent_clip()
{
    // A diagonal clip edge gives exactly half coverage on the diagonal
    // pixels; the blended result must be mixed with the backdrop by the
    // clip visibility after compositing.
    canvas_ity::canvas canvas( 4, 4 );
    unsigned char background[ 4 * 4 * 4 ];
    for ( int index = 0; index < 4 * 4; ++index )
    {
        background[ index * 4 + 0 ] = 40;
        background[ index * 4 + 1 ] = 90;
        background[ index * 4 + 2 ] = 160;
        background[ index * 4 + 3 ] = 255;
    }
    canvas.put_image_data( background, 4, 4, 16, 0, 0 );
    canvas.begin_path();
    canvas.move_to( 0, 0 );
    canvas.line_to( 4, 0 );
    canvas.line_to( 0, 4 );
    canvas.close_path();
    canvas.clip();
    canvas.global_blend_mode = canvas_ity::color;
    canvas.set_color( canvas_ity::fill_style, 0.85f, 0.35f, 0.6f, 1.0f );
    canvas.fill_rectangle( 0, 0, 4, 4 );
    reference::pixel back = reference::from_bytes( 40, 90, 160, 255 );
    reference::pixel fore = reference::from_floats( 0.85, 0.35, 0.6, 1.0 );
    if ( check_pixel( canvas, 0, 0, reference::render(
            back, fore, canvas_ity::color, 1.0 ) ) )
        return 1;
    if ( check_pixel( canvas, 1, 2, reference::render(
            back, fore, canvas_ity::color, 0.5 ) ) )
        return 1;
    if ( check_pixel( canvas, 0, 3, reference::render(
            back, fore, canvas_ity::color, 0.5 ) ) )
        return 1;
    if ( check_pixel( canvas, 3, 3, back ) )
        return 1;
    return 0;
}

static int case_default_normal()
{
    // The default blend mode is normal and the stock compositing output
    // is unchanged from the original library.
    canvas_ity::canvas canvas( 6, 2 );
    TASK_CHECK( canvas.global_blend_mode == canvas_ity::normal );
    canvas.set_color( canvas_ity::fill_style, 1, 0, 0, 0.5f );
    canvas.fill_rectangle( 0, 0, 3, 2 );
    canvas.fill_rectangle( 2, 0, 3, 2 );
    unsigned char pixels[ 6 * 2 * 4 ] = {};
    canvas.get_image_data( pixels, 6, 2, 24, 0, 0 );
    TASK_CHECK( pixels[ 0 ] == 255 && pixels[ 3 ] == 127 &&
                pixels[ 11 ] == 191 && pixels[ 19 ] == 127 &&
                pixels[ 23 ] == 0 );
    return 0;
}

static int case_save_restore()
{
    canvas_ity::canvas canvas( 1, 1 );
    TASK_CHECK( canvas.global_blend_mode == canvas_ity::normal );
    canvas.global_blend_mode = canvas_ity::hue;
    canvas.save();
    canvas.global_blend_mode = canvas_ity::luminosity;
    TASK_CHECK( canvas.global_blend_mode == canvas_ity::luminosity );
    canvas.restore();
    TASK_CHECK( canvas.global_blend_mode == canvas_ity::hue );
    canvas.restore();
    TASK_CHECK( canvas.global_blend_mode == canvas_ity::hue );
    unsigned char background[ 4 ] = { 51, 128, 204, 255 };
    canvas.put_image_data( background, 1, 1, 4, 0, 0 );
    canvas.set_color( canvas_ity::fill_style, 0.9f, 0.3f, 0.1f, 1.0f );
    canvas.fill_rectangle( 0, 0, 1, 1 );
    if ( check_pixel( canvas, 0, 0, reference::render(
            reference::from_bytes( 51, 128, 204, 255 ),
            reference::from_floats( 0.9, 0.3, 0.1, 1.0 ),
            canvas_ity::hue, 1.0 ) ) )
        return 1;
    return 0;
}

static int case_clear_and_put()
{
    // put_image_data and clear_rectangle keep their direct-write
    // semantics even while a blend mode is active.
    canvas_ity::canvas canvas( 2, 1 );
    unsigned char background[ 8 ] = {
        200, 30, 60, 255, 200, 30, 60, 255 };
    canvas.put_image_data( background, 2, 1, 8, 0, 0 );
    canvas.global_blend_mode = canvas_ity::color;
    unsigned char pixel[ 4 ] = { 10, 20, 30, 128 };
    canvas.put_image_data( pixel, 1, 1, 4, 0, 0 );
    canvas.clear_rectangle( 1, 0, 1, 1 );
    if ( check_pixel( canvas, 0, 0,
            reference::from_bytes( 10, 20, 30, 128 ) ) )
        return 1;
    reference::pixel empty = { 0.0, 0.0, 0.0, 0.0 };
    if ( check_pixel( canvas, 1, 0, empty ) )
        return 1;
    return 0;
}

static int case_gray_saturation()
{
    // Black and white image texels have zero saturation and no defined
    // hue; blending them must degrade to the backdrop luminosity as a
    // gray, never reading an undefined hue.
    canvas_ity::blend_mode modes[ 2 ] = {
        canvas_ity::saturation, canvas_ity::hue };
    for ( int trial = 0; trial < 2; ++trial )
    {
        canvas_ity::canvas canvas( 2, 1 );
        unsigned char background[ 8 ] = {
            200, 100, 50, 255, 200, 100, 50, 255 };
        canvas.put_image_data( background, 2, 1, 8, 0, 0 );
        canvas.global_blend_mode = modes[ trial ];
        unsigned char image[ 8 ] = { 0, 0, 0, 255, 255, 255, 255, 255 };
        canvas.draw_image( image, 2, 1, 8, 0, 0, 2, 1 );
        int texel[ 2 ] = { 0, 255 };
        for ( int x = 0; x < 2; ++x )
        {
            if ( check_pixel( canvas, x, 0, reference::render(
                    reference::from_bytes( 200, 100, 50, 255 ),
                    reference::from_bytes( texel[ x ], texel[ x ],
                                           texel[ x ], 255 ),
                    modes[ trial ], 1.0 ) ) )
                return 1;
            unsigned char got[ 4 ];
            canvas.get_image_data( got, 1, 1, 4, x, 0 );
            TASK_CHECK( got[ 0 ] == got[ 1 ] && got[ 1 ] == got[ 2 ] );
        }
    }
    return 0;
}

static int case_brush_paths()
{
    // The solid fill, image brush, and shadow paths must all apply the
    // blend mode identically for the same colors.
    float red = 128 / 255.0f;
    float green = 64 / 255.0f;
    float blue = 191 / 255.0f;
    unsigned char background[ 8 ] = {
        90, 140, 200, 255, 90, 140, 200, 255 };
    reference::pixel expected = reference::render(
        reference::from_bytes( 90, 140, 200, 255 ),
        reference::from_bytes( 128, 64, 191, 255 ),
        canvas_ity::luminosity, 1.0 );
    canvas_ity::canvas solid( 1, 1 );
    solid.put_image_data( background, 1, 1, 8, 0, 0 );
    solid.global_blend_mode = canvas_ity::luminosity;
    solid.set_color( canvas_ity::fill_style, red, green, blue, 1.0f );
    solid.fill_rectangle( 0, 0, 1, 1 );
    if ( check_pixel( solid, 0, 0, expected ) )
        return 1;
    canvas_ity::canvas image( 1, 1 );
    image.put_image_data( background, 1, 1, 8, 0, 0 );
    image.global_blend_mode = canvas_ity::luminosity;
    unsigned char texel[ 4 ] = { 128, 64, 191, 255 };
    image.draw_image( texel, 1, 1, 4, 0, 0, 1, 1 );
    if ( check_pixel( image, 0, 0, expected ) )
        return 1;
    canvas_ity::canvas shadowed( 2, 1 );
    shadowed.put_image_data( background, 2, 1, 8, 0, 0 );
    shadowed.global_blend_mode = canvas_ity::luminosity;
    shadowed.set_shadow_color( red, green, blue, 1.0f );
    shadowed.shadow_offset_x = 1.0f;
    shadowed.fill_rectangle( 0, 0, 1, 1 );
    if ( check_pixel( shadowed, 1, 0, expected ) )
        return 1;
    return 0;
}

static int case_sample_image()
{
    // A small demo image with a transparent row, plus printed reference
    // numbers, for offline comparison (blend_sample.pam).
    canvas_ity::canvas canvas( 4, 4 );
    unsigned char background[ 4 * 4 * 4 ];
    for ( int y = 0; y < 4; ++y )
        for ( int x = 0; x < 4; ++x )
        {
            int index = ( y * 4 + x ) * 4;
            background[ index + 0 ] =
                static_cast< unsigned char >( x < 2 ? 60 : 200 );
            background[ index + 1 ] =
                static_cast< unsigned char >( x < 2 ? 120 : 160 );
            background[ index + 2 ] = 60;
            background[ index + 3 ] = 255;
        }
    canvas.put_image_data( background, 4, 4, 16, 0, 0 );
    canvas.global_blend_mode = canvas_ity::hue;
    canvas.set_color( canvas_ity::fill_style, 0.9f, 0.2f, 0.5f, 0.75f );
    canvas.fill_rectangle( 0, 0, 2, 4 );
    canvas.global_blend_mode = canvas_ity::luminosity;
    canvas.set_color( canvas_ity::fill_style, 0.1f, 0.9f, 0.4f, 0.5f );
    canvas.fill_rectangle( 2, 0, 2, 4 );
    canvas.set_color( canvas_ity::fill_style, 0.0f, 0.0f, 0.0f, 1.0f );
    canvas.clear_rectangle( 0, 3, 4, 1 );
    reference::pixel expect_left = reference::render(
        reference::from_bytes( 60, 120, 60, 255 ),
        reference::from_floats( 0.9, 0.2, 0.5, 0.75 ),
        canvas_ity::hue, 1.0 );
    reference::pixel expect_right = reference::render(
        reference::from_bytes( 200, 160, 60, 255 ),
        reference::from_floats( 0.1, 0.9, 0.4, 0.5 ),
        canvas_ity::luminosity, 1.0 );
    reference::pixel expect_clear = { 0.0, 0.0, 0.0, 0.0 };
    if ( check_pixel( canvas, 0, 0, expect_left ) )
        return 1;
    if ( check_pixel( canvas, 3, 0, expect_right ) )
        return 1;
    if ( check_pixel( canvas, 0, 3, expect_clear ) )
        return 1;
    unsigned char image[ 4 * 4 * 4 ];
    canvas.get_image_data( image, 4, 4, 16, 0, 0 );
    char const *path = ".task-build/blend_sample.pam";
    FILE *out = std::fopen( path, "wb" );
    if ( !out )
    {
        path = "blend_sample.pam";
        out = std::fopen( path, "wb" );
    }
    if ( out )
    {
        std::fprintf( out, "P7\nWIDTH 4\nHEIGHT 4\nDEPTH 4\nMAXVAL 255\n"
                      "TUPLTYPE RGB_ALPHA\nENDHDR\n" );
        std::fwrite( image, 1, sizeof image, out );
        std::fclose( out );
        std::printf( "SAMPLE wrote %s\n", path );
    }
    for ( int y = 0; y < 4; ++y )
        for ( int x = 0; x < 4; ++x )
            std::printf( "SAMPLE pixel(%d,%d)=%d,%d,%d,%d\n", x, y,
                         image[ ( y * 4 + x ) * 4 + 0 ],
                         image[ ( y * 4 + x ) * 4 + 1 ],
                         image[ ( y * 4 + x ) * 4 + 2 ],
                         image[ ( y * 4 + x ) * 4 + 3 ] );
    std::printf( "SAMPLE ref(0,0)=%.6f,%.6f,%.6f,%.6f\n",
                 expect_left.r, expect_left.g,
                 expect_left.b, expect_left.a );
    std::printf( "SAMPLE ref(3,0)=%.6f,%.6f,%.6f,%.6f\n",
                 expect_right.r, expect_right.g,
                 expect_right.b, expect_right.a );
    return 0;
}

const struct task_case task_cases[] = {
    { "channels", "hue", case_hue },
    { "channels", "color", case_color },
    { "channels", "saturation", case_saturation },
    { "channels", "luminosity", case_luminosity },
    { "alpha", "backdrop_alpha", case_backdrop_alpha },
    { "alpha", "transparent_texels", case_transparent_texels },
    { "alpha", "semitransparent_clip", case_semitransparent_clip },
    { "compatibility", "default_normal", case_default_normal },
    { "compatibility", "save_restore", case_save_restore },
    { "compatibility", "clear_and_put", case_clear_and_put },
    { "compatibility", "gray_saturation", case_gray_saturation },
    { "compatibility", "brush_paths", case_brush_paths },
    { "compatibility", "sample_image", case_sample_image } };
const size_t task_case_count = sizeof task_cases / sizeof task_cases[ 0 ];
