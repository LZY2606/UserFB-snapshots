package backoff

import (
	"math"
	"math/rand/v2"
	"time"
)

/*
ExponentialBackOff is a backoff implementation that increases the backoff
period for each retry attempt using a randomization function that grows exponentially.

NextBackOff() is calculated using the following formula:

	randomized interval =
	    RetryInterval * (random value in range [1 - RandomizationFactor, 1 + RandomizationFactor])

In other words NextBackOff() will range between the randomization factor
percentage below and above the retry interval.

For example, given the following parameters:

	RetryInterval = 2
	RandomizationFactor = 0.5
	Multiplier = 2

the actual backoff period used in the next retry attempt will range between 1 and 3 seconds,
multiplied by the exponential, that is, between 2 and 6 seconds.

Note: MaxInterval caps the RetryInterval and not the randomized interval.

Example: Given the following default arguments, for 9 tries the sequence will be:

	Request #  RetryInterval (seconds)  Randomized Interval (seconds)

	 1          0.5                     [0.25,   0.75]
	 2          0.75                    [0.375,  1.125]
	 3          1.125                   [0.562,  1.687]
	 4          1.687                   [0.8435, 2.53]
	 5          2.53                    [1.265,  3.795]
	 6          3.795                   [1.897,  5.692]
	 7          5.692                   [2.846,  8.538]
	 8          8.538                   [4.269, 12.807]
	 9         12.807                   [6.403, 19.210]

Note: Implementation is not thread-safe.
*/
type ExponentialBackOff struct {
	InitialInterval     time.Duration
	RandomizationFactor float64
	Multiplier          float64
	MaxInterval         time.Duration

	// currentInterval is the nominal interval for the next attempt, rounded to
	// the nearest nanosecond (time.Duration cannot hold a fraction).
	currentInterval time.Duration
	// rawInterval is the exact nominal interval, kept as a float so that the
	// fractional nanoseconds lost by currentInterval are not lost from the
	// growth sequence.
	rawInterval float64
	// currentIntervalValid reports whether the interval fields have been
	// initialized, either by Reset or by a previous NextBackOff call.
	currentIntervalValid bool
}

// Default values for ExponentialBackOff.
const (
	DefaultInitialInterval     = 500 * time.Millisecond
	DefaultRandomizationFactor = 0.5
	DefaultMultiplier          = 1.5
	DefaultMaxInterval         = 60 * time.Second
)

// NewExponentialBackOff creates an instance of ExponentialBackOff using default values.
func NewExponentialBackOff() *ExponentialBackOff {
	return &ExponentialBackOff{
		InitialInterval:     DefaultInitialInterval,
		RandomizationFactor: DefaultRandomizationFactor,
		Multiplier:          DefaultMultiplier,
		MaxInterval:         DefaultMaxInterval,
	}
}

// Reset the interval back to the initial retry interval and restarts the timer.
// Reset must be called before using b.
func (b *ExponentialBackOff) Reset() {
	b.resetInterval()
}

func (b *ExponentialBackOff) resetInterval() {
	b.currentInterval = b.InitialInterval
	b.rawInterval = float64(b.InitialInterval)
	b.currentIntervalValid = true
}

// NextBackOff calculates the next backoff interval using the formula:
//
//	Randomized interval = RetryInterval * (1 ± RandomizationFactor)
func (b *ExponentialBackOff) NextBackOff() time.Duration {
	// A zero-value ExponentialBackOff is usable without Reset: start from the
	// initial interval. currentInterval is 0 after a zero value and, as before,
	// is also treated as uninitialized when a MaxInterval of 0 swallows the
	// growth; Reset remains available to restart the sequence explicitly.
	if !b.currentIntervalValid || b.currentInterval == 0 {
		b.resetInterval()
	}

	var next time.Duration
	switch {
	case b.RandomizationFactor == 0:
		// Deterministic sequence, exactly as the previous implementation.
		next = b.currentInterval
	case b.rawInterval != float64(b.currentInterval):
		// The exact nominal interval has a fractional nanosecond (e.g. 10.5ns
		// after multiplying 7ns by 1.5). Randomizing the rounded 10ns would bias
		// the mean low, so draw over the documented range of the exact nominal
		// interval and round stochastically, which keeps the mean exact.
		next = randomizeExact(b.RandomizationFactor, rand.Uint64(), b.rawInterval)
	default:
		next = getRandomValueFromInterval(b.RandomizationFactor, rand.Uint32(), b.currentInterval)
	}
	b.incrementCurrentInterval()
	return next
}

// Computes the interval for the next attempt from the current one.
//
// The next nominal interval is the exact (float) interval times Multiplier. It
// is kept unrounded from one attempt to the next so that sub-nanosecond growth
// is not truncated at every step (7ns * 1.5 for example must keep growing as
// 10.5, 15.75, ... rather than as 10, 15, ...). The next interval is only
// rounded when it is about to be used. The float product cannot overflow: Go
// saturates it at +Inf, which the cap check turns into MaxInterval.
func (b *ExponentialBackOff) incrementCurrentInterval() {
	next := b.rawInterval * b.Multiplier
	if !(next < float64(b.MaxInterval)) {
		// Also catches NaN (from a NaN Multiplier) and Infinity.
		next = float64(b.MaxInterval)
	}
	b.rawInterval = next
	// Round to the nearest nanosecond. Rounding is the closest a Duration can
	// get to the nominal value (off by at most half a nanosecond, versus up to
	// a whole one when truncating), and stays within one nanosecond of the
	// previous truncating implementation. rawInterval keeps the exact value, so
	// the growth itself is never truncated.
	b.currentInterval = durationFromFloat(math.Round(next))
	// The rounded value may exceed MaxInterval by less than one nanosecond;
	// clamp so the nominal interval never exceeds the documented bound.
	if b.currentInterval > b.MaxInterval {
		b.currentInterval = b.MaxInterval
	}
}

// durationFromFloat converts an interval to a Duration, clamping it to
// [0, math.MaxInt64] so that a near-maximum interval cannot overflow into a
// negative duration. The caller must round the value first.
func durationFromFloat(value float64) time.Duration {
	// The comparison is false for NaN, which this therefore maps to 0.
	if !(value > 0) {
		return 0
	}
	if value >= float64(math.MaxInt64) {
		return math.MaxInt64
	}
	return time.Duration(value)
}

// Returns a random value from the following interval of the exact nominal
// interval rawInterval:
//
//	[rawInterval - randomizationFactor*rawInterval, rawInterval + randomizationFactor*rawInterval].
//
// The value is drawn as a real number and then rounded to the nearest
// nanosecond with the fractional part taken as the probability of rounding up
// (stochastic rounding). The expected value is therefore exactly the expected
// real value, even when the whole documented interval is narrower than one
// nanosecond, where plain rounding would pin every draw to a single integer and
// bias the mean. For wide intervals the two agree.
func randomizeExact(randomizationFactor float64, random uint64, rawInterval float64) time.Duration {
	delta := randomizationFactor * rawInterval
	minInterval := rawInterval - delta
	width := 2 * delta
	// random/2^64 is in [0, 1).
	value := minInterval + float64(random)/(1<<64)*width
	whole := math.Floor(value)
	f := value - whole
	if float64(rand.Uint32())/(1<<32) < f {
		whole++
	}
	return durationFromFloat(whole)
}

// Returns a random value from the following interval:
//
//	[currentInterval - randomizationFactor * currentInterval, currentInterval + randomizationFactor * currentInterval].
func getRandomValueFromInterval(randomizationFactor float64, random uint32, currentInterval time.Duration) time.Duration {
	if randomizationFactor == 0 {
		return currentInterval // make sure no randomness is used when randomizationFactor is 0.
	}
	delta := uint64(randomizationFactor * float64(currentInterval))
	if delta > uint64(currentInterval) {
		// A randomization factor outside [0, 1] is not a documented setting;
		// clamp so the lower bound cannot wrap below zero.
		delta = uint64(currentInterval)
	}
	minInterval := uint64(currentInterval) - delta

	// Map the 32-bit random value onto the range [minInterval, minInterval+2*delta].
	// The +1 is there because if the minInterval is 1 and the maxInterval is 3 then
	// we want a 33% chance for selecting either 1, 2 or 3.
	//
	// offset = floor(random * width / 2^32), where width = 2*delta+1. The
	// product needs up to 96 bits when the interval is near MaxInt64 and does
	// not fit in a uint64. Split width into 32-bit halves instead: with
	// width = whi*2^32 + wlo,
	//
	//	offset = floor(random*width / 2^32)
	//	       = random*whi + floor(random*wlo / 2^32)
	//
	// random*whi <= (2^32-1)^2 and random*wlo <= (2^32-1)^2, so each product
	// fits exactly in a uint64, and so does their sum (at most 2^64-2^32).
	// Computing the product without this split (random*width >> 32) overflowed
	// once width no longer fit in 32 bits and skewed the values toward the low
	// end of the range, which was visible for intervals longer than a few
	// seconds.
	width := 2*delta + 1
	offset := uint64(random)*(width>>32) + uint64(random)*(width&0xFFFFFFFF)>>32
	value := minInterval + offset
	// minInterval+offset is at most currentInterval+delta and cannot overflow a
	// uint64 (currentInterval <= MaxInt64, delta <= currentInterval). It can
	// exceed the largest Duration when currentInterval is near it.
	if value > math.MaxInt64 {
		return math.MaxInt64
	}
	return time.Duration(value)
}
