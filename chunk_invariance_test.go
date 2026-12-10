//
// Copyright (c) 2018- yutopp (yutopp@gmail.com)
//
// Distributed under the Boost Software License, Version 1.0. (See accompanying
// file LICENSE_1_0.txt or copy at  https://www.boost.org/LICENSE_1_0.txt)
//

package rtmp

import (
	"bytes"
	"encoding/binary"
	"io"
	"math/rand"
	"os"
	"testing"

	"github.com/stretchr/testify/require"

	"github.com/yutopp/go-rtmp/message"
)

// patternReader hands data to the streamer in controlled Read sizes,
// reproducing how a network may split one byte stream arbitrarily.
type patternReader struct {
	data []byte
	off  int
	n    int
	rng  *rand.Rand
	lo   int
	hi   int
}

func (p *patternReader) Read(b []byte) (int, error) {
	if p.off >= len(p.data) {
		return 0, io.EOF
	}
	n := p.n
	if p.rng != nil {
		n = p.lo + p.rng.Intn(p.hi-p.lo+1)
	}
	if n <= 0 || n > len(b) {
		n = len(b)
	}
	if n > len(p.data)-p.off {
		n = len(p.data) - p.off
	}
	copy(b, p.data[p.off:p.off+n])
	p.off += n
	return n, nil
}

// msgTuple is the fully decoded, comparable identity of one RTMP message.
type msgTuple struct {
	csID      int
	streamID  uint32
	typeID    byte
	timestamp uint32
	payload   []byte
}

// collectMessages drives readChunk directly so every message's raw payload is
// captured byte for byte, independent of the message package. Set Chunk Size
// control messages are applied as a real peer would.
func collectMessages(t *testing.T, data []byte, pr *patternReader) []msgTuple {
	t.Helper()

	cs := NewChunkStreamer(pr, io.Discard, nil)
	defer cs.Close()
	cs.controlStreamWriter = func(_ int, _ uint32, _ message.Message) error { return nil }

	var out []msgTuple
	for {
		reader, err := cs.readChunk()
		if err == io.EOF {
			break
		}
		require.NoError(t, err)
		if !reader.completed {
			continue
		}

		payload := make([]byte, len(reader.payload))
		copy(payload, reader.payload)
		out = append(out, msgTuple{
			csID:      reader.basicHeader.chunkStreamID,
			streamID:  reader.messageStreamID,
			typeID:    reader.messageTypeID,
			timestamp: reader.timestamp,
			payload:   payload,
		})

		if reader.messageTypeID == byte(message.TypeIDSetChunkSize) && len(payload) >= 4 {
			require.NoError(t, cs.PeerState().SetChunkSize(binary.BigEndian.Uint32(payload)&0x7fffffff))
		}
	}
	return out
}

func patternsFor(data []byte) map[string]*patternReader {
	specs := []struct {
		name   string
		fixed  int
		random bool
		lo, hi int
		seed   int64
	}{
		{"whole", 0, false, 0, 0, 0},
		{"1byte", 1, false, 0, 0, 0},
		{"2byte", 2, false, 0, 0, 0},
		{"3byte", 3, false, 0, 0, 0},
		{"7byte", 7, false, 0, 0, 0},
		{"64byte", 64, false, 0, 0, 0},
		{"rand1-64", 0, true, 1, 64, 1},
		{"rand1-4096", 0, true, 1, 4096, 2},
		{"rand100-9000", 0, true, 100, 9000, 3},
	}
	out := make(map[string]*patternReader, len(specs))
	for _, s := range specs {
		pr := &patternReader{data: data, n: s.fixed}
		if s.random {
			pr.rng = rand.New(rand.NewSource(s.seed))
			pr.lo, pr.hi = s.lo, s.hi
		}
		out[s.name] = pr
	}
	return out
}

// TestReadPatternInvariance replays each capture under many read splittings
// and requires the delivered message sequence to be identical in every
// respect: order, chunk stream id, message stream id, type, timestamp and a
// byte-exact payload. This is the regression test for the original "only works
// when fed one byte at a time" failure.
func TestReadPatternInvariance(t *testing.T) {
	for _, path := range []string{
		"testdata/replay/publish_session.rtmp",
		"testdata/replay/long_session.rtmp",
	} {
		path := path
		t.Run(path, func(t *testing.T) {
			data, err := os.ReadFile(path)
			require.NoError(t, err)

			var baseline []msgTuple
			for name, pr := range patternsFor(data) {
				got := collectMessages(t, data, pr)
				if baseline == nil {
					baseline = got
					require.NotEmpty(t, baseline)
					continue
				}
				require.Equal(t, len(baseline), len(got), "message count mismatch under %s", name)
				for i := range baseline {
					require.Equal(t, baseline[i], got[i], "message %d differs under %s", i, name)
				}
			}
		})
	}
}

// TestChunkStreamIDFullRange checks every basic-header encoding band of the
// legal chunk stream id range 2..65599.
func TestChunkStreamIDFullRange(t *testing.T) {
	ids := []int{2, 3, 63, 64, 100, 319, 320, 1000, 65599}

	var raw bytes.Buffer
	payload := []byte{0xde, 0xad, 0xbe, 0xef}
	for _, csid := range ids {
		require.NoError(t, encodeChunkBasicHeader(&raw, &chunkBasicHeader{fmt: 0, chunkStreamID: csid}))
		require.NoError(t, encodeChunkMessageHeader(&raw, 0, &chunkMessageHeader{
			timestamp:       7,
			messageLength:   uint32(len(payload)),
			messageTypeID:   8,
			messageStreamID: 42,
		}))
		raw.Write(payload)
	}
	data := raw.Bytes()

	for name, pr := range patternsFor(data) {
		got := collectMessages(t, data, pr)
		require.Equal(t, len(ids), len(got), "pattern %s", name)
		for i, want := range ids {
			require.Equal(t, want, got[i].csID, "pattern %s message %d csid", name, i)
			require.Equal(t, uint32(42), got[i].streamID)
			require.Equal(t, byte(8), got[i].typeID)
			require.Equal(t, uint32(7), got[i].timestamp)
			require.Equal(t, payload, got[i].payload)
		}
	}
}
