package astits

import (
	"bytes"
	"encoding/binary"
	"errors"
	"fmt"
	"io"
	"sort"

	"github.com/asticode/go-astikit"
)

// Errors returned by the seek index API.
var (
	// ErrSeekIndexNotSeekable is returned when the demuxer reader is not an io.ReadSeeker.
	ErrSeekIndexNotSeekable = errors.New("astits: seek index requires an io.ReadSeeker")
	// ErrSeekIndexUnsupportedOptions is returned when the demuxer uses a custom packets parser
	// or a custom packet skipper.
	ErrSeekIndexUnsupportedOptions = errors.New("astits: seek index is not supported with a custom packets parser or packet skipper")
	// ErrSeekIndexUnsupportedPacketSize is returned when the transport stream does not use
	// 188-byte packets.
	ErrSeekIndexUnsupportedPacketSize = errors.New("astits: seek index only supports 188-byte transport stream packets")
	// ErrSeekIndexUnsupportedStream is returned when the transport stream contains scrambled
	// or errored packets.
	ErrSeekIndexUnsupportedStream = errors.New("astits: seek index only supports unscrambled transport streams without packet errors")
	// ErrSeekIndexOwnerMismatch is returned when an index is used with a demuxer other than the
	// one that built it.
	ErrSeekIndexOwnerMismatch = errors.New("astits: seek index belongs to another demuxer")
	// ErrSeekIndexPointNotFound is returned when no indexed point matches the requested program,
	// epoch and PTS.
	ErrSeekIndexPointNotFound = errors.New("astits: no seek point matches the requested program, epoch and PTS")
)

// SeekPoint is a random access point in a transport stream.
type SeekPoint struct {
	// ProgramNumber is the program the indexed PES belongs to.
	ProgramNumber uint16
	// Epoch is the topology generation of the program when the PES started.
	Epoch uint64
	// PID is the elementary stream PID of the indexed PES.
	PID uint16
	// PTS90k is the presentation timestamp of the PES, in 90 kHz units.
	PTS90k int64
	// Offset is the position of the first 188-byte TS packet of the PES, counted from the
	// beginning of the file.
	Offset int64
}

// SeekIndex is an immutable index of random access points built from a Demuxer.
//
// A SeekIndex belongs to the Demuxer that built it and must not be used with another one.
type SeekIndex struct {
	owner  *Demuxer
	points []SeekPoint
	states []*seekState
}

// Points returns the indexed seek points. The returned slice is a copy: modifying it does not
// modify the index.
func (i *SeekIndex) Points() []SeekPoint {
	if i == nil {
		return nil
	}
	out := make([]SeekPoint, len(i.points))
	copy(out, i.points)
	return out
}

// seekState is the PAT/PMT classification state in effect when a seek point was indexed.
type seekState struct {
	programMap map[uint16]uint16 // PMT PID -> program number
	streamMap  map[uint16]uint16 // elementary PID -> program number
}

func newSeekState() *seekState {
	return &seekState{
		programMap: make(map[uint16]uint16),
		streamMap:  make(map[uint16]uint16),
	}
}

// restore makes the demuxer maps match the indexed state.
func (s *seekState) restore(dmx *Demuxer) {
	dmx.programMap = newProgramMap()
	dmx.streamMap = newElementaryStreamMap()
	if s == nil {
		return
	}
	for pid, n := range s.programMap {
		dmx.programMap.setUnlocked(pid, n)
	}
	for pid, n := range s.streamMap {
		dmx.streamMap.setUnlocked(pid, n)
	}
}

// BuildSeekIndex scans the whole transport stream from the beginning and builds a random access
// index for it.
//
// It can be called at any time, including after the stream has been partially or completely
// read. Whether it succeeds or fails, the physical reader position is restored and the demuxer's
// packet pool, pending data and next NextData result are left untouched. The callback functions
// configured on the demuxer are never called during the scan.
//
// If the scan fails, the index previously built by this demuxer (if any) is left in place.
func (dmx *Demuxer) BuildSeekIndex() (*SeekIndex, error) {
	r, err := dmx.seekableReader()
	if err != nil {
		return nil, err
	}

	// Remember the physical position and restore it on return.
	cur, err := r.Seek(0, io.SeekCurrent)
	if err != nil {
		return nil, fmt.Errorf("astits: getting current reader position failed: %w", err)
	}
	defer func() {
		_, _ = r.Seek(cur, io.SeekStart)
	}()

	sc := &seekScanner{
		r:            r,
		programs:     make(map[uint16]*seekProgram),
		progMapAcc:   make(map[uint16]uint16),
		streamMapAcc: make(map[uint16]uint16),
		assemblers:   make(map[uint16]*psiAssembler),
		activeES:     make(map[uint16]seekESRef),
		pes:          make(map[uint16]*seekPES),
	}
	idx, err := sc.scan()
	if err != nil {
		return nil, err
	}

	// The index belongs to this demuxer.
	idx.owner = dmx
	dmx.seekIndex = idx
	return idx, nil
}

// SeekIndexed seeks to the last indexed point whose PTS is lower than or equal to pts90k among
// the points of the given program and epoch, then positions the demuxer on that point so that
// NextData continues demuxing from there.
//
// The index must have been built by this demuxer, and the underlying file must not have changed
// since it was built.
func (dmx *Demuxer) SeekIndexed(index *SeekIndex, program uint16, epoch uint64, pts90k int64) (SeekPoint, error) {
	if index == nil || index.owner != dmx {
		return SeekPoint{}, ErrSeekIndexOwnerMismatch
	}
	r, err := dmx.seekableReader()
	if err != nil {
		return SeekPoint{}, err
	}

	// Pick the last point not after the target. Indexed PTS are strictly increasing within a
	// program and epoch, so this is the point with the greatest PTS that does not exceed the
	// target.
	best := -1
	for k := range index.points {
		p := &index.points[k]
		if p.ProgramNumber != program || p.Epoch != epoch {
			continue
		}
		if p.PTS90k <= pts90k && (best < 0 || p.PTS90k >= index.points[best].PTS90k) {
			best = k
		}
	}
	if best < 0 {
		return SeekPoint{}, ErrSeekIndexPointNotFound
	}
	sp := index.points[best]

	// Position the reader on the first packet of the PES, without reading anything before it.
	if _, err = r.Seek(sp.Offset, io.SeekStart); err != nil {
		return SeekPoint{}, fmt.Errorf("astits: seeking to %d failed: %w", sp.Offset, err)
	}

	// The scan verified a 188-byte packet layout: pin it so that the next NextData does not run
	// the packet size auto-detection, which rewinds to the beginning of the file.
	if dmx.optPacketSize == 0 {
		dmx.optPacketSize = MpegTsPacketSize
	}

	// Restore the classification state active when this packet was seen.
	var state *seekState
	if best < len(index.states) {
		state = index.states[best]
	}
	state.restore(dmx)

	// Drop pending data and partial PES. Each PID now drops continuation packets until its next
	// payload unit start: data received before the seek point must not be assembled with data
	// received after it.
	dmx.dataBuffer = nil
	dmx.packetBuffer = nil
	dmx.packetPool = newPacketPool(dmx.programMap)
	dmx.packetPool.seekMode = true
	dmx.packetPool.activated = make(map[uint32]bool)
	return sp, nil
}

// seekableReader validates the demuxer configuration and returns the underlying read seeker.
func (dmx *Demuxer) seekableReader() (io.ReadSeeker, error) {
	r, ok := dmx.r.(io.ReadSeeker)
	if !ok {
		return nil, ErrSeekIndexNotSeekable
	}
	if dmx.optPacketsParser != nil || dmx.optPacketSkipper != nil {
		return nil, ErrSeekIndexUnsupportedOptions
	}
	if dmx.optPacketSize != 0 && dmx.optPacketSize != MpegTsPacketSize {
		return nil, ErrSeekIndexUnsupportedPacketSize
	}
	return r, nil
}

// seekESDecl is the declaration of an elementary stream in a PMT.
type seekESDecl struct {
	pid        uint16
	streamType StreamType
}

// seekProgram is the tracked state of a single program.
type seekProgram struct {
	number      uint16
	active      bool
	boundPID    uint16 // PMT PID currently in effect
	pendingPID  uint16 // PMT PID advertised by the latest PAT
	hasPending  bool
	hasTopology bool
	topology    []byte // canonical PMT content, version and CRC removed
	es          []seekESDecl
	epoch       uint64 // epoch of the topology currently in effect
	nextEpoch   uint64 // epoch to use for the next topology
}

// seekESRef is a currently declared elementary stream.
type seekESRef struct {
	program uint16
	h264    bool
}

// seekPES is a PES whose first packet started at a random access point and which is still being
// gathered.
type seekPES struct {
	pid     uint16
	program uint16
	epoch   uint64
	offset  int64
	state   *seekState
	hdr     []byte // first bytes of the PES, enough to parse any optional header
	n       int    // total payload bytes gathered so far
}

const seekPESHeaderBytes = 512

func (p *seekPES) add(b []byte) {
	if len(p.hdr) < seekPESHeaderBytes && len(b) > 0 {
		n := seekPESHeaderBytes - len(p.hdr)
		if n > len(b) {
			n = len(b)
		}
		p.hdr = append(p.hdr, b[:n]...)
	}
	p.n += len(b)
}

func (p *seekPES) complete() bool {
	if len(p.hdr) < 6 {
		return false
	}
	l := binary.BigEndian.Uint16(p.hdr[4:6])
	if l == 0 {
		return false // unbounded video PES: ends at the next PUSI or EOF
	}
	return p.n >= 6+int(l)
}

// seekRawPoint pairs an indexed point with its classification snapshot.
type seekRawPoint struct {
	point SeekPoint
	state *seekState
}

// psiAssembler assembles complete PSI sections, which may span packets.
type psiAssembler struct {
	buf       []byte
	onSection func([]byte)
}

func (a *psiAssembler) feed(data []byte, pusi bool) {
	if pusi {
		if len(data) == 0 {
			a.buf = a.buf[:0]
			return
		}
		ptr := int(data[0])
		if ptr > len(data)-1 {
			ptr = len(data) - 1
		}
		// Bytes before the pointer target complete the previous section.
		if len(a.buf) > 0 && ptr > 0 {
			a.buf = append(a.buf, data[1:1+ptr]...)
			a.drain()
		}
		a.buf = a.buf[:0]
		data = data[1+ptr:]
	} else if len(a.buf) == 0 {
		// Continuation of an unknown or discarded section.
		return
	}
	if len(data) > 0 {
		a.buf = append(a.buf, data...)
	}
	a.drain()
}

func (a *psiAssembler) drain() {
	for len(a.buf) >= 3 {
		l := int(binary.BigEndian.Uint16(a.buf[1:3]) & 0x0fff)
		total := 3 + l
		if len(a.buf) < total {
			return
		}
		section := make([]byte, total)
		copy(section, a.buf[:total])
		a.buf = a.buf[total:]
		if a.onSection != nil {
			a.onSection(section)
		}
	}
}

// seekScanner scans a transport stream and builds a SeekIndex.
type seekScanner struct {
	r io.ReadSeeker

	programs     map[uint16]*seekProgram
	progMapAcc   map[uint16]uint16 // accumulated PMT PID -> program number
	streamMapAcc map[uint16]uint16 // accumulated elementary PID -> program number
	assemblers   map[uint16]*psiAssembler
	activeES     map[uint16]seekESRef
	pes          map[uint16]*seekPES
	rawPoints    []seekRawPoint
	state        *seekState // cached snapshot of the accumulated maps
}

func (sc *seekScanner) scan() (*SeekIndex, error) {
	if _, err := sc.r.Seek(0, io.SeekStart); err != nil {
		return nil, fmt.Errorf("astits: seeking to 0 failed: %w", err)
	}

	sc.getAssembler(PIDPAT).onSection = sc.onPAT

	pkt := make([]byte, MpegTsPacketSize)
	var offset int64
	for {
		if _, err := io.ReadFull(sc.r, pkt); err != nil {
			if err == io.EOF || err == io.ErrUnexpectedEOF {
				break
			}
			return nil, fmt.Errorf("astits: reading transport stream failed: %w", err)
		}
		if err := sc.handlePacket(pkt, offset); err != nil {
			return nil, err
		}
		offset += MpegTsPacketSize
	}

	// Unbounded (zero length) video PES are delivered at EOF.
	for pid, p := range sc.pes {
		sc.finishPES(p)
		delete(sc.pes, pid)
	}

	return sc.buildIndex(), nil
}

func (sc *seekScanner) getAssembler(pid uint16) *psiAssembler {
	a, ok := sc.assemblers[pid]
	if !ok {
		a = &psiAssembler{}
		sc.assemblers[pid] = a
	}
	return a
}

func (sc *seekScanner) handlePacket(pkt []byte, offset int64) error {
	if pkt[0] != syncByte {
		return ErrSeekIndexUnsupportedPacketSize
	}

	// Transport error indicator.
	if pkt[1]&0x80 != 0 {
		return ErrSeekIndexUnsupportedStream
	}

	h := PacketHeader{
		ContinuityCounter:          uint8(pkt[3] & 0xf),
		HasAdaptationField:         pkt[3]&0x20 > 0,
		HasPayload:                 pkt[3]&0x10 > 0,
		PayloadUnitStartIndicator:  pkt[1]&0x40 > 0,
		PID:                        uint16(pkt[1]&0x1f)<<8 | uint16(pkt[2]),
		TransportPriority:          pkt[1]&0x20 > 0,
		TransportScramblingControl: pkt[3] >> 6 & 0x3,
	}
	if h.TransportScramblingControl != ScramblingControlNotScrambled {
		return ErrSeekIndexUnsupportedStream
	}

	// Adaptation field.
	payloadStart := 4
	randomAccess := false
	if h.HasAdaptationField {
		if payloadStart >= len(pkt) {
			return ErrSeekIndexUnsupportedStream
		}
		afLen := int(pkt[payloadStart])
		payloadStart++
		if afLen > 0 && payloadStart < len(pkt) {
			randomAccess = pkt[payloadStart]&0x40 > 0
		}
		payloadStart += afLen
	}

	var payload []byte
	if h.HasPayload && payloadStart < len(pkt) {
		payload = pkt[payloadStart:]
	}

	// Classify the payload the same way the demuxer does: PSI first, PES otherwise.
	if h.PID == PIDPAT {
		sc.getAssembler(h.PID).feed(payload, h.PayloadUnitStartIndicator)
		return nil
	}
	if _, ok := sc.progMapAcc[h.PID]; ok {
		a := sc.getAssembler(h.PID)
		if a.onSection == nil {
			a.onSection = func(section []byte) { sc.onPMT(h.PID, section) }
		}
		a.feed(payload, h.PayloadUnitStartIndicator)
		return nil
	}
	if ref, ok := sc.activeES[h.PID]; ok && ref.h264 {
		sc.onESSection(h.PID, ref, h.PayloadUnitStartIndicator, randomAccess, payload, offset)
		return nil
	}
	// A PES that started as a random access point must keep gathering even if the topology
	// changed underneath it: it stays bound to the epoch and snapshot of its first packet.
	if _, ok := sc.pes[h.PID]; ok {
		sc.onESSection(h.PID, seekESRef{}, h.PayloadUnitStartIndicator, randomAccess, payload, offset)
	}
	return nil
}

// onESSection gathers a video PES and records a point if it started with a random access
// indicator.
func (sc *seekScanner) onESSection(pid uint16, ref seekESRef, pusi, randomAccess bool, payload []byte, offset int64) {
	if pusi {
		// A new PES on this PID ends the previous one, whatever its kind.
		if p, ok := sc.pes[pid]; ok {
			sc.finishPES(p)
			delete(sc.pes, pid)
		}
		if !randomAccess || !ref.h264 {
			return
		}
		prog := sc.programs[ref.program]
		if prog == nil || !prog.active {
			return
		}
		p := &seekPES{
			pid:     pid,
			program: ref.program,
			epoch:   prog.epoch,
			offset:  offset,
			state:   sc.snapshot(),
		}
		p.add(payload)
		sc.pes[pid] = p
		if p.complete() {
			sc.finishPES(p)
			delete(sc.pes, pid)
		}
		return
	}

	p, ok := sc.pes[pid]
	if !ok {
		return // continuation before the next PUSI: dropped
	}
	p.add(payload)
	if p.complete() {
		sc.finishPES(p)
		delete(sc.pes, pid)
	}
}

// finishPES records a point if the complete PES carries a PTS.
func (sc *seekScanner) finishPES(p *seekPES) {
	if len(p.hdr) < 6 {
		return
	}
	declared := binary.BigEndian.Uint16(p.hdr[4:6])
	if declared != 0 && p.n < 6+int(declared) {
		return // truncated: not a complete PES
	}
	if p.hdr[0] != 0 || p.hdr[1] != 0 || p.hdr[2] != 1 {
		return
	}
	pts, ok := parsePESPTSPts(p.hdr)
	if !ok || pts < 0 {
		return
	}
	sc.rawPoints = append(sc.rawPoints, seekRawPoint{
		point: SeekPoint{
			ProgramNumber: p.program,
			Epoch:         p.epoch,
			PID:           p.pid,
			PTS90k:        pts,
			Offset:        p.offset,
		},
		state: p.state,
	})
}

// parsePESPTSPts extracts the PTS of a PES from its first bytes.
func parsePESPTSPts(buf []byte) (int64, bool) {
	i := astikit.NewBytesIterator(buf)
	i.Seek(3)
	h, _, _, err := parsePESHeader(i)
	if err != nil || h.OptionalHeader == nil || h.OptionalHeader.PTS == nil {
		return 0, false
	}
	return h.OptionalHeader.PTS.Base, true
}

// snapshot returns the accumulated PAT/PMT classification state, reusing the previous snapshot
// as long as no table has been seen since.
func (sc *seekScanner) snapshot() *seekState {
	if sc.state != nil {
		return sc.state
	}
	s := newSeekState()
	for pid, n := range sc.progMapAcc {
		s.programMap[pid] = n
	}
	for pid, n := range sc.streamMapAcc {
		s.streamMap[pid] = n
	}
	sc.state = s
	return s
}

func (sc *seekScanner) invalidateSnapshot() {
	sc.state = nil
}

// onPAT processes a complete PAT section.
func (sc *seekScanner) onPAT(section []byte) {
	entries, ok := parsePATSectionForSeek(section)
	if !ok {
		return
	}

	// Apply the PAT the way the demuxer's program map does: mappings accumulate.
	for program, pid := range entries {
		sc.progMapAcc[pid] = program
	}
	sc.invalidateSnapshot()

	// Update the program topology state.
	for number, pid := range entries {
		p, ok := sc.programs[number]
		if !ok {
			p = &seekProgram{number: number}
			sc.programs[number] = p
		}
		p.pendingPID = pid
		p.hasPending = true
	}
	for number, p := range sc.programs {
		if _, ok := entries[number]; ok {
			continue
		}
		// The program is no longer advertised: stop recording new points immediately. PES that
		// already started keep gathering and remain bound to the epoch of their first packet.
		if p.active {
			p.active = false
			sc.rebuildActiveES()
		}
		p.hasPending = false
	}
}

// onPMT processes a complete PMT section received on a known PMT PID.
func (sc *seekScanner) onPMT(pid uint16, section []byte) {
	info, ok := parsePMTSectionForSeek(section)
	if !ok {
		return
	}

	// Mirror the demuxer's elementary stream map, which accumulates mappings.
	for _, es := range info.es {
		sc.streamMapAcc[es.pid] = info.program
	}
	sc.invalidateSnapshot()

	p, ok := sc.programs[info.program]
	if !ok {
		return
	}
	canon := canonicalPMT(section)

	if !p.active {
		// A removed/rebuilt program only comes back on its advertised PMT PID.
		if p.hasPending && p.pendingPID == pid {
			p.active = true
			p.boundPID = pid
			p.hasTopology = true
			p.topology = canon
			p.es = info.es
			p.epoch = p.nextEpoch
			p.nextEpoch++
			sc.rebuildActiveES()
		}
		return
	}

	if p.hasPending && p.pendingPID != p.boundPID {
		// A PAT changed the PMT PID: switch only once a complete PMT shows up on the new PID.
		// Stale PMTs still arriving on the old PID (or any other one) are ignored.
		if pid == p.pendingPID {
			p.boundPID = pid
			p.topology = canon
			p.es = info.es
			p.hasTopology = true
			p.epoch = p.nextEpoch
			p.nextEpoch++
			sc.rebuildActiveES()
		}
		return
	}

	if pid == p.boundPID {
		if p.hasTopology && bytes.Equal(p.topology, canon) {
			return // duplicate content: same epoch
		}
		p.topology = canon
		p.es = info.es
		p.hasTopology = true
		p.epoch = p.nextEpoch
		p.nextEpoch++
		sc.rebuildActiveES()
	}
}

// rebuildActiveES recomputes the elementary streams currently declared by active programs.
func (sc *seekScanner) rebuildActiveES() {
	active := make(map[uint16]seekESRef)
	numbers := make([]int, 0, len(sc.programs))
	for n := range sc.programs {
		numbers = append(numbers, int(n))
	}
	sort.Ints(numbers)
	for _, n := range numbers {
		p := sc.programs[uint16(n)]
		if !p.active || !p.hasTopology {
			continue
		}
		for _, es := range p.es {
			active[es.pid] = seekESRef{program: p.number, h264: es.streamType == StreamTypeH264Video}
		}
	}
	sc.activeES = active
}

// buildIndex sorts the collected points by file offset and aligns their snapshots.
func (sc *seekScanner) buildIndex() *SeekIndex {
	sort.SliceStable(sc.rawPoints, func(a, b int) bool {
		return sc.rawPoints[a].point.Offset < sc.rawPoints[b].point.Offset
	})
	idx := &SeekIndex{
		points: make([]SeekPoint, len(sc.rawPoints)),
		states: make([]*seekState, len(sc.rawPoints)),
	}
	for k, rp := range sc.rawPoints {
		idx.points[k] = rp.point
		idx.states[k] = rp.state
	}
	return idx
}

type seekPMTInfo struct {
	program uint16
	es      []seekESDecl
}

// parsePATSectionForSeek validates and parses a current, single-section PAT.
func parsePATSectionForSeek(section []byte) (map[uint16]uint16, bool) {
	if !validCurrentSingleSection(section, PSITableIDPAT) || len(section) < 12 {
		return nil, false
	}
	entries := make(map[uint16]uint16)
	end := len(section) - 4
	for i := 8; i+4 <= end; i += 4 {
		number := binary.BigEndian.Uint16(section[i : i+2])
		pid := uint16(section[i+2]&0x1f)<<8 | uint16(section[i+3])
		if number > 0 { // program 0 is reserved to the NIT
			entries[number] = pid
		}
	}
	return entries, true
}

// parsePMTSectionForSeek validates and parses a current, single-section PMT.
func parsePMTSectionForSeek(section []byte) (seekPMTInfo, bool) {
	if !validCurrentSingleSection(section, PSITableIDPMT) || len(section) < 16 {
		return seekPMTInfo{}, false
	}
	end := len(section) - 4
	info := seekPMTInfo{program: binary.BigEndian.Uint16(section[3:5])}

	offset := 10
	programInfoLength := int(binary.BigEndian.Uint16(section[10:12]) & 0x0fff)
	offset += 2 + programInfoLength
	if offset > end {
		return seekPMTInfo{}, false
	}
	for offset+5 <= end {
		streamType := StreamType(section[offset])
		pid := uint16(section[offset+1]&0x1f)<<8 | uint16(section[offset+2])
		esInfoLength := int(binary.BigEndian.Uint16(section[offset+3:offset+5]) & 0x0fff)
		offset += 5
		if offset+esInfoLength > end {
			return seekPMTInfo{}, false
		}
		info.es = append(info.es, seekESDecl{pid: pid, streamType: streamType})
		offset += esInfoLength
	}
	return info, true
}

// validCurrentSingleSection checks a PSI section header, its table id, its CRC and that it is a
// current single-section table.
func validCurrentSingleSection(section []byte, tableID PSITableID) bool {
	if len(section) < 12 || PSITableID(section[0]) != tableID {
		return false
	}
	if section[1]&0x80 == 0 { // section_syntax_indicator
		return false
	}
	if int(binary.BigEndian.Uint16(section[1:3])&0x0fff) != len(section)-3 {
		return false
	}
	if section[5]&0x01 == 0 { // current_next_indicator
		return false
	}
	if section[6] != 0 || section[7] != 0 { // single section
		return false
	}
	return computeCRC32(section[:len(section)-4]) == binary.BigEndian.Uint32(section[len(section)-4:])
}

// canonicalPMT returns the PMT content that defines a topology: PCR PID, program descriptors and
// ordered elementary stream declarations, with the version and CRC removed.
func canonicalPMT(section []byte) []byte {
	content := append([]byte(nil), section[3:len(section)-4]...)
	// content[2] is the version/current byte.
	content[2] &= 0x01 // keep current_next_indicator, drop version number
	return content
}
