// © 2016 Steve McCoy under the MIT license. See LICENSE for details.

package ogg

import (
	"bytes"
	"errors"
	"fmt"
	"io"
)

// CommitReceipt records a group of audio packets that a recorder has
// finished appending to an ogg stream.
//
// Page is the sequence number of the group's last page, Offset is the byte
// offset of that page from the beginning of the recording, CRC is the CRC
// field stored in that page's header, and Granule is that page's granule
// position. The recorder must only produce a receipt after every page of the
// group has been written successfully, and the caller is responsible for
// persisting the media before persisting the receipt.
type CommitReceipt struct {
	Page    uint32
	Offset  int64
	CRC     uint32
	Granule int64
}

// ResumeState describes the last safely committed point in a recording.
//
// Offset is the number of bytes that may be retained; a caller that wants to
// discard a partially written trailing group should truncate the recording to
// this length. NextPage is the page sequence number to use when encoding the
// next group. Granule is the granule position of the latest committed page.
//
// Closed is true when a complete end-of-stream page is present. In that case
// there is nothing to resume and Offset is the end of that page.
//
// Committed is true when a receipt matched a page in the contiguous valid
// prefix of the recording. If no receipt matches and the stream is not
// closed, Offset and NextPage are zero, so the caller can discard the
// uncommitted prefix and start a new stream from scratch.
type ResumeState struct {
	Serial    uint32
	Offset    int64
	NextPage  uint32
	Granule   int64
	Closed    bool
	Committed bool
}

// NewEncoderAt creates an ogg encoder whose first page has the page sequence
// number page. It is useful for appending to an existing logical stream after
// a recovery.
func NewEncoderAt(serial, page uint32, w io.Writer) *Encoder {
	return &Encoder{serial: serial, page: page, w: w}
}

// NewEncoder returns an encoder that continues the stream described by s at
// s.NextPage. The caller is responsible for truncating the recording to
// s.Offset and positioning the writer at that offset before encoding.
func (s ResumeState) NewEncoder(w io.Writer) *Encoder {
	return NewEncoderAt(s.Serial, s.NextPage, w)
}

var (
	// ErrNoBOS is returned when a recording does not begin with a valid
	// beginning-of-stream page for the expected serial.
	ErrNoBOS = errors.New("ogg: recording does not begin with a valid beginning-of-stream page")

	// ErrBadSerial is returned when the first page's serial number differs
	// from the expected serial number.
	ErrBadSerial = errors.New("ogg: recording serial does not match expected serial")

	// ErrBadFirstPage is returned when the first page is not page sequence
	// zero.
	ErrBadFirstPage = errors.New("ogg: recording does not begin with page sequence zero")
)

// errStopScan marks a page that cannot be part of the strictly contiguous
// valid prefix: a short read, a bad capture pattern, a bad CRC, or another
// malformed header. Scanning stops at such a page rather than resynchronizing
// on a later OggS capture pattern.
var errStopScan = errors.New("ogg: end of contiguous valid pages")

// scannedPage is the header information needed to validate a page and match
// it against a receipt. The payload itself is read only to compute the CRC.
type scannedPage struct {
	headerType byte
	granule    int64
	serial     uint32
	page       uint32
	crc        uint32
	lastLacing byte
	length     int64
}

// readScannedPage reads exactly one page at off and validates its structure
// and CRC. It does not resynchronize: if the bytes at off are not a valid ogg
// page, errStopScan is returned. Any other error is a failure of the reader
// itself and is returned unchanged.
func readScannedPage(r io.ReadSeeker, off int64) (scannedPage, error) {
	if _, err := r.Seek(off, io.SeekStart); err != nil {
		return scannedPage{}, err
	}

	var hdr [headsz]byte
	if _, err := io.ReadFull(r, hdr[:]); err != nil {
		return scannedPage{}, stopOnEOF(err)
	}
	if !bytes.Equal(hdr[0:4], oggs) || hdr[4] != 0 {
		return scannedPage{}, errStopScan
	}

	nsegs := int(hdr[26])
	if nsegs < 1 {
		return scannedPage{}, errStopScan
	}

	var segtbl [mss]byte
	if _, err := io.ReadFull(r, segtbl[:nsegs]); err != nil {
		return scannedPage{}, stopOnEOF(err)
	}

	payloadLen := 0
	for _, l := range segtbl[:nsegs] {
		payloadLen += int(l)
	}

	storedCRC := byteOrder.Uint32(hdr[22:26])
	// The CRC covers the whole page with the CRC field zeroed.
	hdr[22], hdr[23], hdr[24], hdr[25] = 0, 0, 0, 0
	crc := crc32Update(0, hdr[:])
	crc = crc32Update(crc, segtbl[:nsegs])

	var chunk [4096]byte
	for remaining := payloadLen; remaining > 0; {
		n := len(chunk)
		if n > remaining {
			n = remaining
		}
		if _, err := io.ReadFull(r, chunk[:n]); err != nil {
			return scannedPage{}, stopOnEOF(err)
		}
		crc = crc32Update(crc, chunk[:n])
		remaining -= n
	}
	if crc != storedCRC {
		return scannedPage{}, errStopScan
	}

	return scannedPage{
		headerType: hdr[5],
		granule:    int64(byteOrder.Uint64(hdr[6:14])),
		serial:     byteOrder.Uint32(hdr[14:18]),
		page:       byteOrder.Uint32(hdr[18:22]),
		crc:        storedCRC,
		lastLacing: segtbl[nsegs-1],
		length:     int64(headsz + nsegs + payloadLen),
	}, nil
}

// stopOnEOF converts the two end-of-input errors into errStopScan while
// leaving real reader failures intact.
func stopOnEOF(err error) error {
	if err == io.EOF || err == io.ErrUnexpectedEOF {
		return errStopScan
	}
	return err
}

// ResumeRecording examines a seekable recording and reports the last point
// that can be retained safely.
//
// The recording must begin with a valid BOS page for serial, and pages are
// followed only while they are strictly adjacent to the preceding page: the
// capture pattern, version, serial, page sequence number, and CRC must all be
// valid. A malformed or truncated page ends the scan; a later, apparently
// valid OggS page is never used to resynchronize.
//
// Among the pages in that valid prefix, the latest receipt that matches the
// page's actual sequence number, byte offset, stored CRC, and granule is used
// as the commit point. A receipt is ignored unless its page ends its last
// packet (its final lacing value is less than 255). If the valid prefix ends
// with a complete EOS page, the recording is reported as Closed instead.
//
// ResumeRecording reads one page at a time; it never loads the whole
// recording. The caller decides whether and when to truncate the file.
func ResumeRecording(r io.ReadSeeker, serial uint32, receipts []CommitReceipt) (ResumeState, error) {
	state := ResumeState{Serial: serial}
	if r == nil {
		return state, errors.New("ogg: nil recording")
	}

	off := int64(0)
	nextPage := uint32(0)
	first := true
	matched := false
	var bestPage uint32
	bestIndex := -1
	var bestOffset, bestGranule int64

	for {
		p, err := readScannedPage(r, off)
		if err != nil {
			if err != errStopScan {
				return state, err
			}
			if first {
				return state, ErrNoBOS
			}
			break
		}

		if first {
			if p.serial != serial {
				return state, fmt.Errorf("%w: got %d, want %d", ErrBadSerial, p.serial, serial)
			}
			if p.page != 0 {
				return state, fmt.Errorf("%w: got %d", ErrBadFirstPage, p.page)
			}
			if p.headerType&BOS == 0 {
				return state, ErrNoBOS
			}
			first = false
		} else {
			// Strict adjacency: no gaps, no restarts, and no BOS pages in
			// the middle of a single logical stream.
			if p.serial != serial || p.page != nextPage || p.headerType&BOS != 0 {
				break
			}
		}

		// A receipt can only represent a completed group if this page ends
		// the last packet. A final lacing value of 255 means the packet
		// continues onto a page that may never have landed.
		if p.lastLacing != mss {
			for i, rec := range receipts {
				if rec.Page != p.page || rec.Offset != off ||
					rec.CRC != p.crc || rec.Granule != p.granule {
					continue
				}
				// Page numbers increase with each group, so this also
				// selects the most recent receipt when several match.
				if !matched || p.page > bestPage ||
					(p.page == bestPage && i > bestIndex) {
					matched = true
					bestPage = p.page
					bestIndex = i
					bestOffset = off + p.length
					bestGranule = p.granule
				}
			}
		}

		if p.headerType&EOS != 0 {
			// A complete EOS page closes the logical stream. If its last
			// packet is still open, the file is not a valid closed stream.
			if p.lastLacing != mss {
				return ResumeState{
					Serial:    serial,
					Offset:    off + p.length,
					NextPage:  p.page + 1,
					Granule:   p.granule,
					Closed:    true,
					Committed: matched,
				}, nil
			}
			break
		}

		off += p.length
		nextPage = p.page + 1
	}

	if matched {
		return ResumeState{
			Serial:    serial,
			Offset:    bestOffset,
			NextPage:  bestPage + 1,
			Granule:   bestGranule,
			Committed: true,
		}, nil
	}

	// No group has been committed and no EOS page is present. Nothing past
	// the start of the recording can be retained with confidence.
	return state, nil
}
