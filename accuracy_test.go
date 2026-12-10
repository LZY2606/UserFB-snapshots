package gohistogram

// Copyright (c) 2013 VividCortex, Inc. All rights reserved.
// Please see the LICENSE file for applicable license terms.

import (
	"math"
	"math/rand"
	"sort"
	"testing"
)

// rankLo and rankHi return the fraction of samples strictly below and at-or-
// below v. For a value with duplicates, the true rank is the interval
// [rankLo, rankHi]; an approximation is acceptable when q falls inside it, or
// within tolerance of it.
func rankLo(sorted []float64, v float64) float64 {
	i := sort.Search(len(sorted), func(i int) bool { return sorted[i] >= v })
	return float64(i) / float64(len(sorted))
}

func rankHi(sorted []float64, v float64) float64 {
	i := sort.Search(len(sorted), func(i int) bool { return sorted[i] > v })
	return float64(i) / float64(len(sorted))
}

func rankErr(sorted []float64, q, v float64) float64 {
	lo, hi := rankLo(sorted, v), rankHi(sorted, v)
	if q < lo {
		return lo - q
	}
	if q > hi {
		return q - hi
	}
	return 0
}

func sortedCopy(a []float64) []float64 {
	s := append([]float64(nil), a...)
	sort.Float64s(s)
	return s
}

func reversedCopy(a []float64) []float64 {
	r := make([]float64, len(a))
	for i := range a {
		r[i] = a[len(a)-1-i]
	}
	return r
}

// chunked reverses successive runs, producing a "piecewise sorted" feed.
func chunked(a []float64, size int) []float64 {
	var out []float64
	for i := 0; i < len(a); i += size {
		end := i + size
		if end > len(a) {
			end = len(a)
		}
		out = append(out, reversedCopy(a[i:end])...)
	}
	return out
}

type histogramIface interface {
	Add(float64)
	Quantile(float64) float64
	CDF(float64) float64
	Mean() float64
	Count() float64
}

type workload struct {
	name string
	data []float64
}

func sampleWorkloads(r *rand.Rand, n int) []workload {
	heavy := make([]float64, n)
	for i := range heavy {
		heavy[i] = 25 * math.Exp(1.2*r.NormFloat64())
	}
	bimodal := make([]float64, n)
	for i := range bimodal {
		if i%2 == 0 {
			bimodal[i] = 10 + 2*r.NormFloat64()
		} else {
			bimodal[i] = 100 + 30*r.NormFloat64()
		}
	}
	capped := make([]float64, n)
	for i := range capped {
		v := 40 * math.Exp(r.NormFloat64())
		if v > 500 {
			v = 500
		}
		capped[i] = v
	}
	massCap := append([]float64(nil), capped...)
	for i := 0; i < n/2; i++ {
		massCap[i] = 500
	}
	integers := make([]float64, n)
	for i := range integers {
		integers[i] = float64(r.Intn(50))
	}
	fewInts := make([]float64, n)
	for i := range fewInts {
		fewInts[i] = float64(r.Intn(10))
	}
	negative := make([]float64, n)
	for i := range negative {
		negative[i] = -50 + 20*r.NormFloat64()
	}
	return []workload{
		{"heavy-tailed", heavy},
		{"bimodal", bimodal},
		{"capped", capped},
		{"mass-capped", massCap},
		{"integers", integers},
		{"few-integers", fewInts},
		{"negative", negative},
	}
}

// TestQuantileAndCDFAccuracy checks the precision contract over every traffic
// shape and every supported insertion order, for both bin counts and for the
// non-decaying weighted histogram.
func TestQuantileAndCDFAccuracy(t *testing.T) {
	const n = 20000
	r := rand.New(rand.NewSource(11))
	workloads := sampleWorkloads(r, n)

	for _, bins := range []int{40, 64} {
		for _, wl := range workloads {
			s := sortedCopy(wl.data)
			feeds := map[string][]float64{
				"arrival":    wl.data,
				"ascending":  s,
				"descending": reversedCopy(s),
				"piecewise":  chunked(s, 409),
			}
			for feedName, feed := range feeds {
				for _, weighted := range []bool{false, true} {
					var h histogramIface
					if weighted {
						h = NewWeightedHistogram(bins, 1)
					} else {
						h = NewHistogram(bins)
					}
					for _, v := range feed {
						h.Add(v)
					}

					for q := 0.0; q <= 1.0; q += 0.001 {
						v := h.Quantile(q)
						if err := rankErr(s, q, v); err > 0.015 {
							t.Errorf("%s/%s bins=%d weighted=%v: Quantile(%g)=%v rank error %.4f",
								wl.name, feedName, bins, weighted, q, v, err)
							break
						}
					}

					for i := 0; i < len(s); i += len(s) / 500 {
						x := s[i]
						lo := rankHi(s, x)
						if e := math.Abs(h.CDF(x) - lo); e > 0.015 {
							t.Errorf("%s/%s bins=%d weighted=%v: CDF(%g)=%v want %.4f",
								wl.name, feedName, bins, weighted, x, h.CDF(x), lo)
							break
						}
					}
				}
			}
		}
	}
}

// TestQuantileMonotonicAndBounded checks structural properties of Quantile and
// CDF.
func TestQuantileMonotonicAndBounded(t *testing.T) {
	const n = 50000
	r := rand.New(rand.NewSource(2))
	wl := sampleWorkloads(r, n)[0]
	s := sortedCopy(wl.data)
	lo, hi := s[0], s[len(s)-1]

	for _, weighted := range []bool{false, true} {
		var h histogramIface
		if weighted {
			h = NewWeightedHistogram(64, 1)
		} else {
			h = NewHistogram(64)
		}
		for _, v := range wl.data {
			h.Add(v)
		}
		prev := math.Inf(-1)
		for q := 0.0; q <= 1.0; q += 0.0005 {
			v := h.Quantile(q)
			if v < prev {
				t.Fatalf("Quantile not monotonic at q=%g: %v < %v", q, v, prev)
			}
			if v < lo || v > hi {
				t.Fatalf("Quantile(%g)=%v outside [%v,%v]", q, v, lo, hi)
			}
			prev = v
		}
		prevC := -1.0
		for x := lo - 1; x <= hi+1; x += (hi - lo) / 500 {
			c := h.CDF(x)
			if c < prevC {
				t.Fatalf("CDF not monotonic at x=%g", x)
			}
			if c < 0 || c > 1 {
				t.Fatalf("CDF(%g)=%v outside [0,1]", x, c)
			}
			prevC = c
		}
	}
}

// TestPowerOfTwoScaling checks that multiplying the whole stream by a power of
// two scales Quantile, CDF and Mean exactly, without panicking or producing
// Inf/NaN.
func TestPowerOfTwoScaling(t *testing.T) {
	const n = 20000
	r := rand.New(rand.NewSource(3))
	wl := sampleWorkloads(r, n)[0]

	for _, weighted := range []bool{false, true} {
		var base histogramIface
		if weighted {
			base = NewWeightedHistogram(64, 1)
		} else {
			base = NewHistogram(64)
		}
		for _, v := range wl.data {
			base.Add(v)
		}
		baseMean := base.Mean()
		baseCDF := base.CDF(100)

		for _, shift := range []int{-1000, -600, -100, 100, 600, 1000} {
			var scaled histogramIface
			if weighted {
				scaled = NewWeightedHistogram(64, 1)
			} else {
				scaled = NewHistogram(64)
			}
			for _, v := range wl.data {
				scaled.Add(math.Ldexp(v, shift))
			}

			for _, q := range []float64{0.001, 0.1, 0.5, 0.9, 0.999} {
				want := math.Ldexp(base.Quantile(q), shift)
				got := scaled.Quantile(q)
				if math.IsNaN(got) || math.IsInf(got, 0) {
					t.Fatalf("shift=%d q=%g: got %v", shift, q, got)
				}
				if rel := math.Abs(want-got) / math.Max(math.Abs(want), math.Abs(got)); rel > 1e-9 {
					t.Fatalf("shift=%d q=%g: want %g got %g rel=%g", shift, q, want, got, rel)
				}
			}

			wantCDF := baseCDF
			gotCDF := scaled.CDF(math.Ldexp(100, shift))
			if math.IsNaN(gotCDF) || math.Abs(wantCDF-gotCDF) > 1e-9 {
				t.Fatalf("shift=%d CDF: want %g got %g", shift, wantCDF, gotCDF)
			}

			wantMean := math.Ldexp(baseMean, shift)
			gotMean := scaled.Mean()
			if math.IsNaN(gotMean) || math.IsInf(gotMean, 0) {
				t.Fatalf("shift=%d mean: got %v", shift, gotMean)
			}
			if rel := math.Abs(wantMean-gotMean) / math.Max(math.Abs(wantMean), math.Abs(gotMean)); rel > 1e-9 {
				t.Fatalf("shift=%d mean: want %g got %g rel=%g", shift, wantMean, gotMean, rel)
			}

			if scaled.Count() != base.Count() {
				t.Fatalf("shift=%d count: want %g got %g", shift, base.Count(), scaled.Count())
			}
		}
	}
}

// TestMeanAccuracy checks Mean against the exact sample mean.
func TestMeanAccuracy(t *testing.T) {
	r := rand.New(rand.NewSource(4))
	for _, wl := range sampleWorkloads(r, 20000) {
		sum := 0.0
		for _, v := range wl.data {
			sum += v
		}
		exact := sum / float64(len(wl.data))
		h := NewHistogram(64)
		for _, v := range wl.data {
			h.Add(v)
		}
		if rel := math.Abs(h.Mean()-exact) / math.Max(math.Abs(exact), 1e-300); rel > 1e-9 {
			t.Errorf("%s: Mean=%v exact=%v rel=%g", wl.name, h.Mean(), exact, rel)
		}
		if h.Count() != float64(len(wl.data)) {
			t.Errorf("%s: Count=%v want %d", wl.name, h.Count(), len(wl.data))
		}
	}
}

// TestSteadyStateAllocations verifies that Add does not allocate per sample in
// steady state.
func TestSteadyStateAllocations(t *testing.T) {
	const n = 50000
	r := rand.New(rand.NewSource(5))
	lat := sampleWorkloads(r, n)[0].data
	idx := 0
	add := func(h interface{ Add(float64) }) func() {
		return func() {
			h.Add(lat[idx%len(lat)])
			idx++
		}
	}

	for _, weighted := range []bool{false, true} {
		var h interface{ Add(float64) }
		if weighted {
			h = NewWeightedHistogram(64, 0.999)
		} else {
			h = NewHistogram(64)
		}
		for i := 0; i < 4*sampleBuffer+1000; i++ {
			h.Add(lat[i%len(lat)])
		}
		if allocs := testing.AllocsPerRun(5*sampleBuffer, add(h)); allocs > 2 {
			t.Errorf("weighted=%v: %v allocs per Add", weighted, allocs)
		}
	}
}
