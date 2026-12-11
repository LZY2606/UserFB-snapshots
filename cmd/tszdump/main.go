// Command tszdump decodes finished tsz blocks from files and prints a
// one-line summary per block: point count, time range, decoder error and
// the heap allocated while decoding.
package main

import (
	"bytes"
	"fmt"
	"os"
	"runtime"

	tsz "github.com/dgryski/go-tsz"
)

func main() {
	if len(os.Args) < 2 {
		fmt.Fprintln(os.Stderr, "usage: tszdump block-file...")
		os.Exit(2)
	}
	for _, name := range os.Args[1:] {
		buf, err := os.ReadFile(name)
		if err != nil {
			fmt.Fprintf(os.Stderr, "%s: %v\n", name, err)
			continue
		}
		orig := append([]byte(nil), buf...)

		var m0, m1 runtime.MemStats
		runtime.GC()
		runtime.ReadMemStats(&m0)

		var n int
		var first, last uint32
		var sum float64
		it, err := tsz.NewIterator(buf)
		if err == nil {
			for it.Next() {
				t, v := it.Values()
				if n == 0 {
					first = t
				}
				last = t
				sum += v
				n++
			}
			err = it.Err()
		}
		runtime.ReadMemStats(&m1)

		state := "input unchanged"
		if !bytes.Equal(orig, buf) {
			state = "INPUT MODIFIED"
		}
		fmt.Printf("%s: %d bytes, %d points, t=[%d..%d], sum=%.6g, err=%v, alloc=%d B, %s\n",
			name, len(buf), n, first, last, sum, err, m1.TotalAlloc-m0.TotalAlloc, state)
	}
}
