// Copyright ©2024 The bíogo Authors. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

// bamscan reads BAM files the way our pipeline ingests uploads: it opens
// each file, decodes every record, renders it as SAM text and reports how
// many records were accepted, the error the reader returned and how much
// memory the scan allocated.
//
// Usage:
//
//	bamscan [-sam] file.bam...
//
// With no arguments it scans the samples in cmd/bamscan/testdata.
package main

import (
	"errors"
	"flag"
	"fmt"
	"io"
	"os"
	"path/filepath"
	"runtime"

	"github.com/biogo/hts/bam"
)

func main() {
	printSAM := flag.Bool("sam", false, "print decoded records as SAM")
	flag.Parse()
	files := flag.Args()
	if len(files) == 0 {
		files, _ = filepath.Glob(filepath.Join("cmd", "bamscan", "testdata", "*.bam"))
	}
	for _, path := range files {
		scanFile(path, *printSAM)
	}
}

func scanFile(path string, printSAM bool) {
	var before, after runtime.MemStats
	runtime.GC()
	runtime.ReadMemStats(&before)
	n, err, panicked := scan(path, printSAM)
	runtime.ReadMemStats(&after)

	status := "ok"
	switch {
	case panicked != nil:
		status = fmt.Sprintf("PANIC: %v", panicked)
	case err != nil:
		kind := "format error"
		if errors.Is(err, io.ErrUnexpectedEOF) {
			kind = "truncated"
		} else if errors.Is(err, io.EOF) {
			kind = "clean EOF"
		}
		status = fmt.Sprintf("error (%s): %v", kind, err)
	}
	fmt.Printf("%-40s records=%-7d allocated=%8.1f MiB  %s\n",
		filepath.Base(path), n, float64(after.TotalAlloc-before.TotalAlloc)/(1<<20), status)
}

func scan(path string, printSAM bool) (n int, err error, panicked interface{}) {
	defer func() { panicked = recover() }()
	f, err := os.Open(path)
	if err != nil {
		return 0, err, nil
	}
	defer f.Close()
	br, err := bam.NewReader(f, 1)
	if err != nil {
		return 0, err, nil
	}
	defer br.Close()
	for {
		rec, err := br.Read()
		if err == io.EOF {
			return n, nil, nil
		}
		if err != nil {
			return n, err, nil
		}
		n++
		line, err := rec.MarshalText()
		if err != nil {
			return n, fmt.Errorf("record %d: %w", n, err), nil
		}
		if printSAM {
			fmt.Printf("%s\n", line)
		}
		_ = rec.End()
	}
}
