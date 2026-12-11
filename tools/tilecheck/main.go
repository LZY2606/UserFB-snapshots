// Command tilecheck decodes vector tile files with encoding/mvt and prints,
// for each file, whether it decoded, how many layers/features it produced
// and how much memory the decode allocated.
//
//	go run ./tools/tilecheck tools/tilecheck/samples/*.mvt
package main

import (
	"fmt"
	"os"
	"path/filepath"
	"runtime"

	"github.com/paulmach/orb/encoding/mvt"
)

func main() {
	if len(os.Args) < 2 {
		fmt.Fprintln(os.Stderr, "usage: tilecheck <tile.mvt>...")
		os.Exit(2)
	}
	for _, path := range os.Args[1:] {
		data, err := os.ReadFile(path)
		if err != nil {
			fmt.Fprintln(os.Stderr, err)
			os.Exit(1)
		}
		check(filepath.Base(path), data)
	}
}

func check(name string, data []byte) {
	var before, after runtime.MemStats
	runtime.GC()
	runtime.ReadMemStats(&before)

	var (
		layers mvt.Layers
		err    error
		pnc    any
	)
	func() {
		defer func() { pnc = recover() }()
		layers, err = mvt.Unmarshal(data)
	}()
	runtime.ReadMemStats(&after)
	alloc := float64(after.TotalAlloc-before.TotalAlloc) / (1 << 20)

	switch {
	case pnc != nil:
		fmt.Printf("%-32s %6d B  PANIC  %v\n", name, len(data), pnc)
	case err != nil:
		fmt.Printf("%-32s %6d B  error  %v  (alloc %.2f MiB)\n", name, len(data), err, alloc)
	default:
		nf := 0
		for _, l := range layers {
			nf += len(l.Features)
		}
		fmt.Printf("%-32s %6d B  ok     %d layers, %d features  (alloc %.2f MiB)\n", name, len(data), len(layers), nf, alloc)
		for _, l := range layers {
			for i, f := range l.Features {
				if i >= 2 {
					break
				}
				fmt.Printf("    %s[%d] extent=%d %T %v\n", l.Name, i, l.Extent, f.Geometry, short(f.Geometry))
			}
		}
	}
}

func short(v any) string {
	s := fmt.Sprint(v)
	if len(s) > 70 {
		s = s[:70] + "..."
	}
	return s
}
