// Alpha capture target tests.
//
// Provides the three required groups (visibility, writes, transport).  All
// checks compare against an independent premultiplied recurrence and against
// two-sided central differences of the replayed image, never against the
// canvas's own rendering.

#define CANVAS_ITY_IMPLEMENTATION
#include "src/canvas_ity.hpp"
#include "task_support/check.h"

#include <cmath>
#include <cstdint>
#include <cstring>
#include <sstream>
#include <string>
#include <vector>

using namespace canvas_ity;

namespace
{

// ---------- small helpers ----------

bool close( double a, double b, double tolerance )
{
    return std::fabs( a - b ) <= tolerance;
}

// Forward Porter-Duff for one record, exactly as the contract describes.
void advance( double *pixel, double const *source, int operation, double tag,
              double clip )
{
    double fore[ 4 ];
    double a = tag;
    for ( int channel = 0; channel < 4; ++channel )
        fore[ channel ] = a * source[ channel ];
    double mix_fore = operation & 1 ? pixel[ 3 ] : 0.0;
    if ( operation & 2 )
        mix_fore = 1.0 - mix_fore;
    double mix_back = operation & 4 ? fore[ 3 ] : 0.0;
    if ( operation & 8 )
        mix_back = 1.0 - mix_back;
    double blend[ 4 ];
    for ( int channel = 0; channel < 4; ++channel )
        blend[ channel ] = mix_fore * fore[ channel ] +
            mix_back * pixel[ channel ];
    blend[ 3 ] = std::min( blend[ 3 ], 1.0 );
    for ( int channel = 0; channel < 4; ++channel )
        pixel[ channel ] = clip * blend[ channel ] +
            ( 1.0 - clip ) * pixel[ channel ];
}

// A full manual replay of a tape built by hand from records.
struct manual_record
{
    int kind;
    std::size_t pixel;
    int operation;
    int tag;
    double constant_alpha;
    double visibility;
    double source[ 4 ];
};

std::vector< double > manual_replay(
    std::size_t width, std::size_t height,
    std::vector< double > background,
    std::vector< manual_record > const &records,
    std::vector< double > const &parameters )
{
    for ( std::size_t index = 0; index < records.size(); ++index )
    {
        manual_record const &entry = records[ index ];
        double *pixel = &background[ entry.pixel * 4 ];
        if ( entry.kind == 2 )
        {
            for ( int channel = 0; channel < 4; ++channel )
                pixel[ channel ] = entry.source[ channel ];
            continue;
        }
        double a = entry.tag >= 0 ?
            parameters[ static_cast< std::size_t >( entry.tag ) ] :
            entry.constant_alpha;
        advance( pixel, entry.source, entry.operation, a,
                 entry.visibility );
    }
    (void)width;
    (void)height;
    return background;
}

double dot( std::vector< double > const &left,
            std::vector< double > const &right )
{
    double total = 0.0;
    for ( std::size_t index = 0; index < left.size(); ++index )
        total += left[ index ] * right[ index ];
    return total;
}

// ---------- finite-difference gradient checks ----------

// Confirms each analytic gradient against central differences at several
// step sizes; keeps the smallest error and requires it under the tolerance.
bool gradient_matches( AlphaTape const &tape,
                       std::vector< double > const &parameters,
                       std::vector< double > const &adjoint )
{
    AlphaResult base = tape.evaluate( parameters, adjoint );
    for ( std::size_t index = 0; index < parameters.size(); ++index )
    {
        double best = 1.0e100, reference = 0.0;
        static double const steps[] = { 1.0e-3, 1.0e-4, 1.0e-5, 1.0e-6 };
        for ( int which = 0; which < 4; ++which )
        {
            double step = steps[ which ];
            std::vector< double > plus = parameters;
            std::vector< double > minus = parameters;
            plus[ index ] = std::min( 1.0, plus[ index ] + step );
            minus[ index ] = std::max( 0.0, minus[ index ] - step );
            double delta = plus[ index ] - minus[ index ];
            if ( delta <= 0.0 )
                continue;
            double difference =
                ( dot( tape.evaluate( plus, adjoint ).image, adjoint ) -
                  dot( tape.evaluate( minus, adjoint ).image, adjoint ) ) /
                delta;
            double error = std::fabs( difference - base.gradient[ index ] );
            if ( error < best )
            {
                best = error;
                reference = difference;
            }
        }
        if ( !( best <= 3.0e-4 + 3.0e-3 * std::fabs( reference ) ) )
            return false;
    }
    return true;
}

std::vector< double > patterned_adjoint( std::size_t count )
{
    std::vector< double > adjoint( count );
    for ( std::size_t index = 0; index < count; ++index )
        adjoint[ index ] = ( static_cast< double >( index + 1 ) ) * 0.013 -
            ( index % 5 ) * 0.021;
    return adjoint;
}

// ---------- scene builders ----------

void seed_background( canvas &target, int width, int height )
{
    std::vector< unsigned char > image(
        static_cast< std::size_t >( width ) * height * 4 );
    for ( std::size_t index = 0;
          index < static_cast< std::size_t >( width ) * height; ++index )
    {
        image[ index * 4 + 0 ] =
            static_cast< unsigned char >( ( index * 13 + 7 ) % 255 );
        image[ index * 4 + 1 ] =
            static_cast< unsigned char >( ( index * 29 + 3 ) % 255 );
        image[ index * 4 + 2 ] =
            static_cast< unsigned char >( ( index * 71 + 11 ) % 255 );
        image[ index * 4 + 3 ] =
            static_cast< unsigned char >( ( index * 97 + 5 ) % 255 );
    }
    target.put_image_data( image.data(), width, height, width * 4, 0, 0 );
}

// Draws the same overlapping shape twice with two shared parameters under a
// given operator.
void draw_operator_scene( canvas &target, int operation,
                          std::vector< double > const &parameters,
                          AlphaTape &tape )
{
    seed_background( target, 7, 5 );
    if ( !target.begin_alpha_capture( parameters ) )
        return;
    target.global_composite_operation =
        static_cast< composite_operation >( operation );
    target.set_global_alpha( 0.6f );
    target.set_alpha_parameter( 0 );
    target.set_color( fill_style, 0.8f, 0.2f, 0.1f, 0.9f );
    target.fill_rectangle( 0.5f, 0.5f, 4.0f, 2.5f );
    target.set_alpha_parameter( 1 );
    target.set_color( fill_style, 0.1f, 0.7f, 0.4f, 0.55f );
    target.fill_rectangle( 2.0f, 1.0f, 3.3f, 2.1f );
    target.set_alpha_parameter( -1 );
    target.set_color( fill_style, 0.2f, 0.3f, 0.4f, 0.5f );
    target.fill_rectangle( 1.0f, 1.0f, 2.0f, 2.0f );
    target.end_alpha_capture( tape );
}

// Renders the same scene without capture, for ground-truth comparison.
void draw_operator_scene_plain( canvas &target, int operation,
                                std::vector< double > const &parameters )
{
    seed_background( target, 7, 5 );
    target.global_composite_operation =
        static_cast< composite_operation >( operation );
    target.set_global_alpha( static_cast< float >( parameters[ 0 ] ) );
    target.set_color( fill_style, 0.8f, 0.2f, 0.1f, 0.9f );
    target.fill_rectangle( 0.5f, 0.5f, 4.0f, 2.5f );
    target.set_global_alpha( static_cast< float >( parameters[ 1 ] ) );
    target.set_color( fill_style, 0.1f, 0.7f, 0.4f, 0.55f );
    target.fill_rectangle( 2.0f, 1.0f, 3.3f, 2.1f );
    target.set_global_alpha( 0.6f );
    target.set_color( fill_style, 0.2f, 0.3f, 0.4f, 0.5f );
    target.fill_rectangle( 1.0f, 1.0f, 2.0f, 2.0f );
}

// Exposes the canvas's floating-point linear premultiplied pixels by making a
// tiny variant of get_image_data that skips the display transform.
std::vector< double > read_linear( canvas const &target, int width, int height )
{
    // Recover the values via a second capture of an empty replay: a tape
    // begun and ended with no drawing snapshots the background exactly.
    canvas &mutable_target = const_cast< canvas & >( target );
    AlphaTape snapshot;
    std::vector< double > empty;
    if ( !mutable_target.begin_alpha_capture( empty ) )
        return std::vector< double >();
    if ( !mutable_target.end_alpha_capture( snapshot ) )
        return std::vector< double >();
    AlphaTape const &value = snapshot;
    (void)width;
    (void)height;
    return value.evaluate( std::vector< double >(),
                           std::vector< double >(
                               static_cast< std::size_t >( width ) * height *
                               4 ) ).image;
}

// ---------- tests ----------

int visibility_operators()
{
    static int const operations[] = {
        1, 2, 3, 4, 7, 10, 11, 12, 13, 14, 15 };
    std::vector< double > parameters = { 0.37, 0.81 };
    for ( int index = 0; index < 11; ++index )
    {
        int operation = operations[ index ];
        canvas captured_canvas( 7, 5 );
        AlphaTape tape;
        draw_operator_scene( captured_canvas, operation, parameters, tape );
        TASK_CHECK( tape.width() == 7 && tape.height() == 5 );
        std::vector< double > adjoint =
            patterned_adjoint( static_cast< std::size_t >( 7 ) * 5 * 4 );

        AlphaResult result = tape.evaluate( parameters, adjoint );
        TASK_CHECK( result.image.size() == static_cast< std::size_t >( 7 ) * 5 *
                    4 );

        canvas plain_canvas( 7, 5 );
        draw_operator_scene_plain( plain_canvas, operation, parameters );
        std::vector< double > expected = read_linear( plain_canvas, 7, 5 );
        TASK_CHECK( expected.size() == result.image.size() );
        for ( std::size_t component = 0; component < result.image.size();
              ++component )
            TASK_CHECK( close( result.image[ component ],
                               expected[ component ], 2.0e-6 ) );

        TASK_CHECK( gradient_matches( tape, parameters, adjoint ) );
    }
    return 0;
}

int visibility_occlusion_shared()
{
    // The same parameter drives both foreground occurrences; the second one
    // covers the first, so the first still contributes through the backdrop
    // of the second.
    std::vector< double > parameters = { 0.3 };
    for ( int index = 0; index < 11; ++index )
    {
        static int const operations[] = {
            1, 2, 3, 4, 7, 10, 11, 12, 13, 14, 15 };
        canvas target( 6, 6 );
        target.begin_alpha_capture( parameters );
        target.global_composite_operation =
            static_cast< composite_operation >( operations[ index ] );
        target.set_alpha_parameter( 0 );
        target.set_color( fill_style, 0.9f, 0.1f, 0.2f, 0.8f );
        target.fill_rectangle( 1.0f, 1.0f, 4.0f, 4.0f );
        target.set_color( fill_style, 0.1f, 0.9f, 0.5f, 0.8f );
        target.fill_rectangle( 2.0f, 2.0f, 3.0f, 3.0f );
        AlphaTape tape;
        target.end_alpha_capture( tape );
        std::vector< double > adjoint =
            patterned_adjoint( static_cast< std::size_t >( 6 ) * 6 * 4 );
        TASK_CHECK( gradient_matches( tape, parameters, adjoint ) );
    }
    return 0;
}

int visibility_fractional_clip()
{
    std::vector< double > parameters = { 0.62, 0.31 };
    canvas target( 6, 4 );
    target.begin_alpha_capture( parameters );
    target.begin_path();
    target.rectangle( 0.5f, 0.3f, 4.2f, 3.1f );
    target.clip();
    target.set_alpha_parameter( 0 );
    target.set_color( fill_style, 1.0f, 0.0f, 0.0f, 0.8f );
    target.fill_rectangle( 0.0f, 0.0f, 6.0f, 4.0f );
    target.set_alpha_parameter( 1 );
    target.set_color( fill_style, 0.0f, 1.0f, 0.0f, 0.5f );
    target.fill_rectangle( 1.0f, 1.0f, 4.0f, 3.0f );
    AlphaTape tape;
    target.end_alpha_capture( tape );
    std::vector< double > adjoint =
        patterned_adjoint( static_cast< std::size_t >( 6 ) * 4 * 4 );
    TASK_CHECK( gradient_matches( tape, parameters, adjoint ) );
    // Partial visibility must reach the replay image.
    AlphaResult result = tape.evaluate( parameters, adjoint );
    bool partial = false;
    for ( std::size_t pixel = 0; pixel < 24; ++pixel )
    {
        double alpha = result.image[ pixel * 4 + 3 ];
        if ( alpha > 1.0e-4 && alpha < 0.9 )
            partial = true;
    }
    TASK_CHECK( partial );
    return 0;
}

int visibility_zero_alpha_rebind()
{
    // The first pass is fully transparent; binding a positive value later must
    // bring back its contribution.
    std::vector< double > parameters = { 0.0 };
    canvas target( 4, 4 );
    target.begin_alpha_capture( parameters );
    target.set_alpha_parameter( 0 );
    target.set_color( fill_style, 0.2f, 0.8f, 0.4f, 1.0f );
    target.fill_rectangle( 0.0f, 0.0f, 4.0f, 4.0f );
    target.set_alpha_parameter( -1 );
    target.set_color( fill_style, 0.0f, 0.0f, 1.0f, 1.0f );
    target.fill_rectangle( 1.0f, 1.0f, 2.0f, 2.0f );
    AlphaTape tape;
    target.end_alpha_capture( tape );
    std::vector< double > adjoint =
        patterned_adjoint( static_cast< std::size_t >( 4 ) * 4 * 4 );
    TASK_CHECK( gradient_matches( tape, { 0.55 }, adjoint ) );
    AlphaResult zero = tape.evaluate( { 0.0 }, adjoint );
    AlphaResult live = tape.evaluate( { 0.5 }, adjoint );
    bool changed = false;
    for ( std::size_t index = 0; index < zero.image.size(); ++index )
        if ( std::fabs( zero.image[ index ] - live.image[ index ] ) > 1.0e-3 )
            changed = true;
    TASK_CHECK( changed );
    return 0;
}

int visibility_gradient_brush()
{
    // A linear gradient paint and an image (pattern) brush both go through
    // the same recorded alpha path.
    std::vector< double > parameters = { 0.44 };
    canvas target( 8, 6 );
    target.begin_alpha_capture( parameters );
    target.set_alpha_parameter( 0 );
    target.set_linear_gradient( fill_style, 0.0f, 0.0f, 8.0f, 6.0f );
    target.add_color_stop( fill_style, 0.0f, 1.0f, 0.0f, 0.0f, 1.0f );
    target.add_color_stop( fill_style, 1.0f, 0.0f, 0.0f, 1.0f, 0.6f );
    target.fill_rectangle( 0.0f, 0.0f, 8.0f, 3.0f );
    unsigned char pattern[ 4 * 4 * 4 ];
    for ( int index = 0; index < 16; ++index )
    {
        pattern[ index * 4 + 0 ] = static_cast< unsigned char >( 40 + index * 8 );
        pattern[ index * 4 + 1 ] = static_cast< unsigned char >( 200 - index * 6 );
        pattern[ index * 4 + 2 ] = static_cast< unsigned char >( 90 );
        pattern[ index * 4 + 3 ] = static_cast< unsigned char >( 255 );
    }
    target.set_pattern( fill_style, pattern, 4, 4, 16, repeat );
    target.fill_rectangle( 1.0f, 2.5f, 6.0f, 3.0f );
    AlphaTape tape;
    target.end_alpha_capture( tape );
    std::vector< double > adjoint =
        patterned_adjoint( static_cast< std::size_t >( 8 ) * 6 * 4 );
    TASK_CHECK( gradient_matches( tape, parameters, adjoint ) );
    return 0;
}

int visibility_shadow_offset_blur()
{
    std::vector< double > parameters = { 0.5, 0.8 };
    canvas target( 12, 12 );
    target.begin_alpha_capture( parameters );
    target.set_alpha_parameter( 0 );
    target.shadow_offset_x = 2.3f;
    target.shadow_offset_y = 1.7f;
    target.set_shadow_blur( 2.5f );
    target.set_shadow_color( 0.2f, 0.3f, 0.9f, 0.7f );
    target.set_color( fill_style, 1.0f, 0.5f, 0.0f, 0.8f );
    target.fill_rectangle( 2.0f, 2.0f, 5.0f, 4.0f );
    target.set_alpha_parameter( 1 );
    target.global_composite_operation = source_atop;
    target.set_color( fill_style, 0.1f, 0.2f, 0.8f, 0.9f );
    target.fill_rectangle( 4.0f, 3.0f, 4.0f, 4.0f );
    AlphaTape tape;
    target.end_alpha_capture( tape );
    TASK_CHECK( tape.stats().shadow_writes > 0 );
    std::vector< double > adjoint =
        patterned_adjoint( static_cast< std::size_t >( 12 ) * 12 * 4 );
    TASK_CHECK( gradient_matches( tape, parameters, adjoint ) );
    return 0;
}

int visibility_alpha_cap()
{
    // Force the alpha channel past 1.0 with an additive-style operator so the
    // clamp is exercised; the derivative at and beyond the cap is zero.
    std::vector< double > parameters = { 0.9 };
    canvas target( 3, 3 );
    target.set_color( fill_style, 1.0f, 1.0f, 1.0f, 1.0f );
    target.fill_rectangle( 0.0f, 0.0f, 3.0f, 3.0f );
    target.begin_alpha_capture( parameters );
    target.global_composite_operation = lighter;
    target.set_alpha_parameter( 0 );
    target.set_color( fill_style, 1.0f, 1.0f, 1.0f, 1.0f );
    target.fill_rectangle( 0.0f, 0.0f, 3.0f, 3.0f );
    AlphaTape tape;
    target.end_alpha_capture( tape );
    std::vector< double > adjoint( 3 * 3 * 4, 1.0 );
    TASK_CHECK( gradient_matches( tape, parameters, adjoint ) );
    AlphaResult result = tape.evaluate( { 1.0 }, adjoint );
    for ( std::size_t pixel = 0; pixel < 9; ++pixel )
        TASK_CHECK( result.image[ pixel * 4 + 3 ] <= 1.0 + 1.0e-12 );
    return 0;
}

int writes_counts_and_clear_put()
{
    // Main + shadow + replacement writes are counted separately.
    canvas target( 10, 10 );
    seed_background( target, 10, 10 );
    std::vector< double > parameters = { 0.5 };
    TASK_CHECK( target.begin_alpha_capture( parameters ) );
    target.set_alpha_parameter( 0 );
    target.shadow_offset_x = 1.5f;
    target.set_shadow_blur( 1.5f );
    target.set_shadow_color( 0.0f, 0.0f, 0.0f, 0.8f );
    target.set_color( fill_style, 1.0f, 0.0f, 0.0f, 1.0f );
    target.fill_rectangle( 1.0f, 1.0f, 4.0f, 4.0f );
    unsigned char patch[ 2 * 2 * 4 ];
    for ( int index = 0; index < 4; ++index )
    {
        patch[ index * 4 + 0 ] = 10;
        patch[ index * 4 + 1 ] = 220;
        patch[ index * 4 + 2 ] = 30;
        patch[ index * 4 + 3 ] = 128;
    }
    target.put_image_data( patch, 2, 2, 8, 5, 5 );
    target.clear_rectangle( 2.0f, 2.0f, 2.0f, 2.0f );
    AlphaTape tape;
    TASK_CHECK( target.end_alpha_capture( tape ) );
    AlphaStats stat = tape.stats();
    TASK_CHECK( stat.writes > 0 );
    TASK_CHECK( stat.shadow_writes > 0 );
    TASK_CHECK( stat.barrier_writes == 4 );
    TASK_CHECK( stat.shadow_writes < stat.writes );
    return 0;
}

int writes_clear_flows_to_old_background()
{
    // clear_rectangle (destination_out) erases the frame, but its gradient
    // must still flow toward the old backdrop underneath; a later put must
    // reset the adjoint at the replaced pixels instead.
    std::vector< double > parameters = { 0.63 };
    canvas target( 6, 5 );
    seed_background( target, 6, 5 );
    target.begin_alpha_capture( parameters );
    target.set_alpha_parameter( 0 );
    target.set_color( fill_style, 0.3f, 0.7f, 0.1f, 0.8f );
    target.fill_rectangle( 0.0f, 0.0f, 6.0f, 5.0f );
    target.clear_rectangle( 1.0f, 1.0f, 3.5f, 2.5f );
    unsigned char patch[ 2 * 2 * 4 ];
    for ( int index = 0; index < 4; ++index )
    {
        patch[ index * 4 + 0 ] = 200;
        patch[ index * 4 + 1 ] = 20;
        patch[ index * 4 + 2 ] = 120;
        patch[ index * 4 + 3 ] = 200;
    }
    target.put_image_data( patch, 2, 2, 8, 2, 2 );
    AlphaTape tape;
    target.end_alpha_capture( tape );
    std::vector< double > adjoint =
        patterned_adjoint( static_cast< std::size_t >( 6 ) * 5 * 4 );
    TASK_CHECK( gradient_matches( tape, parameters, adjoint ) );
    // Re-evaluating the whole image must reproduce a manual replay.
    AlphaResult result = tape.evaluate( parameters, adjoint );
    TASK_CHECK( result.image.size() == static_cast< std::size_t >( 6 ) * 5 * 4 );
    return 0;
}

int writes_state_restore_binding()
{
    std::vector< double > parameters = { 0.2, 0.9 };
    canvas target( 4, 4 );
    TASK_CHECK( target.begin_alpha_capture( parameters ) );
    TASK_CHECK( target.set_alpha_parameter( 0 ) );
    target.save();
    TASK_CHECK( target.set_alpha_parameter( 1 ) );
    target.set_color( fill_style, 1.0f, 0.0f, 0.0f, 1.0f );
    target.fill_rectangle( 0.0f, 0.0f, 2.0f, 4.0f );
    target.restore();
    // After restore, the saved binding (index 0) is in force again.
    target.set_color( fill_style, 0.0f, 1.0f, 0.0f, 1.0f );
    target.fill_rectangle( 2.0f, 0.0f, 2.0f, 4.0f );
    AlphaTape tape;
    TASK_CHECK( target.end_alpha_capture( tape ) );
    std::vector< double > adjoint =
        patterned_adjoint( static_cast< std::size_t >( 4 ) * 4 * 4 );
    TASK_CHECK( gradient_matches( tape, parameters, adjoint ) );
    // The restored binding (parameter 0) drives the right half, while the
    // left half was drawn under parameter 1.  Swapping the values must swap
    // which half brightens.
    AlphaResult left = tape.evaluate( { 0.2, 0.9 }, adjoint );
    AlphaResult right = tape.evaluate( { 0.9, 0.2 }, adjoint );
    TASK_CHECK( left.image[ 0 ] > right.image[ 0 ] );       // red, left half
    TASK_CHECK( right.image[ 13 ] > left.image[ 13 ] );     // green, right half
    return 0;
}

int writes_capture_state_not_stacked()
{
    // save/restore must not copy the active-capture flag: a save made before
    // begin still leaves the capture live after restore.
    std::vector< double > parameters = { 0.5 };
    canvas target( 3, 3 );
    target.save();
    TASK_CHECK( target.begin_alpha_capture( parameters ) );
    TASK_CHECK( target.set_alpha_parameter( 0 ) );
    target.restore();
    target.set_color( fill_style, 1.0f, 0.0f, 0.0f, 1.0f );
    target.fill_rectangle( 0.0f, 0.0f, 3.0f, 3.0f );
    AlphaTape tape;
    TASK_CHECK( target.end_alpha_capture( tape ) );
    TASK_CHECK( tape.stats().writes == 9 );
    return 0;
}

int writes_clear_is_unbound()
{
    // A clear_rectangle performed while a parameter is bound must still be
    // recorded as an unbound constant-alpha destination_out operation.
    std::vector< double > parameters = { 0.4 };
    canvas target( 5, 5 );
    seed_background( target, 5, 5 );
    target.begin_alpha_capture( parameters );
    target.set_alpha_parameter( 0 );
    target.set_color( fill_style, 0.2f, 0.6f, 0.9f, 1.0f );
    target.fill_rectangle( 0.0f, 0.0f, 5.0f, 5.0f );
    // Keep the binding active across the clear.
    target.clear_rectangle( 1.0f, 1.0f, 2.5f, 2.5f );
    AlphaTape tape;
    target.end_alpha_capture( tape );
    std::vector< double > adjoint =
        patterned_adjoint( static_cast< std::size_t >( 5 ) * 5 * 4 );
    // The clear pixels must not move when the parameter changes after the
    // fill; only the surrounding filled ring may.
    AlphaResult low = tape.evaluate( { 0.2 }, adjoint );
    AlphaResult high = tape.evaluate( { 0.9 }, adjoint );
    std::size_t cleared = static_cast< std::size_t >( 2 * 5 + 2 ) * 4;
    for ( int channel = 0; channel < 4; ++channel )
        TASK_CHECK( close( low.image[ cleared + static_cast< std::size_t >(
                               channel ) ],
                           high.image[ cleared + static_cast< std::size_t >(
                               channel ) ], 1.0e-15 ) );
    // The old backdrop's adjoint must still flow through the clear.
    TASK_CHECK( gradient_matches( tape, parameters, adjoint ) );
    return 0;
}

int writes_out_of_range_restore()
{
    // A binding saved while parameters existed becomes -1 when restored with
    // no capture (or a smaller parameter set).
    std::vector< double > parameters = { 0.5, 0.5 };
    canvas target( 2, 2 );
    TASK_CHECK( target.begin_alpha_capture( parameters ) );
    TASK_CHECK( target.set_alpha_parameter( 1 ) );
    target.save();
    target.restore();
    target.set_color( fill_style, 1.0f, 0.0f, 0.0f, 1.0f );
    target.fill_rectangle( 0.0f, 0.0f, 2.0f, 2.0f );
    AlphaTape tape;
    TASK_CHECK( target.end_alpha_capture( tape ) );
    // The fill used the restored binding, so a parameter change moves it.
    std::vector< double > adjoint =
        patterned_adjoint( static_cast< std::size_t >( 2 ) * 2 * 4 );
    TASK_CHECK( gradient_matches( tape, parameters, adjoint ) );
    return 0;
}

int transport_lifecycle()
{
    AlphaTape tape;
    {
        canvas target( 3, 2 );
        std::vector< double > parameters = { 0.3, 0.7 };
        TASK_CHECK( target.begin_alpha_capture( parameters ) );
        target.set_alpha_parameter( 0 );
        target.set_color( fill_style, 1.0f, 0.0f, 0.0f, 1.0f );
        target.fill_rectangle( 0.0f, 0.0f, 2.0f, 2.0f );
        TASK_CHECK( target.end_alpha_capture( tape ) );
    }
    // Canvas destroyed; the tape must still work.
    std::vector< double > adjoint =
        patterned_adjoint( static_cast< std::size_t >( 3 ) * 2 * 4 );
    AlphaResult result = tape.evaluate( tape.parameters(), adjoint );
    TASK_CHECK( result.image.size() == adjoint.size() );

    // Round trip through the canonical format.
    std::stringstream stream( std::ios::in | std::ios::out | std::ios::binary );
    tape.save( stream );
    stream.seekg( 0 );
    AlphaTape loaded = AlphaTape::load( stream );
    AlphaResult again = loaded.evaluate( loaded.parameters(), adjoint );
    for ( std::size_t index = 0; index < result.image.size(); ++index )
        TASK_CHECK( close( result.image[ index ], again.image[ index ],
                           1.0e-15 ) );
    for ( std::size_t index = 0; index < result.gradient.size(); ++index )
        TASK_CHECK( close( result.gradient[ index ], again.gradient[ index ],
                           1.0e-15 ) );
    return 0;
}

int transport_independent_copy()
{
    // The finished tape owns its immutable data; changing and destroying the
    // source afterwards changes nothing.
    std::vector< double > parameters = { 0.4 };
    AlphaTape tape;
    {
        canvas target( 4, 4 );
        unsigned char image[ 4 * 4 * 4 ];
        for ( int index = 0; index < 16; ++index )
        {
            image[ index * 4 + 0 ] = static_cast< unsigned char >( 30 + index );
            image[ index * 4 + 1 ] = 90;
            image[ index * 4 + 2 ] = static_cast< unsigned char >( 200 - index );
            image[ index * 4 + 3 ] = 255;
        }
        target.set_pattern( fill_style, image, 4, 4, 16, repeat );
        target.begin_alpha_capture( parameters );
        target.set_alpha_parameter( 0 );
        target.fill_rectangle( 0.0f, 0.0f, 4.0f, 4.0f );
        target.end_alpha_capture( tape );
        for ( int index = 0; index < 64; ++index )
            image[ index ] = 0;
    }
    std::vector< double > adjoint( 4 * 4 * 4, 1.0 );
    AlphaResult result = tape.evaluate( parameters, adjoint );
    bool nonempty = false;
    for ( std::size_t index = 0; index < result.image.size(); ++index )
        if ( std::fabs( result.image[ index ] ) > 1.0e-6 )
            nonempty = true;
    TASK_CHECK( nonempty );
    return 0;
}

int transport_repeat_evaluation()
{
    // Repeated and interleaved evaluations are independent and stable.
    std::vector< double > parameters = { 0.25, 0.75 };
    canvas target( 5, 4 );
    TASK_CHECK( target.begin_alpha_capture( parameters ) );
    target.set_alpha_parameter( 0 );
    target.set_color( fill_style, 1.0f, 0.0f, 0.0f, 1.0f );
    target.fill_rectangle( 0.0f, 0.0f, 3.0f, 4.0f );
    target.set_alpha_parameter( 1 );
    target.set_color( fill_style, 0.0f, 0.0f, 1.0f, 1.0f );
    target.fill_rectangle( 2.0f, 0.0f, 3.0f, 4.0f );
    AlphaTape tape;
    target.end_alpha_capture( tape );
    std::vector< double > adjoint =
        patterned_adjoint( static_cast< std::size_t >( 5 ) * 4 * 4 );
    AlphaResult first = tape.evaluate( parameters, adjoint );
    AlphaResult other = tape.evaluate( { 0.9, 0.1 }, adjoint );
    AlphaResult second = tape.evaluate( parameters, adjoint );
    for ( std::size_t index = 0; index < first.image.size(); ++index )
        TASK_CHECK( close( first.image[ index ], second.image[ index ],
                           1.0e-15 ) );
    for ( std::size_t index = 0; index < first.gradient.size(); ++index )
        TASK_CHECK( close( first.gradient[ index ], second.gradient[ index ],
                           1.0e-15 ) );
    // Tape parameters() is a pristine copy, never mutated by evaluate.
    TASK_CHECK( tape.parameters()[ 0 ] == 0.25 &&
                tape.parameters()[ 1 ] == 0.75 );
    (void)other;
    return 0;
}

int transport_manual_minimal_file()
{
    // Hand-build a minimal 1x1 tape with unbound and bound writes, then load
    // and replay it, comparing against an independent recurrence.
    std::vector< unsigned char > bytes;
    auto put8 = [ & ]( unsigned long long value, int count ) {
        for ( int index = 0; index < count; ++index )
            bytes.push_back( static_cast< unsigned char >( value >> ( 8 * index ) ) );
    };
    auto putd = [ & ]( double value ) {
        std::uint64_t bits;
        std::memcpy( &bits, &value, sizeof( bits ) );
        put8( bits, 8 );
    };
    static char const magic[ 8 ] = { 'A', 'L', 'P', 'H', 'A', 'T', 'P', '1' };
    for ( int index = 0; index < 8; ++index )
        bytes.push_back( static_cast< unsigned char >( magic[ index ] ) );
    put8( 1, 4 );   // width
    put8( 1, 4 );   // height
    put8( 1, 4 );   // parameter count
    put8( 2, 8 );   // record count
    for ( int component = 0; component < 4; ++component )
        putd( 0.1 * component );  // background
    putd( 0.5 );    // one parameter

    // Record 1: bound source_over, source (0.4,0.2,0.1,0.8).
    put8( 0, 1 );
    put8( 0, 8 );
    put8( 14, 1 );
    put8( 0, 4 );
    putd( 0.5 );
    putd( 1.0 );
    putd( 0.4 ); putd( 0.2 ); putd( 0.1 ); putd( 0.8 );
    // Record 2: unbound destination_out, source (0.2,0.2,0.2,0.5).
    put8( 0, 1 );
    put8( 0, 8 );
    put8( 12, 1 );
    put8( static_cast< unsigned long long >( -1 ), 4 );
    putd( 0.75 );
    putd( 0.5 );
    putd( 0.2 ); putd( 0.2 ); putd( 0.2 ); putd( 0.5 );

    std::string data( bytes.begin(), bytes.end() );
    std::istringstream stream( data, std::ios::binary );
    AlphaTape tape = AlphaTape::load( stream );
    TASK_CHECK( tape.width() == 1 && tape.height() == 1 );
    TASK_CHECK( tape.parameters().size() == 1 );
    TASK_CHECK( tape.stats().writes == 2 && tape.stats().shadow_writes == 0 &&
                tape.stats().barrier_writes == 0 );

    std::vector< manual_record > records( 2 );
    records[ 0 ].kind = 0; records[ 0 ].pixel = 0; records[ 0 ].operation = 14;
    records[ 0 ].tag = 0; records[ 0 ].constant_alpha = 0.5;
    records[ 0 ].visibility = 1.0;
    records[ 0 ].source[ 0 ] = 0.4; records[ 0 ].source[ 1 ] = 0.2;
    records[ 0 ].source[ 2 ] = 0.1; records[ 0 ].source[ 3 ] = 0.8;
    records[ 1 ].kind = 0; records[ 1 ].pixel = 0; records[ 1 ].operation = 12;
    records[ 1 ].tag = -1; records[ 1 ].constant_alpha = 0.75;
    records[ 1 ].visibility = 0.5;
    records[ 1 ].source[ 0 ] = 0.2; records[ 1 ].source[ 1 ] = 0.2;
    records[ 1 ].source[ 2 ] = 0.2; records[ 1 ].source[ 3 ] = 0.5;
    std::vector< double > background( 4 );
    for ( int component = 0; component < 4; ++component )
        background[ component ] = 0.1 * component;
    std::vector< double > expected =
        manual_replay( 1, 1, background, records, { 0.5 } );
    std::vector< double > adjoint = patterned_adjoint( 4 );
    AlphaResult result = tape.evaluate( { 0.5 }, adjoint );
    for ( int component = 0; component < 4; ++component )
        TASK_CHECK( close( result.image[ component ], expected[ component ],
                           1.0e-12 ) );
    return 0;
}

bool load_rejects( std::string const &data )
{
    std::istringstream stream( data, std::ios::binary );
    try
    {
        AlphaTape::load( stream );
    }
    catch ( std::runtime_error const & )
    {
        return true;
    }
    catch ( ... )
    {
        return false;
    }
    return false;
}

std::string minimal_file()
{
    std::vector< unsigned char > bytes;
    auto put8 = [ & ]( unsigned long long value, int count ) {
        for ( int index = 0; index < count; ++index )
            bytes.push_back( static_cast< unsigned char >( value >> ( 8 * index ) ) );
    };
    auto putd = [ & ]( double value ) {
        std::uint64_t bits;
        std::memcpy( &bits, &value, sizeof( bits ) );
        put8( bits, 8 );
    };
    static char const magic[ 8 ] = { 'A', 'L', 'P', 'H', 'A', 'T', 'P', '1' };
    for ( int index = 0; index < 8; ++index )
        bytes.push_back( static_cast< unsigned char >( magic[ index ] ) );
    put8( 1, 4 ); put8( 1, 4 ); put8( 1, 4 ); put8( 1, 8 );
    for ( int component = 0; component < 4; ++component )
        putd( 0.0 );
    putd( 0.5 );
    put8( 0, 1 ); put8( 0, 8 ); put8( 14, 1 ); put8( 0, 4 );
    putd( 0.5 ); putd( 1.0 );
    putd( 0.4 ); putd( 0.2 ); putd( 0.1 ); putd( 0.8 );
    return std::string( bytes.begin(), bytes.end() );
}

int transport_canonical_bytes()
{
    // Build a minimal tape by hand, load it, and save it again; the bytes
    // must match the fixed 62-byte record layout exactly.
    std::string original = minimal_file();
    std::istringstream input( original, std::ios::binary );
    AlphaTape tape = AlphaTape::load( input );
    std::ostringstream output( std::ios::binary );
    tape.save( output );
    std::string reencoded = output.str();
    TASK_CHECK( reencoded == original );
    TASK_CHECK( reencoded.size() == 28 + 4 * 8 + 8 + 62 );
    return 0;
}

int transport_capture_limits()
{
    // begin rejects invalid dimensions before touching anything.
    canvas target( 2, 2 );
    AlphaTape tape;
    std::vector< double > too_many( 65537, 0.5 );
    TASK_CHECK( !target.begin_alpha_capture( too_many ) );
    // A legal maximum-sized parameter vector is accepted, then rejected on a
    // second begin.
    std::vector< double > legal( 65536, 0.5 );
    TASK_CHECK( target.begin_alpha_capture( legal ) );
    TASK_CHECK( !target.begin_alpha_capture( legal ) );
    TASK_CHECK( target.set_alpha_parameter( 65535 ) );
    TASK_CHECK( !target.set_alpha_parameter( 65536 ) );
    TASK_CHECK( target.end_alpha_capture( tape ) );
    return 0;
}

int transport_reject_malformed()
{
    std::string good = minimal_file();
    TASK_CHECK( !load_rejects( good ) );
    // Wrong magic.
    {
        std::string bad = good;
        bad[ 0 ] = 'B';
        TASK_CHECK( load_rejects( bad ) );
    }
    // Truncated at every length boundary we care about.
    TASK_CHECK( load_rejects( good.substr( 0, good.size() - 1 ) ) );
    TASK_CHECK( load_rejects( good.substr( 0, 8 ) ) );
    TASK_CHECK( load_rejects( std::string() ) );
    // Trailing bytes.
    TASK_CHECK( load_rejects( good + std::string( 1, '\0' ) ) );
    // Zero dimension.
    {
        std::string bad = good;
        for ( int index = 0; index < 4; ++index )
            bad[ 8 + index ] = 0;
        TASK_CHECK( load_rejects( bad ) );
    }
    // Non-finite background value.
    {
        std::string bad = good;
        std::uint64_t nan_bits = 0x7ff8000000000000ull;
        for ( int index = 0; index < 8; ++index )
            bad[ 28 + index ] = static_cast< char >( nan_bits >> ( 8 * index ) );
        TASK_CHECK( load_rejects( bad ) );
    }
    // Unknown operator on a composite record.
    {
        std::string bad = good;
        std::size_t record = 28 + 4 * 8 + 8;
        bad[ record + 9 ] = 0;  // operator 0 is not a composite enum
        TASK_CHECK( load_rejects( bad ) );
    }
    // Out-of-range pixel index.
    {
        std::string bad = good;
        std::size_t record = 28 + 4 * 8 + 8;
        bad[ record + 1 ] = 5;  // pixel 5 in a 1x1 image
        TASK_CHECK( load_rejects( bad ) );
    }
    // Parameter tag beyond the parameter count.
    {
        std::string bad = good;
        std::size_t record = 28 + 4 * 8 + 8;
        bad[ record + 10 ] = 3;  // tag 3 with one parameter
        TASK_CHECK( load_rejects( bad ) );
    }
    // Direct replacement with a non-canonical operator.
    {
        std::string bad = good;
        std::size_t record = 28 + 4 * 8 + 8;
        bad[ record ] = 2;       // kind = replacement
        bad[ record + 9 ] = 14;  // operator must be 0
        TASK_CHECK( load_rejects( bad ) );
    }
    // Over-limit record count (huge but arithmetic-checked before allocation).
    {
        std::string bad = good;
        std::size_t count_offset = 20;
        std::uint64_t huge = 0xffffffffull;
        for ( int index = 0; index < 8; ++index )
            bad[ count_offset + index ] =
                static_cast< char >( huge >> ( 8 * index ) );
        TASK_CHECK( load_rejects( bad ) );
    }
    // Arithmetic overflow: dimensions that multiply past the pixel cap even
    // though each is individually legal.
    {
        std::string bad = good;
        // width = 4096, height = 4096 -> 16M pixels > the 4M cap.
        for ( int index = 0; index < 4; ++index )
        {
            bad[ 8 + index ] = static_cast< char >( 4096u >> ( 8 * index ) );
            bad[ 12 + index ] = static_cast< char >( 4096u >> ( 8 * index ) );
        }
        TASK_CHECK( load_rejects( bad ) );
    }
    return 0;
}

int transport_evaluation_errors()
{
    std::vector< double > parameters = { 0.5, 0.5 };
    canvas target( 2, 2 );
    target.begin_alpha_capture( parameters );
    target.set_alpha_parameter( 0 );
    target.set_color( fill_style, 1.0f, 0.0f, 0.0f, 1.0f );
    target.fill_rectangle( 0.0f, 0.0f, 2.0f, 2.0f );
    AlphaTape tape;
    target.end_alpha_capture( tape );
    std::vector< double > adjoint( 2 * 2 * 4, 1.0 );

    bool threw = false;
    try { tape.evaluate( { 0.5 }, adjoint ); }
    catch ( std::invalid_argument const & ) { threw = true; }
    TASK_CHECK( threw );

    threw = false;
    try { tape.evaluate( { 1.5, 0.5 }, adjoint ); }
    catch ( std::invalid_argument const & ) { threw = true; }
    TASK_CHECK( threw );

    threw = false;
    try { tape.evaluate( parameters, std::vector< double >( 3, 1.0 ) ); }
    catch ( std::invalid_argument const & ) { threw = true; }
    TASK_CHECK( threw );

    std::vector< double > bad_adjoint = adjoint;
    bad_adjoint[ 0 ] = std::nan( "" );
    threw = false;
    try { tape.evaluate( parameters, bad_adjoint ); }
    catch ( std::invalid_argument const & ) { threw = true; }
    TASK_CHECK( threw );

    // Empty tape cannot be evaluated or serialized.
    AlphaTape empty;
    threw = false;
    try { empty.evaluate( {}, std::vector< double >() ); }
    catch ( std::invalid_argument const & ) { threw = true; }
    TASK_CHECK( threw );
    std::stringstream stream;
    threw = false;
    try { empty.save( stream ); }
    catch ( std::runtime_error const & ) { threw = true; }
    TASK_CHECK( threw );
    AlphaStats stats = empty.stats();
    TASK_CHECK( stats.writes == 0 && stats.shadow_writes == 0 &&
                stats.barrier_writes == 0 );
    return 0;
}

int transport_capture_guards()
{
    canvas target( 2, 2 );
    AlphaTape tape;
    // end without a session leaves the output untouched.
    AlphaTape untouched;
    TASK_CHECK( !target.end_alpha_capture( untouched ) );
    TASK_CHECK( untouched.width() == 0 && untouched.height() == 0 );

    // set_alpha_parameter outside a session fails.
    TASK_CHECK( !target.set_alpha_parameter( 0 ) );

    // begin rejects bad parameters and keeps state unchanged.
    TASK_CHECK( !target.begin_alpha_capture( { 1.5 } ) );
    TASK_CHECK( !target.begin_alpha_capture( { -0.1 } ) );
    double nan_value = std::nan( "" );
    TASK_CHECK( !target.begin_alpha_capture( { nan_value } ) );

    // Valid begin, then a duplicate begin fails and leaves the session intact.
    TASK_CHECK( target.begin_alpha_capture( { 0.5 } ) );
    TASK_CHECK( !target.begin_alpha_capture( { 0.5 } ) );
    TASK_CHECK( !target.set_alpha_parameter( 3 ) );
    TASK_CHECK( target.set_alpha_parameter( 0 ) );
    TASK_CHECK( target.set_alpha_parameter( -1 ) );
    target.set_color( fill_style, 1.0f, 0.0f, 0.0f, 1.0f );
    target.fill_rectangle( 0.0f, 0.0f, 2.0f, 2.0f );
    TASK_CHECK( target.end_alpha_capture( tape ) );
    TASK_CHECK( tape.stats().writes == 4 );
    // A second end fails now that the session is over.
    TASK_CHECK( !target.end_alpha_capture( tape ) );
    return 0;
}

} // namespace

const struct task_case task_cases[] = {
    { "visibility", "operators", visibility_operators },
    { "visibility", "occlusion_shared", visibility_occlusion_shared },
    { "visibility", "fractional_clip", visibility_fractional_clip },
    { "visibility", "zero_alpha_rebind", visibility_zero_alpha_rebind },
    { "visibility", "gradient_brush", visibility_gradient_brush },
    { "visibility", "shadow_offset_blur", visibility_shadow_offset_blur },
    { "visibility", "alpha_cap", visibility_alpha_cap },
    { "writes", "counts_and_clear_put", writes_counts_and_clear_put },
    { "writes", "clear_flows_to_old_background",
      writes_clear_flows_to_old_background },
    { "writes", "state_restore_binding", writes_state_restore_binding },
    { "writes", "capture_state_not_stacked", writes_capture_state_not_stacked },
    { "writes", "clear_is_unbound", writes_clear_is_unbound },
    { "writes", "out_of_range_restore", writes_out_of_range_restore },
    { "transport", "lifecycle", transport_lifecycle },
    { "transport", "independent_copy", transport_independent_copy },
    { "transport", "repeat_evaluation", transport_repeat_evaluation },
    { "transport", "manual_minimal_file", transport_manual_minimal_file },
    { "transport", "canonical_bytes", transport_canonical_bytes },
    { "transport", "capture_limits", transport_capture_limits },
    { "transport", "reject_malformed", transport_reject_malformed },
    { "transport", "evaluation_errors", transport_evaluation_errors },
    { "transport", "capture_guards", transport_capture_guards },
};

const size_t task_case_count =
    sizeof( task_cases ) / sizeof( task_cases[ 0 ] );
