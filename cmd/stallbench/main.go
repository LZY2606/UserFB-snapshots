// Command stallbench drives a buntdb database with tight-loop concurrent
// writers and readers and measures the longest interval during which NO
// operation completes -- the "all reads and writes are stuck" segment.
//
// It is a local verification tool for the stall-reduction work; it is not
// part of the public API.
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

type event struct {
	at    int64 // completion time, nanoseconds since run start
	class byte  // 'w' or 'r'
}

type recorder struct {
	mu     sync.Mutex
	events []event
}

func (r *recorder) add(at time.Duration, class byte) {
	r.mu.Lock()
	r.events = append(r.events, event{at: int64(at), class: class})
	r.mu.Unlock()
}

func main() {
	scenario := flag.String("scenario", "expiry", "blobs|expiry|heavy|mixed")
	dir := flag.String("dir", "", "working directory (default: fresh dir under cache)")
	dur := flag.Duration("dur", 10*time.Second, "measurement duration")
	writers := flag.Int("writers", 6, "writer goroutines")
	readers := flag.Int("readers", 6, "reader goroutines")
	keys := flag.Int("keys", 30000, "small hot keys")
	vsize := flag.Int("vsize", 512, "small value size")
	batch := flag.Int("batch", 4, "keys per write tx")
	blobs := flag.Int("blobs", 400, "large config blobs")
	blobSize := flag.Int("blobsize", 128<<10, "blob size")
	sessions := flag.Int("sessions", 200000, "expiring sessions")
	ttl := flag.Duration("ttl", 3*time.Second, "session TTL")
	burstAt := flag.Duration("burst-at", 800*time.Millisecond, "when the session burst starts")
	heavySize := flag.Int("heavysize", 48<<10, "per-write value size for heavy scenario")
	shrinkMin := flag.Int("shrink-min", 32*1024*1024, "AutoShrinkMinSize")
	seed := flag.Int64("seed", 7, "random seed")
	flag.Parse()

	if *dir == "" {
		*dir, _ = os.MkdirTemp(os.Getenv("TMPDIR"), "stallbench-")
	}
	if err := os.MkdirAll(*dir, 0755); err != nil {
		fatal(err)
	}
	path := filepath.Join(*dir, "data.db")
	_ = os.Remove(path)
	db, err := buntdb.Open(path)
	if err != nil {
		fatal(err)
	}
	var cfg buntdb.Config
	if err := db.ReadConfig(&cfg); err != nil {
		fatal(err)
	}
	cfg.SyncPolicy = buntdb.EverySecond
	cfg.AutoShrinkMinSize = *shrinkMin
	cfg.AutoShrinkPercentage = 100
	if err := db.SetConfig(cfg); err != nil {
		fatal(err)
	}

	rnd := rand.New(rand.NewSource(*seed))
	mkval := func(r *rand.Rand, k, ver, size int) string {
		b := make([]byte, size)
		for i := range b {
			b[i] = byte('a' + r.Intn(26))
		}
		prefix := strconv.Itoa(k) + ":" + strconv.Itoa(ver) + ":"
		copy(b, prefix)
		return string(b)
	}
	key := func(i int) string { return fmt.Sprintf("key:%07d", i) }

	// ---- preload ----
	preStart := time.Now()
	if *scenario == "blobs" || *scenario == "mixed" || *scenario == "expiry" {
		for i := 0; i < *blobs; i++ {
			b := mkval(rnd, i, 0, *blobSize)
			if err := db.Update(func(tx *buntdb.Tx) error {
				_, _, err := tx.Set("cfg:"+strconv.Itoa(i), b, nil)
				return err
			}); err != nil {
				fatal(err)
			}
		}
	}
	for i := 0; i < *keys; i += 1000 {
		if err := db.Update(func(tx *buntdb.Tx) error {
			for j := i; j < i+1000 && j < *keys; j++ {
				if _, _, err := tx.Set(key(j), mkval(rnd, j, 0, *vsize), nil); err != nil {
					return err
				}
			}
			return nil
		}); err != nil {
			fatal(err)
		}
	}
	if *scenario == "heavy" {
		// a few big keys that heavy writers churn
		for w := 0; w < *writers; w++ {
			b := make([]byte, *heavySize)
			if err := db.Update(func(tx *buntdb.Tx) error {
				_, _, err := tx.Set("heavy:"+strconv.Itoa(w), string(b), nil)
				return err
			}); err != nil {
				fatal(err)
			}
		}
	}
	fmt.Printf("scenario=%s dir=%s preload=%v blobs=%d@%d keys=%d sessions=%d ttl=%s\n",
		*scenario, *dir, time.Since(preStart).Round(time.Millisecond),
		*blobs, *blobSize, *keys, *sessions, *ttl)

	rec := &recorder{}
	begin := time.Now()
	var stop atomic.Bool
	var wg sync.WaitGroup
	wlat := make([][]time.Duration, *writers)
	rlat := make([][]time.Duration, *readers)

	// writers
	for w := 0; w < *writers; w++ {
		wg.Add(1)
		go func(w int) {
			defer wg.Done()
			r := rand.New(rand.NewSource(*seed*100 + int64(w)))
			last := 0
			for !stop.Load() {
				t0 := time.Now()
				var err error
				if *scenario == "heavy" {
					v := make([]byte, *heavySize)
					for i := range v {
						v[i] = byte('a' + r.Intn(26))
					}
					err = db.Update(func(tx *buntdb.Tx) error {
						_, _, e := tx.Set("heavy:"+strconv.Itoa(w), string(v), nil)
						return e
					})
					last++
				} else {
					ks := make([]int, *batch)
					vs := make([]string, *batch)
					for i := range ks {
						ks[i] = r.Intn(*keys)
						vs[i] = mkval(r, ks[i], last, *vsize)
					}
					err = db.Update(func(tx *buntdb.Tx) error {
						for i, k := range ks {
							if _, _, e := tx.Set(key(k), vs[i], nil); e != nil {
								return e
							}
						}
						return nil
					})
					last++
				}
				d := time.Since(t0)
				if err != nil {
					fmt.Fprintln(os.Stderr, "writer:", err)
					return
				}
				wlat[w] = append(wlat[w], d)
				rec.add(time.Since(begin), 'w')
			}
		}(w)
	}
	// readers
	for rd := 0; rd < *readers; rd++ {
		wg.Add(1)
		go func(rd int) {
			defer wg.Done()
			r := rand.New(rand.NewSource(*seed*1000 + int64(rd)))
			for !stop.Load() {
				k := r.Intn(*keys)
				t0 := time.Now()
				err := db.View(func(tx *buntdb.Tx) error {
					_, e := tx.Get(key(k))
					return e
				})
				d := time.Since(t0)
				if err != nil && err != buntdb.ErrNotFound {
					fmt.Fprintln(os.Stderr, "reader:", err)
					return
				}
				rlat[rd] = append(rlat[rd], d)
				rec.add(time.Since(begin), 'r')
			}
		}(rd)
	}

	// expiry wave burst
	if *scenario == "expiry" || *scenario == "mixed" {
		wg.Add(1)
		go func() {
			defer wg.Done()
			time.Sleep(*burstAt)
			bt := time.Now()
			for i := 0; i < *sessions && !stop.Load(); i += 500 {
				err := db.Update(func(tx *buntdb.Tx) error {
					for j := i; j < i+500 && j < *sessions; j++ {
						opts := &buntdb.SetOptions{Expires: true, TTL: *ttl}
						if _, _, e := tx.Set("sess:"+strconv.Itoa(j), "u"+strconv.Itoa(j), opts); e != nil {
							return e
						}
					}
					return nil
				})
				if err != nil {
					fmt.Fprintln(os.Stderr, "burst:", err)
					return
				}
			}
			fmt.Printf("burst inserted %d sessions in %v (wave expires ~%v after start)\n",
				*sessions, time.Since(bt).Round(time.Millisecond),
				(*burstAt + *ttl).Round(time.Millisecond))
		}()
	}

	time.Sleep(*dur)
	stop.Store(true)
	wg.Wait()
	if err := db.Close(); err != nil {
		fatal(err)
	}

	// ---- stall gap analysis ----
	rec.mu.Lock()
	evs := rec.events
	rec.mu.Unlock()
	sort.Slice(evs, func(i, j int) bool { return evs[i].at < evs[j].at })
	var maxGap time.Duration
	maxIdx := -1
	gaps := make([]gap, 0, 32)
	for i := 1; i < len(evs); i++ {
		g := time.Duration(evs[i].at - evs[i-1].at)
		if g > maxGap {
			maxGap = g
			maxIdx = i
		}
		if g > 5*time.Millisecond {
			gaps = append(gaps, gap{at: time.Duration(evs[i-1].at), d: g,
				from: evs[i-1].class, to: evs[i].class})
		}
	}
	sort.Slice(gaps, func(i, j int) bool { return gaps[i].d > gaps[j].d })
	fmt.Printf("\n=== %s: events=%d  MAX ALL-BLOCKED GAP = %v (after event %d at %v)\n",
		*scenario, len(evs), maxGap.Round(time.Microsecond), maxIdx,
		time.Duration(evs[maxIdx-1].at).Round(time.Millisecond))
	fmt.Println("top gaps (>5ms):")
	for i := 0; i < len(gaps) && i < 12; i++ {
		fmt.Printf("  gap %8v at t=%7v  (%c->%c)\n",
			gaps[i].d.Round(time.Microsecond), gaps[i].at.Round(time.Millisecond),
			gaps[i].from, gaps[i].to)
	}
	reportLat("write", wlat)
	reportLat("read", rlat)
}

type gap struct {
	at   time.Duration
	d    time.Duration
	from byte
	to   byte
}

func reportLat(name string, lats [][]time.Duration) {
	var all []time.Duration
	for _, l := range lats {
		all = append(all, l...)
	}
	if len(all) == 0 {
		return
	}
	sort.Slice(all, func(i, j int) bool { return all[i] < all[j] })
	q := func(p float64) time.Duration { return all[int(float64(len(all)-1)*p)] }
	fmt.Printf("%s: n=%d p50=%v p99=%v p99.9=%v max=%v\n", name, len(all),
		q(0.5).Round(time.Microsecond), q(0.99).Round(time.Microsecond),
		q(0.999).Round(time.Microsecond), all[len(all)-1].Round(time.Microsecond))
}

func fatal(err error) {
	fmt.Fprintln(os.Stderr, "stallbench:", err)
	os.Exit(1)
}
