/*
rpmscan reads the headers of each given package and reports how the read went,
how much memory was allocated while reading and the package identity.

	usage: rpmscan [package ...]
*/
package main

import (
	"fmt"
	"os"
	"path/filepath"
	"runtime"
	"time"

	"github.com/cavaliergopher/rpm"
)

func scan(name string) (status, detail string) {
	defer func() {
		if r := recover(); r != nil {
			status, detail = "PANIC", fmt.Sprint(r)
		}
	}()
	p, err := rpm.Open(name)
	if err != nil {
		return "error", err.Error()
	}
	files := p.Files()
	reqs := p.Requires()
	return "ok", fmt.Sprintf("%s files=%d requires=%d", p, len(files), len(reqs))
}

func main() {
	var before, after runtime.MemStats
	for _, name := range os.Args[1:] {
		runtime.GC()
		runtime.ReadMemStats(&before)
		start := time.Now()
		status, detail := scan(name)
		elapsed := time.Since(start)
		runtime.ReadMemStats(&after)
		fmt.Printf("%-24s %-6s alloc=%9.2fMiB time=%8.1fms  %s\n",
			filepath.Base(name), status,
			float64(after.TotalAlloc-before.TotalAlloc)/(1<<20),
			float64(elapsed.Microseconds())/1000, detail)
	}
}
