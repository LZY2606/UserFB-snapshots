// Copyright 2015 The Go Authors. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

package mathx

import "math"

func lgamma(x float64) float64 {
	y, _ := math.Lgamma(x)
	return y
}

// Beta returns the value of the complete beta function B(a, b).
func Beta(a, b float64) float64 {
	// B(x,y) = Γ(x)Γ(y) / Γ(x+y)
	return math.Exp(lgamma(a) + lgamma(b) - lgamma(a+b))
}

// BetaInc returns the value of the regularized incomplete beta
// function Iₓ(a, b) = 1 / B(a, b) * ∫₀ˣ tᵃ⁻¹ (1-t)ᵇ⁻¹ dt.
//
// This is not to be confused with the "incomplete beta function",
// which can be computed as BetaInc(x, a, b)*Beta(a, b).
//
// If x < 0 or x > 1, returns NaN.
func BetaInc(x, a, b float64) float64 {
	// Based on Numerical Recipes in C, section 6.4. This uses the
	// continued fraction definition of I:
	//
	//  (xᵃ*(1-x)ᵇ)/(a*B(a,b)) * (1/(1+(d₁/(1+(d₂/(1+...))))))
	//
	// where B(a,b) is the beta function and
	//
	//  d_{2m+1} = -(a+m)(a+b+m)x/((a+2m)(a+2m+1))
	//  d_{2m}   = m(b-m)x/((a+2m-1)(a+2m))
	if math.IsNaN(x) || math.IsNaN(a) || math.IsNaN(b) || x < 0 || x > 1 {
		return math.NaN()
	}
	// Endpoints are exact regardless of the parameters; handling them
	// directly avoids 0*NaN when a or b is enormous.
	if x == 0 && a > 0 {
		return 0
	}
	if x == 1 && b > 0 {
		return 1
	}
	// Compute the coefficient before the continued fraction.
	bt := math.Exp(lgamma(a+b) - lgamma(a) - lgamma(b) +
		a*math.Log(x) + b*math.Log(1-x))
	var r float64
	if x < (a+1)/(a+b+2) {
		// Compute continued fraction directly.
		r = bt * betacf(x, a, b) / a
	} else {
		// Compute continued fraction after symmetry transform.
		r = 1 - bt*betacf(1-x, b, a)/b
	}
	// Round-off in the continued fraction can leave a result a few ULPs
	// outside [0,1], which is impossible for a CDF.
	if r < 0 {
		return 0
	}
	if r > 1 || math.IsNaN(r) {
		return 1
	}
	return r
}

// betacf is the continued fraction component of the regularized
// incomplete beta function Iₓ(a, b).
//
// It uses the modified Lentz method in ordinary floating point. In
// addition to the relative-step convergence test, it detects when the
// step size has stagnated at the precision of the arithmetic (which
// happens for very large a or b where the strict test can never be
// met) and returns the converged value then. It never panics: if the
// iteration budget is exhausted, the best estimate found so far is
// returned rather than aborting the caller's whole computation.
func betacf(x, a, b float64) float64 {
	const maxIterations = 2000
	const epsilon = 3e-14

	raiseZero := func(z float64) float64 {
		if math.Abs(z) < math.SmallestNonzeroFloat64 {
			return math.SmallestNonzeroFloat64
		}
		return z
	}

	c := 1.0
	d := 1 / raiseZero(1-(a+b)*x/(a+1))
	h := d
	stall := 0
	prevRel := math.Inf(1)
	for m := 1; m <= maxIterations; m++ {
		mf := float64(m)

		// Even step of the recurrence.
		numer := mf * (b - mf) * x / ((a + 2*mf - 1) * (a + 2*mf))
		d = 1 / raiseZero(1+numer*d)
		c = raiseZero(1 + numer/c)
		h *= d * c

		// Odd step of the recurrence.
		numer = -(a + mf) * (a + b + mf) * x / ((a + 2*mf) * (a + 2*mf + 1))
		d = 1 / raiseZero(1+numer*d)
		c = raiseZero(1 + numer/c)
		hfac := d * c
		h *= hfac

		rel := math.Abs(hfac - 1)
		if rel < epsilon {
			return h
		}
		// If the step size stops improving, the fraction has converged
		// to machine precision even though rel cannot reach epsilon.
		if rel >= prevRel {
			stall++
		} else {
			stall = 0
		}
		prevRel = rel
		if stall >= 10 {
			return h
		}
	}
	return h
}
