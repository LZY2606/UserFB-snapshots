# libmpeg PS demuxer: DVD AC-3 mode

libmpeg reads/writes ITU-T H.222.0 Program Streams and Transport Streams.
The PS demuxer(`libmpeg/include/mpeg-ps.h`) reports one callback per PES
packet:

```c
typedef int (*ps_demuxer_onpacket)(void* param, int stream, int codecid,
    int flags, int64_t pts, int64_t dts, const void* data, size_t bytes);

struct ps_demuxer_t* ps_demuxer_create(ps_demuxer_onpacket onpacket, void* param);
int ps_demuxer_input(struct ps_demuxer_t* demuxer, const uint8_t* data, size_t bytes);
int ps_demuxer_destroy(struct ps_demuxer_t* demuxer);
```

`ps_demuxer_input()` returns the number of consumed bytes(`< 0` on error);
unconsumed tail bytes must be prepended to the next input. Callback buffers
are valid only for the duration of the callback.

## DVD-Video AC-3 over private_stream_1

DVD players store AC-3 audio inside shared `private_stream_1`(0xbd) PES
packets. Each PES body starts with a 4-byte private header:

```
substream_id(1) number_of_frame_headers(1) first_access_unit_pointer(2) ac-3 bytes...
```

`first_access_unit_pointer` counts from the byte right after itself(one-based)
to the first AC-3 syncframe that starts inside this PES; a pure continuation
PES carries `0/0`. Enabling the DVD AC-3 mode reframes the shared private
stream back into independent AC-3 syncframes:

```c
struct ps_demuxer_t* ps = ps_demuxer_create(onpacket, param);
if (0 != ps_demuxer_enable_dvd_ac3(ps))  /* before the first ps_demuxer_input() */
    return -1;
... ps_demuxer_input(ps, data, bytes) ...
if (0 != ps_demuxer_finish_dvd_ac3(ps))  /* stream end: flush checks */
    return -1;
ps_demuxer_destroy(ps);
```

- `int ps_demuxer_enable_dvd_ac3(struct ps_demuxer_t* demuxer)`
  Must be called before the first `ps_demuxer_input()`. Returns `0` on
  success(also when already enabled) and `< 0` once input has started.
- `int ps_demuxer_finish_dvd_ac3(struct ps_demuxer_t* demuxer)`
  Fails(`< 0`) if a partial AC-3 frame or an incomplete PES remains; on
  error destroy the demuxer. After a successful finish repeated calls
  return `0` and `ps_demuxer_input()` returns `< 0`.

### Callback contract in DVD AC-3 mode

- Substreams `0x80`-`0x87` are delivered to the existing `onpacket` callback
  with `stream = 0xbd00 | substream_id` and `codecid = PSI_STREAM_AUDIO_AC3`.
  Other substreams are skipped by whole PES length. Normal audio/video
  packets keep the existing code path and callback behavior.
- Each complete AC-3 syncframe(bsid 8; 48/44.1/32 kHz frame sizes from
  fscod/frmsizecod; no E-AC-3, no decoding, no CRC check) is delivered
  exactly once, without the private header, in physical completion order.
  Frames may span several PES packets and substreams may interleave.
- Timestamps: a PES PTS anchors only the frame pointed at by
  `first_access_unit_pointer`(PTS == DTS); a PTS on a pure continuation PES
  is ignored. Later frames on the same substream advance by
  `floor(n*1536*90000/sample_rate)` from the anchor, wrapping at 2^33.
  A sample rate change requires a new anchor at that frame. Frames before
  any anchor carry `PTS_NO_VALUE`.
- A file starting with a continuation drops the orphan bytes before the
  pointer; with a partial frame held, continuation bytes complete that frame
  (no resync by scanning for `0x0b77`).
- Illegal private headers, pointer/frame-count mismatches with the real
  frame starts, reserved sample rates and illegal frame sizes make
  `ps_demuxer_input()` return `< 0`; destroy the demuxer afterwards.

MPEG-2 PS without a program stream map(PSM) is supported. See
`libmpeg/test/dvd-ac3-test.c` for runnable examples.
