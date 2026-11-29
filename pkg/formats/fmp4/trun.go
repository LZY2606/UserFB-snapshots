package fmp4

import (
	"fmt"

	amp4 "github.com/abema/go-mp4"
)

// trunEntry is the parsed content of a single trun entry,
// with tfhd defaults already applied.
type trunEntry struct {
	duration  uint32
	ptsOffset int32
	isNonSync bool
	size      uint32
}

// checkTrunSampleCount prevents RAM exhaustion due to unlimited Trun unmarshaling.
// rawBox must point to the start of the trun box.
func checkTrunSampleCount(rawBox []byte) error {
	if len(rawBox) >= 16 {
		sampleCount := uint32(rawBox[12])<<24 | uint32(rawBox[13])<<16 | uint32(rawBox[14])<<8 | uint32(rawBox[15])
		if sampleCount > maxSamplesPerTrun {
			return fmt.Errorf("sample count (%d) exceeds maximum (%d)", sampleCount, maxSamplesPerTrun)
		}
	}
	return nil
}

// parseTrunEntries interprets the entries of a trun box, applying defaults
// from tfhd and decoding signed composition time offsets.
// It is shared by Parts.Unmarshal and the Recorder recovery scanner.
func parseTrunEntries(trun *amp4.Trun, tfhd *amp4.Tfhd) ([]trunEntry, error) {
	if len(trun.Entries) == 0 {
		return nil, nil
	}

	trunFlags := uint16(trun.Flags[1])<<8 | uint16(trun.Flags[2])
	if (trunFlags & trunFlagDataOffsetPreset) == 0 {
		return nil, fmt.Errorf("unsupported flags")
	}

	entries := make([]trunEntry, len(trun.Entries))

	for i, e := range trun.Entries {
		en := &entries[i]

		if (trunFlags & trunFlagSampleDurationPresent) != 0 {
			en.duration = e.SampleDuration
		} else {
			en.duration = tfhd.DefaultSampleDuration
		}

		if trun.Version == 0 {
			en.ptsOffset = int32(e.SampleCompositionTimeOffsetV0)
		} else {
			en.ptsOffset = e.SampleCompositionTimeOffsetV1
		}

		var sampleFlags uint32
		if (trunFlags & trunFlagSampleFlagsPresent) != 0 {
			sampleFlags = e.SampleFlags
		} else {
			sampleFlags = tfhd.DefaultSampleFlags
		}
		en.isNonSync = ((sampleFlags & sampleFlagIsNonSyncSample) != 0)

		if (trunFlags & trunFlagSampleSizePresent) != 0 {
			en.size = e.SampleSize
		} else {
			en.size = tfhd.DefaultSampleSize
		}
	}

	return entries, nil
}

// trunDataOffset returns the absolute offset of the sample data of a trun,
// given the absolute offset of the containing moof
// (tfhd default-base-is-moof layout).
func trunDataOffset(moofOffset uint64, trun *amp4.Trun) uint64 {
	return uint64(trun.DataOffset) + moofOffset
}

// trunEntriesSize returns the sum of the sizes of parsed trun entries.
func trunEntriesSize(entries []trunEntry) uint64 {
	var n uint64
	for _, e := range entries {
		n += uint64(e.size)
	}
	return n
}

// trunEntriesDuration returns the sum of the durations of parsed trun entries.
func trunEntriesDuration(entries []trunEntry) uint64 {
	var n uint64
	for _, e := range entries {
		n += uint64(e.duration)
	}
	return n
}
