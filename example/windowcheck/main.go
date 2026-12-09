// windowcheck replays two fixed-seed latency streams through a
// large tachymeter window and prints what a dashboard would show.
package main

import (
	"fmt"
	"math/rand"
	"runtime"
	"syscall"
	"time"

	"github.com/jamiealquiza/tachymeter"
)

const (
	window = 1 << 20
	bins   = 200
)

func narrow(r *rand.Rand, n int) []time.Duration {
	out := make([]time.Duration, n)
	for i := range out {
		out[i] = time.Duration(200 + r.Intn(2800))
	}
	return out
}

func wide(r *rand.Rand, n int) []time.Duration {
	out := make([]time.Duration, n)
	for i := range out {
		v := r.ExpFloat64() * 4e6
		if r.Intn(50) == 0 {
			v *= 40
		}
		out[i] = time.Duration(v) + 30*time.Microsecond
	}
	return out
}

func load(xs []time.Duration, size, hbins int, k time.Duration) *tachymeter.Tachymeter {
	t := tachymeter.New(&tachymeter.Config{Size: size, HBins: hbins})
	for _, x := range xs {
		t.AddTime(x * k)
	}
	return t
}

func counts(h *tachymeter.Histogram) []uint64 {
	var out []uint64
	for _, bin := range *h {
		for _, v := range bin {
			out = append(out, v)
		}
	}
	return out
}

func cpu() time.Duration {
	var ru syscall.Rusage
	syscall.Getrusage(syscall.RUSAGE_SELF, &ru)
	return time.Duration(ru.Utime.Nano() + ru.Stime.Nano())
}

func main() {
	r := rand.New(rand.NewSource(1))
	nx := narrow(r, window)
	wx := wide(r, window)

	fmt.Println("== histogram, narrow stream (200ns-3us), HBins 200")
	for _, k := range []time.Duration{1, 1000} {
		c := counts(load(nx, window, bins, k).Calc().Histogram)
		fmt.Printf("x%-5d first bins %v ... last bins %v\n", k, c[:3], c[len(c)-3:])
	}

	fmt.Println("== tail percentiles vs. share of samples <= reported value")
	for _, n := range []int{160, 700, 1612, 3150} {
		xs := wide(r, n)
		m := load(xs, n, 10, 1).Calc()
		for _, p := range []struct {
			name string
			v    time.Duration
			want float64
		}{{"p99", m.Time.P99, 0.99}, {"p999", m.Time.P999, 0.999}} {
			le := 0
			for _, x := range xs {
				if x <= p.v {
					le++
				}
			}
			fmt.Printf("n=%-5d %-4s=%-12s covers %.4f (need >= %.3f)\n", n, p.name, p.v, float64(le)/float64(n), p.want)
		}
	}

	fmt.Println("== Calc cost on a full 2^20 window")
	for _, s := range []struct {
		name string
		xs   []time.Duration
	}{{"narrow", nx}, {"wide", wx}} {
		t := load(s.xs, window, bins, 1)
		t.Calc()
		runtime.GC()
		var a, b runtime.MemStats
		runtime.ReadMemStats(&a)
		c0 := cpu()
		const rounds = 5
		for i := 0; i < rounds; i++ {
			t.Calc()
		}
		c1 := cpu()
		runtime.ReadMemStats(&b)
		fmt.Printf("%-6s cpu/calc=%s alloc/calc=%.2f MB\n", s.name, (c1-c0)/rounds, float64(b.TotalAlloc-a.TotalAlloc)/rounds/1e6)
	}
}
