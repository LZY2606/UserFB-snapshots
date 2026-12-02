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

package mp3

import (
	"io"

	"github.com/hajimehoshi/go-mp3/internal/consts"
	"github.com/hajimehoshi/go-mp3/internal/frame"
)

// SpectralBlockKind identifies the window layout of an observed
// granule/channel.
type SpectralBlockKind int

const (
	// SpectralBlockLong: long-window scalefactor bands only.
	SpectralBlockLong SpectralBlockKind = frame.SpectralBlockLong
	// SpectralBlockShort: pure short blocks, three windows per band.
	SpectralBlockShort SpectralBlockKind = frame.SpectralBlockShort
	// SpectralBlockMixed: mixed block; the low bands are long windows and
	// the high bands are split into three short windows.
	SpectralBlockMixed SpectralBlockKind = frame.SpectralBlockMixed
)

// SpectralBandLevel is the sum of squared coefficients for one scalefactor
// band (or one short-window band) at the spectral observation point: the
// coefficients have been dequantized, short-reordered and joint-stereo
// restored, but have not yet passed antialiasing.
type SpectralBandLevel struct {
	// Granule is the granule index inside the decoded frame.
	Granule int
	// Channel is the delivered output channel: 0 is left, 1 is right.
	// A mono source is duplicated to both channels, so both channels carry
	// identical levels and match the two delivered PCM channels.
	Channel int
	// Block is the long/short/mixed layout of this granule/channel.
	Block SpectralBlockKind
	// Band is the scalefactor band index (long sfb 0..21; short sfb 0..12
	// where 12 is the implicit terminal short region; for mixed blocks the
	// long bands are 0..7 and the short bands are 3..12).
	Band int
	// Window is -1 for long-window bands and 0..2 for short windows.
	Window int
	// Start is the first frequency line of the band: for long bands it is
	// the direct coefficient index; for short bands the coefficient index
	// of frequency line j in window w is 3*(Start+j)+Window.
	Start int
	// Count is the number of frequency lines in the band/window.
	Count int
	// Energy is sum(coeff[i]^2) over exactly the band's coefficients.
	Energy float64
}

// SpectralReport is the spectral observation for one granule. Every report
// is delivered exactly once through the observer, at the moment the reader
// first delivers PCM bytes belonging to that granule. The Bands slice is
// owned by the report and is never reused or mutated by later frames.
type SpectralReport struct {
	// FrameIndex is the zero-based index of the decoded frame.
	FrameIndex int64
	// Granule is the granule index within the frame (0..1 for MPEG-1, 0
	// for MPEG-2/2.5).
	Granule int
	// SampleStart is the absolute per-channel PCM sample index of this
	// granule in the delivered stream; each granule covers
	// consts.SamplesPerGr (576) samples per channel.
	SampleStart int64
	// ByteStart is SampleStart * 4, the byte offset of the granule's first
	// interleaved stereo 16-bit sample in the Read stream.
	ByteStart int64
	// SampleRate is the stream sample rate (e.g. 44100 or 22050).
	SampleRate int
	// Bands contains all channel/band levels for this granule, ordered by
	// channel then block/band/window.
	Bands []SpectralBandLevel
}

// SpectralObserver receives one SpectralReport per granule. The callback may
// retain the report and its Bands slice; they are independent of the
// decoder's internal arrays and of subsequent frames.
type SpectralObserver func(SpectralReport)

// SpectralReader is a sequential io.Reader that decodes an MP3 source in a
// single pass and optionally emits spectral band-energy reports.
//
// The PCM it delivers is formatted exactly like Decoder's output: 16-bit
// little-endian interleaved stereo, 4 bytes per sample frame (mono sources
// are duplicated). Its byte stream is identical to NewDecoder's stream;
// unlike Decoder it never seeks or scans the source, so a non-seeking
// io.Reader works and the underlying source is consumed once, sequentially.
//
// Reports are buffered internally until the caller's Read reaches each
// granule's PCM, so with arbitrarily small Read buffers the observer sees
// a granule's report only when that granule's PCM is first read, and each
// granule is reported exactly once.
type SpectralReader struct {
	source   *source
	rate     int
	buf      []byte
	frame    *frame.Frame
	pos      int64 // PCM bytes already handed to the caller
	frameIdx int64
	nextGr   int64 // global granule index of the next granule to report
	observer SpectralObserver
	pending  []spectralPending
}

type spectralPending struct {
	startByte int64
	report    SpectralReport
}

// NewSpectralReader creates a sequential spectral-observing reader. If
// observer is nil, no reports are emitted and the reader behaves as a plain
// single-pass PCM reader. The first frame is decoded eagerly to determine
// the sample rate, mirroring NewDecoder.
func NewSpectralReader(r io.Reader, observer SpectralObserver) (*SpectralReader, error) {
	s := &source{reader: r}
	if err := s.skipTags(); err != nil {
		return nil, err
	}
	sr := &SpectralReader{
		source:   s,
		observer: observer,
	}
	if err := sr.readFrame(); err != nil {
		return nil, err
	}
	return sr, nil
}

// SampleRate returns the sample rate like 44100. The value is taken from the
// first frame's header.
func (r *SpectralReader) SampleRate() int {
	return r.rate
}

func (r *SpectralReader) readFrame() error {
	f, _, err := frame.Read(r.source, r.source.pos, r.frame)
	if err != nil {
		if err == io.EOF {
			return io.EOF
		}
		if _, ok := err.(*consts.UnexpectedEOF); ok {
			return io.EOF
		}
		return err
	}
	r.frame = f

	pcm, observations := f.DecodeSpectral()
	r.buf = append(r.buf, pcm...)

	if r.rate == 0 {
		if freq, ferr := f.SamplingFrequency(); ferr == nil {
			r.rate = freq
		}
	}

	for _, g := range observations {
		globalGranule := r.nextGr
		r.nextGr++

		rep := SpectralReport{
			FrameIndex:  r.frameIdx,
			Granule:     g.Granule,
			SampleStart: globalGranule * consts.SamplesPerGr,
			ByteStart:   globalGranule * consts.SamplesPerGr * 4,
			SampleRate:  r.rate,
		}

		nch := len(g.Channels)
		for _, ch := range g.Channels {
			for _, b := range ch.Bands {
				rep.Bands = append(rep.Bands, SpectralBandLevel{
					Granule: b.Granule,
					Channel: b.Channel,
					Block:   SpectralBlockKind(b.Block),
					Band:    b.Band,
					Window:  b.Window,
					Start:   b.Start,
					Count:   b.Count,
					Energy:  b.Energy,
				})
				if nch == 1 {
					// Mono is delivered duplicated on both output channels
					// (see Frame.subbandSynthesis); mirror that in the
					// report so the two delivered channels match.
					dup := rep.Bands[len(rep.Bands)-1]
					dup.Channel = 1
					rep.Bands = append(rep.Bands, dup)
				}
			}
		}

		r.pending = append(r.pending, spectralPending{
			startByte: rep.ByteStart,
			report:    rep,
		})
	}

	r.frameIdx++
	return nil
}

// Read implements io.Reader. It returns decoded interleaved 16-bit stereo
// PCM bytes exactly like Decoder.Read and emits due spectral reports after
// each successful copy. Read accepts buffers of any size, including sizes
// that are not multiples of 4.
func (r *SpectralReader) Read(p []byte) (int, error) {
	if len(p) == 0 {
		return 0, nil
	}
	for len(r.buf) == 0 {
		if err := r.readFrame(); err != nil {
			return 0, err
		}
	}
	n := copy(p, r.buf)
	r.buf = r.buf[n:]
	r.pos += int64(n)
	r.fireReports()
	return n, nil
}

// fireReports delivers every report whose granule's first PCM byte has now
// been read. Pending reports are globally ordered by granule byte offset, so
// draining from the head preserves granule order.
func (r *SpectralReader) fireReports() {
	for len(r.pending) > 0 && r.pending[0].startByte < r.pos {
		pending := r.pending[0]
		r.pending = r.pending[1:]
		if r.observer != nil {
			r.observer(pending.report)
		}
	}
}
