// Copyright 2021 The ebml-go authors.
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.
// You may obtain a copy of the License at
//
//     http://www.apache.org/licenses/LICENSE-2.0
//
// Unless required by applicable law or agreed to in writing, software
// distributed under the License is distributed on an "AS IS" BASIS,
// WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
// See the License for the specific language governing permissions and
// limitations under the License.

package mkvcore

import (
	"errors"
	"fmt"
	"io"
	"sort"
)

// Errors reported by the seekable block reader session.
var (
	// ErrSeekClosed is returned by Seek and Read after the session is closed.
	ErrSeekClosed = errors.New("seek session closed")
	// ErrSeekInterrupted is returned by Read calls that were pending when a
	// successful Seek committed a new generation.
	ErrSeekInterrupted = errors.New("seek interrupted")
	// ErrSeekNegativeTimestamp is returned by Seek for a negative timestamp.
	ErrSeekNegativeTimestamp = errors.New("negative seek timestamp")
	// ErrSeekInvalidMaxBlockBytes is returned by the constructor when
	// maxBlockBytes is not positive.
	ErrSeekInvalidMaxBlockBytes = errors.New("maxBlockBytes must be positive")
	// ErrSeekUnsupported is returned when the input uses a Matroska feature
	// that cannot be handled by a seekable session.
	ErrSeekUnsupported = errors.New("unsupported for seekable reading")
	// ErrSeekInvalidIndex is returned when the scanned block index is not
	// consistent with the container layout.
	ErrSeekInvalidIndex = errors.New("invalid block index")
	// ErrSeekTruncated is returned when the input ends before the scanner
	// could finish an element or a block.
	ErrSeekTruncated = errors.New("truncated matroska data")
	// ErrSeekBlockTooLarge is returned when a block body exceeds maxBlockBytes.
	ErrSeekBlockTooLarge = errors.New("block exceeds maxBlockBytes")
)

// Limits applied while scanning. They bound the amount of index metadata and
// guard against crafted input that nests master elements or repeats children
// unboundedly.
const (
	seekMaxChildren = 1 << 20
	seekMaxString   = 1 << 20
)

// seekElement is a raw EBML element header found while scanning.
type seekElement struct {
	id      uint32
	size    int64 // -1 means unknown size
	dataPos int64 // offset of the element payload
	offset  int64 // offset of the element ID
}

// seekScanner walks EBML elements of an io.ReadSeeker without interpreting
// leaf payloads. It also enforces the "nothing past the end of the file"
// invariant, because io.Seeker silently allows seeking beyond EOF.
type seekScanner struct {
	r        io.ReadSeeker
	pos      int64
	fileSize int64
}

func newSeekScanner(r io.ReadSeeker, fileSize int64) *seekScanner {
	return &seekScanner{r: r, fileSize: fileSize}
}

func (s *seekScanner) readByte() (byte, error) {
	var b [1]byte
	if _, err := io.ReadFull(s.r, b[:]); err != nil {
		if err == io.EOF || err == io.ErrUnexpectedEOF {
			return 0, ErrSeekTruncated
		}
		return 0, err
	}
	s.pos++
	return b[0], nil
}

func (s *seekScanner) readBytes(n int) ([]byte, error) {
	if n < 0 {
		return nil, ErrSeekInvalidIndex
	}
	if s.pos+int64(n) > s.fileSize {
		return nil, ErrSeekTruncated
	}
	b := make([]byte, n)
	if _, err := io.ReadFull(s.r, b); err != nil {
		if err == io.EOF || err == io.ErrUnexpectedEOF {
			return nil, ErrSeekTruncated
		}
		return nil, err
	}
	s.pos += int64(n)
	return b, nil
}

// readID reads an EBML element ID (a VINT that keeps its marker bits).
func (s *seekScanner) readID() (uint32, int, error) {
	b, err := s.readByte()
	if err != nil {
		return 0, 0, err
	}
	var n int
	switch {
	case b&0x80 != 0:
		n = 1
	case b&0x40 != 0:
		n = 2
	case b&0x20 != 0:
		n = 3
	case b&0x10 != 0:
		n = 4
	default:
		return 0, 0, fmt.Errorf("%w: invalid element id prefix 0x%02x", ErrSeekInvalidIndex, b)
	}
	id := uint32(b)
	for i := 1; i < n; i++ {
		c, err := s.readByte()
		if err != nil {
			return 0, 0, err
		}
		id = id<<8 | uint32(c)
	}
	return id, n, nil
}

// readSize reads an EBML data size VINT, returning -1 for unknown sizes.
func (s *seekScanner) readSize() (int64, int, error) {
	b, err := s.readByte()
	if err != nil {
		return 0, 0, err
	}
	var n int
	var v uint64
	switch {
	case b == 0xff:
		return -1, 1, nil
	case b&0x80 != 0:
		n, v = 1, uint64(b&0x7f)
	case b&0x40 != 0:
		n, v = 2, uint64(b&0x3f)
	case b&0x20 != 0:
		n, v = 3, uint64(b&0x1f)
	case b&0x10 != 0:
		n, v = 4, uint64(b&0x0f)
	case b&0x08 != 0:
		n, v = 5, uint64(b&0x07)
	case b&0x04 != 0:
		n, v = 6, uint64(b&0x03)
	case b&0x02 != 0:
		n, v = 7, uint64(b&0x01)
	case b&0x01 != 0:
		n, v = 8, 0
	default:
		return 0, 0, fmt.Errorf("%w: invalid data size prefix 0x%02x", ErrSeekInvalidIndex, b)
	}
	unknown := (uint64(1) << uint(n*7)) - 1
	for i := 1; i < n; i++ {
		c, err := s.readByte()
		if err != nil {
			return 0, 0, err
		}
		v = v<<8 | uint64(c)
	}
	if v == unknown {
		return -1, n, nil
	}
	if v > uint64(^uint64(0)>>1) {
		return 0, 0, fmt.Errorf("%w: element size out of range", ErrSeekInvalidIndex)
	}
	return int64(v), n, nil
}

// readElementHeader reads the next element header and leaves the stream at
// the payload start.
func (s *seekScanner) readElementHeader() (seekElement, error) {
	offset := s.pos
	id, _, err := s.readID()
	if err != nil {
		return seekElement{}, err
	}
	size, _, err := s.readSize()
	if err != nil {
		return seekElement{}, err
	}
	e := seekElement{id: id, size: size, offset: offset, dataPos: s.pos}
	if size >= 0 && s.pos+size > s.fileSize {
		return seekElement{}, fmt.Errorf("%w: element of %d bytes past end of file", ErrSeekTruncated, size)
	}
	return e, nil
}

func (s *seekScanner) skip(n int64) error {
	if n < 0 {
		return ErrSeekInvalidIndex
	}
	if s.pos+n > s.fileSize {
		return ErrSeekTruncated
	}
	if n == 0 {
		return nil
	}
	if _, err := s.r.Seek(n, io.SeekCurrent); err != nil {
		return err
	}
	s.pos += n
	return nil
}

func (s *seekScanner) seekTo(off int64) error {
	if off < 0 || off > s.fileSize {
		return ErrSeekTruncated
	}
	if _, err := s.r.Seek(off, io.SeekStart); err != nil {
		return err
	}
	s.pos = off
	return nil
}

// peekID returns the next element ID without consuming it.
func (s *seekScanner) peekID() (uint32, error) {
	saved := s.pos
	id, _, err := s.readID()
	if err != nil {
		return 0, err
	}
	return id, s.seekTo(saved)
}

// seekTrackEntry is the parsed TrackEntry metadata retained in the index.
type seekTrackEntry struct {
	TrackEntry TrackEntry
	isVideo    bool
}

// seekTrackIndex holds the anchors of a single track.
type seekTrackIndex struct {
	entry  seekTrackEntry
	blocks []seekBlockRef
	// anchors are indexes into blocks of the anchor candidates. For a video
	// track only keyframes are anchors; every block is an anchor for audio.
	anchors []int
}

// seekBlockRef describes one SimpleBlock in the file.
type seekBlockRef struct {
	track     uint64
	blockOff  int64 // offset of the SimpleBlock element ID
	dataPos   int64 // offset of the SimpleBlock payload
	size      int64 // payload size in bytes
	timestamp int64 // cluster timecode + signed block timecode, in ticks
	keyframe  bool
	cluster   int // index into seekIndex.clusters
}

// seekCluster describes one Cluster and the blocks it holds, in file order.
type seekCluster struct {
	offset int64 // offset of the Cluster element ID
	blocks []seekClusterBlock
}

// seekClusterBlock points at a block within a track's block list.
type seekClusterBlock struct {
	track uint64
	index int
}

// seekIndex is the immutable metadata index built at construction time.
type seekIndex struct {
	tracks     map[uint64]*seekTrackIndex
	trackOrder []uint64
	clusters   []seekCluster
	segmentEnd int64
	maxBlock   uint64
}

// buildSeekIndex scans the whole input once, retaining only metadata.
func buildSeekIndex(r io.ReadSeeker, maxBlockBytes uint64) (*seekIndex, error) {
	if maxBlockBytes == 0 {
		return nil, ErrSeekInvalidMaxBlockBytes
	}
	size, err := r.Seek(0, io.SeekEnd)
	if err != nil {
		return nil, err
	}
	if size < 0 {
		return nil, ErrSeekInvalidIndex
	}
	if _, err := r.Seek(0, io.SeekStart); err != nil {
		return nil, err
	}

	idx := &seekIndex{
		tracks:     make(map[uint64]*seekTrackIndex),
		segmentEnd: size,
		maxBlock:   maxBlockBytes,
	}
	s := newSeekScanner(r, size)

	segments := 0
	for {
		if s.pos >= size {
			break
		}
		e, err := s.readElementHeader()
		if err != nil {
			return nil, err
		}
		switch e.id {
		case ebmlIDSegment:
			segments++
			if segments > 1 {
				return nil, fmt.Errorf("%w: multiple Segment elements", ErrSeekUnsupported)
			}
			if err := idx.scanSegment(s, e); err != nil {
				return nil, err
			}
		default:
			if e.size < 0 {
				return nil, fmt.Errorf("%w: unknown size top-level element 0x%x", ErrSeekUnsupported, e.id)
			}
			if err := s.skip(e.size); err != nil {
				return nil, err
			}
		}
	}
	if segments == 0 {
		return nil, fmt.Errorf("%w: no Segment element", ErrSeekInvalidIndex)
	}
	if len(idx.trackOrder) == 0 {
		return nil, fmt.Errorf("%w: no TrackEntry", ErrSeekInvalidIndex)
	}
	for _, tn := range idx.trackOrder {
		t := idx.tracks[tn]
		t.anchors = t.anchors[:0]
		for i := range t.blocks {
			if t.entry.isVideo {
				if t.blocks[i].keyframe {
					t.anchors = append(t.anchors, i)
				}
			} else {
				t.anchors = append(t.anchors, i)
			}
		}
	}
	return idx, nil
}

// scanSegment walks the children of a Segment element.
func (idx *seekIndex) scanSegment(s *seekScanner, seg seekElement) error {
	end := int64(-1)
	if seg.size >= 0 {
		end = seg.dataPos + seg.size
		if end > s.fileSize {
			return ErrSeekTruncated
		}
		idx.segmentEnd = end
	} else {
		idx.segmentEnd = s.fileSize
	}
	tracksSeen := false
	for depth := 0; ; depth++ {
		if depth > seekMaxChildren {
			return fmt.Errorf("%w: too many Segment children", ErrSeekInvalidIndex)
		}
		if end >= 0 && s.pos >= end {
			break
		}
		if end < 0 && s.pos >= s.fileSize {
			break
		}
		e, err := s.readElementHeader()
		if err != nil {
			return err
		}
		switch e.id {
		case ebmlIDTracks:
			if tracksSeen {
				return fmt.Errorf("%w: multiple Tracks elements", ErrSeekUnsupported)
			}
			if len(idx.clusters) > 0 {
				return fmt.Errorf("%w: Tracks element after Cluster", ErrSeekUnsupported)
			}
			tracksSeen = true
			if err := idx.scanTracks(s, e); err != nil {
				return err
			}
		case ebmlIDCluster:
			if !tracksSeen {
				return fmt.Errorf("%w: Cluster before Tracks", ErrSeekUnsupported)
			}
			if err := idx.scanCluster(s, e); err != nil {
				return err
			}
		case ebmlIDSegment:
			return fmt.Errorf("%w: multiple Segment elements", ErrSeekUnsupported)
		default:
			if e.size < 0 {
				return fmt.Errorf("%w: unknown size element 0x%x in Segment", ErrSeekUnsupported, e.id)
			}
			if err := s.skip(e.size); err != nil {
				return err
			}
		}
	}
	if end >= 0 && s.pos != end {
		return fmt.Errorf("%w: Segment size mismatch", ErrSeekInvalidIndex)
	}
	return nil
}

// scanTracks parses the TrackEntry list.
func (idx *seekIndex) scanTracks(s *seekScanner, tr seekElement) error {
	if tr.size < 0 {
		return fmt.Errorf("%w: unknown size Tracks", ErrSeekUnsupported)
	}
	end := tr.dataPos + tr.size
	for s.pos < end {
		e, err := s.readElementHeader()
		if err != nil {
			return err
		}
		if e.id != ebmlIDTrackEntry {
			if e.size < 0 {
				return fmt.Errorf("%w: unknown size element in Tracks", ErrSeekUnsupported)
			}
			if err := s.skip(e.size); err != nil {
				return err
			}
			continue
		}
		if err := idx.scanTrackEntry(s, e); err != nil {
			return err
		}
	}
	if s.pos != end {
		return fmt.Errorf("%w: Tracks size mismatch", ErrSeekInvalidIndex)
	}
	return nil
}

// scanTrackEntry parses one TrackEntry.
func (idx *seekIndex) scanTrackEntry(s *seekScanner, te seekElement) error {
	if te.size < 0 {
		return fmt.Errorf("%w: unknown size TrackEntry", ErrSeekUnsupported)
	}
	end := te.dataPos + te.size
	entry := TrackEntry{}
	var gotNumber bool
	var contentEncoding bool
	for s.pos < end {
		e, err := s.readElementHeader()
		if err != nil {
			return err
		}
		if e.size < 0 {
			return fmt.Errorf("%w: unknown size element in TrackEntry", ErrSeekUnsupported)
		}
		switch e.id {
		case ebmlIDTrackNumber:
			v, err := s.readUIntPayload(e)
			if err != nil {
				return err
			}
			if v == 0 {
				return fmt.Errorf("%w: zero track number", ErrSeekInvalidIndex)
			}
			entry.TrackNumber = v
			gotNumber = true
		case ebmlIDTrackType:
			v, err := s.readUIntPayload(e)
			if err != nil {
				return err
			}
			entry.TrackType = uint8(v)
		case ebmlIDTrackUID:
			v, err := s.readUIntPayload(e)
			if err != nil {
				return err
			}
			entry.TrackUID = v
		case ebmlIDFlagEnabled:
			v, err := s.readUIntPayload(e)
			if err != nil {
				return err
			}
			entry.FlagEnabled = uint8(v)
		case ebmlIDFlagDefault:
			v, err := s.readUIntPayload(e)
			if err != nil {
				return err
			}
			entry.FlagDefault = uint8(v)
		case ebmlIDFlagForced:
			v, err := s.readUIntPayload(e)
			if err != nil {
				return err
			}
			entry.FlagForced = uint8(v)
		case ebmlIDFlagLacing:
			v, err := s.readUIntPayload(e)
			if err != nil {
				return err
			}
			entry.FlagLacing = uint8(v)
		case ebmlIDMinCache:
			v, err := s.readUIntPayload(e)
			if err != nil {
				return err
			}
			entry.MinCache = v
		case ebmlIDDefaultDuration:
			v, err := s.readUIntPayload(e)
			if err != nil {
				return err
			}
			entry.DefaultDuration = v
		case ebmlIDMaxBlockAdditionID:
			v, err := s.readUIntPayload(e)
			if err != nil {
				return err
			}
			entry.MaxBlockAdditionID = v
		case ebmlIDCodecDecodeAll:
			v, err := s.readUIntPayload(e)
			if err != nil {
				return err
			}
			entry.CodecDecodeAll = uint8(v)
		case ebmlIDSeekPreRoll:
			v, err := s.readUIntPayload(e)
			if err != nil {
				return err
			}
			entry.SeekPreRoll = v
		case ebmlIDName:
			str, err := s.readStringPayload(e)
			if err != nil {
				return err
			}
			entry.Name = str
		case ebmlIDLanguage:
			str, err := s.readStringPayload(e)
			if err != nil {
				return err
			}
			entry.Language = str
		case ebmlIDLanguageIETF:
			str, err := s.readStringPayload(e)
			if err != nil {
				return err
			}
			entry.LanguageIETF = str
		case ebmlIDCodecID:
			str, err := s.readStringPayload(e)
			if err != nil {
				return err
			}
			entry.CodecID = str
		case ebmlIDContentEncodings:
			contentEncoding = true
			if err := s.skip(e.size); err != nil {
				return err
			}
		default:
			if err := s.skip(e.size); err != nil {
				return err
			}
		}
	}
	if s.pos != end {
		return fmt.Errorf("%w: TrackEntry size mismatch", ErrSeekInvalidIndex)
	}
	if !gotNumber {
		return fmt.Errorf("%w: TrackEntry without TrackNumber", ErrSeekInvalidIndex)
	}
	if contentEncoding {
		return fmt.Errorf("%w: content encoded track %d", ErrSeekUnsupported, entry.TrackNumber)
	}
	// Only video (1) and audio (2) tracks are supported. Other declared tracks
	// (subtitles, buttons, control) are ignored: they are not returned by
	// Tracks() and any block referring to them is rejected as an unknown track.
	if entry.TrackType != 1 && entry.TrackType != 2 {
		return nil
	}
	if _, dup := idx.tracks[entry.TrackNumber]; dup {
		return fmt.Errorf("%w: duplicate track number %d", ErrSeekInvalidIndex, entry.TrackNumber)
	}
	idx.tracks[entry.TrackNumber] = &seekTrackIndex{
		entry: seekTrackEntry{
			TrackEntry: entry,
			isVideo:    entry.TrackType == 1,
		},
	}
	idx.trackOrder = append(idx.trackOrder, entry.TrackNumber)
	return nil
}

func (s *seekScanner) readUIntPayload(e seekElement) (uint64, error) {
	if e.size < 0 || e.size > 8 {
		return 0, fmt.Errorf("%w: %d-byte unsigned integer", ErrSeekInvalidIndex, e.size)
	}
	bs, err := s.readBytes(int(e.size))
	if err != nil {
		return 0, err
	}
	var v uint64
	for _, b := range bs {
		v = v<<8 | uint64(b)
	}
	return v, nil
}

func (s *seekScanner) readStringPayload(e seekElement) (string, error) {
	if e.size < 0 || e.size > seekMaxString {
		return "", fmt.Errorf("%w: %d-byte string", ErrSeekInvalidIndex, e.size)
	}
	bs, err := s.readBytes(int(e.size))
	if err != nil {
		return "", err
	}
	for i, b := range bs {
		if b == 0 {
			return string(bs[:i]), nil
		}
	}
	return string(bs), nil
}

// scanCluster walks a Cluster, recording its SimpleBlocks.
func (idx *seekIndex) scanCluster(s *seekScanner, cl seekElement) error {
	end := int64(-1)
	if cl.size >= 0 {
		end = cl.dataPos + cl.size
		if end > s.fileSize {
			return ErrSeekTruncated
		}
	}
	clusterIdx := len(idx.clusters)
	idx.clusters = append(idx.clusters, seekCluster{offset: cl.offset})
	timecode := int64(0)
	var gotTimecode bool
	for depth := 0; ; depth++ {
		if depth > seekMaxChildren {
			return fmt.Errorf("%w: too many Cluster children", ErrSeekInvalidIndex)
		}
		if end >= 0 {
			if s.pos >= end {
				break
			}
		} else {
			if s.pos >= s.fileSize {
				break
			}
			next, err := s.peekID()
			if err != nil {
				if s.pos >= s.fileSize {
					break
				}
				return err
			}
			if !isClusterChild(next) {
				break
			}
		}
		e, err := s.readElementHeader()
		if err != nil {
			return err
		}
		switch e.id {
		case ebmlIDTimestamp:
			v, err := s.readUIntPayload(e)
			if err != nil {
				return err
			}
			if v > uint64(^uint64(0)>>1) {
				return fmt.Errorf("%w: cluster timecode out of range", ErrSeekInvalidIndex)
			}
			timecode = int64(v)
			gotTimecode = true
		case ebmlIDSimpleBlock:
			if e.size < 0 {
				return fmt.Errorf("%w: unknown size SimpleBlock", ErrSeekInvalidIndex)
			}
			if uint64(e.size) > idx.maxBlock {
				return fmt.Errorf("%w: block of %d bytes", ErrSeekBlockTooLarge, e.size)
			}
			if !gotTimecode {
				return fmt.Errorf("%w: SimpleBlock before cluster timecode", ErrSeekInvalidIndex)
			}
			hdr, err := readSeekBlockHeader(s, e.size)
			if err != nil {
				return err
			}
			if err := s.seekTo(e.dataPos + e.size); err != nil {
				return err
			}
			if err := idx.addBlock(hdr, e, clusterIdx, timecode); err != nil {
				return err
			}
		case ebmlIDBlockGroup:
			return fmt.Errorf("%w: BlockGroup at offset %d", ErrSeekUnsupported, e.offset)
		case ebmlIDEncryptedBlock:
			return fmt.Errorf("%w: EncryptedBlock at offset %d", ErrSeekUnsupported, e.offset)
		case ebmlIDSegment, ebmlIDCluster, ebmlIDTracks:
			return fmt.Errorf("%w: element 0x%x inside Cluster", ErrSeekUnsupported, e.id)
		default:
			if e.size < 0 {
				return fmt.Errorf("%w: unknown size element in Cluster", ErrSeekUnsupported)
			}
			if err := s.skip(e.size); err != nil {
				return err
			}
		}
	}
	if end >= 0 && s.pos != end {
		return fmt.Errorf("%w: Cluster size mismatch", ErrSeekInvalidIndex)
	}
	return nil
}

func (idx *seekIndex) addBlock(hdr seekBlockHeader, e seekElement, clusterIdx int, clusterTimecode int64) error {
	ti, ok := idx.tracks[hdr.trackNumber]
	if !ok {
		return fmt.Errorf("%w: unknown track number %d", ErrSeekInvalidIndex, hdr.trackNumber)
	}
	t, ok := addInt64NonOverflow(clusterTimecode, int64(hdr.timecode))
	if !ok {
		return fmt.Errorf("%w: block timestamp overflow", ErrSeekInvalidIndex)
	}
	if t < 0 {
		return fmt.Errorf("%w: negative block timestamp %d", ErrSeekInvalidIndex, t)
	}
	if n := len(ti.blocks); n > 0 {
		if t < ti.blocks[n-1].timestamp {
			return fmt.Errorf("%w: non-monotonic timestamps on track %d", ErrSeekInvalidIndex, hdr.trackNumber)
		}
	}
	ti.blocks = append(ti.blocks, seekBlockRef{
		track:     hdr.trackNumber,
		blockOff:  e.offset,
		dataPos:   e.dataPos,
		size:      e.size,
		timestamp: t,
		keyframe:  hdr.keyframe,
		cluster:   clusterIdx,
	})
	idx.clusters[clusterIdx].blocks = append(idx.clusters[clusterIdx].blocks, seekClusterBlock{
		track: hdr.trackNumber,
		index: len(ti.blocks) - 1,
	})
	return nil
}

// seekBlockHeader is the parsed SimpleBlock header.
type seekBlockHeader struct {
	trackNumber uint64
	timecode    int16
	keyframe    bool
}

// readSeekBlockHeader reads the track number, timecode and flags of a
// SimpleBlock body of size n. It consumes only the header bytes.
func readSeekBlockHeader(s *seekScanner, n int64) (seekBlockHeader, error) {
	var h seekBlockHeader
	if n < 4 {
		return h, fmt.Errorf("%w: SimpleBlock shorter than header", ErrSeekInvalidIndex)
	}
	id, idLen, err := readVUIntScanner(s)
	if err != nil {
		return h, err
	}
	if id == 0 {
		return h, fmt.Errorf("%w: zero track number", ErrSeekInvalidIndex)
	}
	h.trackNumber = id
	if int64(idLen)+3 > n {
		return h, fmt.Errorf("%w: SimpleBlock shorter than header", ErrSeekInvalidIndex)
	}
	tc, err := s.readBytes(2)
	if err != nil {
		return h, err
	}
	h.timecode = int16(uint16(tc[0])<<8 | uint16(tc[1]))
	flags, err := s.readByte()
	if err != nil {
		return h, err
	}
	h.keyframe = flags&0x80 != 0
	return h, nil
}

// readVUIntScanner reads an unsigned VINT from the scanner.
func readVUIntScanner(s *seekScanner) (uint64, int, error) {
	b, err := s.readByte()
	if err != nil {
		return 0, 0, err
	}
	var n int
	var v uint64
	switch {
	case b&0x80 != 0:
		n, v = 1, uint64(b&0x7f)
	case b&0x40 != 0:
		n, v = 2, uint64(b&0x3f)
	case b&0x20 != 0:
		n, v = 3, uint64(b&0x1f)
	case b&0x10 != 0:
		n, v = 4, uint64(b&0x0f)
	case b&0x08 != 0:
		n, v = 5, uint64(b&0x07)
	case b&0x04 != 0:
		n, v = 6, uint64(b&0x03)
	case b&0x02 != 0:
		n, v = 7, uint64(b&0x01)
	case b&0x01 != 0:
		n, v = 8, 0
	default:
		return 0, 0, fmt.Errorf("%w: invalid vint prefix 0x%02x", ErrSeekInvalidIndex, b)
	}
	for i := 1; i < n; i++ {
		c, err := s.readByte()
		if err != nil {
			return 0, 0, err
		}
		v = v<<8 | uint64(c)
	}
	return v, n, nil
}

// addInt64NonOverflow adds a and b, reporting whether the result is
// representable as int64.
func addInt64NonOverflow(a, b int64) (int64, bool) {
	const maxInt64 = int64(^uint64(0) >> 1)
	const minInt64 = -maxInt64 - 1
	if b > 0 && a > maxInt64-b {
		return 0, false
	}
	if b < 0 && a < minInt64-b {
		return 0, false
	}
	return a + b, true
}

// selectAnchor picks the latest anchor whose timestamp is not later than ts.
// For equal timestamps the earliest block in file order wins. If the request
// precedes every anchor, the first anchor is chosen.
func (ti *seekTrackIndex) selectAnchor(ts int64) (int, bool) {
	n := len(ti.anchors)
	if n == 0 {
		return 0, false
	}
	// First anchor with timestamp > ts.
	i := sort.Search(n, func(i int) bool {
		return ti.blocks[ti.anchors[i]].timestamp > ts
	})
	if i == 0 {
		return ti.anchors[0], true
	}
	target := ti.blocks[ti.anchors[i-1]].timestamp
	// First anchor with timestamp >= target (i.e. the earliest among the
	// equal-timestamp candidates).
	j := sort.Search(n, func(j int) bool {
		return ti.blocks[ti.anchors[j]].timestamp >= target
	})
	return ti.anchors[j], true
}

// isClusterChild reports whether id may appear as a direct child of Cluster.
func isClusterChild(id uint32) bool {
	switch id {
	case ebmlIDTimestamp, ebmlIDSimpleBlock, ebmlIDBlockGroup, ebmlIDEncryptedBlock,
		ebmlIDVoid, ebmlIDCRC32, ebmlIDSilentTracks, ebmlIDPosition, ebmlIDPrevSize:
		return true
	default:
		return false
	}
}

// EBML element IDs used by the seek index.
const (
	ebmlIDEBML               uint32 = 0x1a45dfa3
	ebmlIDSegment            uint32 = 0x18538067
	ebmlIDSeekHead           uint32 = 0x114d9b74
	ebmlIDInfo               uint32 = 0x1549a966
	ebmlIDTracks             uint32 = 0x1654ae6b
	ebmlIDTrackEntry         uint32 = 0xae
	ebmlIDTrackNumber        uint32 = 0xd7
	ebmlIDTrackUID           uint32 = 0x73c5
	ebmlIDTrackType          uint32 = 0x83
	ebmlIDFlagEnabled        uint32 = 0xb9
	ebmlIDFlagDefault        uint32 = 0x88
	ebmlIDFlagForced         uint32 = 0x55aa
	ebmlIDFlagLacing         uint32 = 0x9c
	ebmlIDMinCache           uint32 = 0x6de7
	ebmlIDDefaultDuration    uint32 = 0x23e383
	ebmlIDMaxBlockAdditionID uint32 = 0x55ee
	ebmlIDCodecDecodeAll     uint32 = 0xaa
	ebmlIDSeekPreRoll        uint32 = 0x56bb
	ebmlIDName               uint32 = 0x536e
	ebmlIDLanguage           uint32 = 0x22b59c
	ebmlIDLanguageIETF       uint32 = 0x22b59d
	ebmlIDCodecID            uint32 = 0x86
	ebmlIDContentEncodings   uint32 = 0x6d80
	ebmlIDCluster            uint32 = 0x1f43b675
	ebmlIDTimestamp          uint32 = 0xe7
	ebmlIDSimpleBlock        uint32 = 0xa3
	ebmlIDBlockGroup         uint32 = 0xa0
	ebmlIDEncryptedBlock     uint32 = 0xaf
	ebmlIDSilentTracks       uint32 = 0x5854
	ebmlIDPosition           uint32 = 0xa7
	ebmlIDPrevSize           uint32 = 0xab
	ebmlIDVoid               uint32 = 0xec
	ebmlIDCRC32              uint32 = 0xbf
)
