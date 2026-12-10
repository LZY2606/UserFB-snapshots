// Copyright IBM Corp. 2013, 2026
// SPDX-License-Identifier: MIT

package metrics

import (
	"runtime"
	"testing"
	"time"
)

func newAllocationTestMetrics(sink MetricSink) *Metrics {
	cfg := DefaultConfig("edge-api")
	cfg.EnableRuntimeMetrics = false
	cfg.HostName = "edge-07"
	cfg.EnableHostname = false
	cfg.EnableHostnameLabel = true
	cfg.EnableServiceLabel = true
	m, err := New(cfg, sink)
	if err != nil {
		panic(err)
	}
	return m
}

func allocationLabels() []Label {
	return []Label{
		{Name: "route", Value: "kv.read"},
		{Name: "method", Value: "GET"},
	}
}

// Warm the in-memory sink so every metric key already exists, which is the
// steady state the allocation budget describes.
func warmInmemSink(m *Metrics, key []string, labels []Label) {
	for i := 0; i < 100; i++ {
		m.AddSampleWithLabels(key, 3.25, labels)
		m.IncrCounterWithLabels(key, 1, labels)
	}
}

func TestMetricsInmem_AllocationBudget(t *testing.T) {
	if raceEnabled {
		t.Skip("race detector injects allocations; budget enforced in non-race builds")
	}
	sink := NewInmemSink(100000*time.Hour, 1000000*time.Hour)
	m := newAllocationTestMetrics(sink)
	key := []string{"http", "latency"}
	labels := allocationLabels()
	warmInmemSink(m, key, labels)

	if allocs := testing.AllocsPerRun(10000, func() {
		m.AddSampleWithLabels(key, 3.25, labels)
	}); allocs > 1.5 {
		t.Fatalf("AddSampleWithLabels: %v allocs/op, want <= 1.5", allocs)
	}
	if allocs := testing.AllocsPerRun(10000, func() {
		m.IncrCounterWithLabels(key, 1, labels)
	}); allocs > 1.5 {
		t.Fatalf("IncrCounterWithLabels: %v allocs/op, want <= 1.5", allocs)
	}
}

func TestWireSinks_AllocationBudget(t *testing.T) {
	if raceEnabled {
		t.Skip("race detector injects allocations; budget enforced in non-race builds")
	}
	key := []string{"http", "latency"}
	labels := allocationLabels()
	for name, s := range map[string]MetricSink{
		"statsite": &StatsiteSink{metricQueue: make(chan string, 1<<16)},
		"statsd":   &StatsdSink{metricQueue: make(chan string, 1<<16)},
	} {
		if allocs := testing.AllocsPerRun(10000, func() {
			s.AddSampleWithLabels(key, 3.25, labels)
		}); allocs > 2.5 {
			t.Fatalf("%s: %v allocs/op, want <= 2.5", name, allocs)
		}
	}
}

// Repeated writes to a fixed set of keys must not grow the live heap beyond
// the 64 KiB budget after a GC.
func TestInmemSink_SteadyStateHeapGrowth(t *testing.T) {
	if raceEnabled {
		t.Skip("race detector retains extra heap; growth budget enforced in non-race builds")
	}
	sink := NewInmemSink(100000*time.Hour, 1000000*time.Hour)
	m := newAllocationTestMetrics(sink)
	keys := [][]string{{"a", "one"}, {"a", "two"}, {"a", "three"}, {"a", "four"}}
	labels := allocationLabels()

	var before, after runtime.MemStats
	runtime.GC()
	runtime.ReadMemStats(&before)

	const writes = 400000
	for n := 0; n < writes; n++ {
		m.AddSampleWithLabels(keys[n%len(keys)], float32(n%7), labels)
	}

	runtime.GC()
	runtime.ReadMemStats(&after)
	if growth := int64(after.HeapAlloc) - int64(before.HeapAlloc); growth > 64*1024 {
		t.Fatalf("heap grew %d bytes over %d writes, want <= 64 KiB", growth, writes)
	}
}

func BenchmarkMetrics_AddSampleWithLabels(b *testing.B) {
	sink := NewInmemSink(100000*time.Hour, 1000000*time.Hour)
	m := newAllocationTestMetrics(sink)
	key := []string{"http", "latency"}
	labels := allocationLabels()
	warmInmemSink(m, key, labels)
	b.ReportAllocs()
	for i := 0; i < b.N; i++ {
		m.AddSampleWithLabels(key, 3.25, labels)
	}
}

func BenchmarkStatsiteSink_AddSampleWithLabels(b *testing.B) {
	s := &StatsiteSink{metricQueue: make(chan string, 1<<20)}
	key := []string{"http", "latency"}
	labels := allocationLabels()
	b.ReportAllocs()
	for i := 0; i < b.N; i++ {
		s.AddSampleWithLabels(key, 3.25, labels)
	}
}

func BenchmarkStatsdSink_AddSampleWithLabels(b *testing.B) {
	s := &StatsdSink{metricQueue: make(chan string, 1<<20)}
	key := []string{"http", "latency"}
	labels := allocationLabels()
	b.ReportAllocs()
	for i := 0; i < b.N; i++ {
		s.AddSampleWithLabels(key, 3.25, labels)
	}
}
