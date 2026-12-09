// Copyright 2015 The Go Authors. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

package stats

import "math"

// A TDist is a Student's t-distribution with V degrees of freedom.
type TDist struct {
	V float64
}

// PDF returns the value of the probability density function of the
// Student's t-distribution at x.
func (t TDist) PDF(x float64) float64 {
	l := tLogPDF(x, t.V)
	if math.IsNaN(l) {
		return math.NaN()
	}
	return math.Exp(l)
}

// CDF returns the cumulative distribution function Pr[T ≤ x]. It is
// accurate across the full range of degrees of freedom and down to
// tail probabilities of about 1e-308; smaller values underflow to 0.
// It never panics.
func (t TDist) CDF(x float64) float64 {
	if math.IsNaN(x) || math.IsNaN(t.V) || !(t.V > 0) {
		return math.NaN()
	}
	return tCDF(x, t.V)
}

// InvCDF returns the quantile (inverse CDF) of the Student's
// t-distribution: the value x for which CDF(x) = p. For p == 0 or
// p == 1 it returns -Inf or +Inf. Extreme quantiles beyond the
// representable range are clipped to ±1e100, matching SciPy. It never
// panics.
func (t TDist) InvCDF(p float64) float64 {
	return tInvCDF(p, t.V)
}

func (t TDist) Bounds() (float64, float64) {
	return -4, 4
}
