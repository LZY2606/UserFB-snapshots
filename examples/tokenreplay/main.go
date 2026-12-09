// Command tokenreplay replays a synthetic LLM token stream (one small
// permessage-deflate message per token, occasionally fragmented, with pings
// between fragments) into a websocket.Conn through an in-memory connection.
//
//	go run ./examples/tokenreplay [-seed N] [-chunk N] [-n N]
//
// It prints the heap allocations made by ReadMessage per message, a
// differential check of ReadMessage/NextReader against the generated messages
// under different network read sizes, and how the reader reacts to frames
// carrying RSV1 where RFC 7692 does not allow it.
package main

import (
	"bufio"
	"bytes"
	"compress/flate"
	"crypto/sha1"
	"encoding/base64"
	"encoding/binary"
	"errors"
	"flag"
	"fmt"
	"math/rand"
	"net"
	"net/http"
	"os"
	"runtime"
	"strings"
	"time"

	"github.com/gorilla/websocket"
)

func fatalf(format string, args ...interface{}) {
	fmt.Fprintf(os.Stderr, format+"\n", args...)
	os.Exit(1)
}

// ---------- scripted connection ----------

type trAddr struct{}

func (trAddr) Network() string { return "tr" }
func (trAddr) String() string  { return "tr" }

type trConn struct {
	data    []byte
	pos     int
	sizes   func() int
	written bytes.Buffer
	onFirst func(c *trConn)
	started bool
}

func (c *trConn) Read(p []byte) (int, error) {
	if !c.started {
		c.started = true
		if c.onFirst != nil {
			c.onFirst(c)
		}
	}
	if c.pos >= len(c.data) {
		return 0, errors.New("tr: eof")
	}
	n := len(p)
	if c.sizes != nil {
		if s := c.sizes(); s > 0 && s < n {
			n = s
		}
	}
	if r := len(c.data) - c.pos; r < n {
		n = r
	}
	copy(p, c.data[c.pos:c.pos+n])
	c.pos += n
	return n, nil
}
func (c *trConn) Write(p []byte) (int, error) {
	if !c.started {
		c.written.Write(p)
	}
	return len(p), nil
}
func (c *trConn) Close() error                     { return nil }
func (c *trConn) LocalAddr() net.Addr              { return trAddr{} }
func (c *trConn) RemoteAddr() net.Addr             { return trAddr{} }
func (c *trConn) SetDeadline(time.Time) error      { return nil }
func (c *trConn) SetReadDeadline(time.Time) error  { return nil }
func (c *trConn) SetWriteDeadline(time.Time) error { return nil }

type trRW struct {
	h    http.Header
	conn net.Conn
}

func (w *trRW) Header() http.Header         { return w.h }
func (w *trRW) Write(p []byte) (int, error) { return len(p), nil }
func (w *trRW) WriteHeader(int)             {}
func (w *trRW) Hijack() (net.Conn, *bufio.ReadWriter, error) {
	return w.conn, bufio.NewReadWriter(bufio.NewReaderSize(w.conn, 4096), bufio.NewWriterSize(w.conn, 4096)), nil
}

func trAccept(key string) string {
	h := sha1.New()
	h.Write([]byte(key + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11"))
	return base64.StdEncoding.EncodeToString(h.Sum(nil))
}

// trOpen returns a websocket.Conn reading `frames` (already framed bytes) in the given role.
func trOpen(server bool, frames []byte, sizes func() int) *websocket.Conn {
	if server {
		c := &trConn{data: frames, sizes: sizes}
		r, _ := http.NewRequest("GET", "http://tr/ws", nil)
		r.Header.Set("Connection", "Upgrade")
		r.Header.Set("Upgrade", "websocket")
		r.Header.Set("Sec-WebSocket-Version", "13")
		r.Header.Set("Sec-WebSocket-Key", "dGhlIHNhbXBsZSBub25jZQ==")
		r.Header.Set("Sec-WebSocket-Extensions", "permessage-deflate; client_no_context_takeover; server_no_context_takeover")
		u := websocket.Upgrader{EnableCompression: true, CheckOrigin: func(*http.Request) bool { return true }}
		ws, err := u.Upgrade(&trRW{h: http.Header{}, conn: c}, r, nil)
		if err != nil {
			fatalf("upgrade: %v", err)
		}
		c.started = true
		return ws
	}
	c := &trConn{sizes: sizes}
	c.onFirst = func(c *trConn) {
		req := c.written.String()
		key := ""
		for _, line := range strings.Split(req, "\r\n") {
			if strings.HasPrefix(strings.ToLower(line), "sec-websocket-key:") {
				key = strings.TrimSpace(line[len("sec-websocket-key:"):])
			}
		}
		resp := "HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Accept: " + trAccept(key) +
			"\r\nSec-WebSocket-Extensions: permessage-deflate; server_no_context_takeover; client_no_context_takeover\r\n\r\n"
		c.data = append([]byte(resp), frames...)
	}
	d := websocket.Dialer{EnableCompression: true, NetDial: func(string, string) (net.Conn, error) { return c, nil }}
	ws, _, err := d.Dial("ws://tr/ws", nil)
	if err != nil {
		fatalf("dial: %v", err)
	}
	return ws
}

// ---------- frame generation ----------

type trMsg struct {
	Type int
	Data []byte
}

func trFrame(buf *bytes.Buffer, rng *rand.Rand, server bool, fin, rsv1 bool, op int, payload []byte) {
	b0 := byte(op)
	if fin {
		b0 |= 0x80
	}
	if rsv1 {
		b0 |= 0x40
	}
	buf.WriteByte(b0)
	m := byte(0)
	if server {
		m = 0x80
	}
	n := len(payload)
	switch {
	case n <= 125:
		buf.WriteByte(m | byte(n))
	case n <= 0xffff:
		buf.WriteByte(m | 126)
		var x [2]byte
		binary.BigEndian.PutUint16(x[:], uint16(n))
		buf.Write(x[:])
	default:
		buf.WriteByte(m | 127)
		var x [8]byte
		binary.BigEndian.PutUint64(x[:], uint64(n))
		buf.Write(x[:])
	}
	if server {
		var key [4]byte
		rng.Read(key[:])
		buf.Write(key[:])
		for i, c := range payload {
			buf.WriteByte(c ^ key[i&3])
		}
	} else {
		buf.Write(payload)
	}
}

func trDeflate(rng *rand.Rand, p []byte) []byte {
	levels := []int{flate.HuffmanOnly, flate.NoCompression, 1, 5, 9}
	lv := levels[rng.Intn(len(levels))]
	var out bytes.Buffer
	fw, _ := flate.NewWriter(&out, lv)
	// several writes + flushes produce several blocks (incl. empty stored blocks)
	rest := p
	for len(rest) > 0 {
		k := 1 + rng.Intn(len(rest))
		fw.Write(rest[:k])
		rest = rest[k:]
		if rng.Intn(3) == 0 {
			fw.Flush()
		}
	}
	fw.Flush()
	b := out.Bytes()
	if !bytes.HasSuffix(b, []byte{0, 0, 0xff, 0xff}) {
		panic("no sync tail")
	}
	return append([]byte(nil), b[:len(b)-4]...)
}

var trWords = []string{"the", " model", " says", ",", " 你好", "世界", " ok", "\n", " tool_call", "{\"a\":", "1}", " 🚀", " é", " ", "data", " stream", " token"}

func trText(rng *rand.Rand, n int) []byte {
	var b bytes.Buffer
	for b.Len() < n {
		b.WriteString(trWords[rng.Intn(len(trWords))])
	}
	return b.Bytes()
}

func trBlob(rng *rand.Rand, n int) []byte {
	p := make([]byte, n)
	rng.Read(p)
	return p
}

// trStream builds a frame stream of msgs; compressed with prob pc, fragmented etc.
func trStream(rng *rand.Rand, server bool, msgs []trMsg, pc float64, maxFrag int, pingP float64) []byte {
	var buf bytes.Buffer
	for _, m := range msgs {
		payload := m.Data
		comp := rng.Float64() < pc
		if comp {
			payload = trDeflate(rng, payload)
		}
		// split payload into fragments
		nf := 1
		if maxFrag > 1 {
			nf = 1 + rng.Intn(maxFrag)
		}
		cuts := []int{0}
		for i := 1; i < nf; i++ {
			cuts = append(cuts, rng.Intn(len(payload)+1))
		}
		cuts = append(cuts, len(payload))
		for i := 1; i < len(cuts); i++ {
			for j := i; j > 1 && cuts[j] < cuts[j-1]; j-- {
				cuts[j], cuts[j-1] = cuts[j-1], cuts[j]
			}
		}
		for i := 0; i+1 < len(cuts); i++ {
			op := 0
			if i == 0 {
				op = m.Type
			}
			fin := i+2 == len(cuts)
			trFrame(&buf, rng, server, fin, comp && i == 0, op, payload[cuts[i]:cuts[i+1]])
			if !fin && rng.Float64() < pingP {
				trFrame(&buf, rng, server, true, false, websocket.PingMessage, trText(rng, rng.Intn(40)))
			}
		}
		if rng.Float64() < pingP/2 {
			trFrame(&buf, rng, server, true, false, websocket.PongMessage, nil)
		}
	}
	return buf.Bytes()
}

func trSizes(rng *rand.Rand, mode int) func() int {
	switch mode {
	case 0:
		return nil
	case 1:
		return func() int { return 1 }
	case 2:
		return func() int { return 1 + rng.Intn(7) }
	case 3:
		return func() int { return 1 + rng.Intn(300) }
	default:
		return func() int { return 1 + rng.Intn(3000) }
	}
}

func trReadAll(ws *websocket.Conn, n int, useNext bool) ([]trMsg, error) {
	var out []trMsg
	for i := 0; i < n; i++ {
		var typ int
		var p []byte
		var err error
		if useNext {
			var r interface{ Read([]byte) (int, error) }
			typ, r, err = ws.NextReader()
			if err == nil {
				var b bytes.Buffer
				small := make([]byte, 1+i%13)
				for {
					k, e := r.Read(small)
					b.Write(small[:k])
					if e != nil {
						if e.Error() != "EOF" {
							err = e
						}
						break
					}
				}
				p = b.Bytes()
			}
		} else {
			typ, p, err = ws.ReadMessage()
		}
		if err != nil {
			return out, fmt.Errorf("message %d: %v", i, err)
		}
		out = append(out, trMsg{typ, append([]byte(nil), p...)})
	}
	return out, nil
}

func trGenMsgs(rng *rand.Rand, n int, big bool) []trMsg {
	var msgs []trMsg
	for i := 0; i < n; i++ {
		switch {
		case big && rng.Intn(6) == 0:
			msgs = append(msgs, trMsg{websocket.BinaryMessage, trBlob(rng, 1000+rng.Intn(60000))})
		case big && rng.Intn(5) == 0:
			msgs = append(msgs, trMsg{websocket.TextMessage, trText(rng, 2000+rng.Intn(40000))})
		default:
			msgs = append(msgs, trMsg{websocket.TextMessage, trText(rng, 1+rng.Intn(160))})
		}
	}
	return msgs
}

func readN(ws *websocket.Conn, n int, useNext bool) ([]trMsg, error) {
	var out []trMsg
	for i := 0; i < n; i++ {
		var typ int
		var p []byte
		var err error
		if useNext {
			var r interface{ Read([]byte) (int, error) }
			typ, r, err = ws.NextReader()
			if err == nil {
				var b bytes.Buffer
				small := make([]byte, 1+i%13)
				for {
					k, e := r.Read(small)
					b.Write(small[:k])
					if e != nil {
						if e.Error() != "EOF" {
							err = e
						}
						break
					}
				}
				p = b.Bytes()
			}
		} else {
			typ, p, err = ws.ReadMessage()
		}
		if err != nil {
			return out, fmt.Errorf("message %d: %v", i, err)
		}
		out = append(out, trMsg{typ, append([]byte(nil), p...)})
	}
	return out, nil
}

func main() {
	seed := flag.Int64("seed", 1, "random seed")
	chunk := flag.Int("chunk", 300, "max bytes returned by one network read (0 = everything)")
	n := flag.Int("n", 3000, "messages in the allocation run")
	flag.Parse()

	for _, server := range []bool{false, true} {
		role := "client"
		if server {
			role = "server"
		}
		rng := rand.New(rand.NewSource(*seed))
		msgs := trGenMsgs(rng, *n, false)
		stream := trStream(rng, server, msgs, 1.0, 3, 0.05)
		mode := 3
		if *chunk == 0 {
			mode = 0
		}
		sizes := trSizes(rng, mode)
		if *chunk > 0 {
			c := *chunk
			sizes = func() int { return 1 + rng.Intn(c) }
		}
		ws := trOpen(server, stream, sizes)
		const warm = 50
		readN(ws, warm, false)
		payload := 0
		for _, m := range msgs[warm:] {
			payload += len(m.Data)
		}
		runtime.GC()
		var a, b runtime.MemStats
		runtime.ReadMemStats(&a)
		for i := warm; i < len(msgs); i++ {
			if _, _, err := ws.ReadMessage(); err != nil {
				fatalf("%s: ReadMessage: %v", role, err)
			}
		}
		runtime.ReadMemStats(&b)
		k := float64(len(msgs) - warm)
		fmt.Printf("%s ReadMessage: %d messages, avg payload %.1f B, %.2f allocs/msg, %.2f bytes allocated per payload byte\n",
			role, len(msgs)-warm, float64(payload)/k, float64(b.Mallocs-a.Mallocs)/k, float64(b.TotalAlloc-a.TotalAlloc)/float64(payload))
	}

	bad := 0
	for s := *seed; s < *seed+6; s++ {
		rng := rand.New(rand.NewSource(s))
		server := s%2 == 0
		msgs := trGenMsgs(rng, 30, true)
		stream := trStream(rng, server, msgs, 0.8, 8, 0.3)
		for mode := 0; mode <= 4; mode++ {
			for _, useNext := range []bool{false, true} {
				got, err := readN(trOpen(server, stream, trSizes(rand.New(rand.NewSource(s)), mode)), len(msgs), useNext)
				ok := err == nil
				for i := 0; ok && i < len(msgs); i++ {
					ok = got[i].Type == msgs[i].Type && bytes.Equal(got[i].Data, msgs[i].Data)
				}
				if !ok {
					bad++
					fmt.Printf("mismatch: seed=%d server=%v readmode=%d next=%v err=%v\n", s, server, mode, useNext, err)
				}
			}
		}
	}
	fmt.Printf("differential: %d mismatching runs\n", bad)

	// A compressed message whose second fragment also carries RSV1.
	rng := rand.New(rand.NewSource(*seed))
	var buf bytes.Buffer
	body := trText(rng, 80)
	cp := trDeflate(rng, body)
	trFrame(&buf, rng, false, false, true, websocket.TextMessage, cp[:len(cp)/3])
	trFrame(&buf, rng, false, true, true, 0, cp[len(cp)/3:])
	_, p, err := trOpen(false, buf.Bytes(), nil).ReadMessage()
	fmt.Printf("RSV1 on continuation frame: err=%v len=%d\n", err, len(p))
	buf.Reset()
	trFrame(&buf, rng, false, true, true, websocket.PingMessage, []byte("hb"))
	trFrame(&buf, rng, false, true, false, websocket.TextMessage, []byte("after"))
	_, p, err = trOpen(false, buf.Bytes(), nil).ReadMessage()
	fmt.Printf("RSV1 on ping frame: err=%v data=%q\n", err, p)
}
