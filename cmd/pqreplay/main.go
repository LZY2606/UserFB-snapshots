// Command pqreplay opens parquet files and reads every page of every column
// chunk, reporting for each file whether it was read or rejected, how many
// values were decoded and how many bytes the Go heap allocated while doing so.
//
//	go run ./cmd/pqreplay samples/*.parquet
package main

import (
	"bytes"
	"errors"
	"fmt"
	"io"
	"os"
	"path/filepath"
	"runtime"

	"github.com/parquet-go/parquet-go"
)

func readFile(data []byte) (values int64, err error) {
	defer func() {
		if r := recover(); r != nil {
			err = fmt.Errorf("panic: %v", r)
			values = -1
		}
	}()
	f, err := parquet.OpenFile(bytes.NewReader(data), int64(len(data)))
	if err != nil {
		return 0, err
	}
	buf := make([]parquet.Value, 1024)
	for _, rg := range f.RowGroups() {
		for _, cc := range rg.ColumnChunks() {
			pages := cc.Pages()
			for {
				p, err := pages.ReadPage()
				if err == io.EOF {
					break
				}
				if err != nil {
					pages.Close()
					return values, err
				}
				r := p.Values()
				for {
					n, err := r.ReadValues(buf)
					values += int64(n)
					if err == io.EOF {
						break
					}
					if err != nil {
						parquet.Release(p)
						pages.Close()
						return values, err
					}
				}
				parquet.Release(p)
			}
			if err := pages.Close(); err != nil {
				return values, err
			}
		}
	}
	return values, nil
}

func main() {
	if len(os.Args) < 2 {
		fmt.Fprintln(os.Stderr, "usage: pqreplay FILE...")
		os.Exit(2)
	}
	fmt.Printf("%-34s %9s  %-8s %9s %12s  %s\n", "file", "bytes", "result", "values", "heap_alloc", "error")
	for _, path := range os.Args[1:] {
		data, err := os.ReadFile(path)
		if err != nil {
			fmt.Fprintln(os.Stderr, err)
			os.Exit(1)
		}
		runtime.GC()
		var before, after runtime.MemStats
		runtime.ReadMemStats(&before)
		values, err := readFile(data)
		runtime.ReadMemStats(&after)
		alloc := after.TotalAlloc - before.TotalAlloc

		result := "ok"
		switch {
		case values < 0:
			result = "PANIC"
		case err != nil && (errors.Is(err, parquet.ErrCorrupted) || errors.Is(err, io.ErrUnexpectedEOF)):
			result = "corrupt"
		case err != nil:
			result = "error"
		}
		msg := ""
		if err != nil {
			msg = err.Error()
			if len(msg) > 110 {
				msg = msg[:110] + "..."
			}
		}
		fmt.Printf("%-34s %9d  %-8s %9d %9.2f MiB  %s\n", filepath.Base(path), len(data), result, max(values, 0), float64(alloc)/(1<<20), msg)
	}
}
