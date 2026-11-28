package mp4

import (
	"bytes"
	"encoding/binary"
	"errors"
	"io"
	"testing"
	"time"

	"github.com/nareix/joy4/av"
	"github.com/nareix/joy4/codec/aacparser"
	"github.com/nareix/joy4/codec/h264parser"
	"github.com/nareix/joy4/format/mp4/mp4io"
	"github.com/nareix/joy4/task_support/taskcheck"
)

const (
	locA = "media-A.bin"
	locB = "media-B.bin"
)

// urlSelf is a version 0 self-contained 'url ' entry.
func urlSelf() *mp4io.DataReferUrl {
	return &mp4io.DataReferUrl{Version: 0, Flags: 0x000001}
}

// urlExternal is a version 0 external 'url ' entry with a zero-terminated
// location.
func urlExternal(loc string) *mp4io.DataReferUrl {
	return &mp4io.DataReferUrl{Version: 0, Location: append([]byte(loc), 0)}
}

// entry is a sample to-chunk entry with a 1-based sample description index.
func entry(firstChunk, samplesPerChunk, descID uint32) mp4io.SampleToChunkEntry {
	return mp4io.SampleToChunkEntry{FirstChunk: firstChunk, SamplesPerChunk: samplesPerChunk, SampleDescId: descID}
}

// dummyAtom builds a complete, well-formed atom of an arbitrary fourcc. It is
// used to exercise unsupported entries.
func dummyAtom(fourcc string, bodyLen int) *mp4io.Dummy {
	data := make([]byte, 8+bodyLen)
	binary.BigEndian.PutUint32(data[0:], uint32(len(data)))
	copy(data[4:8], fourcc)
	return &mp4io.Dummy{Tag_: mp4io.StringToTag(fourcc), Data: data}
}

func avcConf(t *testing.T) []byte {
	sps := []byte{0x67, 0x42, 0x00, 0x0a, 0xf8, 0x41, 0xa2}
	pps := []byte{0x68, 0xce, 0x3c, 0x80}
	cd, err := h264parser.NewCodecDataFromSPSAndPPS(sps, pps)
	if err != nil {
		t.Fatalf("h264 codec data: %v", err)
	}
	return cd.AVCDecoderConfRecordBytes()
}

func aacConf(t *testing.T) []byte {
	cd, err := aacparser.NewCodecDataFromMPEG4AudioConfigBytes([]byte{0x12, 0x10})
	if err != nil {
		t.Fatalf("aac codec data: %v", err)
	}
	return cd.MPEG4AudioConfigBytes()
}

func avcDesc(refIdx int16, conf []byte) *mp4io.AVC1Desc {
	return &mp4io.AVC1Desc{
		DataRefIdx:           refIdx,
		Width:                128,
		Height:               96,
		HorizontalResolution: 72,
		VorizontalResolution: 72,
		FrameCount:           1,
		Depth:                24,
		ColorTableId:         -1,
		Conf:                 &mp4io.AVC1Conf{Data: conf},
	}
}

func aacDesc(refIdx int16, conf []byte) *mp4io.MP4ADesc {
	return &mp4io.MP4ADesc{
		DataRefIdx:       refIdx,
		NumberOfChannels: 2,
		SampleSize:       16,
		SampleRate:       44100,
		Conf:             &mp4io.ElemStreamDesc{DecConfig: conf},
	}
}

func buildTrack(trackID int32, descs []mp4io.Atom, refs []mp4io.Atom,
	stsc []mp4io.SampleToChunkEntry, stco []uint32, stsz []uint32,
	stts []mp4io.TimeToSampleEntry, ctts []mp4io.CompositionOffsetEntry,
	stss []uint32, video bool) *mp4io.Track {

	sample := &mp4io.SampleTable{
		SampleDesc:    &mp4io.SampleDesc{Version: 0, Entries: descs},
		TimeToSample:  &mp4io.TimeToSample{Entries: stts},
		SampleToChunk: &mp4io.SampleToChunk{Entries: stsc},
		ChunkOffset:   &mp4io.ChunkOffset{Entries: stco},
		SampleSize:    &mp4io.SampleSize{Entries: stsz},
	}
	if ctts != nil {
		sample.CompositionOffset = &mp4io.CompositionOffset{Entries: ctts}
	}
	if stss != nil {
		sample.SyncSample = &mp4io.SyncSample{Entries: stss}
	}

	info := &mp4io.MediaInfo{
		Sample: sample,
		Data:   &mp4io.DataInfo{Refer: &mp4io.DataRefer{Version: 0, Entries: refs}},
	}
	if video {
		info.Video = &mp4io.VideoMediaInfo{Flags: 0x000001}
	} else {
		info.Sound = &mp4io.SoundMediaInfo{}
	}

	track := &mp4io.Track{
		Header: &mp4io.TrackHeader{TrackId: trackID, Flags: 0x0003},
		Media: &mp4io.Media{
			Header: &mp4io.MediaHeader{TimeScale: 1000, Duration: 70, Language: 21956},
			Info:   info,
		},
	}
	return track
}

func mdat(payload []byte) []byte {
	out := make([]byte, 8+len(payload))
	binary.BigEndian.PutUint32(out[0:], uint32(len(out)))
	copy(out[4:8], "mdat")
	copy(out[8:], payload)
	return out
}

func marshalMovie(t *testing.T, moov *mp4io.Movie) []byte {
	buf := make([]byte, moov.Len())
	n := moov.Marshal(buf)
	if n != len(buf) {
		t.Fatalf("moov marshal length %d != %d", n, len(buf))
	}
	return buf
}

// twoTrackFixture builds a two-track file whose samples are split between the
// main file, media-A.bin and media-B.bin. Chunk offsets are relative to the
// start of the resource selected by the chunk's sample description.
type twoTrackFixture struct {
	main      []byte
	resources map[string][]byte
	aSamples  [][]byte
	bSamples  [][]byte
	want      []wantPacket
}

type wantPacket struct {
	idx  int
	data []byte
	tm   int64 // milliseconds
	key  bool
	comp int64 // milliseconds
}

func buildTwoTrackFixture(t *testing.T) twoTrackFixture {
	avc := avcConf(t)
	aac := aacConf(t)

	// Sample bytes per track, in decode order.
	aSamples := [][]byte{
		[]byte("a0!"), []byte("a1!!!"), []byte("a2ext!!"),
		[]byte("a3_0"), []byte("a3_1!!"), []byte("a3_2!!!!"), []byte("a6"),
	}
	bSamples := [][]byte{
		[]byte("b0__"), []byte("b1__"), []byte("b2__"), []byte("b3"), []byte("b4____"),
	}
	aSizes := []uint32{3, 5, 7, 4, 6, 8, 2}
	bSizes := []uint32{4, 4, 4, 2, 6}

	// Main mdat payload layout (absolute offsets add the 8-byte mdat header):
	//   [0..8)   A chunk 1: a0!, a1!!!
	//   [8..14)  B chunk 3: b4____
	//   [14..16) A chunk 4: a6
	mainPayload := []byte{}
	mainPayload = append(mainPayload, aSamples[0]...)
	mainPayload = append(mainPayload, aSamples[1]...)
	mainPayload = append(mainPayload, bSamples[4]...)
	mainPayload = append(mainPayload, aSamples[6]...)

	// media-A: filler, A sample 2 at offset 8, B samples 0..2 at offset 20.
	resA := make([]byte, 32)
	copy(resA[0:], "FILLER__")
	copy(resA[8:], aSamples[2])
	copy(resA[15:], "-----")
	copy(resA[20:], bytes.Join(bSamples[0:3], nil))

	// media-B: filler, B sample 3 at offset 8, A samples 3..5 at offset 12.
	resB := make([]byte, 30)
	copy(resB[0:], "FILLERBB")
	copy(resB[8:], bSamples[3])
	copy(resB[10:], "--")
	copy(resB[12:], bytes.Join(aSamples[3:6], nil))

	refs := []mp4io.Atom{urlSelf(), urlExternal(locA), urlExternal(locB)}

	trackA := buildTrack(1,
		[]mp4io.Atom{avcDesc(1, avc), avcDesc(2, avc), avcDesc(3, avc)},
		refs,
		[]mp4io.SampleToChunkEntry{entry(1, 2, 1), entry(2, 1, 2), entry(3, 3, 3), entry(4, 1, 1)},
		[]uint32{8, 8, 12, 22},
		aSizes,
		[]mp4io.TimeToSampleEntry{{Count: 7, Duration: 10}},
		[]mp4io.CompositionOffsetEntry{{Count: 4, Offset: 0}, {Count: 3, Offset: 5}},
		[]uint32{1, 4, 7},
		true)

	// Track B's descriptions point at the same dref entries in a different
	// order, so the same location is shared with track A.
	trackB := buildTrack(2,
		[]mp4io.Atom{aacDesc(2, aac), aacDesc(3, aac), aacDesc(1, aac)},
		refs,
		[]mp4io.SampleToChunkEntry{entry(1, 3, 1), entry(2, 1, 2), entry(3, 1, 3)},
		[]uint32{20, 8, 16},
		bSizes,
		[]mp4io.TimeToSampleEntry{{Count: 5, Duration: 10}},
		nil,
		nil,
		false)

	moov := &mp4io.Movie{
		Header: &mp4io.MovieHeader{TimeScale: 1000, Duration: 70},
		Tracks: []*mp4io.Track{trackA, trackB},
	}

	main := append(mdat(mainPayload), marshalMovie(t, moov)...)

	want := []wantPacket{
		{0, aSamples[0], 0, true, 0},
		{1, bSamples[0], 0, false, 0},
		{0, aSamples[1], 10, false, 0},
		{1, bSamples[1], 10, false, 0},
		{0, aSamples[2], 20, false, 0},
		{1, bSamples[2], 20, false, 0},
		{0, aSamples[3], 30, true, 0},
		{1, bSamples[3], 30, false, 0},
		{0, aSamples[4], 40, false, 5},
		{1, bSamples[4], 40, false, 0},
		{0, aSamples[5], 50, false, 5},
		{0, aSamples[6], 60, true, 5},
	}

	return twoTrackFixture{
		main:      main,
		resources: map[string][]byte{locA: resA, locB: resB},
		aSamples:  aSamples,
		bSamples:  bSamples,
		want:      want,
	}
}

// recorder is a resolver that counts calls and can fail or wrap a location.
type recorder struct {
	resources map[string][]byte
	calls     map[string]int
	returned  map[string]io.ReadSeeker
	failFirst map[string]bool
	wrap      func(loc string, rs io.ReadSeeker) io.ReadSeeker
}

func newRecorder(resources map[string][]byte) *recorder {
	return &recorder{
		resources: resources,
		calls:     map[string]int{},
		returned:  map[string]io.ReadSeeker{},
		failFirst: map[string]bool{},
	}
}

func (r *recorder) resolve(loc string) (io.ReadSeeker, error) {
	r.calls[loc]++
	if r.failFirst[loc] {
		r.failFirst[loc] = false
		return nil, errors.New("transient resolver failure")
	}
	data, ok := r.resources[loc]
	if !ok {
		return nil, errors.New("unknown location " + loc)
	}
	var rs io.ReadSeeker = bytes.NewReader(data)
	if r.wrap != nil {
		rs = r.wrap(loc, rs)
	}
	r.returned[loc] = rs
	return rs, nil
}

func countOf(m map[string]int, k string) int { return m[k] }

func allCalls(m map[string]int) int {
	n := 0
	for _, v := range m {
		n += v
	}
	return n
}

// checkPacket independently asserts the bytes, time, keyframe flag and
// composition time of one packet.
func checkPacket(c *taskcheck.C, got av.Packet, want wantPacket) {
	c.Check(int(got.Idx) == want.idx, "packet idx = %d, want %d", got.Idx, want.idx)
	c.Check(bytes.Equal(got.Data, want.data), "packet data = %q, want %q", got.Data, want.data)
	c.Check(got.Time == time.Duration(want.tm)*time.Millisecond,
		"packet time = %v, want %dms", got.Time, want.tm)
	c.Check(got.IsKeyFrame == want.key, "packet keyframe = %v, want %v (data %q)", got.IsKeyFrame, want.key, got.Data)
	c.Check(got.CompositionTime == time.Duration(want.comp)*time.Millisecond,
		"packet composition = %v, want %dms (data %q)", got.CompositionTime, want.comp, got.Data)
}

func TestReferenceRouting(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		fx := buildTwoTrackFixture(t)
		rec := newRecorder(fx.resources)
		r := bytes.NewReader(fx.main)
		d := NewDemuxerWithResolver(r, rec.resolve)

		streams, err := d.Streams()
		c.Check(err == nil, "Streams error: %v", err)
		c.Check(len(streams) == 2, "Streams returned %d streams, want 2", len(streams))
		if len(streams) == 2 {
			c.Check(streams[0].Type() == av.H264, "stream 0 type = %v, want H264", streams[0].Type())
			c.Check(streams[1].Type() == av.AAC, "stream 1 type = %v, want AAC", streams[1].Type())
		}
		// Streams only parses the index and configuration.
		c.Check(allCalls(rec.calls) == 0, "Streams resolved %d locations, want 0", allCalls(rec.calls))

		for i, want := range fx.want {
			pkt, perr := d.ReadPacket()
			c.Check(perr == nil, "packet %d error: %v", i, perr)
			if perr != nil {
				return
			}
			checkPacket(c, pkt, want)
		}
		if _, err = d.ReadPacket(); err != io.EOF {
			c.Check(err == io.EOF, "final ReadPacket error = %v, want EOF", err)
		}

		// Each external location is resolved once and shared by both tracks and
		// by every description that points at it.
		c.Check(countOf(rec.calls, locA) == 1, "location %q resolve calls = %d, want 1", locA, countOf(rec.calls, locA))
		c.Check(countOf(rec.calls, locB) == 1, "location %q resolve calls = %d, want 1", locB, countOf(rec.calls, locB))
		c.Check(len(rec.calls) == 2, "resolver saw %d locations, want 2", len(rec.calls))

		// The same numeric offset in different locations must yield different
		// bytes: A chunk 2 (media-A offset 8) vs B chunk 2 (media-B offset 8).
		var aOff, bOff []byte
		if _, ok := rec.returned[locA]; ok {
			aOff = make([]byte, 7)
			_, _ = rec.returned[locA].Seek(8, 0)
			_, _ = io.ReadFull(rec.returned[locA], aOff)
		}
		if _, ok := rec.returned[locB]; ok {
			bOff = make([]byte, 2)
			_, _ = rec.returned[locB].Seek(8, 0)
			_, _ = io.ReadFull(rec.returned[locB], bOff)
		}
		c.Check(bytes.Equal(aOff, fx.aSamples[2]), "media-A offset 8 bytes = %q, want %q", aOff, fx.aSamples[2])
		c.Check(bytes.Equal(bOff, fx.bSamples[3]), "media-B offset 8 bytes = %q, want %q", bOff, fx.bSamples[3])
		c.Check(!bytes.Equal(aOff, bOff), "same offset in different locations returned identical bytes")

		// The legacy constructor refuses external samples with a recognizable
		// error while still reading self-contained samples.
		d2 := NewDemuxer(bytes.NewReader(fx.main))
		if _, err = d2.Streams(); err != nil {
			t.Fatalf("plain Streams error: %v", err)
		}
		first, err := d2.ReadPacket()
		c.Check(err == nil, "plain demuxer first packet error: %v", err)
		c.Check(bytes.Equal(first.Data, fx.aSamples[0]), "plain demuxer first packet data = %q, want %q", first.Data, fx.aSamples[0])
		for {
			_, err = d2.ReadPacket()
			if err != nil {
				break
			}
		}
		c.Check(errors.Is(err, ErrExternalReference), "plain demuxer error = %v, want ErrExternalReference", err)

		// A self-contained file still round-trips through the resolver
		// constructor without resolving anything.
		recSelf := newRecorder(nil)
		selfTrack := simpleAVCTrack(t, []mp4io.Atom{urlSelf()}, []mp4io.Atom{avcDesc(1, avcConf(t))})
		selfTrack.Media.Info.Sample.ChunkOffset.Entries[0] = 8
		selfMain := append(mdat([]byte("xyz")), moovOnly(t, selfTrack)...)
		d3 := NewDemuxerWithResolver(bytes.NewReader(selfMain), recSelf.resolve)
		if _, err = d3.Streams(); err != nil {
			t.Fatalf("resolver Streams error: %v", err)
		}
		pkt, perr := d3.ReadPacket()
		c.Check(perr == nil, "self-contained resolver packet error: %v", perr)
		if perr == nil {
			c.Check(bytes.Equal(pkt.Data, []byte("xyz")), "self-contained resolver packet data = %q, want %q", pkt.Data, "xyz")
		}
		if _, err = d3.ReadPacket(); err != io.EOF {
			c.Check(err == io.EOF, "self-contained resolver EOF error = %v, want EOF", err)
		}
		c.Check(allCalls(recSelf.calls) == 0, "self-contained resolver resolves = %d, want 0", allCalls(recSelf.calls))
	})
}

// errorFixture returns a file whose movie can be customized before marshal.
func moovOnly(t *testing.T, tracks ...*mp4io.Track) []byte {
	moov := &mp4io.Movie{
		Header: &mp4io.MovieHeader{TimeScale: 1000, Duration: 10},
		Tracks: tracks,
	}
	return marshalMovie(t, moov)
}

func simpleAVCTrack(t *testing.T, refs []mp4io.Atom, descs []mp4io.Atom) *mp4io.Track {
	return buildTrack(1, descs, refs,
		[]mp4io.SampleToChunkEntry{entry(1, 1, 1)},
		[]uint32{0},
		[]uint32{3},
		[]mp4io.TimeToSampleEntry{{Count: 1, Duration: 10}},
		nil, nil, true)
}

func TestReferenceErrors(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		avc := avcConf(t)

		// Missing tables are recognizable and never fall back to entry 1.
		tr := simpleAVCTrack(t, []mp4io.Atom{urlSelf()}, []mp4io.Atom{avcDesc(1, avc)})
		tr.Media.Info.Sample.TimeToSample = nil
		d := NewDemuxerWithResolver(bytes.NewReader(moovOnly(t, tr)), nil)
		_, err := d.Streams()
		c.Check(errors.Is(err, ErrMissingSampleTable), "missing stts error = %v, want ErrMissingSampleTable", err)

		tr = simpleAVCTrack(t, []mp4io.Atom{urlSelf()}, []mp4io.Atom{avcDesc(1, avc)})
		tr.Media.Info.Sample.ChunkOffset = nil
		d = NewDemuxerWithResolver(bytes.NewReader(moovOnly(t, tr)), nil)
		_, err = d.Streams()
		c.Check(errors.Is(err, ErrMissingSampleTable), "missing stco error = %v, want ErrMissingSampleTable", err)

		// Out-of-range data_reference_index.
		tr = simpleAVCTrack(t, []mp4io.Atom{urlSelf()}, []mp4io.Atom{avcDesc(2, avc)})
		d = NewDemuxerWithResolver(bytes.NewReader(moovOnly(t, tr)), nil)
		_, err = d.Streams()
		c.Check(errors.Is(err, ErrReferenceIndex), "bad data_reference_index error = %v, want ErrReferenceIndex", err)

		// Out-of-range sample_description_index in stsc.
		tr = simpleAVCTrack(t, []mp4io.Atom{urlSelf()}, []mp4io.Atom{avcDesc(1, avc)})
		tr.Media.Info.Sample.SampleToChunk.Entries[0].SampleDescId = 2
		d = NewDemuxerWithResolver(bytes.NewReader(moovOnly(t, tr)), nil)
		_, err = d.Streams()
		c.Check(errors.Is(err, ErrReferenceIndex), "bad sample_description_index error = %v, want ErrReferenceIndex", err)

		// Unsupported dref entry (not a url atom).
		tr = simpleAVCTrack(t, []mp4io.Atom{&mp4io.Dummy{Tag_: mp4io.StringToTag("urn "), Data: []byte{1, 2, 3, 4}}}, []mp4io.Atom{avcDesc(1, avc)})
		d = NewDemuxerWithResolver(bytes.NewReader(moovOnly(t, tr)), nil)
		_, err = d.Streams()
		c.Check(errors.Is(err, ErrUnsupportedReference), "unsupported dref entry error = %v, want ErrUnsupportedReference", err)

		// External url without a zero-terminated non-empty location.
		url := &mp4io.DataReferUrl{Version: 0, Location: []byte("no-null")}
		tr = simpleAVCTrack(t, []mp4io.Atom{url}, []mp4io.Atom{avcDesc(1, avc)})
		d = NewDemuxerWithResolver(bytes.NewReader(moovOnly(t, tr)), nil)
		_, err = d.Streams()
		c.Check(errors.Is(err, ErrUnsupportedReference), "unterminated location error = %v, want ErrUnsupportedReference", err)

		url = &mp4io.DataReferUrl{Version: 0, Location: []byte{0}}
		tr = simpleAVCTrack(t, []mp4io.Atom{url}, []mp4io.Atom{avcDesc(1, avc)})
		d = NewDemuxerWithResolver(bytes.NewReader(moovOnly(t, tr)), nil)
		_, err = d.Streams()
		c.Check(errors.Is(err, ErrUnsupportedReference), "empty location error = %v, want ErrUnsupportedReference", err)

		// Unsupported (non-version-0) url.
		url = &mp4io.DataReferUrl{Version: 1, Location: append([]byte(locA), 0)}
		tr = simpleAVCTrack(t, []mp4io.Atom{url}, []mp4io.Atom{avcDesc(1, avc)})
		d = NewDemuxerWithResolver(bytes.NewReader(moovOnly(t, tr)), nil)
		_, err = d.Streams()
		c.Check(errors.Is(err, ErrUnsupportedReference), "url version 1 error = %v, want ErrUnsupportedReference", err)

		// Unsupported stsd entry alongside a recognized one in the same track.
		tr = simpleAVCTrack(t, []mp4io.Atom{urlSelf()},
			[]mp4io.Atom{avcDesc(1, avc), dummyAtom("mp4v", 16)})
		d = NewDemuxerWithResolver(bytes.NewReader(moovOnly(t, tr)), nil)
		_, err = d.Streams()
		c.Check(errors.Is(err, ErrUnsupportedDescription), "unsupported stsd error = %v, want ErrUnsupportedDescription", err)

		// Different codec configurations within one track.
		otherConf := append([]byte(nil), avc...)
		otherConf[len(otherConf)-1] ^= 0xff
		tr = simpleAVCTrack(t, []mp4io.Atom{urlSelf()},
			[]mp4io.Atom{avcDesc(1, avc), avcDesc(1, otherConf)})
		d = NewDemuxerWithResolver(bytes.NewReader(moovOnly(t, tr)), nil)
		_, err = d.Streams()
		c.Check(errors.Is(err, ErrDescriptionMismatch), "config mismatch error = %v, want ErrDescriptionMismatch", err)
	})
}

func TestReferenceSeek(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		fx := buildTwoTrackFixture(t)
		rec := newRecorder(fx.resources)
		d := NewDemuxerWithResolver(bytes.NewReader(fx.main), rec.resolve)

		if _, err := d.Streams(); err != nil {
			t.Fatalf("Streams error: %v", err)
		}

		// Seeking only rewinds the sample-table state; it must not open any
		// resource.
		if err := d.SeekToTime(50 * time.Millisecond); err != nil {
			t.Fatalf("SeekToTime error: %v", err)
		}
		c.Check(allCalls(rec.calls) == 0, "SeekToTime resolved %d locations, want 0", allCalls(rec.calls))

		// After the seek, reads continue from the located stsc/stsz/stts/ctts
		// state: A resumes at sample 3 (media-B) and B at sample 3 (media-B).
		want := []wantPacket{
			{0, fx.aSamples[3], 30, true, 0},
			{1, fx.bSamples[3], 30, false, 0},
			{0, fx.aSamples[4], 40, false, 5},
			{1, fx.bSamples[4], 40, false, 0},
			{0, fx.aSamples[5], 50, false, 5},
			{0, fx.aSamples[6], 60, true, 5},
		}
		for i, w := range want {
			pkt, err := d.ReadPacket()
			c.Check(err == nil, "post-seek packet %d error: %v", i, err)
			if err != nil {
				return
			}
			checkPacket(c, pkt, w)
		}
		if _, err := d.ReadPacket(); err != io.EOF {
			c.Check(err == io.EOF, "post-seek final error = %v, want EOF", err)
		}

		// The seek state used only media-B, so media-A was never resolved.
		c.Check(countOf(rec.calls, locB) == 1, "post-seek %q calls = %d, want 1", locB, countOf(rec.calls, locB))
		c.Check(countOf(rec.calls, locA) == 0, "post-seek %q calls = %d, want 0", locA, countOf(rec.calls, locA))

		// Seeking backwards after reaching the tail works and reads the
		// located samples again.
		if err := d.SeekToTime(50 * time.Millisecond); err != nil {
			t.Fatalf("tail SeekToTime error: %v", err)
		}
		pkt, err := d.ReadPacket()
		c.Check(err == nil, "tail seek packet error: %v", err)
		if err == nil {
			checkPacket(c, pkt, wantPacket{0, fx.aSamples[3], 30, true, 0})
		}

		if err := d.SeekToTime(0); err != nil {
			t.Fatalf("rewind SeekToTime error: %v", err)
		}
		pkt, err = d.ReadPacket()
		c.Check(err == nil, "rewind first packet error: %v", err)
		if err == nil {
			checkPacket(c, pkt, wantPacket{0, fx.aSamples[0], 0, true, 0})
		}
		pkt, err = d.ReadPacket()
		c.Check(err == nil, "rewind second packet error: %v", err)
		if err == nil {
			checkPacket(c, pkt, wantPacket{1, fx.bSamples[0], 0, false, 0})
		}
		// Rewinding does not re-open the already resolved media-A.
		c.Check(countOf(rec.calls, locA) == 1, "rewind %q calls = %d, want 1", locA, countOf(rec.calls, locA))
	})
}

// flakyReader returns a short read once, then behaves normally.
type flakyReader struct {
	rs    io.ReadSeeker
	short bool
}

func (f *flakyReader) Seek(off int64, whence int) (int64, error) {
	return f.rs.Seek(off, whence)
}

func (f *flakyReader) Read(p []byte) (int, error) {
	if f.short && len(p) > 1 {
		f.short = false
		n, err := f.rs.Read(p[:len(p)-1])
		if err == nil {
			return n, io.ErrUnexpectedEOF
		}
		return n, err
	}
	return f.rs.Read(p)
}

func TestReferenceRetry(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		fx := buildTwoTrackFixture(t)

		// A failed resolution is not cached: the same sample can be retried.
		rec := newRecorder(fx.resources)
		rec.failFirst[locA] = true
		d := NewDemuxerWithResolver(bytes.NewReader(fx.main), rec.resolve)

		if _, err := d.Streams(); err != nil {
			t.Fatalf("Streams error: %v", err)
		}
		c.Check(allCalls(rec.calls) == 0, "Streams resolved %d locations, want 0", allCalls(rec.calls))

		pkt, err := d.ReadPacket()
		c.Check(err == nil, "self-contained packet error: %v", err)
		if err == nil {
			checkPacket(c, pkt, fx.want[0])
		}

		// Track B needs media-A; the resolver fails on first use.
		_, err = d.ReadPacket()
		c.Check(err != nil, "expected resolver failure, got nil")
		c.Check(errors.Is(err, ErrReferenceResolution), "resolver failure = %v, want ErrReferenceResolution", err)
		c.Check(countOf(rec.calls, locA) == 1, "failed %q attempts = %d, want 1", locA, countOf(rec.calls, locA))

		// The failed read advanced neither track: the retry returns track B's
		// first sample at time 0, and the resolver is called again.
		pkt, err = d.ReadPacket()
		c.Check(err == nil, "retry packet error: %v", err)
		if err == nil {
			checkPacket(c, pkt, fx.want[1])
		}
		c.Check(countOf(rec.calls, locA) == 2, "retried %q attempts = %d, want 2", locA, countOf(rec.calls, locA))

		// Track A was untouched too: its next sample is still index 1.
		pkt, err = d.ReadPacket()
		c.Check(err == nil, "post-retry packet error: %v", err)
		if err == nil {
			checkPacket(c, pkt, fx.want[2])
		}

		// A short read behaves the same way: no state advances and the next
		// ReadPacket recovers using the (successfully resolved) reader.
		rec2 := newRecorder(fx.resources)
		flaky := &flakyReader{short: true}
		rec2.wrap = func(loc string, rs io.ReadSeeker) io.ReadSeeker {
			if loc != locA {
				return rs
			}
			flaky.rs = rs
			return flaky
		}
		d2 := NewDemuxerWithResolver(bytes.NewReader(fx.main), rec2.resolve)
		if _, err = d2.Streams(); err != nil {
			t.Fatalf("Streams error: %v", err)
		}

		pkt, err = d2.ReadPacket()
		c.Check(err == nil, "short-read self packet error: %v", err)
		if err == nil {
			checkPacket(c, pkt, fx.want[0])
		}

		_, err = d2.ReadPacket()
		c.Check(err != nil, "expected short read error, got nil")
		c.Check(errors.Is(err, io.ErrUnexpectedEOF), "short read error = %v, want ErrUnexpectedEOF", err)

		pkt, err = d2.ReadPacket()
		c.Check(err == nil, "short-read retry error: %v", err)
		if err == nil {
			checkPacket(c, pkt, fx.want[1])
		}
		c.Check(countOf(rec2.calls, locA) == 1, "short-read %q resolves = %d, want 1", locA, countOf(rec2.calls, locA))

		// Track A's state was not advanced by the short read.
		pkt, err = d2.ReadPacket()
		c.Check(err == nil, "short-read next packet error: %v", err)
		if err == nil {
			checkPacket(c, pkt, fx.want[2])
		}
	})
}
