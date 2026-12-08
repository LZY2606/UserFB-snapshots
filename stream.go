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
	buf    []byte        // accumulated stream octets; buf[r:] are the octets not consumed yet
	r      int           // index in buf where the head frame's length prefix starts
	events []StreamEvent // decoded, not yet returned by Next

	// Incremental parse state of the frame at the head of buf. Every item is
	// decoded once, as soon as its octets are present; the state is resumed on
	// the next Write when an item still waits for more bytes.
	hdrSet bool   // the StreamHeader event has been enqueued
	off    int    // parse offset within the head frame's body
	qLeft  int    // questions left to decode
	sec    int    // current RR section: 0 answer, 1 authority, 2 additional
	rrLeft int    // records left to decode in the current section
	counts [3]int // announced record counts per section
}

// NewStreamDecoder returns an empty StreamDecoder.
func NewStreamDecoder() *StreamDecoder { return &StreamDecoder{} }

// Write adds stream octets to the decoder. It never fails.
func (d *StreamDecoder) Write(p []byte) (int, error) {
	d.buf = append(d.buf, p...)
	d.advance()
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
func (d *StreamDecoder) Buffered() int { return len(d.buf) - d.r }

// advance decodes everything that has arrived in the stream, walking complete
// frames in order. It stops at the first frame whose next item still needs
// octets that have not been written yet.
func (d *StreamDecoder) advance() {
	for len(d.buf)-d.r >= 2 {
		n := int(binary.BigEndian.Uint16(d.buf[d.r : d.r+2]))
		bodyStart := d.r + 2
		avail := len(d.buf) - bodyStart

		// msg is the view of the head frame's body received so far. Once the
		// declared length is reached the view is capped at exactly n, matching
		// the frame boundary even when later frames are already in buf.
		var msg []byte
		full := avail >= n
		if full {
			msg = d.buf[bodyStart : bodyStart+n]
		} else {
			msg = d.buf[bodyStart:]
		}

		done, err := d.parseFrame(msg, full)
		if !done {
			return
		}

		d.events = append(d.events, StreamEvent{Kind: StreamEnd, Err: err})
		d.r = bodyStart + n
		d.resetFrame()
		d.compact()
	}
}

// resetFrame clears the per-frame parse state after a frame was delivered.
func (d *StreamDecoder) resetFrame() {
	d.hdrSet = false
	d.off = 0
	d.qLeft = 0
	d.sec = 0
	d.rrLeft = 0
	d.counts = [3]int{}
}

// compact reclaims the consumed prefix of buf. It is called between frames;
// moving the remainder only once enough octets have been consumed keeps the
// copying amortized linear in the stream size instead of copying the whole
// remainder for every small frame.
func (d *StreamDecoder) compact() {
	if d.r == 0 {
		return
	}
	if d.r < streamCompactMin && d.r*2 < len(d.buf) {
		return
	}
	remain := d.buf[d.r:]
	copy(d.buf, remain)
	d.buf = d.buf[:len(remain)]
	d.r = 0
}

const streamCompactMin = 1 << 16

var errStreamShort = &Error{err: "message ends inside an item"}

// parseFrame advances the incremental scan of the head frame. It enqueues the
// events for every item that can be decoded from msg. The returned done is true
// when the frame has reached its terminal conclusion: all announced items were
// consumed (err is nil), the counts run past the frame end at an item boundary
// (err is nil, as Msg.Unpack does), or the complete frame turned out malformed
// (err is the parse error). When done is false the current item is not ready
// yet because msg is only a prefix of the frame; the same item is retried after
// the next Write.
func (d *StreamDecoder) parseFrame(msg []byte, full bool) (done bool, err error) {
	if !d.hdrSet {
		dh, off, herr := unpackMsgHdr(msg, 0)
		if herr != nil {
			if full {
				return true, herr
			}
			return false, nil
		}
		var m Msg
		m.setHdr(dh)
		d.events = append(d.events, StreamEvent{Kind: StreamHeader, Hdr: m.MsgHdr})
		d.hdrSet = true
		d.off = off
		d.qLeft = int(dh.Qdcount)
		d.counts = [3]int{int(dh.Ancount), int(dh.Nscount), int(dh.Arcount)}
		d.sec = 0
		d.rrLeft = d.counts[0]
	}

	for d.qLeft > 0 {
		if full && d.off == len(msg) {
			// The header announces more questions than the frame contains; the
			// last complete question ends exactly at the frame boundary.
			return true, nil
		}
		end := wireNameEnd(msg, d.off)
		if end < 0 || end+4 > len(msg) {
			if full {
				return true, errStreamShort
			}
			return false, nil
		}
		q, off1, qerr := unpackQuestion(msg[:end+4], d.off)
		if qerr != nil {
			if full {
				return true, qerr
			}
			return false, nil
		}
		d.events = append(d.events, StreamEvent{Kind: StreamQuestion, Question: q})
		d.off = off1
		d.qLeft--
	}

	for d.sec < 3 {
		for d.rrLeft > 0 {
			if full && d.off == len(msg) {
				// The header announces more records than the frame contains; the
				// last complete record ends exactly at the frame boundary.
				return true, nil
			}
			end := wireNameEnd(msg, d.off)
			if end < 0 || end+10 > len(msg) {
				if full {
					return true, errStreamShort
				}
				return false, nil
			}
			rdlength := int(binary.BigEndian.Uint16(msg[end+8:]))
			if end+10+rdlength > len(msg) {
				if full {
					return true, errStreamShort
				}
				return false, nil
			}
			rr, off1, rerr := UnpackRR(msg, d.off)
			if rerr != nil {
				if full {
					return true, rerr
				}
				// The failure may be caused by compression pointers or RDATA
				// octets that have not arrived yet; retry with the next bytes.
				return false, nil
			}
			d.events = append(d.events, StreamEvent{
				Kind:    StreamRR,
				Section: StreamAnswer + d.sec,
				RR:      rr,
			})
			d.off = off1
			d.rrLeft--
		}
		d.sec++
		if d.sec < 3 {
			d.rrLeft = d.counts[d.sec]
		}
	}
	// Every announced item has been delivered. The frame is only finished once
	// all n octets of its declared length have arrived: the item scan can reach
	// the end of the counts before the frame body is complete (for instance when
	// the header announces zero counts but the length prefix is larger than the
	// 12-byte header, or when the frame carries ignored trailing octets). The
	// old decoder ran the same scan on every prefix and only closed the frame
	// when full was set, so StreamEnd must wait here too.
	if full {
		return true, nil
	}
	return false, nil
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
