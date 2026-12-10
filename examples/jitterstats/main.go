// Command jitterstats samples ExponentialBackOff and prints per-attempt
// statistics of the returned delays, plus the cost of a NextBackOff call.
package main

import (
	"flag"
	"fmt"
	"os"
	"sort"
	"testing"
	"text/tabwriter"
	"time"

	"github.com/cenkalti/backoff/v7"
)

func main() {
	initial := flag.Duration("initial", backoff.DefaultInitialInterval, "InitialInterval")
	maxInterval := flag.Duration("max", backoff.DefaultMaxInterval, "MaxInterval")
	mult := flag.Float64("mult", backoff.DefaultMultiplier, "Multiplier")
	rf := flag.Float64("rand", backoff.DefaultRandomizationFactor, "RandomizationFactor")
	steps := flag.Int("steps", 16, "attempts per sequence")
	samples := flag.Int("samples", 100000, "sequences to sample")
	bench := flag.Bool("bench", false, "also time NextBackOff")
	flag.Parse()

	newB := func() *backoff.ExponentialBackOff {
		b := &backoff.ExponentialBackOff{
			InitialInterval:     *initial,
			RandomizationFactor: *rf,
			Multiplier:          *mult,
			MaxInterval:         *maxInterval,
		}
		b.Reset()
		return b
	}

	vals := make([][]float64, *steps)
	for i := range vals {
		vals[i] = make([]float64, *samples)
	}
	b := newB()
	for s := 0; s < *samples; s++ {
		b.Reset()
		for i := 0; i < *steps; i++ {
			vals[i][s] = float64(b.NextBackOff())
		}
	}

	w := tabwriter.NewWriter(os.Stdout, 0, 0, 2, ' ', tabwriter.AlignRight)
	fmt.Fprintln(w, "attempt\tmean\tp10\tp50\tp90\tmin\tmax\t")
	for i, v := range vals {
		sort.Float64s(v)
		var sum float64
		for _, x := range v {
			sum += x
		}
		q := func(p float64) time.Duration { return time.Duration(v[int(p*float64(len(v)-1))]) }
		fmt.Fprintf(w, "%d\t%s\t%v\t%v\t%v\t%v\t%v\t\n", i+1,
			fmtMean(sum/float64(len(v))), q(0.1), q(0.5), q(0.9), q(0), q(1))
	}
	w.Flush()

	if *bench {
		r := testing.Benchmark(func(tb *testing.B) {
			b := newB()
			for i := 0; i < tb.N; i++ {
				if i%32 == 0 {
					b.Reset()
				}
				b.NextBackOff()
			}
		})
		fmt.Printf("NextBackOff: %.1f ns/op, %d allocs/op\n", float64(r.T.Nanoseconds())/float64(r.N), r.AllocsPerOp())
	}
}

func fmtMean(ns float64) string {
	if ns < 10000 {
		return fmt.Sprintf("%.2fns", ns)
	}
	return time.Duration(ns + 0.5).String()
}
