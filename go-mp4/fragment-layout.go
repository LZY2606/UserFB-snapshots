package mp4

import (
	"encoding/binary"
	"errors"
	"io"
	"sort"
)

// interleavedIndexEntry is one random-access entry recorded for the mfra/tfra
// written in the manual fragment interleave mode. traf/trun/sample numbers
// are one-based, as required by the tfra box.
type interleavedIndexEntry struct {
	time       uint64 // sample pts, in the track timescale
	moofOffset uint64 // absolute file offset of the moof
	trafNumber uint64
	trunNumber uint64
	sampleNum  uint64
}

// interleavedRun is a maximal run of consecutive samples of one track in the
// fragment. A new run starts at the first sample and wherever the samples stop
// being physically adjacent in the mdat.
type interleavedRun struct {
	start int // index in mp4track.samplelist
	end   int // exclusive
}

// interleavedSource remembers where the encoded bytes of a sample live in its
// track's staging buffer, before the offsets are replaced by mdat positions.
type interleavedSource struct {
	trackId uint32
	offset  uint64
	size    uint64
}

func (muxer *Movmuxer) interleaveFail(err error) error {
	if err == nil {
		return nil
	}
	if muxer.interleaveFailed == nil {
		muxer.interleaveFailed = err
	}
	return err
}

// interleaveWriteAll reports short writes even when the underlying writer did
// not return an error.
func interleaveWriteAll(w io.Writer, p []byte) error {
	n, err := w.Write(p)
	if err != nil {
		return err
	}
	if n != len(p) {
		return io.ErrShortWrite
	}
	return nil
}

func (muxer *Movmuxer) interleaveWrite(trackId uint32, data []byte, pts, dts uint64) error {
	if muxer.interleaveFailed != nil {
		return muxer.interleaveFailed
	}
	mp4track, ok := muxer.tracks[trackId]
	if !ok {
		return muxer.interleaveFail(errors.New("unknown track id"))
	}
	if err := mp4track.writeSample(data, pts, dts); err != nil {
		return muxer.interleaveFail(err)
	}
	return nil
}

func (muxer *Movmuxer) interleaveFlushFragment() error {
	if muxer.interleaveFailed != nil {
		return muxer.interleaveFailed
	}
	if muxer.interleaveFinished {
		return nil
	}
	for _, track := range muxer.tracks {
		if err := track.flush(); err != nil {
			return muxer.interleaveFail(err)
		}
	}
	return muxer.interleaveFail(muxer.writeInterleavedFragment())
}

// interleaveWriteTrailer finalizes the pending samples and writes the mfra.
// Fragments that were already flushed are not written a second time.
func (muxer *Movmuxer) interleaveWriteTrailer() error {
	if muxer.interleaveFailed != nil {
		return muxer.interleaveFailed
	}
	if muxer.interleaveFinished {
		return nil
	}
	for _, track := range muxer.tracks {
		if err := track.flush(); err != nil {
			return muxer.interleaveFail(err)
		}
	}
	if err := muxer.writeInterleavedFragment(); err != nil {
		return muxer.interleaveFail(err)
	}
	if err := muxer.writeInterleavedMfra(); err != nil {
		return muxer.interleaveFail(err)
	}
	muxer.interleaveFinished = true
	return nil
}

// interleavedSample identifies one cache entry of one track.
type interleavedSample struct {
	trackId uint32
	index   int // index in the track's samplelist
}

// mergeInterleavedSamples merges the sample caches of all tracks by ascending
// DTS, ties broken by ascending track id. Samples of the same track keep their
// original order. PTS is never used as the ordering key.
func (muxer *Movmuxer) mergeInterleavedSamples() []interleavedSample {
	merged := make([]interleavedSample, 0, 128)
	trackIds := make([]uint32, 0, len(muxer.tracks))
	for id := range muxer.tracks {
		trackIds = append(trackIds, id)
	}
	sort.Slice(trackIds, func(i, j int) bool { return trackIds[i] < trackIds[j] })
	for _, id := range trackIds {
		track := muxer.tracks[id]
		for i := range track.samplelist {
			merged = append(merged, interleavedSample{trackId: id, index: i})
		}
	}
	sort.SliceStable(merged, func(i, j int) bool {
		a, b := merged[i], merged[j]
		ta, tb := muxer.tracks[a.trackId], muxer.tracks[b.trackId]
		adts, bdts := ta.samplelist[a.index].dts, tb.samplelist[b.index].dts
		if adts != bdts {
			return adts < bdts
		}
		if a.trackId != b.trackId {
			return a.trackId < b.trackId
		}
		return a.index < b.index
	})
	return merged
}

// trackRuns splits a track's samples into maximal physically adjacent runs.
func (track *mp4track) trackRuns() []interleavedRun {
	runs := make([]interleavedRun, 0, 16)
	if len(track.samplelist) == 0 {
		return runs
	}
	start := 0
	for i := 1; i < len(track.samplelist); i++ {
		if track.samplelist[i].offset == track.samplelist[i-1].offset+track.samplelist[i-1].size {
			continue
		}
		runs = append(runs, interleavedRun{start: start, end: i})
		start = i
	}
	runs = append(runs, interleavedRun{start: start, end: len(track.samplelist)})
	return runs
}

// lastSampleDuration returns the duration of the last sample of the track in
// the fragment: the previous interval inside the track, the duration recorded
// for the previous fragment when the track only has one sample, or 1.
func lastSampleDuration(track *mp4track, history uint32) uint32 {
	n := len(track.samplelist)
	if n >= 2 {
		return uint32(track.samplelist[n-1].dts - track.samplelist[n-2].dts)
	}
	if history != 0 {
		return history
	}
	return 1
}

// sampleDuration returns the duration of sample i using the in-fragment rule:
// the next DTS difference of the same track, or, for the very last sample,
// the previous interval of the same track.
func sampleDuration(track *mp4track, i int, history uint32) uint32 {
	if i+1 < len(track.samplelist) {
		return uint32(track.samplelist[i+1].dts - track.samplelist[i].dts)
	}
	if i > 0 {
		return uint32(track.samplelist[i].dts - track.samplelist[i-1].dts)
	}
	if history != 0 {
		return history
	}
	return 1
}

func makeInterleavedTfhdBox(track *mp4track) []byte {
	flags := uint32(TF_FLAG_SAMPLE_DESCRIPTION_INDEX_PRESENT) | uint32(TF_FLAG_DEAAULT_BASE_IS_MOOF)
	tfhd := NewTrackFragmentHeaderBox(track.trackId)
	if len(track.samplelist) > 0 {
		flags |= TF_FLAG_DEFAULT_SAMPLE_SIZE_PRESENT
		flags |= TF_FLAG_DEAAULT_SAMPLE_FLAGS_PRESENT
		tfhd.DefaultSampleSize = uint32(track.samplelist[0].size)
		if isVideo(track.cid) {
			tfhd.DefaultSampleFlags = MOV_FRAG_SAMPLE_FLAG_DEPENDS_YES | MOV_FRAG_SAMPLE_FLAG_IS_NON_SYNC
		} else {
			tfhd.DefaultSampleFlags = MOV_FRAG_SAMPLE_FLAG_DEPENDS_NO
		}
	}
	tfhd.Box.Flags[0] = uint8(flags >> 16)
	tfhd.Box.Flags[1] = uint8(flags >> 8)
	tfhd.Box.Flags[2] = uint8(flags)
	_, boxData := tfhd.Encode()
	return boxData
}

func makeInterleavedTrunBox(track *mp4track, run interleavedRun, dataOffset uint64, history uint32) []byte {
	flag := uint32(TR_FLAG_DATA_OFFSET) | uint32(TR_FLAG_DATA_SAMPLE_SIZE) |
		uint32(TR_FLAG_DATA_SAMPLE_DURATION) | uint32(TR_FLAG_DATA_SAMPLE_FLAGS)
	hasCts := false
	for j := run.start; j < run.end; j++ {
		if track.samplelist[j].pts != track.samplelist[j].dts {
			hasCts = true
			break
		}
	}
	if hasCts {
		flag |= TR_FLAG_DATA_SAMPLE_COMPOSITION_TIME
	}

	trun := NewTrackRunBox()
	trun.Box.Flags[0] = uint8(flag >> 16)
	trun.Box.Flags[1] = uint8(flag >> 8)
	trun.Box.Flags[2] = uint8(flag)
	trun.SampleCount = uint32(run.end - run.start)
	trun.Dataoffset = int32(dataOffset)
	trun.EntryList = new(movtrun)
	trun.EntryList.entrys = make([]trunEntry, 0, run.end-run.start)
	for j := run.start; j < run.end; j++ {
		sampleFlags := MOV_FRAG_SAMPLE_FLAG_DEPENDS_NO
		if isVideo(track.cid) && !track.samplelist[j].isKeyFrame {
			sampleFlags = MOV_FRAG_SAMPLE_FLAG_DEPENDS_YES | MOV_FRAG_SAMPLE_FLAG_IS_NON_SYNC
		}
		entry := trunEntry{
			sampleDuration:              sampleDuration(track, j, history),
			sampleSize:                  uint32(track.samplelist[j].size),
			sampleFlags:                 sampleFlags,
			sampleCompositionTimeOffset: uint32(track.samplelist[j].pts - track.samplelist[j].dts),
		}
		trun.EntryList.entrys = append(trun.EntryList.entrys, entry)
	}
	_, boxData := trun.Encode()
	return boxData
}

// makeInterleavedTraf builds the single traf of one track. The data offsets
// point from the moof start to the actual mdat payload of each run. Key frames
// in the middle of a run are recorded as index entries.
func makeInterleavedTraf(track *mp4track, moofOffset int64, trafNumber uint64, moofToMdat uint64, history uint32,
	record func(interleavedIndexEntry)) []byte {
	runs := track.trackRuns()

	tfhd := makeInterleavedTfhdBox(track)
	tfdt := makeTfdtBox(track)

	truns := make([]byte, 0, 128)
	for r, run := range runs {
		dataOffset := moofToMdat + track.samplelist[run.start].offset
		truns = append(truns, makeInterleavedTrunBox(track, run, dataOffset, history)...)
		if !isVideo(track.cid) || record == nil {
			continue
		}
		for j := run.start; j < run.end; j++ {
			if !track.samplelist[j].isKeyFrame {
				continue
			}
			record(interleavedIndexEntry{
				time:       track.samplelist[j].pts,
				moofOffset: uint64(moofOffset),
				trafNumber: trafNumber,
				trunNumber: uint64(r + 1),
				sampleNum:  uint64(j - run.start + 1),
			})
		}
	}

	traf := BasicBox{Type: [4]byte{'t', 'r', 'a', 'f'}}
	traf.Size = 8 + uint64(len(tfhd)+len(tfdt)+len(truns))
	offset, boxData := traf.Encode()
	copy(boxData[offset:], tfhd)
	offset += len(tfhd)
	copy(boxData[offset:], tfdt)
	offset += len(tfdt)
	copy(boxData[offset:], truns)
	offset += len(truns)
	return boxData
}

// writeInterleavedFragment writes one explicit fragment. If no track holds
// samples nothing is written and the mfhd sequence number is not consumed.
func (muxer *Movmuxer) writeInterleavedFragment() error {
	merged := muxer.mergeInterleavedSamples()
	if len(merged) == 0 {
		return nil
	}
	return muxer.writeInterleavedFragmentData(merged)
}

func (muxer *Movmuxer) writeInterleavedFragmentData(merged []interleavedSample) error {
	if muxer.nextFragmentId == 1 {
		ftypBox := makeFtypBox(mov_tag(iso5), 0x200, []uint32{mov_tag(iso5), mov_tag(iso6), mov_tag(mp41)})
		if err := interleaveWriteAll(muxer.writer, ftypBox); err != nil {
			return err
		}
		if err := muxer.writeMoov(muxer.writer); err != nil {
			return err
		}
	}
	moofOffset, err := muxer.writer.Seek(0, io.SeekCurrent)
	if err != nil {
		return err
	}

	// Remember where each encoded sample currently lives in its track buffer.
	sources := make([]interleavedSource, 0, len(merged))
	var payloadSize uint64
	for _, sample := range merged {
		track := muxer.tracks[sample.trackId]
		entry := &track.samplelist[sample.index]
		sources = append(sources, interleavedSource{
			trackId: sample.trackId,
			offset:  entry.offset,
			size:    entry.size,
		})
		entry.offset = payloadSize
		payloadSize += entry.size
	}

	mdatHeaderSize := uint64(8)
	if payloadSize+mdatHeaderSize > 0xFFFFFFFF {
		mdatHeaderSize = 16
	}

	mfhd := makeMfhdBox(muxer.nextFragmentId)
	moofSize := uint64(8 + len(mfhd))
	type trackPlan struct {
		track   *mp4track
		trafNo  uint64
		history uint32
	}
	plans := make([]trackPlan, 0, len(muxer.tracks))
	for id := uint32(1); id < muxer.nextTrackId; id++ {
		track, ok := muxer.tracks[id]
		if !ok || len(track.samplelist) == 0 {
			continue
		}
		plan := trackPlan{track: track, trafNo: uint64(len(plans) + 1), history: muxer.interleaveLastDur[id]}
		plans = append(plans, plan)
		provisional := makeInterleavedTraf(track, moofOffset, plan.trafNo, 0, plan.history, nil)
		moofSize += uint64(len(provisional))
	}
	moofToMdat := moofSize + mdatHeaderSize

	// Second pass: exact data offsets and index entries.
	indexEntries := make(map[uint32][]interleavedIndexEntry, len(plans))
	trafs := make([][]byte, 0, len(plans))
	for _, plan := range plans {
		var entries []interleavedIndexEntry
		if isVideo(plan.track.cid) {
			entries = make([]interleavedIndexEntry, 0, len(plan.track.samplelist))
		}
		traf := makeInterleavedTraf(plan.track, moofOffset, plan.trafNo, moofToMdat, plan.history,
			func(e interleavedIndexEntry) {
				if entries != nil {
					entries = append(entries, e)
				}
			})
		trafs = append(trafs, traf)
		if len(entries) > 0 {
			indexEntries[plan.track.trackId] = append(indexEntries[plan.track.trackId], entries...)
		}
	}

	moof := BasicBox{Type: [4]byte{'m', 'o', 'o', 'f'}}
	moof.Size = moofSize
	offset, moofBox := moof.Encode()
	copy(moofBox[offset:], mfhd)
	offset += len(mfhd)
	for _, traf := range trafs {
		copy(moofBox[offset:], traf)
		offset += len(traf)
	}

	mdat := BasicBox{Type: [4]byte{'m', 'd', 'a', 't'}}
	mdat.Size = mdatHeaderSize + payloadSize
	_, mdatBox := mdat.Encode64()

	if err := interleaveWriteAll(muxer.writer, moofBox); err != nil {
		return err
	}
	if err := interleaveWriteAll(muxer.writer, mdatBox[:mdatHeaderSize]); err != nil {
		return err
	}
	for _, source := range sources {
		track := muxer.tracks[source.trackId]
		ws := track.writer.(*fmp4WriterSeeker)
		start := int(source.offset)
		end := start + int(source.size)
		if end > len(ws.buffer) || start < 0 {
			return errors.New("sample data out of the staging buffer")
		}
		if err := interleaveWriteAll(muxer.writer, ws.buffer[start:end]); err != nil {
			return err
		}
	}

	// Record the duration that a future single-sample fragment inherits.
	for _, plan := range plans {
		muxer.interleaveLastDur[plan.track.trackId] = lastSampleDuration(plan.track, plan.history)
	}
	for id, entries := range indexEntries {
		muxer.interleaveIndex[id] = append(muxer.interleaveIndex[id], entries...)
	}

	for id := uint32(1); id < muxer.nextTrackId; id++ {
		track, ok := muxer.tracks[id]
		if !ok {
			continue
		}
		if ws, ok := track.writer.(*fmp4WriterSeeker); ok {
			ws.buffer = ws.buffer[:0]
			ws.offset = 0
		}
		track.clearSamples()
	}
	muxer.nextFragmentId++
	return nil
}

// ---- mfra / tfra -----------------------------------------------------------

// numberSize returns the number of bytes needed to store max (1 to 4).
func numberSize(max uint64) int {
	switch {
	case max <= 0xFF:
		return 1
	case max <= 0xFFFF:
		return 2
	case max <= 0xFFFFFF:
		return 3
	default:
		return 4
	}
}

func encodeInterleavedTfra(trackId uint32, entries []interleavedIndexEntry) []byte {
	var maxTraf, maxTrun, maxSample uint64
	for _, entry := range entries {
		if entry.trafNumber > maxTraf {
			maxTraf = entry.trafNumber
		}
		if entry.trunNumber > maxTrun {
			maxTrun = entry.trunNumber
		}
		if entry.sampleNum > maxSample {
			maxSample = entry.sampleNum
		}
	}
	trafSize := numberSize(maxTraf)
	trunSize := numberSize(maxTrun)
	sampleSize := numberSize(maxSample)

	boxSize := uint64(12 + 12 + len(entries)*(16+trafSize+trunSize+sampleSize))
	tfra := NewTrackFragmentRandomAccessBox(trackId)
	tfra.Box.Box.Size = boxSize
	offset, boxdata := tfra.Box.Encode()
	binary.BigEndian.PutUint32(boxdata[offset:], trackId)
	offset += 4
	// 26 reserved bits, then the three 2-bit length_size_of_* values.
	lengths := uint32((trafSize-1)<<4 | (trunSize-1)<<2 | (sampleSize - 1))
	binary.BigEndian.PutUint32(boxdata[offset:], lengths)
	offset += 4
	binary.BigEndian.PutUint32(boxdata[offset:], uint32(len(entries)))
	offset += 4
	for _, entry := range entries {
		binary.BigEndian.PutUint64(boxdata[offset:], entry.time)
		offset += 8
		binary.BigEndian.PutUint64(boxdata[offset:], entry.moofOffset)
		offset += 8
		writeBigEndianWidth(boxdata[offset:], entry.trafNumber, trafSize)
		offset += trafSize
		writeBigEndianWidth(boxdata[offset:], entry.trunNumber, trunSize)
		offset += trunSize
		writeBigEndianWidth(boxdata[offset:], entry.sampleNum, sampleSize)
		offset += sampleSize
	}
	return boxdata
}

func writeBigEndianWidth(dst []byte, value uint64, width int) {
	for i := 0; i < width; i++ {
		dst[width-1-i] = byte(value >> (8 * uint(i)))
	}
}

func (muxer *Movmuxer) writeInterleavedMfra() error {
	tfras := make([]byte, 0, 128)
	for id := uint32(1); id < muxer.nextTrackId; id++ {
		track, ok := muxer.tracks[id]
		if !ok || !isVideo(track.cid) {
			continue
		}
		entries := muxer.interleaveIndex[id]
		if len(entries) == 0 {
			continue
		}
		tfras = append(tfras, encodeInterleavedTfra(id, entries)...)
	}
	if len(tfras) == 0 {
		// No real key sample: do not fabricate a random access table.
		return nil
	}

	mfraSize := uint32(8 + len(tfras) + 16)
	mfro := NewMovieFragmentRandomAccessOffsetBox(mfraSize)
	_, mfroBox := mfro.Encode()

	mfra := BasicBox{Type: [4]byte{'m', 'f', 'r', 'a'}}
	mfra.Size = uint64(mfraSize)
	offset, mfraBox := mfra.Encode()
	copy(mfraBox[offset:], tfras)
	offset += len(tfras)
	copy(mfraBox[offset:], mfroBox)
	if err := interleaveWriteAll(muxer.writer, mfraBox); err != nil {
		return err
	}
	return nil
}
