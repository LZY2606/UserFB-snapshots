// Copyright 2026 Hajime Hoshi
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.
// You may obtain a copy of the License at
//
//     http://www.apache.org/licenses/LICENSE-2.0
//
// Unless required by applicable law or agreed to in writing, software
// distributed under the License is distributed on an "AS IS" BASIS,
// WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
// See the License for the specific language governing permissions and
// limitations under the License.

package frame

import "github.com/hajimehoshi/go-mp3/internal/consts"

// Spectral block layout kinds reported by DecodeSpectral.
const (
	// SpectralBlockLong means the granule/channel uses long windows: every
	// reported band is a long scalefactor band with Window == -1 and
	// coefficient indices Start..Start+Count-1 in the 576-line vector.
	SpectralBlockLong = 0
	// SpectralBlockShort means pure short blocks: each short scalefactor
	// band is split into three windows (Window 0..2). After the decoder's
	// short reorder the coefficients of band Start..Start+Count-1 for
	// window w live at indices 3*(Start+j)+w.
	SpectralBlockShort = 1
	// SpectralBlockMixed means a mixed block: the low 36 coefficients use
	// long windows (long scalefactor bands 0..7, Window == -1) and the
	// remaining high part uses short windows for short scalefactor bands
	// 3..12 with the same post-reorder indexing as SpectralBlockShort.
	// The long and short ranges are disjoint and together cover all 576
	// coefficients exactly once.
	SpectralBlockMixed = 2
)

// SpectralBand is the sum of squared coefficients for one scalefactor band
// (or one short-window band) observed at the point where dequantization,
// short reorder and joint-stereo restoration have finished but antialiasing
// has not run yet.
type SpectralBand struct {
	Granule int
	Channel int
	Block   int
	Band    int
	Window  int // -1 for long-window bands; 0..2 for short windows
	Start   int // long: first coefficient index; short: per-window frequency line base
	Count   int // number of frequency lines in this band/window
	Energy  float64
}

// SpectralChannelObs is the observation for one granule/channel.
type SpectralChannelObs struct {
	Channel int
	// Coeff is a copy of the 576 coefficients at the observation point, so
	// callers (and independent checkers) can recompute energies after the
	// frame continues into antialiasing/IMDCT and overwrites the vector.
	Coeff [consts.SamplesPerGr]float32
	Bands []SpectralBand
}

// SpectralGranuleObs groups the per-channel observations of one granule.
type SpectralGranuleObs struct {
	Granule  int
	Channels []SpectralChannelObs
}

// spectralBandEnergy sums x*x over exactly the coefficients belonging to one
// reported band/window. For short windows the indices follow the actual
// post-reorder layout (frequency line major, window minor).
func spectralBandEnergy(coeff [consts.SamplesPerGr]float32, window, start, count int) float64 {
	var energy float64
	if window < 0 {
		for j := 0; j < count; j++ {
			x := float64(coeff[start+j])
			energy += x * x
		}
		return energy
	}
	for j := 0; j < count; j++ {
		x := float64(coeff[3*(start+j)+window])
		energy += x * x
	}
	return energy
}

// spectralChannelObs computes the band energies for one granule/channel at
// the prescribed pipeline point. It is read-only with respect to the frame:
// it copies the coefficient vector and never mutates decoder state.
func (f *Frame) spectralChannelObs(gr, ch int) SpectralChannelObs {
	longIndices, shortIndices := getSfBandIndicesArray(&f.header)
	coeff := f.mainData.Is[gr][ch]

	obs := SpectralChannelObs{Channel: ch}
	copy(obs.Coeff[:], coeff[:])

	add := func(block, band, window, start, count int) {
		obs.Bands = append(obs.Bands, SpectralBand{
			Granule: gr,
			Channel: ch,
			Block:   block,
			Band:    band,
			Window:  window,
			Start:   start,
			Count:   count,
			Energy:  spectralBandEnergy(coeff, window, start, count),
		})
	}

	shortBlock := f.sideInfo.WinSwitchFlag[gr][ch] == 1 && f.sideInfo.BlockType[gr][ch] == 2
	switch {
	case shortBlock && f.sideInfo.MixedBlockFlag[gr][ch] != 0:
		// Mixed block: the first 36 coefficients (two polyphase subbands)
		// are decoded with long windows. They are grouped by the long
		// scalefactor bands 0..7 whose boundaries end at 36.
		for sfb := 0; sfb < 8; sfb++ {
			add(SpectralBlockMixed, sfb, -1,
				longIndices[sfb], longIndices[sfb+1]-longIndices[sfb])
		}
		// The high part is short. The bitstream signals short scalefactor
		// bands 3..11; index 12 is the implicit final region the reorder
		// walks to the terminal boundary 192. After reorder, band sfb's
		// window w coefficients sit at 3*(shortIndices[sfb]+j)+w.
		for sfb := 3; sfb < len(shortIndices)-1; sfb++ {
			count := shortIndices[sfb+1] - shortIndices[sfb]
			for win := 0; win < 3; win++ {
				add(SpectralBlockMixed, sfb, win, shortIndices[sfb], count)
			}
		}
	case shortBlock:
		// Pure short blocks: all short scalefactor groups (0..12, with 12
		// the implicit terminal region) split into three windows.
		for sfb := 0; sfb < len(shortIndices)-1; sfb++ {
			count := shortIndices[sfb+1] - shortIndices[sfb]
			for win := 0; win < 3; win++ {
				add(SpectralBlockShort, sfb, win, shortIndices[sfb], count)
			}
		}
	default:
		// Long blocks: one energy per long scalefactor band across the
		// whole 576-line vector.
		for sfb := 0; sfb < len(longIndices)-1; sfb++ {
			add(SpectralBlockLong, sfb, -1,
				longIndices[sfb], longIndices[sfb+1]-longIndices[sfb])
		}
	}
	return obs
}

// DecodeSpectral runs the exact original Layer-3 decoding pipeline for the
// frame and returns the same PCM bytes as Decode together with per-granule
// band-energy observations taken after dequantization, short reorder and
// joint-stereo restoration and before antialiasing.
func (f *Frame) DecodeSpectral() ([]byte, []SpectralGranuleObs) {
	out := make([]byte, f.header.BytesPerFrame())
	nch := f.header.NumberOfChannels()

	observations := make([]SpectralGranuleObs, 0, f.header.Granules())
	for gr := 0; gr < f.header.Granules(); gr++ {
		for ch := 0; ch < nch; ch++ {
			f.requantize(gr, ch)
			f.reorder(gr, ch)
		}
		f.stereo(gr)

		gobs := SpectralGranuleObs{Granule: gr}
		for ch := 0; ch < nch; ch++ {
			gobs.Channels = append(gobs.Channels, f.spectralChannelObs(gr, ch))
		}
		observations = append(observations, gobs)

		// Original PCM synthesis stages, unchanged from Decode.
		for ch := 0; ch < nch; ch++ {
			f.antialias(gr, ch)
			f.hybridSynthesis(gr, ch)
			f.frequencyInversion(gr, ch)
			f.subbandSynthesis(gr, ch, out[consts.SamplesPerGr*4*gr:])
		}
	}
	return out, observations
}
