package logfmt

import (
	"bufio"
	"bytes"
	"fmt"
	"io"
	"unicode/utf8"
)

// A Decoder reads and decodes logfmt records from an input stream.
type Decoder struct {
	pos     int
	key     []byte
	value   []byte
	lineNum int
	err     error

	// Streaming line framing. The fields below mirror the buffer state of
	// bufio.Scanner (buf/start/end plus the sticky read error) so that line
	// termination, the NewDecoderSize line limit and bufio.ErrTooLong are
	// preserved exactly, while newline searches only ever touch bytes that
	// have not been searched before.
	r         io.Reader
	maxLine   int
	buf       []byte
	start     int
	end       int
	checked   int // bytes of the current line prefix already searched for '\n'
	nlRel     int // index of the first '\n' relative to start, or -1
	streamErr error
	line      []byte // current record line with its trailing CR stripped; slice of buf
}

// NewDecoder returns a new decoder that reads from r.
//
// The decoder introduces its own buffering and may read data from r beyond
// the logfmt records requested.
func NewDecoder(r io.Reader) *Decoder {
	return &Decoder{
		r:       r,
		maxLine: bufio.MaxScanTokenSize,
		buf:     make([]byte, 4096),
		nlRel:   -1,
	}
}

// NewDecoderSize returns a new decoder that reads from r.
//
// The decoder introduces its own buffering and may read data from r beyond
// the logfmt records requested.
// The size argument specifies the size of the initial buffer that the
// Decoder will use to read records from r.
// If a log line is longer than the size argument, the Decoder will return
// a bufio.ErrTooLong error.
func NewDecoderSize(r io.Reader, size int) *Decoder {
	return &Decoder{
		r:       r,
		maxLine: size,
		buf:     make([]byte, size),
		nlRel:   -1,
	}
}

// ScanRecord advances the Decoder to the next record, which can then be
// parsed with the ScanKeyval method. It returns false when decoding stops,
// either by reaching the end of the input or an error. After ScanRecord
// returns false, the Err method will return any error that occurred during
// decoding, except that if it was io.EOF, Err will return nil.
func (dec *Decoder) ScanRecord() bool {
	if dec.err != nil {
		return false
	}
	line, ok := dec.nextLine()
	if !ok {
		// bufio.Scanner.Err maps a bare io.EOF to nil; keep the same rule.
		if dec.streamErr == io.EOF {
			dec.err = nil
		} else {
			dec.err = dec.streamErr
		}
		return false
	}
	dec.line = line
	dec.lineNum++
	dec.pos = 0
	return true
}

// nextLine returns the next record line (the bytes before the terminating
// '\n', with one optional trailing '\r' removed), or false when no further
// record is available. On failure dec.streamErr holds the terminal error
// (io.EOF at clean end of input, bufio.ErrTooLong, or a reader error).
func (dec *Decoder) nextLine() ([]byte, bool) {
	for {
		// A newline location recorded while scanning newly read bytes.
		if dec.nlRel >= 0 {
			nlAbs := dec.start + dec.nlRel
			line := dropCR(dec.buf[dec.start:nlAbs])
			dec.start = nlAbs + 1
			dec.nlRel = -1
			dec.checked = 0
			return line, true
		}

		// Search only the bytes of the current line that have not been
		// searched yet. This makes line framing linear in the input size
		// even when the reader delivers a few hundred bytes per Read.
		if dec.start+dec.checked < dec.end {
			seg := dec.buf[dec.start+dec.checked : dec.end]
			if i := bytes.IndexByte(seg, '\n'); i >= 0 {
				dec.nlRel = dec.checked + i
				continue
			}
			dec.checked += len(seg)
		}

		// The split function runs with atEOF set once the reader has failed;
		// ScanLines then returns the remaining buffered bytes as the final
		// line even without a trailing newline.
		if dec.streamErr != nil {
			if dec.end > dec.start {
				line := dropCR(dec.buf[dec.start:dec.end])
				dec.start = dec.end
				dec.checked = 0
				return line, true
			}
			return nil, false
		}

		// Shift unconsumed bytes to the beginning of the buffer when there
		// is little room left or the consumed prefix is large.
		if dec.start > 0 && (dec.end == len(dec.buf) || dec.start > len(dec.buf)/2) {
			copy(dec.buf, dec.buf[dec.start:dec.end])
			dec.end -= dec.start
			dec.start = 0
		}

		// The buffer is full. Refuse to grow past the line limit, matching
		// bufio.Scanner's ErrTooLong condition.
		if dec.end == len(dec.buf) {
			const maxInt = int(^uint(0) >> 1)
			if len(dec.buf) >= dec.maxLine || len(dec.buf) > maxInt/2 {
				dec.streamErr = bufio.ErrTooLong
				return nil, false
			}
			newSize := len(dec.buf) * 2
			if newSize == 0 {
				newSize = 4096 // bufio.startBufSize
			}
			if dec.maxLine < newSize {
				newSize = dec.maxLine
			}
			newBuf := make([]byte, newSize)
			copy(newBuf, dec.buf[dec.start:dec.end])
			dec.buf = newBuf
			dec.end -= dec.start
			dec.start = 0
		}

		// Read one chunk. A misbehaving reader that reports a zero-byte read
		// with no error is retried a bounded number of times, as in
		// bufio.Scanner.
		for emptyReads := 0; ; {
			n, err := dec.r.Read(dec.buf[dec.end:len(dec.buf)])
			if n < 0 || len(dec.buf)-dec.end < n {
				dec.streamErr = bufio.ErrBadReadCount
				return nil, false
			}
			dec.end += n
			if err != nil {
				dec.streamErr = err
				break
			}
			if n > 0 {
				break
			}
			emptyReads++
			if emptyReads > 100 { // bufio.maxConsecutiveEmptyReads
				dec.streamErr = io.ErrNoProgress
				return nil, false
			}
		}
	}
}

// dropCR drops a terminal \r from the line, mirroring bufio.ScanLines.
func dropCR(data []byte) []byte {
	if len(data) > 0 && data[len(data)-1] == '\r' {
		return data[0 : len(data)-1]
	}
	return data
}

// ScanKeyval advances the Decoder to the next key/value pair of the current
// record, which can then be retrieved with the Key and Value methods. It
// returns false when decoding stops, either by reaching the end of the
// current record or an error.
func (dec *Decoder) ScanKeyval() bool {
	dec.key, dec.value = nil, nil
	if dec.err != nil {
		return false
	}

	line := dec.line

	// garbage
	for p, c := range line[dec.pos:] {
		if c > ' ' {
			dec.pos += p
			goto key
		}
	}
	dec.pos = len(line)
	return false

key:
	const invalidKeyError = "invalid key"

	start, multibyte := dec.pos, false
	for p, c := range line[dec.pos:] {
		switch {
		case c == '=':
			dec.pos += p
			if dec.pos > start {
				dec.key = line[start:dec.pos]
				if multibyte && bytes.ContainsRune(dec.key, utf8.RuneError) {
					dec.syntaxError(invalidKeyError)
					return false
				}
			}
			if dec.key == nil {
				dec.unexpectedByte(c)
				return false
			}
			goto equal
		case c == '"':
			dec.pos += p
			dec.unexpectedByte(c)
			return false
		case c <= ' ':
			dec.pos += p
			if dec.pos > start {
				dec.key = line[start:dec.pos]
				if multibyte && bytes.ContainsRune(dec.key, utf8.RuneError) {
					dec.syntaxError(invalidKeyError)
					return false
				}
			}
			return true
		case c >= utf8.RuneSelf:
			multibyte = true
		}
	}
	dec.pos = len(line)
	if dec.pos > start {
		dec.key = line[start:dec.pos]
		if multibyte && bytes.ContainsRune(dec.key, utf8.RuneError) {
			dec.syntaxError(invalidKeyError)
			return false
		}
	}
	return true

equal:
	dec.pos++
	if dec.pos >= len(line) {
		return true
	}
	switch c := line[dec.pos]; {
	case c <= ' ':
		return true
	case c == '"':
		goto qvalue
	}

	// value
	start = dec.pos
	for p, c := range line[dec.pos:] {
		switch {
		case c == '=' || c == '"':
			dec.pos += p
			dec.unexpectedByte(c)
			return false
		case c <= ' ':
			dec.pos += p
			if dec.pos > start {
				dec.value = line[start:dec.pos]
			}
			return true
		}
	}
	dec.pos = len(line)
	if dec.pos > start {
		dec.value = line[start:dec.pos]
	}
	return true

qvalue:
	const (
		untermQuote  = "unterminated quoted value"
		invalidQuote = "invalid quoted value"
	)

	// Walk the quoted value in a single forward pass. The cursor transitions
	// below are the linear form of the original repeated IndexByte loop:
	// from the current cursor the first quote closes the value unless a
	// backslash is encountered first, in which case that backslash and the
	// following byte are skipped (the escape is validated later by
	// unquoteBytes, which also reports bad escapes with the same position).
	hasEsc := false
	start = dec.pos
	p := dec.pos + 1
	for p < len(line) {
		switch line[p] {
		case '"':
			dec.pos = p + 1
			if hasEsc {
				v, ok := unquoteBytes(line[start:dec.pos])
				if !ok {
					dec.syntaxError(invalidQuote)
					return false
				}
				dec.value = v
			} else {
				innerStart := start + 1
				end := dec.pos - 1
				if end > innerStart {
					dec.value = line[innerStart:end]
				}
			}
			return true
		case '\\':
			hasEsc = true
			p += 2
		default:
			p++
		}
	}
	dec.pos = len(line)
	dec.syntaxError(untermQuote)
	return false
}

// Key returns the most recent key found by a call to ScanKeyval. The returned
// slice may point to internal buffers and is only valid until the next call
// to ScanRecord.  It does no allocation.
func (dec *Decoder) Key() []byte {
	return dec.key
}

// Value returns the most recent value found by a call to ScanKeyval. The
// returned slice may point to internal buffers and is only valid until the
// next call to ScanRecord.  It does no allocation when the value has no
// escape sequences.
func (dec *Decoder) Value() []byte {
	return dec.value
}

// Err returns the first non-EOF error that was encountered by the Scanner.
func (dec *Decoder) Err() error {
	return dec.err
}

func (dec *Decoder) syntaxError(msg string) {
	dec.err = &SyntaxError{
		Msg:  msg,
		Line: dec.lineNum,
		Pos:  dec.pos + 1,
	}
}

func (dec *Decoder) unexpectedByte(c byte) {
	dec.err = &SyntaxError{
		Msg:  fmt.Sprintf("unexpected %q", c),
		Line: dec.lineNum,
		Pos:  dec.pos + 1,
	}
}

// A SyntaxError represents a syntax error in the logfmt input stream.
type SyntaxError struct {
	Msg  string
	Line int
	Pos  int
}

func (e *SyntaxError) Error() string {
	return fmt.Sprintf("logfmt syntax error at pos %d on line %d: %s", e.Pos, e.Line, e.Msg)
}
