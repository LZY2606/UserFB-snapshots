// Copyright 2024 The Go Authors. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

// Command abcheck replays a few A/B metric comparisons through the
// t-test helpers in package stats and times the mean confidence
// interval computation used by the dashboard.
//
// Each comparison is given as aggregated summaries (count, mean,
// variance), which is how the dashboard stores metrics.
package main

import (
	"flag"
	"fmt"
	"math"
	"math/rand"
	"time"

	"github.com/aclements/go-moremath/stats"
)

type summary struct {
	n, mean, variance float64
}

func (s summary) Weight() float64   { return s.n }
func (s summary) Mean() float64     { return s.mean }
func (s summary) Variance() float64 { return s.variance }

type comparison struct {
	name string
	a, b summary
}

var comparisons = []comparison{
	{"checkout.latency_ms", summary{40, 212.0, 30.25}, summary{42, 205.5, 28.09}},
	{"search.qps", summary{120, 1530, 1600}, summary{118, 1498, 1700}},
	{"render.frame_ms", summary{36, 16.9, 0.36}, summary{36, 15.2, 0.42}},
	{"api.errors_per_1k", summary{31, 4.1, 0.04}, summary{31, 2.2, 0.05}},
	{"cache.hit_ratio", summary{2400, 0.912, 0.0004}, summary{2400, 0.931, 0.0004}},
	{"ingest.bytes_per_ev", summary{5e5, 812.30, 90.0}, summary{5e5, 811.90, 92.0}},
	{"ingest.bytes_per_ev_7d", summary{6e6, 812.300, 90.0}, summary{6e6, 812.2898, 92.0}},
	{"edge.rtt_us", summary{1.2e6, 3401.0, 2.5e5}, summary{1.2e6, 3399.5, 2.5e5}},
}

func main() {
	nCI := flag.Int("ci", 20000, "number of confidence intervals to time")
	flag.Parse()

	fmt.Printf("%-24s %10s %12s %14s %14s %14s\n", "metric", "t", "dof", "p(two-sided)", "p(a<b)", "p(a>b)")
	for _, c := range comparisons {
		row(c)
	}

	fmt.Println()
	rng := rand.New(rand.NewSource(1))
	samples := make([][]float64, 64)
	for i := range samples {
		xs := make([]float64, 8+i%24)
		for j := range xs {
			xs[j] = 100 + 15*rng.NormFloat64()
		}
		samples[i] = xs
	}
	for _, conf := range []float64{0.95, 0.999, 1 - 1e-6, 1 - 1e-10} {
		m, lo, hi := stats.MeanCI(samples[3], conf)
		fmt.Printf("MeanCI(n=%d, conf=%-12g) = %.10g [%.10g, %.10g]\n", len(samples[3]), conf, m, lo, hi)
	}
	start := time.Now()
	sink := 0.0
	for i := 0; i < *nCI; i++ {
		_, lo, hi := stats.MeanCI(samples[i%len(samples)], 0.95)
		sink += hi - lo
	}
	el := time.Since(start)
	fmt.Printf("MeanCI: %d intervals in %v (%.0f ns/interval, checksum %.6g)\n", *nCI, el, float64(el.Nanoseconds())/float64(*nCI), sink)
}

func row(c comparison) {
	defer func() {
		if r := recover(); r != nil {
			fmt.Printf("%-24s panic: %v\n", c.name, r)
		}
	}()
	var ps [3]float64
	var res *stats.TTestResult
	for i, alt := range []stats.LocationHypothesis{stats.LocationDiffers, stats.LocationLess, stats.LocationGreater} {
		r, err := stats.TwoSampleWelchTTest(c.a, c.b, alt)
		if err != nil {
			fmt.Printf("%-24s error: %v\n", c.name, err)
			return
		}
		ps[i] = r.P
		res = r
	}
	fmt.Printf("%-24s %10.4f %12.1f %14.6e %14.6e %14.6e\n", c.name, res.T, res.DoF, ps[0], ps[1], ps[2])
	_ = math.Abs
}
