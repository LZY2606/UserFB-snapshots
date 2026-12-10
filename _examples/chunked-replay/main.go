// Command chunked-replay feeds recorded broker traffic to the client through a
// transport that hands it over in differently sized reads, and reports what a
// consumer ends up with.
package main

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
	"time"

	amqp "github.com/rabbitmq/amqp091-go"
)

// ---------- wire encoder ----------

type rpEnc struct{ b []byte }

func (e *rpEnc) u8(v byte)    { e.b = append(e.b, v) }
func (e *rpEnc) u16(v uint16) { e.b = binary.BigEndian.AppendUint16(e.b, v) }
func (e *rpEnc) u32(v uint32) { e.b = binary.BigEndian.AppendUint32(e.b, v) }
func (e *rpEnc) u64(v uint64) { e.b = binary.BigEndian.AppendUint64(e.b, v) }
func (e *rpEnc) sstr(s string) {
	e.u8(byte(len(s)))
	e.b = append(e.b, s...)
}
func (e *rpEnc) lstr(s []byte) {
	e.u32(uint32(len(s)))
	e.b = append(e.b, s...)
}

func rpField(e *rpEnc, v any) {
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
		e.lstr(rpTable(x))
	case []any:
		e.u8('A')
		var in rpEnc
		for _, it := range x {
			rpField(&in, it)
		}
		e.lstr(in.b)
	default:
		panic(fmt.Sprintf("rp: unsupported %T", v))
	}
}

// keys are emitted in a deterministic order recorded alongside the table
func rpTable(t amqp.Table) []byte {
	var e rpEnc
	keys := make([]string, 0, len(t))
	for k := range t {
		keys = append(keys, k)
	}
	rpSort(keys)
	for _, k := range keys {
		e.sstr(k)
		rpField(&e, t[k])
	}
	return e.b
}

func rpSort(s []string) {
	for i := 1; i < len(s); i++ {
		for j := i; j > 0 && s[j] < s[j-1]; j-- {
			s[j], s[j-1] = s[j-1], s[j]
		}
	}
}

func rpFrame(dst []byte, typ byte, ch uint16, payload []byte, end byte) []byte {
	dst = append(dst, typ)
	dst = binary.BigEndian.AppendUint16(dst, ch)
	dst = binary.BigEndian.AppendUint32(dst, uint32(len(payload)))
	dst = append(dst, payload...)
	return append(dst, end)
}

func rpMethod(dst []byte, ch uint16, class, method uint16, args func(e *rpEnc)) []byte {
	var e rpEnc
	e.u16(class)
	e.u16(method)
	if args != nil {
		args(&e)
	}
	return rpFrame(dst, 1, ch, e.b, 0xCE)
}

// ---------- message model ----------

type rpMsg struct {
	Tag         uint64
	Redelivered bool
	Exchange    string
	RoutingKey  string
	Props       amqp.Publishing
	Body        []byte
}

func rpProps(e *rpEnc, p amqp.Publishing) {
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
		e.lstr(rpTable(p.Headers))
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

const rpFrameMax = 131072

type rpStream struct {
	segs   [][]byte // released after the client has written need[i] method frames
	need   []int
	msgs   []rpMsg
	badAt  int // number of complete messages before a corrupted frame, -1 if none
	wire4  int // bytes in the delivery segment
	eof    bool
	bodies int // body bytes in the delivery segment
}

func rpRandBytes(r *rand.Rand, n int) []byte {
	b := make([]byte, n)
	r.Read(b)
	return b
}

func rpRandProps(r *rand.Rand, i int) amqp.Publishing {
	var p amqp.Publishing
	if r.Intn(3) > 0 {
		p.ContentType = []string{"application/json", "text/plain", "application/octet-stream"}[r.Intn(3)]
	}
	if r.Intn(4) == 0 {
		p.ContentEncoding = "gzip"
	}
	if r.Intn(5) > 0 {
		h := amqp.Table{
			"trace":  fmt.Sprintf("t-%d-%x", i, r.Uint32()),
			"blob":   rpRandBytes(r, 1+r.Intn(48)),
			"n":      int32(r.Intn(1 << 20)),
			"big":    int64(r.Uint64() >> 1),
			"retry":  r.Intn(2) == 0,
			"nested": amqp.Table{"sig": rpRandBytes(r, 8+r.Intn(24)), "k": "v"},
			"list":   []any{"a", rpRandBytes(r, 1+r.Intn(16)), int32(i)},
		}
		if r.Intn(3) == 0 {
			h["pad"] = string(rpRandBytes(r, r.Intn(1500)))
		}
		p.Headers = h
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

// bodySizes returns a body size for message i in the given profile
func rpBodySize(r *rand.Rand, profile string) int {
	switch profile {
	case "bulk":
		// one to eight full-size body frames, the way a broker sends them
		return 64<<10 + r.Intn(960<<10)
	default:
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
}

func rpBuild(seed int64, nmsg int, profile string, corrupt bool) *rpStream {
	r := rand.New(rand.NewSource(seed))
	s := &rpStream{badAt: -1}
	var seg []byte
	seg = rpMethod(nil, 0, 10, 10, func(e *rpEnc) {
		e.u8(0)
		e.u8(9)
		e.lstr(nil)
		e.lstr([]byte("PLAIN"))
		e.lstr([]byte("en_US"))
	})
	s.segs = append(s.segs, seg)
	s.need = append(s.need, 0)
	s.segs = append(s.segs, rpMethod(nil, 0, 10, 30, func(e *rpEnc) {
		e.u16(2047)
		e.u32(rpFrameMax)
		e.u16(0)
	}))
	s.need = append(s.need, 1)
	s.segs = append(s.segs, rpMethod(nil, 0, 10, 41, func(e *rpEnc) { e.sstr("") }))
	s.need = append(s.need, 3)
	s.segs = append(s.segs, rpMethod(nil, 1, 20, 11, func(e *rpEnc) { e.lstr(nil) }))
	s.need = append(s.need, 4)

	d := rpMethod(nil, 1, 60, 21, func(e *rpEnc) { e.sstr("rp") })
	type frameRef struct{ start, msg int }
	var refs []frameRef
	for i := 0; i < nmsg; i++ {
		m := rpMsg{
			Tag:         uint64(i + 1),
			Redelivered: r.Intn(5) == 0,
			Exchange:    []string{"", "amq.topic", "orders"}[r.Intn(3)],
			RoutingKey:  fmt.Sprintf("rk.%d.%x", i, r.Uint32()),
			Props:       rpRandProps(r, i),
		}
		m.Body = rpRandBytes(r, rpBodySize(r, profile))
		s.msgs = append(s.msgs, m)
		if r.Intn(6) == 0 {
			refs = append(refs, frameRef{len(d), i})
			d = rpFrame(d, 8, 0, nil, 0xCE) // heartbeat between frames
		}
		refs = append(refs, frameRef{len(d), i})
		d = rpMethod(d, 1, 60, 60, func(e *rpEnc) {
			e.sstr("rp")
			e.u64(m.Tag)
			if m.Redelivered {
				e.u8(1)
			} else {
				e.u8(0)
			}
			e.sstr(m.Exchange)
			e.sstr(m.RoutingKey)
		})
		var he rpEnc
		he.u16(60)
		he.u16(0)
		he.u64(uint64(len(m.Body)))
		rpProps(&he, m.Props)
		refs = append(refs, frameRef{len(d), i})
		d = rpFrame(d, 2, 1, he.b, 0xCE)
		body := m.Body
		for len(body) > 0 {
			var n int
			if profile == "bulk" {
				n = rpFrameMax - 8
			} else {
				switch r.Intn(4) {
				case 0:
					n = 1 + r.Intn(64)
				case 1:
					n = 1 + r.Intn(5000)
				default:
					n = rpFrameMax - 8 - r.Intn(3)*r.Intn(60000)
				}
			}
			if n > len(body) {
				n = len(body)
			}
			refs = append(refs, frameRef{len(d), i})
			d = rpFrame(d, 3, 1, body[:n], 0xCE)
			s.bodies += n
			body = body[n:]
		}
	}
	if corrupt {
		// corrupt the frame-end octet of a frame somewhere in the back half
		ref := refs[len(refs)/2+r.Intn(len(refs)/2)]
		// locate end of that frame
		size := binary.BigEndian.Uint32(d[ref.start+3 : ref.start+7])
		end := ref.start + 7 + int(size)
		d[end] = 0xCD
		s.badAt = ref.msg
		d = d[:end+1+r.Intn(len(d)-end)]
	}
	s.segs = append(s.segs, d)
	s.need = append(s.need, 5)
	s.wire4 = len(d)
	return s
}

// rpForged: one ordinary message, then a content header announcing a huge
// body of which only a little ever arrives before the peer goes away.
func rpForged(seed int64) *rpStream {
	s := rpBuild(seed, 1, "mixed", false)
	r := rand.New(rand.NewSource(seed))
	d := s.segs[len(s.segs)-1]
	d = rpMethod(d, 1, 60, 60, func(e *rpEnc) {
		e.sstr("rp")
		e.u64(2)
		e.u8(0)
		e.sstr("")
		e.sstr("forged")
	})
	var he rpEnc
	he.u16(60)
	he.u16(0)
	he.u64(1 << 34)
	he.u16(0)
	d = rpFrame(d, 2, 1, he.b, 0xCE)
	for i := 0; i < 3; i++ {
		d = rpFrame(d, 3, 1, rpRandBytes(r, 60000), 0xCE)
	}
	s.segs[len(s.segs)-1] = d
	s.eof = true
	return s
}

// ---------- scripted transport ----------

type rpConn struct {
	mu       sync.Mutex
	cond     *sync.Cond
	s        *rpStream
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

func rpNewConn(s *rpStream, next func(int) int) *rpConn {
	c := &rpConn{s: s, nextSize: next}
	for _, seg := range s.segs {
		c.all = append(c.all, seg...)
	}
	c.out = c.all[:0]
	c.cond = sync.NewCond(&c.mu)
	return c
}

func (c *rpConn) releaseLocked() {
	for c.seg < len(c.s.segs) {
		if c.seg == 0 {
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

func (c *rpConn) Read(p []byte) (int, error) {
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

func (c *rpConn) Write(p []byte) (int, error) {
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

func (c *rpConn) Close() error {
	c.mu.Lock()
	c.closed = true
	c.cond.Broadcast()
	c.mu.Unlock()
	return nil
}

// ---------- run one stream under one split schedule ----------

type rpResult struct {
	got        []amqp.Delivery
	closeErr   *amqp.Error
	allocBytes uint64
	mallocs    uint64
	err        error
}

func rpRun(s *rpStream, next func(int) int, measure bool) rpResult {
	var res rpResult
	conn := rpNewConn(s, next)
	c, err := amqp.Open(conn, amqp.Config{
		SASL:      []amqp.Authentication{&amqp.PlainAuth{Username: "guest", Password: "guest"}},
		Heartbeat: 0,
		Locale:    "en_US",
	})
	if err != nil {
		res.err = fmt.Errorf("open: %w", err)
		return res
	}
	closes := c.NotifyClose(make(chan *amqp.Error, 1))
	ch, err := c.Channel()
	if err != nil {
		res.err = fmt.Errorf("channel: %w", err)
		conn.Close()
		return res
	}
	got := make([]amqp.Delivery, 0, len(s.msgs))
	var m0, m1 runtime.MemStats
	if measure {
		runtime.GC()
		runtime.ReadMemStats(&m0)
	}
	dels, err := ch.Consume("q", "rp", true, false, false, false, nil)
	if err != nil {
		res.err = fmt.Errorf("consume: %w", err)
		conn.Close()
		return res
	}
	want := len(s.msgs)
	if s.badAt >= 0 {
		want = s.badAt
	}
	timeout := time.After(40 * time.Second)
	if s.eof {
		// wait for the peer to go away, then account for everything
		select {
		case e := <-closes:
			res.closeErr = e
		case <-timeout:
			res.err = errors.New("no connection close after peer EOF")
		}
		if measure {
			runtime.ReadMemStats(&m1)
			res.allocBytes = m1.TotalAlloc - m0.TotalAlloc
			res.mallocs = m1.Mallocs - m0.Mallocs
		}
		for d := range dels {
			got = append(got, d)
		}
		res.got = got
		conn.Close()
		c.Close()
		return res
	}
loop:
	for len(got) < want {
		select {
		case d, ok := <-dels:
			if !ok {
				break loop
			}
			got = append(got, d)
		case <-timeout:
			res.err = errors.New("timeout waiting for deliveries")
			break loop
		}
	}
	if measure {
		runtime.ReadMemStats(&m1)
		res.allocBytes = m1.TotalAlloc - m0.TotalAlloc
		res.mallocs = m1.Mallocs - m0.Mallocs
	}
	if s.badAt >= 0 && res.err == nil {
		select {
		case e := <-closes:
			res.closeErr = e
		case <-time.After(10 * time.Second):
			res.err = errors.New("no connection close after corrupt frame")
		}
		// anything else that still arrives counts as an extra delivery
		for d := range dels {
			got = append(got, d)
		}
	}
	res.got = got
	conn.Close()
	c.Close()
	return res
}

func rpCompare(s *rpStream, got []amqp.Delivery) string {
	want := len(s.msgs)
	if s.badAt >= 0 {
		want = s.badAt
	}
	// After a corrupt frame the connection is torn down; deliveries still queued
	// inside the client may be dropped, so only a correct prefix is required.
	if len(got) > want || (s.badAt < 0 && len(got) != want) {
		return fmt.Sprintf("got %d deliveries, want %d", len(got), want)
	}
	for i := range got {
		g, m := got[i], s.msgs[i]
		p := m.Props
		switch {
		case g.ConsumerTag != "rp" || g.DeliveryTag != m.Tag || g.Redelivered != m.Redelivered ||
			g.Exchange != m.Exchange || g.RoutingKey != m.RoutingKey:
			return fmt.Sprintf("delivery %d: method fields differ", i)
		case g.ContentType != p.ContentType || g.ContentEncoding != p.ContentEncoding ||
			g.DeliveryMode != p.DeliveryMode || g.Priority != p.Priority ||
			g.CorrelationId != p.CorrelationId || g.ReplyTo != p.ReplyTo ||
			g.Expiration != p.Expiration || g.MessageId != p.MessageId ||
			!g.Timestamp.Equal(p.Timestamp) || g.Type != p.Type || g.UserId != p.UserId || g.AppId != p.AppId:
			return fmt.Sprintf("delivery %d: properties differ", i)
		case !rpTableEq(g.Headers, p.Headers):
			return fmt.Sprintf("delivery %d: headers differ", i)
		case !bytes.Equal(g.Body, m.Body):
			return fmt.Sprintf("delivery %d: body differs (len %d want %d)", i, len(g.Body), len(m.Body))
		}
	}
	return ""
}

func rpTableEq(a, b amqp.Table) bool {
	if len(a) == 0 && len(b) == 0 {
		return true
	}
	return reflect.DeepEqual(a, b)
}

type replaySched struct {
	name string
	mk   func() func(int) int
}

func replayScheds() []replaySched {
	fixed := func(k int) func() func(int) int {
		return func() func(int) int { return func(int) int { return k } }
	}
	rnd := func(seed int64, lo, hi int) func() func(int) int {
		return func() func(int) int {
			r := rand.New(rand.NewSource(seed))
			return func(int) int { return lo + r.Intn(hi-lo+1) }
		}
	}
	return []replaySched{
		{"whole", fixed(1 << 30)},
		{"1", fixed(1)},
		{"7", fixed(7)},
		{"3000", fixed(3000)},
		{"r1-64", rnd(11, 1, 64)},
		{"r1-1460", rnd(12, 1, 1460)},
		{"r512-20000", rnd(13, 512, 20000)},
		{"r1-70000", rnd(14, 1, 70000)},
	}
}

func main() {
	fmt.Println("== delivered messages vs. what the broker sent")
	for _, seed := range []int64{1, 2} {
		s := rpBuild(seed, 24, "mixed", false)
		for _, sc := range replayScheds() {
			res := rpRun(s, sc.mk(), false)
			status := "ok"
			if res.err != nil {
				status = res.err.Error()
			} else if msg := rpCompare(s, res.got); msg != "" {
				status = "MISMATCH " + msg
			}
			fmt.Printf("stream %d  read sizes %-11s  %d/%d delivered  %s\n", seed, sc.name, len(res.got), len(s.msgs), status)
		}
	}

	fmt.Println("== large messages (1-8 body frames of frame_max), reads of 1000-16384 bytes")
	s := rpBuild(3, 12, "bulk", false)
	r := rand.New(rand.NewSource(3))
	res := rpRun(s, func(int) int { return 1000 + r.Intn(15385) }, true)
	status := "ok"
	if res.err != nil {
		status = res.err.Error()
	} else if msg := rpCompare(s, res.got); msg != "" {
		status = "MISMATCH " + msg
	}
	fmt.Printf("body bytes %d  heap allocated %d  (%.2f bytes per body byte)  allocations %d  %s\n",
		s.bodies, res.allocBytes, float64(res.allocBytes)/float64(s.bodies), res.mallocs, status)
}
