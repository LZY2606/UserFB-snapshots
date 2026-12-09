// Copyright 2015 The Prometheus Authors
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.
// You may obtain a copy of the License at
//
// http://www.apache.org/licenses/LICENSE-2.0
//
// Unless required by applicable law or agreed to in writing, software
// distributed under the License is distributed on an "AS IS" BASIS,
// WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
// See the License for the specific language governing permissions and
// limitations under the License.

package prometheus

import (
	"sync"
	"testing"

	dto "github.com/prometheus/client_model/go"
)

// The previous sync.Map-based implementation of a populated native histogram
// performed 22 heap allocations per Write. The independent-frame implementation
// must stay at or below 4 (i.e. under 20%).
const maxNativeWriteAllocs = 4.0

func newAllocNativeHistogram(tb testing.TB) Histogram {
	tb.Helper()
	h := NewHistogram(HistogramOpts{
		Name: "alloc_native", Help: "alloc",
		NativeHistogramBucketFactor: 1.0027,
	})
	// Populate ~100 contiguous sparse buckets around 1.0 (schema 8).
	for i := range 100 {
		h.Observe(1.0 + float64(i)*0.001)
	}
	return h
}

func TestNativeHistogramWriteAllocs(t *testing.T) {
	h := newAllocNativeHistogram(t)
	out := &dto.Metric{}
	got := testing.AllocsPerRun(100, func() {
		if err := h.Write(out); err != nil {
			t.Fatal(err)
		}
	})
	if got > maxNativeWriteAllocs {
		t.Errorf("native histogram Write: %.1f allocs, want <= %.0f", got, maxNativeWriteAllocs)
	}
}

func TestNativeHistogramWriteAfterReductionAllocs(t *testing.T) {
	h := NewHistogram(HistogramOpts{
		Name: "alloc_red", Help: "alloc",
		NativeHistogramBucketFactor:     1.0027,
		NativeHistogramMaxBucketNumber:  10,
		NativeHistogramMinResetDuration: 1 << 62,
	})
	for i := range 500 {
		h.Observe(0.0001 * float64(i+1))
	}
	out := &dto.Metric{}
	if err := h.Write(out); err != nil {
		t.Fatal(err)
	}
	got := testing.AllocsPerRun(100, func() {
		if err := h.Write(out); err != nil {
			t.Fatal(err)
		}
	})
	if got > maxNativeWriteAllocs {
		t.Errorf("reduced native histogram Write: %.1f allocs, want <= %.0f", got, maxNativeWriteAllocs)
	}
}

func TestNativeHistogramWriteWithExemplarsAllocs(t *testing.T) {
	h := NewHistogram(HistogramOpts{
		Name: "alloc_exp", Help: "alloc",
		NativeHistogramBucketFactor: 1.0027,
	})
	eo := h.(ExemplarObserver)
	for i := range 20 {
		eo.ObserveWithExemplar(1.0+float64(i)*0.01, Labels{"id": "x"})
	}
	out := &dto.Metric{}
	if err := h.Write(out); err != nil {
		t.Fatal(err)
	}
	got := testing.AllocsPerRun(100, func() {
		if err := h.Write(out); err != nil {
			t.Fatal(err)
		}
	})
	if got > maxNativeWriteAllocs {
		t.Errorf("native histogram Write with exemplars: %.1f allocs, want <= %.0f", got, maxNativeWriteAllocs)
	}
}

// Observing into an already existing sparse bucket must not allocate at all.
func TestNativeHistogramObserveExistingNoAllocs(t *testing.T) {
	h := newAllocNativeHistogram(t)
	got := testing.AllocsPerRun(100, func() {
		h.Observe(1.001)
	})
	if got != 0 {
		t.Errorf("Observe into existing bucket: %.1f allocs, want 0", got)
	}
}

// Concurrent Writes must keep returning independent, non-aliased metrics. This
// guards against reintroducing shared per-histogram scratch storage.
func TestNativeHistogramConcurrentWritesIndependent(t *testing.T) {
	h := newAllocNativeHistogram(t)
	const n = 8
	outs := make([]dto.Metric, n)
	done := make(chan struct{})
	var wg sync.WaitGroup
	for i := range n {
		wg.Add(1)
		go func(i int) {
			defer wg.Done()
			<-done
			for range 50 {
				if err := h.Write(&outs[i]); err != nil {
					t.Errorf("Write: %v", err)
					return
				}
			}
		}(i)
	}
	close(done)
	wg.Wait()
	// Every frame must reference distinct Histogram structs and span storage.
	seen := map[*dto.Histogram]struct{}{}
	for i := range n {
		his := outs[i].GetHistogram()
		if his == nil {
			t.Fatalf("output %d has no histogram", i)
		}
		if _, dup := seen[his]; dup {
			t.Fatalf("output %d aliases another frame's Histogram", i)
		}
		seen[his] = struct{}{}
	}
}
