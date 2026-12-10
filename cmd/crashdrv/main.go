// Command crashdrv is a kill -9 recovery verifier for buntdb.
//
// It has two subcommands:
//
//	run     opens a database and drives a workload (durable writes, large
//	        configuration blocks, a synchronized TTL session wave and
//	        concurrent renewers). Every successfully committed write is
//	        appended to a line-based ledger so that a later `verify` run can
//	        check the database after the process has been SIGKILLed.
//	verify  opens a crashed database, checks every ledger expectation, and
//	        re-opens / shrinks / re-opens to exercise recovery and rewrite.
//
// The process is intended to be killed with SIGKILL by an external
// orchestrator at arbitrary points.
package main

import (
	"bufio"
	"encoding/base64"
	"flag"
	"fmt"
	"math/rand"
	"os"
	"path/filepath"
	"strconv"
	"strings"
	"sync"
	"sync/atomic"
	"time"

	"github.com/tidwall/buntdb"
)

func main() {
	if len(os.Args) < 2 {
		fmt.Fprintln(os.Stderr, "usage: crashdrv run|verify ...")
		os.Exit(2)
	}
	switch os.Args[1] {
	case "run":
		runCmd(os.Args[2:])
	case "verify":
		verifyCmd(os.Args[2:])
	default:
		fmt.Fprintln(os.Stderr, "unknown subcommand", os.Args[1])
		os.Exit(2)
	}
}

// ---------- ledger ----------

type ledger struct {
	mu sync.Mutex
	f  *os.File
}

func openLedger(path string, append bool) *ledger {
	flags := os.O_CREATE | os.O_WRONLY
	if append {
		flags |= os.O_APPEND
	} else {
		flags |= os.O_TRUNC
	}
	f, err := os.OpenFile(path, flags, 0666)
	if err != nil {
		fatal(err)
	}
	return &ledger{f: f}
}

func b64(s string) string { return base64.StdEncoding.EncodeToString([]byte(s)) }
func unb64(s string) string {
	b, err := base64.StdEncoding.DecodeString(s)
	if err != nil {
		fatal(err)
	}
	return string(b)
}

// expect records the authoritative value of a key after a confirmed commit.
func (l *ledger) expect(key, value string) {
	l.mu.Lock()
	defer l.mu.Unlock()
	if _, err := fmt.Fprintf(l.f, "V %s %s\n", b64(key), b64(value)); err != nil {
		fatal(err)
	}
}

// gone records a short-TTL key that must disappear once expired. A later
// expect() for the same key overrides it (renewal at the expiry moment).
func (l *ledger) gone(key string) {
	l.mu.Lock()
	defer l.mu.Unlock()
	if _, err := fmt.Fprintf(l.f, "G %s\n", b64(key)); err != nil {
		fatal(err)
	}
}

func (l *ledger) close() { _ = l.f.Close() }

type expectations struct {
	want map[string]string
	gone map[string]bool
}

func loadLedger(path string) *expectations {
	e := &expectations{want: map[string]string{}, gone: map[string]bool{}}
	f, err := os.Open(path)
	if err != nil {
		fatal(err)
	}
	defer f.Close()
	sc := bufio.NewScanner(f)
	sc.Buffer(make([]byte, 1<<20), 16<<20)
	for sc.Scan() {
		line := sc.Text()
		if len(line) == 0 {
			continue
		}
		parts := splitFields(line)
		switch parts[0] {
		case "V":
			k, v := unb64(parts[1]), unb64(parts[2])
			delete(e.gone, k)
			e.want[k] = v
		case "G":
			k := unb64(parts[1])
			delete(e.want, k)
			e.gone[k] = true
		}
	}
	if err := sc.Err(); err != nil {
		fatal(err)
	}
	return e
}

// splitFields splits a ledger line on single spaces; payloads are base64 so
// they never contain spaces.
func splitFields(s string) []string {
	var out []string
	start := 0
	for i := 0; i < len(s); i++ {
		if s[i] == ' ' {
			out = append(out, s[start:i])
			start = i + 1
		}
	}
	out = append(out, s[start:])
	return out
}

// ---------- run ----------

func runCmd(args []string) {
	fs := flag.NewFlagSet("run", flag.ExitOnError)
	dir := fs.String("dir", "", "database directory")
	ledgerPath := fs.String("ledger", "", "ledger file")
	mode := fs.String("mode", "renew", "durability|renew")
	dur := fs.Duration("dur", 30*time.Second, "run duration (0 = forever until killed)")
	writers := fs.Int("writers", 4, "durable writer goroutines")
	blobs := fs.Int("blobs", 120, "large config blocks")
	blobSize := fs.Int("blobsize", 64<<10, "blob value size")
	sessions := fs.Int("sessions", 20000, "synchronized TTL session wave")
	renewed := fs.Int("renewed", 3000, "wave sessions continuously renewed")
	renewKeys := fs.Int("renewkeys", 2000, "dedicated renewing keys")
	ttl := fs.Duration("ttl", 800*time.Millisecond, "wave TTL")
	shrinkMin := fs.Int("shrink-min", 2*1024*1024, "AutoShrinkMinSize bytes")
	seed := fs.Int64("seed", 42, "seed")
	ledgerAppend := fs.Bool("ledger-append", false, "append to existing ledger")
	barrierAfter := fs.Duration("barrier-after", 0, "if >0, quiesce workload after this long and signal ready")
	readyFile := fs.String("ready", "", "ready marker file written at the barrier")
	_ = fs.Parse(args)

	if *dir == "" || *ledgerPath == "" {
		fatal(fmt.Errorf("-dir and -ledger are required"))
	}
	if err := os.MkdirAll(*dir, 0755); err != nil {
		fatal(err)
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
	cfg.AutoShrinkMinSize = *shrinkMin
	cfg.AutoShrinkPercentage = 100
	if err := db.SetConfig(cfg); err != nil {
		fatal(err)
	}
	lg := openLedger(*ledgerPath, *ledgerAppend)
	defer lg.close()

	blobVal := func(i, ver int) string {
		b := make([]byte, *blobSize)
		prefix := "blob:" + strconv.Itoa(i) + ":v" + strconv.Itoa(ver) + ":"
		copy(b, prefix)
		for j := len(prefix); j < len(b); j++ {
			b[j] = byte('a' + (j+ver)%26)
		}
		return string(b)
	}

	// Preload large configuration blocks.
	for i := 0; i < *blobs; i++ {
		v := blobVal(i, 0)
		if err := db.Update(func(tx *buntdb.Tx) error {
			_, _, e := tx.Set("blob:"+strconv.Itoa(i), v, nil)
			return e
		}); err != nil {
			fatal(err)
		}
		lg.expect("blob:"+strconv.Itoa(i), v)
	}

	var stop atomic.Bool
	var wg sync.WaitGroup

	// Generic durable writers: unique non-expiring keys + periodic blob
	// rewrites with tens-of-KiB values.
	for w := 0; w < *writers; w++ {
		wg.Add(1)
		go func(w int) {
			defer wg.Done()
			r := rand.New(rand.NewSource(*seed + int64(w)*97))
			seq := 0
			for !stop.Load() {
				seq++
				key := "w:" + strconv.Itoa(w) + ":" + strconv.Itoa(seq)
				val := "wval-" + strconv.Itoa(w) + "-" + strconv.Itoa(seq) + "-" +
					strconv.Itoa(r.Intn(1<<20))
				if err := db.Update(func(tx *buntdb.Tx) error {
					_, _, e := tx.Set(key, val, nil)
					return e
				}); err != nil {
					fmt.Fprintln(os.Stderr, "writer:", err)
					return
				}
				lg.expect(key, val)
				if seq%25 == 0 {
					bi := r.Intn(*blobs)
					bv := blobVal(bi, seq)
					bk := "blob:" + strconv.Itoa(bi)
					if err := db.Update(func(tx *buntdb.Tx) error {
						_, _, e := tx.Set(bk, bv, nil)
						return e
					}); err != nil {
						fmt.Fprintln(os.Stderr, "blob writer:", err)
						return
					}
					lg.expect(bk, bv)
				}
			}
		}(w)
	}

	if *mode == "renew" {
		// The synchronized TTL session wave.
		waveStart := time.Now()
		for i := 0; i < *sessions; i += 500 {
			err := db.Update(func(tx *buntdb.Tx) error {
				for j := i; j < i+500 && j < *sessions; j++ {
					k := "sess:" + strconv.Itoa(j)
					v := "sval-" + strconv.Itoa(j)
					opts := &buntdb.SetOptions{Expires: true, TTL: *ttl}
					if _, _, e := tx.Set(k, v, opts); e != nil {
						return e
					}
					lg.gone(k)
				}
				return nil
			})
			if err != nil {
				fatal(err)
			}
		}
		fmt.Printf("crashdrv: wave of %d sessions with ttl=%s written at %s\n",
			*sessions, *ttl, waveStart.Format("15:04:05.000"))

		// Renewers continuously re-write a subset of the wave (some with a
		// long TTL, some with no expiry at all), plus dedicated renew keys.
		totalRenew := *renewed + *renewKeys
		renewerCount := 4
		for g := 0; g < renewerCount; g++ {
			wg.Add(1)
			go func(g int) {
				defer wg.Done()
				r := rand.New(rand.NewSource(*seed*7 + int64(g)))
				round := 0
				for !stop.Load() {
					round++
					// shard the renewed wave keys and dedicated keys.
					base := g
					for idx := base; idx < totalRenew && !stop.Load(); idx += renewerCount {
						var key string
						if idx < *renewed {
							key = "sess:" + strconv.Itoa(idx)
						} else {
							key = "ren:" + strconv.Itoa(idx-*renewed)
						}
						val := "renewed-" + key + "-r" + strconv.Itoa(round) +
							"-" + strconv.Itoa(r.Intn(1<<16))
						var opts *buntdb.SetOptions
						if round%2 == 0 {
							opts = &buntdb.SetOptions{Expires: true, TTL: 60 * time.Second}
						}
						if err := db.Update(func(tx *buntdb.Tx) error {
							_, _, e := tx.Set(key, val, opts)
							return e
						}); err != nil {
							fmt.Fprintln(os.Stderr, "renewer:", err)
							return
						}
						lg.expect(key, val)
					}
				}
			}(g)
		}
	}

	if *barrierAfter > 0 {
		time.Sleep(*barrierAfter)
		stop.Store(true)
		wg.Wait()
		// Every confirmed worker write has now appended its ledger line
		// (ledger writes are direct writes under the ledger mutex). Signal
		// the orchestrator that the workload is quiescent; it then SIGKILLs
		// this process, possibly while the background manager is shrinking.
		if *readyFile != "" {
			if err := os.WriteFile(*readyFile, []byte("ready\n"), 0666); err != nil {
				fatal(err)
			}
		}
		fmt.Println("crashdrv: barrier reached, waiting for SIGKILL")
		select {}
	}
	if *dur > 0 {
		time.Sleep(*dur)
		stop.Store(true)
		wg.Wait()
		if err := db.Close(); err != nil {
			fatal(err)
		}
		fmt.Println("crashdrv: clean run complete")
		return
	}
	// Run forever until SIGKILL (the orchestrator kills us).
	select {}
}

// ---------- verify ----------

func verifyCmd(args []string) {
	fs := flag.NewFlagSet("verify", flag.ExitOnError)
	dir := fs.String("dir", "", "database directory")
	ledgerPath := fs.String("ledger", "", "ledger file")
	wait := fs.Duration("wait", 2500*time.Millisecond, "settle time before checks")
	exact := fs.Bool("exact", false, "require exact ledger value for every key (quiescent barrier runs)")
	blobSize := fs.Int("blobsize", 64<<10, "expected blob value size")
	_ = fs.Parse(args)
	if *dir == "" || *ledgerPath == "" {
		fatal(fmt.Errorf("-dir and -ledger are required"))
	}
	exp := loadLedger(*ledgerPath)
	time.Sleep(*wait)

	path := filepath.Join(*dir, "data.db")
	db, err := buntdb.Open(path)
	if err != nil {
		fatal(fmt.Errorf("open after crash: %w", err))
	}
	failures := checkExpectations(db, exp, *exact, *blobSize)
	if failures > 0 {
		_ = db.Close()
		os.Exit(1)
	}
	if err := db.Close(); err != nil {
		fatal(err)
	}

	// Re-open and verify again (recovery is idempotent), then force a shrink
	// and verify once more through the rewrite path.
	db, err = buntdb.Open(path)
	if err != nil {
		fatal(err)
	}
	if failures := checkExpectations(db, exp, *exact, *blobSize); failures > 0 {
		_ = db.Close()
		os.Exit(1)
	}
	if err := db.Shrink(); err != nil {
		fatal(fmt.Errorf("shrink after crash: %w", err))
	}
	if err := db.Close(); err != nil {
		fatal(err)
	}
	db, err = buntdb.Open(path)
	if err != nil {
		fatal(err)
	}
	failures = checkExpectations(db, exp, *exact, *blobSize)
	_ = db.Close()
	if failures > 0 {
		os.Exit(1)
	}
	fmt.Printf("crashdrv verify OK: %d expected values, %d gone keys (exact=%v)\n",
		len(exp.want), len(exp.gone), *exact)
}

// valueOK validates a recovered value against the ledger expectation.
//
// Under an arbitrary SIGKILL the ledger append for the very last committed
// rewrite of a hot key may not have reached the ledger yet, so for keys that
// the workload rewrites many times (renewed sessions, renew keys, blobs) we
// verify the class-specific invariant: the key survives with a value that
// this workload can only have produced for that key (the renewal marker
// prefix / blob prefix and size). Unique one-shot `w:` keys and barrier runs
// are compared exactly.
func valueOK(key, want, got string, exact bool, blobSize int) bool {
	if exact || strings.HasPrefix(key, "w:") {
		return got == want
	}
	switch {
	case strings.HasPrefix(key, "blob:"):
		idx := strings.TrimPrefix(key, "blob:")
		if !strings.HasPrefix(got, "blob:"+idx+":v") {
			return false
		}
		return blobSize == 0 || len(got) == blobSize
	case strings.HasPrefix(key, "ren:"):
		j := strings.TrimPrefix(key, "ren:")
		return strings.HasPrefix(got, "renewed-ren:"+j+"-r")
	case strings.HasPrefix(key, "sess:"):
		i := strings.TrimPrefix(key, "sess:")
		return strings.HasPrefix(got, "renewed-sess:"+i+"-r")
	default:
		return got == want
	}
}

func checkExpectations(db *buntdb.DB, exp *expectations, exact bool, blobSize int) int {
	failures := 0
	// Expected live values must be present and satisfy their invariant.
	// Poll briefly for timing/settling, but never tolerate a wrong value.
	deadline := time.Now().Add(4 * time.Second)
	for {
		bad := 0
		_ = db.View(func(tx *buntdb.Tx) error {
			for k, want := range exp.want {
				got, err := tx.Get(k)
				if err != nil || !valueOK(k, want, got, exact, blobSize) {
					bad++
					if failures < 12 {
						fmt.Printf("MISMATCH key=%q err=%v wantLen=%d gotLen=%d exact=%v\n",
							k, err, len(want), len(got), exact)
					}
					failures++
				}
			}
			return nil
		})
		if bad == 0 || time.Now().After(deadline) {
			break
		}
		time.Sleep(100 * time.Millisecond)
	}

	// Gone keys must report NotFound.
	for k := range exp.gone {
		err := db.View(func(tx *buntdb.Tx) error {
			_, gerr := tx.Get(k)
			if gerr != buntdb.ErrNotFound {
				fmt.Printf("EXPIRED-KEY-REAPPEARED key=%q err=%v\n", k, gerr)
				failures++
			}
			return nil
		})
		if err != nil {
			fatal(err)
		}
	}

	// A full ascending scan must not surface any gone key (the scan hides
	// expired items anyway; this also covers tree leakage).
	goneSet := exp.gone
	_ = db.View(func(tx *buntdb.Tx) error {
		return tx.Ascend("", func(key, value string) bool {
			if goneSet[key] {
				fmt.Printf("EXPIRED-KEY-IN-SCAN key=%q valueLen=%d\n", key, len(value))
				failures++
			}
			return true
		})
	})
	if failures == 0 {
		fmt.Printf("checks passed: %d want, %d gone\n", len(exp.want), len(exp.gone))
	}
	return failures
}

func fatal(err error) {
	fmt.Fprintln(os.Stderr, "crashdrv:", err)
	os.Exit(2)
}
