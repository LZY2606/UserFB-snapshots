// Command gradient2_soak replays a synthetic latency stream through a Gradient2 limit using a simulated clock and
// prints what the limit and its published RTT metrics look like over time.
package main

import (
	"flag"
	"fmt"
	"math"
	"math/rand"

	"github.com/platinummonkey/go-concurrency-limits/core"
	"github.com/platinummonkey/go-concurrency-limits/limit"
)

type lastValue struct{ v *float64 }

func (l lastValue) AddSample(value float64, tags ...string) { *l.v = value }

// capturingRegistry keeps the last value written to every distribution.
type capturingRegistry struct {
	core.EmptyMetricRegistry
	values map[string]*float64
}

func (r *capturingRegistry) RegisterDistribution(id string, tags ...string) core.MetricSampleListener {
	v, ok := r.values[id]
	if !ok {
		v = new(float64)
		r.values[id] = v
	}
	return lastValue{v}
}

func main() {
	n := flag.Int("n", 200000, "number of requests to replay")
	median := flag.Duration("median", 0, "median request latency (default 10ms)")
	sigma := flag.Float64("sigma", 1.0, "log-normal shape of the latency distribution")
	seed := flag.Int64("seed", 1, "random seed")
	flag.Parse()
	med := float64(10e6)
	if *median > 0 {
		med = float64(*median)
	}

	reg := &capturingRegistry{values: map[string]*float64{}}
	l, err := limit.NewGradient2Limit("soak", 20, 1000, 4, nil, 0.2, 600, nil, reg)
	if err != nil {
		panic(err)
	}
	baseline := reg.values[core.PrefixMetricWithName(core.MetricMinRTT, "soak")]

	rng := rand.New(rand.NewSource(*seed))
	var sumRTT, sumLimit float64
	report := *n / 10
	fmt.Printf("%10s %14s %14s %8s\n", "requests", "avg_rtt_ms", "min_rtt_ms", "limit")
	for i := 1; i <= *n; i++ {
		rtt := int64(med * math.Exp(*sigma*rng.NormFloat64()))
		// the service is never saturated: every admitted slot is in use
		l.OnSample(int64(i)*int64(1e6), rtt, l.EstimatedLimit(), false)
		sumRTT += float64(rtt)
		sumLimit += float64(l.EstimatedLimit())
		if report > 0 && i%report == 0 {
			fmt.Printf("%10d %14.3f %14.3f %8d\n", i, sumRTT/float64(i)/1e6, *baseline/1e6, l.EstimatedLimit())
		}
	}
	fmt.Printf("average limit over the run: %.1f\n", sumLimit/float64(*n))
}
