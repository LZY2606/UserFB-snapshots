// alpha_tape.cpp -- ISC license
//
// Implementation of the rasterizer-free alpha tape.  See alpha_tape.hpp for
// the protocol and the semantics of the recorded operations.

#define ALPHA_TAPE_IMPLEMENTATION
#include "alpha_tape.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <limits>
#include <ostream>
#include <istream>
#include <stdexcept>

namespace canvas_ity
{

namespace
{

// Protocol and capture limits from task_support/alpha_contract.md.
unsigned char const MAGIC[ 8 ] = {
    'A', 'L', 'P', 'H', 'A', 'T', 'P', '1' };
std::size_t const MAX_DIMENSION = 4096;
std::size_t const MAX_PIXELS = 4194304;
std::size_t const MAX_PARAMETERS = 65536;
std::uint64_t const MAX_TOTAL_BYTES = 256ull * 1024ull * 1024ull;
std::size_t const RECORD_BYTES = 62;
unsigned char const KIND_SHADOW = 1;
unsigned char const KIND_REPLACE = 2;

bool finite_all(
    std::vector< double > const &values )
{
    for ( double value : values )
        if ( !std::isfinite( value ) )
            return false;
    return true;
}

// Little-endian binary writers and readers.  The conversions are explicit so
// the stream layout is identical on every host.
void put_u8(
    std::ostream &stream,
    std::uint8_t value )
{
    stream.put( static_cast< char >( value ) );
}

void put_u32(
    std::ostream &stream,
    std::uint32_t value )
{
    char bytes[ 4 ];
    for ( int index = 0; index < 4; ++index )
        bytes[ index ] = static_cast< char >(
            ( value >> ( 8 * index ) ) & 0xffu );
    stream.write( bytes, 4 );
}

void put_u64(
    std::ostream &stream,
    std::uint64_t value )
{
    char bytes[ 8 ];
    for ( int index = 0; index < 8; ++index )
        bytes[ index ] = static_cast< char >(
            ( value >> ( 8 * index ) ) & 0xffu );
    stream.write( bytes, 8 );
}

void put_i32(
    std::ostream &stream,
    std::int32_t value )
{
    put_u32( stream, static_cast< std::uint32_t >( value ) );
}

void put_f64(
    std::ostream &stream,
    double value )
{
    std::uint64_t bits;
    std::memcpy( &bits, &value, sizeof( bits ) );
    put_u64( stream, bits );
}

std::uint8_t get_u8(
    std::istream &stream )
{
    int value = stream.get();
    if ( value == std::char_traits< char >::eof() )
        throw std::runtime_error( "alpha tape: truncated stream" );
    return static_cast< std::uint8_t >( value );
}

std::uint32_t get_u32(
    std::istream &stream )
{
    unsigned char bytes[ 4 ];
    if ( !stream.read( reinterpret_cast< char * >( bytes ), 4 ) )
        throw std::runtime_error( "alpha tape: truncated stream" );
    std::uint32_t value = 0;
    for ( int index = 3; index >= 0; --index )
        value = ( value << 8 ) | bytes[ index ];
    return value;
}

std::uint64_t get_u64(
    std::istream &stream )
{
    unsigned char bytes[ 8 ];
    if ( !stream.read( reinterpret_cast< char * >( bytes ), 8 ) )
        throw std::runtime_error( "alpha tape: truncated stream" );
    std::uint64_t value = 0;
    for ( int index = 7; index >= 0; --index )
        value = ( value << 8 ) | bytes[ index ];
    return value;
}

std::int32_t get_i32(
    std::istream &stream )
{
    return static_cast< std::int32_t >( get_u32( stream ) );
}

double get_f64(
    std::istream &stream )
{
    std::uint64_t bits = get_u64( stream );
    double value;
    std::memcpy( &value, &bits, sizeof( value ) );
    if ( !std::isfinite( value ) )
        throw std::runtime_error( "alpha tape: non-finite value" );
    return value;
}

bool supported_operator(
    unsigned char op )
{
    switch ( op )
    {
        case 1: case 2: case 3: case 4: case 7: case 10: case 11:
        case 12: case 13: case 14: case 15:
            return true;
        default:
            return false;
    }
}

// The library's mix_fore/mix_back rules, expressed from the operator enum
// bits together with the back and source alpha.  The primed values are the
// derivatives of the mix weights with respect to the alpha they reference:
// mix_fore depends on the back alpha and mix_back on the source alpha.
struct MixWeights
{
    double fore;
    double back;
    double fore_prime;
    double back_prime;
};

MixWeights mix_weights(
    unsigned char op,
    double back_alpha,
    double source_alpha )
{
    MixWeights result;
    if ( op & 1 )
    {
        result.fore = back_alpha;
        result.fore_prime = 1.0;
    }
    else
    {
        result.fore = 0.0;
        result.fore_prime = 0.0;
    }
    if ( op & 2 )
    {
        result.fore = 1.0 - result.fore;
        result.fore_prime = -result.fore_prime;
    }
    if ( op & 4 )
    {
        result.back = source_alpha;
        result.back_prime = 1.0;
    }
    else
    {
        result.back = 0.0;
        result.back_prime = 0.0;
    }
    if ( op & 8 )
    {
        result.back = 1.0 - result.back;
        result.back_prime = -result.back_prime;
    }
    return result;
}

double effective_alpha(
    AlphaRecord const &record,
    std::vector< double > const &parameters )
{
    return record.tag < 0 ? record.constant_alpha :
        parameters[ static_cast< std::size_t >( record.tag ) ];
}

// Forward Porter-Duff composite with the fractional clip visibility applied
// last.  The source color is the recorded coverage*paint (or filtered
// shadow) before the drawing alpha.
void composite_forward(
    AlphaRecord const &record,
    std::vector< double > const &parameters,
    std::array< double, 4 > const &back,
    std::array< double, 4 > &output )
{
    double alpha = effective_alpha( record, parameters );
    std::array< double, 4 > fore;
    std::array< double, 4 > blend;
    for ( int channel = 0; channel < 4; ++channel )
        fore[ channel ] = alpha * record.source[ channel ];
    MixWeights weights = mix_weights(
        record.op, back[ 3 ], fore[ 3 ] );
    for ( int channel = 0; channel < 4; ++channel )
        blend[ channel ] = weights.fore * fore[ channel ] +
            weights.back * back[ channel ];
    if ( blend[ 3 ] > 1.0 )
        blend[ 3 ] = 1.0;
    for ( int channel = 0; channel < 4; ++channel )
        output[ channel ] = record.clip * blend[ channel ] +
            ( 1.0 - record.clip ) * back[ channel ];
}

} // namespace

AlphaTape::AlphaTape() = default;
AlphaTape::AlphaTape( AlphaTape const & ) = default;
AlphaTape &AlphaTape::operator=( AlphaTape const & ) = default;
AlphaTape::AlphaTape( AlphaTape && ) noexcept = default;
AlphaTape &AlphaTape::operator=( AlphaTape && ) noexcept = default;
AlphaTape::~AlphaTape() = default;

AlphaTape::AlphaTape(
    std::shared_ptr< AlphaCaptureData > data )
    : data_( std::move( data ) )
{
}

std::size_t AlphaTape::width() const
{
    return data_ ? data_->width : 0;
}

std::size_t AlphaTape::height() const
{
    return data_ ? data_->height : 0;
}

std::vector< double > const &AlphaTape::parameters() const
{
    static std::vector< double > const empty;
    return data_ ? data_->parameters : empty;
}

AlphaStats AlphaTape::stats() const
{
    if ( !data_ )
        return AlphaStats{ 0, 0, 0 };
    return data_->stats;
}

AlphaResult AlphaTape::evaluate(
    std::vector< double > const &parameters,
    std::vector< double > const &output_adjoint ) const
{
    if ( !data_ || data_->width == 0 || data_->height == 0 )
        throw std::invalid_argument( "alpha tape: cannot evaluate empty tape" );
    std::size_t pixel_count = data_->width * data_->height;
    if ( parameters.size() != data_->parameters.size() )
        throw std::invalid_argument(
            "alpha tape: parameter vector length mismatch" );
    if ( output_adjoint.size() != pixel_count * 4 )
        throw std::invalid_argument(
            "alpha tape: output adjoint length mismatch" );
    if ( !finite_all( parameters ) || !finite_all( output_adjoint ) )
        throw std::invalid_argument(
            "alpha tape: non-finite evaluation input" );
    for ( double value : parameters )
        if ( value < 0.0 || value > 1.0 )
            throw std::invalid_argument(
                "alpha tape: parameter outside [0,1]" );

    std::size_t record_count = data_->records.size();

    // Build a per-pixel index list (compressed sparse rows) so each pixel's
    // operation subsequence can be replayed independently.  Record counts
    // fit in 32 bits because the 256 MiB protocol cap bounds them.
    std::vector< std::uint32_t > offsets( pixel_count + 1, 0 );
    for ( AlphaRecord const &record : data_->records )
        ++offsets[ record.pixel_index + 1 ];
    for ( std::size_t pixel = 0; pixel < pixel_count; ++pixel )
        offsets[ pixel + 1 ] += offsets[ pixel ];
    std::vector< std::uint32_t > ordering( record_count );
    std::vector< std::uint32_t > cursor = offsets;
    for ( std::uint32_t index = 0; index < record_count; ++index )
        ordering[ cursor[ data_->records[ index ].pixel_index ]++ ] = index;

    AlphaResult result;
    result.image.assign( pixel_count * 4, 0.0 );
    result.gradient.assign( parameters.size(), 0.0 );

    std::vector< std::array< double, 4 > > states;
    for ( std::size_t pixel = 0; pixel < pixel_count; ++pixel )
    {
        std::size_t begin = offsets[ pixel ];
        std::size_t end = offsets[ pixel + 1 ];

        // Forward replay, remembering the back state before every write so
        // the reverse pass has the exact primal intermediates.
        states.clear();
        states.reserve( end - begin );
        std::array< double, 4 > back;
        for ( int channel = 0; channel < 4; ++channel )
            back[ channel ] = data_->background[ pixel * 4 + channel ];
        for ( std::size_t slot = begin; slot < end; ++slot )
        {
            AlphaRecord const &record =
                data_->records[ ordering[ slot ] ];
            states.push_back( back );
            if ( record.kind == KIND_REPLACE )
                for ( int channel = 0; channel < 4; ++channel )
                    back[ channel ] = record.source[ channel ];
            else
                composite_forward( record, parameters, back, back );
        }
        for ( int channel = 0; channel < 4; ++channel )
            result.image[ pixel * 4 + channel ] = back[ channel ];

        // Reverse-mode differentiation back to the recorded background.
        std::array< double, 4 > adj;
        for ( int channel = 0; channel < 4; ++channel )
            adj[ channel ] = output_adjoint[ pixel * 4 + channel ];
        for ( std::size_t slot = end; slot > begin; )
        {
            AlphaRecord const &record =
                data_->records[ ordering[ --slot ] ];
            back = states[ slot - begin ];

            // A replacement is a hard barrier: the old back has no edge.
            if ( record.kind == KIND_REPLACE )
            {
                adj.fill( 0.0 );
                continue;
            }

            double alpha = effective_alpha( record, parameters );
            std::array< double, 4 > fore;
            std::array< double, 4 > blend;
            std::array< double, 4 > incoming = adj;
            for ( int channel = 0; channel < 4; ++channel )
                fore[ channel ] = alpha * record.source[ channel ];

            // The alpha clamp has a zero derivative once saturated,
            // including at equality, as required by the contract.
            MixWeights weights = mix_weights(
                record.op, back[ 3 ], fore[ 3 ] );
            for ( int channel = 0; channel < 4; ++channel )
                blend[ channel ] = weights.fore * fore[ channel ] +
                    weights.back * back[ channel ];

            // Adjoint of the write output: blend is scaled by the clip,
            // while the untouched fraction keeps its edge into the back.
            std::array< double, 4 > blend_adj;
            for ( int channel = 0; channel < 4; ++channel )
                blend_adj[ channel ] = record.clip * incoming[ channel ];
            // Only the alpha channel is clamped; the RGB channels keep
            // their edges.  At and beyond saturation the alpha edge is 0,
            // as required by the contract.
            if ( blend[ 3 ] >= 1.0 )
                blend_adj[ 3 ] = 0.0;

            std::array< double, 4 > back_adj;
            std::array< double, 4 > fore_adj;
            for ( int channel = 0; channel < 4; ++channel )
            {
                back_adj[ channel ] =
                    ( 1.0 - record.clip ) * incoming[ channel ] +
                    weights.back * blend_adj[ channel ];
                fore_adj[ channel ] = weights.fore * blend_adj[ channel ];
            }

            // mix_fore varies with the back alpha and mix_back with the
            // source alpha, so those dependencies need their own edges.
            double fore_dot = 0.0;
            double back_dot = 0.0;
            for ( int channel = 0; channel < 4; ++channel )
            {
                fore_dot += blend_adj[ channel ] * fore[ channel ];
                back_dot += blend_adj[ channel ] * back[ channel ];
            }
            back_adj[ 3 ] += weights.fore_prime * fore_dot;
            fore_adj[ 3 ] += weights.back_prime * back_dot;
            if ( record.tag >= 0 )
            {
                double parameter_adjoint = 0.0;
                for ( int channel = 0; channel < 4; ++channel )
                    parameter_adjoint +=
                        fore_adj[ channel ] * record.source[ channel ];
                result.gradient[
                    static_cast< std::size_t >( record.tag ) ] +=
                    parameter_adjoint;
            }
            adj = back_adj;
        }
    }
    return result;
}

void AlphaTape::save(
    std::ostream &stream ) const
{
    if ( !data_ || data_->width == 0 || data_->height == 0 )
        throw std::runtime_error( "alpha tape: cannot serialize empty tape" );
    std::size_t pixel_count = data_->width * data_->height;
    std::uint64_t record_count =
        static_cast< std::uint64_t >( data_->records.size() );
    std::uint64_t total = 28ull + pixel_count * 4ull * 8ull +
        static_cast< std::uint64_t >( data_->parameters.size() ) * 8ull +
        record_count * RECORD_BYTES;
    if ( total > MAX_TOTAL_BYTES )
        throw std::runtime_error( "alpha tape: tape exceeds size limit" );

    stream.write( reinterpret_cast< char const * >( MAGIC ), 8 );
    put_u32( stream, static_cast< std::uint32_t >( data_->width ) );
    put_u32( stream, static_cast< std::uint32_t >( data_->height ) );
    put_u32( stream,
        static_cast< std::uint32_t >( data_->parameters.size() ) );
    put_u64( stream, record_count );
    for ( double value : data_->background )
        put_f64( stream, value );
    for ( double value : data_->parameters )
        put_f64( stream, value );
    for ( AlphaRecord const &record : data_->records )
    {
        put_u8( stream, record.kind );
        put_u64( stream, record.pixel_index );
        put_u8( stream, record.op );
        put_i32( stream, record.tag );
        put_f64( stream, record.constant_alpha );
        put_f64( stream, record.clip );
        for ( int channel = 0; channel < 4; ++channel )
            put_f64( stream, record.source[ channel ] );
    }
    stream.flush();
    if ( !stream.good() )
        throw std::runtime_error( "alpha tape: stream write failure" );
}

AlphaTape AlphaTape::load(
    std::istream &stream )
{
    char magic[ 8 ];
    if ( !stream.read( magic, 8 ) )
        throw std::runtime_error( "alpha tape: truncated stream" );
    if ( std::memcmp( magic, MAGIC, 8 ) != 0 )
        throw std::runtime_error( "alpha tape: bad magic" );

    std::uint32_t width = get_u32( stream );
    std::uint32_t height = get_u32( stream );
    std::uint32_t parameter_count = get_u32( stream );
    std::uint64_t record_count = get_u64( stream );
    if ( width == 0 || height == 0 )
        throw std::runtime_error( "alpha tape: zero dimensions" );
    if ( width > MAX_DIMENSION || height > MAX_DIMENSION )
        throw std::runtime_error( "alpha tape: dimensions over limit" );
    std::uint64_t pixels = static_cast< std::uint64_t >( width ) *
        static_cast< std::uint64_t >( height );
    if ( pixels > MAX_PIXELS )
        throw std::runtime_error( "alpha tape: pixel count over limit" );
    if ( parameter_count > MAX_PARAMETERS )
        throw std::runtime_error( "alpha tape: parameter count over limit" );

    std::uint64_t background_bytes = pixels * 4ull * 8ull;
    std::uint64_t parameter_bytes =
        static_cast< std::uint64_t >( parameter_count ) * 8ull;
    // Guard the multiplication before any allocation so a hostile record
    // count cannot wrap around the size arithmetic.
    if ( record_count >
         ( MAX_TOTAL_BYTES - 28ull ) / RECORD_BYTES )
        throw std::runtime_error( "alpha tape: record count over limit" );
    std::uint64_t record_bytes = record_count * RECORD_BYTES;
    std::uint64_t total = 28ull + background_bytes + parameter_bytes +
        record_bytes;
    if ( total > MAX_TOTAL_BYTES ||
         record_count > static_cast< std::uint64_t >(
             std::numeric_limits< std::size_t >::max() ) )
        throw std::runtime_error( "alpha tape: tape exceeds size limit" );

    auto data = std::make_shared< AlphaCaptureData >();
    data->width = width;
    data->height = height;
    data->background.resize( static_cast< std::size_t >( pixels ) * 4 );
    for ( double &value : data->background )
        value = get_f64( stream );
    data->parameters.resize( parameter_count );
    for ( std::uint32_t index = 0; index < parameter_count; ++index )
    {
        double value = get_f64( stream );
        if ( value < 0.0 || value > 1.0 )
            throw std::runtime_error(
                "alpha tape: parameter outside [0,1]" );
        data->parameters[ index ] = value;
    }

    data->records.resize( static_cast< std::size_t >( record_count ) );
    data->stats = AlphaStats{ 0, 0, 0 };
    for ( std::uint64_t ordinal = 0; ordinal < record_count; ++ordinal )
    {
        AlphaRecord record;
        record.kind = get_u8( stream );
        record.pixel_index = get_u64( stream );
        record.op = get_u8( stream );
        record.tag = get_i32( stream );
        record.constant_alpha = get_f64( stream );
        record.clip = get_f64( stream );
        for ( int channel = 0; channel < 4; ++channel )
            record.source[ channel ] = get_f64( stream );

        if ( record.kind > KIND_REPLACE )
            throw std::runtime_error( "alpha tape: unknown record kind" );
        if ( record.pixel_index >= pixels )
            throw std::runtime_error( "alpha tape: pixel index out of range" );
        if ( record.constant_alpha < 0.0 ||
             record.constant_alpha > 1.0 ||
             record.clip < 0.0 || record.clip > 1.0 )
            throw std::runtime_error(
                "alpha tape: alpha or clip outside [0,1]" );
        if ( record.tag != -1 &&
             ( record.tag < 0 ||
               static_cast< std::uint32_t >( record.tag ) >=
                   parameter_count ) )
            throw std::runtime_error( "alpha tape: invalid parameter tag" );
        if ( record.kind == KIND_REPLACE )
        {
            if ( record.op != 0 || record.tag != -1 ||
                 record.constant_alpha != 1.0 || record.clip != 1.0 )
                throw std::runtime_error(
                    "alpha tape: noncanonical replacement record" );
            ++data->stats.barrier_writes;
        }
        else
        {
            if ( !supported_operator( record.op ) )
                throw std::runtime_error(
                    "alpha tape: unsupported composite operator" );
            if ( record.kind == KIND_SHADOW )
                ++data->stats.shadow_writes;
        }
        ++data->stats.writes;
        data->records[ static_cast< std::size_t >( ordinal ) ] = record;
    }

    // The stream must end exactly at the last record: tail bytes are illegal.
    int tail = stream.get();
    if ( tail != std::char_traits< char >::eof() )
        throw std::runtime_error( "alpha tape: trailing bytes" );
    if ( stream.bad() )
        throw std::runtime_error( "alpha tape: stream read failure" );
    return AlphaTape( std::move( data ) );
}

} // namespace canvas_ity
