// Command split-replay feeds a recorded-style stream of NATS server
// protocol (MSG/HMSG/PING/PONG/+OK) to a real *nats.Conn through a scripted
// connection, once as a single read and then cut into random small reads.
//
// For every run it reports whether the subscriber saw the same messages as
// in the single-read run, how many messages were handed out only after a
// later read even though their whole frame had already arrived, and the
// number of heap allocations per input byte.
//
//	go run ./examples/split-replay
//	go run ./examples/split-replay -seed 7 -runs 30 -max 16
package main

import (
	"bytes"
	"errors"
	"flag"
	"fmt"
	"io"
	"math/rand"
	"net"
	"os"
	"reflect"
	"runtime"
	"strings"
	"sync"
	"time"

	"github.com/nats-io/nats.go"
)

type frame struct {
	raw     []byte
	deliver bool
	subj    string
	reply   string
	hdr     map[string][]string
	data    []byte
}

// ---------------------------------------------------------------------------
// scripted server side

type fakeConn struct {
	in     chan []byte
	ready  chan struct{}
	closed chan struct{}
	once   sync.Once
	mu     sync.Mutex
	reads  int
}

func newFake() *fakeConn {
	return &fakeConn{in: make(chan []byte, 4), ready: make(chan struct{}), closed: make(chan struct{})}
}

const infoLine = "INFO {\"server_id\":\"replay\",\"version\":\"2.10.0\",\"proto\":1,\"headers\":true,\"max_payload\":8388608}\r\n"

func (c *fakeConn) Read(p []byte) (int, error) {
	c.mu.Lock()
	c.reads++
	n := c.reads
	c.mu.Unlock()
	if n == 1 {
		return copy(p, infoLine), nil
	}
	if n > 2 {
		// Every read after the handshake first reports that the previous
		// chunk has been fully handled by the client.
		select {
		case c.ready <- struct{}{}:
		case <-c.closed:
			return 0, io.EOF
		}
	}
	select {
	case b := <-c.in:
		if len(b) > len(p) {
			panic("chunk larger than read buffer")
		}
		return copy(p, b), nil
	case <-c.closed:
		return 0, io.EOF
	}
}

func (c *fakeConn) Write(p []byte) (int, error) {
	c.mu.Lock()
	hs := c.reads <= 1
	c.mu.Unlock()
	if hs && bytes.Contains(p, []byte("PING\r\n")) {
		c.in <- []byte("PONG\r\n")
	}
	return len(p), nil
}

func (c *fakeConn) Close() error                       { c.once.Do(func() { close(c.closed) }); return nil }
func (c *fakeConn) LocalAddr() net.Addr                { return &net.TCPAddr{} }
func (c *fakeConn) RemoteAddr() net.Addr               { return &net.TCPAddr{} }
func (c *fakeConn) SetDeadline(t time.Time) error      { return nil }
func (c *fakeConn) SetReadDeadline(t time.Time) error  { return nil }
func (c *fakeConn) SetWriteDeadline(t time.Time) error { return nil }

type dialer struct{ c *fakeConn }

func (d dialer) Dial(network, address string) (net.Conn, error) { return d.c, nil }

// ---------------------------------------------------------------------------
// stream generation

var hdrKeys = []string{"Trace-Id", "Nats-Msg-Id", "Content-Type", "X-Tenant", "Retry"}

func randBytes(r *rand.Rand, n int) []byte {
	const alpha = "abcdefghijklmnopqrstuvwxyz0123456789 {}\":,\r\nMSG HMSG"
	b := make([]byte, n)
	for i := range b {
		if r.Intn(5) == 0 {
			b[i] = byte(r.Intn(256))
		} else {
			b[i] = alpha[r.Intn(len(alpha))]
		}
	}
	return b
}

func randToken(r *rand.Rand, n int) string {
	const alpha = "abcdefghijklmnopqrstuvwxyz0123456789_-"
	b := make([]byte, n)
	for i := range b {
		b[i] = alpha[r.Intn(len(alpha))]
	}
	return string(b)
}

func randSubject(r *rand.Rand, long bool) string {
	parts := 1 + r.Intn(4)
	if long {
		parts = 8 + r.Intn(24)
	}
	s := make([]string, parts)
	for i := range s {
		s[i] = randToken(r, 1+r.Intn(10))
	}
	return strings.Join(s, ".")
}

func payloadSize(r *rand.Rand, large bool) int {
	switch x := r.Intn(100); {
	case x < 8:
		return 0
	case x < 55:
		return 1 + r.Intn(300)
	case x < 80:
		return 3000 + r.Intn(2200) // around the 4 KiB mark
	default:
		if large {
			return 8000 + r.Intn(30000)
		}
		return 600 + r.Intn(1800)
	}
}

func sep(r *rand.Rand) string {
	switch r.Intn(6) {
	case 0:
		return "\t"
	case 1:
		return "  "
	default:
		return " "
	}
}

func genStream(seed int64, n int, control, large bool) []frame {
	r := rand.New(rand.NewSource(seed))
	var out []frame
	for len(out) < n {
		k := r.Intn(100)
		if control && k < 10 {
			ops := []string{"PONG\r\n", "+OK\r\n", "PING\r\n"}
			out = append(out, frame{raw: []byte(ops[r.Intn(len(ops))])})
			continue
		}
		subj := randSubject(r, r.Intn(6) == 0)
		reply := ""
		if r.Intn(3) == 0 {
			reply = "_INBOX." + randToken(r, 22)
		}
		sid := "1"
		deliver := true
		if r.Intn(15) == 0 {
			sid = "77"
			deliver = false
		}
		data := randBytes(r, payloadSize(r, large))
		var raw bytes.Buffer
		f := frame{deliver: deliver, subj: subj, reply: reply, data: data}
		if r.Intn(4) == 0 {
			h := map[string][]string{}
			var hb bytes.Buffer
			hb.WriteString("NATS/1.0\r\n")
			for j, m := 0, 1+r.Intn(3); j < m; j++ {
				key := hdrKeys[r.Intn(len(hdrKeys))]
				val := randToken(r, 1+r.Intn(40))
				h[key] = append(h[key], val)
				hb.WriteString(key + ": " + val + "\r\n")
			}
			hb.WriteString("\r\n")
			f.hdr = h
			raw.WriteString("HMSG" + sep(r) + subj + sep(r) + sid)
			if reply != "" {
				raw.WriteString(sep(r) + reply)
			}
			fmt.Fprintf(&raw, "%s%d%s%d\r\n", sep(r), hb.Len(), sep(r), hb.Len()+len(data))
			raw.Write(hb.Bytes())
		} else {
			raw.WriteString("MSG" + sep(r) + subj + sep(r) + sid)
			if reply != "" {
				raw.WriteString(sep(r) + reply)
			}
			fmt.Fprintf(&raw, "%s%d\r\n", sep(r), len(data))
		}
		raw.Write(data)
		raw.WriteString("\r\n")
		f.raw = raw.Bytes()
		out = append(out, f)
	}
	return out
}

// ---------------------------------------------------------------------------
// chunking

func joinFrames(fs []frame) ([]byte, []int) {
	var b []byte
	ends := make([]int, len(fs))
	for i, f := range fs {
		b = append(b, f.raw...)
		ends[i] = len(b)
	}
	return b, ends
}

func cutUniform(r *rand.Rand, total, lo, hi int) []int {
	var cuts []int
	for p := 0; p < total; {
		p += lo + r.Intn(hi-lo+1)
		if p > total {
			p = total
		}
		cuts = append(cuts, p)
	}
	return cuts
}

// ---------------------------------------------------------------------------
// one run

type result struct {
	msgs    []*nats.Msg
	late    int
	mallocs uint64
	err     error
}

func runOnce(stream []byte, fs []frame, ends []int, cuts []int, wantAllocs bool) result {
	fc := newFake()
	var asyncErr error
	var mu sync.Mutex
	nc, err := nats.Connect("nats://replay:4222",
		nats.SetCustomDialer(dialer{fc}),
		nats.NoReconnect(),
		nats.PingInterval(time.Hour),
		nats.ErrorHandler(func(_ *nats.Conn, _ *nats.Subscription, e error) { mu.Lock(); asyncErr = e; mu.Unlock() }),
	)
	if err != nil {
		return result{err: fmt.Errorf("connect: %w", err)}
	}
	defer nc.Close()
	nmsg := 0
	for _, f := range fs {
		if f.deliver {
			nmsg++
		}
	}
	ch := make(chan *nats.Msg, nmsg+16)
	if _, err := nc.ChanSubscribe(">", ch); err != nil {
		return result{err: err}
	}
	// One timer for the whole run so that waiting does not allocate.
	tm := time.NewTimer(time.Hour)
	defer tm.Stop()
	wait := func() error {
		tm.Reset(3 * time.Second)
		select {
		case <-fc.ready:
			return nil
		case <-tm.C:
			if e := nc.LastError(); e != nil {
				return fmt.Errorf("client stopped reading: %v", e)
			}
			return errors.New("client stopped reading (timeout)")
		}
	}
	if err := wait(); err != nil {
		return result{err: err}
	}
	// due[k] = number of deliverable frames whose last byte is in reads 0..k
	due := make([]int, len(cuts))
	fi, cnt := 0, 0
	for k, c := range cuts {
		for fi < len(fs) && ends[fi] <= c {
			if fs[fi].deliver {
				cnt++
			}
			fi++
		}
		due[k] = cnt
	}
	var ms0, ms1 runtime.MemStats
	if wantAllocs {
		runtime.GC()
		runtime.ReadMemStats(&ms0)
	}
	res := result{}
	prev := 0
	for k, c := range cuts {
		fc.in <- stream[prev:c]
		prev = c
		if err := wait(); err != nil {
			res.err = fmt.Errorf("after read %d (offset %d): %w", k, c, err)
			return res
		}
		if got := len(ch); got < due[k] {
			res.late += due[k] - got
		}
	}
	if wantAllocs {
		runtime.ReadMemStats(&ms1)
		res.mallocs = ms1.Mallocs - ms0.Mallocs
	}
	close(ch)
	for m := range ch {
		res.msgs = append(res.msgs, m)
	}
	mu.Lock()
	if asyncErr != nil && res.err == nil {
		res.err = fmt.Errorf("async error: %v", asyncErr)
	}
	mu.Unlock()
	return res
}

func compare(fs []frame, msgs []*nats.Msg) error {
	i := 0
	for _, f := range fs {
		if !f.deliver {
			continue
		}
		if i >= len(msgs) {
			return fmt.Errorf("only %d messages delivered", len(msgs))
		}
		m := msgs[i]
		if m.Subject != f.subj || m.Reply != f.reply {
			return fmt.Errorf("msg %d: subject/reply %q/%q, want %q/%q", i, m.Subject, m.Reply, f.subj, f.reply)
		}
		if !bytes.Equal(m.Data, f.data) {
			return fmt.Errorf("msg %d (%q): data differs (len %d, want %d)", i, f.subj, len(m.Data), len(f.data))
		}
		var got map[string][]string
		if m.Header != nil {
			got = map[string][]string(m.Header)
		}
		if len(got) != 0 || len(f.hdr) != 0 {
			if !reflect.DeepEqual(got, f.hdr) {
				return fmt.Errorf("msg %d: header %v, want %v", i, got, f.hdr)
			}
		}
		i++
	}
	if i != len(msgs) {
		return fmt.Errorf("%d extra messages", len(msgs)-i)
	}
	return nil
}

func main() {
	seed := flag.Int64("seed", 1, "stream seed")
	nframes := flag.Int("frames", 200, "frames in the stream")
	runs := flag.Int("runs", 20, "random split runs")
	lo := flag.Int("min", 1, "smallest read")
	hi := flag.Int("max", 16, "largest read")
	flag.Parse()

	fs := genStream(*seed, *nframes, false, true)
	stream, ends := joinFrames(fs)
	fmt.Printf("stream: %d frames, %d bytes\n", len(fs), len(stream))

	// Reference: reads as large as the client's own read buffer.
	var full []int
	for p := 32768; ; p += 32768 {
		if p >= len(stream) {
			full = append(full, len(stream))
			break
		}
		full = append(full, p)
	}
	whole := runOnce(stream, fs, ends, full, true)
	if whole.err != nil {
		fmt.Println("32 KiB reads: error:", whole.err)
		os.Exit(1)
	}
	if err := compare(fs, whole.msgs); err != nil {
		fmt.Println("32 KiB reads: mismatch:", err)
		os.Exit(1)
	}
	fmt.Printf("32 KiB reads     : %d msgs, %d late, allocs/byte %.4f\n", len(whole.msgs), whole.late, float64(whole.mallocs)/float64(len(stream)))

	r := rand.New(rand.NewSource(*seed * 7919))
	bad, lateRuns, lateMsgs := 0, 0, 0
	var allocSum float64
	for i := 0; i < *runs; i++ {
		cuts := cutUniform(r, len(stream), *lo, *hi)
		res := runOnce(stream, fs, ends, cuts, true)
		if res.err != nil {
			bad++
			fmt.Printf("run %2d: error: %v\n", i, res.err)
			continue
		}
		if err := compare(fs, res.msgs); err != nil {
			bad++
			fmt.Printf("run %2d: mismatch: %v\n", i, err)
		}
		if res.late > 0 {
			lateRuns++
			lateMsgs += res.late
		}
		allocSum += float64(res.mallocs) / float64(len(stream))
	}
	fmt.Printf("reads of %d-%d B : %d runs, %d mismatched, %d with late messages (%d late in total), allocs/byte %.4f\n",
		*lo, *hi, *runs, bad, lateRuns, lateMsgs, allocSum/float64(*runs))
	if bad > 0 || lateRuns > 0 {
		os.Exit(1)
	}
}
