package effects

import (
	"math"
	"sort"

	"github.com/gopxl/beep/v2"
)

// DropoutChannel selects the channel damaged by a marked dropout range.
type DropoutChannel int

const (
	// DropoutLeft marks only the left channel.
	DropoutLeft DropoutChannel = iota
	// DropoutRight marks only the right channel.
	DropoutRight
	// DropoutBoth marks both channels independently.
	DropoutBoth
)

// DropoutRange is a half-open [Start, End) interval of source frames whose
// samples are known to be damaged. Frame indices refer to the undecimated
// source stream. The damaged samples themselves keep their original positions
// and count; they are never dropped.
type DropoutRange struct {
	Start, End int
	Channel    DropoutChannel
}

// DropoutAction records what was actually done with a marked interval.
type DropoutAction int

const (
	// DropoutPredicted means the interval was filled from fitted prediction
	// models.
	DropoutPredicted DropoutAction = iota
	// DropoutInterpolated means prediction was unavailable or rejected and the
	// interval was filled by endpoint linear interpolation.
	DropoutInterpolated
	// DropoutPassed means the interval was left untouched (too long, no usable
	// endpoints, or beyond the available source).
	DropoutPassed
)

// DropoutReport describes how a merged, per-channel interval was handled.
// Channels[0] is the left channel, Channels[1] the right channel; an action is
// only meaningful for channels the interval marked.
type DropoutReport struct {
	Start, End int
	Channels   [2]DropoutAction
}

const (
	dropoutOrder      = 4
	dropoutWindow     = 24
	dropoutMaxLength  = 32
	dropoutPullChunks = 256
)

type dropoutMark struct {
	start, end int
}

type dropoutPlan struct {
	start, end int
	// Per-channel state. mark[ch] is the channel's own merged mark lying within
	// [start,end); vals[ch] holds replacement samples, chronological over that
	// mark only, when action[ch] is predicted or interpolated.
	mark   [2]dropoutMark
	action [2]DropoutAction
	vals   [2][]float64
}

// DropoutRepair is a stereo Streamer that reconstructs short, explicitly
// marked dropout ranges of its wrapped Streamer. Damage is driven solely by
// the supplied ranges: sample values (zero or otherwise) are never used to
// decide whether a frame is damaged.
//
// Only intervals of 1 to 32 frames are repaired; everything else, including
// all unmarked frames, passes through byte-for-byte. The streamer keeps only a
// fixed look-back/look-ahead window plus the range descriptions, never the
// whole recording, and produces identical output regardless of the pull size.
type DropoutRepair struct {
	src beep.Streamer

	// Sorted, touch-merged marks per channel. Marks of one channel never
	// overlap each other.
	marks [2][]dropoutMark

	// Union of the per-channel marks, sorted, describing the reported
	// intervals.
	ranges []dropoutMark
	plans  []*dropoutPlan

	// Ring-free linear buffer of fetched source frames; pos is the absolute
	// frame index of buf[0].
	buf     [][2]float64
	pos     int
	fetched bool
	srcErr  error

	pullBuf    [dropoutPullChunks][2]float64
	zeroPulls  int
	nextPlan   int
	outRange   int
	reportSeen int
	reports    []DropoutReport
}

// NewDropoutRepair wraps src and repairs the given dropout ranges. Ranges
// referring to the same channel must not overlap; touching ranges (one range's
// End equal to the next range's Start) are merged before the length check.
// Malformed ranges (End <= Start, negative Start or unknown channel) are
// ignored. Overlapping ranges of one channel are a programming error and
// panic.
func NewDropoutRepair(src beep.Streamer, ranges []DropoutRange) *DropoutRepair {
	d := &DropoutRepair{src: src}

	var collected [2][]dropoutMark
	for _, r := range ranges {
		if r.Start < 0 || r.End <= r.Start {
			continue
		}
		switch r.Channel {
		case DropoutLeft:
			collected[0] = append(collected[0], dropoutMark{r.Start, r.End})
		case DropoutRight:
			collected[1] = append(collected[1], dropoutMark{r.Start, r.End})
		case DropoutBoth:
			collected[0] = append(collected[0], dropoutMark{r.Start, r.End})
			collected[1] = append(collected[1], dropoutMark{r.Start, r.End})
		default:
			continue
		}
	}

	for ch := 0; ch < 2; ch++ {
		ms := collected[ch]
		sort.Slice(ms, func(i, j int) bool {
			if ms[i].start != ms[j].start {
				return ms[i].start < ms[j].start
			}
			return ms[i].end < ms[j].end
		})
		merged := ms[:0]
		for _, m := range ms {
			if len(merged) == 0 || m.start > merged[len(merged)-1].end {
				merged = append(merged, m)
				continue
			}
			last := &merged[len(merged)-1]
			if m.start < last.end {
				panic("effects: overlapping dropout ranges on one channel")
			}
			// Touching ranges merge into a single interval.
			if m.end > last.end {
				last.end = m.end
			}
		}
		d.marks[ch] = merged
	}

	unified := append(append([]dropoutMark{}, d.marks[0]...), d.marks[1]...)
	sort.Slice(unified, func(i, j int) bool {
		if unified[i].start != unified[j].start {
			return unified[i].start < unified[j].start
		}
		return unified[i].end < unified[j].end
	})
	for _, m := range unified {
		if len(d.ranges) == 0 || m.start > d.ranges[len(d.ranges)-1].end {
			d.ranges = append(d.ranges, m)
			continue
		}
		last := &d.ranges[len(d.ranges)-1]
		if m.end > last.end {
			last.end = m.end
		}
	}
	d.plans = make([]*dropoutPlan, len(d.ranges))

	return d
}

// Reports returns the reports for intervals already delivered. Querying it
// never pulls frames from the wrapped Streamer. Intervals that have not been
// reached yet are not included.
func (d *DropoutRepair) Reports() []DropoutReport {
	out := make([]DropoutReport, d.reportSeen)
	copy(out, d.reports[:d.reportSeen])
	return out
}

// Err propagates the wrapped Streamer's error. A source error is only observable
// after every buffered valid frame has been delivered.
func (d *DropoutRepair) Err() error {
	if d.fetched && len(d.buf) == 0 {
		if d.srcErr != nil {
			return d.srcErr
		}
		return d.src.Err()
	}
	return nil
}

// Stream fills samples with repaired source frames, preserving source frame
// count and order. Non-terminating reads always fill the whole request; short
// reads happen only when the source is drained.
func (d *DropoutRepair) Stream(samples [][2]float64) (n int, ok bool) {
	if len(samples) == 0 {
		// A zero-frame read must not touch the upstream Streamer.
		return 0, true
	}

	for n < len(samples) {
		d.buildPlans()

		taken := d.release(samples[n:])
		n += taken
		if n == len(samples) {
			return n, true
		}
		if taken > 0 {
			// Buffered frames remain; keep releasing them before pulling more.
			continue
		}

		if d.fetched {
			// Source is drained and nothing more is buffered: deliver whatever
			// valid frames were produced, then end.
			if n > 0 {
				return n, true
			}
			return 0, false
		}

		sn, sok := d.src.Stream(d.pullBuf[:])
		if sn > 0 {
			d.buf = append(d.buf, d.pullBuf[:sn]...)
		}
		if !sok {
			d.fetched = true
			d.srcErr = d.src.Err()
			d.zeroPulls = 0
			continue
		}
		// n == 0 with ok == true is not a valid beep.Streamer pattern, but guard
		// against a misbehaving source spinning forever.
		if sn == 0 {
			d.zeroPulls++
			if d.zeroPulls >= 3 {
				d.fetched = true
			}
		} else {
			d.zeroPulls = 0
		}
	}
	return n, true
}

// release copies as many ready frames as fit into out into out, applying the
// plan of any interval being crossed.
func (d *DropoutRepair) release(out [][2]float64) int {
	if len(d.buf) == 0 || len(out) == 0 {
		return 0
	}

	for d.outRange < len(d.ranges) && d.ranges[d.outRange].end <= d.pos {
		d.outRange++
	}

	limit := len(d.buf)
	if d.outRange < len(d.ranges) {
		r := d.ranges[d.outRange]
		if d.pos < r.start {
			// Passthrough frames before the next damaged interval. While its plan
			// is not ready, retain the 24-frame look-back window the fitter needs.
			if gap := r.start - d.pos; gap < limit {
				limit = gap
			}
			if d.plans[d.outRange] == nil {
				if limit <= dropoutWindow {
					return 0
				}
				limit -= dropoutWindow
			}
		} else {
			// d.pos lies inside the next union interval; its plan must be ready.
			plan := d.plans[d.outRange]
			if plan == nil {
				return 0
			}
			if span := r.end - d.pos; span < limit {
				limit = span
			}
			for ch := 0; ch < 2; ch++ {
				vals := plan.vals[ch]
				if vals == nil {
					continue
				}
				mk := plan.mark[ch]
				for k := 0; k < limit; k++ {
					frame := d.pos + k
					if frame < mk.start || frame >= mk.end {
						continue
					}
					d.buf[k][ch] = vals[frame-mk.start]
				}
			}
		}
	}

	take := len(out)
	if take > limit {
		take = limit
	}
	copy(out, d.buf[:take])
	d.buf = d.buf[take:]
	d.pos += take

	if d.outRange < len(d.ranges) && d.pos >= d.ranges[d.outRange].end {
		plan := d.plans[d.outRange]
		rep := DropoutReport{Start: plan.start, End: plan.end}
		rep.Channels = plan.action
		d.reports = append(d.reports, rep)
		d.reportSeen = len(d.reports)
		d.outRange++
	}
	return take
}

// buildPlans prepares every interval whose required look-ahead window has
// already been fetched (or whose fate is decidable now that the source is
// drained), without reading ahead beyond that window.
func (d *DropoutRepair) buildPlans() {
	frontier := d.pos + len(d.buf)
	for d.nextPlan < len(d.ranges) {
		r := d.ranges[d.nextPlan]
		if !d.fetched && frontier < r.end+dropoutWindow {
			return
		}
		d.plans[d.nextPlan] = d.buildPlan(r)
		d.nextPlan++
	}
}

func (d *DropoutRepair) buildPlan(m dropoutMark) *dropoutPlan {
	plan := &dropoutPlan{start: m.start, end: m.end}

	for ch := 0; ch < 2; ch++ {
		// The channel's own merged mark lying inside this union interval, if any.
		ms := d.marks[ch]
		idx := sort.Search(len(ms), func(i int) bool { return ms[i].end > m.start })
		if idx >= len(ms) || ms[idx].start >= m.end || ms[idx].end <= m.start {
			plan.action[ch] = DropoutPassed
			continue
		}
		own := ms[idx]
		plan.mark[ch] = own
		length := own.end - own.start
		if length < 1 || length > dropoutMaxLength {
			plan.action[ch] = DropoutPassed
			continue
		}
		plan.action[ch], plan.vals[ch] = d.repairChannel(ch, own)
	}
	return plan
}

// repairChannel returns the action and replacement samples for one channel of
// one merged interval.
func (d *DropoutRepair) repairChannel(ch int, m dropoutMark) (DropoutAction, []float64) {
	length := m.end - m.start

	left, leftStatus := d.fittedSide(ch, m, true)
	right, rightStatus := d.fittedSide(ch, m, false)

	// A model that was fitted but failed the pole/finite checks forces the
	// whole segment onto endpoint interpolation, even if the other side is
	// usable.
	if leftStatus == sideRejected || rightStatus == sideRejected {
		return d.interpolate(ch, m)
	}

	var vals []float64
	predicted := false
	switch {
	case leftStatus == sideOK && rightStatus == sideOK:
		vals = make([]float64, length)
		for j := 0; j < length; j++ {
			wRight := float64(j+1) / float64(length+1)
			vals[j] = (1-wRight)*left.pred[j] + wRight*right.pred[j]
		}
		predicted = true
	case leftStatus == sideOK:
		vals = append([]float64(nil), left.pred...)
		predicted = true
	case rightStatus == sideOK:
		vals = append([]float64(nil), right.pred...)
		predicted = true
	default:
		// Neither side has 24 valid clean samples: pass the original PCM.
		return DropoutPassed, nil
	}

	if predicted {
		peak := 0.0
		if leftStatus == sideOK {
			peak = math.Max(peak, left.peak)
		}
		if rightStatus == sideOK {
			peak = math.Max(peak, right.peak)
		}
		if valuesAcceptable(vals, peak) {
			return DropoutPredicted, vals
		}
	}

	return d.interpolate(ch, m)
}

type sideStatus int

const (
	// sideMissing means fewer than 24 valid clean samples were available, so
	// no model exists for this side.
	sideMissing sideStatus = iota
	// sideOK means a stable, finite model was fitted and its predictions are
	// finite.
	sideOK
	// sideRejected means 24 samples existed but the fitted model or its
	// predictions violated the stability/finiteness contract.
	sideRejected
)

type fittedSide struct {
	pred []float64 // chronological predictions over the gap
	peak float64   // peak absolute value of the clean training samples
}

// fittedSide fits one fourth-order causal predictor. The left side trains on
// the 24 clean frames immediately before the gap and predicts forward; the
// right side trains on the 24 clean frames immediately after the gap, fits the
// same model on the reversed series and predicts backward. Because the fit
// uses autocorrelation, reversing the training window yields identical
// coefficients.
func (d *DropoutRepair) fittedSide(ch int, m dropoutMark, left bool) (fittedSide, sideStatus) {
	var train []float64
	if left {
		if m.start < dropoutWindow {
			return fittedSide{}, sideMissing
		}
		train = make([]float64, dropoutWindow)
		for i := 0; i < dropoutWindow; i++ {
			frame := m.start - dropoutWindow + i
			if !d.frameAvailable(frame) || !d.isClean(ch, frame) {
				return fittedSide{}, sideMissing
			}
			train[i] = d.at(frame, ch)
		}
	} else {
		train = make([]float64, dropoutWindow)
		for i := 0; i < dropoutWindow; i++ {
			frame := m.end + i
			if !d.frameAvailable(frame) || !d.isClean(ch, frame) {
				return fittedSide{}, sideMissing
			}
			// Reverse the right-side series so the same causal fitter applies.
			train[dropoutWindow-1-i] = d.at(frame, ch)
		}
	}

	coeff, ok := fitAR4(train)
	if !ok || !polesInsideUnitCircle(coeff) {
		return fittedSide{}, sideRejected
	}

	peak := 0.0
	for _, v := range train {
		peak = math.Max(peak, math.Abs(v))
	}

	length := m.end - m.start
	pred := make([]float64, length)
	// state[0] is the most recent available sample of the (possibly reversed)
	// series.
	var state [dropoutOrder]float64
	if left {
		for i := 0; i < dropoutOrder; i++ {
			state[i] = d.at(m.start-1-i, ch)
		}
	} else {
		for i := 0; i < dropoutOrder; i++ {
			state[i] = d.at(m.end+i, ch)
		}
	}
	for j := 0; j < length; j++ {
		v := 0.0
		for i := 0; i < dropoutOrder; i++ {
			v += coeff[i] * state[i]
		}
		pred[j] = v
		for i := dropoutOrder - 1; i > 0; i-- {
			state[i] = state[i-1]
		}
		state[0] = v
	}
	if !left {
		// Predictions ran from the gap's right edge leftward; reverse them into
		// chronological gap order.
		for i, j := 0, length-1; i < j; i, j = i+1, j-1 {
			pred[i], pred[j] = pred[j], pred[i]
		}
	}
	for _, v := range pred {
		if !isFinite(v) {
			return fittedSide{}, sideRejected
		}
	}
	return fittedSide{pred: pred, peak: peak}, sideOK
}

// interpolate fills the gap with a linear blend of the nearest clean endpoint
// samples, using the same left/right weights as the prediction blend. With one
// endpoint missing the nearest existing clean sample is held constant; with
// neither, the original PCM passes through.
func (d *DropoutRepair) interpolate(ch int, m dropoutMark) (DropoutAction, []float64) {
	length := m.end - m.start
	hasLeft := m.start > 0 && d.frameAvailable(m.start-1) && d.isClean(ch, m.start-1)
	hasRight := d.frameAvailable(m.end) && d.isClean(ch, m.end)
	if !hasLeft && !hasRight {
		return DropoutPassed, nil
	}

	leftVal, rightVal := 0.0, 0.0
	if hasLeft {
		leftVal = d.at(m.start-1, ch)
	}
	if hasRight {
		rightVal = d.at(m.end, ch)
	}

	vals := make([]float64, length)
	for j := 0; j < length; j++ {
		wRight := float64(j+1) / float64(length+1)
		switch {
		case hasLeft && hasRight:
			vals[j] = (1-wRight)*leftVal + wRight*rightVal
		case hasLeft:
			vals[j] = leftVal
		default:
			vals[j] = rightVal
		}
		if !isFinite(vals[j]) {
			return DropoutPassed, nil
		}
	}
	return DropoutInterpolated, vals
}

func valuesAcceptable(vals []float64, peak float64) bool {
	for _, v := range vals {
		if !isFinite(v) {
			return false
		}
		if math.Abs(v) > 2*peak {
			return false
		}
	}
	return true
}

func (d *DropoutRepair) frameAvailable(frame int) bool {
	return frame >= d.pos && frame < d.pos+len(d.buf)
}

func (d *DropoutRepair) at(frame, ch int) float64 {
	return d.buf[frame-d.pos][ch]
}

// isClean reports whether frame is fetched and not marked damaged for ch.
// Estimates produced for earlier damaged intervals never enter this check as
// clean, because their frames stay marked.
func (d *DropoutRepair) isClean(ch, frame int) bool {
	if !d.frameAvailable(frame) {
		return false
	}
	return !d.isMarked(ch, frame)
}

func (d *DropoutRepair) isMarked(ch, frame int) bool {
	ms := d.marks[ch]
	i := sort.Search(len(ms), func(i int) bool { return ms[i].end > frame })
	return i < len(ms) && ms[i].start <= frame && frame < ms[i].end
}

// fitAR4 fits a fourth-order causal autoregressive model
//
//	x[n] = a0*x[n-1] + a1*x[n-2] + a2*x[n-3] + a3*x[n-4]
//
// by regularized autocorrelation normal equations. r[k] is the biased
// autocorrelation of the whole 24-sample window, the Toeplitz matrix holds
// r[|i-j|] and the right-hand side holds r[1..4]. The regularization factor is
// r0*1e-6 + 1e-12 applied to the diagonal.
func fitAR4(x []float64) (coeff [dropoutOrder]float64, ok bool) {
	for _, v := range x {
		if !isFinite(v) {
			return coeff, false
		}
	}

	var r [dropoutOrder + 1]float64
	for k := 0; k <= dropoutOrder; k++ {
		sum := 0.0
		for n := 0; n+k < len(x); n++ {
			sum += x[n] * x[n+k]
		}
		r[k] = sum
	}

	r0 := r[0]
	if !isFinite(r0) {
		return coeff, false
	}
	// At r0 == 0 the window is identically zero; regularization still leaves a
	// non-singular diagonal and the fit yields zero coefficients, i.e. a valid
	// predictor of silence.
	lambda := r0*1e-6 + 1e-12

	var aug [dropoutOrder][dropoutOrder + 1]float64
	for i := 0; i < dropoutOrder; i++ {
		for j := 0; j < dropoutOrder; j++ {
			aug[i][j] = r[absInt(i-j)]
		}
		aug[i][i] += lambda
		aug[i][dropoutOrder] = r[i+1]
	}
	for col := 0; col < dropoutOrder; col++ {
		pivot := col
		for row := col + 1; row < dropoutOrder; row++ {
			if math.Abs(aug[row][col]) > math.Abs(aug[pivot][col]) {
				pivot = row
			}
		}
		if pivot != col {
			aug[pivot], aug[col] = aug[col], aug[pivot]
		}
		pv := aug[col][col]
		if !isFinite(pv) || pv == 0 {
			return coeff, false
		}
		for row := 0; row < dropoutOrder; row++ {
			if row == col {
				continue
			}
			factor := aug[row][col] / pv
			if !isFinite(factor) {
				return coeff, false
			}
			for j := col; j <= dropoutOrder; j++ {
				aug[row][j] -= factor * aug[col][j]
			}
		}
	}
	for i := 0; i < dropoutOrder; i++ {
		v := aug[i][dropoutOrder] / aug[i][i]
		if !isFinite(v) {
			return coeff, false
		}
		coeff[i] = v
	}
	return coeff, true
}

// polesInsideUnitCircle reports whether every pole of the AR(4) model, i.e.
// every root of z^4 - a0*z^3 - a1*z^2 - a2*z - a3, lies strictly inside the
// unit circle, using the recursive Jury (Schur-Cohn) reduction.
func polesInsideUnitCircle(a [dropoutOrder]float64) bool {
	// Coefficients in ascending powers of z.
	coeff := []float64{-a[3], -a[2], -a[1], -a[0], 1.0}
	for len(coeff) > 1 {
		n := len(coeff) - 1
		leading := coeff[n]
		constant := coeff[0]
		if !isFinite(leading) || !isFinite(constant) || leading == 0 {
			return false
		}
		// Strict inequality: poles must be strictly inside the circle.
		if math.Abs(constant) >= math.Abs(leading) {
			return false
		}
		next := make([]float64, n)
		for k := 1; k <= n; k++ {
			next[k-1] = leading*coeff[k] - constant*coeff[n-k]
		}
		coeff = next
	}
	return isFinite(coeff[0]) && coeff[0] != 0
}

func isFinite(v float64) bool {
	return !math.IsNaN(v) && !math.IsInf(v, 0)
}

func absInt(i int) int {
	if i < 0 {
		return -i
	}
	return i
}
