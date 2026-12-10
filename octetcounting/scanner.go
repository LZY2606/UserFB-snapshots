package octetcounting

import (
	"io"
	"strconv"
)

// eof represents a marker byte for the end of the reader
var eof = byte(0)

// ws represents the whitespace
var ws = byte(32)

// lt represents the "<" character
var lt = byte(60)

// isDigit returns true if the byte represents a number in [0,9]
func isDigit(ch byte) bool {
	return (ch >= 47 && ch <= 57)
}

// isNonZeroDigit returns true if the byte represents a number in ]0,9]
func isNonZeroDigit(ch byte) bool {
	return (ch >= 48 && ch <= 57)
}

// Scanner represents the lexical scanner for octet counting transport.
//
// The scanner does not preallocate a buffer as big as the maximum message length:
// it reads from the underlying reader on demand, so that connections carrying
// small messages do not pin a large buffer each.
type Scanner struct {
	r      io.Reader
	size   int    // number of bytes requested to r on each read
	buf    []byte // data read from r
	off    int    // read offset into buf
	err    error  // first error returned by r
	msglen uint64
	ready  bool
}

// NewScanner returns a pointer to a new instance of Scanner.
func NewScanner(r io.Reader, maxLength int) *Scanner {
	return &Scanner{
		r:    r,
		size: maxLength + 20, // max uint64 is 19 characters + a space
	}
}

// fill reads the next chunk of data from the underlying reader.
//
// It returns false when no more data can be read.
func (s *Scanner) fill() bool {
	if s.err != nil {
		return false
	}
	chunk := make([]byte, s.size)
	n, err := s.r.Read(chunk)
	if err != nil {
		s.err = err
		return false
	}
	s.buf = append(s.buf, chunk[:n]...)
	return true
}

// available returns the number of buffered bytes not consumed yet.
func (s *Scanner) available() int {
	return len(s.buf) - s.off
}

// consume advances the read offset of n bytes.
//
// Once enough data and more than half of the buffer has been consumed
// the unread bytes are moved to its beginning, so that the buffer does not
// grow indefinitely on long lived connections.
func (s *Scanner) consume(n int) {
	s.off += n
	if s.off >= s.size/2 && s.off > len(s.buf)/2 {
		copy(s.buf, s.buf[s.off:])
		s.buf = s.buf[:len(s.buf)-s.off]
		s.off = 0
	}
}

// peek returns the next byte without consuming it,
// reading from the underlying reader when the buffer is empty.
// It returns false if no more bytes are available.
func (s *Scanner) peek() (byte, bool) {
	for s.available() == 0 {
		if !s.fill() {
			return eof, false
		}
	}
	return s.buf[s.off], true
}

// Scan returns the next token.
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
			lit: []byte{ws},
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
	// Every subsequent digit character belongs to the MSGLEN
	start := s.off
	end := start + 1
	for end < len(s.buf) && isDigit(s.buf[end]) {
		end++
	}

	// Copy the digits since the buffer is reused
	lit := make([]byte, end-start)
	copy(lit, s.buf[start:end])
	s.consume(end - start)

	s.msglen, _ = strconv.ParseUint(string(lit), 10, 64)

	return Token{
		typ: MSGLEN,
		lit: lit,
	}
}

func (s *Scanner) scanSyslogMsg() Token {
	// Check the reader contains almost MSGLEN characters
	n := int(s.msglen)
	for s.available() < n {
		if !s.fill() {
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
