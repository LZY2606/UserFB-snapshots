//
// Copyright (c) 2018- yutopp (yutopp@gmail.com)
//
// Distributed under the Boost Software License, Version 1.0. (See accompanying
// file LICENSE_1_0.txt or copy at  https://www.boost.org/LICENSE_1_0.txt)
//

package rtmp

import (
	"bytes"
	"io"
	"runtime"
	"testing"
	"unsafe"
)

// buildIdleChunkStreams builds streamCount distinct chunk streams whose type 0
// header declares a ~16 MiB message, but only the first chunk (chunkSize
// bytes) is ever sent. It returns a streamer with every stream left idle in
// the middle of that message.
func buildIdleChunkStreams(t *testing.T, streamCount, chunkSize int) *ChunkStreamer {
	t.Helper()

	var capBytes bytes.Buffer
	payload := make([]byte, chunkSize)
	for i := 0; i < streamCount; i++ {
		csid := 100 + i // all fit in the 2-byte extended header range
		bh := &chunkBasicHeader{fmt: 0, chunkStreamID: csid}
		mh := &chunkMessageHeader{
			timestamp:       0,
			messageLength:   0xffffff - 1, // ~16 MiB, never fully sent
			messageTypeID:   9,
			messageStreamID: 1,
		}
		if err := encodeChunkBasicHeader(&capBytes, bh); err != nil {
			t.Fatal(err)
		}
		if err := encodeChunkMessageHeader(&capBytes, 0, mh); err != nil {
			t.Fatal(err)
		}
		capBytes.Write(payload)
	}

	cs := NewChunkStreamer(bytes.NewReader(capBytes.Bytes()), io.Discard, nil)
	if err := cs.PeerState().SetChunkSize(uint32(chunkSize)); err != nil {
		t.Fatal(err)
	}
	for i := 0; i < streamCount; i++ {
		if _, err := cs.readChunk(); err != nil {
			t.Fatalf("chunk %d: %v", i, err)
		}
	}
	return cs
}

// TestChunkStreamIdleMemory verifies that a peer which declares a huge
// (~16 MiB) message on many chunk streams but only ever sends one chunk per
// stream cannot make idle streams hold large buffers. At a 4096 chunk size,
// each additional chunk stream must cost under 6.5 KiB of resident heap.
func TestChunkStreamIdleMemory(t *testing.T) {
	const (
		streamCount  = 400
		chunkSize    = 4096
		maxPerStream = 6.5 * 1024
	)

	cs := buildIdleChunkStreams(t, streamCount, chunkSize)
	defer cs.Close()
	runtime.GC()

	// Deterministic retained memory per stream: the chunk stream state struct
	// plus the payload capacity it actually holds (only the bytes received).
	structSize := int(unsafe.Sizeof(ChunkStreamReader{}))
	var payloadBytes int
	for _, r := range cs.readers {
		payloadBytes += cap(r.payload)
	}

	perStream := float64(structSize+payloadBytes) / streamCount
	t.Logf("reader struct = %d bytes; retained payload per idle stream = %.0f bytes; total per stream = %.0f bytes",
		structSize, float64(payloadBytes)/streamCount, perStream)

	if perStream >= maxPerStream {
		t.Fatalf("idle stream heap retention too high: %.0f >= %.0f bytes", perStream, maxPerStream)
	}
}
