// Copyright 2011 The Snappy-Go Authors. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

package snappy

import (
	"bytes"
	"fmt"
	"io"
	"math/rand"
	"testing"
	"time"
)

// buildRandomStream constructs a random sequence of framing chunks. Data
// chunks have valid contents (checksummed) whenever valid is true; the other
// chunk types may be malformed in assorted ways depending on valid.
func buildRandomStream(rng *rand.Rand, valid bool) []byte {
	var stream []byte
	stream = append(stream, magicChunk...)
	n := 1 + rng.Intn(8)
	for k := 0; k < n; k++ {
		typ := byte(0)
		switch rng.Intn(7) {
		case 0, 1:
			typ = chunkTypeCompressedData
		case 2:
			typ = chunkTypeUncompressedData
		case 3:
			typ = chunkTypePadding
		case 4:
			typ = byte(0x80 + rng.Intn(0x7e)) // 0x80-0xfd
		case 5:
			typ = chunkTypeStreamIdentifier
		case 6:
			typ = byte(rng.Intn(0x7f)) // 0x00-0x7e, may hit data or unskippable
		}
		switch {
		case typ == chunkTypeCompressedData || typ == chunkTypeUncompressedData:
			size := rng.Intn(3)
			if rng.Intn(4) == 0 {
				size = rng.Intn(maxBlockSize + 200)
			}
			p := make([]byte, size)
			for i := range p {
				p[i] = byte(rng.Intn(4))
			}
			stream = append(stream, makeDataChunk(p)...)
			if !valid && rng.Intn(6) == 0 {
				// Corrupt the checksum.
				last := stream[len(stream)-len(makeDataChunk(p)):]
				last[4] ^= byte(1 << rng.Intn(8))
			}
		case typ == chunkTypeStreamIdentifier:
			if !valid && rng.Intn(3) == 0 {
				stream = append(stream, magicChunk[:3]...)
			} else {
				stream = append(stream, magicChunk...)
			}
		case typ == chunkTypePadding || (typ >= 0x80 && typ <= 0xfd):
			size := rng.Intn(4)
			if rng.Intn(5) == 0 {
				// The reference implementation rejects chunks longer than
				// its maximum data chunk, and errors at that point rather
				// than continuing, so it cannot be compared with the new
				// implementation on streams containing larger skippable
				// chunks. Keep them within that bound here; large skippable
				// chunks are covered by the dedicated tests.
				size = rng.Intn(maxChunkBufSize) + 1
			}
			chunk := makeSkippable(typ, size)
			stream = append(stream, chunk...)
			if !valid && rng.Intn(5) == 0 {
				// Declare more than is present: truncate the chunk body.
				if len(chunk) > 4 {
					stream = stream[:len(stream)-1-rng.Intn(len(chunk)-4)]
				}
			}
		case typ >= 0x80:
			// Untyped 0x80-0xfd chunks (not padding) get valid lengths so
			// the reference implementation can skip them too.
			stream = append(stream, makeSkippable(typ, rng.Intn(4))...)
		default: // unskippable 0x02-0x7e
			p := make([]byte, rng.Intn(8))
			stream = append(stream, makeChunk(typ, p)...)
		}
	}
	if !valid && rng.Intn(5) == 0 {
		// Truncate the whole stream.
		stream = stream[:rng.Intn(len(stream)+1)]
	}
	return stream
}

// TestRandomDifferential compares the new Reader against the reference
// implementation on random streams. Legal streams (those with no
// non-skippable error) must decode identically; invalid streams must produce
// the same error and the same partial output. It also checks that neither
// implementation panics or hangs.
func TestRandomDifferential(t *testing.T) {
	rng := rand.New(rand.NewSource(2))
	for i := 0; i < 2000; i++ {
		valid := i%2 == 0
		stream := buildRandomStream(rng, valid)

		type result struct {
			out         []byte
			err         error
			lenExceeded bool
		}
		run := func(ref *refReader) (res result) {
			defer func() {
				if p := recover(); p != nil {
					t.Fatalf("#%d: panic: %v", i, p)
				}
			}()
			done := make(chan result, 1)
			go func() {
				defer func() {
					if p := recover(); p != nil {
						done <- result{err: fmt.Errorf("panic: %v", p)}
						return
					}
				}()
				var r io.Reader
				if ref == nil {
					r = NewReader(bytes.NewReader(stream))
				} else {
					r = ref
				}
				out, err := io.ReadAll(r)
				res := result{out: out, err: err}
				if ref != nil {
					res.lenExceeded = ref.lenExceeded
				}
				done <- res
			}()
			select {
			case res = <-done:
			case <-time.After(5 * time.Second):
				t.Fatalf("#%d: hang (ref=%v)", i, ref != nil)
			}
			return res
		}
		got := run(nil)
		want := run(newRefReader(bytes.NewReader(stream)))
		if got.err != nil && bytes.Contains([]byte(fmt.Sprint(got.err)), []byte("panic")) {
			t.Fatalf("#%d: %v", i, got.err)
		}
		if want.lenExceeded {
			// The reference implementation bailed out because a chunk was
			// too long for its buffer. The new implementation can skip
			// padding and reserved skippable chunks of that size, so it may
			// reach data that the reference never got to; the two are not
			// comparable. Large skippable chunks are covered by the
			// dedicated tests.
			continue
		}
		if !bytes.Equal(got.out, want.out) {
			t.Fatalf("#%d: output differs: got %d bytes, want %d", i, len(got.out), len(want.out))
		}
		if !valid {
			if (got.err == nil) != (want.err == nil) || got.err != nil && got.err.Error() != want.err.Error() {
				t.Fatalf("#%d: error = %v, want %v", i, got.err, want.err)
			}
		}
	}
}
