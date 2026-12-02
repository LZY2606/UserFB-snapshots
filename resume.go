// © 2026 Steve McCoy under the MIT license. See LICENSE for details.

package ogg

import (
	"encoding/binary"
	"errors"
	"io"
)

// CommitReceipt is the per-group commit record saved by the recorder
// separately from the audio file.
//
// A recorder encapsulates one group of packets into one or more consecutive
// pages whose final page ends the group's last packet. It only produces a
// receipt after every page of the group has been written successfully; the
// caller is responsible for persisting the media before persisting the
// receipt. Recovery treats a receipt as a commit point only when every field
// below matches the real page in the file.
type CommitReceipt struct {
	// Serial is the logical stream serial the group belongs to.
	Serial uint32
	// Page is the sequence number of the group's last page.
	Page uint32
	// CRC is the CRC stored in that last page's header.
	CRC uint32
	// Offset is the byte offset of that last page's first byte in the file.
	Offset int64
	// Granule is the granule position recorded in that last page's header.
	Granule int64
}

// Resume is the recovered recording state returned by ResumeRecording.
//
// Keep is the length of the prefix that is safe to retain: every byte before
// Keep is a run of strictly adjacent, CRC-valid pages ending exactly at a
// complete committed group boundary. The caller decides when (and whether)
// to truncate the file at Keep; ResumeRecording never writes to the file.
//
// NextPage is the page sequence number to assign to the first page written
// after the truncation point. Granule is the granule position of the most
// recent committed page. When Closed is true the file already contains a
// complete EOS page and the stream is finished; the other fields describe
// that terminal page and no further audio should be appended.
type Resume struct {
	Serial   uint32
	Keep     int64
	NextPage uint32
	Granule  int64
	Closed   bool
	// Commit is the receipt that established the commit point, or nil when
	// the stream was found already closed.
	Commit *CommitReceipt
}

// ErrNoCommitReceipt is returned when none of the supplied receipts matches
// a strictly adjacent valid page that ends a complete packet group.
var ErrNoCommitReceipt = errors.New("ogg: no commit receipt matches a complete adjacent page")

// pageInfo is the metadata of one page found by the strict adjacency scan.
// Only page metadata and segment-table lengths are retained; page payloads
// are read into a bounded scratch buffer one page at a time.
type pageInfo struct {
	offset     int64
	size       int64
	seq        uint32
	crc        uint32
	granule    int64
	serial     uint32
	headerType byte
	lastLacing byte
}

// ResumeRecording recovers a truncated recording for the logical stream with
// the given serial using the recorder's per-group commit receipts.
//
// The file is read through r at arbitrary offsets and is never loaded whole:
// pages are walked strictly adjacently from offset zero, starting at page
// sequence zero with a valid BOS. A missing, truncated, CRC-invalid or
// sequence-discontinuous page stops the scan at that page; the scan never
// resynchronizes past a bad page the way Decoder does.
//
// The newest receipt whose serial, page sequence, CRC, offset and granule
// all match a scanned page is the commit point. Its page must also end the
// group's last packet: the final lacing value must be less than 255 (a packet
// whose length is a multiple of 255 ends with an explicit zero-length
// segment, so its final lacing is 0). A receipt pointing at a page whose
// last lacing is 255 still has an open packet and is skipped, falling back
// to the previous complete commit. Pages after the commit point — such as
// the torn group being written when the device restarted — are reported as
// part of the discardable tail via Keep and are left for the caller to trim.
//
// If a complete EOS page is reached, the result is reported with Closed set
// and no commit selection is performed.
func ResumeRecording(r io.ReaderAt, serial uint32, receipts []CommitReceipt) (*Resume, error) {
	if r == nil {
		return nil, errors.New("ogg: ResumeRecording requires a non-nil ReaderAt")
	}

	pages, closed, scanEnd := scanAdjacentPages(r, serial)
	if closed != nil {
		return &Resume{
			Serial:   serial,
			Keep:     scanEnd,
			NextPage: closed.seq + 1,
			Granule:  closed.granule,
			Closed:   true,
		}, nil
	}

	// Walk receipts newest-first so the latest matching complete commit wins.
	for i := len(receipts) - 1; i >= 0; i-- {
		rc := receipts[i]
		if rc.Serial != serial {
			continue
		}
		if int(rc.Page) >= len(pages) {
			continue
		}
		p := pages[rc.Page]
		if p.offset != rc.Offset || p.crc != rc.CRC ||
			p.granule != rc.Granule || p.serial != rc.Serial {
			continue
		}
		// A final lacing of 255 means the last packet continues on the next
		// page. A multiple-of-255 packet instead finishes with a 0 segment.
		if p.lastLacing == mss {
			continue
		}
		commit := rc
		return &Resume{
			Serial:   serial,
			Keep:     p.offset + p.size,
			NextPage: p.seq + 1,
			Granule:  p.granule,
			Commit:   &commit,
		}, nil
	}

	return nil, ErrNoCommitReceipt
}

// NewEncoderAt creates an Encoder for id whose first written page carries
// the given sequence number. It is used to continue a recovered stream at
// Resume.NextPage after the caller has truncated the file to Resume.Keep
// and positioned w at that offset.
func NewEncoderAt(id uint32, firstPage uint32, w io.Writer) *Encoder {
	return &Encoder{serial: id, page: firstPage, w: w}
}

// NewEncoder continues the recovered recording on w. The caller must first
// truncate the underlying file to Keep (or otherwise arrange that w writes
// at offset Keep); the returned encoder numbers its pages from NextPage and
// uses the recovered serial.
func (rs *Resume) NewEncoder(w io.Writer) *Encoder {
	return NewEncoderAt(rs.Serial, rs.NextPage, w)
}

// scanAdjacentPages walks the longest run of strictly adjacent valid pages
// beginning at offset zero. It returns the metadata for every page in the
// run, the EOS page if one was reached completely, and the offset at which
// the scan stopped (the end of the last valid page, or the start of the
// first page that could not be accepted).
func scanAdjacentPages(r io.ReaderAt, serial uint32) (pages []pageInfo, eos *pageInfo, end int64) {
	var scratch [maxPageSize]byte
	pos := int64(0)

	for seq := uint32(0); ; seq++ {
		// The 27-byte header must be fully present at the exact expected
		// offset. Any short read means the tail is truncated; stop here.
		if _, err := io.ReadFull(io.NewSectionReader(r, pos, headsz), scratch[:headsz]); err != nil {
			return pages, nil, pos
		}
		h := scratch[:headsz]

		if string(h[0:4]) != string(oggs) {
			return pages, nil, pos
		}
		if h[4] != 0 { // stream version
			return pages, nil, pos
		}

		headerType := h[5]
		granule := int64(binary.LittleEndian.Uint64(h[6:14]))
		pageSerial := binary.LittleEndian.Uint32(h[14:18])
		pageSeq := binary.LittleEndian.Uint32(h[18:22])
		storedCRC := binary.LittleEndian.Uint32(h[22:26])
		nsegs := int(h[26])

		if nsegs < 1 {
			return pages, nil, pos
		}
		if pageSerial != serial || pageSeq != seq {
			return pages, nil, pos
		}
		if seq == 0 && headerType&BOS == 0 {
			return pages, nil, pos
		}

		// Read the segment table to size the page and find its last lacing.
		segtbl := scratch[headsz : headsz+nsegs]
		if _, err := io.ReadFull(io.NewSectionReader(r, pos+headsz, int64(nsegs)), segtbl); err != nil {
			return pages, nil, pos
		}

		payloadLen := 0
		for i := 0; i < nsegs; i++ {
			payloadLen += int(segtbl[i])
		}
		pageSize := headsz + nsegs + payloadLen
		if pageSize > maxPageSize {
			return pages, nil, pos
		}

		// Read the whole page into the bounded scratch buffer and verify
		// its CRC exactly as Decode does (CRC field zeroed first).
		if _, err := io.ReadFull(io.NewSectionReader(r, pos, int64(pageSize)), scratch[:pageSize]); err != nil {
			return pages, nil, pos
		}
		scratch[22] = 0
		scratch[23] = 0
		scratch[24] = 0
		scratch[25] = 0
		if crc32(scratch[:pageSize]) != storedCRC {
			return pages, nil, pos
		}

		pg := pageInfo{
			offset:     pos,
			size:       int64(pageSize),
			seq:        pageSeq,
			crc:        storedCRC,
			granule:    granule,
			serial:     pageSerial,
			headerType: headerType,
			lastLacing: scratch[headsz+nsegs-1],
		}
		pages = append(pages, pg)
		pos += pg.size

		if headerType&EOS != 0 {
			return pages, &pg, pos
		}
	}
}
