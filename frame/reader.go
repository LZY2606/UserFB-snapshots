package frame

import (
	"bytes"
	"errors"
	"io"
	"slices"
)

const (
	bufferSize = 4096
	newline    = byte(10)
	cr         = byte(13)
	colon      = byte(58)
	nullByte   = byte(0)

	// minReadBufferSize is the smallest internal read buffer. It matches the
	// lower bound applied by bufio.NewReaderSize.
	minReadBufferSize = 16

	// headerBlockInitCap is the initial capacity of the per-frame buffer that
	// holds the command and raw header lines. Every string stored in the
	// returned Frame aliases this buffer, so a whole header section costs a
	// single allocation instead of one allocation per header field.
	headerBlockInitCap = 512
)

var (
	ErrInvalidCommand     = errors.New("invalid command")
	ErrInvalidFrameFormat = errors.New("invalid frame format")
)

// bufferedReader is a small buffering reader used by Reader.
//
// It exists because bufio.Reader.ReadLine returns slices that alias its
// reusable internal buffer (and, since Go 1.26, clears the EOF error for a
// final non-empty line), both of which make line assembly depend on buffer
// size and transport segmentation. This implementation scans for line
// terminators itself, copies line content into caller-owned buffers, and
// keeps the underlying read error sticky while still delivering any data
// returned together with it.
type bufferedReader struct {
	src io.Reader
	buf []byte
	pos int   // index of the first unconsumed byte in buf
	end int   // index one past the last valid byte in buf
	err error // sticky error from src
}

func newBufferedReader(src io.Reader, size int) *bufferedReader {
	if size < minReadBufferSize {
		size = minReadBufferSize
	}
	return &bufferedReader{
		src: src,
		buf: make([]byte, size),
	}
}

// fill compacts consumed bytes to the front of buf and reads one more chunk
// from the source when space remains.
func (b *bufferedReader) fill() {
	if b.pos > 0 {
		copy(b.buf, b.buf[b.pos:b.end])
		b.end -= b.pos
		b.pos = 0
	}
	if b.end >= len(b.buf) {
		return
	}
	n, err := b.src.Read(b.buf[b.end:])
	b.end += n
	if err != nil && b.err == nil {
		b.err = err
	}
}

// Read implements io.Reader. Buffered bytes are served first; when the
// buffer is empty the source is read directly into p to avoid a copy.
func (b *bufferedReader) Read(p []byte) (int, error) {
	if len(p) == 0 {
		return 0, nil
	}
	if b.pos < b.end {
		n := copy(p, b.buf[b.pos:b.end])
		b.pos += n
		return n, nil
	}
	if b.err != nil {
		return 0, b.err
	}
	n, err := b.src.Read(p)
	if err != nil && b.err == nil {
		b.err = err
	}
	return n, err
}

// readByte returns the next byte from the stream.
func (b *bufferedReader) readByte() (byte, error) {
	for b.pos >= b.end {
		if b.err != nil {
			return 0, b.err
		}
		b.fill()
	}
	c := b.buf[b.pos]
	b.pos++
	return c, nil
}

// readLine appends the content of one line to dst. The terminating LF is
// removed and a single trailing CR (CR-LF) is stripped. It returns
// complete=true when the line ended with LF. If the source ends before the
// LF, complete is false and the source error (usually io.EOF) is returned;
// dst then holds the partial line. The appended bytes are always copies into
// dst and never alias b.buf.
func (b *bufferedReader) readLine(dst *[]byte) (complete bool, err error) {
	for {
		if b.pos < b.end {
			rest := b.buf[b.pos:b.end]
			if i := bytes.IndexByte(rest, newline); i >= 0 {
				// Append the whole line content. The optional CR of a CRLF
				// terminator is trimmed from the assembled destination
				// afterwards, so it is handled even when the CR and LF
				// arrive in different reads.
				*dst = append(*dst, rest[:i]...)
				b.pos += i + 1
				if n := len(*dst); n > 0 && (*dst)[n-1] == cr {
					*dst = (*dst)[:n-1]
				}
				return true, nil
			}
			// No terminator in the buffered chunk: keep the bytes and refill.
			*dst = append(*dst, rest...)
			b.pos = b.end
		}
		if b.err != nil {
			return false, b.err
		}
		b.fill()
	}
}

// The Reader type reads STOMP frames from a buffered io.Reader.
// The buffer size controls buffering only; it does not limit the size of
// frame commands, headers, or bodies, and the parsed result is independent
// of how the underlying transport segments its reads.
type Reader struct {
	br  *bufferedReader
	cmd []byte // reusable scratch for the command line
}

// NewReader creates a Reader with the default underlying buffer size.
func NewReader(reader io.Reader) *Reader {
	return NewReaderSize(reader, bufferSize)
}

// NewReaderSize creates a Reader with an underlying bufferSize
// of the specified size.
func NewReaderSize(reader io.Reader, bufferSize int) *Reader {
	return &Reader{
		br:  newBufferedReader(reader, bufferSize),
		cmd: make([]byte, 0, 64),
	}
}

// Read a STOMP frame from the input. If the input contains one
// or more heart-beat characters and no frame, then nil will
// be returned for the frame. Calling programs should always check
// for a nil frame.
func (r *Reader) Read() (*Frame, error) {
	// Read the command line into reusable scratch. Empty lines (heartbeats)
	// and truncated streams are handled before any per-frame allocation.
	r.cmd = r.cmd[:0]
	complete, err := r.br.readLine(&r.cmd)
	if !complete {
		if err == nil {
			err = io.EOF
		}
		return nil, err
	}
	if len(r.cmd) == 0 {
		// Received a heart-beat newline char (or cr-lf).
		return nil, nil
	}

	switch bytesToString(r.cmd) {
	// TODO(jpj): Is it appropriate to perform validation on the
	// command at this point. Probably better to validate higher up,
	// this way this type can be useful for any other non-STOMP protocols
	// which happen to use the same frame format.
	case CONNECT, STOMP, SEND, SUBSCRIBE,
		UNSUBSCRIBE, ACK, NACK, BEGIN,
		COMMIT, ABORT, DISCONNECT, CONNECTED,
		MESSAGE, RECEIPT, ERROR:
		// valid command
	default:
		return nil, ErrInvalidCommand
	}

	// block owns the command and all raw header lines for this frame. The
	// strings built below alias this buffer; because each frame gets its own
	// block, a returned Frame is never affected by later reads.
	block := make([]byte, 0, headerBlockInitCap)
	block = append(block, r.cmd...)
	commandLen := len(block)
	block = append(block, newline)

	headerCount := 0
	for {
		lineStart := len(block)
		complete, err = r.br.readLine(&block)
		if !complete {
			// Stream ended in the middle of a header line.
			return nil, err
		}
		if len(block) == lineStart {
			// Empty line means end of headers.
			break
		}
		// Mark the line boundary inside block.
		block = append(block, newline)
		headerCount++
	}

	f := &Frame{
		Command: bytesToString(block[:commandLen]),
		Header:  &Header{},
	}

	if headerCount > 0 {
		// One backing array for all key/value strings; the strings themselves
		// are zero-copy slices of block (or its in-place unescaped regions).
		entries := make([]string, 2*headerCount)
		escapeHeaders := headersShouldBeEscaped(f.Command)

		pos := commandLen + 1 // skip the command line and its marker
		for i := 0; i < headerCount; i++ {
			relEnd := bytes.IndexByte(block[pos:], newline)
			if relEnd < 0 {
				return nil, ErrInvalidFrameFormat
			}
			lineEnd := pos + relEnd
			line := block[pos:lineEnd]

			index := bytes.IndexByte(line, colon)
			if index <= 0 {
				// Colon is missing or the header name is zero length.
				return nil, ErrInvalidFrameFormat
			}

			key := line[:index]
			value := line[index+1:]
			if escapeHeaders {
				key = unescapeInPlace(key)
				value = unescapeInPlace(value)
			}

			entries[2*i] = bytesToString(key)
			entries[2*i+1] = bytesToString(value)
			pos = lineEnd + 1
		}
		f.Header.slice = entries
	}

	// Get content length from the headers.
	if contentLength, ok, err := f.Header.ContentLength(); err != nil {
		// Malformed content-length: return the parse error unchanged.
		return nil, err
	} else if ok {
		// Content length specified in the header, so read exactly that many
		// body bytes. The body buffer grows with the data instead of being
		// allocated up front: content-length comes from untrusted input.
		f.Body, err = readBody(r.br, contentLength)
		if err != nil {
			return nil, err
		}

		// Read the next byte and verify that it is a null byte.
		terminator, err := r.br.readByte()
		if err != nil {
			return nil, err
		}
		if terminator != nullByte {
			return nil, ErrInvalidFrameFormat
		}
	} else {
		// No content-length: the body runs until the terminating null byte.
		f.Body, err = r.readBodyUntilNull()
		if err != nil {
			return nil, err
		}
	}

	return f, nil
}

// bodyChunkSize is the initial capacity used while assembling a
// content-length body larger than one chunk.
const bodyChunkSize = 64 * 1024

// readBody reads exactly n bytes. The buffer grows as data arrives instead of
// being allocated up front, because n comes from the untrusted content-length
// header: a few bytes on the wire must not be able to allocate gigabytes.
// A read that completes the body together with an error (some readers return
// the final error with the final bytes) is treated as success; the frame
// terminator check then decides whether the stream is well-formed.
func readBody(r io.Reader, n int) ([]byte, error) {
	initial := n
	if initial > bodyChunkSize {
		initial = bodyChunkSize
	}
	body := make([]byte, 0, initial)
	for len(body) < n {
		if len(body) == cap(body) {
			body = slices.Grow(body, min(n-len(body), cap(body)))
		}
		end := min(n, cap(body))
		m, err := r.Read(body[len(body):end])
		body = body[:len(body)+m]
		if len(body) == n {
			return body, nil
		}
		if err != nil {
			return nil, err
		}
	}
	return body, nil
}

// readBodyUntilNull reads a body without content-length up to and including
// the first null byte, returning the body without that delimiter. The null
// byte is consumed. A missing null before the source ends returns the
// source error (io.EOF for a cleanly ended stream).
func (r *Reader) readBodyUntilNull() ([]byte, error) {
	b := r.br
	var body []byte
	for {
		if b.pos >= b.end {
			if b.err != nil {
				return nil, b.err
			}
			b.fill()
			continue
		}

		chunk := b.buf[b.pos:b.end]
		if i := bytes.IndexByte(chunk, nullByte); i >= 0 {
			body = append(body, chunk[:i]...)
			b.pos += i + 1 // consume the null delimiter
			if body == nil {
				// Preserve the non-nil empty body produced by the previous
				// implementation for a zero-length body.
				body = []byte{}
			}
			return body, nil
		}

		body = append(body, chunk...)
		b.pos = b.end
	}
}

// unescapeInPlace decodes STOMP header escape sequences in b and compacts
// the result toward the beginning of b. Recognized sequences are
// \r \n \c and \\; an unrecognized backslash sequence is preserved
// verbatim. Decoded output is never longer than the input, which makes
// in-place compaction safe. The returned slice aliases b and may be shorter.
func unescapeInPlace(b []byte) []byte {
	w := 0
	for i := 0; i < len(b); i++ {
		if b[i] == '\\' && i+1 < len(b) {
			switch b[i+1] {
			case 'r':
				b[w] = cr
				i++
				w++
				continue
			case 'n':
				b[w] = newline
				i++
				w++
				continue
			case 'c':
				b[w] = colon
				i++
				w++
				continue
			case '\\':
				b[w] = '\\'
				i++
				w++
				continue
			}
		}
		b[w] = b[i]
		w++
	}
	return b[:w]
}
