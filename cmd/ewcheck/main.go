// Command ewcheck replays synthetic metric streams through the exponentially
// weighted estimators and prints what a dashboard would show.
package main

import (
	"fmt"
	"math/rand"
	"os"
	"time"

	onlinestats "github.com/dgryski/go-onlinestats"
)

type estimator interface {
	add(x, t float64)
	mean() float64
	stddev() float64
}

type ew struct{ e *onlinestats.ExpWeight }

func (w ew) add(x, t float64) { w.e.Push(x) }
func (w ew) mean() float64    { return w.e.Mean() }
func (w ew) stddev() float64  { return w.e.Stddev() }

type dea struct{ d *onlinestats.DEA }

func (w dea) add(x, t float64) { w.d.Update(x, t) }
func (w dea) mean() float64    { return w.d.Mean() }
func (w dea) stddev() float64  { return w.d.Stddev() }

type config struct {
	name string
	make func() estimator
	gaps bool
}

var configs = []config{
	{"ExpWeight(0.05)", func() estimator { return ew{onlinestats.NewExpWeight(0.05)} }, false},
	{"ExpWeight(0.2)", func() estimator { return ew{onlinestats.NewExpWeight(0.2)} }, false},
	{"DEA(0.95, maxDt=60) every 10s", func() estimator { return dea{onlinestats.NewDEA(0.95, 60)} }, false},
	{"DEA(0.98, maxDt=60) w/ missed scrapes", func() estimator { return dea{onlinestats.NewDEA(0.98, 60)} }, true},
}

// timestamps: scrape every 10 seconds starting at a unix time; optionally
// some scrapes are missed.
func nextT(r *rand.Rand, t float64, gaps bool) float64 {
	step := 10.0
	if gaps && r.Intn(10) == 0 {
		step *= float64(2 + r.Intn(5))
	}
	return t + step
}

func main() {
	const n = 200000
	fmt.Println("== stationary noise, true stddev 1.0, true variance 1.0 ==")
	for _, c := range configs {
		r := rand.New(rand.NewSource(1))
		e := c.make()
		t := 1.7e9
		var acc float64
		var cnt int
		for i := 0; i < n; i++ {
			t = nextT(r, t, c.gaps)
			e.add(r.NormFloat64(), t)
			if i >= 1000 {
				s := e.stddev()
				acc += s * s
				cnt++
			}
		}
		fmt.Printf("%-40s long-run average of reported variance: %.4f\n", c.name, acc/float64(cnt))
	}

	fmt.Println()
	fmt.Println("== same latency series (mean 0.25s, stddev 0.004s) in different units/offsets ==")
	units := []struct {
		label string
		scale float64
		off   float64
	}{
		{"seconds", 1, 0},
		{"microseconds", 1e6, 0},
		{"kiloseconds", 1e-3, 0},
		{"seconds + epoch offset", 1, 1.7e9},
	}
	for _, c := range configs {
		fmt.Printf("%s\n", c.name)
		for _, u := range units {
			r := rand.New(rand.NewSource(7))
			e := c.make()
			t := 1.7e9
			for i := 0; i < 300; i++ {
				t = nextT(r, t, c.gaps)
				x := 0.25 + 0.004*r.NormFloat64()
				e.add(x*u.scale+u.off, t)
			}
			fmt.Printf("    %-24s mean=%.9g  stddev=%.6g  (stddev back in seconds: %.6g)\n",
				u.label, e.mean(), e.stddev(), e.stddev()/u.scale)
		}
	}

	fmt.Println()
	fmt.Println("== update cost ==")
	for _, c := range configs {
		r := rand.New(rand.NewSource(3))
		xs := make([]float64, 1<<16)
		ts := make([]float64, 1<<16)
		t := 1.7e9
		for i := range xs {
			t = nextT(r, t, c.gaps)
			xs[i], ts[i] = r.NormFloat64(), t
		}
		e := c.make()
		const reps = 2000000
		start := time.Now()
		for i := 0; i < reps; i++ {
			j := i & (1<<16 - 1)
			e.add(xs[j], ts[j]+float64(i>>16)*ts[len(ts)-1])
		}
		el := time.Since(start)
		fmt.Printf("%-40s %.1f ns/update\n", c.name, float64(el.Nanoseconds())/reps)
	}
	os.Exit(0)
}
