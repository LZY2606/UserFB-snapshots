// Copyright IBM Corp. 2013, 2026
// SPDX-License-Identifier: MIT

package metrics

import (
	"math"
	"math/rand"
	"strconv"
	"strings"
	"testing"
)

// TestStatsiteSecondsTimersExportExactly mirrors cmd/telemetrylab's statsite
// replay without binding a port: sub-microsecond timers expressed in seconds
// must all be exported with a non-zero, exactly parseable value.
func TestStatsiteSecondsTimersExportExactly(t *testing.T) {
	q := make(chan string, 8192)
	s := &StatsiteSink{metricQueue: q}
	r := rand.New(rand.NewSource(7))
	n := 3000
	raw := make([]float32, n)
	for i := range raw {
		raw[i] = float32(math.Exp(math.Log(1e-7) + r.Float64()*math.Log(3000)))
		s.AddSampleWithLabels([]string{"cache", "hit"}, raw[i], []Label{{"tier", "l1"}})
	}
	close(q)

	var got []float64
	for line := range q {
		c := strings.LastIndexByte(line, ':')
		p := strings.IndexByte(line, '|')
		f, err := strconv.ParseFloat(line[c+1:p], 32)
		if err != nil {
			t.Fatalf("bad line %q: %v", line, err)
		}
		got = append(got, f)
	}
	if len(got) != n {
		t.Fatalf("got %d lines, want %d", len(got), n)
	}
	zeros := 0
	var sum float64
	for i, v := range got {
		if v == 0 {
			zeros++
		}
		if float32(v) != raw[i] {
			t.Fatalf("line %d: %v != %v", i, v, raw[i])
		}
		sum += v
	}
	if zeros != 0 {
		t.Fatalf("%d zero-valued samples", zeros)
	}
	var rawSum float64
	for _, v := range raw {
		rawSum += float64(v)
	}
	exportedMean := sum / float64(n)
	rawMean := rawSum / float64(n)
	if math.Abs(exportedMean/rawMean-1) > 1e-6 {
		t.Fatalf("mean mismatch: exported %v raw %v", exportedMean, rawMean)
	}
}
