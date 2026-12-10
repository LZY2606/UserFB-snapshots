package backoff

import (
	"math"
	"math/bits"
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

	currentInterval time.Duration
	// interval is the exact nominal retry interval in nanoseconds. Keeping it
	// as a float means the truncation to currentInterval does not compound:
	// after k calls it is InitialInterval*Multiplier^(k-1), capped at
	// MaxInterval, so the k-th mean matches that nominal value even for
	// intervals of a few nanoseconds.
	interval float64
	attempt  int
}
// Default values for ExponentialBackOff.
const (
	DefaultInitialInterval     = 500 * time.Millisecond
	DefaultRandomizationFactor = 0.5
	DefaultMultiplier          = 1.5
	DefaultMaxInterval         = 60 * time.Second
)

const maxDuration = time.Duration(math.MaxInt64)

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
	b.attempt = 0
	b.currentInterval = b.InitialInterval
	b.interval = float64(b.InitialInterval)
}

// NextBackOff calculates the next backoff interval using the formula:
//
//	Randomized interval = RetryInterval * (1 ± RandomizationFactor)
func (b *ExponentialBackOff) NextBackOff() time.Duration {
	if b.currentInterval == 0 {
		// The zero value of ExponentialBackOff is usable without Reset.
		b.currentInterval = b.InitialInterval
		b.interval = float64(b.InitialInterval)
	}

	next := getRandomValueFromInterval(b.RandomizationFactor, rand.Uint32(), b.interval)
	b.incrementCurrentInterval()
	return next
}

// Computes the interval for the next attempt.
func (b *ExponentialBackOff) incrementCurrentInterval() {
	b.attempt++
	next := b.interval * b.Multiplier
	if next >= float64(b.MaxInterval) {
		// Clamping here also covers any overflow of the product.
		b.interval = float64(b.MaxInterval)
	} else {
		b.interval = next
	}
	b.currentInterval = time.Duration(b.interval)
}

// Returns a random value from the following interval:
//
//	[currentInterval - randomizationFactor * currentInterval, currentInterval + randomizationFactor * currentInterval].
//
// When the endpoints are whole nanoseconds the random value selects one of
// (maxInterval - minInterval + 1) equal buckets: the +1 is there because if
// the minInterval is 1 and the maxInterval is 3 then we want a 33% chance for
// selecting either 1, 2 or 3. The product is computed at 128 bits so large
// intervals do not wrap. Otherwise the value is mapped in floating point and
// rounded to the nearest nanosecond, so that intervals only a few nanoseconds
// wide are not truncated downward at both ends.
func getRandomValueFromInterval(randomizationFactor float64, random uint32, currentInterval float64) time.Duration {
	if randomizationFactor == 0 {
		// make sure no randomness is used when randomizationFactor is 0.
		if currentInterval >= 1<<63 {
			return maxDuration
		}
		return time.Duration(currentInterval)
	}

	delta := randomizationFactor * currentInterval
	minInterval := currentInterval - delta
	maxInterval := currentInterval + delta

	if minInterval == math.Floor(minInterval) && maxInterval == math.Floor(maxInterval) &&
		minInterval >= 0 && maxInterval < 1<<53 {
		// The 53-bit limit keeps the exact bucket index representable as an
		// integer duration and the multiplication below exact.
		buckets := uint64(maxInterval-minInterval) + 1
		hi, lo := bits.Mul64(uint64(random), buckets)
		offset := hi<<32 | lo>>32
		value := uint64(minInterval) + offset
		if value > math.MaxInt64 {
			return maxDuration
		}
		return time.Duration(value)
	}

	value := minInterval + float64(random)*(maxInterval-minInterval)/(1<<32)
	// Round to the nearest nanosecond (the conversion truncates toward zero),
	// so intervals only a few nanoseconds wide are not truncated downward at
	// both ends. The +0.5 can leave the interval by at most half a nanosecond.
	value += 0.5
	// The value can exceed the largest Duration when the interval is near it.
	if value >= 1<<63 {
		return maxDuration
	}
	if value <= 0 {
		return 0
	}
	return time.Duration(value)
}
