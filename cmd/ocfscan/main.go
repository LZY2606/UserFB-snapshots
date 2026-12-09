// Command ocfscan decodes Object Container Files into the ingest Event record
// and prints, per file, how many records were read, how much was allocated and
// how decoding ended.
//
//	go run ./cmd/ocfscan testdata/ocfscan/*.avro
package main

import (
	"fmt"
	"os"
	"path/filepath"
	"runtime"

	"github.com/hamba/avro/v2/ocf"
)

// Event is the ingest record the container files carry. Fields present in the
// writer schema but not here (such as "extra") are skipped.
type Event struct {
	ID    int64             `avro:"id"`
	Name  string            `avro:"name"`
	Tags  []int64           `avro:"tags"`
	Attrs map[string]string `avro:"attrs"`
	Blob  []byte            `avro:"blob"`
}

func scan(path string) (n int, alloc uint64, outcome string) {
	f, err := os.Open(path)
	if err != nil {
		return 0, 0, "open: " + err.Error()
	}
	defer f.Close()

	runtime.GC()
	var before, after runtime.MemStats
	runtime.ReadMemStats(&before)
	defer func() {
		if p := recover(); p != nil {
			outcome = fmt.Sprintf("PANIC: %v", p)
		}
		runtime.ReadMemStats(&after)
		alloc = after.TotalAlloc - before.TotalAlloc
	}()

	dec, err := ocf.NewDecoder(f)
	if err != nil {
		return 0, 0, "error: " + err.Error()
	}
	for dec.HasNext() {
		var e Event
		if err := dec.Decode(&e); err != nil {
			return n, 0, "error: " + err.Error()
		}
		n++
	}
	if err := dec.Error(); err != nil {
		return n, 0, "error: " + err.Error()
	}
	return n, 0, "ok"
}

func main() {
	fmt.Printf("%-26s %10s %8s %12s  %s\n", "file", "bytes", "records", "alloc", "result")
	for _, p := range os.Args[1:] {
		st, err := os.Stat(p)
		if err != nil {
			fmt.Printf("%-26s %v\n", filepath.Base(p), err)
			continue
		}
		n, alloc, outcome := scan(p)
		fmt.Printf("%-26s %10d %8d %9.1f KiB  %s\n", filepath.Base(p), st.Size(), n, float64(alloc)/1024, outcome)
	}
}
