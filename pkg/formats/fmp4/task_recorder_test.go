package fmp4_test

import (
	"bytes"
	"encoding/binary"
	"errors"
	"fmt"
	"io"
	"math"
	"testing"

	"github.com/bluenviron/mediacommon/v2/pkg/codecs/mpeg4audio"
	"github.com/bluenviron/mediacommon/v2/pkg/formats/fmp4"
	"github.com/bluenviron/mediacommon/v2/pkg/formats/fmp4/seekablebuffer"
	"github.com/bluenviron/mediacommon/v2/pkg/formats/mp4/codecs"
	"github.com/bluenviron/mediacommon/v2/task_support/taskcheck"
)

var recTestSPS = []byte{
	0x67, 0x42, 0xc0, 0x28, 0xd9, 0x00, 0x78, 0x02,
	0x27, 0xe5, 0x84, 0x00, 0x00, 0x03, 0x00, 0x04,
	0x00, 0x00, 0x03, 0x00, 0xf0, 0x3c, 0x60, 0xc9,
	0x20,
}

func recTestInit() *fmp4.Init {
	return &fmp4.Init{Tracks: []*fmp4.InitTrack{
		{
			ID:        1,
			TimeScale: 90000,
			Codec:     &codecs.H264{SPS: recTestSPS, PPS: []byte{0x08}},
		},
		{
			ID:        2,
			TimeScale: 48000,
			Codec: &codecs.MPEG4Audio{Config: mpeg4audio.AudioSpecificConfig{
				Type:          2,
				SampleRate:    48000,
				ChannelConfig: 2,
			}},
		},
	}}
}

func recAudioOnlyInit() *fmp4.Init {
	return &fmp4.Init{Tracks: []*fmp4.InitTrack{
		{
			ID:        5,
			TimeScale: 48000,
			Codec: &codecs.MPEG4Audio{Config: mpeg4audio.AudioSpecificConfig{
				Type:          2,
				SampleRate:    48000,
				ChannelConfig: 2,
			}},
		},
	}}
}

func recVideoOnlyInit() *fmp4.Init {
	return &fmp4.Init{Tracks: []*fmp4.InitTrack{
		{
			ID:        7,
			TimeScale: 90000,
			Codec:     &codecs.H264{SPS: recTestSPS, PPS: []byte{0x08}},
		},
	}}
}

// memFile is an in-memory RecordingFile with instrumentation and fault injection.
type memFile struct {
	data []byte
	pos  int64

	seekErr     error
	writeErr    error
	syncErr     error
	truncateErr error
	shortWrite  bool
	forbidReads [][2]int64

	ops []recOp
}

type recOp struct {
	op   string
	pos  int64
	size int64
}

func (f *memFile) Read(p []byte) (int, error) {
	start := f.pos
	end := start + int64(len(p))
	for _, r := range f.forbidReads {
		if start < r[1] && end > r[0] {
			return 0, fmt.Errorf("read of forbidden range [%d,%d)", start, end)
		}
	}
	if start >= int64(len(f.data)) {
		return 0, io.EOF
	}
	n := copy(p, f.data[start:])
	f.pos += int64(n)
	f.ops = append(f.ops, recOp{op: "read", pos: start})
	return n, nil
}

func (f *memFile) Write(p []byte) (int, error) {
	f.ops = append(f.ops, recOp{op: "write", pos: f.pos, size: int64(len(f.data))})
	if f.writeErr != nil {
		return 0, f.writeErr
	}
	if f.shortWrite {
		n := len(p) / 2
		f.writeAt(p[:n])
		return n, nil
	}
	f.writeAt(p)
	return len(p), nil
}

func (f *memFile) writeAt(p []byte) {
	end := f.pos + int64(len(p))
	if end > int64(len(f.data)) {
		data := make([]byte, end)
		copy(data, f.data)
		f.data = data
	}
	copy(f.data[f.pos:], p)
	f.pos = end
}

func (f *memFile) Seek(offset int64, whence int) (int64, error) {
	if f.seekErr != nil {
		return 0, f.seekErr
	}
	var pos int64
	switch whence {
	case io.SeekStart:
		pos = offset
	case io.SeekCurrent:
		pos = f.pos + offset
	case io.SeekEnd:
		pos = int64(len(f.data)) + offset
	}
	if pos < 0 {
		return 0, fmt.Errorf("negative position")
	}
	f.ops = append(f.ops, recOp{op: "seek", pos: pos})
	f.pos = pos
	return pos, nil
}

func (f *memFile) Truncate(size int64) error {
	f.ops = append(f.ops, recOp{op: "truncate", pos: size})
	if f.truncateErr != nil {
		return f.truncateErr
	}
	if size < int64(len(f.data)) {
		f.data = f.data[:size]
	} else if size > int64(len(f.data)) {
		data := make([]byte, size)
		copy(data, f.data)
		f.data = data
	}
	return nil
}

func (f *memFile) Sync() error {
	f.ops = append(f.ops, recOp{op: "sync", pos: f.pos})
	return f.syncErr
}

func countOps(ops []recOp, op string) int {
	n := 0
	for _, o := range ops {
		if o.op == op {
			n++
		}
	}
	return n
}

// independent box-boundary reader used by the tests.

type recBox struct {
	typ   string
	start int
	size  int
}

func walkBoxes(data []byte, start int, end int) []recBox {
	var out []recBox
	pos := start
	for pos+8 <= end {
		size := int(binary.BigEndian.Uint32(data[pos:]))
		if size < 8 || pos+size > end {
			break
		}
		out = append(out, recBox{typ: string(data[pos+4 : pos+8]), start: pos, size: size})
		pos += size
	}
	return out
}

func childBox(data []byte, parent recBox, typ string, n int) recBox {
	count := 0
	for _, b := range walkBoxes(data, parent.start+8, parent.start+parent.size) {
		if b.typ == typ {
			if count == n {
				return b
			}
			count++
		}
	}
	return recBox{start: -1}
}

type recTraf struct {
	trackID   uint32
	baseTime  uint64
	dataOff   int32
	durations []uint32
	sizes     []uint32
	cts       []int32
	nonSync   []bool
}

type recGroup struct {
	seq       uint32
	trafs     []recTraf
	mdatStart int
	mdatEnd   int
}

func parseGroup(data []byte, moofStart int) recGroup {
	moofSize := int(binary.BigEndian.Uint32(data[moofStart:]))
	g := recGroup{}

	for _, b := range walkBoxes(data, moofStart+8, moofStart+moofSize) {
		switch b.typ {
		case "mfhd":
			g.seq = binary.BigEndian.Uint32(data[b.start+12:])

		case "traf":
			tr := recTraf{}
			for _, cb := range walkBoxes(data, b.start+8, b.start+b.size) {
				switch cb.typ {
				case "tfhd":
					tr.trackID = binary.BigEndian.Uint32(data[cb.start+12:])
				case "tfdt":
					tr.baseTime = binary.BigEndian.Uint64(data[cb.start+12:])
				case "trun":
					parseTestTrun(data, cb.start, &tr)
				}
			}
			g.trafs = append(g.trafs, tr)
		}
	}

	mdatStart := moofStart + moofSize
	g.mdatStart = mdatStart + 8
	g.mdatEnd = mdatStart + int(binary.BigEndian.Uint32(data[mdatStart:]))
	return g
}

func parseTestTrun(data []byte, start int, tr *recTraf) {
	flags := uint32(data[start+9])<<16 | uint32(data[start+10])<<8 | uint32(data[start+11])
	count := binary.BigEndian.Uint32(data[start+12:])
	pos := start + 16
	if flags&0x01 != 0 {
		tr.dataOff = int32(binary.BigEndian.Uint32(data[pos:])) //nolint:gosec
		pos += 4
	}
	for i := uint32(0); i < count; i++ {
		var dur, size, sflags uint32
		var cts int32
		if flags&0x100 != 0 {
			dur = binary.BigEndian.Uint32(data[pos:])
			pos += 4
		}
		if flags&0x200 != 0 {
			size = binary.BigEndian.Uint32(data[pos:])
			pos += 4
		}
		if flags&0x400 != 0 {
			sflags = binary.BigEndian.Uint32(data[pos:])
			pos += 4
		}
		if flags&0x800 != 0 {
			cts = int32(binary.BigEndian.Uint32(data[pos:])) //nolint:gosec
			pos += 4
		}
		tr.durations = append(tr.durations, dur)
		tr.sizes = append(tr.sizes, size)
		tr.cts = append(tr.cts, cts)
		tr.nonSync = append(tr.nonSync, sflags&(1<<16) != 0)
	}
}

func parseGroups(data []byte, initLen int) []recGroup {
	var groups []recGroup
	pos := initLen
	for pos < len(data) {
		g := parseGroup(data, pos)
		groups = append(groups, g)
		pos = g.mdatEnd
	}
	return groups
}

func nthGroupStart(data []byte, initLen int, n int) int {
	pos := initLen
	for i := 0; i < n; i++ {
		moofSize := int(binary.BigEndian.Uint32(data[pos:]))
		mdatStart := pos + moofSize
		pos = mdatStart + int(binary.BigEndian.Uint32(data[mdatStart:]))
	}
	return pos
}

func mustMarshalInit(t *testing.T, init *fmp4.Init) []byte {
	t.Helper()
	var buf seekablebuffer.Buffer
	err := init.Marshal(&buf)
	if err != nil {
		t.Fatalf("marshal init: %v", err)
	}
	return buf.Bytes()
}

func mustOpenRecorder(c *taskcheck.C, f *memFile, init *fmp4.Init) *fmp4.Recorder {
	r, err := fmp4.OpenRecorder(f, init)
	c.Check(err == nil, "OpenRecorder: %v", err)
	return r
}

func mustWrite(c *taskcheck.C, r *fmp4.Recorder, trackID int, dts uint64, s *fmp4.Sample) {
	err := r.WriteSample(trackID, dts, s)
	c.Check(err == nil, "WriteSample(%d, %d): %v", trackID, dts, err)
}

func mustCommit(c *taskcheck.C, r *fmp4.Recorder) {
	err := r.Commit()
	c.Check(err == nil, "Commit: %v", err)
}

func concat(parts ...[]byte) []byte {
	return bytes.Join(parts, nil)
}

func TestRecorderRecovery(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		init := recTestInit()
		initBytes := mustMarshalInit(t, init)

		f := &memFile{}
		r := mustOpenRecorder(c, f, init)
		c.Check(bytes.Equal(f.data, initBytes), "empty file gets the init segment")
		c.Check(countOps(f.ops, "sync") == 1, "init segment is synced")
		c.Check(f.pos == int64(len(f.data)), "cursor at end after init")

		// reopening a file that contains only the init segment works.
		fInit := &memFile{data: append([]byte(nil), f.data...)}
		rInit := mustOpenRecorder(c, fInit, init)
		c.Check(fInit.pos == int64(len(fInit.data)), "init-only file: cursor at end")
		c.Check(countOps(fInit.ops, "truncate") == 0, "init-only file: no truncation")
		mustWrite(c, rInit, 1, 0, &fmp4.Sample{Duration: 3000, Payload: []byte{0x77}})
		mustCommit(c, rInit)
		c.Check(parseGroups(fInit.data, len(initBytes))[0].seq == 1,
			"init-only file: sequence restarts from 1")

		// session 1, commit 1: two tracks, DTS beyond 32 bits, negative CTS.
		dts1 := uint64(1)<<32 + 5
		p1 := []byte{0, 0, 0, 4, 0x65, 0x88}
		p2 := []byte{0x21, 0x22}
		mustWrite(c, r, 1, dts1, &fmp4.Sample{Duration: 3000, PTSOffset: -300, Payload: p1})
		mustWrite(c, r, 2, 7, &fmp4.Sample{Duration: 1024, Payload: p2})
		mustCommit(c, r)
		end1 := dts1 + 3000
		end2 := uint64(7 + 1024)

		// session 1, commit 2: single sample, single track.
		p3 := []byte{0, 0, 0, 3, 0x41}
		mustWrite(c, r, 1, end1, &fmp4.Sample{Duration: 1500, Payload: p3})
		mustCommit(c, r)
		end1 += 1500

		// reopen #1: recover state from the file.
		f2 := &memFile{data: append([]byte(nil), f.data...)}
		r = mustOpenRecorder(c, f2, init)
		c.Check(bytes.Equal(f2.data, f.data), "clean recovery keeps all bytes")
		c.Check(f2.pos == int64(len(f2.data)), "cursor at valid end after recovery")
		c.Check(countOps(f2.ops, "write") == 0, "clean recovery does not write")
		c.Check(countOps(f2.ops, "truncate") == 0, "clean recovery does not truncate")

		err := r.WriteSample(1, end1+1, &fmp4.Sample{Duration: 3000, Payload: p1})
		c.Check(err != nil, "recovered track 1 end is enforced")
		err = r.WriteSample(2, end2+1, &fmp4.Sample{Duration: 1024, Payload: p2})
		c.Check(err != nil, "recovered track 2 end is enforced")

		p4 := []byte{0, 0, 0, 2, 0x65, 0x99}
		p5 := []byte{0x31}
		mustWrite(c, r, 2, end2, &fmp4.Sample{Duration: 2048, Payload: p5})
		mustWrite(c, r, 1, end1, &fmp4.Sample{Duration: 3000, PTSOffset: 512, Payload: p4})
		mustCommit(c, r)
		end1 += 3000
		end2 += 2048

		// reopen #2: second recovery round.
		f3 := &memFile{data: append([]byte(nil), f2.data...)}
		r = mustOpenRecorder(c, f3, init)

		p6 := []byte{0, 0, 0, 5, 0x65, 0xAA}
		p7 := []byte{0x32, 0x33}
		mustWrite(c, r, 1, end1, &fmp4.Sample{Duration: 3000, IsNonSyncSample: true, Payload: p6})
		mustWrite(c, r, 2, end2, &fmp4.Sample{Duration: 1024, Payload: p7})
		mustCommit(c, r)

		final := append([]byte(nil), f3.data...)
		end1BeforeLast := end1
		end2BeforeLast := end2
		end1 += 3000
		end2 += 1024
		_ = end1
		_ = end2

		// independent parse of the file: box boundaries, tfdt/trun, mdat samples.
		groups := parseGroups(final, len(initBytes))
		c.Check(len(groups) == 4, "expected 4 groups, got %d", len(groups))
		if len(groups) == 4 {
			c.Check(groups[0].seq == 1 && groups[1].seq == 2 &&
				groups[2].seq == 3 && groups[3].seq == 4,
				"mfhd sequence numbers: %d %d %d %d",
				groups[0].seq, groups[1].seq, groups[2].seq, groups[3].seq)

			g := groups[0]
			c.Check(len(g.trafs) == 2, "group 1 traf count: %d", len(g.trafs))
			if len(g.trafs) == 2 {
				c.Check(g.trafs[0].trackID == 1 && g.trafs[1].trackID == 2,
					"traf order follows init: %d %d", g.trafs[0].trackID, g.trafs[1].trackID)
				c.Check(g.trafs[0].baseTime == dts1, "tfdt beyond 32 bits: %d", g.trafs[0].baseTime)
				c.Check(g.trafs[1].baseTime == 7, "tfdt of track 2: %d", g.trafs[1].baseTime)
				c.Check(len(g.trafs[0].cts) == 1 && g.trafs[0].cts[0] == -300,
					"negative CTS preserved: %v", g.trafs[0].cts)
			}
			c.Check(bytes.Equal(final[g.mdatStart:g.mdatEnd], concat(p1, p2)), "group 1 mdat samples")

			g = groups[1]
			c.Check(len(g.trafs) == 1, "group 2 has a single traf")
			if len(g.trafs) == 1 {
				c.Check(g.trafs[0].trackID == 1, "group 2 track: %d", g.trafs[0].trackID)
				c.Check(g.trafs[0].baseTime == dts1+3000, "group 2 tfdt: %d", g.trafs[0].baseTime)
				c.Check(len(g.trafs[0].durations) == 1 && g.trafs[0].durations[0] == 1500,
					"single sample commit: %v", g.trafs[0].durations)
			}
			c.Check(bytes.Equal(final[g.mdatStart:g.mdatEnd], p3), "group 2 mdat samples")

			g = groups[2]
			c.Check(len(g.trafs) == 2, "group 3 traf count: %d", len(g.trafs))
			if len(g.trafs) == 2 {
				c.Check(g.trafs[0].trackID == 1 && g.trafs[1].trackID == 2,
					"group 3 traf order follows init: %d %d", g.trafs[0].trackID, g.trafs[1].trackID)
				c.Check(g.trafs[0].baseTime == dts1+4500, "group 3 tfdt 1: %d", g.trafs[0].baseTime)
				c.Check(g.trafs[1].baseTime == 1031, "group 3 tfdt 2: %d", g.trafs[1].baseTime)
				c.Check(len(g.trafs[0].cts) == 1 && g.trafs[0].cts[0] == 512,
					"positive CTS: %v", g.trafs[0].cts)
			}
			c.Check(bytes.Equal(final[g.mdatStart:g.mdatEnd], concat(p4, p5)), "group 3 mdat samples")

			g = groups[3]
			c.Check(len(g.trafs) == 2, "group 4 traf count: %d", len(g.trafs))
			if len(g.trafs) == 2 {
				c.Check(len(g.trafs[0].nonSync) == 1 && g.trafs[0].nonSync[0],
					"non-sync flag preserved: %v", g.trafs[0].nonSync)
				c.Check(g.trafs[0].baseTime == end1BeforeLast, "group 4 tfdt 1: %d", g.trafs[0].baseTime)
				c.Check(g.trafs[1].baseTime == end2BeforeLast, "group 4 tfdt 2: %d", g.trafs[1].baseTime)
			}
			c.Check(bytes.Equal(final[g.mdatStart:g.mdatEnd], concat(p6, p7)), "group 4 mdat samples")
		}

		// truncate the last group at every possible byte position and verify
		// rollback point, preserved bytes, next sequence number and track ends.
		lastGroupStart := nthGroupStart(final, len(initBytes), 3)
		for cut := lastGroupStart; cut < len(final); cut++ {
			fc := &memFile{data: append([]byte(nil), final[:cut]...)}
			rc, err := fmp4.OpenRecorder(fc, init)
			c.Check(err == nil, "cut %d: open: %v", cut, err)
			if err != nil {
				continue
			}

			expectedTruncs := 1
			expectedSyncs := 1
			if cut == lastGroupStart {
				expectedTruncs = 0
				expectedSyncs = 0
			}
			c.Check(len(fc.data) == lastGroupStart,
				"cut %d: truncated to %d, got %d", cut, lastGroupStart, len(fc.data))
			c.Check(bytes.Equal(fc.data, final[:lastGroupStart]), "cut %d: old bytes preserved", cut)
			c.Check(countOps(fc.ops, "truncate") == expectedTruncs, "cut %d: truncations", cut)
			c.Check(countOps(fc.ops, "sync") == expectedSyncs, "cut %d: syncs", cut)
			c.Check(fc.pos == int64(lastGroupStart), "cut %d: cursor at valid end", cut)

			err = rc.WriteSample(1, end1BeforeLast+1, &fmp4.Sample{Duration: 3000, Payload: p6})
			c.Check(err != nil, "cut %d: stale end rejected", cut)
			mustWrite(c, rc, 2, end2BeforeLast, &fmp4.Sample{Duration: 1024, Payload: p7})
			mustWrite(c, rc, 1, end1BeforeLast, &fmp4.Sample{Duration: 3000, Payload: p6})
			mustCommit(c, rc)

			gs := parseGroups(fc.data, len(initBytes))
			c.Check(len(gs) == 4, "cut %d: group count %d", cut, len(gs))
			if len(gs) == 4 {
				c.Check(gs[3].seq == 4, "cut %d: next sequence number is 4, got %d", cut, gs[3].seq)
				if len(gs[3].trafs) == 2 {
					c.Check(gs[3].trafs[0].baseTime == end1BeforeLast,
						"cut %d: track 1 end recovered", cut)
					c.Check(gs[3].trafs[1].baseTime == end2BeforeLast,
						"cut %d: track 2 end recovered", cut)
				}
			}
			c.Check(bytes.Equal(fc.data[:lastGroupStart], final[:lastGroupStart]),
				"cut %d: complete groups untouched after commit", cut)
		}
	})
}

func TestRecorderTimeline(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		init := recTestInit()
		initBytes := mustMarshalInit(t, init)

		f := &memFile{}
		r := mustOpenRecorder(c, f, init)

		// empty commit: no I/O, no sequence number consumed.
		opsBefore := len(f.ops)
		mustCommit(c, r)
		c.Check(len(f.ops) == opsBefore, "empty commit performs no I/O")
		c.Check(len(f.data) == len(initBytes), "empty commit writes nothing")

		// invalid track IDs and samples are rejected.
		err := r.WriteSample(9, 0, &fmp4.Sample{Duration: 1, Payload: []byte{1}})
		c.Check(err != nil, "unknown track ID rejected")
		err = r.WriteSample(1, 0, &fmp4.Sample{Duration: 0, Payload: []byte{1}})
		c.Check(err != nil, "zero duration rejected")
		err = r.WriteSample(1, 0, &fmp4.Sample{Duration: 1})
		c.Check(err != nil, "empty payload rejected")
		err = r.WriteSample(1, 0, nil)
		c.Check(err != nil, "nil sample rejected")
		err = r.WriteSample(2, math.MaxUint64, &fmp4.Sample{Duration: 2, Payload: []byte{1}})
		c.Check(err != nil, "overflowing DTS + duration rejected")

		// the first sample of a track can start from any DTS.
		opsBefore = len(f.ops)
		mustWrite(c, r, 1, 40000, &fmp4.Sample{Duration: 2000, PTSOffset: -100, Payload: []byte{0x10}})
		c.Check(len(f.ops) == opsBefore, "WriteSample only enqueues")
		// following samples must start at the end of the previous one.
		err = r.WriteSample(1, 42001, &fmp4.Sample{Duration: 2000, Payload: []byte{0x11}})
		c.Check(err != nil, "DTS gap rejected")
		// a rejection leaves queue and end unchanged.
		mustWrite(c, r, 1, 42000, &fmp4.Sample{Duration: 2000, PTSOffset: 100, Payload: []byte{0x11}})
		mustCommit(c, r)

		groups := parseGroups(f.data, len(initBytes))
		c.Check(len(groups) == 1 && groups[0].seq == 1, "first commit gets sequence number 1")
		if len(groups) == 1 {
			c.Check(len(groups[0].trafs) == 1, "only tracks with samples are written")
			if len(groups[0].trafs) == 1 {
				tr := groups[0].trafs[0]
				c.Check(tr.baseTime == 40000, "tfdt is the first DTS: %d", tr.baseTime)
				c.Check(len(tr.durations) == 2, "rejected sample was not queued: %d", len(tr.durations))
				if len(tr.cts) == 2 {
					c.Check(tr.cts[0] == -100 && tr.cts[1] == 100, "signed CTS: %v", tr.cts)
				}
				if len(tr.durations) == 2 {
					c.Check(tr.durations[0] == 2000 && tr.durations[1] == 2000,
						"durations: %v", tr.durations)
				}
			}
		}

		// continuity includes committed samples.
		err = r.WriteSample(1, 12345, &fmp4.Sample{Duration: 1, Payload: []byte{1}})
		c.Check(err != nil, "committed end enforced")
		mustWrite(c, r, 1, 44000, &fmp4.Sample{Duration: 1000, Payload: []byte{0x12}})
		// tracks without samples do not advance: first sample can be anywhere.
		mustWrite(c, r, 2, 999, &fmp4.Sample{Duration: 1024, Payload: []byte{0x20}})
		mustCommit(c, r)

		groups = parseGroups(f.data, len(initBytes))
		c.Check(len(groups) == 2 && groups[1].seq == 2, "sequence number increments")
		if len(groups) == 2 && len(groups[1].trafs) == 2 {
			c.Check(groups[1].trafs[0].baseTime == 44000, "track 1 tfdt: %d", groups[1].trafs[0].baseTime)
			c.Check(groups[1].trafs[1].baseTime == 999, "track 2 tfdt: %d", groups[1].trafs[1].baseTime)
		}

		// the session owns an independent copy of sample payloads.
		payload := []byte{0x50, 0x51}
		mustWrite(c, r, 2, 2023, &fmp4.Sample{Duration: 1024, Payload: payload})
		payload[0] = 0xFF
		mustCommit(c, r)
		groups = parseGroups(f.data, len(initBytes))
		c.Check(len(groups) == 3, "groups after payload mutation: %d", len(groups))
		if len(groups) == 3 {
			g := groups[2]
			c.Check(bytes.Equal(f.data[g.mdatStart:g.mdatEnd], []byte{0x50, 0x51}),
				"queued payload is copied: %x", f.data[g.mdatStart:g.mdatEnd])
		}

		// supported combinations: single MPEG4Audio track, single H264 track.
		f2 := &memFile{}
		r2 := mustOpenRecorder(c, f2, recAudioOnlyInit())
		mustWrite(c, r2, 5, 0, &fmp4.Sample{Duration: 1024, Payload: []byte{0x30}})
		mustCommit(c, r2)
		groups = parseGroups(f2.data, len(mustMarshalInit(t, recAudioOnlyInit())))
		c.Check(len(groups) == 1 && len(groups[0].trafs) == 1 && groups[0].trafs[0].trackID == 5,
			"audio-only recording")

		f3 := &memFile{}
		r3 := mustOpenRecorder(c, f3, recVideoOnlyInit())
		mustWrite(c, r3, 7, 0, &fmp4.Sample{Duration: 3000, Payload: []byte{0x40}})
		mustCommit(c, r3)
		groups = parseGroups(f3.data, len(mustMarshalInit(t, recVideoOnlyInit())))
		c.Check(len(groups) == 1 && len(groups[0].trafs) == 1 && groups[0].trafs[0].trackID == 7,
			"video-only recording")
	})
}

func TestRecorderFailures(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		init := recTestInit()
		initBytes := mustMarshalInit(t, init)

		// build a valid file with two committed groups.
		buildFile := func() []byte {
			f := &memFile{}
			r, err := fmp4.OpenRecorder(f, init)
			if err != nil {
				t.Fatalf("open: %v", err)
			}
			err = r.WriteSample(1, 100, &fmp4.Sample{Duration: 3000, PTSOffset: -50, Payload: []byte{1, 2, 3}})
			if err != nil {
				t.Fatalf("write: %v", err)
			}
			err = r.WriteSample(2, 0, &fmp4.Sample{Duration: 1024, Payload: []byte{4, 5}})
			if err != nil {
				t.Fatalf("write: %v", err)
			}
			if err = r.Commit(); err != nil {
				t.Fatalf("commit: %v", err)
			}
			err = r.WriteSample(1, 3100, &fmp4.Sample{Duration: 3000, Payload: []byte{6}})
			if err != nil {
				t.Fatalf("write: %v", err)
			}
			err = r.WriteSample(2, 1024, &fmp4.Sample{Duration: 1024, Payload: []byte{7}})
			if err != nil {
				t.Fatalf("write: %v", err)
			}
			if err = r.Commit(); err != nil {
				t.Fatalf("commit: %v", err)
			}
			return f.data
		}
		base := buildFile()

		// recovery must not read historical payloads; commits must append
		// sequentially at the end of the file.
		groups := parseGroups(base, len(initBytes))
		var payloadRanges [][2]int64
		for _, g := range groups {
			payloadRanges = append(payloadRanges, [2]int64{int64(g.mdatStart), int64(g.mdatEnd)})
		}

		ff := &memFile{data: append([]byte(nil), base...), forbidReads: payloadRanges}
		r, err := fmp4.OpenRecorder(ff, init)
		c.Check(err == nil, "recovery without reading historical payloads: %v", err)
		c.Check(countOps(ff.ops, "write") == 0, "recovery performs no writes")
		c.Check(countOps(ff.ops, "truncate") == 0, "clean file is not truncated")

		ff.ops = nil
		endBefore := int64(len(ff.data))
		mustWrite(c, r, 1, 6100, &fmp4.Sample{Duration: 3000, Payload: []byte{8, 9}})
		mustCommit(c, r)
		c.Check(countOps(ff.ops, "write") == 1, "commit performs a single write: %v", ff.ops)
		c.Check(countOps(ff.ops, "sync") == 1, "commit syncs once")
		c.Check(countOps(ff.ops, "truncate") == 0, "commit does not truncate")
		for _, op := range ff.ops {
			if op.op == "write" {
				c.Check(op.pos == endBefore && op.size == endBefore,
					"commit appends at the end, no trun backfill: %+v", op)
			}
		}

		// read the committed parts back with the production Parts.Unmarshal.
		var decodedInit fmp4.Init
		err = decodedInit.Unmarshal(bytes.NewReader(ff.data[:len(initBytes)]))
		c.Check(err == nil, "init unmarshal: %v", err)
		c.Check(len(decodedInit.Tracks) == 2, "init tracks: %d", len(decodedInit.Tracks))

		var ps fmp4.Parts
		err = ps.Unmarshal(ff.data[len(initBytes):])
		c.Check(err == nil, "Parts.Unmarshal: %v", err)
		c.Check(len(ps) == 3, "parts: %d", len(ps))
		if len(ps) == 3 {
			c.Check(ps[0].SequenceNumber == 1 && ps[1].SequenceNumber == 2 && ps[2].SequenceNumber == 3,
				"sequence numbers: %d %d %d",
				ps[0].SequenceNumber, ps[1].SequenceNumber, ps[2].SequenceNumber)
			c.Check(len(ps[0].Tracks) == 2 && ps[0].Tracks[0].Samples[0].PTSOffset == -50,
				"negative CTS read back")
			c.Check(bytes.Equal(ps[0].Tracks[0].Samples[0].Payload, []byte{1, 2, 3}), "payload 1 read back")
			c.Check(bytes.Equal(ps[0].Tracks[1].Samples[0].Payload, []byte{4, 5}), "payload 2 read back")
			c.Check(ps[2].Tracks[0].BaseTime == 6100, "recovered base time: %d", ps[2].Tracks[0].BaseTime)
			c.Check(bytes.Equal(ps[2].Tracks[0].Samples[0].Payload, []byte{8, 9}), "payload 3 read back")
		}

		// complete but inconsistent groups must fail without truncation.
		topBoxes := walkBoxes(base, 0, len(base))
		c.Check(len(topBoxes) == 6, "top boxes: %d", len(topBoxes))
		if len(topBoxes) == 6 {
			moof2 := topBoxes[4]

			corrupted := []struct {
				name string
				mut  func(d []byte)
			}{
				{"non-consecutive sequence number", func(d []byte) {
					mfhd := childBox(d, moof2, "mfhd", 0)
					binary.BigEndian.PutUint32(d[mfhd.start+12:], 9)
				}},
				{"discontinuous decode time", func(d []byte) {
					traf := childBox(d, moof2, "traf", 0)
					tfdt := childBox(d, traf, "tfdt", 0)
					binary.BigEndian.PutUint64(d[tfdt.start+12:], 3101)
				}},
				{"unknown track", func(d []byte) {
					traf := childBox(d, moof2, "traf", 0)
					tfhd := childBox(d, traf, "tfhd", 0)
					binary.BigEndian.PutUint32(d[tfhd.start+12:], 77)
				}},
				{"duplicated track", func(d []byte) {
					traf := childBox(d, moof2, "traf", 1)
					tfhd := childBox(d, traf, "tfhd", 0)
					binary.BigEndian.PutUint32(d[tfhd.start+12:], 1)
				}},
				{"missing tfdt", func(d []byte) {
					traf := childBox(d, moof2, "traf", 0)
					tfdt := childBox(d, traf, "tfdt", 0)
					copy(d[tfdt.start+4:], "free")
				}},
				{"sample range not closing mdat", func(d []byte) {
					traf := childBox(d, moof2, "traf", 0)
					trun := childBox(d, traf, "trun", 0)
					flags := uint32(d[trun.start+9])<<16 | uint32(d[trun.start+10])<<8 | uint32(d[trun.start+11])
					off := trun.start + 16
					if flags&0x01 != 0 {
						off += 4 // data offset
					}
					off += 4 // first entry duration
					size := binary.BigEndian.Uint32(d[off:])
					binary.BigEndian.PutUint32(d[off:], size+1)
				}},
				{"unexpected box between groups", func(d []byte) {
					copy(d[moof2.start+4:], "free")
				}},
			}

			for _, ca := range corrupted {
				d := append([]byte(nil), base...)
				ca.mut(d)
				fc := &memFile{data: d}
				_, err := fmp4.OpenRecorder(fc, init)
				c.Check(err != nil, "%s: open must fail", ca.name)
				c.Check(bytes.Equal(fc.data, d), "%s: file untouched", ca.name)
				c.Check(countOps(fc.ops, "truncate") == 0, "%s: no truncation", ca.name)
				c.Check(countOps(fc.ops, "sync") == 0, "%s: no sync", ca.name)
			}
		}

		// init mismatch: file and cursor are left untouched.
		mismatched := []struct {
			name string
			init *fmp4.Init
		}{
			{"different timescale", func() *fmp4.Init {
				i := recTestInit()
				i.Tracks[0].TimeScale = 44100
				return i
			}()},
			{"different codec config", func() *fmp4.Init {
				i := recTestInit()
				i.Tracks[0].Codec = &codecs.H264{SPS: recTestSPS, PPS: []byte{0x09}}
				return i
			}()},
			{"different track order", &fmp4.Init{Tracks: []*fmp4.InitTrack{
				recTestInit().Tracks[1], recTestInit().Tracks[0],
			}}},
			{"audio only", recAudioOnlyInit()},
		}
		for _, ca := range mismatched {
			fc := &memFile{data: append([]byte(nil), base...), pos: 13}
			_, err := fmp4.OpenRecorder(fc, ca.init)
			c.Check(err != nil, "%s: open must fail", ca.name)
			c.Check(bytes.Equal(fc.data, base), "%s: file untouched", ca.name)
			c.Check(fc.pos == 13, "%s: cursor preserved, got %d", ca.name, fc.pos)
		}

		// an incomplete init segment is an error, not an empty file.
		for _, cut := range []int{10, len(initBytes) - 1} {
			fc := &memFile{data: append([]byte(nil), base[:cut]...)}
			_, err := fmp4.OpenRecorder(fc, init)
			c.Check(err != nil, "incomplete init (cut %d): open must fail", cut)
			c.Check(len(fc.data) == cut, "incomplete init (cut %d): file untouched", cut)
			c.Check(countOps(fc.ops, "write") == 0, "incomplete init (cut %d): nothing written", cut)
		}

		// invalid init configurations are rejected before any file I/O.
		badInits := []struct {
			name string
			init *fmp4.Init
		}{
			{"nil init", nil},
			{"no tracks", &fmp4.Init{}},
			{"zero track ID", &fmp4.Init{Tracks: []*fmp4.InitTrack{
				{ID: 0, TimeScale: 90000, Codec: &codecs.H264{SPS: recTestSPS, PPS: []byte{0x08}}},
			}}},
			{"duplicated track ID", &fmp4.Init{Tracks: []*fmp4.InitTrack{
				{ID: 1, TimeScale: 90000, Codec: &codecs.H264{SPS: recTestSPS, PPS: []byte{0x08}}},
				{ID: 1, TimeScale: 48000, Codec: &codecs.MPEG4Audio{Config: mpeg4audio.AudioSpecificConfig{
					Type: 2, SampleRate: 48000, ChannelConfig: 2,
				}}},
			}}},
			{"zero timescale", &fmp4.Init{Tracks: []*fmp4.InitTrack{
				{ID: 1, TimeScale: 0, Codec: &codecs.H264{SPS: recTestSPS, PPS: []byte{0x08}}},
			}}},
			{"two video tracks", &fmp4.Init{Tracks: []*fmp4.InitTrack{
				{ID: 1, TimeScale: 90000, Codec: &codecs.H264{SPS: recTestSPS, PPS: []byte{0x08}}},
				{ID: 2, TimeScale: 90000, Codec: &codecs.H264{SPS: recTestSPS, PPS: []byte{0x08}}},
			}}},
			{"unsupported codec", &fmp4.Init{Tracks: []*fmp4.InitTrack{
				{ID: 1, TimeScale: 90000, Codec: &codecs.H265{VPS: []byte{1}, SPS: []byte{2}, PPS: []byte{3}}},
			}}},
			{"incomplete codec", &fmp4.Init{Tracks: []*fmp4.InitTrack{
				{ID: 1, TimeScale: 90000, Codec: &codecs.H264{}},
			}}},
		}
		for _, ca := range badInits {
			fc := &memFile{}
			_, err := fmp4.OpenRecorder(fc, ca.init)
			c.Check(err != nil, "%s: open must fail", ca.name)
			c.Check(len(fc.data) == 0, "%s: file untouched", ca.name)
			c.Check(len(fc.ops) == 0, "%s: no file I/O", ca.name)
		}

		// short write.
		errTest := errors.New("injected error")
		fc := &memFile{}
		rc := mustOpenRecorder(c, fc, init)
		fc.shortWrite = true
		mustWrite(c, rc, 1, 0, &fmp4.Sample{Duration: 3000, Payload: []byte{1}})
		err = rc.Commit()
		c.Check(errors.Is(err, io.ErrShortWrite), "short write reported: %v", err)
		err = rc.WriteSample(1, 3000, &fmp4.Sample{Duration: 1, Payload: []byte{1}})
		c.Check(errors.Is(err, io.ErrShortWrite), "session terminal after short write: %v", err)
		err = rc.Commit()
		c.Check(errors.Is(err, io.ErrShortWrite), "commit terminal after short write: %v", err)
		fc.ops = nil
		_ = rc.WriteSample(1, 3000, &fmp4.Sample{Duration: 1, Payload: []byte{1}})
		_ = rc.Commit()
		c.Check(len(fc.ops) == 0, "terminal session does not touch the file")

		// sync failure.
		fc = &memFile{}
		rc = mustOpenRecorder(c, fc, init)
		fc.syncErr = errTest
		mustWrite(c, rc, 1, 0, &fmp4.Sample{Duration: 3000, Payload: []byte{1}})
		err = rc.Commit()
		c.Check(errors.Is(err, errTest), "sync failure reported: %v", err)
		err = rc.WriteSample(1, 3000, &fmp4.Sample{Duration: 1, Payload: []byte{1}})
		c.Check(errors.Is(err, errTest), "session terminal after sync failure: %v", err)
		err = rc.Commit()
		c.Check(errors.Is(err, errTest), "commit terminal after sync failure: %v", err)
		fc.ops = nil
		_ = rc.WriteSample(1, 3000, &fmp4.Sample{Duration: 1, Payload: []byte{1}})
		_ = rc.Commit()
		c.Check(len(fc.ops) == 0, "terminal session does not touch the file after sync failure")

		// write failure.
		fc = &memFile{}
		rc = mustOpenRecorder(c, fc, init)
		fc.writeErr = errTest
		mustWrite(c, rc, 1, 0, &fmp4.Sample{Duration: 3000, Payload: []byte{1}})
		err = rc.Commit()
		c.Check(errors.Is(err, errTest), "write failure reported: %v", err)
		err = rc.WriteSample(1, 3000, &fmp4.Sample{Duration: 1, Payload: []byte{1}})
		c.Check(errors.Is(err, errTest), "session terminal after write failure: %v", err)

		// init write failure on an empty file.
		fc = &memFile{shortWrite: true}
		_, err = fmp4.OpenRecorder(fc, init)
		c.Check(errors.Is(err, io.ErrShortWrite), "init short write: %v", err)

		// seek failure.
		fc = &memFile{seekErr: errTest}
		_, err = fmp4.OpenRecorder(fc, init)
		c.Check(errors.Is(err, errTest), "seek failure: %v", err)

		// truncate failure during tail rollback.
		truncated := append([]byte(nil), base[:len(base)-3]...)
		fc = &memFile{data: truncated, truncateErr: errTest}
		_, err = fmp4.OpenRecorder(fc, init)
		c.Check(errors.Is(err, errTest), "truncate failure: %v", err)

		// sync failure during tail rollback.
		fc = &memFile{data: append([]byte(nil), base[:len(base)-3]...), syncErr: errTest}
		_, err = fmp4.OpenRecorder(fc, init)
		c.Check(errors.Is(err, errTest), "sync failure during rollback: %v", err)
	})
}
