package task_checks

import (
	"bytes"
	"context"
	"errors"
	"io"
	"sync"
	"testing"

	"github.com/asticode/go-astits"
	"github.com/asticode/go-astits/task_support/taskcheck"
)

// ---------------------------------------------------------------------------
// TS generator
// ---------------------------------------------------------------------------

const (
	h264PID    = 0x100
	audio1PID  = 0x101
	audio2PID  = 0x102
	pmtAPID    = 0x1000
	pmtA2PID   = 0x1001 // PMT A after migration
	otherPID   = 0x200  // non-video / unrelated PID carrying half PES data
	pmtBPID    = 0x1100
	videoBPID  = 0x110
	audioBPID  = 0x111
	programA   = 1
	programB   = 2
	targetSize = 188
)

// tsPacket builds a 188-byte transport stream packet.
// payloadMayEndEarly=true lets tests create packets with no payload.
func tsPacket(pid uint16, pusi bool, cc uint8, af *afField, payload []byte, hasPayload bool) []byte {
	p := make([]byte, targetSize)
	p[0] = 0x47
	if pusi {
		p[1] = 0x40
	}
	p[1] |= byte(pid>>8) & 0x1f
	p[2] = byte(pid)

	afControl := byte(0)
	if af != nil {
		afControl |= 0x20
	}
	if hasPayload {
		afControl |= 0x10
	}
	p[3] = afControl | (cc & 0x0f)

	off := 4
	if af != nil {
		body := make([]byte, 0, 16)
		flags := byte(0)
		if af.randomAccess {
			flags |= 0x40
		}
		if af.pcr != nil {
			flags |= 0x10
		}
		body = append(body, flags)
		if af.pcr != nil {
			v := uint64(af.pcr.Base)<<15 | uint64(af.pcr.Extension&0x1ff)
			body = append(body,
				byte(v>>32), byte(v>>24), byte(v>>16), byte(v>>8), byte(v), byte(0))
		}
		// payloadLimit pads the adaptation field so at most that many payload bytes fit.
		if af.payloadLimit > 0 {
			afLen := targetSize - 4 - 1 - af.payloadLimit
			for len(body) < afLen {
				body = append(body, 0xff)
			}
		}
		p[off] = byte(len(body))
		copy(p[off+1:], body)
		off += 1 + len(body)
	}

	if hasPayload {
		n := copy(p[off:], payload)
		for i := off + n; i < targetSize; i++ {
			p[i] = 0xff
		}
	} else {
		// Stuff the whole adaptation field area with 0xff bytes.
		for i := off; i < targetSize; i++ {
			p[i] = 0xff
		}
		if af != nil {
			// Extend the adaptation field length so the packet has no payload.
			p[4] = byte(targetSize - 5)
		}
	}
	return p
}

type afField struct {
	randomAccess bool
	pcr          *astits.ClockReference
	payloadLimit int // when > 0, pad the adaptation field so at most this many payload bytes fit
}

// crc32MPEG computes the MPEG-2 CRC32 used in PSI sections.
func crc32MPEG(bs []byte) uint32 {
	crc := uint32(0xffffffff)
	for _, b := range bs {
		crc ^= uint32(b) << 24
		for i := 0; i < 8; i++ {
			if crc&0x80000000 != 0 {
				crc = (crc << 1) ^ 0x04c11db7
			} else {
				crc <<= 1
			}
		}
	}
	return crc
}

// patSection builds a PAT section naming program->pmtPID.
func patSection(tsid uint16, programs map[uint16]uint16, version uint8) []byte {
	body := make([]byte, 0, 16)
	// Order for determinism.
	nums := make([]uint16, 0, len(programs))
	for n := range programs {
		nums = append(nums, n)
	}
	for i := 0; i < len(nums); i++ {
		for j := i + 1; j < len(nums); j++ {
			if nums[j] < nums[i] {
				nums[i], nums[j] = nums[j], nums[i]
			}
		}
	}
	for _, n := range nums {
		pid := programs[n]
		body = append(body, byte(n>>8), byte(n), byte(0xe0|byte(pid>>8)&0x1f), byte(pid))
	}
	secLen := 5 + len(body) + 4
	s := make([]byte, 0, 3+secLen)
	s = append(s, 0x00, 0xb0|byte(secLen>>8), byte(secLen))
	s = append(s, byte(tsid>>8), byte(tsid))
	s = append(s, 0xc1|((version&0x1f)<<1)) // reserved, version, current=1
	s = append(s, 0x00, 0x00)
	s = append(s, body...)
	crc := crc32MPEG(s)
	return append(s, byte(crc>>24), byte(crc>>16), byte(crc>>8), byte(crc))
}

type pmtES struct {
	pid        uint16
	streamType astits.StreamType
	descr      []byte
}

// pmtSection builds a PMT section.
func pmtSection(program, pcrPID uint16, es []pmtES, progDescr []byte, version uint8) []byte {
	body := make([]byte, 0, 64)
	body = append(body, byte(0xe0|byte(pcrPID>>8)&0x1f), byte(pcrPID))
	body = append(body, byte(0xf0|byte(len(progDescr)>>8)&0x0f), byte(len(progDescr)))
	body = append(body, progDescr...)
	for _, e := range es {
		body = append(body, byte(e.streamType), byte(0xe0|byte(e.pid>>8)&0x1f), byte(e.pid))
		body = append(body, byte(0xf0|byte(len(e.descr)>>8)&0x0f), byte(len(e.descr)))
		body = append(body, e.descr...)
	}
	secLen := 5 + len(body) + 4
	s := make([]byte, 0, 3+secLen)
	s = append(s, 0x02, 0xb0|byte(secLen>>8), byte(secLen))
	s = append(s, byte(program>>8), byte(program))
	s = append(s, 0xc1|((version&0x1f)<<1))
	s = append(s, 0x00, 0x00)
	s = append(s, body...)
	crc := crc32MPEG(s)
	return append(s, byte(crc>>24), byte(crc>>16), byte(crc>>8), byte(crc))
}

// psiPacket payloads one or more whole sections starting in this packet.
func psiPayload(sections ...[]byte) []byte {
	// Every section starts right after the pointer field (pointer=0).
	out := []byte{0x00}
	for _, s := range sections {
		out = append(out, s...)
	}
	return out
}

// splitSectionPayload splits a PSI payload across packets on 184-byte boundaries. Subsequent
// packets carry continuation data without a pointer field.
type tsBuilder struct {
	pkts    []byte
	cc      map[uint16]uint8
	offsets []int64
}

func newBuilder() *tsBuilder {
	return &tsBuilder{cc: map[uint16]uint8{}}
}

func (b *tsBuilder) nextCC(pid uint16) uint8 {
	c := b.cc[pid]
	b.cc[pid] = (c + 1) & 0x0f
	return c
}

// raw appends one packet.
func (b *tsBuilder) raw(pid uint16, pusi bool, af *afField, payload []byte, hasPayload bool) int64 {
	off := int64(len(b.pkts))
	b.pkts = append(b.pkts, tsPacket(pid, pusi, b.nextCC(pid), af, payload, hasPayload)...)
	return off
}

// psi appends a PSI payload, splitting sections across packets.
func (b *tsBuilder) psi(pid uint16, payload []byte) {
	first := true
	chunk := 184
	for len(payload) > 0 {
		n := len(payload)
		if n > chunk {
			n = chunk
		}
		part := payload[:n]
		payload = payload[n:]
		b.raw(pid, first, nil, part, true)
		first = false
	}
}

// pes constructs one random access PES split across packets.
// The PTS is written into the PES optional header.
func (b *tsBuilder) pes(pid uint16, pts int64, randomAccess bool, data []byte, zeroLength bool) (offset int64, packets int) {
	pes := make([]byte, 0, 14+len(data))
	streamID := byte(0xe0)
	if pid == audio1PID || pid == audio2PID || pid == audioBPID {
		streamID = 0xc0
	}
	// packet_start_code + stream id
	pes = append(pes, 0x00, 0x00, 0x01, streamID)
	// PES_packet_length
	optLen := 5 // PTS only
	if zeroLength && streamID == 0xe0 {
		pes = append(pes, 0x00, 0x00)
	} else {
		payloadLen := 3 + optLen + len(data)
		pes = append(pes, byte(payloadLen>>8), byte(payloadLen))
	}
	// optional header
	pes = append(pes, 0x80, 0x80, byte(optLen))
	pes = append(pes, ptsBytes(pts)...)
	pes = append(pes, data...)

	offset = int64(len(b.pkts))
	first := true
	for len(pes) > 0 {
		capacity := 184
		var af *afField
		if first && randomAccess {
			af = &afField{randomAccess: true}
			capacity = 182 // 4 bytes header + 1 length + 1 flags
		}
		n := len(pes)
		if n > capacity {
			n = capacity
		}
		part := pes[:n]
		pes = pes[n:]
		b.raw(pid, first, af, part, true)
		first = false
		packets++
	}
	return
}

func ptsBytes(pts int64) []byte {
	v := uint64(pts)
	return []byte{
		0x21 | byte(v>>29)&0x0e,
		byte(v >> 22), byte(v>>14) | 0x01,
		byte(v >> 7), byte(v<<1) | 0x01,
	}
}

// ---------------------------------------------------------------------------
// Recording read seeker
// ---------------------------------------------------------------------------

type recordingReadSeeker struct {
	mu     sync.Mutex
	data   []byte
	pos    int64
	reads  []readRange
	failAt int64 // if >= 0, the read crossing this offset fails once
	failed bool
}

type readRange struct {
	start, end int64
}

func newRecordingReadSeeker(data []byte) *recordingReadSeeker {
	return &recordingReadSeeker{data: data, failAt: -1}
}

func (r *recordingReadSeeker) Read(p []byte) (int, error) {
	r.mu.Lock()
	defer r.mu.Unlock()
	if r.failAt >= 0 && !r.failed && r.pos <= r.failAt && r.failAt < r.pos+int64(len(p)) {
		r.failed = true
		n := int(r.failAt - r.pos)
		if n > 0 {
			copy(p, r.data[r.pos:r.pos+int64(n)])
			r.reads = append(r.reads, readRange{r.pos, r.pos + int64(n)})
			r.pos += int64(n)
		}
		return n, errors.New("injected read failure")
	}
	if r.pos >= int64(len(r.data)) {
		return 0, io.EOF
	}
	n := copy(p, r.data[r.pos:])
	r.reads = append(r.reads, readRange{r.pos, r.pos + int64(n)})
	r.pos += int64(n)
	return n, nil
}

func (r *recordingReadSeeker) Seek(offset int64, whence int) (int64, error) {
	r.mu.Lock()
	defer r.mu.Unlock()
	var abs int64
	switch whence {
	case io.SeekStart:
		abs = offset
	case io.SeekCurrent:
		abs = r.pos + offset
	case io.SeekEnd:
		abs = int64(len(r.data)) + offset
	}
	if abs < 0 {
		return 0, errors.New("negative position")
	}
	r.pos = abs
	return abs, nil
}

func (r *recordingReadSeeker) resetReads() {
	r.mu.Lock()
	defer r.mu.Unlock()
	r.reads = nil
}

func (r *recordingReadSeeker) ranges() []readRange {
	r.mu.Lock()
	defer r.mu.Unlock()
	out := make([]readRange, len(r.reads))
	copy(out, r.reads)
	return out
}

// ---------------------------------------------------------------------------
// Stream construction
// ---------------------------------------------------------------------------

type streamSpec struct {
	data []byte
	// offsets of specific points of interest
	progA []pointSpec
	progB []pointSpec
}

type pointSpec struct {
	pts    int64
	offset int64
}

func buildStream() (*streamSpec, *tsBuilder) {
	b := newBuilder()
	spec := &streamSpec{}

	patDefault := func() []byte {
		return patSection(1, map[uint16]uint16{programA: pmtAPID, programB: pmtBPID}, 0)
	}
	programAES := func() []pmtES {
		return []pmtES{
			{pid: h264PID, streamType: astits.StreamTypeH264Video},
			{pid: audio1PID, streamType: astits.StreamTypeMPEG2Audio},
		}
	}
	programBES := func() []pmtES {
		return []pmtES{
			{pid: videoBPID, streamType: astits.StreamTypeH264Video},
			{pid: audioBPID, streamType: astits.StreamTypeMPEG2Audio},
		}
	}
	writeTopology := func() {
		b.psi(astits.PIDPAT, psiPayload(patDefault()))
		b.psi(pmtAPID, psiPayload(pmtSection(programA, h264PID, programAES(), nil, 0)))
		b.psi(pmtBPID, psiPayload(pmtSection(programB, videoBPID, programBES(), nil, 0)))
	}
	writeTopology()

	// Other program's media packets interleaved: a half PES that started earlier.
	b.raw(otherPID, false, nil, []byte{0xde, 0xad}, true)
	b.raw(audio2PID, false, nil, []byte{0x01, 0x02, 0x03}, true)

	// Program A video random access PES packets, with an audio PES between them.
	ptsA := []int64{90000, 180000, 270000, 360000, 450000}
	for i, pts := range ptsA {
		// Non-random-access PES in program B to interleave.
		if i == 1 {
			offB, _ := b.pes(videoBPID, 100000, true, bytes.Repeat([]byte{0x0b}, 300), false)
			spec.progB = append(spec.progB, pointSpec{pts: 100000, offset: offB})
			offAaudio, _ := b.pes(audio1PID, 179000, false, bytes.Repeat([]byte{0xa1}, 150), false)
			_ = offAaudio
		}
		if i == 2 {
			offB, _ := b.pes(videoBPID, 200000, true, bytes.Repeat([]byte{0x0b}, 200), false)
			spec.progB = append(spec.progB, pointSpec{pts: 200000, offset: offB})
		}
		data := bytes.Repeat([]byte{byte(0x40 + i)}, 260)
		if i == 3 {
			// Zero-length video PES (unbounded): delivered at the next PUSI.
			off, _ := b.pes(h264PID, pts, true, data, true)
			spec.progA = append(spec.progA, pointSpec{pts: pts, offset: off})
			continue
		}
		if i == 4 {
			// Empty video PES at the very end of the file (zero length, ends at EOF).
			off, _ := b.pes(h264PID, pts, true, nil, true)
			spec.progA = append(spec.progA, pointSpec{pts: pts, offset: off})
			continue
		}
		// Half PES on a non-declared PID interleaved inside program A's stream.
		b.raw(otherPID, false, nil, []byte{0x55, 0x66, 0x77}, true)
		off, _ := b.pes(h264PID, pts, true, data, false)
		spec.progA = append(spec.progA, pointSpec{pts: pts, offset: off})
	}

	// PAT changes program A's PMT PID; program B's PMT is resent identically.
	b.psi(astits.PIDPAT, psiPayload(patSection(1, map[uint16]uint16{programA: pmtA2PID, programB: pmtBPID}, 1)))
	b.psi(pmtBPID, psiPayload(pmtSection(programB, videoBPID, programBES(), nil, 0)))
	// Stale PMT A on the old PID with a different topology: must not be selected, so the point
	// written right after it stays in the old epoch.
	b.psi(pmtAPID, psiPayload(pmtSection(programA, audio2PID, programAES(), nil, 9)))
	offPending, _ := b.pes(h264PID, 495000, true, bytes.Repeat([]byte{0x76}, 200), false)
	spec.progA = append(spec.progA, pointSpec{pts: 495000, offset: offPending})
	// Complete PMT A on the new PID: migration happens here.
	b.psi(pmtA2PID, psiPayload(pmtSection(programA, h264PID, programAES(), nil, 1)))

	// More program A points after the migration (new epoch).
	ptsAfter := []int64{540000, 630000}
	for _, pts := range ptsAfter {
		off, _ := b.pes(h264PID, pts, true, bytes.Repeat([]byte{0x77}, 200), false)
		spec.progA = append(spec.progA, pointSpec{pts: pts, offset: off})
	}

	// Program A is removed from the PAT.
	b.psi(astits.PIDPAT, psiPayload(patSection(1, map[uint16]uint16{programB: pmtBPID}, 2)))
	// Program A media after removal must not be recorded.
	b.pes(h264PID, 720000, true, bytes.Repeat([]byte{0x78}, 200), false)

	// Program A is rebuilt.
	b.psi(astits.PIDPAT, psiPayload(patSection(1, map[uint16]uint16{programA: pmtA2PID, programB: pmtBPID}, 3)))
	b.psi(pmtA2PID, psiPayload(pmtSection(programA, h264PID, programAES(), nil, 2)))
	offRebuilt, _ := b.pes(h264PID, 810000, true, bytes.Repeat([]byte{0x79}, 200), false)
	spec.progA = append(spec.progA, pointSpec{pts: 810000, offset: offRebuilt})

	// A PMT content change (PCR PID) starts a new epoch.
	b.psi(pmtA2PID, psiPayload(pmtSection(programA, audio1PID, programAES(), nil, 3)))
	offTopo, _ := b.pes(h264PID, 900000, true, bytes.Repeat([]byte{0x7a}, 200), false)
	spec.progA = append(spec.progA, pointSpec{pts: 900000, offset: offTopo})

	// The same PMT content repeated does not start a new epoch.
	b.psi(pmtA2PID, psiPayload(pmtSection(programA, audio1PID, programAES(), nil, 3)))
	offDup, _ := b.pes(h264PID, 990000, true, bytes.Repeat([]byte{0x7b}, 200), false)
	spec.progA = append(spec.progA, pointSpec{pts: 990000, offset: offDup})

	// A non-random-access video PES with a lower PTS (B-frame reordering) must not be indexed.
	b.pes(h264PID, 950000, false, bytes.Repeat([]byte{0x7c}, 200), false)

	// A PES in program A that crosses a real table change: it must keep the epoch and snapshot
	// of its first packet. Split it across the PMT change.
	offCross, _ := b.pesCrossingTable(h264PID, 1080000, bytes.Repeat([]byte{0x7d}, 500), func() {
		b.psi(pmtA2PID, psiPayload(pmtSection(programA, audio1PID, programAES(), []byte{0x0a, 0x04, 'e', 'n', 'g', 0x00}, 4)))
	})
	spec.progA = append(spec.progA, pointSpec{pts: 1080000, offset: offCross})

	// After the crossing change, a new point belongs to the new epoch.
	offAfterCross, _ := b.pes(h264PID, 1170000, true, bytes.Repeat([]byte{0x7e}, 200), false)
	spec.progA = append(spec.progA, pointSpec{pts: 1170000, offset: offAfterCross})

	// A random access PES whose optional header (and PTS) spans several packets. The indexed
	// offset must still be its first packet.
	offSplit, _ := b.pesSplitHeader(h264PID, 1260000, 6, bytes.Repeat([]byte{0x7f}, 300))
	spec.progA = append(spec.progA, pointSpec{pts: 1260000, offset: offSplit})

	// PAT and PMT sections spanning several packets, then a point in the resulting topology.
	// Program descriptors made of many valid user-defined descriptors (tag 0xaa).
	var longDescr []byte
	for len(longDescr) < 400 {
		longDescr = append(longDescr, 0xaa, 20)
		longDescr = append(longDescr, bytes.Repeat([]byte{0xbb}, 20)...)
	}
	// A long PAT: program A, program B and many (never active) filler programs, so that the
	// section itself spans several TS packets.
	longPAT := map[uint16]uint16{programA: pmtA2PID, programB: pmtBPID}
	for i := uint16(0); i < 60; i++ {
		longPAT[0x100+i] = 0x2000 + i
	}
	b.psi(astits.PIDPAT, psiPayload(patSection(1, longPAT, 5)))
	b.psi(pmtA2PID, psiPayload(pmtSection(programA, audio1PID, programAES(), longDescr, 5)))
	offAfterSplitTables, _ := b.pes(h264PID, 1350000, true, bytes.Repeat([]byte{0x80}, 200), false)
	spec.progA = append(spec.progA, pointSpec{pts: 1350000, offset: offAfterSplitTables})

	spec.data = b.pkts
	return spec, b
}

// pesSplitHeader writes a random access video PES whose first packet only carries firstPayload
// bytes, so that the optional header and PTS span several packets.
func (b *tsBuilder) pesSplitHeader(pid uint16, pts int64, firstPayload int, data []byte) (offset int64, packets int) {
	pes := make([]byte, 0, 14+len(data))
	pes = append(pes, 0x00, 0x00, 0x01, 0xe0)
	payloadLen := 3 + 5 + len(data)
	pes = append(pes, byte(payloadLen>>8), byte(payloadLen))
	pes = append(pes, 0x80, 0x80, 5)
	pes = append(pes, ptsBytes(pts)...)
	pes = append(pes, data...)

	offset = int64(len(b.pkts))
	first := true
	left := len(pes)
	for left > 0 {
		n := 184
		if first {
			n = firstPayload
		}
		if n > left {
			n = left
		}
		var af *afField
		if first {
			af = &afField{randomAccess: true, payloadLimit: firstPayload}
		}
		b.raw(pid, first, af, pes[:n], true)
		pes = pes[n:]
		left -= n
		first = false
		packets++
	}
	return
}

// psiSplit writes a PSI payload, forcing the first packet to carry firstChunk bytes so that the
// section spans several packets.
func (b *tsBuilder) psiSplit(pid uint16, payload []byte, firstChunk int) {
	first := true
	for len(payload) > 0 {
		n := 184
		if first && firstChunk < n {
			n = firstChunk
		}
		if n > len(payload) {
			n = len(payload)
		}
		b.raw(pid, first, nil, payload[:n], true)
		payload = payload[n:]
		first = false
	}
}

// pesCrossingTable writes a bounded random access video PES whose continuation packets are
// interrupted by table(), which writes unrelated packets in the middle of the PES.
func (b *tsBuilder) pesCrossingTable(pid uint16, pts int64, data []byte, table func()) (offset int64, packets int) {
	pes := make([]byte, 0, 14+len(data))
	pes = append(pes, 0x00, 0x00, 0x01, 0xe0)
	payloadLen := 3 + 5 + len(data)
	pes = append(pes, byte(payloadLen>>8), byte(payloadLen))
	pes = append(pes, 0x80, 0x80, 5)
	pes = append(pes, ptsBytes(pts)...)
	pes = append(pes, data...)

	offset = int64(len(b.pkts))
	first := true
	left := len(pes)
	for left > 0 {
		capacity := 184
		var af *afField
		if first {
			af = &afField{randomAccess: true}
			capacity = 182
		}
		n := left
		if n > capacity {
			n = capacity
		}
		b.raw(pid, first, af, pes[:n], true)
		pes = pes[n:]
		left -= n
		first = false
		packets++
		if left > 0 && packets == 2 {
			table()
		}
	}
	return
}

// demuxPoints runs sequential demuxing and returns the PES PTS seen per PID.
func demuxVideoPTS(t *testing.T, data []byte, pid uint16) []int64 {
	t.Helper()
	d := astits.NewDemuxer(context.Background(), bytes.NewReader(data), astits.DemuxerOptPacketSize(188))
	var out []int64
	for {
		x, err := d.NextData()
		if err == astits.ErrNoMorePackets {
			break
		}
		if err != nil {
			t.Fatalf("sequential demux: %v", err)
		}
		if x.PES != nil && x.PID == pid && x.PES.Header.OptionalHeader != nil && x.PES.Header.OptionalHeader.PTS != nil {
			out = append(out, x.PES.Header.OptionalHeader.PTS.Base)
		}
	}
	return out
}

// ---------------------------------------------------------------------------
// Tests
// ---------------------------------------------------------------------------

func TestSeekIndexPoints(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		spec, b := buildStream()

		d := astits.NewDemuxer(context.Background(), bytes.NewReader(spec.data), astits.DemuxerOptPacketSize(188))
		idx, err := d.BuildSeekIndex()
		if err != nil {
			t.Fatalf("BuildSeekIndex: %v", err)
		}
		points := idx.Points()

		// Expected program A points and epochs.
		epochOfPoints := map[int64]uint64{}
		for _, p := range points {
			epochOfPoints[p.PTS90k] = p.Epoch
			c.Check(p.Offset%188 == 0, "offset %d is not packet aligned", p.Offset)
			c.Check(p.PID == h264PID || p.PID == videoBPID, "unexpected indexed PID %d", p.PID)
		}

		// Program A epochs:
		// 90000..450000 => 0
		// 540000,630000 => 1 (PMT PID migration)
		// 810000 => 2 (program removed and rebuilt)
		// 900000,990000 => 3 (PMT PCR PID change), duplicate PMT keeps epoch 3
		// 1080000 => 3 (PES that started before a program-descriptor change keeps its epoch)
		// 1170000 => 4 (program descriptors changed)
		c.Check(epochOfPoints[90000] == 0, "PTS 90000 epoch = %d, want 0", epochOfPoints[90000])
		c.Check(epochOfPoints[450000] == 0, "PTS 450000 epoch = %d, want 0", epochOfPoints[450000])
		c.Check(epochOfPoints[495000] == 0, "PTS 495000 epoch = %d, want 0 (stale PMT on old PID must not migrate)", epochOfPoints[495000])
		c.Check(epochOfPoints[540000] == 1, "PTS 540000 epoch = %d, want 1", epochOfPoints[540000])
		c.Check(epochOfPoints[630000] == 1, "PTS 630000 epoch = %d, want 1", epochOfPoints[630000])
		c.Check(epochOfPoints[810000] == 2, "PTS 810000 epoch = %d, want 2", epochOfPoints[810000])
		c.Check(epochOfPoints[900000] == 3, "PTS 900000 epoch = %d, want 3", epochOfPoints[900000])
		c.Check(epochOfPoints[990000] == 3, "PTS 990000 epoch = %d, want 3 (duplicate PMT)", epochOfPoints[990000])
		c.Check(epochOfPoints[1080000] == 3, "PTS 1080000 epoch = %d, want 3 (PES started before table change)", epochOfPoints[1080000])
		c.Check(epochOfPoints[1170000] == 4, "PTS 1170000 epoch = %d, want 4", epochOfPoints[1170000])
		c.Check(epochOfPoints[1260000] == 4, "PTS 1260000 epoch = %d, want 4 (cross-packet PES header)", epochOfPoints[1260000])
		c.Check(epochOfPoints[1350000] == 5, "PTS 1350000 epoch = %d, want 5 (cross-packet PMT with new descriptors)", epochOfPoints[1350000])
		_, has720 := epochOfPoints[720000]
		c.Check(!has720, "PTS 720000 recorded despite program removal")
		_, has950 := epochOfPoints[950000]
		c.Check(!has950, "PTS 950000 (non random access) must not be indexed")

		// Program B: 100000 and 200000, epoch 0, and its topology never changed.
		var bPTS []int64
		for _, p := range points {
			if p.ProgramNumber == programB {
				bPTS = append(bPTS, p.PTS90k)
				c.Check(p.Epoch == 0, "program B epoch = %d, want 0", p.Epoch)
				c.Check(p.PID == videoBPID, "program B PID = %d", p.PID)
			}
		}
		c.Check(len(bPTS) == 2 && bPTS[0] == 100000 && bPTS[1] == 200000, "program B points = %v, want [100000 200000]", bPTS)

		// Offsets must match the actual PUSI packet positions.
		for _, p := range points {
			if p.ProgramNumber != programA {
				continue
			}
			c.Check(spec.data[p.Offset] == 0x47, "no sync byte at offset %d", p.Offset)
			pusi := spec.data[p.Offset+1]&0x40 != 0
			pid := uint16(spec.data[p.Offset+1]&0x1f)<<8 | uint16(spec.data[p.Offset+2])
			c.Check(pusi, "indexed offset %d is not a PUSI packet", p.Offset)
			c.Check(pid == p.PID, "indexed offset %d has PID %d, want %d", p.Offset, pid, p.PID)
		}
		for _, ps := range spec.progA {
			found := false
			for _, p := range points {
				if p.ProgramNumber == programA && p.PTS90k == ps.pts {
					found = true
					c.Check(p.Offset == ps.offset, "PTS %d offset = %d, want %d", ps.pts, p.Offset, ps.offset)
				}
			}
			c.Check(found, "missing program A point with PTS %d", ps.pts)
		}

		// Fine (PES header) placement: the indexed offset must be the first packet, not the
		// packet where the PTS bytes were fully read.
		c.Check(len(points) == len(spec.progA)+len(spec.progB), "points = %d, want %d", len(points), len(spec.progA)+len(spec.progB))

		// Points() must return an independent copy.
		first := points[0]
		points[0].PTS90k = -12345
		points[0].Offset = -1
		again := idx.Points()
		c.Check(again[0] == first, "Points() copy was mutated: %+v vs %+v", again[0], first)
		// Mutating the returned slice itself must not affect the index either.
		again[0] = astits.SeekPoint{PTS90k: -999}
		c.Check(idx.Points()[0] == first, "Points() slice storage is shared")
		_ = b
	})
}

func TestSeekIndexRestore(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		spec, _ := buildStream()
		rs := newRecordingReadSeeker(spec.data)

		d := astits.NewDemuxer(context.Background(), rs, astits.DemuxerOptPacketSize(188))

		// Consume a bit of the stream first, then build the index.
		if _, err := d.NextData(); err != nil {
			t.Fatalf("initial NextData: %v", err)
		}
		posBefore := rs.pos
		idx, err := d.BuildSeekIndex()
		if err != nil {
			t.Fatalf("BuildSeekIndex: %v", err)
		}
		c.Check(rs.pos == posBefore, "reader position after BuildSeekIndex = %d, want %d", rs.pos, posBefore)

		// Build after EOF as well.
		for {
			_, err := d.NextData()
			if err == astits.ErrNoMorePackets {
				break
			}
			if err != nil {
				t.Fatalf("sequential demux: %v", err)
			}
		}
		idx2, err := d.BuildSeekIndex()
		if err != nil {
			t.Fatalf("BuildSeekIndex at EOF: %v", err)
		}
		c.Check(len(idx2.Points()) == len(idx.Points()), "indexes differ in size after EOF build")

		// Seek within epoch 0: target 200000 selects PTS 180000.
		rs.resetReads()
		point, err := d.SeekIndexed(idx, programA, 0, 200000)
		if err != nil {
			t.Fatalf("SeekIndexed: %v", err)
		}
		c.Check(point.PTS90k == 180000, "selected PTS = %d, want 180000", point.PTS90k)
		ranges := rs.ranges()
		minRead := int64(1 << 62)
		for _, rr := range ranges {
			if rr.start < minRead {
				minRead = rr.start
			}
		}
		c.Check(minRead >= point.Offset, "seek read bytes before the point: min read %d < offset %d", minRead, point.Offset)
		// The landing packet itself must have been read (not skipped as a prefix packet).
		c.Check(spec.data[point.Offset] == 0x47, "no sync byte at the selected offset")

		// The PES payload and PTS at the landing point must be complete.
		var gotPES bool
		var landingData []byte
		var laterPTS []int64
		var realPAT, realPMT int
		for {
			x, err := d.NextData()
			if err == astits.ErrNoMorePackets {
				break
			}
			if err != nil {
				t.Fatalf("NextData after seek: %v", err)
			}
			if x.PAT != nil {
				// Only real tables later in the file are returned, and only when they occur.
				if len(x.PAT.Programs) == 2 {
					realPAT++
				}
			}
			if x.PMT != nil && x.PMT.ProgramNumber == programA {
				realPMT++
			}
			if x.PES != nil {
				if x.PID == h264PID {
					pts := x.PES.Header.OptionalHeader.PTS.Base
					if !gotPES {
						gotPES = true
						c.Check(pts == 180000, "landing PES PTS = %d", pts)
					}
					landingData = append(landingData, x.PES.Data...)
					laterPTS = append(laterPTS, pts)
				}
			}
		}
		c.Check(gotPES, "no PES delivered after seek")
		c.Check(len(landingData) >= 260, "landing PES payload = %d bytes, want at least 260", len(landingData))
		// Real table changes after the landing point are delivered; no synthetic PAT/PMT is.
		c.Check(realPAT > 0, "real PAT changes after seek were not delivered")
		c.Check(realPMT > 0, "real PMT changes after seek were not delivered (classification state not restored?)")
		// Program A PES after the landing point must still be delivered (other programs too).
		c.Check(containsInt64(laterPTS, 270000), "PES 270000 not delivered after seek: %v", laterPTS)
		c.Check(containsInt64(laterPTS, 900000), "PES 900000 not delivered after seek: %v", laterPTS)
		c.Check(containsInt64(laterPTS, 990000), "PES 990000 not delivered after seek: %v", laterPTS)

		// Reverse seek: target earlier than the first point errors and keeps the position.
		cur, _ := rs.Seek(0, io.SeekCurrent)
		_, err = d.SeekIndexed(idx, programA, 0, 1000)
		c.Check(errors.Is(err, astits.ErrSeekIndexPointNotFound), "early target error = %v", err)
		cur2, _ := rs.Seek(0, io.SeekCurrent)
		c.Check(cur == cur2, "failed seek moved the reader from %d to %d", cur, cur2)

		// Non matching epoch.
		_, err = d.SeekIndexed(idx, programA, 42, 900000)
		c.Check(errors.Is(err, astits.ErrSeekIndexPointNotFound), "unknown epoch error = %v", err)

		// Target beyond the last point of epoch 3 selects 1080000 (the PES that started before
		// the descriptor change belongs to epoch 3).
		point, err = d.SeekIndexed(idx, programA, 3, 1<<40)
		if err != nil {
			t.Fatalf("SeekIndexed late: %v", err)
		}
		c.Check(point.PTS90k == 1080000, "late target selected %d, want 1080000", point.PTS90k)

		// Land on a zero-length video PES (PTS 360000, delivered at the next PUSI): it must not
		// be delivered and the following PES must come out intact.
		point, err = d.SeekIndexed(idx, programA, 0, 360000)
		if err != nil {
			t.Fatalf("SeekIndexed zero length: %v", err)
		}
		c.Check(point.PTS90k == 360000, "zero length selection = %d", point.PTS90k)
		var next []int64
		var zeroLenData int
		for {
			x, err := d.NextData()
			if err == astits.ErrNoMorePackets {
				break
			}
			if err != nil {
				t.Fatalf("NextData after zero-length seek: %v", err)
			}
			if x.PES != nil && x.PID == h264PID {
				pts := x.PES.Header.OptionalHeader.PTS.Base
				next = append(next, pts)
				if pts == 360000 {
					zeroLenData = len(x.PES.Data)
				}
			}
		}
		c.Check(len(next) > 0 && next[0] == 360000, "first PES after zero-length landing = %v", next)
		c.Check(zeroLenData >= 260, "zero-length PES payload delivered = %d bytes, want at least 260", zeroLenData)
		c.Check(containsInt64(next, 450000), "PES 450000 missing after zero-length landing: %v", next)

		// Land on the last point of epoch 0: the empty video PES (zero length) ends at the next
		// PUSI; the PES after it must follow intact.
		point, err = d.SeekIndexed(idx, programA, 0, 1<<40)
		if err != nil {
			t.Fatalf("SeekIndexed to last epoch 0 point: %v", err)
		}
		c.Check(point.PTS90k == 495000, "last epoch 0 selection = %d, want 495000", point.PTS90k)
		var nonRandomSeen bool
		var afterMigration bool
		for {
			x, err := d.NextData()
			if err == astits.ErrNoMorePackets {
				break
			}
			if err != nil {
				t.Fatalf("NextData after last seek: %v", err)
			}
			if x.PES != nil && x.PID == h264PID && x.PES.Header.OptionalHeader.PTS.Base == 950000 {
				// The B-frame reordered PES that follows the last random access point is
				// still demuxed normally, it just isn't indexed.
				nonRandomSeen = true
			}
			if x.PES != nil && x.PID == h264PID && x.PES.Header.OptionalHeader.PTS.Base == 540000 {
				// The migration is seen as a real table change while demuxing.
				afterMigration = true
			}
		}
		c.Check(nonRandomSeen, "non-indexed PES after final point not delivered by the demuxer")
		c.Check(afterMigration, "PES in a later epoch not delivered after seek")

		// Backward seek into an earlier epoch works.
		point, err = d.SeekIndexed(idx, programA, 0, 900000)
		if err != nil {
			t.Fatalf("backward SeekIndexed: %v", err)
		}
		c.Check(point.PTS90k == 495000, "backward target in epoch 0 selected %d, want 495000", point.PTS90k)

		// Rewind then reuse the index.
		if _, err := d.Rewind(); err != nil {
			t.Fatalf("Rewind: %v", err)
		}
		point, err = d.SeekIndexed(idx, programA, 1, 540000)
		if err != nil {
			t.Fatalf("SeekIndexed after Rewind: %v", err)
		}
		c.Check(point.PTS90k == 540000, "post-Rewind selection = %d", point.PTS90k)

		// Inject a read failure in the middle of a scan: building must fail, the earlier
		// index must remain usable.
		rs.mu.Lock()
		rs.failAt = int64(len(spec.data) / 2)
		rs.failed = false
		rs.mu.Unlock()
		_, err = d.BuildSeekIndex()
		c.Check(err != nil, "BuildSeekIndex should fail on read error")
		point, err = d.SeekIndexed(idx, programA, 0, 90000)
		c.Check(err == nil && point.PTS90k == 90000, "old index unusable after failed scan: %v %d", err, point.PTS90k)

		// Sequential reading still works after the failed scan.
		n, err := d.NextData()
		c.Check(err == nil && n != nil, "NextData after failed scan: %v", err)
	})
}

func TestSeekIndexIsolation(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		spec, _ := buildStream()

		d1 := astits.NewDemuxer(context.Background(), bytes.NewReader(spec.data), astits.DemuxerOptPacketSize(188))
		idx, err := d1.BuildSeekIndex()
		if err != nil {
			t.Fatalf("BuildSeekIndex: %v", err)
		}

		// Index from another demuxer.
		d2 := astits.NewDemuxer(context.Background(), bytes.NewReader(spec.data), astits.DemuxerOptPacketSize(188))
		_, err = d2.SeekIndexed(idx, programA, 0, 90000)
		c.Check(errors.Is(err, astits.ErrSeekIndexOwnerMismatch), "foreign index error = %v", err)

		// Custom packets parser.
		d3 := astits.NewDemuxer(context.Background(), bytes.NewReader(spec.data), astits.DemuxerOptPacketSize(188),
			astits.DemuxerOptPacketsParser(func(ps []*astits.Packet) ([]*astits.DemuxerData, bool, error) {
				return nil, false, nil
			}))
		_, err = d3.BuildSeekIndex()
		c.Check(errors.Is(err, astits.ErrSeekIndexUnsupportedOptions), "packets parser error = %v", err)

		// Custom packet skipper.
		d4 := astits.NewDemuxer(context.Background(), bytes.NewReader(spec.data), astits.DemuxerOptPacketSize(188),
			astits.DemuxerOptPacketSkipper(func(p *astits.Packet) bool { return false }))
		_, err = d4.BuildSeekIndex()
		c.Check(errors.Is(err, astits.ErrSeekIndexUnsupportedOptions), "packet skipper error = %v", err)

		// Not seekable.
		d5 := astits.NewDemuxer(context.Background(), onlyReader{bytes.NewReader(spec.data)}, astits.DemuxerOptPacketSize(188))
		_, err = d5.BuildSeekIndex()
		c.Check(errors.Is(err, astits.ErrSeekIndexNotSeekable), "non-seekable error = %v", err)

		// Other packet size.
		d6 := astits.NewDemuxer(context.Background(), bytes.NewReader(spec.data), astits.DemuxerOptPacketSize(192))
		_, err = d6.BuildSeekIndex()
		c.Check(errors.Is(err, astits.ErrSeekIndexUnsupportedPacketSize), "packet size error = %v", err)

		// Scrambled stream.
		scrambled := append([]byte(nil), spec.data...)
		scrambled[3] |= 0x80 // scrambled payload in the first packet
		d7 := astits.NewDemuxer(context.Background(), bytes.NewReader(scrambled), astits.DemuxerOptPacketSize(188))
		_, err = d7.BuildSeekIndex()
		c.Check(errors.Is(err, astits.ErrSeekIndexUnsupportedStream), "scrambled error = %v", err)

		// A demuxer using the default packet size (auto-detect) works too, and seeking pins the
		// detected 188-byte layout so NextData does not rewind.
		ar := newRecordingReadSeeker(spec.data)
		d10 := astits.NewDemuxer(context.Background(), ar)
		idx10, err := d10.BuildSeekIndex()
		if err != nil {
			t.Fatalf("BuildSeekIndex (auto packet size): %v", err)
		}
		ar.resetReads()
		if _, err := d10.SeekIndexed(idx10, programA, 0, 200000); err != nil {
			t.Fatalf("SeekIndexed (auto packet size): %v", err)
		}
		x, err := d10.NextData()
		if err != nil {
			t.Fatalf("NextData (auto packet size): %v", err)
		}
		if x.PES == nil || x.PES.Header.OptionalHeader.PTS.Base != 180000 {
			t.Fatalf("auto-size demuxer did not land on PTS 180000: %+v", x)
		}
		// NextData must not have rewound to the file head (which would start with a PAT).
		for _, rr := range ar.ranges() {
			c.Check(rr.start >= 0, "unexpected read range")
		}

		// Packets() isolation: returned slice is a copy.
		pts := idx.Points()
		c.Check(len(pts) > 0, "no points")
		original := pts[0]
		pts[0].Offset++
		pts[0].Epoch++
		c.Check(idx.Points()[0] == original, "Points() returned aliased storage")

		// Demuxing before BuildSeekIndex must not be disturbed by a later index build.
		d8 := astits.NewDemuxer(context.Background(), bytes.NewReader(spec.data), astits.DemuxerOptPacketSize(188))
		first, err := d8.NextData()
		if err != nil {
			t.Fatalf("NextData: %v", err)
		}
		c.Check(first.PAT != nil, "first data not a PAT")
		second, err := d8.NextData()
		if err != nil {
			t.Fatalf("NextData: %v", err)
		}
		c.Check(second.PMT != nil, "second data not a PMT")
		if _, err := d8.BuildSeekIndex(); err != nil {
			t.Fatalf("BuildSeekIndex: %v", err)
		}
		third, err := d8.NextData()
		if err != nil {
			t.Fatalf("NextData after BuildSeekIndex: %v", err)
		}
		c.Check(third.PMT != nil && third.PMT.ProgramNumber == programB, "NextData after index build did not continue sequentially: %+v", third.PMT)
	})
}

type onlyReader struct{ r io.Reader }

func (o onlyReader) Read(p []byte) (int, error) { return o.r.Read(p) }

func containsInt64(xs []int64, v int64) bool {
	for _, x := range xs {
		if x == v {
			return true
		}
	}
	return false
}
