// Command minhash-lsh-rangecheck replays the partition-overlap check used by
// the replica auditor: every partition is the set of auto-increment row ids
// it holds, encoded as 8-byte big-endian keys (the store's key format).
//
//	go run ./cmd/minhash-lsh-rangecheck
package main

import (
	"encoding/binary"
	"fmt"
	"math/rand"
	"runtime"

	minhashlsh "github.com/ekzhu/minhash-lsh"
)

const numHash = 128

func key(id uint64) []byte {
	b := make([]byte, 8)
	binary.BigEndian.PutUint64(b, id)
	return b
}

// partition returns the row ids [start, start+n).
func partition(start, n uint64) []uint64 {
	ids := make([]uint64, n)
	for i := range ids {
		ids[i] = start + uint64(i)
	}
	return ids
}

func signature(seed int64, ids []uint64) []uint64 {
	m := minhashlsh.NewMinhash(seed, numHash)
	for _, id := range ids {
		m.Push(key(id))
	}
	return append([]uint64(nil), m.Signature()...)
}

func agreement(a, b []uint64) float64 {
	c := 0
	for i := range a {
		if a[i] == b[i] {
			c++
		}
	}
	return float64(c) / float64(len(a))
}

func main() {
	fmt.Println("overlap check: two partitions of n rows sharing 8/9 of them (exact Jaccard 0.800)")
	for _, n := range []uint64{45, 450, 4500, 45000} {
		shift := n / 9
		sum := 0.0
		const seeds = 40
		for s := int64(1); s <= seeds; s++ {
			base := uint64(s) * 1000003
			a := signature(s, partition(base, n))
			b := signature(s, partition(base+shift, n))
			sum += agreement(a, b)
		}
		fmt.Printf("  n=%-6d estimated similarity (mean of %d seeds) = %.3f\n", n, seeds, sum/seeds)
	}

	// LSH search: 400 partitions, 200 of them are shifted copies (Jaccard 0.8-0.9)
	rng := rand.New(rand.NewSource(7))
	type part struct {
		name string
		sig  []uint64
	}
	var parts []part
	truePairs := map[string]string{}
	for i := 0; i < 200; i++ {
		n := uint64(60 + rng.Intn(2000))
		start := uint64(rng.Int63n(1 << 40))
		shift := n * uint64(5+rng.Intn(6)) / 100
		a := fmt.Sprintf("p%03da", i)
		b := fmt.Sprintf("p%03db", i)
		parts = append(parts, part{a, signature(42, partition(start, n))})
		parts = append(parts, part{b, signature(42, partition(start+shift, n))})
		truePairs[a] = b
	}
	var ms0, ms1 runtime.MemStats
	runtime.GC()
	runtime.ReadMemStats(&ms0)
	lsh := minhashlsh.NewMinhashLSH(numHash, 0.8, len(parts))
	for _, p := range parts {
		lsh.Add(p.name, p.sig)
	}
	lsh.Index()
	found, cands := 0, 0
	for _, p := range parts {
		res := lsh.Query(p.sig)
		cands += len(res)
		if want, ok := truePairs[p.name]; ok {
			for _, r := range res {
				if r.(string) == want {
					found++
					break
				}
			}
		}
	}
	runtime.ReadMemStats(&ms1)
	k, l := lsh.Params()
	fmt.Printf("LSH threshold 0.8 (k=%d, l=%d): found %d of %d shifted-copy pairs, %.2f candidates per query\n",
		k, l, found, len(truePairs), float64(cands)/float64(len(parts)))
	fmt.Printf("index+query: %d allocations, %d bytes for %d partitions\n",
		ms1.Mallocs-ms0.Mallocs, ms1.TotalAlloc-ms0.TotalAlloc, len(parts))
}
