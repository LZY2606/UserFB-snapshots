package mp4

import (
	"bytes"
	"encoding/binary"
	"errors"
	"fmt"
	"io"
	"sort"
	"testing"

	"github.com/yapingcat/gomedia/task_support/taskcheck"
)

// This file exercises WithFragmentInterleave end to end. The box/tfra/trun
// parsers below are deliberately independent of the library box readers so
// that the on-disk layout is verified from the bytes themselves.

// ---------------------------------------------------------------------------
// Independent ISO-BMFF box parsing
// ---------------------------------------------------------------------------

type ilBox struct {
	typ  string
	off  int
	size int
	raw  []byte
}

func ilParseBoxes(data []byte, start, end int) ([]ilBox, error) {
	var out []ilBox
	for off := start; off+8 <= end; {
		n := int(binary.BigEndian.Uint32(data[off:]))
		if n < 8 || off+n > end {
			return nil, fmt.Errorf("il: bad box at off=%d size=%d range=[%d,%d)", off, n, start, end)
		}
		out = append(out, ilBox{typ: string(data[off+4 : off+8]), off: off, size: n, raw: data[off : off+n]})
		off += n
	}
	return out, nil
}

func ilTopBoxes(data []byte) ([]ilBox, error) { return ilParseBoxes(data, 0, len(data)) }

func ilChildBox(b ilBox, typ string) (ilBox, bool) {
	ch, err := ilParseBoxes(b.raw, 8, len(b.raw))
	if err != nil {
		return ilBox{}, false
	}
	for _, c := range ch {
		if c.typ == typ {
			return c, true
		}
	}
	return ilBox{}, false
}

func ilChildBoxes(b ilBox, typ string) []ilBox {
	ch, err := ilParseBoxes(b.raw, 8, len(b.raw))
	if err != nil {
		return nil
	}
	var out []ilBox
	for _, c := range ch {
		if c.typ == typ {
			out = append(out, c)
		}
	}
	return out
}

type ilPTrunEntry struct {
	duration uint32
	size     uint32
	flags    uint32
	cts      int64
	hasCts   bool
}

type ilPTrun struct {
	box        ilBox
	version    uint8
	flags      uint32
	count      uint32
	dataOffset int32
	entries    []ilPTrunEntry
}

func ilParseTrun(b ilBox) (*ilPTrun, error) {
	r := b.raw
	if len(r) < 12 {
		return nil, errors.New("il: trun too short")
	}
	t := &ilPTrun{
		box:     b,
		version: r[8],
		flags:   uint32(r[9])<<16 | uint32(r[10])<<8 | uint32(r[11]),
	}
	p := 12
	t.count = binary.BigEndian.Uint32(r[p:])
	p += 4
	if t.flags&TR_FLAG_DATA_OFFSET != 0 {
		t.dataOffset = int32(binary.BigEndian.Uint32(r[p:]))
		p += 4
	}
	if t.flags&TR_FLAG_DATA_FIRST_SAMPLE_FLAGS != 0 {
		p += 4
	}
	for i := uint32(0); i < t.count; i++ {
		e := ilPTrunEntry{}
		if t.flags&TR_FLAG_DATA_SAMPLE_DURATION != 0 {
			e.duration = binary.BigEndian.Uint32(r[p:])
			p += 4
		}
		if t.flags&TR_FLAG_DATA_SAMPLE_SIZE != 0 {
			e.size = binary.BigEndian.Uint32(r[p:])
			p += 4
		}
		if t.flags&TR_FLAG_DATA_SAMPLE_FLAGS != 0 {
			e.flags = binary.BigEndian.Uint32(r[p:])
			p += 4
		}
		if t.flags&TR_FLAG_DATA_SAMPLE_COMPOSITION_TIME != 0 {
			e.hasCts = true
			if t.version == 1 {
				e.cts = int64(int32(binary.BigEndian.Uint32(r[p:])))
			} else {
				e.cts = int64(binary.BigEndian.Uint32(r[p:]))
			}
			p += 4
		}
		t.entries = append(t.entries, e)
	}
	if p != len(r) {
		return nil, fmt.Errorf("il: trun %s leftover %d bytes", b.typ, len(r)-p)
	}
	return t, nil
}

func ilParseTfhd(b ilBox) (trackID uint32, flags uint32, err error) {
	r := b.raw
	if len(r) < 16 {
		return 0, 0, errors.New("il: tfhd too short")
	}
	flags = uint32(r[9])<<16 | uint32(r[10])<<8 | uint32(r[11])
	trackID = binary.BigEndian.Uint32(r[12:])
	return trackID, flags, nil
}

func ilParseTfdt(b ilBox) uint64 {
	r := b.raw
	if r[8] == 1 {
		return binary.BigEndian.Uint64(r[12:])
	}
	return uint64(binary.BigEndian.Uint32(r[12:]))
}

func ilParseMfhd(b ilBox) uint32 { return binary.BigEndian.Uint32(b.raw[12:]) }

type ilPTraf struct {
	box     ilBox
	trackID uint32
	tfdt    uint64
	truns   []*ilPTrun
}

type ilPMoof struct {
	box   ilBox
	seq   uint32
	trafs []*ilPTraf
}

func ilParseMoof(b ilBox) (*ilPMoof, error) {
	m := &ilPMoof{box: b}
	mfhd, ok := ilChildBox(b, "mfhd")
	if !ok {
		return nil, errors.New("il: moof without mfhd")
	}
	m.seq = ilParseMfhd(mfhd)
	for _, tb := range ilChildBoxes(b, "traf") {
		tr := &ilPTraf{box: tb}
		tfhd, ok := ilChildBox(tb, "tfhd")
		if !ok {
			return nil, errors.New("il: traf without tfhd")
		}
		id, _, err := ilParseTfhd(tfhd)
		if err != nil {
			return nil, err
		}
		tr.trackID = id
		if tfdt, ok := ilChildBox(tb, "tfdt"); ok {
			tr.tfdt = ilParseTfdt(tfdt)
		}
		for _, trb := range ilChildBoxes(tb, "trun") {
			t, err := ilParseTrun(trb)
			if err != nil {
				return nil, err
			}
			tr.truns = append(tr.truns, t)
		}
		m.trafs = append(m.trafs, tr)
	}
	return m, nil
}

type ilPTfraEntry struct {
	time       uint64
	moofOffset uint64
	traf       uint64
	trun       uint64
	sample     uint64
}

type ilPTfra struct {
	box     ilBox
	trackID uint32
	fTraf   uint8 // raw length_size_of_traf_num (width-1)
	fTrun   uint8
	fSample uint8
	entries []ilPTfraEntry
}

func ilReadWidth(b []byte, w int) uint64 {
	var v uint64
	for i := 0; i < w; i++ {
		v = v<<8 | uint64(b[i])
	}
	return v
}

func ilParseTfra(b ilBox) (*ilPTfra, error) {
	r := b.raw
	if len(r) < 24 || r[8] != 1 {
		return nil, errors.New("il: tfra must be version 1 with full header")
	}
	t := &ilPTfra{box: b, trackID: binary.BigEndian.Uint32(r[12:])}
	low := r[19]
	t.fTraf = (low >> 4) & 0x03
	t.fTrun = (low >> 2) & 0x03
	t.fSample = low & 0x03
	wTraf, wTrun, wSample := int(t.fTraf)+1, int(t.fTrun)+1, int(t.fSample)+1
	count := binary.BigEndian.Uint32(r[20:])
	p := 24
	for i := uint32(0); i < count; i++ {
		e := ilPTfraEntry{}
		e.time = binary.BigEndian.Uint64(r[p:])
		p += 8
		e.moofOffset = binary.BigEndian.Uint64(r[p:])
		p += 8
		e.traf = ilReadWidth(r[p:], wTraf)
		p += wTraf
		e.trun = ilReadWidth(r[p:], wTrun)
		p += wTrun
		e.sample = ilReadWidth(r[p:], wSample)
		p += wSample
		t.entries = append(t.entries, e)
	}
	if p != len(r) {
		return nil, fmt.Errorf("il: tfra leftover %d bytes", len(r)-p)
	}
	return t, nil
}

// ilSampleBytes resolves a sample through trun data_offset and cumulative
// in-run sizes. trun data_offset is relative to the moof start.
func ilSampleBytes(data []byte, m *ilPMoof, trafIdx, trunIdx, sampleIdx int) ([]byte, error) {
	tr := m.trafs[trafIdx].truns[trunIdx]
	if sampleIdx < 0 || sampleIdx >= len(tr.entries) {
		return nil, errors.New("il: sample index out of trun")
	}
	e := tr.entries[sampleIdx]
	abs := m.box.off + int(tr.dataOffset)
	for i := 0; i < sampleIdx; i++ {
		abs += int(tr.entries[i].size)
	}
	if e.size == 0 || abs < 0 || abs+int(e.size) > len(data) {
		return nil, fmt.Errorf("il: sample bytes out of range abs=%d size=%d len=%d", abs, e.size, len(data))
	}
	return data[abs : abs+int(e.size)], nil
}

// ilResolvedOffset returns the absolute file offset of a trun sample.
func ilResolvedOffset(m *ilPMoof, trafIdx, trunIdx, sampleIdx int) int {
	tr := m.trafs[trafIdx].truns[trunIdx]
	abs := m.box.off + int(tr.dataOffset)
	for i := 0; i < sampleIdx; i++ {
		abs += int(tr.entries[i].size)
	}
	return abs
}

func ilCollectPackets(data []byte) ([]*AVPacket, error) {
	d := CreateMp4Demuxer(bytes.NewReader(data))
	if _, err := d.ReadHead(); err != nil {
		return nil, err
	}
	var pkts []*AVPacket
	for {
		p, err := d.ReadPacket()
		if errors.Is(err, io.EOF) {
			break
		}
		if err != nil {
			return pkts, err
		}
		pkts = append(pkts, p)
	}
	return pkts, nil
}

func ilPacketsByTrack(pkts []*AVPacket) map[int][]*AVPacket {
	out := make(map[int][]*AVPacket)
	for _, p := range pkts {
		out[p.TrackId] = append(out[p.TrackId], p)
	}
	return out
}

// ---------------------------------------------------------------------------
// Test writers and media fixtures
// ---------------------------------------------------------------------------

type ilMemWriter struct {
	buf   []byte
	off   int64
	calls int
}

func (w *ilMemWriter) Write(p []byte) (int, error) {
	w.calls++
	if w.off+int64(len(p)) > int64(len(w.buf)) {
		nb := make([]byte, w.off+int64(len(p)))
		copy(nb, w.buf)
		w.buf = nb
	}
	copy(w.buf[w.off:], p)
	w.off += int64(len(p))
	return len(p), nil
}

func (w *ilMemWriter) Seek(o int64, whence int) (int64, error) {
	switch whence {
	case io.SeekStart:
		w.off = o
	case io.SeekCurrent:
		w.off += o
	case io.SeekEnd:
		w.off = int64(len(w.buf)) + o
	default:
		return 0, errors.New("il: bad whence")
	}
	return w.off, nil
}

// ilFaultWriter fails every write. mode 0 returns a hard error; mode 1
// returns a short count together with io.ErrShortWrite.
type ilFaultWriter struct {
	buf   []byte
	off   int64
	calls int
	mode  int
}

func (w *ilFaultWriter) Write(p []byte) (int, error) {
	w.calls++
	if w.mode == 0 {
		return 0, errors.New("il injected underlying write failure")
	}
	n := len(p) / 2
	if n == 0 {
		n = 1
	}
	if w.off+int64(n) > int64(len(w.buf)) {
		nb := make([]byte, w.off+int64(n))
		copy(nb, w.buf)
		w.buf = nb
	}
	copy(w.buf[w.off:], p[:n])
	w.off += int64(n)
	return n, io.ErrShortWrite
}

func (w *ilFaultWriter) Seek(o int64, whence int) (int64, error) { return 0, nil }

// Known-valid minimal H264 SPS/PPS (from go-codec h264_test fixtures).
var ilSPS = []byte{0x00, 0x00, 0x00, 0x01, 0x67, 0x64, 0x00, 0x0A, 0xAC, 0x72, 0x84, 0x44,
	0x26, 0x84, 0x00, 0x00, 0x03, 0x00, 0x04, 0x00, 0x00, 0x03, 0x00, 0xCA, 0x3C, 0x48, 0x96, 0x11, 0x80}
var ilPPS = []byte{0x00, 0x00, 0x00, 0x01, 0x68, 0xE8, 0x43, 0x8F, 0x13, 0x21, 0x30}

// ilVideoFrame builds one Annex-B access unit. The slice NAL starts with
// 0xE0 so the library's first-mb-in-slice probe decodes first_mb=0, and the
// trailing marker lets tests locate the exact frame after AVCC conversion.
func ilVideoFrame(key bool, g int) []byte {
	nalType := byte(0x61) // non-IDR P slice
	if key {
		nalType = 0x65 // IDR I slice
	}
	slice := []byte{0x00, 0x00, 0x00, 0x01, nalType, 0xE0, 0x7E, byte(g >> 8), byte(g), 0x5A, 0xA5}
	frame := make([]byte, 0, len(ilSPS)+len(ilPPS)+len(slice))
	frame = append(frame, ilSPS...)
	frame = append(frame, ilPPS...)
	frame = append(frame, slice...)
	return frame
}

func ilFrameMarker(g int) []byte {
	return []byte{0x7E, byte(g >> 8), byte(g), 0x5A, 0xA5}
}

func ilAddG711(m *Movmuxer) uint32 {
	return m.AddAudioTrack(MP4_CODEC_G711A,
		WithAudioSampleRate(8000), WithAudioChannelCount(1), WithAudioSampleBits(8))
}

func ilAddH264(m *Movmuxer) uint32 {
	return m.AddVideoTrack(MP4_CODEC_H264, WithVideoWidth(320), WithVideoHeight(240))
}

// ilParseAllFragments parses every top-level moof and the mfra tfras.
func ilParseAll(data []byte) (moofs []*ilPMoof, tfras []*ilPTfra, top []ilBox, err error) {
	top, err = ilTopBoxes(data)
	if err != nil {
		return nil, nil, nil, err
	}
	for _, b := range top {
		switch b.typ {
		case "moof":
			m, e := ilParseMoof(b)
			if e != nil {
				return nil, nil, nil, e
			}
			moofs = append(moofs, m)
		case "mfra":
			for _, tb := range ilChildBoxes(b, "tfra") {
				t, e := ilParseTfra(tb)
				if e != nil {
					return nil, nil, nil, e
				}
				tfras = append(tfras, t)
			}
		}
	}
	return moofs, tfras, top, nil
}

// ---------------------------------------------------------------------------
// TestInterleaveLayout: option contract, physical merge order, trun
// addressing, fragment lifecycle, idempotent trailer and failure state.
// ---------------------------------------------------------------------------

func TestInterleaveLayout(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		// Option validation: interleave requires fragment flag and rejects DASH.
		{
			w := &ilMemWriter{}
			_, err := CreateMp4Muxer(w, WithFragmentInterleave())
			c.Check(err != nil, "interleave without MP4_FLAG_FRAGMENT must fail, got %v", err)

			w2 := &ilMemWriter{}
			_, err = CreateMp4Muxer(w2, WithMp4Flag(MP4_FLAG_DASH), WithFragmentInterleave())
			c.Check(err != nil, "interleave with MP4_FLAG_DASH must fail, got %v", err)

			w3 := &ilMemWriter{}
			m, err := CreateMp4Muxer(w3, WithMp4Flag(MP4_FLAG_FRAGMENT), WithFragmentInterleave())
			c.Check(err == nil && m != nil, "interleave with FRAGMENT must construct, err=%v", err)
			c.Check(len(w3.buf) == 0, "fragment interleave construction must not write init bytes")
		}

		// Main layout scenario: two audio tracks, shuffled submission, equal
		// DTS tie, variable sample sizes, a fragment where track 2 is absent.
		w := &ilMemWriter{}
		m, err := CreateMp4Muxer(w, WithMp4Flag(MP4_FLAG_FRAGMENT), WithFragmentInterleave())
		c.Check(err == nil, "create interleave muxer: %v", err)
		if err != nil {
			return
		}
		ta := ilAddG711(m) // track id 1
		tb := ilAddG711(m) // track id 2
		c.Check(ta == 1 && tb == 2, "audio track ids must be 1 and 2, got %d,%d", ta, tb)

		a0 := []byte{0xA0, 0xA0, 0xA0}
		b0 := []byte{0xB0, 0xB0, 0xB0, 0xB0} // same DTS as a0 -> track id order
		b1 := []byte{0xB1, 0xB1, 0xB1}
		a1 := []byte{0xA1, 0xA1, 0xA1, 0xA1, 0xA1} // variable length
		if err := m.Write(ta, a0, 0, 0); err != nil {
			c.Check(false, "write a0: %v", err)
			return
		}
		if err := m.Write(tb, b0, 0, 0); err != nil {
			c.Check(false, "write b0: %v", err)
			return
		}
		if err := m.Write(tb, b1, 50, 50); err != nil {
			c.Check(false, "write b1: %v", err)
			return
		}
		if err := m.Write(ta, a1, 100, 100); err != nil {
			c.Check(false, "write a1: %v", err)
			return
		}
		c.Check(m.FlushFragment() == nil, "first explicit FlushFragment must succeed")

		// Second fragment only carries track A; track B is missing mid-stream.
		a2 := []byte{0xA2, 0xA2}
		if err := m.Write(ta, a2, 200, 200); err != nil {
			c.Check(false, "write a2: %v", err)
			return
		}
		c.Check(m.FlushFragment() == nil, "second FlushFragment must succeed")

		// Empty flush: no output and no mfhd sequence consumption.
		sizeAfterFrags := len(w.buf)
		c.Check(m.FlushFragment() == nil, "empty FlushFragment must succeed")
		c.Check(len(w.buf) == sizeAfterFrags, "empty flush must not append bytes")

		c.Check(m.WriteTrailer() == nil, "WriteTrailer must succeed")
		trailerSize := len(w.buf)
		c.Check(m.WriteTrailer() == nil, "repeated WriteTrailer must succeed (idempotent)")
		c.Check(len(w.buf) == trailerSize, "repeated WriteTrailer must not rewrite bytes")

		data := w.buf
		moofs, tfras, top, perr := ilParseAll(data)
		c.Check(perr == nil, "independent parse of output: %v", perr)
		if perr != nil || len(moofs) != 2 {
			c.Check(false, "expect exactly 2 moofs, got %d (parse err=%v)", len(moofs), perr)
			return
		}

		wantTopTypes := []string{"ftyp", "moov", "moof", "mdat", "moof", "mdat", "mfra"}
		gotTopTypes := make([]string, len(top))
		for i, b := range top {
			gotTopTypes[i] = b.typ
		}
		c.Check(fmt.Sprint(gotTopTypes) == fmt.Sprint(wantTopTypes), "top-level box order mismatch: %v", gotTopTypes)

		c.Check(moofs[0].seq == 1 && moofs[1].seq == 2, "mfhd sequences must be 1 then 2, got %d,%d", moofs[0].seq, moofs[1].seq)

		// traf ordering and presence: fragment 1 has tracks [1,2], fragment 2 only [1].
		c.Check(len(moofs[0].trafs) == 2 && moofs[0].trafs[0].trackID == 1 && moofs[0].trafs[1].trackID == 2,
			"fragment1 trafs must be track 1,2 in id order, got %+v", moofs[0].trafs)
		c.Check(len(moofs[1].trafs) == 1 && moofs[1].trafs[0].trackID == 1,
			"fragment2 must have exactly one traf for track 1, got %+v", moofs[1].trafs)

		// Expected merged mdat bodies.
		wantMedia1 := append(append(append(append([]byte{}, a0...), b0...), b1...), a1...)
		wantMedia2 := append([]byte{}, a2...)
		var mdatPayloads [][]byte
		for _, b := range top {
			if b.typ == "mdat" {
				mdatPayloads = append(mdatPayloads, append([]byte{}, b.raw[8:]...))
			}
		}
		c.Check(len(mdatPayloads) == 2, "expect 2 mdat boxes, got %d", len(mdatPayloads))
		c.Check(bytes.Equal(mdatPayloads[0], wantMedia1), "fragment1 mdat merge order wrong: got %x want %x", mdatPayloads[0], wantMedia1)
		c.Check(bytes.Equal(mdatPayloads[1], wantMedia2), "fragment2 mdat payload wrong: got %x want %x", mdatPayloads[1], wantMedia2)

		// Walk every trun through its data_offset and cumulative sizes and
		// reconstruct the mdat body in FILE OFFSET order; this proves the
		// addresses are exact and that run segmentation matches physical
		// contiguity regardless of traf/trun traversal order.
		for fi, mo := range moofs {
			type rec struct {
				off int
				p   []byte
			}
			var recs []rec
			for ti, tr := range mo.trafs {
				for ri, rn := range tr.truns {
					c.Check(rn.flags&TR_FLAG_DATA_OFFSET != 0 && rn.flags&TR_FLAG_DATA_SAMPLE_DURATION != 0 &&
						rn.flags&TR_FLAG_DATA_SAMPLE_SIZE != 0 && rn.flags&TR_FLAG_DATA_SAMPLE_FLAGS != 0,
						"trun flags must carry offset/duration/size/flags: %#x", rn.flags)
					for si := range rn.entries {
						p, err := ilSampleBytes(data, mo, ti, ri, si)
						c.Check(err == nil, "resolve sample via trun address: %v", err)
						if err != nil {
							continue
						}
						recs = append(recs, rec{off: ilResolvedOffset(mo, ti, ri, si), p: p})
					}
				}
			}
			sort.Slice(recs, func(a, b int) bool { return recs[a].off < recs[b].off })
			var reconstructed []byte
			for _, r := range recs {
				reconstructed = append(reconstructed, r.p...)
			}
			want := wantMedia1
			if fi == 1 {
				want = wantMedia2
			}
			c.Check(bytes.Equal(reconstructed, want), "trun-addressed bytes must reconstruct fragment%d media: got %x want %x", fi+1, reconstructed, want)
		}

		// Run segmentation expectations: track1 frag1 split into two singleton
		// runs (A0 | B-block | A1); track2 frag1 is one contiguous 2-sample run.
		t1f1 := moofs[0].trafs[0]
		t2f1 := moofs[0].trafs[1]
		c.Check(len(t1f1.truns) == 2 && t1f1.truns[0].count == 1 && t1f1.truns[1].count == 1,
			"track1 fragment1 must have 2 singleton truns, got %d", len(t1f1.truns))
		c.Check(len(t2f1.truns) == 1 && t2f1.truns[0].count == 2,
			"track2 fragment1 must have one 2-sample contiguous trun, got %d/%d", len(t2f1.truns), trunCount(t2f1.truns[0]))
		c.Check(len(moofs[1].trafs[0].truns) == 1 && moofs[1].trafs[0].truns[0].count == 1,
			"track1 fragment2 must have one singleton trun")

		// Audio-only output writes an mfra with no tfra (no video keyframes).
		mfra, ok := ilTopBox(data, "mfra")
		c.Check(ok, "mfra box must exist")
		c.Check(len(tfras) == 0, "audio-only file must contain no tfra, got %d", len(tfras))
		if mfro, ok := ilChildBox(mfra, "mfro"); ok {
			c.Check(binary.BigEndian.Uint32(mfro.raw[12:]) == uint32(mfra.size),
				"mfro size field must equal mfra size %d", mfra.size)
		} else {
			c.Check(false, "mfra must contain mfro")
		}

		// The original MovDemuxer reads the interleaved file back unchanged.
		pkts, err := ilCollectPackets(data)
		c.Check(err == nil, "MovDemuxer ReadHead/ReadPacket: %v", err)
		byTrack := ilPacketsByTrack(pkts)
		c.Check(len(byTrack[1]) == 3 && len(byTrack[2]) == 2, "demuxer counts track1=3 track2=2, got %d/%d", len(byTrack[1]), len(byTrack[2]))
		if len(byTrack[1]) == 3 {
			c.Check(bytes.Equal(byTrack[1][0].Data, a0) && byTrack[1][0].Dts == 0, "track1 sample0 payload/time")
			c.Check(bytes.Equal(byTrack[1][1].Data, a1) && byTrack[1][1].Dts == 100, "track1 sample1 payload/time")
			c.Check(bytes.Equal(byTrack[1][2].Data, a2) && byTrack[1][2].Dts == 200, "track1 sample2 payload/time")
		}
		if len(byTrack[2]) == 2 {
			c.Check(bytes.Equal(byTrack[2][0].Data, b0) && byTrack[2][0].Dts == 0, "track2 sample0 payload/time (equal DTS tie)")
			c.Check(bytes.Equal(byTrack[2][1].Data, b1) && byTrack[2][1].Dts == 50, "track2 sample1 payload/time")
		}
		wantOrder := [][2]uint64{{1, 0}, {2, 0}, {2, 50}, {1, 100}, {1, 200}}
		gotOrder := make([][2]uint64, 0, len(pkts))
		for _, p := range pkts {
			gotOrder = append(gotOrder, [2]uint64{uint64(p.TrackId), p.Dts})
		}
		c.Check(fmt.Sprint(gotOrder) == fmt.Sprint(wantOrder), "demuxer global DTS order mismatch: %v", gotOrder)

		// Failure state: a short write must surface and lock the muxer.
		for mode := 0; mode < 2; mode++ {
			fw := &ilFaultWriter{mode: mode}
			fm, ferr := CreateMp4Muxer(fw, WithMp4Flag(MP4_FLAG_FRAGMENT), WithFragmentInterleave())
			c.Check(ferr == nil, "fault muxer construction: %v", ferr)
			ft := ilAddG711(fm)
			_ = fm.Write(ft, []byte{1, 2, 3}, 0, 0)
			flushErr := fm.FlushFragment()
			c.Check(flushErr != nil, "fault mode %d: FlushFragment must return the write error", mode)
			callsAfterFail := fw.calls
			c.Check(fm.Write(ft, []byte{4, 5, 6}, 1, 1) != nil, "fault mode %d: Write after failure must error", mode)
			c.Check(fm.FlushFragment() != nil, "fault mode %d: FlushFragment after failure must error", mode)
			c.Check(fm.WriteTrailer() != nil, "fault mode %d: WriteTrailer after failure must error", mode)
			c.Check(fw.calls == callsAfterFail, "fault mode %d: failed muxer must not touch writer again (calls %d->%d)", mode, callsAfterFail, fw.calls)
		}
	})
}

func trunCount(t *ilPTrun) uint32 { return t.count }

func ilTopBox(data []byte, typ string) (ilBox, bool) {
	boxes, err := ilTopBoxes(data)
	if err != nil {
		return ilBox{}, false
	}
	for _, b := range boxes {
		if b.typ == typ {
			return b, true
		}
	}
	return ilBox{}, false
}

// ---------------------------------------------------------------------------
// TestInterleaveClock: duration propagation rules, CTS and per-sample sync
// flags, plus MovDemuxer time reconstruction across truns and fragments.
// ---------------------------------------------------------------------------

func TestInterleaveClock(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		w := &ilMemWriter{}
		m, err := CreateMp4Muxer(w, WithMp4Flag(MP4_FLAG_FRAGMENT), WithFragmentInterleave())
		c.Check(err == nil, "create clock muxer: %v", err)
		if err != nil {
			return
		}
		ta := ilAddG711(m) // id 1
		tv := ilAddH264(m) // id 2
		tb := ilAddG711(m) // id 3

		// Fragment 1: video DTS 0/40/80 with CTS 20/20/0; audio at 20/60.
		vFrames := []struct {
			g        int
			dts, pts uint64
			key      bool
		}{
			{0, 0, 20, true},
			{1, 40, 60, false},
			{2, 80, 80, true},
		}
		aPayload := [][]byte{{0xAA, 0x00, 0xAA}, {0xAA, 0x01}}
		aDts := []uint64{20, 60}
		// Shuffled submission across tracks while each track stays increasing.
		c.Check(m.Write(tv, ilVideoFrame(true, 0), 20, 0) == nil, "v0 write")
		c.Check(m.Write(ta, aPayload[0], aDts[0], aDts[0]) == nil, "a0 write")
		c.Check(m.Write(tv, ilVideoFrame(false, 1), 60, 40) == nil, "v1 write")
		c.Check(m.Write(ta, aPayload[1], aDts[1], aDts[1]) == nil, "a1 write")
		c.Check(m.Write(tv, ilVideoFrame(true, 2), 80, 80) == nil, "v2 write")
		c.Check(m.FlushFragment() == nil, "clock fragment1 flush")

		// Fragment 2: single samples. B has no history -> duration 1;
		// A and V inherit the previous fragment tail duration (40).
		c.Check(m.Write(tb, []byte{0xBB}, 50, 50) == nil, "b0 write")
		c.Check(m.Write(ta, []byte{0xAA, 0x02}, 100, 100) == nil, "a2 write")
		c.Check(m.Write(tv, ilVideoFrame(false, 3), 140, 120) == nil, "v3 write (cts +20)")
		c.Check(m.WriteTrailer() == nil, "clock trailer")

		data := w.buf
		moofs, _, _, perr := ilParseAll(data)
		c.Check(perr == nil, "parse clock output: %v", perr)
		if len(moofs) != 2 {
			c.Check(false, "expect 2 moofs, got %d", len(moofs))
			return
		}

		// Reconstruct per-track DTS the same way the fixed demuxer does:
		// tfdt starts the traf, durations accumulate across every trun.
		type clockSample struct {
			dts, pts int64
			dur      uint32
			flags    uint32
			cts      int64
		}
		perTrack := map[uint32][]clockSample{}
		for _, mo := range moofs {
			for _, tr := range mo.trafs {
				nextDts := int64(tr.tfdt)
				for _, rn := range tr.truns {
					for _, e := range rn.entries {
						cts := int64(0)
						if e.hasCts {
							cts = e.cts
						}
						perTrack[tr.trackID] = append(perTrack[tr.trackID], clockSample{
							dts: nextDts, pts: nextDts + cts, dur: e.duration, flags: e.flags, cts: cts,
						})
						nextDts += int64(e.duration)
					}
				}
			}
		}

		wantV := []clockSample{
			{0, 20, 40, MOV_FRAG_SAMPLE_FLAG_DEPENDS_NO, 20}, // key, forward delta
			{40, 60, 40, MOV_FRAG_SAMPLE_FLAG_DEPENDS_YES | MOV_FRAG_SAMPLE_FLAG_IS_NON_SYNC, 20},
			{80, 80, 40, MOV_FRAG_SAMPLE_FLAG_DEPENDS_NO, 0},                                        // fragment tail reuses interval
			{120, 140, 40, MOV_FRAG_SAMPLE_FLAG_DEPENDS_YES | MOV_FRAG_SAMPLE_FLAG_IS_NON_SYNC, 20}, // single -> history
		}
		gotV := perTrack[2]
		c.Check(len(gotV) == len(wantV), "video sample count %d want %d", len(gotV), len(wantV))
		for i := range wantV {
			if i >= len(gotV) {
				break
			}
			c.Check(gotV[i].dts == wantV[i].dts && gotV[i].pts == wantV[i].pts,
				"V[%d] time got dts=%d pts=%d want dts=%d pts=%d", i, gotV[i].dts, gotV[i].pts, wantV[i].dts, wantV[i].pts)
			c.Check(gotV[i].dur == wantV[i].dur, "V[%d] duration got %d want %d", i, gotV[i].dur, wantV[i].dur)
			c.Check(gotV[i].flags == wantV[i].flags, "V[%d] sample flags got %#x want %#x (key mid-run preserved)", i, gotV[i].flags, wantV[i].flags)
			c.Check(gotV[i].cts == wantV[i].cts, "V[%d] CTS got %d want %d", i, gotV[i].cts, wantV[i].cts)
		}

		wantA := []clockSample{
			{20, 20, 40, MOV_FRAG_SAMPLE_FLAG_DEPENDS_NO, 0},
			{60, 60, 40, MOV_FRAG_SAMPLE_FLAG_DEPENDS_NO, 0},   // fragment tail interval
			{100, 100, 40, MOV_FRAG_SAMPLE_FLAG_DEPENDS_NO, 0}, // single inherits tail 40
		}
		gotA := perTrack[1]
		c.Check(len(gotA) == 3, "audio A count %d", len(gotA))
		for i := range wantA {
			if i >= len(gotA) {
				break
			}
			c.Check(gotA[i].dts == wantA[i].dts && gotA[i].dur == wantA[i].dur && gotA[i].flags == wantA[i].flags,
				"A[%d] got dts=%d dur=%d flags=%#x want dts=%d dur=%d flags=%#x",
				i, gotA[i].dts, gotA[i].dur, gotA[i].flags, wantA[i].dts, wantA[i].dur, wantA[i].flags)
		}
		gotB := perTrack[3]
		c.Check(len(gotB) == 1 && gotB[0].dts == 50 && gotB[0].dur == 1,
			"track B single sample without history must use duration 1, got %+v", gotB)

		// Original MovDemuxer readback: times (1000 timescale) and payloads
		// must be identical to the submitted media despite physical interleaving.
		pkts, err := ilCollectPackets(data)
		c.Check(err == nil, "clock demux readback: %v", err)
		byTrack := ilPacketsByTrack(pkts)
		c.Check(len(pkts) == 8, "clock total packets must be 8, got %d", len(pkts))
		vpk := byTrack[2]
		c.Check(len(vpk) == 4, "demux video packets 4, got %d", len(vpk))
		for i, want := range vFrames {
			if i >= len(vpk) {
				break
			}
			c.Check(uint64(vpk[i].Dts) == want.dts && uint64(vpk[i].Pts) == want.pts,
				"demux V frame %d time got dts=%d pts=%d want %d/%d", i, vpk[i].Dts, vpk[i].Pts, want.dts, want.pts)
			c.Check(bytes.Contains(vpk[i].Data, ilFrameMarker(i)), "demux V frame %d marker payload unchanged", i)
		}
		// Fragment-2 video frame has global marker g=3.
		if len(vpk) == 4 {
			c.Check(bytes.Contains(vpk[3].Data, ilFrameMarker(3)), "demux V fragment2 marker unchanged")
			c.Check(uint64(vpk[3].Dts) == 120 && uint64(vpk[3].Pts) == 140, "demux V fragment2 CTS time")
		}
		apk := byTrack[1]
		c.Check(len(apk) == 3, "demux A packets 3, got %d", len(apk))
		c.Check(len(apk) > 0 && bytes.Equal(apk[0].Data, aPayload[0]) && apk[0].Dts == 20, "demux A0 payload/time")
		c.Check(len(apk) > 1 && bytes.Equal(apk[1].Data, aPayload[1]) && apk[1].Dts == 60, "demux A1 payload/time (variable size)")
		c.Check(len(apk) > 2 && bytes.Equal(apk[2].Data, []byte{0xAA, 0x02}) && apk[2].Dts == 100, "demux A2 payload/time")
		bpk := byTrack[3]
		c.Check(len(bpk) == 1 && bytes.Equal(bpk[0].Data, []byte{0xBB}) && bpk[0].Dts == 50, "demux B payload/time")
	})
}

// ---------------------------------------------------------------------------
// TestInterleaveIndex: mfra/tfra key-frame indexing with real coordinates,
// variable number widths, multiple keys per fragment, empty leading tracks,
// and runs longer than 255 samples / more than 255 truns.
// ---------------------------------------------------------------------------

func TestInterleaveIndex(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		w := &ilMemWriter{}
		m, err := CreateMp4Muxer(w, WithMp4Flag(MP4_FLAG_FRAGMENT), WithFragmentInterleave())
		c.Check(err == nil, "create index muxer: %v", err)
		if err != nil {
			return
		}
		gap := ilAddG711(m)   // id 1: never written -> empty leading track
		aud := ilAddG711(m)   // id 2: interleaving audio in fragment 1
		vid := ilAddH264(m)   // id 3: indexed video
		nokey := ilAddH264(m) // id 4: video with only P frames -> no tfra
		c.Check(gap == 1 && aud == 2 && vid == 3 && nokey == 4, "track id layout 1..4, got %d,%d,%d,%d", gap, aud, vid, nokey)

		// Fragment 1: 300 video samples, keys at 0/100/200/299. Audio sits
		// between every pair of video DTS so each video sample is its own
		// trun (vid gets 300 truns; the last key is trun #300 -> 2-byte).
		const n1 = 300
		key1 := map[int]bool{0: true, 100: true, 200: true, 299: true}
		for i := 0; i < n1; i++ {
			dts := uint64(i * 10)
			if err := m.Write(vid, ilVideoFrame(key1[i], i), dts+7, dts); err != nil {
				c.Check(false, "f1 vid %d: %v", i, err)
				return
			}
			if i < n1-1 {
				if err := m.Write(aud, []byte{0xC0, byte(i)}, dts+5, dts+5); err != nil {
					c.Check(false, "f1 aud %d: %v", i, err)
					return
				}
			}
		}
		// A second video track with no key frames in this fragment.
		for i := 0; i < 10; i++ {
			if err := m.Write(nokey, ilVideoFrame(false, 900+i), uint64(i*10+3), uint64(i*10+3)); err != nil {
				c.Check(false, "nokey %d: %v", i, err)
				return
			}
		}
		c.Check(m.FlushFragment() == nil, "index fragment1 flush")

		// Fragment 2: only the indexed video track, 300 contiguous samples ->
		// one trun with 300 entries; key at local index 257 is sample #258 and
		// the last key at index 299 is sample #300 (2-byte sample column).
		const n2 = 300
		key2 := map[int]bool{0: true, 257: true, 299: true}
		for i := 0; i < n2; i++ {
			dts := uint64(3000 + i*10)
			g := 300 + i
			if err := m.Write(vid, ilVideoFrame(key2[i], g), dts+7, dts); err != nil {
				c.Check(false, "f2 vid %d: %v", i, err)
				return
			}
		}
		c.Check(m.WriteTrailer() == nil, "index trailer")

		data := w.buf
		moofs, tfras, _, perr := ilParseAll(data)
		c.Check(perr == nil, "parse index output: %v", perr)
		if perr != nil {
			return
		}
		c.Check(len(moofs) == 2, "index scenario must have 2 moofs, got %d", len(moofs))

		// Fragment structure and the >255 run cases.
		c.Check(len(moofs[0].trafs) == 3, "fragment1 active trafs must be aud/vid/nokey (gap empty), got %d", len(moofs[0].trafs))
		if len(moofs[0].trafs) == 3 {
			c.Check(moofs[0].trafs[0].trackID == 2 && moofs[0].trafs[1].trackID == 3 && moofs[0].trafs[2].trackID == 4,
				"fragment1 traf ids ordered [2,3,4], got [%d,%d,%d]",
				moofs[0].trafs[0].trackID, moofs[0].trafs[1].trackID, moofs[0].trafs[2].trackID)
			vidTraf1 := moofs[0].trafs[1]
			c.Check(len(vidTraf1.truns) == 300, "fragment1 vid must have 300 singleton truns, got %d", len(vidTraf1.truns))
			for _, rn := range vidTraf1.truns {
				c.Check(rn.count == 1, "fragment1 each vid trun must hold 1 sample")
			}
		}
		c.Check(len(moofs[1].trafs) == 1 && moofs[1].trafs[0].trackID == 3,
			"fragment2 must have only vid traf, got %+v", moofs[1].trafs)
		if len(moofs[1].trafs) == 1 {
			vt := moofs[1].trafs[0]
			c.Check(len(vt.truns) == 1 && vt.truns[0].count == 300,
				"fragment2 vid must have one trun of 300 samples, got runs=%d count=%d", len(vt.truns), func() uint32 {
					if len(vt.truns) == 1 {
						return vt.truns[0].count
					}
					return 0
				}())
		}

		// Exactly one tfra (the indexed video track); audio and key-free
		// video tracks must not be fabricated into the index.
		c.Check(len(tfras) == 1, "exactly one tfra for the keyed video track, got %d", len(tfras))
		if len(tfras) != 1 {
			return
		}
		tf := tfras[0]
		c.Check(tf.trackID == 3, "tfra must reference video track 3, got %d", tf.trackID)
		c.Check(len(tf.entries) == 7, "tfra must have 7 key entries (4+3), got %d", len(tf.entries))
		// Max coordinates: traf=2 (1 byte), trun=300 (2 bytes), sample=300 (2 bytes).
		c.Check(tf.fTraf == 0 && tf.fTrun == 1 && tf.fSample == 1,
			"length_size fields must be traf=0(1B) trun=1(2B) sample=1(2B), got %d,%d,%d", tf.fTraf, tf.fTrun, tf.fSample)

		moofByOff := map[int]*ilPMoof{}
		for _, mo := range moofs {
			moofByOff[mo.box.off] = mo
		}
		// time(PTS) -> expected (traf, trun, sample, marker global id)
		wantKeys := map[uint64]struct {
			traf, trun, sample uint64
			g                  int
		}{
			7:    {2, 1, 1, 0},
			1007: {2, 101, 1, 100},
			2007: {2, 201, 1, 200},
			2997: {2, 300, 1, 299},
			3007: {1, 1, 1, 300},
			5577: {1, 1, 258, 557}, // key at fragment-2 local index 257 -> sample #258 (>255)
			5997: {1, 1, 300, 599},
		}
		c.Check(len(tf.entries) == len(wantKeys), "tfra entry count matches key map")
		seen := map[uint64]bool{}
		for _, e := range tf.entries {
			want, ok := wantKeys[e.time]
			c.Check(ok, "tfra time %d must be a real key PTS", e.time)
			if !ok {
				continue
			}
			seen[e.time] = true
			c.Check(e.traf == want.traf && e.trun == want.trun && e.sample == want.sample,
				"tfra time=%d coords got (traf=%d,trun=%d,sample=%d) want (%d,%d,%d)",
				e.time, e.traf, e.trun, e.sample, want.traf, want.trun, want.sample)
			mo, ok := moofByOff[int(e.moofOffset)]
			c.Check(ok, "tfra moof_offset %d must point at a real moof", e.moofOffset)
			if !ok {
				continue
			}
			payload, perr := ilSampleBytes(data, mo, int(e.traf)-1, int(e.trun)-1, int(e.sample)-1)
			c.Check(perr == nil, "TFRA coordinate resolution time=%d: %v", e.time, perr)
			if perr == nil {
				c.Check(bytes.Contains(payload, ilFrameMarker(want.g)),
					"TFRA key at time=%d must read marker payload g=%d (payload len %d)", e.time, want.g, len(payload))
			}
		}
		c.Check(len(seen) == 7, "all seven expected key PTS rows visited, got %d", len(seen))

		// mfro carries the correct total mfra size.
		if mfra, ok := ilTopBox(data, "mfra"); ok {
			if mfro, ok := ilChildBox(mfra, "mfro"); ok {
				c.Check(binary.BigEndian.Uint32(mfro.raw[12:]) == uint32(mfra.size),
					"mfro size %d must equal mfra box size %d", binary.BigEndian.Uint32(mfro.raw[12:]), mfra.size)
			} else {
				c.Check(false, "mfra must contain mfro")
			}
		}

		// Original MovDemuxer回读: all payloads and times survive physical
		// interleaving and the wide-run layout.
		pkts, err := ilCollectPackets(data)
		c.Check(err == nil, "index demux readback: %v", err)
		byTrack := ilPacketsByTrack(pkts)
		c.Check(len(byTrack[1]) == 0, "never-written gap track yields 0 packets")
		c.Check(len(byTrack[2]) == 299, "audio track 2 yields 299 packets, got %d", len(byTrack[2]))
		c.Check(len(byTrack[3]) == 600, "video track 3 yields 600 packets, got %d", len(byTrack[3]))
		c.Check(len(byTrack[4]) == 10, "key-free video track 4 yields 10 packets, got %d", len(byTrack[4]))
		c.Check(len(pkts) == 909, "total packets 909, got %d", len(pkts))

		va := byTrack[3]
		wantVidDts := make([]uint64, 0, 600)
		for i := 0; i < 300; i++ {
			wantVidDts = append(wantVidDts, uint64(i*10))
		}
		for i := 0; i < 300; i++ {
			wantVidDts = append(wantVidDts, uint64(3000+i*10))
		}
		for i, p := range va {
			if i >= len(wantVidDts) {
				break
			}
			c.Check(uint64(p.Dts) == wantVidDts[i], "video demux dts[%d]=%d want %d (multi-trun accumulation)", i, p.Dts, wantVidDts[i])
			g := i
			if i >= 300 {
				g = 300 + (i - 300)
			}
			c.Check(bytes.Contains(p.Data, ilFrameMarker(g)), "video packet %d carries marker g=%d", i, g)
		}
		// Audio payloads are byte-exact and in DTS order.
		aa := byTrack[2]
		for i, p := range aa {
			want := []byte{0xC0, byte(i)}
			c.Check(bytes.Equal(p.Data, want) && uint64(p.Dts) == uint64(i*10+5),
				"audio packet %d payload/time mismatch: %x dts=%d", i, p.Data, p.Dts)
		}
	})
}
