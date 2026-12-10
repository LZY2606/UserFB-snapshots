// Copyright IBM Corp. 2013, 2025
// SPDX-License-Identifier: MIT

package metrics

import (
	"fmt"
	"maps"
	"math"
	"net/url"
	"sync"
	"time"
)

// InmemSink provides a MetricSink that does in-memory aggregation
// without sending metrics over a network. It can be embedded within
// an application to provide profiling information.
type InmemSink struct {
	// How long is each aggregation interval
	interval time.Duration

	// Retain controls how many metrics interval we keep
	retain time.Duration

	// maxIntervals is the maximum length of intervals.
	// It is retain / interval.
	maxIntervals int

	// intervals is a slice of the retained intervals
	intervals    []*IntervalMetrics
	intervalLock sync.RWMutex

	rateDenom float64
}

// IntervalMetrics stores the aggregated metrics
// for a specific interval
type IntervalMetrics struct {
	sync.RWMutex

	// The start time of the interval
	Interval time.Time

	// Gauges maps the key to the last set value
	Gauges map[string]GaugeValue

	// PrecisionGauges maps the key to the last set value
	PrecisionGauges map[string]PrecisionGaugeValue

	// Points maps the string to the list of emitted values
	// from EmitKey
	Points map[string][]float32

	// Counters maps the string key to a sum of the counter
	// values
	Counters map[string]SampledValue

	// Samples maps the key to an AggregateSample,
	// which has the rolled up view of a sample
	Samples map[string]SampledValue

	// done is closed when this interval has ended, and a new IntervalMetrics
	// has been created to receive any future metrics.
	done chan struct{}
}

// NewIntervalMetrics creates a new IntervalMetrics for a given interval
func NewIntervalMetrics(intv time.Time) *IntervalMetrics {
	return &IntervalMetrics{
		Interval:        intv,
		Gauges:          make(map[string]GaugeValue),
		PrecisionGauges: make(map[string]PrecisionGaugeValue),
		Points:          make(map[string][]float32),
		Counters:        make(map[string]SampledValue),
		Samples:         make(map[string]SampledValue),
		done:            make(chan struct{}),
	}
}

// AggregateSample is used to hold aggregate metrics
// about a sample
type AggregateSample struct {
	Count       int       // The count of emitted pairs
	Rate        float64   // The values rate per time unit (usually 1 second)
	Sum         float64   // The sum of values
	SumSq       float64   `json:"-"` // The sum of squared values
	Min         float64   // Minimum value
	Max         float64   // Maximum value
	LastUpdated time.Time `json:"-"` // When value was last updated

	// mean and m2 drive a numerically stable Welford online update so that
	// Stddev stays accurate when the mean is many orders of magnitude larger
	// than the spread. They are kept alongside Sum/SumSq, whose accumulation
	// is unchanged for backwards compatibility.
	mean float64 `json:"-"`
	m2   float64 `json:"-"`
}

// Computes a Stddev of the values (sample standard deviation, using the
// Bessel-corrected n-1 denominator). It is derived from the Welford
// accumulator, so it matches a recomputation over the original values even
// when the mean dwarfs the spread, instead of suffering cancellation from
// subtracting two large sums of squares.
func (a *AggregateSample) Stddev() float64 {
	if a.Count < 2 {
		return 0
	}
	return math.Sqrt(a.m2 / float64(a.Count-1))
}

// Computes a mean of the values
func (a *AggregateSample) Mean() float64 {
	if a.Count == 0 {
		return 0
	}
	return a.Sum / float64(a.Count)
}

// Ingest is used to update a sample
func (a *AggregateSample) Ingest(v float64, rateDenom float64) {
	a.Count++
	a.Sum += v
	a.SumSq += (v * v)
	if v < a.Min || a.Count == 1 {
		a.Min = v
	}
	if v > a.Max || a.Count == 1 {
		a.Max = v
	}
	// Welford's online algorithm for mean and squared deviation.
	delta := v - a.mean
	a.mean += delta / float64(a.Count)
	a.m2 += delta * (v - a.mean)
	a.Rate = float64(a.Sum) / rateDenom
	a.LastUpdated = time.Now()
}

func (a *AggregateSample) String() string {
	if a.Count == 0 {
		return "Count: 0"
	} else if a.Stddev() == 0 {
		return fmt.Sprintf("Count: %d Sum: %0.3f LastUpdated: %s", a.Count, a.Sum, a.LastUpdated)
	} else {
		return fmt.Sprintf("Count: %d Min: %0.3f Mean: %0.3f Max: %0.3f Stddev: %0.3f Sum: %0.3f LastUpdated: %s",
			a.Count, a.Min, a.Mean(), a.Max, a.Stddev(), a.Sum, a.LastUpdated)
	}
}

// NewInmemSinkFromURL creates an InmemSink from a URL. It is used
// (and tested) from NewMetricSinkFromURL.
func NewInmemSinkFromURL(u *url.URL) (MetricSink, error) {
	params := u.Query()

	interval, err := time.ParseDuration(params.Get("interval"))
	if err != nil {
		return nil, fmt.Errorf("bad 'interval' param: %s", err)
	}

	retain, err := time.ParseDuration(params.Get("retain"))
	if err != nil {
		return nil, fmt.Errorf("bad 'retain' param: %s", err)
	}

	return NewInmemSink(interval, retain), nil
}

// NewInmemSink is used to construct a new in-memory sink.
// Uses an aggregation interval and maximum retention period.
func NewInmemSink(interval, retain time.Duration) *InmemSink {
	rateTimeUnit := time.Second
	i := &InmemSink{
		interval:     interval,
		retain:       retain,
		maxIntervals: int(retain / interval),
		rateDenom:    float64(interval.Nanoseconds()) / float64(rateTimeUnit.Nanoseconds()),
	}
	i.intervals = make([]*IntervalMetrics, 0, i.maxIntervals)
	return i
}

func (i *InmemSink) SetGauge(key []string, val float32) {
	i.SetGaugeWithLabels(key, val, nil)
}

func (i *InmemSink) SetGaugeWithLabels(key []string, val float32, labels []Label) {
	b := i.flattenKeyLabels(key, labels)
	intv := i.getInterval()

	intv.Lock()
	defer intv.Unlock()
	defer keyBufPool.Put(b)

	// string(b.key) as a direct map index does not allocate, so updating an
	// existing gauge is allocation-free.
	gv, ok := intv.Gauges[string(b.key)]
	if !ok {
		k, name := persistKey(b)
		intv.Gauges[k] = GaugeValue{Name: name, Value: val, Labels: cloneLabels(labels)}
		return
	}
	gv.Value = val
	intv.Gauges[string(b.key)] = gv
}

func (i *InmemSink) SetPrecisionGauge(key []string, val float64) {
	i.SetPrecisionGaugeWithLabels(key, val, nil)
}

func (i *InmemSink) SetPrecisionGaugeWithLabels(key []string, val float64, labels []Label) {
	b := i.flattenKeyLabels(key, labels)
	intv := i.getInterval()

	intv.Lock()
	defer intv.Unlock()
	defer keyBufPool.Put(b)

	gv, ok := intv.PrecisionGauges[string(b.key)]
	if !ok {
		k, name := persistKey(b)
		intv.PrecisionGauges[k] = PrecisionGaugeValue{Name: name, Value: val, Labels: cloneLabels(labels)}
		return
	}
	gv.Value = val
	intv.PrecisionGauges[string(b.key)] = gv
}

func (i *InmemSink) EmitKey(key []string, val float32) {
	b := i.flattenKey(key)
	intv := i.getInterval()

	intv.Lock()
	defer intv.Unlock()
	defer keyBufPool.Put(b)

	vals := intv.Points[string(b.key)]
	intv.Points[string(b.key)] = append(vals, val)
}

func (i *InmemSink) IncrCounter(key []string, val float32) {
	i.IncrCounterWithLabels(key, val, nil)
}

func (i *InmemSink) IncrCounterWithLabels(key []string, val float32, labels []Label) {
	b := i.flattenKeyLabels(key, labels)
	intv := i.getInterval()

	intv.Lock()
	defer intv.Unlock()
	defer keyBufPool.Put(b)

	agg, ok := intv.Counters[string(b.key)]
	if !ok {
		k, name := persistKey(b)
		agg = SampledValue{
			Name:            name,
			AggregateSample: &AggregateSample{},
			Labels:          cloneLabels(labels),
		}
		intv.Counters[k] = agg
	}
	agg.Ingest(float64(val), i.rateDenom)
}

func (i *InmemSink) AddSample(key []string, val float32) {
	i.AddSampleWithLabels(key, val, nil)
}

func (i *InmemSink) AddSampleWithLabels(key []string, val float32, labels []Label) {
	b := i.flattenKeyLabels(key, labels)
	intv := i.getInterval()

	intv.Lock()
	defer intv.Unlock()
	defer keyBufPool.Put(b)

	agg, ok := intv.Samples[string(b.key)]
	if !ok {
		k, name := persistKey(b)
		agg = SampledValue{
			Name:            name,
			AggregateSample: &AggregateSample{},
			Labels:          cloneLabels(labels),
		}
		intv.Samples[k] = agg
	}
	agg.Ingest(float64(val), i.rateDenom)
}

// Data is used to retrieve all the aggregated metrics
// The metric for the current interval is a snapshot
// Intervals may be in use, and a read lock should be acquired
func (i *InmemSink) Data() []*IntervalMetrics {
	// Get the current interval, forces creation
	i.getInterval()

	i.intervalLock.RLock()
	defer i.intervalLock.RUnlock()

	n := len(i.intervals)
	intervals := make([]*IntervalMetrics, n)

	copy(intervals[:n-1], i.intervals[:n-1])

	// make its own copy for current interval
	current := i.intervals[n-1]
	current.RLock()
	intervals[n-1] = current.deepCopy()
	current.RUnlock()

	return intervals
}

// getInterval returns the current interval. A new interval is created if no
// previous interval exists, or if the current time is beyond the window for the
// current interval.
func (i *InmemSink) getInterval() *IntervalMetrics {
	intv := time.Now().Truncate(i.interval)

	// Attempt to return the existing interval first, because it only requires
	// a read lock.
	i.intervalLock.RLock()
	n := len(i.intervals)
	if n > 0 && i.intervals[n-1].Interval.Equal(intv) {
		defer i.intervalLock.RUnlock()
		return i.intervals[n-1]
	}
	i.intervalLock.RUnlock()

	i.intervalLock.Lock()
	defer i.intervalLock.Unlock()

	// Re-check for an existing interval now that the lock is re-acquired.
	n = len(i.intervals)
	if n > 0 && i.intervals[n-1].Interval.Equal(intv) {
		return i.intervals[n-1]
	}

	current := NewIntervalMetrics(intv)
	i.intervals = append(i.intervals, current)
	if n > 0 {
		close(i.intervals[n-1].done)
	}

	n++
	// Prune old intervals if the count exceeds the max.
	if n >= i.maxIntervals {
		copy(i.intervals[0:], i.intervals[n-i.maxIntervals:])
		i.intervals = i.intervals[:i.maxIntervals]
	}
	return current
}

// keyBufPool reuses the scratch buffers used while flattening metric keys so
// that recording a sample does not allocate on the hot path.
var keyBufPool = sync.Pool{
	New: func() any { return new(keyBuf) },
}

type keyBuf struct {
	// key accumulates the flattened, space-stripped metric key.
	key []byte
	// name tracks the length of key up to (but not including) any labels, so
	// the label-free name can be returned without a second allocation.
	name int
}

// write appends s with every space replaced by an underscore.
func (b *keyBuf) write(s string) {
	for i := 0; i < len(s); i++ {
		c := s[i]
		if c == ' ' {
			c = '_'
		}
		b.key = append(b.key, c)
	}
}

// flattenKey builds the flattened, space-stripped metric key (without labels)
// into a pooled scratch buffer. The buffer must be returned to keyBufPool once
// the caller has finished with it.
func (i *InmemSink) flattenKey(parts []string) *keyBuf {
	b := keyBufPool.Get().(*keyBuf)
	b.key = b.key[:0]
	for idx, p := range parts {
		if idx > 0 {
			b.key = append(b.key, '.')
		}
		b.write(p)
	}
	b.name = len(b.key)
	return b
}

// flattenKeyLabels builds the flattened metric key followed by its
// ";name=value" labels, with spaces stripped, into a pooled scratch buffer.
// b.name records where the label-free name ends. The buffer must be returned
// to keyBufPool once the caller has finished with it.
func (i *InmemSink) flattenKeyLabels(parts []string, labels []Label) *keyBuf {
	b := keyBufPool.Get().(*keyBuf)
	b.key = b.key[:0]
	for idx, p := range parts {
		if idx > 0 {
			b.key = append(b.key, '.')
		}
		b.write(p)
	}
	b.name = len(b.key)
	for _, label := range labels {
		b.key = append(b.key, ';')
		b.write(label.Name)
		b.key = append(b.key, '=')
		b.write(label.Value)
	}
	return b
}

// persistKey materializes owning strings for a metric key that is being stored
// for the first time. The returned key and name do not reference the pooled
// scratch buffer.
func persistKey(b *keyBuf) (key, name string) {
	return string(b.key), string(b.key[:b.name])
}

// cloneLabels returns a private copy of labels so later reuse or mutation of
// the caller's slice cannot change the labels already recorded by the sink.
// A nil input returns nil, preserving the unlabeled representation.
func cloneLabels(labels []Label) []Label {
	if labels == nil {
		return nil
	}
	out := make([]Label, len(labels))
	copy(out, labels)
	return out
}

func (intv *IntervalMetrics) deepCopy() *IntervalMetrics {
	c := IntervalMetrics{
		Interval:        intv.Interval,
		Gauges:          make(map[string]GaugeValue, len(intv.Gauges)),
		PrecisionGauges: make(map[string]PrecisionGaugeValue, len(intv.PrecisionGauges)),
		Points:          make(map[string][]float32, len(intv.Points)),
		Counters:        make(map[string]SampledValue, len(intv.Counters)),
		Samples:         make(map[string]SampledValue, len(intv.Samples)),
		done:            make(chan struct{}),
	}

	maps.Copy(c.Gauges, intv.Gauges)
	maps.Copy(c.PrecisionGauges, intv.PrecisionGauges)
	// saved values will be not change, just copy its link
	maps.Copy(c.Points, intv.Points)

	for k, v := range intv.Counters {
		c.Counters[k] = v.deepCopy()
	}
	for k, v := range intv.Samples {
		c.Samples[k] = v.deepCopy()
	}

	return &c
}
