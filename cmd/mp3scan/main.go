// Command mp3scan decodes MP3 files with this package and prints a short
// per-file report: how much PCM came out, whether the decoder stopped early,
// and how many heap allocations the decode needed.
package main

import (
	"bytes"
	"fmt"
	"io"
	"io/ioutil"
	"os"
	"path/filepath"
	"runtime"
	"time"

	"github.com/hajimehoshi/go-mp3"
)

type report struct {
	length  int64
	pcm     int64
	mallocs uint64
	elapsed time.Duration
	status  string
}

func scan(data []byte) (r report) {
	r.length = -1
	var before, after runtime.MemStats
	runtime.GC()
	runtime.ReadMemStats(&before)
	start := time.Now()
	defer func() {
		r.elapsed = time.Since(start)
		runtime.ReadMemStats(&after)
		r.mallocs = after.Mallocs - before.Mallocs
		if p := recover(); p != nil {
			r.status = fmt.Sprintf("PANIC: %v", p)
		}
	}()

	d, err := mp3.NewDecoder(bytes.NewReader(data))
	if err != nil {
		r.status = "open error: " + err.Error()
		return
	}
	r.length = d.Length()
	buf := make([]byte, 8192)
	for {
		n, err := d.Read(buf)
		r.pcm += int64(n)
		if err == io.EOF {
			break
		}
		if err != nil {
			r.status = "read error: " + err.Error()
			return
		}
	}
	r.status = "ok"
	return
}

func main() {
	args := os.Args[1:]
	if len(args) == 0 {
		args, _ = filepath.Glob("testdata/*.mp3")
	}
	fmt.Printf("%-28s %9s %10s %10s %9s %10s  %s\n", "file", "in", "Length()", "pcm", "mallocs", "alloc/B", "status")
	for _, name := range args {
		data, err := ioutil.ReadFile(name)
		if err != nil {
			fmt.Fprintln(os.Stderr, err)
			os.Exit(1)
		}
		r := scan(data)
		per := 0.0
		if r.pcm > 0 {
			per = float64(r.mallocs) / float64(r.pcm)
		}
		fmt.Printf("%-28s %9d %10d %10d %9d %10.5f  %s (%v)\n", filepath.Base(name), len(data), r.length, r.pcm, r.mallocs, per, r.status, r.elapsed.Round(time.Millisecond))
	}
}
