package nats

import (
	"bytes"
	"fmt"
	"strings"
	"testing"
)

// newParserTestConn builds a Conn whose parser delivers messages straight
// into a channel subscription, bypassing the network.
func newParserTestConn() (*Conn, chan *Msg) {
	nc := &Conn{ps: &parseState{}}
	nc.newReaderWriter()
	nc.bw.switchToPending()
	nc.ach = &asyncCallbacksHandler{}
	if nc.pongs == nil {
		nc.pongs = make([]chan struct{}, 0, 1)
	}
	ch := make(chan *Msg, 256)
	sub := &Subscription{typ: ChanSubscription, mch: ch, conn: nc}
	nc.subs = map[int64]*Subscription{1: sub}
	return nc, ch
}

func frameFor(subj, reply string, hdr map[string]string, data []byte) ([]byte, []byte) {
	if len(hdr) > 0 {
		var hb bytes.Buffer
		hb.WriteString("NATS/1.0\r\n")
		for k, v := range hdr {
			fmt.Fprintf(&hb, "%s: %s\r\n", k, v)
		}
		hb.WriteString("\r\n")
		args := "HMSG " + subj + " 1"
		if reply != "" {
			args += " " + reply
		}
		args += fmt.Sprintf(" %d %d\r\n", hb.Len(), hb.Len()+len(data))
		raw := append([]byte(args), hb.Bytes()...)
		raw = append(raw, data...)
		raw = append(raw, '\r', '\n')
		return raw, []byte(args)
	}
	args := "MSG " + subj + " 1"
	if reply != "" {
		args += " " + reply
	}
	args += fmt.Sprintf(" %d\r\n", len(data))
	raw := append([]byte(args), data...)
	raw = append(raw, '\r', '\n')
	return raw, []byte(args)
}

// TestParserSplitDeliversFrameAtItsLastByte ensures that a message is handed
// to the subscriber during the parse call that completes its frame (including
// the trailing CRLF), and not one read later. The first read ends inside the
// payload so the parser takes its split-frame path.
func TestParserSplitDeliversFrameAtItsLastByte(t *testing.T) {
	for _, size := range []int{3, 5, 100, 4096, 20000} {
		data := bytes.Repeat([]byte("x"), size)
		raw, _ := frameFor("foo", "", nil, data)
		nc, ch := newParserTestConn()

		// First read stops half way through the payload.
		first := len(raw) - 2 - size/2
		if err := nc.parse(raw[:first]); err != nil {
			t.Fatalf("size %d: parse error: %v", size, err)
		}
		if len(ch) != 0 {
			t.Fatalf("size %d: message delivered before its frame was complete", size)
		}
		if nc.ps.msgBuf == nil {
			t.Fatalf("size %d: expected split-frame buffer", size)
		}
		// Second read ends exactly on the frame's final byte.
		if err := nc.parse(raw[first:]); err != nil {
			t.Fatalf("size %d: parse error: %v", size, err)
		}
		if len(ch) != 1 {
			t.Fatalf("size %d: got %d messages after the frame's last byte, want 1", size, len(ch))
		}
		m := <-ch
		if m.Subject != "foo" {
			t.Fatalf("size %d: subject %q", size, m.Subject)
		}
		if !bytes.Equal(m.Data, data) {
			t.Fatalf("size %d: data differs (len %d)", size, len(m.Data))
		}
		if nc.Statistics.InMsgs != 1 || nc.Statistics.InBytes != uint64(size) {
			t.Fatalf("size %d: wrong stats %d/%d", size, nc.Statistics.InMsgs, nc.Statistics.InBytes)
		}
	}
}

// TestParserSplitStreamMatchesWholeRead feeds an MSG/HMSG/control stream one
// byte at a time and verifies every frame's subject, reply, header and data.
func TestParserSplitStreamMatchesWholeRead(t *testing.T) {
	type want struct {
		subj, reply string
		hdr         map[string]string
		data        []byte
	}
	var wants []want
	var stream []byte
	add := func(subj, reply string, hdr map[string]string, data []byte) {
		raw, _ := frameFor(subj, reply, hdr, data)
		stream = append(stream, raw...)
		wants = append(wants, want{subj: subj, reply: reply, hdr: hdr, data: data})
	}
	add("a.b", "", nil, nil)
	add("a.c", "_INBOX.x", nil, []byte("hello"))
	add("hdr.one", "", map[string]string{"Content-Type": "text/plain"}, []byte("body"))
	add("hdr.two", "_INBOX.y", map[string]string{"Nats-Msg-Id": "abc", "X-Tenant": "t1"}, []byte(strings.Repeat("y", 5000)))
	add("big", "", nil, bytes.Repeat([]byte("z"), 40000))
	stream = append(stream, []byte("PING\r\nPONG\r\n+OK\r\n")...)

	nc, ch := newParserTestConn()
	for i := 0; i < len(stream); i++ {
		if err := nc.parse(stream[i : i+1]); err != nil {
			t.Fatalf("byte %d: parse error: %v", i, err)
		}
	}
	if len(ch) != len(wants) {
		t.Fatalf("got %d messages, want %d", len(ch), len(wants))
	}
	for i, w := range wants {
		m := <-ch
		if m.Subject != w.subj || m.Reply != w.reply {
			t.Fatalf("msg %d: %q/%q want %q/%q", i, m.Subject, m.Reply, w.subj, w.reply)
		}
		if !bytes.Equal(m.Data, w.data) {
			t.Fatalf("msg %d (%q): data differs (len %d want %d)", i, w.subj, len(m.Data), len(w.data))
		}
		if len(w.hdr) == 0 {
			if len(m.Header) != 0 {
				t.Fatalf("msg %d: unexpected header %v", i, m.Header)
			}
		} else {
			for k, v := range w.hdr {
				if got := m.Header.Get(k); got != v {
					t.Fatalf("msg %d: header %q = %q, want %q", i, k, got, v)
				}
			}
		}
	}
}

// TestParserSplitMsgDataOwnership documents that Data handed to a subscriber
// is not the parser's read buffer and is not mutated by later reads.
func TestParserSplitMsgDataOwnership(t *testing.T) {
	nc, ch := newParserTestConn()
	raw1, _ := frameFor("one", "", nil, []byte("payload-one"))
	raw2, _ := frameFor("two", "", nil, []byte("payload-two"))
	// Feed the first frame across an odd boundary, then the second.
	for _, b := range raw1 {
		if err := nc.parse([]byte{b}); err != nil {
			t.Fatal(err)
		}
	}
	m1 := <-ch
	for _, b := range raw2 {
		if err := nc.parse([]byte{b}); err != nil {
			t.Fatal(err)
		}
	}
	<-ch
	if got := string(m1.Data); got != "payload-one" {
		t.Fatalf("first message data was mutated: %q", got)
	}
}

// TestParserSplitReusesReadBuffer verifies that repeated small reads of one
// message that exceeds the prealloc cap grow the buffer geometrically rather
// than reallocating once per read (the allocation hot spot in the original
// parser).
func TestParserSplitReusesReadBuffer(t *testing.T) {
	nc, ch := newParserTestConn()
	data := bytes.Repeat([]byte("q"), 3*msgBufPrealloc)
	raw, _ := frameFor("big", "", nil, data)
	// Stop inside the payload so the split-frame path is taken. The first
	// read carries about msgBufPrealloc bytes, which the parser reserves in
	// one shot.
	first := len(raw) - 2 - msgBufPrealloc/2
	if err := nc.parse(raw[:first]); err != nil {
		t.Fatalf("parse error: %v", err)
	}
	if nc.ps.msgBuf == nil {
		t.Fatal("expected msgBuf to be created")
	}
	if got := cap(nc.ps.msgBuf); got >= msgBufPrealloc && got <= len(data)+2 {
		// reserved up front, as intended
	} else {
		t.Fatalf("initial msgBuf cap %d outside expected range [%d, %d]", got, msgBufPrealloc, len(data)+2)
	}
	// Feed the remainder in chunks sized to the buffer so the loop makes
	// many appends; the capacity must double, not grow per read.
	capBefore := cap(nc.ps.msgBuf)
	allocs := 0
	for _, chunk := range chunks(raw[first:], 64) {
		if err := nc.parse(chunk); err != nil {
			t.Fatal(err)
		}
		if got := cap(nc.ps.msgBuf); got != 0 && got != capBefore {
			allocs++
			if got < capBefore {
				t.Fatalf("msgBuf capacity shrank: %d -> %d", capBefore, got)
			}
			capBefore = got
		}
	}
	if allocs > 2 {
		t.Fatalf("msgBuf reallocated %d times past the prealloc cap; want geometric growth", allocs)
	}
	m := <-ch
	if !bytes.Equal(m.Data, data) {
		t.Fatalf("data differs: len %d want %d", len(m.Data), len(data))
	}
	if nc.ps.msgBuf != nil {
		t.Fatalf("msgBuf not reset after delivery")
	}
}

func chunks(b []byte, n int) [][]byte {
	var out [][]byte
	for len(b) > n {
		out = append(out, b[:n])
		b = b[n:]
	}
	if len(b) > 0 {
		out = append(out, b)
	}
	return out
}
