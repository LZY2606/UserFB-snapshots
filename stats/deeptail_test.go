package stats

import (
	"math"
	"testing"
)

func TestTDeepestRepresentableTails(t *testing.T) {
	// A quantile whose tail is near 1e-290 must still round-trip and be
	// represented as a non-zero probability.
	for _, nu := range []float64{3, 30, 1000, 1e6} {
		q := tInvCDF(1e-290, nu)
		if math.IsNaN(q) || q >= 0 {
			t.Fatalf("InvCDF(1e-290,%g)=%v", nu, q)
		}
		// CDF(q) should be ~1e-290 (lower tail). Use log form to avoid
		// losing the value to underflow during comparison.
		logP := tLogCDF(q, nu)
		wantLog := math.Log(1e-290)
		if d := math.Abs(math.Exp(logP-wantLog) - 1); d > 1e-7 {
			t.Errorf("nu=%g deep logCDF=%v want ~%v", nu, logP, wantLog)
		}
		// Linear probability should be non-zero above the float floor.
		if p := tCDF(q, nu); p == 0 && 1e-290 > math.SmallestNonzeroFloat64 {
			t.Errorf("nu=%g CDF at 1e-290 quantile underflowed to 0", nu)
		}
	}

	// The smallest positive float64 probability must not panic; its
	// quantile is a finite (clipped) value.
	for _, nu := range []float64{1, 3, 1000} {
		q := tInvCDF(math.SmallestNonzeroFloat64, nu)
		if math.IsNaN(q) || math.IsInf(q, 0) {
			t.Errorf("InvCDF(smallest,%g)=%v", nu, q)
		}
	}

	// A value below the representable floor yields 0, which is allowed.
	if got := tSF(1e150, 5); got != 0 {
		t.Errorf("SF(1e150,5)=%g, want 0", got)
	}
}

func TestTAllAlternativesNoPanic(t *testing.T) {
	funcs := []func() (float64, bool){
		func() (float64, bool) {
			r, err := TwoSampleTTest(benchSummary{30, 5, 2}, benchSummary{30, 4, 2}, LocationDiffers)
			return r.P, err == nil
		},
		func() (float64, bool) {
			r, err := TwoSampleWelchTTest(benchSummary{30, 5, 2}, benchSummary{25, 4, 3}, LocationLess)
			return r.P, err == nil
		},
		func() (float64, bool) {
			r, err := OneSampleTTest(benchSummary{30, 5, 2}, 0, LocationGreater)
			return r.P, err == nil
		},
		func() (float64, bool) {
			r, err := PairedTTest(
				[]float64{1, 2, 3, 4, 5}, []float64{0, 1, 1, 3, 2}, 0, LocationDiffers)
			return r.P, err == nil
		},
	}
	for i, f := range funcs {
		p, ok := f()
		if !ok || math.IsNaN(p) || p < 0 || p > 1 {
			t.Errorf("alt case %d: p=%v ok=%v", i, p, ok)
		}
	}
}
