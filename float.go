// Copyright 2017 Hajime Hoshi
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
	"errors"
	"io"

	"github.com/hajimehoshi/go-mp3/internal/consts"
	"github.com/hajimehoshi/go-mp3/internal/frame"
)

// ErrPlanarBufferMismatch is returned by FloatDecoder.ReadPlanar when the
// left and right output buffers do not have the same length.
var ErrPlanarBufferMismatch = errors.New("mp3: planar output buffers must have the same length")

// A FloatDecoder is an MP3-decoded stream of planar float32 samples.
//
// Decoder values use the same full scale as the original decoder's 16-bit
// output: 1.0 corresponds to 32767. Unlike the integer output, samples whose
// magnitude exceeds 1.0 are preserved instead of being clipped, so callers
// can perform loudness correction before converting to integers.
//
// FloatDecoder reads its source sequentially only; unlike Decoder it does not
// require the source to implement io.Seeker.
type FloatDecoder struct {
	source     *source
	frame      *frame.Frame
	sampleRate int

	// buf holds the decoded samples of at most one frame that have not been
	// delivered yet. pos is the index of the next pending sample.
	buf [2][]float32
	pos int

	overloads [2]uint64
}

// readFrame reads the next frame from the source, keeping the previous frame
// for the bit reservoir and synthesis history. Errors follow Decoder's
// semantics: a truncated trailing frame is reported as io.EOF.
func (d *FloatDecoder) readFrame() error {
	var err error
	d.frame, _, err = frame.Read(d.source, d.source.pos, d.frame)
	if err != nil {
		if err == io.EOF {
			return io.EOF
		}
		if _, ok := err.(*consts.UnexpectedEOF); ok {
			return io.EOF
		}
		return err
	}
	return nil
}

// ReadPlanar decodes the stream into the planar left and right buffers.
//
// Both buffers must have the same length, otherwise ErrPlanarBufferMismatch is
// returned and no state is consumed. A zero-length buffer returns (0, nil)
// without advancing the stream.
//
// ReadPlanar returns as many samples as fit in the buffers. When a frame is
// only partially delivered, the rest is kept and delivered by subsequent
// calls; at most one frame of samples is buffered. The returned count n is the
// same for both channels; left and right are identical for mono sources.
//
// Errors follow Decoder's semantics.
func (d *FloatDecoder) ReadPlanar(left, right []float32) (int, error) {
	if len(left) != len(right) {
		return 0, ErrPlanarBufferMismatch
	}
	if len(left) == 0 {
		return 0, nil
	}

	for d.pos >= len(d.buf[0]) {
		if err := d.readFrame(); err != nil {
			return 0, err
		}
		d.buf = d.frame.DecodeFloat()
		d.pos = 0
	}

	n := len(left)
	if rem := len(d.buf[0]) - d.pos; n > rem {
		n = rem
	}
	copy(left, d.buf[0][d.pos:d.pos+n])
	copy(right, d.buf[1][d.pos:d.pos+n])
	for i := 0; i < n; i++ {
		if d.buf[0][d.pos+i] > 1 || d.buf[0][d.pos+i] < -1 {
			d.overloads[0]++
		}
		if d.buf[1][d.pos+i] > 1 || d.buf[1][d.pos+i] < -1 {
			d.overloads[1]++
		}
	}
	d.pos += n
	return n, nil
}

// Overloads returns, per channel, the number of samples actually delivered by
// ReadPlanar whose absolute value is strictly greater than 1.0.
func (d *FloatDecoder) Overloads() [2]uint64 {
	return d.overloads
}

// SampleRate returns the sample rate like 44100.
//
// Note that the sample rate is retrieved from the first frame.
func (d *FloatDecoder) SampleRate() int {
	return d.sampleRate
}

// NewFloatDecoder decodes the given io.Reader and returns a decoded planar
// floating point stream.
//
// The source is read sequentially. Errors follow NewDecoder's semantics.
func NewFloatDecoder(r io.Reader) (*FloatDecoder, error) {
	s := &source{
		reader: r,
	}
	d := &FloatDecoder{
		source: s,
	}

	if err := s.skipTags(); err != nil {
		return nil, err
	}
	if err := d.readFrame(); err != nil {
		return nil, err
	}
	freq, err := d.frame.SamplingFrequency()
	if err != nil {
		return nil, err
	}
	d.sampleRate = freq

	// Decode the already-read first frame so its synthesis history is
	// available and the samples can be delivered by ReadPlanar.
	d.buf = d.frame.DecodeFloat()
	return d, nil
}
