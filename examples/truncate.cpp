/*
 * Example: record a short A/V clip, cut its tail at a common sync boundary
 * and append one fresh sample per track.
 *
 * The generated asset has six samples per track on a 1000 tick movie
 * timescale:
 *   video: 25000 ticks/s, 1000 ticks per sample, samples 1/3/5 are sync.
 *   audio: 48000 ticks/s, 1920 ticks per sample.
 * Requesting a cut at movie tick 100 selects the video sync sample at
 * DTS 2000 / 25000 s = movie tick 80; both tracks keep their first two
 * samples.  One new sample per track is then appended using the distinct
 * payload of the original third sample.  After close/reopen each track has
 * three samples and the movie duration is 120 ticks.
 */

#include <mp4v2/mp4v2.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>

static void fail( const char* message )
{
    std::fprintf( stderr, "example: %s\n", message );
    std::exit( 1 );
}

static void makeAsset( const char* path )
{
    MP4FileHandle file = MP4Create( path );
    if ( file == MP4_INVALID_FILE_HANDLE )
        fail( "cannot create asset" );
    if ( !MP4SetTimeScale( file, 1000 ) )
        fail( "cannot set movie timescale" );

    MP4TrackId video = MP4AddH264VideoTrack(
        file, 25000, 1000, 16, 16, 66, 0, 10, 3 );
    MP4TrackId audio = MP4AddAudioTrack(
        file, 48000, 1920, MP4_MPEG4_AUDIO_TYPE );
    if ( video != 1 || audio != 2 )
        fail( "cannot add tracks" );

    uint8_t sps[] = { 0x67, 0x42, 0x00, 0x0a, 0xf8, 0x41, 0xa2 };
    uint8_t pps[] = { 0x68, 0xce, 0x3c, 0x80 };
    MP4AddH264SequenceParameterSet( file, video, sps, sizeof( sps ) );
    MP4AddH264PictureParameterSet( file, video, pps, sizeof( pps ) );

    uint8_t asc[] = { 0x11, 0x90 };
    if ( !MP4SetTrackESConfiguration( file, audio, asc, sizeof( asc ) ) )
        fail( "cannot set audio config" );

    // One chunk per track keeps the layout simple; the cut lands inside it.
    MP4SetTrackDurationPerChunk( file, video, 6000 );
    MP4SetTrackDurationPerChunk( file, audio, 11520 );

    for ( int i = 0; i < 6; ++i ) {
        uint8_t v[6] = { 0, 0, 0, 2,
                         (uint8_t)( i % 2 == 0 ? 0x65 : 0x41 ),
                         (uint8_t)( 0xa0 + i ) };
        uint8_t a[3] = { 0x21, 0x10, (uint8_t)( 0xb0 + i ) };
        if ( !MP4WriteSample( file, video, v, sizeof( v ), 1000, 0,
                              i % 2 == 0 ) )
            fail( "cannot write video sample" );
        if ( !MP4WriteSample( file, audio, a, sizeof( a ), 1920, 0, true ) )
            fail( "cannot write audio sample" );
    }

    MP4Close( file );
}

static void appendTail( MP4FileHandle file, MP4TrackId video,
                        MP4TrackId audio )
{
    // New tail payloads reuse the distinguishable bytes of sample 3.
    uint8_t v[6] = { 0, 0, 0, 2, 0x65, 0xa2 };
    uint8_t a[3] = { 0x21, 0x10, 0xb2 };

    if ( !MP4WriteSample( file, video, v, sizeof( v ), 1000, 0, true ) )
        fail( "cannot append video sample" );
    if ( !MP4WriteSample( file, audio, a, sizeof( a ), 1920, 0, true ) )
        fail( "cannot append audio sample" );
}

static void verify( const char* path )
{
    MP4FileHandle file = MP4Read( path );
    if ( file == MP4_INVALID_FILE_HANDLE )
        fail( "cannot reopen output" );

    if ( MP4GetNumberOfTracks( file ) != 2 )
        fail( "expected two tracks" );
    if ( MP4GetDuration( file ) != 120 )
        fail( "expected movie duration 120" );

    for ( MP4TrackId track = 1; track <= 2; ++track ) {
        if ( MP4GetTrackNumberOfSamples( file, track ) != 3 )
            fail( "expected three samples per track" );

        const uint32_t expected[3] = {
            (uint32_t)( track == 1 ? 0xa0 : 0xb0 ),
            (uint32_t)( track == 1 ? 0xa1 : 0xb1 ),
            (uint32_t)( track == 1 ? 0xa2 : 0xb2 )
        };

        for ( MP4SampleId sid = 1; sid <= 3; ++sid ) {
            uint8_t* bytes = NULL;
            uint32_t size = 0;
            if ( !MP4ReadSample( file, track, sid, &bytes, &size ) )
                fail( "cannot read sample" );
            if ( size == 0 || bytes[size - 1] != expected[sid - 1] )
                fail( "unexpected sample payload" );
            MP4Free( bytes );
        }

        if ( MP4GetSampleSync( file, track, 3 ) != 1 )
            fail( "appended sample must be a sync sample" );
    }

    MP4Close( file );
}

int main( int argc, char** argv )
{
    if ( argc != 2 ) {
        std::fprintf( stderr, "usage: %s <output.mp4>\n", argv[0] );
        return 1;
    }
    const char* path = argv[1];

    makeAsset( path );

    MP4FileHandle file = MP4Modify( path );
    if ( file == MP4_INVALID_FILE_HANDLE )
        fail( "cannot modify asset" );

    MP4Timestamp actual = MP4_INVALID_TIMESTAMP;
    if ( !MP4TruncateMovie( file, 100, &actual ) )
        fail( "truncate failed" );
    if ( actual != 80 )
        fail( "expected common cut at movie tick 80" );

    if ( MP4GetTrackNumberOfSamples( file, 1 ) != 2 ||
         MP4GetTrackNumberOfSamples( file, 2 ) != 2 )
        fail( "expected two retained samples per track" );
    if ( MP4GetDuration( file ) != 80 )
        fail( "expected movie duration 80 after truncation" );

    appendTail( file, 1, 2 );
    MP4Close( file );

    verify( path );

    std::puts( "example: truncated at 80, appended one sample per track, "
               "reopened with 3 samples each and duration 120" );
    return 0;
}
