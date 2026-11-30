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
	"testing"

	"github.com/at-wat/ebml-go"
	"github.com/at-wat/ebml-go/task_support/taskcheck"
)

func TestTaskRegression(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		t.Run("TailCuesIndexesClustersAndKeyframeBlocks", func(t *testing.T) {
			buf := newUnseekableBuffer()
			ws, err := NewSimpleBlockWriter(
				buf,
				[]TrackDescription{
					{TrackNumber: 1, TrackEntry: TrackEntry{TrackNumber: 1, TrackUID: 1, TrackType: 1, CodecID: "V_VP8"}},
					{TrackNumber: 2, TrackEntry: TrackEntry{TrackNumber: 2, TrackUID: 2, TrackType: 2, CodecID: "A_OPUS"}},
				},
				WithEBMLHeader(nil),
				WithSegmentInfo(nil),
				WithTailCues(),
			)
			if err != nil {
				t.Fatalf("Failed to create BlockWriter: '%v'", err)
			}

			if _, err := ws[0].Write(true, 0, []byte{0x01}); err != nil {
				t.Fatalf("Failed to Write: '%v'", err)
			}
			if _, err := ws[1].Write(false, 5, []byte{0x0a}); err != nil {
				t.Fatalf("Failed to Write: '%v'", err)
			}
			if _, err := ws[0].Write(false, 10, []byte{0x02}); err != nil {
				t.Fatalf("Failed to Write: '%v'", err)
			}
			if _, err := ws[0].Write(true, 0x8000, []byte{0x03}); err != nil {
				t.Fatalf("Failed to Write: '%v'", err)
			}
			if _, err := ws[1].Write(true, 0x8005, []byte{0x0b}); err != nil {
				t.Fatalf("Failed to Write: '%v'", err)
			}
			if err := ws[0].Close(); err != nil {
				t.Errorf("Unexpected error on non-last Close: '%v'", err)
			}
			if err := ws[1].Close(); err != nil {
				t.Errorf("Unexpected error on last Close: '%v'", err)
			}

			data := buf.Bytes()
			var out struct {
				Segment struct {
					Cues struct {
						Points []struct {
							Time      uint64 `ebml:"CueTime"`
							Positions []struct {
								Track    uint64 `ebml:"CueTrack"`
								Cluster  uint64 `ebml:"CueClusterPosition"`
								Relative uint64 `ebml:"CueRelativePosition"`
							} `ebml:"CueTrackPositions"`
						} `ebml:"CuePoint"`
					} `ebml:"Cues"`
				} `ebml:"Segment"`
			}
			if err := ebml.Unmarshal(bytes.NewReader(data), &out); err != nil {
				t.Fatalf("Failed to Unmarshal: '%v'", err)
			}

			segmentStart := bytes.Index(data, []byte{0x18, 0x53, 0x80, 0x67})
			c.Check(segmentStart >= 0, "Segment element not found")
			if segmentStart < 0 {
				return
			}
			// Segment ID is 4 bytes, unknown size is an 8-byte VINT.
			segmentDataStart := segmentStart + 4 + 8

			c.Check(len(out.Segment.Cues.Points) == 3, "expected 3 CuePoints, got %d", len(out.Segment.Cues.Points))
			keyframes := []struct {
				track    uint64
				time     uint64
				payload  []byte
				cluster  int
				relative int
			}{
				{track: 1, time: 0, payload: []byte{0x01}, cluster: 0},
				{track: 0, time: 0x8000, payload: []byte{0x03}, cluster: 1},
				{track: 2, time: 0x8005, payload: []byte{0x0b}, cluster: 1},
			}
			// Index the generated keyframe cues by track/time.
			found := map[[2]uint64]bool{}
			for _, p := range out.Segment.Cues.Points {
				for _, pos := range p.Positions {
					cluster := segmentDataStart + int(pos.Cluster)
					c.Check(cluster+4 <= len(data) && bytes.Equal(data[cluster:cluster+4], []byte{0x1f, 0x43, 0xb6, 0x75}),
						"CueClusterPosition %d does not address a Cluster", pos.Cluster)
					// CueRelativePosition is relative to the start of the
					// Cluster contents, i.e. after the Cluster ID and size.
					clusterHeader, _ := probeVint(data, cluster+4)
					block := cluster + 4 + clusterHeader + int(pos.Relative)
					c.Check(block < len(data) && data[block] == 0xa3,
						"CueRelativePosition does not address a SimpleBlock")
					if block < len(data) && data[block] == 0xa3 {
						bn, size := probeVint(data, block+1)
						payload := block + 1 + bn
						c.Check(size >= 4 && payload+size <= len(data),
							"indexed SimpleBlock is malformed")
						if size >= 4 && payload+size <= len(data) {
							// The frame must be one of the keyframes written.
							ok := false
							for _, k := range []byte{0x01, 0x03, 0x0b} {
								if bytes.Equal(data[payload+4:payload+size], []byte{k}) {
									ok = true
								}
							}
							c.Check(ok, "index refers to different media: %x", data[payload+4:payload+size])
						}
					}
					found[[2]uint64{pos.Track, p.Time}] = true
				}
			}
			for _, k := range keyframes {
				if k.track == 0 {
					continue
				}
				c.Check(found[[2]uint64{k.track, k.time}], "missing cue for track %d at %d", k.track, k.time)
			}
			// The track 2 keyframe must be indexed even though a new Cluster
			// was not started for it: its CueRelativePosition points inside
			// the Cluster created by track 1.
			for _, p := range out.Segment.Cues.Points {
				if p.Time != 0x8005 {
					continue
				}
				c.Check(len(p.Positions) == 1 && p.Positions[0].Track == 2, "unexpected cue at 0x8005: %+v", p)
				if len(p.Positions) == 1 {
					cluster := segmentDataStart + int(p.Positions[0].Cluster)
					clusterHeader, _ := probeVint(data, cluster+4)
					block := cluster + 4 + clusterHeader + int(p.Positions[0].Relative)
					if block < len(data) && data[block] == 0xa3 {
						bn, size := probeVint(data, block+1)
						payload := block + 1 + bn
						c.Check(size >= 4 && bytes.Equal(data[payload+4:payload+size], []byte{0x0b}),
							"index refers to the wrong media")
					}
				}
			}
		})

		t.Run("NoIndexableBlockEndsNormally", func(t *testing.T) {
			buf := newUnseekableBuffer()
			ws, err := NewSimpleBlockWriter(
				buf,
				[]TrackDescription{{TrackNumber: 1}},
				WithEBMLHeader(nil),
				WithSegmentInfo(nil),
				WithTailCues(),
			)
			if err != nil {
				t.Fatalf("Failed to create BlockWriter: '%v'", err)
			}
			if err := ws[0].Close(); err != nil {
				t.Errorf("Expected no error without indexable blocks, got '%v'", err)
			}
			var out struct {
				Segment struct {
					Cues *struct {
						Points []struct{} `ebml:"CuePoint"`
					} `ebml:"Cues"`
				} `ebml:"Segment"`
			}
			if err := ebml.Unmarshal(bytes.NewReader(buf.Bytes()), &out); err != nil {
				t.Fatalf("Failed to Unmarshal: '%v'", err)
			}
			c.Check(out.Segment.Cues == nil, "Cues must not be emitted without indexable blocks")
		})

		t.Run("ConflictingCuesOptionsRejected", func(t *testing.T) {
			buf := newUnseekableBuffer()
			_, err := NewSimpleBlockWriter(
				buf,
				[]TrackDescription{{TrackNumber: 1}},
				WithEBMLHeader(nil),
				WithSegmentInfo(nil),
				WithCues(1024),
				WithSeekHead(true),
				WithTailCues(),
			)
			c.Check(errors.Is(err, ErrTailCuesWithReservedCues), "expected ErrTailCuesWithReservedCues, got '%v'", err)
		})

		t.Run("LastCloseReportsTerminationErrorOnce", func(t *testing.T) {
			sentinel := errors.New("local close failure")
			s := &taskUnseekableSink{err: sentinel}
			var fatals []error
			ws, err := NewSimpleBlockWriter(
				s,
				[]TrackDescription{{TrackNumber: 1, TrackEntry: TrackEntry{TrackNumber: 1, TrackUID: 1, TrackType: 1, CodecID: "V_VP8"}}},
				WithTailCues(),
				WithOnFatalHandler(func(e error) { fatals = append(fatals, e) }),
			)
			if err != nil {
				t.Fatalf("Failed to create BlockWriter: '%v'", err)
			}
			if _, err := ws[0].Write(true, 0, []byte{1, 2, 3}); err != nil {
				t.Fatalf("Failed to Write: '%v'", err)
			}
			err = ws[0].Close()
			c.Check(errors.Is(err, sentinel), "last Close must return the termination error, got '%v'", err)
			err = ws[0].Close()
			c.Check(errors.Is(err, sentinel), "repeated Close must return the saved error, got '%v'", err)
			c.Check(len(fatals) == 1, "expected one fatal notification, got %d", len(fatals))
		})

		t.Run("NonLastCloseReturnsBeforeRemainingTrackWrites", func(t *testing.T) {
			buf := newUnseekableBuffer()
			ws, err := NewSimpleBlockWriter(
				buf,
				[]TrackDescription{
					{TrackNumber: 1, TrackEntry: TrackEntry{TrackNumber: 1, TrackUID: 1, TrackType: 1, CodecID: "V_VP8"}},
					{TrackNumber: 2, TrackEntry: TrackEntry{TrackNumber: 2, TrackUID: 2, TrackType: 2, CodecID: "A_OPUS"}},
				},
				WithEBMLHeader(nil),
				WithSegmentInfo(nil),
				WithTailCues(),
			)
			if err != nil {
				t.Fatalf("Failed to create BlockWriter: '%v'", err)
			}
			if err := ws[0].Close(); err != nil {
				t.Errorf("Non-last Close must not block or fail: '%v'", err)
			}
			if _, err := ws[1].Write(true, 100, []byte{0x05}); err != nil {
				t.Errorf("Write after non-last Close failed: '%v'", err)
			}
			if err := ws[1].Close(); err != nil {
				t.Errorf("Last Close failed: '%v'", err)
			}
			c.Check(bytes.Contains(buf.Bytes(), []byte{0x18, 0x53, 0x80, 0x67}), "Segment missing")
		})
	})
}

// probeVint decodes an EBML variable-length integer at the given offset.
func probeVint(b []byte, at int) (int, int) {
	mask := byte(0x80)
	n := 1
	for b[at]&mask == 0 {
		mask >>= 1
		n++
	}
	value := int(b[at] &^ mask)
	for i := 1; i < n; i++ {
		value = (value << 8) | int(b[at+i])
	}
	return n, value
}

// unseekableBuffer is an append-only in-memory io.WriteCloser.
type unseekableBuffer struct {
	buf bytes.Buffer
}

func newUnseekableBuffer() *unseekableBuffer { return &unseekableBuffer{} }

func (b *unseekableBuffer) Write(p []byte) (int, error) { return b.buf.Write(p) }
func (b *unseekableBuffer) Close() error                { return nil }
func (b *unseekableBuffer) Bytes() []byte               { return b.buf.Bytes() }

// taskUnseekableSink fails Close with a fixed error.
type taskUnseekableSink struct {
	unseekableBuffer
	err error
}

func (s *taskUnseekableSink) Close() error { return s.err }
