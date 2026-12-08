// Licensed to Elasticsearch B.V. under one or more contributor
// license agreements. See the NOTICE file distributed with
// this work for additional information regarding copyright
// ownership. Elasticsearch B.V. licenses this file to you under
// the Apache License, Version 2.0 (the "License"); you may
// not use this file except in compliance with the License.
// You may obtain a copy of the License at
//
//     http://www.apache.org/licenses/LICENSE-2.0
//
// Unless required by applicable law or agreed to in writing,
// software distributed under the License is distributed on an
// "AS IS" BASIS, WITHOUT WARRANTIES OR CONDITIONS OF ANY
// KIND, either express or implied.  See the License for the
// specific language governing permissions and limitations
// under the License.

package v2

import (
	"bufio"
	"bytes"
	"encoding/binary"
	"io"
	"net"
	"strconv"
	"testing"
	"time"

	"github.com/klauspost/compress/zlib"

	protocol "github.com/elastic/go-lumber/protocol/v2"
)

// abEvent is a small fixed JSON event (the allocs measurement uses one
// event per compressed window and a raw-byte-preserving decoder).
func abEvent(seq int) []byte {
	var b []byte
	b = append(b, `{"@timestamp":"2026-12-01T10:00:00.000Z","seq":`...)
	b = strconv.AppendInt(b, int64(seq), 10)
	b = append(b, `,"message":"GET /index.html 200 connection reset by peer ","host":{"name":"web-01"}}`...)
	return b
}

func abWindow(seq int) []byte {
	ev := abEvent(seq)
	df := make([]byte, 0, 10+len(ev))
	df = append(df, protocol.CodeVersion, protocol.CodeJSONDataFrame)
	df = binary.BigEndian.AppendUint32(df, uint32(seq))
	df = binary.BigEndian.AppendUint32(df, uint32(len(ev)))
	df = append(df, ev...)

	var zb bytes.Buffer
	w, _ := zlib.NewWriterLevel(&zb, 3)
	_, _ = w.Write(df)
	_ = w.Close()

	out := make([]byte, 0, 6+6+zb.Len())
	out = append(out, protocol.CodeVersion, protocol.CodeWindowSize)
	out = binary.BigEndian.AppendUint32(out, 1)
	out = append(out, protocol.CodeVersion, protocol.CodeCompressed)
	out = binary.BigEndian.AppendUint32(out, uint32(zb.Len()))
	out = append(out, zb.Bytes()...)
	return out
}

// abNoDeadlineConn makes net.Pipe deadline calls free; real TCP deadline
// sets do not allocate timer objects.
type abNoDeadlineConn struct{ net.Conn }

func (abNoDeadlineConn) SetDeadline(time.Time) error      { return nil }
func (abNoDeadlineConn) SetReadDeadline(time.Time) error  { return nil }
func (abNoDeadlineConn) SetWriteDeadline(time.Time) error { return nil }

// BenchmarkReadBatchSingleEventWindow measures the reader-only cost of the
// tst-replay -mode allocs scenario: one single-event compressed window per
// ReadBatch, JSON kept as raw bytes.
func BenchmarkReadBatchSingleEventWindow(b *testing.B) {
	const n = 2000
	var stream []byte
	for i := 1; i <= n; i++ {
		stream = append(stream, abWindow(i)...)
	}
	client, srv := net.Pipe()
	defer client.Close()
	defer srv.Close()
	r := newReader(abNoDeadlineConn{Conn: srv}, 5*time.Second, 10000, wtRawJSON)
	go func() { _, _ = client.Write(stream) }()

	b.ReportAllocs()
	b.ResetTimer()
	for i := 0; i < b.N; i++ {
		batch, err := r.ReadBatch()
		if err != nil {
			b.Fatal(err)
		}
		if len(batch.Events) != 1 {
			b.Fatalf("events=%d", len(batch.Events))
		}
	}
}

// BenchmarkServerSingleEventWindows measures the full server stack (reader,
// receive channel, ACK loop and wire ACKs) over an in-memory listener,
// mirroring cmd/tst-replay -mode allocs. b.N is the number of windows.
func BenchmarkServerSingleEventWindows(b *testing.B) {
	const n = 2000
	var stream []byte
	for i := 1; i <= n; i++ {
		stream = append(stream, abWindow(i)...)
	}

	l := newWtMemListener()
	l.noDeadline = true
	defer l.Close()
	srv, err := NewWithListener(l, JSONDecoder(wtRawJSON))
	if err != nil {
		b.Fatal(err)
	}
	defer srv.Close()

	conn := l.dial()
	defer conn.Close()
	go func() {
		br := bufio.NewReader(conn)
		var hdr [6]byte
		for got := 0; got < n; {
			if _, err := io.ReadFull(br, hdr[:]); err != nil {
				return
			}
			got += int(binary.BigEndian.Uint32(hdr[2:]))
		}
	}()
	go func() { _, _ = conn.Write(stream) }()

	b.ReportAllocs()
	b.ResetTimer()
	for i := 0; i < b.N; i++ {
		batch := <-srv.ReceiveChan()
		if len(batch.Events) != 1 {
			b.Fatalf("events=%d", len(batch.Events))
		}
		batch.ACK()
	}
}
