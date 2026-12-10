// Copyright 2026 The Go Authors. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

// Oldbenchstat is a thin command-line front end for the legacy
// golang.org/x/perf/benchstat package.
//
// Usage:
//
//	oldbenchstat [-alpha 0.05] [-delta-test utest] old.txt new.txt
package main

import (
	"flag"
	"fmt"
	"log"
	"os"

	"golang.org/x/perf/benchstat"
)

func main() {
	log.SetPrefix("oldbenchstat: ")
	log.SetFlags(0)
	alpha := flag.Float64("alpha", 0.05, "consider change significant if p < `α`")
	deltaTest := flag.String("delta-test", "utest", "significance `test` to apply to delta: utest, ttest, or none")
	flag.Parse()
	if flag.NArg() != 2 {
		fmt.Fprintf(os.Stderr, "usage: oldbenchstat [options] old.txt new.txt\n")
		os.Exit(2)
	}

	c := &benchstat.Collection{Alpha: *alpha}
	switch *deltaTest {
	case "utest":
		c.DeltaTest = benchstat.UTest
	case "ttest":
		c.DeltaTest = benchstat.TTest
	case "none":
		c.DeltaTest = benchstat.NoDeltaTest
	default:
		log.Fatalf("unknown -delta-test %q", *deltaTest)
	}
	for _, file := range flag.Args() {
		f, err := os.Open(file)
		if err != nil {
			log.Fatal(err)
		}
		if err := c.AddFile(file, f); err != nil {
			log.Fatal(err)
		}
		f.Close()
	}
	benchstat.FormatText(os.Stdout, c.Tables())
}
