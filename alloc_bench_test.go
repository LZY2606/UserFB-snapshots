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
	"testing"

	"github.com/yutopp/go-rtmp/message"
)

// buildSteadyStream builds a synthetic RTMP chunk capture in steady state:
// 128-byte chunks, alternating audio (type 8) and video (type 9) messages on
// two chunk streams, each message exactly chunkSize bytes so every message is
// a single chunk. Returns the raw bytes and the number of messages.
func buildSteadyStream(chunkSize uint32, msgCount int) ([]byte, int) {
	var out bytes.Buffer
	payload := make([]byte, chunkSize)
	for i := 0; i < msgCount; i++ {
		csid := 4 + i%2
		typeID := byte(message.TypeIDAudioMessage)
		if i%2 == 1 {
			typeID = byte(message.TypeIDVideoMessage)
		}
		bh := &chunkBasicHeader{fmt: 0, chunkStreamID: csid}
		mh := &chunkMessageHeader{
			timestamp:       uint32(i * 40),
			messageLength:   chunkSize,
			messageTypeID:   typeID,
			messageStreamID: 1,
		}
		if err := encodeChunkBasicHeader(&out, bh); err != nil {
			panic(err)
		}
		if err := encodeChunkMessageHeader(&out, 0, mh); err != nil {
			panic(err)
		}
		out.Write(payload)
	}
	return out.Bytes(), msgCount
}

// drainReads consumes whole messages through the public Read API, including
// message decoding and payload consumption, until EOF.
func drainReads(cs *ChunkStreamer) error {
	var cm ChunkMessage
	for {
		_, _, err := cs.Read(&cm)
		if err == io.EOF {
			return nil
		}
		if err != nil {
			return err
		}
		switch m := cm.Message.(type) {
		case *message.AudioMessage:
			if _, err := io.Copy(io.Discard, m.Payload); err != nil {
				return err
			}
		case *message.VideoMessage:
			if _, err := io.Copy(io.Discard, m.Payload); err != nil {
				return err
			}
		}
	}
}

func BenchmarkSteadyStateRead(b *testing.B) {
	const chunkSize = 128
	const msgCount = 256
	data, n := buildSteadyStream(chunkSize, msgCount)

	src := bytes.NewReader(data)
	cs := NewChunkStreamer(src, io.Discard, nil)
	defer cs.Close()
	cs.controlStreamWriter = func(_ int, _ uint32, _ message.Message) error { return nil }

	b.ResetTimer()
	b.ReportAllocs()
	for i := 0; i < b.N; i++ {
		src.Reset(data)
		cs.r.ResetFragmentReadBytes()
		if err := drainReads(cs); err != nil {
			b.Fatal(err)
		}
	}
	b.StopTimer()
	// One message per chunk in this stream.
	b.SetBytes(int64(n))
}
