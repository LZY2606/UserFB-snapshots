// alpha_tape v1.00 -- ISC license
//
// Implementation of the independent alpha capture replay/differentiation
// module.  Nothing here includes or links against canvas_ity.hpp.

#include "alpha_tape.hpp"

#include <cmath>
#include <cstring>
#include <stdexcept>

namespace canvas_ity
{

namespace
{

// Limits from the protocol.
const unsigned long long maximum_parameter_count = 65536;
const unsigned long long maximum_dimension = 4096;
const unsigned long long maximum_pixel_count = 4194304;
const unsigned long long maximum_total_bytes = 256ull * 1024ull * 1024ull;

const std::size_t record_bytes = 62;
const std::size_t header_bytes = 8 + 4 + 4 + 4 + 8;

bool operator_is_composite( unsigned char operation )
{
    switch ( operation )
    {
    case 1: case 2: case 3: case 4: case 7: case 10:
    case 11: case 12: case 13: case 14: case 15:
        return true;
    }
    return false;
}

void throw_protocol()
{
    throw std::runtime_error( "alpha tape: malformed capture data" );
}

// Little-endian primitive writers and readers.  Values are encoded a byte at a
// time so that the on-disk form is independent of the host byte order.
void put_uint( std::ostream &stream, unsigned long long value, int bytes )
{
    char buffer[ 8 ];
    for ( int index = 0; index < bytes; ++index )
    {
        buffer[ index ] = static_cast< char >( value & 0xffu );
        value >>= 8;
    }
    stream.write( buffer, bytes );
}

void put_double( std::ostream &stream, double value )
{
    unsigned long long bits = 0;
    static_assert( sizeof( double ) == sizeof( bits ), "binary64 required" );
    std::memcpy( &bits, &value, sizeof( bits ) );
    put_uint( stream, bits, 8 );
}

unsigned long long get_uint( std::istream &stream, int bytes )
{
    char buffer[ 8 ];
    if ( !stream.read( buffer, bytes ) )
        throw_protocol();
    unsigned long long value = 0;
    for ( int index = bytes - 1; index >= 0; --index )
        value = value << 8 | static_cast< unsigned char >( buffer[ index ] );
    return value;
}

double get_double( std::istream &stream )
{
    unsigned long long bits = get_uint( stream, 8 );
    double value;
    std::memcpy( &value, &bits, sizeof( value ) );
    return value;
}

bool finite( double value )
{
    return std::isfinite( value );
}

// One record in a freshly loaded or replayed tape, in host form.
struct stored_record
{
    unsigned char kind;
    unsigned long long pixel;
    unsigned char operation;
    int tag;
    double alpha;
    double visibility;
    double source[ 4 ];
};

}

AlphaTape::AlphaTape()
    : size_x( 0 ), size_y( 0 )
{
    counts.writes = 0;
    counts.shadow_writes = 0;
    counts.barrier_writes = 0;
}

std::size_t AlphaTape::width() const
{
    return size_x;
}

std::size_t AlphaTape::height() const
{
    return size_y;
}

const std::vector< double > &AlphaTape::parameters() const
{
    return initial_parameters;
}

AlphaStats AlphaTape::stats() const
{
    return counts;
}

AlphaResult AlphaTape::evaluate(
    const std::vector< double > &parameters,
    const std::vector< double > &output_adjoint ) const
{
    if ( size_x == 0 || size_y == 0 )
        throw std::invalid_argument( "alpha tape: empty tape" );

    std::size_t image_count = size_x * size_y * 4;
    if ( parameters.size() != initial_parameters.size() )
        throw std::invalid_argument( "alpha tape: wrong parameter count" );
    for ( std::size_t index = 0; index < parameters.size(); ++index )
        if ( !finite( parameters[ index ] ) || parameters[ index ] < 0.0 ||
             parameters[ index ] > 1.0 )
            throw std::invalid_argument( "alpha tape: invalid parameter" );
    if ( output_adjoint.size() != image_count )
        throw std::invalid_argument( "alpha tape: wrong adjoint size" );
    for ( std::size_t index = 0; index < image_count; ++index )
        if ( !finite( output_adjoint[ index ] ) )
            throw std::invalid_argument( "alpha tape: invalid adjoint" );

    AlphaResult result;
    result.image = background;
    result.gradient.assign( parameters.size(), 0.0 );

    // Snapshot the state immediately before every record so that the reverse
    // pass can differentiate the full chain.  Each snapshot is four doubles.
    std::vector< double > previous( records.size() * 4 );

    for ( std::size_t index = 0; index < records.size(); ++index )
    {
        record const &entry = records[ index ];
        double *pixel = &result.image[ entry.pixel * 4 ];
        bool replaced = entry.kind == 2;
        for ( int channel = 0; channel < 4; ++channel )
            previous[ index * 4 + static_cast< std::size_t >( channel ) ] =
                pixel[ channel ];

        if ( replaced )
        {
            for ( int channel = 0; channel < 4; ++channel )
                pixel[ channel ] = entry.source[ channel ];
            continue;
        }

        int operation = entry.operation;
        double a = entry.tag >= 0 ?
            parameters[ static_cast< std::size_t >( entry.tag ) ] :
            entry.alpha;
        double fore_alpha = a * entry.source[ 3 ];
        double mix_fore = operation & 1 ? pixel[ 3 ] : 0.0;
        if ( operation & 2 )
            mix_fore = 1.0 - mix_fore;
        double mix_back = operation & 4 ? fore_alpha : 0.0;
        if ( operation & 8 )
            mix_back = 1.0 - mix_back;

        double blend[ 4 ];
        for ( int channel = 0; channel < 4; ++channel )
            blend[ channel ] = mix_fore * a * entry.source[ channel ] +
                               mix_back * pixel[ channel ];
        blend[ 3 ] = std::min( blend[ 3 ], 1.0 );

        for ( int channel = 0; channel < 4; ++channel )
            pixel[ channel ] = entry.visibility * blend[ channel ] +
                ( 1.0 - entry.visibility ) * pixel[ channel ];
    }

    // Reverse-mode sweep.  `adjoint` holds d sum / d (image state).
    std::vector< double > adjoint( output_adjoint );
    for ( std::size_t index = records.size(); index-- > 0; )
    {
        record const &entry = records[ index ];
        double *pixel = &adjoint[ entry.pixel * 4 ];

        if ( entry.kind == 2 )
        {
            // The replacement constant overwrote the old state, so the old
            // adjoint is discarded entirely (it becomes zero).
            for ( int channel = 0; channel < 4; ++channel )
                pixel[ channel ] = 0.0;
            continue;
        }

        double const *before = &previous[ index * 4 ];
        int operation = entry.operation;
        bool bound = entry.tag >= 0;
        double a = bound ? parameters[ static_cast< std::size_t >( entry.tag ) ]
                         : entry.alpha;
        double source_alpha = entry.source[ 3 ];
        double fore_alpha = a * source_alpha;
        double visibility = entry.visibility;

        // mix_fore = f(back.a) (independent of the parameter); its slope with
        // respect to back.a is polarity * (op&1).
        double mix_fore = operation & 1 ? before[ 3 ] : 0.0;
        double slope_fore = operation & 1 ? ( operation & 2 ? -1.0 : 1.0 ) : 0.0;
        if ( operation & 2 )
            mix_fore = 1.0 - mix_fore;

        // mix_back = g(a); its slope with respect to a is polarity * source.a.
        double mix_back = operation & 4 ? fore_alpha : 0.0;
        double slope_back = operation & 4 ?
            ( operation & 8 ? -source_alpha : source_alpha ) : 0.0;
        if ( operation & 8 )
            mix_back = 1.0 - mix_back;

        double raw_alpha = mix_fore * fore_alpha + mix_back * before[ 3 ];
        // x = 1 for a non-saturated alpha channel, 0 once blend.a hits the cap.
        double x = raw_alpha < 1.0 ? 1.0 : 0.0;

        double g[ 4 ];
        for ( int channel = 0; channel < 4; ++channel )
            g[ channel ] = pixel[ channel ];

        // Gradient with respect to a shared parameter.  Only the channels
        // that survive the alpha clamp contribute.
        if ( bound )
        {
            double source_weight = g[ 0 ] * entry.source[ 0 ] +
                g[ 1 ] * entry.source[ 1 ] + g[ 2 ] * entry.source[ 2 ] +
                x * g[ 3 ] * entry.source[ 3 ];
            double back_weight = g[ 0 ] * before[ 0 ] +
                g[ 1 ] * before[ 1 ] + g[ 2 ] * before[ 2 ] +
                x * g[ 3 ] * before[ 3 ];
            result.gradient[ static_cast< std::size_t >( entry.tag ) ] +=
                visibility * ( mix_fore * source_weight +
                               slope_back * back_weight );
        }

        // Gradient with respect to the backdrop the record overwrote.
        double diagonal = ( 1.0 - visibility ) + visibility * mix_back;
        double rgb_source = g[ 0 ] * entry.source[ 0 ] +
            g[ 1 ] * entry.source[ 1 ] + g[ 2 ] * entry.source[ 2 ];
        double cross = visibility * slope_fore * a * rgb_source;
        for ( int channel = 0; channel < 3; ++channel )
            pixel[ channel ] = g[ channel ] * diagonal;
        pixel[ 3 ] = ( 1.0 - visibility ) * g[ 3 ] +
            visibility * x * ( mix_back * g[ 3 ] +
                               slope_fore * a * entry.source[ 3 ] * g[ 3 ] ) +
            cross;
    }

    return result;
}

void AlphaTape::save(
    std::ostream &stream ) const
{
    if ( size_x == 0 || size_y == 0 )
        throw std::runtime_error( "alpha tape: cannot serialize empty tape" );

    unsigned long long width_value = static_cast< unsigned long long >( size_x );
    unsigned long long height_value = static_cast< unsigned long long >( size_y );
    unsigned long long parameter_value =
        static_cast< unsigned long long >( initial_parameters.size() );
    unsigned long long record_value =
        static_cast< unsigned long long >( records.size() );

    if ( width_value == 0 || height_value == 0 ||
         width_value > maximum_dimension || height_value > maximum_dimension ||
         width_value * height_value > maximum_pixel_count ||
         parameter_value > maximum_parameter_count ||
         record_value > maximum_total_bytes / record_bytes )
        throw std::runtime_error( "alpha tape: exceeds protocol limits" );

    unsigned long long total = header_bytes +
        8ull * ( width_value * height_value * 4ull ) +
        8ull * parameter_value + record_bytes * record_value;
    if ( total > maximum_total_bytes )
        throw std::runtime_error( "alpha tape: exceeds protocol limits" );

    static char const magic[ 8 ] = { 'A', 'L', 'P', 'H', 'A', 'T', 'P', '1' };
    stream.write( magic, 8 );
    put_uint( stream, width_value, 4 );
    put_uint( stream, height_value, 4 );
    put_uint( stream, parameter_value, 4 );
    put_uint( stream, record_value, 8 );

    for ( std::size_t index = 0; index < background.size(); ++index )
        put_double( stream, background[ index ] );
    for ( std::size_t index = 0; index < initial_parameters.size(); ++index )
        put_double( stream, initial_parameters[ index ] );

    for ( std::size_t index = 0; index < records.size(); ++index )
    {
        record const &entry = records[ index ];
        put_uint( stream, entry.kind, 1 );
        put_uint( stream, entry.pixel, 8 );
        put_uint( stream, entry.operation, 1 );
        put_uint( stream, static_cast< unsigned int >( entry.tag ), 4 );
        put_double( stream, entry.alpha );
        put_double( stream, entry.visibility );
        for ( int channel = 0; channel < 4; ++channel )
            put_double( stream, entry.source[ channel ] );
    }

    if ( !stream )
        throw std::runtime_error( "alpha tape: stream failure" );
}

AlphaTape AlphaTape::load(
    std::istream &stream )
{
    char magic[ 8 ];
    if ( !stream.read( magic, 8 ) ||
         std::memcmp( magic, "ALPHATP1", 8 ) != 0 )
        throw_protocol();

    unsigned long long width_value = get_uint( stream, 4 );
    unsigned long long height_value = get_uint( stream, 4 );
    unsigned long long parameter_value = get_uint( stream, 4 );
    unsigned long long record_value = get_uint( stream, 8 );

    if ( width_value == 0 || height_value == 0 ||
         width_value > maximum_dimension || height_value > maximum_dimension ||
         width_value * height_value > maximum_pixel_count ||
         parameter_value > maximum_parameter_count ||
         record_value > maximum_total_bytes / record_bytes )
        throw_protocol();

    unsigned long long total = header_bytes +
        8ull * ( width_value * height_value * 4ull ) +
        8ull * parameter_value + record_bytes * record_value;
    if ( total > maximum_total_bytes )
        throw_protocol();

    AlphaTape tape;
    tape.size_x = static_cast< std::size_t >( width_value );
    tape.size_y = static_cast< std::size_t >( height_value );
    std::size_t image_count = tape.size_x * tape.size_y * 4;

    tape.background.resize( image_count );
    for ( std::size_t index = 0; index < image_count; ++index )
    {
        double value = get_double( stream );
        if ( !finite( value ) )
            throw_protocol();
        tape.background[ index ] = value;
    }

    tape.initial_parameters.resize(
        static_cast< std::size_t >( parameter_value ) );
    for ( std::size_t index = 0; index < tape.initial_parameters.size();
          ++index )
    {
        double value = get_double( stream );
        if ( !finite( value ) )
            throw_protocol();
        tape.initial_parameters[ index ] = value;
    }

    std::size_t pixel_count = tape.size_x * tape.size_y;
    tape.records.resize( static_cast< std::size_t >( record_value ) );
    for ( std::size_t index = 0; index < tape.records.size(); ++index )
    {
        stored_record entry;
        entry.kind = static_cast< unsigned char >( get_uint( stream, 1 ) );
        entry.pixel = get_uint( stream, 8 );
        entry.operation =
            static_cast< unsigned char >( get_uint( stream, 1 ) );
        entry.tag = static_cast< int >( get_uint( stream, 4 ) );
        entry.alpha = get_double( stream );
        entry.visibility = get_double( stream );
        for ( int channel = 0; channel < 4; ++channel )
        {
            entry.source[ channel ] = get_double( stream );
            if ( !finite( entry.source[ channel ] ) )
                throw_protocol();
        }

        if ( entry.pixel >= pixel_count )
            throw_protocol();
        if ( !finite( entry.alpha ) || !finite( entry.visibility ) ||
             entry.alpha < 0.0 || entry.alpha > 1.0 ||
             entry.visibility < 0.0 || entry.visibility > 1.0 )
            throw_protocol();

        if ( entry.kind == 0 || entry.kind == 1 )
        {
            if ( !operator_is_composite( entry.operation ) )
                throw_protocol();
            if ( entry.tag < -1 ||
                 ( entry.tag >= 0 &&
                   static_cast< unsigned long long >( entry.tag ) >=
                       parameter_value ) )
                throw_protocol();
        }
        else if ( entry.kind == 2 )
        {
            if ( entry.operation != 0 || entry.tag != -1 ||
                 entry.alpha != 1.0 || entry.visibility != 1.0 )
                throw_protocol();
        }
        else
            throw_protocol();

        AlphaTape::record &target = tape.records[ index ];
        target.kind = entry.kind;
        target.pixel = entry.pixel;
        target.operation = entry.operation;
        target.tag = entry.tag;
        target.alpha = entry.alpha;
        target.visibility = entry.visibility;
        for ( int channel = 0; channel < 4; ++channel )
            target.source[ channel ] = entry.source[ channel ];

        ++tape.counts.writes;
        if ( entry.kind == 1 )
            ++tape.counts.shadow_writes;
        if ( entry.kind == 2 )
            ++tape.counts.barrier_writes;
    }

    // Reject trailing bytes.
    if ( stream.peek() != std::char_traits< char >::eof() )
        throw_protocol();
    if ( stream.bad() )
        throw_protocol();

    return tape;
}

AlphaTapeBuilder::AlphaTapeBuilder()
    : writes( 0 ), shadow_writes( 0 ), barrier_writes( 0 )
{
}

bool AlphaTapeBuilder::begin(
    std::size_t width,
    std::size_t height,
    const std::vector< double > &parameters,
    const std::vector< double > &background )
{
    if ( width == 0 || height == 0 ||
         width > maximum_dimension || height > maximum_dimension ||
         static_cast< unsigned long long >( width ) * height >
             maximum_pixel_count ||
         parameters.size() > maximum_parameter_count ||
         background.size() != width * height * 4 )
        return false;
    for ( std::size_t index = 0; index < parameters.size(); ++index )
        if ( !finite( parameters[ index ] ) || parameters[ index ] < 0.0 ||
             parameters[ index ] > 1.0 )
            return false;

    tape = AlphaTape();
    tape.size_x = width;
    tape.size_y = height;
    tape.initial_parameters = parameters;
    tape.background = background;
    tape.counts.writes = 0;
    tape.counts.shadow_writes = 0;
    tape.counts.barrier_writes = 0;
    tape.records.clear();
    writes = 0;
    shadow_writes = 0;
    barrier_writes = 0;
    return true;
}

void AlphaTapeBuilder::record(
    unsigned char kind,
    unsigned long long pixel,
    unsigned char operation,
    int tag,
    double alpha,
    double visibility,
    const double source[ 4 ] )
{
    AlphaTape::record entry;
    entry.kind = kind;
    entry.pixel = pixel;
    entry.operation = operation;
    entry.tag = tag;
    entry.alpha = alpha;
    entry.visibility = visibility;
    for ( int channel = 0; channel < 4; ++channel )
        entry.source[ channel ] = source[ channel ];
    tape.records.push_back( entry );

    ++writes;
    if ( kind == 1 )
        ++shadow_writes;
    if ( kind == 2 )
        ++barrier_writes;
}

const std::vector< double > &AlphaTapeBuilder::parameters() const
{
    return tape.initial_parameters;
}

std::size_t AlphaTapeBuilder::width() const
{
    return tape.size_x;
}

std::size_t AlphaTapeBuilder::height() const
{
    return tape.size_y;
}

AlphaTape AlphaTapeBuilder::finish()
{
    tape.counts.writes = writes;
    tape.counts.shadow_writes = shadow_writes;
    tape.counts.barrier_writes = barrier_writes;
    AlphaTape result;
    result = tape;
    tape = AlphaTape();
    writes = 0;
    shadow_writes = 0;
    barrier_writes = 0;
    return result;
}

}
