// Command szstat decodes Snappy framing-format files with snappy.Reader and
// reports, for each file, the decoded size, the error (if any) and the average
// number of heap bytes allocated per stream.
//
// Usage:
//
//	go run ./cmd/szstat [-n 100] file.sz...
package main

import (
	"bytes"
	"flag"
	"fmt"
	"io"
	"os"
	"runtime"

	"github.com/golang/snappy"
)

var rounds = flag.Int("n", 100, "decode each file this many times (fresh Reader each time) to average allocations")

func decodeOnce(src []byte, out []byte) (int64, error) {
	r := snappy.NewReader(bytes.NewReader(src))
	var total int64
	for {
		n, err := r.Read(out)
		total += int64(n)
		if err == io.EOF {
			return total, nil
		}
		if err != nil {
			return total, err
		}
	}
}

func main() {
	flag.Parse()
	if flag.NArg() == 0 {
		fmt.Fprintln(os.Stderr, "usage: szstat [-n rounds] file.sz...")
		os.Exit(2)
	}
	out := make([]byte, 32<<10)
	fmt.Printf("%-24s %10s %10s %14s  %s\n", "file", "in", "out", "alloc/stream", "result")
	for _, name := range flag.Args() {
		src, err := os.ReadFile(name)
		if err != nil {
			fmt.Fprintln(os.Stderr, err)
			os.Exit(1)
		}
		var ms0, ms1 runtime.MemStats
		runtime.GC()
		runtime.ReadMemStats(&ms0)
		var n int64
		var derr error
		for i := 0; i < *rounds; i++ {
			n, derr = decodeOnce(src, out)
		}
		runtime.ReadMemStats(&ms1)
		per := float64(ms1.TotalAlloc-ms0.TotalAlloc) / float64(*rounds)
		res := "ok"
		if derr != nil {
			res = "error: " + derr.Error()
		}
		short := name
		if i := bytes.LastIndexByte([]byte(name), '/'); i >= 0 {
			short = name[i+1:]
		}
		fmt.Printf("%-24s %10d %10d %11.1f KiB  %s\n", short, len(src), n, per/1024, res)
	}
}
