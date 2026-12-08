// Command walcrash replays power-loss crashes against the WAL.
//
// Every run writes a WAL, takes an image of the last segment right after the
// last acknowledged Save, lets one more batch reach the page cache, and then
// rebuilds the segment sector by sector as a disk could have left it after
// losing power. The WAL is then recovered the way a member restarts
// (Open+ReadAll, Repair and retry on io.ErrUnexpectedEOF), more entries are
// appended, and the WAL is opened once more to make sure nothing that was
// acknowledged has disappeared.
package main

import (
	"bytes"
	"errors"
	"flag"
	"fmt"
	"io"
	"math/rand"
	"os"
	"path/filepath"
	"sort"
	"strings"
	"time"

	"etcdwal/internal/zap"
	"etcdwal/raftpb"
	"etcdwal/wal"
	"etcdwal/wal/walpb"
)

const sector = 512

type config struct {
	runs     int
	seed     int64
	entries  int
	batch    int
	minSize  int
	maxSize  int
	inflight int
	mode     string
	keep     bool
	verbose  bool
}

func main() {
	var c config
	flag.IntVar(&c.runs, "runs", 12, "number of crash/recover cycles")
	flag.Int64Var(&c.seed, "seed", 1, "random seed")
	flag.IntVar(&c.entries, "entries", 400, "acknowledged entries written before the crash")
	flag.IntVar(&c.batch, "batch", 8, "entries per Save call")
	flag.IntVar(&c.minSize, "min", 64, "minimum entry payload size")
	flag.IntVar(&c.maxSize, "max", 2048, "maximum entry payload size")
	flag.IntVar(&c.inflight, "inflight", 6, "entries in the batch that is in flight when power is lost")
	flag.StringVar(&c.mode, "mode", "mixed", "torn-write model: prefix, scatter, hole or mixed")
	flag.BoolVar(&c.keep, "keep", false, "keep the WAL directories of failing runs")
	flag.BoolVar(&c.verbose, "v", false, "print every run")
	flag.Parse()

	rng := rand.New(rand.NewSource(c.seed))
	var times []time.Duration
	failed := 0
	for i := 0; i < c.runs; i++ {
		mode := c.mode
		if mode == "mixed" {
			mode = []string{"prefix", "scatter", "hole"}[i%3]
		}
		res := runOnce(c, mode, rng.Int63())
		times = append(times, res.recovery)
		if res.err != nil {
			failed++
			fmt.Printf("run %2d mode=%-7s FAIL %v\n", i, mode, res.err)
			if c.keep {
				fmt.Printf("        kept %s\n", res.dir)
			} else {
				os.RemoveAll(res.dir)
			}
			continue
		}
		os.RemoveAll(res.dir)
		if c.verbose {
			fmt.Printf("run %2d mode=%-7s ok   acked=%d recovered=%d recovery=%v\n", i, mode, res.acked, res.recovered, res.recovery.Round(time.Microsecond))
		}
	}
	sort.Slice(times, func(i, j int) bool { return times[i] < times[j] })
	fmt.Printf("runs=%d failed=%d recovery median=%v max=%v\n", c.runs, failed, times[len(times)/2].Round(time.Microsecond), times[len(times)-1].Round(time.Microsecond))
	if failed > 0 {
		os.Exit(1)
	}
}

type result struct {
	dir       string
	acked     int
	recovered int
	recovery  time.Duration
	err       error
}

func payload(rng *rand.Rand, idx uint64, min, max int) []byte {
	n := min
	if max > min {
		n += rng.Intn(max - min + 1)
	}
	b := make([]byte, n)
	rng.Read(b)
	copy(b, fmt.Sprintf("entry-%d|", idx))
	return b
}

func lastSegment(dir string) (string, error) {
	names, err := filepath.Glob(filepath.Join(dir, "*.wal"))
	if err != nil || len(names) == 0 {
		return "", fmt.Errorf("no wal files in %s", dir)
	}
	sort.Strings(names)
	return names[len(names)-1], nil
}

func runOnce(c config, mode string, seed int64) (res result) {
	rng := rand.New(rand.NewSource(seed))
	lg := zap.NewFromEnv()
	dir, err := os.MkdirTemp("", "walcrash-")
	if err != nil {
		res.err = err
		return res
	}
	res.dir = dir

	w, err := wal.Create(lg, dir, []byte("walcrash"))
	if err != nil {
		res.err = err
		return res
	}
	w.SetUnsafeNoFsync()

	var want [][]byte
	idx := uint64(0)
	save := func(n int) error {
		ents := make([]*raftpb.Entry, 0, n)
		for j := 0; j < n; j++ {
			idx++
			d := payload(rng, idx, c.minSize, c.maxSize)
			want = append(want, d)
			ents = append(ents, &raftpb.Entry{Term: 1, Index: idx, Data: d})
		}
		return w.Save(&raftpb.HardState{Term: 1, Vote: 1, Commit: idx}, ents)
	}
	for int(idx) < c.entries {
		n := c.batch
		if rem := c.entries - int(idx); rem < n {
			n = rem
		}
		if err := save(n); err != nil {
			res.err = err
			return res
		}
	}
	res.acked = int(idx)

	seg, err := lastSegment(dir)
	if err != nil {
		res.err = err
		return res
	}
	durable, err := os.ReadFile(seg)
	if err != nil {
		res.err = err
		return res
	}
	if err := save(c.inflight); err != nil {
		res.err = err
		return res
	}
	if err := w.Close(); err != nil {
		res.err = err
		return res
	}
	if seg2, _ := lastSegment(dir); seg2 != seg {
		// the in-flight batch cut a new segment; nothing torn to model
		res.err = nil
	} else {
		volatile, err := os.ReadFile(seg)
		if err != nil {
			res.err = err
			return res
		}
		crashImage := tear(rng, mode, durable, volatile)
		if err := os.WriteFile(seg, crashImage, 0o600); err != nil {
			res.err = err
			return res
		}
	}

	start := time.Now()
	w, ents, err := recoverWAL(lg, dir)
	res.recovery = time.Since(start)
	if err != nil {
		res.err = fmt.Errorf("recover: %w", err)
		return res
	}
	res.recovered = len(ents)
	if err := checkEntries(ents, want, res.acked); err != nil {
		w.Close()
		res.err = fmt.Errorf("after recovery: %w", err)
		return res
	}

	// keep serving: append a few more entries on top of what was recovered
	want = want[:len(ents)]
	idx = uint64(len(ents))
	w.SetUnsafeNoFsync()
	if err := save(4); err != nil {
		res.err = fmt.Errorf("append after recovery: %w", err)
		return res
	}
	if err := w.Close(); err != nil {
		res.err = err
		return res
	}

	w, ents, err = recoverWAL(lg, dir)
	if err != nil {
		res.err = fmt.Errorf("reopen after append: %w", err)
		return res
	}
	w.Close()
	if len(ents) != len(want) {
		res.err = fmt.Errorf("reopen after append: have %d entries, want %d", len(ents), len(want))
		return res
	}
	if err := checkEntries(ents, want, len(want)); err != nil {
		res.err = fmt.Errorf("reopen after append: %w", err)
	}
	return res
}

// tear rebuilds the segment from the durable image and the page cache image.
// Sectors that did not change after the last acknowledged Save are taken from
// either image (they are identical); for sectors that did change, the model
// decides whether the new contents reached the platter.
func tear(rng *rand.Rand, mode string, durable, volatile []byte) []byte {
	out := append([]byte(nil), durable...)
	if len(volatile) > len(out) {
		out = append(out, make([]byte, len(volatile)-len(out))...)
	}
	var dirty []int
	for off := 0; off < len(volatile); off += sector {
		end := off + sector
		if end > len(volatile) {
			end = len(volatile)
		}
		if !bytes.Equal(out[off:end], volatile[off:end]) {
			dirty = append(dirty, off)
		}
	}
	if len(dirty) == 0 {
		return volatile
	}
	persist := make([]bool, len(dirty))
	switch mode {
	case "prefix":
		k := rng.Intn(len(dirty))
		for i := 0; i < k; i++ {
			persist[i] = true
		}
	case "scatter":
		for i := range persist {
			persist[i] = rng.Intn(2) == 0
		}
		persist[rng.Intn(len(persist))] = false
	case "hole":
		for i := range persist {
			persist[i] = i != 0
		}
	default:
		panic("unknown mode " + mode)
	}
	for i, off := range dirty {
		if persist[i] {
			end := off + sector
			if end > len(volatile) {
				end = len(volatile)
			}
			copy(out[off:end], volatile[off:end])
		}
	}
	return out
}

// recoverWAL opens the WAL for appending the way a restarting member does.
func recoverWAL(lg *zap.Logger, dir string) (*wal.WAL, []*raftpb.Entry, error) {
	repaired := false
	for {
		w, err := wal.Open(lg, dir, &walpb.Snapshot{})
		if err != nil {
			return nil, nil, err
		}
		_, _, ents, err := w.ReadAll()
		if err == nil {
			return w, ents, nil
		}
		w.Close()
		if repaired || !errors.Is(err, io.ErrUnexpectedEOF) {
			return nil, nil, err
		}
		if !wal.Repair(lg, dir) {
			return nil, nil, fmt.Errorf("repair failed: %w", err)
		}
		repaired = true
	}
}

func checkEntries(ents []*raftpb.Entry, want [][]byte, acked int) error {
	if len(ents) < acked {
		return fmt.Errorf("lost acknowledged entries: have %d, acknowledged %d", len(ents), acked)
	}
	if len(ents) > len(want) {
		return fmt.Errorf("%d entries, only %d were ever written", len(ents), len(want))
	}
	var bad []string
	for i, e := range ents {
		if e.Index != uint64(i+1) || !bytes.Equal(e.Data, want[i]) {
			bad = append(bad, fmt.Sprint(i+1))
			if len(bad) > 5 {
				break
			}
		}
	}
	if len(bad) > 0 {
		return fmt.Errorf("entries differ from what was written at index %s", strings.Join(bad, ","))
	}
	return nil
}
