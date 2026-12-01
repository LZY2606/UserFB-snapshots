// alpha_target.cpp -- ISC license
//
// Target test suite for the alpha capture and offline tape machinery.  This
// translation unit defines the canvas implementation, registers the three
// required case groups (visibility, writes, transport) through the shared
// task_support/check.h harness, and deliberately provides no main():
// task_support/driver.c drives the registered cases.

#define CANVAS_ITY_IMPLEMENTATION
#include "src/canvas_ity.hpp"
#include "src/alpha_tape.hpp"

// The build (see task_support/run.sh) passes -x c++, so task_support/driver.c
// is compiled as C++; the shared harness therefore uses ordinary C++
// language linkage on both sides.
#include "task_support/check.h"

#include <cmath>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <limits>
#include <memory>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace
{

using canvas_ity::AlphaCaptureData;
using canvas_ity::AlphaRecord;
using canvas_ity::AlphaTape;
using canvas_ity::canvas;
using canvas_ity::fill_style;

double const FORWARD_TOLERANCE = 2.0e-6;

bool near(
    double actual,
    double expected,
    double tolerance )
{
    return std::fabs( actual - expected ) <= tolerance;
}

bool finite_image(
    std::vector< double > const &image )
{
    for ( double value : image )
        if ( !std::isfinite( value ) )
            return false;
    return true;
}

// ---------------------------------------------------------------------------
// Independent premultiplied Porter-Duff reference.  This deliberately uses
// explicit per-operator formulas instead of the library's bit-mask rules so
// that agreement is a real cross-check rather than two copies of one trick.
// ---------------------------------------------------------------------------

struct RefRecord
{
    int kind;
    std::size_t pixel;
    int op;
    int tag;
    double alpha;
    double clip;
    double source[ 4 ];
};

void reference_composite(
    int op,
    double const fore[ 4 ],
    double const back[ 4 ],
    double blend[ 4 ] )
{
    double const fa = fore[ 3 ];
    double const ba = back[ 3 ];
    for ( int channel = 0; channel < 4; ++channel )
    {
        double const f = fore[ channel ];
        double const b = back[ channel ];
        switch ( op )
        {
            case canvas_ity::source_over:
                blend[ channel ] = f + ( 1.0 - fa ) * b; break;
            case canvas_ity::source_copy:
                blend[ channel ] = f; break;
            case canvas_ity::source_in:
                blend[ channel ] = ba * f; break;
            case canvas_ity::source_out:
                blend[ channel ] = ( 1.0 - ba ) * f; break;
            case canvas_ity::source_atop:
                blend[ channel ] = ba * f + ( 1.0 - fa ) * b; break;
            case canvas_ity::destination_over:
                blend[ channel ] = b + ( 1.0 - ba ) * f; break;
            case canvas_ity::destination_in:
                blend[ channel ] = fa * b; break;
            case canvas_ity::destination_out:
                blend[ channel ] = ( 1.0 - fa ) * b; break;
            case canvas_ity::destination_atop:
                // Fa=(1-alpha_b), Fb=alpha_s
                blend[ channel ] =
                    ( 1.0 - ba ) * f + fa * b; break;
            case canvas_ity::lighter:
                blend[ channel ] = f + b; break;
            case canvas_ity::exclusive_or:
                blend[ channel ] =
                    ( 1.0 - ba ) * f + ( 1.0 - fa ) * b; break;
            default:
                blend[ channel ] = 0.0; break;
        }
    }
    if ( blend[ 3 ] > 1.0 )
        blend[ 3 ] = 1.0;
}

void reference_play(
    std::vector< double > const &background,
    std::vector< RefRecord > const &records,
    std::vector< double > const &parameters,
    std::vector< double > &image )
{
    image = background;
    for ( RefRecord const &record : records )
    {
        std::size_t base = record.pixel * 4;
        double back[ 4 ];
        for ( int channel = 0; channel < 4; ++channel )
            back[ channel ] = image[ base + channel ];
        if ( record.kind == 2 )
        {
            for ( int channel = 0; channel < 4; ++channel )
                image[ base + channel ] = record.source[ channel ];
            continue;
        }
        double alpha = record.tag < 0 ? record.alpha :
            parameters[ static_cast< std::size_t >( record.tag ) ];
        double fore[ 4 ];
        for ( int channel = 0; channel < 4; ++channel )
            fore[ channel ] = alpha * record.source[ channel ];
        double blend[ 4 ];
        reference_composite( record.op, fore, back, blend );
        for ( int channel = 0; channel < 4; ++channel )
            image[ base + channel ] =
                record.clip * blend[ channel ] +
                ( 1.0 - record.clip ) * back[ channel ];
    }
}

double reference_loss(
    std::vector< double > const &background,
    std::vector< RefRecord > const &records,
    std::vector< double > const &parameters,
    std::vector< double > const &adjoint )
{
    std::vector< double > image;
    reference_play( background, records, parameters, image );
    double loss = 0.0;
    for ( std::size_t index = 0; index < image.size(); ++index )
        loss += adjoint[ index ] * image[ index ];
    return loss;
}

AlphaTape make_tape(
    std::size_t width,
    std::size_t height,
    std::vector< double > parameters,
    std::vector< double > background,
    std::vector< RefRecord > const &references )
{
    auto data = std::make_shared< AlphaCaptureData >();
    data->width = width;
    data->height = height;
    data->parameters = std::move( parameters );
    data->background = std::move( background );
    data->stats = canvas_ity::AlphaStats{ 0, 0, 0 };
    for ( RefRecord const &reference : references )
    {
        AlphaRecord record;
        record.kind = static_cast< std::uint8_t >( reference.kind );
        record.pixel_index =
            static_cast< std::uint64_t >( reference.pixel );
        record.op = static_cast< std::uint8_t >( reference.op );
        record.tag = static_cast< std::int32_t >( reference.tag );
        record.constant_alpha = reference.alpha;
        record.clip = reference.clip;
        for ( int channel = 0; channel < 4; ++channel )
            record.source[ channel ] = reference.source[ channel ];
        data->records.push_back( record );
        ++data->stats.writes;
        if ( reference.kind == 1 )
            ++data->stats.shadow_writes;
        if ( reference.kind == 2 )
            ++data->stats.barrier_writes;
    }
    return AlphaTape( data );
}

RefRecord composite_record(
    std::size_t pixel,
    int op,
    int tag,
    double alpha,
    double clip,
    double r,
    double g,
    double b,
    double a,
    int kind = 0 )
{
    RefRecord record;
    record.kind = kind;
    record.pixel = pixel;
    record.op = op;
    record.tag = tag;
    record.alpha = alpha;
    record.clip = clip;
    record.source[ 0 ] = r;
    record.source[ 1 ] = g;
    record.source[ 2 ] = b;
    record.source[ 3 ] = a;
    return record;
}

// Weighted loss used for finite differences against a real tape.
double tape_loss(
    AlphaTape const &tape,
    std::vector< double > const &parameters,
    std::vector< double > const &adjoint )
{
    canvas_ity::AlphaResult result =
        tape.evaluate( parameters, adjoint );
    double loss = 0.0;
    for ( std::size_t index = 0; index < result.image.size(); ++index )
        loss += adjoint[ index ] * result.image[ index ];
    return loss;
}

double central_difference(
    AlphaTape const &tape,
    std::vector< double > parameters,
    int index,
    double step,
    std::vector< double > const &adjoint )
{
    std::vector< double > plus = parameters;
    std::vector< double > minus = parameters;
    plus[ index ] += step;
    minus[ index ] -= step;
    return ( tape_loss( tape, plus, adjoint ) -
             tape_loss( tape, minus, adjoint ) ) / ( 2.0 * step );
}

double central_difference_reference(
    std::vector< double > const &background,
    std::vector< RefRecord > const &records,
    std::vector< double > parameters,
    int index,
    double step,
    std::vector< double > const &adjoint )
{
    std::vector< double > plus = parameters;
    std::vector< double > minus = parameters;
    plus[ index ] += step;
    minus[ index ] -= step;
    return ( reference_loss( background, records, plus, adjoint ) -
             reference_loss( background, records, minus, adjoint ) ) /
           ( 2.0 * step );
}

bool gradient_within_contract(
    double analytic,
    double reference )
{
    return std::fabs( analytic - reference ) <=
        3.0e-4 + 3.0e-3 * std::fabs( reference );
}

// ---------------------------------------------------------------------------
// Minimal little-endian parser used to inspect the canonical byte stream.
// ---------------------------------------------------------------------------

struct ParsedRecord
{
    unsigned char kind;
    std::uint64_t pixel;
    unsigned char op;
    std::int32_t tag;
    double alpha;
    double clip;
    double source[ 4 ];
};

struct ParsedTape
{
    std::uint32_t width, height, parameter_count;
    std::uint64_t record_count;
    std::vector< double > background;
    std::vector< double > parameters;
    std::vector< ParsedRecord > records;
};

std::uint64_t read_le(
    std::string const &bytes,
    std::size_t offset,
    std::size_t size )
{
    std::uint64_t value = 0;
    for ( std::size_t index = 0; index < size; ++index )
        value |= static_cast< std::uint64_t >(
            static_cast< unsigned char >( bytes[ offset + index ] ) )
            << ( 8 * index );
    return value;
}

double read_double(
    std::string const &bytes,
    std::size_t offset )
{
    std::uint64_t bits = read_le( bytes, offset, 8 );
    double value;
    std::memcpy( &value, &bits, sizeof( value ) );
    return value;
}

ParsedTape parse_bytes(
    std::string const &bytes )
{
    ParsedTape parsed;
    std::size_t at = 8;
    parsed.width = static_cast< std::uint32_t >( read_le( bytes, at, 4 ) );
    at += 4;
    parsed.height =
        static_cast< std::uint32_t >( read_le( bytes, at, 4 ) );
    at += 4;
    parsed.parameter_count =
        static_cast< std::uint32_t >( read_le( bytes, at, 4 ) );
    at += 4;
    parsed.record_count = read_le( bytes, at, 8 );
    at += 8;
    std::size_t pixels = static_cast< std::size_t >( parsed.width ) *
        parsed.height;
    parsed.background.resize( pixels * 4 );
    for ( double &value : parsed.background )
    {
        value = read_double( bytes, at );
        at += 8;
    }
    parsed.parameters.resize( parsed.parameter_count );
    for ( double &value : parsed.parameters )
    {
        value = read_double( bytes, at );
        at += 8;
    }
    for ( std::uint64_t ordinal = 0; ordinal < parsed.record_count;
          ++ordinal )
    {
        ParsedRecord record;
        record.kind = static_cast< unsigned char >( bytes[ at ] );
        at += 1;
        record.pixel = read_le( bytes, at, 8 );
        at += 8;
        record.op = static_cast< unsigned char >( bytes[ at ] );
        at += 1;
        record.tag = static_cast< std::int32_t >( read_le( bytes, at, 4 ) );
        at += 4;
        record.alpha = read_double( bytes, at );
        at += 8;
        record.clip = read_double( bytes, at );
        at += 8;
        for ( int channel = 0; channel < 4; ++channel )
        {
            record.source[ channel ] = read_double( bytes, at );
            at += 8;
        }
        parsed.records.push_back( record );
    }
    return parsed;
}

std::string save_to_string(
    AlphaTape const &tape )
{
    std::stringstream stream(
        std::ios::in | std::ios::out | std::ios::binary );
    tape.save( stream );
    return stream.str();
}

void write_le(
    std::string &bytes,
    std::uint64_t value,
    std::size_t size )
{
    for ( std::size_t index = 0; index < size; ++index )
        bytes.push_back( static_cast< char >(
            ( value >> ( 8 * index ) ) & 0xffu ) );
}

void write_double(
    std::string &bytes,
    double value )
{
    std::uint64_t bits;
    std::memcpy( &bits, &value, sizeof( bits ) );
    write_le( bytes, bits, 8 );
}

void overwrite_le(
    std::string &bytes,
    std::size_t offset,
    std::uint64_t value,
    std::size_t size )
{
    for ( std::size_t index = 0; index < size; ++index )
        bytes[ offset + index ] = static_cast< char >(
            ( value >> ( 8 * index ) ) & 0xffu );
}

// Hand-built canonical 1x1 tape carrying one replacement record.
std::string minimal_file()
{
    std::string bytes( "ALPHATP1", 8 );
    write_le( bytes, 1, 4 );
    write_le( bytes, 1, 4 );
    write_le( bytes, 0, 4 );
    write_le( bytes, 1, 8 );
    for ( int channel = 0; channel < 4; ++channel )
        write_double( bytes, channel == 3 ? 0.25 : 0.1 );
    bytes.push_back( static_cast< char >( 2 ) );
    write_le( bytes, 0, 8 );
    bytes.push_back( 0 );
    write_le( bytes, static_cast< std::uint64_t >( -1 ), 4 );
    write_double( bytes, 1.0 );
    write_double( bytes, 1.0 );
    write_double( bytes, 0.2 );
    write_double( bytes, 0.3 );
    write_double( bytes, 0.4 );
    write_double( bytes, 0.5 );
    return bytes;
}

bool load_fails(
    std::string const &bytes )
{
    std::stringstream stream(
        bytes, std::ios::in | std::ios::out | std::ios::binary );
    try
    {
        AlphaTape tape = AlphaTape::load( stream );
        (void) tape;
    }
    catch ( std::runtime_error const & )
    {
        return true;
    }
    return false;
}

// ===========================================================================
// visibility group
// ===========================================================================

int visibility_operators()
{
    int const ops[ 11 ] = {
        canvas_ity::source_in, canvas_ity::source_copy,
        canvas_ity::source_out, canvas_ity::destination_in,
        canvas_ity::destination_atop, canvas_ity::lighter,
        canvas_ity::destination_over, canvas_ity::destination_out,
        canvas_ity::source_atop, canvas_ity::source_over,
        canvas_ity::exclusive_or };
    std::vector< double > parameters = { 0.62, 0.31 };
    std::vector< double > background = {
        0.10, 0.20, 0.05, 0.70, 0.00, 0.00, 0.00, 0.00 };
    std::vector< double > adjoint = {
        0.7, -0.4, 1.3, 0.2, -1.1, 0.8, 0.3, -0.6 };
    for ( int op : ops )
    {
        std::vector< RefRecord > records = {
            composite_record( 0, op, 0, 1.0, 0.9,
                              0.3, 0.1, 0.4, 0.8 ),
            composite_record( 1, op, 1, 1.0, 0.55,
                              0.5, 0.2, 0.1, 0.4 ) };
        AlphaTape tape = make_tape(
            2, 1, parameters, background, records );
        canvas_ity::AlphaResult result =
            tape.evaluate( parameters, adjoint );
        TASK_CHECK( finite_image( result.image ) );
        std::vector< double > expected;
        reference_play( background, records, parameters, expected );
        for ( std::size_t index = 0; index < expected.size(); ++index )
            TASK_CHECK( near( result.image[ index ], expected[ index ],
                              FORWARD_TOLERANCE ) );
        for ( int parameter = 0; parameter < 2; ++parameter )
            for ( double step : { 1.0e-3, 1.0e-4 } )
            {
                double numeric = central_difference_reference(
                    background, records, parameters, parameter,
                    step, adjoint );
                double numeric_tape = central_difference(
                    tape, parameters, parameter, step, adjoint );
                TASK_CHECK( gradient_within_contract(
                    result.gradient[ parameter ], numeric ) );
                TASK_CHECK( gradient_within_contract(
                    result.gradient[ parameter ], numeric_tape ) );
            }
    }
    return 0;
}

int visibility_sequence()
{
    std::vector< double > parameters = { 0.4, 0.7, 0.25 };
    std::vector< double > background = {
        0.15, 0.05, 0.25, 0.6, 0.3, 0.3, 0.1, 0.9 };
    std::vector< RefRecord > records = {
        composite_record( 0, canvas_ity::source_over, 0, 1.0, 1.0,
                          0.4, 0.2, 0.3, 0.9 ),
        composite_record( 0, canvas_ity::destination_in, 1, 1.0, 0.8,
                          0.1, 0.6, 0.2, 0.5 ),
        composite_record( 1, canvas_ity::exclusive_or, 2, 1.0, 0.375,
                          0.7, 0.7, 0.1, 0.6 ),
        composite_record( 1, canvas_ity::lighter, 0, 1.0, 1.0,
                          0.05, 0.04, 0.03, 0.2 ),
        composite_record( 0, canvas_ity::source_atop, -1, 0.45, 1.0,
                          0.9, 0.1, 0.1, 0.33 ) };
    std::vector< double > adjoint = {
        1.2, -0.5, 0.4, 0.9, -0.7, 1.1, -1.3, 0.2 };
    AlphaTape tape = make_tape(
        2, 1, parameters, background, records );
    canvas_ity::AlphaResult result =
        tape.evaluate( parameters, adjoint );
    std::vector< double > expected;
    reference_play( background, records, parameters, expected );
    for ( std::size_t index = 0; index < expected.size(); ++index )
        TASK_CHECK( near( result.image[ index ], expected[ index ],
                          FORWARD_TOLERANCE ) );
    for ( int parameter = 0; parameter < 3; ++parameter )
        for ( double step : { 1.0e-3, 1.0e-4 } )
        {
            double numeric = central_difference_reference(
                background, records, parameters, parameter, step,
                adjoint );
            TASK_CHECK( gradient_within_contract(
                result.gradient[ parameter ], numeric ) );
        }
    return 0;
}

int visibility_clip()
{
    std::vector< double > parameters = { 0.5 };
    std::vector< double > background = { 0.2, 0.1, 0.4, 0.8 };
    std::vector< RefRecord > records = {
        composite_record( 0, canvas_ity::source_over, 0, 1.0, 0.0,
                          1.0, 1.0, 1.0, 1.0 ),
        composite_record( 0, canvas_ity::source_over, 0, 1.0, 0.375,
                          0.2, 0.6, 0.3, 0.5 ) };
    AlphaTape tape = make_tape(
        1, 1, parameters, background, records );
    std::vector< double > adjoint = { 1.0, 1.0, 1.0, 1.0 };
    canvas_ity::AlphaResult result =
        tape.evaluate( parameters, adjoint );
    std::vector< double > expected;
    reference_play( background, records, parameters, expected );
    for ( std::size_t index = 0; index < 4; ++index )
        TASK_CHECK( near( result.image[ index ], expected[ index ],
                          FORWARD_TOLERANCE ) );
    for ( double step : { 1.0e-3, 1.0e-4 } )
    {
        double numeric = central_difference_reference(
            background, records, parameters, 0, step, adjoint );
        TASK_CHECK( gradient_within_contract(
            result.gradient[ 0 ], numeric ) );
    }

    // A real canvas clip produces strictly fractional visibility values.
    canvas scene( 4, 4 );
    TASK_CHECK( scene.begin_alpha_capture( { 0.5 } ) );
    scene.begin_path();
    scene.rectangle( 1.5f, 0.0f, 2.5f, 4.0f );
    scene.clip();
    scene.set_alpha_parameter( 0 );
    scene.set_color( fill_style, 0.2f, 0.7f, 0.4f, 1.0f );
    scene.fill_rectangle( 0.0f, 0.0f, 4.0f, 4.0f );
    AlphaTape clipped;
    TASK_CHECK( scene.end_alpha_capture( clipped ) );
    ParsedTape parsed = parse_bytes( save_to_string( clipped ) );
    bool fractional = false;
    for ( ParsedRecord const &record : parsed.records )
        if ( record.clip > 0.0 && record.clip < 1.0 )
            fractional = true;
    TASK_CHECK( fractional );
    return 0;
}

int visibility_zero_reassignment()
{
    // The zero-alpha write must be retained and become able to contribute
    // once a new parameter value is assigned.
    canvas scene( 1, 1 );
    TASK_CHECK( scene.begin_alpha_capture( { 0.0 } ) );
    TASK_CHECK( scene.set_alpha_parameter( 0 ) );
    scene.set_color( fill_style, 1.0f, 1.0f, 1.0f, 1.0f );
    scene.fill_rectangle( 0.0f, 0.0f, 1.0f, 1.0f );
    AlphaTape tape;
    TASK_CHECK( scene.end_alpha_capture( tape ) );
    TASK_CHECK( tape.stats().writes == 1 );
    canvas_ity::AlphaResult invisible =
        tape.evaluate( { 0.0 }, { 1.0, 1.0, 1.0, 1.0 } );
    for ( double value : invisible.image )
        TASK_CHECK( near( value, 0.0, FORWARD_TOLERANCE ) );
    canvas_ity::AlphaResult visible =
        tape.evaluate( { 0.5 }, { 1.0, 1.0, 1.0, 1.0 } );
    for ( std::size_t channel = 0; channel < 3; ++channel )
        TASK_CHECK( near( visible.image[ channel ], 0.5,
                          FORWARD_TOLERANCE ) );
    TASK_CHECK( near( visible.image[ 3 ], 0.5, FORWARD_TOLERANCE ) );
    TASK_CHECK( near( visible.gradient[ 0 ], 4.0, 1.0e-9 ) );
    return 0;
}

int visibility_clamp()
{
    // lighter saturates the alpha: the saturated alpha edge is zero while
    // the RGB edges keep flowing.
    std::vector< double > parameters = { 0.8 };
    std::vector< double > background = { 0.1, 0.2, 0.3, 0.7 };
    std::vector< RefRecord > records = {
        composite_record( 0, canvas_ity::lighter, 0, 1.0, 1.0,
                          0.4, 0.5, 0.6, 0.8 ) };
    AlphaTape tape = make_tape(
        1, 1, parameters, background, records );
    std::vector< double > adjoint = { 1.0, 1.0, 1.0, 1.0 };
    canvas_ity::AlphaResult result =
        tape.evaluate( parameters, adjoint );
    TASK_CHECK( near( result.image[ 3 ], 1.0, FORWARD_TOLERANCE ) );
    double rgb_slope = 0.4 + 0.5 + 0.6;
    TASK_CHECK( near( result.gradient[ 0 ], rgb_slope, 1.0e-9 ) );
    for ( double step : { 1.0e-3, 1.0e-4 } )
    {
        double numeric = central_difference_reference(
            background, records, parameters, 0, step, adjoint );
        TASK_CHECK( gradient_within_contract(
            result.gradient[ 0 ], numeric ) );
    }
    return 0;
}

// ===========================================================================
// writes group
// ===========================================================================

int writes_stats()
{
    canvas scene( 4, 4 );
    TASK_CHECK( scene.begin_alpha_capture( { 0.5, 0.25 } ) );
    scene.set_alpha_parameter( 0 );
    scene.set_color( fill_style, 0.8f, 0.1f, 0.2f, 1.0f );
    scene.fill_rectangle( 0.0f, 0.0f, 2.0f, 2.0f );
    scene.set_alpha_parameter( 1 );
    scene.set_color( fill_style, 0.1f, 0.9f, 0.2f, 1.0f );
    scene.fill_rectangle( 2.0f, 2.0f, 2.0f, 2.0f );
    unsigned char tile[ 4 ] = { 10, 20, 30, 40 };
    scene.set_alpha_parameter( -1 );
    scene.put_image_data( tile, 1, 1, 4, 0, 0 );
    AlphaTape tape;
    TASK_CHECK( scene.end_alpha_capture( tape ) );
    canvas_ity::AlphaStats stats = tape.stats();
    TASK_CHECK( stats.writes == 9 );
    TASK_CHECK( stats.shadow_writes == 0 );
    TASK_CHECK( stats.barrier_writes == 1 );

    // Zero-alpha drawing still records every covered store.
    canvas transparent( 3, 2 );
    TASK_CHECK( transparent.begin_alpha_capture( { 0.0 } ) );
    transparent.set_alpha_parameter( 0 );
    transparent.set_color( fill_style, 1.0f, 0.0f, 0.0f, 1.0f );
    transparent.fill_rectangle( 0.0f, 0.0f, 3.0f, 2.0f );
    AlphaTape blank;
    TASK_CHECK( transparent.end_alpha_capture( blank ) );
    TASK_CHECK( blank.stats().writes == 6 );
    return 0;
}

int writes_unbound()
{
    canvas scene( 1, 1 );
    TASK_CHECK( scene.begin_alpha_capture( { 0.9 } ) );
    scene.set_global_alpha( 0.3f );
    scene.set_color( fill_style, 1.0f, 1.0f, 1.0f, 1.0f );
    scene.fill_rectangle( 0.0f, 0.0f, 1.0f, 1.0f );
    TASK_CHECK( scene.set_alpha_parameter( 0 ) );
    scene.fill_rectangle( 0.0f, 0.0f, 1.0f, 1.0f );
    AlphaTape tape;
    TASK_CHECK( scene.end_alpha_capture( tape ) );
    ParsedTape parsed = parse_bytes( save_to_string( tape ) );
    TASK_CHECK( parsed.records.size() == 2 );
    TASK_CHECK( parsed.records[ 0 ].tag == -1 );
    TASK_CHECK( near( parsed.records[ 0 ].alpha, 0.3, 1.0e-7 ) );
    TASK_CHECK( parsed.records[ 1 ].tag == 0 );
    TASK_CHECK( near( parsed.records[ 1 ].alpha, 0.3, 1.0e-7 ) );

    // Changing the parameter must not move the unbound write; it keeps its
    // recorded constant alpha.
    canvas_ity::AlphaResult at_nine =
        tape.evaluate( { 0.9 }, { 0.0, 0.0, 0.0, 1.0 } );
    canvas_ity::AlphaResult at_one =
        tape.evaluate( { 1.0 }, { 0.0, 0.0, 0.0, 1.0 } );
    TASK_CHECK( at_nine.gradient.size() == 1 );
    // Only the second write carries the parameter edge.
    double expected_alpha = 0.3 + 0.7 * 0.9;
    TASK_CHECK( near( at_nine.image[ 3 ], expected_alpha, 1.0e-6 ) );
    expected_alpha = 0.3 + 0.7 * 1.0;
    TASK_CHECK( near( at_one.image[ 3 ], expected_alpha, 1.0e-6 ) );
    return 0;
}

int writes_clear()
{
    canvas scene( 2, 1 );
    TASK_CHECK( scene.begin_alpha_capture( { 0.6 } ) );
    scene.set_alpha_parameter( 0 );
    scene.set_color( fill_style, 1.0f, 0.0f, 0.0f, 1.0f );
    scene.fill_rectangle( 0.0f, 0.0f, 2.0f, 1.0f );
    // Deliberately keep the binding active: a clear must still record as an
    // unbound constant-alpha operation and must not gain a parameter edge.
    scene.clear_rectangle( 1.0f, 0.0f, 1.0f, 1.0f );
    AlphaTape tape;
    TASK_CHECK( scene.end_alpha_capture( tape ) );
    ParsedTape parsed = parse_bytes( save_to_string( tape ) );
    TASK_CHECK( parsed.records.size() == 3 );
    ParsedRecord const &clear_record = parsed.records[ 2 ];
    TASK_CHECK( clear_record.kind == 0 );
    TASK_CHECK( clear_record.op == canvas_ity::destination_out );
    TASK_CHECK( clear_record.tag == -1 );
    TASK_CHECK( near( clear_record.alpha, 1.0, 1.0e-12 ) );
    TASK_CHECK( tape.stats().barrier_writes == 0 );

    // The fully cleared pixel loses every earlier edge; the untouched pixel
    // keeps the full edge into the shared parameter.
    std::vector< double > adjoint( 8, 1.0 );
    canvas_ity::AlphaResult result =
        tape.evaluate( { 0.6 }, adjoint );
    TASK_CHECK( near( result.image[ 7 ], 0.0, 1.0e-12 ) );
    for ( double step : { 1.0e-3, 1.0e-4 } )
    {
        double numeric =
            central_difference( tape, { 0.6 }, 0, step, adjoint );
        TASK_CHECK( gradient_within_contract(
            result.gradient[ 0 ], numeric ) );
    }

    // A partially clipped clear keeps the old background on the
    // un-cleared fraction, so the old parameter edge survives there.
    canvas partial( 4, 1 );
    TASK_CHECK( partial.begin_alpha_capture( { 0.6 } ) );
    partial.set_alpha_parameter( 0 );
    partial.set_color( fill_style, 1.0f, 1.0f, 1.0f, 1.0f );
    partial.fill_rectangle( 0.0f, 0.0f, 4.0f, 1.0f );
    partial.begin_path();
    partial.rectangle( 1.5f, 0.0f, 2.5f, 1.0f );
    partial.clip();
    partial.set_alpha_parameter( -1 );
    partial.clear_rectangle( 0.0f, 0.0f, 4.0f, 1.0f );
    AlphaTape partial_tape;
    TASK_CHECK( partial.end_alpha_capture( partial_tape ) );
    ParsedTape partial_parsed =
        parse_bytes( save_to_string( partial_tape ) );
    bool fractional_clear = false;
    for ( ParsedRecord const &record : partial_parsed.records )
        if ( record.op == canvas_ity::destination_out &&
             record.clip > 0.0 && record.clip < 1.0 )
            fractional_clear = true;
    TASK_CHECK( fractional_clear );
    std::vector< double > partial_adjoint( 16, 1.0 );
    canvas_ity::AlphaResult partial_result =
        partial_tape.evaluate( { 0.6 }, partial_adjoint );
    TASK_CHECK( std::fabs( partial_result.gradient[ 0 ] ) > 0.1 );
    for ( double step : { 1.0e-3, 1.0e-4 } )
    {
        double numeric = central_difference(
            partial_tape, { 0.6 }, 0, step, partial_adjoint );
        TASK_CHECK( gradient_within_contract(
            partial_result.gradient[ 0 ], numeric ) );
    }
    return 0;
}

int writes_put()
{
    canvas scene( 1, 1 );
    TASK_CHECK( scene.begin_alpha_capture( { 0.6 } ) );
    scene.set_alpha_parameter( 0 );
    scene.set_color( fill_style, 1.0f, 0.0f, 0.0f, 1.0f );
    scene.fill_rectangle( 0.0f, 0.0f, 1.0f, 1.0f );
    unsigned char tile[ 4 ] = { 51, 102, 153, 204 };
    scene.set_alpha_parameter( -1 );
    scene.put_image_data( tile, 1, 1, 4, 0, 0 );
    AlphaTape tape;
    TASK_CHECK( scene.end_alpha_capture( tape ) );
    ParsedTape parsed = parse_bytes( save_to_string( tape ) );
    TASK_CHECK( parsed.records.size() == 2 );
    ParsedRecord const &barrier = parsed.records[ 1 ];
    TASK_CHECK( barrier.kind == 2 );
    TASK_CHECK( barrier.op == 0 && barrier.tag == -1 );
    TASK_CHECK( near( barrier.alpha, 1.0, 1.0e-12 ) );
    TASK_CHECK( near( barrier.clip, 1.0, 1.0e-12 ) );
    TASK_CHECK( tape.stats().barrier_writes == 1 );
    TASK_CHECK( tape.stats().writes == 2 );

    // The replacement is a hard barrier: no parameter edge survives and the
    // stored value is unchanged when the parameter changes.
    std::vector< double > adjoint = { 1.0, 1.0, 1.0, 1.0 };
    canvas_ity::AlphaResult first =
        tape.evaluate( { 0.6 }, adjoint );
    canvas_ity::AlphaResult second =
        tape.evaluate( { 0.2 }, adjoint );
    TASK_CHECK( near( first.gradient[ 0 ], 0.0, 1.0e-12 ) );
    for ( std::size_t index = 0; index < 4; ++index )
        TASK_CHECK( near( first.image[ index ], second.image[ index ],
                          1.0e-15 ) );
    return 0;
}

int writes_brushes()
{
    unsigned char pattern[ 16 ] = {
        255, 0, 0, 255, 0, 255, 0, 255,
        0, 0, 255, 255, 255, 255, 0, 255 };
    canvas scene( 4, 4 );
    TASK_CHECK( scene.begin_alpha_capture( { 0.55, 0.35 } ) );
    scene.set_alpha_parameter( 0 );
    scene.set_linear_gradient( fill_style, 0.0f, 0.0f, 4.0f, 4.0f );
    scene.add_color_stop( fill_style, 0.0f, 1.0f, 0.0f, 0.0f, 1.0f );
    scene.add_color_stop( fill_style, 1.0f, 0.0f, 0.0f, 1.0f, 1.0f );
    scene.fill_rectangle( 0.0f, 0.0f, 4.0f, 4.0f );
    scene.set_alpha_parameter( 1 );
    scene.set_pattern( fill_style, pattern, 2, 2, 8,
                       canvas_ity::repeat );
    scene.fill_rectangle( 0.0f, 0.0f, 4.0f, 4.0f );
    AlphaTape tape;
    TASK_CHECK( scene.end_alpha_capture( tape ) );
    TASK_CHECK( tape.stats().writes >= 32 );
    std::vector< double > parameters = { 0.55, 0.35 };
    std::vector< double > adjoint( 64, 1.0 );
    canvas_ity::AlphaResult result =
        tape.evaluate( parameters, adjoint );
    TASK_CHECK( finite_image( result.image ) );
    for ( int parameter = 0; parameter < 2; ++parameter )
        for ( double step : { 1.0e-3, 1.0e-4 } )
        {
            double numeric = central_difference(
                tape, parameters, parameter, step, adjoint );
            TASK_CHECK( gradient_within_contract(
                result.gradient[ parameter ], numeric ) );
        }

    // draw_image runs through the same recorded composite path.
    canvas pictured( 2, 2 );
    TASK_CHECK( pictured.begin_alpha_capture( { 0.5 } ) );
    pictured.set_alpha_parameter( 0 );
    pictured.draw_image( pattern, 2, 2, 8, 0.0f, 0.0f, 2.0f, 2.0f );
    AlphaTape image_tape;
    TASK_CHECK( pictured.end_alpha_capture( image_tape ) );
    TASK_CHECK( image_tape.stats().writes == 4 );
    canvas_ity::AlphaResult image_result = image_tape.evaluate(
        { 0.5 }, std::vector< double >( 16, 1.0 ) );
    TASK_CHECK( finite_image( image_result.image ) );
    return 0;
}

int writes_shadow()
{
    canvas scene( 4, 4 );
    TASK_CHECK( scene.begin_alpha_capture( { 0.6 } ) );
    scene.set_alpha_parameter( 0 );
    scene.set_shadow_color( 0.0f, 0.0f, 0.0f, 0.8f );
    scene.shadow_offset_x = 1.0f;
    scene.shadow_offset_y = 1.0f;
    scene.set_shadow_blur( 1.5f );
    scene.set_color( fill_style, 0.9f, 0.2f, 0.1f, 1.0f );
    scene.fill_rectangle( 1.0f, 1.0f, 1.0f, 1.0f );
    AlphaTape tape;
    TASK_CHECK( scene.end_alpha_capture( tape ) );
    canvas_ity::AlphaStats stats = tape.stats();
    TASK_CHECK( stats.shadow_writes > 0 );
    TASK_CHECK( stats.writes > stats.shadow_writes );
    ParsedTape parsed = parse_bytes( save_to_string( tape ) );

    // Shadow composites are recorded before the main composites, in order.
    bool saw_main = false;
    bool ordered = true;
    for ( ParsedRecord const &record : parsed.records )
    {
        if ( record.kind == 0 )
            saw_main = true;
        if ( record.kind == 1 && saw_main )
            ordered = false;
    }
    TASK_CHECK( ordered && saw_main );
    for ( ParsedRecord const &record : parsed.records )
        if ( record.kind == 1 )
        {
            TASK_CHECK( record.tag == 0 );
            TASK_CHECK( record.source[ 3 ] > 0.0 );
        }

    std::vector< double > parameters = { 0.6 };
    std::vector< double > adjoint( 64, 1.0 );
    canvas_ity::AlphaResult result =
        tape.evaluate( parameters, adjoint );
    TASK_CHECK( finite_image( result.image ) );
    for ( double step : { 1.0e-3, 1.0e-4 } )
    {
        double numeric = central_difference(
            tape, parameters, 0, step, adjoint );
        TASK_CHECK( gradient_within_contract(
            result.gradient[ 0 ], numeric ) );
    }
    return 0;
}

// ===========================================================================
// transport group
// ===========================================================================

int transport_shared()
{
    // One shared variable drives several primitives, including repeated
    // occlusion of the same pixel and writes to different pixels.
    canvas scene( 3, 1 );
    TASK_CHECK( scene.begin_alpha_capture( { 0.45 } ) );
    TASK_CHECK( scene.set_alpha_parameter( 0 ) );
    scene.set_color( fill_style, 1.0f, 0.0f, 0.0f, 1.0f );
    scene.fill_rectangle( 0.0f, 0.0f, 2.0f, 1.0f );
    scene.set_color( fill_style, 0.0f, 0.0f, 1.0f, 1.0f );
    scene.fill_rectangle( 1.0f, 0.0f, 2.0f, 1.0f );
    scene.set_color( fill_style, 0.0f, 1.0f, 0.0f, 1.0f );
    scene.fill_rectangle( 0.0f, 0.0f, 3.0f, 1.0f );
    AlphaTape tape;
    TASK_CHECK( scene.end_alpha_capture( tape ) );
    TASK_CHECK( tape.stats().writes == 7 );
    std::vector< double > parameters = { 0.45 };
    std::vector< double > adjoint( 12, 1.0 );
    canvas_ity::AlphaResult result =
        tape.evaluate( parameters, adjoint );
    TASK_CHECK( finite_image( result.image ) );
    for ( double step : { 1.0e-3, 1.0e-4 } )
    {
        double numeric = central_difference(
            tape, parameters, 0, step, adjoint );
        TASK_CHECK( gradient_within_contract(
            result.gradient[ 0 ], numeric ) );
    }

    // Hand-built equivalent on one pixel cross-checks the transported
    // derivative through the full occlusion chain.
    std::vector< double > background = { 0.0, 0.0, 0.0, 0.0 };
    std::vector< RefRecord > records = {
        composite_record( 0, canvas_ity::source_over, 0, 1.0, 1.0,
                          1.0, 0.0, 0.0, 1.0 ),
        composite_record( 0, canvas_ity::source_over, 0, 1.0, 1.0,
                          0.0, 0.0, 1.0, 1.0 ),
        composite_record( 0, canvas_ity::source_over, 0, 1.0, 1.0,
                          0.0, 1.0, 0.0, 1.0 ) };
    AlphaTape hand = make_tape(
        1, 1, parameters, background, records );
    canvas_ity::AlphaResult hand_result =
        hand.evaluate( parameters, std::vector< double >( 4, 1.0 ) );
    for ( double step : { 1.0e-3, 1.0e-4 } )
    {
        double numeric = central_difference_reference(
            background, records, parameters, 0, step,
            std::vector< double >( 4, 1.0 ) );
        TASK_CHECK( gradient_within_contract(
            hand_result.gradient[ 0 ], numeric ) );
    }
    return 0;
}

int transport_state()
{
    canvas scene( 2, 1 );
    TASK_CHECK( scene.begin_alpha_capture( { 0.3, 0.7 } ) );
    TASK_CHECK( scene.set_alpha_parameter( 1 ) );
    scene.save();
    scene.set_alpha_parameter( 0 );
    TASK_CHECK( scene.set_alpha_parameter( 5 ) == false );
    TASK_CHECK( scene.set_alpha_parameter( -2 ) == false );
    scene.set_color( fill_style, 1.0f, 1.0f, 1.0f, 1.0f );
    scene.fill_rectangle( 0.0f, 0.0f, 1.0f, 1.0f );
    scene.restore();
    scene.set_color( fill_style, 1.0f, 0.0f, 0.0f, 1.0f );
    scene.fill_rectangle( 1.0f, 0.0f, 1.0f, 1.0f );
    AlphaTape tape;
    TASK_CHECK( scene.end_alpha_capture( tape ) );
    ParsedTape parsed = parse_bytes( save_to_string( tape ) );
    TASK_CHECK( parsed.records[ 0 ].tag == 0 );
    TASK_CHECK( parsed.records[ 1 ].tag == 1 );

    // The session is not stacked: restores beyond the stack are harmless
    // no-ops, and once a session ends a fresh one can start again while any
    // binding change outside a session is rejected.
    scene.restore();
    TASK_CHECK( scene.set_alpha_parameter( 0 ) == false );
    TASK_CHECK( scene.begin_alpha_capture( { 0.5 } ) );
    TASK_CHECK( scene.set_alpha_parameter( 0 ) );
    AlphaTape resumed;
    TASK_CHECK( scene.end_alpha_capture( resumed ) );
    TASK_CHECK( scene.set_alpha_parameter( 0 ) == false );

    // An out-of-range restored tag (saved against a larger array) reverts
    // to unbound.
    canvas reborn( 1, 1 );
    TASK_CHECK( reborn.begin_alpha_capture( { 0.2, 0.4, 0.6 } ) );
    TASK_CHECK( reborn.set_alpha_parameter( 2 ) );
    reborn.save();
    AlphaTape discarded;
    TASK_CHECK( reborn.end_alpha_capture( discarded ) );
    TASK_CHECK( reborn.begin_alpha_capture( { 0.9 } ) );
    reborn.restore();
    reborn.set_color( fill_style, 1.0f, 1.0f, 1.0f, 1.0f );
    reborn.fill_rectangle( 0.0f, 0.0f, 1.0f, 1.0f );
    AlphaTape smaller;
    TASK_CHECK( reborn.end_alpha_capture( smaller ) );
    ParsedTape smaller_parsed = parse_bytes( save_to_string( smaller ) );
    TASK_CHECK( smaller_parsed.records.back().tag == -1 );
    return 0;
}

int transport_lifetime()
{
    AlphaTape tape;
    {
        canvas scene( 2, 2 );
        scene.begin_alpha_capture( { 0.4, 0.8 } );
        scene.set_alpha_parameter( 0 );
        scene.set_color( fill_style, 0.7f, 0.2f, 0.5f, 0.9f );
        scene.fill_rectangle( 0.0f, 0.0f, 2.0f, 2.0f );
        scene.set_alpha_parameter( 1 );
        scene.set_color( fill_style, 0.1f, 0.9f, 0.3f, 0.7f );
        scene.fill_rectangle( 0.5f, 0.5f, 1.5f, 1.5f );
        TASK_CHECK( scene.end_alpha_capture( tape ) );
    }
    std::vector< double > parameters = { 0.4, 0.8 };
    std::vector< double > adjoint( 16, 1.0 );
    canvas_ity::AlphaResult first =
        tape.evaluate( parameters, adjoint );
    TASK_CHECK( finite_image( first.image ) );

    // Copies share immutable storage and survive the original.
    AlphaTape copy = tape;
    canvas_ity::AlphaResult second =
        copy.evaluate( parameters, adjoint );
    for ( std::size_t index = 0; index < first.image.size(); ++index )
        TASK_CHECK( near( first.image[ index ], second.image[ index ],
                          1.0e-15 ) );

    // Serialization works with no canvas alive.
    std::string bytes = save_to_string( tape );
    std::stringstream stream(
        bytes, std::ios::in | std::ios::out | std::ios::binary );
    AlphaTape loaded = AlphaTape::load( stream );
    canvas_ity::AlphaResult third =
        loaded.evaluate( parameters, adjoint );
    for ( std::size_t index = 0; index < first.image.size(); ++index )
        TASK_CHECK( near( first.image[ index ], third.image[ index ],
                          FORWARD_TOLERANCE ) );
    for ( std::size_t index = 0; index < 2; ++index )
        TASK_CHECK( near( first.gradient[ index ],
                          third.gradient[ index ], 1.0e-12 ) );
    return 0;
}

int transport_repeat()
{
    canvas scene( 2, 1 );
    TASK_CHECK( scene.begin_alpha_capture( { 0.35, 0.75 } ) );
    scene.set_alpha_parameter( 0 );
    scene.set_color( fill_style, 1.0f, 0.0f, 0.0f, 1.0f );
    scene.fill_rectangle( 0.0f, 0.0f, 1.0f, 1.0f );
    scene.set_alpha_parameter( 1 );
    scene.set_color( fill_style, 0.0f, 0.0f, 1.0f, 1.0f );
    scene.fill_rectangle( 1.0f, 0.0f, 1.0f, 1.0f );
    AlphaTape tape;
    TASK_CHECK( scene.end_alpha_capture( tape ) );
    std::vector< double > parameters = { 0.35, 0.75 };
    std::vector< double > adjoint_a( 8, 1.0 );
    std::vector< double > adjoint_b = {
        0.5, 0.5, 0.5, 0.5, -1.0, -1.0, -1.0, -1.0 };
    canvas_ity::AlphaResult first =
        tape.evaluate( parameters, adjoint_a );
    for ( int repetition = 0; repetition < 4; ++repetition )
    {
        canvas_ity::AlphaResult again =
            tape.evaluate( parameters, adjoint_a );
        for ( std::size_t index = 0; index < first.image.size(); ++index )
            TASK_CHECK( near( first.image[ index ], again.image[ index ],
                              1.0e-15 ) );
        for ( std::size_t index = 0;
              index < first.gradient.size(); ++index )
            TASK_CHECK( near( first.gradient[ index ],
                              again.gradient[ index ], 1.0e-15 ) );
    }
    // Interleaved evaluations with different adjoints never contaminate
    // one another.
    canvas_ity::AlphaResult other =
        tape.evaluate( { 0.9, 0.1 }, adjoint_b );
    canvas_ity::AlphaResult rechecked =
        tape.evaluate( parameters, adjoint_a );
    for ( std::size_t index = 0; index < first.image.size(); ++index )
        TASK_CHECK( near( first.image[ index ],
                          rechecked.image[ index ], 1.0e-15 ) );
    TASK_CHECK( finite_image( other.image ) );
    TASK_CHECK( tape.stats().writes == 2 );
    return 0;
}

int transport_protocol()
{
    // Round trip of a tape carrying every record kind.
    canvas scene( 2, 1 );
    TASK_CHECK( scene.begin_alpha_capture( { 0.5, 0.25 } ) );
    scene.set_alpha_parameter( 0 );
    scene.set_shadow_color( 0.0f, 0.0f, 0.0f, 0.7f );
    scene.shadow_offset_x = 1.0f;
    scene.set_color( fill_style, 1.0f, 0.0f, 0.0f, 1.0f );
    scene.fill_rectangle( 0.0f, 0.0f, 1.0f, 1.0f );
    scene.set_alpha_parameter( 1 );
    scene.set_color( fill_style, 0.0f, 1.0f, 0.0f, 1.0f );
    scene.fill_rectangle( 1.0f, 0.0f, 1.0f, 1.0f );
    unsigned char tile[ 4 ] = { 1, 2, 3, 4 };
    scene.set_alpha_parameter( -1 );
    scene.put_image_data( tile, 1, 1, 4, 0, 0 );
    AlphaTape tape;
    TASK_CHECK( scene.end_alpha_capture( tape ) );
    std::string bytes = save_to_string( tape );
    TASK_CHECK( !bytes.empty() );
    std::stringstream good(
        bytes, std::ios::in | std::ios::out | std::ios::binary );
    AlphaTape loaded = AlphaTape::load( good );
    TASK_CHECK( loaded.width() == tape.width() );
    TASK_CHECK( loaded.height() == tape.height() );
    TASK_CHECK( loaded.parameters().size() == 2 );
    TASK_CHECK( loaded.stats().writes == tape.stats().writes );
    TASK_CHECK( loaded.stats().shadow_writes ==
                tape.stats().shadow_writes );
    TASK_CHECK( loaded.stats().barrier_writes == 1 );
    std::vector< double > adjoint( 8, 1.0 );
    canvas_ity::AlphaResult original =
        tape.evaluate( tape.parameters(), adjoint );
    canvas_ity::AlphaResult reloaded =
        loaded.evaluate( loaded.parameters(), adjoint );
    for ( std::size_t index = 0; index < original.image.size(); ++index )
        TASK_CHECK( near( original.image[ index ],
                          reloaded.image[ index ], FORWARD_TOLERANCE ) );

    // Hand-built minimal valid file.
    std::string minimal = minimal_file();
    {
        std::stringstream stream(
            minimal, std::ios::in | std::ios::out | std::ios::binary );
        AlphaTape mini = AlphaTape::load( stream );
        TASK_CHECK( mini.width() == 1 && mini.height() == 1 );
        canvas_ity::AlphaResult result = mini.evaluate(
            std::vector< double >(), std::vector< double >( 4, 1.0 ) );
        TASK_CHECK( near( result.image[ 3 ], 0.5, 1.0e-12 ) );
    }

    // Every documented illegal stream must be rejected wholesale.
    TASK_CHECK( load_fails( std::string( "XXXXXXXX", 8 ) +
                            minimal.substr( 8 ) ) );
    TASK_CHECK( load_fails( minimal.substr( 0, minimal.size() - 1 ) ) );
    TASK_CHECK( load_fails( minimal.substr( 0, 20 ) ) );
    TASK_CHECK( load_fails( minimal + std::string( 1, '\x77' ) ) );
    {
        std::string corrupt = minimal;
        std::uint32_t const zero_dim_offset = 8;
        for ( int byte = 0; byte < 4; ++byte )
            corrupt[ zero_dim_offset + byte ] = 0;
        TASK_CHECK( load_fails( corrupt ) );
    }
    {
        // tag 7 with parameter_count 0 (tag lives at byte 70).
        std::string corrupt = minimal;
        overwrite_le( corrupt, 70, 7, 4 );
        TASK_CHECK( load_fails( corrupt ) );
    }
    {
        // pixel index beyond the 1x1 image (field at byte 61).
        std::string corrupt = minimal;
        overwrite_le( corrupt, 61, 99, 8 );
        TASK_CHECK( load_fails( corrupt ) );
    }
    {
        // unknown kind (byte 60) and unsupported operator (byte 69).
        std::string kind_corrupt = minimal;
        kind_corrupt[ 60 ] = 5;
        TASK_CHECK( load_fails( kind_corrupt ) );
        std::string op_corrupt = minimal;
        op_corrupt[ 69 ] = 6;
        TASK_CHECK( load_fails( op_corrupt ) );
    }
    {
        // Non-finite source double (quiet NaN, first source at byte 90).
        std::string corrupt = minimal;
        std::size_t at = 90;
        for ( int byte = 0; byte < 8; ++byte )
            corrupt[ at + byte ] =
                static_cast< char >( byte == 7 ?
                    static_cast< unsigned char >( 0x7f ) : 0xf8 );
        TASK_CHECK( load_fails( corrupt ) );
    }
    {
        // Noncanonical replacement: visibility must be exactly 1 (byte 82).
        std::string corrupt = minimal;
        std::size_t clip_offset = 82;
        double half = 0.5;
        std::uint64_t bits;
        std::memcpy( &bits, &half, sizeof( bits ) );
        for ( int byte = 0; byte < 8; ++byte )
            corrupt[ clip_offset + byte ] = static_cast< char >(
                ( bits >> ( 8 * byte ) ) & 0xffu );
        TASK_CHECK( load_fails( corrupt ) );
    }
    {
        // Declared record count larger than the bytes present (offset 20).
        std::string corrupt = minimal;
        overwrite_le( corrupt, 20, 5, 8 );
        TASK_CHECK( load_fails( corrupt ) );
    }

    // Empty tape and bad evaluation arguments.
    AlphaTape empty;
    TASK_CHECK( empty.width() == 0 && empty.height() == 0 );
    TASK_CHECK( empty.parameters().empty() );
    TASK_CHECK( empty.stats().writes == 0 );
    bool threw = false;
    try { empty.evaluate( {}, {} ); }
    catch ( std::invalid_argument const & ) { threw = true; }
    TASK_CHECK( threw );
    std::stringstream unused;
    threw = false;
    try { empty.save( unused ); }
    catch ( std::runtime_error const & ) { threw = true; }
    TASK_CHECK( threw );
    threw = false;
    try { tape.evaluate( { 0.5 }, adjoint ); }
    catch ( std::invalid_argument const & ) { threw = true; }
    TASK_CHECK( threw );
    threw = false;
    try { tape.evaluate( { 0.5, std::nan( "" ) }, adjoint ); }
    catch ( std::invalid_argument const & ) { threw = true; }
    TASK_CHECK( threw );
    threw = false;
    try { tape.evaluate( { 0.5, 1.5 }, adjoint ); }
    catch ( std::invalid_argument const & ) { threw = true; }
    TASK_CHECK( threw );
    std::vector< double > bad_adjoint = adjoint;
    bad_adjoint[ 0 ] = std::numeric_limits< double >::infinity();
    threw = false;
    try { tape.evaluate( tape.parameters(), bad_adjoint ); }
    catch ( std::invalid_argument const & ) { threw = true; }
    TASK_CHECK( threw );

    // Canvas-side rejection paths leave existing state untouched.
    canvas fresh( 1, 1 );
    TASK_CHECK( fresh.begin_alpha_capture( { 0.5 } ) );
    TASK_CHECK( fresh.begin_alpha_capture( { 0.5 } ) == false );
    TASK_CHECK( fresh.set_alpha_parameter( 9 ) == false );
    TASK_CHECK( fresh.end_alpha_capture( tape ) );
    AlphaTape untouched = tape;
    TASK_CHECK( fresh.end_alpha_capture( tape ) == false );
    TASK_CHECK( tape.stats().writes == untouched.stats().writes );
    canvas guarded( 1, 1 );
    TASK_CHECK( guarded.begin_alpha_capture( { 1.5 } ) == false );
    TASK_CHECK( guarded.begin_alpha_capture(
        { std::nan( "" ) } ) == false );
    TASK_CHECK( guarded.begin_alpha_capture( {} ) );
    TASK_CHECK( guarded.set_alpha_parameter( 0 ) == false );
    TASK_CHECK( guarded.set_alpha_parameter( -1 ) );
    AlphaTape discarded2;
    TASK_CHECK( guarded.end_alpha_capture( discarded2 ) );
    // Unbinding is always legal, even without an active session.
    TASK_CHECK( guarded.set_alpha_parameter( -1 ) );
    TASK_CHECK( guarded.set_alpha_parameter( 0 ) == false );
    return 0;
}

} // namespace

// The C driver looks these symbols up; because the whole target is compiled
// as C++ (-x c++ in run.sh), plain external linkage matches on both sides.
// The explicit extern is required because namespace-scope const otherwise
// gets internal linkage.
extern const struct task_case task_cases[] = {
    { "visibility", "operators", visibility_operators },
    { "visibility", "sequence", visibility_sequence },
    { "visibility", "clip", visibility_clip },
    { "visibility", "zero_reassignment", visibility_zero_reassignment },
    { "visibility", "clamp", visibility_clamp },
    { "writes", "stats", writes_stats },
    { "writes", "unbound", writes_unbound },
    { "writes", "clear", writes_clear },
    { "writes", "put", writes_put },
    { "writes", "brushes", writes_brushes },
    { "writes", "shadow", writes_shadow },
    { "transport", "shared", transport_shared },
    { "transport", "state", transport_state },
    { "transport", "lifetime", transport_lifetime },
    { "transport", "repeat", transport_repeat },
    { "transport", "protocol", transport_protocol }
};

extern const std::size_t task_case_count =
    sizeof( task_cases ) / sizeof( task_cases[ 0 ] );
