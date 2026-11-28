package mp4

import (
	"bytes"
	"errors"
	"fmt"
	"io"
	"time"

	"github.com/nareix/joy4/av"
	"github.com/nareix/joy4/codec/aacparser"
	"github.com/nareix/joy4/codec/h264parser"
	"github.com/nareix/joy4/format/mp4/mp4io"
)

// Recognizable errors reported while reading external data references or
// building a stream from an unsupported sample table.
var (
	// ErrExternalReference is returned by a Demuxer created with NewDemuxer
	// when a sample lives in an external media resource. Use
	// NewDemuxerWithResolver to read such files.
	ErrExternalReference = errors.New("mp4: external data reference")

	// ErrMissingSampleTable means the track is missing a required sample table.
	ErrMissingSampleTable = errors.New("mp4: missing sample table")

	// ErrReferenceIndex means a sample_description_index or
	// data_reference_index is outside the range of the file's tables.
	ErrReferenceIndex = errors.New("mp4: data reference index out of range")

	// ErrUnsupportedReference means a 'dref' entry is not a version 0 'url '
	// entry, or an external 'url ' entry has no valid location string.
	ErrUnsupportedReference = errors.New("mp4: unsupported data reference")

	// ErrUnsupportedDescription means an 'stsd' entry is not an avc1/mp4a
	// description usable by this demuxer.
	ErrUnsupportedDescription = errors.New("mp4: unsupported sample description")

	// ErrDescriptionMismatch means the descriptions of one track do not share
	// the same codec configuration.
	ErrDescriptionMismatch = errors.New("mp4: sample descriptions have different codec configs")

	// ErrReferenceResolution means the resolver failed while opening a
	// location, or returned a nil reader.
	ErrReferenceResolution = errors.New("mp4: data reference resolution failed")
)

// dataRef is one resolved 'dref' entry. Self-contained entries live in the
// main file; the others are opened on demand through the resolver.
type dataRef struct {
	selfContained bool
	location      string
}

type Demuxer struct {
	r         io.ReadSeeker
	resolve   func(location string) (io.ReadSeeker, error)
	streams   []*Stream
	movieAtom *mp4io.Movie

	// resolved caches successfully resolved external readers by their original
	// location string. Failed resolutions are not cached so a later packet
	// read can retry the same location.
	resolved map[string]io.ReadSeeker
}

func NewDemuxer(r io.ReadSeeker) *Demuxer {
	return &Demuxer{
		r:        r,
		resolved: map[string]io.ReadSeeker{},
	}
}

// NewDemuxerWithResolver returns a Demuxer that reads external media resources
// through resolve. The main file r is used for self-contained entries. The
// location string is passed through unchanged; the demuxer itself never opens
// paths or performs network access.
func NewDemuxerWithResolver(r io.ReadSeeker, resolve func(location string) (io.ReadSeeker, error)) *Demuxer {
	return &Demuxer{
		r:        r,
		resolve:  resolve,
		resolved: map[string]io.ReadSeeker{},
	}
}

func (self *Demuxer) Streams() (streams []av.CodecData, err error) {
	if err = self.probe(); err != nil {
		return
	}
	for _, stream := range self.streams {
		streams = append(streams, stream.CodecData)
	}
	return
}

// readFullAt always seeks to the resource's absolute offset before reading so
// reads never depend on a cursor left behind by a previous operation.
func readFullAt(r io.ReadSeeker, pos int64, b []byte) (err error) {
	if _, err = r.Seek(pos, 0); err != nil {
		return
	}
	if _, err = io.ReadFull(r, b); err != nil {
		return
	}
	return
}

// openReference returns the reader for a data reference. Self-contained
// references use the main file. External references are resolved on first
// use and cached by their original location string.
func (self *Demuxer) openReference(ref dataRef) (io.ReadSeeker, error) {
	if ref.selfContained {
		return self.r, nil
	}
	if self.resolve == nil {
		return nil, fmt.Errorf("%w: location %q requires NewDemuxerWithResolver", ErrExternalReference, ref.location)
	}
	if r, ok := self.resolved[ref.location]; ok {
		return r, nil
	}
	r, err := self.resolve(ref.location)
	if err != nil {
		return nil, fmt.Errorf("%w: location %q: %v", ErrReferenceResolution, ref.location, err)
	}
	if r == nil {
		return nil, fmt.Errorf("%w: location %q: resolver returned nil", ErrReferenceResolution, ref.location)
	}
	self.resolved[ref.location] = r
	return r, nil
}

// sampleDescriptions returns the 'stsd' entries in file order, falling back to
// the legacy single-description fields for hand-built atoms.
func sampleDescriptions(sd *mp4io.SampleDesc) (entries []mp4io.Atom) {
	if sd == nil {
		return nil
	}
	if len(sd.Entries) > 0 {
		return sd.Entries
	}
	if sd.AVC1Desc != nil {
		entries = append(entries, sd.AVC1Desc)
	}
	if sd.MP4ADesc != nil {
		entries = append(entries, sd.MP4ADesc)
	}
	entries = append(entries, sd.Unknowns...)
	return
}

// parseURLLocation extracts the null-terminated location string of an external
// 'url ' entry. An external entry must end with a zero byte and its location
// must be non-empty.
func parseURLLocation(b []byte) (string, error) {
	if len(b) == 0 {
		return "", fmt.Errorf("%w: external url has no location", ErrUnsupportedReference)
	}
	i := bytes.IndexByte(b, 0)
	if i < 0 {
		return "", fmt.Errorf("%w: external url location is not zero-terminated", ErrUnsupportedReference)
	}
	if i == 0 {
		return "", fmt.Errorf("%w: external url location is empty", ErrUnsupportedReference)
	}
	return string(b[:i]), nil
}

// buildDataRefs converts the track's 'dref' table into dataRef entries, keeping
// file order. A track with no 'dref' is treated as one self-contained entry.
func buildDataRefs(track *mp4io.Track) (refs []dataRef, err error) {
	var refer *mp4io.DataRefer
	if track.Media != nil && track.Media.Info != nil && track.Media.Info.Data != nil {
		refer = track.Media.Info.Data.Refer
	}
	if refer == nil {
		return []dataRef{{selfContained: true}}, nil
	}
	if refer.Version != 0 {
		return nil, fmt.Errorf("%w: dref version %d", ErrUnsupportedReference, refer.Version)
	}
	entries := refer.Entries
	if len(entries) == 0 && refer.Url != nil {
		entries = []mp4io.Atom{refer.Url}
	}
	if len(entries) == 0 {
		return nil, fmt.Errorf("%w: dref has no entries", ErrUnsupportedReference)
	}
	for _, e := range entries {
		url, ok := e.(*mp4io.DataReferUrl)
		if !ok {
			return nil, fmt.Errorf("%w: dref entry %s", ErrUnsupportedReference, e.Tag())
		}
		if url.Version != 0 {
			return nil, fmt.Errorf("%w: url version %d", ErrUnsupportedReference, url.Version)
		}
		if url.Flags&0x000001 != 0 {
			refs = append(refs, dataRef{selfContained: true})
			continue
		}
		loc, perr := parseURLLocation(url.Location)
		if perr != nil {
			return nil, perr
		}
		refs = append(refs, dataRef{location: loc})
	}
	return refs, nil
}

func (self *Demuxer) probe() (err error) {
	if self.movieAtom != nil {
		return
	}

	var moov *mp4io.Movie
	var atoms []mp4io.Atom

	if atoms, err = mp4io.ReadFileAtoms(self.r); err != nil {
		return
	}
	if _, err = self.r.Seek(0, 0); err != nil {
		return
	}

	for _, atom := range atoms {
		if atom.Tag() == mp4io.MOOV {
			moov = atom.(*mp4io.Movie)
		}
	}

	if moov == nil {
		err = fmt.Errorf("mp4: 'moov' atom not found")
		return
	}

	streams := []*Stream{}
	for i, atrack := range moov.Tracks {
		stream := &Stream{
			trackAtom: atrack,
			demuxer:   self,
			idx:       i,
		}
		if atrack.Media != nil && atrack.Media.Info != nil && atrack.Media.Info.Sample != nil {
			stream.sample = atrack.Media.Info.Sample
			stream.timeScale = int64(atrack.Media.Header.TimeScale)
		} else {
			return fmt.Errorf("%w: stream[%d] has no sample table", ErrMissingSampleTable, i)
		}

		sample := stream.sample
		if sample.TimeToSample == nil {
			return fmt.Errorf("%w: stream[%d] has no stts", ErrMissingSampleTable, i)
		}
		if sample.SampleToChunk == nil || len(sample.SampleToChunk.Entries) == 0 {
			return fmt.Errorf("%w: stream[%d] has no stsc", ErrMissingSampleTable, i)
		}
		if sample.ChunkOffset == nil {
			return fmt.Errorf("%w: stream[%d] has no stco", ErrMissingSampleTable, i)
		}
		if sample.SampleSize == nil {
			return fmt.Errorf("%w: stream[%d] has no stsz", ErrMissingSampleTable, i)
		}

		descs := sampleDescriptions(sample.SampleDesc)
		// Skip tracks that carry no codec this demuxer understands, preserving
		// the previous behavior for ancillary tracks.
		supported := false
		for _, d := range descs {
			switch d.(type) {
			case *mp4io.AVC1Desc, *mp4io.MP4ADesc:
				supported = true
			}
		}
		if !supported {
			continue
		}

		refs, rerr := buildDataRefs(atrack)
		if rerr != nil {
			return rerr
		}

		var firstKind string
		var firstConf []byte
		var firstAVC1 *mp4io.AVC1Desc
		var firstMP4A *mp4io.MP4ADesc
		descRefs := make([]dataRef, 0, len(descs))
		for di, d := range descs {
			var kind string
			var conf []byte
			var refIdx int
			switch desc := d.(type) {
			case *mp4io.AVC1Desc:
				if desc.Conf == nil {
					return fmt.Errorf("%w: stream[%d] avc1[%d] has no avcC", ErrUnsupportedDescription, i, di)
				}
				kind, conf, refIdx = "avc1", desc.Conf.Data, int(desc.DataRefIdx)
				if di == 0 {
					firstAVC1 = desc
				}
			case *mp4io.MP4ADesc:
				if desc.Conf == nil {
					return fmt.Errorf("%w: stream[%d] mp4a[%d] has no esds", ErrUnsupportedDescription, i, di)
				}
				kind, conf, refIdx = "mp4a", desc.Conf.DecConfig, int(desc.DataRefIdx)
				if di == 0 {
					firstMP4A = desc
				}
			default:
				return fmt.Errorf("%w: stream[%d] stsd entry %s", ErrUnsupportedDescription, i, d.Tag())
			}
			if di == 0 {
				firstKind, firstConf = kind, conf
			} else if kind != firstKind || !bytes.Equal(conf, firstConf) {
				return fmt.Errorf("%w: stream[%d] description %d differs from description 1", ErrDescriptionMismatch, i, di+1)
			}
			if refIdx < 1 || refIdx > len(refs) {
				return fmt.Errorf("%w: stream[%d] description %d has data_reference_index %d", ErrReferenceIndex, i, di+1, refIdx)
			}
			descRefs = append(descRefs, refs[refIdx-1])
		}
		if len(descRefs) == 0 {
			return fmt.Errorf("%w: stream[%d] has no sample description", ErrMissingSampleTable, i)
		}
		for _, sc := range sample.SampleToChunk.Entries {
			if int(sc.SampleDescId) < 1 || int(sc.SampleDescId) > len(descRefs) {
				return fmt.Errorf("%w: stream[%d] sample_description_index %d", ErrReferenceIndex, i, sc.SampleDescId)
			}
		}
		stream.descRefs = descRefs

		switch firstKind {
		case "avc1":
			if stream.CodecData, err = h264parser.NewCodecDataFromAVCDecoderConfRecord(firstAVC1.Conf.Data); err != nil {
				return
			}
		case "mp4a":
			if stream.CodecData, err = aacparser.NewCodecDataFromMPEG4AudioConfigBytes(firstMP4A.Conf.DecConfig); err != nil {
				return
			}
		}
		streams = append(streams, stream)
	}

	self.streams = streams
	self.movieAtom = moov
	return
}

func (self *Stream) setSampleIndex(index int) (err error) {
	found := false
	start := 0
	self.chunkGroupIndex = 0

	for self.chunkIndex = range self.sample.ChunkOffset.Entries {
		if self.chunkGroupIndex+1 < len(self.sample.SampleToChunk.Entries) &&
			uint32(self.chunkIndex+1) == self.sample.SampleToChunk.Entries[self.chunkGroupIndex+1].FirstChunk {
			self.chunkGroupIndex++
		}
		n := int(self.sample.SampleToChunk.Entries[self.chunkGroupIndex].SamplesPerChunk)
		if index >= start && index < start+n {
			found = true
			self.sampleIndexInChunk = index - start
			break
		}
		start += n
	}
	if !found {
		err = fmt.Errorf("mp4: stream[%d]: cannot locate sample index in chunk", self.idx)
		return
	}

	if self.sample.SampleSize.SampleSize != 0 {
		self.sampleOffsetInChunk = int64(self.sampleIndexInChunk) * int64(self.sample.SampleSize.SampleSize)
	} else {
		if index >= len(self.sample.SampleSize.Entries) {
			err = fmt.Errorf("mp4: stream[%d]: sample index out of range", self.idx)
			return
		}
		self.sampleOffsetInChunk = int64(0)
		for i := index - self.sampleIndexInChunk; i < index; i++ {
			self.sampleOffsetInChunk += int64(self.sample.SampleSize.Entries[i])
		}
	}

	self.dts = int64(0)
	start = 0
	found = false
	self.sttsEntryIndex = 0
	for self.sttsEntryIndex < len(self.sample.TimeToSample.Entries) {
		entry := self.sample.TimeToSample.Entries[self.sttsEntryIndex]
		n := int(entry.Count)
		if index >= start && index < start+n {
			self.sampleIndexInSttsEntry = index - start
			self.dts += int64(index-start) * int64(entry.Duration)
			found = true
			break
		}
		start += n
		self.dts += int64(n) * int64(entry.Duration)
		self.sttsEntryIndex++
	}
	if !found {
		err = fmt.Errorf("mp4: stream[%d]: cannot locate sample index in stts entry", self.idx)
		return
	}

	if self.sample.CompositionOffset != nil && len(self.sample.CompositionOffset.Entries) > 0 {
		start = 0
		found = false
		self.cttsEntryIndex = 0
		for self.cttsEntryIndex < len(self.sample.CompositionOffset.Entries) {
			n := int(self.sample.CompositionOffset.Entries[self.cttsEntryIndex].Count)
			if index >= start && index < start+n {
				self.sampleIndexInCttsEntry = index - start
				found = true
				break
			}
			start += n
			self.cttsEntryIndex++
		}
		if !found {
			err = fmt.Errorf("mp4: stream[%d]: cannot locate sample index in ctts entry", self.idx)
			return
		}
	}

	if self.sample.SyncSample != nil {
		self.syncSampleIndex = 0
		for self.syncSampleIndex < len(self.sample.SyncSample.Entries)-1 {
			if self.sample.SyncSample.Entries[self.syncSampleIndex+1]-1 > uint32(index) {
				break
			}
			self.syncSampleIndex++
		}
	}

	if false {
		fmt.Printf("mp4: stream[%d]: setSampleIndex chunkGroupIndex=%d chunkIndex=%d sampleOffsetInChunk=%d\n",
			self.idx, self.chunkGroupIndex, self.chunkIndex, self.sampleOffsetInChunk)
	}

	self.sampleIndex = index
	return
}

func (self *Stream) isSampleValid() bool {
	if self.chunkIndex >= len(self.sample.ChunkOffset.Entries) {
		return false
	}
	if self.chunkGroupIndex >= len(self.sample.SampleToChunk.Entries) {
		return false
	}
	if self.sttsEntryIndex >= len(self.sample.TimeToSample.Entries) {
		return false
	}
	if self.sample.CompositionOffset != nil && len(self.sample.CompositionOffset.Entries) > 0 {
		if self.cttsEntryIndex >= len(self.sample.CompositionOffset.Entries) {
			return false
		}
	}
	if self.sample.SyncSample != nil {
		if self.syncSampleIndex >= len(self.sample.SyncSample.Entries) {
			return false
		}
	}
	if self.sample.SampleSize.SampleSize == 0 {
		if self.sampleIndex >= len(self.sample.SampleSize.Entries) {
			return false
		}
	}
	return true
}

func (self *Stream) incSampleIndex() (duration int64) {
	if false {
		fmt.Printf("incSampleIndex sampleIndex=%d sampleOffsetInChunk=%d sampleIndexInChunk=%d chunkGroupIndex=%d chunkIndex=%d\n",
			self.sampleIndex, self.sampleOffsetInChunk, self.sampleIndexInChunk, self.chunkGroupIndex, self.chunkIndex)
	}

	self.sampleIndexInChunk++
	if uint32(self.sampleIndexInChunk) == self.sample.SampleToChunk.Entries[self.chunkGroupIndex].SamplesPerChunk {
		self.chunkIndex++
		self.sampleIndexInChunk = 0
		self.sampleOffsetInChunk = int64(0)
	} else {
		if self.sample.SampleSize.SampleSize != 0 {
			self.sampleOffsetInChunk += int64(self.sample.SampleSize.SampleSize)
		} else {
			self.sampleOffsetInChunk += int64(self.sample.SampleSize.Entries[self.sampleIndex])
		}
	}

	if self.chunkGroupIndex+1 < len(self.sample.SampleToChunk.Entries) &&
		uint32(self.chunkIndex+1) == self.sample.SampleToChunk.Entries[self.chunkGroupIndex+1].FirstChunk {
		self.chunkGroupIndex++
	}

	sttsEntry := self.sample.TimeToSample.Entries[self.sttsEntryIndex]
	duration = int64(sttsEntry.Duration)
	self.sampleIndexInSttsEntry++
	self.dts += duration
	if uint32(self.sampleIndexInSttsEntry) == sttsEntry.Count {
		self.sampleIndexInSttsEntry = 0
		self.sttsEntryIndex++
	}

	if self.sample.CompositionOffset != nil && len(self.sample.CompositionOffset.Entries) > 0 {
		self.sampleIndexInCttsEntry++
		if uint32(self.sampleIndexInCttsEntry) == self.sample.CompositionOffset.Entries[self.cttsEntryIndex].Count {
			self.sampleIndexInCttsEntry = 0
			self.cttsEntryIndex++
		}
	}

	if self.sample.SyncSample != nil {
		entries := self.sample.SyncSample.Entries
		if self.syncSampleIndex+1 < len(entries) && entries[self.syncSampleIndex+1]-1 == uint32(self.sampleIndex+1) {
			self.syncSampleIndex++
		}
	}

	self.sampleIndex++
	return
}

func (self *Stream) sampleCount() int {
	if self.sample.SampleSize.SampleSize == 0 {
		chunkGroupIndex := 0
		count := 0
		for chunkIndex := range self.sample.ChunkOffset.Entries {
			n := int(self.sample.SampleToChunk.Entries[chunkGroupIndex].SamplesPerChunk)
			count += n
			if chunkGroupIndex+1 < len(self.sample.SampleToChunk.Entries) &&
				uint32(chunkIndex+1) == self.sample.SampleToChunk.Entries[chunkGroupIndex+1].FirstChunk {
				chunkGroupIndex++
			}
		}
		return count
	} else {
		return len(self.sample.SampleSize.Entries)
	}
}

func (self *Demuxer) ReadPacket() (pkt av.Packet, err error) {
	if err = self.probe(); err != nil {
		return
	}
	if len(self.streams) == 0 {
		err = errors.New("mp4: no streams available while trying to read a packet")
		return
	}

	// Pick the earliest pending sample across the tracks that still have
	// samples. Ties go to the earlier track. A stream that reached its end
	// simply returns no packet; the other tracks keep being scheduled.
	var chosen *Stream
	var chosenidx int
	for i, stream := range self.streams {
		if !stream.isSampleValid() {
			continue
		}
		if chosen == nil || stream.tsToTime(stream.dts) < chosen.tsToTime(chosen.dts) {
			chosen = stream
			chosenidx = i
		}
	}
	if chosen == nil {
		err = io.EOF
		return
	}
	if false {
		fmt.Printf("ReadPacket: chosen index=%v time=%v\n", chosen.idx, chosen.tsToTime(chosen.dts))
	}
	tm := chosen.tsToTime(chosen.dts)
	if pkt, err = chosen.readPacket(); err != nil {
		// Resolution, seek, or short read failures leave every stream's
		// sample/time/keyframe state untouched so the read can be retried.
		return
	}
	pkt.Time = tm
	pkt.Idx = int8(chosenidx)
	return
}

func (self *Demuxer) CurrentTime() (tm time.Duration) {
	if len(self.streams) > 0 {
		stream := self.streams[0]
		tm = stream.tsToTime(stream.dts)
	}
	return
}

func (self *Demuxer) SeekToTime(tm time.Duration) (err error) {
	for _, stream := range self.streams {
		if stream.Type().IsVideo() {
			if err = stream.seekToTime(tm); err != nil {
				return
			}
			tm = stream.tsToTime(stream.dts)
			break
		}
	}

	for _, stream := range self.streams {
		if !stream.Type().IsVideo() {
			if err = stream.seekToTime(tm); err != nil {
				return
			}
		}
	}

	return
}

func (self *Stream) readPacket() (pkt av.Packet, err error) {
	if !self.isSampleValid() {
		err = io.EOF
		return
	}
	//fmt.Println("readPacket", self.sampleIndex)

	chunkOffset := self.sample.ChunkOffset.Entries[self.chunkIndex]
	sampleSize := uint32(0)
	if self.sample.SampleSize.SampleSize != 0 {
		sampleSize = self.sample.SampleSize.SampleSize
	} else {
		sampleSize = self.sample.SampleSize.Entries[self.sampleIndex]
	}

	// The chunk's 'stsc' entry selects the sample description, which points
	// at the data reference (main file or an external resource). Chunk
	// offsets are relative to the start of that resource.
	descIdx := int(self.sample.SampleToChunk.Entries[self.chunkGroupIndex].SampleDescId)
	if descIdx < 1 || descIdx > len(self.descRefs) {
		err = fmt.Errorf("%w: stream[%d] chunk %d sample_description_index %d", ErrReferenceIndex, self.idx, self.chunkIndex+1, descIdx)
		return
	}
	ref := self.descRefs[descIdx-1]

	var r io.ReadSeeker
	if r, err = self.demuxer.openReference(ref); err != nil {
		return
	}

	sampleOffset := int64(chunkOffset) + self.sampleOffsetInChunk
	pkt.Data = make([]byte, sampleSize)
	// Always seek to the resource's absolute offset before reading; never
	// rely on where the resource's cursor was left previously.
	if err = readFullAt(r, sampleOffset, pkt.Data); err != nil {
		return
	}

	if self.sample.SyncSample != nil && self.syncSampleIndex < len(self.sample.SyncSample.Entries) {
		if self.sample.SyncSample.Entries[self.syncSampleIndex]-1 == uint32(self.sampleIndex) {
			pkt.IsKeyFrame = true
		}
	}

	//println("pts/dts", self.ptsEntryIndex, self.dtsEntryIndex)
	if self.sample.CompositionOffset != nil && len(self.sample.CompositionOffset.Entries) > 0 {
		cts := int64(self.sample.CompositionOffset.Entries[self.cttsEntryIndex].Offset)
		pkt.CompositionTime = self.tsToTime(cts)
	}

	self.incSampleIndex()

	return
}

func (self *Stream) seekToTime(tm time.Duration) (err error) {
	index := self.timeToSampleIndex(tm)
	if err = self.setSampleIndex(index); err != nil {
		return
	}
	if false {
		fmt.Printf("stream[%d]: seekToTime index=%v time=%v cur=%v\n", self.idx, index, tm, self.tsToTime(self.dts))
	}
	return
}

func (self *Stream) timeToSampleIndex(tm time.Duration) int {
	targetTs := self.timeToTs(tm)
	targetIndex := 0

	startTs := int64(0)
	endTs := int64(0)
	startIndex := 0
	endIndex := 0
	found := false
	for _, entry := range self.sample.TimeToSample.Entries {
		endTs = startTs + int64(entry.Count*entry.Duration)
		endIndex = startIndex + int(entry.Count)
		if targetTs >= startTs && targetTs < endTs {
			targetIndex = startIndex + int((targetTs-startTs)/int64(entry.Duration))
			found = true
		}
		startTs = endTs
		startIndex = endIndex
	}
	if !found {
		if targetTs < 0 {
			targetIndex = 0
		} else {
			targetIndex = endIndex - 1
		}
	}

	if self.sample.SyncSample != nil {
		entries := self.sample.SyncSample.Entries
		for i := len(entries) - 1; i >= 0; i-- {
			if entries[i]-1 < uint32(targetIndex) {
				targetIndex = int(entries[i] - 1)
				break
			}
		}
	}

	return targetIndex
}
