package mp4

import (
	"encoding/binary"
	"fmt"
	"io"
	"sort"
)

// WithFragmentInterleave switches fragmented MP4 output to explicit,
// decode-time-order interleaving.
//
// It is only valid together with MP4_FLAG_FRAGMENT: plain (non-fragmented)
// MP4 and MP4_FLAG_DASH output are rejected at construction time.
//
// When enabled, fragment boundaries are defined solely by FlushFragment and
// WriteTrailer; the muxer never slices a fragment automatically on keyframes.
// Inside one fragment all tracks' samples are merged by ascending DTS (ties
// are broken by track ID, and samples of one track keep their submission
// order). The mdat body is written in that merged order. Each track with
// samples owns exactly one traf (trafs are ordered by track ID and empty
// tracks get no traf), and every maximal run of a track's samples that is
// contiguous inside the interleaved mdat becomes one trun whose data_offset
// addresses the real mdat position.
//
// The final mfra/tfra carries one entry per actual key sample of every video
// track, with real moof offsets and 1-based traf/trun/sample coordinates and
// variable-width number fields.
func WithFragmentInterleave() MuxerOption {
	return func(muxer *Movmuxer) {
		muxer.fragmentInterleave = true
	}
}

// ilKeyEntry is one tfra row collected while writing an interleaved fragment.
type ilKeyEntry struct {
	trackID      uint32
	time         uint64 // sample PTS in the track timescale (always 1000 here)
	moofOffset   uint64 // absolute file offset of the containing moof box
	trafNumber   uint32 // 1-based ordinal of the traf inside that moof
	trunNumber   uint32 // 1-based ordinal of the trun inside the traf
	sampleNumber uint32 // 1-based ordinal of the key sample inside the trun
}

// ilPlannedSample is one fragment sample after the global DTS merge.
type ilPlannedSample struct {
	track    *mp4track
	index    int    // index into track.samplelist for this fragment
	mediaOff uint64 // offset of the sample payload inside the mdat payload
}

// ilRun is one maximal contiguous segment of a track's samples in the mdat.
type ilRun struct {
	start      int // first index in track.samplelist (inclusive)
	end        int // last index in track.samplelist (exclusive)
	mediaStart uint64
	number     uint32 // 1-based trun ordinal within the traf
	durations  []uint32
}

// ilTraf is the per-track fragment layout.
type ilTraf struct {
	track  *mp4track
	number uint32 // 1-based traf ordinal within the moof (active trafs only)
	runs   []*ilRun
}

// ilWriteAll writes every byte of p to w, surfacing both write errors and
// silent short writes to the caller.
func ilWriteAll(w io.Writer, p []byte) error {
	for len(p) > 0 {
		n, err := w.Write(p)
		if err != nil {
			return err
		}
		if n <= 0 || n > len(p) {
			return io.ErrShortWrite
		}
		if n < len(p) {
			// A well-behaved Writer returns an error together with a short
			// count; a silent short write is still a truncated output.
			return io.ErrShortWrite
		}
		p = p[n:]
	}
	return nil
}

// ilFail marks the interleave muxer as failed. Any later Write,
// FlushFragment or WriteTrailer returns the stored error without touching
// the underlying writer.
func (muxer *Movmuxer) ilFail(err error) error {
	if err != nil {
		muxer.ilFailed = true
		muxer.ilErr = err
	}
	return err
}

func (muxer *Movmuxer) ilReady() error {
	if muxer.ilFailed {
		return muxer.ilErr
	}
	return nil
}

func (muxer *Movmuxer) writeInterleave(trackID uint32, data []byte, pts, dts uint64) error {
	if err := muxer.ilReady(); err != nil {
		return err
	}
	track := muxer.tracks[trackID]
	if track == nil {
		return muxer.ilFail(fmt.Errorf("mp4: unknown track id %d", trackID))
	}
	if err := track.writeSample(data, pts, dts); err != nil {
		return muxer.ilFail(err)
	}
	return nil
}

func (muxer *Movmuxer) writeInterleaveTrailer() error {
	if err := muxer.ilReady(); err != nil {
		return err
	}
	if muxer.ilTrailerDone {
		// Repeated WriteTrailer is a no-op: the mfra was already written.
		return nil
	}
	if err := muxer.flushInterleaveFragment(); err != nil {
		return err
	}
	if err := muxer.writeInterleaveMfra(); err != nil {
		return muxer.ilFail(err)
	}
	muxer.ilTrailerDone = true
	return nil
}

// flushInterleaveFragment emits one explicitly delimited interleaved fragment.
// A fragment without any sample produces no bytes and does not consume the
// mfhd sequence number.
func (muxer *Movmuxer) flushInterleaveFragment() error {
	if err := muxer.ilReady(); err != nil {
		return err
	}

	// Finish samples still held in the per-track encoding caches (this is
	// where the last video access unit lives until track.flush).
	for id := uint32(1); id < muxer.nextTrackId; id++ {
		track := muxer.tracks[id]
		if track == nil {
			continue
		}
		if err := track.flush(); err != nil {
			return muxer.ilFail(err)
		}
	}

	// Collect active tracks in track-ID order and all of their samples.
	trafs := make([]*ilTraf, 0, len(muxer.tracks))
	ordered := make([]ilPlannedSample, 0)
	for id := uint32(1); id < muxer.nextTrackId; id++ {
		track := muxer.tracks[id]
		if track == nil || len(track.samplelist) == 0 {
			continue
		}
		traf := &ilTraf{track: track, number: uint32(len(trafs) + 1)}
		trafs = append(trafs, traf)
		for i := range track.samplelist {
			ordered = append(ordered, ilPlannedSample{track: track, index: i})
		}
	}
	if len(ordered) == 0 {
		return nil
	}

	// Merge by DTS ascending; equal DTS breaks by track ID; the sort is
	// stable so samples of one track keep their original (DTS) order.
	sort.SliceStable(ordered, func(a, b int) bool {
		sa := ordered[a].track.samplelist[ordered[a].index]
		sb := ordered[b].track.samplelist[ordered[b].index]
		if sa.dts != sb.dts {
			return sa.dts < sb.dts
		}
		return ordered[a].track.trackId < ordered[b].track.trackId
	})

	// Assign mdat payload offsets in merged order.
	var mediaSize uint64
	for i := range ordered {
		sample := &ordered[i]
		sample.mediaOff = mediaSize
		mediaSize += sample.track.samplelist[sample.index].size
	}

	if muxer.ilTailDuration == nil {
		muxer.ilTailDuration = make(map[uint32]uint32)
	}

	// Group each track's samples into maximal mdat-contiguous runs and resolve
	// the per-sample durations.
	byTrack := make(map[uint32][]*ilPlannedSample, len(trafs))
	for i := range ordered {
		p := &ordered[i]
		byTrack[p.track.trackId] = append(byTrack[p.track.trackId], p)
	}
	var keys []ilKeyEntry
	for _, traf := range trafs {
		track := traf.track
		samples := byTrack[track.trackId]
		runStart := 0
		for j := 1; j <= len(samples); j++ {
			if j < len(samples) {
				prevEntry := track.samplelist[samples[j-1].index]
				cur := samples[j]
				contiguous := cur.mediaOff == samples[j-1].mediaOff+prevEntry.size
				if contiguous {
					continue
				}
			}
			run := muxer.buildIlRun(traf, samples, runStart, j)
			traf.runs = append(traf.runs, run)
			for k := run.start; k < run.end; k++ {
				entry := track.samplelist[k]
				if isVideo(track.cid) && entry.isKeyFrame {
					keys = append(keys, ilKeyEntry{
						trackID:      track.trackId,
						time:         entry.pts,
						trafNumber:   traf.number,
						trunNumber:   run.number,
						sampleNumber: uint32(k - run.start + 1),
					})
				}
			}
			runStart = j
		}
	}

	// The first emitted fragment writes the init segment (ftyp + moov).
	if muxer.nextFragmentId == 1 {
		ftypBox := makeFtypBox(mov_tag(iso5), 0x200, []uint32{mov_tag(iso5), mov_tag(iso6), mov_tag(mp41)})
		if err := ilWriteAll(muxer.writer, ftypBox); err != nil {
			return muxer.ilFail(err)
		}
		if err := muxer.writeMoov(muxer.writer); err != nil {
			return muxer.ilFail(err)
		}
	}

	moofOffset, err := muxer.writer.Seek(0, io.SeekCurrent)
	if err != nil {
		return muxer.ilFail(err)
	}

	// Two-pass addressing: trun sizes are independent of the data_offset
	// value, so encode once with placeholder offsets to learn the moof size,
	// then encode for real with offsets anchored at the final moof start.
	_, moofTotal, err := muxer.encodeIlMoof(trafs, moofOffset, 0)
	if err != nil {
		return muxer.ilFail(err)
	}
	moofBytes, _, err := muxer.encodeIlMoof(trafs, moofOffset, moofTotal+8)
	if err != nil {
		return muxer.ilFail(err)
	}

	// Emit only the 8-byte mdat header; BasicBox.Encode would allocate the
	// whole declared box, so encode a size-8 header and patch the real size.
	mdatHeader := BasicBox{Type: [4]byte{'m', 'd', 'a', 't'}, Size: 8}
	_, mdatBox := mdatHeader.Encode()
	binary.BigEndian.PutUint32(mdatBox[0:4], uint32(mediaSize)+8)

	if err := ilWriteAll(muxer.writer, moofBytes); err != nil {
		return muxer.ilFail(err)
	}
	if err := ilWriteAll(muxer.writer, mdatBox); err != nil {
		return muxer.ilFail(err)
	}

	// Write the mdat body in the global DTS merge order, straight from the
	// per-track encoding buffers (no decoding or re-encoding).
	for i := range ordered {
		p := &ordered[i]
		track := p.track
		ws, ok := track.writer.(*fmp4WriterSeeker)
		if !ok {
			return muxer.ilFail(fmt.Errorf("mp4: interleave track %d has no fragment buffer", track.trackId))
		}
		entry := track.samplelist[p.index]
		start := int(entry.offset)
		end := start + int(entry.size)
		if start < 0 || end > len(ws.buffer) || start > end {
			return muxer.ilFail(fmt.Errorf("mp4: sample %d of track %d out of fragment buffer", p.index, track.trackId))
		}
		if err := ilWriteAll(muxer.writer, ws.buffer[start:end]); err != nil {
			return muxer.ilFail(err)
		}
	}

	// Publish the key-frame index with the real moof file position.
	for i := range keys {
		keys[i].moofOffset = uint64(moofOffset)
		muxer.ilKeyIndex = append(muxer.ilKeyIndex, keys[i])
	}

	// Release this fragment's per-track buffers and sample lists.
	for _, traf := range trafs {
		track := traf.track
		if ws, ok := track.writer.(*fmp4WriterSeeker); ok {
			ws.buffer = ws.buffer[:0]
			ws.offset = 0
		}
		track.clearSamples()
	}
	muxer.nextFragmentId++
	return nil
}

// buildIlRun resolves the run's per-sample durations using the explicit
// fragment duration rules:
//   - every sample except the track's last sample in this fragment uses the
//     DTS difference to the next same-track sample;
//   - the fragment's last sample reuses the previous same-track interval;
//   - a single-sample fragment reuses the previous fragment's tail duration
//     for that track (default 1 when there is no history).
func (muxer *Movmuxer) buildIlRun(traf *ilTraf, samples []*ilPlannedSample, lo, hi int) *ilRun {
	track := traf.track
	run := &ilRun{
		start:      samples[lo].index,
		end:        samples[hi-1].index + 1,
		mediaStart: samples[lo].mediaOff,
		number:     uint32(len(traf.runs) + 1),
		durations:  make([]uint32, 0, hi-lo),
	}
	fragmentCount := len(track.samplelist)
	for k := lo; k < hi; k++ {
		index := samples[k].index
		var duration uint32
		switch {
		case index < fragmentCount-1:
			duration = uint32(track.samplelist[index+1].dts - track.samplelist[index].dts)
		case fragmentCount >= 2:
			duration = uint32(track.samplelist[fragmentCount-1].dts - track.samplelist[fragmentCount-2].dts)
			muxer.ilTailDuration[track.trackId] = duration
		default:
			if prev, ok := muxer.ilTailDuration[track.trackId]; ok {
				duration = prev
			} else {
				duration = 1
			}
			muxer.ilTailDuration[track.trackId] = duration
		}
		run.durations = append(run.durations, duration)
	}
	return run
}

// encodeIlMoof builds the complete moof box. dataAddend is added to every
// trun data_offset; the real call passes moofTotal+8 (moof bytes plus the
// 8-byte mdat header) so offsets are relative to the moof start, matching
// the tfhd default-base-is-moof base used by the demuxer.
func (muxer *Movmuxer) encodeIlMoof(trafs []*ilTraf, moofOffset int64, dataAddend uint64) ([]byte, uint64, error) {
	mfhd := makeMfhdBox(muxer.nextFragmentId)
	trafBytes := make([][]byte, len(trafs))
	bodySize := len(mfhd)
	for i, traf := range trafs {
		b := encodeIlTraf(traf, uint64(moofOffset), dataAddend)
		trafBytes[i] = b
		bodySize += len(b)
	}
	moofTotal := uint64(8 + bodySize)

	moof := BasicBox{Type: [4]byte{'m', 'o', 'o', 'f'}, Size: moofTotal}
	offset, moofBox := moof.Encode()
	if uint64(len(moofBox)) != moofTotal {
		return nil, 0, fmt.Errorf("mp4: internal moof size mismatch %d != %d", len(moofBox), moofTotal)
	}
	copy(moofBox[offset:], mfhd)
	offset += len(mfhd)
	for _, b := range trafBytes {
		copy(moofBox[offset:], b)
		offset += len(b)
	}
	return moofBox, moofTotal, nil
}

func encodeIlTraf(traf *ilTraf, moofOffset uint64, dataAddend uint64) []byte {
	track := traf.track
	firstRun := traf.runs[0]
	firstEntry := track.samplelist[firstRun.start]

	tfhdFlags := TF_FLAG_SAMPLE_DESCRIPTION_INDEX_PRESENT |
		TF_FLAG_DEAAULT_BASE_IS_MOOF |
		TF_FLAG_DEFAULT_SAMPLE_DURATION_PRESENT |
		TF_FLAG_DEFAULT_SAMPLE_SIZE_PRESENT |
		TF_FLAG_DEAAULT_SAMPLE_FLAGS_PRESENT
	tfhd := NewTrackFragmentHeaderBox(track.trackId)
	tfhd.BaseDataOffset = moofOffset
	tfhd.DefaultSampleDuration = firstRun.durations[0]
	tfhd.DefaultSampleSize = uint32(firstEntry.size)
	if isVideo(track.cid) {
		tfhd.DefaultSampleFlags = MOV_FRAG_SAMPLE_FLAG_DEPENDS_YES | MOV_FRAG_SAMPLE_FLAG_IS_NON_SYNC
	} else {
		tfhd.DefaultSampleFlags = MOV_FRAG_SAMPLE_FLAG_DEPENDS_NO
	}
	tfhd.Box.Flags[0] = uint8(tfhdFlags >> 16)
	tfhd.Box.Flags[1] = uint8(tfhdFlags >> 8)
	tfhd.Box.Flags[2] = uint8(tfhdFlags)
	_, tfhdBox := tfhd.Encode()

	tfdtBox := makeTfdtBox(track)

	var trunBoxes []byte
	for _, run := range traf.runs {
		trunBoxes = append(trunBoxes, encodeIlTrun(track, run, dataAddend+run.mediaStart)...)
	}

	trafBox := BasicBox{Type: [4]byte{'t', 'r', 'a', 'f'}}
	trafBox.Size = 8 + uint64(len(tfhdBox)+len(tfdtBox)+len(trunBoxes))
	offset, boxData := trafBox.Encode()
	copy(boxData[offset:], tfhdBox)
	offset += len(tfhdBox)
	copy(boxData[offset:], tfdtBox)
	offset += len(tfdtBox)
	copy(boxData[offset:], trunBoxes)
	return boxData
}

func ilSampleFlags(track *mp4track, keyFrame bool) uint32 {
	if isVideo(track.cid) && !keyFrame {
		// Non-sync video sample that depends on an earlier reference.
		return MOV_FRAG_SAMPLE_FLAG_DEPENDS_YES | MOV_FRAG_SAMPLE_FLAG_IS_NON_SYNC
	}
	// Sync samples (audio and video key frames) do not depend on others.
	return MOV_FRAG_SAMPLE_FLAG_DEPENDS_NO
}

func encodeIlTrun(track *mp4track, run *ilRun, dataOffset uint64) []byte {
	flags := uint32(TR_FLAG_DATA_OFFSET) |
		TR_FLAG_DATA_SAMPLE_DURATION |
		TR_FLAG_DATA_SAMPLE_SIZE |
		TR_FLAG_DATA_SAMPLE_FLAGS
	ctsPresent := false
	for k := run.start; k < run.end; k++ {
		if track.samplelist[k].pts != track.samplelist[k].dts {
			ctsPresent = true
			break
		}
	}
	if ctsPresent {
		flags |= TR_FLAG_DATA_SAMPLE_COMPOSITION_TIME
	}

	trun := NewTrackRunBox() // version 1: signed composition time offset
	trun.Box.Flags[0] = uint8(flags >> 16)
	trun.Box.Flags[1] = uint8(flags >> 8)
	trun.Box.Flags[2] = uint8(flags)
	trun.SampleCount = uint32(run.end - run.start)
	trun.Dataoffset = int32(dataOffset)
	trun.EntryList = &movtrun{entrys: make([]trunEntry, 0, run.end-run.start)}
	for i, k := 0, run.start; k < run.end; k, i = k+1, i+1 {
		entry := track.samplelist[k]
		trun.EntryList.entrys = append(trun.EntryList.entrys, trunEntry{
			sampleDuration:              run.durations[i],
			sampleSize:                  uint32(entry.size),
			sampleFlags:                 ilSampleFlags(track, entry.isKeyFrame),
			sampleCompositionTimeOffset: uint32(entry.pts - entry.dts),
		})
	}
	_, boxData := trun.Encode()
	return boxData
}

// ilNumberWidth returns the number of bytes (1..4) needed to store maxValue.
func ilNumberWidth(maxValue uint64) uint8 {
	switch {
	case maxValue <= 0xFF:
		return 1
	case maxValue <= 0xFFFF:
		return 2
	case maxValue <= 0xFFFFFF:
		return 3
	default:
		return 4
	}
}

func ilPutWidth(buf []byte, width int, value uint64) {
	for i := 0; i < width; i++ {
		buf[i] = byte(value >> uint(8*(width-1-i)))
	}
}

// encodeIlTfra builds one version-1 tfra box for a single video track. The
// three coordinate columns use the narrowest width that fits their maxima,
// and the length_size fields encode width-1 per ISO 14496-12.
func encodeIlTfra(trackID uint32, entries []ilKeyEntry) []byte {
	var maxTraf, maxTrun, maxSample uint64
	for _, e := range entries {
		if uint64(e.trafNumber) > maxTraf {
			maxTraf = uint64(e.trafNumber)
		}
		if uint64(e.trunNumber) > maxTrun {
			maxTrun = uint64(e.trunNumber)
		}
		if uint64(e.sampleNumber) > maxSample {
			maxSample = uint64(e.sampleNumber)
		}
	}
	widthTraf := int(ilNumberWidth(maxTraf))
	widthTrun := int(ilNumberWidth(maxTrun))
	widthSample := int(ilNumberWidth(maxSample))

	size := 8 + 4 + 4 + 4 + 4 + len(entries)*(16+widthTraf+widthTrun+widthSample)
	buf := make([]byte, size)
	binary.BigEndian.PutUint32(buf[0:4], uint32(size))
	copy(buf[4:8], []byte("tfra"))
	buf[8] = 1 // version 1: 64-bit time and moof_offset
	// buf[9:12] flags = 0
	binary.BigEndian.PutUint32(buf[12:16], trackID)
	binary.BigEndian.PutUint32(buf[16:20],
		uint32(widthTraf-1)<<4|uint32(widthTrun-1)<<2|uint32(widthSample-1))
	binary.BigEndian.PutUint32(buf[20:24], uint32(len(entries)))

	off := 24
	for _, e := range entries {
		binary.BigEndian.PutUint64(buf[off:], e.time)
		off += 8
		binary.BigEndian.PutUint64(buf[off:], e.moofOffset)
		off += 8
		ilPutWidth(buf[off:], widthTraf, uint64(e.trafNumber))
		off += widthTraf
		ilPutWidth(buf[off:], widthTrun, uint64(e.trunNumber))
		off += widthTrun
		ilPutWidth(buf[off:], widthSample, uint64(e.sampleNumber))
		off += widthSample
	}
	return buf
}

// writeInterleaveMfra writes the final mfra box: one tfra per video track
// that has at least one actual key sample (tracks without key frames are not
// indexed), followed by a correct mfro. An audio-only output gets an mfra
// containing only the mfro.
func (muxer *Movmuxer) writeInterleaveMfra() error {
	groupOrder := make([]uint32, 0)
	groups := make(map[uint32][]ilKeyEntry)
	for _, entry := range muxer.ilKeyIndex {
		if _, ok := groups[entry.trackID]; !ok {
			groupOrder = append(groupOrder, entry.trackID)
		}
		groups[entry.trackID] = append(groups[entry.trackID], entry)
	}
	sort.Slice(groupOrder, func(i, j int) bool { return groupOrder[i] < groupOrder[j] })

	var tfraBody []byte
	for _, trackID := range groupOrder {
		tfraBody = append(tfraBody, encodeIlTfra(trackID, groups[trackID])...)
	}

	mfraTotal := uint32(8 + len(tfraBody) + 16) // mfra header + tfras + mfro(16)
	_, mfroBytes := NewMovieFragmentRandomAccessOffsetBox(mfraTotal).Encode()

	mfra := BasicBox{Type: [4]byte{'m', 'f', 'r', 'a'}, Size: uint64(mfraTotal)}
	offset, mfraBox := mfra.Encode()
	copy(mfraBox[offset:], tfraBody)
	copy(mfraBox[offset+len(tfraBody):], mfroBytes)
	return ilWriteAll(muxer.writer, mfraBox)
}
