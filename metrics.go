// Copyright IBM Corp. 2013, 2026
// SPDX-License-Identifier: MIT

package metrics

import (
	"runtime"
	"strings"
	"sync"
	"time"

	iradix "github.com/hashicorp/go-immutable-radix"
)

type Label struct {
	Name  string
	Value string
}

// metricCall holds the pooled scratch slices used while building the key and
// label set for a single metric emission. Reusing them keeps the common
// labelled hot path allocation-free, and building into private copies means
// the caller's key and label slices are never modified.
type metricCall struct {
	key    []string
	labels []Label
}

var callPool = sync.Pool{
	New: func() any {
		return &metricCall{
			key:    make([]string, 0, 8),
			labels: make([]Label, 0, 8),
		}
	},
}

// prepare builds the effective key and labels for an emission. typePrefix is
// the metric type prefix applied when EnableTypePrefix is set. hostKeyPrefix
// reports whether the hostname may be prepended to the key; only gauges do so
// historically, while counters, samples and timers attach the host as a label
// instead. The returned metricCall must be passed to finish once the sink has
// consumed the values.
func (m *Metrics) prepare(key []string, labels []Label, typePrefix string, hostKeyPrefix bool) (*metricCall, []string, []Label) {
	c := callPool.Get().(*metricCall)
	c.key = c.key[:0]
	c.labels = c.labels[:0]

	// The original implementation prepends hostname, then the type prefix,
	// then the service name, each at index 0, so the resulting front-to-back
	// order is service, type, hostname, then the caller's key.
	if m.ServiceName != "" && !m.EnableServiceLabel {
		c.key = append(c.key, m.ServiceName)
	}
	if m.EnableTypePrefix {
		c.key = append(c.key, typePrefix)
	}
	// Gauges use the hostname as a label when EnableHostnameLabel is set and
	// only fall back to a key prefix when that label is disabled; mirror that
	// if/else so the two are never applied together.
	if hostKeyPrefix && m.HostName != "" && m.EnableHostname && !m.EnableHostnameLabel {
		c.key = append(c.key, m.HostName)
	}
	if len(c.key) > 0 {
		c.key = append(c.key, key...)
		key = c.key
	}

	if m.HostName != "" && m.EnableHostnameLabel {
		c.labels = append(c.labels, labels...)
		c.labels = append(c.labels, Label{"host", m.HostName})
	}
	if m.ServiceName != "" && m.EnableServiceLabel {
		if len(c.labels) == 0 {
			c.labels = append(c.labels, labels...)
		}
		c.labels = append(c.labels, Label{"service", m.ServiceName})
	}
	if len(c.labels) > 0 {
		labels = c.labels
	}

	return c, key, labels
}

func (m *Metrics) finish(c *metricCall) {
	callPool.Put(c)
}

func (m *Metrics) SetGauge(key []string, val float32) {
	m.SetGaugeWithLabels(key, val, nil)
}

func (m *Metrics) SetGaugeWithLabels(key []string, val float32, labels []Label) {
	c, key, labels := m.prepare(key, labels, "gauge", true)
	allowed, labelsFiltered := m.allowMetric(key, labels)
	if allowed {
		m.sink.SetGaugeWithLabels(key, val, labelsFiltered)
	}
	m.finish(c)
}

func (m *Metrics) SetPrecisionGauge(key []string, val float64) {
	m.SetPrecisionGaugeWithLabels(key, val, nil)
}

func (m *Metrics) SetPrecisionGaugeWithLabels(key []string, val float64, labels []Label) {
	c, key, labels := m.prepare(key, labels, "gauge", true)
	allowed, labelsFiltered := m.allowMetric(key, labels)
	if allowed {
		if sink, ok := m.sink.(PrecisionGaugeMetricSink); ok {
			sink.SetPrecisionGaugeWithLabels(key, val, labelsFiltered)
		}
	}
	m.finish(c)
}

func (m *Metrics) EmitKey(key []string, val float32) {
	// EmitKey historically applies only the type prefix and service-name
	// prefix; it never attaches hostname or labels.
	c := callPool.Get().(*metricCall)
	c.key = c.key[:0]
	// Mirrors inserting the "kv" prefix at index 0 first and the service name
	// at index 0 second: service, "kv", then the caller's key.
	if m.ServiceName != "" {
		c.key = append(c.key, m.ServiceName)
	}
	if m.EnableTypePrefix {
		c.key = append(c.key, "kv")
	}
	if len(c.key) > 0 {
		c.key = append(c.key, key...)
		key = c.key
	}
	allowed, _ := m.allowMetric(key, nil)
	if allowed {
		m.sink.EmitKey(key, val)
	}
	m.finish(c)
}

func (m *Metrics) IncrCounter(key []string, val float32) {
	m.IncrCounterWithLabels(key, val, nil)
}

func (m *Metrics) IncrCounterWithLabels(key []string, val float32, labels []Label) {
	c, key, labels := m.prepare(key, labels, "counter", false)
	allowed, labelsFiltered := m.allowMetric(key, labels)
	if allowed {
		m.sink.IncrCounterWithLabels(key, val, labelsFiltered)
	}
	m.finish(c)
}

func (m *Metrics) AddSample(key []string, val float32) {
	m.AddSampleWithLabels(key, val, nil)
}

func (m *Metrics) AddSampleWithLabels(key []string, val float32, labels []Label) {
	c, key, labels := m.prepare(key, labels, "sample", false)
	allowed, labelsFiltered := m.allowMetric(key, labels)
	if allowed {
		m.sink.AddSampleWithLabels(key, val, labelsFiltered)
	}
	m.finish(c)
}

func (m *Metrics) MeasureSince(key []string, start time.Time) {
	m.MeasureSinceWithLabels(key, start, nil)
}

func (m *Metrics) MeasureSinceWithLabels(key []string, start time.Time, labels []Label) {
	c, key, labels := m.prepare(key, labels, "timer", false)
	allowed, labelsFiltered := m.allowMetric(key, labels)
	if allowed {
		now := time.Now()
		elapsed := now.Sub(start)
		msec := float32(elapsed.Nanoseconds()) / float32(m.TimerGranularity)
		m.sink.AddSampleWithLabels(key, msec, labelsFiltered)
	}
	m.finish(c)
}

// UpdateFilter overwrites the existing filter with the given rules.
func (m *Metrics) UpdateFilter(allow, block []string) {
	m.UpdateFilterAndLabels(allow, block, m.AllowedLabels, m.BlockedLabels)
}

// UpdateFilterAndLabels overwrites the existing filter with the given rules.
func (m *Metrics) UpdateFilterAndLabels(allow, block, allowedLabels, blockedLabels []string) {
	m.filterLock.Lock()
	defer m.filterLock.Unlock()

	m.AllowedPrefixes = allow
	m.BlockedPrefixes = block

	if allowedLabels == nil {
		// Having a white list means we take only elements from it
		m.allowedLabels = nil
	} else {
		m.allowedLabels = make(map[string]bool)
		for _, v := range allowedLabels {
			m.allowedLabels[v] = true
		}
	}
	m.blockedLabels = make(map[string]bool)
	for _, v := range blockedLabels {
		m.blockedLabels[v] = true
	}
	m.AllowedLabels = allowedLabels
	m.BlockedLabels = blockedLabels

	m.filter = iradix.New()
	for _, prefix := range m.AllowedPrefixes {
		m.filter, _, _ = m.filter.Insert([]byte(prefix), true)
	}
	for _, prefix := range m.BlockedPrefixes {
		m.filter, _, _ = m.filter.Insert([]byte(prefix), false)
	}
}

func (m *Metrics) Shutdown() {
	if ss, ok := m.sink.(ShutdownSink); ok {
		ss.Shutdown()
	}
}

// labelIsAllowed return true if a should be included in metric
// the caller should lock m.filterLock while calling this method
func (m *Metrics) labelIsAllowed(label *Label) bool {
	labelName := (*label).Name
	if m.blockedLabels != nil {
		_, ok := m.blockedLabels[labelName]
		if ok {
			// If present, let's remove this label
			return false
		}
	}
	if m.allowedLabels != nil {
		_, ok := m.allowedLabels[labelName]
		return ok
	}
	// Allow by default
	return true
}

// filterLabels return only allowed labels
// the caller should lock m.filterLock while calling this method
func (m *Metrics) filterLabels(labels []Label) []Label {
	if labels == nil {
		return nil
	}
	// Without any label filters the input slice can be passed through
	// untouched; the sinks never mutate it.
	if len(m.allowedLabels) == 0 && len(m.blockedLabels) == 0 {
		return labels
	}
	toReturn := make([]Label, 0, len(labels))
	for _, label := range labels {
		if m.labelIsAllowed(&label) {
			toReturn = append(toReturn, label)
		}
	}
	return toReturn
}

// Returns whether the metric should be allowed based on configured prefix filters
// Also return the applicable labels
func (m *Metrics) allowMetric(key []string, labels []Label) (bool, []Label) {
	m.filterLock.RLock()
	defer m.filterLock.RUnlock()

	if m.filter == nil || m.filter.Len() == 0 {
		return m.FilterDefault, m.filterLabels(labels)
	}

	_, allowed, ok := m.filter.Root().LongestPrefix([]byte(strings.Join(key, ".")))
	if !ok {
		return m.FilterDefault, m.filterLabels(labels)
	}

	return allowed.(bool), m.filterLabels(labels)
}

// Periodically collects runtime stats to publish
func (m *Metrics) collectStats() {
	for {
		time.Sleep(m.ProfileInterval)
		m.EmitRuntimeStats()
	}
}

// Emits various runtime statsitics
func (m *Metrics) EmitRuntimeStats() {
	// Export number of Goroutines
	numRoutines := runtime.NumGoroutine()
	m.SetGauge([]string{"runtime", "num_goroutines"}, float32(numRoutines))

	// Export memory stats
	var stats runtime.MemStats
	runtime.ReadMemStats(&stats)
	m.SetGauge([]string{"runtime", "alloc_bytes"}, float32(stats.Alloc))
	m.SetGauge([]string{"runtime", "sys_bytes"}, float32(stats.Sys))
	m.SetGauge([]string{"runtime", "malloc_count"}, float32(stats.Mallocs))
	m.SetGauge([]string{"runtime", "free_count"}, float32(stats.Frees))
	m.SetGauge([]string{"runtime", "heap_objects"}, float32(stats.HeapObjects))
	m.SetGauge([]string{"runtime", "total_gc_pause_ns"}, float32(stats.PauseTotalNs))
	m.SetGauge([]string{"runtime", "total_gc_runs"}, float32(stats.NumGC))

	// Export info about the last few GC runs
	num := stats.NumGC

	// Handle wrap around
	if num < m.lastNumGC {
		m.lastNumGC = 0
	}

	// Ensure we don't scan more than 256
	if num-m.lastNumGC >= 256 {
		m.lastNumGC = num - 255
	}

	for i := m.lastNumGC; i < num; i++ {
		pause := stats.PauseNs[i%256]
		m.AddSample([]string{"runtime", "gc_pause_ns"}, float32(pause))
	}
	m.lastNumGC = num
}

// Creates a new slice with the provided string value as the first element
// and the provided slice values as the remaining values.
// Ordering of the values in the provided input slice is kept in tact in the output slice.
func insert(i int, v string, s []string) []string {
	// Allocate new slice to avoid modifying the input slice
	newS := make([]string, len(s)+1)

	// Copy s[0, i-1] into newS
	for j := range i {
		newS[j] = s[j]
	}

	// Insert provided element at index i
	newS[i] = v

	// Copy s[i, len(s)-1] into newS starting at newS[i+1]
	for j := i; j < len(s); j++ {
		newS[j+1] = s[j]
	}

	return newS
}
