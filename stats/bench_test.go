// Copyright 2024 The Go Authors. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

package stats

import (
	"math/rand"
	"testing"
)

type benchSummary struct{ n, mean, variance float64 }

func (s benchSummary) Weight() float64   { return s.n }
func (s benchSummary) Mean() float64     { return s.mean }
func (s benchSummary) Variance() float64 { return s.variance }

// benchSummaries spans small, moderate and very large (aggregated)
// samples so the benchmark exercises every tail/degrees-of-freedom
// regime.
var benchSummaries = []struct{ a, b benchSummary }{
	{benchSummary{40, 212, 30.25}, benchSummary{42, 205.5, 28.09}},
	{benchSummary{2400, 0.912, 4e-4}, benchSummary{2400, 0.931, 4e-4}},
	{benchSummary{5e5, 812.3, 90}, benchSummary{5e5, 811.9, 92}},
	{benchSummary{6e6, 812.3, 90}, benchSummary{6e6, 812.2898, 92}},
}

func BenchmarkTwoSampleWelchTTest(b *testing.B) {
	alts := []LocationHypothesis{LocationDiffers, LocationLess, LocationGreater}
	b.ResetTimer()
	for i := 0; i < b.N; i++ {
		c := benchSummaries[i%len(benchSummaries)]
		alt := alts[i%len(alts)]
		r, err := TwoSampleWelchTTest(c.a, c.b, alt)
		if err != nil {
			b.Fatal(err)
		}
		if r.P != r.P {
			b.Fatal("NaN p-value")
		}
	}
}

func BenchmarkTDistCDF(b *testing.B) {
	ts := []struct{ t, nu float64 }{
		{1.0, 5}, {3.0, 30}, {11.5, 70}, {35, 59},
		{32.9, 4798}, {21, 1e6}, {1.85, 1.2e7},
	}
	d := TDist{V: 70}
	b.ResetTimer()
	for i := 0; i < b.N; i++ {
		c := ts[i%len(ts)]
		d.V = c.nu
		_ = d.CDF(c.t)
	}
}

func BenchmarkTDistInvCDF(b *testing.B) {
	d := TDist{V: 10}
	ps := []float64{0.025, 0.005, 1e-6, 1e-10, 1e-100}
	b.ResetTimer()
	for i := 0; i < b.N; i++ {
		d.V = float64(2 + i%200)
		_ = d.InvCDF(ps[i%len(ps)])
	}
}

func BenchmarkMeanCI(b *testing.B) {
	rng := rand.New(rand.NewSource(1))
	xs := make([]float64, 30)
	for i := range xs {
		xs[i] = 100 + 15*rng.NormFloat64()
	}
	b.ResetTimer()
	for i := 0; i < b.N; i++ {
		_, lo, hi := MeanCI(xs, 0.95)
		if lo > hi {
			b.Fatal("bad interval")
		}
	}
}
