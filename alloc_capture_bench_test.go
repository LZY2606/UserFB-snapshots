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
	"os"
	"testing"

	"github.com/yutopp/go-rtmp/message"
)

func BenchmarkReplayCapture(b *testing.B) {
	data, err := os.ReadFile("testdata/replay/publish_session.rtmp")
	if err != nil {
		b.Skip("capture not available")
	}

	src := bytes.NewReader(data)
	cs := NewChunkStreamer(src, io.Discard, nil)
	defer cs.Close()
	cs.controlStreamWriter = func(_ int, _ uint32, _ message.Message) error { return nil }

	var cm ChunkMessage

	b.ResetTimer()
	b.ReportAllocs()
	for i := 0; i < b.N; i++ {
		src.Reset(data)
		cs.r.ResetFragmentReadBytes()
		cs.r.off, cs.r.end = 0, 0 // discard bytes buffered ahead of the reset source
		cs.readers = make(map[int]*ChunkStreamReader)
		_ = cs.PeerState().SetChunkSize(DefaultChunkSize)

		var chunks int
		for {
			reader, err := cs.readChunk()
			if err == io.EOF {
				break
			}
			if err != nil {
				b.Fatal(err)
			}
			chunks++
			if !reader.completed {
				continue
			}

			cs.msgDec.Reset(reader)
			if err := cs.msgDec.Decode(message.TypeID(reader.messageTypeID), &cm.Message); err != nil {
				b.Fatal(err)
			}
			cm.StreamID = reader.messageStreamID
			switch m := cm.Message.(type) {
			case *message.AudioMessage:
				if _, err := io.Copy(io.Discard, m.Payload); err != nil {
					b.Fatal(err)
				}
			case *message.VideoMessage:
				if _, err := io.Copy(io.Discard, m.Payload); err != nil {
					b.Fatal(err)
				}
			case *message.SetChunkSize:
				_ = cs.PeerState().SetChunkSize(m.ChunkSize)
			}
		}
		if i == 0 {
			b.Logf("chunks per pass = %d", chunks)
		}
	}
}
