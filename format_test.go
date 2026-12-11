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

// TestMetricFloatRoundTrip ensures the numeric field of every emitted line
// parses back to exactly the value that was passed in, over the full useful
// range, and never uses scientific notation.
func TestMetricFloatRoundTrip(t *testing.T) {
	r := rand.New(rand.NewSource(20261209))

	f32s := []float32{0, float32(math.Copysign(0, -1)), 1, 1e-9, 1e-7, 1e-6, 0.0001, 0.1, 3.2, 123456.789, 1e7, 1e9, 2.4e6}
	for i := 0; i < 200000; i++ {
		f32s = append(f32s, float32(math.Float64frombits(r.Uint64())))
	}
	for _, v := range f32s {
		line := appendMetricFloat(nil, float64(v), 32)
		assertNoScientific(t, line)
		got, err := strconv.ParseFloat(string(line), 32)
		if err != nil {
			t.Fatalf("float32 %v rendered as %q: %v", v, line, err)
		}
		switch {
		case math.IsNaN(float64(v)):
			if !math.IsNaN(got) {
				t.Fatalf("float32 %v rendered as %q parsed back as %v", v, line, got)
			}
		case math.IsInf(float64(v), 0):
			if got != float64(v) {
				t.Fatalf("float32 %v rendered as %q parsed back as %v", v, line, got)
			}
		default:
			if float32(got) != v || math.Signbit(got) != math.Signbit(float64(v)) {
				t.Fatalf("float32 %v rendered as %q parsed back as %v", v, line, got)
			}
		}
	}

	f64s := []float64{0, 1, -1, 1e-9, 1e-7, 0.1, 3.2, 1e9, 2.4e6}
	for i := 0; i < 200000; i++ {
		f64s = append(f64s, math.Float64frombits(r.Uint64()))
	}
	for _, v := range f64s {
		line := appendMetricFloat(nil, v, 64)
		assertNoScientific(t, line)
		got, err := strconv.ParseFloat(string(line), 64)
		if err != nil {
			t.Fatalf("float64 %v rendered as %q: %v", v, line, err)
		}
		if math.Float64bits(got) != math.Float64bits(v) && !(math.IsNaN(v) && math.IsNaN(got)) {
			t.Fatalf("float64 %v rendered as %q parsed back as %v", v, line, got)
		}
	}
}

func assertNoScientific(t *testing.T, b []byte) {
	t.Helper()
	if strings.ContainsAny(string(b), "eE") {
		t.Fatalf("scientific notation in %q", b)
	}
}

// TestMetricFloatHistoricalFormat locks in that values the old "%.6f"
// rendering already represented exactly keep that exact rendering.
func TestMetricFloatHistoricalFormat(t *testing.T) {
	for _, tc := range []struct {
		v    float32
		want string
	}{
		{1, "1.000000"},
		{0, "0.000000"},
		{1.5, "1.500000"},
		{3.25, "3.250000"},
		{2.4e6, "2400000.000000"},
	} {
		if got := string(appendMetricFloat(nil, float64(tc.v), 32)); got != tc.want {
			t.Fatalf("%v: got %q want %q", tc.v, got, tc.want)
		}
	}
}

// TestSinkLineUsesExactValue checks the sinks emit a parseable numeric field
// for sub-microsecond values, which the old "%.6f" rendering truncated to 0.
func TestSinkLineUsesExactValue(t *testing.T) {
	for _, v := range []float32{1e-7, 2.5e-7, 0.0001, 300e-6} {
		var line []byte
		line = (&StatsiteSink{}).appendKeyLabels(line, []string{"cache", "hit"}, nil, "", "")
		line = append(line, ':')
		line = appendMetricFloat(line, float64(v), 32)
		line = append(line, "|ms\n"...)

		l := string(line)
		colon := strings.IndexByte(l, ':')
		pipe := strings.IndexByte(l, '|')
		got, err := strconv.ParseFloat(l[colon+1:pipe], 32)
		if err != nil || float32(got) != v {
			t.Fatalf("%v emitted as %q parsed back as %v (%v)", v, l, got, err)
		}
	}
}
