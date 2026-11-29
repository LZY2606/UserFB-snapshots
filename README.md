# mp4v2

This is a fork of mp4v2 from https://code.google.com/archive/p/mp4v2/. A newer, maintained fork of the original mp4v2 code can be found at https://mp4v2.org.

TechSmith has modified this code for its own purposes and openly publishes those changes here in compliance with the Mozilla Public License.

-------
<pre>
All docs are located in doc/ subdirectory. Useful starting points:

Release Notes           -- doc/ReleaseNotes.txt
Building the Source     -- doc/BuildSource.txt
Building the Repository -- doc/BuildRepository.txt

See the COPYING file for license rights and limitations
</pre>

-------

## Movie tail truncation: `MP4TruncateMovie`

`include/mp4v2/truncate.h` (exported through `mp4v2.h`, implemented in
`src/mp4truncate.cpp`) adds:

```c
bool MP4TruncateMovie( MP4FileHandle  file,
                       MP4Timestamp   requestedMovie,
                       MP4Timestamp*  actualMovie );
```

It re-records the tail of an already recorded, writable, self-contained file
opened with `MP4Modify` at a point where video and audio can be cut
consistently, without moving or re-encoding the retained prefix.

### Supported input

* Exactly one `avc1` video track and at least one `mp4a` audio track.
* A single sample description per track, positive sample durations.
* A plain sample table: `stsz` plus `stco`/`co64`, optionally with
  multi-sample chunks, variable durations, a sync table (`stss`) and `sdtp`.
* No edit list, no non-zero composition offsets, no fragmented, encrypted or
  externally referenced media.

### Cut point

A candidate is the DTS of a video sync sample when it can be represented
exactly as an integer movie tick and coincides with a sample start of every
audio track, or with an audio track's end boundary.  Candidates are compared
as exact rationals, never converted to milliseconds or floating point, and the
latest candidate not later than `requestedMovie` is chosen; zero is always a
candidate.  Every track keeps exactly the complete samples whose DTS is below
the common cut.  When the cut is zero every track may become empty.

### Guarantees

* Retained samples keep their bytes, DTS, duration, sync/dependency flags and
  absolute file addresses.  `stts`, `stsz`, `stss`, `sdtp`, chunk addresses and
  `stsc` runs are rewritten together so the tables stay consistent; when the
  cut falls in the middle of a chunk the chunk keeps its address and only its
  sample ownership shrinks.
* `mdhd`, `tkhd` and `mvhd` (media, track and movie durations) are recomputed
  from the retained samples, so the movie duration can shrink.
* Sample counts, sample times, sync samples, time-based lookups and warmed read
  caches reflect the new state immediately.
* Writing may resume after a successful cut using the existing
  `MP4WriteSample`/`MP4WriteSampleDependency` conventions.  New samples
  continue after the retained prefix, and the first newly written video sample
  must be a sync sample.  Closing and reopening produces the same result.  A
  handle may also be cut again after appending; that plan covers both chunks
  already written and samples still in the in-memory chunk buffer, without
  reading historical payload or buffering the whole media.

### Space and failure behaviour

Removed `mdat` bytes are left in the file as unreachable space; the file is not
compacted.  On failure `MP4TruncateMovie` returns `false`, leaves
`*actualMovie` untouched and leaves every track's logical state unchanged.
Layout and table validation, bad handles and a null output pointer are detected
before anything is modified; memory-allocation or low-level I/O failures are
reported by returning `false` but are not required to roll back bytes already
written.

`examples/truncate.cpp` demonstrates the whole flow, and `tests/task_truncate.cpp`
covers boundary selection, table closure, resumed writing and atomic rejection.

