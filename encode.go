package flac

import (
	"bytes"
	"crypto/md5"
	"errors"
	"hash"
	"io"

	"github.com/icza/bitio"
	"github.com/mewkiz/flac/meta"
	"github.com/mewkiz/pkg/errutil"
)

// ErrFrameTooLarge reports that a frame cannot be encoded because its size
// would exceed the 24-bit frame size field of the STREAMINFO block
// (16777215 bytes). The error is retryable: no data has been written to the
// output stream and neither the frame, the frame number nor any encoder
// statistics have been modified, so the caller may adjust the frame (e.g. use
// a smaller block size or a different prediction method) and retry.
var ErrFrameTooLarge = errors.New("flac: encoded frame exceeds maximum frame size of 16777215 bytes")

// maxFrameSize is the largest frame size representable in the 24-bit frame
// size fields of the STREAMINFO metadata block.
const maxFrameSize = 1<<24 - 1 // 16777215

// An Encoder represents a FLAC encoder.
type Encoder struct {
	// FLAC stream of encoder.
	*Stream
	// Underlying io.Writer or io.WriteCloser to the output stream.
	w io.Writer
	// Minimum and maximum block size (in samples) of frames written by encoder.
	blockSizeMin, blockSizeMax uint16
	// Minimum and maximum frame size (in bytes) of frames written by encoder.
	frameSizeMin, frameSizeMax uint32
	// MD5 running hash of unencoded audio samples.
	md5sum hash.Hash
	// Total number of samples (per channel) written by encoder.
	nsamples uint64
	// Current frame number if block size is fixed, and the first sample number
	// of the current frame otherwise.
	curNum uint64
	// AnalysisEnabled indicates whether analysis is enabled for the encoder.
	AnalysisEnabled bool

	// streamStart is the output position at which this FLAC stream starts; the
	// STREAMINFO backfill at Close is applied relative to it, leaving any data
	// preceding the stream untouched.
	streamStart int64
	// audioEnd is the output position directly after the last successfully
	// written frame; Close restores the output cursor to this position.
	audioEnd int64
	// canBackfill reports whether the underlying writer supports seeking back
	// to the STREAMINFO block of this stream.
	canBackfill bool
	// err is the first I/O error encountered while writing to the output
	// stream. Once set, all subsequent WriteFrame and Close calls return it
	// without writing any further data.
	err error
	// closed reports whether Close has already been called.
	closed bool
	// closeErr is the result of the first (and only) Close call.
	closeErr error
}

// NewEncoder returns a new FLAC encoder for the given metadata StreamInfo block
// and optional metadata blocks.
//
// The encoder writes an independent FLAC stream starting at the current output
// position of w. Any data already present in the output (e.g. a prefix the
// caller is appending to) is left untouched. If w implements io.WriteSeeker,
// Close backfills the STREAMINFO block belonging to this stream and restores
// the output position to the end of the stream's audio data. A plain
// io.Writer is fully supported; in that case the STREAMINFO block is not
// backfilled.
//
// By default prediction analysis is enabled. For more information, see
// Encoder.EnablePredictionAnalysis.
func NewEncoder(w io.Writer, info *meta.StreamInfo, blocks ...*meta.Block) (*Encoder, error) {
	if info == nil {
		return nil, errutil.New("flac.NewEncoder: nil StreamInfo")
	}
	if info.NChannels < 1 || info.NChannels > 8 {
		return nil, errutil.Newf("flac.NewEncoder: invalid channel count %d; expected 1 to 8", info.NChannels)
	}
	switch info.BitsPerSample {
	case 8, 16, 24:
	default:
		return nil, errutil.Newf("flac.NewEncoder: unsupported bits-per-sample %d; expected 8, 16 or 24", info.BitsPerSample)
	}

	// Record the current output position so that Close can backfill this
	// stream's STREAMINFO block without touching any prefix data.
	streamStart := int64(0)
	canBackfill := false
	if ws, ok := w.(io.WriteSeeker); ok {
		pos, err := ws.Seek(0, io.SeekCurrent)
		if err != nil {
			return nil, errutil.Err(err)
		}
		streamStart = pos
		canBackfill = true
	}

	enc := &Encoder{
		Stream: &Stream{
			Info:   info,
			Blocks: blocks,
		},
		w:               w,
		md5sum:          md5.New(),
		streamStart:     streamStart,
		canBackfill:     canBackfill,
		AnalysisEnabled: true, // enable prediction analysis by default.
	}

	// Encode the signature and metadata blocks into a bounded buffer so that a
	// failure never leaves a partial FLAC header behind.
	var head bytes.Buffer
	bw := bitio.NewWriter(&head)
	if _, err := bw.Write(flacSignature); err != nil {
		return nil, errutil.Err(err)
	}
	if err := encodeStreamInfo(bw, info, len(blocks) == 0); err != nil {
		return nil, errutil.Err(err)
	}
	for i, block := range blocks {
		if err := encodeBlock(bw, block, i == len(blocks)-1); err != nil {
			return nil, errutil.Err(err)
		}
	}
	if _, err := bw.Align(); err != nil {
		return nil, errutil.Err(err)
	}

	n, err := w.Write(head.Bytes())
	if err != nil {
		enc.err = errutil.Err(err)
		return nil, enc.err
	}
	if n != head.Len() {
		enc.err = io.ErrShortWrite
		return nil, enc.err
	}
	enc.audioEnd = enc.streamStart + int64(head.Len())

	// Return encoder to be used for encoding audio samples.
	return enc, nil
}

// Close flushes any pending writes and finalizes the FLAC stream.
//
// If the underlying writer implements io.WriteSeeker, Close backfills this
// stream's STREAMINFO block with the total sample count, the MD5 checksum of
// the unencoded audio samples, and the minimum and maximum frame and block
// sizes, and then restores the output position to the end of the stream's
// audio data. Data preceding the stream is never modified. If the writer does
// not support seeking, no backfill is attempted.
//
// If the underlying writer implements io.Closer, it is closed at most once,
// even if the finalization fails. Repeated calls to Close return the result of
// the first call without performing any additional work.
func (enc *Encoder) Close() error {
	if enc.closed {
		return enc.closeErr
	}
	enc.closed = true

	closeErr := enc.finalize()
	if closer, ok := enc.w.(io.Closer); ok {
		// Report the closer's error verbatim, as the original Encoder did, so
		// callers can recognize sentinel errors from their own writer.
		if err := closer.Close(); err != nil && closeErr == nil {
			closeErr = err
		}
	}
	enc.closeErr = closeErr
	return closeErr
}

// finalize backfills the STREAMINFO block of this stream and restores the
// output cursor to the end of the stream's audio data. It records the first
// I/O error encountered; after such an error no further backfill attempts are
// made on subsequent calls.
func (enc *Encoder) finalize() error {
	// A failed frame write already poisoned the encoder; no further writes,
	// including the STREAMINFO backfill, may be attempted.
	if enc.err != nil {
		return enc.err
	}
	if !enc.canBackfill {
		// Nothing to backfill without seeking support; the output position of
		// a plain io.Writer is implicitly the end of the written audio data.
		return nil
	}
	ws := enc.w.(io.WriteSeeker)

	// Update minimum and maximum block size (in samples) and frame size (in
	// bytes) of FLAC stream. With no committed frames there are no observed
	// block extrema, so keep the block sizes the caller supplied in StreamInfo;
	// frame sizes are always reported as zero ("unknown") for an empty stream.
	if enc.nsamples > 0 {
		enc.Info.BlockSizeMin = enc.blockSizeMin
		enc.Info.BlockSizeMax = enc.blockSizeMax
		enc.Info.FrameSizeMin = enc.frameSizeMin
		enc.Info.FrameSizeMax = enc.frameSizeMax
	} else {
		enc.Info.FrameSizeMin = 0
		enc.Info.FrameSizeMax = 0
	}
	// Update total number of samples (per channel) of FLAC stream.
	enc.Info.NSamples = enc.nsamples
	// Update MD5 checksum of the unencoded audio samples.
	sum := enc.md5sum.Sum(nil)
	copy(enc.Info.MD5sum[:], sum)

	// Render the updated STREAMINFO block before moving the cursor so that a
	// rendering error does not leave the writer at the wrong position.
	var head bytes.Buffer
	bw := bitio.NewWriter(&head)
	if err := encodeStreamInfo(bw, enc.Info, len(enc.Blocks) == 0); err != nil {
		enc.err = errutil.Err(err)
		return enc.err
	}
	if _, err := bw.Align(); err != nil {
		enc.err = errutil.Err(err)
		return enc.err
	}

	// Seek to the STREAMINFO block of this stream. The 4-byte FLAC signature
	// precedes it; both positions are relative to streamStart, so any prefix
	// data stays untouched.
	if _, err := ws.Seek(enc.streamStart+int64(len(flacSignature)), io.SeekStart); err != nil {
		enc.err = errutil.Err(err)
		return enc.err
	}
	patch := head.Bytes()
	n, err := ws.Write(patch)
	if err != nil {
		enc.err = errutil.Err(err)
		return enc.err
	}
	if n != len(patch) {
		enc.err = io.ErrShortWrite
		return enc.err
	}

	// Restore the output cursor to the end of this stream's audio data.
	if _, err := ws.Seek(enc.audioEnd, io.SeekStart); err != nil {
		enc.err = errutil.Err(err)
		return enc.err
	}
	return nil
}

// EnablePredictionAnalysis specifies whether to enable analysis for the
// encoder. When analysis is enabled, subframes that are currently marked as
// PredVerbatim will be analyzed to use the best prediction method
// (constant, fixed or verbatim) based on size.
func (enc *Encoder) EnablePredictionAnalysis(enable bool) {
	enc.AnalysisEnabled = enable
}
