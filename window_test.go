package tachymeter

import (
	"math/rand"
	"sync"
	"testing"
	"time"
)

// TestWindowIsMostRecent checks that Calc always sees the
// most recent min(Count, Size) samples, including after the
// ring has wrapped many times.
func TestWindowIsMostRecent(t *testing.T) {
	const size = 8
	ta := New(&Config{Size: size})

	// Partial window.
	for i := 1; i <= 5; i++ {
		ta.AddTime(time.Duration(i))
	}
	m := ta.Calc()
	if m.Samples != 5 || m.Count != 5 || m.Time.Min != 1 || m.Time.Max != 5 {
		t.Fatalf("partial window: samples=%d count=%d min=%s max=%s",
			m.Samples, m.Count, m.Time.Min, m.Time.Max)
	}

	// Wrap past capacity several times; values 1..40,
	// the live window must be 33..40.
	for i := 6; i <= 40; i++ {
		ta.AddTime(time.Duration(i))
	}
	m = ta.Calc()
	if m.Samples != size || m.Count != 40 {
		t.Fatalf("wrapped window: samples=%d count=%d", m.Samples, m.Count)
	}
	if m.Time.Min != 33 || m.Time.Max != 40 {
		t.Fatalf("wrapped window: min=%s max=%s, want 33..40", m.Time.Min, m.Time.Max)
	}

	var total uint64
	for _, bin := range *m.Histogram {
		for _, c := range bin {
			total += c
		}
	}
	if total != size {
		t.Fatalf("histogram total %d, want %d", total, size)
	}
}

// TestCalcInterleaved verifies repeated Calc calls never
// disturb the window or each other's results.
func TestCalcInterleaved(t *testing.T) {
	const size = 16
	ta := New(&Config{Size: size, HBins: 7})

	for i := 1; i <= 60; i++ {
		ta.AddTime(time.Duration(i) * time.Microsecond)
		if i%7 == 0 {
			m := ta.Calc()
			if m.Samples != min(i, size) {
				t.Fatalf("step %d: samples %d, want %d", i, m.Samples, min(i, size))
			}
			if m.Time.Max != time.Duration(i)*time.Microsecond {
				t.Fatalf("step %d: max %s, want %dµs", i, m.Time.Max, i)
			}
		}
	}

	// Two final Calc calls must return identical summaries.
	a, b := ta.Calc(), ta.Calc()
	if a.JSON() != b.JSON() {
		t.Fatal("repeated Calc produced different results")
	}
}

// TestResetInterleaved exercises Reset between writes and
// calculations; post-Reset state must only reflect new events.
func TestResetInterleaved(t *testing.T) {
	ta := New(&Config{Size: 4, HBins: 3})

	for i := 0; i < 10; i++ {
		ta.AddTime(time.Millisecond)
	}
	ta.Reset()
	if m := ta.Calc(); m.Count != 0 || m.Samples != 0 || m.Histogram != nil {
		t.Fatalf("after reset: count=%d samples=%d histogram=%v", m.Count, m.Samples, m.Histogram)
	}

	ta.AddTime(5 * time.Second)
	ta.AddTime(7 * time.Second)
	m := ta.Calc()
	if m.Count != 2 || m.Samples != 2 || m.Time.Min != 5*time.Second || m.Time.Max != 7*time.Second {
		t.Fatalf("post-reset window contaminated: %+v", m.Time)
	}
	if m.Time.P999 != 7*time.Second {
		t.Fatalf("post-reset p999 %s, want 7s", m.Time.P999)
	}

	// Reset again and immediately wrap the ring.
	ta.Reset()
	for i := 1; i <= 9; i++ {
		ta.AddTime(time.Duration(i) * time.Nanosecond)
	}
	m = ta.Calc()
	if m.Count != 9 || m.Samples != 4 || m.Time.Min != 6 || m.Time.Max != 9 {
		t.Fatalf("second cycle: count=%d samples=%d min=%s max=%s",
			m.Count, m.Samples, m.Time.Min, m.Time.Max)
	}
}

// TestConcurrentCalcIsolation runs many Calc calls in parallel
// with writers and resets; every returned Metrics must be
// internally consistent (histogram totals match Samples).
func TestConcurrentCalcIsolation(t *testing.T) {
	ta := New(&Config{Size: 1024, HBins: 12})
	done := make(chan struct{})

	var writers, readers sync.WaitGroup
	for g := 0; g < 4; g++ {
		writers.Add(1)
		go func(seed int) {
			defer writers.Done()
			for i := 0; ; i++ {
				select {
				case <-done:
					return
				default:
					ta.AddTime(time.Duration((i+seed)%5000+1) * time.Nanosecond)
				}
			}
		}(g)
	}

	for g := 0; g < 4; g++ {
		readers.Add(1)
		go func() {
			defer readers.Done()
			for i := 0; i < 300; i++ {
				m := ta.Calc()
				if m.Samples == 0 {
					continue
				}
				var total uint64
				for _, bin := range *m.Histogram {
					for _, c := range bin {
						total += c
					}
				}
				if total != uint64(m.Samples) {
					t.Errorf("histogram total %d != samples %d", total, m.Samples)
					return
				}
				if m.Time.P50 > m.Time.P99 || m.Time.P99 > m.Time.P999 {
					t.Errorf("percentile order violated: %s %s %s",
						m.Time.P50, m.Time.P99, m.Time.P999)
					return
				}
			}
		}()
	}

	for g := 0; g < 20; g++ {
		ta.Reset()
	}

	// Once every reader is done, release the spinning writers.
	readers.Wait()
	close(done)
	writers.Wait()
}

// TestPercentileCoverage is the exact guarantee from the bug
// report: the reported percentile is the smallest observed
// value with at least the required share at or below it.
func TestPercentileCoverage(t *testing.T) {
	rng := rand.New(rand.NewSource(99))
	for _, n := range []int{1, 2, 7, 50, 160, 700, 1612, 3150} {
		xs := make([]time.Duration, n)
		for i := range xs {
			xs[i] = time.Duration(1 + rng.Intn(1_000_000))
		}
		ta := New(&Config{Size: n, HBins: 10})
		for _, v := range xs {
			ta.AddTime(v)
		}
		m := ta.Calc()

		check := func(name string, got time.Duration, p float64) {
			le, smaller := 0, 0
			for _, v := range xs {
				if v <= got {
					le++
				}
				if v < got {
					smaller++
				}
			}
			if float64(le)/float64(n) < p {
				t.Errorf("n=%d %s: coverage %.4f < %.3f", n, name, float64(le)/float64(n), p)
			}
			// Smallest value meeting the share: strictly
			// smaller values must not themselves qualify.
			if float64(smaller)/float64(n) >= p {
				t.Errorf("n=%d %s: %s is not the smallest qualifying value", n, name, got)
			}
			// It must be an actually observed sample.
			seen := false
			for _, v := range xs {
				if v == got {
					seen = true
					break
				}
			}
			if !seen {
				t.Errorf("n=%d %s: %s was not observed", n, name, got)
			}
		}
		check("P50", m.Time.P50, .50)
		check("P75", m.Time.P75, .75)
		check("P95", m.Time.P95, .95)
		check("P99", m.Time.P99, .99)
		check("P999", m.Time.P999, .999)
	}
}

func BenchmarkCalc1M(b *testing.B) {
	const size = 1 << 20
	ta := New(&Config{Size: size, HBins: 200})
	rng := rand.New(rand.NewSource(1))
	for i := 0; i < size; i++ {
		ta.AddTime(time.Duration(200 + rng.Intn(2800)))
	}
	// Warm the reusable scratch buffers.
	ta.Calc()
	b.ResetTimer()
	b.ReportAllocs()
	for i := 0; i < b.N; i++ {
		_ = ta.Calc()
	}
}
