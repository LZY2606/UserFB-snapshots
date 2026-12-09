// Copyright 2024 The Go Authors. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

package mathx

import (
	"math"
	"testing"
)

func relErr(got, want float64) float64 {
	if want == 0 {
		return math.Abs(got)
	}
	return math.Abs(got/want - 1)
}

// TestBetaIncAccurate covers the regularized incomplete beta across
// small, medium and very large parameters. The large-parameter rows
// are the regime where the original implementation aborted with
// "betainc: a or b too big; failed to converge".
//
// Reference values are SciPy special.betainc.
func TestBetaIncAccurate(t *testing.T) {
	cases := []struct {
		a, b, x, want float64
	}{
		{0.5, 3, 0.5, 9.5017473722e-01},
		{1, 3, 0.5, 8.7500000000e-01},
		{3.5, 10, 0.2, 3.3902356524e-01},
		{10, 100, 0.05, 4.6701684353e-02},
		{10000, 0.5, 0.99, 1.2625309555e-45},
		{1e6, 0.5, 0.9999, 2.0780712800e-45},
		{0.5, 1e6, 1e-12, 1.1283786499e-03},
		{1e6, 1e6, 0.5, 5.0000000000e-01},
		{5000, 5000, 0.49, 2.2742032325e-02},
		{100, 2, 0.98, 3.9785866768e-01},
		{3, 0.5, 0.8, 2.6656970338e-01},
		{0.25, 0.25, 1e-100, 5.3935260119e-26},
	}
	for _, c := range cases {
		got := BetaInc(c.x, c.a, c.b)
		if e := relErr(got, c.want); e > 1e-8 {
			t.Errorf("BetaInc(x=%g,a=%g,b=%g)=%.10g want %.10g rel=%g",
				c.x, c.a, c.b, got, c.want, e)
		}
	}
}

// TestBetaIncSymmetry verifies I_x(a,b) + I_{1-x}(b,a) == 1, including
// for parameters large enough to have panicked before.
func TestBetaIncSymmetry(t *testing.T) {
	for _, c := range []struct{ a, b, x float64 }{
		{0.5, 3, 0.5}, {100, 100, 0.3}, {1e5, 0.5, 0.999},
		{1e6, 1e6, 0.5}, {5000, 5000, 0.49},
	} {
		got := BetaInc(c.x, c.a, c.b) + BetaInc(1-c.x, c.b, c.a)
		if e := math.Abs(got - 1); e > 1e-8 {
			t.Errorf("symmetry a=%g b=%g x=%g sum=%g err=%g",
				c.a, c.b, c.x, got, e)
		}
	}
}

// TestBetaIncNoPanic drives extreme inputs; the function must return a
// finite value in [0,1] (or NaN for out-of-range x) and never panic.
func TestBetaIncNoPanic(t *testing.T) {
	params := []float64{1e-300, 0.5, 1, 100, 1e6, 1e8, math.MaxFloat64}
	xs := []float64{0, 1, 1e-300, 0.5, 1 - 1e-12, math.NaN(), -1, 2,
		math.Inf(1), math.Inf(-1)}
	for _, a := range params {
		for _, b := range params {
			for _, x := range xs {
				got := BetaInc(x, a, b)
				if math.IsNaN(got) {
					if x >= 0 && x <= 1 && !math.IsNaN(x) {
						t.Errorf("unexpected NaN BetaInc(%g,%g,%g)", x, a, b)
					}
					continue
				}
				if got < 0 || got > 1 || math.IsInf(got, 0) {
					t.Errorf("BetaInc(%g,%g,%g)=%g out of [0,1]", x, a, b, got)
				}
			}
		}
	}
}

// TestGammaIncAccurate checks the regularized gamma functions against
// SciPy, including large shape parameters.
func TestGammaIncAccurate(t *testing.T) {
	inc := []struct {
		a, x, p, q float64
	}{
		{1, 1, 6.3212055883e-01, 3.6787944117e-01},
		{2, 5, 9.5957231801e-01, 4.0427681995e-02},
		{0.5, 1, 8.4270079295e-01, 1.5729920705e-01},
		{5, 2, 5.2653017344e-02, 9.4734698266e-01},
		{100, 50, 3.2000653246e-10, 9.9999999968e-01},
		{1e6, 1e6, 5.0013298076e-01, 4.9986701924e-01},
		{0.5, 1e-6, 1.1283787910e-03, 9.9887162121e-01},
	}
	for _, c := range inc {
		if e := relErr(GammaInc(c.a, c.x), c.p); e > 1e-8 {
			t.Errorf("GammaInc(%g,%g)=%.10g want %.10g rel=%g",
				c.a, c.x, GammaInc(c.a, c.x), c.p, e)
		}
		if e := relErr(GammaIncComp(c.a, c.x), c.q); e > 1e-8 {
			t.Errorf("GammaIncComp(%g,%g)=%.10g want %.10g rel=%g",
				c.a, c.x, GammaIncComp(c.a, c.x), c.q, e)
		}
	}
}

// TestGammaIncNoPanic ensures the gamma helpers never panic on extreme
// or degenerate inputs.
func TestGammaIncNoPanic(t *testing.T) {
	for _, a := range []float64{1e-300, 0.5, 100, 1e6, 1e8, math.MaxFloat64} {
		for _, x := range []float64{0, 1e-300, 1, 1e6, 1e100, math.MaxFloat64} {
			_ = GammaInc(a, x)
			_ = GammaIncComp(a, x)
		}
	}
}
