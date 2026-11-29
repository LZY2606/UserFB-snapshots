package pubsub

import (
	"errors"
	"io"
	"sync"
	"testing"
	"time"

	"github.com/notedit/rtmp/av"
	"github.com/notedit/rtmp/task_support/taskcheck"
)

// ---- test doubles ---------------------------------------------------------

// chanReader is a PacketReader fed through a channel; it blocks when no packet
// is available, so SetPub parks instead of spinning.
type chanReader struct {
	ch chan av.Packet
}

func newChanReader() *chanReader {
	return &chanReader{ch: make(chan av.Packet, 64)}
}

func (r *chanReader) ReadPacket() (av.Packet, error) {
	p, ok := <-r.ch
	if !ok {
		return av.Packet{}, io.EOF
	}
	return p, nil
}

func (r *chanReader) feed(p av.Packet) { r.ch <- p }
func (r *chanReader) close_()          { close(r.ch) }

// memWriter records every packet in memory and signals each write.
type memWriter struct {
	mu      sync.Mutex
	packets []av.Packet
	sig     chan struct{}
	err     error
}

func newMemWriter() *memWriter {
	return &memWriter{sig: make(chan struct{}, 256)}
}

func (w *memWriter) WritePacket(p av.Packet) error {
	w.mu.Lock()
	w.packets = append(w.packets, p)
	err := w.err
	w.mu.Unlock()
	select {
	case w.sig <- struct{}{}:
	default:
	}
	return err
}

func (w *memWriter) snapshot() []av.Packet {
	w.mu.Lock()
	defer w.mu.Unlock()
	out := make([]av.Packet, len(w.packets))
	copy(out, w.packets)
	return out
}

func (w *memWriter) count() int {
	w.mu.Lock()
	defer w.mu.Unlock()
	return len(w.packets)
}

func waitCount(w *memWriter, n int) bool {
	if w.count() >= n {
		return true
	}
	for {
		select {
		case <-w.sig:
			if w.count() >= n {
				return true
			}
		case <-time.After(2 * time.Second):
			return false
		}
	}
}

// fakeTimer is a manually fired timer.
type fakeTimer struct {
	clk *fakeClock
	id  int
	ch  chan time.Time
}

func (t *fakeTimer) C() <-chan time.Time { return t.ch }
func (t *fakeTimer) Stop() bool {
	t.clk.mu.Lock()
	defer t.clk.mu.Unlock()
	_, ok := t.clk.timers[t.id]
	delete(t.clk.timers, t.id)
	return ok
}

type timerEntry struct {
	due time.Time
	ch  chan time.Time
}

// fakeClock is a fully controlled PlaybackClock.
type fakeClock struct {
	mu     sync.Mutex
	now    time.Time
	nextID int
	timers map[int]*timerEntry
}

func newFakeClock() *fakeClock {
	return &fakeClock{now: time.Unix(1000, 0), timers: map[int]*timerEntry{}}
}

func (c *fakeClock) Now() time.Time {
	c.mu.Lock()
	defer c.mu.Unlock()
	return c.now
}

func (c *fakeClock) NewTimer(d time.Duration) PlaybackTimer {
	c.mu.Lock()
	defer c.mu.Unlock()
	id := c.nextID
	c.nextID++
	entry := &timerEntry{due: c.now.Add(d), ch: make(chan time.Time, 1)}
	t := &fakeTimer{clk: c, id: id, ch: entry.ch}
	// Match time.NewTimer: a timer with a non-positive duration fires at once.
	// This keeps scheduling deterministic even if the loop arms the timer
	// after the clock has already passed its due time.
	if d <= 0 {
		entry.ch <- c.now
		return t
	}
	c.timers[id] = entry
	return t
}

func (c *fakeClock) Advance(d time.Duration) {
	c.mu.Lock()
	defer c.mu.Unlock()
	c.now = c.now.Add(d)
	for id, e := range c.timers {
		if !e.due.After(c.now) {
			select {
			case e.ch <- c.now:
			default:
			}
			delete(c.timers, id)
		}
	}
}

func (c *fakeClock) timerCount() int {
	c.mu.Lock()
	defer c.mu.Unlock()
	return len(c.timers)
}

func waitTimers(c *fakeClock, n int) bool {
	deadline := time.Now().Add(2 * time.Second)
	for time.Now().Before(deadline) {
		if c.timerCount() >= n {
			return true
		}
		time.Sleep(time.Millisecond)
	}
	return c.timerCount() >= n
}

func waitNoTimers(c *fakeClock) bool {
	deadline := time.Now().Add(2 * time.Second)
	for time.Now().Before(deadline) {
		if c.timerCount() == 0 {
			return true
		}
		time.Sleep(time.Millisecond)
	}
	return c.timerCount() == 0
}

// hasData reports whether any recorded packet carries the given payload.
func hasData(w *memWriter, want string) bool {
	for _, p := range w.snapshot() {
		if string(p.Data) == want {
			return true
		}
	}
	return false
}

func startTimed(t *testing.T, s *PubSub, w av.PacketWriter, opts PlaybackOptions) (chan bool, chan error) {
	close_ := make(chan bool)
	done := make(chan error, 1)
	go func() { done <- s.AddSubTimed(close_, w, opts) }()
	return close_, done
}

func h264key(dts, cts time.Duration, data []byte) av.Packet {
	return av.Packet{Type: av.H264, IsKeyFrame: true, Time: dts, CTime: cts, Data: data,
		VSeqHdr: []byte("vcfg"), ASeqHdr: []byte("acfg"), Metadata: []byte("meta")}
}

func h264p(dts, cts time.Duration, data []byte) av.Packet {
	return av.Packet{Type: av.H264, Time: dts, CTime: cts, Data: data,
		VSeqHdr: []byte("vcfg"), ASeqHdr: []byte("acfg"), Metadata: []byte("meta")}
}

func aacp(dts time.Duration, data []byte) av.Packet {
	return av.Packet{Type: av.AAC, Time: dts, Data: data,
		VSeqHdr: []byte("vcfg"), ASeqHdr: []byte("acfg"), Metadata: []byte("meta")}
}

func feedStream(r *chanReader) {
	r.feed(av.Packet{Type: av.Metadata, Data: []byte("meta")})
	r.feed(av.Packet{Type: av.H264DecoderConfig, Data: []byte("vcfg")})
	r.feed(av.Packet{Type: av.AACDecoderConfig, Data: []byte("acfg")})
}

// ---- tests ----------------------------------------------------------------

func TestTimedSchedule(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		clk := newFakeClock()
		s := &PubSub{}
		r := newChanReader()
		go s.SetPub(r)
		defer r.close_()

		// Invalid options must error before any packet is produced.
		badW := newMemWriter()
		c.Check(s.AddSubTimed(make(chan bool), badW, PlaybackOptions{MaxLag: 0}) != nil,
			"MaxLag=0 must be rejected")
		c.Check(s.AddSubTimed(make(chan bool), badW, PlaybackOptions{MaxLag: -time.Second}) != nil,
			"negative MaxLag must be rejected")
		c.Check(badW.count() == 0, "invalid options must produce no output, got %d packets", badW.count())

		feedStream(r)
		r.feed(h264key(0, 40*time.Millisecond, []byte("k1")))
		r.feed(aacp(20*time.Millisecond, []byte("a1")))
		r.feed(h264p(40*time.Millisecond, 40*time.Millisecond, []byte("p1")))

		w := newMemWriter()
		closeSub, done := startTimed(t, s, w, PlaybackOptions{MaxLag: time.Hour, Clock: clk})

		// First key frame goes out immediately at Time 0, with metadata and
		// the video sequence header tightly in front.
		c.Check(waitCount(w, 3), "initial key frame group never delivered")
		got := w.snapshot()
		c.Check(got[0].Type == av.Metadata && got[1].Type == av.H264DecoderConfig && got[2].Type == av.H264,
			"initial order = meta,vcfg,key got %v", typesOf(got))
		c.Check(got[0].Time == 0 && got[1].Time == 0 && got[2].Time == 0,
			"first group Time must be 0, got %v", timesOf(got))
		c.Check(got[2].CTime == 40*time.Millisecond, "key frame CTime preserved, got %v", got[2].CTime)
		c.Check(string(got[2].Data) == "k1", "key frame payload preserved")
		c.Check(string(got[1].Data) == "vcfg", "video config payload preserved")

		// The AAC packet is due 20ms after the anchor: not due yet.
		c.Check(waitTimers(clk, 1), "scheduled timer was not armed")
		clk.Advance(19 * time.Millisecond)
		c.Check(w.count() == 3, "packet must not be delivered before its due time")
		c.Check(clk.timerCount() == 1, "timer must still be pending at the not-due boundary")

		// Exact due boundary: the AAC packet plus its sequence header appear.
		clk.Advance(1 * time.Millisecond)
		c.Check(waitCount(w, 5), "due AAC group never delivered")
		got = w.snapshot()
		c.Check(got[3].Type == av.AACDecoderConfig && got[4].Type == av.AAC,
			"AAC order = acfg,aac got %v", typesOf(got))
		c.Check(got[3].Time == 20*time.Millisecond && got[4].Time == 20*time.Millisecond,
			"AAC group Time must be 20ms, got %v", timesOf(got[3:]))
		c.Check(string(got[4].Data) == "a1", "AAC payload preserved")

		// Following video frame paced at 40ms, CTime carried through.
		c.Check(waitTimers(clk, 1), "second timer was not armed")
		clk.Advance(20 * time.Millisecond)
		c.Check(waitCount(w, 6), "scheduled video frame never delivered")
		got = w.snapshot()
		c.Check(got[5].Type == av.H264 && got[5].Time == 40*time.Millisecond,
			"paced video frame at 40ms, got %v", got[5])
		c.Check(got[5].CTime == 40*time.Millisecond, "video CTime preserved, got %v", got[5].CTime)
		c.Check(string(got[5].Data) == "p1", "video payload preserved")

		close(closeSub)
		select {
		case err := <-done:
			c.Check(err == nil, "close must return nil, got %v", err)
		case <-time.After(2 * time.Second):
			c.Check(false, "AddSubTimed did not return after close")
		}
	})
}

func TestTimedCatchup(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		clk := newFakeClock()
		s := &PubSub{}
		r := newChanReader()
		go s.SetPub(r)
		defer r.close_()

		const lag = 100 * time.Millisecond
		feedStream(r)
		r.feed(h264key(0, 0, []byte("k1")))

		w := newMemWriter()
		closeSub, done := startTimed(t, s, w, PlaybackOptions{MaxLag: lag, Clock: clk})
		c.Check(waitCount(w, 3), "initial key frame group never delivered")

		// AAC due at +20ms, but the clock jumps 500ms before it is handled:
		// it is 480ms stale, far beyond MaxLag, and there is no fresh key
		// frame, so playback must park and wait rather than replay old GOP.
		r.feed(aacp(20*time.Millisecond, []byte("a1")))
		c.Check(waitTimers(clk, 1), "timer for stale AAC not armed")
		clk.Advance(500 * time.Millisecond)
		c.Check(w.count() == 3, "stale AAC must be dropped, got %d packets", w.count())

		// A new key frame restarts playback. Its Time is max(lastOut,
		// Now-firstStart) = 500ms; configs are re-emitted even though the
		// bytes are unchanged.
		r.feed(h264key(30*time.Millisecond, 0, []byte("k2")))
		r.feed(h264p(40*time.Millisecond, 0, []byte("p2")))
		c.Check(waitCount(w, 6), "restart key frame group never delivered")
		got := w.snapshot()
		c.Check(got[3].Type == av.Metadata && got[4].Type == av.H264DecoderConfig && got[5].Type == av.H264,
			"restart order = meta,vcfg,key got %v", typesOf(got[3:]))
		c.Check(got[5].Time == 500*time.Millisecond, "restart key Time must be 500ms, got %v", got[5].Time)
		c.Check(string(got[4].Data) == "vcfg" && string(got[5].Data) == "k2",
			"restart config and payload preserved")

		// Exact MaxLag boundary: planned 510ms, now 610ms => exactly -lag,
		// the packet must still be delivered (not dropped).
		c.Check(waitTimers(clk, 1), "post-restart timer not armed")
		clk.Advance(110 * time.Millisecond)
		c.Check(waitCount(w, 7), "boundary packet never delivered")
		got = w.snapshot()
		c.Check(got[6].Type == av.H264 && got[6].Time == 510*time.Millisecond,
			"exact-lag packet delivered on its media time, got %v", got[6])

		// One millisecond beyond MaxLag on a later packet: strict drop, then
		// wait for the next key frame instead of replaying the old GOP.
		r.feed(h264p(200*time.Millisecond, 0, []byte("late")))
		c.Check(waitTimers(clk, 1), "late-packet timer not armed")
		clk.Advance(161 * time.Millisecond) // now 771ms, planned 670ms => -101ms

		r.feed(h264key(210*time.Millisecond, 0, []byte("k3")))
		c.Check(waitCount(w, 10), "second restart group never delivered")
		// The over-lag packet must never have been written; the next media
		// packet delivered is the restart key frame.
		c.Check(!hasData(w, "late"), "over-lag packet must not be delivered")
		got = w.snapshot()
		c.Check(got[7].Type == av.Metadata && got[8].Type == av.H264DecoderConfig && got[9].Type == av.H264,
			"second restart order got %v", typesOf(got[7:]))
		c.Check(got[9].Time == 771*time.Millisecond, "second restart key Time must be 771ms, got %v", got[9].Time)
		c.Check(string(got[9].Data) == "k3", "restart payload preserved")

		// DTS after the restart is re-anchored: +20ms of media time.
		r.feed(aacp(230*time.Millisecond, []byte("a3")))
		c.Check(waitTimers(clk, 1), "re-anchored AAC timer not armed")
		clk.Advance(20 * time.Millisecond)
		c.Check(waitCount(w, 12), "re-anchored AAC group never delivered")
		got = w.snapshot()
		c.Check(got[10].Type == av.AACDecoderConfig && got[11].Type == av.AAC,
			"re-anchored AAC order got %v", typesOf(got[10:]))
		c.Check(got[11].Time == 791*time.Millisecond, "re-anchored AAC Time must be 791ms, got %v", got[11].Time)

		close(closeSub)
		select {
		case err := <-done:
			c.Check(err == nil, "close must return nil, got %v", err)
		case <-time.After(2 * time.Second):
			c.Check(false, "AddSubTimed did not return after close")
		}
	})
}

func TestTimedPublisher(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		clk := newFakeClock()
		s := &PubSub{}

		// --- publisher swap while a packet is waiting on its timer ----------
		rA := newChanReader()
		go s.SetPub(rA)
		feedStream(rA)
		rA.feed(h264key(0, 0, []byte("ka")))
		rA.feed(h264p(40*time.Millisecond, 0, []byte("pa")))

		w := newMemWriter()
		closeSub, done := startTimed(t, s, w, PlaybackOptions{MaxLag: time.Hour, Clock: clk})
		c.Check(waitCount(w, 3), "publisher A key group never delivered")
		c.Check(waitTimers(clk, 1), "timer under publisher A not armed")

		// Swap publishers while the sub is parked in the timer wait.
		rB := newChanReader()
		go s.SetPub(rB)
		c.Check(waitNoTimers(clk), "old wait must be cancelled on publisher swap")
		// The new stream starts empty: nothing is delivered while waiting.
		c.Check(w.count() == 3, "swap must not produce packets by itself, got %d", w.count())

		// New publisher, DTS restarts at 0 and config bytes are identical.
		feedStream(rB)
		rB.feed(h264key(0, 0, []byte("kb")))
		c.Check(waitCount(w, 6), "publisher B key group never delivered")
		got := w.snapshot()
		c.Check(got[3].Type == av.Metadata && got[4].Type == av.H264DecoderConfig && got[5].Type == av.H264,
			"publisher B order got %v", typesOf(got[3:]))
		c.Check(string(got[4].Data) == "vcfg", "identical config bytes must still be re-sent")
		c.Check(string(got[3].Data) == "meta", "metadata must be re-sent after swap")
		c.Check(got[5].Time == 0 && string(got[5].Data) == "kb",
			"new publisher restarts at Time 0 with its own payload")

		close(closeSub)
		select {
		case err := <-done:
			c.Check(err == nil, "close after swap must return nil, got %v", err)
		case <-time.After(2 * time.Second):
			c.Check(false, "AddSubTimed did not return after close")
		}
		rA.close_()
		rB.close_()

		// --- close while waiting for the first key frame --------------------
		s2 := &PubSub{}
		w2 := newMemWriter()
		close2, done2 := startTimed(t, s2, w2, PlaybackOptions{MaxLag: time.Hour, Clock: newFakeClock()})
		close(close2)
		select {
		case err := <-done2:
			c.Check(err == nil, "close while idle must return nil, got %v", err)
		case <-time.After(2 * time.Second):
			c.Check(false, "idle AddSubTimed did not return after close")
		}

		// --- writer error is returned unchanged ------------------------------
		sentinel := errors.New("writer exploded")
		s3 := &PubSub{}
		r3 := newChanReader()
		go s3.SetPub(r3)
		feedStream(r3)
		r3.feed(h264key(0, 0, []byte("k")))
		ew := &errWriter{err: sentinel}
		err := s3.AddSubTimed(make(chan bool), ew, PlaybackOptions{MaxLag: time.Hour, Clock: newFakeClock()})
		c.Check(err == sentinel, "writer error must be returned as-is, got %v", err)
		r3.close_()

		// --- byte ownership: reused publisher buffers and writer mutation ----
		s4 := &PubSub{}
		r4 := newChanReader()
		go s4.SetPub(r4)
		data := []byte{1, 2, 3}
		cfg := []byte{9, 9}
		metaBytes := []byte("m")
		r4.feed(av.Packet{Type: av.Metadata, Data: metaBytes})
		r4.feed(av.Packet{Type: av.H264DecoderConfig, Data: cfg})
		r4.feed(av.Packet{Type: av.H264, IsKeyFrame: true, Time: 0, Data: data, VSeqHdr: cfg})
		// First subscriber drains the whole GOP so the publisher-side copy has
		// definitely happened before the source slices are reused.
		wa := newMemWriter()
		closeA, _ := startTimed(t, s4, wa, PlaybackOptions{MaxLag: time.Hour, Clock: newFakeClock()})
		c.Check(waitCount(wa, 3), "ownership subscriber A never delivered")
		data[0] = 0x7F
		cfg[0] = 0x7E
		metaBytes[0] = 'M'

		ga := wa.snapshot()
		c.Check(string(ga[0].Data) == "m", "cached metadata must not see publisher reuse, got %v", ga[0].Data)
		c.Check(string(ga[1].Data) == "\x09\x09", "cached config must not see publisher reuse, got %v", ga[1].Data)
		c.Check(string(ga[2].Data) == "\x01\x02\x03", "cached payload must not see publisher reuse, got %v", ga[2].Data)
		c.Check(string(ga[2].VSeqHdr) == "\x09\x09", "attached config must not see publisher reuse, got %v", ga[2].VSeqHdr)

		// Subscriber A mutates every slice it received.
		for i := range ga {
			for j := range ga[i].Data {
				ga[i].Data[j] = 0xEE
			}
			for j := range ga[i].VSeqHdr {
				ga[i].VSeqHdr[j] = 0xEE
			}
		}
		wb := newMemWriter()
		closeB, _ := startTimed(t, s4, wb, PlaybackOptions{MaxLag: time.Hour, Clock: newFakeClock()})
		c.Check(waitCount(wb, 3), "ownership subscriber B never delivered")
		gb := wb.snapshot()
		c.Check(string(gb[0].Data) == "m", "writer mutation must not reach another subscriber, got %v", gb[0].Data)
		c.Check(string(gb[1].Data) == "\x09\x09", "config mutation must not reach another subscriber, got %v", gb[1].Data)
		c.Check(string(gb[2].Data) == "\x01\x02\x03", "payload mutation must not reach another subscriber, got %v", gb[2].Data)
		close(closeA)
		close(closeB)
		r4.close_()

		// --- two subscribers keep independent cursors and anchors -----------
		s5 := &PubSub{}
		r5 := newChanReader()
		go s5.SetPub(r5)
		feedStream(r5)
		r5.feed(h264key(0, 0, []byte("k")))
		clk5 := newFakeClock()
		sub1 := newMemWriter()
		close1, _ := startTimed(t, s5, sub1, PlaybackOptions{MaxLag: time.Hour, Clock: clk5})
		c.Check(waitCount(sub1, 3), "subscriber 1 initial group never delivered")

		clk5.Advance(100 * time.Millisecond)
		sub2 := newMemWriter()
		close2b, _ := startTimed(t, s5, sub2, PlaybackOptions{MaxLag: time.Hour, Clock: clk5})
		c.Check(waitCount(sub2, 3), "subscriber 2 initial group never delivered")
		g2 := sub2.snapshot()
		c.Check(g2[2].Time == 0, "subscriber 2 must anchor independently at Time 0, got %v", g2[2].Time)

		// New frame: sub1 is 100ms ahead of its media schedule, sub2 must
		// still pace from its own anchor.
		r5.feed(h264p(40*time.Millisecond, 0, []byte("p")))
		c.Check(waitCount(sub1, 4), "subscriber 1 follow-up never delivered")
		c.Check(sub1.snapshot()[3].Time == 40*time.Millisecond,
			"subscriber 1 keeps its own media time, got %v", sub1.snapshot()[3].Time)
		c.Check(waitTimers(clk5, 1), "subscriber 2 must arm its own timer")
		c.Check(sub2.count() == 3, "subscriber 2 must not be pushed by subscriber 1, got %d", sub2.count())
		clk5.Advance(40 * time.Millisecond)
		c.Check(waitCount(sub2, 4), "subscriber 2 paced frame never delivered")
		c.Check(sub2.snapshot()[3].Time == 40*time.Millisecond,
			"subscriber 2 paced on its own anchor, got %v", sub2.snapshot()[3].Time)
		close(close1)
		close(close2b)
		r5.close_()
	})
}

type errWriter struct{ err error }

func (w *errWriter) WritePacket(av.Packet) error { return w.err }

func typesOf(pkts []av.Packet) []int {
	out := make([]int, len(pkts))
	for i, p := range pkts {
		out[i] = p.Type
	}
	return out
}

func timesOf(pkts []av.Packet) []time.Duration {
	out := make([]time.Duration, len(pkts))
	for i, p := range pkts {
		out[i] = p.Time
	}
	return out
}
