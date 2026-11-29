// Truncation tests: boundary selection, table closure, resumed writing and
// atomic rejection.
//
// Each case builds its own small file, mutates it through the public API and
// then reopens it to inspect the boxes independently from the in-memory
// handle.  Payload bytes are made distinguishable so retained and removed
// samples can be told apart without relying on the handle's bookkeeping.

#include "../task_support/check.h"
#include <mp4v2/mp4v2.h>

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace {

///////////////////////////////////////////////////////////////////////////////
// Scratch files
///////////////////////////////////////////////////////////////////////////////

int gFiles = 0;

std::string scratch( const char* tag )
{
    char buf[256];
    std::snprintf( buf, sizeof buf, "trunc_%s_%d.mp4", tag, ++gFiles );
    return std::string( buf );
}

std::string gm( const char* tag, unsigned n )
{
    char buf[256];
    std::snprintf( buf, sizeof buf, "trunc_%s_%u.mp4", tag, n );
    return std::string( buf );
}

uint8_t videoMarker( unsigned index ) { return (uint8_t)( 0xa0 + index ); }
uint8_t audioMarker( unsigned index ) { return (uint8_t)( 0xb0 + index ); }

///////////////////////////////////////////////////////////////////////////////
// Fixture construction
///////////////////////////////////////////////////////////////////////////////

struct Clip {
    MP4FileHandle file;
    MP4TrackId video;
    MP4TrackId audio;
    uint32_t videoScale;
    uint32_t audioScale;
};

// Creates an empty A/V file.  Video has a 16x16 avc1 track, audio an mp4a
// track with a minimal decoder config.  Returns a handle for writing.
Clip createClip( const char* path, uint32_t movieScale, uint32_t videoScale,
                 uint32_t audioScale, bool co64 )
{
    Clip c;
    c.videoScale = videoScale;
    c.audioScale = audioScale;
    uint32_t flags = co64 ? MP4_CREATE_64BIT_DATA : 0;
    c.file = MP4CreateEx( path, flags, 1, 1, NULL, 0, NULL, 0 );
    if ( c.file == MP4_INVALID_FILE_HANDLE ) {
        c.video = c.audio = MP4_INVALID_TRACK_ID;
        return c;
    }
    MP4SetTimeScale( c.file, movieScale );

    c.video = MP4AddH264VideoTrack( c.file, videoScale, videoScale / 25,
                                    16, 16, 66, 0, 10, 3 );
    c.audio = MP4AddAudioTrack( c.file, audioScale, audioScale / 25,
                                MP4_MPEG4_AUDIO_TYPE );
    uint8_t sps[] = { 0x67, 0x42, 0x00, 0x0a, 0xf8, 0x41, 0xa2 };
    uint8_t pps[] = { 0x68, 0xce, 0x3c, 0x80 };
    MP4AddH264SequenceParameterSet( c.file, c.video, sps, sizeof sps );
    MP4AddH264PictureParameterSet( c.file, c.video, pps, sizeof pps );
    uint8_t asc[] = { 0x11, 0x90 };
    MP4SetTrackESConfiguration( c.file, c.audio, asc, sizeof asc );
    return c;
}

// Writes six samples per track.  Video sample i lasts videoScale/25 ticks
// and samples 1/3/5 (1-based) are sync; audio sample i lasts audioScale/25
// ticks.  variableSizes grows each payload by one trailing byte so stsz
// becomes a real per-sample table.
void writeSamples( Clip& c, unsigned count, bool variableSizes,
                   bool dependency )
{
    for ( unsigned i = 0; i < count; ++i ) {
        // Fixed payload: {00 00 00 02, nal header, marker}.  Variable payload
        // appends i filler bytes after the marker.
        uint8_t v[16] = { 0, 0, 0, 2,
                          (uint8_t)( i % 2 == 0 ? 0x65 : 0x41 ), 0, 0, 0 };
        v[variableSizes ? 5 + i : 5] = videoMarker( i );
        uint32_t vsize = variableSizes ? 6 + i : 6;
        uint8_t a[8] = { 0x21, 0x10, 0, 0, 0 };
        a[variableSizes ? 2 + i : 2] = audioMarker( i );
        uint32_t asize = variableSizes ? 3 + i : 3;

        MP4Duration vdur = c.videoScale / 25;
        MP4Duration adur = c.audioScale / 25;

        if ( dependency ) {
            MP4WriteSampleDependency(
                c.file, c.video, v, vsize, vdur, 0, i % 2 == 0,
                i % 2 == 0 ? MP4_SDT_IS_INDEPENDENT : MP4_SDT_IS_DEPENDENT );
            MP4WriteSampleDependency(
                c.file, c.audio, a, asize, adur, 0, true,
                MP4_SDT_HAS_NO_DEPENDENTS );
        } else {
            MP4WriteSample( c.file, c.video, v, vsize, vdur, 0, i % 2 == 0 );
            MP4WriteSample( c.file, c.audio, a, asize, adur, 0, true );
        }
    }
}

void setChunking( Clip& c, uint32_t videoChunk, uint32_t audioChunk )
{
    MP4SetTrackDurationPerChunk( c.file, c.video, videoChunk );
    MP4SetTrackDurationPerChunk( c.file, c.audio, audioChunk );
}

struct Sample {
    uint8_t last;
    MP4Timestamp start;
    MP4Duration duration;
    bool sync;
    uint32_t size;
    uint64_t offset;
};

// Reads a sample; task_check reports the failure.
Sample readSample( MP4FileHandle f, MP4TrackId track, MP4SampleId sid )
{
    Sample s;
    std::memset( &s, 0, sizeof s );
    uint8_t* bytes = NULL;
    uint32_t size = 0;
    MP4Timestamp start = MP4_INVALID_TIMESTAMP;
    MP4Duration duration = MP4_INVALID_DURATION;
    bool sync = false;
    bool ok = MP4ReadSample( f, track, sid, &bytes, &size, &start, &duration,
                             NULL, &sync );
    task_check( ok, "MP4ReadSample", __FILE__, __LINE__ );
    s.last = ( size && bytes ) ? bytes[size - 1] : 0;
    s.start = start;
    s.duration = duration;
    s.sync = sync;
    s.size = size;
    s.offset = MP4GetSampleFileOffset( f, track, sid );
    MP4Free( bytes );
    return s;
}

MP4FileHandle openRead( const std::string& path )
{
    MP4FileHandle f = MP4Read( path.c_str() );
    task_check( f != MP4_INVALID_FILE_HANDLE, "MP4Read", __FILE__, __LINE__ );
    return f;
}

MP4FileHandle openModify( const std::string& path )
{
    MP4FileHandle f = MP4Modify( path.c_str() );
    task_check( f != MP4_INVALID_FILE_HANDLE, "MP4Modify", __FILE__, __LINE__ );
    return f;
}

// Independent, reopen-based check that a truncated file holds exactly the
// expected prefix of both tracks, unchanged payload, timing, sync flags and
// addresses.
int checkPrefix( const std::string& path, unsigned videoKeep,
                 unsigned audioKeep, uint32_t expectMovieDuration )
{
    MP4FileHandle f = openRead( path );
    TASK_CHECK( MP4GetNumberOfTracks( f ) == 2 );
    TASK_CHECK( MP4GetTrackNumberOfSamples( f, 1 ) == videoKeep );
    TASK_CHECK( MP4GetTrackNumberOfSamples( f, 2 ) == audioKeep );
    TASK_CHECK( MP4GetDuration( f ) == expectMovieDuration );

    uint32_t vScale = MP4GetTrackTimeScale( f, 1 );
    uint32_t aScale = MP4GetTrackTimeScale( f, 2 );

    for ( unsigned i = 0; i < videoKeep; ++i ) {
        Sample s = readSample( f, 1, i + 1 );
        TASK_CHECK( s.last == videoMarker( i ) );
        TASK_CHECK( s.start == (MP4Timestamp)i * ( vScale / 25 ) );
        TASK_CHECK( s.duration == vScale / 25 );
        TASK_CHECK( s.sync == ( i % 2 == 0 ) );
    }
    for ( unsigned i = 0; i < audioKeep; ++i ) {
        Sample s = readSample( f, 2, i + 1 );
        TASK_CHECK( s.last == audioMarker( i ) );
        TASK_CHECK( s.start == (MP4Timestamp)i * ( aScale / 25 ) );
        TASK_CHECK( s.duration == aScale / 25 );
        TASK_CHECK( s.sync );
    }
    MP4Close( f );
    return 0;
}

///////////////////////////////////////////////////////////////////////////////
// boundary: candidate selection
///////////////////////////////////////////////////////////////////////////////

// 1000 movie ticks, 25000 video (1000 per sample), 48000 audio (1920 per
// sample).  Video sync samples at 0, 2000, 4000 ticks -> movie 0, 80, 160.
// Audio sample starts at multiples of 1920 -> movie multiples of 40, so both
// 80 and 160 are common.  A request of 200 must select 160 (not the video
// sample beyond it); this exercises exact rational comparison.
static int boundary_common_cut()
{
    std::string path = scratch( "common" );
    Clip c = createClip( path.c_str(), 1000, 25000, 48000, false );
    TASK_CHECK( c.file != MP4_INVALID_FILE_HANDLE );
    writeSamples( c, 6, false, false );
    MP4Close( c.file );

    MP4FileHandle f = openModify( path );
    MP4Timestamp actual = 123456;
    TASK_CHECK( MP4TruncateMovie( f, 200, &actual ) );
    TASK_CHECK( actual == 160 );
    TASK_CHECK( MP4GetTrackNumberOfSamples( f, 1 ) == 4 );
    TASK_CHECK( MP4GetTrackNumberOfSamples( f, 2 ) == 4 );
    TASK_CHECK( MP4GetDuration( f ) == 160 );
    MP4Close( f );

    TASK_CHECK( checkPrefix( path, 4, 4, 160 ) == 0 );
    std::remove( path.c_str() );
    return 0;
}

// Request 120: video candidates 0, 80, 160.  Only 0 and 80 are <= 120, and
// audio has boundaries at 0 and 80, so the answer is 80.  A naive per-track
// floor would wrongly keep audio to 120 while video stays at 80.
static int boundary_per_track_predecessor()
{
    std::string path = scratch( "predecessor" );
    Clip c = createClip( path.c_str(), 1000, 25000, 48000, false );
    TASK_CHECK( c.file != MP4_INVALID_FILE_HANDLE );
    writeSamples( c, 6, false, false );
    MP4Close( c.file );

    MP4FileHandle f = openModify( path );
    MP4Timestamp actual = 0;
    TASK_CHECK( MP4TruncateMovie( f, 120, &actual ) );
    TASK_CHECK( actual == 80 );
    TASK_CHECK( MP4GetTrackNumberOfSamples( f, 1 ) == 2 );
    TASK_CHECK( MP4GetTrackNumberOfSamples( f, 2 ) == 2 );
    MP4Close( f );

    TASK_CHECK( checkPrefix( path, 2, 2, 80 ) == 0 );
    std::remove( path.c_str() );
    return 0;
}

// A request before the first non-zero video sync selects zero, which may
// legally empty every track.
static int boundary_zero_empties()
{
    std::string path = scratch( "zero" );
    Clip c = createClip( path.c_str(), 1000, 25000, 48000, false );
    TASK_CHECK( c.file != MP4_INVALID_FILE_HANDLE );
    writeSamples( c, 6, false, false );
    MP4Close( c.file );

    MP4FileHandle f = openModify( path );
    MP4Timestamp actual = 42;
    TASK_CHECK( MP4TruncateMovie( f, 0, &actual ) );
    TASK_CHECK( actual == 0 );
    TASK_CHECK( MP4GetTrackNumberOfSamples( f, 1 ) == 0 );
    TASK_CHECK( MP4GetTrackNumberOfSamples( f, 2 ) == 0 );
    TASK_CHECK( MP4GetDuration( f ) == 0 );
    MP4Close( f );

    MP4FileHandle r = openRead( path );
    TASK_CHECK( MP4GetTrackNumberOfSamples( r, 1 ) == 0 );
    TASK_CHECK( MP4GetTrackNumberOfSamples( r, 2 ) == 0 );
    TASK_CHECK( MP4GetDuration( r ) == 0 );
    MP4Close( r );
    std::remove( path.c_str() );
    return 0;
}

// Video at 30000 ticks/s with 1200 per sample (40 ms); audio at 44100 with
// 1764 per sample (40 ms).  Video syncs at 0, 2400, 4800 -> movie 0, 80, 160;
// audio starts at multiples of 1764 -> movie 0, 40, 80, 120, 160.  Request
// 90 selects 80.  The 30000 timescale means the sample DTS values are not
// simple multiples of the movie tick, so the conversion has to be exact.
static int boundary_exact_integer()
{
    std::string path = scratch( "integer" );
    MP4FileHandle f = MP4CreateEx( path.c_str(), 0, 1, 1, NULL, 0, NULL, 0 );
    TASK_CHECK( f != MP4_INVALID_FILE_HANDLE );
    TASK_CHECK( MP4SetTimeScale( f, 1000 ) );
    MP4TrackId v = MP4AddH264VideoTrack( f, 30000, 1200, 16, 16, 66, 0, 10, 3 );
    MP4TrackId a = MP4AddAudioTrack( f, 44100, 1764, MP4_MPEG4_AUDIO_TYPE );
    TASK_CHECK( v == 1 && a == 2 );
    uint8_t sps[] = { 0x67, 0x42, 0x00, 0x0a, 0xf8, 0x41, 0xa2 };
    uint8_t pps[] = { 0x68, 0xce, 0x3c, 0x80 };
    uint8_t asc[] = { 0x11, 0x90 };
    MP4AddH264SequenceParameterSet( f, v, sps, sizeof sps );
    MP4AddH264PictureParameterSet( f, v, pps, sizeof pps );
    MP4SetTrackESConfiguration( f, a, asc, sizeof asc );
    for ( unsigned i = 0; i < 6; ++i ) {
        uint8_t vb[6] = { 0, 0, 0, 2,
                          (uint8_t)( i % 2 == 0 ? 0x65 : 0x41 ),
                          videoMarker( i ) };
        uint8_t ab[3] = { 0x21, 0x10, audioMarker( i ) };
        TASK_CHECK( MP4WriteSample( f, v, vb, sizeof vb, 1200, 0,
                                    i % 2 == 0 ) );
        TASK_CHECK( MP4WriteSample( f, a, ab, sizeof ab, 1764, 0, true ) );
    }
    MP4Close( f );

    f = openModify( path );
    MP4Timestamp actual = 0;
    TASK_CHECK( MP4TruncateMovie( f, 90, &actual ) );
    TASK_CHECK( actual == 80 );
    TASK_CHECK( MP4GetTrackNumberOfSamples( f, 1 ) == 2 );
    TASK_CHECK( MP4GetTrackNumberOfSamples( f, 2 ) == 2 );
    MP4Close( f );

    TASK_CHECK( checkPrefix( path, 2, 2, 80 ) == 0 );
    std::remove( path.c_str() );
    return 0;
}

// The only candidate that reaches movie tick 160 is the *end* boundary of the
// audio track (its last sample starts at 120 and lasts until 160).  Video has
// a sync sample at 160, so 160 must be selected; this proves the end boundary
// participates in the candidate set.
static int boundary_audio_end()
{
    std::string path = scratch( "audioend" );
    MP4FileHandle f = MP4CreateEx( path.c_str(), 0, 1, 1, NULL, 0, NULL, 0 );
    TASK_CHECK( f != MP4_INVALID_FILE_HANDLE );
    TASK_CHECK( MP4SetTimeScale( f, 1000 ) );
    MP4TrackId v = MP4AddH264VideoTrack( f, 25000, 1000, 16, 16, 66, 0, 10, 3 );
    MP4TrackId a = MP4AddAudioTrack( f, 50000, 2000, MP4_MPEG4_AUDIO_TYPE );
    uint8_t sps[] = { 0x67, 0x42, 0x00, 0x0a, 0xf8, 0x41, 0xa2 };
    uint8_t pps[] = { 0x68, 0xce, 0x3c, 0x80 };
    uint8_t asc[] = { 0x11, 0x90 };
    MP4AddH264SequenceParameterSet( f, v, sps, sizeof sps );
    MP4AddH264PictureParameterSet( f, v, pps, sizeof pps );
    MP4SetTrackESConfiguration( f, a, asc, sizeof asc );
    for ( unsigned i = 0; i < 6; ++i ) {
        uint8_t vb[6] = { 0, 0, 0, 2,
                          (uint8_t)( i % 2 == 0 ? 0x65 : 0x41 ), 0 };
        vb[5] = videoMarker( i );
        TASK_CHECK( MP4WriteSample( f, v, vb, 6, 1000, 0, i % 2 == 0 ) );
    }
    for ( unsigned i = 0; i < 4; ++i ) {
        uint8_t ab[3] = { 0x21, 0x10, 0 };
        ab[2] = audioMarker( i );
        TASK_CHECK( MP4WriteSample( f, a, ab, 3, 2000, 0, true ) );
    }
    MP4Close( f );

    f = openModify( path );
    MP4Timestamp actual = 0;
    TASK_CHECK( MP4TruncateMovie( f, 200, &actual ) );
    TASK_CHECK( actual == 160 );
    TASK_CHECK( MP4GetTrackNumberOfSamples( f, 1 ) == 4 );
    TASK_CHECK( MP4GetTrackNumberOfSamples( f, 2 ) == 4 );
    TASK_CHECK( MP4GetDuration( f ) == 160 );
    MP4Close( f );

    // Video keeps 4 samples; audio keeps all 4 (its end equals the cut).
    MP4FileHandle r = openRead( path );
    TASK_CHECK( MP4GetTrackNumberOfSamples( r, 1 ) == 4 );
    TASK_CHECK( MP4GetTrackNumberOfSamples( r, 2 ) == 4 );
    for ( unsigned i = 0; i < 4; ++i ) {
        Sample s = readSample( r, 1, i + 1 );
        TASK_CHECK( s.last == videoMarker( i ) );
    }
    MP4Close( r );
    std::remove( path.c_str() );
    return 0;
}

///////////////////////////////////////////////////////////////////////////////
// tables: stts/stsz/stss/sdtp/stsc and chunk addressing
///////////////////////////////////////////////////////////////////////////////

static int tables_variable_sizes()
{
    std::string path = scratch( "variable" );
    Clip c = createClip( path.c_str(), 1000, 25000, 48000, false );
    TASK_CHECK( c.file != MP4_INVALID_FILE_HANDLE );
    writeSamples( c, 6, true, false );
    MP4Close( c.file );

    MP4FileHandle f = openModify( path );
    MP4Timestamp actual = 0;
    TASK_CHECK( MP4TruncateMovie( f, 100, &actual ) );
    TASK_CHECK( actual == 80 );
    MP4Close( f );

    MP4FileHandle r = openRead( path );
    TASK_CHECK( MP4GetTrackNumberOfSamples( r, 1 ) == 2 );
    for ( unsigned i = 0; i < 2; ++i ) {
        Sample s = readSample( r, 1, i + 1 );
        TASK_CHECK( s.size == 6 + i );
        TASK_CHECK( s.last == videoMarker( i ) );
    }
    for ( unsigned i = 0; i < 2; ++i ) {
        Sample s = readSample( r, 2, i + 1 );
        TASK_CHECK( s.size == 3 + i );
        TASK_CHECK( s.last == audioMarker( i ) );
    }
    MP4Close( r );
    std::remove( path.c_str() );
    return 0;
}

static int tables_co64()
{
    std::string path = scratch( "co64" );
    Clip c = createClip( path.c_str(), 1000, 25000, 48000, true );
    TASK_CHECK( c.file != MP4_INVALID_FILE_HANDLE );
    writeSamples( c, 6, false, false );
    MP4Close( c.file );

    MP4FileHandle f = openModify( path );
    MP4Timestamp actual = 0;
    TASK_CHECK( MP4TruncateMovie( f, 100, &actual ) );
    TASK_CHECK( actual == 80 );
    MP4Close( f );

    TASK_CHECK( checkPrefix( path, 2, 2, 80 ) == 0 );
    std::remove( path.c_str() );
    return 0;
}

static int tables_sdtp()
{
    std::string path = scratch( "sdtp" );
    Clip c = createClip( path.c_str(), 1000, 25000, 48000, false );
    TASK_CHECK( c.file != MP4_INVALID_FILE_HANDLE );
    writeSamples( c, 6, false, true );
    MP4Close( c.file );

    MP4FileHandle f = openModify( path );
    MP4Timestamp actual = 0;
    TASK_CHECK( MP4TruncateMovie( f, 100, &actual ) );
    TASK_CHECK( actual == 80 );
    MP4Close( f );

    MP4FileHandle r = openRead( path );
    TASK_CHECK( MP4GetTrackNumberOfSamples( r, 1 ) == 2 );
    for ( unsigned i = 0; i < 2; ++i ) {
        Sample s = readSample( r, 1, i + 1 );
        TASK_CHECK( s.sync == ( i % 2 == 0 ) );
    }
    MP4Close( r );
    std::remove( path.c_str() );
    return 0;
}

// Three samples per chunk: truncating to four samples (a request of 160)
// keeps the first full chunk and cuts the second chunk from three samples down
// to one.  The first chunk's address is preserved, the half-cut chunk keeps its
// own address, and stsc describes both runs.
static int tables_chunk_split()
{
    std::string path = scratch( "chunksplit" );
    Clip c = createClip( path.c_str(), 1000, 25000, 48000, false );
    TASK_CHECK( c.file != MP4_INVALID_FILE_HANDLE );
    setChunking( c, 3000, 5760 );   // three samples per chunk
    writeSamples( c, 6, false, false );
    MP4Close( c.file );

    MP4FileHandle before = openRead( path );
    uint64_t v1 = MP4GetSampleFileOffset( before, 1, 1 );
    uint64_t v4 = MP4GetSampleFileOffset( before, 1, 4 );
    uint64_t a1 = MP4GetSampleFileOffset( before, 2, 1 );
    uint64_t a4 = MP4GetSampleFileOffset( before, 2, 4 );
    TASK_CHECK( MP4GetSampleFileOffset( before, 1, 2 ) == v1 + 6 );
    TASK_CHECK( MP4GetSampleFileOffset( before, 1, 3 ) == v1 + 12 );
    MP4Close( before );

    MP4FileHandle f = openModify( path );
    MP4Timestamp actual = 0;
    TASK_CHECK( MP4TruncateMovie( f, 160, &actual ) );
    TASK_CHECK( actual == 160 );
    TASK_CHECK( MP4GetTrackNumberOfSamples( f, 1 ) == 4 );
    TASK_CHECK( MP4GetTrackNumberOfSamples( f, 2 ) == 4 );
    MP4Close( f );

    MP4FileHandle r = openRead( path );
    TASK_CHECK( MP4GetTrackNumberOfSamples( r, 1 ) == 4 );
    TASK_CHECK( MP4GetTrackNumberOfSamples( r, 2 ) == 4 );
    // The first chunk keeps its address; sample 4 opens the half-cut chunk and
    // also keeps its original absolute address.
    TASK_CHECK( MP4GetSampleFileOffset( r, 1, 1 ) == v1 );
    TASK_CHECK( MP4GetSampleFileOffset( r, 1, 2 ) == v1 + 6 );
    TASK_CHECK( MP4GetSampleFileOffset( r, 1, 3 ) == v1 + 12 );
    TASK_CHECK( MP4GetSampleFileOffset( r, 1, 4 ) == v4 );
    TASK_CHECK( MP4GetSampleFileOffset( r, 2, 1 ) == a1 );
    TASK_CHECK( MP4GetSampleFileOffset( r, 2, 4 ) == a4 );
    for ( unsigned i = 0; i < 4; ++i ) {
        Sample s = readSample( r, 1, i + 1 );
        TASK_CHECK( s.last == videoMarker( i ) );
        TASK_CHECK( s.sync == ( i % 2 == 0 ) );
    }
    MP4Close( r );
    std::remove( path.c_str() );
    return 0;
}

// Warm all lookup caches by reading the whole file, then cut; the shortened
// state must be visible immediately on the same handle.
static int tables_warm_cache()
{
    std::string path = scratch( "warm" );
    Clip c = createClip( path.c_str(), 1000, 25000, 48000, false );
    TASK_CHECK( c.file != MP4_INVALID_FILE_HANDLE );
    writeSamples( c, 6, false, false );
    MP4Close( c.file );

    MP4FileHandle f = openModify( path );
    for ( MP4SampleId sid = 1; sid <= 6; ++sid ) {
        uint8_t* b = NULL; uint32_t n = 0;
        TASK_CHECK( MP4ReadSample( f, 1, sid, &b, &n ) );
        MP4Free( b );
        b = NULL;
        TASK_CHECK( MP4ReadSample( f, 2, sid, &b, &n ) );
        MP4Free( b );
    }
    MP4Timestamp actual = 0;
    TASK_CHECK( MP4TruncateMovie( f, 100, &actual ) );
    TASK_CHECK( MP4GetTrackNumberOfSamples( f, 1 ) == 2 );
    TASK_CHECK( MP4GetTrackNumberOfSamples( f, 2 ) == 2 );
    Sample s1 = readSample( f, 1, 1 );
    Sample s2 = readSample( f, 1, 2 );
    TASK_CHECK( s1.last == videoMarker( 0 ) );
    TASK_CHECK( s2.last == videoMarker( 1 ) );
    MP4Close( f );

    MP4FileHandle r = openRead( path );
    TASK_CHECK( MP4GetTrackNumberOfSamples( r, 1 ) == 2 );
    MP4Close( r );
    std::remove( path.c_str() );
    return 0;
}

///////////////////////////////////////////////////////////////////////////////
// resume: writing after a cut
///////////////////////////////////////////////////////////////////////////////

static int resume_append_and_reopen()
{
    std::string path = scratch( "resume" );
    Clip c = createClip( path.c_str(), 1000, 25000, 48000, false );
    TASK_CHECK( c.file != MP4_INVALID_FILE_HANDLE );
    setChunking( c, 2000, 3840 );
    writeSamples( c, 6, false, false );
    MP4Close( c.file );

    MP4FileHandle f = openModify( path );
    MP4Timestamp actual = 0;
    TASK_CHECK( MP4TruncateMovie( f, 100, &actual ) );
    TASK_CHECK( actual == 80 );

    uint8_t v[7] = { 0, 0, 0, 2, 0x65, 0, videoMarker( 2 ) };
    uint8_t a[4] = { 0x21, 0x10, 0, audioMarker( 2 ) };
    TASK_CHECK( MP4WriteSample( f, 1, v, sizeof v, 1000, 0, true ) );
    TASK_CHECK( MP4WriteSample( f, 2, a, sizeof a, 1920, 0, true ) );
    TASK_CHECK( MP4GetTrackNumberOfSamples( f, 1 ) == 3 );
    TASK_CHECK( MP4GetTrackNumberOfSamples( f, 2 ) == 3 );
    Sample v3 = readSample( f, 1, 3 );
    TASK_CHECK( v3.last == videoMarker( 2 ) );
    TASK_CHECK( v3.sync );
    MP4Close( f );

    MP4FileHandle r = openRead( path );
    TASK_CHECK( MP4GetTrackNumberOfSamples( r, 1 ) == 3 );
    TASK_CHECK( MP4GetTrackNumberOfSamples( r, 2 ) == 3 );
    TASK_CHECK( MP4GetDuration( r ) == 120 );
    for ( unsigned i = 0; i < 3; ++i ) {
        Sample s = readSample( r, 1, i + 1 );
        TASK_CHECK( s.last == videoMarker( i ) );
        TASK_CHECK( s.start == (MP4Timestamp)i * 1000 );
        TASK_CHECK( s.sync == ( i % 2 == 0 ) );
    }
    for ( unsigned i = 0; i < 3; ++i ) {
        Sample s = readSample( r, 2, i + 1 );
        TASK_CHECK( s.last == audioMarker( i ) );
        TASK_CHECK( s.start == (MP4Timestamp)i * 1920 );
    }
    MP4Close( r );
    std::remove( path.c_str() );
    return 0;
}

// Cut, append, then cut again.  Between the two cuts one appended sample is
// forced out to a new chunk while another stays in the memory buffer, so the
// second plan has to account for both kinds of pending tail.
static int resume_two_cuts()
{
    std::string path = scratch( "twocuts" );
    Clip c = createClip( path.c_str(), 1000, 25000, 48000, false );
    TASK_CHECK( c.file != MP4_INVALID_FILE_HANDLE );
    setChunking( c, 2000, 3840 );   // two samples per chunk
    writeSamples( c, 6, false, false );
    MP4Close( c.file );

    MP4FileHandle f = openModify( path );
    MP4Timestamp actual = 0;
    TASK_CHECK( MP4TruncateMovie( f, 100, &actual ) );
    TASK_CHECK( actual == 80 );
    TASK_CHECK( MP4GetTrackNumberOfSamples( f, 1 ) == 2 );

    // Append sample 3 (sync, DTS 2000) and force it out to a chunk by reading
    // it; the read flushes the pending buffer.
    uint8_t v3[7] = { 0, 0, 0, 2, 0x65, 0, videoMarker( 2 ) };
    uint8_t a3[4] = { 0x21, 0x10, 0, audioMarker( 2 ) };
    TASK_CHECK( MP4WriteSample( f, 1, v3, sizeof v3, 1000, 0, true ) );
    TASK_CHECK( MP4WriteSample( f, 2, a3, sizeof a3, 1920, 0, true ) );
    Sample flushed3 = readSample( f, 1, 3 );
    TASK_CHECK( flushed3.last == videoMarker( 2 ) );

    // Append sample 4 (non-sync, DTS 3000); it stays in the chunk buffer.
    uint8_t v4[7] = { 0, 0, 0, 2, 0x41, 0, videoMarker( 3 ) };
    uint8_t a4[4] = { 0x21, 0x10, 0, audioMarker( 3 ) };
    TASK_CHECK( MP4WriteSample( f, 1, v4, sizeof v4, 1000, 0, false ) );
    TASK_CHECK( MP4WriteSample( f, 2, a4, sizeof a4, 1920, 0, true ) );
    TASK_CHECK( MP4GetTrackNumberOfSamples( f, 1 ) == 4 );

    // Cut at 80 again: video sync candidates <= 80 are DTS 0 and DTS 2000.
    // Keeping DTS < 2000 removes both appended samples (one written chunk,
    // one still buffered) and leaves the original two-sample chunk.
    TASK_CHECK( MP4TruncateMovie( f, 80, &actual ) );
    TASK_CHECK( actual == 80 );
    TASK_CHECK( MP4GetTrackNumberOfSamples( f, 1 ) == 2 );
    TASK_CHECK( MP4GetTrackNumberOfSamples( f, 2 ) == 2 );
    TASK_CHECK( MP4GetDuration( f ) == 80 );
    MP4Close( f );

    TASK_CHECK( checkPrefix( path, 2, 2, 80 ) == 0 );
    std::remove( path.c_str() );
    return 0;
}

// After modifying an existing file, write more samples with a huge chunk
// duration so they never flush, then cut into that pending region.  The cut
// must count buffered samples without reading payload, and a subsequent
// append must close a single correct chunk.
static int resume_unflushed_chunk()
{
    std::string path = scratch( "pending" );
    Clip c = createClip( path.c_str(), 1000, 25000, 48000, false );
    TASK_CHECK( c.file != MP4_INVALID_FILE_HANDLE );
    writeSamples( c, 2, false, false );   // prefix that survives the cut
    MP4Close( c.file );

    MP4FileHandle f = openModify( path );
    // Pending samples 3..6 with no flushing until close.
    MP4SetTrackDurationPerChunk( f, 1, 1000000 );
    MP4SetTrackDurationPerChunk( f, 2, 1000000 );
    for ( unsigned i = 2; i < 6; ++i ) {
        uint8_t vb[6] = { 0, 0, 0, 2,
                          (uint8_t)( i % 2 == 0 ? 0x65 : 0x41 ), 0 };
        vb[5] = videoMarker( i );
        uint8_t ab[3] = { 0x21, 0x10, 0 };
        ab[2] = audioMarker( i );
        TASK_CHECK( MP4WriteSample( f, 1, vb, 6, 1000, 0, i % 2 == 0 ) );
        TASK_CHECK( MP4WriteSample( f, 2, ab, 3, 1920, 0, true ) );
    }
    TASK_CHECK( MP4GetTrackNumberOfSamples( f, 1 ) == 6 );

    MP4Timestamp actual = 0;
    TASK_CHECK( MP4TruncateMovie( f, 100, &actual ) );
    TASK_CHECK( actual == 80 );
    TASK_CHECK( MP4GetTrackNumberOfSamples( f, 1 ) == 2 );
    TASK_CHECK( MP4GetTrackNumberOfSamples( f, 2 ) == 2 );

    // Append sample 3; it joins the retained pending samples in the buffer.
    uint8_t v[6] = { 0, 0, 0, 2, 0x65, 0 };
    v[5] = videoMarker( 2 );
    uint8_t a[3] = { 0x21, 0x10, 0 };
    a[2] = audioMarker( 2 );
    TASK_CHECK( MP4WriteSample( f, 1, v, 6, 1000, 0, true ) );
    TASK_CHECK( MP4WriteSample( f, 2, a, 3, 1920, 0, true ) );
    MP4Close( f );

    MP4FileHandle r = openRead( path );
    TASK_CHECK( MP4GetTrackNumberOfSamples( r, 1 ) == 3 );
    TASK_CHECK( MP4GetTrackNumberOfSamples( r, 2 ) == 3 );
    for ( unsigned i = 0; i < 3; ++i ) {
        Sample s = readSample( r, 1, i + 1 );
        TASK_CHECK( s.last == videoMarker( i ) );
        TASK_CHECK( s.start == (MP4Timestamp)i * 1000 );
    }
    MP4Close( r );
    std::remove( path.c_str() );
    return 0;
}

// A handle whose retained samples are all still in the chunk buffer (e.g.
// right after cutting to zero and appending once) has no chunk offsets yet.
// A further cut must be accepted and must not resurrect anything.
static int resume_after_zero_then_append()
{
    std::string path = scratch( "zerobuf" );
    Clip c = createClip( path.c_str(), 1000, 25000, 48000, false );
    TASK_CHECK( c.file != MP4_INVALID_FILE_HANDLE );
    setChunking( c, 1000000, 1000000 );
    writeSamples( c, 6, false, false );
    MP4Close( c.file );

    MP4FileHandle f = openModify( path );
    MP4Timestamp actual = 99;
    TASK_CHECK( MP4TruncateMovie( f, 0, &actual ) );
    TASK_CHECK( actual == 0 );
    TASK_CHECK( MP4GetTrackNumberOfSamples( f, 1 ) == 0 );
    TASK_CHECK( MP4GetTrackNumberOfSamples( f, 2 ) == 0 );

    uint8_t v[6] = { 0, 0, 0, 2, 0x65, 0 };
    v[5] = videoMarker( 0 );
    uint8_t a[3] = { 0x21, 0x10, 0 };
    a[2] = audioMarker( 0 );
    TASK_CHECK( MP4WriteSample( f, 1, v, 6, 1000, 0, true ) );
    TASK_CHECK( MP4WriteSample( f, 2, a, 3, 1920, 0, true ) );

    // All retained samples are buffered; cutting again must succeed.
    TASK_CHECK( MP4TruncateMovie( f, 40, &actual ) );
    TASK_CHECK( actual == 0 );
    TASK_CHECK( MP4GetTrackNumberOfSamples( f, 1 ) == 0 );
    TASK_CHECK( MP4GetTrackNumberOfSamples( f, 2 ) == 0 );
    MP4Close( f );

    MP4FileHandle r = openRead( path );
    TASK_CHECK( MP4GetTrackNumberOfSamples( r, 1 ) == 0 );
    TASK_CHECK( MP4GetTrackNumberOfSamples( r, 2 ) == 0 );
    TASK_CHECK( MP4GetDuration( r ) == 0 );
    MP4Close( r );
    std::remove( path.c_str() );
    return 0;
}

// A truncated-and-appended file must match a reference file built by writing
// only the retained prefix plus the new tail.
static int resume_matches_reference()
{
    std::string cutPath = scratch( "refcut" );
    std::string refPath = scratch( "refplain" );

    Clip c = createClip( cutPath.c_str(), 1000, 25000, 48000, false );
    TASK_CHECK( c.file != MP4_INVALID_FILE_HANDLE );
    setChunking( c, 2000, 3840 );
    writeSamples( c, 6, false, false );
    MP4Close( c.file );

    MP4FileHandle f = openModify( cutPath );
    MP4Timestamp actual = 0;
    TASK_CHECK( MP4TruncateMovie( f, 100, &actual ) );
    uint8_t vt[7] = { 0, 0, 0, 2, 0x65, 0, videoMarker( 2 ) };
    uint8_t at[4] = { 0x21, 0x10, 0, audioMarker( 2 ) };
    TASK_CHECK( MP4WriteSample( f, 1, vt, sizeof vt, 1000, 0, true ) );
    TASK_CHECK( MP4WriteSample( f, 2, at, sizeof at, 1920, 0, true ) );
    MP4Close( f );

    // Reference: the retained prefix, then the same tail.
    Clip ref = createClip( refPath.c_str(), 1000, 25000, 48000, false );
    TASK_CHECK( ref.file != MP4_INVALID_FILE_HANDLE );
    setChunking( ref, 2000, 3840 );
    writeSamples( ref, 2, false, false );
    TASK_CHECK( MP4WriteSample( ref.file, 1, vt, sizeof vt, 1000, 0, true ) );
    TASK_CHECK( MP4WriteSample( ref.file, 2, at, sizeof at, 1920, 0, true ) );
    MP4Close( ref.file );

    MP4FileHandle cut = openRead( cutPath );
    MP4FileHandle plain = openRead( refPath );
    TASK_CHECK( MP4GetTrackNumberOfSamples( cut, 1 ) ==
                MP4GetTrackNumberOfSamples( plain, 1 ) );
    TASK_CHECK( MP4GetTrackNumberOfSamples( cut, 2 ) ==
                MP4GetTrackNumberOfSamples( plain, 2 ) );
    TASK_CHECK( MP4GetDuration( cut ) == MP4GetDuration( plain ) );
    for ( MP4TrackId t = 1; t <= 2; ++t ) {
        unsigned n = MP4GetTrackNumberOfSamples( cut, t );
        for ( unsigned i = 1; i <= n; ++i ) {
            Sample sc = readSample( cut, t, i );
            Sample sr = readSample( plain, t, i );
            TASK_CHECK( sc.last == sr.last );
            TASK_CHECK( sc.start == sr.start );
            TASK_CHECK( sc.duration == sr.duration );
            TASK_CHECK( sc.sync == sr.sync );
            TASK_CHECK( sc.size == sr.size );
        }
    }
    MP4Close( cut );
    MP4Close( plain );

    std::remove( cutPath.c_str() );
    std::remove( refPath.c_str() );
    return 0;
}

///////////////////////////////////////////////////////////////////////////////
// reject: unsupported layout and bad arguments, all atomic
///////////////////////////////////////////////////////////////////////////////

struct Snapshot {
    uint32_t videoCount;
    uint32_t audioCount;
    MP4Duration movie;
    std::vector<uint8_t> videoLast;
    std::vector<uint8_t> audioLast;
};

Snapshot snapshot( MP4FileHandle f )
{
    Snapshot s;
    s.videoCount = MP4GetTrackNumberOfSamples( f, 1 );
    s.audioCount = MP4GetTrackNumberOfSamples( f, 2 );
    s.movie = MP4GetDuration( f );
    for ( MP4TrackId t = 1; t <= 2; ++t ) {
        unsigned n = MP4GetTrackNumberOfSamples( f, t );
        std::vector<uint8_t>& out = ( t == 1 ? s.videoLast : s.audioLast );
        for ( unsigned i = 1; i <= n; ++i ) {
            Sample sm = readSample( f, t, i );
            out.push_back( sm.last );
        }
    }
    return s;
}

bool sameSnapshot( const Snapshot& a, const Snapshot& b )
{
    return a.videoCount == b.videoCount && a.audioCount == b.audioCount &&
           a.movie == b.movie && a.videoLast == b.videoLast &&
           a.audioLast == b.audioLast;
}

static int reject_null_output()
{
    std::string path = scratch( "nullout" );
    Clip c = createClip( path.c_str(), 1000, 25000, 48000, false );
    TASK_CHECK( c.file != MP4_INVALID_FILE_HANDLE );
    writeSamples( c, 6, false, false );
    MP4Close( c.file );

    MP4FileHandle f = openModify( path );
    Snapshot before = snapshot( f );
    TASK_CHECK( !MP4TruncateMovie( f, 100, NULL ) );
    TASK_CHECK( sameSnapshot( before, snapshot( f ) ) );
    MP4Close( f );
    std::remove( path.c_str() );
    return 0;
}

static int reject_invalid_handle()
{
    MP4Timestamp actual = 7;
    TASK_CHECK( !MP4TruncateMovie( MP4_INVALID_FILE_HANDLE, 100, &actual ) );
    TASK_CHECK( actual == 7 );
    return 0;
}

static int reject_read_only_handle()
{
    std::string path = scratch( "readonly" );
    Clip c = createClip( path.c_str(), 1000, 25000, 48000, false );
    TASK_CHECK( c.file != MP4_INVALID_FILE_HANDLE );
    writeSamples( c, 6, false, false );
    MP4Close( c.file );

    MP4FileHandle f = openRead( path );
    MP4Timestamp actual = 7;
    TASK_CHECK( !MP4TruncateMovie( f, 100, &actual ) );
    TASK_CHECK( actual == 7 );
    MP4Close( f );
    std::remove( path.c_str() );
    return 0;
}

static int reject_request_too_late()
{
    std::string path = scratch( "toolate" );
    Clip c = createClip( path.c_str(), 1000, 25000, 48000, false );
    TASK_CHECK( c.file != MP4_INVALID_FILE_HANDLE );
    writeSamples( c, 6, false, false );
    MP4Close( c.file );

    MP4FileHandle f = openModify( path );
    Snapshot before = snapshot( f );
    MP4Timestamp actual = 55;
    MP4Duration movie = MP4GetDuration( f );
    TASK_CHECK( !MP4TruncateMovie( f, movie + 1, &actual ) );
    TASK_CHECK( actual == 55 );
    TASK_CHECK( sameSnapshot( before, snapshot( f ) ) );
    MP4Close( f );
    std::remove( path.c_str() );
    return 0;
}

// A file with only a video track is outside the supported subset.
static int reject_unsupported_layout()
{
    std::string path = scratch( "noaudio" );
    MP4FileHandle f = MP4Create( path.c_str() );
    TASK_CHECK( f != MP4_INVALID_FILE_HANDLE );
    TASK_CHECK( MP4SetTimeScale( f, 1000 ) );
    MP4TrackId v = MP4AddH264VideoTrack( f, 25000, 1000, 16, 16, 66, 0, 10, 3 );
    uint8_t sps[] = { 0x67, 0x42, 0x00, 0x0a, 0xf8, 0x41, 0xa2 };
    uint8_t pps[] = { 0x68, 0xce, 0x3c, 0x80 };
    MP4AddH264SequenceParameterSet( f, v, sps, sizeof sps );
    MP4AddH264PictureParameterSet( f, v, pps, sizeof pps );
    for ( unsigned i = 0; i < 4; ++i ) {
        uint8_t vb[6] = { 0, 0, 0, 2,
                          (uint8_t)( i % 2 == 0 ? 0x65 : 0x41 ),
                          videoMarker( i ) };
        TASK_CHECK( MP4WriteSample( f, v, vb, sizeof vb, 1000, 0,
                                    i % 2 == 0 ) );
    }
    MP4Close( f );

    f = openModify( path );
    MP4Timestamp actual = 11;
    TASK_CHECK( !MP4TruncateMovie( f, 100, &actual ) );
    TASK_CHECK( actual == 11 );
    MP4Close( f );
    std::remove( path.c_str() );
    return 0;
}

// Two video tracks break the "exactly one avc1 video track" rule.
static int reject_two_video_tracks()
{
    std::string path = scratch( "twovideo" );
    MP4FileHandle f = MP4Create( path.c_str() );
    TASK_CHECK( f != MP4_INVALID_FILE_HANDLE );
    TASK_CHECK( MP4SetTimeScale( f, 1000 ) );
    MP4TrackId v1 = MP4AddH264VideoTrack( f, 25000, 1000, 16, 16, 66, 0, 10, 3 );
    MP4TrackId v2 = MP4AddH264VideoTrack( f, 25000, 1000, 16, 16, 66, 0, 10, 3 );
    MP4TrackId a = MP4AddAudioTrack( f, 48000, 1920, MP4_MPEG4_AUDIO_TYPE );
    uint8_t sps[] = { 0x67, 0x42, 0x00, 0x0a, 0xf8, 0x41, 0xa2 };
    uint8_t pps[] = { 0x68, 0xce, 0x3c, 0x80 };
    uint8_t asc[] = { 0x11, 0x90 };
    MP4AddH264SequenceParameterSet( f, v1, sps, sizeof sps );
    MP4AddH264PictureParameterSet( f, v1, pps, sizeof pps );
    MP4AddH264SequenceParameterSet( f, v2, sps, sizeof sps );
    MP4AddH264PictureParameterSet( f, v2, pps, sizeof pps );
    MP4SetTrackESConfiguration( f, a, asc, sizeof asc );
    for ( unsigned i = 0; i < 4; ++i ) {
        uint8_t vb[6] = { 0, 0, 0, 2,
                          (uint8_t)( i % 2 == 0 ? 0x65 : 0x41 ),
                          videoMarker( i ) };
        uint8_t ab[3] = { 0x21, 0x10, audioMarker( i ) };
        MP4WriteSample( f, v1, vb, sizeof vb, 1000, 0, i % 2 == 0 );
        MP4WriteSample( f, v2, vb, sizeof vb, 1000, 0, i % 2 == 0 );
        MP4WriteSample( f, a, ab, 3, 1920, 0, true );
    }
    MP4Close( f );

    f = openModify( path );
    MP4Timestamp actual = 11;
    TASK_CHECK( !MP4TruncateMovie( f, 100, &actual ) );
    TASK_CHECK( actual == 11 );
    MP4Close( f );
    std::remove( path.c_str() );
    return 0;
}

// A rejected call must not flush the pending buffer.  With a huge chunk
// duration all samples stay in memory; after a rejected request they must
// still be counted and readable.
static int reject_atomic_after_flush_trigger()
{
    std::string path = scratch( "atomicbuf" );
    Clip c = createClip( path.c_str(), 1000, 25000, 48000, false );
    TASK_CHECK( c.file != MP4_INVALID_FILE_HANDLE );
    setChunking( c, 1000000, 1000000 );
    writeSamples( c, 6, false, false );

    MP4Duration movie = MP4GetDuration( c.file );
    MP4Timestamp actual = 9;
    TASK_CHECK( !MP4TruncateMovie( c.file, movie + 5, &actual ) );
    TASK_CHECK( actual == 9 );
    TASK_CHECK( MP4GetTrackNumberOfSamples( c.file, 1 ) == 6 );
    TASK_CHECK( MP4GetTrackNumberOfSamples( c.file, 2 ) == 6 );
    Sample s6 = readSample( c.file, 1, 6 );
    TASK_CHECK( s6.last == videoMarker( 5 ) );
    MP4Close( c.file );

    MP4FileHandle r = openRead( path );
    TASK_CHECK( MP4GetTrackNumberOfSamples( r, 1 ) == 6 );
    TASK_CHECK( MP4GetTrackNumberOfSamples( r, 2 ) == 6 );
    MP4Close( r );
    std::remove( path.c_str() );
    return 0;
}

} // namespace

///////////////////////////////////////////////////////////////////////////////
// registration
///////////////////////////////////////////////////////////////////////////////

const struct task_case task_cases[] = {
    { "boundary", "common_cut",            boundary_common_cut },
    { "boundary", "per_track_predecessor", boundary_per_track_predecessor },
    { "boundary", "zero_empties",          boundary_zero_empties },
    { "boundary", "exact_integer",         boundary_exact_integer },
    { "boundary", "audio_end",             boundary_audio_end },

    { "tables",   "variable_sizes",        tables_variable_sizes },
    { "tables",   "co64",                  tables_co64 },
    { "tables",   "sdtp",                  tables_sdtp },
    { "tables",   "chunk_split",           tables_chunk_split },
    { "tables",   "warm_cache",            tables_warm_cache },

    { "resume",   "append_and_reopen",     resume_append_and_reopen },
    { "resume",   "two_cuts",              resume_two_cuts },
    { "resume",   "unflushed_chunk",       resume_unflushed_chunk },
    { "resume",   "matches_reference",     resume_matches_reference },
    { "resume",   "after_zero_then_append", resume_after_zero_then_append },

    { "reject",   "null_output",           reject_null_output },
    { "reject",   "invalid_handle",        reject_invalid_handle },
    { "reject",   "read_only_handle",      reject_read_only_handle },
    { "reject",   "request_too_late",      reject_request_too_late },
    { "reject",   "unsupported_layout",    reject_unsupported_layout },
    { "reject",   "two_video_tracks",      reject_two_video_tracks },
    { "reject",   "atomic_after_flush",    reject_atomic_after_flush_trigger },
};

const size_t task_case_count = sizeof( task_cases ) / sizeof( task_cases[0] );
