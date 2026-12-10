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

func queuedSinks(t *testing.T) map[string]MetricSink {
	t.Helper()
	return map[string]MetricSink{
		"statsite": &StatsiteSink{metricQueue: make(chan string, 8192)},
		"statsd":   &StatsdSink{metricQueue: make(chan string, 8192)},
	}
}

func queueOf(s MetricSink) chan string {
	switch x := s.(type) {
	case *StatsiteSink:
		return x.metricQueue
	case *StatsdSink:
		return x.metricQueue
	}
	return nil
}

func parseMetricNumber(line string) float64 {
	c := strings.LastIndexByte(line, ':')
	p := strings.IndexByte(line, '|')
	v, err := strconv.ParseFloat(line[c+1:p], 64)
	if err != nil {
		panic(err)
	}
	return v
}

func numberPart(line string) string {
	c := strings.LastIndexByte(line, ':')
	p := strings.IndexByte(line, '|')
	return line[c+1 : p]
}

// Values that were already exactly representable under the legacy six-decimal
// %f layout must continue to be emitted byte-for-byte identically.
func TestSink_LegacyByteLayout(t *testing.T) {
	lines := []string{
		"gauge.val:1.000000|g\n",
		"gauge_labels.val.label:2.000000|g\n",
		"key.other:3.000000|kv\n",
		"counter.me:4.000000|c\n",
		"counter_labels.me.label:5.000000|c\n",
		"sample.slow_thingy:6.000000|ms\n",
		"sample_labels.slow_thingy.label:7.000000|ms\n",
	}
	for name, s := range queuedSinks(t) {
		s.SetGauge([]string{"gauge", "val"}, float32(1))
		s.SetGaugeWithLabels([]string{"gauge_labels", "val"}, float32(2), []Label{{"a", "label"}})
		s.EmitKey([]string{"key", "other"}, float32(3))
		s.IncrCounter([]string{"counter", "me"}, float32(4))
		s.IncrCounterWithLabels([]string{"counter_labels", "me"}, float32(5), []Label{{"a", "label"}})
		s.AddSample([]string{"sample", "slow thingy"}, float32(6))
		s.AddSampleWithLabels([]string{"sample_labels", "slow thingy"}, float32(7), []Label{{"a", "label"}})

		q := queueOf(s)
		for _, want := range lines {
			if got := <-q; got != want {
				t.Fatalf("%s: got %q want %q", name, got, want)
			}
		}
	}
}

// Every emitted float32 must parse back to the identical float32 across the
// 1e-9..1e9 range, using fixed-point notation only.
func TestSink_Float32RoundTrip(t *testing.T) {
	var vals []float32
	for f := 1e-9; f <= 1e9; f *= 1.618 {
		vals = append(vals, float32(f))
	}
	vals = append(vals, 1e-9, 1e9, 3.25, float32(math.MaxFloat32))

	for name, s := range queuedSinks(t) {
		q := queueOf(s)
		for _, v := range vals {
			s.AddSample([]string{"k"}, v)
			line := <-q
			if strings.ContainsAny(numberPart(line), "eE") {
				t.Fatalf("%s: scientific notation in number %q", name, line)
			}
			if float32(parseMetricNumber(line)) != v {
				t.Fatalf("%s: round-trip failed for %v: %q", name, v, line)
			}
		}
	}
}

// Precision gauges carry float64 values and must parse back to the identical
// float64, again without scientific notation.
func TestSink_Float64PrecisionRoundTrip(t *testing.T) {
	vals := []float64{1e-9, 1e-7, 0.1, 3.25, 1e9, math.Pi, 1.0 / 3.0, 123456789.123456789}
	for name, raw := range map[string]MetricSink{
		"statsite": &StatsiteSink{metricQueue: make(chan string, 16)},
		"statsd":   &StatsdSink{metricQueue: make(chan string, 16)},
	} {
		s := raw.(PrecisionGaugeMetricSink)
		q := queueOf(raw)
		for _, v := range vals {
			s.SetPrecisionGauge([]string{"k"}, v)
			line := <-q
			if strings.ContainsAny(numberPart(line), "eE") {
				t.Fatalf("%s: scientific notation in number %q", name, line)
			}
			if parseMetricNumber(line) != v {
				t.Fatalf("%s: precision round-trip failed for %v: %q", name, v, line)
			}
		}
	}
}

// Sub-microsecond timings expressed in seconds previously collapsed to zero
// because %f kept only six decimals. They must now survive exactly.
func TestSink_SubMicrosecondValuesDoNotTruncate(t *testing.T) {
	r := rand.New(rand.NewSource(7))
	raw := make([]float32, 3000)
	for i := range raw {
		raw[i] = float32(math.Exp(math.Log(1e-7) + r.Float64()*math.Log(3000)))
	}
	for name, s := range queuedSinks(t) {
		q := queueOf(s)
		for _, v := range raw {
			s.AddSampleWithLabels([]string{"cache", "hit"}, v, []Label{{"tier", "l1"}})
		}
		var emittedSum, rawSum float64
		for _, v := range raw {
			line := <-q
			got := parseMetricNumber(line)
			if got == 0 {
				t.Fatalf("%s: value %v truncated to zero in %q", name, v, line)
			}
			if float32(got) != v {
				t.Fatalf("%s: round-trip mismatch %v vs %v", name, got, v)
			}
			emittedSum += got
			rawSum += float64(v)
		}
		if math.Abs(emittedSum-rawSum)/rawSum > 1e-9 {
			t.Fatalf("%s: sum drift emitted=%g raw=%g", name, emittedSum, rawSum)
		}
	}
}

// The wire sinks read but never retain the caller's label slice, so reusing it
// on a subsequent call cannot alter a previously enqueued line.
func TestSink_LabelSliceNotMutated(t *testing.T) {
	for name, s := range queuedSinks(t) {
		q := queueOf(s)
		key := []string{"cache", "hit"}
		labels := []Label{{Name: "tier", Value: "l1"}}
		s.AddSampleWithLabels(key, float32(0.5), labels)
		first := <-q

		labels[0].Value = "l2"
		s.AddSampleWithLabels(key, float32(2), labels)
		second := <-q

		if !strings.HasPrefix(first, "cache.hit.l1:") {
			t.Fatalf("%s: first line changed after slice reuse: %q", name, first)
		}
		if !strings.HasPrefix(second, "cache.hit.l2:") {
			t.Fatalf("%s: second line wrong: %q", name, second)
		}
	}
}
