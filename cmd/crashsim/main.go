// crashsim ingests a few hours of samples into an on-disk storage, kills the
// writer process without Close (like kill -9 or a power cut), reopens the data
// directory and reports which acknowledged samples came back.
//
//	go run ./cmd/crashsim               # default scenario
//	go run ./cmd/crashsim -hours 6 -series 300
package main

import (
	"errors"
	"flag"
	"fmt"
	"os"
	"os/exec"
	"path/filepath"
	"strconv"
	"syscall"
	"time"

	"github.com/nakabonne/tstorage"
)

const base = int64(1_600_000_000)

var (
	dataDir   = flag.String("dir", "", "data directory (default: a fresh temp dir)")
	nSeries   = flag.Int("series", 500, "number of series")
	hours     = flag.Int("hours", 13, "hours of samples to ingest before the first crash")
	interval  = flag.Int64("interval", 30, "seconds between samples")
	childMode = flag.String("child", "", "internal")
	from      = flag.Int64("from", 0, "internal")
	to        = flag.Int64("to", 0, "internal")
)

func open(dir string) (tstorage.Storage, time.Duration, error) {
	start := time.Now()
	st, err := tstorage.NewStorage(
		tstorage.WithDataPath(dir),
		tstorage.WithTimestampPrecision(tstorage.Seconds),
		tstorage.WithPartitionDuration(time.Hour),
		tstorage.WithWALBufferedSize(0), // every InsertRows is on disk when it returns
	)
	return st, time.Since(start), err
}

func labels(s int) []tstorage.Label {
	return []tstorage.Label{{Name: "instance", Value: "node-" + strconv.Itoa(s)}}
}

// child: ingest samples [from, to) and die without closing.
func child(dir string) {
	st, _, err := open(dir)
	if err != nil {
		fmt.Fprintln(os.Stderr, "open:", err)
		os.Exit(2)
	}
	for ts := *from; ts < *to; ts += *interval {
		rows := make([]tstorage.Row, *nSeries)
		for s := range rows {
			rows[s] = tstorage.Row{Metric: "http_requests", Labels: labels(s),
				DataPoint: tstorage.DataPoint{Timestamp: ts, Value: float64(ts - base + int64(s))}}
		}
		if err := st.InsertRows(rows); err != nil {
			fmt.Fprintln(os.Stderr, "insert:", err)
			os.Exit(2)
		}
		if (ts-base)%3600 == 3600-*interval {
			time.Sleep(50 * time.Millisecond) // give the background partition flush time to finish
		}
	}
	time.Sleep(200 * time.Millisecond)
	if *childMode == "torn" {
		// The machine went down while the next record was being written:
		// the newest WAL segment ends with a partially written block.
		tearNewestSegment(filepath.Join(dir, "wal"))
	}
	syscall.Kill(os.Getpid(), syscall.SIGKILL)
}

func tearNewestSegment(walDir string) {
	es, _ := os.ReadDir(walDir)
	newest, best := "", -1
	for _, e := range es {
		if n, err := strconv.Atoi(e.Name()); err == nil && n > best {
			newest, best = e.Name(), n
		}
	}
	if newest == "" {
		return
	}
	f, err := os.OpenFile(filepath.Join(walDir, newest), os.O_APPEND|os.O_WRONLY, 0)
	if err == nil {
		f.Write([]byte{0x00, 0x40, 0x01, 0x00, 0x9c, 0x1f}) // chunk header claiming more bytes than follow
		f.Close()
	}
}

func runChild(dir, mode string, from, to int64) {
	self, _ := os.Executable()
	cmd := exec.Command(self, "-child", mode, "-dir", dir, "-series", strconv.Itoa(*nSeries),
		"-interval", strconv.FormatInt(*interval, 10),
		"-from", strconv.FormatInt(from, 10), "-to", strconv.FormatInt(to, 10))
	cmd.Stderr = os.Stderr
	err := cmd.Run()
	var ee *exec.ExitError
	if err != nil && !(errors.As(err, &ee) && !ee.Exited()) {
		fmt.Println("writer failed:", err)
		os.Exit(2)
	}
}

// check reopens dir and compares with samples [base, upto).
func check(dir string, upto int64) (missing, dup int, took time.Duration) {
	st, took, err := open(dir)
	if err != nil {
		fmt.Println("reopen failed:", err)
		os.Exit(1)
	}
	for s := 0; s < *nSeries; s++ {
		pts, err := st.Select("http_requests", labels(s), base, upto+3600)
		if err != nil && !errors.Is(err, tstorage.ErrNoDataPoints) {
			fmt.Println("select failed:", err)
			os.Exit(1)
		}
		seen := map[int64]int{}
		for _, p := range pts {
			seen[p.Timestamp]++
		}
		for ts := base; ts < upto; ts += *interval {
			switch c := seen[ts]; {
			case c == 0:
				missing++
			case c > 1:
				dup += c - 1
			}
		}
	}
	// leave without Close: the next round starts from whatever is on disk now
	return
}

func main() {
	flag.Parse()
	if *childMode != "" {
		child(*dataDir)
		return
	}
	dir := *dataDir
	if dir == "" {
		d, err := os.MkdirTemp("", "crashsim-")
		if err != nil {
			panic(err)
		}
		defer os.RemoveAll(d)
		dir = d
	}
	end1 := base + int64(*hours)*3600
	perHour := int(3600 / *interval) * *nSeries
	problems := 0
	report := func(name string, upto int64) {
		missing, dup, took := check(dir, upto)
		total := int(upto-base) / int(*interval) * *nSeries
		fmt.Printf("%-40s acknowledged=%d missing=%d duplicated=%d reopen=%s\n", name, total, missing, dup, took.Round(time.Millisecond))
		if missing > 0 || dup > 0 {
			problems++
		}
	}
	fmt.Printf("series=%d interval=%ds (%d samples/hour), partitions of 1h, WAL flushed on every insert\n", *nSeries, *interval, perHour)

	runChild(dir, "torn", base, end1)
	report(fmt.Sprintf("round 1: %dh ingested, killed", *hours), end1)

	end2 := end1 + 1800
	runChild(dir, "plain", end1, end2)
	report("round 2: +30min after restart, killed", end2)

	runChild(dir, "plain", end2, end2+*interval)
	report("round 3: killed again after restart", end2+*interval)

	if problems > 0 {
		fmt.Printf("FAIL: %d of 3 rounds lost or duplicated acknowledged samples\n", problems)
		os.Exit(1)
	}
	fmt.Println("OK")
}
