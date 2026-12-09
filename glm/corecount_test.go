package glm

import (
	"runtime"
	"testing"
)

// TestCoreCountInvariance checks that the fitted coefficients are
// exactly the same regardless of how many CPUs are available.  The
// accumulation of the moment matrices is done over fixed-size blocks
// that are reduced in a fixed order, so the result does not depend on
// the number of worker goroutines.
func TestCoreCountInvariance(t *testing.T) {

	prev := runtime.GOMAXPROCS(0)
	defer runtime.GOMAXPROCS(prev)

	// A few different sizes so that both the serial and the
	// concurrent code paths are exercised, and so that the
	// observation count is not a multiple of the block size.
	for _, n := range []int{777, 1031, 5000} {
		data := invTestData(n, PoissonFamily, true, true, 42)
		var base []float64
		for _, procs := range []int{1, 2, 3, 4, 8} {
			if procs > prev {
				continue
			}
			runtime.GOMAXPROCS(procs)
			params := invTestFit(t, data, PoissonFamily, true, true)
			if base == nil {
				base = params
				continue
			}
			for j := range params {
				if params[j] != base[j] {
					t.Fatalf("n=%d: parameter %d differs with %d CPUs: %.17g != %.17g",
						n, j, procs, params[j], base[j])
				}
			}
		}
	}
}
