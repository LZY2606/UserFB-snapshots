# ebml-go

[![GoDoc](https://godoc.org/github.com/at-wat/ebml-go?status.svg)](http://godoc.org/github.com/at-wat/ebml-go) [![ci](https://github.com/at-wat/ebml-go/actions/workflows/ci.yml/badge.svg)](https://github.com/at-wat/ebml-go/actions/workflows/ci.yml) [![codecov](https://codecov.io/gh/at-wat/ebml-go/branch/master/graph/badge.svg)](https://codecov.io/gh/at-wat/ebml-go) [![License](https://img.shields.io/badge/License-Apache%202.0-blue.svg)](https://opensource.org/licenses/Apache-2.0)

## A pure Go implementation of bi-directional EBML encoder/decoder

EBML (Extensible Binary Meta Language) is a binary and byte-aligned format that was originally developed for the Matroska audio-visual container.
See https://matroska.org/ for details.

This package implements EBML Marshaler and Unmarshaler for Go.
Currently, commonly used elements of WebM subset is supported.


## Usage

Check out the examples placed under [./examples](./examples/) directory.

API is documented using [GoDoc](http://godoc.org/github.com/at-wat/ebml-go).
EBML can be `Marshal`-ed and `Unmarshal`-ed between tagged struct and binary stream through `io.Reader` and `io.Writer`.


## Seekable block reading

`mkvcore.NewSeekableBlockReader` creates a session that can be repositioned
repeatedly over a single-Segment Matroska/WebM stream. It is suitable for
playing back an `io.ReadSeeker` (for example an `*os.File` or a byte slice)
whose video and audio tracks are interleaved as SimpleBlocks.

```go
f, _ := os.Open("input.mkv")
defer f.Close()

s, err := mkvcore.NewSeekableBlockReader(f, 8<<20) // 8 MiB per-block limit
if err != nil {
    // handle
}
defer s.Close()

if err := s.Seek(5000); err != nil { // raw container ticks
    // handle
}
for _, r := range s.Tracks() {
    go func(r mkvcore.BlockReadCloserWithTrackEntry) {
        for {
            b, keyframe, ts, err := r.Read()
            if err != nil {
                break
            }
            _ = b
            _ = keyframe
            _ = ts
        }
    }(r)
}
```

Lifetime and ownership:

- A session borrows the `io.ReadSeeker`. Keep it open for the whole session
  lifetime and do not read, seek or close it while the session is alive; the
  session uses it exclusively and never closes it. `Seek` and `Close` stop the
  internal reader before touching the source again, so it is safe to call them
  while a `Read` is blocked.
- The session indexes block headers once, at construction, and retains only
  metadata. It never buffers a whole track; frame payloads live only until the
  next `Read`. `maxBlockBytes` must be positive and bounds any single block
  body.
- `Seek` selects, per track, the latest anchor not later than the requested raw
  tick. Keyframes anchor video tracks and every block anchors audio tracks.
  Reads after a successful `Seek` return `ErrSeekInterrupted` if they were
  already pending; frames returned before the commit remain valid.
- Closing a per-track reader returns `io.EOF` from that track forever and is
  not undone by later seeks. Closing the session wakes every waiter; later
  `Read` and `Seek` calls return `ErrSeekClosed`. Both `Close` methods are
  idempotent.

`BlockGroup`, content-encoded tracks and multiple Segments are rejected at
construction. The existing `NewSimpleBlockReader` is unchanged.


## References

- [Matroska Container Specifications](https://matroska.org/technical/specs/index.html)
- [WebM Container Guidelines](https://www.webmproject.org/docs/container/)


## License

This package is licensed under [Apache License Version 2.0](./LICENSE).
