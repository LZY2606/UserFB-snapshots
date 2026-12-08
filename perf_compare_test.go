// Copyright 2019, LightStep Inc.

package varopt_test

import (
	"math"
	"math/rand"
	"testing"

	"github.com/lightstep/varopt"
)

type perfSpan struct {
	service int
}

// perfSpanStream reproduces cmd/spanaudit's fixed 3000-span stream.
func perfSpanStream() ([]perfSpan, []float64) {
	services := []struct {
		share float64
		mu    float64
		sigma float64
	}{
		{0.40, 0.0, 0.4},
		{0.25, 1.5, 1.2},
		{0.20, -1.0, 2.5},
		{0.10, 4.0, 3.0},
		{0.05, -4.0, 0.3},
	}
	const n = 3000
	gen := rand.New(rand.NewSource(1))
	items := make([]perfSpan, n)
	weights := make([]float64, n)
	for i := range items {
		u, s := gen.Float64(), 0
		for s < len(services)-1 && u >= services[s].share {
			u -= services[s].share
			s++
		}
		items[i] = perfSpan{service: s}
		weights[i] = math.Exp(services[s].mu + services[s].sigma*gen.NormFloat64())
	}
	return items, weights
}

// BenchmarkAddSpanAudit feeds the fixed heavy-tail stream in Reset
// cycles, matching cmd/spanaudit's Add workload and allocation report.
func BenchmarkAddSpanAudit(b *testing.B) {
	items, weights := perfSpanStream()
	rnd := rand.New(rand.NewSource(2024))
	v := varopt.New[perfSpan](64, rnd)

	b.ReportAllocs()
	b.ResetTimer()
	for i := 0; i < b.N; i++ {
		j := i % len(items)
		if j == 0 {
			v.Reset()
		}
		if _, err := v.Add(items[j], weights[j]); err != nil {
			b.Fatal(err)
		}
	}
}
