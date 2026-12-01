package effects

import (
	"errors"
	"math"
	"testing"

	"github.com/gopxl/beep/v2"
	"github.com/gopxl/beep/v2/task_review/taskcheck"
)

// scriptSource is a finite in-memory Streamer that counts upstream calls and
// can surface an error exactly once its frames are exhausted.
type scriptSource struct {
	frames [][2]float64
	pos    int
	calls  int
	// failAt > 0 makes the source terminate (with err) after failAt frames
	// rather than at the end of the slice.
	failAt int
	err    error
}

func (s *scriptSource) end() int {
	if s.failAt > 0 && s.failAt < len(s.frames) {
		return s.failAt
	}
	return len(s.frames)
}

func (s *scriptSource) Stream(samples [][2]float64) (n int, ok bool) {
	s.calls++
	if s.pos >= s.end() {
		return 0, false
	}
	n = copy(samples, s.frames[s.pos:s.end()])
	s.pos += n
	if s.pos == s.end() {
		return n, false
	}
	return n, true
}

func (s *scriptSource) Err() error {
	if s.pos >= s.end() {
		return s.err
	}
	return nil
}

func makeSource(n int, fn func(i int) (l, r float64)) *scriptSource {
	frames := make([][2]float64, n)
	for i := range frames {
		frames[i][0], frames[i][1] = fn(i)
	}
	return &scriptSource{frames: frames}
}

// drain pulls the whole streamer with the given request size and returns every
// delivered frame. Non-terminating reads must fill the request; a short read is
// accepted only as the final delivery immediately followed by (0, false).
func drain(t *testing.T, d *DropoutRepair, pull int) [][2]float64 {
	t.Helper()
	var out [][2]float64
	buf := make([][2]float64, pull)
	for {
		n, ok := d.Stream(buf)
		if n > pull {
			t.Fatalf("streamer overran request: n=%d", n)
		}
		out = append(out, buf[:n]...)
		if !ok {
			if n != 0 {
				t.Fatalf("terminal read returned n=%d, want 0", n)
			}
			break
		}
		if n < pull {
			// Pattern 2: drained with a final partial delivery.
			n2, ok2 := d.Stream(buf)
			out = append(out, buf[:n2]...)
			if n2 != 0 || ok2 {
				t.Fatalf("post-short read must be (0,false), got (%d,%t)", n2, ok2)
			}
			break
		}
	}
	return out
}

func sameFrames(a, b [][2]float64) bool {
	if len(a) != len(b) {
		return false
	}
	for i := range a {
		if a[i] != b[i] {
			return false
		}
	}
	return true
}

// TestTaskPredictsShortDropouts uses hand-checkable constant signals and
// asymmetric one-channel marks: the damaged channel is reconstructed while the
// other channel and every unmarked frame stay byte-identical.
func TestTaskPredictsShortDropouts(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		const n = 90
		// Deliberate fake zeros in unmarked frames must be left alone.
		src := makeSource(n, func(i int) (float64, float64) {
			l, r := 0.5, -0.25
			if i == 20 || i == 65 {
				l = 0
			}
			return l, r
		})
		ranges := []DropoutRange{
			{Start: 30, End: 34, Channel: DropoutLeft},
			{Start: 40, End: 43, Channel: DropoutRight},
		}
		d := NewDropoutRepair(src, ranges)

		out := drain(t, d, 7)
		c.Check(len(out) == n, "frame count preserved: got %d want %d", len(out), n)

		leftMarked, rightMarked := map[int]bool{}, map[int]bool{}
		for f := 30; f < 34; f++ {
			leftMarked[f] = true
		}
		for f := 40; f < 43; f++ {
			rightMarked[f] = true
		}
		for i := 0; i < n; i++ {
			if !leftMarked[i] {
				c.Check(out[i][0] == src.frames[i][0],
					"left frame %d untouched: got %v want %v", i, out[i][0], src.frames[i][0])
			}
			if !rightMarked[i] {
				c.Check(out[i][1] == src.frames[i][1],
					"right frame %d untouched: got %v want %v", i, out[i][1], src.frames[i][1])
			}
		}
		// Fake zeros in unmarked frames survive exactly.
		c.Check(out[20][0] == 0.0 && out[65][0] == 0.0, "fake zeros not processed")
		// The channel not covered by a mark is unchanged inside the other
		// channel's interval.
		for f := 30; f < 34; f++ {
			c.Check(out[f][1] == -0.25, "right channel unchanged across left-only mark at %d", f)
		}
		for f := 40; f < 43; f++ {
			c.Check(out[f][0] == 0.5, "left channel unchanged across right-only mark at %d", f)
		}
		// Constant-signal AR fit stays finite and inside the spec's acceptance
		// bound of twice the training peak (regularization biases a constant
		// signal slightly, so no exact-value claim is made here).
		for f := 30; f < 34; f++ {
			c.Check(isFinite(out[f][0]) && math.Abs(out[f][0]) <= 2*0.5,
				"left prediction finite and bounded at %d: %v", f, out[f][0])
			c.Check(math.Abs(out[f][0]-0.5) < 0.1,
				"left prediction stays near the signal level at %d: %v", f, out[f][0])
		}
		for f := 40; f < 43; f++ {
			c.Check(isFinite(out[f][1]) && math.Abs(out[f][1]) <= 2*0.25,
				"right prediction finite and bounded at %d: %v", f, out[f][1])
			c.Check(math.Abs(out[f][1]+0.25) < 0.1,
				"right prediction stays near the signal level at %d: %v", f, out[f][1])
		}

		reports := d.Reports()
		c.Check(len(reports) == 2, "two delivered intervals reported, got %d", len(reports))
		if len(reports) == 2 {
			c.Check(reports[0].Start == 30 && reports[0].End == 34, "first report span")
			c.Check(reports[0].Channels[0] == DropoutPredicted, "left interval predicted")
			c.Check(reports[0].Channels[1] == DropoutPassed, "unmarked channel recorded passed")
			c.Check(reports[1].Start == 40 && reports[1].End == 43, "second report span")
			c.Check(reports[1].Channels[1] == DropoutPredicted, "right interval predicted")
		}

		// Pull-size invariance: every request size yields the same frames.
		ref := out
		for _, pull := range []int{1, 2, 3, 5, 13, 64, 200} {
			again := NewDropoutRepair(makeSource(n, func(i int) (float64, float64) {
				l, r := 0.5, -0.25
				if i == 20 || i == 65 {
					l = 0
				}
				return l, r
			}), ranges)
			got := drain(t, again, pull)
			c.Check(sameFrames(got, ref), "pull size %d changes output", pull)
		}
	})
}

// TestTaskMergesTouchingAndSkipsLong checks the merge rule, the 32-frame cap,
// malformed-range rejection and exact passthrough of long gaps.
func TestTaskMergesTouchingAndSkipsLong(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		const n = 120
		src := makeSource(n, func(i int) (float64, float64) {
			l := 0.4
			if i == 16 {
				l = 0 // fake zero just outside the merged [10,15) mark
			}
			return l, 0.1
		})
		ranges := []DropoutRange{
			{Start: 10, End: 12, Channel: DropoutLeft},
			{Start: 12, End: 15, Channel: DropoutLeft}, // touches the previous one
			{Start: 40, End: 73, Channel: DropoutBoth}, // 33 frames: too long
			{Start: -5, End: 3, Channel: DropoutLeft},  // malformed
			{Start: 50, End: 50, Channel: DropoutLeft}, // malformed
		}
		d := NewDropoutRepair(src, ranges)
		out := drain(t, d, 11)
		c.Check(len(out) == n, "frame count preserved: %d", len(out))

		// Merged [10,15) interval is a single predicted repair.
		reports := d.Reports()
		var foundMerged, foundLong bool
		for _, rep := range reports {
			if rep.Start == 10 && rep.End == 15 {
				foundMerged = true
				c.Check(rep.Channels[0] == DropoutPredicted, "merged interval predicted once")
			}
			if rep.Start == 40 && rep.End == 73 {
				foundLong = true
				c.Check(rep.Channels[0] == DropoutPassed && rep.Channels[1] == DropoutPassed,
					"over-long interval passed on both channels")
			}
		}
		c.Check(foundMerged, "merged [10,15) report present")
		c.Check(foundLong, "long [40,73) report present")

		// Long gap: original PCM exactly preserved on both channels.
		for f := 40; f < 73; f++ {
			c.Check(out[f] == src.frames[f], "long gap frame %d passes raw", f)
		}
		// Everything outside the two valid intervals is raw.
		for i := 0; i < n; i++ {
			inMerged := i >= 10 && i < 15
			inLong := i >= 40 && i < 73
			if !inMerged && !inLong {
				c.Check(out[i] == src.frames[i], "unmarked frame %d raw", i)
			}
		}
		c.Check(out[16][0] == 0.0, "fake zero adjacent to merged mark preserved")

		// Overlapping marks on one channel are a programming error.
		c.Check(func() (panicked bool) {
			defer func() {
				if recover() != nil {
					panicked = true
				}
			}()
			NewDropoutRepair(src, []DropoutRange{
				{Start: 0, End: 5, Channel: DropoutLeft},
				{Start: 4, End: 8, Channel: DropoutLeft},
			})
			return false
		}(), "overlapping one-channel marks must panic")
	})
}

// TestTaskDegradesNearEndAndAcrossNeighbourDamage exercises the three outcomes
// in one stream: a cleanly predicted gap, a gap whose fitted model is rejected
// (unmarked non-finite samples inside the 24-frame training window) and which
// therefore falls back to endpoint interpolation, and an EOF gap that can only
// hold its nearest clean endpoint. Unmarked non-finite frames themselves pass
// through raw.
func TestTaskDegradesNearEndAndAcrossNeighbourDamage(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		const n = 60
		// Decaying geometric signal: a fourth-order causal fit has a single pole
		// near 0.9, strictly inside the unit circle, where the window is clean.
		src := makeSource(n, func(i int) (float64, float64) {
			return math.Pow(0.9, float64(i)), -0.2
		})
		// Unmarked, deliberately non-finite samples: validity never comes from
		// sample values, so these frames pass through untouched, while they make
		// any AR fit whose window contains them non-finite. Frame 54 sits in the
		// tail gap's left window (32..55) but outside the head gap's windows.
		src.frames[54][0] = math.NaN()
		src.frames[52][1] = math.NaN()

		ranges := []DropoutRange{
			{Start: 26, End: 28, Channel: DropoutBoth}, // clean windows: predicted
			{Start: 56, End: 59, Channel: DropoutLeft}, // NaN in left window; union with next
			{Start: 58, End: 60, Channel: DropoutRight},
		}
		d := NewDropoutRepair(src, ranges)
		out := drain(t, d, 3)
		c.Check(len(out) == n, "frame count preserved: %d", len(out))

		// The two overlapping tail marks form one union interval [56,60) whose
		// channels are repaired independently.
		var head, tail *DropoutReport
		reports := d.Reports()
		for i := range reports {
			switch reports[i].Start {
			case 26:
				head = &reports[i]
			case 56:
				tail = &reports[i]
			}
		}
		c.Check(head != nil && head.Channels[0] == DropoutPredicted && head.Channels[1] == DropoutPredicted,
			"clean-window gap predicted on both channels")
		c.Check(tail != nil && tail.End == 60, "tail marks merged into one union interval")
		c.Check(tail != nil && tail.Channels[0] == DropoutInterpolated,
			"left tail gap: rejected model degrades the segment to interpolation")
		c.Check(tail != nil && tail.Channels[1] == DropoutInterpolated,
			"right tail gap at EOF: rejected model degrades to endpoint hold")

		// Hand-computed linear interpolation between the actual clean endpoint
		// samples, N=3, right weight (j+1)/(N+1).
		leftEnd := src.frames[55][0]
		rightEnd := src.frames[59][0]
		for j, f := 0, 56; f < 59; j, f = j+1, f+1 {
			w := float64(j+1) / 4.0
			want := (1-w)*leftEnd + w*rightEnd
			c.Check(math.Abs(out[f][0]-want) < 1e-12,
				"interpolated frame %d: got %v want %v", f, out[f][0], want)
		}
		// Right mark [58,60): no right endpoint at EOF, hold the nearest clean
		// right-channel sample (frame 57, constant -0.2) exactly.
		for f := 58; f < 60; f++ {
			c.Check(out[f][1] == -0.2,
				"constant-hold frame %d: got %v", f, out[f][1])
		}
		// Each channel is untouched where only the other channel is marked.
		c.Check(out[59][0] == src.frames[59][0],
			"left PCM at frame 59 preserved (outside left mark)")
		for f := 56; f < 58; f++ {
			c.Check(out[f][1] == -0.2, "right PCM preserved under left-only mark at %d", f)
		}
		// Unmarked non-finite samples are neither repaired nor used as clean
		// output beyond their own frames: they survive verbatim.
		c.Check(math.IsNaN(out[54][0]) && out[54][1] == -0.2,
			"unmarked left NaN frame passes through raw")
		c.Check(math.IsNaN(out[52][1]) && out[52][0] == src.frames[52][0],
			"unmarked right NaN frame passes through raw")
	})
}

// TestTaskEOFErrorAndMixer verifies tail short-read handling, delayed error
// exposure, zero-read isolation from the upstream, and that the real Mixer
// keeps the repairing streamer until all its frames are mixed out.
func TestTaskEOFErrorAndMixer(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		const n = 50
		errSentinel := errors.New("source failed")
		newSrc := func() *scriptSource {
			s := makeSource(n, func(i int) (float64, float64) { return 0.3, -0.3 })
			s.err = errSentinel
			return s
		}
		ranges := []DropoutRange{{Start: 46, End: 49, Channel: DropoutLeft}}

		// Reference repair output.
		ref := drain(t, NewDropoutRepair(newSrc(), ranges), 50)
		c.Check(len(ref) == n, "reference length %d", len(ref))

		for _, pull := range []int{1, 4, 7, 16, 50, 120} {
			src := newSrc()
			d := NewDropoutRepair(src, ranges)

			// Zero-frame reads never reach the upstream.
			n0, ok0 := d.Stream(nil)
			c.Check(n0 == 0 && ok0, "zero read returns no frames")
			empty := make([][2]float64, 0)
			d.Stream(empty)
			c.Check(src.calls == 0, "zero read does not pull upstream (pull=%d)", pull)

			got := drain(t, d, pull)
			c.Check(sameFrames(got, ref), "pull %d output matches reference", pull)
			c.Check(d.Err() == errSentinel, "source error exposed after last frame (pull=%d)", pull)
		}

		// A source that errors mid-stream: all frames actually fetched before
		// the failure must still be delivered, and Err() must stay nil until the
		// last buffered frame is handed over. With 8-frame pulls the 44 frames
		// of the final upstream chunk drain over several reads while the error
		// stays hidden.
		const big = 600
		bigSrc := makeSource(big, func(i int) (float64, float64) { return 0.3, -0.3 })
		bigSrc.failAt = 300
		bigSrc.err = errSentinel
		bigD := NewDropoutRepair(bigSrc, []DropoutRange{
			{Start: 100, End: 103, Channel: DropoutLeft},
			{Start: 296, End: 299, Channel: DropoutRight},
		})
		bigBuf := make([][2]float64, 8)
		var total int
		sawHidden := false
		for {
			sn, sok := bigD.Stream(bigBuf)
			total += sn
			if !sok {
				c.Check(sn == 0, "terminal read empty")
				break
			}
			if sn == len(bigBuf) {
				// Frames remain buffered (or still upstream): error stays hidden.
				if bigD.Err() == nil {
					sawHidden = true
				}
				c.Check(bigD.Err() == nil, "error hidden while valid frames remain")
			}
		}
		c.Check(sawHidden, "observed a full read with the error still hidden")
		c.Check(total == 300, "all pre-error frames delivered: got %d", total)
		c.Check(bigD.Err() == errSentinel, "error exposed only after final frame")

		// Same source through requests larger than the internal 256-frame pull
		// chunk: the result must be identical in count and error timing.
		bigSrc2 := makeSource(big, func(i int) (float64, float64) { return 0.3, -0.3 })
		bigSrc2.failAt = 300
		bigSrc2.err = errSentinel
		bigD2 := NewDropoutRepair(bigSrc2, []DropoutRange{
			{Start: 100, End: 103, Channel: DropoutLeft},
			{Start: 296, End: 299, Channel: DropoutRight},
		})
		largeBuf := make([][2]float64, 400)
		var total2 int
		for {
			sn, sok := bigD2.Stream(largeBuf)
			total2 += sn
			if !sok {
				break
			}
		}
		c.Check(total2 == 300, "large-pull delivery count matches: %d", total2)
		c.Check(bigD2.Err() == errSentinel, "large-pull error timing matches")

		// Real Mixer: internal look-ahead must not cause premature removal.
		mix := &beep.Mixer{}
		mix.KeepAlive(false)
		mix.Add(NewDropoutRepair(newSrc(), ranges))
		var mixed [][2]float64
		block := make([][2]float64, 6)
		for {
			sn, sok := mix.Stream(block)
			mixed = append(mixed, block[:sn]...)
			if !sok {
				break
			}
		}
		c.Check(mix.Len() == 0, "repair streamer removed only after draining")
		c.Check(len(mixed) == n, "mixer delivered %d frames want %d", len(mixed), n)
		c.Check(sameFrames(mixed, ref), "mixer output matches direct repair")
	})
}

// TestTaskReportsAreLazyAndComplete checks that querying reports pulls nothing,
// and that every marked interval (predicted, degraded and skipped) is recorded
// exactly once after delivery.
func TestTaskReportsAreLazyAndComplete(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		const n = 100
		src := makeSource(n, func(i int) (float64, float64) { return 0.45, 0.45 })
		ranges := []DropoutRange{
			{Start: 30, End: 32, Channel: DropoutBoth},  // short: predicted per channel
			{Start: 67, End: 100, Channel: DropoutLeft}, // 33 frames to EOF: too long, passed raw
		}
		d := NewDropoutRepair(src, ranges)

		c.Check(len(d.Reports()) == 0, "no reports before streaming")
		c.Check(src.calls == 0, "Reports() did not pull upstream")

		buf := make([][2]float64, 4)
		var delivered int
		for delivered < 35 {
			sn, ok := d.Stream(buf)
			delivered += sn
			if !ok {
				break
			}
		}
		// Only the first interval has been delivered so far.
		rep := d.Reports()
		c.Check(len(rep) == 1 && rep[0].Start == 30 && rep[0].End == 32,
			"report appears only after delivery, got %+v", rep)
		if len(rep) == 1 {
			c.Check(rep[0].Channels[0] == DropoutPredicted && rep[0].Channels[1] == DropoutPredicted,
				"both channels of short gap predicted")
		}
		c.Check(src.calls > 0, "streaming did pull upstream")

		rest := drain(t, d, 9)
		c.Check(delivered+len(rest) == n, "all frames delivered: %d", delivered+len(rest))

		// Both intervals delivered frames, so both are recorded exactly once;
		// the over-long one is recorded as passed.
		final := d.Reports()
		c.Check(len(final) == 2, "all delivered intervals reported: %d", len(final))
		if len(final) == 2 {
			c.Check(final[1].Start == 67 && final[1].End == 100, "long interval span recorded")
			c.Check(final[1].Channels[0] == DropoutPassed, "over-long interval recorded as passed")
		}
		c.Check(len(d.Reports()) == len(final), "repeat query is stable and allocation-safe")
	})
}

// TestTaskSilenceWindowAndPeakClamp covers two edge rules: an all-zero clean
// window still yields a finite, stable (zero) predictor rather than being
// rejected, and the acceptance threshold is strictly twice the training peak.
// Damage is still taken from the marks, never from the sample values: garbage
// inside the marked gap is overwritten, while unmarked frames pass untouched.
func TestTaskSilenceWindowAndPeakClamp(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		const n = 80
		src := makeSource(n, func(i int) (float64, float64) { return 0, 0 })
		// Garbage values inside the marked gap must not leak out; the mark alone
		// decides that these frames are damaged.
		for f := 30; f < 34; f++ {
			src.frames[f][0] = 999
		}
		d := NewDropoutRepair(src, []DropoutRange{
			{Start: 30, End: 34, Channel: DropoutLeft},
		})
		out := drain(t, d, 5)
		c.Check(len(out) == n, "frame count preserved: %d", len(out))
		for f := 30; f < 34; f++ {
			c.Check(out[f][0] == 0, "silence predictor overwrites garbage at %d", f)
			c.Check(out[f][1] == 0, "unmarked right channel stays zero at %d", f)
		}
		rep := d.Reports()
		c.Check(len(rep) == 1 && rep[0].Channels[0] == DropoutPredicted,
			"zero window fits a valid zero predictor")

		// White-box check of the twice-peak acceptance rule.
		c.Check(valuesAcceptable([]float64{1.9, -2.0}, 1.0), "at or under twice the peak is accepted")
		c.Check(!valuesAcceptable([]float64{2.0000001}, 1.0), "over twice the peak is rejected")
		c.Check(!valuesAcceptable([]float64{math.NaN()}, 1.0), "non-finite prediction is rejected")
		c.Check(!valuesAcceptable([]float64{math.Inf(1)}, 1.0), "infinite prediction is rejected")
		c.Check(valuesAcceptable([]float64{0, 0}, 0), "zero values against a zero peak are accepted")
	})
}
