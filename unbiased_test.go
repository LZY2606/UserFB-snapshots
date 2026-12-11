// Copyright 2019, LightStep Inc.

package varopt_test

import (
	"math"
	"math/rand"
	"testing"

	"github.com/lightstep/varopt"
	"github.com/stretchr/testify/require"
)

// TestUnbiasedGrouping replays a fixed heavy-tailed weighted stream
// through many independent reservoirs and checks that the per-group
// mean of the adjusted-weight sums matches the true group totals.
// This is a regression test for a bug where the eviction scan ejected
// the wrong element of the candidate set, biasing group estimates
// whenever weights spanned multiple orders of magnitude.
//
// The stream and all sampler seeds are fixed, so the z-scores are
// deterministic; the bounds below leave a wide margin around both the
// observed unbiased values (|z| < 1) and the biased ones (|z| > 40).
func TestUnbiasedGrouping(t *testing.T) {
	const (
		spans    = 3000
		capacity = 64
		trials   = 20000
	)

	type svc struct {
		share float64
		mu    float64
		sigma float64
	}
	services := []svc{
		{0.40, 0.0, 0.4},
		{0.25, 1.5, 1.2},
		{0.20, -1.0, 2.5},
		{0.10, 4.0, 3.0},
		{0.05, -4.0, 0.3},
	}

	gen := rand.New(rand.NewSource(1))
	group := make([]int, spans)
	weights := make([]float64, spans)
	truth := make([]float64, len(services))
	for i := range group {
		u, s := gen.Float64(), 0
		for s < len(services)-1 && u >= services[s].share {
			u -= services[s].share
			s++
		}
		group[i] = s
		weights[i] = math.Exp(services[s].mu + services[s].sigma*gen.NormFloat64())
		truth[s] += weights[i]
	}

	sum := make([]float64, len(services))
	sumSq := make([]float64, len(services))
	est := make([]float64, len(services))
	rnd := rand.New(rand.NewSource(1001))
	sampler := varopt.New[int](capacity, rnd)

	for trial := 0; trial < trials; trial++ {
		sampler.Reset()
		for i := range group {
			_, err := sampler.Add(group[i], weights[i])
			require.NoError(t, err)
		}
		for s := range est {
			est[s] = 0
		}
		for i := 0; i < sampler.Size(); i++ {
			it, w := sampler.Get(i)
			est[it] += w
		}
		for s := range est {
			sum[s] += est[s]
			sumSq[s] += est[s] * est[s]
		}
	}

	n := float64(trials)
	for s := range services {
		mean := sum[s] / n
		sd := math.Sqrt(math.Max(sumSq[s]/n-mean*mean, 0) / n)
		require.Positive(t, sd)
		z := (mean - truth[s]) / sd
		require.Less(t, math.Abs(z), 5.5, "service %d: mean estimate %v vs truth %v (z=%.1f)", s, mean, truth[s], z)
	}
}

// TestWeightConservation checks that the adjusted weights in the
// sample always sum to the total weight added.
func TestWeightConservation(t *testing.T) {
	rnd := rand.New(rand.NewSource(7))
	for trial := 0; trial < 200; trial++ {
		n := 1 + rnd.Intn(500)
		k := 1 + rnd.Intn(64)
		v := varopt.New[int](k, rnd)
		for i := 0; i < n; i++ {
			var w float64
			switch rnd.Intn(4) {
			case 0:
				w = math.Exp(4 + 3*rnd.NormFloat64())
			case 1:
				w = math.Exp(-4 + 0.3*rnd.NormFloat64())
			case 2:
				w = 1 + rnd.Float64()
			default:
				w = rnd.ExpFloat64() * 1e6
			}
			_, err := v.Add(i, w)
			require.NoError(t, err)
		}
		sum := 0.0
		for i := 0; i < v.Size(); i++ {
			_, w := v.Get(i)
			sum += w
		}
		require.InEpsilon(t, v.TotalWeight(), sum, 1e-9)
	}
}

// TestPow2ScaleInvariance checks that multiplying every weight by a
// power of two selects the same items in the same order (given the
// same random source) and scales the adjusted weights by the same
// factor.
func TestPow2ScaleInvariance(t *testing.T) {
	for trial := 0; trial < 50; trial++ {
		seed := int64(1000 + trial)
		stream := rand.New(rand.NewSource(int64(trial)))
		k := 1 + trial%64
		mul := math.Ldexp(1, -10+trial%21)

		v1 := varopt.New[int](k, rand.New(rand.NewSource(seed)))
		v2 := varopt.New[int](k, rand.New(rand.NewSource(seed)))
		for i := 0; i < 300; i++ {
			w := math.Exp(3*stream.NormFloat64()) + 1e-3
			_, err1 := v1.Add(i, w)
			_, err2 := v2.Add(i, w*mul)
			require.NoError(t, err1)
			require.NoError(t, err2)
		}

		require.Equal(t, v1.Size(), v2.Size())
		require.Equal(t, v1.Tau()*mul, v2.Tau())
		for i := 0; i < v1.Size(); i++ {
			it1, a1 := v1.Get(i)
			it2, a2 := v2.Get(i)
			require.Equal(t, it1, it2)
			require.Equal(t, a1*mul, a2)
			require.Equal(t, v1.GetOriginalWeight(i)*mul, v2.GetOriginalWeight(i))
		}
	}
}
