# oggvorbis
a native go ogg/vorbis decoder

[![GoDoc](https://godocs.io/github.com/jfreymuth/oggvorbis?status.svg)](https://godocs.io/github.com/jfreymuth/oggvorbis)

## Usage

This package provides the type oggvorbis.Reader, which can be used to read .ogg files.

	r, err := oggvorbis.NewReader(reader)
	// handle error

	fmt.Println(r.SampleRate())
	fmt.Println(r.Channels())

	buffer := make([]float32, 8192)
	for {
		n, err := r.Read(buffer)

		// use buffer[:n]

		if err == io.EOF {
			break
		}
		if err != nil {
			// handle error
		}
	}

The reader also provides methods for seeking, these will only work if the reader
was created from an io.ReadSeeker.

There are also convenience functions to read an entire (small) file, similar to ioutil.ReadAll.

	data, format, err := oggvorbis.ReadAll(reader)

## Chained streams

Some recording archives concatenate several independently encoded Ogg/Vorbis
streams into one physical file. The reader decodes such a chained file directly
through the same `NewReader`, `Read`, `Position`, `Length` and `SetPosition`
API — there is no separate player type.

Every segment is decoded on its own and the PCM is exposed in one continuous,
global frame coordinate space: positions and lengths count frames (one frame is
`Channels()` interleaved values), and `Position` never resets when a new segment
starts. A single `Read` may straddle a chain boundary, and an end-of-stream
granule only trims that segment's tail; the next segment rebuilds its own
headers and decoder overlap.

All segments must share the first segment's sample rate and channel count (no
resampling or channel conversion); their setup, codebooks, block sizes, bitrate
and comment headers may differ. `SampleRate`, `Channels`, `Bitrate` and
`CommentHeader` always report the first segment's values. Malformed framing —
bad CRC, wrong continuation flags, a serial change before EOS, a reused serial,
a middle segment missing EOS, a broken page — returns an error instead of being
skipped.

For an `io.ReadSeeker`, `NewReader` builds an index of page/segment metadata and
the per-segment header packets. It stores no decoded PCM and no compressed audio
payload, so its size grows with the number of pages and segments, not the
duration. `SetPosition` binary-searches the index and only re-reads the packet
chain and pre-roll audio around the target, never rescanning the file head. For a
plain `io.Reader`, no index is built, the reader stays at most one page ahead,
`SetPosition` is rejected, and `Length` stays zero until the physical EOF is
reached.
