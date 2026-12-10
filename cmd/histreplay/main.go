// Command histreplay replays a synthetic request-latency stream through the
// streaming histograms and compares what they report with exact values
// computed from the full, sorted sample.
package main

import (
	"flag"
	"fmt"
	"math"
	"math/rand"
	"runtime"
	"sort"
	"time"

	"github.com/VividCortex/gohistogram"
)

func main() {
	n := flag.Int("n", 200000, "number of samples")
	bins := flag.Int("bins", 64, "maximum number of bins")
	seed := flag.Int64("seed", 1, "random seed")
	flag.Parse()

	r := rand.New(rand.NewSource(*seed))
	lat := make([]float64, *n)
	for i := range lat {
		lat[i] = 25 * math.Exp(1.2*r.NormFloat64()) // milliseconds
	}
	sorted := append([]float64(nil), lat...)
	sort.Float64s(sorted)

	feeds := []struct {
		name string
		data []float64
	}{{"arrival order", lat}, {"sorted order", sorted}}

	for _, f := range feeds {
		h := gohistogram.NewHistogram(*bins)
		for _, v := range f.data {
			h.Add(v)
		}
		fmt.Printf("== %s, %d samples, %d bins\n", f.name, *n, *bins)
		fmt.Printf("%8s %14s %14s %12s\n", "q", "reported", "exact", "rank@report")
		for _, q := range []float64{0.5, 0.9, 0.99, 0.999} {
			est := h.Quantile(q)
			fmt.Printf("%8.3f %14.4f %14.4f %12.4f\n", q, est, sorted[int(q*float64(*n))], rank(sorted, est))
		}
		for _, slo := range []float64{100, 250} {
			fmt.Printf("CDF(%g ms): reported %.4f exact %.4f\n", slo, h.CDF(slo), rank(sorted, slo))
		}
		fmt.Printf("mean: reported %.4f\n", h.Mean())
	}

	fmt.Println("== weighted histogram, alpha=1, arrival order")
	w := gohistogram.NewWeightedHistogram(*bins, 1)
	for _, v := range lat {
		w.Add(v)
	}
	fmt.Printf("%8s %14s %14s %12s\n", "q", "reported", "exact", "rank@report")
	for _, q := range []float64{0.5, 0.9, 0.99, 0.999} {
		est := w.Quantile(q)
		fmt.Printf("%8.3f %14.4f %14.4f %12.4f\n", q, est, sorted[int(q*float64(*n))], rank(sorted, est))
	}
	fmt.Printf("CDF(100 ms): reported %.4f exact %.4f\n", w.CDF(100), rank(sorted, 100))

	fmt.Println("== same samples recorded in a unit 2^600 times smaller")
	func() {
		defer func() {
			if e := recover(); e != nil {
				fmt.Println("panic:", e)
			}
		}()
		h := gohistogram.NewHistogram(*bins)
		for _, v := range lat {
			h.Add(math.Ldexp(v, 600))
		}
		fmt.Printf("p99 / 2^600 = %.4f, mean / 2^600 = %.4f\n", math.Ldexp(h.Quantile(0.99), -600), math.Ldexp(h.Mean(), -600))
	}()

	fmt.Println("== Add cost (steady state)")
	for _, kind := range []string{"NumericHistogram", "WeightedHistogram(alpha=0.999)"} {
		var h interface{ Add(float64) }
		if kind == "NumericHistogram" {
			h = gohistogram.NewHistogram(*bins)
		} else {
			h = gohistogram.NewWeightedHistogram(*bins, 0.999)
		}
		for i := 0; i < 5000 && i < *n; i++ {
			h.Add(lat[i])
		}
		var m0, m1 runtime.MemStats
		runtime.GC()
		runtime.ReadMemStats(&m0)
		start := time.Now()
		for _, v := range lat {
			h.Add(v)
		}
		el := time.Since(start)
		runtime.ReadMemStats(&m1)
		fmt.Printf("%-32s %8.1f ns/op %10.1f B/op %6.2f allocs/op\n", kind,
			float64(el.Nanoseconds())/float64(*n),
			float64(m1.TotalAlloc-m0.TotalAlloc)/float64(*n),
			float64(m1.Mallocs-m0.Mallocs)/float64(*n))
	}
}

// rank returns the fraction of samples that are <= v.
func rank(sorted []float64, v float64) float64 {
	i := sort.Search(len(sorted), func(i int) bool { return sorted[i] > v })
	return float64(i) / float64(len(sorted))
}
