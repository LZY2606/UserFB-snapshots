package octetcounting

import (
	"io"
	"math"
)

// eof represents a marker byte for the end of the reader
var eof = byte(0)

// ws represents the whitespace
var ws = byte(32)

// lt represents the "<" character
var lt = byte(60)

// initialBufCap is the initial capacity of the scanner buffer.
//
// The buffer grows on demand, so connections carrying small messages
// do not pin a buffer as big as the maximum message length.
const initialBufCap = 512

// isDigit returns true if the byte represents a number in [0,9]
func isDigit(ch byte) bool {
	return (ch >= 48 && ch <= 57)
}

// isNonZeroDigit returns true if the byte represents a number in ]0,9]
func isNonZeroDigit(ch byte) bool {
	return (ch >= 49 && ch <= 57)
}

// Scanner represents the lexical scanner for octet counting transport.
//
// The scanner does not preallocate a buffer as big as the maximum message length:
// it reads from the underlying reader on demand, so that connections carrying
// small messages do not pin a large buffer each.
type Scanner struct {
	r      io.Reader
	buf    []byte // data read from r
	off    int    // read offset into buf
	err    error  // first error returned by r
	msglen uint64
	ready  bool
}

// NewScanner returns a pointer to a new instance of Scanner.
func NewScanner(r io.Reader, maxLength int) *Scanner {
	return &Scanner{
		r: r,
	}
}

// fill reads more data from the underlying reader into the buffer,
// making room for at least need more bytes.
//
// It returns false when no more data can be read.
func (s *Scanner) fill(need int) bool {
	if s.err != nil {
		return false
	}
	if s.off == len(s.buf) {
		// Everything buffered has been consumed: reset the buffer.
		s.buf = s.buf[:0]
		s.off = 0
	}
	if cap(s.buf)-len(s.buf) < need && s.off > 0 {
		// Not enough spare capacity: move the unread bytes to the
		// beginning, so that the buffer does not grow indefinitely
		// on long lived connections.
		copy(s.buf, s.buf[s.off:])
		s.buf = s.buf[:len(s.buf)-s.off]
		s.off = 0
	}
	if cap(s.buf)-len(s.buf) < need {
		// Still not enough spare capacity: grow the buffer.
		newCap := 2 * cap(s.buf)
		if newCap < initialBufCap {
			newCap = initialBufCap
		}
		if newCap < len(s.buf)+need {
			newCap = len(s.buf) + need
		}
		buf := make([]byte, len(s.buf), newCap)
		copy(buf, s.buf)
		s.buf = buf
	}
	for {
		n, err := s.r.Read(s.buf[len(s.buf):cap(s.buf)])
		// Be sure to keep any data read along with an error (eg. io.EOF).
		s.buf = s.buf[:len(s.buf)+n]
		if err != nil {
			s.err = err
		}
		if n > 0 || err != nil {
			return n > 0
		}
	}
}

// available returns the number of buffered bytes not consumed yet.
func (s *Scanner) available() int {
	return len(s.buf) - s.off
}

// consume advances the read offset of n bytes.
func (s *Scanner) consume(n int) {
	s.off += n
}

// peek returns the next byte without consuming it,
// reading from the underlying reader when the buffer is empty.
// It returns false if no more bytes are available.
func (s *Scanner) peek() (byte, bool) {
	for s.available() == 0 {
		if !s.fill(1) {
			return eof, false
		}
	}
	return s.buf[s.off], true
}

// Scan returns the next token.
//
// The returned literal is only valid until the next call to Scan.
func (s *Scanner) Scan() (tok Token) {
	// Look at the next byte.
	b, ok := s.peek()
	if !ok {
		s.ready = false
		return Token{
			typ: EOF,
		}
	}

	if isNonZeroDigit(b) {
		s.ready = false
		return s.scanMsgLen()
	}

	// Otherwise read the individual character
	switch b {
	case eof:
		s.consume(1)
		s.ready = false
		return Token{
			typ: EOF,
		}
	case ws:
		s.consume(1)
		s.ready = true
		return Token{
			typ: WS,
		}
	case lt:
		if s.msglen > 0 && s.ready {
			return s.scanSyslogMsg()
		}
	}

	s.consume(1)
	return Token{
		typ: ILLEGAL,
		lit: []byte{b},
	}
}

func (s *Scanner) scanMsgLen() Token {
	// Every subsequent digit character belongs to the MSGLEN,
	// even when the digits are split across multiple reads.
	start := s.off
	end := start + 1
	for {
		for end < len(s.buf) && isDigit(s.buf[end]) {
			end++
		}
		if end < len(s.buf) {
			break
		}
		base := s.off
		if !s.fill(1) {
			break
		}
		// fill may have shifted the buffered bytes
		shift := base - s.off
		start -= shift
		end -= shift
	}

	lit := s.buf[start:end]
	s.consume(end - start)

	// Parse the digits without copying them, saturating on overflow
	// like strconv.ParseUint does.
	var v uint64
	for _, c := range lit {
		d := uint64(c - 48)
		if v > math.MaxUint64/10 || (v == math.MaxUint64/10 && d > math.MaxUint64%10) {
			v = math.MaxUint64
			break
		}
		v = v*10 + d
	}
	s.msglen = v

	return Token{
		typ: MSGLEN,
		lit: lit,
	}
}

func (s *Scanner) scanSyslogMsg() Token {
	// Check the reader contains almost MSGLEN characters
	n := int(s.msglen)
	for s.available() < n {
		if !s.fill(n - s.available()) {
			b := s.buf[s.off:]
			s.consume(len(b))
			return Token{
				typ: EOF,
				lit: b,
			}
		}
	}
	b := s.buf[s.off : s.off+n]
	// Advance the reader of MSGLEN characters
	s.consume(n)

	// Reset status
	s.ready = false
	s.msglen = 0

	// Return SYSLOGMSG token
	return Token{
		typ: SYSLOGMSG,
		lit: b,
	}
}
