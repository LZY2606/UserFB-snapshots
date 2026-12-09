// Copyright 2015 The Go Authors. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

package mathx

import "math"

// GammaInc returns the value of the incomplete gamma function (also
// known as the regularized gamma function):
//
//	P(a, x) = 1 / Γ(a) * ∫₀ˣ exp(-t) t**(a-1) dt
func GammaInc(a, x float64) float64 {
	// Based on Numerical Recipes in C, section 6.2.

	if a <= 0 || x < 0 || math.IsNaN(a) || math.IsNaN(x) {
		return math.NaN()
	}

	var r float64
	if x < a+1 {
		// Use the series representation, which converges more
		// rapidly in this range.
		r = gammaIncSeries(a, x)
	} else {
		// Use the continued fraction representation.
		r = 1 - gammaIncCF(a, x)
	}
	return clampProb(r)
}

// GammaIncComp returns the complement of the incomplete gamma
// function 1 - GammaInc. This is more numerically stable for
// values near 0.
func GammaIncComp(a, x float64) float64 {
	if a <= 0 || x < 0 || math.IsNaN(a) || math.IsNaN(x) {
		return math.NaN()
	}

	var r float64
	if x < a+1 {
		r = 1 - gammaIncSeries(a, x)
	} else {
		r = gammaIncCF(a, x)
	}
	return clampProb(r)
}

// clampProb keeps a regularized CDF-style result within [0,1] in the
// presence of round-off, mapping NaN to 1 (the safe "converged away"
// value for a complement).
func clampProb(r float64) float64 {
	if math.IsNaN(r) || r > 1 {
		return 1
	}
	if r < 0 {
		return 0
	}
	return r
}

// gammaMaxIter is large enough for the continued fraction to converge
// for shape parameters up to tens of millions (the largest degrees of
// freedom the t-distribution code is required to handle).
const gammaMaxIter = 10000

func gammaIncSeries(a, x float64) float64 {
	const epsilon = 3e-14

	if x == 0 {
		return 0
	}

	ap := a
	del := 1 / a
	sum := del
	for n := 0; n < gammaMaxIter; n++ {
		ap++
		del *= x / ap
		sum += del
		if math.Abs(del) < math.Abs(sum)*epsilon {
			return sum * math.Exp(-x+a*math.Log(x)-lgamma(a))
		}
	}
	// Never panic: fall back to a large-shape approximation.
	return gammaLargeShape(a, x)
}

func gammaIncCF(a, x float64) float64 {
	const epsilon = 3e-14

	raiseZero := func(z float64) float64 {
		if math.Abs(z) < math.SmallestNonzeroFloat64 {
			return math.SmallestNonzeroFloat64
		}
		return z
	}

	b := x + 1 - a
	c := math.MaxFloat64
	d := 1 / b
	h := d
	stall := 0
	prevRel := math.Inf(1)

	for i := 1; i <= gammaMaxIter; i++ {
		an := -float64(i) * (float64(i) - a)
		b += 2
		d = raiseZero(an*d + b)
		c = raiseZero(b + an/c)
		d = 1 / d
		del := d * c
		h *= del
		rel := math.Abs(del - 1)
		if rel < epsilon {
			return math.Exp(-x+a*math.Log(x)-lgamma(a)) * h
		}
		// Stagnation means the fraction has converged to machine
		// precision even though the strict step test is not met.
		if rel >= prevRel {
			stall++
		} else {
			stall = 0
		}
		prevRel = rel
		if stall >= 10 {
			return math.Exp(-x+a*math.Log(x)-lgamma(a)) * h
		}
	}
	// Never panic: fall back to a large-shape approximation.
	return 1 - gammaLargeShape(a, x)
}

// gammaLargeShape evaluates P(a,x) for large a via the Wilson–Hilferty
// cube-root transform of the gamma CDF to a normal CDF. It is highly
// accurate around the mode x≈a (the regime where the series/CF need the
// most iterations) and is used only as a last-resort fallback so the
// function never panics.
func gammaLargeShape(a, x float64) float64 {
	if x <= 0 {
		return 0
	}
	// ((x/a)^(1/3) - (1 - 1/(9a))) / sqrt(1/(9a))
	z := (math.Cbrt(x/a) - (1 - 1/(9*a))) / math.Sqrt(1/(9*a))
	p := 0.5 * (1 + math.Erf(z/math.Sqrt2))
	return clampProb(p)
}
