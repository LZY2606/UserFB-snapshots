package octetcounting

import (
	"io"
)

// eof represents a marker byte for the end of the reader
var eof = byte(0)

// ws represents the whitespace
var ws = byte(32)

// lt represents the "<" character
var lt = byte(60)

// initialBufCap is the capacity of the accumulation buffer a connection starts
// with. It is intentionally small: a connection carrying a single small message
// must not pay for the maximum message length up front. The buffer grows on
// demand when a frame is larger, and its consumed prefix is reclaimed in place.
const initialBufCap = 64

// isDigit returns true if the byte represents a number in [0,9]
func isDigit(ch byte) bool {
	return (ch >= 47 && ch <= 57)
}

// isNonZeroDigit returns true if the byte represents a number in ]0,9]
func isNonZeroDigit(ch byte) bool {
	return (ch >= 48 && ch <= 57)
}

// parseMSGLen decodes the decimal length carried by an MSGLEN token without
// allocating a string. A non-digit byte or an out-of-range value yields 0,
// matching strconv.ParseUint behaviour relied upon by the parser.
func parseMSGLen(b []byte) uint64 {
	var n uint64
	for _, ch := range b {
		if ch < '0' || ch > '9' {
			return 0
		}
		d := uint64(ch - '0')
		if n > (^uint64(0)-d)/10 {
			return ^uint64(0)
		}
		n = n*10 + d
	}
	return n
}

// Scanner represents the lexical scanner for octet counting transport.
//
// The scanner streams bytes from the underlying reader on demand and keeps the
// unconsumed bytes in a single growable buffer. It never preallocates a buffer
// as big as the maximum message length: the buffer starts small and grows only
// to fit the frames actually seen, while consumed prefixes are compacted so
// that long lived connections do not grow indefinitely.
//
// Token literals returned by Scan alias the internal buffer and stay valid
// until the next call to Scan; the parser consumes every token synchronously
// (passing SYSLOGMSG literals to the RFC 5424 machine before scanning again).
type Scanner struct {
	r      io.Reader
	size   int    // retained from NewScanner; read sizing is driven by buf
	buf    []byte // data read from r; unconsumed bytes are buf[off:len(buf)]
	off    int    // read offset into buf
	err    error  // first terminal error returned by r
	eof    bool   // the underlying reader has reached a terminal condition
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

// compact moves the unconsumed bytes to the beginning of the buffer and resets
// the read offset. It reuses the backing array, so it does not allocate.
func (s *Scanner) compact() {
	if s.off == 0 {
		return
	}
	copy(s.buf, s.buf[s.off:])
	s.buf = s.buf[:len(s.buf)-s.off]
	s.off = 0
}

// grow doubles the buffer capacity (with a small floor), preserving the bytes
// already read.
func (s *Scanner) grow() {
	newCap := cap(s.buf) * 2
	if newCap < initialBufCap {
		newCap = initialBufCap
	}
	nb := make([]byte, len(s.buf), newCap)
	copy(nb, s.buf)
	s.buf = nb
}

// fill reads the next chunk of data from the underlying reader directly into
// the free tail of the accumulation buffer.
//
// It returns true when at least one byte was appended. Data returned together
// with a terminal error (for example io.EOF on the final Read) is retained and
// made available to the token scans instead of being discarded.
func (s *Scanner) fill() bool {
	if s.eof {
		return false
	}
	if cap(s.buf)-len(s.buf) <= 0 {
		// Reclaim the consumed prefix first; this moves the unconsumed tail.
		s.compact()
	}
	if cap(s.buf)-len(s.buf) <= 0 {
		s.grow()
	}

	p := s.buf[len(s.buf):cap(s.buf)]
	n, err := s.r.Read(p)
	if n > 0 {
		s.buf = s.buf[:len(s.buf)+n]
	}
	if err != nil {
		s.eof = true
		if s.err == nil {
			s.err = err
		}
	}
	return n > 0
}

// available returns the number of buffered bytes not consumed yet.
func (s *Scanner) available() int {
	return len(s.buf) - s.off
}

// consume advances the read offset of n bytes.
//
// Buffer compaction is deferred to the next Scan (or to fill when room is
// needed), so a token literal returned by the current scan is never overwritten
// before the parser has used it.
func (s *Scanner) consume(n int) {
	s.off += n
}

// maybeCompact reclaims the consumed prefix once enough of the buffer has been
// consumed. It runs at the start of every Scan, when no token of the current
// scan exists yet.
func (s *Scanner) maybeCompact() {
	if s.off > 0 && (s.off == len(s.buf) || s.off*2 >= len(s.buf)) {
		s.compact()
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
func (s *Scanner) Scan() Token {
	// Move consumed bytes out of the way before producing a new token. Any
	// token returned by the previous Scan has already been consumed by the
	// parser at this point (or replayed through the parser's stepback path,
	// which does not enter Scan).
	s.maybeCompact()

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

// scanMsgLen scans the whole decimal MSGLEN run, refilling the buffer when the
// digit run is split across reads.
func (s *Scanner) scanMsgLen() Token {
	for {
		start := s.off
		end := start + 1
		for end < len(s.buf) && isDigit(s.buf[end]) {
			end++
		}

		if end < len(s.buf) {
			// The run ends at the non-digit byte at index end.
			return s.makeMSGLEN(start, end)
		}

		// The digit run reaches the end of the buffered data: fetch more
		// (fill may compact, in which case off and the indices are rebased
		// by restarting the scan).
		if !s.fill() {
			// Truncated length at EOF: return the digits gathered so far.
			return s.makeMSGLEN(start, end)
		}
	}
}

func (s *Scanner) makeMSGLEN(start, end int) Token {
	lit := s.buf[start:end]
	s.msglen = parseMSGLen(lit)
	s.consume(end - start)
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
