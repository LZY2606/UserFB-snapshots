package cpio

import (
	"bytes"
	"io"
)

// readBufferSize is the size of the reusable scratch buffer used to skip over
// entry data. It is deliberately modest: all data that is not handed to the
// caller is streamed through it, so memory use does not depend on entry size.
const readBufferSize = 32 << 10

// Reader provides sequential access to the contents of a CPIO archive.
// Reader.Next advances to the next file in the archive (including the first),
// and then Reader can be treated as an io.Reader to access the file's data.
//
// Reader understands the "newc" (070701), "crc" (070702) and portable ASCII
// "odc" (070707) header formats. For "crc" archives the data of each regular
// file is checked against the checksum stored in its header.
type Reader struct {
	r       io.Reader // underlying file reader
	hdr     *Header   // current Header
	eof     int64     // bytes until the end of the current file
	sum     digest    // running checksum for the current "crc" entry
	hashing bool      // current entry's data is being checksummed
	buf     []byte    // reusable scratch buffer for skipped data
	err     error     // sticky terminal error
	done    bool      // TRAILER has been read
}

// NewReader creates a new Reader reading from r.
func NewReader(r io.Reader) *Reader {
	return &Reader{
		r: r,
	}
}

// Read reads from the current file in the CPIO archive. It returns (0, io.EOF)
// when it reaches the end of that file, until Next is called to advance to the
// next file.
//
// Calling Read on special types like TypeLink, TypeSymlink, TypeChar,
// TypeBlock, TypeDir, and TypeFifo returns (0, io.EOF) regardless of what the
// Header.Size claims.
func (r *Reader) Read(p []byte) (n int, err error) {
	if r.hdr == nil {
		return 0, io.EOF
	}
	if r.err != nil {
		return 0, r.err
	}
	if r.eof == 0 {
		return 0, io.EOF
	}
	rn := len(p)
	if int64(rn) > r.eof {
		rn = int(r.eof)
	}
	n, err = r.r.Read(p[:rn])
	if n > 0 {
		if r.hashing {
			r.sum.Write(p[:n])
		}
		r.eof -= int64(n)
	}
	if err != nil {
		if err == io.EOF {
			if r.eof == 0 {
				// The entry ended exactly where the header said it would.
				err = nil
			} else {
				err = io.ErrUnexpectedEOF
			}
		}
		if err != nil {
			r.err = err
			return n, err
		}
	}
	if r.eof == 0 && r.hashing {
		r.hashing = false
		if r.sum.Sum32() != r.hdr.Checksum {
			r.err = ErrChecksum
			return n, ErrChecksum
		}
	}
	return n, nil
}

// Next advances to the next entry in the CPIO archive. The Header.Size
// determines how many bytes can be read for the next file. Any remaining data
// in the current file is automatically discarded.
//
// io.EOF is returned at the end of the input.
func (r *Reader) Next() (*Header, error) {
	if r.done {
		return nil, io.EOF
	}
	if r.err != nil {
		return nil, r.err
	}
	if r.hdr != nil {
		if err := r.finishEntry(); err != nil {
			r.err = err
			return nil, err
		}
	}
	return r.next()
}

// finishEntry consumes any unread data of the current entry, checks its
// checksum if applicable, and skips the padding that follows it.
func (r *Reader) finishEntry() error {
	if r.eof > 0 {
		if err := r.drainData(r.eof, r.hashing); err != nil {
			return err
		}
		r.eof = 0
	}
	// Verify before consuming the trailing padding: the checksum covers only
	// the file data, and a mismatch must be reported even if the padding that
	// follows is damaged.
	if r.hashing {
		r.hashing = false
		if r.sum.Sum32() != r.hdr.Checksum {
			return ErrChecksum
		}
	}
	if r.hdr.pad > 0 {
		if err := r.discard(r.hdr.pad); err != nil {
			return err
		}
		r.hdr.pad = 0
	}
	return nil
}

func (r *Reader) next() (*Header, error) {
	r.eof = 0
	r.hashing = false
	r.sum.Reset()

	var magic [6]byte
	if err := readFull(r.r, magic[:]); err != nil {
		return nil, err
	}
	isODC := bytes.Equal(magic[:], odcMagic)
	if !isODC && !validSVR4Magic(magic[:]) {
		return nil, ErrHeader
	}
	var hdr *Header
	var err error
	if isODC {
		hdr, err = readODCHeader(r.r)
	} else {
		hdr, err = readSVR4Header(r.r, magic[:])
	}
	if err != nil {
		if err == io.EOF {
			// The TRAILER entry terminates the archive.
			r.done = true
			return nil, io.EOF
		}
		return nil, err
	}
	if hdr.hasCRC && hdr.Mode.IsRegular() {
		r.sum.Reset()
		if hdr.Size == 0 {
			// The checksum of an empty file is zero.
			if hdr.Checksum != 0 {
				r.err = ErrChecksum
				return nil, ErrChecksum
			}
		} else {
			r.hashing = true
		}
	}
	r.hdr = hdr
	r.eof = hdr.Size
	return hdr, nil
}

// WriteTo writes the remaining data of the current file to w. It is the
// io.WriterTo implementation used by io.Copy, and avoids allocating a fresh
// copy buffer for every entry.
func (r *Reader) WriteTo(w io.Writer) (n int64, err error) {
	if r.hdr == nil {
		return 0, nil
	}
	if r.err != nil {
		return 0, r.err
	}
	if r.eof == 0 {
		return 0, nil
	}
	if r.buf == nil {
		r.buf = make([]byte, readBufferSize)
	}
	empty := 0
	for r.eof > 0 {
		k := int64(len(r.buf))
		if k > r.eof {
			k = r.eof
		}
		m, rerr := r.r.Read(r.buf[:k])
		if m > 0 {
			if r.hashing {
				r.sum.Write(r.buf[:m])
			}
			wn, werr := w.Write(r.buf[:m])
			n += int64(wn)
			r.eof -= int64(m)
			empty = 0
			if werr != nil {
				return n, werr
			}
			if wn != m {
				return n, io.ErrShortWrite
			}
		}
		if r.eof == 0 {
			break
		}
		if rerr != nil {
			if rerr == io.EOF {
				rerr = io.ErrUnexpectedEOF
			}
			r.err = rerr
			return n, rerr
		}
		if m == 0 {
			empty++
			if empty >= 100 {
				r.err = io.ErrNoProgress
				return n, io.ErrNoProgress
			}
		}
	}
	if r.hashing {
		r.hashing = false
		if r.sum.Sum32() != r.hdr.Checksum {
			r.err = ErrChecksum
			return n, ErrChecksum
		}
	}
	return n, nil
}

// readFull reads exactly len(p) bytes, reporting a short input as
// io.ErrUnexpectedEOF: an archive that ends before its TRAILER is truncated.
// It gives up with io.ErrNoProgress if the underlying reader keeps returning
// no data and no error, so that a misbehaving reader cannot stall the parser.
func readFull(r io.Reader, p []byte) error {
	n, empty := 0, 0
	for n < len(p) {
		m, err := r.Read(p[n:])
		if m > 0 {
			n += m
			empty = 0
		}
		if n == len(p) {
			return nil
		}
		if err != nil {
			if err == io.EOF {
				return io.ErrUnexpectedEOF
			}
			return err
		}
		if m == 0 {
			empty++
			if empty >= 100 {
				return io.ErrNoProgress
			}
		}
	}
	return nil
}

// consume reads exactly n bytes from the underlying reader, optionally feeding
// them to the checksum. It reports a short input as io.ErrUnexpectedEOF.
func (r *Reader) consume(n int64, hash bool) error {
	if r.buf == nil {
		r.buf = make([]byte, readBufferSize)
	}
	empty := 0
	for n > 0 {
		k := int64(len(r.buf))
		if k > n {
			k = n
		}
		m, err := r.r.Read(r.buf[:k])
		if m > 0 {
			if hash {
				r.sum.Write(r.buf[:m])
			}
			n -= int64(m)
			r.eof -= int64(m)
			empty = 0
		}
		if n == 0 {
			return nil
		}
		if err != nil {
			if err == io.EOF {
				return io.ErrUnexpectedEOF
			}
			return err
		}
		if m == 0 {
			empty++
			if empty >= 100 {
				return io.ErrNoProgress
			}
		}
	}
	return nil
}

// drainData consumes and optionally checksums n bytes of entry data.
func (r *Reader) drainData(n int64, hash bool) error {
	return r.consume(n, hash)
}

// discard consumes n bytes of padding without checksumming them.
func (r *Reader) discard(n int64) error {
	return r.consume(n, false)
}
