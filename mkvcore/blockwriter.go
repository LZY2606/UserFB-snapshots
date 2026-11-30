// Copyright 2019 The ebml-go authors.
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

package mkvcore

import (
	"bytes"
	"encoding/binary"
	"errors"
	"io"
	"math"
	"sync"

	"github.com/at-wat/ebml-go"
)

// ErrIgnoreOldFrame means that a frame has too old timestamp and ignored.
var ErrIgnoreOldFrame = errors.New("too old frame")

// ErrBlockWriterClosed means that a block was written to an already closed track writer.
var ErrBlockWriterClosed = errors.New("block writer already closed")

type blockWriter struct {
	trackNumber uint64
	f           chan *frame
	wg          *sync.WaitGroup

	// closeMu guards the close bookkeeping below.
	closeMu sync.Mutex
	closed  bool
	err     error
	// closeDone is closed once err has been saved by the first Close.
	closeDone chan struct{}
	// last is true for the writer that finalizes the output on Close.
	last bool
	// done is closed by the muxer goroutine after the output is finalized.
	done <-chan struct{}
	// result holds the termination error shared with the last writer.
	result *closeResult
	// returnErr makes the last Close return the termination error.
	returnErr bool
}

// closeResult carries the termination error of the output from the finalizer
// goroutine to the last closed track writer.
type closeResult struct {
	mu  sync.Mutex
	err error
}

func (r *closeResult) set(err error) {
	r.mu.Lock()
	r.err = err
	r.mu.Unlock()
}

func (r *closeResult) get() error {
	r.mu.Lock()
	defer r.mu.Unlock()
	return r.err
}

type frame struct {
	trackNumber uint64
	keyframe    bool
	timestamp   int64
	b           []byte
}

func (w *blockWriter) Write(keyframe bool, timestamp int64, b []byte) (int, error) {
	if w.isClosed() {
		return 0, ErrBlockWriterClosed
	}
	w.f <- &frame{
		trackNumber: w.trackNumber,
		keyframe:    keyframe,
		timestamp:   timestamp,
		b:           b,
	}
	return len(b), nil
}

func (w *blockWriter) Close() error {
	w.closeMu.Lock()
	if w.closed {
		w.closeMu.Unlock()
		// Wait for the first Close to save its result, then return it.
		<-w.closeDone
		w.closeMu.Lock()
		err := w.err
		w.closeMu.Unlock()
		return err
	}
	w.closed = true
	w.closeMu.Unlock()

	w.wg.Done()

	// If it is the last writer, block until the output is finalized so that
	// the result of finalization (including fatal errors) can be returned.
	// Non-last writers return immediately and the remaining tracks keep
	// writing.
	var err error
	if w.last {
		// Wait for the ordinary data, the Cues and the underlying Close to
		// complete, then return the termination error of this run.
		<-w.done
		if w.returnErr {
			err = w.result.get()
		}
	}
	// Non-last writers return immediately; the remaining tracks keep writing.

	w.closeMu.Lock()
	w.err = err
	w.closeMu.Unlock()
	close(w.closeDone)
	return err
}

func (w *blockWriter) isClosed() bool {
	w.closeMu.Lock()
	defer w.closeMu.Unlock()
	return w.closed
}

// TrackDescription stores track number and its TrackEntry struct.
type TrackDescription struct {
	TrackNumber uint64
	TrackEntry  interface{}
}

// NewSimpleBlockWriter creates BlockWriteCloser for each track specified as tracks argument.
// Blocks will be written to the writer as EBML SimpleBlocks.
// Given io.WriteCloser will be closed automatically; don't close it by yourself.
// Frames written to each track must be sorted by their timestamp.
func NewSimpleBlockWriter(w0 io.WriteCloser, tracks []TrackDescription, opts ...BlockWriterOption) ([]BlockWriteCloser, error) {
	options := &BlockWriterOptions{
		BlockReadWriterOptions: BlockReadWriterOptions{
			onFatal: func(err error) {
				panic(err)
			},
		},
		ebmlHeader:         nil,
		segmentInfo:        nil,
		interceptor:        nil,
		seekHead:           false,
		minClusterDuration: 0,
		maxClusterDuration: 0x7FFF,
	}
	for _, o := range opts {
		if err := o.ApplyToBlockWriterOptions(options); err != nil {
			return nil, err
		}
	}
	if options.tailCues && options.cuesReservedSize > 0 {
		return nil, ErrTailCuesWithReservedCues
	}

	// Validate Cues requirements
	var writerAt io.WriterAt
	if options.cuesReservedSize > 0 {
		if !options.seekHead {
			return nil, ErrCuesRequiresSeekHead
		}
		var ok bool
		writerAt, ok = w0.(io.WriterAt)
		if !ok {
			seeker, ok := w0.(io.WriteSeeker)
			if !ok {
				return nil, ErrCuesRequiresSeeker
			}
			writerAt = &writerAtBySeeker{
				WriteSeeker: seeker,
			}
		}
	}

	w := &writerWithSizeCount{w: w0}

	header := flexHeader{
		Header: options.ebmlHeader,
		Segment: flexSegment{
			Info: options.segmentInfo,
		},
	}
	for _, t := range tracks {
		header.Segment.Tracks.TrackEntry = append(header.Segment.Tracks.TrackEntry, t.TrackEntry)
	}

	// When Cues are enabled and segmentInfo supports it, set a placeholder
	// Duration so the marshaler includes the element in the output.
	// We'll overwrite it with the real value at finalization.
	if options.cuesReservedSize > 0 {
		if ds, ok := options.segmentInfo.(durationSettable); ok {
			ds.SetDuration(math.SmallestNonzeroFloat64)
		}
	}

	var durationElementPos uint64
	var segmentDataStart uint64
	if options.seekHead {
		var err error
		segmentDataStart, durationElementPos, err = setSeekHead(&header, options.cuesReservedSize > 0, options.marshalOpts...)
		if err != nil {
			return nil, err
		}
	} else if options.tailCues {
		// Tail Cues are addressed relative to the start of the Segment
		// contents, which is the first byte written when there is no SeekHead.
		var err error
		segmentDataStart, err = segmentDataStartOf(&header, options.marshalOpts...)
		if err != nil {
			return nil, err
		}
	}
	if err := ebml.Marshal(&header, w, options.marshalOpts...); err != nil {
		return nil, err
	}

	// Reserve space for Cues by writing a Void element
	var cuesReservedStart uint64
	var posAfterHeader uint64
	if options.cuesReservedSize > 0 {
		cuesReservedStart = uint64(w.Size())
		ve := voidElement(options.cuesReservedSize)
		if _, err := w.Write(ve); err != nil {
			return nil, err
		}
	}
	posAfterHeader = uint64(w.Size())

	w.Clear()

	ch := make(chan *frame)
	wg := sync.WaitGroup{}
	var ws []BlockWriteCloser
	var fw []BlockWriter
	var fr []BlockReader
	result := &closeResult{}
	done := make(chan struct{})

	for i, t := range tracks {
		wg.Add(1)
		var chSrc chan *frame
		if options.interceptor == nil {
			chSrc = ch
		} else {
			chSrc = make(chan *frame)
			fr = append(fr, &filterReader{chSrc})
			fw = append(fw, &filterWriter{t.TrackNumber, ch})
		}
		ws = append(ws, &blockWriter{
			trackNumber: t.TrackNumber,
			f:           chSrc,
			wg:          &wg,
			closeDone:   make(chan struct{}),
			last:        i == len(tracks)-1,
			done:        done,
			result:      result,
			returnErr:   options.tailCues,
		})
	}

	filterFlushed := make(chan struct{})
	if options.interceptor != nil {
		go func() {
			options.interceptor.Intercept(fr, fw)
			close(filterFlushed)
		}()
	} else {
		close(filterFlushed)
	}

	closed := make(chan struct{})
	go func() {
		wg.Wait()
		for _, c := range fr {
			c.(*filterReader).close()
		}
		<-filterFlushed
		close(closed)
	}()

	go func() {
		const invalidTimestamp = int64(0x7FFFFFFFFFFFFFFF)
		tc0 := invalidTimestamp
		tc1 := invalidTimestamp
		lastTc := int64(0)

		// Cues tracking state
		runningPos := posAfterHeader
		var cuePoints []cuePoint
		// tailCuePoints address keyframe blocks relative to their Cluster.
		var tailCuePoints []tailCuePoint
		// clusterBase is the position of the current Cluster's contents,
		// relative to the start of the Segment data.
		clusterBase := posAfterHeader - segmentDataStart
		// blockBase is the position of the next SimpleBlock to be written,
		// relative to the start of the current Cluster's contents.
		blockBase := uint64(0)

		// fatal reports a fatal error once, both through the configured
		// handler and through the termination error returned by Close.
		var fatalOnce sync.Once
		fatal := func(err error) {
			result.set(err)
			fatalOnce.Do(func() {
				if options.onFatal != nil {
					options.onFatal(err)
				}
			})
		}

		defer func() {
			// Finalize WebM
			if tc0 == invalidTimestamp {
				// No data written
				tc0 = 0
			}
			cluster := struct {
				Cluster simpleBlockCluster `ebml:"Cluster,size=unknown"`
			}{
				Cluster: simpleBlockCluster{
					Timecode: uint64(lastTc - tc0),
					PrevSize: uint64(w.Size()),
				},
			}
			if err := ebml.Marshal(&cluster, w, options.marshalOpts...); err != nil {
				fatal(err)
			}

			// Write Cues to the reserved space
			if options.cuesReservedSize > 0 && len(cuePoints) > 0 {
				writeCuesToReserved(
					writerAt, cuePoints, options.marshalOpts,
					cuesReservedStart, options.cuesReservedSize,
					options.onFatal,
				)
			}

			// Append the Cues element at the end of the stream.
			if options.tailCues && len(tailCuePoints) > 0 {
				cuesData := struct {
					Cues tailCues `ebml:"Cues"`
				}{
					Cues: tailCues{CuePoint: tailCuePoints},
				}
				if err := ebml.Marshal(&cuesData, w, options.marshalOpts...); err != nil {
					fatal(err)
				}
			}

			// Overwrite the placeholder Duration with the real value.
			// Duration element layout: 2-byte ID (0x44 0x89) + 1-byte VINT (0x88) + 8-byte float64.
			if durationElementPos > 0 && writerAt != nil {
				duration := float64(lastTc - tc0)
				var buf [8]byte
				binary.BigEndian.PutUint64(buf[:], math.Float64bits(duration))
				if _, err := writerAt.WriteAt(buf[:], int64(durationElementPos)+3); err != nil {
					fatal(err)
				}
			}

			if err := w.Close(); err != nil {
				fatal(err)
			}
			close(done)
		}()

	L_WRITE:
		for {
			select {
			case <-closed:
				break L_WRITE
			case f := <-ch:
				if tc0 == invalidTimestamp {
					tc0 = f.timestamp
				}
				lastTc = f.timestamp
				tc := f.timestamp - tc1
				if tc1 == invalidTimestamp ||
					tc >= options.maxClusterDuration ||
					(f.trackNumber == options.mainTrackNumber && tc >= options.minClusterDuration && f.keyframe) {
					// Create new Cluster
					tc1 = f.timestamp
					tc = 0

					// Collect CuePoint before Clear
					if options.cuesReservedSize > 0 {
						runningPos += uint64(w.Size())
						cuePoints = append(cuePoints, cuePoint{
							CueTime: uint64(tc1 - tc0),
							CueTrackPositions: []cueTrackPosition{{
								CueTrack:           f.trackNumber,
								CueClusterPosition: runningPos - segmentDataStart,
							}},
						})
					}

					// The next Cluster starts at the current write position.
					clusterBase = posAfterHeader + uint64(w.Size()) - segmentDataStart

					cluster := struct {
						Cluster simpleBlockCluster `ebml:"Cluster,size=unknown"`
					}{
						Cluster: simpleBlockCluster{
							Timecode: uint64(tc1 - tc0),
							PrevSize: uint64(w.Size()),
						},
					}
					w.Clear()
					if err := ebml.Marshal(&cluster, w, options.marshalOpts...); err != nil {
						fatal(err)
						return
					}
					// SimpleBlocks follow the Cluster header inside the
					// unknown-sized Cluster contents. The header is the
					// 4-byte Cluster ID followed by an 8-byte size VINT.
					const clusterHeaderSize = 4 + 8
					blockBase = uint64(w.Size()) - clusterHeaderSize
				}
				if tc <= -0x7FFF {
					// Ignore too old frame
					if options.onError != nil {
						options.onError(ErrIgnoreOldFrame)
					}
					continue
				}

				b := struct {
					Block ebml.Block `ebml:"SimpleBlock"`
				}{
					ebml.Block{
						TrackNumber: f.trackNumber,
						Timecode:    int16(tc),
						Keyframe:    f.keyframe,
						Data:        [][]byte{f.b},
					},
				}
				// Write SimpleBlock to the file
				sizeBefore := w.Size()
				if err := ebml.Marshal(&b, w, options.marshalOpts...); err != nil {
					fatal(err)
					return
				}
				if options.tailCues && f.keyframe {
					tailCuePoints = append(tailCuePoints, tailCuePoint{
						CueTime: uint64(f.timestamp - tc0),
						CueTrackPositions: []tailCueTrackPosition{{
							CueTrack:            f.trackNumber,
							CueClusterPosition:  clusterBase,
							CueRelativePosition: blockBase,
						}},
					})
				}
				blockBase += uint64(w.Size() - sizeBefore)
			}
		}
	}()

	return ws, nil
}

// voidElement creates an EBML Void element of exactly totalSize bytes.
// Always uses 8-byte VINT for simplicity; callers must ensure totalSize >= 9.
func voidElement(totalSize int) []byte {
	buf := make([]byte, totalSize)
	buf[0] = 0xEC // Void Element ID
	dataSize := uint64(totalSize - 9)
	buf[1] = 0x01
	buf[2] = byte(dataSize >> 48)
	buf[3] = byte(dataSize >> 40)
	buf[4] = byte(dataSize >> 32)
	buf[5] = byte(dataSize >> 24)
	buf[6] = byte(dataSize >> 16)
	buf[7] = byte(dataSize >> 8)
	buf[8] = byte(dataSize)
	return buf
}

// writeCuesToReserved marshals Cues and writes them into the reserved Void space.
func writeCuesToReserved(
	writerAt io.WriterAt,
	cuePoints []cuePoint,
	marshalOpts []ebml.MarshalOption,
	reservedStart uint64, reservedSize int,
	onFatal func(error),
) {
	var buf bytes.Buffer
	var cuesBytes []byte
	var remaining int

	for {
		cuesData := struct {
			Cues cues `ebml:"Cues"`
		}{
			Cues: cues{CuePoint: cuePoints},
		}
		buf.Reset()
		if err := ebml.Marshal(&cuesData, &buf, marshalOpts...); err != nil {
			if onFatal != nil {
				onFatal(err)
			}
			return
		}

		cuesBytes = buf.Bytes()
		remaining = reservedSize - len(cuesBytes)
		if remaining == 0 || remaining >= 9 {
			break
		}

		if len(cuePoints) == 1 {
			// The space is too small and no cue can be written.
			cuesBytes = nil
			break
		}

		// Cues don't fit, or leftover space is too small for a Void element
		// (need 9 bytes minimum: 1-byte ID + 8-byte VINT).
		// Downsample the cues to fit the space and retry.
		cuePoints2 := make([]cuePoint, 0, len(cuePoints)/2)
		for i := 0; i < len(cuePoints); i += 2 {
			cuePoints2 = append(cuePoints2, cuePoints[i])
		}
		cuePoints = cuePoints2
	}

	if remaining > 0 {
		cuesBytes = append(cuesBytes, voidElement(remaining)...)
	}
	if _, err := writerAt.WriteAt(cuesBytes, int64(reservedStart)); err != nil {
		if onFatal != nil {
			onFatal(err)
		}
	}
}
