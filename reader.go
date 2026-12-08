package mkvparse

import (
	"errors"
	"fmt"
	"io"
	"os"
	"sync"
)

// ErrMalformed is returned when the parsed EBML structure violates the
// formatting rules (invalid IDs or lengths, a child extending past its
// parent's declared end, unsupported numeric widths, ...).
//
// Use errors.Is(err, mkvparse.ErrMalformed) to detect structural problems.
var ErrMalformed = errors.New("mkvparse: malformed EBML structure")

// errBoundaryEOF is an internal control signal: the reader reached its end
// while trying to read the first byte of a new element ID, i.e. the stream
// ended exactly on an element boundary. It wraps io.EOF so that ordinary
// EOF checks still work.
var errBoundaryEOF = fmt.Errorf("%w: end of stream at element boundary", io.EOF)

func malformedError(format string, args ...interface{}) error {
	return fmt.Errorf("%w: %s", ErrMalformed, fmt.Sprintf(format, args...))
}

func truncatedError(format string, args ...interface{}) error {
	return fmt.Errorf("%w: %s", io.ErrUnexpectedEOF, fmt.Sprintf(format, args...))
}

const (
	// fileBufferSize amortises the cost of the many small header/payload
	// reads over bulk Read calls for file/stream readers.
	fileBufferSize = 1024
	// memoryBufferSize keeps read-ahead copies small for in-memory readers
	// (bytes.Reader / bytes.Buffer), where seeking is cheap.
	memoryBufferSize = 8 * 1024
)

var fileBufferPool = sync.Pool{
	New: func() interface{} {
		b := make([]byte, fileBufferSize)
		return &b
	},
}

// fastReader buffers the underlying reader in chunks. The parser issues many
// tiny reads (one byte for a VINT first byte, a few bytes for ID
// continuations); serving those from a userspace buffer avoids a Read
// syscall per header byte while keeping logical byte positions exact.
//
// When the underlying reader implements io.ReaderAt (*os.File and
// *bytes.Reader do), buffer refills use positional reads at the tracked
// logical offset and skips are pure pointer/offset arithmetic: no Seek
// syscall is needed to jump over a skipped element's payload.
type fastReader struct {
	r io.Reader

	buf  []byte
	head int // index of the first unconsumed byte in buf
	fill int // number of valid bytes in buf

	// pos is the number of logical bytes handed out to the parser so far.
	pos int64
	// end is the known total length of the stream in logical bytes, or -1
	// when it cannot be determined. It is used to make skips truncation-safe.
	end int64

	eof    bool
	pooled bool
	readAt bool
}

func newFastReader(r io.Reader) *fastReader {
	f := &fastReader{
		r:   r,
		end: -1,
	}
	if _, ok := r.(io.ReaderAt); ok {
		f.readAt = true
	}
	switch s := r.(type) {
	case *os.File:
		// Reuse a buffer across parses (the scan service parses many files
		// in one process).
		if p, ok := fileBufferPool.Get().(*[]byte); ok && p != nil && len(*p) == fileBufferSize {
			f.buf = *p
			f.pooled = true
		} else {
			f.buf = make([]byte, fileBufferSize)
		}
		if st, err := s.Stat(); err == nil {
			f.end = st.Size()
		}
	case interface{ Len() int }:
		// bytes.Reader and bytes.Buffer report the number of unread bytes;
		// Parse is always called on a reader positioned at its start.
		f.buf = make([]byte, memoryBufferSize)
		f.end = int64(s.Len())
	default:
		f.buf = make([]byte, fileBufferSize)
	}
	return f
}

// release returns the pooled buffer (if any) to the pool. It is called once
// Parse has finished with the reader; all payload data handed to handlers is
// copied into independently owned slices.
func (f *fastReader) release() {
	if f.pooled {
		b := f.buf
		f.buf = nil
		fileBufferPool.Put(&b)
		f.pooled = false
	}
}

// refill loads the next chunk into f.buf. It is called only when the buffer
// has been fully consumed, so f.pos is the absolute logical offset of the
// next byte.
func (f *fastReader) refill() (int, error) {
	f.head, f.fill = 0, 0
	if f.eof {
		return 0, io.EOF
	}
	var n int
	var err error
	if f.readAt {
		ra := f.r.(io.ReaderAt)
		n, err = ra.ReadAt(f.buf, f.pos)
	} else {
		n, err = f.r.Read(f.buf)
	}
	f.fill = n
	if err != nil {
		if errors.Is(err, io.EOF) {
			f.eof = true
		} else {
			return 0, err
		}
	}
	if n == 0 && f.eof {
		return 0, io.EOF
	}
	return n, nil
}

// Read implements io.Reader.
func (f *fastReader) Read(p []byte) (int, error) {
	if len(p) == 0 {
		return 0, nil
	}
	if f.head == f.fill {
		if _, err := f.refill(); err != nil && f.fill == 0 {
			return 0, err
		}
	}
	n := copy(p, f.buf[f.head:f.fill])
	f.head += n
	f.pos += int64(n)
	if f.head == f.fill && f.eof {
		return n, io.EOF
	}
	return n, nil
}

// Seek implements io.Seeker. Only forward seeks from the current position are
// used by the parser (skipping an element's payload); other modes fall back
// to delegating to the underlying seeker after discarding the buffer.
func (f *fastReader) Seek(offset int64, whence int) (int64, error) {
	if whence == io.SeekCurrent && offset >= 0 {
		return f.skipForward(offset)
	}
	if seeker, ok := f.r.(io.Seeker); ok {
		f.head, f.fill = 0, 0
		f.eof = false
		pos, err := seeker.Seek(offset, whence)
		if err == nil {
			f.pos = pos
		}
		return pos, err
	}
	return 0, fmt.Errorf("fastReader: underlying reader does not support seeking")
}

// skipForward advances the logical position by n bytes without exposing the
// skipped bytes. When the stream length is known the skip is validated
// against it; positional readers advance the offset arithmetically, while
// sequential readers seek or discard the bytes. A truncated skip is reported
// as io.ErrUnexpectedEOF.
func (f *fastReader) skipForward(n int64) (int64, error) {
	if n < 0 {
		return f.pos, malformedError("negative skip length %d", n)
	}
	if f.end >= 0 && f.pos+n > f.end {
		return f.pos, truncatedError("cannot skip %d bytes at offset %d: stream ends at %d", n, f.pos, f.end)
	}

	buffered := int64(f.fill - f.head)
	if n <= buffered {
		f.head += int(n)
		f.pos += n
		return f.pos, nil
	}
	n -= buffered
	f.head = f.fill
	f.pos += buffered

	if f.readAt {
		// Positional reads are used for refills: just move the logical
		// offset and drop the consumed buffer.
		f.pos += n
		f.head, f.fill = 0, 0
		f.eof = false
		return f.pos, nil
	}

	// The buffer is now empty and the underlying sequential reader is
	// positioned at f.pos. Prefer a real seek for large skips.
	if seeker, ok := f.r.(io.Seeker); ok {
		pos, err := seeker.Seek(n, io.SeekCurrent)
		if err == nil {
			f.pos = pos
			f.head, f.fill = 0, 0
			f.eof = false
			return f.pos, nil
		}
		// A seek failure is non-fatal: fall through to discarding bytes.
	}

	remaining := n
	discard := make([]byte, memoryBufferSize)
	for remaining > 0 {
		want := int64(len(discard))
		if want > remaining {
			want = remaining
		}
		nn, err := io.ReadFull(f, discard[:want])
		remaining -= int64(nn)
		if err != nil {
			return f.pos, truncatedError("short skip: %d of %d bytes available", n-remaining, n)
		}
	}
	return f.pos, nil
}
