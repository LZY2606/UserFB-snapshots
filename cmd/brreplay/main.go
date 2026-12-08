// brreplay decodes .br files and reports, for each one, the outcome, the
// number of decoded bytes and how much memory the decode allocated.
//
//	go run ./cmd/brreplay testdata/replay
//
// Files ending in .lw.br are decoded with ReaderOptions.LargeWindow.
// With no arguments it also round-trips testdata/Isaac.Newton-Opticks.txt.
package main

import (
	"bytes"
	"fmt"
	"io"
	"os"
	"path/filepath"
	"runtime"
	"sort"
	"strings"

	"github.com/andybalholm/brotli"
)

func decode(data []byte, lw bool) (n int64, err error, panicked any) {
	defer func() { panicked = recover() }()
	r := brotli.NewReaderOptions(bytes.NewReader(data), brotli.ReaderOptions{LargeWindow: lw})
	n, err = io.Copy(io.Discard, r)
	return
}

func report(name string, data []byte) {
	runtime.GC()
	var m0, m1 runtime.MemStats
	runtime.ReadMemStats(&m0)
	n, err, p := decode(data, strings.HasSuffix(name, ".lw.br"))
	runtime.ReadMemStats(&m1)
	status := "ok"
	if p != nil {
		status = fmt.Sprintf("PANIC %v", p)
	} else if err != nil {
		status = "error: " + err.Error()
	}
	fmt.Printf("%-28s in=%-7d out=%-9d alloc=%6.2f MiB  %s\n", name, len(data), n, float64(m1.TotalAlloc-m0.TotalAlloc)/(1<<20), status)
}

func main() {
	args := os.Args[1:]
	if len(args) == 0 {
		args = []string{"testdata/replay"}
		text, err := os.ReadFile("testdata/Isaac.Newton-Opticks.txt")
		if err == nil {
			var b bytes.Buffer
			w := brotli.NewWriterOptions(&b, brotli.WriterOptions{Quality: 9, LGWin: 22})
			w.Write(text)
			w.Close()
			report("Opticks.txt (q9, lgwin 22)", b.Bytes())
		}
	}
	var files []string
	for _, a := range args {
		if st, err := os.Stat(a); err == nil && st.IsDir() {
			m, _ := filepath.Glob(filepath.Join(a, "*.br"))
			files = append(files, m...)
		} else {
			files = append(files, a)
		}
	}
	sort.Strings(files)
	for _, f := range files {
		data, err := os.ReadFile(f)
		if err != nil {
			fmt.Println(f, err)
			continue
		}
		report(filepath.Base(f), data)
	}
}
