# This project is no longer maintained.

# go-mp3

[![Go Reference](https://pkg.go.dev/badge/github.com/hajimehoshi/go-mp3.svg)](https://pkg.go.dev/github.com/hajimehoshi/go-mp3) 

An MP3 decoder in pure Go based on [PDMP3](https://github.com/technosaurus/PDMP3).

[Slide at golang.tokyo #11](https://docs.google.com/presentation/d/e/2PACX-1vTTXf-LWNRvMVGQ7GI4Wh8EKohot_9CMtlF4dswpYGpuYKOek5NeNP-_QZnNcRFZp9Cwm0pCcykjqDN/pub?start=false&loop=false&delayms=3000)

## Supported formats

The decoder outputs 16-bit little-endian stereo PCM (mono sources are
duplicated into both channels) through the unchanged `NewDecoder`, `Read`,
`SampleRate` and `Length` API.

In addition to ordinary bitrate-table streams, MPEG-1 and MPEG-2 Layer III
**free-format ("free bitrate", bitrate index 0)** files and network streams
are supported. Because a free-format frame has no bitrate-table entry, its
frame length is discovered directly from the stream:

- the version, sampling rate and channel count are fixed for the whole stream;
- the padding-free frame length is constant within the stream and is in the
  range 64–2000 bytes, while the one-byte padding slot may be set per frame;
- the first three consecutive compatible frame headers must confirm the
  padding-adjusted frame spacing before the stream is locked (a sync word
  inside main-data is never mistaken for a frame boundary);
- CRC-protected frames are interpreted according to the header as usual;
- at most 8192 compressed bytes are buffered while locking, and every
  look-ahead byte is handed back to the decoder in order, so a non-seekable
  `Reader`—even one returning a single byte per `Read`—produces identical PCM;
- on a seekable source `Length` counts complete audio frames only (a truncated
  final frame produces no PCM); on a non-seekable source it stays `-1`.

MPEG-2.5, mid-stream format changes and history reconstruction for random
seeks are not supported.

