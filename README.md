* Build status: <a href="https://scan.coverity.com/projects/ireader-media-server"> <img alt="Coverity Scan Build Status" src="https://scan.coverity.com/projects/14645/badge.svg"/> </a>
* Build Dependence: https://github.com/ireader/sdk
 
# libflv
1. FLV video codec: H.264/H.265/H.266/AV1/VP8/VP9/VP10
2. FLV audio codec: AAC/MP3/G.711/Opus
3. FLV file read/write
4. H.264/H.265/H.266/AV1 bitstream filter: annex-b <-> mp4 stream
5. AAC bitstream filter: ADTS <-> ASC

# librtmp
1. rtmp-client: RTMP publish/play
2. rtmp-server: RTMP Server live/vod streaming

# libmpeg
1. ITU-T H.222.0 PS/TS read/write
2. ps/ts codec: H.264/H.265/H.266/AAC/MP3/G.711/Opus

# librtp
1. RFC3550 RTP/RTCP
2. RTP with H.264/H.265/H.266/MPEG-2/MPEG-4/VP8/VP9/AV1
3. RTP with G.711/G.726/G.729/MP3/AAC/Opus
4. RTP with MPEG-2 PS/TS
5. RTP Header Extension
6. RTCP PSFB/RTPFB/XR

# librtsp
1. RFC2326 RTSP
2. RFC4566 SDP
3. SDP fmtp: H.264/H.265/H.266/AAC/Opus/G.711 

# libhls
1. HLS M3U8: generate m3u8 file
2. HLS Media: TS segmenter
3. HLS fmp4 segmenter
4. HLS Master/Playlist m3u8 parser

# libdash
1. ISO/IEC 23009-1 MPEG-DASH static(vod)
2. ISO/IEC 23009-1 MPEG-DASH dynamic(live)
3. DASH MPD v3/v4 parser

# libmov
1. ISO/IEC 14496-12 MP4 File reader/writer
2. MP4 faststart(moov box before mdat)
3. fMP4(Fragment MP4) writer
4. MP4 with H.264/H.265/H.266/AV1/VP8/VP9/JPEG/PNG
5. MP4 with AAC/Opus/MP3/G.711
6. Live fMP4 reader (`libmov/include/mov-live-reader.h`)

## Live fMP4 reader

`mov_live_reader_t` reassembles out-of-order or retransmitted fMP4 fragments on
top of the existing moov/tfhd/tfdt/trun/sample parsers. The initialization
segment is parsed exactly once; each `mov_live_reader_push()` parses one
moof+mdat with the same production code. It does not stitch an init segment in
front of each fragment or create a normal reader per fragment, and it contains
no second MP4 box parser.

```c
mov_live_reader_t* mov_live_reader_create(const void* init, size_t init_bytes,
                                          size_t max_bytes, uint32_t max_samples);
int mov_live_reader_push(mov_live_reader_t*, const void* fragment, size_t bytes);
int mov_live_reader_advance(mov_live_reader_t*, const mov_live_watermark_t* marks, size_t count);
int mov_live_reader_pull(mov_live_reader_t*, mov_live_reader_onread onread, void* opaque);
int mov_live_reader_finish(mov_live_reader_t*);
void mov_live_reader_destroy(mov_live_reader_t*);
```

The init segment must be a complete ftyp/moov with empty media sample tables
and a trex per track, with at most one avc1 video track and one mp4a audio
track, positive timescales and self-contained sample entries. Edit lists and
encryption are rejected. `max_bytes` and `max_samples` must be non-zero and
bound the queued (not yet delivered) payload bytes and sample count.

Each push carries exactly one moof immediately followed by one mdat; the first
byte of the moof is offset 0 for that input. Each track has at most one traf,
a non-empty traf must have a tfdt and `default-base-is-moof`, and every
explicit trun data offset is relative to the moof. A first run may omit its
data offset only if it is the continuation of an earlier run in the same traf
(which must then appear first). Sample ranges must lie inside the mdat and not
overlap; duration must be positive; signed v1 composition offsets are kept and
DTS, DTS+duration and PTS must fit a non-negative int64.

Queued samples are held per track, ordered by DTS; arrival order does not
determine playback order. A new fragment's decode interval is `[first DTS, last
DTS + duration)`. Non-overlapping content is appended. Any old queued sample
that the interval overlaps must be fully covered - a fragment that would split
an old compressed sample is rejected as a whole. A legal overlap replaces the
old samples inside the interval, while untouched prefix/suffix samples survive
with their payload and native timestamps. A retransmission with byte-identical
content changes nothing and is not charged to the budget twice. A fragment is
applied atomically: if any track is invalid (range, split, budget or field),
nothing is queued and existing payload, dedupe state, watermarks and delivery
order stay unchanged.

### Watermarks

`mov_live_watermark_t { uint32_t track; uint64_t dts; }` publishes, per track
in that track's native timescale, the first DTS that may still receive new
samples or content replacement. Watermarks start at 0 and may only increase.
Once a track's watermark is `w`, no new sample or replacement with DTS below
`w` is accepted, except an exact retransmission of content already queued.
`advance()` is atomic: an unknown track, duplicate track, or decreasing
watermark rejects the whole call without changing anything.

### Pull and buffer ownership

`pull()` delivers only samples whose DTS is strictly earlier than **every**
track's watermark, so one slow track's watermark holds back all tracks. Order
is by global DTS across tracks, compared with exact rational arithmetic in the
per-track timescales (no millisecond truncation), and ties break by ascending
track ID. It returns 0 when nothing is releasable, 1 after a successful
callback, or the callback's negative return value. Calling it repeatedly
delivers one sample per successful call.

The callback receives `mov_live_sample_t` (`track`, `timescale`, `dts`, `pts`,
`duration`, `flags`, `data`, `bytes`). `data` is a borrowed pointer valid only
during the callback; the library keeps ownership otherwise. A callback that
returns negative does not consume the sample, so a retry observes the same
data. The budget is charged only when a sample is actually consumed.

`finish()` forbids later `push`/`advance`, is idempotent, and removes every
watermark barrier so `pull()` drains the remaining queue by the same rules. It
does not synthesize silence, extend the previous sample to fill a gap, or
reset track clocks.

### Budget

The queued totals are settled once per push, computed after removing replaced
old samples and adding the new ones: a fragment is accepted only if the
resulting queued sample count and payload bytes are within `max_samples` and
`max_bytes`. The check is never done by adding first and subtracting later, an
identical retransmission is not charged again, and delivered history is not
cached.


# libmkv
1. MKV/WebM file read/write
2. MKV/WebM live streaming

# libsip
1. sip user-agent (UAC/UAS)
2. sip with ICE

# libhttp(https://github.com/ireader/sdk)
1. HTTP Server(base AIO)
2. HTTP Client
3. HTTP Cookie

### Make
1. make clean && make
2. make RELEASE=1 (make release library, default debug)
3. make PLATFORM=arm-hisiv100nptl-linux (cross compile)

#### [编译说明](compile.cn.md)

# 友情链接

|  |  |
| ---: | :---- |
| <a href="https://github.com/ZLMediaKit/ZLMediaKit">ZLMediaKit</a> | 基于C++11的高性能运营级流媒体服务框架 |
| <a href="https://mediainsight360.com/">MediaInsight360</a> | 流媒体格式在线解析 |
|  |  |