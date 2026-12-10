package limit

import (
	"math"
	"math/rand"
	"testing"
)

// TestGradient2ScaleInvarianceInStream checks the limit trajectory is identical when the whole RTT
// stream is multiplied by a constant (i.e. the algorithm does not depend on the time unit).
func TestGradient2ScaleInvarianceInStream(t *testing.T) {
	t.Parallel()

	// Samples are integral and divisible by 1000 so that scaling by any of the time units below is
	// lossless (a downscale would otherwise be dominated by int64 truncation, not the algorithm).
	rng := rand.New(rand.NewSource(7))
	samples := make([]int64, 30000)
	for i := range samples {
		base := 10e6 * math.Exp(rng.NormFloat64())
		if i > 15000 && i < 21000 {
			base *= 6 // stretch: an overload in the middle of the stream
		}
		samples[i] = int64(math.Round(base/1000)) * 1000
	}

	trajectory := func(scale float64) []int {
		l := NewDefaultGradient2Limit("scale", NoopLimitLogger{}, nil)
		out := make([]int, len(samples))
		for i, s := range samples {
			l.OnSample(int64(i), int64(float64(s)*scale), l.EstimatedLimit(), false)
			out[i] = l.EstimatedLimit()
		}
		return out
	}

	base := trajectory(1)
	for _, scale := range []float64{1e-3, 1e3, 1e6} {
		got := trajectory(scale)
		for i := range base {
			if got[i] != base[i] {
				t.Fatalf("limit trajectory changed with RTT scale %g at sample %d: %d vs %d", scale, i, got[i], base[i])
			}
		}
	}
}
