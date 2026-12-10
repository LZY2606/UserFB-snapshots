package amqp091_test

// Regression coverage for the chunked-delivery read path.
//
// These tests replay deterministic AMQP 0-9-1 traffic through the exported
// Open entry point over a scripted transport that releases wire segments in
// step with the client's writes (the same pacing as the repository's
// _examples/chunked-replay harness) and hands bytes to Read in configurable
// chunk sizes. They pin the requirements from the production incident:
//
//   - every delivered method field, property and Header (including nested
//     tables and byte arrays) is byte-identical to the wire, under every
//     read batching schedule (the original aliasing bug only surfaced when
//     whole frames sat in the bufio read-ahead buffer);
//   - a corrupted frame-end still closes the connection with a frame error,
//     while the already-delivered prefix stays correct;
//   - a 64 KiB..1 MiB body stream fragmented at the negotiated frame max and
//     read in 1000..16384-byte chunks allocates at most 1.5 heap bytes per
//     body byte (the direct-into-delivery assembly path);
//   - a content header lying about a huge body length while only a few
//     frames arrive keeps cumulative heap allocation under 4 MiB.

import (
	"bytes"
	"encoding/binary"
	"errors"
	"fmt"
	"io"
	"math/rand"
	"reflect"
	"runtime"
	"sync"
	"testing"
	"time"

	amqp "github.com/rabbitmq/amqp091-go"
)

const cregFrameMax = 131072

// ---------- wire encoder ----------

type cregEnc struct{ b []byte }

func (e *cregEnc) u8(v byte)    { e.b = append(e.b, v) }
func (e *cregEnc) u16(v uint16) { e.b = binary.BigEndian.AppendUint16(e.b, v) }
func (e *cregEnc) u32(v uint32) { e.b = binary.BigEndian.AppendUint32(e.b, v) }
func (e *cregEnc) u64(v uint64) { e.b = binary.BigEndian.AppendUint64(e.b, v) }
func (e *cregEnc) sstr(s string) {
	e.u8(byte(len(s)))
	e.b = append(e.b, s...)
}
func (e *cregEnc) lstr(b []byte) {
	e.u32(uint32(len(b)))
	e.b = append(e.b, b...)
}

func cregField(e *cregEnc, v any) {
	switch x := v.(type) {
	case string:
		e.u8('S')
		e.lstr([]byte(x))
	case int32:
		e.u8('I')
		e.u32(uint32(x))
	case int64:
		e.u8('l')
		e.u64(uint64(x))
	case bool:
		e.u8('t')
		if x {
			e.u8(1)
		} else {
			e.u8(0)
		}
	case []byte:
		e.u8('x')
		e.u32(uint32(len(x)))
		e.b = append(e.b, x...)
	case amqp.Table:
		e.u8('F')
		e.lstr(cregTable(x))
	case []any:
		e.u8('A')
		var in cregEnc
		for _, it := range x {
			cregField(&in, it)
		}
		e.lstr(in.b)
	default:
		panic(fmt.Sprintf("creg: unsupported field type %T", v))
	}
}

func cregTable(t amqp.Table) []byte {
	var e cregEnc
	keys := make([]string, 0, len(t))
	for k := range t {
		keys = append(keys, k)
	}
	for i := 1; i < len(keys); i++ {
		for j := i; j > 0 && keys[j] < keys[j-1]; j-- {
			keys[j], keys[j-1] = keys[j-1], keys[j]
		}
	}
	for _, k := range keys {
		e.sstr(k)
		cregField(&e, t[k])
	}
	return e.b
}

func cregFrame(dst []byte, typ byte, ch uint16, payload []byte, end byte) []byte {
	dst = append(dst, typ)
	dst = binary.BigEndian.AppendUint16(dst, ch)
	dst = binary.BigEndian.AppendUint32(dst, uint32(len(payload)))
	dst = append(dst, payload...)
	return append(dst, end)
}

func cregMethod(dst []byte, ch uint16, class, method uint16, args func(e *cregEnc)) []byte {
	var e cregEnc
	e.u16(class)
	e.u16(method)
	if args != nil {
		args(&e)
	}
	return cregFrame(dst, 1, ch, e.b, 0xCE)
}

// ---------- message model and stream builder ----------

type cregMsg struct {
	tag         uint64
	redelivered bool
	exchange    string
	routingKey  string
	props       amqp.Publishing
	body        []byte
}

// cregStream is a sequence of wire segments. Segment i is released to the
// transport only after the client has written need[i] method frames, which
// reproduces request/response pacing (channel.open-ok follows channel.open,
// the message stream follows basic.consume).
type cregStream struct {
	segs      [][]byte
	need      []int
	msgs      []cregMsg
	badAt     int // number of complete messages before the corrupted frame
	bodyBytes int
	eof       bool // return EOF after every segment is consumed
}

func cregRandBytes(r *rand.Rand, n int) []byte {
	b := make([]byte, n)
	_, _ = r.Read(b)
	return b
}

func cregRandProps(r *rand.Rand, i int) amqp.Publishing {
	var p amqp.Publishing
	if r.Intn(3) > 0 {
		p.ContentType = []string{"application/json", "text/plain", "application/octet-stream"}[r.Intn(3)]
	}
	if r.Intn(4) == 0 {
		p.ContentEncoding = "gzip"
	}
	if r.Intn(5) > 0 {
		p.Headers = amqp.Table{
			"trace":  fmt.Sprintf("t-%d-%x", i, r.Uint32()),
			"blob":   cregRandBytes(r, 1+r.Intn(48)),
			"n":      int32(r.Intn(1 << 20)),
			"big":    int64(r.Uint64() >> 1),
			"retry":  r.Intn(2) == 0,
			"nested": amqp.Table{"sig": cregRandBytes(r, 8+r.Intn(24)), "k": "v"},
			"list":   []any{"a", cregRandBytes(r, 1+r.Intn(16)), int32(i)},
		}
		if r.Intn(3) == 0 {
			p.Headers["pad"] = string(cregRandBytes(r, r.Intn(1500)))
		}
	}
	p.DeliveryMode = byte(1 + r.Intn(2))
	if r.Intn(2) == 0 {
		p.Priority = byte(1 + r.Intn(9))
	}
	if r.Intn(2) == 0 {
		p.CorrelationId = fmt.Sprintf("corr-%d", r.Intn(1e6))
	}
	if r.Intn(3) == 0 {
		p.ReplyTo = "amq.rabbitmq.reply-to"
	}
	if r.Intn(4) == 0 {
		p.Expiration = "60000"
	}
	p.MessageId = fmt.Sprintf("m-%d", i)
	if r.Intn(2) == 0 {
		p.Timestamp = time.Unix(1700000000+int64(r.Intn(1e7)), 0)
	}
	if r.Intn(3) == 0 {
		p.Type = "evt"
	}
	if r.Intn(4) == 0 {
		p.AppId = "svc"
	}
	return p
}

func cregBodySize(r *rand.Rand, profile string) int {
	if profile == "bulk" {
		return 64<<10 + r.Intn(960<<10)
	}
	switch r.Intn(10) {
	case 0:
		return 0
	case 1, 2, 3:
		return 1 + r.Intn(600)
	case 4, 5:
		return 600 + r.Intn(3400)
	case 6, 7:
		return 4000 + r.Intn(16000)
	case 8:
		return 20000 + r.Intn(120000)
	default:
		return 131000 + r.Intn(200000)
	}
}

func cregWriteProps(e *cregEnc, p amqp.Publishing) {
	var flags uint16
	if p.ContentType != "" {
		flags |= 0x8000
	}
	if p.ContentEncoding != "" {
		flags |= 0x4000
	}
	if len(p.Headers) > 0 {
		flags |= 0x2000
	}
	if p.DeliveryMode != 0 {
		flags |= 0x1000
	}
	if p.Priority != 0 {
		flags |= 0x0800
	}
	if p.CorrelationId != "" {
		flags |= 0x0400
	}
	if p.ReplyTo != "" {
		flags |= 0x0200
	}
	if p.Expiration != "" {
		flags |= 0x0100
	}
	if p.MessageId != "" {
		flags |= 0x0080
	}
	if !p.Timestamp.IsZero() {
		flags |= 0x0040
	}
	if p.Type != "" {
		flags |= 0x0020
	}
	if p.UserId != "" {
		flags |= 0x0010
	}
	if p.AppId != "" {
		flags |= 0x0008
	}
	e.u16(flags)
	if p.ContentType != "" {
		e.sstr(p.ContentType)
	}
	if p.ContentEncoding != "" {
		e.sstr(p.ContentEncoding)
	}
	if len(p.Headers) > 0 {
		e.lstr(cregTable(p.Headers))
	}
	if p.DeliveryMode != 0 {
		e.u8(p.DeliveryMode)
	}
	if p.Priority != 0 {
		e.u8(p.Priority)
	}
	if p.CorrelationId != "" {
		e.sstr(p.CorrelationId)
	}
	if p.ReplyTo != "" {
		e.sstr(p.ReplyTo)
	}
	if p.Expiration != "" {
		e.sstr(p.Expiration)
	}
	if p.MessageId != "" {
		e.sstr(p.MessageId)
	}
	if !p.Timestamp.IsZero() {
		e.u64(uint64(p.Timestamp.Unix()))
	}
	if p.Type != "" {
		e.sstr(p.Type)
	}
	if p.UserId != "" {
		e.sstr(p.UserId)
	}
	if p.AppId != "" {
		e.sstr(p.AppId)
	}
}

func cregBuild(seed int64, nmsg int, profile string, corrupt bool) *cregStream {
	r := rand.New(rand.NewSource(seed))
	s := &cregStream{badAt: -1}

	s.segs = append(s.segs, cregMethod(nil, 0, 10, 10, func(e *cregEnc) {
		e.u8(0)
		e.u8(9)
		e.lstr(nil)
		e.lstr([]byte("PLAIN"))
		e.lstr([]byte("en_US"))
	}))
	s.need = append(s.need, 0)

	s.segs = append(s.segs, cregMethod(nil, 0, 10, 30, func(e *cregEnc) {
		e.u16(2047)
		e.u32(cregFrameMax)
		e.u16(0)
	}))
	s.need = append(s.need, 1)

	s.segs = append(s.segs, cregMethod(nil, 0, 10, 41, func(e *cregEnc) { e.sstr("") }))
	s.need = append(s.need, 3)

	s.segs = append(s.segs, cregMethod(nil, 1, 20, 11, func(e *cregEnc) { e.lstr(nil) }))
	s.need = append(s.need, 4)

	d := cregMethod(nil, 1, 60, 21, func(e *cregEnc) { e.sstr("rp") }) // basic.consume-ok

	type frameRef struct{ start, msg int }
	var refs []frameRef
	for i := 0; i < nmsg; i++ {
		m := cregMsg{
			tag:         uint64(i + 1),
			redelivered: r.Intn(5) == 0,
			exchange:    []string{"", "amq.topic", "orders"}[r.Intn(3)],
			routingKey:  fmt.Sprintf("rk.%d.%x", i, r.Uint32()),
			props:       cregRandProps(r, i),
		}
		m.body = cregRandBytes(r, cregBodySize(r, profile))
		s.msgs = append(s.msgs, m)

		if r.Intn(6) == 0 {
			refs = append(refs, frameRef{len(d), i})
			d = cregFrame(d, 8, 0, nil, 0xCE) // heartbeat between frames
		}
		refs = append(refs, frameRef{len(d), i})
		d = cregMethod(d, 1, 60, 60, func(e *cregEnc) {
			e.sstr("rp")
			e.u64(m.tag)
			if m.redelivered {
				e.u8(1)
			} else {
				e.u8(0)
			}
			e.sstr(m.exchange)
			e.sstr(m.routingKey)
		})

		var he cregEnc
		he.u16(60)
		he.u16(0)
		he.u64(uint64(len(m.body)))
		cregWriteProps(&he, m.props)
		refs = append(refs, frameRef{len(d), i})
		d = cregFrame(d, 2, 1, he.b, 0xCE)

		body := m.body
		for len(body) > 0 {
			var n int
			if profile == "bulk" {
				n = cregFrameMax - 8
			} else {
				switch r.Intn(4) {
				case 0:
					n = 1 + r.Intn(64)
				case 1:
					n = 1 + r.Intn(5000)
				default:
					n = cregFrameMax - 8 - r.Intn(3)*r.Intn(60000)
				}
			}
			if n > len(body) {
				n = len(body)
			}
			refs = append(refs, frameRef{len(d), i})
			d = cregFrame(d, 3, 1, body[:n], 0xCE)
			s.bodyBytes += n
			body = body[n:]
		}
	}

	if corrupt {
		ref := refs[len(refs)/2+r.Intn(len(refs)/2)]
		size := binary.BigEndian.Uint32(d[ref.start+3 : ref.start+7])
		end := ref.start + 7 + int(size)
		d[end] = 0xCD // corrupt the frame-end octet
		s.badAt = ref.msg
		d = d[:end+1+r.Intn(len(d)-end)]
	}
	s.segs = append(s.segs, d)
	s.need = append(s.need, 5)
	return s
}

// cregAppendForged adds one ordinary message (already built by cregBuild with
// nmsg=1) followed by a content header announcing a 17 GiB body of which
// only three 60 KiB frames arrive, then EOF.
func cregAppendForged(s *cregStream, seed int64) {
	r := rand.New(rand.NewSource(seed + 1000))
	d := s.segs[len(s.segs)-1]
	d = cregMethod(d, 1, 60, 60, func(e *cregEnc) {
		e.sstr("rp")
		e.u64(2)
		e.u8(0)
		e.sstr("")
		e.sstr("forged")
	})
	var he cregEnc
	he.u16(60)
	he.u16(0)
	he.u64(1 << 34)
	he.u16(0)
	d = cregFrame(d, 2, 1, he.b, 0xCE)
	for i := 0; i < 3; i++ {
		d = cregFrame(d, 3, 1, cregRandBytes(r, 60000), 0xCE)
	}
	s.segs[len(s.segs)-1] = d
	s.eof = true
}

// ---------- scripted transport with write-gated segments ----------

type cregConn struct {
	mu       sync.Mutex
	cond     *sync.Cond
	s        *cregStream
	all      []byte // every server byte, concatenated up front
	out      []byte // released prefix of all
	pos      int
	seg      int
	wbuf     []byte
	wseen    int
	methods  int
	closed   bool
	nextSize func(avail int) int
}

func cregNewConn(s *cregStream, next func(int) int) *cregConn {
	c := &cregConn{s: s, nextSize: next}
	for _, seg := range s.segs {
		c.all = append(c.all, seg...)
	}
	c.out = c.all[:0]
	c.cond = sync.NewCond(&c.mu)
	return c
}

func (c *cregConn) releaseLocked() {
	for c.seg < len(c.s.segs) {
		if c.seg == 0 {
			// The first segment is connection.start; release it once the
			// client has sent its 8-byte protocol header.
			if len(c.wbuf) < 8 && c.wseen < 8 {
				return
			}
		} else if c.methods < c.s.need[c.seg] {
			return
		}
		c.out = c.all[:len(c.out)+len(c.s.segs[c.seg])]
		c.seg++
	}
}

func (c *cregConn) Read(p []byte) (int, error) {
	c.mu.Lock()
	defer c.mu.Unlock()
	for !c.closed && c.pos >= len(c.out) {
		if c.seg >= len(c.s.segs) && c.s.eof {
			return 0, io.EOF
		}
		c.cond.Wait()
	}
	if c.closed {
		return 0, io.EOF
	}
	n := len(c.out) - c.pos
	if n > len(p) {
		n = len(p)
	}
	if k := c.nextSize(n); k < n {
		n = k
	}
	copy(p, c.out[c.pos:c.pos+n])
	c.pos += n
	return n, nil
}

func (c *cregConn) Write(p []byte) (int, error) {
	c.mu.Lock()
	defer c.mu.Unlock()
	if c.closed {
		return 0, io.ErrClosedPipe
	}
	c.wbuf = append(c.wbuf, p...)
	if c.wseen == 0 && len(c.wbuf) >= 8 {
		c.wbuf = c.wbuf[8:]
		c.wseen = 8
	}
	for c.wseen >= 8 && len(c.wbuf) >= 7 {
		size := int(binary.BigEndian.Uint32(c.wbuf[3:7]))
		if len(c.wbuf) < size+8 {
			break
		}
		if c.wbuf[0] == 1 {
			c.methods++
		}
		c.wbuf = c.wbuf[size+8:]
	}
	c.releaseLocked()
	c.cond.Broadcast()
	return len(p), nil
}

func (c *cregConn) Close() error {
	c.mu.Lock()
	c.closed = true
	c.cond.Broadcast()
	c.mu.Unlock()
	return nil
}

// ---------- schedules ----------

func cregFixedSchedule(k int) func(int) int {
	return func(int) int { return k }
}

func cregRandomSchedule(seed int64, lo, hi int) func(int) int {
	r := rand.New(rand.NewSource(seed))
	return func(int) int { return lo + r.Intn(hi-lo+1) }
}

func cregSchedules() map[string]func(int) int {
	return map[string]func(int) int{
		"whole":    cregFixedSchedule(1 << 30),
		"1":        cregFixedSchedule(1),
		"7":        cregFixedSchedule(7),
		"3000":     cregFixedSchedule(3000),
		"r1-64":    cregRandomSchedule(11, 1, 64),
		"r1-1460":  cregRandomSchedule(12, 1, 1460),
		"r512-20k": cregRandomSchedule(13, 512, 20000),
		"r1-70k":   cregRandomSchedule(14, 1, 70000),
	}
}

// ---------- runner and comparison ----------

type cregRunResult struct {
	got        []amqp.Delivery
	closeErr   *amqp.Error
	allocBytes uint64
	err        error
}

func cregOpenConsume(t *testing.T, s *cregStream, next func(int) int, measure bool) (*amqp.Connection, *amqp.Channel, <-chan amqp.Delivery, *cregConn, chan *amqp.Error, *runtime.MemStats, *runtime.MemStats) {
	t.Helper()
	conn := cregNewConn(s, next)
	c, err := amqp.Open(conn, amqp.Config{
		SASL:      []amqp.Authentication{&amqp.PlainAuth{Username: "guest", Password: "guest"}},
		Heartbeat: 0,
		Locale:    "en_US",
	})
	if err != nil {
		_ = conn.Close()
		t.Fatalf("open: %v", err)
	}
	closes := c.NotifyClose(make(chan *amqp.Error, 1))
	ch, err := c.Channel()
	if err != nil {
		_ = conn.Close()
		_ = c.Close()
		t.Fatalf("channel: %v", err)
	}
	var m0, m1 runtime.MemStats
	if measure {
		runtime.GC()
		runtime.ReadMemStats(&m0)
	}
	dels, err := ch.Consume("q", "rp", true, false, false, false, nil)
	if err != nil {
		_ = conn.Close()
		_ = c.Close()
		t.Fatalf("consume: %v", err)
	}
	return c, ch, dels, conn, closes, &m0, &m1
}

// cregCollectN collects exactly want deliveries (or until the channel
// closes), records allocation delta when measure is set, and optionally waits
// for the connection close notification and drains remaining deliveries.
func cregCollectN(t *testing.T, s *cregStream, next func(int) int, want int, waitClose, measure bool) cregRunResult {
	t.Helper()
	c, _, dels, conn, closes, m0, m1 := cregOpenConsume(t, s, next, measure)
	res := cregRunResult{}
	timeout := time.NewTimer(30 * time.Second)
	defer timeout.Stop()
	for len(res.got) < want {
		select {
		case d, ok := <-dels:
			if !ok {
				goto drained
			}
			res.got = append(res.got, d)
		case <-timeout.C:
			res.err = fmt.Errorf("timed out after %d deliveries", len(res.got))
			_ = conn.Close()
			_ = c.Close()
			return res
		}
	}
drained:
	if measure {
		runtime.ReadMemStats(m1)
		res.allocBytes = m1.TotalAlloc - m0.TotalAlloc
	}
	if waitClose && res.err == nil {
		select {
		case e := <-closes:
			res.closeErr = e
		case <-time.After(10 * time.Second):
			res.err = errors.New("no connection close after corrupt frame")
		}
		for d := range dels {
			res.got = append(res.got, d)
		}
	}
	_ = conn.Close()
	_ = c.Close()
	return res
}

// cregEOFRun runs an EOF-terminated stream, drains deliveries concurrently
// with the close wait (as a real consumer does), waits for the close
// notification and then the drain goroutine to finish.
func cregEOFRun(t *testing.T, s *cregStream, next func(int) int, measure bool) cregRunResult {
	t.Helper()
	c, _, dels, conn, closes, m0, m1 := cregOpenConsume(t, s, next, measure)
	res := cregRunResult{}

	var gotMu sync.Mutex
	drainDone := make(chan struct{})
	go func() {
		defer close(drainDone)
		for d := range dels {
			gotMu.Lock()
			res.got = append(res.got, d)
			gotMu.Unlock()
		}
	}()

	select {
	case e := <-closes:
		res.closeErr = e
	case <-time.After(30 * time.Second):
		res.err = errors.New("no connection close after peer EOF")
	}
	if measure {
		runtime.ReadMemStats(m1)
		res.allocBytes = m1.TotalAlloc - m0.TotalAlloc
	}
	<-drainDone
	_ = conn.Close()
	_ = c.Close()
	return res
}

func cregCompare(t *testing.T, s *cregStream, got []amqp.Delivery, wantN int) string {
	t.Helper()
	if len(got) > wantN {
		return fmt.Sprintf("got %d deliveries, want at most %d", len(got), wantN)
	}
	for i := range got {
		if i >= len(s.msgs) {
			return fmt.Sprintf("unexpected delivery index %d", i)
		}
		g, m := got[i], s.msgs[i]
		p := m.props
		switch {
		case g.ConsumerTag != "rp" || g.DeliveryTag != m.tag || g.Redelivered != m.redelivered ||
			g.Exchange != m.exchange || g.RoutingKey != m.routingKey:
			return fmt.Sprintf("delivery %d: method fields differ", i)
		case g.ContentType != p.ContentType || g.ContentEncoding != p.ContentEncoding ||
			g.DeliveryMode != p.DeliveryMode || g.Priority != p.Priority ||
			g.CorrelationId != p.CorrelationId || g.ReplyTo != p.ReplyTo ||
			g.Expiration != p.Expiration || g.MessageId != p.MessageId ||
			!g.Timestamp.Equal(p.Timestamp) || g.Type != p.Type || g.UserId != p.UserId || g.AppId != p.AppId:
			return fmt.Sprintf("delivery %d: properties differ", i)
		case !reflect.DeepEqual(g.Headers, p.Headers):
			return fmt.Sprintf("delivery %d: headers differ\nwant=%#v\ngot =%#v", i, p.Headers, g.Headers)
		case !bytes.Equal(g.Body, m.body):
			return fmt.Sprintf("delivery %d: body differs (len %d want %d)", i, len(g.Body), len(m.body))
		}
	}
	return ""
}

// ---------- tests ----------

func TestCregChunkedReplayCorrectness(t *testing.T) {
	for _, seed := range []int64{1, 2} {
		s := cregBuild(seed, 24, "mixed", false)
		for name, sched := range cregSchedules() {
			t.Run(fmt.Sprintf("seed%d/%s", seed, name), func(t *testing.T) {
				res := cregCollectN(t, s, sched, len(s.msgs), false, false)
				if res.err != nil {
					t.Fatalf("run: %v", res.err)
				}
				if msg := cregCompare(t, s, res.got, len(s.msgs)); msg != "" {
					t.Fatalf("mismatch: %s", msg)
				}
			})
		}
	}
}

func TestCregBulkAllocationPerBodyByte(t *testing.T) {
	s := cregBuild(3, 12, "bulk", false)
	r := rand.New(rand.NewSource(3))
	sched := func(int) int { return 1000 + r.Intn(15385) }

	res := cregCollectN(t, s, sched, len(s.msgs), false, true)
	if res.err != nil {
		t.Fatalf("run: %v", res.err)
	}
	if msg := cregCompare(t, s, res.got, len(s.msgs)); msg != "" {
		t.Fatalf("mismatch: %s", msg)
	}
	ratio := float64(res.allocBytes) / float64(s.bodyBytes)
	t.Logf("bodyBytes=%d totalAlloc=%d ratio=%.3f bytes/body-byte deliveries=%d",
		s.bodyBytes, res.allocBytes, ratio, len(res.got))
	if ratio > 1.5 {
		t.Fatalf("allocation ratio %.3f > 1.5 bytes per body byte (totalAlloc=%d body=%d)",
			ratio, res.allocBytes, s.bodyBytes)
	}
}

func TestCregForgedHugeBodyLengthAllocationCap(t *testing.T) {
	s := cregBuild(1, 1, "mixed", false)
	cregAppendForged(s, 1)
	// Aggressive batching schedule, matching the fast-network condition.
	res := cregEOFRun(t, s, cregRandomSchedule(21, 512, 20000), true)
	if res.err != nil {
		t.Fatalf("run: %v", res.err)
	}
	if res.closeErr == nil {
		t.Fatal("expected connection close after peer EOF")
	}
	if res.closeErr.Code != amqp.FrameError {
		t.Fatalf("expected frame error code %d, got %d (%v)", amqp.FrameError, res.closeErr.Code, res.closeErr)
	}
	t.Logf("forged stream totalAlloc=%d (cap 4 MiB), deliveries=%d", res.allocBytes, len(res.got))
	if res.allocBytes > 4<<20 {
		t.Fatalf("cumulative heap allocation %d exceeds 4 MiB cap", res.allocBytes)
	}
	// The ordinary message preceding the forged header is checked when the
	// consumer drains it before the EOF-driven shutdown tears the channel
	// down; deliveries still in the library's relay queue may be dropped on
	// abnormal close by the existing shutdown semantics, so its presence is
	// best-effort here. Delivery integrity is covered deterministically by
	// TestCregChunkedReplayCorrectness and the corrupt-prefix test.
	if len(res.got) == 1 {
		want := s.msgs[0]
		g := res.got[0]
		if !bytes.Equal(g.Body, want.body) || !reflect.DeepEqual(g.Headers, want.props.Headers) {
			t.Fatal("pre-forged delivery content differs from the wire")
		}
	}
}

func TestCregCorruptFrameEndClosesAndKeepsPrefix(t *testing.T) {
	for _, name := range []string{"whole", "r1-64", "r512-20k"} {
		t.Run(name, func(t *testing.T) {
			s := cregBuild(7, 24, "mixed", true)
			sched := cregSchedules()[name]
			res := cregCollectN(t, s, sched, s.badAt, true, false)
			if res.err != nil {
				t.Fatalf("run: %v", res.err)
			}
			if res.closeErr == nil {
				t.Fatal("expected a close error after the corrupted frame-end")
			}
			if res.closeErr.Code != amqp.FrameError {
				t.Fatalf("expected frame error code %d, got code %d (%v)",
					amqp.FrameError, res.closeErr.Code, res.closeErr)
			}
			if len(res.got) > s.badAt {
				t.Fatalf("got %d deliveries before/around corruption, badAt=%d", len(res.got), s.badAt)
			}
			if msg := cregCompare(t, s, res.got, s.badAt); msg != "" {
				t.Fatalf("correct prefix mismatch: %s", msg)
			}
			t.Logf("corrupt at message %d: %d prefix deliveries verified, close=%v",
				s.badAt, len(res.got), res.closeErr)
		})
	}
}
