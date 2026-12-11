// scan parses a batch of prefetch files the way a triage collector does and
// prints one line per file: outcome, number of files referenced, heap bytes
// allocated while parsing and elapsed time. A file that does not finish
// within the per-file deadline is reported and the scan stops.
package main

import (
	"flag"
	"fmt"
	"os"
	"runtime"
	"time"

	prefetch "www.velocidex.com/golang/go-prefetch"
)

type outcome struct {
	status string
	detail string
}

func parse(path string) (o outcome) {
	fd, err := os.Open(path)
	if err != nil {
		return outcome{"open-error", err.Error()}
	}
	defer fd.Close()

	defer func() {
		if r := recover(); r != nil {
			o = outcome{"PANIC", fmt.Sprint(r)}
		}
	}()
	info, err := prefetch.LoadPrefetch(fd)
	if err != nil {
		return outcome{"error", err.Error()}
	}
	return outcome{"ok", fmt.Sprintf("%s, %d files", info.Executable, len(info.FilesAccessed))}
}

func main() {
	deadline := flag.Duration("deadline", 5*time.Second, "per-file deadline")
	flag.Parse()

	for _, path := range flag.Args() {
		var m0, m1 runtime.MemStats
		runtime.ReadMemStats(&m0)
		start := time.Now()

		done := make(chan outcome, 1)
		go func() { done <- parse(path) }()

		select {
		case o := <-done:
			runtime.ReadMemStats(&m1)
			fmt.Printf("%-60s %-6s %-40s heap=%dKiB %v\n", path, o.status, o.detail,
				(m1.TotalAlloc-m0.TotalAlloc)/1024, time.Since(start).Round(time.Millisecond))
		case <-time.After(*deadline):
			fmt.Printf("%-60s still running after %v, giving up\n", path, *deadline)
			os.Exit(2)
		}
	}
}
