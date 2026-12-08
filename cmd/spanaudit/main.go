// Command spanaudit replays a synthetic span stream through many
// independent VarOpt reservoirs and compares the per-service weight
// estimated from each reservoir with the exact per-service total.
package main

import (
	"flag"
	"fmt"
	"math"
	"math/rand"
	"os"
	"runtime"
	"time"

	"github.com/lightstep/varopt"
)

type span struct {
	service int
}

type service struct {
	name  string
	share float64 // fraction of spans
	mu    float64 // log-normal location of the span weight
	sigma float64 // log-normal scale of the span weight
}

var services = []service{
	{"frontend", 0.40, 0.0, 0.4},
	{"checkout", 0.25, 1.5, 1.2},
	{"search", 0.20, -1.0, 2.5},
	{"batch", 0.10, 4.0, 3.0},
	{"healthz", 0.05, -4.0, 0.3},
}

func main() {
	var (
		spans    = flag.Int("spans", 3000, "spans per stream")
		capacity = flag.Int("k", 64, "reservoir capacity")
		trials   = flag.Int("trials", 3000, "independent reservoirs")
		seed     = flag.Int64("seed", 1, "stream seed")
	)
	flag.Parse()

	// One fixed stream; only the sampler's randomness changes between trials.
	gen := rand.New(rand.NewSource(*seed))
	items := make([]span, *spans)
	weights := make([]float64, *spans)
	truth := make([]float64, len(services))
	for i := range items {
		u, s := gen.Float64(), 0
		for s < len(services)-1 && u >= services[s].share {
			u -= services[s].share
			s++
		}
		items[i] = span{service: s}
		weights[i] = math.Exp(services[s].mu + services[s].sigma*gen.NormFloat64())
		truth[s] += weights[i]
	}

	sum := make([]float64, len(services))
	sumSq := make([]float64, len(services))
	est := make([]float64, len(services))
	rnd := rand.New(rand.NewSource(*seed + 1000))
	sampler := varopt.New[span](*capacity, rnd)

	var ms0, ms1 runtime.MemStats
	runtime.GC()
	runtime.ReadMemStats(&ms0)
	start := time.Now()
	for t := 0; t < *trials; t++ {
		sampler.Reset()
		for i := range items {
			if _, err := sampler.Add(items[i], weights[i]); err != nil {
				fmt.Fprintln(os.Stderr, err)
				os.Exit(1)
			}
		}
		for s := range est {
			est[s] = 0
		}
		for i := 0; i < sampler.Size(); i++ {
			it, w := sampler.Get(i)
			est[it.service] += w
		}
		for s := range est {
			sum[s] += est[s]
			sumSq[s] += est[s] * est[s]
		}
	}
	elapsed := time.Since(start)
	runtime.ReadMemStats(&ms1)

	adds := float64(*trials) * float64(*spans)
	fmt.Printf("%d spans x %d reservoirs (k=%d)\n", *spans, *trials, *capacity)
	fmt.Printf("%-9s %14s %14s %9s %8s\n", "service", "true", "mean est", "rel.err", "z")
	n := float64(*trials)
	for s, sv := range services {
		mean := sum[s] / n
		sd := math.Sqrt(math.Max(sumSq[s]/n-mean*mean, 0) / n)
		z := 0.0
		if sd > 0 {
			z = (mean - truth[s]) / sd
		}
		fmt.Printf("%-9s %14.2f %14.2f %+8.2f%% %+8.1f\n", sv.name, truth[s], mean, 100*(mean/truth[s]-1), z)
	}
	fmt.Printf("add: %.1f ns/op, %.3f allocs/op\n",
		float64(elapsed.Nanoseconds())/adds, float64(ms1.Mallocs-ms0.Mallocs)/adds)
}
