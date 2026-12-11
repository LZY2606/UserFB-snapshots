// Copyright IBM Corp. 2013, 2026
// SPDX-License-Identifier: MIT

package metrics

import (
	"math"
	"math/rand"
	"testing"
)

// exactStddev recomputes the sample standard deviation from the raw values
// using a two-pass algorithm.
func exactStddev(vals []float64) float64 {
	var sum float64
	for _, v := range vals {
		sum += v
	}
	mean := sum / float64(len(vals))
	var ss float64
	for _, v := range vals {
		d := v - mean
		ss += d * d
	}
	return math.Sqrt(ss / float64(len(vals)-1))
}

// TestAggregateSample_StddevPrecision covers streams whose mean dwarfs the
// spread by six or more orders of magnitude, where the old SumSq-based
// formula lost most or all of the variance to cancellation.
func TestAggregateSample_StddevPrecision(t *testing.T) {
	r := rand.New(rand.NewSource(20261209))
	for _, tc := range []struct {
		name   string
		center float64
		spread float64
		n      int
	}{
		{"short", 3.2, 0.9, 20000},
		{"longpoll-30s", 30000, 0.05, 100000},
		{"longpoll-2400s", 2.4e6, 0.5, 100000},
	} {
		t.Run(tc.name, func(t *testing.T) {
			vals := make([]float64, tc.n)
			var agg AggregateSample
			for i := range vals {
				vals[i] = float64(float32(tc.center + tc.spread*r.NormFloat64()))
				agg.Ingest(vals[i], 1)
			}

			want := exactStddev(vals)
			got := agg.Stddev()
			if rel := math.Abs(got-want) / want; rel > 1e-7 {
				t.Fatalf("stddev relative error %g: got %v want %v", rel, got, want)
			}
			if got := agg.Mean(); math.Abs(got-meanOf(vals))/math.Abs(meanOf(vals)) > 1e-12 {
				t.Fatalf("mean drifted: got %v", got)
			}
			if agg.Count != tc.n || agg.Min != minOf(vals) || agg.Max != maxOf(vals) {
				t.Fatalf("count/min/max not exact: %+v", agg)
			}
			if math.IsNaN(got) || math.IsInf(got, 0) {
				t.Fatalf("non-finite stddev %v", got)
			}
		})
	}
}

// TestAggregateSample_StddevUnitScaling checks the same events recorded in
// milliseconds and seconds keep a stddev ratio of exactly 1000.
func TestAggregateSample_StddevUnitScaling(t *testing.T) {
	r := rand.New(rand.NewSource(7))
	var ms, sec AggregateSample
	for i := 0; i < 50000; i++ {
		v := float64(float32(30000 + 0.05*r.NormFloat64()))
		ms.Ingest(v, 1)
		sec.Ingest(v/1000, 1)
	}
	ratio := ms.Stddev() / sec.Stddev()
	if rel := math.Abs(ratio/1000 - 1); rel > 1e-7 {
		t.Fatalf("stddev ratio %v off by %g", ratio, rel)
	}
}

// TestAggregateSample_StddevZeroSpread ensures a constant stream reports zero
// (not NaN) rather than accumulating negative rounding error.
func TestAggregateSample_StddevZeroSpread(t *testing.T) {
	var agg AggregateSample
	for i := 0; i < 1000; i++ {
		agg.Ingest(1e9, 1)
	}
	if got := agg.Stddev(); got != 0 {
		t.Fatalf("expected 0, got %v", got)
	}
}

func meanOf(v []float64) float64 {
	var sum float64
	for _, x := range v {
		sum += x
	}
	return sum / float64(len(v))
}

func minOf(v []float64) float64 {
	m := v[0]
	for _, x := range v[1:] {
		if x < m {
			m = x
		}
	}
	return m
}

func maxOf(v []float64) float64 {
	m := v[0]
	for _, x := range v[1:] {
		if x > m {
			m = x
		}
	}
	return m
}
