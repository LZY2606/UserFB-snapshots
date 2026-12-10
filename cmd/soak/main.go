// Command soak drives a persistent buntdb database with concurrent writers
// and readers while the background manager syncs and shrinks the append only
// file, then reports request latency and checks the data after a reopen.
package main

import (
	"flag"
	"fmt"
	"math/rand"
	"os"
	"path/filepath"
	"sort"
	"strconv"
	"sync"
	"sync/atomic"
	"time"

	"github.com/tidwall/buntdb"
)

func main() {
	dir := flag.String("dir", "", "working directory (default: a fresh temp dir)")
	nkeys := flag.Int("keys", 40000, "number of distinct keys")
	vsize := flag.Int("val", 512, "value size in bytes")
	writers := flag.Int("writers", 4, "concurrent writer goroutines")
	readers := flag.Int("readers", 2, "concurrent reader goroutines")
	batch := flag.Int("batch", 4, "keys per write transaction")
	dur := flag.Duration("dur", 8*time.Second, "how long to run the load")
	minShrink := flag.Int("shrink-min", 100000000, "AutoShrinkMinSize in bytes")
	blobs := flag.Int("blobs", 500, "number of large configuration blobs")
	blobSize := flag.Int("blob", 128<<10, "size of a configuration blob")
	sessions := flag.Int("sessions", 200000, "short lived session keys written during the run")
	ttl := flag.Duration("ttl", 3*time.Second, "time to live of session keys")
	seed := flag.Int64("seed", 1, "random seed")
	flag.Parse()

	if *dir == "" {
		d, err := os.MkdirTemp("", "buntdb-soak-")
		if err != nil {
			fatal(err)
		}
		defer os.RemoveAll(d)
		*dir = d
	}
	path := filepath.Join(*dir, "data.db")
	db, err := buntdb.Open(path)
	if err != nil {
		fatal(err)
	}
	var cfg buntdb.Config
	if err := db.ReadConfig(&cfg); err != nil {
		fatal(err)
	}
	cfg.SyncPolicy = buntdb.EverySecond
	cfg.AutoShrinkMinSize = *minShrink
	cfg.AutoShrinkPercentage = 100
	if err := db.SetConfig(cfg); err != nil {
		fatal(err)
	}

	rnd := rand.New(rand.NewSource(*seed))
	val := func(r *rand.Rand, k, ver, size int) string {
		b := make([]byte, size)
		for i := range b {
			b[i] = byte('a' + r.Intn(26))
		}
		s := strconv.Itoa(k) + ":" + strconv.Itoa(ver) + ":"
		copy(b, s)
		return string(b)
	}
	// preload
	for i := 0; i < *nkeys; i += 1000 {
		err := db.Update(func(tx *buntdb.Tx) error {
			for j := i; j < i+1000 && j < *nkeys; j++ {
				if _, _, err := tx.Set(key(j), val(rnd, j, 0, *vsize), nil); err != nil {
					return err
				}
			}
			return nil
		})
		if err != nil {
			fatal(err)
		}
	}

	for i := 0; i < *blobs; i++ {
		b := val(rnd, i, 0, *blobSize)
		err := db.Update(func(tx *buntdb.Tx) error {
			_, _, err := tx.Set("cfg:"+strconv.Itoa(i), b, nil)
			return err
		})
		if err != nil {
			fatal(err)
		}
	}
	begin := time.Now()

	// each writer owns the keys congruent to its id, so the final value of
	// every key is known without coordination.
	last := make([]int, *nkeys)
	var stop atomic.Bool
	var wg sync.WaitGroup
	wlat := make([][]sample, *writers)
	rlat := make([][]sample, *readers)
	var shrinks atomic.Int64
	for w := 0; w < *writers; w++ {
		wg.Add(1)
		go func(w int) {
			defer wg.Done()
			r := rand.New(rand.NewSource(*seed*100 + int64(w)))
			owned := (*nkeys - w + *writers - 1) / *writers
			for !stop.Load() {
				ks := make([]int, *batch)
				vs := make([]string, *batch)
				seen := map[int]bool{}
				for i := range ks {
					for {
						ks[i] = w + r.Intn(owned)*(*writers)
						if !seen[ks[i]] {
							break
						}
					}
					seen[ks[i]] = true
					vs[i] = val(r, ks[i], last[ks[i]]+1, *vsize)
				}
				t0 := time.Now()
				err := db.Update(func(tx *buntdb.Tx) error {
					for i, k := range ks {
						if _, _, err := tx.Set(key(k), vs[i], nil); err != nil {
							return err
						}
					}
					return nil
				})
				wlat[w] = append(wlat[w], sample{t0.Sub(begin), time.Since(t0)})
				if err != nil {
					fatal(err)
				}
				for _, k := range ks {
					last[k]++
				}
			}
		}(w)
	}
	for rd := 0; rd < *readers; rd++ {
		wg.Add(1)
		go func(rd int) {
			defer wg.Done()
			r := rand.New(rand.NewSource(*seed*1000 + int64(rd)))
			for !stop.Load() {
				k := r.Intn(*nkeys)
				t0 := time.Now()
				err := db.View(func(tx *buntdb.Tx) error {
					_, err := tx.Get(key(k))
					return err
				})
				rlat[rd] = append(rlat[rd], sample{t0.Sub(begin), time.Since(t0)})
				if err != nil {
					fatal(err)
				}
				time.Sleep(200 * time.Microsecond)
			}
		}(rd)
	}
	// a login burst: many sessions created at about the same time with the
	// same time to live, so they also expire together.
	wg.Add(1)
	go func() {
		defer wg.Done()
		time.Sleep(*dur / 8)
		for i := 0; i < *sessions && !stop.Load(); i += 500 {
			err := db.Update(func(tx *buntdb.Tx) error {
				for j := i; j < i+500 && j < *sessions; j++ {
					opts := &buntdb.SetOptions{Expires: true, TTL: *ttl}
					if _, _, err := tx.Set("sess:"+strconv.Itoa(j), "u"+strconv.Itoa(j), opts); err != nil {
						return err
					}
				}
				return nil
			})
			if err != nil {
				fatal(err)
			}
		}
	}()
	// watch the file for shrinks
	go func() {
		var prev int64
		for !stop.Load() {
			if fi, err := os.Stat(path); err == nil {
				if fi.Size() < prev {
					shrinks.Add(1)
				}
				prev = fi.Size()
			}
			time.Sleep(20 * time.Millisecond)
		}
	}()
	time.Sleep(*dur)
	stop.Store(true)
	wg.Wait()
	if err := db.Close(); err != nil {
		fatal(err)
	}

	report("write", wlat)
	report("read", rlat)
	fmt.Printf("shrinks observed: %d\n", shrinks.Load())

	// reopen and verify
	db, err = buntdb.Open(path)
	if err != nil {
		fatal(err)
	}
	bad := 0
	_ = db.View(func(tx *buntdb.Tx) error {
		for k := 0; k < *nkeys; k++ {
			v, err := tx.Get(key(k))
			want := strconv.Itoa(k) + ":" + strconv.Itoa(last[k]) + ":"
			if err != nil || len(v) < len(want) || v[:len(want)] != want {
				bad++
			}
		}
		return nil
	})
	db.Close()
	fmt.Printf("reopen: %d keys, %d mismatched\n", *nkeys, bad)
}

func key(i int) string { return fmt.Sprintf("key:%07d", i) }

type sample struct {
	at, lat time.Duration
}

func report(name string, lat [][]sample) {
	var all []sample
	for _, l := range lat {
		all = append(all, l...)
	}
	if len(all) == 0 {
		fmt.Printf("%s: no samples\n", name)
		return
	}
	sort.Slice(all, func(i, j int) bool { return all[i].lat < all[j].lat })
	q := func(p float64) time.Duration { return all[int(float64(len(all)-1)*p)].lat }
	fmt.Printf("%s: n=%d p50=%v p99=%v p99.9=%v max=%v\n", name, len(all),
		q(0.5), q(0.99), q(0.999), all[len(all)-1].lat)
	fmt.Printf("  slowest:")
	for i := len(all) - 1; i >= 0 && i >= len(all)-5; i-- {
		fmt.Printf(" %v@%.2fs", all[i].lat.Round(time.Millisecond), all[i].at.Seconds())
	}
	fmt.Println()
}

func fatal(err error) {
	fmt.Fprintln(os.Stderr, "soak:", err)
	os.Exit(1)
}
