package fmp4

import (
	"bytes"
	"fmt"
	"io"

	amp4 "github.com/abema/go-mp4"
)

const (
	maxSamplesPerTrun = 120 * 160 // 120fps * 60 seconds
)

// Parts is a sequence of fMP4 parts.
type Parts []*Part

// Unmarshal decodes one or more fMP4 parts.
func (ps *Parts) Unmarshal(byts []byte) error {
	type readState int

	const (
		waitingMoof readState = iota
		waitingMfhd
		waitingTraf
		waitingTfdtTfhdTrun
	)

	state := waitingMoof
	var curPart *Part
	var moofOffset uint64
	var curTrack *PartTrack
	var tfdt *amp4.Tfdt
	var tfhd *amp4.Tfhd

	_, err := amp4.ReadBoxStructure(bytes.NewReader(byts), func(h *amp4.ReadHandle) (any, error) {
		if h.BoxInfo.IsSupportedType() {
			switch h.BoxInfo.Type.String() {
			case "moof":
				if state != waitingMoof {
					return nil, fmt.Errorf("unexpected moof")
				}

				curPart = &Part{}
				*ps = append(*ps, curPart)
				moofOffset = h.BoxInfo.Offset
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

				curPart.SequenceNumber = mfhd.SequenceNumber
				state = waitingTraf

			case "traf":
				if state != waitingTraf && state != waitingTfdtTfhdTrun {
					return nil, fmt.Errorf("unexpected traf")
				}

				if curTrack != nil {
					if tfdt == nil || tfhd == nil {
						return nil, fmt.Errorf("parse error")
					}
				}

				curTrack = &PartTrack{}
				curPart.Tracks = append(curPart.Tracks, curTrack)
				tfdt = nil
				tfhd = nil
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

				curTrack.ID = int(tfhd.TrackID)

			case "tfdt":
				if state != waitingTfdtTfhdTrun || tfdt != nil {
					return nil, fmt.Errorf("unexpected tfdt")
				}

				box, _, err := h.ReadPayload()
				if err != nil {
					return nil, err
				}
				tfdt = box.(*amp4.Tfdt)

				curTrack.BaseTime = tfdt.GetBaseMediaDecodeTime()

			case "trun":
				if state != waitingTfdtTfhdTrun || tfhd == nil {
					return nil, fmt.Errorf("unexpected trun")
				}

				err := checkTrunSampleCount(byts[h.BoxInfo.Offset:])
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

				if len(entries) != 0 {
					existing := len(curTrack.Samples)
					tmp := make([]*Sample, existing+len(entries))
					copy(tmp, curTrack.Samples)
					curTrack.Samples = tmp

					pos := trunDataOffset(moofOffset, trun)
					if uint64(len(byts)) < pos {
						return nil, fmt.Errorf("invalid data_offset / moof_offset")
					}

					ptr := byts[pos:]

					for i, e := range entries {
						if e.size == 0 || len(ptr) < int(e.size) {
							return nil, fmt.Errorf("invalid sample size")
						}

						curTrack.Samples[existing+i] = &Sample{
							Duration:        e.duration,
							PTSOffset:       e.ptsOffset,
							IsNonSyncSample: e.isNonSync,
							Payload:         ptr[:e.size],
						}
						ptr = ptr[e.size:]
					}
				}

			case "mdat":
				if state != waitingTraf && state != waitingTfdtTfhdTrun {
					return nil, fmt.Errorf("unexpected mdat")
				}

				if curTrack != nil {
					if tfdt == nil || tfhd == nil {
						return nil, fmt.Errorf("parse error")
					}
				}

				state = waitingMoof
			}
		}

		return nil, nil
	})
	if err != nil {
		return err
	}

	if state != waitingMoof {
		return fmt.Errorf("decode error")
	}

	return nil
}

// Marshal encodes a one or more fMP4 part.
func (ps Parts) Marshal(w io.WriteSeeker) error {
	for _, p := range ps {
		err := p.Marshal(w)
		if err != nil {
			return err
		}
	}
	return nil
}
