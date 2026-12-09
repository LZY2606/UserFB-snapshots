// Command cpiols lists the entries of cpio archives and the SHA-256 of their
// contents.
//
//	cpiols [-skip] [-stats] archive.cpio...
//
// With -skip the file data is not read; entries are only enumerated.
// With -stats a summary line with the number of entries and the bytes
// allocated by the process while reading is printed to stderr.
package main

import (
	"crypto/sha256"
	"flag"
	"fmt"
	"io"
	"os"
	"runtime"

	"github.com/cavaliergopher/cpio"
)

func main() {
	skip := flag.Bool("skip", false, "enumerate entries without reading their data")
	stats := flag.Bool("stats", false, "print entry count and allocated bytes to stderr")
	flag.Parse()
	status := 0
	for _, name := range flag.Args() {
		if err := list(name, *skip, *stats); err != nil {
			fmt.Fprintf(os.Stderr, "cpiols: %s: %v\n", name, err)
			status = 1
		}
	}
	os.Exit(status)
}

func list(name string, skip, stats bool) error {
	f, err := os.Open(name)
	if err != nil {
		return err
	}
	defer f.Close()
	var before, after runtime.MemStats
	runtime.ReadMemStats(&before)
	n := 0
	defer func() {
		if stats {
			runtime.ReadMemStats(&after)
			fmt.Fprintf(os.Stderr, "%s: entries=%d alloc_bytes=%d\n", name, n, after.TotalAlloc-before.TotalAlloc)
		}
	}()
	r := cpio.NewReader(f)
	h := sha256.New()
	for {
		hdr, err := r.Next()
		if err == io.EOF {
			return nil
		}
		if err != nil {
			return err
		}
		n++
		if hdr.Linkname != "" {
			fmt.Printf("%v %d %s -> %s\n", hdr.Mode, hdr.Size, hdr.Name, hdr.Linkname)
			continue
		}
		if skip || !hdr.Mode.IsRegular() {
			fmt.Printf("%v %d %s\n", hdr.Mode, hdr.Size, hdr.Name)
			continue
		}
		h.Reset()
		if _, err := io.Copy(h, r); err != nil {
			return fmt.Errorf("%s: %w", hdr.Name, err)
		}
		fmt.Printf("%v %d %s %x\n", hdr.Mode, hdr.Size, hdr.Name, h.Sum(nil))
	}
}
