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

// A FloatDecoder is a MP3-decoded stream that yields planar float samples.
//
// The sample values use the same full-scale mapping as Decoder's 16-bit
// output, divided by 32767, but are not clamped: finite values with magnitude
// greater than 1 are preserved. This keeps overload peaks intact for callers
// that correct loudness before converting to integers.
type FloatDecoder struct {
	source     *source
	sampleRate int

	frame *frame.Frame

	// pending holds decoded samples that have not been delivered yet. At most
	// one source frame is materialized here at a time.
	pendingLeft  []float32
	pendingRight []float32

	// frameDecoded records that d.frame has already been decoded into pending.
	// NewFloatDecoder leaves this false so the first frame's samples are
	// delivered, matching Decoder's initial buffer.
	frameDecoded bool

	overloads [2]uint64

	// drained records that the underlying source signalled io.EOF. No further
	// frames are read after that.
	drained bool
}

// NewFloatDecoder decodes the given io.Reader and returns a planar float
// sample stream.
//
// The stream has two channels even when the source is a single channel MP3;
// in that case left and right carry identical samples. The decoder reads the
// source sequentially and, unlike NewDecoder, does not require io.Seeker.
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
	f, _, err := frame.Read(s, s.pos, nil)
	if err != nil {
		if err == io.EOF {
			return nil, io.EOF
		}
		if _, ok := err.(*consts.UnexpectedEOF); ok {
			// Match NewDecoder, which treats a truncated trailing frame as EOF.
			return nil, io.EOF
		}
		return nil, err
	}
	d.frame = f
	freq, err := f.SamplingFrequency()
	if err != nil {
		return nil, err
	}
	d.sampleRate = freq
	return d, nil
}

// SampleRate returns the sample rate like 44100.
//
// Note that the sample rate is retrieved from the first frame.
func (d *FloatDecoder) SampleRate() int {
	return d.sampleRate
}

// Overloads reports how many delivered samples per channel had an absolute
// value strictly greater than 1.
//
// The count only covers samples already returned by ReadPlanar, and counts
// each output channel once per delivered sample (so a monophonic source can
// count the same overload in both entries).
func (d *FloatDecoder) Overloads() [2]uint64 {
	return d.overloads
}

// fillPending decodes one more source frame into the pending buffers.
//
// It returns io.EOF when no further full frame is available. Short reads from
// the underlying source do not alter already delivered samples or counts.
func (d *FloatDecoder) fillPending() error {
	// Decode the frame held from NewFloatDecoder or a previous read first. It
	// is not re-read, which avoids advancing the synthesis history twice.
	if d.frame != nil && !d.frameDecoded {
		d.pendingLeft, d.pendingRight = d.frame.DecodeFloatPlanar()
		d.frameDecoded = true
		return nil
	}
	if d.drained {
		return io.EOF
	}
	f, _, err := frame.Read(d.source, d.source.pos, d.frame)
	if err != nil {
		if err == io.EOF {
			d.drained = true
			return io.EOF
		}
		if _, ok := err.(*consts.UnexpectedEOF); ok {
			// Match Decoder: a truncated trailing frame is end of stream.
			d.drained = true
			return io.EOF
		}
		return err
	}
	d.frame = f
	d.frameDecoded = true
	d.pendingLeft, d.pendingRight = f.DecodeFloatPlanar()
	return nil
}

// ReadPlanar reads decoded samples into left and right.
//
// left and right must have the same length; otherwise no input is consumed
// and an error is returned. A zero length reads nothing and advances nothing.
//
// The number of samples returned is the smallest of the planar buffer lengths
// and the samples available in the frame currently being drained, but at
// least one sample whenever a sample is available. A frame is only consumed
// once all of its samples have been delivered, so callers may use buffers much
// smaller than a frame and continue reading where they left off.
func (d *FloatDecoder) ReadPlanar(left, right []float32) (int, error) {
	if len(left) != len(right) {
		return 0, errors.New("mp3: left and right must have the same length")
	}
	if len(left) == 0 {
		return 0, nil
	}

	for len(d.pendingLeft) == 0 {
		if err := d.fillPending(); err != nil {
			return 0, err
		}
	}

	n := len(left)
	if n > len(d.pendingLeft) {
		n = len(d.pendingLeft)
	}
	copy(left, d.pendingLeft[:n])
	copy(right, d.pendingRight[:n])
	d.pendingLeft = d.pendingLeft[n:]
	d.pendingRight = d.pendingRight[n:]

	for i := 0; i < n; i++ {
		if f := float64(left[i]); f > 1 || f < -1 {
			d.overloads[0]++
		}
		if f := float64(right[i]); f > 1 || f < -1 {
			d.overloads[1]++
		}
	}
	return n, nil
}
