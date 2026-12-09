// Command bzaudit decodes every .bz2 file in a directory with this package and
// compares the outcome with the EXPECTED file next to them (if present).
//
//	go run ./cmd/bzaudit testdata/uploads
package main

import (
	"bufio"
	"fmt"
	"io"
	"os"
	"path/filepath"
	"runtime"
	"sort"
	"strconv"
	"strings"

	"github.com/dsnet/compress/bzip2"
)

type expect struct {
	verdict string
	bytes   int64
}

func loadExpected(dir string) map[string]expect {
	m := map[string]expect{}
	f, err := os.Open(filepath.Join(dir, "EXPECTED"))
	if err != nil {
		return m
	}
	defer f.Close()
	sc := bufio.NewScanner(f)
	for sc.Scan() {
		line := sc.Text()
		if strings.HasPrefix(line, "#") || strings.TrimSpace(line) == "" {
			continue
		}
		fs := strings.Fields(line)
		if len(fs) < 3 {
			continue
		}
		n, _ := strconv.ParseInt(fs[2], 10, 64)
		m[fs[0]] = expect{fs[1], n}
	}
	return m
}

func main() {
	if len(os.Args) != 2 {
		fmt.Fprintln(os.Stderr, "usage: bzaudit <dir>")
		os.Exit(2)
	}
	dir := os.Args[1]
	exp := loadExpected(dir)
	files, _ := filepath.Glob(filepath.Join(dir, "*.bz2"))
	sort.Strings(files)
	buf := make([]byte, 32<<10)
	var okAlloc uint64
	mismatches := 0
	for _, p := range files {
		data, err := os.ReadFile(p)
		if err != nil {
			fmt.Println(p, err)
			continue
		}
		var ms0, ms1 runtime.MemStats
		runtime.GC()
		runtime.ReadMemStats(&ms0)
		zr, _ := bzip2.NewReader(bytesReader(data), nil)
		n, err := io.CopyBuffer(io.Discard, zr, buf)
		runtime.ReadMemStats(&ms1)
		alloc := ms1.TotalAlloc - ms0.TotalAlloc

		verdict := "ok"
		msg := ""
		if err != nil {
			verdict, msg = "error", err.Error()
		}
		name := filepath.Base(p)
		mark := ""
		if e, ok := exp[name]; ok && (e.verdict != verdict || e.bytes != n) {
			mark = fmt.Sprintf("  <-- MISMATCH: expected %s, %d bytes", e.verdict, e.bytes)
			mismatches++
		}
		if verdict == "ok" {
			okAlloc += alloc
		}
		fmt.Printf("%-24s %-5s out=%-9d alloc=%-9d %s%s\n", name, verdict, n, alloc, msg, mark)
	}
	fmt.Printf("files=%d mismatches=%d alloc(ok files)=%d bytes\n", len(files), mismatches, okAlloc)
}

func bytesReader(b []byte) io.Reader { return &sliceReader{b: b} }

type sliceReader struct{ b []byte }

func (r *sliceReader) Read(p []byte) (int, error) {
	if len(r.b) == 0 {
		return 0, io.EOF
	}
	n := copy(p, r.b)
	r.b = r.b[n:]
	return n, nil
}
