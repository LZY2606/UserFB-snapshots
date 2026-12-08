// Command zstdmem stream-decodes .zst files the way the upload service does
// and reports, per file, how much heap the decoder allocated.
//
//	go run ./cmd/zstdmem [-dict dir] file.zst...
package main

import (
	"bytes"
	"flag"
	"fmt"
	"io"
	"os"
	"path/filepath"
	"runtime"
	"strconv"
	"strings"

	"github.com/klauspost/compress/zstd"
)

func main() {
	dictDir := flag.String("dict", "", "directory with <id>.dict raw dictionaries")
	flag.Parse()
	var opts []zstd.DOption
	if *dictDir != "" {
		ds, _ := filepath.Glob(filepath.Join(*dictDir, "*.dict"))
		for _, p := range ds {
			id, err := strconv.Atoi(strings.TrimSuffix(filepath.Base(p), ".dict"))
			if err != nil {
				continue
			}
			b, err := os.ReadFile(p)
			if err != nil {
				fmt.Fprintln(os.Stderr, err)
				os.Exit(1)
			}
			opts = append(opts, zstd.WithDecoderDictRaw(uint32(id), b))
		}
	}
	fmt.Printf("%-28s %10s %12s %12s %12s  %s\n", "file", "in", "out", "heap c=1", "heap c=4", "error")
	for _, name := range flag.Args() {
		data, err := os.ReadFile(name)
		if err != nil {
			fmt.Fprintln(os.Stderr, err)
			os.Exit(1)
		}
		var heaps [2]float64
		var n int64
		var derr error
		for i, c := range []int{1, 4} {
			o := append(append([]zstd.DOption{}, opts...), zstd.WithDecoderConcurrency(c))
			runtime.GC()
			var a, z runtime.MemStats
			runtime.ReadMemStats(&a)
			d, err := zstd.NewReader(bytes.NewReader(data), o...)
			if err != nil {
				fmt.Fprintln(os.Stderr, err)
				os.Exit(1)
			}
			n, derr = io.Copy(io.Discard, d)
			d.Close()
			runtime.ReadMemStats(&z)
			heaps[i] = float64(z.TotalAlloc-a.TotalAlloc) / (1 << 20)
		}
		es := ""
		if derr != nil {
			es = derr.Error()
		}
		fmt.Printf("%-28s %10d %12d %9.1f MiB %9.1f MiB  %s\n", filepath.Base(name), len(data), n, heaps[0], heaps[1], es)
	}
}
