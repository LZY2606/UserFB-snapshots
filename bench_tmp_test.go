package stats

import (
	"math/rand"
	"testing"
)

func benchData(n int) (Series, Float64Data) {
	rng := rand.New(rand.NewSource(1))
	s := make(Series, n)
	d := make(Float64Data, n)
	for i := 0; i < n; i++ {
		s[i] = Coordinate{X: float64(i+1) + 1e9, Y: 1 + rng.Float64()}
		d[i] = 0.1 + rng.Float64()
	}
	return s, d
}

func BenchmarkLinear(b *testing.B) {
	s, _ := benchData(4096)
	b.ResetTimer()
	for i := 0; i < b.N; i++ {
		LinearRegression(s)
	}
}
func BenchmarkExponential(b *testing.B) {
	s, _ := benchData(4096)
	b.ResetTimer()
	for i := 0; i < b.N; i++ {
		ExponentialRegression(s)
	}
}
func BenchmarkLogarithmic(b *testing.B) {
	s, _ := benchData(4096)
	b.ResetTimer()
	for i := 0; i < b.N; i++ {
		LogarithmicRegression(s)
	}
}
func BenchmarkHarmonic(b *testing.B) {
	_, d := benchData(4096)
	b.ResetTimer()
	for i := 0; i < b.N; i++ {
		HarmonicMean(d)
	}
}
func BenchmarkSigmoid(b *testing.B) {
	_, d := benchData(4096)
	for i := range d {
		d[i] = d[i]*10 - 5
	}
	b.ResetTimer()
	for i := 0; i < b.N; i++ {
		Sigmoid(d)
	}
}

// BenchmarkFiveCombined is the criterion from the report: the total time of
// the five functions on ordinary data with 4096 points.
func BenchmarkFiveCombined(b *testing.B) {
	s, d := benchData(4096)
	sig := make(Float64Data, 4096)
	for i := range sig {
		sig[i] = d[i]*20 - 10
	}
	b.ResetTimer()
	for i := 0; i < b.N; i++ {
		LinearRegression(s)
		ExponentialRegression(s)
		LogarithmicRegression(s)
		HarmonicMean(d)
		Sigmoid(sig)
	}
}
