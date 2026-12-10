package backoff

import (
	"math"
	"sort"
	"testing"
	"time"
)

func TestBackOff(t *testing.T) {
	var (
		testInitialInterval     = 500 * time.Millisecond
		testRandomizationFactor = 0.1
		testMultiplier          = 2.0
		testMaxInterval         = 5 * time.Second
	)

	exp := NewExponentialBackOff()
	exp.InitialInterval = testInitialInterval
	exp.RandomizationFactor = testRandomizationFactor
	exp.Multiplier = testMultiplier
	exp.MaxInterval = testMaxInterval
	exp.Reset()

	var expectedResults = []time.Duration{500, 1000, 2000, 4000, 5000, 5000, 5000, 5000, 5000, 5000}
	for i, d := range expectedResults {
		expectedResults[i] = d * time.Millisecond
	}

	for _, expected := range expectedResults {
		assertEquals(t, expected, exp.currentInterval)
		// Assert that the next backoff falls in the expected range.
		var minInterval = expected - time.Duration(testRandomizationFactor*float64(expected))
		var maxInterval = expected + time.Duration(testRandomizationFactor*float64(expected))
		var actualInterval = exp.NextBackOff()
		if !(minInterval <= actualInterval && actualInterval <= maxInterval) {
			t.Error("error")
		}
	}
}

func TestGetRandomizedInterval(t *testing.T) {
	r := func(f float64) uint32 { return uint32(f * (1 << 32)) }
	// 33% chance of being 1.
	assertEquals(t, 1, getRandomValueFromInterval(0.5, r(0), 2))
	assertEquals(t, 1, getRandomValueFromInterval(0.5, r(0.33), 2))
	// 33% chance of being 2.
	assertEquals(t, 2, getRandomValueFromInterval(0.5, r(0.34), 2))
	assertEquals(t, 2, getRandomValueFromInterval(0.5, r(0.66), 2))
	// 33% chance of being 3.
	assertEquals(t, 3, getRandomValueFromInterval(0.5, r(0.67), 2))
	assertEquals(t, 3, getRandomValueFromInterval(0.5, r(0.99), 2))
}

func TestBackOffOverflow(t *testing.T) {
	var (
		testInitialInterval time.Duration = math.MaxInt64 / 2
		testMaxInterval     time.Duration = math.MaxInt64
		testMultiplier                    = 2.1
	)

	exp := NewExponentialBackOff()
	exp.InitialInterval = testInitialInterval
	exp.Multiplier = testMultiplier
	exp.MaxInterval = testMaxInterval
	exp.Reset()

	exp.NextBackOff()
	// Assert that when an overflow is possible, the current interval time.Duration is set to the max interval time.Duration.
	assertEquals(t, testMaxInterval, exp.currentInterval)
}

func TestBackOffRandomizedOverflow(t *testing.T) {
	exp := NewExponentialBackOff()
	exp.InitialInterval = math.MaxInt64
	exp.MaxInterval = math.MaxInt64
	exp.RandomizationFactor = 0.5
	exp.Reset()

	for range 100 {
		if next := exp.NextBackOff(); next < 0 {
			t.Fatalf("NextBackOff() = %d, want non-negative", next)
		}
	}
}

func assertEquals(t *testing.T, expected, value time.Duration) {
	if expected != value {
		t.Errorf("got: %d, expected: %d", value, expected)
	}
}

// nominal is the documented unrandomized interval for attempt k (0-based):
//
//	InitialInterval * Multiplier^k, capped at MaxInterval
func nominal(initial time.Duration, multiplier float64, max time.Duration, k int) float64 {
	return math.Min(float64(initial)*math.Pow(multiplier, float64(k)), float64(max))
}

// TestRandomizationStats checks the documented distribution of the returned
// values: every attempt's mean must match its nominal interval, the 10th and
// 90th percentiles must sit where the linear range puts them, and no value may
// leave the documented range. A large sample makes the mean stable; the
// tolerances (1% for the mean, 2% or 1.5ns for the percentiles, 1ns for the
// range) are the ones the behavior is specified with.
func TestRandomizationStats(t *testing.T) {
	const samples = 100000
	cases := []struct {
		initial    time.Duration
		multiplier float64
		random     float64
		max        time.Duration
	}{
		{7, 1.5, 0.5, time.Millisecond},       // nanosecond scale, fractional growth
		{3, 1.3, 0.25, 50 * time.Millisecond}, // non-integer percentiles
		{time.Second, 2, 0.5, time.Hour},      // random factor at its maximum
		{DefaultInitialInterval, DefaultMultiplier, DefaultRandomizationFactor, DefaultMaxInterval}, // default configuration
		{time.Hour, 1.3, 0.1, 10 * time.Hour},                                                       // hour-scale intervals
		{2 * time.Hour, 2, 0.5, 100 * time.Hour},                                                    // capped phase
		{7, 1.7, 0.05, time.Millisecond},                                                            // width under a nanosecond at first
	}
	for _, c := range cases {
		b := &ExponentialBackOff{
			InitialInterval:     c.initial,
			RandomizationFactor: c.random,
			Multiplier:          c.multiplier,
			MaxInterval:         c.max,
		}
		vals := make([]float64, samples)
		for k := 0; k < 16; k++ {
			for s := range vals {
				b.Reset()
				var v time.Duration
				for j := 0; j <= k; j++ {
					v = b.NextBackOff()
				}
				vals[s] = float64(v)
			}
			sort.Float64s(vals)
			nom := nominal(c.initial, c.multiplier, c.max, k)
			// A duration is an integer number of nanoseconds, so a nominal value
			// under 3ns has no integer within 1% of it; the requirement cannot be
			// met by any implementation. (A narrow randomized range is not exempt:
			// stochastic rounding keeps its mean exact.)
			if c.random > 0 && nom < 3 {
				continue
			}
			var sum float64
			for _, v := range vals {
				sum += v
			}
			if mean := sum / samples; math.Abs(mean-nom) > 0.01*nom {
				t.Errorf("%+v attempt %d: mean %.1f, nominal %.1f (off by %.1f%%)",
					c, k+1, mean, nom, (mean-nom)/nom*100)
			}
			lo := nom * (1 - c.random)
			hi := nom * (1 + c.random)
			wantP10 := lo + 0.1*(hi-lo)
			wantP90 := lo + 0.9*(hi-lo)
			tolerance := func(want float64) float64 { return math.Max(0.02*nom, 1.5) }
			if p10 := vals[samples/10]; math.Abs(p10-wantP10) > tolerance(wantP10) {
				t.Errorf("%+v attempt %d: p10 %.1f, want %.1f", c, k+1, p10, wantP10)
			}
			if p90 := vals[samples*9/10]; math.Abs(p90-wantP90) > tolerance(wantP90) {
				t.Errorf("%+v attempt %d: p90 %.1f, want %.1f", c, k+1, p90, wantP90)
			}
			if vals[0] < lo-1 || vals[samples-1] > hi+1 {
				t.Errorf("%+v attempt %d: values in [%.1f, %.1f], documented [%.1f, %.1f]",
					c, k+1, vals[0], vals[samples-1], lo, hi)
			}
		}
	}
}

// TestNoRandomizationSequence checks that a zero randomization factor produces
// the exact deterministic sequence from the documentation, including the capped
// phase, and that nothing depends on the random generator.
func TestNoRandomizationSequence(t *testing.T) {
	cases := []struct {
		initial    time.Duration
		multiplier float64
		max        time.Duration
	}{
		{7, 1.5, time.Millisecond},
		{DefaultInitialInterval, DefaultMultiplier, DefaultMaxInterval},
		{time.Hour, 1.3, 24 * time.Hour},
	}
	for _, c := range cases {
		b := &ExponentialBackOff{InitialInterval: c.initial, Multiplier: c.multiplier, MaxInterval: c.max}
		b.Reset()
		if got := b.NextBackOff(); got != c.initial {
			t.Errorf("%+v: first value %d, want initial interval", c, got)
		}
		for k := 1; k < 60; k++ {
			got := b.NextBackOff()
			want := time.Duration(math.Round(nominal(c.initial, c.multiplier, c.max, k)))
			if diff := got - want; diff < -time.Nanosecond || diff > time.Nanosecond {
				t.Fatalf("%+v attempt %d: %d, want %d", c, k+1, got, want)
			}
		}
	}
}

// TestZeroValueWithoutReset checks that a zero-value ExponentialBackOff starts
// from its initial interval without calling Reset.
func TestZeroValueWithoutReset(t *testing.T) {
	var b ExponentialBackOff
	b.InitialInterval = 5 * time.Second
	b.Multiplier = 2
	b.MaxInterval = time.Minute
	if got := b.NextBackOff(); got != 5*time.Second {
		t.Errorf("zero value: first value %d, want %d", got, 5*time.Second)
	}
}

// TestInitialIntervalNearMax checks that intervals near math.MaxInt64 never
// overflow into a negative duration, with and without randomization.
func TestInitialIntervalNearMax(t *testing.T) {
	for _, random := range []float64{0, 0.1, 0.5} {
		for _, multiplier := range []float64{1.3, 2, 2.1} {
			b := &ExponentialBackOff{
				InitialInterval:     math.MaxInt64 - 100,
				RandomizationFactor: random,
				Multiplier:          multiplier,
				MaxInterval:         math.MaxInt64,
			}
			b.Reset()
			for i := 0; i < 100; i++ {
				if v := b.NextBackOff(); v < 0 {
					t.Fatalf("random=%v multiplier=%v: negative value %d", random, multiplier, v)
				}
			}
		}
	}
	b := &ExponentialBackOff{
		InitialInterval:     math.MaxInt64,
		RandomizationFactor: 0.5,
		Multiplier:          1.5,
		MaxInterval:         math.MaxInt64,
	}
	b.Reset()
	for i := 0; i < 20; i++ {
		if v := b.NextBackOff(); v < 0 {
			t.Fatalf("initial interval at MaxInt64: negative value %d", v)
		}
	}
}

func BenchmarkNextBackOff(b *testing.B) {
	bo := NewExponentialBackOff()
	b.ReportAllocs()
	for i := 0; i < b.N; i++ {
		if i%32 == 0 {
			bo.Reset()
		}
		bo.NextBackOff()
	}
}
