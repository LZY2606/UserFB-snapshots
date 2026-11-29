/*
Package oggvorbis decodes audio from ogg/vorbis files.

# Single streams and chained streams

A Reader accepts both an ordinary single logical vorbis stream and a chained
file: several independently encoded vorbis streams concatenated into one
physical ogg file, as produced by some recording archives when separate takes
are joined.

Each chained segment is a complete logical stream, from a beginning-of-stream
page to an end-of-stream page. Segments are arranged back to back: every
segment starts its granule positions at local sample zero, keeps one serial
number between its BOS and EOS pages, and the next segment uses a serial
number that has not appeared before, with page sequence numbers restarting at
zero.

The decoded PCM is presented in one continuous, global frame coordinate space.
A frame is Channels() interleaved float32 values; positions and lengths are
always counted in frames, never in individual interleaved values. When a new
segment begins, Position does not reset: the segment's local samples are simply
offset by the total length of the preceding segments. The PCM emitted by Read
is exactly the independently decoded PCM of every segment concatenated, so a
single Read may straddle a chain boundary. An end-of-stream granule position
only trims the tail padding of that one segment; the next segment rebuilds its
own three headers and decoder overlap state from scratch.

# Compatibility scope

Chaining is supported only when every segment has the same sample rate and
channel count as the first segment. No resampling or channel conversion is
performed; a file whose segments differ in either is rejected with an error.
Segments may otherwise differ freely in setup, codebooks, block sizes, bitrate
or comment header.

The file-level information returned by SampleRate, Channels, Bitrate and
CommentHeader (and by the standalone GetFormat and GetCommentHeader helpers)
is determined by the first segment and stays constant even after playback or
seeking moves into another segment.

Malformed containers are always reported as errors rather than skipped:
mismatched continuation flags, a serial number changing before an EOS, a
reused serial, non-consecutive page sequence numbers, a middle segment missing
its EOS, a bad CRC or a broken page all fail.

A narrow legacy exception is kept for a final segment that reaches a clean
physical EOF on a complete page boundary with no unfinished packet but no EOS
page. Its last valid granule position determines the segment's reported end.
A truncated page, a residual (still-open) packet at EOF, or another BOS page
after such a segment do not qualify and return an error.

# Seeking and the index

If the input implements io.ReadSeeker, NewReader scans the container once and
builds an index of page and segment metadata, validating every CRC and the
page/serial/continuation ordering. The index holds framing metadata (offsets,
granules, serial and sequence numbers, segment counts) and the three vorbis
header packets of each segment; it never stores decoded PCM or the full
compressed audio payload, and it does not decode audio up front. Its memory
therefore grows with the number of pages, segments and headers, but not with
the total duration. Length and GetLength report the sum of the trimmed segment
lengths.

SetPosition uses a binary search over the index to select the segment and the
page containing the target frame, then reads only the packet chain needed to
rebuild any packet split across pages and the audio inside the target page for
vorbis pre-roll. It does not rescan the file head, the start of the segment, or
every earlier page.

If the input only implements io.Reader, no index is built, SetPosition returns
an error, and the reader stays at most one page ahead of playback. Length
reports zero until the physical EOF is confirmed; reaching the first segment's
EOS never produces a premature EOF.
*/
package oggvorbis // import "github.com/jfreymuth/oggvorbis"
