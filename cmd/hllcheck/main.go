// Command hllcheck replays the two workloads our usage dashboards run against
// the sketch: a batch of independent daily-unique counts compared with the
// exact numbers, and a live counter that reads the estimate after every event.
package main

import (
	"flag"
	"fmt"
	"math/rand/v2"
	"runtime"
	"time"

	"github.com/axiomhq/hyperloglog"
)

func mix(x uint64) uint64 {
	x += 0x9e3779b97f4a7c15
	x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9
	x = (x ^ (x >> 27)) * 0x94d049bb133111eb
	return x ^ (x >> 31)
}

func main() {
	trials := flag.Int("trials", 200, "sketches per cardinality")
	events := flag.Int("events", 20000, "events in the live counter replay")
	flag.Parse()

	fmt.Println("== daily uniques: hyperloglog.New(), mean relative error over trials ==")
	for _, n := range []int{1000, 5000, 10000, 20000, 50000, 200000} {
		sum := 0.0
		for t := 0; t < *trials; t++ {
			r := rand.New(rand.NewPCG(uint64(n), uint64(t)))
			base := r.Uint64()
			sk := hyperloglog.New()
			for i := 0; i < n; i++ {
				sk.InsertHash(mix(base + uint64(i)))
			}
			sum += float64(sk.Estimate())/float64(n) - 1
		}
		fmt.Printf("n=%-7d mean_rel_err=%+.3f%%\n", n, 100*sum/float64(*trials))
	}

	fmt.Println("== live counter: Insert + Estimate per event (Zipf traffic) ==")
	r := rand.New(rand.NewPCG(1, 2))
	z := rand.NewZipf(r, 1.15, 4, 60000)
	sk := hyperloglog.New()
	var m0, m1 runtime.MemStats
	runtime.GC()
	runtime.ReadMemStats(&m0)
	start := time.Now()
	var last uint64
	for i := 0; i < *events; i++ {
		sk.InsertHash(mix(z.Uint64()))
		last = sk.Estimate()
	}
	el := time.Since(start)
	runtime.ReadMemStats(&m1)
	fmt.Printf("events=%d estimate=%d heap_alloc=%d B (%.0f B/event) mallocs=%d time=%v\n",
		*events, last, m1.TotalAlloc-m0.TotalAlloc,
		float64(m1.TotalAlloc-m0.TotalAlloc)/float64(*events), m1.Mallocs-m0.Mallocs, el)
}
