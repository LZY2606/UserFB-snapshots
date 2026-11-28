package flac

import (
	"bytes"
	"encoding/binary"
	"fmt"
	"io"
	"math"

	"github.com/icza/bitio"
	"github.com/mewkiz/flac/frame"
	iobits "github.com/mewkiz/flac/internal/bits"
	"github.com/mewkiz/flac/internal/hashutil/crc16"
)

// framePlan holds the fully validated and encoded representation of a single
// audio frame. It is built entirely inside a bounded, in-memory workspace: no
// byte reaches the underlying output writer until the whole frame has been
// checked and rendered, and a failed attempt never mutates the caller's
// Frame.
type framePlan struct {
	// data is the complete, byte-aligned frame: frame header, subframes,
	// zero-padding and the CRC-16 checksum.
	data []byte
	// blockSize is the number of inter-channel samples in the frame.
	blockSize uint16
	// num is the frame number (fixed block size) or first sample number
	// (variable block size) written into the frame header.
	num uint64
	// pcm is the interleaved little-endian PCM of the frame as fed to the
	// running MD5 checksum. It is retained only until the frame is committed.
	pcm []byte
}

// prepareFrame validates f against the encoder's STREAMINFO and renders the
// complete frame into an in-memory workspace. On success the returned plan is
// ready to be written to the output in a single write. On error no output has
// been touched, the encoder state is unchanged and the caller's Frame is left
// unmodified, so the corrected frame may be retried.
//
// Validation never panics on malformed metadata: bad header fields,
// prediction parameters, Rice partitions or wasted-bit declarations are
// reported as errors. Prediction and residuals are computed with wide
// integers; a residual that does not fit in a signed 32-bit value, or that
// exceeds the declared width of an escaped Rice partition, is rejected
// instead of being truncated.
//
// The exact frame size is derived from the actual warm-up samples,
// coefficients, partition parameters and Rice unary/escape lengths before any
// unary code is emitted. A frame larger than the 24-bit STREAMINFO frame size
// field allows is rejected with ErrFrameTooLarge.
func (enc *Encoder) prepareFrame(f *frame.Frame) (*framePlan, error) {
	nchannels := int(enc.Info.NChannels)
	if f == nil {
		return nil, fmt.Errorf("flac.WriteFrame: nil frame")
	}
	if len(f.Subframes) != nchannels {
		return nil, fmt.Errorf("flac.WriteFrame: subframe and channel count mismatch; expected %d, got %d", nchannels, len(f.Subframes))
	}
	switch enc.Info.BitsPerSample {
	case 8, 16, 24:
	default:
		return nil, fmt.Errorf("flac.WriteFrame: unsupported bits-per-sample %d; expected 8, 16 or 24", enc.Info.BitsPerSample)
	}
	if f.BitsPerSample != 0 && f.BitsPerSample != enc.Info.BitsPerSample {
		return nil, fmt.Errorf("flac.WriteFrame: sample size mismatch; StreamInfo has %d bits, frame header has %d bits", enc.Info.BitsPerSample, f.BitsPerSample)
	}
	// Reject reserved channel assignments before calling Count, which indexes
	// a fixed-size table and would otherwise panic.
	if f.Channels > frame.ChannelsMidSide {
		return nil, fmt.Errorf("flac.WriteFrame: reserved channel assignment %d", f.Channels)
	}
	if f.Channels.Count() != nchannels {
		return nil, fmt.Errorf("flac.WriteFrame: channel count mismatch; expected %d, got %d", nchannels, f.Channels.Count())
	}
	if f.BlockSize < 16 || f.BlockSize > 65535 {
		return nil, fmt.Errorf("flac.WriteFrame: invalid block size %d; expected 16 to 65535 samples", f.BlockSize)
	}
	blockSize := int(f.BlockSize)
	for i, subframe := range f.Subframes {
		if subframe == nil {
			return nil, fmt.Errorf("flac.WriteFrame: subframe %d is nil", i)
		}
		if subframe.NSamples != blockSize {
			return nil, fmt.Errorf("flac.WriteFrame: subframe %d NSamples mismatch; expected %d, got %d", i, blockSize, subframe.NSamples)
		}
		if len(subframe.Samples) != blockSize {
			return nil, fmt.Errorf("flac.WriteFrame: subframe %d sample count mismatch; expected %d, got %d", i, blockSize, len(subframe.Samples))
		}
	}

	// All remaining work happens on private copies so that decorrelation,
	// wasted-bit shifts and prediction analysis can never dirty the caller's
	// Frame.
	work := newWorkspace(f, enc.Info.BitsPerSample)
	if err := work.validate(); err != nil {
		return nil, err
	}
	if err := work.analyze(enc.AnalysisEnabled); err != nil {
		return nil, err
	}
	if err := work.computeResiduals(); err != nil {
		return nil, err
	}

	hdr := f.Header
	hdr.Num = enc.curNum
	// The frame header always carries the StreamInfo sample width. A zero
	// value supplied by the caller means "take it from STREAMINFO"; the value
	// is only applied to this private copy, so the caller's Header is never
	// modified.
	hdr.BitsPerSample = enc.Info.BitsPerSample

	// Render the frame header into its own small buffer. Besides being reused
	// by the full frame, this surfaces unencodable sample rates and channel
	// assignments before any subframe data is generated.
	var head bytes.Buffer
	if err := enc.encodeFrameHeader(&head, hdr); err != nil {
		return nil, err
	}

	// Derive the exact frame size from the actual coding parameters. This is
	// pure arithmetic: the long Rice unary strings are counted, not emitted,
	// so an oversized frame is rejected before a huge buffer is allocated. The
	// running total stays in 64 bits so pathological residuals cannot wrap a
	// 32-bit int before the limit check.
	subframeBits, err := work.encodedBits()
	if err != nil {
		return nil, err
	}
	predictedU := uint64(head.Len()) + uint64((subframeBits+7)/8) + 2 // header + padded subframes + CRC-16
	if predictedU > maxFrameSize {
		return nil, ErrFrameTooLarge
	}
	predictedLen := int(predictedU) // safe: bounded by maxFrameSize above.

	// Render the complete frame using the unmodified production encoders.
	var buf bytes.Buffer
	buf.Write(head.Bytes())
	// The CRC-16 covers everything from the frame sync code onwards, so seed
	// it with the already-rendered frame header.
	h := crc16.NewIBM()
	h.Write(head.Bytes())
	hw := io.MultiWriter(h, &buf)
	bw := bitio.NewWriter(hw)
	for i := range work.subs {
		sub := work.subs[i]
		// Production encodeSubframe performs the wasted-bit shift itself; the
		// workspace samples intentionally stay un-shifted.
		sf := &frame.Subframe{
			SubHeader: sub.hdr,
			Samples:   sub.samp,
			NSamples:  sub.nsamp,
		}
		if err := encodeSubframe(bw, hdr, sf, sub.bps); err != nil {
			return nil, err
		}
	}
	if _, err := bw.Align(); err != nil {
		return nil, err
	}
	crc := h.Sum16()
	if err := binary.Write(&buf, binary.BigEndian, crc); err != nil {
		return nil, err
	}

	// The arithmetic prediction and the production renderer must agree to the
	// byte; a mismatch is an encoder bug, not a caller error.
	if buf.Len() != predictedLen {
		return nil, fmt.Errorf("flac.WriteFrame: internal frame size mismatch; predicted %d bytes, encoded %d bytes", predictedLen, buf.Len())
	}

	return &framePlan{
		data:      append([]byte(nil), buf.Bytes()...),
		blockSize: f.BlockSize,
		num:       enc.curNum,
		pcm:       work.pcm,
	}, nil
}

// --- workspace ---------------------------------------------------------------

// subWorkspace is a private copy of a caller-provided Subframe together with
// the sample size (including the extra bit of a stereo side channel) used to
// encode it.
type subWorkspace struct {
	hdr   frame.SubHeader
	samp  []int32
	nsamp int
	// bps is the on-wire sample width before removing wasted bits (the side
	// channel of a decorrelated stereo frame is one bit wider).
	bps uint
	// resid holds the wide-integer residuals of predictive subframes.
	resid []int32
}

// workspace holds the private, mutable state used while validating and
// encoding a single frame.
type workspace struct {
	channels frame.Channels
	block    int
	subs     []*subWorkspace
	// pcm is the interleaved little-endian PCM of the original, correlated
	// samples; captured before decorrelation and wasted-bit shifts.
	pcm []byte
}

// newWorkspace deep-copies the frame's subframes, captures the original PCM
// bytes and applies inter-channel decorrelation to the copies. The side
// channel gets one extra bit of sample width as required by the FLAC format.
func newWorkspace(f *frame.Frame, infoBPS uint8) *workspace {
	ws := &workspace{
		channels: f.Channels,
		block:    int(f.BlockSize),
		subs:     make([]*subWorkspace, len(f.Subframes)),
	}
	for i, sf := range f.Subframes {
		ws.subs[i] = &subWorkspace{
			hdr:   sf.SubHeader,
			samp:  append([]int32(nil), sf.Samples...),
			nsamp: sf.NSamples,
			bps:   uint(infoBPS),
		}
	}
	switch f.Channels {
	case frame.ChannelsSideRight:
		// channel 0 is the side channel.
		ws.subs[0].bps++
	case frame.ChannelsLeftSide, frame.ChannelsMidSide:
		// channel 1 is the side channel.
		ws.subs[1].bps++
	}
	ws.pcm = ws.capturePCM(infoBPS)
	ws.decorrelate()
	return ws
}

// capturePCM renders the original (correlated, un-shifted) samples as
// interleaved little-endian PCM, matching frame.Frame.Hash's byte layout.
func (ws *workspace) capturePCM(bps uint8) []byte {
	width := int(bps) / 8
	out := make([]byte, 0, ws.block*len(ws.subs)*width)
	var buf [3]byte
	for i := 0; i < ws.block; i++ {
		for _, sub := range ws.subs {
			s := sub.samp[i]
			buf[0] = byte(s)
			buf[1] = byte(s >> 8)
			buf[2] = byte(s >> 16)
			out = append(out, buf[:width]...)
		}
	}
	return out
}

// decorrelate performs inter-channel decorrelation on the private samples.
func (ws *workspace) decorrelate() {
	switch ws.channels {
	case frame.ChannelsLeftSide:
		left := ws.subs[0].samp
		right := ws.subs[1].samp
		for i := range left {
			right[i] = left[i] - right[i]
		}
	case frame.ChannelsSideRight:
		left := ws.subs[0].samp
		right := ws.subs[1].samp
		for i := range left {
			left[i] = left[i] - right[i]
		}
	case frame.ChannelsMidSide:
		left := ws.subs[0].samp
		right := ws.subs[1].samp
		for i := range left {
			l := left[i]
			r := right[i]
			mid := int32((int64(l) + int64(r)) >> 1)
			side := l - r
			left[i] = mid
			right[i] = side
		}
	}
}

// validate checks every piece of subframe metadata against the FLAC format and
// the actual samples. It returns an error instead of panicking when metadata
// is malformed.
func (ws *workspace) validate() error {
	for ch, sub := range ws.subs {
		hdr := sub.hdr
		if hdr.Wasted >= sub.bps {
			return fmt.Errorf("flac.WriteFrame: subframe %d declares %d wasted bits for %d-bit samples", ch, hdr.Wasted, sub.bps)
		}
		effectiveBPS := sub.bps - hdr.Wasted
		// Wasted bits must be recoverable: every sample has to be a multiple
		// of 2^wasted.
		if hdr.Wasted > 0 {
			mask := int32(1)<<hdr.Wasted - 1
			for _, s := range sub.samp {
				if s&mask != 0 {
					return fmt.Errorf("flac.WriteFrame: subframe %d sample not divisible by 2^%d; wasted bits cannot be restored", ch, hdr.Wasted)
				}
			}
		}
		// Samples must fit in the declared sample width.
		if err := checkSampleRange(sub.samp, sub.bps, ch); err != nil {
			return err
		}

		switch hdr.Pred {
		case frame.PredConstant:
			for i := 1; i < len(sub.samp); i++ {
				if sub.samp[i] != sub.samp[0] {
					return fmt.Errorf("flac.WriteFrame: subframe %d marked constant contains differing samples", ch)
				}
			}
		case frame.PredVerbatim:
			// Raw samples are always representable once the width check passed.
		case frame.PredFixed:
			if hdr.Order < 0 || hdr.Order > 4 {
				return fmt.Errorf("flac.WriteFrame: subframe %d invalid fixed predictor order %d; expected 0 to 4", ch, hdr.Order)
			}
			if hdr.Order >= sub.nsamp {
				return fmt.Errorf("flac.WriteFrame: subframe %d fixed order %d requires at least %d warm-up samples, got %d", ch, hdr.Order, hdr.Order+1, sub.nsamp)
			}
			if err := validateWarmup(sub.samp[:hdr.Order], effectiveBPS, ch); err != nil {
				return err
			}
			if err := validateRice(hdr, sub.nsamp, ch); err != nil {
				return err
			}
		case frame.PredFIR:
			if hdr.Order < 1 || hdr.Order > 32 {
				return fmt.Errorf("flac.WriteFrame: subframe %d invalid FIR predictor order %d; expected 1 to 32", ch, hdr.Order)
			}
			if hdr.Order >= sub.nsamp {
				return fmt.Errorf("flac.WriteFrame: subframe %d FIR order %d requires at least %d warm-up samples, got %d", ch, hdr.Order, hdr.Order+1, sub.nsamp)
			}
			if hdr.CoeffPrec < 1 || hdr.CoeffPrec > 15 {
				return fmt.Errorf("flac.WriteFrame: subframe %d invalid FIR coefficient precision %d; expected 1 to 15 bits", ch, hdr.CoeffPrec)
			}
			if len(hdr.Coeffs) != hdr.Order {
				return fmt.Errorf("flac.WriteFrame: subframe %d FIR coefficient count mismatch; expected %d, got %d", ch, hdr.Order, len(hdr.Coeffs))
			}
			if err := checkSignedRange(hdr.Coeffs, hdr.CoeffPrec, ch, "FIR coefficient"); err != nil {
				return err
			}
			// The coefficient shift is stored in a signed 5-bit field.
			if hdr.CoeffShift < -16 || hdr.CoeffShift > 15 {
				return fmt.Errorf("flac.WriteFrame: subframe %d FIR coefficient shift %d out of signed 5-bit range", ch, hdr.CoeffShift)
			}
			if err := validateWarmup(sub.samp[:hdr.Order], effectiveBPS, ch); err != nil {
				return err
			}
			if err := validateRice(hdr, sub.nsamp, ch); err != nil {
				return err
			}
		default:
			return fmt.Errorf("flac.WriteFrame: subframe %d unsupported prediction method %d", ch, hdr.Pred)
		}
	}
	return nil
}

// analyze runs the production prediction analysis on verbatim subframes, using
// the existing analyzeSubframe implementation. The analysis only touches the
// private workspace copy.
func (ws *workspace) analyze(enabled bool) error {
	if !enabled {
		return nil
	}
	for _, sub := range ws.subs {
		if sub.hdr.Pred != frame.PredVerbatim {
			continue
		}
		tmp := &frame.Subframe{
			SubHeader: sub.hdr,
			Samples:   sub.samp,
			NSamples:  sub.nsamp,
		}
		analyzeSubframe(tmp, sub.bps)
		sub.hdr = tmp.SubHeader
	}
	return ws.validate()
}

// computeResiduals shifts wasted bits away on a private sample copy and
// computes the residuals of predictive subframes using wide-integer
// arithmetic. A residual outside the signed 32-bit range, or one that exceeds
// the declared escaped-partition width, is rejected rather than truncated.
func (ws *workspace) computeResiduals() error {
	for ch, sub := range ws.subs {
		hdr := sub.hdr
		// Work on a shifted copy; the production encoder re-applies the shift
		// itself when rendering.
		samples := sub.samp
		if hdr.Wasted > 0 {
			shifted := make([]int32, len(samples))
			for i, s := range samples {
				shifted[i] = s >> hdr.Wasted
			}
			samples = shifted
		}

		switch hdr.Pred {
		case frame.PredConstant, frame.PredVerbatim:
			continue
		case frame.PredFixed:
			resid, err := wideLPCResiduals(samples, sub.nsamp, hdr.Order, frame.FixedCoeffs[hdr.Order], 0, ch)
			if err != nil {
				return err
			}
			sub.resid = resid
		case frame.PredFIR:
			resid, err := wideLPCResiduals(samples, sub.nsamp, hdr.Order, hdr.Coeffs, hdr.CoeffShift, ch)
			if err != nil {
				return err
			}
			sub.resid = resid
		}
		if err := checkResidualEncoding(sub, ch); err != nil {
			return err
		}
	}
	return nil
}

// wideLPCResiduals computes prediction residuals in 64-bit arithmetic. A
// residual outside the signed 32-bit range is rejected rather than truncated.
func wideLPCResiduals(samples []int32, nsamples, order int, coeffs []int32, shift int32, ch int) ([]int32, error) {
	if shift < 0 {
		return nil, fmt.Errorf("flac.WriteFrame: subframe %d invalid negative coefficient shift", ch)
	}
	residuals := make([]int32, 0, nsamples-order)
	for i := order; i < nsamples; i++ {
		var predicted int64
		for j, c := range coeffs {
			predicted += int64(c) * int64(samples[i-j-1])
		}
		predicted >>= uint(shift)
		want := int64(samples[i]) - predicted
		if want > math.MaxInt32 || want < math.MinInt32 {
			return nil, fmt.Errorf("flac.WriteFrame: subframe %d residual at sample %d (%d) exceeds signed 32-bit range", ch, i, want)
		}
		residuals = append(residuals, int32(want))
	}
	return residuals, nil
}

// checkResidualEncoding verifies that every Rice partition covers exactly the
// residuals of the subframe and that escaped partitions declare enough bits
// for their residual values.
func checkResidualEncoding(sub *subWorkspace, ch int) error {
	hdr := sub.hdr
	rice := hdr.RiceSubframe
	paramSize := riceParamSize(hdr.ResidualCodingMethod)
	if paramSize == 0 {
		return fmt.Errorf("flac.WriteFrame: subframe %d reserved residual coding method %02b", ch, uint8(hdr.ResidualCodingMethod))
	}
	escape := uint(1)<<paramSize - 1
	cur := 0
	for i, part := range rice.Partitions {
		nsamples := partitionSize(sub.nsamp, hdr.Order, rice.PartOrder, i)
		if part.Param == escape {
			for j := 0; j < nsamples; j++ {
				r := sub.resid[cur+j]
				if !signedFits(r, part.EscapedBitsPerSample) {
					return fmt.Errorf("flac.WriteFrame: subframe %d residual %d does not fit in %d-bit escaped partition", ch, r, part.EscapedBitsPerSample)
				}
			}
		}
		cur += nsamples
	}
	if cur != len(sub.resid) {
		return fmt.Errorf("flac.WriteFrame: subframe %d Rice partitions cover %d residuals; expected %d", ch, cur, len(sub.resid))
	}
	return nil
}

// validateRice checks the structural consistency of the Rice partition layout
// before any residual is computed.
func validateRice(hdr frame.SubHeader, nsamples, ch int) error {
	paramSize := riceParamSize(hdr.ResidualCodingMethod)
	if paramSize == 0 {
		return fmt.Errorf("flac.WriteFrame: subframe %d reserved residual coding method %02b", ch, uint8(hdr.ResidualCodingMethod))
	}
	if hdr.RiceSubframe == nil {
		return fmt.Errorf("flac.WriteFrame: subframe %d predictive subframe missing Rice partition metadata", ch)
	}
	rice := hdr.RiceSubframe
	if rice.PartOrder < 0 || rice.PartOrder > 15 {
		return fmt.Errorf("flac.WriteFrame: subframe %d invalid Rice partition order %d", ch, rice.PartOrder)
	}
	nparts := 1 << rice.PartOrder
	if len(rice.Partitions) != nparts {
		return fmt.Errorf("flac.WriteFrame: subframe %d Rice partition count mismatch; expected %d, got %d", ch, nparts, len(rice.Partitions))
	}
	if rice.PartOrder > 0 && nsamples%nparts != 0 {
		return fmt.Errorf("flac.WriteFrame: subframe %d block size %d not divisible by %d Rice partitions", ch, nsamples, nparts)
	}
	escape := uint(1)<<paramSize - 1
	covered := 0
	for i, part := range rice.Partitions {
		if part.Param > escape {
			return fmt.Errorf("flac.WriteFrame: subframe %d Rice parameter %d exceeds %d-bit field", ch, part.Param, paramSize)
		}
		if part.Param == escape && part.EscapedBitsPerSample > 32 {
			return fmt.Errorf("flac.WriteFrame: subframe %d escaped partition width %d exceeds 32 bits", ch, part.EscapedBitsPerSample)
		}
		size := partitionSize(nsamples, hdr.Order, rice.PartOrder, i)
		if size < 0 {
			return fmt.Errorf("flac.WriteFrame: subframe %d Rice partition %d is smaller than the predictor order %d", ch, i, hdr.Order)
		}
		covered += size
	}
	if want := nsamples - hdr.Order; covered != want {
		return fmt.Errorf("flac.WriteFrame: subframe %d Rice partitions cover %d residuals; expected %d", ch, covered, want)
	}
	return nil
}

// riceParamSize returns the width in bits of the Rice parameter field, or 0
// for the reserved residual coding methods.
func riceParamSize(method frame.ResidualCodingMethod) uint {
	switch method {
	case frame.ResidualCodingMethodRice1:
		return 4
	case frame.ResidualCodingMethodRice2:
		return 5
	default:
		return 0
	}
}

// partitionSize returns the number of residuals in Rice partition i.
func partitionSize(nsamples, order, partOrder, i int) int {
	nparts := 1 << partOrder
	if partOrder == 0 {
		return nsamples - order
	}
	if i == 0 {
		return nsamples/nparts - order
	}
	return nsamples / nparts
}

// encodedBits counts the exact number of bits the subframes of the workspace
// occupy on the wire. The Rice unary codes are counted from the folded
// residuals but never emitted, which keeps the workspace bounded even for
// pathological residuals.
func (ws *workspace) encodedBits() (int64, error) {
	var total int64
	for ch, sub := range ws.subs {
		bits, err := sub.encodedBits(ch)
		if err != nil {
			return 0, err
		}
		total += bits
	}
	return total, nil
}

// encodedBits returns the on-wire size in bits of a single subframe.
func (sub *subWorkspace) encodedBits(ch int) (int64, error) {
	hdr := sub.hdr
	effectiveBPS := sub.bps - hdr.Wasted
	// Subframe header: 1 zero bit + 6 type bits + 1 wasted flag, followed by
	// the unary-coded (wasted-1) value when wasted bits are used.
	bits := int64(8 + hdr.Wasted)

	switch hdr.Pred {
	case frame.PredConstant:
		bits += int64(effectiveBPS)
	case frame.PredVerbatim:
		bits += int64(sub.nsamp) * int64(effectiveBPS)
	case frame.PredFixed:
		bits += int64(hdr.Order) * int64(effectiveBPS)
		rb, err := residualBits(sub, ch)
		if err != nil {
			return 0, err
		}
		bits += rb
	case frame.PredFIR:
		bits += int64(hdr.Order) * int64(effectiveBPS)
		// 4 bits coefficient precision, 5 bits shift, one field per coefficient.
		bits += 4 + 5 + int64(hdr.Order)*int64(hdr.CoeffPrec)
		rb, err := residualBits(sub, ch)
		if err != nil {
			return 0, err
		}
		bits += rb
	default:
		return 0, fmt.Errorf("flac.WriteFrame: subframe %d unsupported prediction method %d", ch, hdr.Pred)
	}
	return bits, nil
}

// residualBits counts the exact on-wire size in bits of the residual section
// of a predictive subframe.
func residualBits(sub *subWorkspace, ch int) (int64, error) {
	hdr := sub.hdr
	rice := hdr.RiceSubframe
	paramSize := riceParamSize(hdr.ResidualCodingMethod)
	// 2 bits coding method + 4 bits partition order.
	bits := int64(2 + 4)
	escape := uint(1)<<paramSize - 1
	cur := 0
	for i, part := range rice.Partitions {
		nsamples := partitionSize(sub.nsamp, hdr.Order, rice.PartOrder, i)
		bits += int64(paramSize)
		if part.Param == escape {
			// 5-bit escape width followed by raw two's complement residuals.
			bits += 5 + int64(nsamples)*int64(part.EscapedBitsPerSample)
			cur += nsamples
			continue
		}
		for j := 0; j < nsamples; j++ {
			bits += riceResidualBits(part.Param, sub.resid[cur])
			cur++
		}
	}
	if cur != len(sub.resid) {
		return 0, fmt.Errorf("flac.WriteFrame: subframe %d Rice partitions cover %d residuals; expected %d", ch, cur, len(sub.resid))
	}
	return bits, nil
}

// riceResidualBits returns the exact on-wire size in bits of one Rice
// residual: the unary-coded quotient (high part) plus the k binary low bits.
func riceResidualBits(k uint, residual int32) int64 {
	folded := iobits.EncodeZigZag(residual)
	high := folded >> k
	return int64(high) + 1 + int64(k)
}

// validateWarmup ensures warm-up samples fit in the effective sample width.
func validateWarmup(warmup []int32, bps uint, ch int) error {
	for i, s := range warmup {
		if !signedFits(s, bps) {
			return fmt.Errorf("flac.WriteFrame: subframe %d warm-up sample %d (%d) does not fit in %d bits", ch, i, s, bps)
		}
	}
	return nil
}

// checkSampleRange verifies every sample fits in the (possibly side-channel
// widened) sample size of the subframe.
func checkSampleRange(samples []int32, bps uint, ch int) error {
	for i, s := range samples {
		if !signedFits(s, bps) {
			return fmt.Errorf("flac.WriteFrame: subframe %d sample %d (%d) does not fit in %d bits", ch, i, s, bps)
		}
	}
	return nil
}

// checkSignedRange verifies all values fit in a signed n-bit two's complement
// field.
func checkSignedRange(vals []int32, n uint, ch int, what string) error {
	for i, v := range vals {
		if !signedFits(v, n) {
			return fmt.Errorf("flac.WriteFrame: subframe %d %s %d (%d) does not fit in %d bits", ch, what, i, v, n)
		}
	}
	return nil
}

// signedFits reports whether x fits in a signed n-bit two's complement field.
// A zero-width field only holds the value zero.
func signedFits(x int32, n uint) bool {
	if n == 0 {
		return x == 0
	}
	if n >= 32 {
		return true
	}
	limit := int64(1) << (n - 1)
	return int64(x) >= -limit && int64(x) < limit
}
