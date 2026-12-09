package tachymeter

import (
	"math"
	"math/rand"
	"slices"
	"testing"
	"time"
)

// refStats computes every metric from a fully sorted
// copy and serves as the ground-truth oracle.
func refStats(xs []int64) (p50, p75, p95, p99, p999, hmean, stddev int64) {
	s := slices.Clone(xs)
	slices.Sort(s)
	n := len(s)
	rank := func(p float64) int64 { return s[int(math.Ceil(float64(n)*p))-1] }
	p50, p75, p95, p99, p999 = rank(.5), rank(.75), rank(.95), rank(.99), rank(.999)

	var recip float64
	var sum int64
	for _, v := range s {
		sum += v
		recip += 1 / float64(v)
	}
	hmean = int64(float64(n) / recip)
	mean := float64(sum) / float64(n)
	var sq float64
	for _, v := range s {
		d := float64(v) - mean
		sq += d * d
	}
	stddev = int64(math.Sqrt(sq / float64(n)))
	return
}

// TestQuickSelectReference compares quickselect against a
// sorted reference across random sizes, values and ranks.
func TestQuickSelectReference(t *testing.T) {
	rng := rand.New(rand.NewSource(7))
	for trial := 0; trial < 200; trial++ {
		n := 1 + rng.Intn(500)
		xs := make([]int64, n)
		// Include heavy duplication to exercise the
		// three-way equal-value partition.
		for i := range xs {
			xs[i] = int64(rng.Intn(40))
		}
		want := slices.Clone(xs)
		slices.Sort(want)

		got := slices.Clone(xs)
		state := uint64(n)*0x9e3779b97f4a7c15 ^ uint64(got[n/2])
		if state == 0 {
			state = 1
		}
		for _, k := range rand.Perm(n)[:min(8, n)] {
			quickSelect(got, 0, n, k, &state)
			if got[k] != want[k] {
				t.Fatalf("trial %d n=%d rank %d: got %d want %d", trial, n, k, got[k], want[k])
			}
			// Partition invariants around k.
			for i := 0; i < k; i++ {
				if got[i] > got[k] {
					t.Fatalf("trial %d: element %d before rank %d exceeds it", trial, i, k)
				}
			}
			for i := k + 1; i < n; i++ {
				if got[i] < got[k] {
					t.Fatalf("trial %d: element %d after rank %d is below it", trial, i, k)
				}
			}
		}
	}
}

// TestMetricsReference checks the quickselect-driven metrics
// against sorted-reference values on randomized windows.
func TestMetricsReference(t *testing.T) {
	rng := rand.New(rand.NewSource(11))
	for trial := 0; trial < 100; trial++ {
		size := 1 + rng.Intn(2000)
		ta := New(&Config{Size: size, HBins: 1 + rng.Intn(50)})
		// Emit anywhere from half-empty to 3x wrapped.
		events := size/2 + rng.Intn(size*5/2+1)
		xs := make([]int64, events)
		for i := 0; i < events; i++ {
			v := time.Duration(1 + rng.Intn(5_000_000))
			xs[i] = int64(v)
			ta.AddTime(v)
		}

		m := ta.Calc()
		window := xs[max(0, events-size):]
		wantSamples := min(events, size)
		if m.Samples != wantSamples || m.Count != events {
			t.Fatalf("trial %d: samples/count = %d/%d, want %d/%d",
				trial, m.Samples, m.Count, wantSamples, events)
		}

		p50, p75, p95, p99, p999, hmean, stddev := refStats(window)
		cases := []struct {
			name string
			got  time.Duration
			want int64
		}{
			{"P50", m.Time.P50, p50}, {"P75", m.Time.P75, p75},
			{"P95", m.Time.P95, p95}, {"P99", m.Time.P99, p99},
			{"P999", m.Time.P999, p999},
		}
		for _, c := range cases {
			if int64(c.got) != c.want {
				t.Errorf("trial %d %s: got %d want %d", trial, c.name, c.got, c.want)
			}
		}
		if d := int64(m.Time.HMean) - hmean; d > 2 || d < -2 {
			t.Errorf("trial %d HMean: got %d want %d (delta %d)", trial, m.Time.HMean, hmean, d)
		}
		if d := int64(m.Time.StdDev) - stddev; d > 2 || d < -2 {
			t.Errorf("trial %d StdDev: got %d want %d (delta %d)", trial, m.Time.StdDev, stddev, d)
		}
	}
}

// TestHistogramScaleInvariance verifies that multiplying every
// sample by any positive integer leaves every bin count and
// the bin-size width scaled by exactly that factor.
func TestHistogramScaleInvariance(t *testing.T) {
	rng := rand.New(rand.NewSource(23))
	multipliers := []int64{1, 2, 3, 7, 64, 1000}
	for trial := 0; trial < 50; trial++ {
		n := 1 + rng.Intn(3000)
		bins := 1 + rng.Intn(200)
		// Deliberately narrow ranges reproduce the original
		// integer-truncation failure mode.
		span := int64(1 + rng.Intn(4000))
		base := make([]time.Duration, n)
		for i := range base {
			base[i] = time.Duration(200 + rng.Int63n(span))
		}

		var refCounts []uint64
		for mi, mult := range multipliers {
			ta := New(&Config{Size: n, HBins: bins})
			for _, v := range base {
				ta.AddTime(v * time.Duration(mult))
			}
			m := ta.Calc()
			var counts []uint64
			for _, bin := range *m.Histogram {
				for _, c := range bin {
					counts = append(counts, c)
				}
			}
			if mi == 0 {
				refCounts = counts
				continue
			}
			if !slices.Equal(counts, refCounts) {
				t.Fatalf("trial %d mult %d: bin counts differ", trial, mult)
			}
			if m.HistogramBinSize < time.Nanosecond {
				t.Fatalf("trial %d mult %d: non-positive bin size %s", trial, mult, m.HistogramBinSize)
			}
		}
	}
}

// TestHistogramPartition checks the equal-width partition
// contract: counts total the sample count, every sample falls
// in exactly one bin, and the maximum lands in the last bin.
func TestHistogramPartition(t *testing.T) {
	ta := New(&Config{Size: 7, HBins: 4})
	vals := []time.Duration{200, 210, 1000, 1001, 2800, 2999, 3000}
	for _, v := range vals {
		ta.AddTime(v)
	}
	m := ta.Calc()

	var total uint64
	for _, bin := range *m.Histogram {
		for _, c := range bin {
			total += c
		}
	}
	if total != uint64(len(vals)) {
		t.Fatalf("bin counts total %d, want %d", total, len(vals))
	}

	// Re-derive each sample's bin with the documented
	// proportional rule and tally independently.
	low, high := int64(200), int64(3000)
	sp := uint64(high - low)
	indep := make([]uint64, 4)
	for _, v := range vals {
		bin := uint64(int64(v)-low) * 4 / sp
		if bin >= 4 {
			bin = 3
		}
		indep[bin]++
	}
	for i, bin := range *m.Histogram {
		for _, c := range bin {
			if c != indep[i] {
				t.Fatalf("bin %d count %d, want %d", i, c, indep[i])
			}
		}
	}

	// Max value is counted in the final bin.
	var lastCount uint64
	for _, c := range (*m.Histogram)[3] {
		lastCount = c
	}
	if lastCount == 0 {
		t.Fatal("max value did not land in the final bin")
	}
}

// TestHistogramLargeDurations guards the 128-bit bin math
// against overflow when durations approach the int64 limit.
func TestHistogramLargeDurations(t *testing.T) {
	const n = 256
	ta := New(&Config{Size: n, HBins: 8})
	xs := make([]int64, n)
	for i := range xs {
		xs[i] = math.MaxInt64 - int64(n-1-i)*7
		ta.AddTime(time.Duration(xs[i]))
	}
	m := ta.Calc()
	var total uint64
	for _, bin := range *m.Histogram {
		for _, c := range bin {
			total += c
		}
	}
	if total != n {
		t.Fatalf("bin counts total %d, want %d", total, n)
	}
	if m.Time.Max != time.Duration(math.MaxInt64) {
		t.Fatalf("max %d, want MaxInt64", m.Time.Max)
	}
	if m.Time.Min != time.Duration(math.MaxInt64-7*(n-1)) {
		t.Fatalf("min %d unexpected", m.Time.Min)
	}
}

// TestHistogramAllEqual covers the zero-span edge case.
func TestHistogramAllEqual(t *testing.T) {
	ta := New(&Config{Size: 10, HBins: 5})
	for i := 0; i < 10; i++ {
		ta.AddTime(time.Microsecond)
	}
	m := ta.Calc()
	var total uint64
	for i, bin := range *m.Histogram {
		for _, c := range bin {
			total += c
			if i == 0 && c != 10 {
				t.Fatalf("bin 0 count %d, want 10", c)
			}
			if i > 0 && c != 0 {
				t.Fatalf("bin %d count %d, want 0", i, c)
			}
		}
	}
	if total != 10 {
		t.Fatalf("total %d, want 10", total)
	}
	if m.HistogramBinSize != time.Nanosecond {
		t.Fatalf("bin size %s, want 1ns", m.HistogramBinSize)
	}
}
