// Command powercut replays power cuts against the leveldb package.
//
// Each trial opens a database on an in-memory disk (see Disk for the medium
// model), runs several concurrent writers with snapshot readers while
// background compactions run, cuts power, restarts on whatever the medium
// kept, and checks:
//
//   - the database opens;
//   - every batch whose Write returned nil with Sync (or that was large enough
//     to be committed through a transaction) is still there;
//   - each writer's keys equal the state after some prefix of its batches,
//     and a batch acknowledged before another batch was issued is present
//     whenever that later batch is (no holes, nothing deleted comes back);
//   - snapshot reads taken during the run never see half a batch;
//   - after a few more writes and a clean close the data reopens intact.
//
// Usage:
//
//	go run ./cmd/powercut                       # 40 trials, random cut points
//	go run ./cmd/powercut -trials 200 -seed 7 -v
//	go run ./cmd/powercut -cut overwrite:journal:30:1
//	go run ./cmd/powercut -schedule trials.json -json out.json
//	go run ./cmd/powercut -volume               # device write volume, no cut
package main

import (
	"bytes"
	"context"
	"encoding/json"
	"flag"
	"fmt"
	"math/rand"
	"os"
	"os/exec"
	"runtime"
	"strings"
	"sync"
	"sync/atomic"
	"time"

	"github.com/syndtr/goleveldb/leveldb"
	"github.com/syndtr/goleveldb/leveldb/opt"
)

type Summary struct {
	Trials      int       `json:"trials"`
	BadTrials   int       `json:"bad_trials"`
	CutsFired   int       `json:"cuts_fired"`
	Acked       int       `json:"acked"`
	AckedSync   int       `json:"acked_sync"`
	OpenFailed  int       `json:"open_failed"`
	LostAcked   int       `json:"lost_acked"`
	Holes       int       `json:"holes"`
	SnapErrors  int       `json:"snapshot_anomalies"`
	CleanErrors int       `json:"clean_restart"`
	Seconds     float64   `json:"seconds"`
	Bad         []*Report `json:"bad,omitempty"`
}

func main() {
	var (
		trials   = flag.Int("trials", 40, "number of trials")
		seed     = flag.Int64("seed", 1, "base seed")
		cut      = flag.String("cut", "random", "cut plan for every trial (see CutPlan) or \"random\"")
		writers  = flag.Int("writers", 4, "concurrent writers")
		batches  = flag.Int("batches", 300, "batches per writer")
		readers  = flag.Int("readers", 2, "snapshot readers")
		syncPct  = flag.Int("sync", 25, "percent of batches written with Sync")
		bigPm    = flag.Int("big", 15, "per-mille of writer 0 batches larger than the write buffer")
		bufKB    = flag.Int("buffer", 32, "write buffer in KiB")
		schedule = flag.String("schedule", "", "JSON file with a list of trials (overrides the flags above)")
		jsonOut  = flag.String("json", "", "write the summary as JSON to this file")
		verbose  = flag.Bool("v", false, "print every bad trial")
		volume   = flag.Bool("volume", false, "measure device write volume of a fixed single-writer workload")
		volN     = flag.Int("volume-batches", 10000, "batches written by -volume")
		volEvery = flag.Int("volume-sync-every", 4, "every n-th batch of -volume is written with Sync")
		jobs     = flag.Int("j", runtime.NumCPU()/2+1, "trials run in parallel (each in its own process)")
		child    = flag.String("child", "", "internal: run one trial given as JSON and print its report")
	)
	flag.Parse()

	if *child != "" {
		var t Trial
		if err := json.Unmarshal([]byte(*child), &t); err != nil {
			fmt.Fprintln(os.Stderr, err)
			os.Exit(2)
		}
		raw, _ := json.Marshal(RunTrial(t))
		os.Stdout.Write(raw)
		os.Exit(0)
	}

	if *volume {
		runVolume(*volN, *volEvery, *jsonOut)
		return
	}

	var list []Trial
	if *schedule != "" {
		raw, err := os.ReadFile(*schedule)
		if err != nil {
			fmt.Fprintln(os.Stderr, err)
			os.Exit(2)
		}
		if err := json.Unmarshal(raw, &list); err != nil {
			fmt.Fprintln(os.Stderr, err)
			os.Exit(2)
		}
	} else {
		r := rand.New(rand.NewSource(*seed))
		for i := 0; i < *trials; i++ {
			t := Trial{Seed: *seed*100000 + int64(i), Cut: *cut, Writers: *writers, Batches: *batches,
				Readers: *readers, SyncPct: *syncPct, BigPct: *bigPm, BufKB: *bufKB}
			if t.Cut == "random" {
				t.Cut = fmt.Sprintf("op:%d", 50+r.Intn(1700))
			}
			list = append(list, t)
		}
	}

	start := time.Now()
	sum := &Summary{}
	reports := runAll(list, *jobs)
	for i, t := range list {
		rep := reports[i]
		sum.Trials++
		if rep.Cut {
			sum.CutsFired++
		}
		sum.Acked += rep.Acked
		sum.AckedSync += rep.AckedSync
		sum.OpenFailed += rep.OpenFailed
		sum.LostAcked += rep.LostAcked
		sum.Holes += rep.Holes
		sum.SnapErrors += rep.SnapErrors
		sum.CleanErrors += rep.CleanErrors
		if rep.Bad() {
			sum.BadTrials++
			if len(sum.Bad) < 50 {
				sum.Bad = append(sum.Bad, rep)
			}
			if *verbose {
				fmt.Printf("trial seed=%d cut=%s:\n", t.Seed, t.Cut)
				for _, n := range rep.Notes {
					fmt.Println("   ", n)
				}
			}
		}
	}
	sum.Seconds = time.Since(start).Seconds()
	fmt.Printf("trials=%d bad=%d cuts_fired=%d acked=%d acked_durable=%d\n",
		sum.Trials, sum.BadTrials, sum.CutsFired, sum.Acked, sum.AckedSync)
	fmt.Printf("open_failed=%d lost_acked=%d holes=%d snapshot_anomalies=%d clean_restart=%d (%.1fs)\n",
		sum.OpenFailed, sum.LostAcked, sum.Holes, sum.SnapErrors, sum.CleanErrors, sum.Seconds)
	if *jsonOut != "" {
		raw, _ := json.MarshalIndent(sum, "", "  ")
		if err := os.WriteFile(*jsonOut, raw, 0o644); err != nil {
			fmt.Fprintln(os.Stderr, err)
			os.Exit(2)
		}
	}
	if sum.BadTrials > 0 {
		os.Exit(1)
	}
}

// runAll runs every trial in a child process. A child that crashes or hangs
// counts as a restart that failed.
func runAll(list []Trial, jobs int) []*Report {
	self, err := os.Executable()
	if err != nil {
		fmt.Fprintln(os.Stderr, err)
		os.Exit(2)
	}
	if jobs < 1 {
		jobs = 1
	}
	out := make([]*Report, len(list))
	next := int64(-1)
	var wg sync.WaitGroup
	for k := 0; k < jobs; k++ {
		wg.Add(1)
		go func() {
			defer wg.Done()
			for {
				i := int(atomic.AddInt64(&next, 1))
				if i >= len(list) {
					return
				}
				out[i] = runChild(self, list[i])
			}
		}()
	}
	wg.Wait()
	return out
}

func runChild(self string, t Trial) *Report {
	arg, _ := json.Marshal(t)
	ctx, cancel := context.WithTimeout(context.Background(), 20*time.Second)
	defer cancel()
	cmd := exec.CommandContext(ctx, self, "-child", string(arg))
	var stdout, stderr bytes.Buffer
	cmd.Stdout, cmd.Stderr = &stdout, &stderr
	err := cmd.Run()
	rep := &Report{}
	if err == nil && json.Unmarshal(stdout.Bytes(), rep) == nil {
		return rep
	}
	rep = &Report{Trial: t, OpenFailed: 1}
	msg := strings.TrimSpace(stderr.String())
	if k := strings.Index(msg, "\n\ngoroutine "); k > 0 {
		msg = msg[:k]
	}
	if len(msg) > 400 {
		msg = msg[:400]
	}
	if ctx.Err() != nil {
		rep.note("trial did not finish in time")
	} else {
		rep.note("trial process died (%v): %s", err, msg)
	}
	return rep
}

type VolumeResult struct {
	Batches      int     `json:"batches"`
	UserBytes    int64   `json:"user_bytes"`
	WriteCalls   int64   `json:"write_calls"`
	BytesWritten int64   `json:"bytes_written"`
	Syncs        int64   `json:"syncs"`
	PageWrites   int64   `json:"page_writes"`
	DeviceBytes  int64   `json:"device_bytes"`
	Seconds      float64 `json:"seconds"`
}

// runVolume writes a fixed workload with one writer and default options
// (every n-th batch with Sync), closes the database and reports how much
// the device had to write.
func runVolume(n, every int, jsonOut string) {
	disk := NewDisk(nil)
	db, err := leveldb.Open(disk, nil)
	if err != nil {
		fmt.Fprintln(os.Stderr, err)
		os.Exit(2)
	}
	start := time.Now()
	wr := newWriter(0, n)
	var user int64
	for i := 1; i <= n; i++ {
		ops := batchOps(424242, 0, i, false)
		wr.apply(ops)
		b := buildBatch(0, i, ops, stateHash(wr.state))
		user += int64(len(b.Dump()))
		if err := db.Write(b, &opt.WriteOptions{Sync: every > 0 && i%every == 0}); err != nil {
			fmt.Fprintln(os.Stderr, err)
			os.Exit(2)
		}
	}
	if err := db.Close(); err != nil {
		fmt.Fprintln(os.Stderr, err)
		os.Exit(2)
	}
	disk.Settle()
	st := disk.Stats()
	res := VolumeResult{Batches: n, UserBytes: user, WriteCalls: st.WriteCalls, BytesWritten: st.BytesWritten,
		Syncs: st.Syncs, PageWrites: st.PageWrites, DeviceBytes: st.PageWrites * PageSize,
		Seconds: time.Since(start).Seconds()}
	fmt.Printf("batches=%d user_bytes=%d device_bytes=%d (%.2fx user) page_writes=%d syncs=%d bytes_written=%d (%.2fs)\n",
		res.Batches, res.UserBytes, res.DeviceBytes, float64(res.DeviceBytes)/float64(res.UserBytes),
		res.PageWrites, res.Syncs, res.BytesWritten, res.Seconds)
	if jsonOut != "" {
		raw, _ := json.MarshalIndent(res, "", "  ")
		if err := os.WriteFile(jsonOut, raw, 0o644); err != nil {
			fmt.Fprintln(os.Stderr, err)
			os.Exit(2)
		}
	}
}
