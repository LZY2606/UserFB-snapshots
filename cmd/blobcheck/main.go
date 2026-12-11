// Command blobcheck decodes serialized bitmaps the way an ingest service does:
// it reads each file as a stream, validates the result and prints what it saw.
//
//	go run ./cmd/blobcheck                 # samples under testdata/ingest
//	go run ./cmd/blobcheck a.bin b.bin
package main

import (
	"fmt"
	"os"
	"path/filepath"
	"runtime"
	"syscall"
	"time"

	"github.com/RoaringBitmap/roaring/v2"
)

func cpuTime() time.Duration {
	var ru syscall.Rusage
	syscall.Getrusage(syscall.RUSAGE_SELF, &ru)
	return time.Duration(ru.Utime.Nano() + ru.Stime.Nano())
}

func allocated() uint64 {
	var m runtime.MemStats
	runtime.ReadMemStats(&m)
	return m.TotalAlloc
}

func check(path string) {
	f, err := os.Open(path)
	if err != nil {
		fmt.Printf("%-24s open: %v\n", filepath.Base(path), err)
		return
	}
	defer f.Close()
	st, _ := f.Stat()

	rb := roaring.New()
	a0, c0 := allocated(), cpuTime()
	n, err := rb.ReadFrom(f)
	if err == nil {
		err = rb.Validate()
	}
	alloc, cpu := allocated()-a0, cpuTime()-c0

	status := "ok"
	if err != nil {
		status = "rejected: " + err.Error()
	} else if !rb.IsEmpty() && (!rb.Contains(rb.Maximum()) || uint64(len(rb.ToArray())) != rb.GetCardinality()) {
		status = fmt.Sprintf("INCONSISTENT: max=%d contains(max)=%v", rb.Maximum(), rb.Contains(rb.Maximum()))
	} else {
		status = fmt.Sprintf("ok card=%d", rb.GetCardinality())
	}
	fmt.Printf("%-24s size=%-7d read=%-7d alloc=%-8d cpu=%-10v %s\n",
		filepath.Base(path), st.Size(), n, alloc, cpu.Round(time.Microsecond), status)
}

func main() {
	files := os.Args[1:]
	if len(files) == 0 {
		files, _ = filepath.Glob("testdata/ingest/*.bin")
	}
	for _, p := range files {
		check(p)
	}
}
