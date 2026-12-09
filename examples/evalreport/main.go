// Nightly evaluation report: trend lines over training telemetry and
// summaries over per-sequence likelihoods.
package main

import (
	"fmt"
	"math"
	"math/rand"
	"testing"

	"github.com/montanaflynn/stats"
)

func maxDiff(a, b stats.Series, shiftY float64) float64 {
	m := 0.0
	for i := range a {
		m = math.Max(m, math.Abs((a[i].Y-shiftY)-b[i].Y))
	}
	return m
}

func main() {
	rng := rand.New(rand.NewSource(42))
	n := 3600

	// step time (ms) against wall clock, plus a cumulative token counter.
	fmt.Println("== trend lines: same telemetry, absolute vs rebased coordinates")
	for _, unit := range []struct {
		name string
		base float64
		step float64
	}{{"unix s", 1.7e9, 1}, {"unix ms", 1.7e12, 1e3}, {"unix us", 1.7e15, 1e6}, {"unix ns", 1.7e18, 1e9}} {
		abs := make(stats.Series, n)
		rel := make(stats.Series, n)
		for i := 0; i < n; i++ {
			t := float64(i) + 0.2*rng.Float64()
			y := 812 + 0.01*t + 9*rng.NormFloat64()
			abs[i] = stats.Coordinate{X: unit.base + unit.step*t, Y: y}
			rel[i] = stats.Coordinate{X: abs[i].X - unit.base, Y: y}
		}
		a, _ := stats.LinearRegression(abs)
		r, _ := stats.LinearRegression(rel)
		fmt.Printf("step_ms vs %-8s  max |fit(abs) - fit(rebased)| = %.3g ms (trend range %.3g ms)\n", unit.name, maxDiff(a, r, 0), r[len(r)-1].Y-r[0].Y)
	}
	counter := make(stats.Series, n)
	rebased := make(stats.Series, n)
	for i := 0; i < n; i++ {
		t := float64(i)
		c := 4.4e13 + 5.2e4*t + 300*rng.NormFloat64()
		counter[i] = stats.Coordinate{X: t, Y: c}
		rebased[i] = stats.Coordinate{X: t, Y: c - 4.4e13}
	}
	a, _ := stats.LinearRegression(counter)
	r, _ := stats.LinearRegression(rebased)
	fmt.Printf("tokens_total       max |fit(abs) - 4.4e13 - fit(rebased)| = %.3g tokens\n", maxDiff(a, r, 4.4e13))

	fmt.Println("== per-sequence likelihoods")
	m := 400
	lik := make(stats.Series, m)
	big := make(stats.Series, m)
	for i := 0; i < m; i++ {
		x := float64(i)
		v := math.Exp(-1.1*x/float64(m)) * (1 + 0.05*rng.NormFloat64())
		lik[i] = stats.Coordinate{X: x, Y: math.Ldexp(v, -1040)}
		big[i] = stats.Coordinate{X: x, Y: v}
	}
	fl, errL := stats.ExponentialRegression(lik)
	fb, _ := stats.ExponentialRegression(big)
	if errL != nil {
		fmt.Println("decay fit on raw likelihoods: error:", errL)
	} else {
		w := 0.0
		for i := range fl {
			w = math.Max(w, math.Abs(math.Ldexp(fl[i].Y, 1040)/fb[i].Y-1))
		}
		fmt.Printf("decay fit on raw likelihoods vs same data in units of 2^-1040: max rel diff %.3g\n", w)
	}
	probs := make(stats.Float64Data, m)
	for i := range probs {
		probs[i] = lik[i].Y
	}
	h, _ := stats.HarmonicMean(probs)
	scaled := make(stats.Float64Data, m)
	for i := range scaled {
		scaled[i] = big[i].Y
	}
	h2, _ := stats.HarmonicMean(scaled)
	fmt.Printf("harmonic mean likelihood = %g (same data in units of 2^-1040: %g x 2^-1040)\n", h, h2)
	logits := stats.Float64Data{-30, -300, -705, -712, -730, -744}
	sg, _ := stats.Sigmoid(logits)
	for i, v := range logits {
		fmt.Printf("sigmoid(%g) = %g  log = %g\n", v, sg[i], math.Log(sg[i]))
	}

	fmt.Println("== allocations per call, 4096 points")
	ser := make(stats.Series, 4096)
	for i := range ser {
		ser[i] = stats.Coordinate{X: float64(i + 1), Y: 1 + rng.Float64()}
	}
	fmt.Printf("LinearRegression      %.0f\n", testing.AllocsPerRun(10, func() { stats.LinearRegression(ser) }))
	fmt.Printf("ExponentialRegression %.0f\n", testing.AllocsPerRun(10, func() { stats.ExponentialRegression(ser) }))
	fmt.Printf("LogarithmicRegression %.0f\n", testing.AllocsPerRun(10, func() { stats.LogarithmicRegression(ser) }))
}
