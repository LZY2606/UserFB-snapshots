// Command topk-replay replays a synthetic per-flow byte-count feed through a
// Stream and audits every reported estimate against an exact shadow count.
//
//	go run ./cmd/topk-replay                 # one long-running stream
//	go run ./cmd/topk-replay -rollback 40000 # roll back to a checkpoint mid-run
package main

import (
	"bytes"
	"encoding/gob"
	"flag"
	"fmt"
	"log"
	"math/rand"
	"sort"
	"strconv"

	"github.com/dgryski/go-topk"
)

type record struct {
	flow  string
	bytes int
}

func feed(seed int64, n int) []record {
	r := rand.New(rand.NewSource(seed))
	z := rand.NewZipf(r, 1.15, 1, 30000)
	var recs []record
	total := 0
	for i := 0; i < n; i++ {
		b := 60 + r.Intn(1440)
		recs = append(recs, record{"192.168." + strconv.Itoa(int(seed)) + "." + strconv.FormatUint(z.Uint64(), 10), b})
		total += b
		if i > 0 && i%15000 == 0 {
			// an occasional bulk transfer reported as one record
			recs = append(recs, record{"bulk-" + strconv.Itoa(int(seed)) + "-" + strconv.Itoa(i), total / 30})
		}
	}
	return recs
}

func main() {
	k := flag.Int("k", 150, "number of counters")
	n := flag.Int("n", 100000, "records to replay")
	seed := flag.Int64("seed", 1, "feed seed")
	rollback := flag.Int("rollback", 0, "if >0, checkpoint after this many records and later restore it into the running stream")
	flag.Parse()

	recs := feed(*seed, *n)
	exact := map[string]int{}
	s := topk.New(*k)
	total, bad := 0, 0
	var snap []byte
	var snapExact map[string]int
	var snapTotal int

	for i, rec := range recs {
		if *rollback > 0 && i == *rollback {
			var buf bytes.Buffer
			if err := gob.NewEncoder(&buf).Encode(s); err != nil {
				log.Fatal(err)
			}
			snap = buf.Bytes()
			snapExact = map[string]int{}
			for kk, v := range exact {
				snapExact[kk] = v
			}
			snapTotal = total
		}
		if *rollback > 0 && i == 2**rollback {
			// operator rolls the counters back to the checkpoint without restarting
			if err := gob.NewDecoder(bytes.NewReader(snap)).Decode(s); err != nil {
				log.Fatal(err)
			}
			exact, total = snapExact, snapTotal
			fmt.Printf("rolled back to checkpoint taken at record %d\n", *rollback)
		}
		exact[rec.flow] += rec.bytes
		total += rec.bytes
		e := s.Insert(rec.flow, rec.bytes)
		if e.Count < exact[rec.flow] || e.Count-e.Error > exact[rec.flow] {
			bad++
			if bad <= 3 {
				fmt.Printf("record %d: %s reported count=%d error=%d, actual=%d\n", i, rec.flow, e.Count, e.Error, exact[rec.flow])
			}
		}
	}

	type kv struct {
		k string
		v int
	}
	var all []kv
	for kk, v := range exact {
		all = append(all, kv{kk, v})
	}
	sort.Slice(all, func(i, j int) bool { return all[i].v > all[j].v || all[i].v == all[j].v && all[i].k < all[j].k })
	listed := map[string]bool{}
	for _, e := range s.Keys() {
		listed[e.Key] = true
	}
	missing := 0
	for _, e := range all {
		if e.v*(*k) <= total {
			break
		}
		if !listed[e.k] {
			missing++
			fmt.Printf("flow %s carries %.2f%% of all bytes but is not listed\n", e.k, 100*float64(e.v)/float64(total))
		}
	}
	fmt.Printf("records=%d total_bytes=%d bad_estimates=%d heavy_not_listed=%d\n", len(recs), total, bad, missing)
}
