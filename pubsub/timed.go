package pubsub

import (
	"bytes"
	"errors"
	"time"

	"github.com/notedit/rtmp/av"
)

// PlaybackTimer is a time.Timer-like handle driven by a PlaybackClock, so the
// playback schedule can be advanced in memory instead of sleeping for real.
type PlaybackTimer interface {
	C() <-chan time.Time
	Stop() bool
}

// PlaybackClock abstracts time for AddSubTimed. A nil clock in PlaybackOptions
// selects the real wall clock.
type PlaybackClock interface {
	Now() time.Time
	NewTimer(time.Duration) PlaybackTimer
}

// PlaybackOptions configures an AddSubTimed subscription.
type PlaybackOptions struct {
	// MaxLag is how far behind schedule a media packet may be before the stale
	// stretch is dropped and playback restarts at a fresh key frame. It must
	// be strictly positive.
	MaxLag time.Duration
	// Clock drives scheduling. When nil, the real wall clock is used.
	Clock PlaybackClock
}

var errInvalidMaxLag = errors.New("pubsub: PlaybackOptions.MaxLag must be positive")

type realClock struct{}

func (realClock) Now() time.Time { return time.Now() }

type realTimer struct {
	t *time.Timer
}

func (r realTimer) C() <-chan time.Time { return r.t.C }
func (r realTimer) Stop() bool          { return r.t.Stop() }

func (realClock) NewTimer(d time.Duration) PlaybackTimer {
	return realTimer{t: time.NewTimer(d)}
}

// timedSub is the per-subscriber playback state. Every AddSubTimed call owns
// one of these, so two subscribers never share a cursor or an anchor.
type timedSub struct {
	pub *PubSub
	ss  *streamSub
	w   av.PacketWriter
	clk PlaybackClock
	lag time.Duration

	// Cache cursor: lastIdx is the gopCache idx of the last packet handed to
	// this subscriber (0 before the first one). Pending packets are derived by
	// the global-index diff against the current snapshot, exactly like
	// gopCacheReadCursor, so a key-frame GOP reset that replaces the slice can
	// never replay packets already handed out.
	cur     *gopCacheSnapshot
	lastIdx int
	lastsp  *streamPub

	// Playback anchor: planned wall time = anchorClock + (dts - anchorDTS).
	anchored    bool
	anchorClock time.Time
	anchorDTS   time.Duration
	startClock  time.Time
	lastOut     time.Duration

	// Header bytes already emitted to this writer. Nil-ed on every (re)anchor
	// so a new publisher resends its config even when the bytes are identical.
	vseq []byte
	aseq []byte
	meta []byte
}

func isMedia(pkt av.Packet) bool {
	return pkt.Type == av.H264 || pkt.Type == av.AAC
}

// refresh pulls the latest publisher and cache snapshot. It never blocks and
// holds no lock.
func (ts *timedSub) refresh() {
	sp := (*streamPub)(loadStreamPub(ts.pub))
	if sp != ts.lastsp {
		ts.lastsp = sp
		ts.cur = nil
		ts.lastIdx = 0
		ts.anchored = false
	}
	if sp == nil {
		return
	}
	cur := sp.gc.curSnapshot()
	if cur != ts.cur && cur != nil {
		// A key-frame GOP reset may have evicted packets this subscriber had
		// not handled yet. When the oldest packet still in the cache comes
		// after the packet we owe next, continuity is lost: the head key frame
		// must restart playback (new anchor, headers re-sent) rather than be
		// scheduled against the stale anchor.
		oldest := cur.idx - len(cur.pkts) + 1
		if oldest > ts.lastIdx+1 {
			ts.anchored = false
		}
	}
	ts.cur = cur
}

// pending returns the cached packets this subscriber has not handled yet.
// The diff is in global gopCache indices; when a key-frame reset has evicted
// part of the history the diff is larger than the slice and the whole current
// GOP (which starts with that key frame) is returned.
func (ts *timedSub) pending() []av.Packet {
	if ts.cur == nil {
		return nil
	}
	diff := ts.cur.idx - ts.lastIdx
	if diff <= 0 {
		return nil
	}
	if diff >= len(ts.cur.pkts) {
		return ts.cur.pkts
	}
	return ts.cur.pkts[len(ts.cur.pkts)-diff:]
}

// markHanded records that the first n packets of pkts (a suffix of the current
// snapshot) have been dealt with. lastIdx is set to their global gopCache
// index rather than incremented locally, so a GOP reset can never make a
// packet already handed out pending again.
func (ts *timedSub) markHanded(pkts []av.Packet, n int) {
	ts.lastIdx = ts.cur.idx - len(pkts) + n
}

// lastKeyFrameIn returns the index of the newest key frame inside pkts that
// this subscriber has not yet been handed.
func lastKeyFrameIn(pkts []av.Packet) int {
	for i := len(pkts) - 1; i >= 0; i-- {
		if pkts[i].Type == av.H264 && pkts[i].IsKeyFrame {
			return i
		}
	}
	return -1
}

// seekToFreshKeyFrame discards stale pending data and repositions on the
// newest unhanded key frame. When the pending range holds none, the cursor is
// parked at the snapshot end so the loop waits for the next key frame instead
// of replaying an old GOP.
func (ts *timedSub) seekToFreshKeyFrame() {
	pkts := ts.pending()
	if len(pkts) == 0 {
		return
	}
	if k := lastKeyFrameIn(pkts); k >= 0 {
		ts.markHanded(pkts, k)
	} else {
		ts.lastIdx = ts.cur.idx
	}
}

// plannedAt maps a media DTS to a wall-clock instant via the current anchor.
func (ts *timedSub) plannedAt(dts time.Duration) time.Time {
	return ts.anchorClock.Add(dts - ts.anchorDTS)
}

// outputTime is the Time stamped on emitted packets: the playback position as
// an elapsed duration since this subscriber's own first start instant.
func (ts *timedSub) outputTime(dts time.Duration) time.Duration {
	return ts.plannedAt(dts).Sub(ts.startClock)
}

// anchorOn (re)builds the playback anchor on head, a key frame. The head's
// output Time is max(last media output Time, Now - first start instant), so
// playback Time never moves backwards, and later packets are mapped from DTS
// deltas against it.
func (ts *timedSub) anchorOn(head av.Packet, now time.Time) {
	if !ts.anchored && ts.startClock.IsZero() {
		ts.startClock = now
	}
	t := ts.lastOut
	if e := now.Sub(ts.startClock); e > t {
		t = e
	}
	ts.anchorClock = ts.startClock.Add(t)
	ts.anchorDTS = head.Time
	ts.anchored = true
	// Force sequence headers and metadata to be (re)emitted at this position.
	ts.vseq = nil
	ts.aseq = nil
	ts.meta = nil
}

// emitHeader sends metadata and sequence headers immediately in front of out,
// stamped with out's Time. Header sends are not separately paced. Every slice
// is copied, so a writer that mutates a received packet cannot reach the cache
// or another subscriber.
func (ts *timedSub) emitHeader(out av.Packet) error {
	if isMedia(out) && !bytes.Equal(ts.meta, out.Metadata) {
		ts.meta = cloneBytes(out.Metadata)
		if err := ts.w.WritePacket(av.Packet{
			Type: av.Metadata,
			Time: out.Time,
			Data: cloneBytes(out.Metadata),
		}); err != nil {
			return err
		}
	}
	if out.Type == av.H264 && out.IsKeyFrame && !bytes.Equal(ts.vseq, out.VSeqHdr) {
		ts.vseq = cloneBytes(out.VSeqHdr)
		if err := ts.w.WritePacket(av.Packet{
			Type: av.H264DecoderConfig,
			Time: out.Time,
			Data: cloneBytes(out.VSeqHdr),
		}); err != nil {
			return err
		}
	}
	if out.Type == av.AAC && !bytes.Equal(ts.aseq, out.ASeqHdr) {
		ts.aseq = cloneBytes(out.ASeqHdr)
		if err := ts.w.WritePacket(av.Packet{
			Type: av.AACDecoderConfig,
			Time: out.Time,
			Data: cloneBytes(out.ASeqHdr),
		}); err != nil {
			return err
		}
	}
	return nil
}

// emit writes one media packet after the headers that precede it. CTime and
// the payload content are preserved; only Time is rewritten.
func (ts *timedSub) emit(pkt av.Packet) error {
	out := pkt
	out.Time = ts.outputTime(pkt.Time)
	if err := ts.emitHeader(out); err != nil {
		return err
	}
	out.Data = cloneBytes(pkt.Data)
	out.VSeqHdr = cloneBytes(pkt.VSeqHdr)
	out.ASeqHdr = cloneBytes(pkt.ASeqHdr)
	out.Metadata = cloneBytes(pkt.Metadata)
	if err := ts.w.WritePacket(out); err != nil {
		return err
	}
	ts.lastOut = out.Time
	return nil
}

// wait parks until close fires, a publisher/cache notification arrives, or t
// fires (t may be nil to wait indefinitely). A notification only hints that
// state must be re-examined; it can never replay a handed-out packet. No
// publishing lock is held here and nothing polls or sleeps.
func (ts *timedSub) wait(close <-chan bool, t PlaybackTimer) (closed bool) {
	var tc <-chan time.Time
	if t != nil {
		tc = t.C()
	}
	select {
	case <-close:
		if t != nil {
			t.Stop()
		}
		return true
	case <-ts.ss.notify:
		if t != nil {
			t.Stop()
		}
		return false
	case <-tc:
		return false
	}
}

// AddSubTimed subscribes w and plays the cached/live stream back on media
// time. Unlike AddSub it paces packets through the configured clock, drops
// data more than MaxLag behind schedule and restarts at a fresh key frame.
// It returns nil when close fires, and the writer's error unchanged otherwise.
func (s *PubSub) AddSubTimed(close <-chan bool, w av.PacketWriter, opts PlaybackOptions) error {
	// Invalid configuration must surface before any packet is produced.
	if opts.MaxLag <= 0 {
		return errInvalidMaxLag
	}
	clk := opts.Clock
	if clk == nil {
		clk = realClock{}
	}

	ss := &streamSub{
		notify: make(chan struct{}, 1),
	}
	s.sub.Store(ss, nil)
	defer s.sub.Delete(ss)

	ts := &timedSub{
		pub: s,
		ss:  ss,
		w:   w,
		clk: clk,
		lag: opts.MaxLag,
	}

	for {
		select {
		case <-close:
			return nil
		default:
		}

		// Re-read publisher and cache on every round so a swap or a fresh key
		// frame observed while parked re-arms the whole decision.
		ts.refresh()
		pkts := ts.pending()
		if len(pkts) == 0 {
			if ts.wait(close, nil) {
				return nil
			}
			continue
		}

		// Until a key frame anchors a (new) stream, audio and other non-key
		// packets have nothing to be scheduled against: skip everything before
		// the first key frame and wait when none is available yet. Once
		// anchored, the head packet is just the next media packet, key or not.
		if !ts.anchored {
			ki := firstKeyFrameAt(pkts)
			if ki < 0 {
				ts.markHanded(pkts, len(pkts))
				if ts.wait(close, nil) {
					return nil
				}
				continue
			}
			if ki > 0 {
				ts.markHanded(pkts, ki)
				pkts = pkts[ki:]
			}
		}

		head := pkts[0]
		now := ts.clk.Now()

		if !ts.anchored {
			ts.anchorOn(head, now)
		}

		delta := ts.plannedAt(head.Time).Sub(now)
		switch {
		case delta > 0:
			// Not due yet. The timer is interruptible by close and by any
			// publisher/cache notification, which cancels the stale wait.
			t := ts.clk.NewTimer(delta)
			if ts.wait(close, t) {
				return nil
			}
		case delta < -ts.lag:
			// Overdue by more than MaxLag: drop the stale stretch and restart
			// at the newest key frame this subscriber has not handled yet.
			// With none available, the cursor parks and waits for the next one.
			ts.seekToFreshKeyFrame()
			ts.anchored = false
		default:
			// Due (including the exact boundaries), or at most MaxLag late.
			if err := ts.emit(head); err != nil {
				return err
			}
			ts.markHanded(pkts, 1)
		}
	}
}

func firstKeyFrameAt(pkts []av.Packet) int {
	for i, p := range pkts {
		if p.Type == av.H264 && p.IsKeyFrame {
			return i
		}
	}
	return -1
}
