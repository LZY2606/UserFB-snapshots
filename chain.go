package oggvorbis

import (
	"errors"
	"io"

	"github.com/jfreymuth/vorbis"
)

// pageInfo is the seek index entry for one physical ogg page. It contains
// framing metadata only; page content (compressed audio) is never retained.
type pageInfo struct {
	offset    int64
	granule   int64 // segment-local granule, -1 when the page does not set one
	serial    uint32
	seq       uint32
	flags     byte
	needsCont bool
}

// segmentInfo describes one chained logical stream.
type segmentInfo struct {
	serial    uint32
	startPage int // index of the BOS page in containerIndex.pages
	endPage   int // index of the last page, inclusive
	// audioStartPage is the first page that carries an audio packet; the
	// preceding pages hold the three vorbis header packets. -1 until found.
	audioStartPage int
	// The three vorbis header packets, copied out during the index scan.
	idHeader      []byte
	commentHeader []byte
	setupHeader   []byte
	length        int64 // trimmed length in segment-local frames
	globalStart   int64 // frame offset of this segment in the global space
}

// containerIndex is built once for seekable inputs. Its size grows with the
// number of pages, segments and header packets; it never holds decoded PCM or
// the compressed audio payload.
type containerIndex struct {
	pages      []pageInfo
	segments   []segmentInfo
	length     int64
	sampleRate int
	channels   int
}

// segStart returns the global frame offset of segment i.
func (idx *containerIndex) segStart(i int) int64 {
	return idx.segments[i].globalStart
}

// findSegment returns the index of the segment containing global frame pos.
func (idx *containerIndex) findSegment(pos int64) int {
	lo, hi := 0, len(idx.segments)
	for lo < hi {
		mid := (lo + hi) / 2
		if idx.segments[mid].globalStart <= pos {
			lo = mid + 1
		} else {
			hi = mid
		}
	}
	return lo - 1
}

// buildIndex scans the whole container once, validating every page with the
// same chainValidator and CRC checks the streaming path uses. Audio content is
// read only far enough to verify checksums and extract the header packets.
func buildIndex(in io.ReadSeeker) (*containerIndex, error) {
	or := &oggReader{source: in, seeker: in}
	idx := &containerIndex{}
	var cur *segmentInfo
	var openPkt []byte
	headerCount := 0
	completedPkts := 0 // packets fully reassembled within the current segment
	lastGranule := int64(-1)

	storeHeader := func(pkt []byte) {
		if cur == nil || headerCount >= 3 {
			return
		}
		cp := append([]byte(nil), pkt...)
		switch headerCount {
		case 0:
			cur.idHeader = cp
		case 1:
			cur.commentHeader = cp
		case 2:
			cur.setupHeader = cp
		}
		headerCount++
	}

	for {
		offset, err := in.Seek(0, io.SeekCurrent)
		if err != nil {
			return nil, err
		}
		var p page
		err = p.read(or)
		if err == io.EOF {
			break
		}
		if err != nil {
			return nil, err
		}
		pageIdx := len(idx.pages)
		bos, err := or.validator.check(&p)
		if err != nil {
			return nil, err
		}
		if bos {
			idx.segments = append(idx.segments, segmentInfo{
				serial:         p.StreamSerialNumber,
				startPage:      len(idx.pages),
				endPage:        len(idx.pages),
				audioStartPage: -1,
			})
			cur = &idx.segments[len(idx.segments)-1]
			headerCount = 0
			completedPkts = 0
			openPkt = openPkt[:0]
			lastGranule = -1
		}
		if cur == nil {
			return nil, errBosNotFirst
		}
		if p.AbsoluteGranulePosition != -1 {
			if !bos && lastGranule >= 0 && p.AbsoluteGranulePosition < lastGranule {
				return nil, errGranuleBackwards
			}
			lastGranule = p.AbsoluteGranulePosition
		}

		// Reassemble packets with the shared lacing walker, keeping only the
		// three vorbis headers. Continuation-only pages finish no packet and
		// simply extend the open packet.
		openPkt = walkPackets(&p, openPkt, func(pkt []byte) {
			storeHeader(pkt)
			completedPkts++
		})
		// The first audio page is the one carrying the first packet beyond the
		// three header packets, or opening one that continues later.
		if cur.audioStartPage == -1 && (completedPkts > 3 || (p.needsContinue && completedPkts >= 3)) {
			cur.audioStartPage = pageIdx
		}

		idx.pages = append(idx.pages, pageInfo{
			offset:    offset,
			granule:   p.AbsoluteGranulePosition,
			serial:    p.StreamSerialNumber,
			seq:       p.PageSequenceNumber,
			flags:     p.HeaderTypeFlag,
			needsCont: p.needsContinue,
		})
		cur.endPage = pageIdx

		if p.isLast() {
			if p.AbsoluteGranulePosition < 0 {
				return nil, errNoGranuleAtEOF
			}
			cur.length = p.AbsoluteGranulePosition
			if cur.audioStartPage == -1 {
				cur.audioStartPage = cur.endPage + 1
			}
			cur = nil
			lastGranule = -1
		}
	}

	// A final segment without an EOS page is accepted only in the narrow
	// legacy case: the physical EOF sits on a complete page boundary and no
	// packet is left unfinished.
	if or.validator.open {
		seg := &idx.segments[len(idx.segments)-1]
		last := idx.pages[seg.endPage]
		if last.needsCont {
			return nil, errOpenPacketAtEOS
		}
		if lastGranule < 0 {
			return nil, errNoGranuleAtEOF
		}
		seg.length = lastGranule
		if seg.audioStartPage == -1 {
			seg.audioStartPage = seg.endPage + 1
		}
	}

	if len(idx.segments) == 0 {
		return nil, io.ErrUnexpectedEOF
	}
	if err := idx.validateSegments(); err != nil {
		return nil, err
	}
	var off int64
	for i := range idx.segments {
		idx.segments[i].globalStart = off
		off += idx.segments[i].length
	}
	idx.length = off
	return idx, nil
}

// validateSegments reads every segment's stored headers with a fresh vorbis
// decoder and enforces the supported-chain restriction: all segments share the
// first segment's sample rate and channel count.
func (idx *containerIndex) validateSegments() error {
	for i := range idx.segments {
		seg := &idx.segments[i]
		if seg.idHeader == nil || seg.commentHeader == nil || seg.setupHeader == nil {
			return errors.New("oggvorbis: chained stream is missing vorbis headers")
		}
		var dec vorbis.Decoder
		if err := dec.ReadHeader(seg.idHeader); err != nil {
			return err
		}
		if err := dec.ReadHeader(seg.commentHeader); err != nil {
			return err
		}
		if err := dec.ReadHeader(seg.setupHeader); err != nil {
			return err
		}
		if i == 0 {
			idx.sampleRate = dec.SampleRate()
			idx.channels = dec.Channels()
		} else if dec.SampleRate() != idx.sampleRate || dec.Channels() != idx.channels {
			return errors.New("oggvorbis: chained streams must have the same sample rate and channel count")
		}
	}
	return nil
}

// loadHeaders configures a decoder with a segment's stored headers.
func loadHeaders(dec *vorbis.Decoder, seg *segmentInfo) error {
	if err := dec.ReadHeader(seg.idHeader); err != nil {
		return err
	}
	if err := dec.ReadHeader(seg.commentHeader); err != nil {
		return err
	}
	return dec.ReadHeader(seg.setupHeader)
}

// seekPoint locates the last page with a known granule position not greater
// than the segment-local target. It returns the page index, its granule, and
// found=false when no audio page carries a usable granule at or before local.
func (idx *containerIndex) seekPoint(seg *segmentInfo, local int64) (pIdx int, granule int64, found bool) {
	lo, hi := seg.audioStartPage, seg.endPage+1
	best := -1
	var bestGranule int64
	for lo < hi {
		mid := (lo + hi) / 2
		g := idx.pages[mid].granule
		if g >= 0 && g <= local {
			best = mid
			bestGranule = g
			lo = mid + 1
		} else {
			hi = mid
		}
	}
	if best < 0 {
		return seg.audioStartPage, 0, false
	}
	return best, bestGranule, true
}

// packetStart walks back from a page to the page that begins the packet
// containing it, i.e. the nearest earlier page without a continuation flag.
func (idx *containerIndex) packetStart(seg *segmentInfo, pIdx int) int {
	for pIdx > seg.audioStartPage && idx.pages[pIdx].flags&headerFlagContinuedPacket != 0 {
		pIdx--
	}
	if pIdx < seg.audioStartPage {
		return seg.audioStartPage
	}
	return pIdx
}
