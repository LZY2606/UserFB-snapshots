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
	"github.com/hajimehoshi/go-mp3/internal/frameheader"
)

const (
	// maxBytesPerFrame is the largest PCM frame this decoder can produce:
	// two granules of 576 samples, two channels, two bytes per sample.
	maxBytesPerFrame = consts.SamplesPerGr * 2 * 2 * 2

	// maxFrameSize is the largest encoded frame the decoder accepts. It is
	// also the bound used by the side-information parser.
	maxFrameSize = 2000
)

// A Decoder is a MP3-decoded stream.
//
// Decoder decodes its underlying source on the fly.
type Decoder struct {
	source        *source
	sampleRate    int
	length        int64
	frameStarts   []int64
	buf           []byte
	frame         *frame.Frame
	pos           int64
	bytesPerFrame int64
	reader        frame.Reader

	// frameBuf holds the most recently decoded frame (or pair of frames while
	// seeking). Reusing it keeps decoding free of per-frame allocations.
	frameBuf []byte
	// bufStart and bufEnd delimit d.buf inside frameBuf.
	bufStart int
	bufEnd   int
}

func isEOFError(err error) bool {
	if err == io.EOF {
		return true
	}
	_, ok := err.(*consts.UnexpectedEOF)
	return ok
}

// readFrame reads the next frame and makes its PCM available through d.buf.
//
// A frame that is framed correctly but whose contents are corrupt is replaced
// with silence and decoding continues; the frame's bit-reservoir bytes are
// retained so subsequent frames decode exactly as they would in an intact
// stream. A stream that cannot be framed at all is reported as an error.
func (d *Decoder) readFrame() error {
	f, _, err := d.reader.Read(d.source, d.source.pos, d.frame)
	if err != nil && isEOFError(err) {
		// A truncated final frame is treated as the end of the stream.
		return io.EOF
	}
	if f == nil {
		return err
	}
	// A frame that was framed correctly but whose contents were corrupt is
	// replaced with silence. The frame is still retained because its raw
	// bytes belong to the bit reservoir that later frames read from.
	n := f.BytesPerFrame()
	if n > maxBytesPerFrame {
		return errors.New("mp3: frame is too large")
	}
	if cap(d.frameBuf) < 2*maxBytesPerFrame {
		d.frameBuf = make([]byte, 2*maxBytesPerFrame)
	}
	// Decode at the end of any pending PCM so that Seek can hold two frames
	// in the buffer at once.
	start := d.bufEnd
	if start+n > len(d.frameBuf) {
		start = 0
		d.bufStart = 0
	}
	out := d.frameBuf[start : start+n]
	if err != nil {
		for i := range out {
			out[i] = 0
		}
	} else {
		d.decodeFrame(f, out)
	}
	d.frame = f
	d.bufEnd = start + n
	d.buf = d.frameBuf[d.bufStart:d.bufEnd]
	return nil
}

// decodeFrame decodes f into out, falling back to silence if the frame's
// contents turn out to be malformed in a way the parser did not catch.
func (d *Decoder) decodeFrame(f *frame.Frame, out []byte) {
	defer func() {
		if p := recover(); p != nil {
			for i := range out {
				out[i] = 0
			}
		}
	}()
	f.DecodeInto(out)
}

// Read is io.Reader's Read.
func (d *Decoder) Read(buf []byte) (int, error) {
	for len(d.buf) == 0 {
		if err := d.readFrame(); err != nil {
			return 0, err
		}
	}
	n := copy(buf, d.buf)
	d.buf = d.buf[n:]
	d.bufStart += n
	d.pos += int64(n)
	return n, nil
}

// Seek is io.Seeker's Seek.
//
// Seek returns an error when the underlying source is not io.Seeker.
//
// Note that seek uses a byte offset but samples are aligned to 4 bytes (2
// channels, 2 bytes each). Be careful to seek to an offset that is divisible by
// 4 if you want to read at full sample boundaries.
func (d *Decoder) Seek(offset int64, whence int) (int64, error) {
	if offset == 0 && whence == io.SeekCurrent {
		// Handle the special case of asking for the current position specially.
		return d.pos, nil
	}

	npos := int64(0)
	switch whence {
	case io.SeekStart:
		npos = offset
	case io.SeekCurrent:
		npos = d.pos + offset
	case io.SeekEnd:
		npos = d.Length() + offset
	default:
		return 0, errors.New("mp3: invalid whence")
	}
	d.pos = npos
	d.buf = nil
	d.bufStart = 0
	d.bufEnd = 0
	d.frame = nil

	// Without a frame table (non-seekable source or a stream with no usable
	// frames) there is nothing to seek to. Match the documented behavior:
	// report an error for a non-seekable source.
	if len(d.frameStarts) == 0 || d.bytesPerFrame <= 0 {
		if _, ok := d.source.reader.(io.Seeker); !ok {
			return 0, errors.New("mp3: source must be io.Seeker")
		}
		return npos, nil
	}

	f := d.pos / d.bytesPerFrame
	// If the frame is not first, read the previous ahead of reading that
	// because the previous frame can affect the targeted frame.
	if f > 0 {
		f--
		if f >= int64(len(d.frameStarts)) {
			f = int64(len(d.frameStarts)) - 1
		}
		if _, err := d.source.Seek(d.frameStarts[f], 0); err != nil {
			return 0, err
		}
		if err := d.readFrame(); err != nil {
			return 0, err
		}
		if err := d.readFrame(); err != nil {
			return 0, err
		}
		skip := int(d.bytesPerFrame + (d.pos % d.bytesPerFrame))
		if skip > d.bufEnd {
			skip = d.bufEnd
		}
		d.bufStart = skip
		d.buf = d.frameBuf[d.bufStart:d.bufEnd]
	} else {
		if f < 0 {
			f = 0
		}
		if _, err := d.source.Seek(d.frameStarts[f], 0); err != nil {
			return 0, err
		}
		if err := d.readFrame(); err != nil {
			return 0, err
		}
		skip := int(d.pos)
		if skip < 0 {
			skip = 0
		}
		if skip > d.bufEnd {
			skip = d.bufEnd
		}
		d.bufStart = skip
		d.buf = d.frameBuf[d.bufStart:d.bufEnd]
	}
	return npos, nil
}

// SampleRate returns the sample rate like 44100.
//
// Note that the sample rate is retrieved from the first frame.
func (d *Decoder) SampleRate() int {
	return d.sampleRate
}

func (d *Decoder) ensureFrameStartsAndLength() error {
	if d.length != invalidLength {
		return nil
	}

	if _, ok := d.source.reader.(io.Seeker); !ok {
		return nil
	}

	// Keep the current position.
	pos, err := d.source.Seek(0, io.SeekCurrent)
	if err != nil {
		return err
	}
	if err := d.source.rewind(); err != nil {
		return err
	}

	if err := d.source.skipTags(); err != nil {
		return err
	}
	l := int64(0)
	var hdrBuf [4]byte
	// Size the frame table up front when the source length is known (a
	// frame is at least ~24 bytes), so building it does not reallocate.
	if cap(d.frameStarts) == 0 {
		capacity := 256
		if seeker, ok := d.source.reader.(io.Seeker); ok {
			// Save and restore the actual underlying position; source.pos
			// only tracks the logical position and may lag buffered bytes.
			if cur, err := seeker.Seek(0, io.SeekCurrent); err == nil {
				if end, err := seeker.Seek(0, io.SeekEnd); err == nil {
					if n := int((end-cur)/24) + 1; n > capacity {
						capacity = n
					}
				}
				if _, err := seeker.Seek(cur, io.SeekStart); err != nil {
					return err
				}
			}
		}
		d.frameStarts = make([]int64, 0, capacity)
	}
	var scratch []byte
	for {
		h, pos, err := frameheader.Read(d.source, d.source.pos, hdrBuf[:])
		if err != nil {
			if err == io.EOF {
				break
			}
			if _, ok := err.(*consts.UnexpectedEOF); ok {
				// TODO: Log here?
				break
			}
			return err
		}
		framesize, err := h.FrameSize()
		if err != nil {
			return err
		}
		if framesize < 4 {
			break
		}
		d.frameStarts = append(d.frameStarts, pos)
		d.bytesPerFrame = int64(h.BytesPerFrame())
		l += d.bytesPerFrame

		// Skip the rest of the frame's bytes.
		toSkip := framesize - 4
		if cap(scratch) < toSkip {
			scratch = make([]byte, toSkip)
		}
		scratch = scratch[:toSkip]
		if _, err := d.source.ReadFull(scratch); err != nil {
			if err == io.EOF {
				break
			}
			return err
		}
	}
	d.length = l

	if _, err := d.source.Seek(pos, io.SeekStart); err != nil {
		return err
	}
	return nil
}

const invalidLength = -1

// Length returns the total size in bytes.
//
// Length returns -1 when the total size is not available
// e.g. when the given source is not io.Seeker.
func (d *Decoder) Length() int64 {
	return d.length
}

// NewDecoder decodes the given io.Reader and returns a decoded stream.
//
// The stream is always formatted as 16bit (little endian) 2 channels
// even if the source is single channel MP3.
// Thus, a sample always consists of 4 bytes.
func NewDecoder(r io.Reader) (*Decoder, error) {
	s := &source{
		reader: r,
	}
	d := &Decoder{
		source:   s,
		length:   invalidLength,
		frameBuf: make([]byte, maxBytesPerFrame*2),
	}
	d.reader.Init(maxFrameSize)

	if err := s.skipTags(); err != nil {
		return nil, err
	}
	// TODO: Is readFrame here really needed?
	if err := d.readFrame(); err != nil {
		return nil, err
	}
	freq, err := d.frame.SamplingFrequency()
	if err != nil {
		return nil, err
	}
	d.sampleRate = freq

	if err := d.ensureFrameStartsAndLength(); err != nil {
		return nil, err
	}

	return d, nil
}
