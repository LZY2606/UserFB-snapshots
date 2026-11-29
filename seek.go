package oggvorbis

import (
	"io"

	"github.com/jfreymuth/vorbis"
)

// indexedSeek implements SetPosition using the page/segment index.
//
// It never rescans the file from its start, from the segment's beginning, or
// from every earlier page. A binary search selects the segment and the page
// containing the target; only the packet chain leading into that page (to
// rebuild a packet split across pages) and the audio on the target page (for
// vorbis pre-roll) are read and decoded.
func (r *Reader) indexedSeek(pos int64) error {
	idx := r.idx
	segIdx := idx.findSegment(pos)
	seg := &idx.segments[segIdx]
	segBase := idx.segStart(segIdx)
	local := pos - segBase

	pageIdx, granule, found := idx.seekPoint(seg, local)
	if !found {
		// The target lies before the first audio page carrying a granule:
		// start the segment from its BOS page and skip forward.
		return r.seekToSegmentStart(seg, segBase, local)
	}
	// A packet split across pages must be read from the page that begins it.
	pageIdx = idx.packetStart(seg, pageIdx)
	start := idx.pages[pageIdx]
	target := idx.pages[pageIdx] // the page whose last packet ends at granule

	if _, err := r.r.seeker.Seek(start.offset, io.SeekStart); err != nil {
		return err
	}
	r.r.reset()
	r.r.primeAt(seg.serial, start.seq)

	r.dec = vorbis.Decoder{}
	if err := loadHeaders(&r.dec, seg); err != nil {
		return err
	}
	r.origBuf = make([]float32, r.dec.BufferSize())
	r.buffer = nil
	r.eof = false
	r.pendingBoundary = false
	r.segBase = segBase
	r.local = granule

	// Vorbis pre-roll. After Clear the first decoded packet only builds the
	// overlap window and produces no output. Every packet up to and including
	// the target page's last packet is decoded to reconstruct that window; the
	// PCM produced in this range is discarded. The target page's granule then
	// anchors the segment-local frame counter.
	r.dec.Clear()
	preRoll := make([]float32, r.dec.BufferSize())
	for {
		packet, err := r.r.NextPacket()
		if err != nil {
			return err
		}
		if _, err := r.dec.DecodeInto(packet, preRoll); err != nil {
			return err
		}
		if r.r.packetFinishesPage() && r.r.page.PageSequenceNumber == target.seq {
			break
		}
	}

	r.toSkip = int(local-granule) * r.Channels()
	if r.toSkip < 0 {
		r.toSkip = 0
	}
	return nil
}

// seekToSegmentStart positions the reader at the BOS page of seg, performs the
// ordinary segment-start decoding, then arranges for local frames to be
// skipped on the next Read.
func (r *Reader) seekToSegmentStart(seg *segmentInfo, segBase, local int64) error {
	bos := r.idx.pages[seg.startPage]
	if _, err := r.r.seeker.Seek(bos.offset, io.SeekStart); err != nil {
		return err
	}
	r.r.reset()
	r.buffer = nil
	r.eof = false
	r.pendingBoundary = false
	r.segBase = segBase
	r.local = 0
	if err := r.beginSegment(); err != nil {
		return err
	}
	r.toSkip = int(local) * r.Channels()
	return nil
}
