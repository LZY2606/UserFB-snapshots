package logfmt

import (
	"bufio"
	"bytes"
	"fmt"
	"io"
	"unicode/utf8"
)

// initialBufferSize matches the starting buffer bufio.NewScanner used to
// give a Decoder created with NewDecoder.
const initialBufferSize = 4096

// lineReader reads newline-delimited lines from an io.Reader.
//
// It is a purpose-built replacement for the bufio.Scanner/ScanLines pair the
// Decoder used previously. It keeps the same observable behavior:
//   - lines are split on '\n', and a single trailing '\r' is stripped from
//     every returned line, including a final line that has no trailing
//     '\n' (matching bufio.ScanLines);
//   - a line longer than maxSize causes bufio.ErrTooLong;
//   - a non-empty remainder after the final '\n' is delivered as one last
//     line before any read error (including io.EOF) is reported.
//
// Unlike bufio.Scanner, buffered bytes that belong to the line currently
// being assembled are never moved: the buffer grows instead, and the newline
// search only ever inspects bytes that arrived since the previous search, so
// feeding very long lines through arbitrarily small Read calls stays linear
// in the number of bytes read.
type lineReader struct {
	r          io.Reader
	buf        []byte // len(buf) == cap(buf); valid bytes are buf[:end]
	start      int    // index of the first byte not yet returned as a line
	end        int    // one past the last byte currently buffered
	scanTo     int    // indices below scanTo are known not to hold a '\n'
	emptyReads int    // consecutive Read calls that returned (0, nil)
	maxSize    int
	err        error
}

func newLineReader(r io.Reader, initialSize, maxSize int) *lineReader {
	return &lineReader{
		r:       r,
		buf:     make([]byte, initialSize),
		maxSize: maxSize,
	}
}

// nextLine returns the next line without its terminating '\n' (and without a
// preceding '\r'). It returns io.EOF once the input is fully consumed.
func (l *lineReader) nextLine() ([]byte, error) {
	if l.scanTo < l.start {
		l.scanTo = l.start
	}
	for {
		if i := bytes.IndexByte(l.buf[l.scanTo:l.end], '\n'); i >= 0 {
			nl := l.scanTo + i
			line := l.buf[l.start:nl]
			l.start = nl + 1
			l.scanTo = l.start
			if len(line) > 0 && line[len(line)-1] == '\r' {
				line = line[:len(line)-1]
			}
			return line, nil
		}
		l.scanTo = l.end
		if l.err != nil {
			// Mirror bufio.Scanner: hand over whatever remains before
			// surfacing the error that produced it.
			if l.end > l.start {
				line := l.buf[l.start:l.end]
				l.start = l.end
				if len(line) > 0 && line[len(line)-1] == '\r' {
					line = line[:len(line)-1]
				}
				return line, nil
			}
			return nil, l.err
		}
		if err := l.fill(); err != nil {
			return nil, err
		}
	}
}

// maxConsecutiveEmptyReads matches the guard in bufio.Scanner: a Reader that
// keeps returning zero bytes without an error makes no progress.
const maxConsecutiveEmptyReads = 100

// fill makes room and reads at least one more byte into the buffer.
func (l *lineReader) fill() error {
	// Reclaim space occupied by lines already returned, but only once the
	// buffer is actually full, matching bufio.Scanner: a line handed out by
	// nextLine keeps its bytes until the storage is needed again. The line
	// currently being assembled always starts at index 0, so its bytes are
	// never moved.
	if l.end == len(l.buf) && l.start > 0 {
		copy(l.buf, l.buf[l.start:l.end])
		l.scanTo -= l.start
		l.end -= l.start
		l.start = 0
		if l.scanTo < 0 {
			l.scanTo = 0
		}
	}
	if l.end == len(l.buf) {
		if len(l.buf) >= l.maxSize {
			return bufio.ErrTooLong
		}
		newCap := len(l.buf) * 2
		if newCap > l.maxSize || newCap < 0 {
			newCap = l.maxSize
		}
		grown := make([]byte, newCap)
		copy(grown, l.buf[:l.end])
		l.buf = grown
	}
	// io.Reader permits Read to return (0, nil); retry, then give up exactly
	// where bufio.Scanner would: the counter persists across fill calls and
	// resets as soon as a read delivers data or an error.
	for {
		n, err := l.r.Read(l.buf[l.end:])
		l.end += n
		if n > 0 || err != nil {
			l.emptyReads = 0
			if err != nil {
				l.err = err
			}
			return nil
		}
		l.emptyReads++
		if l.emptyReads > maxConsecutiveEmptyReads {
			l.err = io.ErrNoProgress
			return l.err
		}
	}
}

// A Decoder reads and decodes logfmt records from an input stream.
type Decoder struct {
	pos     int
	key     []byte
	value   []byte
	lineNum int
	r       *lineReader
	line    []byte
	err     error
}

// NewDecoder returns a new decoder that reads from r.
//
// The decoder introduces its own buffering and may read data from r beyond
// the logfmt records requested.
func NewDecoder(r io.Reader) *Decoder {
	return &Decoder{
		r: newLineReader(r, initialBufferSize, bufio.MaxScanTokenSize),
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
		r: newLineReader(r, size, size),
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
	line, err := dec.r.nextLine()
	if err != nil {
		if err != io.EOF {
			dec.err = err
		}
		return false
	}
	dec.line = line
	dec.lineNum++
	dec.pos = 0
	return true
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

	start = dec.pos
	// Fast path: the first quote is the closing one and no backslash
	// precedes it. Both scans are single linear SIMD sweeps.
	p := start + 1
	if q := bytes.IndexByte(line[p:], '"'); q >= 0 {
		q += p
		if bytes.IndexByte(line[p:q], '\\') < 0 {
			dec.pos = q + 1
			if q > start+1 {
				dec.value = line[start+1 : q]
			}
			return true
		}
	}
	// Slow path: the value contains backslashes. Walk the quoted value once,
	// treating a backslash as quoting the byte that follows it.
	hasEsc := false
	i := p
	for i < len(line) {
		switch line[i] {
		case '\\':
			hasEsc = true
			i += 2
		case '"':
			dec.pos = i + 1
			if hasEsc {
				v, ok := unquoteBytes(line[start:dec.pos])
				if !ok {
					dec.syntaxError(invalidQuote)
					return false
				}
				dec.value = v
			} else if i > start+1 {
				dec.value = line[start+1 : i]
			}
			return true
		default:
			i++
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
