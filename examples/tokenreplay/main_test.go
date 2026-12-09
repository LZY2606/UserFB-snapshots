package main

import (
	"bytes"
	"math/rand"
	"runtime"
	"testing"

	"github.com/gorilla/websocket"
)

// TestTokenReplayDifferential exercises the same randomized matrix as the
// tokenreplay command's differential check: six seeds, both connection roles
// (client and masked server), five network read chunk shapes and both
// ReadMessage and NextReader plus small reads. It includes compressed and
// uncompressed messages, random fragmentation (including empty fragments),
// interleaved ping/pong frames and messages up to tens of kilobytes.
func TestTokenReplayDifferential(t *testing.T) {
	for s := int64(1); s <= 6; s++ {
		rng := rand.New(rand.NewSource(s))
		server := s%2 == 0
		msgs := trGenMsgs(rng, 30, true)
		stream := trStream(rng, server, msgs, 0.8, 8, 0.3)
		for mode := 0; mode <= 4; mode++ {
			for _, useNext := range []bool{false, true} {
				ws := trOpen(server, stream, trSizes(rand.New(rand.NewSource(s)), mode))
				got, err := readN(ws, len(msgs), useNext)
				if err != nil {
					t.Errorf("seed=%d server=%v mode=%d next=%v: %v", s, server, mode, useNext, err)
					continue
				}
				if len(got) != len(msgs) {
					t.Errorf("seed=%d server=%v mode=%d next=%v: got %d messages, want %d",
						s, server, mode, useNext, len(got), len(msgs))
					continue
				}
				for i := range msgs {
					if got[i].Type != msgs[i].Type || !bytes.Equal(got[i].Data, msgs[i].Data) {
						t.Errorf("mismatch seed=%d server=%v mode=%d next=%v message=%d: type got %d want %d, data len got %d want %d",
							s, server, mode, useNext, i, got[i].Type, msgs[i].Type,
							len(got[i].Data), len(msgs[i].Data))
					}
				}
			}
		}
	}
}

// TestTokenReplayRSV1Rejected verifies that RSV1 on a continuation frame or
// on any control frame is a protocol error for both roles, while a normal
// RSV1-marked first fragment of a compressed message is accepted.
func TestTokenReplayRSV1Rejected(t *testing.T) {
	t.Run("continuation", func(t *testing.T) {
		rng := rand.New(rand.NewSource(42))
		body := trText(rng, 80)
		cp := trDeflate(rng, body)
		var buf bytes.Buffer
		trFrame(&buf, rng, false, false, true, websocket.TextMessage, cp[:len(cp)/3])
		trFrame(&buf, rng, false, true, true, 0, cp[len(cp)/3:])
		ws := trOpen(false, buf.Bytes(), nil)
		if _, _, err := ws.ReadMessage(); err == nil {
			t.Fatal("RSV1 on continuation frame: want protocol error, got nil")
		}
	})

	for _, server := range []bool{false, true} {
		role := "client"
		if server {
			role = "server"
		}
		for _, op := range []int{websocket.PingMessage, websocket.PongMessage, websocket.CloseMessage} {
			name := role + "-" + map[int]string{
				websocket.PingMessage:  "ping",
				websocket.PongMessage:  "pong",
				websocket.CloseMessage: "close",
			}[op]
			t.Run(name, func(t *testing.T) {
				rng := rand.New(rand.NewSource(7))
				payload := []byte("ctrl")
				if op == websocket.CloseMessage {
					payload = websocket.FormatCloseMessage(websocket.CloseProtocolError, "rsv")
				}
				var buf bytes.Buffer
				// The violating control frame is followed by a valid data
				// frame; the read must fail on the control frame first.
				trFrame(&buf, rng, server, true, true, op, payload)
				trFrame(&buf, rng, server, true, false, websocket.TextMessage, []byte("after"))
				ws := trOpen(server, buf.Bytes(), nil)
				_, p, err := ws.ReadMessage()
				if err == nil {
					t.Fatalf("RSV1 on %s frame: want protocol error, got message %q", name, p)
				}
			})
		}
	}
}

// TestTokenReplayRSV1PriorMessagesDelivered ensures that messages fully
// received before an RSV1 violation are still returned to the caller.
func TestTokenReplayRSV1PriorMessagesDelivered(t *testing.T) {
	for _, server := range []bool{false, true} {
		role := "client"
		if server {
			role = "server"
		}
		t.Run(role, func(t *testing.T) {
			rng := rand.New(rand.NewSource(11))
			var buf bytes.Buffer

			first := []byte("first plain message")
			trFrame(&buf, rng, server, true, false, websocket.TextMessage, first)

			second := []byte("second compressed message with enough words to matter")
			secondWire := trDeflate(rng, second)
			trFrame(&buf, rng, server, true, true, websocket.TextMessage, secondWire)

			// Violation: RSV1 on a ping frame.
			trFrame(&buf, rng, server, true, true, websocket.PingMessage, []byte("hb"))

			ws := trOpen(server, buf.Bytes(), nil)

			_, p1, err := ws.ReadMessage()
			if err != nil || !bytes.Equal(p1, first) {
				t.Fatalf("first message: p=%q err=%v", p1, err)
			}
			_, p2, err := ws.ReadMessage()
			if err != nil || !bytes.Equal(p2, second) {
				t.Fatalf("second (compressed) message: p=%q err=%v", p2, err)
			}
			if _, _, err := ws.ReadMessage(); err == nil {
				t.Fatal("third read after RSV1 ping: want protocol error, got nil")
			}
		})
	}
}

// TestTokenReplayLegalFragmentedCompressed checks a fully legal fragmented
// compressed message: RSV1 only on the first fragment, an empty middle
// fragment and control frames between fragments. It reads the message both
// with ReadMessage and with NextReader plus tiny reads.
func TestTokenReplayLegalFragmentedCompressed(t *testing.T) {
	body := []byte("合法的分片压缩消息，包含中文、emoji 🚀 与 token stream")
	rng := rand.New(rand.NewSource(5))
	cp := trDeflate(rng, body)

	// Partition the wire-compressed payload into four contiguous chunks.
	off := 0
	c1 := cp[off : off+len(cp)/4]
	off += len(c1)
	c2 := cp[off : off+(len(cp)-off)/3]
	off += len(c2)
	c3 := cp[off : off+(len(cp)-off)/2]
	off += len(c3)
	c4 := cp[off:]
	if got := bytes.Join([][]byte{c1, c2, c3, c4}, nil); !bytes.Equal(got, cp) {
		t.Fatal("test partition does not reconstruct the compressed payload")
	}

	var buf bytes.Buffer
	trFrame(&buf, rng, false, false, true, websocket.TextMessage, c1)
	trFrame(&buf, rng, false, false, false, 0, c2)  // continuation
	trFrame(&buf, rng, false, false, false, 0, nil) // empty continuation
	trFrame(&buf, rng, false, true, false, websocket.PingMessage, []byte("between"))
	trFrame(&buf, rng, false, false, false, 0, c3)
	trFrame(&buf, rng, false, true, false, websocket.PongMessage, nil)
	trFrame(&buf, rng, false, true, false, 0, c4) // final continuation

	// ReadMessage path.
	ws := trOpen(false, buf.Bytes(), nil)
	mt, p, err := ws.ReadMessage()
	if err != nil {
		t.Fatalf("ReadMessage: %v", err)
	}
	if mt != websocket.TextMessage || !bytes.Equal(p, body) {
		t.Fatalf("ReadMessage: type=%d len=%d, want TextMessage and %d bytes", mt, len(p), len(body))
	}

	// NextReader + 3-byte reads path on a fresh connection.
	ws2 := trOpen(false, buf.Bytes(), nil)
	mt2, r, err := ws2.NextReader()
	if err != nil {
		t.Fatalf("NextReader: %v", err)
	}
	if mt2 != websocket.TextMessage {
		t.Fatalf("NextReader type=%d, want TextMessage", mt2)
	}
	var got bytes.Buffer
	small := make([]byte, 3)
	for {
		n, rerr := r.Read(small)
		got.Write(small[:n])
		if rerr != nil {
			if rerr.Error() != "EOF" {
				t.Fatalf("small read: %v", rerr)
			}
			break
		}
	}
	if !bytes.Equal(got.Bytes(), body) {
		t.Fatalf("NextReader small reads: got %q, want %q", got.Bytes(), body)
	}
}

// TestTokenReplayReadMessageAllocations measures the steady-state allocation
// cost of ReadMessage on the token stream described in the task: thousands of
// small permessage-deflate messages, occasionally fragmented with control
// frames between fragments. The first 50 messages warm the pooled decompressor
// and reused reader state; the measurement window follows a GC. Both roles are
// measured and the worse one must stay within the task limits: at most 1.7
// heap allocations per message and at most 2.0 allocated bytes per payload
// byte.
func TestTokenReplayReadMessageAllocations(t *testing.T) {
	if raceDetectorEnabled {
		t.Skip("allocation thresholds are measured without the race detector")
	}
	const n = 3000
	const warm = 50

	for _, server := range []bool{false, true} {
		role := "client"
		if server {
			role = "server"
		}
		rng := rand.New(rand.NewSource(1))
		msgs := trGenMsgs(rng, n, false)
		stream := trStream(rng, server, msgs, 1.0, 3, 0.05)
		chunkRng := rand.New(rand.NewSource(99))
		sizes := func() int { return 1 + chunkRng.Intn(300) }
		ws := trOpen(server, stream, sizes)

		if _, err := readN(ws, warm, false); err != nil {
			t.Fatalf("%s warmup: %v", role, err)
		}

		payloadBytes := 0
		for _, m := range msgs[warm:] {
			payloadBytes += len(m.Data)
		}

		runtime.GC()
		var before, after runtime.MemStats
		runtime.ReadMemStats(&before)
		for i := warm; i < len(msgs); i++ {
			if _, _, err := ws.ReadMessage(); err != nil {
				t.Fatalf("%s ReadMessage %d: %v", role, i, err)
			}
		}
		runtime.ReadMemStats(&after)

		k := float64(len(msgs) - warm)
		allocsPerMsg := float64(after.Mallocs-before.Mallocs) / k
		bytesPerPayload := float64(after.TotalAlloc-before.TotalAlloc) / float64(payloadBytes)
		t.Logf("%s: %.3f allocs/msg, %.3f bytes allocated per payload byte (avg payload %.1f B)",
			role, allocsPerMsg, bytesPerPayload, float64(payloadBytes)/k)

		if allocsPerMsg > 1.7 {
			t.Errorf("%s: %.3f allocs/msg exceeds limit 1.7", role, allocsPerMsg)
		}
		if bytesPerPayload > 2.0 {
			t.Errorf("%s: %.3f bytes/payload exceeds limit 2.0", role, bytesPerPayload)
		}
	}
}
