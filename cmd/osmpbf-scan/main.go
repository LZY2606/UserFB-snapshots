// Command osmpbf-scan decodes one or more .pbf files and prints a short
// summary per file: object counts, how decoding ended, heap allocated while
// decoding and goroutines still alive afterwards.
//
//	go run ./cmd/osmpbf-scan testdata/*.pbf
package main

import (
	"flag"
	"fmt"
	"io"
	"os"
	"runtime"
	"time"

	"github.com/qedus/osmpbf"
)

func scan(path string, workers int) {
	f, err := os.Open(path)
	if err != nil {
		fmt.Printf("%-28s open: %v\n", path, err)
		return
	}
	defer f.Close()

	runtime.GC()
	g0 := runtime.NumGoroutine()
	var m0, m1 runtime.MemStats
	runtime.ReadMemStats(&m0)

	d := osmpbf.NewDecoder(f)
	var nc, wc, rc int
	err = d.Start(workers)
	for err == nil {
		var v interface{}
		v, err = d.Decode()
		switch v.(type) {
		case *osmpbf.Node:
			nc++
		case *osmpbf.Way:
			wc++
		case *osmpbf.Relation:
			rc++
		}
	}
	time.Sleep(100 * time.Millisecond)
	runtime.ReadMemStats(&m1)

	end := "ok (EOF)"
	if err != io.EOF {
		end = "error: " + err.Error()
	}
	fmt.Printf("%-28s nodes=%d ways=%d relations=%d alloc=%.1fMiB goroutines=%+d  %s\n",
		path, nc, wc, rc, float64(m1.TotalAlloc-m0.TotalAlloc)/(1<<20), runtime.NumGoroutine()-g0, end)
}

func main() {
	workers := flag.Int("j", 4, "decoder goroutines")
	flag.Parse()
	for _, p := range flag.Args() {
		scan(p, *workers)
	}
}
