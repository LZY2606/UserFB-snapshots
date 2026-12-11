// Copyright IBM Corp. 2013, 2025
// SPDX-License-Identifier: MIT

package metrics

import (
	"bytes"
	"fmt"
	"maps"
	"math"
	"net/url"
	"strings"
	"sync"
	"time"
)

var spaceReplacer = strings.NewReplacer(" ", "_")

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

	// Running mean and sum of squared deviations (Welford's algorithm). These
	// give a variance estimate that does not suffer from the catastrophic
	// cancellation of the SumSq-based formula when the mean is much larger than
	// the spread. They are only meaningful once Ingest has been called; samples
	// built manually fall back to the SumSq formula below.
	mean     float64
	m2       float64
	ingested bool
}

// Computes a Stddev of the values
func (a *AggregateSample) Stddev() float64 {
	if a.ingested {
		if a.Count < 2 {
			return 0
		}
		// Welford's M2 accumulates non-negative terms, so it is never
		// meaningfully negative. Clamp defensively against rounding.
		m2 := a.m2
		if m2 < 0 {
			m2 = 0
		}
		return math.Sqrt(m2 / float64(a.Count-1))
	}

	// Fallback for samples assembled by hand rather than through Ingest.
	num := (float64(a.Count) * a.SumSq) - (a.Sum * a.Sum)
	div := float64(a.Count * (a.Count - 1))
	if div == 0 {
		return 0
	}
	if num < 0 {
		// Rounding can drive the difference slightly negative for values
		// whose true variance is zero.
		return 0
	}
	return math.Sqrt(num / div)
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
	// Welford update. The mean is a running estimate kept only for the
	// variance computation; Mean() still derives from Sum / Count.
	if !a.ingested {
		a.ingested = true
		a.mean = v
		a.m2 = 0
	} else {
		delta := v - a.mean
		a.mean += delta / float64(a.Count)
		a.m2 += delta * (v - a.mean)
	}
	if v < a.Min || a.Count == 1 {
		a.Min = v
	}
	if v > a.Max || a.Count == 1 {
		a.Max = v
	}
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
	k, name := i.flattenKeyLabels(key, labels)
	intv := i.getInterval()

	intv.Lock()
	defer intv.Unlock()
	intv.Gauges[k] = GaugeValue{Name: name, Value: val, Labels: copyLabels(labels)}
}

func (i *InmemSink) SetPrecisionGauge(key []string, val float64) {
	i.SetPrecisionGaugeWithLabels(key, val, nil)
}

func (i *InmemSink) SetPrecisionGaugeWithLabels(key []string, val float64, labels []Label) {
	k, name := i.flattenKeyLabels(key, labels)
	intv := i.getInterval()

	intv.Lock()
	defer intv.Unlock()
	intv.PrecisionGauges[k] = PrecisionGaugeValue{Name: name, Value: val, Labels: copyLabels(labels)}
}

func (i *InmemSink) EmitKey(key []string, val float32) {
	k := i.flattenKey(key)
	intv := i.getInterval()

	intv.Lock()
	defer intv.Unlock()
	vals := intv.Points[k]
	intv.Points[k] = append(vals, val)
}

func (i *InmemSink) IncrCounter(key []string, val float32) {
	i.IncrCounterWithLabels(key, val, nil)
}

func (i *InmemSink) IncrCounterWithLabels(key []string, val float32, labels []Label) {
	k, name := i.flattenKeyLabels(key, labels)
	intv := i.getInterval()

	intv.Lock()
	defer intv.Unlock()

	agg, ok := intv.Counters[k]
	if !ok {
		agg = SampledValue{
			Name:            name,
			AggregateSample: &AggregateSample{},
			Labels:          copyLabels(labels),
		}
		intv.Counters[k] = agg
	}
	agg.Ingest(float64(val), i.rateDenom)
}

func (i *InmemSink) AddSample(key []string, val float32) {
	i.AddSampleWithLabels(key, val, nil)
}

func (i *InmemSink) AddSampleWithLabels(key []string, val float32, labels []Label) {
	k, name := i.flattenKeyLabels(key, labels)
	intv := i.getInterval()

	intv.Lock()
	defer intv.Unlock()

	agg, ok := intv.Samples[k]
	if !ok {
		agg = SampledValue{
			Name:            name,
			AggregateSample: &AggregateSample{},
			Labels:          copyLabels(labels),
		}
		intv.Samples[k] = agg
	}
	agg.Ingest(float64(val), i.rateDenom)
}

// The *Fast methods implement fastMetricSink. They build the metric name in a
// stack buffer and only materialize (and hence allocate) it when a new series
// is inserted, keeping the steady-state hot path allocation-free. host and
// service are the label values Metrics would otherwise append to labels.
func (i *InmemSink) addSampleFast(key []string, val float32, labels []Label, host, service string) {
	i.ingestFast(key, val, labels, host, service, false)
}

func (i *InmemSink) incrCounterFast(key []string, val float32, labels []Label, host, service string) {
	i.ingestFast(key, val, labels, host, service, true)
}

func (i *InmemSink) setGaugeFast(key []string, val float32, labels []Label, host, service string) {
	var buf [512]byte
	b := appendMetricName(buf[:0], key, labels, host, service)
	keyLen := metricNameKeyLen(key)

	intv := i.getInterval()
	intv.Lock()
	defer intv.Unlock()
	intv.Gauges[string(b)] = GaugeValue{
		Name:   string(b[:keyLen]),
		Value:  val,
		Labels: combinedLabels(labels, host, service),
	}
}

func (i *InmemSink) ingestFast(key []string, val float32, labels []Label, host, service string, counter bool) {
	var buf [512]byte
	b := appendMetricName(buf[:0], key, labels, host, service)
	keyLen := metricNameKeyLen(key)

	intv := i.getInterval()
	intv.Lock()
	defer intv.Unlock()

	// Look the series up without allocating a string for the full name. This
	// view is only used for hashing and is never retained by the map.
	samples := intv.Samples
	if counter {
		samples = intv.Counters
	}
	if agg, ok := samples[unsafeString(b)]; ok {
		agg.Ingest(float64(val), i.rateDenom)
		return
	}

	// First sample for this series: materialize the name and key.
	agg := SampledValue{
		Name:            string(b[:keyLen]),
		AggregateSample: &AggregateSample{},
		Labels:          combinedLabels(labels, host, service),
	}
	agg.Ingest(float64(val), i.rateDenom)
	samples[string(b)] = agg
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

// Flattens the key for formatting, removes spaces
func (i *InmemSink) flattenKey(parts []string) string {
	buf := &bytes.Buffer{}

	joined := strings.Join(parts, ".")

	_, _ = spaceReplacer.WriteString(buf, joined)

	return buf.String()
}

// Flattens the key for formatting along with its labels, removes spaces
func (i *InmemSink) flattenKeyLabels(parts []string, labels []Label) (string, string) {
	key := i.flattenKey(parts)
	buf := bytes.NewBufferString(key)

	for _, label := range labels {
		_, _ = spaceReplacer.WriteString(buf, fmt.Sprintf(";%s=%s", label.Name, label.Value))
	}

	return buf.String(), key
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
