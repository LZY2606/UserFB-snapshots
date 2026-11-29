/* Move an existing audio/video track of a self-contained MP4 onto a common
 * time scale without re-encoding or rewriting the media bytes.
 *
 * MP4RescaleTrackTimeScale() rewrites the sample timing tables (stts/ctts),
 * the media duration and the edit times so that every sample keeps its
 * original presentation.  Sample order, sample bytes, sync flags, chunk
 * membership and chunk offsets are untouched.
 *
 * This example expects an ordinary non-fragmented, single sample description
 * avc1 or mp4a track.
 */

#include <mp4v2/mp4v2.h>

#include <stdio.h>
#include <stdlib.h>

static int usage( const char* argv0 )
{
    printf( "usage: %s file.mp4 track-id new-timescale\n", argv0 );
    return 1;
}

int main( int argc, char** argv )
{
    if( argc != 4 )
        return usage( argv[0] );

    const char*   path      = argv[1];
    MP4TrackId    trackId   = (MP4TrackId)strtoul( argv[2], NULL, 10 );
    unsigned long newScale  = strtoul( argv[3], NULL, 10 );

    if( newScale == 0 || newScale > 0xFFFFFFFFul ) {
        printf( "invalid timescale\n" );
        return 1;
    }

    /* open for modification; the file stays a regular self-contained MP4 */
    MP4FileHandle file = MP4Modify( path, 0 );
    if( file == MP4_INVALID_FILE_HANDLE ) {
        printf( "MP4Modify failed\n" );
        return 1;
    }

    uint32_t oldScale = MP4GetTrackTimeScale( file, trackId );
    MP4Duration oldDuration = MP4GetTrackDuration( file, trackId );
    printf( "track %u: timescale %u -> %lu, duration %llu\n",
            (unsigned)trackId, oldScale, newScale,
            (unsigned long long)oldDuration );

    if( !MP4RescaleTrackTimeScale( file, trackId, (uint32_t)newScale ) ) {
        printf( "MP4RescaleTrackTimeScale failed (unsupported track or layout)\n" );
        MP4Close( file, 0 );
        return 1;
    }

    /* sample tick values are now in the new time scale */
    uint32_t n = MP4GetTrackNumberOfSamples( file, trackId );
    for( uint32_t i = 1; i <= n && i <= 5; ++i ) {
        printf( "  sample %u: dts=%llu dur=%llu offset=%llu\n",
                (unsigned)i,
                (unsigned long long)MP4GetSampleTime( file, trackId, i ),
                (unsigned long long)MP4GetSampleDuration( file, trackId, i ),
                (unsigned long long)MP4GetSampleRenderingOffset( file, trackId, i ) );
    }

    /* close writes the rebuilt moov; re-reading yields the same values */
    MP4Close( file, 0 );

    file = MP4Read( path );
    if( file == MP4_INVALID_FILE_HANDLE ) {
        printf( "re-read failed\n" );
        return 1;
    }
    printf( "re-read: timescale %u duration %llu\n",
            MP4GetTrackTimeScale( file, trackId ),
            (unsigned long long)MP4GetTrackDuration( file, trackId ) );
    MP4Close( file, 0 );

    return 0;
}
