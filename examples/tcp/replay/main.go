// Command replay feeds a recorded-style CoAP over TCP byte stream into a
// client connection, once as it was written and then cut into small reads the
// way a slow or fragmented link delivers it, and compares what the connection
// hands to the application.
package main

import (
	"bytes"
	"context"
	"crypto/sha256"
	"flag"
	"fmt"
	"io"
	"math/rand"
	"net"
	"os"
	"runtime"
	"time"

	"github.com/plgd-dev/go-coap/v3/message"
	"github.com/plgd-dev/go-coap/v3/message/codes"
	"github.com/plgd-dev/go-coap/v3/message/pool"
	coapNet "github.com/plgd-dev/go-coap/v3/net"
	"github.com/plgd-dev/go-coap/v3/tcp/client"
	"github.com/plgd-dev/go-coap/v3/tcp/coder"
)

type chunkedConn struct {
	data  []byte
	off   int
	next  func() int
	left  int
	total int
}

func (c *chunkedConn) Read(p []byte) (int, error) {
	if c.off >= len(c.data) {
		return 0, io.EOF
	}
	if c.left == 0 {
		c.left = c.next()
	}
	n := min(c.left, len(p), len(c.data)-c.off)
	copy(p, c.data[c.off:c.off+n])
	c.off += n
	c.left -= n
	c.total += n
	return n, nil
}
func (c *chunkedConn) Write(p []byte) (int, error)      { return len(p), nil }
func (c *chunkedConn) Close() error                     { return nil }
func (c *chunkedConn) LocalAddr() net.Addr              { return &net.TCPAddr{} }
func (c *chunkedConn) RemoteAddr() net.Addr             { return &net.TCPAddr{} }
func (c *chunkedConn) SetDeadline(time.Time) error      { return nil }
func (c *chunkedConn) SetReadDeadline(time.Time) error  { return nil }
func (c *chunkedConn) SetWriteDeadline(time.Time) error { return nil }

func describe(m *pool.Message) string {
	h := sha256.New()
	for _, o := range m.Options() {
		fmt.Fprintf(h, "%d=%x;", o.ID, o.Value)
	}
	if b := m.Body(); b != nil {
		_, _ = b.Seek(0, io.SeekStart)
		_, _ = io.Copy(h, b)
	}
	return fmt.Sprintf("%v token=%x %x", m.Code(), []byte(m.Token()), h.Sum(nil)[:6])
}

func pick[T any](rng *rand.Rand, v ...T) T { return v[rng.Intn(len(v))] }

func randomBytes(rng *rand.Rand, n int) []byte {
	b := make([]byte, n)
	rng.Read(b)
	return b
}

// buildStream produces traffic shaped like what our gateways receive: mostly
// small notifications, some firmware/telemetry chunks, a few large bodies and
// occasional requests with long Uri-Path chains.
func buildStream(seed int64, frames int) ([]byte, []string) {
	rng := rand.New(rand.NewSource(seed))
	var stream bytes.Buffer
	var want []string
	for i := 0; i < frames; i++ {
		var size int
		switch r := rng.Float64(); {
		case r < 0.55:
			size = pick(rng, 0, 0, 3, 11, 40, 200)
		case r < 0.88:
			size = pick(rng, 300, 700, 1200, 1500, 4000)
		case r < 0.96:
			size = pick(rng, 9000, 20000)
		default:
			size = pick(rng, 65810, 70000)
		}
		m := pool.NewMessage(context.Background())
		m.SetCode(pick(rng, codes.Created, codes.Changed, codes.Content, codes.Content, codes.NotFound, codes.InternalServerError))
		m.SetToken(randomBytes(rng, rng.Intn(9)))
		if rng.Float64() < 0.4 {
			m.AddOptionBytes(message.Observe, randomBytes(rng, rng.Intn(4)))
		}
		segments := rng.Intn(5)
		if rng.Float64() < 0.15 {
			segments = 12 + rng.Intn(23)
		}
		for j := 0; j < segments; j++ {
			m.AddOptionString(message.URIPath, fmt.Sprintf("s%d", rng.Intn(100000)))
		}
		if rng.Float64() < 0.5 {
			m.SetContentFormat(message.MediaType(rng.Intn(120)))
		}
		if rng.Float64() < 0.3 {
			m.AddOptionBytes(message.Size2, randomBytes(rng, 3))
		}
		if rng.Float64() < 0.3 {
			m.AddOptionBytes(message.Size1, randomBytes(rng, 3))
		}
		if rng.Float64() < 0.3 {
			m.AddOptionBytes(message.NoResponse, nil)
		}
		if rng.Float64() < 0.25 {
			m.AddOptionBytes(message.OptionID(2050+2*rng.Intn(400)), randomBytes(rng, pick(rng, 1, 14, 40, 300)))
		}
		if rng.Float64() < 0.15 {
			m.AddOptionBytes(message.OptionID(65000), randomBytes(rng, 1+rng.Intn(12)))
		}
		if size > 0 {
			m.SetBody(bytes.NewReader(randomBytes(rng, size)))
		}
		raw, err := m.MarshalWithEncoder(coder.DefaultCoder)
		if err != nil {
			panic(err)
		}
		dec := pool.NewMessage(context.Background())
		if _, err := dec.UnmarshalWithDecoder(coder.DefaultCoder, raw); err != nil {
			panic(err)
		}
		want = append(want, describe(dec))
		stream.Write(raw)
	}
	return stream.Bytes(), want
}

func replay(data []byte, next func() int, record bool) (got []string, mallocs uint64, served int, err error) {
	cc := &chunkedConn{data: data, next: next}
	cfg := client.DefaultConfig
	cfg.Ctx = context.Background()
	cfg.MaxMessageSize = 1 << 20
	cfg.DisableTCPSignalMessageCSM = true
	cfg.Errors = func(error) {}
	conn := client.NewConnWithOpts(coapNet.NewConn(cc), &cfg, client.WithRequestMonitor(func(_ *client.Conn, m *pool.Message) (bool, error) {
		if record {
			got = append(got, describe(m))
		}
		return true, nil
	}))
	var a, b runtime.MemStats
	runtime.GC()
	runtime.ReadMemStats(&a)
	err = conn.Run()
	runtime.ReadMemStats(&b)
	return got, b.Mallocs - a.Mallocs, cc.total, err
}

func main() {
	seed := flag.Int64("seed", 1, "stream seed")
	frames := flag.Int("frames", 210, "frames in the stream")
	flag.Parse()
	data, want := buildStream(*seed, *frames)
	fmt.Printf("stream: %d frames, %d bytes\n", len(want), len(data))
	rng := rand.New(rand.NewSource(*seed + 100))
	cases := []struct {
		name string
		next func() int
	}{
		{"as written", func() int { return 1 << 30 }},
		{"1-byte reads", func() int { return 1 }},
		{"random 1-64 byte reads", func() int { return 1 + rng.Intn(64) }},
	}
	for _, c := range cases {
		got, _, served, err := replay(data, c.next, true)
		bad := -1
		for i := range want {
			if i >= len(got) || got[i] != want[i] {
				bad = i
				break
			}
		}
		status := "identical"
		if bad >= 0 {
			status = fmt.Sprintf("DIFFERENT from frame %d", bad)
		}
		fmt.Printf("%-24s delivered %3d/%d frames, consumed %7d bytes, %s; connection ended with: %v\n", c.name, len(got), len(want), served, status, err)
	}
	var big []byte
	for i := 0; i < 3; i++ {
		big = append(big, data...)
	}
	rng = rand.New(rand.NewSource(*seed + 200))
	_, mallocs, served, _ := replay(big, func() int { return 1 + rng.Intn(64) }, false)
	if served > 0 {
		fmt.Printf("receive path heap allocations: %.3f per KiB of input (%d allocs over %d bytes)\n", float64(mallocs)/(float64(served)/1024), mallocs, served)
	}
	os.Exit(0)
}
