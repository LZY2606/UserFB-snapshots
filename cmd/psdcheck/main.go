// Command psdcheck reconciles Pwelch output against time-domain power on a
// few synthetic sensor channels and reports per-call heap usage.
package main

import (
	"flag"
	"fmt"
	"math"
	"math/rand"
	"runtime"
	"time"

	"github.com/madelynnblue/go-dsp/spectral"
	"github.com/madelynnblue/go-dsp/window"
)

type config struct {
	name string
	opts spectral.PwelchOptions
}

func channel(kind string, n int, fs float64, seed int64) []float64 {
	r := rand.New(rand.NewSource(seed))
	x := make([]float64, n)
	for i := range x {
		t := float64(i) / fs
		switch kind {
		case "white":
			x[i] = 2 * r.NormFloat64()
		case "hum":
			x[i] = 3*math.Sin(2*math.Pi*50*t) + 0.5*r.NormFloat64()
		case "squeal":
			x[i] = math.Sin(2*math.Pi*0.4975*fs*t) + 0.05*r.NormFloat64()
		}
	}
	return x
}

func meanSquare(x []float64) float64 {
	var s float64
	for _, v := range x {
		s += v * v
	}
	return s / float64(len(x))
}

func main() {
	n := flag.Int("n", 1<<16, "samples per channel")
	fs := flag.Float64("fs", 1000, "sampling rate (Hz)")
	reps := flag.Int("reps", 3, "repetitions for timing/heap figures")
	flag.Parse()

	configs := []config{
		{"nfft=256", spectral.PwelchOptions{NFFT: 256}},
		{"nfft=256 overlap=128", spectral.PwelchOptions{NFFT: 256, Noverlap: 128}},
		{"nfft=256 pad=1024", spectral.PwelchOptions{NFFT: 256, Pad: 1024}},
		{"nfft=255", spectral.PwelchOptions{NFFT: 255}},
		{"nfft=1000 overlap=500", spectral.PwelchOptions{NFFT: 1000, Noverlap: 500}},
		{"nfft=1000 pad=4096 hamming", spectral.PwelchOptions{NFFT: 1000, Pad: 4096, Window: window.Hamming}},
	}

	fmt.Printf("%-28s %-7s %12s %12s %8s %10s %9s\n", "config", "chan", "psd_power", "time_ms2", "ratio", "heap/call", "ms/call")
	for _, c := range configs {
		for ci, kind := range []string{"white", "hum", "squeal"} {
			x := channel(kind, *n, *fs, int64(ci+1))
			o := c.opts
			pxx, freqs := spectral.Pwelch(x, *fs, &o)
			df := freqs[1] - freqs[0]
			var p float64
			for _, v := range pxx {
				p += v * df
			}
			ms := meanSquare(x)

			var m0, m1 runtime.MemStats
			runtime.GC()
			runtime.ReadMemStats(&m0)
			start := time.Now()
			for i := 0; i < *reps; i++ {
				o := c.opts
				spectral.Pwelch(x, *fs, &o)
			}
			el := time.Since(start)
			runtime.ReadMemStats(&m1)
			heap := float64(m1.TotalAlloc-m0.TotalAlloc) / float64(*reps)

			fmt.Printf("%-28s %-7s %12.6g %12.6g %8.4f %9.2fM %9.2f\n", c.name, kind, p, ms, p/ms,
				heap/(1<<20), float64(el.Microseconds())/1000/float64(*reps))
		}
	}
}
