package dns

import "encoding/binary"

// StreamEventKind tells which fields of a StreamEvent are set.
type StreamEventKind uint8

const (
	StreamHeader   StreamEventKind = iota + 1 // Hdr is set
	StreamQuestion                            // Question is set
	StreamRR                                  // Section and RR are set
	StreamEnd                                 // the message is finished; Err is set when it is malformed
)

// Message sections reported in StreamEvent.Section.
const (
	StreamAnswer = 1 + iota
	StreamAuthority
	StreamAdditional
)

// StreamEvent is one decoded part of a message read from a DNS stream.
type StreamEvent struct {
	Kind     StreamEventKind
	Hdr      MsgHdr
	Question Question
	Section  int
	RR       RR
	Err      error
}

// A StreamDecoder decodes the two-octet length prefixed messages of a DNS over
// TCP or DNS over TLS byte stream (RFC 1035 section 4.2.2, RFC 7766, RFC 7858).
//
// Bytes are pushed with Write in whatever pieces the transport hands out. Every
// part of a message is made available through Next as soon as all of its octets
// have been written: first the header, then each question and resource record in
// wire order, and finally a StreamEnd event once the whole message has arrived.
// Zone transfer and proxy code can therefore act on the first records of a large
// message before the rest of it is received.
//
// A record whose name points (through compression) to octets that have not been
// received yet is delivered once those octets are there. A message that turns out
// to be malformed ends with a StreamEnd event carrying the error; the stream
// continues with the next message. If a message ends exactly after an item while
// its header announces more, the counts are taken to be wrong and the message
// ends without an error, as Msg.Unpack does. Octets after the last announced
// record are ignored.
type StreamDecoder struct {
	buf     []byte        // stream octets not consumed yet; starts with a length prefix
	emitted int           // items of the frame at the head of buf already handed out
	events  []StreamEvent // decoded, not yet returned by Next
}

// NewStreamDecoder returns an empty StreamDecoder.
func NewStreamDecoder() *StreamDecoder { return &StreamDecoder{} }

// Write adds stream octets to the decoder. It never fails.
func (d *StreamDecoder) Write(p []byte) (int, error) {
	d.buf = append(d.buf, p...)
	for d.decodeHead() {
	}
	return len(p), nil
}

// Next returns the oldest event that has not been returned yet.
func (d *StreamDecoder) Next() (StreamEvent, bool) {
	if len(d.events) == 0 {
		return StreamEvent{}, false
	}
	ev := d.events[0]
	d.events[0] = StreamEvent{}
	d.events = d.events[1:]
	return ev, true
}

// Buffered returns the number of octets held for messages that are not finished.
func (d *StreamDecoder) Buffered() int { return len(d.buf) }

// decodeHead hands out what has arrived of the message at the head of the buffer
// and reports whether that message is finished and was dropped from the buffer.
func (d *StreamDecoder) decodeHead() bool {
	if len(d.buf) < 2 {
		return false
	}
	n := int(binary.BigEndian.Uint16(d.buf))
	msg := d.buf[2:]
	full := len(msg) >= n
	if full {
		msg = msg[:n]
	}

	items, err := scanMessage(msg, full)
	if len(items) > d.emitted {
		d.events = append(d.events, items[d.emitted:]...)
		d.emitted = len(items)
	}
	if !full {
		return false
	}

	d.events = append(d.events, StreamEvent{Kind: StreamEnd, Err: err})
	d.emitted = 0
	d.discard(2 + n)
	return true
}

// discard drops the first n octets of the buffer and keeps the rest at the
// front, so the backing array does not grow over a long-lived connection.
func (d *StreamDecoder) discard(n int) {
	d.buf = append(d.buf[:0], d.buf[n:]...)
}

var errStreamShort = &Error{err: "message ends inside an item"}

// scanMessage decodes the items of msg that are complete. msg holds the octets of
// one message received so far and full reports whether that is all of it. The
// returned error is final only when full is set; otherwise more octets may fix it.
func scanMessage(msg []byte, full bool) ([]StreamEvent, error) {
	dh, off, err := unpackMsgHdr(msg, 0)
	if err != nil {
		return nil, err
	}
	var m Msg
	m.setHdr(dh)
	items := []StreamEvent{{Kind: StreamHeader, Hdr: m.MsgHdr}}

	for i := 0; i < int(dh.Qdcount); i++ {
		if full && off == len(msg) {
			return items, nil
		}
		end := wireNameEnd(msg, off)
		if end < 0 || end+4 > len(msg) {
			return items, errStreamShort
		}
		q, off1, err := unpackQuestion(msg[:end+4], off)
		if err != nil {
			return items, err
		}
		items = append(items, StreamEvent{Kind: StreamQuestion, Question: q})
		off = off1
	}

	counts := [3]uint16{dh.Ancount, dh.Nscount, dh.Arcount}
	for s, c := range counts {
		for i := 0; i < int(c); i++ {
			if full && off == len(msg) {
				return items, nil
			}
			end := wireNameEnd(msg, off)
			if end < 0 || end+10 > len(msg) {
				return items, errStreamShort
			}
			rdlength := int(binary.BigEndian.Uint16(msg[end+8:]))
			if end+10+rdlength > len(msg) {
				return items, errStreamShort
			}
			rr, off1, err := UnpackRR(msg, off)
			if err != nil {
				return items, err
			}
			items = append(items, StreamEvent{Kind: StreamRR, Section: StreamAnswer + s, RR: rr})
			off = off1
		}
	}
	return items, nil
}

// wireNameEnd returns the offset just past the wire form of the domain name that
// starts at off, without following compression pointers, or -1 when msg ends
// before the name does.
func wireNameEnd(msg []byte, off int) int {
	for off < len(msg) {
		c := int(msg[off])
		switch c & 0xC0 {
		case 0x00:
			if c == 0 {
				return off + 1
			}
			off += 1 + c
		case 0xC0:
			if off+2 > len(msg) {
				return -1
			}
			return off + 2
		default:
			// Unknown label type: let the name decoder report it.
			return off + 1
		}
	}
	return -1
}
