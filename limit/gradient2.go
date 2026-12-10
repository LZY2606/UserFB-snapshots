package limit

import (
	"fmt"
	"math"
	"sync"

	"github.com/platinummonkey/go-concurrency-limits/core"
)

// gradient2EMATracker is an allocation free exponential average with the same warmup semantics as
// measurements.ExponentialAverageMeasurement: the first warmup samples form a simple average and
// every later sample is folded in with alpha = 2/(window+1). Any update is a convex combination of
// earlier estimates and the incoming sample, so the expected value of the tracker is exactly the
// mean of the sample stream for any stationary distribution (long tailed, bimodal, ...).
type gradient2EMATracker struct {
	alpha  float64
	value  float64
	sum    float64
	count  int
	warmup int
}

func newGradient2EMATracker(window, warmup int) gradient2EMATracker {
	if window < 1 {
		window = 1
	}
	if warmup < 1 {
		warmup = 1
	}
	return gradient2EMATracker{
		alpha:  2.0 / float64(window+1),
		warmup: warmup,
	}
}

// add folds a sample into the tracker and returns the updated value.
func (m *gradient2EMATracker) add(sample float64) float64 {
	if m.count < m.warmup {
		m.count++
		m.sum += sample
		m.value = m.sum / float64(m.count)
		return m.value
	}
	m.value = m.value*(1-m.alpha) + sample*m.alpha
	return m.value
}

// addWithAlpha folds a sample in using an explicit smoothing factor. Used by the recovery
// accelerator, which temporarily updates the long term baseline faster than its own window allows.
func (m *gradient2EMATracker) addWithAlpha(sample, alpha float64) float64 {
	if m.count < m.warmup {
		return m.add(sample)
	}
	m.value = m.value*(1-alpha) + sample*alpha
	return m.value
}

// Gradient2Limit implements a concurrency limit algorithm that adjust the limits based on the gradient of change current
// average RTT and a long term exponentially smoothed average RTT. Unlike traditional congestion control algorithms we
// use average instead of minimum since RPC methods can be very bursty due to various factors such as non-homogenous
// request processing complexity as well as a wide distribution of data size.  We have also found that using minimum can
// result in an bias towards an impractically low base RTT resulting in excessive load shedding.  An exponential decay is
// applied to the base RTT so that the value is kept stable yet is allowed to adapt to long term changes in latency
// characteristics.
//
// The core algorithm re-calculates the limit every sampling window (ex. 1 second) using the formula
//
//	// Calculate the gradient limiting to the range [0.5, 1.0] to filter outliers
//	gradient = max(0.5, min(1.0, longtermRtt / currentRtt));
//
//	// Calculate the new limit by applying the gradient and allowing for some queuing
//	newLimit = gradient * currentLimit + queueSize;
//
//	// Update the limit using a smoothing factor (default 0.2)
//	newLimit = currentLimit * (1-smoothing) + newLimit * smoothing
//
// Both RTT measurements used by the algorithm are exponential averages of the raw samples.  That is
// important: every update is a convex combination of earlier estimates and the new sample, so the
// long term baseline is an unbiased estimator of the mean RTT for any stationary latency
// distribution (long tailed, bimodal, ...).  In particular the implementation must never apply a
// one way multiplicative correction to the baseline: doing so biases the baseline downwards whenever
// small samples are common and makes it drift away from the true mean over time.
//
// # The limit can be in one of three main states
//
//  1. Steady state
//     In this state the average RTT is very stable and the current measurement whipsaws around this value, sometimes
//     reducing the limit, sometimes increasing it.
//  2. Transition from steady state to load
//     In this state either the RPS to latency has spiked. The gradient is < 1.0 due to a growing request queue that
//     cannot be handled by the system. Excessive requests and rejected due to the low limit. The baseline RTT grows using
//     exponential decay but lags the current measurement, which keeps the gradient < 1.0 and limit low.
//  3. Transition from load to steady state
//     In this state the system goes back to steady state after a prolonged period of excessive load.  Requests aren't
//     rejected and the sample RTT remains low. During this state the long term RTT may take some time to go back to
//     normal and could potentially be several multiples higher than the current RTT. To recover quickly a fast reference
//     average is tracked alongside the baseline; when the baseline stays well above the reference for a sustained period
//     the baseline is temporarily updated using a much faster window until it converges again.
type Gradient2Limit struct {
	// Estimated concurrency limit based on our algorithm
	estimatedLimit float64
	// Tracks a measurement of the short time, and more volatile, RTT meant to represent the current system latency
	shortRTT gradient2EMATracker
	// Tracks a measurement of the long term, less volatile, RTT meant to represent the baseline latency.  When the system
	// is under load this number is expect to trend higher.
	longRTT gradient2EMATracker
	// Tracks a medium term, still unbiased, average of the same samples. It is used as the target of
	// the recovery accelerator and to decide when the baseline has converged again.
	fastRTT gradient2EMATracker
	// Maximum allowed limit providing an upper bound failsafe
	maxLimit int
	// Minimum allowed limit providing a lower bound failsafe
	minLimit                int
	queueSizeFunc           func(limit int) int
	smoothing               float64
	rttTolerance            float64
	commonSampler           *core.CommonMetricSampler
	longRTTSampleListener   core.MetricSampleListener
	shortRTTSampleListener  core.MetricSampleListener
	queueSizeSampleListener core.MetricSampleListener

	// Recovery accelerator state. While recoverySamplesLeft > 0 the long term baseline is updated
	// with the fast accelAlpha on the raw samples. That still is a convex combination, so it does
	// not bias the baseline, and it is bounded by recoveryAccelSamples so a long tailed stream
	// cannot keep the baseline permanently volatile.
	accelAlpha           float64
	recoveryTriggerRatio float64
	recoveryShortRatio   float64
	recoveryHold         int
	recoveryAccelSamples int
	recoveryStreak       int
	recoverySamplesLeft  int

	mu        sync.RWMutex
	listeners []core.LimitChangeListener
	logger    Logger
	registry  core.MetricRegistry
}

// NewDefaultGradient2Limit create a default Gradient2Limit
func NewDefaultGradient2Limit(
	name string,
	logger Logger,
	registry core.MetricRegistry,
	tags ...string,
) *Gradient2Limit {
	l, _ := NewGradient2Limit(
		name,
		20,
		200,
		20,
		func(limit int) int { return 4 },
		0.2,
		600,
		logger,
		registry,
		tags...,
	)
	return l
}

// NewGradient2Limit will create a new Gradient2Limit
// @param initialLimit: Initial limit used by the limiter.
// @param maxConcurrency: Maximum allowable concurrency.  Any estimated concurrency will be capped.
// @param minLimit: Minimum concurrency limit allowed.  The minimum helps prevent the algorithm from adjust the limit
//
//	too far down.  Note that this limit is not desirable when use as backpressure for batch apps.
//
// @param queueSizeFunc: Function to dynamically determine the amount the estimated limit can grow while
//
//	latencies remain low as a function of the current limit.
//
// @param smoothing: Smoothing factor to limit how aggressively the estimated limit can shrink when queuing has been
//
//	detected.  Value of 0.0 to 1.0 where 1.0 means the limit is completely replicated by the new estimate.
//
// @param longWindow: long time window for the exponential avg recordings.
// @param registry: metric registry to publish metrics
func NewGradient2Limit(
	name string,
	initialLimit int, // Initial limit used by the limiter
	maxConurrency int,
	minLimit int,
	queueSizeFunc func(limit int) int,
	smoothing float64,
	longWindow int,
	logger Logger,
	registry core.MetricRegistry,
	tags ...string,
) (*Gradient2Limit, error) {
	return NewGradient2LimitWithRTTTolerance(
		name,
		initialLimit,
		maxConurrency,
		minLimit,
		queueSizeFunc,
		smoothing,
		longWindow,
		1.0,
		logger,
		registry,
		tags...,
	)
}

// NewGradient2LimitWithRTTTolerance will create a new Gradient2Limit with a configurable RTT tolerance.
// rttTolerance >= 1.0 indicates how much short term RTT growth over the long term baseline is acceptable
// before the gradient is reduced. E.g. 2.0 tolerates a 2x increase. 1.0 preserves the default behavior.
func NewGradient2LimitWithRTTTolerance(
	name string,
	initialLimit int, // Initial limit used by the limiter
	maxConurrency int,
	minLimit int,
	queueSizeFunc func(limit int) int,
	smoothing float64,
	longWindow int,
	rttTolerance float64,
	logger Logger,
	registry core.MetricRegistry,
	tags ...string,
) (*Gradient2Limit, error) {
	if smoothing > 1.0 || smoothing < 0 {
		smoothing = 0.2
	}
	if maxConurrency <= 0 {
		maxConurrency = 1000
	}
	if minLimit <= 0 {
		minLimit = 4
	}
	if longWindow < 0 {
		longWindow = 100
	}
	if rttTolerance < 1.0 {
		rttTolerance = 1.0
	}
	if logger == nil {
		logger = NoopLimitLogger{}
	}
	if registry == nil {
		registry = core.EmptyMetricRegistryInstance
	}

	if minLimit > maxConurrency {
		return nil, fmt.Errorf("minLimit must be <= maxConcurrency")
	}
	if queueSizeFunc == nil {
		// set the default
		queueSizeFunc = func(limit int) int { return 4 }
	}
	if initialLimit <= 0 {
		initialLimit = 4
	}

	// The fast reference window and the acceleration window both scale with the configured long
	// window so that recovery behaviour does not depend on which window the caller selected.
	fastWindow := longWindow / recoveryFastWindowDivisor
	if fastWindow < recoveryMinWindow {
		fastWindow = recoveryMinWindow
	}
	accelWindow := longWindow / recoveryAccelWindowDivisor
	if accelWindow < recoveryMinWindow {
		accelWindow = recoveryMinWindow
	}
	l := &Gradient2Limit{
		estimatedLimit:          float64(initialLimit),
		maxLimit:                maxConurrency,
		minLimit:                minLimit,
		queueSizeFunc:           queueSizeFunc,
		smoothing:               smoothing,
		rttTolerance:            rttTolerance,
		shortRTT:                newGradient2EMATracker(shortRTTWindow, emaMeasurementWarmup),
		longRTT:                 newGradient2EMATracker(longWindow, emaMeasurementWarmup),
		fastRTT:                 newGradient2EMATracker(fastWindow, emaMeasurementWarmup),
		accelAlpha:              2.0 / float64(accelWindow+1),
		recoveryTriggerRatio:    recoveryTriggerRatio,
		recoveryShortRatio:      recoveryShortRatio,
		recoveryHold:            recoveryHold,
		recoveryAccelSamples:    recoveryAccelSamples,
		longRTTSampleListener:   registry.RegisterDistribution(core.PrefixMetricWithName(core.MetricMinRTT, name), tags...),
		shortRTTSampleListener:  registry.RegisterDistribution(core.PrefixMetricWithName(core.MetricWindowMinRTT, name), tags...),
		queueSizeSampleListener: registry.RegisterDistribution(core.PrefixMetricWithName(core.MetricWindowQueueSize, name), tags...),
		listeners:               make([]core.LimitChangeListener, 0),
		logger:                  logger,
		registry:                registry,
	}

	l.commonSampler = core.NewCommonMetricSamplerOrNil(registry, l, name, tags...)

	return l, nil
}

const (
	// shortRTTWindow is the window of the short term average used as the denominator of the gradient.
	// It replaces the single last sample used previously, which made the gradient extremely noisy for
	// bursty or bimodal latency streams.
	shortRTTWindow = 10
	// emaMeasurementWarmup matches the warmup used by measurements.ExponentialAverageMeasurement.
	emaMeasurementWarmup = 10
	// recoveryTriggerRatio is how far above the fast reference the long term baseline must sit
	// before the recovery accelerator is armed.
	recoveryTriggerRatio = 2.0
	// recoveryShortRatio additionally requires the baseline to sit at least this far above the short
	// term average, confirming the stream really is queueing rather than merely noisy.
	recoveryShortRatio = 1.5
	// recoveryHold is the number of consecutive divergent samples required to arm the accelerator.
	recoveryHold = 8
	// recoveryAccelSamples bounds how long the accelerator may run so a heavy tailed stream cannot
	// keep the baseline permanently volatile.
	recoveryAccelSamples = 1200
	// recoveryFastWindowDivisor / recoveryAccelWindowDivisor scale the fast reference and the
	// acceleration window off the configured long window.
	recoveryFastWindowDivisor  = 40
	recoveryAccelWindowDivisor = 2
	// recoveryMinWindow is the smallest window used for the fast reference and acceleration.
	recoveryMinWindow = 16
)

// EstimatedLimit returns the current estimated limit.
func (l *Gradient2Limit) EstimatedLimit() int {
	l.mu.RLock()
	defer l.mu.RUnlock()
	return int(l.estimatedLimit)
}

// NotifyOnChange will register a callback to receive notification whenever the limit is updated to a new value.
func (l *Gradient2Limit) NotifyOnChange(consumer core.LimitChangeListener) {
	l.mu.Lock()
	l.listeners = append(l.listeners, consumer)
	l.mu.Unlock()
}

// notifyListeners will call the callbacks on limit changes
func (l *Gradient2Limit) notifyListeners(newLimit int) {
	for _, listener := range l.listeners {
		listener(newLimit)
	}
}

// OnSample the concurrency limit using a new rtt sample.
func (l *Gradient2Limit) OnSample(startTime int64, rtt int64, inFlight int, didDrop bool) {
	l.mu.Lock()
	defer l.mu.Unlock()

	l.commonSampler.Sample(rtt, inFlight, didDrop)

	queueSize := l.queueSizeFunc(int(l.estimatedLimit))

	sample := float64(rtt)
	shortRTT := l.shortRTT.add(sample)
	longRTT := l.longRTT.add(sample)
	fastRTT := l.fastRTT.add(sample)

	// If the long term baseline has been sitting well above the fast reference for a sustained
	// period (typically because the system just came out of an overload and the long window is
	// still catching up), fold samples into it using a much shorter window so it converges quickly.
	// That accelerated update is still a convex combination of the raw samples, so it does not bias
	// the baseline, and it is bounded in duration so a heavy tailed stream cannot keep it
	// permanently volatile.
	if l.recoverySamplesLeft > 0 {
		longRTT = l.longRTT.addWithAlpha(sample, l.accelAlpha)
		l.recoverySamplesLeft--
		if l.recoverySamplesLeft == 0 {
			l.recoveryStreak = 0
		}
	} else if fastRTT > 0 && longRTT >= recoveryTriggerRatio*fastRTT && longRTT >= recoveryShortRatio*shortRTT {
		l.recoveryStreak++
		if l.recoveryStreak >= l.recoveryHold {
			l.recoveryStreak = 0
			l.recoverySamplesLeft = l.recoveryAccelSamples
		}
	} else {
		l.recoveryStreak = 0
	}

	l.shortRTTSampleListener.AddSample(shortRTT)
	l.longRTTSampleListener.AddSample(longRTT)
	l.queueSizeSampleListener.AddSample(float64(queueSize))

	// Don't grow the limit if we are app limited
	if float64(inFlight) < l.estimatedLimit/2 {
		return
	}

	// Rtt could be higher than rtt_noload because of smoothing rtt noload updates
	// so set to 1.0 to indicate no queuing.  Otherwise calculate the slope and don't
	// allow it to be reduced by more than half to avoid aggressive load-shedding due to
	// outliers.
	gradient := math.Max(0.5, math.Min(1.0, l.rttTolerance*longRTT/shortRTT))
	newLimit := l.estimatedLimit*gradient + float64(queueSize)
	newLimit = l.estimatedLimit*(1-l.smoothing) + newLimit*l.smoothing
	newLimit = math.Max(float64(l.minLimit), math.Min(float64(l.maxLimit), newLimit))

	if newLimit != l.estimatedLimit && l.logger.IsDebugEnabled() {
		l.logger.Debugf("new limit=%0.2f, shortRTT=%0.2f ms, longRTT=%0.2f ms, queueSize=%d, gradient=%0.2f",
			newLimit, shortRTT/1e6, longRTT/1e6, queueSize, gradient)
	}

	l.estimatedLimit = newLimit
	l.notifyListeners(int(l.estimatedLimit))
}

func (l *Gradient2Limit) String() string {
	l.mu.RLock()
	defer l.mu.RUnlock()
	return fmt.Sprintf("Gradient2Limit{limit=%d}", int(l.estimatedLimit))
}
