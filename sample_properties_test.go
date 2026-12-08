package metrics

import (
	"math"
	"sync"
	"testing"
	"time"
)

// TestExpDecaySampleIdleGap is the overnight-weekend scenario in an assertive
// form.  A wall-clock gap without traffic must not age the reservoir, and a
// single slow cold-start request must be flushed out once normal traffic
// resumes.
func TestExpDecaySampleIdleGap(t *testing.T) {
	const ms = int64(time.Millisecond)
	s := newExpDecaySampleSeeded(1028, 0.015, 11)
	at := time.Now()
	feed := func(n int, step time.Duration, v int64) {
		for i := 0; i < n; i++ {
			at = at.Add(step)
			s.update(at, v)
		}
	}
	feed(20000, 2*time.Millisecond, 2*ms)
	at = at.Add(60 * time.Hour) // whole idle weekend, no observations
	s.update(at, 9000*ms)       // one slow cold-start request
	feed(20000, 2*time.Millisecond, 2*ms)

	if max := s.Max(); max > 5*ms {
		t.Errorf("cold-start outlier survived the weekend gap: Max()=%vms", max/ms)
	}
	if p999 := s.Percentile(0.999); p999 > 5*float64(ms) {
		t.Errorf("p99.9 still poisoned by cold-start request: %vms", p999/float64(ms))
	}
	if p50 := s.Percentile(0.5); p50 < 1500*1000 || p50 > 2500*1000 {
		t.Errorf("p50 lost the normal traffic: %vms", p50/float64(ms))
	}
}

// TestExpDecaySampleQPSInvariance feeds the same value sequence through two
// identical samples, spacing the observations differently in wall-clock time.
// Decay is measured in event time, so the reservoirs must be identical: the
// same traffic shape yields the same quantiles at low and high QPS.
func TestExpDecaySampleQPSInvariance(t *testing.T) {
	fast := newExpDecaySampleSeeded(1028, 0.015, 23)
	slow := newExpDecaySampleSeeded(1028, 0.015, 23)
	at := time.Now()
	for i := 0; i < 50000; i++ {
		v := int64(1000 + i%7)
		fast.update(at, v)
		at = at.Add(time.Microsecond)
		slow.update(at, v)
		at = at.Add(time.Second) // a million times slower
	}
	gotFast := fast.Values()
	gotSlow := slow.Values()
	if len(gotFast) != len(gotSlow) {
		t.Fatalf("size mismatch: %d != %d", len(gotFast), len(gotSlow))
	}
	for i := range gotFast {
		if gotFast[i] != gotSlow[i] {
			t.Fatalf("entry %d differs across QPS: %d != %d", i, gotFast[i], gotSlow[i])
		}
	}
}

// TestExpDecaySampleScaleInvariance scales every observation by one million.
// Every quantile, min and max must scale by the same factor.
func TestExpDecaySampleScaleInvariance(t *testing.T) {
	base := newExpDecaySampleSeeded(256, 0.1, 37)
	scaled := newExpDecaySampleSeeded(256, 0.1, 37)
	const factor = 1_000_000
	for i := 1; i <= 20000; i++ {
		v := int64(1 + (i*13)%500)
		base.Update(v)
		scaled.Update(v * factor)
	}
	checks := []struct {
		name string
		a, b float64
	}{
		{"min", float64(base.Min()), float64(scaled.Min())},
		{"max", float64(base.Max()), float64(scaled.Max())},
		{"p50", base.Percentile(0.5), scaled.Percentile(0.5)},
		{"p99", base.Percentile(0.99), scaled.Percentile(0.99)},
		{"p999", base.Percentile(0.999), scaled.Percentile(0.999)},
	}
	for _, c := range checks {
		if c.b != c.a*factor {
			t.Errorf("%s not scale-invariant: %v != %v*%d", c.name, c.b, c.a, factor)
		}
	}
}

// TestExpDecaySampleLongRunAcrossAlphas runs far more events than any rescale
// period for every alpha used in production.  Priorities must stay finite and
// strictly positive (no frozen or collapsed reservoir) however long the
// process runs, and the statistics must track the most recent traffic.
func TestExpDecaySampleLongRunAcrossAlphas(t *testing.T) {
	for _, alpha := range []float64{0.005, 0.015, 0.2, 1.0} {
		s := newExpDecaySampleSeeded(1028, alpha, 1)
		for i := 0; i < 2_000_000; i++ {
			s.Update(int64(1 + i%10))
		}
		if size := s.Size(); 1028 != size {
			t.Errorf("alpha=%v: Size()=%d, want 1028", alpha, size)
		}
		for _, e := range s.entries {
			if e.priority <= 0 || math.IsInf(e.priority, 0) || math.IsNaN(e.priority) {
				t.Fatalf("alpha=%v: bad priority %v after long run", alpha, e.priority)
			}
		}
		if min, max := s.Min(), s.Max(); min < 1 || max > 10 {
			t.Errorf("alpha=%v: reservoir lost track of recent values [1,10]: min=%d max=%d",
				alpha, min, max)
		}
	}
}

// TestExpDecaySampleRecoversAfterSlowdown replays the alpha=0.2 incident with
// hard assertions: while the backend is slow the quantiles show the slow
// traffic, and after enough recovered traffic the slow window must be gone.
func TestExpDecaySampleRecoversAfterSlowdown(t *testing.T) {
	const ms = int64(time.Millisecond)
	s := newExpDecaySampleSeeded(1028, 0.2, 5)
	at := time.Now()
	feed := func(n int, v int64) {
		for i := 0; i < n; i++ {
			at = at.Add(time.Millisecond)
			s.update(at, v)
		}
	}
	feed(50000, 2*ms)
	feed(60000, 8*ms)
	if p50 := s.Percentile(0.5); p50 < 7*float64(ms) {
		t.Errorf("p50 did not reflect the slowdown: %vms", p50/float64(ms))
	}
	feed(40000, 2*ms)
	if p50 := s.Percentile(0.5); p50 > 3*float64(ms) {
		t.Errorf("p50 never recovered: %vms", p50/float64(ms))
	}
	if p99 := s.Percentile(0.99); p99 > 4*float64(ms) {
		t.Errorf("p99 never recovered: %vms", p99/float64(ms))
	}
}

// TestExpDecaySampleConcurrent exercises the hot path under the race detector.
func TestExpDecaySampleConcurrent(t *testing.T) {
	s := NewExpDecaySample(128, 0.015)
	var wg sync.WaitGroup
	for g := 0; g < 4; g++ {
		wg.Add(1)
		go func(seed int64) {
			defer wg.Done()
			for i := 0; i < 5000; i++ {
				s.Update(seed + int64(i))
				_ = s.Count()
				_ = s.Size()
			}
		}(int64(g) * 1_000_000)
	}
	for i := 0; i < 50; i++ {
		_ = s.Values()
		_ = s.Percentiles([]float64{0.5, 0.99})
		snap := s.Snapshot()
		_ = snap.Max()
	}
	wg.Wait()
}
