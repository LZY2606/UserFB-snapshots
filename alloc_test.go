// Copyright IBM Corp. 2013, 2026
// SPDX-License-Identifier: MIT

package metrics

import (
	"runtime"
	"testing"
	"time"
)

func allocTestConfig() *Config {
	cfg := DefaultConfig("edge-api")
	cfg.EnableRuntimeMetrics = false
	cfg.HostName = "edge-07"
	cfg.EnableHostname = false
	cfg.EnableHostnameLabel = true
	cfg.EnableServiceLabel = true
	return cfg
}

func TestMetrics_InmemAllocsPerSample(t *testing.T) {
	inm := NewInmemSink(time.Hour, 24*time.Hour)
	m, err := New(allocTestConfig(), inm)
	if err != nil {
		t.Fatal(err)
	}
	key := []string{"http", "latency"}
	labels := []Label{{"route", "kv.read"}, {"method", "GET"}}

	add := testing.AllocsPerRun(20000, func() { m.AddSampleWithLabels(key, 3.25, labels) })
	incr := testing.AllocsPerRun(20000, func() { m.IncrCounterWithLabels(key, 1, labels) })
	if add > 1.5 {
		t.Errorf("AddSampleWithLabels allocs/op = %v, want <= 1.5", add)
	}
	if incr > 1.5 {
		t.Errorf("IncrCounterWithLabels allocs/op = %v, want <= 1.5", incr)
	}
}

func TestMetrics_NetworkSinkAllocsPerSample(t *testing.T) {
	key := []string{"http", "latency"}
	labels := []Label{{"route", "kv.read"}, {"method", "GET"}}
	for _, tc := range []struct {
		name string
		sink MetricSink
	}{
		{"statsite", &StatsiteSink{metricQueue: make(chan string, 4096)}},
		{"statsd", &StatsdSink{metricQueue: make(chan string, 4096)}},
	} {
		m, err := New(allocTestConfig(), tc.sink)
		if err != nil {
			t.Fatal(err)
		}
		add := testing.AllocsPerRun(20000, func() { m.AddSampleWithLabels(key, 3.25, labels) })
		incr := testing.AllocsPerRun(20000, func() { m.IncrCounterWithLabels(key, 1, labels) })
		if add > 2.5 {
			t.Errorf("%s AddSampleWithLabels allocs/op = %v, want <= 2.5", tc.name, add)
		}
		if incr > 2.5 {
			t.Errorf("%s IncrCounterWithLabels allocs/op = %v, want <= 2.5", tc.name, incr)
		}
	}
}

// TestMetrics_HeapGrowth checks repeated writes to a few keys do not grow the
// heap in steady state.
func TestMetrics_HeapGrowth(t *testing.T) {
	inm := NewInmemSink(time.Hour, 24*time.Hour)
	m, err := New(allocTestConfig(), inm)
	if err != nil {
		t.Fatal(err)
	}
	key := []string{"http", "latency"}
	labels := []Label{{"route", "kv.read"}, {"method", "GET"}}

	warm := func(n int) {
		for i := 0; i < n; i++ {
			m.AddSampleWithLabels(key, float32(i), labels)
			m.IncrCounterWithLabels(key, 1, labels)
		}
	}
	warm(1000)
	runtime.GC()
	var before, after runtime.MemStats
	runtime.ReadMemStats(&before)

	for i := 0; i < 200000; i++ {
		m.AddSampleWithLabels(key, float32(i), labels)
		m.IncrCounterWithLabels(key, 1, labels)
	}

	runtime.GC()
	runtime.ReadMemStats(&after)
	growth := int64(after.HeapAlloc) - int64(before.HeapAlloc)
	if growth > 64*1024 {
		t.Fatalf("heap grew by %d bytes over 400000 samples", growth)
	}
}
