package flac_test

import (
	"bytes"
	"errors"
	"fmt"
	"io"

	"github.com/mewkiz/flac"
	"github.com/mewkiz/flac/frame"
	"github.com/mewkiz/flac/meta"
)

// exampleFile is a small in-memory io.WriteSeeker + io.Closer built solely
// from the standard library. It models appending a FLAC stream after data that
// already exists in a file.
type exampleFile struct {
	data []byte
	pos  int64
}

func (f *exampleFile) Write(p []byte) (int, error) {
	end := f.pos + int64(len(p))
	if end > int64(len(f.data)) {
		f.data = append(f.data, make([]byte, end-int64(len(f.data)))...)
	}
	copy(f.data[f.pos:end], p)
	f.pos = end
	return len(p), nil
}

func (f *exampleFile) Seek(offset int64, whence int) (int64, error) {
	switch whence {
	case io.SeekCurrent:
		offset += f.pos
	case io.SeekEnd:
		offset += int64(len(f.data))
	}
	if offset < 0 {
		return f.pos, errors.New("negative position")
	}
	f.pos = offset
	return offset, nil
}

func (f *exampleFile) Close() error { return nil }

// exampleMonoFrame builds a deterministic 16-bit mono frame.
func exampleMonoFrame() *frame.Frame {
	const blockSize = 16
	samples := make([]int32, blockSize)
	for i := range samples {
		samples[i] = int32(i*257 - 1000)
	}
	return &frame.Frame{
		Header: frame.Header{
			HasFixedBlockSize: true,
			BlockSize:         blockSize,
			SampleRate:        44100,
			Channels:          frame.ChannelsMono,
		},
		Subframes: []*frame.Subframe{{
			SubHeader: frame.SubHeader{Pred: frame.PredVerbatim},
			Samples:   samples,
			NSamples:  blockSize,
		}},
	}
}

// ExampleNewEncoder shows how an encoder appends an independent FLAC stream
// after an existing prefix: Close only backfills the new stream's STREAMINFO,
// leaves the prefix untouched and restores the cursor at the end of the audio.
func ExampleNewEncoder() {
	prefix := []byte("EXISTING-DATA")
	file := &exampleFile{data: append([]byte(nil), prefix...), pos: int64(len(prefix))}
	streamStart := file.pos

	info := &meta.StreamInfo{
		BlockSizeMin:  16,
		BlockSizeMax:  16,
		SampleRate:    44100,
		NChannels:     1,
		BitsPerSample: 16,
	}
	enc, err := flac.NewEncoder(file, info)
	if err != nil {
		fmt.Println("new encoder:", err)
		return
	}
	if err := enc.WriteFrame(exampleMonoFrame()); err != nil {
		fmt.Println("write frame:", err)
		return
	}
	if err := enc.Close(); err != nil {
		fmt.Println("close:", err)
		return
	}

	// The prefix is untouched and the cursor sits at the end of the audio.
	fmt.Printf("prefix kept: %t\n", bytes.Equal(file.data[:len(prefix)], prefix))
	fmt.Printf("cursor at audio end: %t\n", file.pos == int64(len(file.data)))

	// The appended bytes are an independent FLAC stream on their own.
	stream, err := flac.New(bytes.NewReader(file.data[streamStart:]))
	if err != nil {
		fmt.Println("parse:", err)
		return
	}
	f, err := stream.ParseNext()
	if err != nil {
		fmt.Println("parse frame:", err)
		return
	}
	fmt.Printf("frames: 1, frame number: %d, samples: %d\n", f.Num, len(f.Subframes[0].Samples))
	fmt.Printf("stream info samples: %d\n", stream.Info.NSamples)
	// Output:
	// prefix kept: true
	// cursor at audio end: true
	// frames: 1, frame number: 0, samples: 16
	// stream info samples: 16
}

// ExampleEncoder_WriteFrame shows the retry contract: a rejected frame writes
// nothing and leaves the frame number untouched, so a corrected frame can be
// encoded as if the failed attempt never happened. A plain io.Writer is
// sufficient; no seeking support is required.
func ExampleEncoder_WriteFrame() {
	var out bytes.Buffer // plain io.Writer: STREAMINFO is not backfilled.
	info := &meta.StreamInfo{
		BlockSizeMin:  16,
		BlockSizeMax:  16,
		SampleRate:    44100,
		NChannels:     1,
		BitsPerSample: 16,
	}
	enc, err := flac.NewEncoder(&out, info)
	if err != nil {
		fmt.Println("new encoder:", err)
		return
	}

	// Fixed predictors only accept orders 0..4, so this frame is rejected
	// before any output is produced.
	bad := exampleMonoFrame()
	bad.Subframes[0].Pred = frame.PredFixed
	bad.Subframes[0].Order = 5
	bad.Subframes[0].RiceSubframe = &frame.RiceSubframe{
		Partitions: []frame.RicePartition{{Param: 0}},
	}
	fmt.Printf("rejected: %t\n", enc.WriteFrame(bad) != nil)
	fmt.Printf("only the stream header was written: %t\n", out.Len() == 42)

	// Correct the frame and retry; it still receives frame number zero.
	good := exampleMonoFrame()
	if err := enc.WriteFrame(good); err != nil {
		fmt.Println("retry:", err)
		return
	}
	fmt.Printf("retried frame number: %d\n", good.Num)
	if err := enc.Close(); err != nil {
		fmt.Println("close:", err)
		return
	}
	// Output:
	// rejected: true
	// only the stream header was written: true
	// retried frame number: 0
}
