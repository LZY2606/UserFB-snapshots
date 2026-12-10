// Copyright 2011 The Snappy-Go Authors. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

package snappy

import (
	"bytes"
	"encoding/binary"
	"io"
	"runtime"
	"testing"
)

// makeChunk returns a framing-format chunk of the given type whose body is
// payload. The 3-byte little-endian length is written exactly as given in
// declaredLen, which lets tests construct malformed chunks.
func makeChunkWithLen(chunkType byte, declaredLen int, payload []byte) []byte {
	b := make([]byte, 4+len(payload))
	b[0] = chunkType
	b[1] = byte(declaredLen >> 0)
	b[2] = byte(declaredLen >> 8)
	b[3] = byte(declaredLen >> 16)
	copy(b[4:], payload)
	return b
}

func makeChunk(chunkType byte, payload []byte) []byte {
	return makeChunkWithLen(chunkType, len(payload), payload)
}

func checksumBytes(b []byte) []byte {
	var c [4]byte
	binary.LittleEndian.PutUint32(c[:], crc(b))
	return c[:]
}

// makeDataChunk returns a compressed or uncompressed data chunk holding b.
func makeDataChunk(b []byte) []byte {
	compressed := Encode(nil, b)
	payload := append(checksumBytes(b), compressed...)
	if len(compressed) >= len(b)-len(b)/8 {
		return makeChunk(chunkTypeUncompressedData, append(checksumBytes(b), b...))
	}
	return makeChunk(chunkTypeCompressedData, payload)
}

func makeSkippable(chunkType byte, n int) []byte {
	payload := make([]byte, n)
	for i := range payload {
		payload[i] = byte(i*31 + 7)
	}
	return makeChunk(chunkType, payload)
}

// mixedStream builds a stream of roughly n bytes of content out of full
// 64 KiB blocks and assorted smaller blocks. If withSkippable is true, padding
// and reserved skippable chunks of assorted lengths (including multi-MiB ones)
// are inserted between data chunks.
func mixedStream(n int, withSkippable bool) (stream, gold []byte, err error) {
	var src bytes.Buffer
	for i := 0; src.Len() < n; i++ {
		var piece []byte
		switch i % 5 {
		case 0:
			piece = bytes.Repeat([]byte{byte('a' + i%26)}, maxBlockSize)
		case 1:
			piece = bytes.Repeat([]byte{byte('A' + i%26)}, 17)
		case 2:
			piece = bytes.Repeat([]byte{byte('0' + i%10)}, 1000)
		case 3:
			piece = bytes.Repeat([]byte{byte('!' + i%10)}, maxBlockSize-1)
		default:
			piece = bytes.Repeat([]byte{byte('z')}, 7)
		}
		if src.Len()+len(piece) > n {
			piece = piece[:n-src.Len()]
		}
		src.Write(piece)
	}

	stream = append(stream, magicChunk...)
	skippable := [][]byte{
		makeSkippable(chunkTypePadding, 0),
		makeSkippable(chunkTypePadding, 3),
		makeSkippable(0x80, 1),
		makeSkippable(0x81, 100),
		makeSkippable(0xfd, 4096),
		makeSkippable(chunkTypePadding, 1<<20),
		makeSkippable(0x80, 2<<20+3),
	}
	si := 0
	for off := 0; off < src.Len(); {
		end := off + maxBlockSize
		if end > src.Len() {
			end = src.Len()
		}
		p := src.Bytes()[off:end]
		off = end
		stream = append(stream, makeDataChunk(p)...)
		if withSkippable {
			stream = append(stream, skippable[si%len(skippable)]...)
			si++
			if si%3 == 0 {
				// A repeated stream identifier mid-stream is legal.
				stream = append(stream, magicChunk...)
			}
		}
	}
	return stream, src.Bytes(), nil
}

func readVaried(r io.Reader) ([]byte, error) {
	sizes := []int{1, 3, 7, 1024, 65536, 2, 4095}
	var out []byte
	buf := make([]byte, 65536)
	for i := 0; ; i++ {
		n := sizes[i%len(sizes)]
		p := buf[:n]
		m, err := r.Read(p)
		out = append(out, p[:m]...)
		if err == io.EOF {
			return out, nil
		}
		if err != nil {
			return out, err
		}
		if m == 0 {
			return out, nil
		}
	}
}

func readByteAll(r io.ByteReader) ([]byte, error) {
	var out []byte
	for {
		c, err := r.ReadByte()
		if err == io.EOF {
			return out, nil
		}
		if err != nil {
			return out, err
		}
		out = append(out, c)
	}
}

func TestSkippableChunks(t *testing.T) {
	for _, n := range []int{1, 17, 300, 5000, maxBlockSize + 1, 1 << 20} {
		stream, gold, err := mixedStream(n, true)
		if err != nil {
			t.Fatal(err)
		}

		check := func(name string, got []byte, err error) {
			if err != nil {
				t.Fatalf("n=%d %s: %v", n, name, err)
			}
			if !bytes.Equal(got, gold) {
				t.Fatalf("n=%d %s: decoded output differs from gold (%d vs %d bytes)", n, name, len(got), len(gold))
			}
		}

		got, err := io.ReadAll(NewReader(bytes.NewReader(stream)))
		check("ReadAll", got, err)

		got, err = readVaried(NewReader(bytes.NewReader(stream)))
		check("Read varying sizes", got, err)

		got, err = readByteAll(NewReader(bytes.NewReader(stream)))
		check("ReadByte", got, err)

		// Reset and reuse, including a partial read before the reset.
		r := NewReader(bytes.NewReader(stream))
		if _, err := r.Read(make([]byte, 5)); err != nil {
			t.Fatal(err)
		}
		r.Reset(bytes.NewReader(stream))
		got, err = io.ReadAll(r)
		check("Reset reuse", got, err)
		r.Reset(bytes.NewReader(stream))
		got, err = readByteAll(r)
		check("Reset reuse, ReadByte", got, err)
	}
}

func TestSkippableChunksMaxLength(t *testing.T) {
	// The 3-byte chunk length can express at most 16 MiB - 1 bytes.
	const maxLen = (1 << 24) - 1
	stream := append([]byte{}, magicChunk...)
	stream = append(stream, makeSkippable(chunkTypePadding, maxLen)...)
	stream = append(stream, makeDataChunk([]byte("hello, world"))...)
	got, err := io.ReadAll(NewReader(bytes.NewReader(stream)))
	if err != nil {
		t.Fatal(err)
	}
	if string(got) != "hello, world" {
		t.Fatalf("got %q", got)
	}
}

func TestSkippableChunksTruncated(t *testing.T) {
	for _, chunkType := range []byte{chunkTypePadding, 0x80, 0xfd} {
		for _, declared := range []int{1, 5, 100, 1<<20 - 1} {
			payload := make([]byte, declared-1)
			stream := append([]byte{}, magicChunk...)
			stream = append(stream, makeChunkWithLen(chunkType, declared, payload)...)
			if _, err := io.ReadAll(NewReader(bytes.NewReader(stream))); err != ErrCorrupt {
				t.Errorf("type=%#02x declared=%d: got %v, want %v", chunkType, declared, err, ErrCorrupt)
			}
		}
	}
}

// TestBadStreamMatchesReference checks that inputs that were already invalid
// produce exactly the same error and partial output as the original Reader.
func TestBadStreamMatchesReference(t *testing.T) {
	good := makeDataChunk(bytes.Repeat([]byte("0123456789"), 100))
	badChecksum := append([]byte{}, good...)
	badChecksum[4] ^= 0xff // first checksum byte

	corruptCompressed := append([]byte{}, magicChunk...)
	corruptCompressed = append(corruptCompressed, makeChunk(chunkTypeCompressedData, []byte{0x00, 0x00, 0x00, 0x00, 0xff})...)

	oversize := append([]byte{}, magicChunk...)
	oversize = append(oversize, makeChunkWithLen(chunkTypeCompressedData, 0x20000, nil)...)

	cases := map[string][]byte{
		"empty":                    nil,
		"no stream identifier":     append(append([]byte{}, good...), good...),
		"wrong magic":              append([]byte("\xff\x06\x00\x00xxxxxx"), good...),
		"magic wrong length":       append([]byte("\xff\x05\x00\x00sNaPp"), good...),
		"stream id wrong body":     append([]byte("\xff\x06\x00\x00sNaPpX"), good...),
		"bad checksum":             append(append([]byte{}, magicChunk...), badChecksum...),
		"bad checksum after good":  append(append(append([]byte{}, magicChunk...), good...), badChecksum...),
		"truncated compressed":     append(append([]byte{}, magicChunk...), makeChunkWithLen(chunkTypeCompressedData, 100, []byte{0, 0, 0, 0, 1, 2, 3})...),
		"truncated uncompressed":   append(append([]byte{}, magicChunk...), makeChunkWithLen(chunkTypeUncompressedData, 100, []byte{0, 0, 0, 0, 1, 2, 3})...),
		"compressed no checksum":   append(append([]byte{}, magicChunk...), makeChunk(chunkTypeCompressedData, nil)...),
		"uncompressed no checksum": append(append([]byte{}, magicChunk...), makeChunk(chunkTypeUncompressedData, nil)...),
		"compressed bad varint":    append(append([]byte{}, magicChunk...), corruptCompressed[10:]...),
		"oversize compressed":      oversize,
		"uncompressed too long":    append(append([]byte{}, magicChunk...), makeChunkWithLen(chunkTypeUncompressedData, 0x10005, make([]byte, 0x10005))...),
		"unskippable 0x02":         append(append([]byte{}, magicChunk...), makeChunk(0x02, []byte{1, 2, 3})...),
		"unskippable 0x7f":         append(append([]byte{}, magicChunk...), makeChunk(0x7f, []byte{1, 2, 3})...),
		"truncated header":         append(append([]byte{}, magicChunk...), 0xff, 0x00),
	}

	for name, stream := range cases {
		wantOut, wantErr := io.ReadAll(newRefReader(bytes.NewReader(stream)))
		gotOut, gotErr := io.ReadAll(NewReader(bytes.NewReader(stream)))
		if gotErr != wantErr {
			t.Errorf("%s: ReadAll error = %v, want %v", name, gotErr, wantErr)
		}
		if !bytes.Equal(gotOut, wantOut) {
			t.Errorf("%s: ReadAll output = %q, want %q", name, gotOut, wantOut)
		}

		wantOut, wantErr = readVaried(newRefReader(bytes.NewReader(stream)))
		gotOut, gotErr = readVaried(NewReader(bytes.NewReader(stream)))
		if gotErr != wantErr || !bytes.Equal(gotOut, wantOut) {
			t.Errorf("%s: varying-size reads = (%q, %v), want (%q, %v)", name, gotOut, gotErr, wantOut, wantErr)
		}

		wantOut, wantErr = readByteAll(newRefReader(bytes.NewReader(stream)))
		gotOut, gotErr = readByteAll(NewReader(bytes.NewReader(stream)))
		if gotErr != wantErr || !bytes.Equal(gotOut, wantOut) {
			t.Errorf("%s: ReadByte = (%q, %v), want (%q, %v)", name, gotOut, gotErr, wantOut, wantErr)
		}
	}
}

var allocSink []byte

func allocBytesPerRun(f func()) uint64 {
	const runs = 20
	runtime.GC()
	var before, after runtime.MemStats
	runtime.ReadMemStats(&before)
	for i := 0; i < runs; i++ {
		f()
	}
	runtime.ReadMemStats(&after)
	return (after.TotalAlloc - before.TotalAlloc) / runs
}

// readAllFixed reads r into buf until EOF or an error, so that allocation
// measurements are not distorted by the growing buffer io.ReadAll would
// allocate.
func readAllFixed(r io.Reader, buf []byte) ([]byte, error) {
	off := 0
	for {
		m, err := r.Read(buf[off:])
		off += m
		if err == io.EOF {
			return buf[:off], nil
		}
		if err != nil {
			return buf[:off], err
		}
	}
}

func TestReaderSmallStreamAllocs(t *testing.T) {
	for _, n := range []int{100, 300, 900} {
		stream, gold, _ := mixedStream(n, true)
		buf := make([]byte, len(gold))
		got := allocBytesPerRun(func() {
			allocSink, _ = readAllFixed(NewReader(bytes.NewReader(stream)), buf)
		})
		if got > 4096 {
			t.Errorf("n=%d: %d bytes allocated per stream, want <= 4096", n, got)
		}
	}
}

func TestReaderLargeStreamAllocs(t *testing.T) {
	const n = 1 << 20
	padded, gold, _ := mixedStream(n, true)
	plain, _, _ := mixedStream(n, false)
	buf := make([]byte, len(gold))
	paddedAlloc := allocBytesPerRun(func() {
		allocSink, _ = readAllFixed(NewReader(bytes.NewReader(padded)), buf)
	})
	plainAlloc := allocBytesPerRun(func() {
		allocSink, _ = readAllFixed(NewReader(bytes.NewReader(plain)), buf)
	})
	if paddedAlloc*2 > plainAlloc*3 {
		t.Errorf("padded stream allocated %d bytes, plain %d; want padded <= 1.5x plain", paddedAlloc, plainAlloc)
	}
}

func TestReaderBadStreamAllocs(t *testing.T) {
	stream := append([]byte{}, magicChunk...)
	// Declared 16 MiB-1, but the stream ends almost immediately.
	stream = append(stream, makeChunkWithLen(chunkTypePadding, (1<<24)-1, []byte{1, 2, 3})...)
	stream = append(stream, makeDataChunk([]byte("abc"))...)
	cases := map[string][]byte{
		"truncated padding":  stream,
		"oversize header":    append(append([]byte{}, magicChunk...), makeChunkWithLen(chunkTypeCompressedData, 0x20000, nil)...),
		"truncated data":     append(append([]byte{}, magicChunk...), makeChunkWithLen(chunkTypeCompressedData, 0x10000, make([]byte, 100))...),
		"bad checksum":       append(append([]byte{}, magicChunk...), makeChunk(chunkTypeUncompressedData, append([]byte{0, 0, 0, 0}, []byte("abc")...))...),
		"unskippable":        append(append([]byte{}, magicChunk...), makeChunk(0x02, nil)...),
		"missing identifier": makeDataChunk([]byte("abc")),
	}
	for name, s := range cases {
		var err error
		buf := make([]byte, 1024)
		got := allocBytesPerRun(func() {
			allocSink, err = readAllFixed(NewReader(bytes.NewReader(s)), buf)
		})
		if err == nil {
			t.Errorf("%s: expected an error", name)
		}
		if got > 1<<20 {
			t.Errorf("%s: %d bytes allocated, want <= 1 MiB", name, got)
		}
	}
}
