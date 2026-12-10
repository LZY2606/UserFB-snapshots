// Copyright 2026 The Go Authors. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

package main

import (
	"os"
	"path/filepath"
	"strconv"
	"strings"
	"testing"

	"golang.org/x/perf/benchstat"
)

// memoryPValues runs the oldbenchstat collection over the given file
// order and returns the displayed two-sided U-test p-value for each
// benchmark in the allocs/op and alloc/op tables.
func memoryPValues(t *testing.T, files ...string) map[string]float64 {
	t.Helper()
	c := &benchstat.Collection{Alpha: 0.05, DeltaTest: benchstat.UTest}
	for _, file := range files {
		f, err := os.Open(filepath.Join("testdata", file))
		if err != nil {
			t.Fatal(err)
		}
		if err := c.AddFile(file, f); err != nil {
			t.Fatal(err)
		}
		f.Close()
	}
	out := map[string]float64{}
	for _, table := range c.Tables() {
		if table.Metric != "allocs/op" && table.Metric != "alloc/op" {
			continue
		}
		for _, row := range table.Rows {
			// Note has the form "(p=0.050 n=9+6)".
			note := strings.Trim(row.Note, "()")
			fields := strings.Fields(note)
			if len(fields) < 1 || !strings.HasPrefix(fields[0], "p=") {
				t.Errorf("%s/%s: unexpected note %q", table.Metric, row.Benchmark, row.Note)
				continue
			}
			p, err := strconv.ParseFloat(strings.TrimPrefix(fields[0], "p="), 64)
			if err != nil {
				t.Fatal(err)
			}
			if p < 0 || p > 1 {
				t.Errorf("%s/%s: p=%v outside [0,1]", table.Metric, row.Benchmark, p)
			}
			out[table.Metric+"/"+row.Benchmark] = p
		}
	}
	return out
}

// TestOldbenchstatTieMemoryRegression reproduces the incident reported
// in the CI performance review: integer allocation metrics with many
// ties produced p=1.303 for EncodeIndex and order-dependent two-sided
// p-values for DecodeRecords and MergeSegments.
func TestOldbenchstatTieMemoryRegression(t *testing.T) {
	forward := memoryPValues(t, "old.txt", "new.txt")
	backward := memoryPValues(t, "new.txt", "old.txt")

	want := map[string]float64{
		// The corrected exact two-sided test gives 1.0 for the
		// near-center EncodeIndex partition instead of 1.303.
		"allocs/op/EncodeIndex-8": 1.0,
		"alloc/op/EncodeIndex-8":  1.0,
		// Borderline-but-not-significant DecodeRecords and the
		// MergeSegments tail are now order-independent.
		"allocs/op/DecodeRecords-8": 0.050,
		"alloc/op/DecodeRecords-8":  0.050,
		"allocs/op/MergeSegments-8": 0.087,
		"alloc/op/MergeSegments-8":  0.087,
	}
	for key, wantP := range want {
		gotF, okF := forward[key]
		gotB, okB := backward[key]
		if !okF {
			t.Errorf("forward: missing %s (have %v)", key, forward)
			continue
		}
		if !okB {
			t.Errorf("backward: missing %s (have %v)", key, backward)
			continue
		}
		if gotF != wantP {
			t.Errorf("forward %s: displayed p=%.3f want %.3f", key, gotF, wantP)
		}
		if gotB != wantP {
			t.Errorf("backward %s: displayed p=%.3f want %.3f", key, gotB, wantP)
		}
		if gotF != gotB {
			t.Errorf("%s: p differs by sample order: %.3f vs %.3f", key, gotF, gotB)
		}
	}

	// Every memory row must be present in both orderings with the same
	// displayed p-value, not just the three named benchmarks.
	for key, pf := range forward {
		if pb, ok := backward[key]; !ok || pf != pb {
			t.Errorf("key %s not swap-invariant: forward=%v backward=%v", key, pf, pb)
		}
	}
}
