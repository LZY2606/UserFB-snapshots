package prefetch

import (
	"bytes"
	"errors"
	"io"
	"os"
)

// Hard upper bound on the uncompressed size advertised by a MAM header.
// Real prefetch files are small; the bound exists so a corrupted size field
// cannot trigger a multi gigabyte allocation. The value is generous enough
// to accept every legitimate sample while keeping damage handling cheap.
const maxUncompressedSize = 64 * 1024 * 1024

// maxReadSize is the largest single ReadAt buffer used while loading a file
// whose total length is unknown. Reads past the available data simply return
// io.EOF with a zero filled buffer, exactly like reading past the end of a
// regular file.
const maxReadSize = 8 * 1024 * 1024

// loadBlockSize bounds each individual read while buffering a file, keeping
// allocation proportional to the bytes that actually exist.
const loadBlockSize = 32 * 1024

var (
	errPrefetchTruncated = errors.New("prefetch: truncated file")
	errPrefetchCorrupt   = errors.New("prefetch: corrupt file structure")
	errBadSignature      = errors.New("Not a prefetch file (bad signature).")
)

// boundedReaderAt wraps an arbitrary ReaderAt and caps every single read at
// maxReadSize bytes so a corrupted length field cannot turn into an
// unbounded allocation on a stream that does not expose its total length.
type boundedReaderAt struct {
	reader io.ReaderAt
}

func (b boundedReaderAt) ReadAt(p []byte, off int64) (int, error) {
	if len(p) <= maxReadSize {
		return b.reader.ReadAt(p, off)
	}

	total := 0
	for len(p) > 0 {
		chunk := p
		if len(chunk) > maxReadSize {
			chunk = chunk[:maxReadSize]
		}
		n, err := b.reader.ReadAt(chunk, off)
		total += n
		if err != nil {
			return total, err
		}
		p = p[n:]
		off += int64(n)
	}
	return total, nil
}

// readAtFull reads exactly len(buf) bytes at off. A short read (including
// io.EOF) means the file is truncated and is reported as such; unexpected
// reader errors are passed through unchanged.
func readAtFull(reader io.ReaderAt, buf []byte, off int64) error {
	for len(buf) > 0 {
		n, err := reader.ReadAt(buf, off)
		if err == io.EOF {
			return errPrefetchTruncated
		}
		if err != nil {
			return err
		}
		if n == 0 {
			return errPrefetchTruncated
		}
		buf = buf[n:]
		off += int64(n)
	}
	return nil
}

// loadFile reads up to maxSize bytes starting at off in small blocks and
// returns the bytes actually read. Growing the buffer block by block keeps
// the peak and cumulative allocations proportional to the data that really
// exists, so a length unknown stream that ends after a few hundred bytes
// never pays for a multi megabyte upfront buffer. A short read (including
// io.EOF) terminates the load without error, mirroring the original
// behaviour of reading into an oversized buffer.
func loadFile(reader io.ReaderAt, off int64, maxSize int) ([]byte, error) {
	if maxSize <= 0 {
		return []byte{}, nil
	}

	result := make([]byte, 0, loadBlockSize)
	for len(result) < maxSize {
		want := maxSize - len(result)
		if want > loadBlockSize {
			want = loadBlockSize
		}
		block := make([]byte, want)
		n, err := reader.ReadAt(block, off+int64(len(result)))
		result = append(result, block[:n]...)
		if err == io.EOF {
			return result, nil
		}
		if err != nil {
			return nil, err
		}
		if n < want {
			return result, nil
		}
	}
	return result, nil
}

// byteReader is an io.ReaderAt over a byte slice that also reports its
// length, used for decompressed data and in memory callers.
type byteReader struct {
	data []byte
}

func (b *byteReader) ReadAt(p []byte, off int64) (int, error) {
	if off < 0 || off >= int64(len(b.data)) {
		return 0, io.EOF
	}
	n := copy(p, b.data[off:])
	if n < len(p) {
		return n, io.EOF
	}
	return n, nil
}

func (b *byteReader) len() int {
	return len(b.data)
}

// knownLength reports the total byte count when the reader exposes its
// length directly, enabling a single exact sized allocation instead of
// block wise growth. The third result is false for generic streams.
func knownLength(reader io.ReaderAt) (int64, bool) {
	switch r := reader.(type) {
	case boundedReaderAt:
		return knownLength(r.reader)
	case *byteReader:
		return int64(r.len()), true
	case *bytes.Reader:
		// ReadAt does not move the read pointer, so Len() is the size.
		return int64(r.Len()), true
	case *os.File:
		info, err := r.Stat()
		if err != nil {
			return 0, false
		}
		return info.Size(), true
	default:
		return 0, false
	}
}

// loadRange loads up to maxSize bytes at off, using one exact sized
// allocation when the reader knows its own length and falling back to
// block wise growth otherwise.
func loadRange(reader io.ReaderAt, off int64, maxSize int) ([]byte, error) {
	if size, ok := knownLength(reader); ok {
		available := size - off
		if available <= 0 {
			return []byte{}, nil
		}
		want := maxSize
		if int64(want) > available {
			want = int(available)
		}
		data := make([]byte, want)
		n, err := reader.ReadAt(data, off)
		if err == io.EOF {
			err = nil
		}
		if err != nil {
			return nil, err
		}
		return data[:n], nil
	}
	return loadFile(reader, off, maxSize)
}
