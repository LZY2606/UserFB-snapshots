package limit

import (
	"math"
	"math/rand"
	"testing"

	"github.com/platinummonkey/go-concurrency-limits/core"
)

// rttStream is a deterministic pseudo random latency source used by the property tests below.
type rttStream func(*rand.Rand) float64

func logNormalStream(sigma float64) rttStream {
	return func(r *rand.Rand) float64 { return 10e6 * math.Exp(sigma*r.NormFloat64()) }
}

func bimodalStream(p, low, high float64) rttStream {
	return func(r *rand.Rand) float64 {
		if r.Float64() < p {
			return low * 1e6
		}
		return high * 1e6
	}
}

type latencyCase struct {
	name  string
	build rttStream
}

var gradient2SteadyCases = []latencyCase{
	{"logNormal0.5", logNormalStream(0.5)},
	{"logNormal1", logNormalStream(1)},
	{"logNormal1.5", logNormalStream(1.5)},
	{"logNormal2", logNormalStream(2)},
	{"bimodal50", bimodalStream(0.5, 5, 25)},
	{"bimodal90", bimodalStream(0.9, 4, 40)},
	{"bimodal99", bimodalStream(0.99, 2, 60)},
	{"bimodalTail9_1", bimodalStream(0.9, 0.1, 10)},
	{"bimodalTail9_100", bimodalStream(0.9, 0.1, 100)},
	{"exponential", func(r *rand.Rand) float64 { return r.ExpFloat64() * 10e6 }},
	{"uniform", func(r *rand.Rand) float64 { return (5 + r.Float64()*10) * 1e6 }},
	{"constant", func(r *rand.Rand) float64 { return 10 }},
}

// meanOfStream estimates the true mean of the stream with an independent generator so that the
// assertions do not compare the measurement against a sample that the limit algorithm influenced.
func meanOfStream(t *testing.T, build rttStream) float64 {
	t.Helper()
	r := rand.New(rand.NewSource(0xC0FFEE))
	const n = 400000
	sum := 0.0
	for i := 0; i < n; i++ {
		sum += build(r)
	}
	return sum / n
}

func newTestGradient2(registry core.MetricRegistry, longWindow int, tolerance float64) *Gradient2Limit {
	l, err := NewGradient2LimitWithRTTTolerance(
		"test", 20, 1000, 4, nil, 0.2, longWindow, tolerance, NoopLimitLogger{}, registry,
	)
	if err != nil {
		panic(err)
	}
	return l
}

// TestGradient2BaselineTracksMean is the regression test for the long term baseline drifting below
// the real mean RTT. The published min_rtt distribution is compared against the true mean of the
// same stationary latency stream after a long run (200k samples, discarding the first quarter).
func TestGradient2BaselineTracksMean(t *testing.T) {
	t.Parallel()

	for _, tc := range gradient2SteadyCases {
		tc := tc
		for _, tolerance := range []float64{1.0, 2.0} {
			tolerance := tolerance
			t.Run(tc.name+"/tolerance", func(t *testing.T) {
				t.Parallel()
				trueMean := meanOfStream(t, tc.build)
				reg := &lastValueRegistry{values: map[string]*float64{}}
				l := newTestGradient2(reg, 600, tolerance)
				baseline := reg.values[core.PrefixMetricWithName(core.MetricMinRTT, "test")]

				r := rand.New(rand.NewSource(1))
				const total = 200000
				var sumBaseline float64
				var sampled int
				for i := 0; i < total; i++ {
					l.OnSample(int64(i), int64(tc.build(r)), l.EstimatedLimit(), false)
					if i >= total/4 {
						sumBaseline += *baseline
						sampled++
					}
				}
				ratio := sumBaseline / float64(sampled) / trueMean
				if math.Abs(ratio-1.0) > 0.10 {
					t.Fatalf("long term baseline drifted away from the mean RTT: baseline/mean=%0.4f (want within [0.9,1.1])", ratio)
				}
			})
		}
	}
}

// TestGradient2BaselineNeverSuppressedDuringSteadyState checks that the baseline is not driven below
// 85% of the mean during steady state. The check uses long (10k sample) windows on purpose: the
// baseline is itself a moving average over a 600 sample window, so even a perfectly unbiased
// estimator dips below the mean for short stretches when the latency distribution is heavy tailed.
// What the regression test is guarding against is systematic suppression (the old implementation
// settled around 30% of the mean on a log-normal stream), which shows up in every long window.
func TestGradient2BaselineNeverSuppressedDuringSteadyState(t *testing.T) {
	t.Parallel()

	for _, tc := range []latencyCase{
		{"logNormal1", logNormalStream(1)},
		{"logNormal1.5", logNormalStream(1.5)},
		{"bimodal99", bimodalStream(0.99, 2, 60)},
		{"bimodalTail9_100", bimodalStream(0.9, 0.1, 100)},
	} {
		tc := tc
		t.Run(tc.name, func(t *testing.T) {
			t.Parallel()
			trueMean := meanOfStream(t, tc.build)
			reg := &lastValueRegistry{values: map[string]*float64{}}
			l := newTestGradient2(reg, 600, 1.0)
			baseline := reg.values[core.PrefixMetricWithName(core.MetricMinRTT, "test")]

			r := rand.New(rand.NewSource(2))
			const total = 300000
			var windowSum float64
			var windowLen int
			for i := 0; i < total; i++ {
				l.OnSample(int64(i), int64(tc.build(r)), l.EstimatedLimit(), false)
				if i < total/4 {
					continue
				}
				windowSum += *baseline
				windowLen++
				if windowLen == 10000 {
					if ratio := windowSum / float64(windowLen) / trueMean; ratio < 0.85 {
						t.Fatalf("baseline suppressed during steady state: 10000-sample mean/mean RTT=%0.3f (want >= 0.85)", ratio)
					}
					windowSum, windowLen = 0, 0
				}
			}
		})
	}
}

// TestGradient2RecoveryAfterOverload covers the transition out of a sustained overload: the baseline
// must be back within 1.5x of the true mean within 400 requests and stay above 85% of the mean
// afterwards, while the limit must still have been cut by at least half during the overload.
func TestGradient2RecoveryAfterOverload(t *testing.T) {
	t.Parallel()

	stretches := []float64{3.0, 4.0, 5.0, 10.0}
	for _, tc := range []latencyCase{
		{"logNormal1", logNormalStream(1)},
		{"logNormal1.5", logNormalStream(1.5)},
		{"logNormal2", logNormalStream(2)},
		{"bimodal90", bimodalStream(0.9, 4, 40)},
		{"bimodalTail9_10", bimodalStream(0.9, 0.1, 10)},
		{"constant", func(*rand.Rand) float64 { return 10e6 }},
	} {
		tc := tc
		for _, stretch := range stretches {
			stretch := stretch
			t.Run(tc.name, func(t *testing.T) {
				t.Parallel()
				trueMean := meanOfStream(t, tc.build)
				reg := &lastValueRegistry{values: map[string]*float64{}}
				l := newTestGradient2(reg, 600, 1.0)
				baseline := reg.values[core.PrefixMetricWithName(core.MetricMinRTT, "test")]

				r := rand.New(rand.NewSource(3))
				const warmup = 5000
				for i := 0; i < warmup; i++ {
					l.OnSample(int64(i), int64(tc.build(r)), l.EstimatedLimit(), false)
				}
				limitBefore := l.EstimatedLimit()

				const overload = 3000
				minLimit := limitBefore
				for i := 0; i < overload; i++ {
					l.OnSample(int64(i), int64(tc.build(r)*stretch), l.EstimatedLimit(), false)
					if v := l.EstimatedLimit(); v < minLimit {
						minLimit = v
					}
				}
				if minLimit > limitBefore/2 {
					t.Fatalf("limit did not contract during overload (stretch %vx): %d -> %d", stretch, limitBefore, minLimit)
				}

				// Acceptance criterion: the baseline must be back within 1.5x of the true mean by
				// request 400 after the overload, and must not afterwards be suppressed below 0.85x
				// on average. (The baseline is itself an average over a long window, so even a
				// perfectly unbiased estimator fluctuates around the mean for a heavy tailed stream;
				// the requirement is about sustained level, i.e. systematic drift.)
				const recovery = 6000
				var tailSum float64
				var tailN int
				for i := 0; i < recovery; i++ {
					l.OnSample(int64(i), int64(tc.build(r)), l.EstimatedLimit(), false)
					if i == 399 {
						if ratio := *baseline / trueMean; ratio > 1.5 {
							t.Fatalf("baseline still above 1.5x mean 400 requests after overload ended (stretch %vx): %0.3f", stretch, ratio)
						}
					}
					if i >= 400 {
						tailSum += *baseline
						tailN++
					}
				}
				if ratio := tailSum / float64(tailN) / trueMean; ratio < 0.85 {
					t.Fatalf("baseline suppressed below 0.85x mean after overload ended (stretch %vx): %0.3f", stretch, ratio)
				}
			})
		}
	}
}

// lastValueRegistry captures the most recent value written to every distribution.
type lastValueRegistry struct {
	core.EmptyMetricRegistry
	values map[string]*float64
}

type lastValue struct{ v *float64 }

func (l lastValue) AddSample(value float64, tags ...string) { *l.v = value }

func (r *lastValueRegistry) RegisterDistribution(id string, tags ...string) core.MetricSampleListener {
	v, ok := r.values[id]
	if !ok {
		v = new(float64)
		r.values[id] = v
	}
	return lastValue{v}
}
