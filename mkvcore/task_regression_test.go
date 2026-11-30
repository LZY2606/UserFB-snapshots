// Copyright 2026 The ebml-go authors.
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
	"errors"
	"sync"
	"testing"
	"time"

	"github.com/at-wat/ebml-go"
	"github.com/at-wat/ebml-go/task_support/taskcheck"
)

// taskLocalBuffer is an append-only, non-seekable io.WriteCloser used to
// exercise the tail-index mode without any Seek or WriterAt support.
type taskLocalBuffer struct {
	mu     sync.Mutex
	buf    []byte
	closed chan struct{}
}

func newTaskLocalBuffer() *taskLocalBuffer {
	return &taskLocalBuffer{closed: make(chan struct{})}
}

func (b *taskLocalBuffer) Write(p []byte) (int, error) {
	b.mu.Lock()
	defer b.mu.Unlock()
	b.buf = append(b.buf, p...)
	return len(p), nil
}

func (b *taskLocalBuffer) Close() error {
	close(b.closed)
	return nil
}

func (b *taskLocalBuffer) Bytes() []byte {
	b.mu.Lock()
	defer b.mu.Unlock()
	out := make([]byte, len(b.buf))
	copy(out, b.buf)
	return out
}

// taskFailingSink is append-only and fails its Close with a fixed error.
type taskFailingSink struct {
	taskLocalBuffer
	err error
}

func (s *taskFailingSink) Close() error {
	close(s.closed)
	return s.err
}

type taskTailIndex struct {
	Segment struct {
		Cues    *taskCues     `ebml:"Cues"`
		Tracks  flexTracks    `ebml:"Tracks"`
		Cluster []taskCluster `ebml:"Cluster,size=unknown"`
	} `ebml:"Segment,size=unknown"`
}

type taskCues struct {
	CuePoint []struct {
		CueTime           uint64 `ebml:"CueTime"`
		CueTrackPositions []struct {
			CueTrack            uint64 `ebml:"CueTrack"`
			CueClusterPosition  uint64 `ebml:"CueClusterPosition"`
			CueRelativePosition uint64 `ebml:"CueRelativePosition"`
		} `ebml:"CueTrackPositions"`
	} `ebml:"CuePoint"`
}

type taskCluster struct {
	Timecode    uint64       `ebml:"Timecode"`
	SimpleBlock []ebml.Block `ebml:"SimpleBlock"`
}

func TestTaskRegression(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		t.Run("SegmentRelativeTailIndex", func(t *testing.T) {
			c.Check(true, "task group is running")
			buf := newTaskLocalBuffer()
			ws, err := NewSimpleBlockWriter(
				buf,
				[]TrackDescription{{TrackNumber: 1, TrackEntry: TrackEntry{TrackNumber: 1, TrackUID: 1, TrackType: 1, CodecID: "V_VP8"}}},
				WithTailCues(),
			)
			c.Check(err == nil, "writer creation failed: %v", err)
			if err != nil {
				return
			}

			// The first frame opens cluster 0. The second frame crosses the
			// max cluster duration and opens cluster 1 with a non-keyframe;
			// the cue for cluster 1 must skip ahead to the keyframe inside it.
			frames := []struct {
				keyframe bool
				tc       int64
			}{
				{true, 0},
				{false, 0x7FFF},
				{false, 0x8000},
				{true, 0x8100},
			}
			for i, f := range frames {
				if _, err := ws[0].Write(f.keyframe, f.tc, []byte{byte(i + 1)}); err != nil {
					c.Check(false, "write %d failed: %v", i, err)
				}
			}
			closeErr := ws[0].Close()
			c.Check(closeErr == nil, "close failed: %v", closeErr)
			<-buf.closed

			data := buf.Bytes()
			var out taskTailIndex
			if err := ebml.Unmarshal(bytes.NewReader(data), &out); err != nil {
				c.Check(false, "unmarshal failed: %v", err)
				return
			}
			c.Check(out.Segment.Cues != nil, "Cues element missing")
			if out.Segment.Cues == nil {
				return
			}

			segmentStart := bytes.Index(data, ebml.ElementSegment.Bytes())
			c.Check(segmentStart >= 0, "Segment not found")
			_, segVIntLen, ok := readVINTBytes(data[segmentStart+4:])
			c.Check(ok, "segment size vint")
			contents := segmentStart + 4 + segVIntLen

			clusterID := ebml.ElementCluster.Bytes()
			c.Check(len(out.Segment.Cues.CuePoint) == 2, "expected 2 cue points, got %d", len(out.Segment.Cues.CuePoint))
			c.Check(len(out.Segment.Cluster) == 3, "expected 3 clusters, got %d", len(out.Segment.Cluster))

			var cue0Time, cue1Time uint64
			for i, cp := range out.Segment.Cues.CuePoint {
				if len(cp.CueTrackPositions) != 1 {
					c.Check(false, "cue %d has %d positions", i, len(cp.CueTrackPositions))
					continue
				}
				p := cp.CueTrackPositions[0]
				clusterAbs := contents + int(p.CueClusterPosition)
				c.Check(clusterAbs+4 <= len(data) && bytes.Equal(data[clusterAbs:clusterAbs+4], clusterID),
					"cue %d CueClusterPosition %d does not address a Cluster", i, p.CueClusterPosition)
				if clusterAbs+4 > len(data) {
					continue
				}
				// Skip Cluster ID and its size VINT.
				_, clusterVInt, ok := readVINTBytes(data[clusterAbs+4:])
				c.Check(ok, "cluster %d size vint", i)
				blockAbs := clusterAbs + 4 + clusterVInt + int(p.CueRelativePosition)
				c.Check(blockAbs < len(data) && data[blockAbs] == 0xA3,
					"cue %d CueRelativePosition %d does not address a SimpleBlock", i, p.CueRelativePosition)
				if blockAbs >= len(data) {
					continue
				}
				// Decode the SimpleBlock element with the real EBML parser.
				var elem struct {
					Block ebml.Block `ebml:"SimpleBlock"`
				}
				err = ebml.Unmarshal(bytes.NewReader(data[blockAbs:]), &elem)
				c.Check(err == nil, "cue %d block decode: %v", i, err)
				if err != nil {
					continue
				}
				c.Check(elem.Block.Keyframe, "cue %d does not point at a keyframe", i)
				c.Check(p.CueTrack == 1, "cue %d track %d", i, p.CueTrack)
				if i == 0 {
					cue0Time = cp.CueTime
				}
				if i == 1 {
					cue1Time = cp.CueTime
				}
			}

			// Cluster 1 starts with a non-keyframe block; its cue must skip
			// to the keyframe inside it (frame 4).
			c.Check(cue0Time == 0 && cue1Time == 0x7FFF, "cue times %d, %d", cue0Time, cue1Time)
			if len(out.Segment.Cues.CuePoint) == 2 {
				cp := out.Segment.Cues.CuePoint[1]
				p := cp.CueTrackPositions[0]
				clusterAbs := contents + int(p.CueClusterPosition)
				_, clusterVInt, _ := readVINTBytes(data[clusterAbs+4:])
				blockAbs := clusterAbs + 4 + clusterVInt + int(p.CueRelativePosition)
				var elem struct {
					Block ebml.Block `ebml:"SimpleBlock"`
				}
				err := ebml.Unmarshal(bytes.NewReader(data[blockAbs:]), &elem)
				c.Check(err == nil, "cue 1 block decode: %v", err)
				c.Check(err == nil && bytes.Equal(elem.Block.Data[0], []byte{4}),
					"cue 1 should point at the keyframe block (frame 4), got %v", elem.Block.Data)
			}
		})

		t.Run("WithEBMLHeader", func(t *testing.T) {
			// A real WebM stream carries an EBML header, so the Segment does not
			// start at offset zero. Positions must still resolve correctly.
			buf := newTaskLocalBuffer()
			ws, err := NewSimpleBlockWriter(
				buf,
				[]TrackDescription{{TrackNumber: 1, TrackEntry: TrackEntry{
					TrackNumber: 1, TrackUID: 1, TrackType: 1, CodecID: "V_VP8",
				}}},
				WithEBMLHeader(&struct {
					EBMLVersion        uint64 `ebml:"EBMLVersion"`
					EBMLReadVersion    uint64 `ebml:"EBMLReadVersion"`
					EBMLMaxIDLength    uint64 `ebml:"EBMLMaxIDLength"`
					EBMLMaxSizeLength  uint64 `ebml:"EBMLMaxSizeLength"`
					DocType            string `ebml:"EBMLDocType"`
					DocTypeVersion     uint64 `ebml:"EBMLDocTypeVersion"`
					DocTypeReadVersion uint64 `ebml:"EBMLDocTypeReadVersion"`
				}{1, 1, 4, 8, "webm", 4, 2}),
				WithSegmentInfo(&struct {
					TimecodeScale uint64 `ebml:"TimecodeScale"`
				}{TimecodeScale: 1000000}),
				WithTailCues(),
			)
			c.Check(err == nil, "writer creation failed: %v", err)
			if err != nil {
				return
			}
			for i := 0; i < 3; i++ {
				if _, err := ws[0].Write(true, int64(i)*0x8000, []byte{0x01}); err != nil {
					c.Check(false, "write: %v", err)
				}
			}
			c.Check(ws[0].Close() == nil, "close failed")
			<-buf.closed
			data := buf.Bytes()

			var out taskTailIndex
			if err := ebml.Unmarshal(bytes.NewReader(data), &out); err != nil {
				c.Check(false, "unmarshal failed: %v", err)
				return
			}
			c.Check(out.Segment.Cues != nil, "Cues element missing")
			if out.Segment.Cues == nil {
				return
			}

			segmentStart := bytes.Index(data, ebml.ElementSegment.Bytes())
			c.Check(segmentStart > 0, "expected an EBML header before the Segment")
			_, segVIntLen, _ := readVINTBytes(data[segmentStart+4:])
			contents := segmentStart + 4 + segVIntLen
			clusterID := ebml.ElementCluster.Bytes()
			c.Check(len(out.Segment.Cues.CuePoint) == 3, "expected 3 cue points, got %d",
				len(out.Segment.Cues.CuePoint))
			for i, cp := range out.Segment.Cues.CuePoint {
				p := cp.CueTrackPositions[0]
				clusterAbs := contents + int(p.CueClusterPosition)
				c.Check(clusterAbs+4 <= len(data) && bytes.Equal(data[clusterAbs:clusterAbs+4], clusterID),
					"cue %d does not address a Cluster", i)
				if clusterAbs+4 > len(data) {
					continue
				}
				_, clusterVInt, _ := readVINTBytes(data[clusterAbs+4:])
				blockAbs := clusterAbs + 4 + clusterVInt + int(p.CueRelativePosition)
				c.Check(blockAbs < len(data) && data[blockAbs] == 0xA3,
					"cue %d does not address a SimpleBlock", i)
			}
		})

		t.Run("CuesAppendedAfterClusters", func(t *testing.T) {
			buf := newTaskLocalBuffer()
			ws, err := NewSimpleBlockWriter(buf,
				[]TrackDescription{{TrackNumber: 1}},
				WithTailCues(),
			)
			c.Check(err == nil, "writer creation failed: %v", err)
			if err != nil {
				return
			}
			for i := 0; i < 3; i++ {
				if _, err := ws[0].Write(true, int64(i)*0x8000, []byte{0x01}); err != nil {
					c.Check(false, "write: %v", err)
				}
			}
			c.Check(ws[0].Close() == nil, "close failed")
			<-buf.closed
			data := buf.Bytes()

			cuesID := ebml.ElementCues.Bytes()
			cuesPos := bytes.LastIndex(data, cuesID)
			c.Check(cuesPos > 0, "Cues element not found")
			// All Cluster IDs must precede the tail Cues element.
			clusterID := ebml.ElementCluster.Bytes()
			if cuesPos > 0 {
				lastCluster := bytes.LastIndex(data[:cuesPos], clusterID)
				c.Check(lastCluster < cuesPos, "Cues is not after the last Cluster")
			}
		})

		t.Run("NoIndexableBlock", func(t *testing.T) {
			buf := newTaskLocalBuffer()
			ws, err := NewSimpleBlockWriter(buf,
				[]TrackDescription{{TrackNumber: 1}},
				WithTailCues(),
			)
			c.Check(err == nil, "writer creation failed: %v", err)
			if err != nil {
				return
			}
			// No frames at all: must finalize cleanly without Cues.
			c.Check(ws[0].Close() == nil, "close failed")
			<-buf.closed
			c.Check(!bytes.Contains(buf.Bytes(), ebml.ElementCues.Bytes()), "unexpected Cues for empty stream")
			if err := ebml.Unmarshal(bytes.NewReader(buf.Bytes()), &taskTailIndex{}); err != nil {
				c.Check(false, "empty stream output invalid: %v", err)
			}

			// Only non-keyframes: still no index, and no error.
			buf2 := newTaskLocalBuffer()
			ws2, err := NewSimpleBlockWriter(buf2,
				[]TrackDescription{{TrackNumber: 1}},
				WithTailCues(),
			)
			c.Check(err == nil, "writer creation failed: %v", err)
			if err != nil {
				return
			}
			for i := 0; i < 3; i++ {
				if _, err := ws2[0].Write(false, int64(i)*10, []byte{0x01}); err != nil {
					c.Check(false, "write: %v", err)
				}
			}
			c.Check(ws2[0].Close() == nil, "close failed")
			<-buf2.closed
			c.Check(!bytes.Contains(buf2.Bytes(), ebml.ElementCues.Bytes()), "unexpected Cues without keyframes")
		})

		t.Run("HeaderReservedAndTailConflict", func(t *testing.T) {
			buf := newTaskLocalBuffer()
			_, err := NewSimpleBlockWriter(buf,
				[]TrackDescription{{TrackNumber: 1}},
				WithSeekHead(true),
				WithCues(4096),
				WithTailCues(),
			)
			c.Check(errors.Is(err, ErrTailCuesConflictsWithCues),
				"expected ErrTailCuesConflictsWithCues, got %v", err)

			// Either order must be rejected.
			buf2 := newTaskLocalBuffer()
			_, err = NewSimpleBlockWriter(buf2,
				[]TrackDescription{{TrackNumber: 1}},
				WithTailCues(),
				WithCues(4096),
			)
			c.Check(errors.Is(err, ErrTailCuesConflictsWithCues),
				"expected ErrTailCuesConflictsWithCues in reverse order, got %v", err)
		})

		t.Run("CloseWaitsForFinalizationAndPropagatesError", func(t *testing.T) {
			sentinel := errors.New("local close failure")
			sink := &taskFailingSink{taskLocalBuffer: *newTaskLocalBuffer(), err: sentinel}
			var mu sync.Mutex
			var fatalities []error
			ws, err := NewSimpleBlockWriter(sink,
				[]TrackDescription{{TrackNumber: 1}},
				WithTailCues(),
				WithOnFatalHandler(func(e error) {
					mu.Lock()
					fatalities = append(fatalities, e)
					mu.Unlock()
				}),
			)
			c.Check(err == nil, "writer creation failed: %v", err)
			if err != nil {
				return
			}
			_, _ = ws[0].Write(true, 0, []byte{1, 2, 3})

			// The last Close must have finished Cues and the underlying Close
			// before returning, and report the close error.
			c.Check(errors.Is(ws[0].Close(), sentinel), "close should report the underlying error")

			// Repeat close returns the saved result without another notification.
			c.Check(errors.Is(ws[0].Close(), sentinel), "repeat close should return saved error")
			mu.Lock()
			count := len(fatalities)
			fatalityOK := count == 1 && errors.Is(fatalities[0], sentinel)
			mu.Unlock()
			c.Check(fatalityOK, "expected exactly one fatal notification, got %d", count)

			// Media plus Cues must have been appended before Close returned,
			// exactly once (no duplicate append on repeat close).
			data := sink.Bytes()
			c.Check(bytes.Contains(data, []byte{1, 2, 3}), "media not written before Close returned")
			c.Check(bytes.Count(data, ebml.ElementCues.Bytes()) == 1, "Cues must be appended exactly once")
		})

		t.Run("EarlierTracksReturnPromptly", func(t *testing.T) {
			buf := newTaskLocalBuffer()
			ws, err := NewSimpleBlockWriter(buf,
				[]TrackDescription{
					{TrackNumber: 1},
					{TrackNumber: 2},
				},
				WithTailCues(),
			)
			c.Check(err == nil, "writer creation failed: %v", err)
			if err != nil {
				return
			}
			_, _ = ws[0].Write(true, 0, []byte{0x01})
			_, _ = ws[1].Write(true, 0, []byte{0x02})

			// Closing the first track must not block on the still-open second.
			done := make(chan error, 1)
			go func() { done <- ws[0].Close() }()
			select {
			case <-done:
			case <-time.After(2 * time.Second):
				c.Check(false, "first Close blocked")
				return
			}
			c.Check(!isClosed(buf.closed), "sink closed before the last track closed")

			// The remaining track keeps accepting writes.
			if _, err := ws[1].Write(false, 10, []byte{0x03}); err != nil {
				c.Check(false, "write after other track close: %v", err)
			}

			c.Check(ws[1].Close() == nil, "last close failed")
			select {
			case <-buf.closed:
			case <-time.After(2 * time.Second):
				c.Check(false, "sink was not closed by the last track")
			}
			var out taskTailIndex
			if err := ebml.Unmarshal(bytes.NewReader(buf.Bytes()), &out); err != nil {
				c.Check(false, "unmarshal failed: %v", err)
			}
			c.Check(out.Segment.Cues != nil && len(out.Segment.Cues.CuePoint) >= 1, "tail index missing")
		})
	})
}

func isClosed(ch <-chan struct{}) bool {
	select {
	case <-ch:
		return true
	default:
		return false
	}
}

// readVINTBytes decodes an EBML variable-length integer at the start of b,
// returning its value and byte length.
func readVINTBytes(b []byte) (value uint64, length int, ok bool) {
	if len(b) == 0 {
		return 0, 0, false
	}
	mask := byte(0x80)
	length = 1
	for length <= 8 && b[0]&mask == 0 {
		mask >>= 1
		length++
	}
	if length > 8 || len(b) < length {
		return 0, 0, false
	}
	value = uint64(b[0] &^ mask)
	for i := 1; i < length; i++ {
		value = value<<8 | uint64(b[i])
	}
	return value, length, true
}
