package metrics

import (
	"math"
	"math/bits"
	"math/rand"
	"sort"
	"sync"
	"sync/atomic"
	"time"
)

// decayRescaleAt bounds the product alpha * logicalAge between rescalings.
// exp(600) is still comfortably inside the float64 range even after dividing by
// the smallest random number a uint53 draw can produce, so priorities can
// never overflow to +Inf (which would freeze the reservoir) and, after the
// normalization in rescale, never underflow en masse either.
const decayRescaleAt = 600.0

// Samples maintain a statistically-significant selection of values from
// a stream.
type Sample interface {
	Clear()
	Count() int64
	Max() int64
	Mean() float64
	Min() int64
	Percentile(float64) float64
	Percentiles([]float64) []float64
	Size() int
	Snapshot() Sample
	StdDev() float64
	Sum() int64
	Update(int64)
	Values() []int64
	Variance() float64
}

// ExpDecaySample is an exponentially-decaying sample using a forward-decaying
// priority reservoir.  See Cormode et al's "Forward Decay: A Practical Time
// Decay Model for Streaming Systems".
//
// <http://dimacs.rutgers.edu/~graham/pubs/papers/fwddecay.pdf>
//
// Time is measured in logical (event) time rather than wall-clock time: the
// clock advances one logical second per reservoirSize observations.  A gap
// with no traffic therefore contributes no elapsed time, so an idle weekend or
// a single cold-start request cannot freeze or poison the reservoir, and the
// distribution of the most recent observations is the same at low and high
// QPS.  alpha keeps its per-(logical)-second meaning: the relative weight of
// an observation k events old is exp(-alpha*k/reservoirSize).
type ExpDecaySample struct {
	alpha         float64
	weightStep    float64
	invSize       float64
	reservoirSize int

	mutex       sync.Mutex
	count       int64
	epochEvents int64
	curWeight   float64
	entries     []decayEntry
	rng         pcg64
}

// decayEntry is one reservoir slot: an A-Res priority together with the
// observed value.  The slice is kept as a min-heap ordered by priority.
type decayEntry struct {
	priority float64
	value    int64
}

// Sequence mixed into the RNG seed so samples constructed in the same
// nanosecond still get independent streams.
var expDecaySeedSeq uint64

// NewExpDecaySample constructs a new exponentially-decaying sample with the
// given reservoir size and alpha.
func NewExpDecaySample(reservoirSize int, alpha float64) Sample {
	if UseNilMetrics {
		return NilSample{}
	}
	seed := uint64(time.Now().UnixNano()) +
		atomic.AddUint64(&expDecaySeedSeq, 1)*0x9e3779b97f4a7c15
	return newExpDecaySampleSeeded(reservoirSize, alpha, seed)
}

// newExpDecaySampleSeeded constructs a sample with a fixed RNG seed.  It
// exists for deterministic tests; production code uses NewExpDecaySample.
func newExpDecaySampleSeeded(reservoirSize int, alpha float64, seed uint64) *ExpDecaySample {
	invSize := 1.0 / float64(reservoirSize)
	s := &ExpDecaySample{
		alpha:         alpha,
		weightStep:    math.Exp(alpha * invSize),
		invSize:       invSize,
		reservoirSize: reservoirSize,
		curWeight:     1,
		entries:       make([]decayEntry, 0, reservoirSize),
		rng:           newPCG64(seed),
	}
	return s
}

// Clear clears all samples.
func (s *ExpDecaySample) Clear() {
	s.mutex.Lock()
	defer s.mutex.Unlock()
	s.count = 0
	s.epochEvents = 0
	s.curWeight = 1
	s.entries = s.entries[:0]
}

// Count returns the number of samples recorded, which may exceed the
// reservoir size.
func (s *ExpDecaySample) Count() int64 {
	s.mutex.Lock()
	defer s.mutex.Unlock()
	return s.count
}

// Max returns the maximum value in the sample, which may not be the maximum
// value ever to be part of the sample.
func (s *ExpDecaySample) Max() int64 {
	return SampleMax(s.Values())
}

// Mean returns the mean of the values in the sample.
func (s *ExpDecaySample) Mean() float64 {
	return SampleMean(s.Values())
}

// Min returns the minimum value in the sample, which may not be the minimum
// value ever to be part of the sample.
func (s *ExpDecaySample) Min() int64 {
	return SampleMin(s.Values())
}

// Percentile returns an arbitrary percentile of values in the sample.
func (s *ExpDecaySample) Percentile(p float64) float64 {
	return SamplePercentile(s.Values(), p)
}

// Percentiles returns a slice of arbitrary percentiles of values in the
// sample.
func (s *ExpDecaySample) Percentiles(ps []float64) []float64 {
	return SamplePercentiles(s.Values(), ps)
}

// Size returns the size of the sample, which is at most the reservoir size.
func (s *ExpDecaySample) Size() int {
	s.mutex.Lock()
	defer s.mutex.Unlock()
	return len(s.entries)
}

// Snapshot returns a read-only copy of the sample.
func (s *ExpDecaySample) Snapshot() Sample {
	s.mutex.Lock()
	defer s.mutex.Unlock()
	values := make([]int64, len(s.entries))
	for i, e := range s.entries {
		values[i] = e.value
	}
	return &SampleSnapshot{
		count:  s.count,
		values: values,
	}
}

// StdDev returns the standard deviation of the values in the sample.
func (s *ExpDecaySample) StdDev() float64 {
	return SampleStdDev(s.Values())
}

// Sum returns the sum of the values in the sample.
func (s *ExpDecaySample) Sum() int64 {
	return SampleSum(s.Values())
}

// Update samples a new value.
func (s *ExpDecaySample) Update(v int64) {
	s.observe(v)
}

// Values returns a copy of the values in the sample.
func (s *ExpDecaySample) Values() []int64 {
	s.mutex.Lock()
	defer s.mutex.Unlock()
	values := make([]int64, len(s.entries))
	for i, e := range s.entries {
		values[i] = e.value
	}
	return values
}

// Variance returns the variance of the values in the sample.
func (s *ExpDecaySample) Variance() float64 {
	return SampleVariance(s.Values())
}

// update samples a new value at a particular timestamp.  The timestamp is kept
// for API compatibility; decay is driven by the logical (event) clock, so the
// wall-clock spacing of observations does not affect the result.
func (s *ExpDecaySample) update(_ time.Time, v int64) {
	s.observe(v)
}

// observe is the allocation-free hot path shared by Update and update.
func (s *ExpDecaySample) observe(v int64) {
	s.mutex.Lock()
	defer s.mutex.Unlock()
	s.count++

	if len(s.entries) == 0 {
		// First observation of a fresh reservoir anchors the epoch.
		s.epochEvents = 1
		s.curWeight = 1
		s.heapPush(decayEntry{priority: 1 / s.rng.float64(), value: v})
		return
	}

	s.epochEvents++
	if s.alpha*float64(s.epochEvents)*s.invSize >= decayRescaleAt {
		s.rescale()
	} else {
		s.curWeight *= s.weightStep
	}

	if len(s.entries) < s.reservoirSize {
		s.heapPush(decayEntry{priority: s.curWeight / s.rng.float64(), value: v})
		return
	}

	// The reservoir is full: replace the smallest priority (the heap root)
	// when the new observation's A-Res priority is larger.  Generating u
	// first makes the common "keep" case a single random draw plus a compare.
	u := s.rng.float64()
	if p := s.curWeight / u; p > s.entries[0].priority {
		s.heapReplaceRoot(decayEntry{priority: p, value: v})
	}
}

// rescale normalizes every priority so that the most recent observation has
// weight 1 and restarts the logical epoch.  Multiplying all priorities by the
// same factor leaves every comparison, and therefore the heap order and the
// contents of the reservoir, unchanged.
func (s *ExpDecaySample) rescale() {
	f := 1.0 / s.curWeight
	for i := range s.entries {
		s.entries[i].priority *= f
	}
	s.curWeight = 1
	s.epochEvents = 1
}

// heapPush appends an entry and sifts it up.  The heap is a min-heap ordered
// by priority.
func (s *ExpDecaySample) heapPush(e decayEntry) {
	h := s.entries
	h = append(h, e)
	s.entries = h
	j := len(h) - 1
	for {
		i := (j - 1) / 2 // parent
		if i == j || !(h[j].priority < h[i].priority) {
			break
		}
		h[i], h[j] = h[j], h[i]
		j = i
	}
}

// heapReplaceRoot overwrites the minimum entry and restores the heap order
// with one sift-down, avoiding the pop-then-push pair of sift operations.
func (s *ExpDecaySample) heapReplaceRoot(e decayEntry) {
	h := s.entries
	h[0] = e
	n := len(h)
	i := 0
	for {
		j1 := 2*i + 1
		if j1 >= n || j1 < 0 { // j1 < 0 after int overflow
			break
		}
		j := j1 // left child
		if j2 := j1 + 1; j2 < n && !(h[j1].priority < h[j2].priority) {
			j = j2 // = 2*i + 2  // right child
		}
		if !(h[j].priority < h[i].priority) {
			break
		}
		h[i], h[j] = h[j], h[i]
		i = j
	}
}

// pcg64 is a self-contained PCG-XSH-RR random source.  Unlike the global
// math/rand source it needs no lock and carries no per-call interface overhead,
// which keeps Sample.Update allocation-free on the hot path.
type pcg64 struct {
	state uint64
	inc   uint64
}

func newPCG64(seed uint64) pcg64 {
	p := pcg64{inc: 1442695040888963407 | 1}
	p.uint32()
	p.state += seed
	p.uint32()
	return p
}

func (p *pcg64) uint32() uint32 {
	old := p.state
	p.state = old*6364136223846793005 + p.inc
	xorshifted := uint32(((old >> 18) ^ old) >> 27)
	rot := uint(old >> 59)
	return bits.RotateLeft32(xorshifted, -int(rot))
}

func (p *pcg64) uint64() uint64 {
	return uint64(p.uint32())<<32 | uint64(p.uint32())
}

// float64 returns a uniformly distributed number in (0, 1].  Mapping the zero
// draw onto the smallest positive step of the underlying uint53 conversion
// (rather than a denormal) keeps 1/u bounded, so an A-Res priority can never
// become +Inf and pin a reservoir slot forever.
func (p *pcg64) float64() float64 {
	return float64((p.uint64()>>11)+1) / float64(1<<53)
}

// NilSample is a no-op Sample.
type NilSample struct{}

// Clear is a no-op.
func (NilSample) Clear() {}

// Count is a no-op.
func (NilSample) Count() int64 { return 0 }

// Max is a no-op.
func (NilSample) Max() int64 { return 0 }

// Mean is a no-op.
func (NilSample) Mean() float64 { return 0.0 }

// Min is a no-op.
func (NilSample) Min() int64 { return 0 }

// Percentile is a no-op.
func (NilSample) Percentile(p float64) float64 { return 0.0 }

// Percentiles is a no-op.
func (NilSample) Percentiles(ps []float64) []float64 {
	return make([]float64, len(ps))
}

// Size is a no-op.
func (NilSample) Size() int { return 0 }

// Sample is a no-op.
func (NilSample) Snapshot() Sample { return NilSample{} }

// StdDev is a no-op.
func (NilSample) StdDev() float64 { return 0.0 }

// Sum is a no-op.
func (NilSample) Sum() int64 { return 0 }

// Update is a no-op.
func (NilSample) Update(v int64) {}

// Values is a no-op.
func (NilSample) Values() []int64 { return []int64{} }

// Variance is a no-op.
func (NilSample) Variance() float64 { return 0.0 }

// SampleMax returns the maximum value of the slice of int64.
func SampleMax(values []int64) int64 {
	if 0 == len(values) {
		return 0
	}
	var max int64 = math.MinInt64
	for _, v := range values {
		if max < v {
			max = v
		}
	}
	return max
}

// SampleMean returns the mean value of the slice of int64.
func SampleMean(values []int64) float64 {
	if 0 == len(values) {
		return 0.0
	}
	return float64(SampleSum(values)) / float64(len(values))
}

// SampleMin returns the minimum value of the slice of int64.
func SampleMin(values []int64) int64 {
	if 0 == len(values) {
		return 0
	}
	var min int64 = math.MaxInt64
	for _, v := range values {
		if min > v {
			min = v
		}
	}
	return min
}

// SamplePercentiles returns an arbitrary percentile of the slice of int64.
func SamplePercentile(values int64Slice, p float64) float64 {
	return SamplePercentiles(values, []float64{p})[0]
}

// SamplePercentiles returns a slice of arbitrary percentiles of the slice of
// int64.
func SamplePercentiles(values int64Slice, ps []float64) []float64 {
	scores := make([]float64, len(ps))
	size := len(values)
	if size > 0 {
		sort.Sort(values)
		for i, p := range ps {
			pos := p * float64(size+1)
			if pos < 1.0 {
				scores[i] = float64(values[0])
			} else if pos >= float64(size) {
				scores[i] = float64(values[size-1])
			} else {
				lower := float64(values[int(pos)-1])
				upper := float64(values[int(pos)])
				scores[i] = lower + (pos-math.Floor(pos))*(upper-lower)
			}
		}
	}
	return scores
}

// SampleSnapshot is a read-only copy of another Sample.
type SampleSnapshot struct {
	count  int64
	values []int64
}

func NewSampleSnapshot(count int64, values []int64) *SampleSnapshot {
	return &SampleSnapshot{
		count:  count,
		values: values,
	}
}

// Clear panics.
func (*SampleSnapshot) Clear() {
	panic("Clear called on a SampleSnapshot")
}

// Count returns the count of inputs at the time the snapshot was taken.
func (s *SampleSnapshot) Count() int64 { return s.count }

// Max returns the maximal value at the time the snapshot was taken.
func (s *SampleSnapshot) Max() int64 { return SampleMax(s.values) }

// Mean returns the mean value at the time the snapshot was taken.
func (s *SampleSnapshot) Mean() float64 { return SampleMean(s.values) }

// Min returns the minimal value at the time the snapshot was taken.
func (s *SampleSnapshot) Min() int64 { return SampleMin(s.values) }

// Percentile returns an arbitrary percentile of values at the time the
// snapshot was taken.
func (s *SampleSnapshot) Percentile(p float64) float64 {
	return SamplePercentile(s.values, p)
}

// Percentiles returns a slice of arbitrary percentiles of values at the time
// the snapshot was taken.
func (s *SampleSnapshot) Percentiles(ps []float64) []float64 {
	return SamplePercentiles(s.values, ps)
}

// Size returns the size of the sample at the time the snapshot was taken.
func (s *SampleSnapshot) Size() int { return len(s.values) }

// Snapshot returns the snapshot.
func (s *SampleSnapshot) Snapshot() Sample { return s }

// StdDev returns the standard deviation of values at the time the snapshot was
// taken.
func (s *SampleSnapshot) StdDev() float64 { return SampleStdDev(s.values) }

// Sum returns the sum of values at the time the snapshot was taken.
func (s *SampleSnapshot) Sum() int64 { return SampleSum(s.values) }

// Update panics.
func (*SampleSnapshot) Update(int64) {
	panic("Update called on a SampleSnapshot")
}

// Values returns a copy of the values in the sample.
func (s *SampleSnapshot) Values() []int64 {
	values := make([]int64, len(s.values))
	copy(values, s.values)
	return values
}

// Variance returns the variance of values at the time the snapshot was taken.
func (s *SampleSnapshot) Variance() float64 { return SampleVariance(s.values) }

// SampleStdDev returns the standard deviation of the slice of int64.
func SampleStdDev(values []int64) float64 {
	return math.Sqrt(SampleVariance(values))
}

// SampleSum returns the sum of the slice of int64.
func SampleSum(values []int64) int64 {
	var sum int64
	for _, v := range values {
		sum += v
	}
	return sum
}

// SampleVariance returns the variance of the slice of int64.
func SampleVariance(values []int64) float64 {
	if 0 == len(values) {
		return 0.0
	}
	m := SampleMean(values)
	var sum float64
	for _, v := range values {
		d := float64(v) - m
		sum += d * d
	}
	return sum / float64(len(values))
}

// A uniform sample using Vitter's Algorithm R.
//
// <http://www.cs.umd.edu/~samir/498/vitter.pdf>
type UniformSample struct {
	count         int64
	mutex         sync.Mutex
	reservoirSize int
	values        []int64
}

// NewUniformSample constructs a new uniform sample with the given reservoir
// size.
func NewUniformSample(reservoirSize int) Sample {
	if UseNilMetrics {
		return NilSample{}
	}
	return &UniformSample{
		reservoirSize: reservoirSize,
		values:        make([]int64, 0, reservoirSize),
	}
}

// Clear clears all samples.
func (s *UniformSample) Clear() {
	s.mutex.Lock()
	defer s.mutex.Unlock()
	s.count = 0
	s.values = make([]int64, 0, s.reservoirSize)
}

// Count returns the number of samples recorded, which may exceed the
// reservoir size.
func (s *UniformSample) Count() int64 {
	s.mutex.Lock()
	defer s.mutex.Unlock()
	return s.count
}

// Max returns the maximum value in the sample, which may not be the maximum
// value ever to be part of the sample.
func (s *UniformSample) Max() int64 {
	s.mutex.Lock()
	defer s.mutex.Unlock()
	return SampleMax(s.values)
}

// Mean returns the mean of the values in the sample.
func (s *UniformSample) Mean() float64 {
	s.mutex.Lock()
	defer s.mutex.Unlock()
	return SampleMean(s.values)
}

// Min returns the minimum value in the sample, which may not be the minimum
// value ever to be part of the sample.
func (s *UniformSample) Min() int64 {
	s.mutex.Lock()
	defer s.mutex.Unlock()
	return SampleMin(s.values)
}

// Percentile returns an arbitrary percentile of values in the sample.
func (s *UniformSample) Percentile(p float64) float64 {
	s.mutex.Lock()
	defer s.mutex.Unlock()
	return SamplePercentile(s.values, p)
}

// Percentiles returns a slice of arbitrary percentiles of values in the
// sample.
func (s *UniformSample) Percentiles(ps []float64) []float64 {
	s.mutex.Lock()
	defer s.mutex.Unlock()
	return SamplePercentiles(s.values, ps)
}

// Size returns the size of the sample, which is at most the reservoir size.
func (s *UniformSample) Size() int {
	s.mutex.Lock()
	defer s.mutex.Unlock()
	return len(s.values)
}

// Snapshot returns a read-only copy of the sample.
func (s *UniformSample) Snapshot() Sample {
	s.mutex.Lock()
	defer s.mutex.Unlock()
	values := make([]int64, len(s.values))
	copy(values, s.values)
	return &SampleSnapshot{
		count:  s.count,
		values: values,
	}
}

// StdDev returns the standard deviation of the values in the sample.
func (s *UniformSample) StdDev() float64 {
	s.mutex.Lock()
	defer s.mutex.Unlock()
	return SampleStdDev(s.values)
}

// Sum returns the sum of the values in the sample.
func (s *UniformSample) Sum() int64 {
	s.mutex.Lock()
	defer s.mutex.Unlock()
	return SampleSum(s.values)
}

// Update samples a new value.
func (s *UniformSample) Update(v int64) {
	s.mutex.Lock()
	defer s.mutex.Unlock()
	s.count++
	if len(s.values) < s.reservoirSize {
		s.values = append(s.values, v)
	} else {
		r := rand.Int63n(s.count)
		if r < int64(len(s.values)) {
			s.values[int(r)] = v
		}
	}
}

// Values returns a copy of the values in the sample.
func (s *UniformSample) Values() []int64 {
	s.mutex.Lock()
	defer s.mutex.Unlock()
	values := make([]int64, len(s.values))
	copy(values, s.values)
	return values
}

// Variance returns the variance of the values in the sample.
func (s *UniformSample) Variance() float64 {
	s.mutex.Lock()
	defer s.mutex.Unlock()
	return SampleVariance(s.values)
}

type int64Slice []int64

func (p int64Slice) Len() int           { return len(p) }
func (p int64Slice) Less(i, j int) bool { return p[i] < p[j] }
func (p int64Slice) Swap(i, j int)      { p[i], p[j] = p[j], p[i] }
