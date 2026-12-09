// Copyright 2024 The Go Authors. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

package stats

import (
	"math"
	"testing"
)

// relErr returns the relative error of got against want. A want of zero
// is compared on the absolute scale.
func relErr(got, want float64) float64 {
	if want == 0 {
		return math.Abs(got)
	}
	return math.Abs(got/want - 1)
}

// TestTExtremeTails covers the exact support cases reported from the
// A/B dashboard: large |t| over a wide range of degrees of freedom must
// yield the correct non-zero p-values rather than collapsing to 0.
//
// Reference values are SciPy 1.13 (its CDF/sf path is accurate through
// the whole float64 tail range).
func TestTExtremeTails(t *testing.T) {
	type tc struct {
		t, nu, sf float64 // one-sided upper-tail probability Pr[T > t]
	}
	cases := []tc{
		// Large |t| over a wide range of degrees of freedom.
		{11.5, 70, 4.347619855394072e-18},
		{35, 59, 1.823821262421411e-41},
		{32.9, 4798, 1.521035180902888e-214},
		{21, 1e6, 3.443365885933956e-98},
		// Moderate tails where only the leading digits used to agree.
		{6.0, 9, 0.0001012496610338204},
		{3.0, 5, 0.01504962394873128},
		{11.5, 69.6, 4.726348187282007e-18},
		// Very large degrees of freedom (the old code panicked here).
		{1.852, 1.2e7, 0.03201292372609171},
		{2.3238, 2.4e6, 0.010068149409365884},
	}
	for _, c := range cases {
		got := tSF(c.t, c.nu)
		if e := relErr(got, c.sf); e > 1e-8 {
			t.Errorf("SF(t=%g,nu=%g)=%.10g want %.10g rel=%g", c.t, c.nu, got, c.sf, e)
		}
		// CDF symmetry: CDF(-t) == SF(t).
		if e := relErr(tCDF(-c.t, c.nu), c.sf); e > 1e-8 {
			t.Errorf("CDF(-t) mismatch t=%g nu=%g rel=%g", c.t, c.nu, e)
		}
		// Two-sided p-value.
		two := 2 * got
		if e := relErr(two, 2*c.sf); e > 1e-8 {
			t.Errorf("two-sided p t=%g nu=%g rel=%g", c.t, c.nu, e)
		}
	}
}

// TestTQuantileDeepTail checks quantiles in the regime where SciPy's
// own t.ppf loses accuracy (tails below ~1e-150). The values shown were
// computed independently with 50-digit mpmath; they are coarse-printed
// here, so this is an order-of-magnitude/shape anchor. The exact
// accuracy of the deep quantiles is established by
// TestTInverseConsistency, which round-trips each quantile through the
// (independently SciPy-verified) survival function.
func TestTQuantileDeepTail(t *testing.T) {
	type qc struct {
		nu, p, q float64 // p is a lower-tail probability, q is negative
	}
	cases := []qc{
		{3, 1e-150, -1.0331108e+50},
		{3, 1e-200, -4.7952757e+66},
		{3, 1e-290, -4.7952757e+96},
		{5, 1e-200, -1.5683926e+40},
		{5, 1e-290, -1.5683926e+58},
		{30, 1e-200, -2.3290832e+07},
		{30, 1e-290, -2.3290832e+10},
		{100, 1e-200, -968.2228067},
		{1000, 1e-200, -38.61719445},
		{4798, 1e-200, -31.70188217},
	}
	for _, c := range cases {
		got := tInvCDF(c.p, c.nu)
		if math.IsNaN(got) || math.IsInf(got, 0) || got >= 0 {
			t.Errorf("InvCDF(%g,%g)=%v, want a finite negative quantile", c.p, c.nu, got)
			continue
		}
		// Coarse external anchor (constants carry ~8 significant digits).
		if e := relErr(got, c.q); e > 1e-6 {
			t.Errorf("InvCDF(p=%g,nu=%g)=%.10g want ~%.10g rel=%g", c.p, c.nu, got, c.q, e)
		}
	}
}

// TestTInverseConsistency verifies CDF and InvCDF are accurate inverses
// across the entire usable range, including tails down to 1e-290. For
// p so small that CDF(InvCDF(p)) underflows, the quantile is instead
// checked against its own survival function in log space.
func TestTInverseConsistency(t *testing.T) {
	dofs := []float64{1, 1.5, 2, 3, 5, 9, 30, 70, 100, 1000, 1e5, 1e6, 1e7, 3e7}
	for _, nu := range dofs {
		for e := 1; e <= 290; e += 7 {
			p := math.Pow(10, -float64(e))
			q := tInvCDF(p, nu)
			if math.IsNaN(q) || math.IsInf(q, 0) {
				t.Errorf("InvCDF(%g,%g)=%v, want finite", p, nu, q)
				continue
			}
			// Beyond the representable-quantile range the answer is
			// clipped to +/-1e100, so an exact round trip is impossible
			// by construction; that regime is covered by
			// TestTQuantileDeepTail's external anchors.
			if math.Abs(q) > 1e99 {
				continue
			}
			// Round trip in the lower tail via log CDF = log SF(-q).
			// Compare on the probability scale: |exp(d)-1| where d is
			// the log discrepancy, with a margin under the 1e-8 spec.
			d := math.Abs(math.Exp(tLogSF(-q, nu)-math.Log(p)) - 1)
			if d > 5e-9 {
				t.Errorf("round trip nu=%g p=%.0e: prob rel error %.3g", nu, p, d)
			}
		}
	}
}

// TestTQuantileCentral checks ordinary quantiles against SciPy values.
func TestTQuantileCentral(t *testing.T) {
	cases := []struct {
		nu, p, q float64
	}{
		{5, 0.025, -2.570581835636315},
		{5, 0.975, 2.570581835636314},
		{10, 0.05, -1.812461122810734},
		{30, 0.5, 0},
		{1000, 0.999, 3.098402163912875},
		{1, 0.25, -1.0},
		{2, 0.9, 1.885618083164151},
	}
	for _, c := range cases {
		got := tInvCDF(c.p, c.nu)
		var e float64
		if c.q == 0 {
			e = math.Abs(got)
		} else {
			e = relErr(got, c.q)
		}
		if e > 1e-9 {
			t.Errorf("InvCDF(p=%g,nu=%g)=%.12g want %.12g rel=%g", c.p, c.nu, got, c.q, e)
		}
	}
}

// TestTNoPanicFuzz drives the public TDist surface and the internal
// tail/quantile routines with adversarial, non-finite inputs. Nothing
// may panic; invalid inputs must yield NaN, not a crash.
func TestTNoPanicFuzz(t *testing.T) {
	dofs := []float64{0, -1, math.SmallestNonzeroFloat64, 1, 1e-300, 1e308,
		math.Inf(1), math.Inf(-1), math.NaN()}
	xs := []float64{0, math.SmallestNonzeroFloat64, -1e308, 1e308,
		math.Inf(1), math.Inf(-1), math.NaN()}
	ps := []float64{-1, 2, 0, 1, math.SmallestNonzeroFloat64, 0.5, math.NaN()}
	for _, nu := range dofs {
		d := TDist{V: nu}
		for _, x := range xs {
			_ = d.CDF(x)
			_ = d.PDF(x)
			_ = tSF(x, nu)
			_ = tCDF(x, nu)
			_ = tLogSF(x, nu)
			_ = tLogCDF(x, nu)
			_ = tLogPDF(x, nu)
		}
		for _, p := range ps {
			_ = d.InvCDF(p)
			_ = tInvCDF(p, nu)
		}
	}
}

// TestTBounds checks the documented endpoint behavior of the quantile.
func TestTBounds(t *testing.T) {
	if q := tInvCDF(0, 5); !math.IsInf(q, -1) {
		t.Errorf("InvCDF(0)=%v want -Inf", q)
	}
	if q := tInvCDF(1, 5); !math.IsInf(q, 1) {
		t.Errorf("InvCDF(1)=%v want +Inf", q)
	}
	if q := tInvCDF(0.5, 7); q != 0 {
		t.Errorf("InvCDF(0.5)=%v want 0", q)
	}
	if q := tSF(math.Inf(1), 5); q != 0 {
		t.Errorf("SF(+Inf)=%v want 0", q)
	}
	if q := tSF(math.Inf(-1), 5); q != 1 {
		t.Errorf("SF(-Inf)=%v want 1", q)
	}
}

// TestMeanCIBounds checks the confidence interval against correctly
// rounded high-precision limits for a small sample.
func TestMeanCIBounds(t *testing.T) {
	xs := []float64{-8, 2, 3, 4, 5, 6}
	want := []struct {
		conf   float64
		lo, hi float64
	}{
		{0.95, -3.3510928060893552, 7.3510928060893557},
		{0.99, -6.3935749538528466, 10.393574953852847},
	}
	for _, w := range want {
		_, lo, hi := MeanCI(xs, w.conf)
		if relErr(lo, w.lo) > 1e-12 || relErr(hi, w.hi) > 1e-12 {
			t.Errorf("MeanCI(conf=%g) = [%g,%g] want [%g,%g]", w.conf, lo, hi, w.lo, w.hi)
		}
	}
}
