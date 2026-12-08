// Command xzreplay decodes every .xz file in the given directories with
// the package reader and prints, per file, the outcome, the number of
// decoded bytes and the heap bytes allocated while decoding.
//
//	go run ./cmd/xzreplay [-dictcap N] testdata/replay
package main

import (
	"flag"
	"fmt"
	"io"
	"os"
	"path/filepath"
	"runtime"
	"sort"

	"github.com/ulikunitz/xz"
)

func main() {
	dictCap := flag.Int("dictcap", 0, "ReaderConfig.DictCap (0 = default)")
	flag.Parse()
	if flag.NArg() == 0 {
		fmt.Fprintln(os.Stderr, "usage: xzreplay [-dictcap N] dir|file ...")
		os.Exit(2)
	}
	var files []string
	for _, a := range flag.Args() {
		m, _ := filepath.Glob(filepath.Join(a, "*.xz"))
		if len(m) == 0 {
			m = []string{a}
		}
		files = append(files, m...)
	}
	sort.Strings(files)
	var total uint64
	for _, f := range files {
		data, err := os.ReadFile(f)
		if err != nil {
			fmt.Fprintln(os.Stderr, err)
			os.Exit(1)
		}
		runtime.GC()
		var m0, m1 runtime.MemStats
		runtime.ReadMemStats(&m0)
		var n int64
		r, err := xz.ReaderConfig{DictCap: *dictCap}.NewReader(
			io.LimitReader(&chunked{data}, int64(len(data))))
		if err == nil {
			n, err = io.Copy(io.Discard, r)
		}
		runtime.ReadMemStats(&m1)
		alloc := m1.TotalAlloc - m0.TotalAlloc
		total += alloc
		status := "ok"
		if err != nil {
			status = "error: " + err.Error()
		}
		fmt.Printf("%-24s %10d bytes  %10.1f MiB allocated  %s\n",
			filepath.Base(f), n, float64(alloc)/(1<<20), status)
	}
	fmt.Printf("total allocated: %.1f MiB\n", float64(total)/(1<<20))
}

// chunked hands out the input in 4 KiB pieces like a network stream.
type chunked struct{ d []byte }

func (c *chunked) Read(p []byte) (int, error) {
	if len(c.d) == 0 {
		return 0, io.EOF
	}
	if len(p) > 4096 {
		p = p[:4096]
	}
	k := copy(p, c.d)
	c.d = c.d[k:]
	return k, nil
}
