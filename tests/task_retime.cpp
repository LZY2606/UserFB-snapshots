/*
 * Tests for MP4RescaleTrackTimeScale().
 *
 * All fixtures are built with the in-tree library and then closed again, so
 * verifying them exercises the on-disk layout.  Timing is checked through the
 * public per-sample API and by parsing the closed file's moov atoms, which
 * makes the run encoding of stts/ctts, the mdhd duration/timeScale and the
 * edit list directly observable.  Sample bytes are compared with the original
 * payloads.  Only C/C++ and in-tree code is used.
 */

#include "../task_support/check.h"

#include <mp4v2/mp4v2.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cstdint>
#include <string>
#include <vector>

namespace {

///////////////////////////////////////////////////////////////////////////////
// small helpers

std::string g_dir = ".task-build";

std::string pathOf( const char* name )
{
    return g_dir + "/" + name;
}

bool fileExists( const char* path )
{
    FILE* f = std::fopen( path, "rb" );
    if( !f ) return false;
    std::fclose( f );
    return true;
}

// reference Q(t) = floor(t*newScale/oldScale).  The product is split into a
// quotient/remainder so no intermediate value overflows 64 bits; this is
// portable C++ and exact for the fixtures used here.
uint64_t qref( uint64_t t, uint32_t s, uint32_t n )
{
    uint64_t q = t / s;
    uint64_t r = t % s;
    // floor(t*n/s) == q*n + floor(r*n/s); r < s <= 2^32 - 1 so r*n fits.
    return q * (uint64_t)n + ( r * (uint64_t)n ) / s;
}

///////////////////////////////////////////////////////////////////////////////
// independent big-endian atom reader for closed-file verification

struct Atom {
    long off;
    uint64_t size;
    std::string type;
    int depth;
};

uint32_t be32( const uint8_t* p )
{
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

uint64_t be64( const uint8_t* p )
{
    uint64_t v = 0;
    for( int i = 0; i < 8; ++i ) v = (v << 8) | p[i];
    return v;
}

bool isContainer( const std::string& t )
{
    return t == "moov" || t == "trak" || t == "mdia" || t == "minf" ||
           t == "stbl" || t == "edts" || t == "dinf" || t == "udta" ||
           t == "mvex" || t == "moof" || t == "traf";
}

class AtomFile {
public:
    std::vector<uint8_t> data;
    std::vector<Atom> atoms;
    bool ok;

    explicit AtomFile( const char* path ) : ok(false)
    {
        FILE* f = std::fopen( path, "rb" );
        if( !f ) return;
        std::fseek( f, 0, SEEK_END );
        long n = std::ftell( f );
        if( n < 0 ) { std::fclose( f ); return; }
        std::fseek( f, 0, SEEK_SET );
        data.resize( (size_t)n );
        if( n > 0 && std::fread( &data[0], 1, (size_t)n, f ) != (size_t)n ) {
            std::fclose( f ); return;
        }
        std::fclose( f );
        walk( 0, (long)data.size(), 0 );
        ok = true;
    }

    const Atom* find( const std::string& type, int nth = 0 ) const
    {
        int seen = 0;
        for( size_t i = 0; i < atoms.size(); ++i ) {
            if( atoms[i].type == type ) {
                if( seen == nth ) return &atoms[i];
                seen++;
            }
        }
        return NULL;
    }

    const uint8_t* at( long off ) const { return &data[(size_t)off]; }

    // Table atoms: header is 8 bytes, then version/flags (4), then entryCount
    // (4), then entries.  stts/ctts entries are 8 bytes, stsc entries 12.
    struct Entry { uint32_t count; uint32_t value; };
    bool readTable( const std::string& type, std::vector<Entry>& out,
                    int nth = 0, int stride = 8 )
    {
        const Atom* a = find( type, nth );
        if( !a ) return false;
        const uint8_t* p = at( a->off );
        uint32_t count = be32( p + 12 );
        out.clear();
        for( uint32_t i = 0; i < count; ++i ) {
            const uint8_t* e = p + 16 + (uint64_t)i * stride;
            Entry en;
            en.count = be32( e );        // first entry field
            en.value = be32( e + 4 );    // second entry field
            out.push_back( en );
        }
        return true;
    }

    // read an unsigned 32-bit field at an absolute offset inside the atom
    // body (i.e. offset counts from the start of the size field).
    uint32_t readU32( const std::string& type, int offset, int nth = 0 ) const
    {
        const Atom* a = find( type, nth );
        if( !a ) return 0;
        return be32( at( a->off ) + offset );
    }

    // Read `count` consecutive 32-bit values from a table atom, starting at
    // absolute offset `firstValueOffset` (from the atom start), spaced by
    // `stride` bytes.  `countOffset` locates the entryCount field.
    bool readValues( const std::string& type, std::vector<uint32_t>& out,
                     int countOffset, int firstValueOffset, int stride,
                     int nth = 0 )
    {
        const Atom* a = find( type, nth );
        if( !a ) return false;
        const uint8_t* p = at( a->off );
        uint32_t count = be32( p + countOffset );
        out.clear();
        for( uint32_t i = 0; i < count; ++i )
            out.push_back( be32( p + firstValueOffset + (uint64_t)i * stride ) );
        return true;
    }

private:
    void walk( long start, long end, int depth )
    {
        long p = start;
        while( p + 8 <= end ) {
            uint32_t sz = be32( &data[(size_t)p] );
            std::string t( (const char*)&data[(size_t)p + 4], 4 );
            long hdr = 8;
            if( sz == 1 ) {
                sz = (uint32_t)be64( &data[(size_t)p + 8] );
                hdr = 16;
            }
            if( sz == 0 ) sz = (uint32_t)(end - p);
            Atom a;
            a.off = p;
            a.size = sz;
            a.type = t;
            a.depth = depth;
            atoms.push_back( a );
            if( isContainer( t ) )
                walk( p + hdr, p + sz, depth + 1 );
            if( (long)sz < 8 ) break;
            p += sz;
        }
    }
};

// overwrite a big-endian 32 bit field of a closed file at an absolute offset
bool patchU32( const char* path, long offset, uint32_t value )
{
    FILE* f = std::fopen( path, "r+b" );
    if( !f ) return false;
    if( std::fseek( f, offset, SEEK_SET ) != 0 ) { std::fclose( f ); return false; }
    uint8_t b[4] = { (uint8_t)(value >> 24), (uint8_t)(value >> 16),
                     (uint8_t)(value >> 8), (uint8_t)value };
    bool ok = std::fwrite( b, 1, 4, f ) == 4;
    std::fclose( f );
    return ok;
}

bool patchU8( const char* path, long offset, uint8_t value )
{
    FILE* f = std::fopen( path, "r+b" );
    if( !f ) return false;
    if( std::fseek( f, offset, SEEK_SET ) != 0 ) { std::fclose( f ); return false; }
    bool ok = std::fwrite( &value, 1, 1, f ) == 1;
    std::fclose( f );
    return ok;
}

///////////////////////////////////////////////////////////////////////////////
// fixture construction

struct SampleDef {
    uint32_t duration;
    uint32_t offset;
    bool sync;
    uint8_t tag;
};

struct Fixture {
    std::string path;
    MP4TrackId track;
    uint32_t scale;
    std::vector<SampleDef> samples;
    bool withCtts;
    bool withEdits;
    bool useChunkThreshold;
    uint32_t chunkThreshold;
    bool audio;             // mp4a instead of avc1
    uint32_t createFlags;
};

std::vector<uint8_t> payloadOf( const SampleDef& s, uint32_t size )
{
    std::vector<uint8_t> p( size );
    for( uint32_t i = 0; i < size; ++i )
        p[i] = (uint8_t)(s.tag + i * 3u);
    return p;
}

bool buildFixture( Fixture& fx, const char* name )
{
    fx.path = pathOf( name );
    std::remove( fx.path.c_str() );

    MP4FileHandle f = MP4CreateEx( fx.path.c_str(), fx.createFlags );
    if( !f ) return false;

    MP4TrackId t = fx.audio
        ? MP4AddAudioTrack( f, fx.scale, MP4_INVALID_DURATION,
                            MP4_MPEG4_AUDIO_TYPE )
        : MP4AddH264VideoTrack( f, fx.scale, MP4_INVALID_DURATION,
                                16, 16, 0x42, 0x00, 0x1e, 1 );
    if( t == MP4_INVALID_TRACK_ID ) { MP4Close( f, 0 ); return false; }
    fx.track = t;

    if( fx.useChunkThreshold )
        MP4SetTrackDurationPerChunk( f, t, fx.chunkThreshold );

    for( size_t i = 0; i < fx.samples.size(); ++i ) {
        const SampleDef& s = fx.samples[i];
        std::vector<uint8_t> p = payloadOf( s, 8 + (uint32_t)(i % 3) );
        if( !MP4WriteSample( f, t, &p[0], (uint32_t)p.size(), s.duration,
                             fx.withCtts ? s.offset : 0, s.sync ) ) {
            MP4Close( f, 0 );
            return false;
        }
    }

    if( fx.withEdits ) {
        // empty edit (media_time -1) then a rate-1 media segment
        uint64_t firstDts = fx.samples.empty() ? 0 : fx.samples[0].duration;
        MP4EditId e1 = MP4AddTrackEdit( f, t, MP4_INVALID_EDIT_ID,
                                        (MP4Timestamp)-1, 7, false );
        MP4EditId e2 = MP4AddTrackEdit( f, t, MP4_INVALID_EDIT_ID,
                                        firstDts, 30, false );
        if( e1 == MP4_INVALID_EDIT_ID || e2 == MP4_INVALID_EDIT_ID ) {
            MP4Close( f, 0 );
            return false;
        }
    }

    MP4Close( f, 0 );
    return fileExists( fx.path.c_str() );
}

// add a second, independent track to an already created file
bool addAudioTrackSample( MP4FileHandle f, MP4TrackId& outTrack,
                          uint32_t scale, uint32_t dur )
{
    outTrack = MP4AddAudioTrack( f, scale, MP4_INVALID_DURATION,
                                 MP4_MPEG4_AUDIO_TYPE );
    if( outTrack == MP4_INVALID_TRACK_ID ) return false;
    uint8_t b[4] = { 0x55, 0x55, 0x55, 0x55 };
    return MP4WriteSample( f, outTrack, b, 4, dur, 0, true );
}

///////////////////////////////////////////////////////////////////////////////
// public read helpers

bool readSampleById( MP4FileHandle f, MP4TrackId t, uint32_t id,
                     std::vector<uint8_t>& out, uint64_t& dts,
                     uint64_t& dur, uint64_t& off )
{
    uint8_t* p = NULL;
    uint32_t len = 0;
    MP4Timestamp st = 0;
    MP4Duration du = 0, ro = 0;
    if( !MP4ReadSample( f, t, id, &p, &len, &st, &du, &ro ) )
        return false;
    out.assign( p, p + len );
    MP4Free( p );
    dts = st; dur = du; off = ro;
    return true;
}

bool payloadMatches( const std::vector<uint8_t>& got, const SampleDef& s )
{
    for( size_t k = 0; k < got.size(); ++k )
        if( got[k] != (uint8_t)(s.tag + k * 3) ) return false;
    return true;
}

///////////////////////////////////////////////////////////////////////////////
// expected values and run-length reference

struct Expected {
    std::vector<uint64_t> dts;
    std::vector<uint64_t> dur;
    std::vector<uint64_t> off;
    uint64_t mediaDuration;
};

Expected expectRescale( const std::vector<SampleDef>& samples, uint32_t from,
                        uint32_t to, uint64_t oldMediaDuration, bool withCtts )
{
    Expected e;
    uint64_t d = 0;
    for( size_t i = 0; i < samples.size(); ++i ) {
        uint64_t next = d + samples[i].duration;
        uint64_t qd = qref( d, from, to );
        uint64_t qn = qref( next, from, to );
        e.dts.push_back( qd );
        e.dur.push_back( qn - qd );
        e.off.push_back( withCtts
                         ? qref( d + samples[i].offset, from, to ) - qd : 0 );
        d = next;
    }
    e.mediaDuration = qref( oldMediaDuration, from, to );
    return e;
}

struct RunTable { uint32_t count; uint32_t value; };

std::vector<RunTable> runLengthOf( const std::vector<uint64_t>& values )
{
    std::vector<RunTable> runs;
    for( size_t i = 0; i < values.size(); ++i ) {
        if( !runs.empty() && runs.back().value == (uint32_t)values[i] )
            runs.back().count++;
        else {
            RunTable r; r.count = 1; r.value = (uint32_t)values[i];
            runs.push_back( r );
        }
    }
    return runs;
}

bool runsMatch( const std::vector<AtomFile::Entry>& got,
                const std::vector<RunTable>& want )
{
    if( got.size() != want.size() ) return false;
    for( size_t i = 0; i < got.size(); ++i )
        if( got[i].count != want[i].count || got[i].value != want[i].value )
            return false;
    return true;
}

///////////////////////////////////////////////////////////////////////////////
// a canonical mixed fixture used by several cases

Fixture mixedFixture()
{
    Fixture fx;
    fx.scale = 1000;
    fx.withCtts = true;
    fx.withEdits = false;
    fx.useChunkThreshold = false;
    fx.audio = false;
    fx.createFlags = 0;
    SampleDef s;
    s.duration = 10; s.offset = 0;  s.sync = true;  s.tag = 1; fx.samples.push_back( s );
    s.duration = 20; s.offset = 5;  s.sync = false; s.tag = 2; fx.samples.push_back( s );
    s.duration = 30; s.offset = 0;  s.sync = true;  s.tag = 3; fx.samples.push_back( s );
    s.duration = 40; s.offset = 15; s.sync = false; s.tag = 4; fx.samples.push_back( s );
    return fx;
}

////////////////////////////////////////////////////////////////////////////////
// QUANTIZE group
///////////////////////////////////////////////////////////////////////////////

int quantize_endpoints_variable()
{
    Fixture fx = mixedFixture();
    TASK_CHECK( buildFixture( fx, "q_endpoints.mp4" ) );

    MP4FileHandle f = MP4Read( fx.path.c_str() );
    TASK_CHECK( f != MP4_INVALID_FILE_HANDLE );
    TASK_CHECK( MP4GetTrackTimeScale( f, fx.track ) == 1000 );
    TASK_CHECK( MP4GetTrackDuration( f, fx.track ) == 100 );
    TASK_CHECK( MP4GetSampleTime( f, fx.track, 4 ) == 60 );
    MP4Close( f, 0 );

    // capture the original sample bytes from the closed fixture
    std::vector<std::vector<uint8_t> > originalBytes;
    {
        f = MP4Read( fx.path.c_str() );
        TASK_CHECK( f != MP4_INVALID_FILE_HANDLE );
        for( uint32_t i = 1; i <= 4; ++i ) {
            std::vector<uint8_t> b;
            uint64_t d, u, o;
            TASK_CHECK( readSampleById( f, fx.track, i, b, d, u, o ) );
            originalBytes.push_back( b );
        }
        MP4Close( f, 0 );
    }

    f = MP4Modify( fx.path.c_str() );
    TASK_CHECK( f != MP4_INVALID_FILE_HANDLE );
    // warm per-sample and time caches with the old tables
    TASK_CHECK( MP4GetSampleTime( f, fx.track, 4 ) == 60 );
    TASK_CHECK( MP4GetSampleDuration( f, fx.track, 3 ) == 30 );
    TASK_CHECK( MP4GetSampleIdFromTime( f, fx.track, 35, false ) == 3 );

    TASK_CHECK( MP4RescaleTrackTimeScale( f, fx.track, 900 ) );
    TASK_CHECK( MP4GetTrackTimeScale( f, fx.track ) == 900 );
    TASK_CHECK( MP4GetTrackDuration( f, fx.track ) == 90 );

    Expected e = expectRescale( fx.samples, 1000, 900, 100, true );
    for( uint32_t i = 0; i < 4; ++i ) {
        TASK_CHECK( MP4GetSampleTime( f, fx.track, i + 1 ) == e.dts[i] );
        TASK_CHECK( MP4GetSampleDuration( f, fx.track, i + 1 ) == e.dur[i] );
        TASK_CHECK( MP4GetSampleRenderingOffset( f, fx.track, i + 1 ) == e.off[i] );
    }
    // warmed caches must answer with the new tables immediately
    TASK_CHECK( MP4GetSampleIdFromTime( f, fx.track, 54, false ) == 4 );
    TASK_CHECK( MP4GetSampleIdFromTime( f, fx.track, 26, false ) == 2 );

    // bytes unchanged while still open
    for( uint32_t i = 1; i <= 4; ++i ) {
        std::vector<uint8_t> b;
        uint64_t d, u, o;
        TASK_CHECK( readSampleById( f, fx.track, i, b, d, u, o ) );
        TASK_CHECK( b == originalBytes[i-1] );
    }
    MP4Close( f, 0 );

    // closed-file atoms
    AtomFile af( fx.path.c_str() );
    TASK_CHECK( af.ok );
    std::vector<AtomFile::Entry> stts, ctts;
    TASK_CHECK( af.readTable( "stts", stts ) );
    TASK_CHECK( af.readTable( "ctts", ctts ) );
    TASK_CHECK( runsMatch( stts, runLengthOf( e.dur ) ) );
    TASK_CHECK( runsMatch( ctts, runLengthOf( e.off ) ) );
    TASK_CHECK( af.readU32( "mdhd", 20 ) == 900 );  // v0 timeScale
    TASK_CHECK( af.readU32( "mdhd", 24 ) == 90 );   // v0 duration
    TASK_CHECK( af.readU32( "mvhd", 20 ) == 1000 ); // movie time scale
    // tkhd duration left at the original movie-scaled value
    TASK_CHECK( af.readU32( "tkhd", 28 ) == 100 );

    f = MP4Read( fx.path.c_str() );
    TASK_CHECK( f != MP4_INVALID_FILE_HANDLE );
    TASK_CHECK( MP4GetTrackTimeScale( f, fx.track ) == 900 );
    TASK_CHECK( MP4GetTrackDuration( f, fx.track ) == 90 );
    for( uint32_t i = 1; i <= 4; ++i ) {
        std::vector<uint8_t> b;
        uint64_t d, u, o;
        TASK_CHECK( readSampleById( f, fx.track, i, b, d, u, o ) );
        TASK_CHECK( b == originalBytes[i-1] );
        TASK_CHECK( d == e.dts[i-1] && u == e.dur[i-1] && o == e.off[i-1] );
    }
    MP4Close( f, 0 );
    return 0;
}

int quantize_merge_and_split()
{
    // A uniform 3-tick 1000-Hz stts splits into a repeating 2/3 pattern at
    // 900 Hz, and adjacent equal deltas are merged back into runs.
    Fixture fx;
    fx.scale = 1000;
    fx.withCtts = true;
    fx.withEdits = false;
    fx.useChunkThreshold = false;
    fx.audio = false;
    fx.createFlags = 0;
    for( int i = 0; i < 10; ++i ) {
        SampleDef s;
        s.duration = 3;
        // offsets 0 and 1 both quantize to 0 at 1000->900, so all ctts
        // offsets collapse into a single run.
        s.offset = ( i % 2 ) ? 1 : 0;
        s.sync = true;
        s.tag = (uint8_t)i;
        fx.samples.push_back( s );
    }
    TASK_CHECK( buildFixture( fx, "q_split.mp4" ) );

    MP4FileHandle f = MP4Read( fx.path.c_str() );
    TASK_CHECK( f != MP4_INVALID_FILE_HANDLE );
    TASK_CHECK( MP4GetTrackDuration( f, fx.track ) == 30 );
    MP4Close( f, 0 );

    f = MP4Modify( fx.path.c_str() );
    TASK_CHECK( f != MP4_INVALID_FILE_HANDLE );
    TASK_CHECK( MP4RescaleTrackTimeScale( f, fx.track, 900 ) );
    TASK_CHECK( MP4GetTrackTimeScale( f, fx.track ) == 900 );
    // sample 2 spans DTS 3..6 -> Q(3)=2, Q(6)=5, so its duration is 3
    TASK_CHECK( MP4GetSampleTime( f, fx.track, 2 ) == 2 );
    TASK_CHECK( MP4GetSampleDuration( f, fx.track, 2 ) == 3 );
    MP4Close( f, 0 );

    AtomFile af( fx.path.c_str() );
    TASK_CHECK( af.ok );
    std::vector<AtomFile::Entry> stts, ctts;
    TASK_CHECK( af.readTable( "stts", stts ) );
    TASK_CHECK( af.readTable( "ctts", ctts ) );
    Expected e = expectRescale( fx.samples, 1000, 900, 30, true );
    std::vector<RunTable> wantStts = runLengthOf( e.dur );
    std::vector<RunTable> wantCtts = runLengthOf( e.off );
    TASK_CHECK( runsMatch( stts, wantStts ) );
    TASK_CHECK( runsMatch( ctts, wantCtts ) );

    // the uniform 3-tick run splits into per-sample durations 2 and 3
    bool sawTwo = false, sawThree = false;
    for( size_t i = 0; i < e.dur.size(); ++i ) {
        if( e.dur[i] == 2 ) sawTwo = true;
        if( e.dur[i] == 3 ) sawThree = true;
    }
    TASK_CHECK( sawTwo && sawThree );
    TASK_CHECK( wantStts.size() >= 2 );
    // the alternating 0/1 offsets are not all equal after quantization, so
    // adjacent equal values must still have merged (runs alternate 0/1)
    TASK_CHECK( wantCtts.size() == 10 );
    for( size_t i = 0; i < wantCtts.size(); ++i ) {
        TASK_CHECK( wantCtts[i].count == 1 );
        TASK_CHECK( wantCtts[i].value == ( i % 2 ? 1u : 0u ) );
    }
    return 0;
}

int quantize_64bit_endpoints()
{
    // 64 bit time atoms exercise endpoint arithmetic above 2^32 ticks.
    Fixture fx;
    fx.scale = 1000;
    fx.withCtts = true;
    fx.withEdits = false;
    fx.useChunkThreshold = false;
    fx.audio = false;
    fx.createFlags = MP4_CREATE_64BIT_TIME;
    // two ~4e9-tick samples whose sum exceeds 2^32 while each converted
    // per-sample delta still fits the 32-bit stts field.
    uint32_t big = 4000000000u;
    uint32_t newScale = 999;
    SampleDef s; s.duration = big; s.offset = 0; s.sync = true; s.tag = 1;
    fx.samples.push_back( s );
    s.duration = big; s.offset = 123456789u; s.sync = false; s.tag = 2;
    fx.samples.push_back( s );

    TASK_CHECK( buildFixture( fx, "q_64.mp4" ) );
    std::string p = fx.path;
    MP4TrackId t = fx.track;

    MP4FileHandle f = MP4Read( p.c_str() );
    TASK_CHECK( f != MP4_INVALID_FILE_HANDLE );
    TASK_CHECK( MP4GetTrackDuration( f, t ) == (uint64_t)big * 2 );
    MP4Close( f, 0 );

    f = MP4Modify( p.c_str() );
    TASK_CHECK( f != MP4_INVALID_FILE_HANDLE );
    TASK_CHECK( MP4RescaleTrackTimeScale( f, t, newScale ) );
    TASK_CHECK( MP4GetTrackTimeScale( f, t ) == newScale );

    Expected e = expectRescale( fx.samples, 1000, newScale, (uint64_t)big * 2, true );
    TASK_CHECK( MP4GetSampleTime( f, t, 1 ) == e.dts[0] );
    TASK_CHECK( MP4GetSampleDuration( f, t, 1 ) == e.dur[0] );
    TASK_CHECK( MP4GetSampleTime( f, t, 2 ) == e.dts[1] );
    TASK_CHECK( MP4GetSampleDuration( f, t, 2 ) == e.dur[1] );
    TASK_CHECK( MP4GetSampleRenderingOffset( f, t, 2 ) == e.off[1] );
    TASK_CHECK( MP4GetTrackDuration( f, t ) == e.mediaDuration );
    TASK_CHECK( MP4GetSampleIdFromTime( f, t, e.dts[1], false ) == 2 );
    MP4Close( f, 0 );

    // reopened values and 64-bit mdhd field
    f = MP4Read( p.c_str() );
    TASK_CHECK( f != MP4_INVALID_FILE_HANDLE );
    TASK_CHECK( MP4GetTrackTimeScale( f, t ) == newScale );
    TASK_CHECK( MP4GetSampleTime( f, t, 2 ) == e.dts[1] );
    TASK_CHECK( MP4GetTrackDuration( f, t ) == e.mediaDuration );
    MP4Close( f, 0 );

    AtomFile af( p.c_str() );
    TASK_CHECK( af.ok );
    // v1 mdhd: header(8)+version/flags(4)+creationTime(8)+modTime(8)
    // -> timeScale at +28, duration(8) at +32.
    TASK_CHECK( af.readU32( "mdhd", 28 ) == newScale );
    TASK_CHECK( be64( af.at( af.find( "mdhd" )->off ) + 32 ) == e.mediaDuration );
    return 0;
}

int quantize_audio_track()
{
    // mp4a with a non-trivial fixed sample duration and offsets.
    Fixture fx;
    fx.scale = 44100;
    fx.withCtts = true;
    fx.withEdits = false;
    fx.useChunkThreshold = false;
    fx.audio = true;
    fx.createFlags = 0;
    for( int i = 0; i < 5; ++i ) {
        SampleDef s;
        s.duration = ( i == 2 ) ? 1000 : 1024;
        s.offset = 0;
        s.sync = true;
        s.tag = (uint8_t)(i + 20);
        fx.samples.push_back( s );
    }
    TASK_CHECK( buildFixture( fx, "q_audio.mp4" ) );

    MP4FileHandle f = MP4Modify( fx.path.c_str() );
    TASK_CHECK( f != MP4_INVALID_FILE_HANDLE );
    TASK_CHECK( MP4GetTrackTimeScale( f, fx.track ) == 44100 );
    TASK_CHECK( MP4RescaleTrackTimeScale( f, fx.track, 48000 ) );
    TASK_CHECK( MP4GetTrackTimeScale( f, fx.track ) == 48000 );

    Expected e = expectRescale( fx.samples, 44100, 48000,
                                MP4GetTrackDuration( f, fx.track ), false );
    // old duration for the expectation is the sum; recompute explicitly
    uint64_t oldDur = 0;
    for( size_t i = 0; i < fx.samples.size(); ++i ) oldDur += fx.samples[i].duration;
    Expected e2 = expectRescale( fx.samples, 44100, 48000, oldDur, false );
    TASK_CHECK( MP4GetTrackDuration( f, fx.track ) == e2.mediaDuration );
    for( uint32_t i = 0; i < 5; ++i ) {
        TASK_CHECK( MP4GetSampleTime( f, fx.track, i + 1 ) == e2.dts[i] );
        TASK_CHECK( MP4GetSampleDuration( f, fx.track, i + 1 ) == e2.dur[i] );
    }
    (void)e;
    MP4Close( f, 0 );

    f = MP4Read( fx.path.c_str() );
    TASK_CHECK( f != MP4_INVALID_FILE_HANDLE );
    TASK_CHECK( MP4GetTrackTimeScale( f, fx.track ) == 48000 );
    for( uint32_t i = 0; i < 5; ++i ) {
        std::vector<uint8_t> b;
        uint64_t d, u, o;
        TASK_CHECK( readSampleById( f, fx.track, i + 1, b, d, u, o ) );
        TASK_CHECK( b.size() == 8 + (i % 3) );
        TASK_CHECK( payloadMatches( b, fx.samples[i] ) );
        TASK_CHECK( d == e2.dts[i] && u == e2.dur[i] );
    }
    MP4Close( f, 0 );
    return 0;
}

///////////////////////////////////////////////////////////////////////////////
// STATE group
///////////////////////////////////////////////////////////////////////////////

int state_pending_chunk_and_append()
{
    // A duration based chunking policy and an unflushed chunk, then rescale,
    // then append in the new time scale; check chunk membership.
    Fixture fx;
    fx.scale = 1000;
    fx.withCtts = false;
    fx.withEdits = false;
    fx.useChunkThreshold = true;
    fx.chunkThreshold = 50;
    fx.audio = false;
    fx.createFlags = 0;
    for( int i = 0; i < 3; ++i ) {
        SampleDef s; s.duration = 10; s.offset = 0; s.sync = true;
        s.tag = (uint8_t)i;
        fx.samples.push_back( s );
    }

    std::string p = pathOf( "s_pending.mp4" );
    std::remove( p.c_str() );
    fx.path = p;
    MP4FileHandle f = MP4CreateEx( p.c_str(), 0 );
    TASK_CHECK( f != MP4_INVALID_FILE_HANDLE );
    MP4TrackId t = MP4AddH264VideoTrack( f, fx.scale, MP4_INVALID_DURATION,
                                         16, 16, 0x42, 0x00, 0x1e, 1 );
    TASK_CHECK( t != MP4_INVALID_TRACK_ID );
    TASK_CHECK( MP4SetTrackDurationPerChunk( f, t, fx.chunkThreshold ) );
    MP4Duration got = 0;
    TASK_CHECK( MP4GetTrackDurationPerChunk( f, t, &got ) );
    TASK_CHECK( got == 50 );

    // three samples, 30 ticks total, stay buffered (< 50 threshold)
    for( size_t i = 0; i < fx.samples.size(); ++i ) {
        std::vector<uint8_t> b = payloadOf( fx.samples[i], 6 );
        TASK_CHECK( MP4WriteSample( f, t, &b[0], (uint32_t)b.size(),
                                     fx.samples[i].duration, 0, true ) );
    }

    // warm the per-sample timing cache with the buffered (old scale) table;
    // sample bytes cannot be read until the chunk is flushed.
    TASK_CHECK( MP4GetSampleTime( f, t, 2 ) == 10 );
    TASK_CHECK( MP4GetSampleDuration( f, t, 1 ) == 10 );
    TASK_CHECK( MP4GetSampleIdFromTime( f, t, 15, false ) == 2 );

    TASK_CHECK( MP4RescaleTrackTimeScale( f, t, 900 ) );
    TASK_CHECK( MP4GetTrackTimeScale( f, t ) == 900 );
    TASK_CHECK( MP4GetTrackDurationPerChunk( f, t, &got ) );
    TASK_CHECK( got == 45 );                 // max(1, Q(50)) = 45
    TASK_CHECK( MP4GetSampleDuration( f, t, 1 ) == 9 );
    TASK_CHECK( MP4GetSampleTime( f, t, 3 ) == 18 );

    // append in the new scale; total is 27+999 > 45 so it closes the chunk
    SampleDef s4; s4.duration = 999; s4.offset = 0; s4.sync = true; s4.tag = 9;
    std::vector<uint8_t> b4 = payloadOf( s4, 6 );
    TASK_CHECK( MP4WriteSample( f, t, &b4[0], (uint32_t)b4.size(), 999, 0, true ) );

    TASK_CHECK( MP4GetSampleTime( f, t, 4 ) == 27 );
    TASK_CHECK( MP4GetSampleDuration( f, t, 4 ) == 999 );
    MP4Close( f, 0 );

    f = MP4Read( p.c_str() );
    TASK_CHECK( f != MP4_INVALID_FILE_HANDLE );
    TASK_CHECK( MP4GetTrackTimeScale( f, t ) == 900 );
    for( uint32_t i = 1; i <= 4; ++i ) {
        std::vector<uint8_t> b;
        uint64_t d, u, o;
        TASK_CHECK( readSampleById( f, t, i, b, d, u, o ) );
        TASK_CHECK( b.size() == 6 );
        if( i <= 3 ) {
            TASK_CHECK( payloadMatches( b, fx.samples[i-1] ) );
            TASK_CHECK( d == qref( (uint64_t)(i - 1) * 10, 1000, 900 ) );
            TASK_CHECK( u == 9 );
        } else {
            TASK_CHECK( payloadMatches( b, s4 ) );
            TASK_CHECK( d == 27 );
            TASK_CHECK( u == 999 );
        }
    }
    // the buffered samples stay grouped with the appended one: the appended
    // 999 ticks push the chunk past the converted 45-tick threshold and it
    // closes as a single chunk of four samples.
    AtomFile af( p.c_str() );
    TASK_CHECK( af.ok );
    std::vector<AtomFile::Entry> stsc;
    TASK_CHECK( af.readTable( "stsc", stsc, 0, 12 ) );
    TASK_CHECK( stsc.size() == 1 );
    TASK_CHECK( stsc[0].count == 1 );      // firstChunk
    TASK_CHECK( stsc[0].value == 4 );      // four samples in the chunk
    MP4Close( f, 0 );
    return 0;
}

int state_second_chunk_after_rescale()
{
    // Sample-count independent, duration based chunking: after rescaling a
    // pending chunk, appending samples in the new scale must cross the
    // converted threshold and start a second chunk.
    std::string p = pathOf( "s_second_chunk.mp4" );
    std::remove( p.c_str() );
    MP4FileHandle f = MP4CreateEx( p.c_str(), 0 );
    TASK_CHECK( f != MP4_INVALID_FILE_HANDLE );
    MP4TrackId t = MP4AddH264VideoTrack( f, 2000, MP4_INVALID_DURATION,
                                         16, 16, 0x42, 0x00, 0x1e, 1 );
    TASK_CHECK( t != MP4_INVALID_TRACK_ID );
    // threshold 2000 (one second); two 100-tick samples stay buffered
    TASK_CHECK( MP4SetTrackDurationPerChunk( f, t, 2000 ) );
    uint8_t b[4] = { 1, 2, 3, 4 };
    TASK_CHECK( MP4WriteSample( f, t, b, 4, 100, 0, true ) );
    TASK_CHECK( MP4WriteSample( f, t, b, 4, 100, 0, true ) );
    TASK_CHECK( MP4GetSampleTime( f, t, 2 ) == 100 );

    // rescale to 1000: threshold becomes Q(2000)=1000, buffered total Q(200)=100
    TASK_CHECK( MP4RescaleTrackTimeScale( f, t, 1000 ) );
    MP4Duration got = 0;
    TASK_CHECK( MP4GetTrackDurationPerChunk( f, t, &got ) );
    TASK_CHECK( got == 1000 );
    TASK_CHECK( MP4GetSampleTime( f, t, 2 ) == 50 );

    // the buffered total is now Q(200)=100 ticks.  The first appended sample
    // (900 ticks) reaches the converted 1000-tick threshold exactly, so
    // IsChunkFull (>=) closes the chunk holding the two buffered samples and
    // the appended one.
    TASK_CHECK( MP4WriteSample( f, t, b, 4, 900, 0, true ) );
    // the next appended sample starts a fresh chunk
    uint8_t c[4] = { 5, 6, 7, 8 };
    TASK_CHECK( MP4WriteSample( f, t, c, 4, 900, 0, true ) );
    TASK_CHECK( MP4GetSampleTime( f, t, 4 ) == 100 + 900 );
    MP4Close( f, 0 );

    f = MP4Read( p.c_str() );
    TASK_CHECK( f != MP4_INVALID_FILE_HANDLE );
    TASK_CHECK( MP4GetTrackTimeScale( f, t ) == 1000 );
    TASK_CHECK( MP4GetSampleTime( f, t, 2 ) == 50 );
    TASK_CHECK( MP4GetSampleDuration( f, t, 3 ) == 900 );
    std::vector<uint8_t> bb;
    uint64_t d, u, o;
    TASK_CHECK( readSampleById( f, t, 4, bb, d, u, o ) );
    TASK_CHECK( d == 1000 );
    TASK_CHECK( bb.size() == 4 && bb[0] == 5 && bb[3] == 8 );
    // two chunks: [samples 1..3] then [sample 4]
    AtomFile af( p.c_str() );
    TASK_CHECK( af.ok );
    std::vector<AtomFile::Entry> stsc;
    TASK_CHECK( af.readTable( "stsc", stsc, 0, 12 ) );
    TASK_CHECK( stsc.size() == 2 );
    TASK_CHECK( stsc[0].value == 3 );
    TASK_CHECK( stsc[1].count == 2 );
    TASK_CHECK( stsc[1].value == 1 );
    MP4Close( f, 0 );
    return 0;
}

int state_edits_and_other_tracks()
{
    // Non-empty edit media times convert; empty edits keep -1; segment
    // durations, tkhd/mvhd and a second track stay untouched.
    std::string p = pathOf( "s_edits.mp4" );
    std::remove( p.c_str() );
    MP4FileHandle f = MP4CreateEx( p.c_str(), 0 );
    TASK_CHECK( f != MP4_INVALID_FILE_HANDLE );
    MP4TrackId v = MP4AddH264VideoTrack( f, 1000, MP4_INVALID_DURATION,
                                         16, 16, 0x42, 0x00, 0x1e, 1 );
    TASK_CHECK( v != MP4_INVALID_TRACK_ID );
    MP4TrackId a = MP4_INVALID_TRACK_ID;
    TASK_CHECK( addAudioTrackSample( f, a, 48000, 960 ) );
    MP4TrackId a2 = MP4_INVALID_TRACK_ID;
    TASK_CHECK( addAudioTrackSample( f, a2, 48000, 960 ) );
    (void)a2;

    SampleDef s;
    s.duration = 10; s.offset = 0; s.sync = true; s.tag = 1; uint8_t b1[6]; for(int k=0;k<6;k++) b1[k]=(uint8_t)(1+k*3);
    TASK_CHECK( MP4WriteSample( f, v, b1, 6, s.duration, s.offset, true ) );
    s.duration = 20; s.offset = 5; s.tag = 2; uint8_t b2[6]; for(int k=0;k<6;k++) b2[k]=(uint8_t)(2+k*3);
    TASK_CHECK( MP4WriteSample( f, v, b2, 6, s.duration, s.offset, true ) );
    s.duration = 30; s.offset = 0; s.tag = 3; uint8_t b3[6]; for(int k=0;k<6;k++) b3[k]=(uint8_t)(3+k*3);
    TASK_CHECK( MP4WriteSample( f, v, b3, 6, s.duration, s.offset, true ) );

    MP4EditId e1 = MP4AddTrackEdit( f, v, MP4_INVALID_EDIT_ID,
                                    (MP4Timestamp)-1, 7, false );
    MP4EditId e2 = MP4AddTrackEdit( f, v, MP4_INVALID_EDIT_ID, 10, 30, false );
    TASK_CHECK( e1 != MP4_INVALID_EDIT_ID && e2 != MP4_INVALID_EDIT_ID );

    uint64_t mvDur = MP4GetDuration( f );
    uint64_t mvScale = MP4GetTimeScale( f );
    uint64_t aScale = MP4GetTrackTimeScale( f, a );
    uint64_t aDur = MP4GetTrackDuration( f, a );
    uint64_t vtk = 0;    // captured via atoms after close
    MP4Close( f, 0 );

    AtomFile before( p.c_str() );
    TASK_CHECK( before.ok );
    vtk = before.readU32( "tkhd", 28 );

    f = MP4Modify( p.c_str() );
    TASK_CHECK( f != MP4_INVALID_FILE_HANDLE );
    TASK_CHECK( MP4GetTrackNumberOfEdits( f, v ) == 2 );
    TASK_CHECK( MP4GetTrackEditMediaStart( f, v, e1 ) == 0xFFFFFFFFu ); // empty edit
    TASK_CHECK( MP4GetTrackEditMediaStart( f, v, e2 ) == 10 );

    TASK_CHECK( MP4RescaleTrackTimeScale( f, v, 900 ) );
    TASK_CHECK( MP4GetTrackTimeScale( f, v ) == 900 );
    TASK_CHECK( MP4GetTrackTimeScale( f, a ) == aScale );
    TASK_CHECK( MP4GetTrackDuration( f, a ) == aDur );

    // edit queries through the warm cache immediately use the new tables
    TASK_CHECK( MP4GetTrackEditMediaStart( f, v, e1 ) == 0xFFFFFFFFu ); // empty edit
    TASK_CHECK( MP4GetTrackEditMediaStart( f, v, e2 ) == 9 );
    TASK_CHECK( MP4GetTrackEditDuration( f, v, e1 ) == 7 );
    TASK_CHECK( MP4GetTrackEditDuration( f, v, e2 ) == 30 );
    TASK_CHECK( MP4GetDuration( f ) == mvDur );
    TASK_CHECK( MP4GetTimeScale( f ) == mvScale );
    MP4Close( f, 0 );

    AtomFile after( p.c_str() );
    TASK_CHECK( after.ok );
    // video elst is the first elst atom; the audio track has none.
    // v0 entries: segDur u32, mediaTime u32, rate u16, reserved u16 (12 bytes)
    const Atom* elstAtom = after.find( "elst", 0 );
    TASK_CHECK( elstAtom != NULL );
    const uint8_t* q = after.at( elstAtom->off );
    TASK_CHECK( be32( q + 12 ) == 2 );                     // entryCount
    TASK_CHECK( be32( q + 16 ) == 7 );                     // segDur 1
    TASK_CHECK( be32( q + 20 ) == 0xFFFFFFFFu );           // empty edit -1
    TASK_CHECK( be32( q + 28 ) == 30 );                    // segDur 2
    TASK_CHECK( be32( q + 32 ) == 9 );                     // converted mediaTime
    TASK_CHECK( after.readU32( "tkhd", 28 ) == vtk );
    TASK_CHECK( after.readU32( "mvhd", 20 ) == mvScale );

    f = MP4Read( p.c_str() );
    TASK_CHECK( f != MP4_INVALID_FILE_HANDLE );
    TASK_CHECK( MP4GetTrackTimeScale( f, v ) == 900 );
    TASK_CHECK( MP4GetTrackEditMediaStart( f, v, e1 ) == 0xFFFFFFFFu ); // empty edit
    TASK_CHECK( MP4GetTrackEditMediaStart( f, v, e2 ) == 9 );
    TASK_CHECK( MP4GetSampleTime( f, v, 2 ) == 9 );
    MP4Close( f, 0 );
    return 0;
}

int state_empty_edit_nonunit_rate()
{
    // An empty edit is defined by media_time == -1, not by its rate field.
    // An empty edit stored with rate 0 (dwell) is accepted, keeps -1, and a
    // following ordinary media segment is converted.
    std::string p = pathOf( "s_empty_dwell.mp4" );
    std::remove( p.c_str() );
    MP4FileHandle f = MP4CreateEx( p.c_str(), 0 );
    TASK_CHECK( f != MP4_INVALID_FILE_HANDLE );
    MP4TrackId t = MP4AddH264VideoTrack( f, 1000, MP4_INVALID_DURATION,
                                         16, 16, 0x42, 0x00, 0x1e, 1 );
    TASK_CHECK( t != MP4_INVALID_TRACK_ID );
    for( int i = 0; i < 3; ++i ) {
        uint8_t b[4] = { (uint8_t)i, 1, 2, 3 };
        TASK_CHECK( MP4WriteSample( f, t, b, 4, 10, 0, true ) );
    }
    // empty edit with dwell=true  -> media_time -1, rate 0
    MP4EditId e1 = MP4AddTrackEdit( f, t, MP4_INVALID_EDIT_ID,
                                    (MP4Timestamp)-1, 5, true );
    TASK_CHECK( e1 != MP4_INVALID_EDIT_ID );
    MP4EditId e2 = MP4AddTrackEdit( f, t, MP4_INVALID_EDIT_ID, 10, 30, false );
    TASK_CHECK( e2 != MP4_INVALID_EDIT_ID );
    MP4Close( f, 0 );

    f = MP4Modify( p.c_str() );
    TASK_CHECK( f != MP4_INVALID_FILE_HANDLE );
    // confirm the crafted layout: empty edit has media_time -1
    TASK_CHECK( MP4GetTrackEditMediaStart( f, t, e1 ) == 0xFFFFFFFFu );
    TASK_CHECK( MP4GetTrackEditDwell( f, t, e1 ) == 1 );   // rate 0
    TASK_CHECK( MP4RescaleTrackTimeScale( f, t, 900 ) );
    TASK_CHECK( MP4GetTrackTimeScale( f, t ) == 900 );
    TASK_CHECK( MP4GetTrackEditMediaStart( f, t, e1 ) == 0xFFFFFFFFu ); // stays -1
    TASK_CHECK( MP4GetTrackEditMediaStart( f, t, e2 ) == 9 );
    TASK_CHECK( MP4GetTrackEditDwell( f, t, e1 ) == 1 );   // rate untouched
    MP4Close( f, 0 );

    f = MP4Read( p.c_str() );
    TASK_CHECK( f != MP4_INVALID_FILE_HANDLE );
    TASK_CHECK( MP4GetTrackTimeScale( f, t ) == 900 );
    TASK_CHECK( MP4GetTrackEditMediaStart( f, t, e1 ) == 0xFFFFFFFFu );
    TASK_CHECK( MP4GetTrackEditMediaStart( f, t, e2 ) == 9 );
    MP4Close( f, 0 );
    return 0;
}

int state_caches_refreshed_on_create()
{
    // Creation path: write, warm caches, rescale mid-write, append.
    std::string p = pathOf( "s_create_warm.mp4" );
    std::remove( p.c_str() );
    MP4FileHandle f = MP4CreateEx( p.c_str(), 0 );
    TASK_CHECK( f != MP4_INVALID_FILE_HANDLE );
    MP4TrackId t = MP4AddH264VideoTrack( f, 1000, MP4_INVALID_DURATION,
                                         16, 16, 0x42, 0x00, 0x1e, 1 );
    TASK_CHECK( t != MP4_INVALID_TRACK_ID );

    SampleDef s[3];
    s[0].duration = 10; s[1].duration = 20; s[2].duration = 30;
    for( int i = 0; i < 3; ++i ) {
        uint8_t b[3] = { (uint8_t)(i+1), (uint8_t)(i+2), (uint8_t)(i+3) };
        TASK_CHECK( MP4WriteSample( f, t, b, 3, s[i].duration, 0, true ) );
    }
    // warm per-sample cache (sample 2 spans DTS 10..30)
    TASK_CHECK( MP4GetSampleTime( f, t, 3 ) == 30 );
    TASK_CHECK( MP4GetSampleIdFromTime( f, t, 25, false ) == 2 );

    TASK_CHECK( MP4RescaleTrackTimeScale( f, t, 900 ) );
    TASK_CHECK( MP4GetSampleTime( f, t, 3 ) == 27 );
    TASK_CHECK( MP4GetSampleDuration( f, t, 1 ) == 9 );
    TASK_CHECK( MP4GetSampleIdFromTime( f, t, 9, false ) == 2 );

    // explicit new-scale duration is written verbatim
    uint8_t b[3] = { 4, 5, 6 };
    TASK_CHECK( MP4WriteSample( f, t, b, 3, 45, 0, true ) );
    TASK_CHECK( MP4GetSampleDuration( f, t, 4 ) == 45 );
    TASK_CHECK( MP4GetSampleTime( f, t, 4 ) == 54 );
    MP4Close( f, 0 );

    f = MP4Read( p.c_str() );
    TASK_CHECK( f != MP4_INVALID_FILE_HANDLE );
    for( uint32_t i = 1; i <= 4; ++i ) {
        std::vector<uint8_t> bb;
        uint64_t d, u, o;
        TASK_CHECK( readSampleById( f, t, i, bb, d, u, o ) );
        uint8_t want[3] = { (uint8_t)(i==4?4:i), (uint8_t)(i==4?5:i+1), (uint8_t)(i==4?6:i+2) };
        for( int k = 0; k < 3; ++k ) TASK_CHECK( bb[k] == want[k] );
        if( i == 4 ) TASK_CHECK( d == 54 && u == 45 );
    }
    MP4Close( f, 0 );
    return 0;
}

int state_fixed_duration_before_write()
{
    // A fixed sample duration configured before any sample is written must
    // move to the new scale, so MP4_INVALID_DURATION writes use Q(dur).
    std::string p = pathOf( "s_fixed.mp4" );
    std::remove( p.c_str() );
    MP4FileHandle f = MP4CreateEx( p.c_str(), 0 );
    TASK_CHECK( f != MP4_INVALID_FILE_HANDLE );
    MP4TrackId t = MP4AddAudioTrack( f, 44100, 1024, MP4_MPEG4_AUDIO_TYPE );
    TASK_CHECK( t != MP4_INVALID_TRACK_ID );
    TASK_CHECK( MP4GetTrackFixedSampleDuration( f, t ) == 1024 );

    TASK_CHECK( MP4RescaleTrackTimeScale( f, t, 48000 ) );
    TASK_CHECK( MP4GetTrackTimeScale( f, t ) == 48000 );
    uint64_t want = qref( 1024, 44100, 48000 );
    TASK_CHECK( MP4GetTrackFixedSampleDuration( f, t ) == want );

    uint8_t b[2] = { 1, 2 };
    TASK_CHECK( MP4WriteSample( f, t, b, 2, MP4_INVALID_DURATION, 0, true ) );
    TASK_CHECK( MP4GetSampleDuration( f, t, 1 ) == want );
    MP4Close( f, 0 );
    return 0;
}

int state_layout_preserved()
{
    // Sample order/sizes, sync markers, chunk mapping and chunk offsets are
    // byte-for-byte unchanged; only the timing tables move.
    Fixture fx;
    fx.scale = 1000;
    fx.withCtts = true;
    fx.withEdits = false;
    fx.useChunkThreshold = true;
    fx.chunkThreshold = 25;     // forces multiple chunks
    fx.audio = false;
    fx.createFlags = 0;
    for( int i = 0; i < 6; ++i ) {
        SampleDef s;
        s.duration = 10;
        s.offset = ( i == 2 ) ? 4 : 0;
        s.sync = ( i % 2 == 0 );
        s.tag = (uint8_t)(i + 1);
        fx.samples.push_back( s );
    }
    TASK_CHECK( buildFixture( fx, "s_layout.mp4" ) );

    AtomFile before( fx.path.c_str() );
    TASK_CHECK( before.ok );
    std::vector<uint32_t> stcoB, stszB, stssB;
    std::vector<AtomFile::Entry> stscB, sttsB, cttsB;
    // stco: entryCount@12, offsets@16 (4 bytes); stsz: sampleSize@12,
    // sampleCount@16, entry sizes@20 (4 bytes); stss: entryCount@12,
    // sampleNumber@16 (4 bytes).
    TASK_CHECK( before.readValues( "stco", stcoB, 12, 16, 4 ) );
    TASK_CHECK( before.readTable( "stsc", stscB, 0, 12 ) );
    TASK_CHECK( before.readValues( "stsz", stszB, 16, 20, 4 ) );
    TASK_CHECK( before.readValues( "stss", stssB, 12, 16, 4 ) );
    TASK_CHECK( before.readTable( "stts", sttsB ) );
    TASK_CHECK( before.readTable( "ctts", cttsB ) );

    // collect synchronisation flags through the public API before
    MP4FileHandle f = MP4Read( fx.path.c_str() );
    TASK_CHECK( f != MP4_INVALID_FILE_HANDLE );
    std::vector<int8_t> syncBefore;
    for( uint32_t i = 1; i <= 6; ++i )
        syncBefore.push_back( MP4GetSampleSync( f, fx.track, i ) );
    std::vector<uint32_t> sizeBefore;
    for( uint32_t i = 1; i <= 6; ++i )
        sizeBefore.push_back( MP4GetSampleSize( f, fx.track, i ) );
    MP4Close( f, 0 );

    f = MP4Modify( fx.path.c_str() );
    TASK_CHECK( f != MP4_INVALID_FILE_HANDLE );
    TASK_CHECK( MP4RescaleTrackTimeScale( f, fx.track, 900 ) );
    for( uint32_t i = 1; i <= 6; ++i ) {
        TASK_CHECK( MP4GetSampleSync( f, fx.track, i ) == syncBefore[i-1] );
        TASK_CHECK( MP4GetSampleSize( f, fx.track, i ) == sizeBefore[i-1] );
    }
    MP4Close( f, 0 );

    AtomFile after( fx.path.c_str() );
    TASK_CHECK( after.ok );
    std::vector<uint32_t> stcoA, stszA, stssA;
    std::vector<AtomFile::Entry> stscA, sttsA, cttsA;
    TASK_CHECK( after.readValues( "stco", stcoA, 12, 16, 4 ) );
    TASK_CHECK( after.readTable( "stsc", stscA, 0, 12 ) );
    TASK_CHECK( after.readValues( "stsz", stszA, 16, 20, 4 ) );
    TASK_CHECK( after.readValues( "stss", stssA, 12, 16, 4 ) );
    TASK_CHECK( after.readTable( "stts", sttsA ) );
    TASK_CHECK( after.readTable( "ctts", cttsA ) );

    // identical chunk offsets, chunk mapping, sizes and sync sample numbers
    TASK_CHECK( stcoB == stcoA );
    TASK_CHECK( stszB == stszA );
    TASK_CHECK( stssB == stssA );
    TASK_CHECK( stscB.size() == stscA.size() );
    for( size_t i = 0; i < stscA.size(); ++i ) {
        TASK_CHECK( stscA[i].count == stscB[i].count );
        TASK_CHECK( stscA[i].value == stscB[i].value );
    }
    // chunk offsets are meaningful (at least one chunk with a real offset)
    TASK_CHECK( !stcoA.empty() );
    TASK_CHECK( stcoA[0] != 0 );

    // stts/ctts must have changed (new time scale)
    Expected e = expectRescale( fx.samples, 1000, 900, 60, true );
    TASK_CHECK( runsMatch( sttsA, runLengthOf( e.dur ) ) );
    TASK_CHECK( runsMatch( cttsA, runLengthOf( e.off ) ) );
    bool sttsChanged = sttsA.size() != sttsB.size();
    for( size_t i = 0; !sttsChanged && i < sttsA.size(); ++i )
        if( sttsA[i].count != sttsB[i].count || sttsA[i].value != sttsB[i].value )
            sttsChanged = true;
    TASK_CHECK( sttsChanged );
    return 0;
}

int reject_zero_scale()
{
    Fixture fx = mixedFixture();
    TASK_CHECK( buildFixture( fx, "r_zero.mp4" ) );
    MP4FileHandle f = MP4Modify( fx.path.c_str() );
    TASK_CHECK( f != MP4_INVALID_FILE_HANDLE );
    TASK_CHECK( !MP4RescaleTrackTimeScale( f, fx.track, 0 ) );
    // track unchanged
    TASK_CHECK( MP4GetTrackTimeScale( f, fx.track ) == 1000 );
    TASK_CHECK( MP4GetTrackDuration( f, fx.track ) == 100 );
    TASK_CHECK( MP4GetSampleTime( f, fx.track, 4 ) == 60 );
    TASK_CHECK( MP4GetSampleDuration( f, fx.track, 1 ) == 10 );
    MP4Close( f, 0 );
    return 0;
}

int reject_zero_duration_samples()
{
    // A zero-duration sample in the stts must be rejected.
    std::string p = pathOf( "r_zero_dur.mp4" );
    std::remove( p.c_str() );
    MP4FileHandle f = MP4CreateEx( p.c_str(), 0 );
    TASK_CHECK( f != MP4_INVALID_FILE_HANDLE );
    MP4TrackId t = MP4AddH264VideoTrack( f, 1000, MP4_INVALID_DURATION,
                                         16, 16, 0x42, 0x00, 0x1e, 1 );
    TASK_CHECK( t != MP4_INVALID_TRACK_ID );
    uint8_t b[4] = { 1, 2, 3, 4 };
    TASK_CHECK( MP4WriteSample( f, t, b, 4, 10, 0, true ) );
    // second sample with duration 0
    TASK_CHECK( MP4WriteSample( f, t, b, 4, 0, 0, true ) );
    TASK_CHECK( MP4RescaleTrackTimeScale( f, t, 900 ) == false );
    TASK_CHECK( MP4GetTrackTimeScale( f, t ) == 1000 );
    TASK_CHECK( MP4GetSampleTime( f, t, 1 ) == 0 );
    TASK_CHECK( MP4GetSampleDuration( f, t, 2 ) == 0 );
    MP4Close( f, 0 );
    return 0;
}

int reject_quantizes_to_zero()
{
    // 1000 -> 1 collapses tiny sample durations to 0.
    Fixture fx;
    fx.scale = 1000;
    fx.withCtts = false;
    fx.withEdits = false;
    fx.useChunkThreshold = false;
    fx.audio = false;
    fx.createFlags = 0;
    for( int i = 0; i < 4; ++i ) {
        SampleDef s; s.duration = 3; s.offset = 0; s.sync = true;
        s.tag = (uint8_t)i;
        fx.samples.push_back( s );
    }
    TASK_CHECK( buildFixture( fx, "r_qzero.mp4" ) );
    MP4FileHandle f = MP4Modify( fx.path.c_str() );
    TASK_CHECK( f != MP4_INVALID_FILE_HANDLE );
    TASK_CHECK( !MP4RescaleTrackTimeScale( f, fx.track, 1 ) );
    TASK_CHECK( MP4GetTrackTimeScale( f, fx.track ) == 1000 );
    TASK_CHECK( MP4GetSampleDuration( f, fx.track, 1 ) == 3 );
    MP4Close( f, 0 );
    return 0;
}

int reject_unrepresentable_duration()
{
    // A new scale that pushes the converted media duration past 2^32-1 in a
    // 32 bit mdhd must fail.
    Fixture fx;
    fx.scale = 1000;
    fx.withCtts = false;
    fx.withEdits = false;
    fx.useChunkThreshold = false;
    fx.audio = false;
    fx.createFlags = 0;    // 32 bit time atoms
    SampleDef s; s.duration = 4000000000u; s.offset = 0; s.sync = true; s.tag = 1;
    fx.samples.push_back( s );
    TASK_CHECK( buildFixture( fx, "r_bigdur.mp4" ) );
    MP4FileHandle f = MP4Modify( fx.path.c_str() );
    TASK_CHECK( f != MP4_INVALID_FILE_HANDLE );
    // Q(4e9 * 1000/1000) unchanged fits; scaling up by 1000 overflows
    TASK_CHECK( MP4GetTrackDuration( f, fx.track ) == 4000000000u );
    TASK_CHECK( !MP4RescaleTrackTimeScale( f, fx.track, 2000 ) );
    TASK_CHECK( MP4GetTrackTimeScale( f, fx.track ) == 1000 );
    TASK_CHECK( MP4GetTrackDuration( f, fx.track ) == 4000000000u );
    MP4Close( f, 0 );
    return 0;
}

int reject_unsupported_track()
{
    // mp4v video (not avc1) is unsupported.
    std::string p = pathOf( "r_mp4v.mp4" );
    std::remove( p.c_str() );
    MP4FileHandle f = MP4CreateEx( p.c_str(), 0 );
    TASK_CHECK( f != MP4_INVALID_FILE_HANDLE );
    MP4TrackId t = MP4AddVideoTrack( f, 1000, MP4_INVALID_DURATION,
                                      16, 16, MP4_MPEG4_VIDEO_TYPE );
    TASK_CHECK( t != MP4_INVALID_TRACK_ID );
    uint8_t b[4] = { 1, 2, 3, 4 };
    TASK_CHECK( MP4WriteSample( f, t, b, 4, 10, 0, true ) );
    TASK_CHECK( !MP4RescaleTrackTimeScale( f, t, 900 ) );
    TASK_CHECK( MP4GetTrackTimeScale( f, t ) == 1000 );
    TASK_CHECK( MP4GetTrackDuration( f, t ) == 10 );
    MP4Close( f, 0 );
    return 0;
}

int reject_non_unit_edit_rate()
{
    // A dwell edit (rate 0) is unsupported for rescaling.
    std::string p = pathOf( "r_dwell.mp4" );
    std::remove( p.c_str() );
    MP4FileHandle f = MP4CreateEx( p.c_str(), 0 );
    TASK_CHECK( f != MP4_INVALID_FILE_HANDLE );
    MP4TrackId t = MP4AddH264VideoTrack( f, 1000, MP4_INVALID_DURATION,
                                         16, 16, 0x42, 0x00, 0x1e, 1 );
    TASK_CHECK( t != MP4_INVALID_TRACK_ID );
    uint8_t b[4] = { 1, 2, 3, 4 };
    TASK_CHECK( MP4WriteSample( f, t, b, 4, 10, 0, true ) );
    MP4EditId e = MP4AddTrackEdit( f, t, MP4_INVALID_EDIT_ID, 0, 10, true );
    TASK_CHECK( e != MP4_INVALID_EDIT_ID );
    MP4Duration got = 0;
    TASK_CHECK( MP4RescaleTrackTimeScale( f, t, 900 ) == false );
    TASK_CHECK( MP4GetTrackTimeScale( f, t ) == 1000 );
    TASK_CHECK( MP4GetTrackDuration( f, t ) == 10 );
    (void)got;
    MP4Close( f, 0 );
    return 0;
}

int reject_negative_ctts()
{
    // Craft a ctts version 1 entry with a negative offset (-1 encoded as
    // 0xFFFFFFFF) by patching a closed file, then verify rescaling rejects it
    // and leaves the track unchanged.
    Fixture fx;
    fx.scale = 1000;
    fx.withCtts = true;
    fx.withEdits = false;
    fx.useChunkThreshold = false;
    fx.audio = false;
    fx.createFlags = 0;
    SampleDef s; s.duration = 10; s.offset = 3; s.sync = true; s.tag = 1;
    fx.samples.push_back( s );
    s.duration = 10; s.offset = 0; s.sync = true; s.tag = 2;
    fx.samples.push_back( s );
    TASK_CHECK( buildFixture( fx, "r_negctts.mp4" ) );

    // ctts body: off+8 is version/flags, off+12 entryCount, off+16 first entry
    // (sampleCount, sampleOffset).  Set version to 1 and the first offset to
    // 0xFFFFFFFF (i.e. -1).
    AtomFile af0( fx.path.c_str() );
    TASK_CHECK( af0.ok );
    const Atom* c = af0.find( "ctts" );
    TASK_CHECK( c != NULL );
    TASK_CHECK( patchU8( fx.path.c_str(), c->off + 8, 1 ) );
    TASK_CHECK( patchU32( fx.path.c_str(), c->off + 16 + 4, 0xFFFFFFFFu ) );

    MP4FileHandle f = MP4Modify( fx.path.c_str() );
    TASK_CHECK( f != MP4_INVALID_FILE_HANDLE );
    TASK_CHECK( !MP4RescaleTrackTimeScale( f, fx.track, 900 ) );
    TASK_CHECK( MP4GetTrackTimeScale( f, fx.track ) == 1000 );
    TASK_CHECK( MP4GetTrackDuration( f, fx.track ) == 20 );
    TASK_CHECK( MP4GetSampleDuration( f, fx.track, 1 ) == 10 );
    MP4Close( f, 0 );
    return 0;
}

int reject_bad_stts_table()
{
    // Corrupt the stts sample count so it no longer matches stsz; the call
    // must reject it without altering the track.
    Fixture fx;
    fx.scale = 1000;
    fx.withCtts = false;
    fx.withEdits = false;
    fx.useChunkThreshold = false;
    fx.audio = false;
    fx.createFlags = 0;
    for( int i = 0; i < 3; ++i ) {
        SampleDef s; s.duration = 10; s.offset = 0; s.sync = true;
        s.tag = (uint8_t)i;
        fx.samples.push_back( s );
    }
    TASK_CHECK( buildFixture( fx, "r_badstts.mp4" ) );

    // stts body: off+12 entryCount, off+16 first entry's sampleCount.
    AtomFile af0( fx.path.c_str() );
    TASK_CHECK( af0.ok );
    const Atom* st = af0.find( "stts" );
    TASK_CHECK( st != NULL );
    TASK_CHECK( patchU32( fx.path.c_str(), st->off + 16, 2 ) ); // 3 -> 2 samples

    MP4FileHandle f = MP4Modify( fx.path.c_str() );
    TASK_CHECK( f != MP4_INVALID_FILE_HANDLE );
    TASK_CHECK( !MP4RescaleTrackTimeScale( f, fx.track, 900 ) );
    TASK_CHECK( MP4GetTrackTimeScale( f, fx.track ) == 1000 );
    TASK_CHECK( MP4GetTrackDuration( f, fx.track ) == 30 );
    MP4Close( f, 0 );
    return 0;
}

int reject_after_write_continues()
{
    // After a rejected call the caller can keep writing normally.
    std::string p = pathOf( "r_continue.mp4" );
    std::remove( p.c_str() );
    MP4FileHandle f = MP4CreateEx( p.c_str(), 0 );
    TASK_CHECK( f != MP4_INVALID_FILE_HANDLE );
    MP4TrackId t = MP4AddH264VideoTrack( f, 1000, MP4_INVALID_DURATION,
                                         16, 16, 0x42, 0x00, 0x1e, 1 );
    TASK_CHECK( t != MP4_INVALID_TRACK_ID );
    uint8_t b[4] = { 1, 2, 3, 4 };
    TASK_CHECK( MP4WriteSample( f, t, b, 4, 10, 0, true ) );
    // reject: unsupported new scale (zero)
    TASK_CHECK( !MP4RescaleTrackTimeScale( f, t, 0 ) );
    // the write buffer is not flushed and remains usable
    TASK_CHECK( MP4WriteSample( f, t, b, 4, 10, 0, true ) );
    TASK_CHECK( MP4RescaleTrackTimeScale( f, t, 900 ) );
    TASK_CHECK( MP4WriteSample( f, t, b, 4, 9, 0, true ) );
    TASK_CHECK( MP4GetTrackTimeScale( f, t ) == 900 );
    TASK_CHECK( MP4GetTrackNumberOfSamples( f, t ) == 3 );
    TASK_CHECK( MP4GetSampleTime( f, t, 3 ) == 18 );
    MP4Close( f, 0 );

    f = MP4Read( p.c_str() );
    TASK_CHECK( f != MP4_INVALID_FILE_HANDLE );
    TASK_CHECK( MP4GetTrackNumberOfSamples( f, t ) == 3 );
    for( uint32_t i = 1; i <= 3; ++i ) {
        std::vector<uint8_t> bb;
        uint64_t d, u, o;
        TASK_CHECK( readSampleById( f, t, i, bb, d, u, o ) );
        TASK_CHECK( bb.size() == 4 );
        TASK_CHECK( bb[0] == 1 && bb[3] == 4 );
    }
    TASK_CHECK( MP4GetSampleDuration( f, t, 3 ) == 9 );
    MP4Close( f, 0 );
    return 0;
}

int reject_same_scale_still_validates()
{
    // Rescaling to the same time scale still validates the contents; a
    // malformed/zero-duration track is rejected even when S == N.
    std::string p = pathOf( "r_same.mp4" );
    std::remove( p.c_str() );
    MP4FileHandle f = MP4CreateEx( p.c_str(), 0 );
    TASK_CHECK( f != MP4_INVALID_FILE_HANDLE );
    MP4TrackId t = MP4AddH264VideoTrack( f, 1000, MP4_INVALID_DURATION,
                                         16, 16, 0x42, 0x00, 0x1e, 1 );
    TASK_CHECK( t != MP4_INVALID_TRACK_ID );
    uint8_t b[4] = { 1, 2, 3, 4 };
    TASK_CHECK( MP4WriteSample( f, t, b, 4, 0, 0, true ) );
    TASK_CHECK( MP4RescaleTrackTimeScale( f, t, 1000 ) == false );
    TASK_CHECK( MP4GetTrackTimeScale( f, t ) == 1000 );
    MP4Close( f, 0 );
    return 0;
}

int reject_read_mode()
{
    // The API is a write-mode operation.
    Fixture fx = mixedFixture();
    TASK_CHECK( buildFixture( fx, "r_readmode.mp4" ) );
    MP4FileHandle f = MP4Read( fx.path.c_str() );
    TASK_CHECK( f != MP4_INVALID_FILE_HANDLE );
    TASK_CHECK( !MP4RescaleTrackTimeScale( f, fx.track, 900 ) );
    TASK_CHECK( MP4GetTrackTimeScale( f, fx.track ) == 1000 );
    MP4Close( f, 0 );
    return 0;
}

///////////////////////////////////////////////////////////////////////////////
// COMPAT group: legacy setter behavior is unchanged
///////////////////////////////////////////////////////////////////////////////

int compat_legacy_setter_fields()
{
    // MP4SetTrackTimeScale only rewrites mdhd.timeScale; sample tick values,
    // durations, offsets and media duration are untouched.
    Fixture fx = mixedFixture();
    TASK_CHECK( buildFixture( fx, "c_legacy.mp4" ) );
    MP4FileHandle f = MP4Read( fx.path.c_str() );
    TASK_CHECK( f != MP4_INVALID_FILE_HANDLE );
    MP4Close( f, 0 );

    f = MP4Modify( fx.path.c_str() );
    TASK_CHECK( f != MP4_INVALID_FILE_HANDLE );
    TASK_CHECK( MP4SetTrackTimeScale( f, fx.track, 900 ) );
    TASK_CHECK( MP4GetTrackTimeScale( f, fx.track ) == 900 );
    TASK_CHECK( MP4GetTrackDuration( f, fx.track ) == 100 );
    TASK_CHECK( MP4GetSampleTime( f, fx.track, 4 ) == 60 );
    TASK_CHECK( MP4GetSampleDuration( f, fx.track, 2 ) == 20 );
    TASK_CHECK( MP4GetSampleRenderingOffset( f, fx.track, 2 ) == 5 );
    MP4Close( f, 0 );

    AtomFile af( fx.path.c_str() );
    TASK_CHECK( af.ok );
    std::vector<AtomFile::Entry> stts, ctts;
    TASK_CHECK( af.readTable( "stts", stts ) );
    TASK_CHECK( af.readTable( "ctts", ctts ) );
    std::vector<uint64_t> dur;
    dur.push_back( 10 ); dur.push_back( 20 ); dur.push_back( 30 ); dur.push_back( 40 );
    std::vector<uint64_t> off;
    off.push_back( 0 ); off.push_back( 5 ); off.push_back( 0 ); off.push_back( 15 );
    TASK_CHECK( runsMatch( stts, runLengthOf( dur ) ) );
    TASK_CHECK( runsMatch( ctts, runLengthOf( off ) ) );
    TASK_CHECK( af.readU32( "mdhd", 20 ) == 900 );
    TASK_CHECK( af.readU32( "mdhd", 24 ) == 100 );
    return 0;
}

int compat_legacy_rejects_zero_and_readonly()
{
    Fixture fx = mixedFixture();
    TASK_CHECK( buildFixture( fx, "c_legacy2.mp4" ) );
    MP4FileHandle f = MP4Read( fx.path.c_str() );
    TASK_CHECK( f != MP4_INVALID_FILE_HANDLE );
    TASK_CHECK( !MP4SetTrackTimeScale( f, fx.track, 900 ) ); // read mode
    MP4Close( f, 0 );

    f = MP4Modify( fx.path.c_str() );
    TASK_CHECK( f != MP4_INVALID_FILE_HANDLE );
    TASK_CHECK( !MP4SetTrackTimeScale( f, fx.track, 0 ) );
    TASK_CHECK( MP4GetTrackTimeScale( f, fx.track ) == 1000 );
    MP4Close( f, 0 );
    return 0;
}

int compat_setter_after_rescale()
{
    // The legacy setter still only changes the field, even after a rescale.
    Fixture fx = mixedFixture();
    TASK_CHECK( buildFixture( fx, "c_after.mp4" ) );
    MP4FileHandle f = MP4Modify( fx.path.c_str() );
    TASK_CHECK( f != MP4_INVALID_FILE_HANDLE );
    TASK_CHECK( MP4RescaleTrackTimeScale( f, fx.track, 900 ) );
    uint64_t durAfterRescale = MP4GetTrackDuration( f, fx.track );
    uint64_t s1 = MP4GetSampleTime( f, fx.track, 4 );
    TASK_CHECK( MP4SetTrackTimeScale( f, fx.track, 800 ) );
    TASK_CHECK( MP4GetTrackTimeScale( f, fx.track ) == 800 );
    TASK_CHECK( MP4GetTrackDuration( f, fx.track ) == durAfterRescale );
    TASK_CHECK( MP4GetSampleTime( f, fx.track, 4 ) == s1 );
    TASK_CHECK( MP4GetSampleDuration( f, fx.track, 2 ) == 18 );
    MP4Close( f, 0 );
    return 0;
}

///////////////////////////////////////////////////////////////////////////////
// case registration

} // anonymous namespace

extern const struct task_case task_cases[] = {
    { "quantize", "endpoints_variable", quantize_endpoints_variable },
    { "quantize", "merge_and_split",    quantize_merge_and_split },
    { "quantize", "64bit_endpoints",    quantize_64bit_endpoints },
    { "quantize", "audio_track",        quantize_audio_track },

    { "state", "pending_chunk_and_append",  state_pending_chunk_and_append },
    { "state", "second_chunk_after_rescale", state_second_chunk_after_rescale },
    { "state", "edits_and_other_tracks",    state_edits_and_other_tracks },
    { "state", "empty_edit_nonunit_rate",   state_empty_edit_nonunit_rate },
    { "state", "caches_refreshed_on_create", state_caches_refreshed_on_create },
    { "state", "fixed_duration_before_write", state_fixed_duration_before_write },
    { "state", "layout_preserved",          state_layout_preserved },

    { "reject", "zero_scale",             reject_zero_scale },
    { "reject", "zero_duration_samples",  reject_zero_duration_samples },
    { "reject", "quantizes_to_zero",      reject_quantizes_to_zero },
    { "reject", "unrepresentable_duration", reject_unrepresentable_duration },
    { "reject", "unsupported_track",      reject_unsupported_track },
    { "reject", "non_unit_edit_rate",     reject_non_unit_edit_rate },
    { "reject", "negative_ctts",          reject_negative_ctts },
    { "reject", "bad_stts_table",         reject_bad_stts_table },
    { "reject", "after_write_continues",  reject_after_write_continues },
    { "reject", "same_scale_still_validates", reject_same_scale_still_validates },
    { "reject", "read_mode",              reject_read_mode },

    { "compat", "legacy_setter_fields",    compat_legacy_setter_fields },
    { "compat", "legacy_rejects_zero_and_readonly", compat_legacy_rejects_zero_and_readonly },
    { "compat", "setter_after_rescale",    compat_setter_after_rescale },
};

extern const size_t task_case_count =
    sizeof(task_cases) / sizeof(task_cases[0]);
