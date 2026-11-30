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
	"fmt"
	"io"
	"sync"

	"github.com/at-wat/ebml-go"
)

// SeekableBlockReader is a re-seekable, multi-track Matroska block reading
// session backed by an io.ReadSeeker.
//
// A session scans the container layout once, at construction time, and keeps
// only an index of block metadata. Seek selects, per track, the latest anchor
// that is not later than the requested timestamp and positions that track's
// reader at the selected block. Tracks are read independently and may block
// concurrently; Seek and Close may be called while reads are blocked and will
// cancel them.
//
// The session owns the borrowed reader for its whole lifetime: the caller must
// not use it until the session is closed. Closing the session does not close
// the borrowed reader.
type SeekableBlockReader struct {
	src    io.ReadSeeker
	idx    *seekIndex
	tracks []*seekableTrackReader
	byNum  map[uint64]*seekableTrackReader

	// seekMu serializes Seek and Close with each other so that pump
	// start/stop never overlaps.
	seekMu sync.Mutex
	// mu protects the state below and all per-track delivery state. It is
	// the linearization point for generations.
	mu     sync.Mutex
	closed bool
	// gen is the current generation. A successful Seek or Close increments
	// it; reads that started in an older generation return ErrSeekInterrupted.
	gen uint64
	// pump is the goroutine currently owning src, if any.
	pump *seekPump
}

// seekableTrackReader is the per-track view returned by Tracks.
type seekableTrackReader struct {
	s      *SeekableBlockReader
	idx    *seekTrackIndex
	number uint64
	entry  TrackEntry
	// The fields below are protected by s.mu.
	pending    []seekFrame
	pendingErr error
	eof        bool
	closed     bool
	notify     chan struct{}
}

type seekFrame struct {
	b         []byte
	keyframe  bool
	timestamp int64
}

// seekPump is the lifecycle handle of the goroutine reading the source.
type seekPump struct {
	cancel     chan struct{}
	done       chan struct{}
	cancelOnce sync.Once
	doneOnce   sync.Once
}

func newSeekPump() *seekPump {
	return &seekPump{
		cancel: make(chan struct{}),
		done:   make(chan struct{}),
	}
}

// stop cancels the pump and waits until it no longer touches the source.
func (p *seekPump) stop() {
	p.cancelOnce.Do(func() { close(p.cancel) })
	<-p.done
}

func (p *seekPump) finish() {
	p.doneOnce.Do(func() { close(p.done) })
}

// seekPlan is the per-Seek delivery plan handed to the pump.
type seekPlan struct {
	gen          uint64
	startCluster int
	// starts maps a track number to the index of its selected anchor block.
	// Tracks absent from starts have no anchor.
	starts map[uint64]int
}

// NewSeekableBlockReader creates a re-seekable block reader session over a
// single-Segment Matroska stream.
//
// The input must be a single Segment with a Tracks element preceding its
// Clusters, using SimpleBlocks. BlockGroup, content-encoded tracks and
// multiple Segments are rejected. Segment and Cluster sizes may be known or
// unknown.
//
// maxBlockBytes must be positive; any block body larger than it is rejected.
//
// On success the session is positioned as if Seek(0) had been called.
func NewSeekableBlockReader(r io.ReadSeeker, maxBlockBytes uint64) (*SeekableBlockReader, error) {
	idx, err := buildSeekIndex(r, maxBlockBytes)
	if err != nil {
		return nil, err
	}
	s := &SeekableBlockReader{
		src:   r,
		idx:   idx,
		byNum: make(map[uint64]*seekableTrackReader),
	}
	for _, tn := range idx.trackOrder {
		t := idx.tracks[tn]
		tr := &seekableTrackReader{
			s:      s,
			idx:    t,
			number: tn,
			entry:  t.entry.TrackEntry,
			notify: make(chan struct{}),
		}
		s.tracks = append(s.tracks, tr)
		s.byNum[tn] = tr
	}

	// Behave as if Seek(0) had just succeeded.
	s.mu.Lock()
	s.gen = 1
	plan := s.planLocked(0)
	s.mu.Unlock()
	if plan.startCluster >= 0 {
		s.mu.Lock()
		p := newSeekPump()
		s.pump = p
		s.mu.Unlock()
		go s.runPump(p, plan)
	}
	return s, nil
}

// Tracks returns one block reader per TrackEntry in Tracks order.
func (s *SeekableBlockReader) Tracks() []BlockReadCloserWithTrackEntry {
	out := make([]BlockReadCloserWithTrackEntry, len(s.tracks))
	for i, tr := range s.tracks {
		out[i] = tr
	}
	return out
}

// Seek repositions the open track readers at the requested timestamp, given in
// raw container ticks.
//
// For each open track the latest anchor whose timestamp is not later than ts is
// selected; a request before the first anchor selects the first one, and equal
// timestamps select the earlier block in file order. Tracks without an anchor
// return EOF after this Seek.
//
// A successful Seek invalidates reads pending in the previous generation; those
// reads return ErrSeekInterrupted. Frames already returned remain valid. Reads
// started after the Seek belong to the new generation.
//
// Seek after Close returns ErrSeekClosed. A negative timestamp returns
// ErrSeekNegativeTimestamp without changing the session state.
func (s *SeekableBlockReader) Seek(timestamp int64) error {
	if timestamp < 0 {
		return ErrSeekNegativeTimestamp
	}
	s.seekMu.Lock()
	defer s.seekMu.Unlock()

	s.mu.Lock()
	if s.closed {
		s.mu.Unlock()
		return ErrSeekClosed
	}
	old := s.pump
	s.pump = nil
	// Commit the new generation. Blocked reads observe the change and return
	// ErrSeekInterrupted; a track closed by now stays EOF.
	s.gen++
	plan := s.planLocked(timestamp)
	s.mu.Unlock()

	// Stop the old pump first: it may be blocked in a source read and must
	// release src before the new pump touches it.
	if old != nil {
		old.stop()
	}

	s.mu.Lock()
	if s.closed {
		s.mu.Unlock()
		return ErrSeekClosed
	}
	var p *seekPump
	if plan.startCluster >= 0 {
		p = newSeekPump()
		s.pump = p
	}
	s.mu.Unlock()
	if p != nil {
		go s.runPump(p, plan)
	}
	return nil
}

// Close ends the session. It is idempotent, wakes all blocked readers and makes
// later reads and seeks return ErrSeekClosed. The borrowed reader is not
// closed.
func (s *SeekableBlockReader) Close() error {
	s.seekMu.Lock()
	defer s.seekMu.Unlock()

	s.mu.Lock()
	if s.closed {
		s.mu.Unlock()
		return nil
	}
	s.closed = true
	s.gen++
	for _, tr := range s.tracks {
		tr.wakeLocked()
	}
	p := s.pump
	s.pump = nil
	s.mu.Unlock()

	if p != nil {
		p.stop()
	}
	return nil
}

// planLocked computes and installs the delivery plan for ts. It must be called
// with s.mu held, after s.gen has been advanced. It resets each track's
// per-generation state and wakes blocked readers.
func (s *SeekableBlockReader) planLocked(ts int64) *seekPlan {
	p := &seekPlan{gen: s.gen, startCluster: -1, starts: make(map[uint64]int)}
	for _, tr := range s.tracks {
		tr.pending = nil
		tr.pendingErr = nil
		tr.eof = false
		if tr.closed {
			tr.eof = true
			tr.wakeLocked()
			continue
		}
		start, ok := tr.idx.selectAnchor(ts)
		if !ok {
			tr.eof = true
			tr.wakeLocked()
			continue
		}
		p.starts[tr.number] = start
		c := tr.idx.blocks[start].cluster
		if p.startCluster < 0 || c < p.startCluster {
			p.startCluster = c
		}
		tr.wakeLocked()
	}
	return p
}

// runPump reads blocks from the source in file order, starting at the earliest
// cluster holding a selected anchor, and delivers each frame to its track once
// that track has reached its own selected block.
func (s *SeekableBlockReader) runPump(p *seekPump, plan *seekPlan) {
	defer p.finish()
	defer func() {
		// A malformed payload must surface as an error on every active track,
		// not as a panic in the reading goroutine.
		if r := recover(); r != nil {
			s.failGeneration(plan.gen, fmt.Errorf("%w: %v", ErrSeekInvalidIndex, r))
		}
	}()
	for ci := plan.startCluster; ci < len(s.idx.clusters); ci++ {
		if !s.pumpAlive(p, plan.gen) {
			return
		}
		cl := s.idx.clusters[ci]
		for _, cb := range cl.blocks {
			if !s.pumpAlive(p, plan.gen) {
				return
			}
			start, ok := plan.starts[cb.track]
			if !ok || cb.index < start {
				continue
			}
			tr := s.byNum[cb.track]
			if tr == nil || tr.isClosed() {
				continue
			}
			ref := s.idx.tracks[cb.track].blocks[cb.index]
			frames, keyframe, err := s.readBlock(ref)
			if err != nil {
				s.failGeneration(plan.gen, err)
				return
			}
			for _, b := range frames {
				f := seekFrame{b: b, keyframe: keyframe, timestamp: ref.timestamp}
				if !s.deliver(p, plan.gen, tr, f) {
					return
				}
			}
		}
	}
	s.finishGeneration(plan.gen)
}

// pumpAlive reports whether the pump may continue touching src.
func (s *SeekableBlockReader) pumpAlive(p *seekPump, gen uint64) bool {
	select {
	case <-p.cancel:
		return false
	default:
	}
	s.mu.Lock()
	alive := !s.closed && s.gen == gen
	s.mu.Unlock()
	return alive
}

// readBlock reads one block body from the source and splits it into frames with
// the shared EBML block parser. It is only called from the pump.
func (s *SeekableBlockReader) readBlock(ref seekBlockRef) ([][]byte, bool, error) {
	if uint64(ref.size) > s.idx.maxBlock {
		return nil, false, ErrSeekBlockTooLarge
	}
	if _, err := s.src.Seek(ref.dataPos, io.SeekStart); err != nil {
		return nil, false, err
	}
	buf := make([]byte, ref.size)
	if _, err := io.ReadFull(s.src, buf); err != nil {
		if err == io.EOF || err == io.ErrUnexpectedEOF {
			return nil, false, ErrSeekTruncated
		}
		return nil, false, err
	}
	block, err := ebml.UnmarshalBlock(bytes.NewReader(buf), ref.size)
	if err != nil {
		return nil, false, err
	}
	if block.TrackNumber != ref.track {
		return nil, false, ErrSeekInvalidIndex
	}
	return block.Data, block.Keyframe, nil
}

// deliver enqueues one frame for tr, waiting for the consumer to make room. It
// returns false when the generation ends or the session closes.
func (s *SeekableBlockReader) deliver(p *seekPump, gen uint64, tr *seekableTrackReader, f seekFrame) bool {
	for {
		s.mu.Lock()
		if s.closed || s.gen != gen {
			s.mu.Unlock()
			return false
		}
		if tr.closed {
			s.mu.Unlock()
			return true
		}
		if len(tr.pending) == 0 {
			tr.pending = append(tr.pending, f)
			tr.wakeLocked()
			s.mu.Unlock()
			return true
		}
		notify := tr.notify
		s.mu.Unlock()
		select {
		case <-notify:
		case <-p.cancel:
			return false
		}
	}
}

// finishGeneration reports a clean end-of-stream for gen.
func (s *SeekableBlockReader) finishGeneration(gen uint64) {
	s.mu.Lock()
	defer s.mu.Unlock()
	if s.closed || s.gen != gen {
		return
	}
	for _, tr := range s.tracks {
		if tr.closed {
			continue
		}
		tr.eof = true
		tr.wakeLocked()
	}
}

// failGeneration reports err once to every open track of gen, then EOF.
func (s *SeekableBlockReader) failGeneration(gen uint64, err error) {
	s.mu.Lock()
	defer s.mu.Unlock()
	if s.closed || s.gen != gen {
		return
	}
	for _, tr := range s.tracks {
		if tr.closed {
			continue
		}
		if tr.pendingErr == nil {
			tr.pendingErr = err
		}
		tr.eof = true
		tr.wakeLocked()
	}
}

func (tr *seekableTrackReader) isClosed() bool {
	tr.s.mu.Lock()
	defer tr.s.mu.Unlock()
	return tr.closed
}

// Read returns the next frame for this track.
//
// After a successful Seek that found no anchor for this track, or once the
// stream ends, Read returns io.EOF. A Read pending across a successful Seek
// returns ErrSeekInterrupted. After the session is closed, Read returns
// ErrSeekClosed.
func (tr *seekableTrackReader) Read() (b []byte, keyframe bool, timestamp int64, err error) {
	s := tr.s
	s.mu.Lock()
	if s.closed {
		s.mu.Unlock()
		return nil, false, 0, ErrSeekClosed
	}
	if tr.closed {
		s.mu.Unlock()
		return nil, false, 0, io.EOF
	}
	gen := s.gen
	for {
		if s.closed {
			s.mu.Unlock()
			return nil, false, 0, ErrSeekClosed
		}
		if tr.closed {
			s.mu.Unlock()
			return nil, false, 0, io.EOF
		}
		if s.gen != gen {
			s.mu.Unlock()
			return nil, false, 0, ErrSeekInterrupted
		}
		if len(tr.pending) > 0 {
			f := tr.pending[0]
			tr.pending = tr.pending[1:]
			tr.wakeLocked()
			s.mu.Unlock()
			return f.b, f.keyframe, f.timestamp, nil
		}
		if tr.pendingErr != nil {
			err := tr.pendingErr
			tr.pendingErr = nil
			s.mu.Unlock()
			return nil, false, 0, err
		}
		if tr.eof {
			s.mu.Unlock()
			return nil, false, 0, io.EOF
		}
		notify := tr.notify
		s.mu.Unlock()
		<-notify
		s.mu.Lock()
	}
}

// Close permanently stops this track. Reads return EOF afterwards and
// subsequent Seeks do not revive the track. It is idempotent.
func (tr *seekableTrackReader) Close() error {
	s := tr.s
	s.mu.Lock()
	if !tr.closed {
		tr.closed = true
		tr.wakeLocked()
	}
	s.mu.Unlock()
	return nil
}

// TrackEntry returns the parsed TrackEntry metadata.
func (tr *seekableTrackReader) TrackEntry() TrackEntry {
	return tr.entry
}

// wakeLocked wakes everyone waiting on the track. It must be called with s.mu
// held.
func (tr *seekableTrackReader) wakeLocked() {
	close(tr.notify)
	tr.notify = make(chan struct{})
}
