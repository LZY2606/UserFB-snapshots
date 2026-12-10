// Command fpcheck builds integer-keyed filters the way our ingestion jobs do
// and reports the observed false positive rate next to the configured one.
package main

import (
	"flag"
	"fmt"
	"time"

	"github.com/bits-and-blooms/bloom/v3"
)

type keyset struct {
	name string
	key  func(i uint64) uint64
}

func main() {
	n := flag.Uint("n", 200000, "keys inserted per filter")
	q := flag.Uint("q", 1000000, "absent keys probed per filter")
	flag.Parse()

	sets := []keyset{
		{"row-id", func(i uint64) uint64 { return 1 + i }},
		{"page-offset", func(i uint64) uint64 { return i * 4096 }},
		{"shard|seq", func(i uint64) uint64 { return (i%32)<<56 | i/32 }},
		{"epoch-ms", func(i uint64) uint64 { return 1733700000000 + i*250 }},
	}
	for _, p := range []float64{0.01, 0.001} {
		for _, s := range sets {
			f := bloom.NewWithEstimates(*n, p)
			for i := uint64(0); i < uint64(*n); i++ {
				f.AddUint64(s.key(i))
			}
			fp := 0
			start := time.Now()
			for i := uint64(0); i < uint64(*q); i++ {
				if f.TestUint64(s.key(uint64(*n) + 17 + i)) {
					fp++
				}
			}
			el := time.Since(start)
			fmt.Printf("p=%-6g keys=%-12s m=%-8d k=%-2d observed=%.5f (%.1fx configured)  %.1f ns/lookup\n",
				p, s.name, f.Cap(), f.K(), float64(fp)/float64(*q), float64(fp)/float64(*q)/p,
				float64(el.Nanoseconds())/float64(*q))
		}
	}
}
