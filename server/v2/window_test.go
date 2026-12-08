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
	"bytes"
	"encoding/binary"
	"encoding/json"
	"fmt"
	"io"
	"net"
	"testing"
	"time"

	"github.com/klauspost/compress/zlib"

	"github.com/elastic/go-lumber/lj"
	protocol "github.com/elastic/go-lumber/protocol/v2"
)

// --- wire builders -------------------------------------------------------

func wtCat(parts ...[]byte) []byte {
	var total int
	for _, p := range parts {
		total += len(p)
	}
	out := make([]byte, 0, total)
	for _, p := range parts {
		out = append(out, p...)
	}
	return out
}

func wtDataFrame(seq uint32, payload []byte) []byte {
	b := []byte{protocol.CodeVersion, protocol.CodeJSONDataFrame}
	b = binary.BigEndian.AppendUint32(b, seq)
	b = binary.BigEndian.AppendUint32(b, uint32(len(payload)))
	return append(b, payload...)
}

// wtCompressedFrame wraps inner (a concatenation of data frames) in a 'C'
// frame whose declared length is the zlib stream plus extra trailing bytes.
func wtCompressedFrame(inner []byte, level int, trailing []byte) []byte {
	var zb bytes.Buffer
	w, err := zlib.NewWriterLevel(&zb, level)
	if err != nil {
		panic(err)
	}
	if _, err := w.Write(inner); err != nil {
		panic(err)
	}
	if err := w.Close(); err != nil {
		panic(err)
	}
	payload := wtCat(zb.Bytes(), trailing)

	b := []byte{protocol.CodeVersion, protocol.CodeCompressed}
	b = binary.BigEndian.AppendUint32(b, uint32(len(payload)))
	return append(b, payload...)
}

func wtWindowFrame(count int) []byte {
	return binary.BigEndian.AppendUint32([]byte{protocol.CodeVersion, protocol.CodeWindowSize}, uint32(count))
}

// wtRawJSON keeps the original JSON bytes, mirroring the tst-replay allocs
// decoder.
func wtRawJSON(b []byte, v interface{}) error {
	*(v.(*interface{})) = json.RawMessage(append([]byte(nil), b...))
	return nil
}

// wtChunkWriter writes wire to conn in chunks of at most chunkSize bytes.
// It is meant to run in its own goroutine when the caller is blocked reading
// from the other end (net.Pipe writes are synchronous).
func wtChunkWriter(t *testing.T, conn net.Conn, wire []byte, chunkSize int) {
	t.Helper()
	for off := 0; off < len(wire); off += chunkSize {
		end := off + chunkSize
		if end > len(wire) {
			end = len(wire)
		}
		if _, err := conn.Write(wire[off:end]); err != nil {
			return
		}
	}
}

// wtReadACK reads one 6-byte ACK frame and returns its counter.
func wtReadACK(t *testing.T, conn net.Conn, timeout time.Duration) uint32 {
	t.Helper()
	_ = conn.SetReadDeadline(time.Now().Add(timeout))
	var hdr [6]byte
	if _, err := io.ReadFull(conn, hdr[:]); err != nil {
		t.Fatalf("reading ACK: %v", err)
	}
	if hdr[0] != protocol.CodeVersion || hdr[1] != protocol.CodeACK {
		t.Fatalf("unexpected ACK header %v", hdr[:2])
	}
	return binary.BigEndian.Uint32(hdr[2:])
}

// wtWaitACK reads ACK values until one equals want (zero keepalive ACKs are
// skipped) or the timeout elapses.
func wtWaitACK(t *testing.T, ch <-chan uint32, want uint32, timeout time.Duration) {
	t.Helper()
	deadline := time.Now().Add(timeout)
	for {
		remaining := time.Until(deadline)
		if remaining <= 0 {
			t.Fatalf("timed out waiting for ACK=%d", want)
		}
		select {
		case v := <-ch:
			if v == want {
				return
			}
			if v != 0 {
				t.Fatalf("ACK=%d while waiting for %d", v, want)
			}
		case <-time.After(remaining):
			t.Fatalf("timed out waiting for ACK=%d", want)
		}
	}
}

// wtDrainACKs discards any ACK frames already queued.
func wtDrainACKs(ch chan uint32) {
	for {
		select {
		case <-ch:
		default:
			return
		}
	}
}

func wtItoa(n int) string {
	if n == 0 {
		return "0"
	}
	var buf [20]byte
	i := len(buf)
	for n > 0 {
		i--
		buf[i] = byte('0' + n%10)
		n /= 10
	}
	return string(buf[i:])
}

// --- in-memory listener --------------------------------------------------

type wtMemAddr struct{}

func (wtMemAddr) Network() string { return "mem" }
func (wtMemAddr) String() string  { return "mem" }

type wtMemListener struct {
	ch         chan net.Conn
	closed     chan struct{}
	once       chan struct{}
	noDeadline bool
}

func newWtMemListener() *wtMemListener {
	return &wtMemListener{ch: make(chan net.Conn), closed: make(chan struct{}), once: make(chan struct{})}
}

func (l *wtMemListener) Accept() (net.Conn, error) {
	select {
	case c := <-l.ch:
		return c, nil
	case <-l.closed:
		return nil, net.ErrClosed
	}
}

func (l *wtMemListener) Close() error {
	select {
	case <-l.once:
	default:
		close(l.closed)
		close(l.once)
	}
	return nil
}

func (l *wtMemListener) Addr() net.Addr { return wtMemAddr{} }

func (l *wtMemListener) dial() net.Conn {
	a, b := net.Pipe()
	var srv net.Conn = b
	if l.noDeadline {
		srv = abNoDeadlineConn{Conn: b}
	}
	select {
	case l.ch <- srv:
	case <-l.closed:
		_ = b.Close()
		return nil
	}
	return a
}

func wtStartServer(t *testing.T, l *wtMemListener, opts ...Option) *Server {
	t.Helper()
	srv, err := NewWithListener(l, opts...)
	if err != nil {
		t.Fatalf("NewWithListener: %v", err)
	}
	t.Cleanup(func() { _ = srv.Close() })
	return srv
}

// wtACKReader pumps 6-byte ACK frames from conn into ch until the conn fails.
func wtACKReader(conn net.Conn, ch chan<- uint32) {
	var hdr [6]byte
	for {
		if _, err := io.ReadFull(conn, hdr[:]); err != nil {
			return
		}
		ch <- binary.BigEndian.Uint32(hdr[2:])
	}
}

// --- reader-level assembly tests -----------------------------------------

// TestReadBatchWindowFrameLayouts verifies that a window is assembled into
// exactly one batch with the events in order regardless of how its frames
// are grouped (one/many compressed frames, plain frames, any alternation)
// and regardless of read chunking (down to one byte per read).
func TestReadBatchWindowFrameLayouts(t *testing.T) {
	payloads := [][]byte{
		[]byte(`{"i":0,"m":"alpha"}`),
		[]byte(`{"i":1,"m":"beta"}`),
		[]byte(`{"i":2,"m":"gamma"}`),
		[]byte(`{"i":3,"m":"delta"}`),
		[]byte(`{"i":4,"m":"epsilon"}`),
	}
	frames := make([][]byte, len(payloads))
	for i, p := range payloads {
		frames[i] = wtDataFrame(uint32(i+1), p)
	}
	allFrames := bytes.Join(frames, nil)

	layouts := map[string][]byte{
		"single compressed": wtCat(
			wtWindowFrame(len(frames)),
			wtCompressedFrame(allFrames, 3, nil),
		),
		"split compressed": wtCat(
			wtWindowFrame(len(frames)),
			wtCompressedFrame(bytes.Join(frames[0:2], nil), 3, nil),
			wtCompressedFrame(bytes.Join(frames[2:], nil), 3, nil),
		),
		"many compressed": func() []byte {
			w := wtWindowFrame(len(frames))
			for _, f := range frames {
				w = wtCat(w, wtCompressedFrame(f, 3, nil))
			}
			return w
		}(),
		"all plain": func() []byte {
			w := wtWindowFrame(len(frames))
			for _, f := range frames {
				w = wtCat(w, f)
			}
			return w
		}(),
		"mixed alternating": wtCat(
			wtWindowFrame(len(frames)),
			wtCompressedFrame(frames[0], 3, nil),
			frames[1],
			wtCompressedFrame(bytes.Join(frames[2:4], nil), 3, nil),
			frames[4],
		),
		"compressed then plain then split": wtCat(
			wtWindowFrame(len(frames)),
			wtCompressedFrame(bytes.Join(frames[0:3], nil), 9, nil),
			frames[3],
			wtCompressedFrame(frames[4], 1, nil),
		),
	}

	for name, wire := range layouts {
		for _, chunk := range []int{1, 3, 64, len(wire)} {
			name, wire, chunk := name, wire, chunk
			t.Run(name+"/chunk-"+wtItoa(chunk), func(t *testing.T) {
				client, srv := net.Pipe()
				defer client.Close()
				defer srv.Close()

				r := newReader(srv, 5*time.Second, 10000, wtRawJSON)
				go wtChunkWriter(t, client, wire, chunk)

				batch, err := r.ReadBatch()
				if err != nil {
					t.Fatalf("ReadBatch: %v", err)
				}
				if len(batch.Events) != len(payloads) {
					t.Fatalf("got %d events, want %d", len(batch.Events), len(payloads))
				}
				for i, want := range payloads {
					got, ok := batch.Events[i].(json.RawMessage)
					if !ok {
						t.Fatalf("event %d type %T, want json.RawMessage", i, batch.Events[i])
					}
					if !bytes.Equal(got, want) {
						t.Fatalf("event %d content mismatch:\n got %s\nwant %s", i, got, want)
					}
				}
			})
		}
	}
}

// TestReadBatchTrailingBytesAfterZlib ensures extra bytes inside the declared
// compressed length after the zlib stream are skipped and the following
// window is still parsed at the right boundary.
func TestReadBatchTrailingBytesAfterZlib(t *testing.T) {
	payload1 := []byte(`{"i":0,"m":"trailing"}`)
	window1 := wtCat(
		wtWindowFrame(1),
		wtCompressedFrame(wtDataFrame(1, payload1), 3, []byte("EXTRA-BYTES-AFTER-ZLIB")),
	)
	payload2 := []byte(`{"i":1,"m":"next-window"}`)
	window2 := wtCat(wtWindowFrame(1), wtDataFrame(1, payload2))
	wire := wtCat(window1, window2)

	client, srv := net.Pipe()
	defer client.Close()
	defer srv.Close()
	r := newReader(srv, 5*time.Second, 10000, wtRawJSON)
	go wtChunkWriter(t, client, wire, 1)

	for i, want := range [][]byte{payload1, payload2} {
		batch, err := r.ReadBatch()
		if err != nil {
			t.Fatalf("window %d ReadBatch: %v", i+1, err)
		}
		if len(batch.Events) != 1 {
			t.Fatalf("window %d: %d events", i+1, len(batch.Events))
		}
		got := batch.Events[0].(json.RawMessage)
		if !bytes.Equal(got, want) {
			t.Fatalf("window %d content = %s, want %s", i+1, got, want)
		}
	}
}

// TestReadBatchBadData verifies the mandated corruption cases all fail the
// read (the connection handler turns that into a disconnect).
func TestReadBatchBadData(t *testing.T) {
	goodEvent := []byte(`{"ok":true}`)
	goodJ := wtDataFrame(1, goodEvent)

	// A data frame inside a compressed payload whose declared payload length
	// claims far more bytes than the truncated stream contains.
	truncatedInner := wtDataFrame(1, []byte(`{"truncated":`))
	truncatedInner[6] = 0
	truncatedInner[7] = 100
	truncatedC := wtCompressedFrame(truncatedInner, 3, nil)

	notZlib := []byte("this is definitely not a zlib stream")
	notZlibC := wtCat(
		[]byte{protocol.CodeVersion, protocol.CodeCompressed},
		binary.BigEndian.AppendUint32(nil, uint32(len(notZlib))),
		notZlib,
	)

	tests := []struct {
		name string
		wire []byte
	}{
		{
			name: "truncated data frame inside compressed frame",
			wire: wtCat(wtWindowFrame(2), truncatedC),
		},
		{
			name: "window declares more events than sent (plain)",
			wire: wtCat(wtWindowFrame(3), goodJ),
		},
		{
			name: "window declares more events than sent (compressed)",
			wire: wtCat(wtWindowFrame(2), wtCompressedFrame(goodJ, 3, nil)),
		},
		{
			name: "compressed payload is not zlib",
			wire: wtCat(wtWindowFrame(1), notZlibC),
		},
		{
			name: "unknown outer frame type",
			wire: wtCat(wtWindowFrame(1), []byte{protocol.CodeVersion, 'X', 0, 0, 0, 1}),
		},
	}

	for _, tc := range tests {
		t.Run(tc.name, func(t *testing.T) {
			client, srv := net.Pipe()
			defer client.Close()
			defer srv.Close()
			r := newReader(srv, 2*time.Second, 10000, wtRawJSON)

			go func() {
				_, _ = client.Write(tc.wire)
				// Close the writer side so short reads surface as EOF promptly.
				_ = client.Close()
			}()

			batch, err := r.ReadBatch()
			if err == nil {
				t.Fatalf("ReadBatch succeeded with batch=%v, want error", batch)
			}
			if batch != nil {
				t.Fatalf("ReadBatch returned non-nil batch on bad data: %v", batch)
			}
		})
	}
}

// --- end-to-end server tests --------------------------------------------

// TestServerSplitWindowsEndToEnd drives the full server stack (reader ->
// receive channel -> ACK loop -> wire ACKs) with split/mixed layouts and
// chunked writes over an in-memory listener.
func TestServerSplitWindowsEndToEnd(t *testing.T) {
	l := newWtMemListener()
	defer l.Close()
	srv := wtStartServer(t, l, JSONDecoder(wtRawJSON), Keepalive(10*time.Second))

	conn := l.dial()
	defer conn.Close()

	ackCh := make(chan uint32, 64)
	go wtACKReader(conn, ackCh)

	windows := []struct {
		count int
		wire  []byte
	}{
		{3, wtCat(wtWindowFrame(3), wtCompressedFrame(bytes.Join([][]byte{
			wtDataFrame(1, []byte(`{"w":0,"i":0}`)),
			wtDataFrame(2, []byte(`{"w":0,"i":1}`)),
			wtDataFrame(3, []byte(`{"w":0,"i":2}`)),
		}, nil), 3, nil))},
		{4, wtCat(
			wtWindowFrame(4),
			wtCompressedFrame(wtDataFrame(1, []byte(`{"w":1,"i":0}`)), 3, nil),
			wtDataFrame(2, []byte(`{"w":1,"i":1}`)),
			wtCompressedFrame(bytes.Join([][]byte{
				wtDataFrame(3, []byte(`{"w":1,"i":2}`)),
				wtDataFrame(4, []byte(`{"w":1,"i":3}`)),
			}, nil), 5, nil),
		)},
		{2, wtCat(
			wtWindowFrame(2),
			wtDataFrame(1, []byte(`{"w":2,"i":0}`)),
			wtDataFrame(2, []byte(`{"w":2,"i":1}`)),
		)},
		{1, wtCat(
			wtWindowFrame(1),
			wtCompressedFrame(wtDataFrame(1, []byte(`{"w":3,"i":0}`)), 9, []byte("pad")),
		)},
	}

	for wi, w := range windows {
		// The server reads concurrently, so a synchronous chunked write loop
		// makes progress as the handler consumes the stream.
		wtChunkWriter(t, conn, w.wire, 1+wi%3)

		select {
		case b := <-srv.ReceiveChan():
			if len(b.Events) != w.count {
				t.Fatalf("window %d: got %d events, want %d", wi, len(b.Events), w.count)
			}
			for i, ev := range b.Events {
				raw := ev.(json.RawMessage)
				if !bytes.Contains(raw, []byte(fmt.Sprintf(`"w":%d`, wi))) {
					t.Fatalf("window %d event %d unexpected content %s", wi, i, raw)
				}
			}
			b.ACK()
		case <-time.After(5 * time.Second):
			t.Fatalf("window %d: no batch delivered", wi)
		}

		wtWaitACK(t, ackCh, uint32(w.count), 5*time.Second)
	}
}

// TestServerNoDeliveryBeforeWindowComplete sends only part of a window and
// asserts neither the receive channel nor an ACK fires before the final
// bytes arrive.
func TestServerNoDeliveryBeforeWindowComplete(t *testing.T) {
	l := newWtMemListener()
	defer l.Close()
	srv := wtStartServer(t, l, JSONDecoder(wtRawJSON), Keepalive(10*time.Second))

	conn := l.dial()
	defer conn.Close()
	acks := make(chan uint32, 8)
	go wtACKReader(conn, acks)

	partial := wtCat(wtWindowFrame(2), wtDataFrame(1, []byte(`{"i":0}`)))
	if _, err := conn.Write(partial); err != nil {
		t.Fatal(err)
	}

	// Give the server time to process the partial window.
	time.Sleep(300 * time.Millisecond)

	select {
	case b := <-srv.ReceiveChan():
		t.Fatalf("batch delivered before window complete: %d events", len(b.Events))
	default:
	}
	select {
	case v := <-acks:
		t.Fatalf("ACK %d received before window complete", v)
	default:
	}

	// Complete the window with the second event.
	if _, err := conn.Write(wtDataFrame(2, []byte(`{"i":1}`))); err != nil {
		t.Fatal(err)
	}

	select {
	case b := <-srv.ReceiveChan():
		if len(b.Events) != 2 {
			t.Fatalf("got %d events, want 2", len(b.Events))
		}
		b.ACK()
	case <-time.After(5 * time.Second):
		t.Fatal("completed window never delivered")
	}

	wtWaitACK(t, acks, 2, 5*time.Second)
}

// TestServerKeepaliveZeroACKWhilePending verifies that an unacknowledged
// batch still receives periodic zero ACKs at the configured interval, and
// that the real count ACK is sent once the consumer ACKs.
func TestServerKeepaliveZeroACKWhilePending(t *testing.T) {
	const interval = 120 * time.Millisecond
	l := newWtMemListener()
	defer l.Close()
	srv := wtStartServer(t, l, JSONDecoder(wtRawJSON), Keepalive(interval))

	conn := l.dial()
	defer conn.Close()
	acks := make(chan uint32, 32)
	go wtACKReader(conn, acks)

	wire := wtCat(wtWindowFrame(1), wtDataFrame(1, []byte(`{"keepalive":true}`)))
	wtChunkWriter(t, conn, wire, 64)

	var batch *lj.Batch
	select {
	case batch = <-srv.ReceiveChan():
	case <-time.After(5 * time.Second):
		t.Fatal("no batch")
	}

	// Collect keepalive zero ACKs for several intervals without ACKing.
	deadline := time.Now().Add(interval * 6)
	zeros := 0
	for time.Now().Before(deadline) {
		select {
		case v := <-acks:
			if v != 0 {
				t.Fatalf("non-zero ACK %d before consumer ACK", v)
			}
			zeros++
		case <-time.After(20 * time.Millisecond):
		}
	}
	if zeros < 2 {
		t.Fatalf("expected periodic zero keepalive ACKs, got %d", zeros)
	}

	// Drain any already-queued zero ACKs, then ACK the batch.
	wtDrainACKs(acks)
	batch.ACK()

	wtWaitACK(t, acks, 1, 5*time.Second)
}

// TestServerBadWindowOnlyDropsThatConnection verifies a corrupt window
// disconnects only its connection: an earlier confirmed window on the same
// connection keeps its ACK, and a fresh connection is served normally.
func TestServerBadWindowOnlyDropsThatConnection(t *testing.T) {
	l := newWtMemListener()
	defer l.Close()
	srv := wtStartServer(t, l, JSONDecoder(wtRawJSON), Keepalive(10*time.Second))

	// Connection 1: one good window that is ACKed, then a bad window.
	conn1 := l.dial()
	defer conn1.Close()
	good1 := wtCat(wtWindowFrame(1), wtDataFrame(1, []byte(`{"c":1}`)))
	if _, err := conn1.Write(good1); err != nil {
		t.Fatal(err)
	}
	b := <-srv.ReceiveChan()
	if len(b.Events) != 1 {
		t.Fatalf("conn1 good window events=%d", len(b.Events))
	}
	b.ACK()
	if v := wtReadACK(t, conn1, 5*time.Second); v != 1 {
		t.Fatalf("conn1 good ACK=%d want 1", v)
	}

	notZlib := []byte("this is not a zlib stream")
	badC := wtCat(
		[]byte{protocol.CodeVersion, protocol.CodeCompressed},
		binary.BigEndian.AppendUint32(nil, uint32(len(notZlib))),
		notZlib,
	)
	bad := wtCat(wtWindowFrame(1), badC)
	if _, err := conn1.Write(bad); err != nil {
		t.Fatal(err)
	}

	// The bad window must not reach the receive channel.
	time.Sleep(300 * time.Millisecond)
	select {
	case b := <-srv.ReceiveChan():
		t.Fatalf("bad window delivered as batch with %d events", len(b.Events))
	default:
	}

	// The server closes the connection after the protocol error.
	_ = conn1.SetReadDeadline(time.Now().Add(5 * time.Second))
	var probe [1]byte
	if _, err := conn1.Read(probe[:]); err == nil {
		t.Fatal("expected conn1 to be closed by server after bad window")
	}

	// Connection 2 is still served.
	conn2 := l.dial()
	defer conn2.Close()
	good2 := wtCat(
		wtWindowFrame(2),
		wtDataFrame(1, []byte(`{"c":2,"i":0}`)),
		wtCompressedFrame(wtDataFrame(2, []byte(`{"c":2,"i":1}`)), 3, nil),
	)
	wtChunkWriter(t, conn2, good2, 1)
	select {
	case b := <-srv.ReceiveChan():
		if len(b.Events) != 2 {
			t.Fatalf("conn2 events=%d want 2", len(b.Events))
		}
		b.ACK()
	case <-time.After(5 * time.Second):
		t.Fatal("conn2 batch not delivered")
	}
	if v := wtReadACK(t, conn2, 5*time.Second); v != 2 {
		t.Fatalf("conn2 ACK=%d want 2", v)
	}
}
