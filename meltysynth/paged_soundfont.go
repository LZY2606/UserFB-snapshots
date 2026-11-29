package meltysynth

import (
	"errors"
	"fmt"
	"io"
)

// NewSoundFontReaderAt loads a 16-bit PCM SoundFont from a random-access
// source without reading the smpl payload. The source is retained by the
// returned SoundFont and is used to page samples in during synthesis; the
// caller owns it and must keep it alive and unchanged as long as the
// SoundFont (or any Synthesizer using it) is in use.
//
// Only the RIFF/list headers, the INFO list and the pdta list are read here.
// WaveData stays nil. 24-bit (sm24) and compressed samples are rejected.
//
// pageFrames is the number of int16 samples per cache page and must be at
// least 2. maxPages is the LRU capacity of the soundfont-wide page cache and
// must be at least 1. Page numbers are absolute sample coordinates over the
// whole smpl payload.
func NewSoundFontReaderAt(r io.ReaderAt, size int64, pageFrames, maxPages int) (*SoundFont, error) {
	if pageFrames < 2 {
		return nil, errors.New("meltysynth: pageFrames must be at least 2")
	}
	if maxPages < 1 {
		return nil, errors.New("meltysynth: maxPages must be at least 1")
	}

	layout, err := scanSoundFontLayout(r, size)
	if err != nil {
		return nil, err
	}

	infoReader := io.NewSectionReader(r, layout.info.offset+4, layout.info.size-4)
	info, err := readSoundFontInfoBody(infoReader, 4, int32(layout.info.size))
	if err != nil {
		return nil, err
	}

	pdtaReader := io.NewSectionReader(r, layout.pdta.offset+4, layout.pdta.size-4)
	parameters, err := readSoundFontParametersBody(pdtaReader, 4, int32(layout.pdta.size))
	if err != nil {
		if errors.Is(err, errSoundFontSampleHeadersMissing) {
			return nil, errors.New("the shdr sub-chunk was not found")
		}
		return nil, err
	}

	result := &SoundFont{
		Info:          info,
		BitsPerSample: 16,
		WaveData:      nil,
		SampleHeaders: parameters.sampleHeaders,
		Presets:       parameters.presets,
		Instruments:   parameters.instruments,
		sampleCount:   layout.sampleCount,
	}

	if err := validatePagedSampleLayout(result); err != nil {
		return nil, err
	}

	result.cache = newPageCache(r, layout.smpl.offset, result, int32(pageFrames), maxPages)
	return result, nil
}

// SampleCacheStats reports the page cache state of the SoundFont. Loads counts
// pages that were successfully read from the source. Eager SoundFonts made by
// NewSoundFont have no cache and report three zeros.
func (sf *SoundFont) SampleCacheStats() (residentPages int, capacityPages int, loads uint64) {
	if sf.cache == nil {
		return 0, 0, 0
	}
	resident, capacity := sf.cache.residency()
	return resident, capacity, sf.cache.loads
}

// validatePagedSampleLayout rejects metadata that would make the oscillator
// read outside the smpl payload. Eager loading leaves these failures to panic
// during render; the paged loader reports them up front.
func validatePagedSampleLayout(sf *SoundFont) error {
	limit := sf.sampleCount

	for i, header := range sf.SampleHeaders {
		if header.Start < 0 || header.End < header.Start || int64(header.End) > limit {
			return fmt.Errorf("sample header %d has an out-of-range address range [%d, %d)", i, header.Start, header.End)
		}
		if header.SampleRate <= 0 {
			return fmt.Errorf("sample header %d has an invalid sample rate %d", i, header.SampleRate)
		}
		if header.SampleType&^uint16(0x1F) != 0 {
			return fmt.Errorf("sample header %d has an unsupported (possibly compressed) sample type 0x%04X", i, header.SampleType)
		}
	}

	for _, instrument := range sf.Instruments {
		for _, region := range instrument.Regions {
			start := region.GetSampleStart()
			end := region.GetSampleEnd()
			// The oscillator always needs the sample after the last position,
			// so the end address must leave room for it.
			if start < 0 || end <= start || int64(end) > limit {
				return fmt.Errorf("instrument %q has an out-of-range sample range [%d, %d) for a pool of %d samples", instrument.Name, start, end, limit)
			}
			if region.GetSampleModes() != loop_NoLoop {
				startLoop := region.GetSampleStartLoop()
				endLoop := region.GetSampleEndLoop()
				if startLoop < start || endLoop > end || endLoop <= startLoop {
					return fmt.Errorf("instrument %q has an out-of-range loop range [%d, %d) inside [%d, %d)", instrument.Name, startLoop, endLoop, start, end)
				}
			}
		}
	}

	return nil
}
