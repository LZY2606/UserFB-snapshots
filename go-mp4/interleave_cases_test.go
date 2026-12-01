package mp4

import (
	"bytes"
	"encoding/binary"
	"errors"
	"fmt"
	"io"
	"testing"

	"github.com/yapingcat/gomedia/task_support/taskcheck"
)

// ---- helpers -------------------------------------------------------------

// boxWriter is an in-memory io.WriteSeeker that records every byte written.
// failAfter > 0 makes the writer fail once that many bytes have been written.
type boxWriter struct {
	buf       []byte
	off       int64
	failAfter int64
	failErr   error
}

func (w *boxWriter) Write(p []byte) (int, error) {
	if w.failAfter > 0 && w.off+int64(len(p)) > w.failAfter {
		n := int(w.failAfter - w.off)
		if n < 0 {
			n = 0
		}
		w.buf = append(w.buf, p[:n]...)
		w.off += int64(n)
		if w.failErr == nil {
			w.failErr = errors.New("injected short write")
		}
		return n, w.failErr
	}
	end := w.off + int64(len(p))
	if end > int64(len(w.buf)) {
		w.buf = append(w.buf, make([]byte, end-int64(len(w.buf)))...)
	}
	copy(w.buf[w.off:], p)
	w.off = end
	return len(p), nil
}

func (w *boxWriter) Seek(off int64, whence int) (int64, error) {
	switch whence {
	case io.SeekStart:
		w.off = off
	case io.SeekCurrent:
		w.off += off
	case io.SeekEnd:
		w.off = int64(len(w.buf)) + off
	default:
		return 0, errors.New("unsupported whence")
	}
	if w.off > int64(len(w.buf)) {
		w.buf = append(w.buf, make([]byte, int(w.off)-len(w.buf))...)
	}
	return w.off, nil
}

// boxReader is an in-memory io.ReadSeeker used by the reference demuxer.
type boxReader struct {
	buf []byte
	off int64
}

func (r *boxReader) Read(p []byte) (int, error) {
	if r.off >= int64(len(r.buf)) {
		return 0, io.EOF
	}
	n := copy(p, r.buf[r.off:])
	r.off += int64(n)
	return n, nil
}

func (r *boxReader) Seek(off int64, whence int) (int64, error) {
	switch whence {
	case io.SeekStart:
		r.off = off
	case io.SeekCurrent:
		r.off += off
	case io.SeekEnd:
		r.off = int64(len(r.buf)) + off
	default:
		return 0, errors.New("unsupported whence")
	}
	return r.off, nil
}

// topBox is one top level box as parsed by the independent test parser.
type topBox struct {
	typ    string
	offset int
	size   int
}

// parseTop parses the top level box sequence without using the library's
// box reader.
func parseTop(data []byte) ([]topBox, error) {
	boxes := make([]topBox, 0, 8)
	for off := 0; off < len(data); {
		if len(data)-off < 8 {
			return nil, fmt.Errorf("truncated box header at %d", off)
		}
		n := int(binary.BigEndian.Uint32(data[off:]))
		typ := string(data[off+4 : off+8])
		if n == 1 {
			if len(data)-off < 16 {
				return nil, fmt.Errorf("truncated large box at %d", off)
			}
			n = int(binary.BigEndian.Uint64(data[off+8:]))
		}
		if n < 8 || n > len(data)-off {
			return nil, fmt.Errorf("bad box %q size %d at %d", typ, n, off)
		}
		boxes = append(boxes, topBox{typ: typ, offset: off, size: n})
		off += n
	}
	return boxes, nil
}

func (b topBox) payload(data []byte) []byte {
	return data[b.offset+8 : b.offset+b.size]
}

func childBoxes(data []byte) ([]topBox, error) {
	boxes := make([]topBox, 0, 16)
	for off := 0; off < len(data); {
		if len(data)-off < 8 {
			return nil, fmt.Errorf("truncated child box header at %d", off)
		}
		n := int(binary.BigEndian.Uint32(data[off:]))
		typ := string(data[off+4 : off+8])
		if n < 8 || n > len(data)-off {
			return nil, fmt.Errorf("bad child box %q size %d", typ, n)
		}
		boxes = append(boxes, topBox{typ: typ, offset: off, size: n})
		off += n
	}
	return boxes, nil
}

// testRun is a parsed trun with its absolute payload position.
type testRun struct {
	trackId    uint32
	trafNumber int
	trunNumber int
	dataOffset int
	samples    []testSample
}

type testSample struct {
	duration uint32
	size     uint32
	flags    uint32
	cts      uint32
	offset   int // absolute file offset of the sample payload
}

type testTraf struct {
	trackId uint32
	runs    []testRun
}

type testMoof struct {
	offset int
	trafs  []testTraf
}

// parseMoofs parses moof boxes and resolves the absolute payload position of
// every sample from the trun data offsets. Nothing here uses the library.
func parseMoofs(data []byte, tops []topBox) ([]testMoof, error) {
	moofs := make([]testMoof, 0, 8)
	for _, top := range tops {
		if top.typ != "moof" {
			continue
		}
		moof := testMoof{offset: top.offset}
		moofPayload := top.payload(data)
		children, err := childBoxes(moofPayload)
		if err != nil {
			return nil, err
		}
		trafNumber := 0
		for _, child := range children {
			if child.typ != "traf" {
				continue
			}
			trafNumber++
			traf := testTraf{}
			trafPayload := child.payload(moofPayload)
			grand, err := childBoxes(trafPayload)
			if err != nil {
				return nil, err
			}
			for _, g := range grand {
				if g.typ != "tfhd" {
					continue
				}
				body := g.payload(trafPayload)
				if len(body) < 8 {
					return nil, errors.New("short tfhd")
				}
				traf.trackId = binary.BigEndian.Uint32(body[4:])
			}
			trunNumber := 0
			for _, g := range grand {
				if g.typ != "trun" {
					continue
				}
				trunNumber++
				body := g.payload(trafPayload)
				if len(body) < 12 {
					return nil, errors.New("short trun")
				}
				flags := uint32(body[1])<<16 | uint32(body[2])<<8 | uint32(body[3])
				count := int(binary.BigEndian.Uint32(body[4:]))
				p := 8
				var dataOff int
				if flags&TR_FLAG_DATA_OFFSET != 0 {
					dataOff = int(int32(binary.BigEndian.Uint32(body[p:])))
					p += 4
				}
				if flags&TR_FLAG_DATA_FIRST_SAMPLE_FLAGS != 0 {
					p += 4
				}
				run := testRun{
					trackId:    traf.trackId,
					trafNumber: trafNumber,
					trunNumber: trunNumber,
					dataOffset: int(top.offset) + dataOff,
				}
				for i := 0; i < count; i++ {
					sample := testSample{}
					if flags&TR_FLAG_DATA_SAMPLE_DURATION != 0 {
						sample.duration = binary.BigEndian.Uint32(body[p:])
						p += 4
					}
					if flags&TR_FLAG_DATA_SAMPLE_SIZE != 0 {
						sample.size = binary.BigEndian.Uint32(body[p:])
						p += 4
					}
					if flags&TR_FLAG_DATA_SAMPLE_FLAGS != 0 {
						sample.flags = binary.BigEndian.Uint32(body[p:])
						p += 4
					}
					if flags&TR_FLAG_DATA_SAMPLE_COMPOSITION_TIME != 0 {
						sample.cts = binary.BigEndian.Uint32(body[p:])
						p += 4
					}
					run.samples = append(run.samples, sample)
				}
				pos := run.dataOffset
				for i := range run.samples {
					run.samples[i].offset = pos
					pos += int(run.samples[i].size)
				}
				traf.runs = append(traf.runs, run)
			}
			moof.trafs = append(moof.trafs, traf)
		}
		moofs = append(moofs, moof)
	}
	return moofs, nil
}

type testTfraEntry struct {
	trackId    uint32
	time       uint64
	moofOffset uint64
	trafNumber uint64
	trunNumber uint64
	sampleNum  uint64
}

type testTfra struct {
	trackId uint32
	lengths uint32
	entries []testTfraEntry
}

// parseTfras independently decodes every tfra box in the mfra.
func parseTfras(data []byte, tops []topBox) ([]testTfra, error) {
	tfras := make([]testTfra, 0, 8)
	for _, top := range tops {
		if top.typ != "mfra" {
			continue
		}
		children, err := childBoxes(top.payload(data))
		if err != nil {
			return nil, err
		}
		for _, child := range children {
			if child.typ != "tfra" {
				continue
			}
			body := child.payload(top.payload(data))
			if len(body) < 16 {
				return nil, errors.New("short tfra")
			}
			if body[0] != 1 {
				return nil, fmt.Errorf("unexpected tfra version %d", body[0])
			}
			tfra := testTfra{
				trackId: binary.BigEndian.Uint32(body[4:]),
				lengths: binary.BigEndian.Uint32(body[8:]),
			}
			count := int(binary.BigEndian.Uint32(body[12:]))
			p := 16
			trafLen := int((tfra.lengths>>4)&0x3) + 1
			trunLen := int((tfra.lengths>>2)&0x3) + 1
			sampleLen := int(tfra.lengths&0x3) + 1
			if p+count*(16+trafLen+trunLen+sampleLen) > len(body) {
				return nil, errors.New("tfra entries out of range")
			}
			for i := 0; i < count; i++ {
				var entry testTfraEntry
				entry.trackId = tfra.trackId
				entry.time = binary.BigEndian.Uint64(body[p:])
				p += 8
				entry.moofOffset = binary.BigEndian.Uint64(body[p:])
				p += 8
				entry.trafNumber = readBEWidth(body[p:], trafLen)
				p += trafLen
				entry.trunNumber = readBEWidth(body[p:], trunLen)
				p += trunLen
				entry.sampleNum = readBEWidth(body[p:], sampleLen)
				p += sampleLen
				tfra.entries = append(tfra.entries, entry)
			}
			tfras = append(tfras, tfra)
		}
	}
	return tfras, nil
}

func readBEWidth(b []byte, n int) uint64 {
	var v uint64
	for i := 0; i < n && i < len(b); i++ {
		v = v<<8 | uint64(b[i])
	}
	return v
}

// mdatPayload returns the raw bytes of every mdat box concatenated, parsed
// independently of the library.
func mdatPayload(data []byte, tops []topBox) []byte {
	var out []byte
	for _, top := range tops {
		if top.typ == "mdat" {
			out = append(out, top.payload(data)...)
		}
	}
	return out
}

// -- synthetic samples -----------------------------------------------------

// h264SPS and h264PPS are the SPS/PPS used by the go-codec tests.
var h264SPS = []byte{0x00, 0x00, 0x00, 0x01, 0x67, 0x64, 0x00, 0x0A, 0xAC, 0x72, 0x84, 0x44,
	0x26, 0x84, 0x00, 0x00, 0x03, 0x00, 0x04, 0x00, 0x00, 0x03, 0x00, 0xCA, 0x3C, 0x48, 0x96, 0x11, 0x80}
var h264PPS = []byte{0x00, 0x00, 0x00, 0x01, 0x68, 0xE8, 0x43, 0x8F, 0x13, 0x21, 0x30}

// videoSample builds a synthetic Annex B access unit: SPS, PPS and one slice
// carrying mark bytes so the payload can be located in the file. The slice
// header starts with first_mb_in_slice = 0 so the muxer can split access units.
// key selects an IDR slice, otherwise a non-IDR P slice.
func videoSample(key bool, mark byte, extra int) []byte {
	out := append([]byte{}, h264SPS...)
	out = append(out, h264PPS...)
	slice := []byte{0x00, 0x00, 0x00, 0x01, 0x41}
	if key {
		slice[4] = 0x65
	}
	slice = append(slice, 0x88, 0xFF, mark)
	for i := 0; i < extra; i++ {
		slice = append(slice, mark)
	}
	return append(out, slice...)
}

// audioSample builds a payload of the given size filled with mark.
func audioSample(mark byte, size int) []byte {
	out := make([]byte, size)
	for i := range out {
		out[i] = mark
	}
	return out
}

// payloadHasMark reports whether the file bytes at [offset, offset+size) are
// filled with the mark byte.
func payloadHasMark(data []byte, offset, size int, mark byte) bool {
	if offset < 0 || size <= 0 || offset+size > len(data) {
		return false
	}
	return bytes.Equal(data[offset:offset+size], audioSample(mark, size))
}

// -- scenario drivers ------------------------------------------------------

type writeSample struct {
	track uint32
	pts   uint64
	dts   uint64
	data  []byte
}

func newInterleaveMuxer(t *testing.T, option bool, opts ...MuxerOption) (*Movmuxer, *boxWriter) {
	t.Helper()
	w := new(boxWriter)
	options := []MuxerOption{WithMp4Flag(MP4_FLAG_FRAGMENT)}
	if option {
		options = append(options, WithFragmentInterleave())
	}
	options = append(options, opts...)
	m, err := CreateMp4Muxer(w, options...)
	if err != nil {
		t.Fatalf("CreateMp4Muxer: %v", err)
	}
	return m, w
}

// TestInterleaveLayout covers the mdat interleaving and run layout: cache
// completion, DTS merge order, tie on track id, one traf per non empty track,
// one trun per contiguous run, key frames inside runs.
func TestInterleaveLayout(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		// Two audio tracks: out of order submission, equal DTS, variable sizes.
		m, w := newInterleaveMuxer(t, true)
		a := m.AddAudioTrack(MP4_CODEC_G711A, WithAudioSampleRate(8000), WithAudioChannelCount(1), WithAudioSampleBits(8))
		b := m.AddAudioTrack(MP4_CODEC_G711A, WithAudioSampleRate(8000), WithAudioChannelCount(1), WithAudioSampleBits(8))
		a0 := audioSample(0xa0, 3)
		a1 := audioSample(0xa1, 5)
		a2 := audioSample(0xa2, 7)
		b0 := audioSample(0xb0, 2)
		b1 := audioSample(0xb1, 4)
		seq := []writeSample{
			{track: a, pts: 0, dts: 0, data: a0},
			{track: a, pts: 45, dts: 40, data: a1},
			{track: b, pts: 20, dts: 20, data: b0},
			// b1 shares DTS 40 with a1: the tie must be broken by track id,
			// so a1 comes first in the mdat even though b1 was submitted earlier.
			{track: b, pts: 40, dts: 40, data: b1},
			{track: a, pts: 82, dts: 80, data: a2},
		}
		for _, s := range seq {
			if err := m.Write(s.track, s.data, s.pts, s.dts); err != nil {
				t.Fatalf("write: %v", err)
			}
		}
		if err := m.WriteTrailer(); err != nil {
			t.Fatalf("trailer: %v", err)
		}

		tops, err := parseTop(w.buf)
		c.Check(err == nil, "top level parse: %v", err)
		media := mdatPayload(w.buf, tops)
		expectedMedia := append(append(append(append(append([]byte{},
			a0...), b0...), a1...), b1...), a2...)
		c.Check(bytes.Equal(media, expectedMedia), "mdat order got %x want %x", media, expectedMedia)

		moofs, err := parseMoofs(w.buf, tops)
		c.Check(err == nil, "moof parse: %v", err)
		if len(moofs) != 1 {
			t.Fatalf("want one moof, got %d", len(moofs))
		}
		moof := moofs[0]
		c.Check(len(moof.trafs) == 2, "one traf per non-empty track, got %d", len(moof.trafs))
		if len(moof.trafs) != 2 {
			return
		}
		c.Check(moof.trafs[0].trackId < moof.trafs[1].trackId, "traf order by track id")
		// Merge order is a0(0), b0(20), a1(40), b1(40), a2(80); the DTS tie
		// is resolved by ascending track id, so A1 precedes B1. In the mdat A0
		// sits at 0, B0 at 3, A1 at 5, B1 at 10 and A2 at 14. None of the track
		// a samples are adjacent, so track a has three runs; the two track b
		// samples are separated by A1, so track b has two runs.
		trackA := moof.trafs[0]
		trackB := moof.trafs[1]
		c.Check(len(trackA.runs) == 3, "track a runs got %d want 3", len(trackA.runs))
		c.Check(len(trackB.runs) == 2, "track b runs got %d want 2", len(trackB.runs))

		// Every run's declared payload must land exactly on the marked bytes.
		checkRuns := func(runs []testRun, marks []byte, sizes []int) {
			idx := 0
			for _, run := range runs {
				for _, sample := range run.samples {
					mark := marks[idx]
					size := sizes[idx]
					c.Check(int(sample.size) == size, "sample %d size %d want %d", idx, sample.size, size)
					c.Check(payloadHasMark(w.buf, sample.offset, size, mark), "sample %d mark %x not at %d", idx, mark, sample.offset)
					idx++
				}
			}
		}
		checkRuns(trackA.runs, []byte{0xa0, 0xa1, 0xa2}, []int{3, 5, 7})
		checkRuns(trackB.runs, []byte{0xb0, 0xb1}, []int{2, 4})

		// Durations: non-last sample -> next DTS delta; last -> previous delta.
		durationsOf := func(runs []testRun) []uint32 {
			var out []uint32
			for _, run := range runs {
				for _, s := range run.samples {
					out = append(out, s.duration)
				}
			}
			return out
		}
		c.Check(fmt.Sprint(durationsOf(trackA.runs)) == "[40 40 40]", "track a durations %v", durationsOf(trackA.runs))
		c.Check(fmt.Sprint(durationsOf(trackB.runs)) == "[20 20]", "track b durations %v", durationsOf(trackB.runs))

		// B samples all have PTS == DTS, so their CTS must be zero.
		for _, run := range trackB.runs {
			for _, s := range run.samples {
				c.Check(s.cts == 0, "audio cts non-zero cts=%d size=%d", s.cts, s.size)
			}
		}
		// A1 was written with PTS 45 / DTS 40: its CTS must be preserved.
		var a1CTS uint32
		for _, run := range trackA.runs {
			for _, s := range run.samples {
				if s.cts == 5 {
					a1CTS = s.cts
				}
			}
		}
		c.Check(a1CTS == 5, "audio A1 cts %d want 5", a1CTS)

		// Explicit fragments: no automatic cutting on key frames. Without the
		// option the old behavior must remain intact.
		m2, w2 := newInterleaveMuxer(t, false)
		v := m2.AddVideoTrack(MP4_CODEC_H264)
		for i := 0; i < 6; i++ {
			key := i%2 == 0
			if err := m2.Write(v, videoSample(key, byte(0x30+i), 10), uint64(i*10), uint64(i*10)); err != nil {
				t.Fatalf("old mode write: %v", err)
			}
			// Flush the last access unit so the next key frame starts a fragment.
			if i == 5 {
				if err := m2.Write(v, []byte{0, 0, 0, 1, 0x41, 0x88, 0xFF, 0x39}, 60, 60); err != nil {
					t.Fatalf("old mode flush write: %v", err)
				}
			}
		}
		if err := m2.WriteTrailer(); err != nil {
			t.Fatalf("old mode trailer: %v", err)
		}
		tops2, err := parseTop(w2.buf)
		c.Check(err == nil, "old mode top parse: %v", err)
		moofs2, err := parseMoofs(w2.buf, tops2)
		c.Check(err == nil, "old mode moof parse: %v", err)
		c.Check(len(moofs2) >= 2, "old mode still cuts on key frames, moofs=%d", len(moofs2))
		c.Check(len(mdatPayload(w2.buf, tops2)) > 0, "old mode mdat empty")
	})
}

// TestInterleaveClock covers the duration and PTS/DTS rules, including the
// single sample fragment inheriting the previous fragment duration, empty
// flushes, repeated trailers, mid fragment missing tracks.
func TestInterleaveClock(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		// Video + audio, PTS offset (CTS), variable sizes, mid fragment gaps.
		m, w := newInterleaveMuxer(t, true)
		v := m.AddVideoTrack(MP4_CODEC_H264)
		a := m.AddAudioTrack(MP4_CODEC_G711A, WithAudioSampleRate(8000), WithAudioChannelCount(1), WithAudioSampleBits(8))
		firstFragment := []writeSample{
			{track: v, pts: 0, dts: 0, data: videoSample(true, 0x10, 20)},
			{track: a, pts: 0, dts: 0, data: audioSample(0xa0, 4)},
			{track: v, pts: 30, dts: 20, data: videoSample(false, 0x11, 30)},
			{track: a, pts: 40, dts: 40, data: audioSample(0xa1, 6)},
			{track: v, pts: 70, dts: 60, data: videoSample(true, 0x12, 40)},
		}
		for _, s := range firstFragment {
			if err := m.Write(s.track, s.data, s.pts, s.dts); err != nil {
				t.Fatalf("write: %v", err)
			}
		}
		if err := m.FlushFragment(); err != nil {
			t.Fatalf("flush: %v", err)
		}

		// Empty flush must not write anything nor consume an mfhd number.
		if err := m.FlushFragment(); err != nil {
			t.Fatalf("empty flush: %v", err)
		}

		// Second fragment: only one video sample and one audio sample. Video
		// single sample inherits the previous video last duration (40); audio
		// single sample inherits 40 as well.
		if err := m.Write(v, videoSample(false, 0x13, 25), 100, 100); err != nil {
			t.Fatalf("write v2: %v", err)
		}
		if err := m.Write(a, audioSample(0xa2, 5), 80, 80); err != nil {
			t.Fatalf("write a2: %v", err)
		}
		if err := m.WriteTrailer(); err != nil {
			t.Fatalf("trailer: %v", err)
		}

		tops, err := parseTop(w.buf)
		c.Check(err == nil, "top parse: %v", err)
		moofs, err := parseMoofs(w.buf, tops)
		c.Check(err == nil, "moof parse: %v", err)
		c.Check(len(moofs) == 2, "two fragments written, got %d", len(moofs))
		if len(moofs) != 2 {
			return
		}

		firstPairs := func(moof testMoof) (videoDurations []uint32, audioDurations []uint32) {
			for _, traf := range moof.trafs {
				for _, run := range traf.runs {
					for _, s := range run.samples {
						if traf.trackId == v {
							videoDurations = append(videoDurations, s.duration)
						} else {
							audioDurations = append(audioDurations, s.duration)
						}
					}
				}
			}
			return
		}
		vd, ad := firstPairs(moofs[0])
		c.Check(fmt.Sprint(vd) == "[20 40 40]", "fragment 1 video durations %v", vd)
		c.Check(fmt.Sprint(ad) == "[40 40]", "fragment 1 audio durations %v", ad)
		vd2, ad2 := firstPairs(moofs[1])
		c.Check(fmt.Sprint(vd2) == "[40]", "fragment 2 video duration should inherit 40, got %v", vd2)
		c.Check(fmt.Sprint(ad2) == "[40]", "fragment 2 audio duration should inherit 40, got %v", ad2)

		// PTS must be preserved: video fragment 1 CTS values 0, 10, 10.
		ctsSet := make([]uint32, 0, 3)
		for _, traf := range moofs[0].trafs {
			if traf.trackId != v {
				continue
			}
			for _, run := range traf.runs {
				for _, s := range run.samples {
					ctsSet = append(ctsSet, s.cts)
				}
			}
		}
		c.Check(fmt.Sprint(ctsSet) == "[0 10 10]", "video CTS %v", ctsSet)

		// The muxer must return an error when used after the trailer.
		c.Check(m.WriteTrailer() == nil, "repeated trailer is a no-op")
		c.Check(m.FlushFragment() == nil, "flush after trailer is a no-op")

		// Empty flush from the very start: no file bytes at all, no mfhd.
		m2, w2 := newInterleaveMuxer(t, true)
		_ = m2.AddAudioTrack(MP4_CODEC_G711A, WithAudioSampleRate(8000), WithAudioChannelCount(1), WithAudioSampleBits(8))
		if err := m2.FlushFragment(); err != nil {
			t.Fatalf("start empty flush: %v", err)
		}
		c.Check(len(w2.buf) == 0, "empty flush wrote %d bytes", len(w2.buf))
		if err := m2.WriteTrailer(); err != nil {
			t.Fatalf("trailer after empty flush: %v", err)
		}
		tops2, err := parseTop(w2.buf)
		c.Check(err == nil || len(w2.buf) == 0, "empty trailer parse: %v", err)
		for _, top := range tops2 {
			c.Check(top.typ != "moof" && top.typ != "mdat", "empty trailer wrote a fragment")
		}

		// Only the second fragment has video: the first moof/traf numbering
		// still counts the empty track correctly, and audio keeps its clock.
		m3, w3 := newInterleaveMuxer(t, true)
		emptyVideo := m3.AddVideoTrack(MP4_CODEC_H264)
		liveAudio := m3.AddAudioTrack(MP4_CODEC_G711A, WithAudioSampleRate(8000), WithAudioChannelCount(1), WithAudioSampleBits(8))
		if err := m3.Write(liveAudio, audioSample(0xa0, 4), 0, 0); err != nil {
			t.Fatalf("audio write: %v", err)
		}
		if err := m3.FlushFragment(); err != nil {
			t.Fatalf("audio flush: %v", err)
		}
		if err := m3.Write(emptyVideo, videoSample(true, 0x20, 15), 20, 20); err != nil {
			t.Fatalf("video write: %v", err)
		}
		if err := m3.Write(liveAudio, audioSample(0xa1, 3), 40, 40); err != nil {
			t.Fatalf("audio write 2: %v", err)
		}
		if err := m3.WriteTrailer(); err != nil {
			t.Fatalf("trailer: %v", err)
		}
		tops3, err := parseTop(w3.buf)
		c.Check(err == nil, "top parse 3: %v", err)
		moofs3, err := parseMoofs(w3.buf, tops3)
		c.Check(err == nil, "moof parse 3: %v", err)
		c.Check(len(moofs3) == 2, "two fragments, got %d", len(moofs3))
		if len(moofs3) == 2 {
			c.Check(len(moofs3[0].trafs) == 1, "first fragment has only audio traf")
			if len(moofs3[1].trafs) == 2 {
				c.Check(moofs3[1].trafs[0].trackId == emptyVideo, "second fragment traf order by track id")
				vd3 := uint32(0)
				for _, run := range moofs3[1].trafs[0].runs {
					for _, s := range run.samples {
						vd3 = s.duration
					}
				}
				c.Check(vd3 == 1, "single video sample without history has duration 1, got %d", vd3)
			} else {
				c.Check(false, "second fragment want 2 trafs, got %d", len(moofs3[1].trafs))
			}
		}

		// Short write failure: the error must reach the caller and the muxer
		// must not touch the writer afterwards.
		fw := &boxWriter{failAfter: 500}
		fm, err := CreateMp4Muxer(fw, WithMp4Flag(MP4_FLAG_FRAGMENT), WithFragmentInterleave())
		c.Check(err == nil, "create failing muxer: %v", err)
		ft := fm.AddAudioTrack(MP4_CODEC_G711A, WithAudioSampleRate(8000), WithAudioChannelCount(1), WithAudioSampleBits(8))
		for i := 0; i < 40; i++ {
			if err := fm.Write(ft, audioSample(byte(i), 40), uint64(i*40), uint64(i*40)); err != nil {
				t.Fatalf("failing muxer write: %v", err)
			}
		}
		flushErr := fm.FlushFragment()
		c.Check(flushErr != nil, "flush reports the short write")
		failWrites := 0
		if err := fm.Write(ft, audioSample(0x99, 4), 2000, 2000); err != nil {
			failWrites++
		}
		if err := fm.FlushFragment(); err != nil {
			failWrites++
		}
		if err := fm.WriteTrailer(); err != nil {
			failWrites++
		}
		c.Check(failWrites == 3, "all later calls fail after a failed output, got %d", failWrites)
		c.Check(len(fw.buf) == 500, "writer untouched after failure, len=%d", len(fw.buf))
	})
}

// TestInterleaveIndex covers the mfra/tfra index coordinates: one entry per
// real key sample, PTS time, real moof offset, traf/trun/sample numbering and
// width selection, empty tracks skipped, many key frames and wide numbering.
func TestInterleaveIndex(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		// Video with a non-zero track id offset and one empty leading track.
		m, w := newInterleaveMuxer(t, true)
		empty := m.AddVideoTrack(MP4_CODEC_H264)
		v := m.AddVideoTrack(MP4_CODEC_H264)
		a := m.AddAudioTrack(MP4_CODEC_G711A, WithAudioSampleRate(8000), WithAudioChannelCount(1), WithAudioSampleBits(8))
		_ = empty

		// Build multiple runs: inserting audio between video samples splits the
		// video runs, so key frames can appear inside long runs and at different
		// trun numbers.
		type step struct {
			vkey  bool
			mark  byte
			size  int
			dts   uint64
			pts   uint64
			audio bool
		}
		steps := []step{
			{vkey: true, mark: 0x70, size: 30, dts: 0, pts: 0},
			{audio: true, mark: 0xa0, size: 3, dts: 5, pts: 5},
			{vkey: false, mark: 0x71, size: 20, dts: 10, pts: 10},
			// Key frame in the middle of a physically contiguous run: the
			// previous video sample (0x71) and this one are adjacent in mdat.
			{vkey: true, mark: 0x72, size: 25, dts: 20, pts: 20},
			{audio: true, mark: 0xa1, size: 4, dts: 25, pts: 25},
			{vkey: true, mark: 0x73, size: 35, dts: 30, pts: 30},
			{vkey: false, mark: 0x74, size: 15, dts: 40, pts: 40},
			{vkey: false, mark: 0x75, size: 18, dts: 50, pts: 50},
			{audio: true, mark: 0xa2, size: 3, dts: 55, pts: 55},
			{vkey: false, mark: 0x76, size: 12, dts: 60, pts: 60},
		}
		for _, s := range steps {
			if s.audio {
				if err := m.Write(a, audioSample(s.mark, s.size), s.pts, s.dts); err != nil {
					t.Fatalf("audio write: %v", err)
				}
				continue
			}
			if err := m.Write(v, videoSample(s.vkey, s.mark, s.size), s.pts, s.dts); err != nil {
				t.Fatalf("video write: %v", err)
			}
		}
		if err := m.FlushFragment(); err != nil {
			t.Fatalf("flush fragment 1: %v", err)
		}

		// Second fragment: another key frame plus trailing non-key samples.
		if err := m.Write(v, videoSample(true, 0x77, 22), 70, 70); err != nil {
			t.Fatalf("video 2: %v", err)
		}
		if err := m.Write(v, videoSample(false, 0x78, 16), 80, 80); err != nil {
			t.Fatalf("video 3: %v", err)
		}
		if err := m.Write(a, audioSample(0xa3, 5), 75, 75); err != nil {
			t.Fatalf("audio 2: %v", err)
		}
		if err := m.WriteTrailer(); err != nil {
			t.Fatalf("trailer: %v", err)
		}

		tops, err := parseTop(w.buf)
		c.Check(err == nil, "top parse: %v", err)
		moofs, err := parseMoofs(w.buf, tops)
		c.Check(err == nil, "moof parse: %v", err)
		tfras, err := parseTfras(w.buf, tops)
		c.Check(err == nil, "tfra parse: %v", err)
		if len(tfras) != 1 || len(moofs) == 0 {
			t.Fatalf("want one tfra and some moofs, got tfras=%d moofs=%d", len(tfras), len(moofs))
			return
		}
		tfra := tfras[0]
		c.Check(tfra.trackId == v, "tfra track %d want %d", tfra.trackId, v)
		if len(tfra.entries) != 4 {
			t.Fatalf("want 4 key sample entries, got %d", len(tfra.entries))
			return
		}

		// Locate all key samples through the moof data offsets.
		type keyAt struct {
			moof   testMoof
			trafNo int
			runNo  int
			sample int
			offset int
			size   int
			pts    uint64
			mark   byte
		}
		keyMarks := map[byte]uint64{0x70: 0, 0x72: 20, 0x73: 30, 0x77: 70}
		found := make([]keyAt, 0, 4)
		for _, moof := range moofs {
			trafIndex := 0
			for _, traf := range moof.trafs {
				trafIndex++
				if traf.trackId != v {
					continue
				}
				runIndex := 0
				for _, run := range traf.runs {
					runIndex++
					for si, sample := range run.samples {
						// The marker sits in the last byte of the video payload.
						last := int(sample.offset) + int(sample.size) - 1
						if sample.size == 0 || last >= len(w.buf) {
							continue
						}
						mark := w.buf[last]
						pts, isKey := keyMarks[mark]
						if !isKey {
							continue
						}
						if !bytes.Contains(w.buf[sample.offset:sample.offset+int(sample.size)], []byte{0x65, 0x88, 0xFF, mark}) {
							continue
						}
						found = append(found, keyAt{moof: moof, trafNo: trafIndex, runNo: runIndex, sample: si + 1, offset: sample.offset, size: int(sample.size), pts: pts, mark: mark})
					}
				}
			}
		}
		c.Check(len(found) == 4, "located %d key samples in the mdat", len(found))
		for _, entry := range tfra.entries {
			var match *keyAt
			for i := range found {
				if found[i].pts == entry.time {
					match = &found[i]
				}
			}
			c.Check(match != nil, "tfra time %d does not match a key sample pts", entry.time)
			if match == nil {
				continue
			}
			c.Check(entry.moofOffset == uint64(match.moof.offset), "time %d moof offset %d want %d", entry.time, entry.moofOffset, match.moof.offset)
			c.Check(entry.trafNumber == uint64(match.trafNo), "time %d traf number %d want %d", entry.time, entry.trafNumber, match.trafNo)
			c.Check(entry.trunNumber == uint64(match.runNo), "time %d trun number %d want %d", entry.time, entry.trunNumber, match.runNo)
			c.Check(entry.sampleNum == uint64(match.sample), "time %d sample number %d want %d", entry.time, entry.sampleNum, match.sample)
			c.Check(bytes.Contains(w.buf[match.offset:match.offset+match.size], []byte{0x65, 0x88, 0xFF, match.mark}), "indexed payload mark %x not found", match.mark)
		}

		// Width selection: with 3 entries the numbers fit a single byte.
		c.Check(tfra.lengths&0x3F == 0, "length sizes %06x want all one byte", tfra.lengths)

		// No key frame -> no fabricated tfra for that video track.
		m2, w2 := newInterleaveMuxer(t, true)
		nov := m2.AddVideoTrack(MP4_CODEC_H264)
		_ = nov
		if err := m2.Write(nov, videoSample(false, 0x50, 10), 0, 0); err != nil {
			t.Fatalf("non-key video write: %v", err)
		}
		if err := m2.WriteTrailer(); err != nil {
			t.Fatalf("trailer non-key: %v", err)
		}
		tops2, err := parseTop(w2.buf)
		c.Check(err == nil, "top parse non-key: %v", err)
		tfras2, err := parseTfras(w2.buf, tops2)
		c.Check(err == nil, "tfra parse non-key: %v", err)
		c.Check(len(tfras2) == 0, "video track without key frames must not get a tfra, got %d", len(tfras2))

		// Wide numbering: more than 255 runs and several key frames so the
		// sample/trun fields need 2 bytes.
		m3, w3 := newInterleaveMuxer(t, true)
		v3 := m3.AddVideoTrack(MP4_CODEC_H264)
		a3 := m3.AddAudioTrack(MP4_CODEC_G711A, WithAudioSampleRate(8000), WithAudioChannelCount(1), WithAudioSampleBits(8))
		// 300 video key frames separated by audio samples: every video sample
		// is its own run, so the trun number needs two bytes, and a key frame
		// sits at the end of the group.
		for i := 0; i < 300; i++ {
			mark := byte(0x01 + i%200)
			if err := m3.Write(v3, videoSample(true, mark, 0), uint64(i*20), uint64(i*20)); err != nil {
				t.Fatalf("wide video: %v", err)
			}
			if err := m3.Write(a3, audioSample(0xc0, 2), uint64(i*20+10), uint64(i*20+10)); err != nil {
				t.Fatalf("wide audio: %v", err)
			}
		}
		if err := m3.WriteTrailer(); err != nil {
			t.Fatalf("wide trailer: %v", err)
		}
		tops3, err := parseTop(w3.buf)
		c.Check(err == nil, "top parse wide: %v", err)
		tfras3, err := parseTfras(w3.buf, tops3)
		c.Check(err == nil, "tfra parse wide: %v", err)
		if len(tfras3) != 1 {
			t.Fatalf("wide: want one tfra, got %d", len(tfras3))
			return
		}
		c.Check(tfras3[0].trackId == v3, "wide tfra track")
		c.Check(len(tfras3[0].entries) == 300, "wide key entries %d want 300", len(tfras3[0].entries))
		c.Check(int((tfras3[0].lengths>>2)&3)+1 == 2, "trun field width should be 2 for 300 runs, lengths=%06x", tfras3[0].lengths)
		c.Check(int(tfras3[0].lengths&3)+1 == 1, "sample field width should stay 1, lengths=%06x", tfras3[0].lengths)
		c.Check(tfras3[0].entries[0].trunNumber == 1 && tfras3[0].entries[0].sampleNum == 1, "wide first entry %+v", tfras3[0].entries[0])
		last := tfras3[0].entries[len(tfras3[0].entries)-1]
		c.Check(last.trunNumber == 300 && last.sampleNum == 1, "wide last entry %+v", last)
		// Cross check one wide coordinate against the real moof layout.
		moofs3, err := parseMoofs(w3.buf, tops3)
		c.Check(err == nil, "wide moof parse: %v", err)
		var vRun *testRun
		for _, moof := range moofs3 {
			for _, traf := range moof.trafs {
				if traf.trackId != v3 {
					continue
				}
				for ri := range traf.runs {
					run := &traf.runs[ri]
					if ri+1 == 300 {
						vRun = run
					}
				}
			}
		}
		c.Check(vRun != nil, "wide: trun 300 not found in moof")
		if vRun != nil && len(vRun.samples) == 1 {
			sample := vRun.samples[0]
			c.Check(sample.offset+int(sample.size) <= len(w3.buf), "wide indexed payload in range")
			// Every video sample is followed by an audio sample, so video
			// samples of the wide scenario are never adjacent and the kind
			// byte of the key sample sits right at the end of its payload.
			endByte := w3.buf[sample.offset+int(sample.size)-1]
			c.Check(endByte == byte(1+299%200), "wide sample 300 payload mark %02x", endByte)
		}
	})
}

// TestInterleaveDemuxRoundTrip is a helper style check: the original
// MovDemuxer must read back the interleaved file with unchanged payloads and
// timestamps.
func TestInterleaveDemuxRoundTrip(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		m, w := newInterleaveMuxer(t, true)
		a := m.AddAudioTrack(MP4_CODEC_G711A, WithAudioSampleRate(8000), WithAudioChannelCount(1), WithAudioSampleBits(8))
		b := m.AddAudioTrack(MP4_CODEC_G711A, WithAudioSampleRate(8000), WithAudioChannelCount(1), WithAudioSampleBits(8))
		writes := []writeSample{
			{track: a, pts: 0, dts: 0, data: audioSample(0xa0, 3)},
			{track: b, pts: 20, dts: 20, data: audioSample(0xb0, 2)},
			{track: a, pts: 40, dts: 40, data: audioSample(0xa1, 5)},
			{track: b, pts: 60, dts: 60, data: audioSample(0xb1, 4)},
		}
		for _, s := range writes {
			if err := m.Write(s.track, s.data, s.pts, s.dts); err != nil {
				t.Fatalf("write: %v", err)
			}
		}
		if err := m.FlushFragment(); err != nil {
			t.Fatalf("flush: %v", err)
		}
		// Second fragment: video and audio to exercise the demuxer's tfdt
		// anchored start after a physical interleaved boundary.
		if err := m.Write(a, audioSample(0xa2, 3), 85, 80); err != nil {
			t.Fatalf("write 2: %v", err)
		}
		if err := m.Write(a, audioSample(0xa3, 4), 120, 120); err != nil {
			t.Fatalf("write 3: %v", err)
		}
		if err := m.WriteTrailer(); err != nil {
			t.Fatalf("trailer: %v", err)
		}

		d := CreateMp4Demuxer(&boxReader{buf: w.buf})
		infos, err := d.ReadHead()
		c.Check(err == nil, "demux ReadHead: %v", err)
		c.Check(len(infos) == 2, "demux tracks %d want 2", len(infos))
		payloads := map[uint32][][]byte{}
		ptsMap := map[uint32][]uint64{}
		count := 0
		for {
			pkt, err := d.ReadPacket()
			if err == io.EOF {
				break
			}
			c.Check(err == nil, "ReadPacket: %v", err)
			if err != nil {
				break
			}
			count++
			payloads[uint32(pkt.TrackId)] = append(payloads[uint32(pkt.TrackId)], pkt.Data)
			ptsMap[uint32(pkt.TrackId)] = append(ptsMap[uint32(pkt.TrackId)], pkt.Pts)
		}
		c.Check(count == len(writes)+2, "demux samples %d want %d", count, len(writes)+2)
		wantA := [][]byte{audioSample(0xa0, 3), audioSample(0xa1, 5), audioSample(0xa2, 3), audioSample(0xa3, 4)}
		wantB := [][]byte{audioSample(0xb0, 2), audioSample(0xb1, 4)}
		c.Check(fmt.Sprint(payloads[a]) == fmt.Sprint(wantA), "track a payloads %v", payloads[a])
		c.Check(fmt.Sprint(payloads[b]) == fmt.Sprint(wantB), "track b payloads %v", payloads[b])
		c.Check(fmt.Sprint(ptsMap[a]) == "[0 40 85 120]", "track a pts %v", ptsMap[a])
		c.Check(fmt.Sprint(ptsMap[b]) == "[20 60]", "track b pts %v", ptsMap[b])
	})
}

// TestInterleaveOptionValidation checks the construction errors of the new
// option.
func TestInterleaveOptionValidation(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		w := new(boxWriter)
		_, err := CreateMp4Muxer(w, WithFragmentInterleave())
		c.Check(err != nil, "interleave without fragment flag must fail")
		_, err = CreateMp4Muxer(w, WithFragmentInterleave(), WithMp4Flag(MP4_FLAG_DASH))
		c.Check(err != nil, "interleave with DASH must fail")
		_, err = CreateMp4Muxer(w, WithFragmentInterleave(), WithMp4Flag(MP4_FLAG_DASH), WithMp4Flag(MP4_FLAG_FRAGMENT))
		c.Check(err != nil, "interleave with DASH+FRAGMENT must fail")
		c.Check(len(w.buf) == 0, "failed construction wrote %d bytes", len(w.buf))
	})
}
