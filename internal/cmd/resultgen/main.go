// Command resultgen writes synthetic vegeta result files that look like the
// output of the same attack run from several load generator hosts at once.
// Each host gets its own file; results are written in completion order, as
// `vegeta attack` does.
package main

import (
	"flag"
	"fmt"
	"log"
	"math"
	"math/rand"
	"os"
	"path/filepath"
	"sort"
	"time"

	vegeta "github.com/tsenart/vegeta/v12/lib"
)

func main() {
	var (
		hosts = flag.Int("hosts", 3, "number of load generator hosts")
		n     = flag.Int("n", 20000, "hits per host")
		name  = flag.String("name", "checkout", "attack name used on every host")
		out   = flag.String("out", ".", "output directory")
		seed  = flag.Int64("seed", 1, "random seed")
		rate  = flag.Float64("rate", 500, "rate of the first host, hits/s")
		step  = flag.Float64("step", 0.45, "every further host runs this fraction faster than the first one")
		skew  = flag.Duration("skew", 400*time.Millisecond, "maximum difference between the hosts' start times")
	)
	flag.Parse()

	rng := rand.New(rand.NewSource(*seed))
	start := time.Date(2026, 11, 3, 14, 0, 0, 0, time.UTC)

	for h := 0; h < *hosts; h++ {
		hostRate := *rate * (1 + *step*float64(h))
		began := start
		if *skew > 0 {
			began = began.Add(time.Duration(rng.Int63n(int64(*skew))))
		}
		interval := float64(time.Second) / hostRate

		rs := make([]vegeta.Result, *n)
		for i := range rs {
			r := &rs[i]
			r.Attack = *name
			r.Seq = uint64(i)
			r.Method = "GET"
			r.URL = "http://shop.internal/checkout"
			r.Timestamp = began.Add(time.Duration(float64(i)*interval) + time.Duration(rng.Intn(1000)))
			lat := math.Exp(rng.NormFloat64()*0.45) * 12e6
			if rng.Float64() < 0.01 {
				lat = 3e8 + rng.Float64()*2.2e9
			}
			r.Latency = time.Duration(lat)
			r.BytesOut = 0
			switch u := rng.Float64(); {
			case u < 0.02:
				r.Code = 503
				r.Error = "503 Service Unavailable"
			case u < 0.03:
				r.Code = 0
				r.Error = "context deadline exceeded"
			default:
				r.Code = 200
				r.BytesIn = uint64(800 + rng.Intn(400))
			}
		}
		sort.SliceStable(rs, func(i, j int) bool { return rs[i].End().Before(rs[j].End()) })

		path := filepath.Join(*out, fmt.Sprintf("host-%d.bin", h+1))
		f, err := os.Create(path)
		if err != nil {
			log.Fatal(err)
		}
		enc := vegeta.NewEncoder(f)
		for i := range rs {
			if err := enc.Encode(&rs[i]); err != nil {
				log.Fatal(err)
			}
		}
		if err := f.Close(); err != nil {
			log.Fatal(err)
		}
		fmt.Printf("%s: %d results, %.0f hits/s, first hit %s\n", path, *n, hostRate, began.Format(time.RFC3339Nano))
	}
}
