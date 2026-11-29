#ifndef MP4V2_TRUNCATE_H
#define MP4V2_TRUNCATE_H

#include <mp4v2/mp4v2.h>

#ifdef __cplusplus
extern "C" {
#endif

/**************************************************************************//**
 *
 *  @defgroup mp4_truncate MP4v2 Truncate
 *  @{
 *
 *****************************************************************************/

/** Truncate the tail of a movie at a common sync boundary.
 *
 *  MP4TruncateMovie shortens every track of an already recorded, writable,
 *  self-contained mp4 file so that the remaining samples form the longest
 *  prefix which can be cut at an audio/video compatible boundary.  Existing
 *  media bytes are never moved or rewritten: samples which survive keep their
 *  payload, timing, sync/dependency flags and absolute file addresses, while
 *  the removed tail simply becomes unreachable.
 *
 *  A candidate cut point is the decoding timestamp (DTS) of a video sync
 *  sample which can be represented exactly as an integer number of movie
 *  ticks and which coincides with a sample start of every audio track, or with
 *  the end boundary of such a track.  The candidate not later than
 *  <b>requestedMovie</b> is chosen; zero is always a candidate.  All tracks
 *  then keep exactly those complete samples whose DTS is strictly less than
 *  the common cut point.
 *
 *  The file must have exactly one <b>avc1</b> video track and at least one
 *  <b>mp4a</b> audio track, each with a single sample description, positive
 *  sample durations, a plain sample table (<b>stsz</b> and <b>stco</b> or
 *  <b>co64</b>, possibly with multi-sample chunks, variable durations, a sync
 *  table and <b>sdtp</b>), no edit list, no non-zero composition offsets, no
 *  fragmented, encrypted or externally referenced media.
 *
 *  On success the logical state of the handle is updated immediately: sample
 *  counts, sample times, sync samples, time based sample lookups and warmed
 *  read caches all reflect the retained prefix.  The media, track and movie
 *  durations are recomputed from the retained samples.
 *
 *  After a successful call the file may be appended to again, using the usual
 *  MP4WriteSample()/MP4WriteSampleDependency() conventions.  New samples
 *  continue the numbering after the retained prefix, the first newly written
 *  video sample must be a sync sample, and closing and reopening the file
 *  yields the same result.  The handle may also be truncated again after
 *  appending; such a plan covers both already written chunks and samples still
 *  sitting in the in-memory chunk buffer.
 *
 *  On failure <b>false</b> is returned, <b>*actualMovie</b> keeps its previous
 *  value and the logical state of every track is left untouched.  Validation
 *  failures are detected before anything is modified; memory allocation or
 *  low level I/O failures are reported by returning <b>false</b> but are not
 *  guaranteed to roll back bytes already written.
 *
 *  @param file handle of a writable file opened with MP4Modify().
 *  @param requestedMovie requested cut point in movie timescale ticks.
 *      It must not exceed the current movie duration.
 *  @param actualMovie if non-NULL, receives the actually applied cut point in
 *      movie timescale ticks.
 *
 *  @return <b>true</b> on success, <b>false</b> on failure.
 */
MP4V2_EXPORT
bool MP4TruncateMovie(
    MP4FileHandle  file,
    MP4Timestamp   requestedMovie,
    MP4Timestamp*  actualMovie );

/** @} ***********************************************************************/

#ifdef __cplusplus
} // extern "C"
#endif

#endif /* MP4V2_TRUNCATE_H */
