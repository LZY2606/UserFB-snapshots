//
// Copyright (c) 2018- yutopp (yutopp@gmail.com)
//
// Distributed under the Boost Software License, Version 1.0. (See accompanying
// file LICENSE_1_0.txt or copy at  https://www.boost.org/LICENSE_1_0.txt)
//

package rtmp

import (
	"bytes"
	"context"
	"encoding/binary"
	"io"
	"testing"

	"github.com/stretchr/testify/require"

	"github.com/yutopp/go-rtmp/message"
)

// eofReader is a reader that is immediately at EOF; the streamer only needs a
// non-nil reader for write-only tests.
type eofReader struct{}

func (eofReader) Read([]byte) (int, error) { return 0, io.EOF }

// writeMessages emits messages through the real writer scheduler using the
// given self chunk size and timestamps, then returns the encoded bytes.
func writeMessages(t *testing.T, chunkSize uint32, cases []struct {
	csID      int
	timestamp uint32
	payload   []byte
}) []byte {
	t.Helper()

	out := new(bytes.Buffer)
	cs := NewChunkStreamer(eofReader{}, out, nil)
	defer cs.Close()
	require.NoError(t, cs.SelfState().SetChunkSize(chunkSize))

	for _, c := range cases {
		err := cs.Write(context.Background(), c.csID, c.timestamp, &ChunkMessage{
			StreamID: 1,
			Message:  &message.VideoMessage{Payload: bytes.NewReader(c.payload)},
		})
		require.NoError(t, err)
	}
	seen := map[int]bool{}
	for _, c := range cases {
		if seen[c.csID] {
			continue
		}
		seen[c.csID] = true
		_, err := cs.NewChunkWriter(context.Background(), c.csID)
		require.NoError(t, err)
	}
	return out.Bytes()
}

// TestTimestampBoundariesRoundTrip drives messages across the 0xFFFFFF
// extended-timestamp threshold and the 32-bit wrap, then re-parses the wire
// bytes and requires the timestamps and payloads to survive unchanged under
// every read splitting.
func TestTimestampBoundariesRoundTrip(t *testing.T) {
	const chunkSize = 128
	payload := bytes.Repeat([]byte{0xab}, 300) // spans multiple chunks

	timestamps := []uint32{
		0xfffffe,                 // just below threshold
		0xffffff,                 // exactly at threshold
		0x1000000,                // just above
		0x1000000 + 0x40,         // delta below threshold, absolute above
		0xfffffffe,               // near 32-bit max
		0xffffffff,               // max
		0,                        // wraps to zero
		0x30,                     // continues after wrap
		0x1000000 + 0xffffff + 5, // large absolute, small deltas
	}

	var cases []struct {
		csID      int
		timestamp uint32
		payload   []byte
	}
	for i, ts := range timestamps {
		cases = append(cases, struct {
			csID      int
			timestamp uint32
			payload   []byte
		}{csID: 6 + i%2, timestamp: ts, payload: payload})
	}

	raw := writeMessages(t, chunkSize, cases)

	for name, pr := range patternsFor(raw) {
		got := collectMessages(t, raw, pr)
		require.Equal(t, len(cases), len(got), "pattern %s", name)
		for i, c := range cases {
			require.Equal(t, c.csID, got[i].csID, "pattern %s msg %d csid", name, i)
			require.Equal(t, c.timestamp, got[i].timestamp, "pattern %s msg %d timestamp", name, i)
			require.Equal(t, c.payload, got[i].payload, "pattern %s msg %d payload", name, i)
			require.Equal(t, uint32(1), got[i].streamID)
		}
	}
}

// TestExtendedTimestampOnType3Continuation ensures fragmented messages above
// the threshold emit an extended timestamp field on their type 3 continuation
// chunks too, and that those bytes are consumed correctly.
func TestExtendedTimestampOnType3Continuation(t *testing.T) {
	const chunkSize = 128
	payload := bytes.Repeat([]byte{0x77}, chunkSize*3+10) // 4 chunks
	raw := writeMessages(t, chunkSize, []struct {
		csID      int
		timestamp uint32
		payload   []byte
	}{{csID: 9, timestamp: 0x2000000, payload: payload}})

	var fmt3WithExt int
	off := 0
	for off < len(raw) {
		fmtType := (raw[off] & 0xc0) >> 6
		csid := int(raw[off] & 0x3f)
		require.Equal(t, 9, csid)
		hdrLen := 1
		switch fmtType {
		case 0:
			hdrLen = 1 + 11 + 4 // basic + message header + extended timestamp
		case 3:
			hdrLen = 1 + 4 // basic + extended timestamp continuation
			fmt3WithExt++
		default:
			t.Fatalf("unexpected fmt %d", fmtType)
		}
		off += hdrLen + chunkSize
	}
	require.Equal(t, 3, fmt3WithExt, "three fmt 3 continuations must each carry a 4-byte ext timestamp")

	got := collectMessages(t, raw, &patternReader{data: raw})
	require.Len(t, got, 1)
	require.Equal(t, uint32(0x2000000), got[0].timestamp)
	require.Equal(t, payload, got[0].payload)
}

// emitRawChunk writes one RTMP chunk (header + up to chunkSize payload bytes)
// directly to buf, using the supplied header format and state.
func emitRawChunk(buf *bytes.Buffer, fmtType byte, csID int, mh *chunkMessageHeader, payload []byte) {
	if err := encodeChunkBasicHeader(buf, &chunkBasicHeader{fmt: fmtType, chunkStreamID: csID}); err != nil {
		panic(err)
	}
	if err := encodeChunkMessageHeader(buf, fmtType, mh); err != nil {
		panic(err)
	}
	buf.Write(payload)
}

// TestInterleavedStreamsAndChunkSizeChange builds a wire stream by hand with
// several interleaved chunk streams, then changes the negotiated chunk size
// mid-stream via a real Set Chunk Size protocol message (type id 1). The
// reader must follow the new size and reassemble every message correctly.
func TestInterleavedStreamsAndChunkSizeChange(t *testing.T) {
	const (
		smallSize = 128
		largeSize = 4096
	)
	var raw bytes.Buffer

	msgA := bytes.Repeat([]byte{0xa}, 300) // 3 chunks at 128 (128,128,44)
	msgB := bytes.Repeat([]byte{0xb}, 200) // 2 chunks at 128 (128,72)
	msgC := bytes.Repeat([]byte{0xc}, 60)  // 1 chunk at 128

	// Stream 4, message A, fmt 0.
	emitRawChunk(&raw, 0, 4, &chunkMessageHeader{
		timestamp: 100, messageLength: uint32(len(msgA)), messageTypeID: 9, messageStreamID: 4,
	}, msgA[:smallSize])
	// Stream 5, message B, fmt 0, interleaved before A completes.
	emitRawChunk(&raw, 0, 5, &chunkMessageHeader{
		timestamp: 110, messageLength: uint32(len(msgB)), messageTypeID: 9, messageStreamID: 5,
	}, msgB[:smallSize])
	// Back to stream 4, fmt 3 continuation.
	emitRawChunk(&raw, 3, 4, &chunkMessageHeader{}, msgA[smallSize:2*smallSize])
	// Stream 5, fmt 3 continuation completes B.
	emitRawChunk(&raw, 3, 5, &chunkMessageHeader{}, msgB[smallSize:])
	// Stream 4, final continuation completes A.
	emitRawChunk(&raw, 3, 4, &chunkMessageHeader{}, msgA[2*smallSize:])

	// Set Chunk Size -> largeSize, as a type-1 protocol message on csid 2.
	setSizePayload := make([]byte, 4)
	binary.BigEndian.PutUint32(setSizePayload, largeSize)
	emitRawChunk(&raw, 0, 2, &chunkMessageHeader{
		timestamp: 0, messageLength: 4, messageTypeID: byte(message.TypeIDSetChunkSize), messageStreamID: 0,
	}, setSizePayload)

	// After the change, message C (60 bytes) and a big message D both fit in a
	// single chunk even though D is far larger than the old 128 size.
	msgD := bytes.Repeat([]byte{0xd}, 5000) // one chunk under the new 4096? no -> two (4096, 904)
	emitRawChunk(&raw, 0, 6, &chunkMessageHeader{
		timestamp: 300, messageLength: uint32(len(msgD)), messageTypeID: 9, messageStreamID: 6,
	}, msgD[:largeSize])
	emitRawChunk(&raw, 0, 7, &chunkMessageHeader{
		timestamp: 310, messageLength: uint32(len(msgC)), messageTypeID: 9, messageStreamID: 7,
	}, msgC)
	emitRawChunk(&raw, 3, 6, &chunkMessageHeader{}, msgD[largeSize:])

	want := []msgTuple{
		{csID: 5, streamID: 5, typeID: 9, timestamp: 110, payload: msgB},
		{csID: 4, streamID: 4, typeID: 9, timestamp: 100, payload: msgA},
		{csID: 2, streamID: 0, typeID: 1, timestamp: 0, payload: setSizePayload},
		{csID: 7, streamID: 7, typeID: 9, timestamp: 310, payload: msgC},
		{csID: 6, streamID: 6, typeID: 9, timestamp: 300, payload: msgD},
	}

	for name, pr := range patternsFor(raw.Bytes()) {
		got := collectMessages(t, raw.Bytes(), pr)
		require.Equal(t, len(want), len(got), "pattern %s message count", name)
		for i := range want {
			require.Equal(t, want[i], got[i], "pattern %s message %d", name, i)
		}
	}
}
