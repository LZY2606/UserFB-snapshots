// Command churn replays the "online backup while writing" workload we see in
// production: one long read transaction (the backup) stays open while a writer
// keeps committing small updates and short-lived readers come and go.
//
// Default mode prints commit throughput per window. With -crash it also cuts
// the database file at random points inside sampled commits (page subsets,
// torn pages, torn meta) and reopens each image to check what survived.
package main

import (
	"bytes"
	"encoding/binary"
	"flag"
	"fmt"
	"hash/fnv"
	"math/rand"
	"os"
	"path/filepath"
	"runtime/debug"
	"sort"
	"time"

	bolt "go.etcd.io/bbolt"
)

var bucket = []byte("kv")

type config struct {
	commits  int
	keys     int
	vsize    int
	seed     int64
	every    int
	window   int
	freelist string
	crash    bool
	backup   bool
	samples  int
	images   int
	windows  int
	dir      string
}

type reader struct {
	tx   *bolt.Tx
	sum  uint64
	from int
}

type stats struct {
	commitDur   time.Duration
	snapshotBad int
	crashImages int
	crashBad    int
	firstErr    string
}

func (s *stats) fail(format string, a ...any) {
	if s.firstErr == "" {
		s.firstErr = fmt.Sprintf(format, a...)
	}
}

func key(i int) []byte { return []byte(fmt.Sprintf("acct/%06d", i)) }

func value(rng *rand.Rand, seq, size int) []byte {
	b := make([]byte, size)
	binary.BigEndian.PutUint64(b, uint64(seq))
	rng.Read(b[8:])
	return b
}

func modelSum(m map[string][]byte) uint64 {
	ks := make([]string, 0, len(m))
	for k := range m {
		ks = append(ks, k)
	}
	sort.Strings(ks)
	h := fnv.New64a()
	for _, k := range ks {
		h.Write([]byte(k))
		h.Write([]byte{0})
		h.Write(m[k])
		h.Write([]byte{1})
	}
	return h.Sum64()
}

func txSum(tx *bolt.Tx) (sum uint64, n int, err error) {
	defer func() {
		if r := recover(); r != nil {
			err = fmt.Errorf("panic while reading: %v", r)
		}
	}()
	b := tx.Bucket(bucket)
	if b == nil {
		return 0, 0, fmt.Errorf("bucket missing")
	}
	h := fnv.New64a()
	c := b.Cursor()
	for k, v := c.First(); k != nil; k, v = c.Next() {
		h.Write(k)
		h.Write([]byte{0})
		h.Write(v)
		h.Write([]byte{1})
		n++
	}
	return h.Sum64(), n, nil
}

func openDB(path string, cfg *config) (*bolt.DB, error) {
	ft := bolt.FreelistArrayType
	if cfg.freelist == "hashmap" {
		ft = bolt.FreelistMapType
	}
	return bolt.Open(path, 0o600, &bolt.Options{
		NoSync:          true,
		FreelistType:    ft,
		InitialMmapSize: 1 << 30,
		Timeout:         time.Second,
	})
}

// checkImage writes img to a scratch file, opens it and compares the bucket
// content with the allowed states.
func checkImage(cfg *config, img []byte, want ...uint64) (err error) {
	defer func() {
		if r := recover(); r != nil {
			err = fmt.Errorf("panic on reopen: %v", r)
		}
	}()
	p := filepath.Join(cfg.dir, "crash.db")
	_ = os.Remove(p)
	if err := os.WriteFile(p, img, 0o600); err != nil {
		return err
	}
	db, err := openDB(p, cfg)
	if err != nil {
		return fmt.Errorf("reopen: %v", err)
	}
	defer db.Close()
	return db.View(func(tx *bolt.Tx) error {
		var errs []string
		for e := range tx.Check() {
			errs = append(errs, e.Error())
		}
		if len(errs) > 0 {
			return fmt.Errorf("check: %d errors, first: %s", len(errs), errs[0])
		}
		sum, n, err := txSum(tx)
		if err != nil {
			return err
		}
		for _, w := range want {
			if sum == w {
				return nil
			}
		}
		return fmt.Errorf("content mismatch after reopen (%d keys)", n)
	})
}

func crashImages(cfg *config, rng *rand.Rand, before, after []byte, pageSize int, sumBefore, sumAfter uint64, st *stats) {
	size := len(after)
	if len(before) > size {
		size = len(before)
	}
	base := make([]byte, size)
	copy(base, before)
	var data []int
	meta := -1
	for off := 0; off < size; off += pageSize {
		end := off + pageSize
		var a, b []byte
		if off < len(before) {
			a = before[off:min(end, len(before))]
		}
		if off < len(after) {
			b = after[off:min(end, len(after))]
		}
		if bytes.Equal(a, b) {
			continue
		}
		if off/pageSize < 2 {
			meta = off / pageSize
		} else {
			data = append(data, off/pageSize)
		}
	}
	apply := func(img []byte, pg int, upto int) {
		off := pg * pageSize
		end := min(off+pageSize, len(after))
		if off >= end {
			return
		}
		if upto > end-off {
			upto = end - off
		}
		copy(img[off:off+upto], after[off:off+upto])
	}
	for i := 0; i < cfg.images; i++ {
		img := append([]byte(nil), base...)
		want := []uint64{sumBefore}
		switch {
		case i == cfg.images-1:
			img = append(img[:0], after...)
			want = []uint64{sumAfter}
		case i == cfg.images-2 && meta >= 0:
			for _, pg := range data {
				apply(img, pg, pageSize)
			}
			apply(img, meta, 16+rng.Intn(64))
			want = []uint64{sumBefore, sumAfter}
		default:
			if len(data) == 0 {
				continue
			}
			perm := rng.Perm(len(data))
			k := 1 + rng.Intn(len(data))
			for j := 0; j < k; j++ {
				pg := data[perm[j]]
				if j == k-1 {
					apply(img, pg, 1+rng.Intn(pageSize-1))
				} else {
					apply(img, pg, pageSize)
				}
			}
		}
		st.crashImages++
		if err := checkImage(cfg, img, want...); err != nil {
			st.crashBad++
			st.fail("crash image: %v", err)
		}
	}
}

func run(cfg *config) (*stats, error) {
	st := &stats{}
	path := filepath.Join(cfg.dir, "churn.db")
	_ = os.Remove(path)
	db, err := openDB(path, cfg)
	if err != nil {
		return nil, err
	}
	defer db.Close()
	rng := rand.New(rand.NewSource(cfg.seed))
	model := make(map[string][]byte, cfg.keys)
	for lo := 0; lo < cfg.keys; lo += 1000 {
		err := db.Update(func(tx *bolt.Tx) error {
			b, err := tx.CreateBucketIfNotExists(bucket)
			if err != nil {
				return err
			}
			for i := lo; i < min(lo+1000, cfg.keys); i++ {
				v := value(rng, 0, cfg.vsize)
				if err := b.Put(key(i), v); err != nil {
					return err
				}
				model[string(key(i))] = v
			}
			return nil
		})
		if err != nil {
			return nil, err
		}
	}

	begin := func(from int) *reader {
		tx, err := db.Begin(false)
		if err != nil {
			st.fail("begin reader: %v", err)
			return nil
		}
		sum, _, err := txSum(tx)
		if err != nil || sum != modelSum(model) {
			st.snapshotBad++
			st.fail("reader at commit %d: snapshot differs from committed state at begin (%v)", from, err)
		}
		return &reader{tx: tx, sum: sum, from: from}
	}
	end := func(r *reader, at int) {
		sum, _, err := txSum(r.tx)
		if err != nil || sum != r.sum {
			st.snapshotBad++
			st.fail("reader opened at commit %d changed under it by commit %d (%v)", r.from, at, err)
		}
		_ = r.tx.Rollback()
	}

	var backup *reader
	if cfg.backup {
		backup = begin(0)
	}
	var live []*reader
	sampled := map[int]bool{}
	if cfg.crash && cfg.samples > 0 {
		for _, c := range rng.Perm(cfg.commits)[:min(cfg.samples, cfg.commits)] {
			sampled[c] = true
		}
	}
	window := max(1, cfg.commits/max(1, cfg.windows))
	var winDur time.Duration
	seq := 0
	for c := 0; c < cfg.commits; c++ {
		if cfg.every > 0 && c%cfg.every == 0 {
			if r := begin(c); r != nil {
				live = append(live, r)
			}
			for len(live) > cfg.window {
				end(live[0], c)
				live = live[1:]
			}
		}
		var before []byte
		var sumBefore uint64
		if sampled[c] {
			before, _ = os.ReadFile(path)
			sumBefore = modelSum(model)
		}
		nops := 1 + rng.Intn(3)
		type op struct {
			k   []byte
			v   []byte
			del bool
		}
		ops := make([]op, 0, nops)
		for j := 0; j < nops; j++ {
			seq++
			k := key(rng.Intn(cfg.keys))
			if _, ok := model[string(k)]; ok && rng.Intn(10) == 0 {
				ops = append(ops, op{k: k, del: true})
			} else {
				ops = append(ops, op{k: k, v: value(rng, seq, cfg.vsize)})
			}
		}
		t0 := time.Now()
		err := db.Update(func(tx *bolt.Tx) error {
			b := tx.Bucket(bucket)
			for _, o := range ops {
				if o.del {
					if err := b.Delete(o.k); err != nil {
						return err
					}
				} else if err := b.Put(o.k, o.v); err != nil {
					return err
				}
			}
			return nil
		})
		d := time.Since(t0)
		st.commitDur += d
		winDur += d
		if err != nil {
			return st, fmt.Errorf("commit %d: %v", c, err)
		}
		for _, o := range ops {
			if o.del {
				delete(model, string(o.k))
			} else {
				model[string(o.k)] = o.v
			}
		}
		if sampled[c] {
			after, _ := os.ReadFile(path)
			crashImages(cfg, rng, before, after, db.Info().PageSize, sumBefore, modelSum(model), st)
		}
		if cfg.windows > 0 && (c+1)%window == 0 {
			fi, _ := os.Stat(path)
			fmt.Printf("commits=%d..%d  %.0f commits/s  file=%.1f MiB\n", c+1-window, c+1,
				float64(window)/winDur.Seconds(), float64(fi.Size())/(1<<20))
			winDur = 0
		}
	}
	for _, r := range live {
		end(r, cfg.commits)
	}
	if backup != nil {
		end(backup, cfg.commits)
	}
	return st, nil
}

func main() {
	cfg := &config{}
	flag.IntVar(&cfg.commits, "commits", 3000, "number of write transactions")
	flag.IntVar(&cfg.keys, "keys", 5000, "keys preloaded into the bucket")
	flag.IntVar(&cfg.vsize, "value", 120, "value size in bytes")
	flag.Int64Var(&cfg.seed, "seed", 1, "workload seed")
	flag.IntVar(&cfg.every, "reader-every", 25, "open a short reader every N commits (0 = none)")
	flag.IntVar(&cfg.window, "readers", 3, "short readers kept open at once")
	flag.StringVar(&cfg.freelist, "freelist", "array", "freelist type: array or hashmap")
	flag.BoolVar(&cfg.backup, "backup", true, "keep the long backup reader open for the whole run")
	flag.BoolVar(&cfg.crash, "crash", false, "cut sampled commits and reopen the images")
	flag.IntVar(&cfg.samples, "samples", 12, "commits sampled for crash images (-crash)")
	flag.IntVar(&cfg.images, "images", 8, "images per sampled commit (-crash)")
	flag.IntVar(&cfg.windows, "windows", 10, "throughput lines to print")
	flag.StringVar(&cfg.dir, "dir", "", "scratch directory (default: temp)")
	flag.Parse()
	debug.SetPanicOnFault(true)
	if cfg.dir == "" {
		d, err := os.MkdirTemp("", "churn")
		if err != nil {
			fmt.Fprintln(os.Stderr, err)
			os.Exit(2)
		}
		defer os.RemoveAll(d)
		cfg.dir = d
	}
	st, err := run(cfg)
	if err != nil {
		fmt.Fprintln(os.Stderr, "error:", err)
		os.Exit(2)
	}
	fi, _ := os.Stat(filepath.Join(cfg.dir, "churn.db"))
	var fsz int64
	if fi != nil {
		fsz = fi.Size()
	}
	fmt.Printf("total commits=%d commit_time_ms=%.1f commits_per_s=%.0f file_bytes=%d\n",
		cfg.commits, float64(st.commitDur.Microseconds())/1000, float64(cfg.commits)/st.commitDur.Seconds(), fsz)
	fmt.Printf("snapshot_violations=%d crash_images=%d crash_bad=%d\n", st.snapshotBad, st.crashImages, st.crashBad)
	if st.firstErr != "" {
		fmt.Println("first problem:", st.firstErr)
	}
	if st.snapshotBad > 0 || st.crashBad > 0 {
		os.Exit(1)
	}
}
