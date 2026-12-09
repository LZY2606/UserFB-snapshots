// Copyright 2024 The Go Authors. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

package stats

// This file implements the Student's-t distribution with two numerical
// paths:
//
//   - A fast path in ordinary (linear) floating point that mirrors the
//     classical modified-Lentz incomplete-beta evaluation. This is
//     used for every result that stays within the normal float64 range
//     and is as cheap as the original implementation.
//   - A log-space path used only when the linear path would overflow or
//     underflow. It keeps every boundary term as a logarithm, so tail
//     probabilities remain accurate down to ~1e-308 and extreme
//     quantiles remain computable. Neither path ever panics.
//
// The tail probability reduces to the regularized incomplete beta
//
//	2 * SF(t; ν) = I_{ν/(ν+t²)}(ν/2, 1/2).

import "math"

// log1pExp returns log(1+exp(x)) without overflow for large x or
// loss of precision for small x (the softplus function).
func log1pExp(x float64) float64 {
	if x > 40 {
		return x + math.Log1p(math.Exp(-x))
	}
	return math.Log1p(math.Exp(x))
}

// tLgamma is a thin wrapper over the standard library lgamma.
func tLgamma(x float64) float64 {
	y, _ := math.Lgamma(x)
	return y
}

// lgammaHalfPi is log(Gamma(1/2)) = log(sqrt(pi)).
const lgammaHalfPi = 0.57236494292470008707171367567652935582365989360458

// lbetaHalf returns log B(a, 1/2) stably even for very large a, where
// the naive difference of two large lgamma values loses all precision.
func lbetaHalf(a float64) float64 {
	if a > 100 {
		// Asymptotic expansion of lgamma(a) - lgamma(a+1/2):
		//	-1/2 ln a + 1/(8a) - 1/(192a³) + 1/(640a⁵)
		//	- 17/(14336a⁷) + 31/(3072a⁹) + O(a⁻¹¹)
		la := math.Log(a)
		diff := -0.5*la + 1/(8*a) - 1/(192*math.Pow(a, 3)) +
			1/(640*math.Pow(a, 5)) - 17/(14336*math.Pow(a, 7)) +
			31/(3072*math.Pow(a, 9))
		return lgammaHalfPi + diff
	}
	return lgammaHalfPi + tLgamma(a) - tLgamma(a+0.5)
}

// raiseZero maps a value whose magnitude is below the smallest positive
// float64 to a signed smallest-normal surrogate, matching the classic
// Numerical Recipes treatment of zero denominators.
func raiseZero(z float64) float64 {
	if math.Abs(z) < math.SmallestNonzeroFloat64 {
		if z < 0 {
			return -math.SmallestNonzeroFloat64
		}
		return math.SmallestNonzeroFloat64
	}
	return z
}

// betaCF evaluates the modified-Lentz continued fraction component of
// the regularized incomplete beta in linear floating point and returns
// the converged factor F together with a convergence flag. This is the
// hot path: its inner loop is kept as lean as the original
// implementation (a single relative-step test per pair of recurrences).
// If the strict test cannot be met within the iteration budget — the
// regime of very large parameters that made the old code panic — it
// returns converged=false so the caller can use the log-space path.
func betaCF(x, a, b float64) (h float64, converged bool) {
	const (
		maxIter = 300
		epsilon = 3e-14
	)
	c := 1.0
	d := 1 / raiseZero(1-(a+b)*x/(a+1))
	h = d
	for m := 1; m <= maxIter; m++ {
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

		if math.Abs(hfac-1) < epsilon {
			return h, true
		}
	}
	return h, false
}

// betaLogCF is the log-space counterpart of betaCF. It runs the same
// Lentz recurrence in linear arithmetic (so the intermediate h itself
// cannot overflow the answer) and returns log|F| and the sign of F.
func betaLogCF(x, a, b float64) (lF float64, sign int) {
	const (
		tiny    = math.SmallestNonzeroFloat64
		maxIter = 2000
		eps     = 1e-15
	)
	sign = 1
	d := raiseZero(1 - (a+b)*x/(a+1))
	d = 1 / d
	h := d
	if h < 0 {
		sign = -1
	}
	c := 1.0
	stall := 0
	prevRel := math.Inf(1)
	for m := 1; m <= maxIter; m++ {
		mf := float64(m)

		numer := mf * (b - mf) * x / ((a + 2*mf - 1) * (a + 2*mf))
		d = 1 / raiseZero(1+numer*d)
		c = raiseZero(1 + numer/c)
		h *= d * c

		numer = -(a + mf) * (a + b + mf) * x / ((a + 2*mf) * (a + 2*mf + 1))
		d = 1 / raiseZero(1+numer*d)
		c = raiseZero(1 + numer/c)
		fac := d * c
		if fac < 0 {
			sign = -sign
		}
		h *= fac

		rel := math.Abs(fac - 1)
		if rel < eps {
			return math.Log(math.Abs(h)), sign
		}
		if rel >= prevRel {
			stall++
		} else {
			stall = 0
		}
		prevRel = rel
		if stall >= 10 {
			return math.Log(math.Abs(h)), sign
		}
	}
	return math.Log(math.Abs(h)), sign
}

// tLogSF returns log(SF(t; ν)) = log(Pr[T > t]) for a Student's-t
// variable T with ν degrees of freedom. It is defined for any finite
// or non-finite t and any ν > 0 and never panics.
func tLogSF(t, nu float64) float64 {
	if math.IsNaN(t) || math.IsNaN(nu) || !(nu > 0) {
		return math.NaN()
	}
	if math.IsInf(t, 1) {
		return math.Inf(-1) // SF(+Inf) = 0
	}
	if math.IsInf(t, -1) {
		return 0 // SF(-Inf) = 1, log 1 = 0
	}
	if t == 0 {
		return math.Log(0.5)
	}
	if t < 0 {
		// SF(-u) = 1 - SF(u); use -expm1 for a stable complement.
		r := -math.Expm1(tLogSF(-t, nu))
		if r <= 0 {
			return 0
		}
		return math.Log(r)
	}

	a := nu / 2
	// u = t²/ν, x = 1/(1+u) = ν/(ν+t²), with stable logs.
	lu := 2*math.Log(t) - math.Log(nu)
	lx := -log1pExp(lu)       // log x
	l1mx := lu - log1pExp(lu) // log(1-x)
	x := math.Exp(lx)
	if x == 0 && !math.IsInf(lx, -1) {
		x = math.SmallestNonzeroFloat64
	}

	// Pick the well-conditioned branch of the incomplete beta.
	if x < (a+1)/(a+0.5+2) {
		// log of the prefactor x^a (1-x)^(1/2) / (a B(a,1/2)).
		lBT := -lbetaHalf(a) + a*lx + 0.5*l1mx
		lF, _ := betaLogCF(x, a, 0.5)
		logI := lBT + lF - math.Log(a)
		return logI - math.Ln2
	}

	// Complement branch: evaluate the small term I_y(1/2,a),
	// y = 1-x, then log SF = -ln2 + log1p(-small).
	y := 1 - x
	ly := l1mx
	lBT := -lbetaHalf(a) + 0.5*ly + a*lx
	lF, _ := betaLogCF(y, 0.5, a)
	logSmall := lBT + lF - math.Log(0.5)
	s := -math.Expm1(logSmall) // 1 - small, stable
	if s <= 0 {
		return -math.Ln2
	}
	return -math.Ln2 + math.Log(s)
}

// tSF returns the Student's-t survival function Pr[T > t]. It uses the
// fast linear path whenever the result is representable in float64 and
// falls back to the log-space path in the deep tails. Very small values
// underflow to 0.
func tSF(t, nu float64) float64 {
	if math.IsNaN(t) || math.IsNaN(nu) || !(nu > 0) {
		return math.NaN()
	}
	if math.IsInf(t, 1) {
		return 0
	}
	if math.IsInf(t, -1) {
		return 1
	}
	if t == 0 {
		return 0.5
	}
	if t < 0 {
		// SF(-u) = 1 - SF(u).
		r := 1 - tSF(-t, nu)
		if r < 0 {
			return 0
		}
		return r
	}

	a := nu / 2
	x := nu / (nu + t*t)
	// Linear-space prefactor log, then exponentiate.
	lx := math.Log(x)
	l1mx := math.Log1p(-x)
	lbt := -lbetaHalf(a) + a*lx + 0.5*l1mx

	if x < (a+1)/(a+0.5+2) {
		bt := math.Exp(lbt)
		if bt > 0 && !math.IsInf(bt, 0) {
			f, ok := betaCF(x, a, 0.5)
			if ok {
				sf := 0.5 * bt * f / a
				if sf > 0 && !math.IsInf(sf, 0) && sf <= 1 {
					return sf
				}
			}
		}
	} else {
		// I_x(a,1/2) = 1 - I_{1-x}(1/2,a); SF = 1/2 (1 - small).
		y := 1 - x
		lbt2 := -lbetaHalf(a) + 0.5*math.Log(y) + a*lx
		bt2 := math.Exp(lbt2)
		if bt2 > 0 && !math.IsInf(bt2, 0) {
			f, ok := betaCF(y, 0.5, a)
			if ok {
				small := bt2 * f / 0.5
				if small >= 0 && small <= 1 {
					return 0.5 * (1 - small)
				}
			}
		}
	}

	// Deep-tail / non-finite fallback: evaluate entirely in log space.
	l := tLogSF(t, nu)
	if math.IsNaN(l) || l < math.Log(math.SmallestNonzeroFloat64) {
		return 0
	}
	return math.Exp(l)
}

// tCDF returns the Student's-t cumulative distribution function
// Pr[T ≤ t]. By symmetry CDF(t) = SF(-t), which avoids the inaccurate
// 1-SF subtraction for large positive t. Very small values underflow
// to 0.
func tCDF(t, nu float64) float64 {
	if math.IsNaN(t) || math.IsNaN(nu) || !(nu > 0) {
		return math.NaN()
	}
	return tSF(-t, nu)
}

// tLogCDF returns log(CDF(t; ν)) = log(Pr[T ≤ t]). By symmetry
// CDF(t) = SF(-t).
func tLogCDF(t, nu float64) float64 {
	return tLogSF(-t, nu)
}

// tLogPDF returns log of the Student's-t probability density at t.
func tLogPDF(t, nu float64) float64 {
	if math.IsNaN(t) || math.IsNaN(nu) || !(nu > 0) {
		return math.NaN()
	}
	a := nu / 2
	lu := 2*math.Log(math.Abs(t)) - math.Log(nu)
	return tLgamma(a+0.5) - tLgamma(a) - 0.5*math.Log(nu*math.Pi) -
		(a+0.5)*log1pExp(lu)
}

// tTailSeed builds a starting bracket seed for inverting a very small
// tail probability from the leading tail asymptote
//
//	log SF(x) ~ -ν log(x) + c,
//	c = log Γ((ν+1)/2) - log Γ(ν/2) - ½ log(νπ).
//
// The returned value is inflated so that it lies above the true root
// (its survival function is too small).
func tTailSeed(tailLog, nu float64) float64 {
	a := nu / 2
	c := tLgamma(a+0.5) - tLgamma(a) - 0.5*math.Log(nu*math.Pi)
	s := math.Exp((c-tailLog)/nu) * 1.5
	if s > 1e150 || math.IsNaN(s) {
		s = 1e150
	}
	return s
}

// cornishFisher returns the Cornish–Fisher expansion of the Student's-t
// quantile in terms of the standard-normal quantile z. It is an
// excellent seed (and nearly exact for large ν) in the body and
// moderate tails.
func cornishFisher(z, nu float64) float64 {
	z2 := z * z
	z3 := z2 * z
	z5 := z3 * z2
	z7 := z5 * z2
	return z + (z3+z)/(4*nu) +
		(5*z5+16*z3+3*z)/(96*nu*nu) +
		(3*z7+19*z5+17*z3-15*z)/(384*math.Pow(nu, 3))
}

// tInvCDF returns the Student's-t quantile x such that CDF(x; ν) = p,
// for 0 ≤ p ≤ 1 and ν > 0. It never panics. Extreme quantiles that
// exceed the representable range are clipped to ±1e100, matching the
// convention used by SciPy.
func tInvCDF(p, nu float64) float64 {
	if math.IsNaN(p) || math.IsNaN(nu) || p < 0 || p > 1 || !(nu > 0) {
		return math.NaN()
	}
	if p == 0 {
		return math.Inf(-1)
	}
	if p == 1 {
		return math.Inf(1)
	}
	if p == 0.5 {
		return 0 // the t-distribution is symmetric about zero
	}

	neg := p <= 0.5
	tail := p // always the smaller of p and 1-p, hence in (0, 0.5]
	if !neg {
		tail = 1 - p
	}
	if tail == 0 {
		if neg {
			return -1e100
		}
		return 1e100
	}
	target := math.Log(tail)

	var x float64
	if tail < 1e-12 {
		x = tTailSeed(target, nu)
	} else {
		z := -StdNormal.InvCDF(tail) // positive normal quantile
		x = cornishFisher(z, nu)
		if !(x > 0) {
			x = math.Max(1, z)
		}
	}

	// Establish a bracket [lo, hi] with logSF(lo) >= target >= logSF(hi).
	lo, hi := 0.0, math.Inf(1)
	if tLogSF(x, nu)-target < 0 {
		// Seed is above the root; walk it down.
		hi = x
		for i := 0; i < 2000; i++ {
			x *= 0.5
			if tLogSF(x, nu)-target >= 0 {
				lo = x
				break
			}
			hi = x
			if x == 0 {
				lo = math.SmallestNonzeroFloat64
				break
			}
		}
	} else {
		// Seed is at or below the root; walk it up.
		lo = x
		y := x
		for i := 0; i < 2000; i++ {
			y *= 2
			if y >= 1e150 {
				hi = 1e150
				break
			}
			if tLogSF(y, nu)-target <= 0 {
				hi = y
				break
			}
			lo = y
		}
		if math.IsInf(hi, 1) {
			hi = 1e150
		}
	}
	// If even the search ceiling still has too much survival, the root
	// is beyond the range where SciPy reports finite quantiles.
	if tLogSF(hi, nu)-target > 0 {
		if neg {
			return -1e100
		}
		return 1e100
	}

	// Bracketed Newton with geometric-bisection fallback. The Newton
	// direction comes from d/dx logSF = -pdf/SF.
	for i := 0; i < 200; i++ {
		f := tLogSF(x, nu) - target
		if math.Abs(f) < 1e-14 || hi-lo <= math.Abs(x)*1e-15 {
			break
		}
		d := math.Exp(tLogPDF(x, nu) - tLogSF(x, nu)) // -d/dx logSF
		xn := x + f/d
		if !(xn > lo && xn < hi) || math.IsNaN(xn) {
			xn = math.Sqrt(lo * hi)
			if xn == lo || xn == hi {
				break
			}
		}
		if tLogSF(xn, nu)-target >= 0 {
			lo = xn
		} else {
			hi = xn
		}
		x = xn
	}

	if x > 1e100 {
		x = 1e100
	}
	if neg {
		return -x
	}
	return x
}
