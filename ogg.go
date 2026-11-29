package oggvorbis

import (
	"bytes"
	"encoding/binary"
	"errors"
	"io"
)

// Errors returned for malformed ogg containers. They are deliberately plain
// errors so callers can use errors.Is with the standard sentinels (for example
// io.ErrUnexpectedEOF) while malformed-chain problems carry their own message.
var (
	errUnexpectedContinuation = errors.New("ogg: continued packet flag without an unfinished packet")
	errMissingContinuation    = errors.New("ogg: page continues a packet but the continued flag is missing")
	errSerialChanged          = errors.New("ogg: stream serial number changed inside a logical stream")
	errSerialReused           = errors.New("ogg: chained stream reuses a serial number")
	errBadSequence            = errors.New("ogg: page sequence number is not consecutive")
	errBosNotFirst            = errors.New("ogg: beginning-of-stream page is not the first page of a stream")
	errOpenPacketAtEOS        = errors.New("ogg: end-of-stream page leaves a packet unfinished")
	errGranuleBackwards       = errors.New("ogg: granule position went backwards")
	errNoGranuleAtEOF         = errors.New("ogg: unexpected physical EOF and no granule position to determine the stream's end")
	errExpectedBos            = errors.New("ogg: expected the beginning of a chained stream")
)

// chainValidator implements the framing rules shared by the streaming reader
// and the seek index, so both use exactly the same checks.
//
// A logical stream runs from a beginning-of-stream page (BOS) to an
// end-of-stream page (EOS). A chained file is a sequence of such streams,
// each with a serial number that has not been used before, whose page sequence
// numbers restart at zero.
type chainValidator struct {
	serial     uint32
	haveSerial bool
	seen       map[uint32]bool

	seq        uint32
	haveSeq    bool
	open       bool // a BOS has been seen without a matching EOS
	expectCont bool // the previous page ended with an unfinished packet
}

// check validates one page. It returns bos=true when the page starts a new
// logical stream (in which case the per-stream state has been reset).
func (v *chainValidator) check(p *page) (bos bool, err error) {
	continued := p.HeaderTypeFlag&headerFlagContinuedPacket != 0
	if continued && !v.expectCont {
		return false, errUnexpectedContinuation
	}
	if !continued && v.expectCont {
		return false, errMissingContinuation
	}

	if p.isFirst() {
		if continued {
			return false, errUnexpectedContinuation
		}
		if v.open {
			// The previous logical stream never produced an EOS.
			return false, errExpectedBos
		}
		if v.haveSerial && p.StreamSerialNumber == v.serial {
			return false, errSerialReused
		}
		if v.seen != nil && v.seen[p.StreamSerialNumber] {
			return false, errSerialReused
		}
		if p.PageSequenceNumber != 0 {
			return false, errBadSequence
		}
		if v.seen == nil {
			v.seen = make(map[uint32]bool)
		}
		v.seen[p.StreamSerialNumber] = true
		v.serial = p.StreamSerialNumber
		v.haveSerial = true
		v.seq = 0
		v.haveSeq = true
		v.open = true
		v.expectCont = p.needsContinue
		bos = true
		return bos, nil
	}

	if !v.haveSerial {
		return false, errBosNotFirst
	}
	if p.StreamSerialNumber != v.serial {
		return false, errSerialChanged
	}
	if v.haveSeq && p.PageSequenceNumber != v.seq+1 {
		return false, errBadSequence
	}
	v.seq = p.PageSequenceNumber
	v.haveSeq = true
	v.expectCont = p.needsContinue
	if p.isLast() {
		if p.needsContinue {
			return false, errOpenPacketAtEOS
		}
		v.open = false
		v.expectCont = false
	}
	return false, nil
}

// errSegmentBoundary signals that the next physical page starts a new chained
// logical stream. The BOS page is kept cached so NextSegment can load it.
var errSegmentBoundary = errors.New("ogg: reached a chained stream boundary")

type oggReader struct {
	source io.Reader
	seeker io.Seeker
	buffer []byte

	// page currently being consumed.
	page        page
	havePage    bool
	packetIndex int

	// One-page lookahead. The streaming path never reads more than a single
	// page ahead, so a non-seekable source is never drained up front.
	prefetched  bool
	next        *page
	prefetchErr error
	atEOF       bool

	// lastPacket marks the final packet of the current logical stream.
	// endGranule is the granule position that trims that packet's tail.
	// compatEOF marks the legacy case of a final segment that reaches a
	// physical EOF on a complete page without an EOS page: its last granule is
	// used only for the reported length, never to trim or clamp decoded PCM.
	lastPacket  bool
	compatEOF   bool
	endGranule  int64
	lastPagePos int64 // last known granule position of the current stream
	validator   chainValidator
}

func (r *oggReader) reset() {
	r.buffer = nil
	r.page = page{}
	r.havePage = false
	r.packetIndex = 0
	r.prefetched = false
	r.next = nil
	r.prefetchErr = nil
	r.atEOF = false
	r.lastPacket = false
	r.compatEOF = false
	r.endGranule = -1
	r.lastPagePos = -1
	r.validator = chainValidator{}
}

// readPage reads and fully validates the next physical page.
// A clean io.EOF is returned when no page starts at the current position;
// truncated pages are converted to io.ErrUnexpectedEOF by the page parser.
func (r *oggReader) readPage() (*page, error) {
	var p page
	if err := p.read(r); err != nil {
		return nil, err
	}
	bos, err := r.validator.check(&p)
	if err != nil {
		return nil, err
	}
	if bos {
		r.lastPagePos = -1
	}
	if p.AbsoluteGranulePosition != -1 {
		if !bos && r.lastPagePos >= 0 && p.AbsoluteGranulePosition < r.lastPagePos {
			return nil, errGranuleBackwards
		}
		r.lastPagePos = p.AbsoluteGranulePosition
	}
	return &p, nil
}

// loadPage makes the prefetched page (or a freshly read one) current and then
// refills the one-page lookahead.
func (r *oggReader) loadPage() (*page, error) {
	var p *page
	if r.prefetched {
		r.prefetched = false
		p = r.next
		r.next = nil
	} else if r.prefetchErr != nil {
		err := r.prefetchErr
		r.prefetchErr = nil
		return nil, err
	} else {
		var err error
		p, err = r.readPage()
		if err != nil {
			return nil, err
		}
	}
	r.page = *p
	r.havePage = true
	r.packetIndex = 0
	if p.HeaderTypeFlag&headerFlagContinuedPacket != 0 {
		// The first slot is the tail of a packet that started earlier.
		r.packetIndex = 1
	}
	r.prefetch()
	return &r.page, nil
}

// prefetch reads exactly the page following the current one, or records a
// clean physical EOF. Any error is deferred until the reader advances.
func (r *oggReader) prefetch() {
	r.prefetched = false
	r.next = nil
	r.prefetchErr = nil
	p, err := r.readPage()
	if err != nil {
		if err == io.EOF {
			r.atEOF = true
			return
		}
		r.prefetchErr = err
		return
	}
	r.next = p
	r.prefetched = true
}

// NextPacket returns the next reassembled packet of the current logical
// stream. Packets that span pages are joined transparently.
//
// It returns errSegmentBoundary when the next page begins another chained
// stream (the BOS page stays cached), and io.EOF at a clean physical EOF.
func (r *oggReader) NextPacket() ([]byte, error) {
	if !r.havePage {
		p, err := r.loadPage()
		if err != nil {
			return nil, err
		}
		_ = p
	}
	if r.packetIndex == r.page.packetCount {
		rest := r.page.packets[r.page.packetCount]
		if r.page.AbsoluteGranulePosition != -1 {
			r.lastPagePos = r.page.AbsoluteGranulePosition
		}
		next, err := r.advance()
		if err != nil {
			return nil, err
		}
		if len(rest) > 0 {
			next.packets[0] = append(rest, next.packets[0]...)
		}
		r.page = *next
		r.havePage = true
		r.packetIndex = 0
		return r.NextPacket()
	}
	packet := r.page.packets[r.packetIndex]
	r.packetIndex++
	if r.packetIndex == r.page.packetCount && !r.page.needsContinue {
		switch {
		case r.page.isLast():
			r.lastPacket = true
			r.compatEOF = false
			r.endGranule = r.page.AbsoluteGranulePosition
		case r.atEOF && r.validator.open:
			// Legacy compatibility: a final segment whose last page is
			// complete and leaves no unfinished packet, followed directly by
			// a physical EOF, ends at its last valid granule position. The
			// granule is only reported, never used to trim the PCM.
			r.lastPacket = true
			r.compatEOF = true
			r.endGranule = r.lastPagePos
		}
	}
	return packet, nil
}

// advance moves to the next physical page, using the lookahead result.
func (r *oggReader) advance() (*page, error) {
	if r.prefetched {
		if r.next.isFirst() {
			return nil, errSegmentBoundary
		}
		r.prefetched = false
		p := r.next
		r.next = nil
		r.prefetch()
		return p, nil
	}
	if r.prefetchErr != nil {
		err := r.prefetchErr
		r.prefetchErr = nil
		return nil, err
	}
	if r.atEOF {
		return nil, io.EOF
	}
	p, err := r.readPage()
	if err != nil {
		return nil, err
	}
	if p.isFirst() {
		// Cache it for NextSegment.
		r.next = p
		r.prefetched = true
		return nil, errSegmentBoundary
	}
	r.page = *p
	r.prefetch()
	return &r.page, nil
}

// packetFinishesPage reports whether the most recently returned packet was
// the last complete packet on its page, i.e. the next packet requires reading
// another page (or crossing a boundary).
func (r *oggReader) packetFinishesPage() bool {
	return r.havePage && r.packetIndex == r.page.packetCount && !r.page.needsContinue
}

// currentGranule returns the current page's granule, or -1 if unset.
func (r *oggReader) currentGranule() int64 {
	if !r.havePage {
		return -1
	}
	return r.page.AbsoluteGranulePosition
}

// NextSegment moves from a finished logical stream to the next one.
// It returns (true, nil) when a new BOS page has been loaded, (false, nil) at
// a clean physical EOF, and an error for any other framing.
func (r *oggReader) NextSegment() (bool, error) {
	var p *page
	if r.prefetched {
		p = r.next
		r.next = nil
		r.prefetched = false
	} else {
		var err error
		p, err = r.readPage()
		if err == io.EOF {
			r.atEOF = true
			return false, nil
		}
		if err != nil {
			return false, err
		}
	}
	if !p.isFirst() {
		return false, errExpectedBos
	}
	// The validator accepted the BOS page and reset the per-stream state.
	r.page = *p
	r.havePage = true
	r.packetIndex = 0
	r.lastPacket = false
	r.endGranule = -1
	r.lastPagePos = -1
	r.prefetch()
	return true, nil
}

// primeAt installs validation state for reading starting at an arbitrary page
// of an already validated stream (used by indexed seeking). The page with the
// given sequence number is the next one read; its serial must match and it
// must not itself be a continuation.
func (r *oggReader) primeAt(serial uint32, seq uint32) {
	r.validator = chainValidator{
		serial:     serial,
		haveSerial: true,
		seen:       map[uint32]bool{serial: true},
		seq:        seq,
		haveSeq:    false, // the first page read establishes the sequence
		open:       true,
	}
}

func (r *oggReader) Read(p []byte) (int, error) {
	if len(r.buffer) > 0 {
		n := copy(p, r.buffer)
		r.buffer = r.buffer[n:]
		return n, nil
	}
	return r.source.Read(p)
}

const (
	headerFlagContinuedPacket   = 1
	headerFlagBeginningOfStream = 2
	headerFlagEndOfStream       = 4
)

var capturePattern = [4]byte{'O', 'g', 'g', 'S'}

type pageHeader struct {
	CapturePattern          [4]byte
	StreamStructureVersion  uint8
	HeaderTypeFlag          byte
	AbsoluteGranulePosition int64
	StreamSerialNumber      uint32
	PageSequenceNumber      uint32
	PageChecksum            uint32
	PageSegments            uint8
}

func (p *pageHeader) isFirst() bool { return p.HeaderTypeFlag&headerFlagBeginningOfStream != 0 }
func (p *pageHeader) isLast() bool  { return p.HeaderTypeFlag&headerFlagEndOfStream != 0 }

type page struct {
	pageHeader
	headerChecksum uint32
	packetCount    int
	packetSizes    []int
	segTable       []byte
	totalSize      int
	needsContinue  bool
	content        []byte
	packets        [][]byte
}

func (p *page) read(r io.Reader) error {
	err := p.readHeader(r)
	if err != nil {
		return err
	}
	return p.readContent(r)
}

func (p *page) readHeader(r io.Reader) error {
	data := make([]byte, 27)
	_, err := io.ReadFull(r, data)
	if err != nil {
		return err
	}
	binary.Read(bytes.NewReader(data), binary.LittleEndian, &p.pageHeader)
	if p.CapturePattern != capturePattern {
		return errors.New("ogg: missing capture pattern")
	}
	if p.StreamStructureVersion != 0 {
		return errors.New("ogg: unsupported version")
	}
	segmentTable := make([]byte, p.PageSegments)
	_, err = io.ReadFull(r, segmentTable)
	if err != nil {
		return noEOF(err)
	}
	data[22], data[23], data[24], data[25] = 0, 0, 0, 0
	p.headerChecksum = crcUpdate(0, data)
	p.headerChecksum = crcUpdate(p.headerChecksum, segmentTable)
	p.segTable = segmentTable

	size := 0
	p.totalSize = 0
	p.packetCount = 0
	p.packetSizes = nil
	for _, s := range segmentTable {
		size += int(s)
		p.totalSize += int(s)
		if s < 0xFF {
			p.packetCount++
			p.packetSizes = append(p.packetSizes, size)
			size = 0
		}
	}
	// A page may legitimately have zero segments; guard against the
	// uint8 underflow of PageSegments-1 that would index an empty table.
	p.needsContinue = len(segmentTable) > 0 && segmentTable[len(segmentTable)-1] == 0xFF
	return nil
}

func (p *page) readContent(r io.Reader) error {
	content := make([]byte, p.totalSize)
	_, err := io.ReadFull(r, content)
	if err != nil {
		return noEOF(err)
	}
	checksum := crcUpdate(p.headerChecksum, content)
	if checksum != p.PageChecksum {
		return errors.New("ogg: wrong checksum")
	}
	p.content = content
	p.packets = make([][]byte, p.packetCount+1)
	offset := 0
	for i, size := range p.packetSizes {
		p.packets[i] = content[offset : offset+size]
		offset += size
	}
	p.packets[p.packetCount] = content[offset:]
	return nil
}

func noEOF(err error) error {
	if err == io.EOF {
		return io.ErrUnexpectedEOF
	}
	return err
}

// walkPackets reassembles the packets completed on a page by walking its
// lacing values. open is the unfinished packet carried in from the previous
// page (nil when none). Every completed packet is passed to fn and the
// returned slice is the packet still open at the page's end (or nil).
//
// This is the single reassembly rule shared by the streaming reader's index
// builder; it handles continuation-only pages (which finish no packet) without
// confusing a continuation tail with an unfinished packet.
func walkPackets(p *page, open []byte, fn func([]byte)) []byte {
	bodyOff := 0
	for _, s := range p.segTable {
		open = append(open, p.content[bodyOff:bodyOff+int(s)]...)
		bodyOff += int(s)
		if s < 0xFF {
			fn(open)
			open = nil
		}
	}
	return open
}
