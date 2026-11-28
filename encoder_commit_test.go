package flac_test

import (
	"bytes"
	"crypto/md5"
	"encoding/binary"
	"errors"
	"fmt"
	"io"
	"reflect"
	"testing"

	"github.com/mewkiz/flac"
	"github.com/mewkiz/flac/frame"
	"github.com/mewkiz/flac/meta"
	"github.com/mewkiz/flac/task_support/taskcheck"
)

// --- in-memory writers -------------------------------------------------------

// memFile is a well-behaved in-memory io.WriteSeeker + io.Closer. It lets the
// encoder exercise the STREAMINFO backfill path without any real filesystem.
type memFile struct {
	data []byte
	pos  int64
}

func newMemFile(prefix []byte) *memFile {
	return &memFile{data: append([]byte(nil), prefix...), pos: int64(len(prefix))}
}

func (m *memFile) Write(p []byte) (int, error) {
	end := m.pos + int64(len(p))
	if end > int64(len(m.data)) {
		m.data = append(m.data, make([]byte, end-int64(len(m.data)))...)
	}
	copy(m.data[m.pos:end], p)
	m.pos = end
	return len(p), nil
}

func (m *memFile) Seek(offset int64, whence int) (int64, error) {
	target := offset
	switch whence {
	case io.SeekCurrent:
		target = m.pos + offset
	case io.SeekEnd:
		target = int64(len(m.data)) + offset
	}
	if target < 0 {
		return m.pos, errors.New("memFile: negative position")
	}
	m.pos = target
	return target, nil
}

func (m *memFile) Close() error { return nil }

// cutWriter is an in-memory io.WriteSeeker + io.Closer whose writes (and
// optionally seeks) can be cut at an absolute byte offset. It models the three
// nasty writer behaviours from the io.Writer contract: a partial write with an
// error, a short write with nil, and a zero write with nil.
type cutWriter struct {
	data   []byte
	pos    int64
	failAt int64 // -1 disables write failure injection
	mode   int
	writes int
	seeks  int
	closes int
	// seekFailAt, when >= 0, makes any Seek at or past that offset fail.
	seekFailAt int64
	failErr    error
	closeErr   error
}

const (
	cutPartialError = iota
	cutShortNil
	cutZeroNil
)

func newCutWriter(prefix []byte) *cutWriter {
	return &cutWriter{
		data:       append([]byte(nil), prefix...),
		pos:        int64(len(prefix)),
		failAt:     -1,
		seekFailAt: -1,
		failErr:    errors.New("cutWriter: injected write failure"),
	}
}

func (w *cutWriter) Write(p []byte) (int, error) {
	w.writes++
	allowed := len(p)
	if w.failAt >= 0 {
		if w.pos >= w.failAt {
			allowed = 0
		} else if room := w.failAt - w.pos; room < int64(len(p)) {
			allowed = int(room)
		}
	}
	end := w.pos + int64(allowed)
	if end > int64(len(w.data)) {
		w.data = append(w.data, make([]byte, end-int64(len(w.data)))...)
	}
	copy(w.data[w.pos:end], p[:allowed])
	w.pos = end
	if allowed < len(p) {
		switch w.mode {
		case cutPartialError:
			return allowed, w.failErr
		case cutShortNil:
			return allowed, nil
		default:
			return 0, nil
		}
	}
	return len(p), nil
}

func (w *cutWriter) Seek(offset int64, whence int) (int64, error) {
	w.seeks++
	target := offset
	switch whence {
	case io.SeekCurrent:
		target = w.pos + offset
	case io.SeekEnd:
		target = int64(len(w.data)) + offset
	}
	if w.seekFailAt >= 0 && target >= w.seekFailAt {
		return w.pos, errors.New("cutWriter: injected seek failure")
	}
	if target < 0 {
		return w.pos, errors.New("cutWriter: negative position")
	}
	w.pos = target
	return target, nil
}

func (w *cutWriter) Close() error {
	w.closes++
	return w.closeErr
}

// closeOnlyWriter wraps a plain io.Writer and counts Close calls.
type closeOnlyWriter struct {
	io.Writer
	closes int
	err    error
}

func (w *closeOnlyWriter) Close() error {
	w.closes++
	return w.err
}

// --- fixtures ----------------------------------------------------------------

// streamHeaderLen is the fixed size of the fLaC signature plus one STREAMINFO
// metadata block (4 signature bytes, 4 block-header bytes, 34 body bytes).
const streamHeaderLen = 42

// testInfo builds a StreamInfo for the given channel count and sample width.
func testInfo(nchannels uint8, bps uint8) *meta.StreamInfo {
	return &meta.StreamInfo{
		BlockSizeMin:  16,
		BlockSizeMax:  16,
		SampleRate:    44100,
		NChannels:     nchannels,
		BitsPerSample: bps,
	}
}

// makeFrame builds a frame of verbatim subframes with deterministic samples
// that fit the given sample width.
func makeFrame(ch frame.Channels, bps uint8, blockSize int, seed int) *frame.Frame {
	f := &frame.Frame{
		Header: frame.Header{
			HasFixedBlockSize: true,
			BlockSize:         uint16(blockSize),
			SampleRate:        44100,
			Channels:          ch,
		},
	}
	for c := 0; c < ch.Count(); c++ {
		samples := make([]int32, blockSize)
		for i := range samples {
			v := int32((i*7919 + seed*104729 + c*31) % 97)
			switch bps {
			case 8:
				samples[i] = v%64 + 1 // 1..64, inside the signed 8-bit range
			case 16:
				samples[i] = v*257 - 12000
			default:
				samples[i] = v * 65537
			}
		}
		f.Subframes = append(f.Subframes, &frame.Subframe{
			SubHeader: frame.SubHeader{Pred: frame.PredVerbatim},
			Samples:   samples,
			NSamples:  blockSize,
		})
	}
	return f
}

// interleavedMD5 computes the MD5 checksum of the original interleaved
// little-endian PCM, matching the layout used by frame.Frame.Hash.
func interleavedMD5(frames []*frame.Frame, bps uint8) [16]byte {
	h := md5.New()
	width := int(bps) / 8
	var buf [3]byte
	for _, f := range frames {
		n := len(f.Subframes[0].Samples)
		for i := 0; i < n; i++ {
			for _, sf := range f.Subframes {
				s := sf.Samples[i]
				buf[0] = byte(s)
				buf[1] = byte(s >> 8)
				buf[2] = byte(s >> 16)
				h.Write(buf[:width])
			}
		}
	}
	var sum [16]byte
	copy(sum[:], h.Sum(nil))
	return sum
}

// cloneFrame deep-copies a frame so that tests can prove the encoder never
// mutates caller-owned objects.
func cloneFrame(f *frame.Frame) *frame.Frame {
	cp := &frame.Frame{Header: f.Header}
	for _, sf := range f.Subframes {
		nsf := &frame.Subframe{
			SubHeader: frame.SubHeader{
				Pred:                 sf.Pred,
				Order:                sf.Order,
				Wasted:               sf.Wasted,
				ResidualCodingMethod: sf.ResidualCodingMethod,
				CoeffPrec:            sf.CoeffPrec,
				CoeffShift:           sf.CoeffShift,
				Coeffs:               append([]int32(nil), sf.Coeffs...),
			},
			Samples:  append([]int32(nil), sf.Samples...),
			NSamples: sf.NSamples,
		}
		if sf.RiceSubframe != nil {
			nsf.RiceSubframe = &frame.RiceSubframe{
				PartOrder:  sf.RiceSubframe.PartOrder,
				Partitions: append([]frame.RicePartition(nil), sf.RiceSubframe.Partitions...),
			}
		}
		cp.Subframes = append(cp.Subframes, nsf)
	}
	return cp
}

// decodeAll decodes every frame of the FLAC stream held in data and returns
// them together with the parsed StreamInfo.
func decodeAll(t *testing.T, data []byte) (*flac.Stream, []*frame.Frame) {
	t.Helper()
	s, err := flac.New(bytes.NewReader(data))
	if err != nil {
		t.Fatalf("unable to parse encoded FLAC stream: %v", err)
	}
	var got []*frame.Frame
	for {
		f, err := s.ParseNext()
		if err == io.EOF {
			break
		}
		if err != nil {
			t.Fatalf("unable to parse audio frame: %v", err)
		}
		got = append(got, f)
	}
	return s, got
}

// expectFramesEqual asserts that a decoded frame carries the same samples and
// number as the originally submitted frame.
func expectFramesEqual(c *taskcheck.C, want *frame.Frame, got *frame.Frame, tag string) {
	c.Check(got.Num == want.Num, "%s: frame number mismatch; expected %d, got %d", tag, want.Num, got.Num)
	c.Check(len(got.Subframes) == len(want.Subframes), "%s: subframe count mismatch", tag)
	for i := range want.Subframes {
		c.Check(reflect.DeepEqual(got.Subframes[i].Samples, want.Subframes[i].Samples),
			"%s: channel %d PCM mismatch", tag, i)
	}
}

func sameError(a, b error) bool {
	if a == nil || b == nil {
		return a == b
	}
	return a.Error() == b.Error() || errors.Is(a, b) || errors.Is(b, a)
}

// --- TestEncoderCommit -------------------------------------------------------

func TestEncoderCommit(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		const bps = uint8(16)
		info := testInfo(2, bps)

		// Reference encoding: three consecutive valid frames with mixed block
		// sizes, written to a seekable in-memory file so Close backfills.
		frames := []*frame.Frame{
			makeFrame(frame.ChannelsLR, bps, 16, 1),
			makeFrame(frame.ChannelsLR, bps, 32, 2),
			makeFrame(frame.ChannelsLR, bps, 16, 3),
		}
		ref := newMemFile(nil)
		enc, err := flac.NewEncoder(ref, info)
		c.Check(err == nil, "reference NewEncoder failed: %v", err)
		for _, f := range frames {
			c.Check(enc.WriteFrame(f) == nil, "reference WriteFrame failed")
		}
		c.Check(enc.Close() == nil, "reference Close failed")

		// The production decoder must read every frame, number and sample back.
		s, got := decodeAll(t, ref.data)
		c.Check(len(got) == 3, "expected 3 decoded frames, got %d", len(got))
		for i, f := range got {
			expectFramesEqual(c, frames[i], f, fmt.Sprintf("frame %d", i))
		}
		wantMD5 := interleavedMD5(frames, bps)
		c.Check(bytes.Equal(s.Info.MD5sum[:], wantMD5[:]), "STREAMINFO MD5 mismatch; got %x", s.Info.MD5sum)
		c.Check(s.Info.NSamples == 64, "STREAMINFO NSamples mismatch; got %d", s.Info.NSamples)
		c.Check(s.Info.BlockSizeMin == 16 && s.Info.BlockSizeMax == 32,
			"STREAMINFO block size extrema mismatch: %d..%d", s.Info.BlockSizeMin, s.Info.BlockSizeMax)
		c.Check(s.Info.FrameSizeMin > 0 && s.Info.FrameSizeMax >= s.Info.FrameSizeMin,
			"STREAMINFO frame size extrema invalid: %d..%d", s.Info.FrameSizeMin, s.Info.FrameSizeMax)

		// A rejected frame must leave no trace: retrying the corrected sequence
		// produces a byte-identical stream, as if the bad attempt never
		// happened, and the caller's Frame is left untouched.
		bad := makeFrame(frame.ChannelsLR, bps, 16, 7)
		bad.Subframes[0].Pred = frame.PredFixed
		bad.Subframes[0].Order = 5 // fixed predictors only support orders 0..4
		bad.Subframes[0].RiceSubframe = &frame.RiceSubframe{Partitions: []frame.RicePartition{{Param: 0}}}
		snapshot := cloneFrame(bad)
		retry := newMemFile(nil)
		enc2, err := flac.NewEncoder(retry, testInfo(2, bps))
		c.Check(err == nil, "retry NewEncoder failed: %v", err)
		c.Check(enc2.WriteFrame(bad) != nil, "invalid fixed order 5 must be rejected")
		c.Check(len(retry.data) == streamHeaderLen, "rejected frame leaked audio bytes; output grew to %d", len(retry.data))
		c.Check(bad.Num == 0, "failed WriteFrame assigned a frame number")
		c.Check(reflect.DeepEqual(bad, snapshot), "failed WriteFrame dirtied the caller's Frame")
		for _, f := range frames {
			c.Check(enc2.WriteFrame(f) == nil, "retried WriteFrame failed")
		}
		c.Check(enc2.Close() == nil, "retry Close failed")
		c.Check(bytes.Equal(retry.data, ref.data), "retry stream differs byte-for-byte from a clean encoding")

		// Successful writes assign Num themselves; nothing else of the Frame
		// changes.
		clean := makeFrame(frame.ChannelsLR, bps, 16, 9)
		cleanSnap := cloneFrame(clean)
		one := newMemFile(nil)
		enc3, err := flac.NewEncoder(one, testInfo(2, bps))
		c.Check(err == nil, "single-frame NewEncoder failed: %v", err)
		c.Check(enc3.WriteFrame(clean) == nil, "single-frame WriteFrame failed")
		c.Check(clean.Num == 0, "successful frame did not receive number 0, got %d", clean.Num)
		clean.Num = 0
		c.Check(reflect.DeepEqual(clean, cleanSnap), "successful WriteFrame mutated fields other than Num")
		c.Check(enc3.Close() == nil, "single-frame Close failed")

		// Malformed metadata is reported as errors, never as panics or half
		// frames; only the stream header may be present in the output.
		invalidCases := map[string]func(*frame.Frame){
			"block size too small": func(f *frame.Frame) { f.BlockSize = 15 },
			"block size zero":      func(f *frame.Frame) { f.BlockSize = 0 },
			"channel mismatch":     func(f *frame.Frame) { f.Channels = frame.ChannelsMono },
			"reserved channels":    func(f *frame.Frame) { f.Channels = frame.Channels(11) },
			"sample width mismatch": func(f *frame.Frame) {
				f.BitsPerSample = 24 // StreamInfo declares 16-bit samples
			},
			"nil subframe": func(f *frame.Frame) { f.Subframes[0] = nil },
			"fixed order out of range": func(f *frame.Frame) {
				sf := f.Subframes[0]
				sf.Pred, sf.Order = frame.PredFixed, 5
				sf.RiceSubframe = &frame.RiceSubframe{Partitions: []frame.RicePartition{{Param: 0}}}
			},
			"FIR coefficient count": func(f *frame.Frame) {
				sf := f.Subframes[0]
				sf.Pred, sf.Order, sf.CoeffPrec = frame.PredFIR, 2, 4
				sf.Coeffs = []int32{1}
				sf.RiceSubframe = &frame.RiceSubframe{Partitions: []frame.RicePartition{{Param: 0}}}
			},
			"FIR coefficient precision zero": func(f *frame.Frame) {
				sf := f.Subframes[0]
				sf.Pred, sf.Order, sf.CoeffPrec = frame.PredFIR, 1, 0
				sf.Coeffs = []int32{1}
				sf.RiceSubframe = &frame.RiceSubframe{Partitions: []frame.RicePartition{{Param: 0}}}
			},
			"wasted bits not recoverable": func(f *frame.Frame) {
				sf := f.Subframes[0]
				sf.Wasted = 2
				sf.Samples[0] = 1 // not a multiple of 2^2
			},
			"rice partition coverage": func(f *frame.Frame) {
				sf := f.Subframes[0]
				sf.Pred, sf.Order = frame.PredFixed, 1
				sf.ResidualCodingMethod = frame.ResidualCodingMethodRice1
				sf.RiceSubframe = &frame.RiceSubframe{PartOrder: 1, Partitions: []frame.RicePartition{{Param: 0}}}
			},
			"reserved residual method": func(f *frame.Frame) {
				sf := f.Subframes[0]
				sf.Pred, sf.Order = frame.PredFixed, 1
				sf.ResidualCodingMethod = frame.ResidualCodingMethod(2)
				sf.RiceSubframe = &frame.RiceSubframe{Partitions: []frame.RicePartition{{Param: 0}}}
			},
			"escaped partition too narrow": func(f *frame.Frame) {
				sf := f.Subframes[0]
				sf.Pred, sf.Order = frame.PredFixed, 1
				sf.ResidualCodingMethod = frame.ResidualCodingMethodRice2
				sf.RiceSubframe = &frame.RiceSubframe{
					Partitions: []frame.RicePartition{{Param: 0x1F, EscapedBitsPerSample: 1}},
				}
			},
		}
		for name, mutate := range invalidCases {
			f := makeFrame(frame.ChannelsLR, bps, 16, 4)
			mutate(f)
			buf := newMemFile(nil)
			e, err := flac.NewEncoder(buf, testInfo(2, bps))
			c.Check(err == nil, "%s: NewEncoder failed: %v", name, err)
			c.Check(e.WriteFrame(f) != nil, "%s: expected rejection", name)
			c.Check(len(buf.data) == streamHeaderLen, "%s: rejected frame leaked audio bytes", name)
			c.Check(e.Close() == nil, "%s: Close after rejection failed", name)
		}

		// A residual outside signed 32-bit range is rejected, not truncated.
		{
			f := makeFrame(frame.ChannelsMono, 24, 16, 0)
			sf := f.Subframes[0]
			sf.Samples[0] = 8388607
			sf.Samples[1] = -8388608
			sf.Pred, sf.Order, sf.CoeffPrec, sf.CoeffShift = frame.PredFIR, 1, 15, 0
			sf.Coeffs = []int32{16383}
			sf.RiceSubframe = &frame.RiceSubframe{Partitions: []frame.RicePartition{{Param: 0}}}
			buf := newMemFile(nil)
			e, _ := flac.NewEncoder(buf, testInfo(1, 24))
			err := e.WriteFrame(f)
			c.Check(err != nil, "32-bit overflow residual must be rejected")
			c.Check(!errors.Is(err, flac.ErrFrameTooLarge), "overflow must not be misreported as frame-too-large")
			c.Check(len(buf.data) == streamHeaderLen, "overflow frame leaked audio bytes")
			c.Check(e.Close() == nil, "Close after overflow failed")
		}

		// The 24-bit frame size limit is detected from arithmetic size
		// accounting, before any long Rice unary string is generated.
		{
			f := makeFrame(frame.ChannelsMono, 24, 64, 0)
			sf := f.Subframes[0]
			// Alternating extremes make every order-1 residual maximal, so the
			// unary codes dominate and the frame exceeds the 24-bit limit.
			for i := range sf.Samples {
				if i%2 == 0 {
					sf.Samples[i] = 8388607
				} else {
					sf.Samples[i] = -8388608
				}
			}
			sf.Pred, sf.Order = frame.PredFixed, 1
			sf.ResidualCodingMethod = frame.ResidualCodingMethodRice1
			sf.RiceSubframe = &frame.RiceSubframe{Partitions: []frame.RicePartition{{Param: 0}}}
			buf := newMemFile(nil)
			e, _ := flac.NewEncoder(buf, testInfo(1, 24))
			e.EnablePredictionAnalysis(false)
			err := e.WriteFrame(f)
			c.Check(errors.Is(err, flac.ErrFrameTooLarge), "expected ErrFrameTooLarge, got %v", err)
			c.Check(len(buf.data) == streamHeaderLen, "oversized frame leaked audio bytes")
			c.Check(f.Num == 0, "oversized frame advanced the frame number")
			// The corrected frame (verbatim, well within the limit) retries
			// successfully and starts at number zero.
			sf.Pred = frame.PredVerbatim
			sf.Order = 0
			sf.RiceSubframe = nil
			c.Check(e.WriteFrame(f) == nil, "verbatim retry after size rejection failed")
			c.Check(f.Num == 0, "retried frame did not start at number 0")
			c.Check(e.Close() == nil, "Close after size-rejection retry failed")
		}

		// Exact frame size accounting for a mono 16-bit verbatim frame: the
		// STREAMINFO extrema equal the actual frame byte count on the wire.
		{
			f := makeFrame(frame.ChannelsMono, 16, 16, 0)
			buf := newMemFile(nil)
			e, _ := flac.NewEncoder(buf, testInfo(1, 16))
			e.EnablePredictionAnalysis(false)
			c.Check(e.WriteFrame(f) == nil, "exact-size WriteFrame failed")
			c.Check(e.Close() == nil, "exact-size Close failed")
			s, dec := decodeAll(t, buf.data)
			c.Check(len(dec) == 1, "exact-size decode expected one frame")
			wantSize := uint32(len(buf.data) - streamHeaderLen)
			c.Check(s.Info.FrameSizeMin == wantSize && s.Info.FrameSizeMax == wantSize,
				"exact frame size mismatch; got %d..%d want %d", s.Info.FrameSizeMin, s.Info.FrameSizeMax, wantSize)
			c.Check(wantSize == 42, "mono verbatim frame expected to be 42 bytes, got %d", wantSize)
		}

		// Every supported channel assignment round-trips, including the
		// inter-channel decorrelation modes.
		for _, ch := range []frame.Channels{
			frame.ChannelsMono, frame.ChannelsLR, frame.ChannelsLRC,
			frame.ChannelsLRLsRs, frame.ChannelsLRCLsRs, frame.ChannelsLRCLfeLsRs,
			frame.ChannelsLRCLfeCsSlSr, frame.ChannelsLRCLfeLsRsSlSr,
			frame.ChannelsLeftSide, frame.ChannelsSideRight, frame.ChannelsMidSide,
		} {
			f := makeFrame(ch, bps, 16, int(ch))
			buf := newMemFile(nil)
			e, err := flac.NewEncoder(buf, testInfo(uint8(ch.Count()), bps))
			c.Check(err == nil, "channels %v: NewEncoder failed: %v", ch, err)
			ok := e.WriteFrame(f) == nil
			c.Check(ok, "channels %v: WriteFrame failed", ch)
			c.Check(e.Close() == nil, "channels %v: Close failed", ch)
			if ok {
				_, dec := decodeAll(t, buf.data)
				c.Check(len(dec) == 1, "channels %v: expected one decoded frame", ch)
				expectFramesEqual(c, f, dec[0], fmt.Sprintf("channels %v", ch))
			}
		}

		// All three legal sample widths round-trip through the production
		// decoder, including wasted bits and explicit FIR with Rice2 escape.
		for _, width := range []uint8{8, 16, 24} {
			f := makeFrame(frame.ChannelsLR, width, 16, int(width))
			// Wasted bits on channel 0: multiples of 2^2 inside the sample
			// range so the shift is fully recoverable.
			for i := range f.Subframes[0].Samples {
				f.Subframes[0].Samples[i] = int32(4 * (i % 16))
			}
			f.Subframes[0].Wasted = 2
			// Explicit FIR + Rice2 escaped partition on channel 1. A linear
			// ramp makes every order-2 residual zero, so the declared escape
			// width (bps+1 bits) always covers them.
			sf := f.Subframes[1]
			for i := range sf.Samples {
				sf.Samples[i] = int32(i)
			}
			sf.Pred, sf.Order, sf.CoeffPrec, sf.CoeffShift = frame.PredFIR, 2, 4, 0
			sf.Coeffs = []int32{2, -1}
			sf.ResidualCodingMethod = frame.ResidualCodingMethodRice2
			sf.RiceSubframe = &frame.RiceSubframe{
				Partitions: []frame.RicePartition{{Param: 0x1F, EscapedBitsPerSample: uint(width) + 1}},
			}
			buf := newMemFile(nil)
			e, err := flac.NewEncoder(buf, testInfo(2, width))
			c.Check(err == nil, "width %d: NewEncoder failed: %v", width, err)
			e.EnablePredictionAnalysis(false)
			ok := e.WriteFrame(f) == nil
			c.Check(ok, "width %d: explicit metadata WriteFrame failed", width)
			c.Check(e.Close() == nil, "width %d: Close failed", width)
			if ok {
				_, dec := decodeAll(t, buf.data)
				c.Check(len(dec) == 1, "width %d: expected one decoded frame", width)
				expectFramesEqual(c, f, dec[0], fmt.Sprintf("width %d", width))
			}
		}

		// Variable block size: the header carries absolute sample numbers.
		{
			buf := newMemFile(nil)
			e, _ := flac.NewEncoder(buf, testInfo(1, bps))
			v1 := makeFrame(frame.ChannelsMono, bps, 16, 11)
			v1.HasFixedBlockSize = false
			v2 := makeFrame(frame.ChannelsMono, bps, 32, 12)
			v2.HasFixedBlockSize = false
			c.Check(e.WriteFrame(v1) == nil, "variable frame 1 failed")
			c.Check(e.WriteFrame(v2) == nil, "variable frame 2 failed")
			c.Check(v1.Num == 0 && v2.Num == 16, "variable sample numbers wrong: %d, %d", v1.Num, v2.Num)
			c.Check(e.Close() == nil, "variable Close failed")
			_, dec := decodeAll(t, buf.data)
			c.Check(len(dec) == 2 && dec[0].Num == 0 && dec[1].Num == 16,
				"variable frame numbers did not survive decoding")
		}

		// A plain io.Writer keeps working without any backfill support.
		{
			f := makeFrame(frame.ChannelsLR, bps, 16, 13)
			var plain bytes.Buffer
			e, err := flac.NewEncoder(&plain, testInfo(2, bps))
			c.Check(err == nil, "plain-writer NewEncoder failed: %v", err)
			c.Check(e.WriteFrame(f) == nil, "plain-writer WriteFrame failed")
			c.Check(e.Close() == nil, "plain-writer Close failed")
			s, dec := decodeAll(t, plain.Bytes())
			c.Check(len(dec) == 1, "plain-writer decode expected one frame")
			c.Check(s.Info.NSamples == 0, "plain writer must not backfill NSamples, got %d", s.Info.NSamples)
		}
	})
}

// --- TestEncoderIO ------------------------------------------------------------

func TestEncoderIO(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		const bps = uint8(16)
		info := testInfo(2, bps)
		frame0 := makeFrame(frame.ChannelsLR, bps, 16, 1)
		frame1 := makeFrame(frame.ChannelsLR, bps, 16, 2)

		// A clean reference gives the audio start offset and frame length so
		// failures can be injected at the header, subframe and CRC precisely.
		ref := newMemFile(nil)
		refEnc, err := flac.NewEncoder(ref, info)
		c.Check(err == nil, "IO reference NewEncoder failed: %v", err)
		c.Check(refEnc.WriteFrame(frame0) == nil, "IO reference WriteFrame failed")
		c.Check(refEnc.Close() == nil, "IO reference Close failed")
		audioStart := int64(streamHeaderLen)
		frameLen := int64(len(ref.data) - streamHeaderLen)
		cutPoints := map[string]int64{
			"frame header": audioStart + 1,
			"subframe":     audioStart + frameLen/2,
			"frame CRC":    audioStart + frameLen - 1,
		}
		modes := map[string]int{
			"partial write with error": cutPartialError,
			"short write with nil":     cutShortNil,
			"zero write with nil":      cutZeroNil,
		}
		for pointName, at := range cutPoints {
			for modeName, mode := range modes {
				w := newCutWriter(nil)
				w.failAt = at
				w.mode = mode
				e, err := flac.NewEncoder(w, info)
				c.Check(err == nil, "%s/%s: NewEncoder failed: %v", pointName, modeName, err)
				seeksAfterNew := w.seeks
				firstErr := e.WriteFrame(frame0)
				c.Check(firstErr != nil, "%s/%s: cut write must surface an error", pointName, modeName)
				dataAfterFailure := len(w.data)
				writesAfterFailure := w.writes

				// The encoder is poisoned: no further writes or backfills.
				c.Check(sameError(e.WriteFrame(frame1), firstErr),
					"%s/%s: second WriteFrame did not retain the first error", pointName, modeName)
				c.Check(w.writes == writesAfterFailure, "%s/%s: WriteFrame wrote after poisoning", pointName, modeName)
				closeErr := e.Close()
				c.Check(sameError(closeErr, firstErr), "%s/%s: Close did not retain the first error", pointName, modeName)
				c.Check(w.seeks == seeksAfterNew, "%s/%s: STREAMINFO backfill attempted after failure", pointName, modeName)
				c.Check(len(w.data) == dataAfterFailure, "%s/%s: Close wrote after poisoning", pointName, modeName)
				c.Check(w.closes == 1, "%s/%s: underlying Close called %d times", pointName, modeName, w.closes)
				c.Check(e.Close() != nil && w.closes == 1, "%s/%s: repeated Close changed state", pointName, modeName)

				// The truncated output must not parse back as a valid frame.
				if s, perr := flac.New(bytes.NewReader(w.data)); perr == nil {
					if _, ferr := s.ParseNext(); ferr == nil {
						c.Check(false, "%s/%s: truncated output decoded unexpectedly", pointName, modeName)
					}
				}
			}
		}

		// WriteFrame after Close is rejected and produces no output.
		{
			w := newCutWriter(nil)
			e, _ := flac.NewEncoder(w, info)
			c.Check(e.WriteFrame(frame0) == nil, "post-close setup WriteFrame failed")
			c.Check(e.Close() == nil, "post-close setup Close failed")
			lenBefore := len(w.data)
			err := e.WriteFrame(frame1)
			c.Check(err != nil, "WriteFrame after Close must fail")
			c.Check(len(w.data) == lenBefore, "WriteFrame after Close wrote data")
			c.Check(w.closes == 1, "Close was invoked more than once")
		}

		// NewEncoder itself must propagate a failing metadata write.
		{
			w := newCutWriter(nil)
			w.failAt = 0
			w.mode = cutPartialError
			_, err := flac.NewEncoder(w, info)
			c.Check(err != nil, "NewEncoder must fail when the metadata write fails")
		}

		// A Seek failure during the STREAMINFO backfill is retained; the
		// underlying closer still runs exactly once.
		{
			w := newCutWriter(nil)
			e, _ := flac.NewEncoder(w, info)
			c.Check(e.WriteFrame(frame0) == nil, "seek-fail setup WriteFrame failed")
			// Arm after construction so NewEncoder's position probe succeeds;
			// the backfill seek targets offset 4 (after the fLaC signature).
			w.seekFailAt = 4
			err := e.Close()
			c.Check(err != nil, "backfill Seek failure must be reported")
			c.Check(w.closes == 1, "closer must run once despite Seek failure")
			c.Check(sameError(e.Close(), err), "repeated Close lost the first error")
			c.Check(w.closes == 1, "repeated Close invoked the underlying closer again")
		}

		// A failure while writing the backfilled STREAMINFO is retained and
		// the underlying closer still runs exactly once.
		{
			w := newCutWriter(nil)
			e, _ := flac.NewEncoder(w, info)
			c.Check(e.WriteFrame(frame0) == nil, "backfill-write setup WriteFrame failed")
			// Fail inside the 38-byte STREAMINFO block (offsets 4..41).
			w.failAt = 10
			w.mode = cutPartialError
			err := e.Close()
			c.Check(err != nil, "backfill write failure must be reported")
			c.Check(sameError(e.Close(), err), "repeated Close lost the backfill error")
			c.Check(w.closes == 1, "underlying closer ran %d times", w.closes)
		}

		// A closer error is returned by Close exactly once.
		{
			cw := &closeOnlyWriter{Writer: newMemFile(nil), err: errors.New("closeOnlyWriter: injected close failure")}
			e, _ := flac.NewEncoder(cw, info)
			c.Check(e.WriteFrame(frame0) == nil, "closer-error setup WriteFrame failed")
			err := e.Close()
			c.Check(err != nil && err.Error() == cw.err.Error(), "closer error not propagated")
			c.Check(cw.closes == 1, "underlying Close called %d times", cw.closes)
			c.Check(e.Close() != nil && cw.closes == 1, "repeated Close re-invoked the closer")
		}
	})
}

// --- TestEncoderFinalize ------------------------------------------------------

func TestEncoderFinalize(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		const bps = uint8(16)
		info := testInfo(2, bps)
		frames := []*frame.Frame{
			makeFrame(frame.ChannelsLR, bps, 16, 21),
			makeFrame(frame.ChannelsLR, bps, 32, 22),
			makeFrame(frame.ChannelsLR, bps, 16, 23),
		}

		// Non-zero origin: the FLAC stream is appended after an opaque prefix;
		// Close must only touch this stream and restore the audio-end cursor.
		prefix := bytes.Repeat([]byte{0x5A}, 64)
		w := newCutWriter(prefix)
		origin := w.pos
		e, err := flac.NewEncoder(w, info)
		c.Check(err == nil, "finalize NewEncoder failed: %v", err)
		for _, f := range frames {
			c.Check(e.WriteFrame(f) == nil, "finalize WriteFrame failed")
		}
		audioEnd := w.pos
		c.Check(bytes.Equal(w.data[:64], prefix), "prefix altered before Close")
		c.Check(e.Close() == nil, "finalize Close failed")
		c.Check(bytes.Equal(w.data[:64], prefix), "prefix altered by STREAMINFO backfill")
		c.Check(w.pos == audioEnd, "cursor not restored to audio end; got %d want %d", w.pos, audioEnd)
		c.Check(w.closes == 1, "underlying Close called %d times", w.closes)
		c.Check(e.Close() == nil, "repeated Close should return the first (nil) result")
		c.Check(w.closes == 1, "repeated Close invoked the underlying closer again")

		// The independent FLAC sub-stream at the origin decodes fully and its
		// STREAMINFO reflects the real totals.
		sub := w.data[origin:]
		s, got := decodeAll(t, sub)
		c.Check(len(got) == 3, "expected 3 decoded frames at non-zero origin")
		for i, f := range got {
			expectFramesEqual(c, frames[i], f, fmt.Sprintf("origin frame %d", i))
		}
		c.Check(s.Info.NSamples == 64, "backfilled NSamples mismatch; got %d", s.Info.NSamples)
		wantMD5 := interleavedMD5(frames, bps)
		c.Check(bytes.Equal(s.Info.MD5sum[:], wantMD5[:]), "backfilled MD5 mismatch")
		c.Check(s.Info.BlockSizeMin == 16 && s.Info.BlockSizeMax == 32,
			"backfilled block extrema mismatch: %d..%d", s.Info.BlockSizeMin, s.Info.BlockSizeMax)
		c.Check(s.Info.FrameSizeMin > 0 && s.Info.FrameSizeMax >= s.Info.FrameSizeMin,
			"backfilled frame extrema invalid: %d..%d", s.Info.FrameSizeMin, s.Info.FrameSizeMax)
		// The declared frame extrema describe the actual frame bytes following
		// the 42-byte signature plus STREAMINFO header.
		totalFrameBytes := len(sub) - streamHeaderLen
		c.Check(totalFrameBytes >= int(s.Info.FrameSizeMax) && s.Info.FrameSizeMin > 0,
			"declared frame extrema inconsistent with %d actual frame bytes", totalFrameBytes)

		// Zero frames: Close still backfills a consistent, empty STREAMINFO and
		// leaves the cursor at the audio start.
		empty := newCutWriter(nil)
		ee, err := flac.NewEncoder(empty, info)
		c.Check(err == nil, "empty NewEncoder failed: %v", err)
		emptyAudioEnd := empty.pos
		c.Check(ee.Close() == nil, "empty Close failed")
		c.Check(empty.pos == emptyAudioEnd, "empty-stream cursor moved by Close")
		es, eframes := decodeAll(t, empty.data)
		c.Check(len(eframes) == 0, "empty stream decoded frames")
		c.Check(es.Info.NSamples == 0, "empty stream NSamples should be zero, got %d", es.Info.NSamples)
		c.Check(es.Info.FrameSizeMin == 0 && es.Info.FrameSizeMax == 0,
			"empty stream frame sizes should be zero")
		// The MD5 of the empty PCM sequence is the standard empty-content MD5.
		emptyMD5 := md5.Sum(nil)
		c.Check(bytes.Equal(es.Info.MD5sum[:], emptyMD5[:]), "empty stream MD5 should be the empty-content MD5")

		// A plain io.Writer finalizes without seeking and remains decodable.
		var plain bytes.Buffer
		pe, _ := flac.NewEncoder(&plain, testInfo(1, bps))
		mono := makeFrame(frame.ChannelsMono, bps, 16, 31)
		c.Check(pe.WriteFrame(mono) == nil, "plain finalize WriteFrame failed")
		c.Check(pe.Close() == nil, "plain finalize Close failed")
		ps, pframes := decodeAll(t, plain.Bytes())
		c.Check(len(pframes) == 1, "plain finalize decode expected one frame")
		c.Check(ps.Info.NSamples == 0, "plain writer must not backfill NSamples")

		// A closer failure during finalization still happens at most once and
		// is sticky.
		cw := &closeOnlyWriter{Writer: newMemFile(nil), err: errors.New("finalize: injected close failure")}
		ce, _ := flac.NewEncoder(cw, info)
		c.Check(ce.WriteFrame(frames[0]) == nil, "close-fail finalize WriteFrame failed")
		cerr := ce.Close()
		c.Check(cerr != nil, "closer failure must be returned")
		c.Check(cw.closes == 1, "closer invoked %d times", cw.closes)
		c.Check(ce.Close() != nil && cw.closes == 1, "sticky Close re-invoked the closer")

		// Sanity: the per-frame digest matches an independently built raw
		// little-endian interleave hash.
		raw := make([]byte, 0, 64*2*2)
		var le [2]byte
		for _, f := range frames {
			for i := range f.Subframes[0].Samples {
				for _, sf := range f.Subframes {
					binary.LittleEndian.PutUint16(le[:], uint16(sf.Samples[i]))
					raw = append(raw, le[:]...)
				}
			}
		}
		rawMD5 := md5.Sum(raw)
		c.Check(bytes.Equal(rawMD5[:], wantMD5[:]), "independent PCM MD5 construction disagrees")
	})
}
