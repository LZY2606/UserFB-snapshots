package cpio

import (
	"bytes"
	"io"
	"io/ioutil"
)

// Reader provides sequential access to the contents of a CPIO archive.
// Reader.Next advances to the next file in the archive (including the first),
// and then Reader can be treated as an io.Reader to access the file's data.
//
// Reader understands the "newc" (070701), "crc" (070702) and portable ASCII
// "odc" (070707) header formats. For "crc" archives the data of each regular
// file is checked against the checksum stored in its header.
type Reader struct {
	r    io.Reader     // underlying file reader
	hdr  *Header       // current Header
	eof  int64         // bytes until the end of the current file
	body *bytes.Reader // verified file data of the current "crc" entry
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
	if r.hdr == nil || r.eof == 0 {
		return 0, io.EOF
	}
	rn := len(p)
	if r.eof < int64(rn) {
		rn = int(r.eof)
	}
	if r.body != nil {
		n, err = r.body.Read(p[0:rn])
	} else {
		n, err = r.r.Read(p[0:rn])
	}
	r.eof -= int64(n)
	return
}

// Next advances to the next entry in the CPIO archive. The Header.Size
// determines how many bytes can be read for the next file. Any remaining data
// in the current file is automatically discarded.
//
// io.EOF is returned at the end of the input.
func (r *Reader) Next() (*Header, error) {
	if r.hdr == nil {
		return r.next()
	}
	skp := r.hdr.pad
	if r.body == nil {
		skp += r.eof
	}
	if skp > 0 {
		_, err := io.CopyN(ioutil.Discard, r.r, skp)
		if err != nil {
			return nil, err
		}
	}
	return r.next()
}

func (r *Reader) next() (*Header, error) {
	r.eof = 0
	r.body = nil
	var magic [6]byte
	if _, err := io.ReadFull(r.r, magic[:]); err != nil {
		return nil, err
	}
	var hdr *Header
	var err error
	if bytes.Equal(magic[:], odcMagic) {
		hdr, err = readODCHeader(r.r)
	} else {
		hdr, err = readSVR4Header(r.r, magic[:])
	}
	if err != nil {
		return nil, err
	}
	if hdr.hasCRC && hdr.Mode.IsRegular() {
		if err := r.verify(hdr); err != nil {
			return nil, err
		}
	}
	r.hdr = hdr
	r.eof = hdr.Size
	return hdr, nil
}

// verify reads the data of a "crc" entry and checks it against the stored
// checksum before the entry is handed to the caller, so that callers never
// see data that failed verification.
func (r *Reader) verify(hdr *Header) error {
	data := make([]byte, hdr.Size)
	if _, err := io.ReadFull(r.r, data); err != nil {
		return err
	}
	if hdr.pad > 0 {
		if _, err := io.CopyN(ioutil.Discard, r.r, hdr.pad); err != nil {
			return err
		}
		hdr.pad = 0
	}
	h := NewHash()
	h.Write(data)
	if h.Sum32() != hdr.Checksum {
		return ErrChecksum
	}
	r.body = bytes.NewReader(data)
	return nil
}
