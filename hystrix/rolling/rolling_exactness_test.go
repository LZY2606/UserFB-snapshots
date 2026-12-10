package rolling

import (
	"math/rand"
	"sort"
	"testing"
	"time"
)

// referencePercentile computes percentiles the way the original
// implementation did: sort every sample, pick the ordinal, truncate to
// whole milliseconds.
func referencePercentile(r *Timing, durations []time.Duration, p float64) uint32 {
	if len(durations) == 0 {
		return 0
	}
	sorted := make([]time.Duration, len(durations))
	copy(sorted, durations)
	sort.Slice(sorted, func(i, j int) bool { return sorted[i] < sorted[j] })
	pos := r.ordinal(len(sorted), p) - 1
	return uint32(sorted[pos].Nanoseconds() / 1000000)
}

// referenceMean computes the mean the way the original implementation did,
// without its uint32 nanosecond wraparound.
func referenceMean(durations []time.Duration) uint32 {
	if len(durations) == 0 {
		return 0
	}
	var sum time.Duration
	for _, d := range durations {
		sum += d
	}
	return uint32(sum.Nanoseconds() / int64(len(durations)) / 1000000)
}

// TestExactAgainstReference feeds randomized loads into a Timing and checks
// every reported statistic against a brute-force reference over the same
// samples, covering sub-millisecond, normal and minute-scale latencies.
func TestExactAgainstReference(t *testing.T) {
	rng := rand.New(rand.NewSource(42))
	percentiles := []float64{0, 25, 50, 75, 90, 95, 99, 99.5, 100}

	loads := []struct {
		name string
		gen  func() time.Duration
	}{
		{"sub-millisecond", func() time.Duration { return time.Duration(rng.Int63n(1000)) * time.Nanosecond }},
		{"milliseconds", func() time.Duration { return time.Duration(rng.ExpFloat64() * float64(30*time.Millisecond)) }},
		{"seconds", func() time.Duration { return time.Duration(rng.ExpFloat64() * float64(6*time.Second)) }},
		{"minutes", func() time.Duration { return time.Duration(rng.ExpFloat64() * float64(5*time.Minute)) }},
		{"mixed", func() time.Duration {
			switch rng.Intn(3) {
			case 0:
				return time.Duration(rng.Int63n(1000)) * time.Nanosecond
			case 1:
				return time.Duration(rng.ExpFloat64() * float64(30*time.Millisecond))
			default:
				return time.Duration(rng.ExpFloat64() * float64(time.Minute))
			}
		}},
	}

	for _, load := range loads {
		t.Run(load.name, func(t *testing.T) {
			r := NewTiming()
			durations := make([]time.Duration, 0, 20000)
			for i := 0; i < 20000; i++ {
				d := load.gen()
				r.Add(d)
				durations = append(durations, d)
			}

			for _, p := range percentiles {
				if got, want := r.Percentile(p), referencePercentile(r, durations, p); got != want {
					t.Errorf("Percentile(%v) = %d, want %d", p, got, want)
				}
			}
			if got, want := r.Mean(), referenceMean(durations); got != want {
				t.Errorf("Mean() = %d, want %d", got, want)
			}
		})
	}
}

// TestExactAfterWindowRolls makes sure samples stay exact once earlier
// buckets have been compacted: write a known load, let it age inside the
// window, then add a second load and check the combined statistics.
func TestExactAfterWindowRolls(t *testing.T) {
	rng := rand.New(rand.NewSource(7))
	r := NewTiming()
	var durations []time.Duration

	add := func(n int, gen func() time.Duration) {
		for i := 0; i < n; i++ {
			d := gen()
			r.Add(d)
			durations = append(durations, d)
		}
	}

	add(5000, func() time.Duration { return time.Duration(rng.ExpFloat64() * float64(30*time.Millisecond)) })
	time.Sleep(2100 * time.Millisecond) // let the first load's buckets compact
	add(5000, func() time.Duration { return time.Duration(rng.ExpFloat64() * float64(300*time.Millisecond)) })

	for _, p := range []float64{0, 50, 99, 100} {
		if got, want := r.Percentile(p), referencePercentile(r, durations, p); got != want {
			t.Errorf("Percentile(%v) = %d, want %d", p, got, want)
		}
	}
	if got, want := r.Mean(), referenceMean(durations); got != want {
		t.Errorf("Mean() = %d, want %d", got, want)
	}
}
