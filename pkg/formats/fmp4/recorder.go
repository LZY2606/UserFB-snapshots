package fmp4

import (
	"bytes"
	"encoding/binary"
	"fmt"
	"io"
	"math"

	amp4 "github.com/abema/go-mp4"

	"github.com/bluenviron/mediacommon/v2/pkg/formats/fmp4/seekablebuffer"
	"github.com/bluenviron/mediacommon/v2/pkg/formats/mp4/codecs"
)

// tfhd flag default-base-is-moof, the only tfhd layout written by Recorder.
const tfhdFlagDefaultBaseIsMoof = 0x020000

// RecordingFile is the file a Recorder appends parts to.
// Closing the file is responsibility of the caller.
type RecordingFile interface {
	io.ReadWriteSeeker
	Truncate(size int64) error
	Sync() error
}

type recorderSample struct {
	dts    uint64
	sample *Sample
}

type recorderTrack struct {
	id int
	// whether any sample has been accepted, queued or committed
	started bool
	// required DTS of the next sample (end of the last accepted one)
	nextDTS uint64
	queue   []*recorderSample
}

// Recorder records a fMP4 stream into a single file, in a way that survives
// restarts: when reopened on the same file, completely written parts are
// preserved and a partially written trailing part is rolled back.
//
// The supported track combination is one H264 track with an optional
// MPEG4Audio track, or a single MPEG4Audio track.
type Recorder struct {
	file      RecordingFile
	initBytes []byte
	tracks    []*recorderTrack
	nextSeq   uint64
	err       error
}

// OpenRecorder creates a Recorder on top of a file.
//
// If the file is empty, the init segment generated from init is written.
// If the file already contains a recording, its init segment must be
// byte-identical to the one generated from init, complete moof/mdat groups
// are validated and used to restore the recording state, and an incomplete
// trailing group is truncated away. The file is left positioned at the end
// of the valid data.
func OpenRecorder(file RecordingFile, init *Init) (*Recorder, error) {
	if init == nil {
		return nil, fmt.Errorf("init is nil")
	}

	err := validateRecorderInit(init)
	if err != nil {
		return nil, err
	}

	var initBuf seekablebuffer.Buffer
	err = init.Marshal(&initBuf)
	if err != nil {
		return nil, fmt.Errorf("invalid init: %w", err)
	}

	r := &Recorder{
		file:      file,
		initBytes: bytes.Clone(initBuf.Bytes()),
		nextSeq:   1,
	}

	for _, track := range init.Tracks {
		r.tracks = append(r.tracks, &recorderTrack{id: track.ID})
	}

	startPos, err := file.Seek(0, io.SeekCurrent)
	if err != nil {
		return nil, err
	}

	size, err := file.Seek(0, io.SeekEnd)
	if err != nil {
		return nil, err
	}

	if size == 0 {
		err = r.writeInit()
		if err != nil {
			return nil, err
		}
		return r, nil
	}

	err = r.recover(size, startPos)
	if err != nil {
		return nil, err
	}

	return r, nil
}

// WriteSample queues a sample for writing.
// Queued samples are written to file by the next Commit.
//
// Duration must be positive and Payload must not be empty.
// The first sample of a track can start from any DTS, while following
// samples must start exactly at the end of the previous one, including
// samples committed in previous sessions.
func (r *Recorder) WriteSample(trackID int, dts uint64, sample *Sample) error {
	if r.err != nil {
		return r.err
	}

	track := r.findTrack(trackID)
	if track == nil {
		return fmt.Errorf("unknown track ID %d", trackID)
	}

	if sample == nil {
		return fmt.Errorf("sample is nil")
	}

	if sample.Duration == 0 {
		return fmt.Errorf("invalid sample duration")
	}

	if len(sample.Payload) == 0 {
		return fmt.Errorf("empty sample payload")
	}

	end := dts + uint64(sample.Duration)
	if end < dts {
		return fmt.Errorf("DTS + duration overflows")
	}

	if track.started && dts != track.nextDTS {
		return fmt.Errorf("non-contiguous DTS on track %d: expected %d, got %d", trackID, track.nextDTS, dts)
	}

	track.queue = append(track.queue, &recorderSample{
		dts: dts,
		sample: &Sample{
			Duration:        sample.Duration,
			PTSOffset:       sample.PTSOffset,
			IsNonSyncSample: sample.IsNonSyncSample,
			Payload:         bytes.Clone(sample.Payload),
		},
	})
	track.started = true
	track.nextDTS = end

	return nil
}

// Commit writes all queued samples to file, as a single moof/mdat group.
// An empty commit performs no I/O and consumes no sequence number.
// The sequence number and the track ends are published only after the group
// has been written and synced. A write or sync failure puts the session in a
// terminal state: further calls return the same error and the file is not
// touched anymore.
func (r *Recorder) Commit() error {
	if r.err != nil {
		return r.err
	}

	part := Part{
		SequenceNumber: uint32(r.nextSeq),
	}

	for _, track := range r.tracks {
		if len(track.queue) == 0 {
			continue
		}

		pt := &PartTrack{
			ID:       track.id,
			BaseTime: track.queue[0].dts,
		}
		for _, qs := range track.queue {
			pt.Samples = append(pt.Samples, qs.sample)
		}
		part.Tracks = append(part.Tracks, pt)
	}

	if len(part.Tracks) == 0 {
		return nil
	}

	if r.nextSeq > math.MaxUint32 {
		return fmt.Errorf("sequence numbers exhausted")
	}

	// encode the whole part in memory, with the production logic, so that all
	// offsets (including trun data offsets) are solved before touching the file.
	var buf seekablebuffer.Buffer
	err := part.Marshal(&buf)
	if err != nil {
		return err
	}

	// append the part sequentially at the end of the file.
	_, err = r.file.Seek(0, io.SeekEnd)
	if err == nil {
		err = writeFull(r.file, buf.Bytes())
	}
	if err == nil {
		err = r.file.Sync()
	}
	if err != nil {
		r.err = err
		return err
	}

	r.nextSeq++
	for _, track := range r.tracks {
		track.queue = nil
	}

	return nil
}

func (r *Recorder) findTrack(trackID int) *recorderTrack {
	for _, track := range r.tracks {
		if track.id == trackID {
			return track
		}
	}
	return nil
}

func (r *Recorder) writeInit() error {
	_, err := r.file.Seek(0, io.SeekStart)
	if err != nil {
		return err
	}

	err = writeFull(r.file, r.initBytes)
	if err != nil {
		return err
	}

	return r.file.Sync()
}

// recover validates an existing recording and restores the recording state
// from it. On success, the file is positioned at the end of the valid data.
func (r *Recorder) recover(size int64, startPos int64) error {
	initLen := int64(len(r.initBytes))

	if size < initLen {
		r.file.Seek(startPos, io.SeekStart) //nolint:errcheck
		return fmt.Errorf("file contains an incomplete init segment")
	}

	head, err := readFileAt(r.file, 0, initLen)
	if err != nil {
		r.file.Seek(startPos, io.SeekStart) //nolint:errcheck
		return err
	}

	if !bytes.Equal(head, r.initBytes) {
		// leave the file and the cursor untouched.
		r.file.Seek(startPos, io.SeekStart) //nolint:errcheck
		return fmt.Errorf("init segment does not match the provided Init")
	}

	validEnd, truncated, err := r.scanGroups(initLen, size)
	if err != nil {
		return err
	}

	if truncated {
		err = r.file.Truncate(validEnd)
		if err != nil {
			return err
		}
	}

	_, err = r.file.Seek(validEnd, io.SeekStart)
	if err != nil {
		return err
	}

	if truncated {
		err = r.file.Sync()
		if err != nil {
			return err
		}
	}

	return nil
}

// scanGroups validates the moof/mdat groups that follow the init segment and
// recovers the next sequence number and the per-track decode time ends.
// Media payloads are skipped, never read. It returns the end of the valid
// data and whether an incomplete trailing group has been found.
func (r *Recorder) scanGroups(pos int64, size int64) (int64, bool, error) {
	for pos < size {
		groupStart := pos

		remaining := size - pos
		if remaining < 8 {
			// half of a box header: incomplete trailing group.
			return groupStart, true, nil
		}

		header, err := readFileAt(r.file, pos, 8)
		if err != nil {
			return 0, false, err
		}

		moofSize := uint64(binary.BigEndian.Uint32(header))
		if string(header[4:8]) != "moof" {
			return 0, false, fmt.Errorf("unexpected box '%s' at offset %d", string(header[4:8]), pos)
		}

		if moofSize < 8 {
			return 0, false, fmt.Errorf("invalid moof size")
		}

		if moofSize > uint64(remaining) {
			// declared payload not fully written: incomplete trailing group.
			return groupStart, true, nil
		}

		moofEnd := pos + int64(moofSize)

		// a complete moof must be followed by a complete mdat.
		remaining = size - moofEnd
		if remaining < 8 {
			return groupStart, true, nil
		}

		header, err = readFileAt(r.file, moofEnd, 8)
		if err != nil {
			return 0, false, err
		}

		mdatSize := uint64(binary.BigEndian.Uint32(header))
		if string(header[4:8]) != "mdat" {
			return 0, false, fmt.Errorf("moof at offset %d not followed by mdat", pos)
		}

		if mdatSize < 8 {
			return 0, false, fmt.Errorf("invalid mdat size")
		}

		if mdatSize > uint64(remaining) {
			return groupStart, true, nil
		}

		mdatEnd := moofEnd + int64(mdatSize)

		// the group is structurally complete: read and validate the moof.
		moof, err := readFileAt(r.file, pos, int64(moofSize))
		if err != nil {
			return 0, false, err
		}

		err = r.validateGroup(moof, uint64(pos), uint64(moofEnd+8), uint64(mdatEnd))
		if err != nil {
			return 0, false, err
		}

		pos = mdatEnd
	}

	return pos, false, nil
}

// validateGroup checks a complete moof/mdat group against the recording
// state and, on success, publishes the next sequence number and track ends.
func (r *Recorder) validateGroup(
	moof []byte,
	moofOffset uint64,
	mdatPayloadStart uint64,
	mdatPayloadEnd uint64,
) error {
	seq, trafs, err := parseRecorderMoof(moof)
	if err != nil {
		return err
	}

	if uint64(seq) != r.nextSeq {
		return fmt.Errorf("non-consecutive sequence number: expected %d, found %d", r.nextSeq, seq)
	}

	if len(trafs) == 0 {
		return fmt.Errorf("moof without traf")
	}

	type trackEnd struct {
		track *recorderTrack
		end   uint64
	}

	seen := make(map[uint32]struct{})
	ends := make([]trackEnd, 0, len(trafs))
	cursor := mdatPayloadStart

	for _, traf := range trafs {
		track := r.findTrack(int(traf.trackID))
		if track == nil {
			return fmt.Errorf("unknown track ID %d", traf.trackID)
		}

		if _, ok := seen[traf.trackID]; ok {
			return fmt.Errorf("duplicated track ID %d", traf.trackID)
		}
		seen[traf.trackID] = struct{}{}

		if track.started && traf.baseTime != track.nextDTS {
			return fmt.Errorf("discontinuous decode time on track %d", traf.trackID)
		}

		// sample data of each traf must start exactly where the previous one
		// ended, and the last one must exactly close the mdat payload.
		if trunDataOffset(moofOffset, traf.trun) != cursor {
			return fmt.Errorf("sample data of track %d does not match its mdat", traf.trackID)
		}

		for _, e := range traf.entries {
			if e.size == 0 {
				return fmt.Errorf("invalid sample size")
			}
		}
		cursor += trunEntriesSize(traf.entries)

		end := traf.baseTime + trunEntriesDuration(traf.entries)
		if end < traf.baseTime {
			return fmt.Errorf("decode time overflow on track %d", traf.trackID)
		}

		ends = append(ends, trackEnd{track: track, end: end})
	}

	if cursor != mdatPayloadEnd {
		return fmt.Errorf("sample data does not exactly fill its mdat")
	}

	r.nextSeq++
	for _, e := range ends {
		e.track.started = true
		e.track.nextDTS = e.end
	}

	return nil
}

// recoveredTraf is the parsed content of a traf box found during recovery.
type recoveredTraf struct {
	trackID  uint32
	baseTime uint64
	trun     *amp4.Trun
	entries  []trunEntry
}

// parseRecorderMoof parses the moof of a group written by Recorder
// (mfhd, then one traf per track, each with tfhd/tfdt and a single trun).
func parseRecorderMoof(moof []byte) (uint32, []*recoveredTraf, error) {
	type readState int

	const (
		waitingMoof readState = iota
		waitingMfhd
		waitingTraf
		waitingTfdtTfhdTrun
	)

	state := waitingMoof
	var seq uint32
	hasMfhd := false
	var trafs []*recoveredTraf
	var curTraf *recoveredTraf
	var tfhd *amp4.Tfhd
	hasTfdt := false
	trunCount := 0

	_, err := amp4.ReadBoxStructure(bytes.NewReader(moof), func(h *amp4.ReadHandle) (any, error) {
		if h.BoxInfo.IsSupportedType() {
			switch h.BoxInfo.Type.String() {
			case "moof":
				if state != waitingMoof {
					return nil, fmt.Errorf("unexpected moof")
				}
				state = waitingMfhd
				return h.Expand()

			case "mfhd":
				if state != waitingMfhd {
					return nil, fmt.Errorf("unexpected mfhd")
				}

				box, _, err := h.ReadPayload()
				if err != nil {
					return nil, err
				}
				mfhd := box.(*amp4.Mfhd)

				seq = mfhd.SequenceNumber
				hasMfhd = true
				state = waitingTraf

			case "traf":
				if state != waitingTraf && state != waitingTfdtTfhdTrun {
					return nil, fmt.Errorf("unexpected traf")
				}

				if curTraf != nil {
					if tfhd == nil || !hasTfdt || trunCount != 1 {
						return nil, fmt.Errorf("incomplete traf")
					}
				}

				curTraf = &recoveredTraf{}
				trafs = append(trafs, curTraf)
				tfhd = nil
				hasTfdt = false
				trunCount = 0
				state = waitingTfdtTfhdTrun
				return h.Expand()

			case "tfhd":
				if state != waitingTfdtTfhdTrun || tfhd != nil {
					return nil, fmt.Errorf("unexpected tfhd")
				}

				box, _, err := h.ReadPayload()
				if err != nil {
					return nil, err
				}
				tfhd = box.(*amp4.Tfhd)

				flags := uint32(tfhd.Flags[0])<<16 | uint32(tfhd.Flags[1])<<8 | uint32(tfhd.Flags[2])
				if flags != tfhdFlagDefaultBaseIsMoof {
					return nil, fmt.Errorf("unsupported tfhd flags")
				}

				curTraf.trackID = tfhd.TrackID

			case "tfdt":
				if state != waitingTfdtTfhdTrun || hasTfdt {
					return nil, fmt.Errorf("unexpected tfdt")
				}

				box, _, err := h.ReadPayload()
				if err != nil {
					return nil, err
				}
				tfdt := box.(*amp4.Tfdt)

				curTraf.baseTime = tfdt.GetBaseMediaDecodeTime()
				hasTfdt = true

			case "trun":
				if state != waitingTfdtTfhdTrun || tfhd == nil {
					return nil, fmt.Errorf("unexpected trun")
				}

				trunCount++
				if trunCount > 1 {
					return nil, fmt.Errorf("multiple trun in a traf")
				}

				err := checkTrunSampleCount(moof[h.BoxInfo.Offset:])
				if err != nil {
					return nil, err
				}

				box, _, err := h.ReadPayload()
				if err != nil {
					return nil, err
				}
				trun := box.(*amp4.Trun)

				entries, err := parseTrunEntries(trun, tfhd)
				if err != nil {
					return nil, err
				}

				if len(entries) == 0 {
					return nil, fmt.Errorf("trun without samples")
				}

				curTraf.trun = trun
				curTraf.entries = entries
			}
		}

		return nil, nil
	})
	if err != nil {
		return 0, nil, err
	}

	if !hasMfhd {
		return 0, nil, fmt.Errorf("missing mfhd")
	}

	if state == waitingTfdtTfhdTrun {
		if tfhd == nil || !hasTfdt || trunCount != 1 {
			return 0, nil, fmt.Errorf("incomplete traf")
		}
	}

	return seq, trafs, nil
}

// validateRecorderInit checks that the track combination is one supported by
// Recorder: one H264 track with an optional MPEG4Audio track, or a single
// MPEG4Audio track.
func validateRecorderInit(init *Init) error {
	if len(init.Tracks) == 0 {
		return fmt.Errorf("no tracks provided")
	}

	if len(init.Tracks) > 2 {
		return fmt.Errorf("unsupported track combination")
	}

	var hasVideo, hasAudio bool
	ids := make(map[int]struct{})

	for _, track := range init.Tracks {
		if track == nil {
			return fmt.Errorf("nil track")
		}

		if track.ID <= 0 || uint64(track.ID) > math.MaxUint32 {
			return fmt.Errorf("invalid track ID %d", track.ID)
		}

		if _, ok := ids[track.ID]; ok {
			return fmt.Errorf("duplicated track ID %d", track.ID)
		}
		ids[track.ID] = struct{}{}

		if track.TimeScale == 0 {
			return fmt.Errorf("invalid timescale of track %d", track.ID)
		}

		switch track.Codec.(type) {
		case *codecs.H264:
			if hasVideo {
				return fmt.Errorf("unsupported track combination")
			}
			hasVideo = true

		case *codecs.MPEG4Audio:
			if hasAudio {
				return fmt.Errorf("unsupported track combination")
			}
			hasAudio = true

		default:
			return fmt.Errorf("unsupported codec of track %d", track.ID)
		}
	}

	return nil
}

func writeFull(w io.Writer, data []byte) error {
	n, err := w.Write(data)
	if err != nil {
		return err
	}
	if n != len(data) {
		return io.ErrShortWrite
	}
	return nil
}

func readFileAt(f io.ReadSeeker, pos int64, size int64) ([]byte, error) {
	_, err := f.Seek(pos, io.SeekStart)
	if err != nil {
		return nil, err
	}

	buf := make([]byte, size)
	_, err = io.ReadFull(f, buf)
	if err != nil {
		return nil, err
	}

	return buf, nil
}
