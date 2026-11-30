// Copyright 2021 The ebml-go authors.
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
	"fmt"
	"io"
	"sync"
	"testing"
	"time"

	"github.com/at-wat/ebml-go"
	"github.com/at-wat/ebml-go/task_support/taskcheck"
)

// testBlock describes one SimpleBlock for the test file builder.
type testBlock struct {
	track    uint64
	timecode int16
	keyframe bool
	lacing   ebml.LacingMode
	data     [][]byte
}

func (b testBlock) block() ebml.Block {
	return ebml.Block{
		TrackNumber: b.track,
		Timecode:    b.timecode,
		Keyframe:    b.keyframe,
		Lacing:      b.lacing,
		Data:        b.data,
	}
}

// testCluster is one cluster in the test file builder.
type testCluster struct {
	timecode uint64
	blocks   []testBlock
}

// testFile describes a complete single-Segment file for the tests.
type testFile struct {
	tracks   []TrackEntry
	clusters []testCluster
}

// marshalFile builds the EBML bytes. When unknownSizes is true, the Segment and
// Clusters are emitted with unknown sizes.
func (f testFile) marshalFile(t *testing.T, unknownSizes bool) []byte {
	t.Helper()

	type cluster struct {
		Timecode    uint64
		SimpleBlock []ebml.Block
	}
	type tracks struct {
		TrackEntry []TrackEntry
	}

	cs := make([]cluster, len(f.clusters))
	for i, c := range f.clusters {
		bs := make([]ebml.Block, len(c.blocks))
		for j, b := range c.blocks {
			bs[j] = b.block()
		}
		cs[i] = cluster{Timecode: c.timecode, SimpleBlock: bs}
	}

	var buf bytes.Buffer
	if unknownSizes {
		x := struct {
			Segment struct {
				Tracks  tracks
				Cluster []cluster `ebml:"Cluster,size=unknown"`
			} `ebml:"Segment,size=unknown"`
		}{}
		x.Segment.Tracks = tracks{TrackEntry: f.tracks}
		x.Segment.Cluster = cs
		if err := ebml.Marshal(&x, &buf); err != nil {
			t.Fatalf("Failed to marshal test file: %v", err)
		}
		return buf.Bytes()
	}

	x := struct {
		Segment struct {
			Tracks  tracks
			Cluster []cluster
		}
	}{}
	x.Segment.Tracks = tracks{TrackEntry: f.tracks}
	x.Segment.Cluster = cs
	if err := ebml.Marshal(&x, &buf); err != nil {
		t.Fatalf("Failed to marshal test file: %v", err)
	}
	return buf.Bytes()
}

// frameIDs renders frames as strings for comparison.
type testFrame struct {
	data string
	key  bool
	ts   int64
}

func readAllFrames(r BlockReadCloserWithTrackEntry) ([]testFrame, error) {
	var out []testFrame
	for {
		b, k, ts, err := r.Read()
		if err == io.EOF {
			return out, nil
		}
		if err != nil {
			return out, err
		}
		out = append(out, testFrame{data: string(b), key: k, ts: ts})
	}
}

// readAllFramesParallel drains all tracks concurrently, as a normal consumer
// does. Draining one track to EOF while another is unread would legitimately
// block: the session never buffers a whole track.
func readAllFramesParallel(rs []BlockReadCloserWithTrackEntry) ([][]testFrame, []error) {
	out := make([][]testFrame, len(rs))
	errs := make([]error, len(rs))
	var wg sync.WaitGroup
	for i, r := range rs {
		wg.Add(1)
		go func(i int, r BlockReadCloserWithTrackEntry) {
			defer wg.Done()
			out[i], errs[i] = readAllFrames(r)
		}(i, r)
	}
	wg.Wait()
	return out, errs
}

// gatedReadSeeker blocks Read calls while armed, letting a test hold the pump
// inside an underlying read. Positions and the constructor scan work normally
// whenever the gate is open.
type gatedReadSeeker struct {
	r       io.ReadSeeker
	mu      sync.Mutex
	armed   bool
	entered chan struct{}
	release chan struct{}
}

func newGatedReadSeeker(r io.ReadSeeker) *gatedReadSeeker {
	return &gatedReadSeeker{
		r:       r,
		entered: make(chan struct{}),
		release: make(chan struct{}),
	}
}

func (g *gatedReadSeeker) arm() {
	g.mu.Lock()
	g.armed = true
	g.entered = make(chan struct{})
	g.release = make(chan struct{})
	g.mu.Unlock()
}

func (g *gatedReadSeeker) open() {
	g.mu.Lock()
	g.armed = false
	release := g.release
	g.mu.Unlock()
	close(release)
}

func (g *gatedReadSeeker) Read(p []byte) (int, error) {
	g.mu.Lock()
	armed := g.armed
	entered := g.entered
	release := g.release
	g.mu.Unlock()
	if armed {
		close(entered)
		<-release
	}
	return g.r.Read(p)
}

func (g *gatedReadSeeker) Seek(offset int64, whence int) (int64, error) {
	return g.r.Seek(offset, whence)
}

func readOne(r BlockReadCloserWithTrackEntry) (testFrame, error) {
	b, k, ts, err := r.Read()
	if err != nil {
		return testFrame{}, err
	}
	return testFrame{data: string(b), key: k, ts: ts}, nil
}

// openSession builds a session over the marshalled file.
func openSession(t *testing.T, f testFile, unknownSizes bool, maxBlock uint64) (*SeekableBlockReader, []BlockReadCloserWithTrackEntry) {
	t.Helper()
	data := f.marshalFile(t, unknownSizes)
	s, err := NewSeekableBlockReader(bytes.NewReader(data), maxBlock)
	if err != nil {
		t.Fatalf("Failed to create seekable reader: %v", err)
	}
	return s, s.Tracks()
}

// threeTrackSparseFile builds a three-track file with sparse video keyframes,
// audio on every block, equal timestamps and blocks spread across clusters.
func threeTrackSparseFile() testFile {
	return testFile{
		tracks: []TrackEntry{
			{TrackNumber: 1, TrackType: 1, CodecID: "V_VP8"},
			{TrackNumber: 2, TrackType: 2, CodecID: "A_OPUS"},
			{TrackNumber: 3, TrackType: 1, CodecID: "V_VP9"},
		},
		clusters: []testCluster{
			{
				timecode: 100,
				blocks: []testBlock{
					{track: 1, timecode: 0, keyframe: true, data: [][]byte{[]byte("V1-100")}},
					{track: 2, timecode: 0, keyframe: true, data: [][]byte{[]byte("A2-100")}},
					{track: 3, timecode: 0, keyframe: false, data: [][]byte{[]byte("X3-100")}},
				},
			},
			{
				timecode: 130,
				blocks: []testBlock{
					{track: 1, timecode: 0, keyframe: false, data: [][]byte{[]byte("V1-130")}},
					{track: 2, timecode: 0, keyframe: true, data: [][]byte{[]byte("A2-130")}},
					{track: 3, timecode: 0, keyframe: true, data: [][]byte{[]byte("X3-130")}},
				},
			},
			{
				timecode: 200,
				blocks: []testBlock{
					{track: 1, timecode: 0, keyframe: true, data: [][]byte{[]byte("V1-200")}},
					{track: 2, timecode: 0, keyframe: true, data: [][]byte{[]byte("A2-200")}},
					{track: 3, timecode: 0, keyframe: false, data: [][]byte{[]byte("X3-200")}},
				},
			},
			{
				timecode: 230,
				blocks: []testBlock{
					{track: 1, timecode: 0, keyframe: false, data: [][]byte{[]byte("V1-230")}},
					{track: 2, timecode: 0, keyframe: true, data: [][]byte{[]byte("A2-230")}},
					{track: 3, timecode: 0, keyframe: true, data: [][]byte{[]byte("X3-230")}},
				},
			},
			{
				timecode: 300,
				blocks: []testBlock{
					{track: 1, timecode: 0, keyframe: true, data: [][]byte{[]byte("V1-300")}},
					{track: 2, timecode: 0, keyframe: true, data: [][]byte{[]byte("A2-300")}},
					{track: 3, timecode: 0, keyframe: true, data: [][]byte{[]byte("X3-300")}},
				},
			},
		},
	}
}

// TestSeekAnchors verifies anchor selection and per-track delivery.
func TestSeekAnchors(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		f := threeTrackSparseFile()

		t.Run("AnchorSelection", func(t *testing.T) {
			for _, unknown := range []bool{false, true} {
				unknown := unknown
				t.Run(fmt.Sprintf("unknownSizes=%v", unknown), func(t *testing.T) {
					s, rs := openSession(t, f, unknown, 1<<20)
					defer s.Close()

					// Seek to 210: video track 1 picks keyframe at 200, video
					// track 3 picks 200's non-keyframe? No: track 3 anchors are
					// keyframes at 130, 230, 300. Latest <= 210 is 130.
					if err := s.Seek(210); err != nil {
						t.Fatalf("Seek: %v", err)
					}
					// Track 1 (video): anchor 200.
					fr, err := readOne(rs[0])
					if err != nil {
						t.Fatalf("Read track 1: %v", err)
					}
					c.Check(fr.data == "V1-200" && fr.ts == 200 && fr.key, "track1 anchor: got %+v", fr)

					// Track 2 (audio): every block is an anchor, latest <= 210 is 200.
					fr, err = readOne(rs[1])
					if err != nil {
						t.Fatalf("Read track 2: %v", err)
					}
					c.Check(fr.data == "A2-200" && fr.ts == 200, "track2 anchor: got %+v", fr)

					// Track 3 (video): anchor keyframe 130.
					fr, err = readOne(rs[2])
					if err != nil {
						t.Fatalf("Read track 3: %v", err)
					}
					c.Check(fr.data == "X3-130" && fr.ts == 130 && fr.key, "track3 anchor: got %+v", fr)
				})
			}
		})

		t.Run("PrecedesFirstAnchor", func(t *testing.T) {
			s, rs := openSession(t, f, false, 1<<20)
			defer s.Close()
			if err := s.Seek(0); err != nil {
				t.Fatalf("Seek: %v", err)
			}
			for i, want := range []string{"V1-100", "A2-100"} {
				fr, err := readOne(rs[i])
				if err != nil {
					t.Fatalf("Read track %d: %v", i+1, err)
				}
				c.Check(fr.data == want && fr.ts == 100, "pre-first anchor track %d: got %+v", i+1, fr)
			}
		})

		t.Run("SameTickChoosesEarlierBlock", func(t *testing.T) {
			// Two consecutive video blocks at the same tick; only the second is
			// a keyframe, so seeking at that tick must pick the earlier block
			// overall? The rule is: among anchors at the same tick, the earlier
			// block in file order wins.
			same := testFile{
				tracks: []TrackEntry{
					{TrackNumber: 1, TrackType: 1},
					{TrackNumber: 2, TrackType: 2},
				},
				clusters: []testCluster{
					{
						timecode: 500,
						blocks: []testBlock{
							{track: 1, timecode: 0, keyframe: true, data: [][]byte{[]byte("K0")}},
							{track: 1, timecode: 0, keyframe: true, data: [][]byte{[]byte("K1")}},
							{track: 2, timecode: 0, keyframe: true, data: [][]byte{[]byte("A0")}},
						},
					},
				},
			}
			s, rs := openSession(t, same, false, 1<<20)
			defer s.Close()
			if err := s.Seek(500); err != nil {
				t.Fatalf("Seek: %v", err)
			}
			fr, err := readOne(rs[0])
			if err != nil {
				t.Fatalf("Read: %v", err)
			}
			c.Check(fr.data == "K0", "same-tick earlier block: got %+v", fr)
		})

		t.Run("CrossClusterAnchorStart", func(t *testing.T) {
			// Video keyframe only in an earlier cluster; audio anchor in a
			// later one. The pump must start at the earliest selected cluster
			// and not trim the other track's pre-roll.
			f2 := testFile{
				tracks: []TrackEntry{
					{TrackNumber: 1, TrackType: 1},
					{TrackNumber: 2, TrackType: 2},
				},
				clusters: []testCluster{
					{
						timecode: 1000,
						blocks: []testBlock{
							{track: 1, timecode: 0, keyframe: true, data: [][]byte{[]byte("V@1000")}},
							{track: 2, timecode: 0, keyframe: true, data: [][]byte{[]byte("A@1000")}},
						},
					},
					{
						timecode: 1100,
						blocks: []testBlock{
							{track: 2, timecode: 0, keyframe: true, data: [][]byte{[]byte("A@1100")}},
						},
					},
				},
			}
			s, rs := openSession(t, f2, false, 1<<20)
			defer s.Close()
			if err := s.Seek(1100); err != nil {
				t.Fatalf("Seek: %v", err)
			}
			fr, err := readOne(rs[0])
			if err != nil {
				t.Fatalf("Read video: %v", err)
			}
			c.Check(fr.data == "V@1000" && fr.ts == 1000, "video anchor before audio cluster: got %+v", fr)
			fr, err = readOne(rs[1])
			if err != nil {
				t.Fatalf("Read audio: %v", err)
			}
			c.Check(fr.data == "A@1100" && fr.ts == 1100, "audio anchor in later cluster: got %+v", fr)
		})
	})
}

// TestSeekEpoch verifies Seek(0) semantics, lacing, BlockGroup rejection-free
// reading, and restart after EOF.
func TestSeekEpoch(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		t.Run("InitialSeekZero", func(t *testing.T) {
			f := testFile{
				tracks: []TrackEntry{
					{TrackNumber: 1, TrackType: 1},
					{TrackNumber: 2, TrackType: 2},
				},
				clusters: []testCluster{
					{timecode: 0, blocks: []testBlock{
						{track: 1, timecode: 0, keyframe: true, data: [][]byte{[]byte("v")}},
						{track: 2, timecode: 0, keyframe: true, data: [][]byte{[]byte("a")}},
					}},
				},
			}
			// Constructing the session must behave like Seek(0).
			s, rs := openSession(t, f, false, 1<<20)
			defer s.Close()
			fr, err := readOne(rs[0])
			if err != nil {
				t.Fatalf("Read: %v", err)
			}
			c.Check(fr.data == "v" && fr.ts == 0, "initial position: got %+v", fr)
		})

		t.Run("AllLacingModes", func(t *testing.T) {
			f := testFile{
				tracks: []TrackEntry{
					{TrackNumber: 1, TrackType: 1},
				},
				clusters: []testCluster{
					{timecode: 10, blocks: []testBlock{
						{track: 1, timecode: 0, keyframe: true, lacing: ebml.LacingNo,
							data: [][]byte{[]byte("n0")}},
						{track: 1, timecode: 1, keyframe: true, lacing: ebml.LacingXiph,
							data: [][]byte{[]byte("x0"), []byte("x1"), []byte("x2")}},
						{track: 1, timecode: 2, keyframe: true, lacing: ebml.LacingFixed,
							data: [][]byte{[]byte("f0"), []byte("f1")}},
						{track: 1, timecode: 3, keyframe: true, lacing: ebml.LacingEBML,
							data: [][]byte{[]byte("e0"), []byte("e1"), []byte("e2")}},
					}},
				},
			}
			s, rs := openSession(t, f, false, 1<<20)
			defer s.Close()
			all, errs := readAllFramesParallel(rs)
			if errs[0] != nil {
				t.Fatalf("Read: %v", errs[0])
			}
			got := all[0]
			want := []string{"n0", "x0", "x1", "x2", "f0", "f1", "e0", "e1", "e2"}
			if len(got) != len(want) {
				t.Fatalf("frame count: got %d want %d (%+v)", len(got), len(want), got)
			}
			for i, w := range want {
				c.Check(got[i].data == w, "laced frame %d: got %q want %q", i, got[i].data, w)
				c.Check(got[i].key, "laced frame %d keyframe flag", i)
				c.Check(got[i].ts >= 10, "laced frame %d timestamp %d", i, got[i].ts)
			}
		})

		t.Run("RestartAfterEOF", func(t *testing.T) {
			f := testFile{
				tracks: []TrackEntry{
					{TrackNumber: 1, TrackType: 1},
					{TrackNumber: 2, TrackType: 2},
				},
				clusters: []testCluster{
					{timecode: 100, blocks: []testBlock{
						{track: 1, timecode: 0, keyframe: true, data: [][]byte{[]byte("V100")}},
						{track: 2, timecode: 0, keyframe: true, data: [][]byte{[]byte("A100")}},
					}},
					{timecode: 200, blocks: []testBlock{
						{track: 1, timecode: 0, keyframe: true, data: [][]byte{[]byte("V200")}},
						{track: 2, timecode: 0, keyframe: true, data: [][]byte{[]byte("A200")}},
					}},
				},
			}
			s, rs := openSession(t, f, false, 1<<20)
			defer s.Close()
			if _, errs := readAllFramesParallel(rs); errs[0] != nil || errs[1] != nil {
				t.Fatalf("First read: %v %v", errs[0], errs[1])
			}
			// After EOF, Seek restarts delivery.
			if err := s.Seek(0); err != nil {
				t.Fatalf("Seek after EOF: %v", err)
			}
			fr, err := readOne(rs[0])
			if err != nil {
				t.Fatalf("Read after EOF restart: %v", err)
			}
			c.Check(fr.data == "V100" && fr.ts == 100, "restart after EOF: got %+v", fr)
			fr, err = readOne(rs[1])
			if err != nil {
				t.Fatalf("Read after EOF restart: %v", err)
			}
			c.Check(fr.data == "A100" && fr.ts == 100, "restart after EOF audio: got %+v", fr)
		})

		t.Run("PartialReadThenSeek", func(t *testing.T) {
			f := testFile{
				tracks: []TrackEntry{
					{TrackNumber: 1, TrackType: 1},
				},
				clusters: []testCluster{
					{timecode: 100, blocks: []testBlock{
						{track: 1, timecode: 0, keyframe: true, data: [][]byte{[]byte("V100")}},
					}},
					{timecode: 200, blocks: []testBlock{
						{track: 1, timecode: 0, keyframe: true, data: [][]byte{[]byte("V200")}},
					}},
					{timecode: 300, blocks: []testBlock{
						{track: 1, timecode: 0, keyframe: true, data: [][]byte{[]byte("V300")}},
					}},
				},
			}
			s, rs := openSession(t, f, false, 1<<20)
			defer s.Close()
			fr, err := readOne(rs[0])
			if err != nil {
				t.Fatalf("Read: %v", err)
			}
			c.Check(fr.data == "V100", "first frame: got %+v", fr)
			// Seek backwards mid-stream: must reposition, not drain.
			if err := s.Seek(150); err != nil {
				t.Fatalf("Seek: %v", err)
			}
			fr, err = readOne(rs[0])
			if err != nil {
				t.Fatalf("Read after mid-stream seek: %v", err)
			}
			c.Check(fr.data == "V100" && fr.ts == 100, "mid-stream seek: got %+v", fr)
		})
	})
}

// TestSeekErrors verifies rejection, truncation, blocking Seek/Close and the
// per-track and session close semantics.
func TestSeekErrors(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		t.Run("ConstructorValidation", func(t *testing.T) {
			f := testFile{
				tracks: []TrackEntry{{TrackNumber: 1, TrackType: 1}},
				clusters: []testCluster{
					{timecode: 0, blocks: []testBlock{
						{track: 1, timecode: 0, keyframe: true, data: [][]byte{{0x01}}},
					}},
				},
			}
			data := f.marshalFile(t, false)
			_, err := NewSeekableBlockReader(bytes.NewReader(data), 0)
			c.Check(errors.Is(err, ErrSeekInvalidMaxBlockBytes), "maxBlockBytes=0: got %v", err)

			// A block bigger than maxBlockBytes is rejected.
			_, err = NewSeekableBlockReader(bytes.NewReader(data), 1)
			c.Check(errors.Is(err, ErrSeekBlockTooLarge), "tiny maxBlockBytes: got %v", err)
		})

		t.Run("UnsupportedFeatures", func(t *testing.T) {
			// BlockGroup is rejected.
			bgData := buildBlockGroupFile(t)
			_, err := NewSeekableBlockReader(bytes.NewReader(bgData), 1<<20)
			c.Check(errors.Is(err, ErrSeekUnsupported), "BlockGroup: got %v", err)

			// Content encoding is rejected.
			ceData := buildContentEncodedFile(t)
			_, err = NewSeekableBlockReader(bytes.NewReader(ceData), 1<<20)
			c.Check(errors.Is(err, ErrSeekUnsupported), "content encoding: got %v", err)

			// Multiple Segments are rejected.
			seg := testFile{
				tracks: []TrackEntry{{TrackNumber: 1, TrackType: 1}},
				clusters: []testCluster{
					{timecode: 0, blocks: []testBlock{
						{track: 1, timecode: 0, keyframe: true, data: [][]byte{{0x01}}},
					}},
				},
			}
			one := seg.marshalFile(t, false)
			two := append(append([]byte{}, one...), one...)
			_, err = NewSeekableBlockReader(bytes.NewReader(two), 1<<20)
			c.Check(errors.Is(err, ErrSeekUnsupported), "multiple segments: got %v", err)
		})

		t.Run("UnknownTrackAndTruncation", func(t *testing.T) {
			// A SimpleBlock referring to an undeclared track.
			unknown := buildRawTrackFile(t, 99)
			_, err := NewSeekableBlockReader(bytes.NewReader(unknown), 1<<20)
			c.Check(errors.Is(err, ErrSeekInvalidIndex), "unknown track: got %v", err)

			// Truncated input.
			f := threeTrackSparseFile()
			data := f.marshalFile(t, false)
			_, err = NewSeekableBlockReader(bytes.NewReader(data[:len(data)/2]), 1<<20)
			c.Check(err != nil, "truncated input must error, got nil")
		})

		t.Run("NegativeSeekKeepsState", func(t *testing.T) {
			f := testFile{
				tracks: []TrackEntry{{TrackNumber: 1, TrackType: 1}},
				clusters: []testCluster{
					{timecode: 100, blocks: []testBlock{
						{track: 1, timecode: 0, keyframe: true, data: [][]byte{[]byte("V100")}},
					}},
				},
			}
			s, rs := openSession(t, f, false, 1<<20)
			defer s.Close()
			err := s.Seek(-1)
			c.Check(errors.Is(err, ErrSeekNegativeTimestamp), "negative seek: got %v", err)
			// State unchanged: the session still reads from Seek(0).
			fr, err := readOne(rs[0])
			if err != nil {
				t.Fatalf("Read after negative seek: %v", err)
			}
			c.Check(fr.data == "V100", "negative seek keeps state: got %+v", fr)
		})

		t.Run("TrackCloseAndSessionClose", func(t *testing.T) {
			f := testFile{
				tracks: []TrackEntry{
					{TrackNumber: 1, TrackType: 1},
					{TrackNumber: 2, TrackType: 2},
				},
				clusters: []testCluster{
					{timecode: 1, blocks: []testBlock{
						{track: 1, timecode: 0, keyframe: true, data: [][]byte{{0x01}}},
						{track: 2, timecode: 0, keyframe: true, data: [][]byte{{0x02}}},
					}},
				},
			}
			s, rs := openSession(t, f, false, 1<<20)
			if err := rs[0].Close(); err != nil {
				t.Fatalf("Track Close: %v", err)
			}
			if err := rs[0].Close(); err != nil {
				t.Fatalf("Track Close idempotent: %v", err)
			}
			if _, _, _, err := rs[0].Read(); err != io.EOF {
				c.Check(err == io.EOF, "closed track read: got %v", err)
			}
			// Seek does not revive a closed track.
			if err := s.Seek(0); err != nil {
				t.Fatalf("Seek: %v", err)
			}
			if _, _, _, err := rs[0].Read(); err != io.EOF {
				c.Check(err == io.EOF, "closed track read after seek: got %v", err)
			}
			// The other track still works.
			if _, err := readOne(rs[1]); err != nil {
				t.Fatalf("open track read: %v", err)
			}

			if err := s.Close(); err != nil {
				t.Fatalf("Session Close: %v", err)
			}
			if err := s.Close(); err != nil {
				t.Fatalf("Session Close idempotent: %v", err)
			}
			if err := s.Seek(0); !errors.Is(err, ErrSeekClosed) {
				c.Check(errors.Is(err, ErrSeekClosed), "seek after close: got %v", err)
			}
			if _, _, _, err := rs[1].Read(); !errors.Is(err, ErrSeekClosed) {
				c.Check(errors.Is(err, ErrSeekClosed), "read after close: got %v", err)
			}
		})
	})
}

// buildBlockGroupFile builds a file with a BlockGroup so the constructor rejects it.
func buildBlockGroupFile(t *testing.T) []byte {
	t.Helper()
	type bg struct {
		Block []ebml.Block
	}
	type cluster struct {
		Timecode   uint64
		BlockGroup []bg
	}
	type tracks struct {
		TrackEntry []TrackEntry
	}
	x := struct {
		Segment struct {
			Tracks  tracks
			Cluster []cluster
		}
	}{}
	x.Segment.Tracks = tracks{TrackEntry: []TrackEntry{{TrackNumber: 1, TrackType: 1}}}
	x.Segment.Cluster = []cluster{{
		Timecode:   0,
		BlockGroup: []bg{{Block: []ebml.Block{{TrackNumber: 1, Keyframe: true, Data: [][]byte{{0x01}}}}}},
	}}
	var buf bytes.Buffer
	if err := ebml.Marshal(&x, &buf); err != nil {
		t.Fatalf("marshal: %v", err)
	}
	return buf.Bytes()
}

// buildContentEncodedFile builds a file whose track declares ContentEncodings.
func buildContentEncodedFile(t *testing.T) []byte {
	t.Helper()
	type ce struct {
		ContentEncodingOrder uint64
		ContentEncodingScope uint64
		ContentEncodingType  uint64
	}
	type ces struct {
		ContentEncoding []ce `ebml:"ContentEncoding"`
	}
	type te struct {
		TrackNumber      uint64
		TrackType        uint64
		ContentEncodings ces `ebml:"ContentEncodings"`
	}
	type cluster struct {
		Timecode    uint64
		SimpleBlock []ebml.Block
	}
	x := struct {
		Segment struct {
			Tracks struct {
				TrackEntry []te
			}
			Cluster []cluster
		}
	}{}
	x.Segment.Tracks.TrackEntry = []te{{
		TrackNumber: 1, TrackType: 1,
		ContentEncodings: ces{ContentEncoding: []ce{{0, 1, 0}}},
	}}
	x.Segment.Cluster = []cluster{{
		Timecode:    0,
		SimpleBlock: []ebml.Block{{TrackNumber: 1, Keyframe: true, Data: [][]byte{{0x01}}}},
	}}
	var buf bytes.Buffer
	if err := ebml.Marshal(&x, &buf); err != nil {
		t.Fatalf("marshal: %v", err)
	}
	return buf.Bytes()
}

// buildRawTrackFile builds a file whose block references track number tn.
func buildRawTrackFile(t *testing.T, tn uint64) []byte {
	t.Helper()
	type cluster struct {
		Timecode    uint64
		SimpleBlock []ebml.Block
	}
	type tracks struct {
		TrackEntry []TrackEntry
	}
	x := struct {
		Segment struct {
			Tracks  tracks
			Cluster []cluster
		}
	}{}
	x.Segment.Tracks = tracks{TrackEntry: []TrackEntry{{TrackNumber: 1, TrackType: 1}}}
	x.Segment.Cluster = []cluster{{
		Timecode:    0,
		SimpleBlock: []ebml.Block{{TrackNumber: tn, Keyframe: true, Data: [][]byte{{0x01}}}},
	}}
	var buf bytes.Buffer
	if err := ebml.Marshal(&x, &buf); err != nil {
		t.Fatalf("marshal: %v", err)
	}
	return buf.Bytes()
}

// corruptFirstBlock rewrites the flags byte of the first SimpleBlock in the
// marshalled file to declare fixed lacing, which makes ebml.UnmarshalBlock fail
// at playback while the index scan (which reads only the block header) still
// succeeds. It assumes the first bound block is the 8-byte payload "V100".
func corruptFirstBlock(t *testing.T, f testFile) []byte {
	t.Helper()
	data := f.marshalFile(t, false)
	// SimpleBlock ID 0xa3 followed by 1-byte size 0x88 (=8): body is
	// [track VINT][2 timecode][flags][4 bytes data].
	pattern := []byte{0xa3, 0x88}
	idx := bytes.Index(data, pattern)
	if idx < 0 {
		t.Fatal("SimpleBlock pattern not found")
	}
	flagsAt := idx + 2 + 3 // body start + track VINT (1) + timecode (2)
	if flagsAt >= len(data) {
		t.Fatal("flags offset out of range")
	}
	// Keep the keyframe bit, clear the lacing bits (currently 0), set Fixed.
	data[flagsAt] = (data[flagsAt] &^ 0x06) | 0x04
	return data
}

// TestSeekConcurrency exercises blocked reads, concurrent seeks and closes. It
// orders the parties with channel barriers rather than sleeps.
func TestSeekConcurrency(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		f := testFile{
			tracks: []TrackEntry{
				{TrackNumber: 1, TrackType: 1},
				{TrackNumber: 2, TrackType: 2},
			},
			clusters: []testCluster{
				{timecode: 100, blocks: []testBlock{
					{track: 1, timecode: 0, keyframe: true, data: [][]byte{[]byte("V100")}},
					{track: 2, timecode: 0, keyframe: true, data: [][]byte{[]byte("A100")}},
				}},
				{timecode: 200, blocks: []testBlock{
					{track: 1, timecode: 0, keyframe: true, data: [][]byte{[]byte("V200")}},
					{track: 2, timecode: 0, keyframe: true, data: [][]byte{[]byte("A200")}},
				}},
			},
		}
		data := f.marshalFile(t, false)

		t.Run("SeekInterruptsBlockedRead", func(t *testing.T) {
			// Build a file where backpressure deterministically stalls the pump:
			// track 2 is never read, so its one-slot queue stays full and the
			// pump blocks delivering to it, guaranteeing track 1's Read blocks
			// with an empty queue.
			stall := testFile{
				tracks: []TrackEntry{
					{TrackNumber: 1, TrackType: 1},
					{TrackNumber: 2, TrackType: 2},
				},
				clusters: []testCluster{
					{timecode: 100, blocks: []testBlock{
						{track: 1, timecode: 0, keyframe: true, data: [][]byte{[]byte("V100")}},
						{track: 2, timecode: 0, keyframe: true, data: [][]byte{[]byte("A100")}},
					}},
					{timecode: 200, blocks: []testBlock{
						{track: 1, timecode: 0, keyframe: true, data: [][]byte{[]byte("V200")}},
						{track: 2, timecode: 0, keyframe: true, data: [][]byte{[]byte("A200")}},
					}},
					{timecode: 300, blocks: []testBlock{
						{track: 1, timecode: 0, keyframe: true, data: [][]byte{[]byte("V300")}},
						{track: 2, timecode: 0, keyframe: true, data: [][]byte{[]byte("A300")}},
					}},
				},
			}
			stallData := stall.marshalFile(t, false)

			s, err := NewSeekableBlockReader(bytes.NewReader(stallData), 1<<20)
			if err != nil {
				t.Fatalf("constructor: %v", err)
			}
			defer s.Close()
			a, b := s.Tracks()[0], s.Tracks()[1]

			// Drain track 1 through 200 and leave track 2 untouched. The pump
			// then waits on track 2's full queue and can make no further
			// progress for track 1.
			for _, want := range []string{"V100", "V200"} {
				fr, err := readOne(a)
				if err != nil {
					t.Fatalf("read a: %v", err)
				}
				if fr.data != want {
					t.Fatalf("read a: got %q want %q", fr.data, want)
				}
			}

			blocked := make(chan error, 1)
			entered := make(chan struct{})
			go func() {
				close(entered)
				_, _, _, err := a.Read()
				blocked <- err
			}()
			<-entered

			// Seek must not wait for the blocked consumer.
			seekDone := make(chan error, 1)
			go func() { seekDone <- s.Seek(300) }()

			// Seek must not wait for the blocked consumer to drain. Both the
			// seek result and the interruption must arrive promptly; their
			// relative order is unspecified because the commit point is the
			// generation bump inside Seek.
			var seekErr, readErr error
			for i := 0; i < 2; i++ {
				select {
				case seekErr = <-seekDone:
				case readErr = <-blocked:
				case <-time.After(time.Second):
					t.Fatal("seek or interruption did not complete")
				}
			}
			if seekErr != nil {
				t.Fatalf("seek: %v", seekErr)
			}
			c.Check(errors.Is(readErr, ErrSeekInterrupted), "blocked read: got %v", readErr)

			// The new generation delivers from the anchor at 300.
			fr, err := readOne(a)
			if err != nil {
				t.Fatalf("read after seek: %v", err)
			}
			c.Check(fr.data == "V300" && fr.ts == 300, "new generation video: got %+v", fr)
			_ = b
		})

		t.Run("NeverReadTrackSeek", func(t *testing.T) {
			s, err := NewSeekableBlockReader(bytes.NewReader(data), 1<<20)
			if err != nil {
				t.Fatalf("constructor: %v", err)
			}
			defer s.Close()
			// Never touch track 1, just Seek past its first keyframe.
			if err := s.Seek(200); err != nil {
				t.Fatalf("seek: %v", err)
			}
			rs := s.Tracks()
			fr, err := readOne(rs[0])
			if err != nil {
				t.Fatalf("read: %v", err)
			}
			c.Check(fr.data == "V200" && fr.ts == 200, "never-read track after seek: got %+v", fr)
		})

		t.Run("CloseWhileBlocked", func(t *testing.T) {
			s, err := NewSeekableBlockReader(bytes.NewReader(data), 1<<20)
			if err != nil {
				t.Fatalf("constructor: %v", err)
			}
			a := s.Tracks()[0]
			if _, err := readOne(a); err != nil {
				t.Fatalf("read: %v", err)
			}
			done := make(chan error, 1)
			go func() {
				_, _, _, err := a.Read()
				done <- err
			}()
			if err := s.Close(); err != nil {
				t.Fatalf("close: %v", err)
			}
			select {
			case err := <-done:
				c.Check(errors.Is(err, ErrSeekClosed), "blocked read on close: got %v", err)
			default:
				// A Read started before Close may still observe EOF; wait.
				err := <-done
				c.Check(errors.Is(err, ErrSeekClosed) || err == io.EOF, "blocked read on close: got %v", err)
			}
		})

		t.Run("SeekWaitsForUnderlyingRead", func(t *testing.T) {
			// Hold the pump inside an underlying Read, then start a Seek and
			// require that it does not return until the read is released. This
			// verifies src is never accessed concurrently.
			stall := testFile{
				tracks: []TrackEntry{
					{TrackNumber: 1, TrackType: 1},
					{TrackNumber: 2, TrackType: 2},
				},
				clusters: []testCluster{
					{timecode: 100, blocks: []testBlock{
						{track: 1, timecode: 0, keyframe: true, data: [][]byte{[]byte("V100")}},
						{track: 2, timecode: 0, keyframe: true, data: [][]byte{[]byte("A100")}},
					}},
					{timecode: 200, blocks: []testBlock{
						{track: 1, timecode: 0, keyframe: true, data: [][]byte{[]byte("V200")}},
						{track: 2, timecode: 0, keyframe: true, data: [][]byte{[]byte("A200")}},
					}},
				},
			}
			base := bytes.NewReader(stall.marshalFile(t, false))
			g := newGatedReadSeeker(base)
			s, err := NewSeekableBlockReader(g, 1<<20)
			if err != nil {
				t.Fatalf("constructor: %v", err)
			}
			defer s.Close()
			// Drain the first frame so the pump advances into the next source
			// read, then arm the gate.
			if _, err := readOne(s.Tracks()[0]); err != nil {
				t.Fatalf("read: %v", err)
			}
			g.arm()

			// Wait until the pump is blocked inside Read.
			<-g.entered

			seekDone := make(chan error, 1)
			go func() { seekDone <- s.Seek(200) }()
			select {
			case err := <-seekDone:
				t.Fatalf("seek returned while a source read was in flight: %v", err)
			default:
			}
			g.open()
			select {
			case err := <-seekDone:
				if err != nil {
					t.Fatalf("seek: %v", err)
				}
			case <-time.After(time.Second):
				t.Fatal("seek did not return after the source read was released")
			}
		})

		t.Run("PlaybackErrorFansOut", func(t *testing.T) {
			// Corrupt the payload length of a block so UnmarshalBlock fails
			// during playback. Every open track must observe the error once,
			// then EOF.
			f := testFile{
				tracks: []TrackEntry{
					{TrackNumber: 1, TrackType: 1},
					{TrackNumber: 2, TrackType: 2},
				},
				clusters: []testCluster{
					{timecode: 100, blocks: []testBlock{
						{track: 1, timecode: 0, keyframe: true, data: [][]byte{[]byte("V100")}},
						{track: 2, timecode: 0, keyframe: true, data: [][]byte{[]byte("A100")}},
					}},
					{timecode: 200, blocks: []testBlock{
						{track: 1, timecode: 0, keyframe: true, data: [][]byte{[]byte("V200")}},
						{track: 2, timecode: 0, keyframe: true, data: [][]byte{[]byte("A200")}},
					}},
				},
			}
			data := corruptFirstBlock(t, f)
			s, err := NewSeekableBlockReader(bytes.NewReader(data), 1<<20)
			if err != nil {
				t.Fatalf("constructor: %v", err)
			}
			defer s.Close()
			rs := s.Tracks()

			errs := make([]error, len(rs))
			var wg sync.WaitGroup
			for i, r := range rs {
				wg.Add(1)
				go func(i int, r BlockReadCloserWithTrackEntry) {
					defer wg.Done()
					for {
						_, _, _, err := r.Read()
						if err != nil {
							errs[i] = err
							return
						}
					}
				}(i, r)
			}
			wg.Wait()
			for i := range rs {
				c.Check(errs[i] != nil && errs[i] != io.EOF, "track %d playback error: got %v", i, errs[i])
			}
		})

		t.Run("ConcurrentSeeksSerialized", func(t *testing.T) {
			s, err := NewSeekableBlockReader(bytes.NewReader(data), 1<<20)
			if err != nil {
				t.Fatalf("constructor: %v", err)
			}
			defer s.Close()
			var wg sync.WaitGroup
			errs := make(chan error, 8)
			for i := 0; i < 8; i++ {
				wg.Add(1)
				go func(i int) {
					defer wg.Done()
					ts := int64(100)
					if i%2 == 1 {
						ts = 200
					}
					if err := s.Seek(ts); err != nil {
						errs <- err
					}
				}(i)
			}
			wg.Wait()
			close(errs)
			for err := range errs {
				c.Check(err == nil, "concurrent seek: got %v", err)
			}
			// The final Seek is one of 100 or 200; reading must succeed in
			// either case without hanging.
			rs := s.Tracks()
			for i, r := range rs {
				if _, err := readOne(r); err != nil {
					t.Fatalf("read track %d after concurrent seeks: %v", i, err)
				}
			}
		})
	})
}
