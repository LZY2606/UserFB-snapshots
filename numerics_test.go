// Copyright IBM Corp. 2013, 2026
// SPDX-License-Identifier: MIT

package metrics

import (
	"math"
	"reflect"
	"testing"
	"time"
)

// recount recomputes the mean and Bessel-corrected sample standard deviation
// in two passes over the raw values, the same way an offline reconciliation
// against the access log would.
func recountValues(vals []float32) (mean, sd float64) {
	var sum float64
	for _, v := range vals {
		sum += float64(v)
	}
	mean = sum / float64(len(vals))
	var ss float64
	for _, v := range vals {
		d := float64(v) - mean
		ss += d * d
	}
	return mean, math.Sqrt(ss / float64(len(vals)-1))
}

func relDiff(got, want float64) float64 {
	if want == 0 {
		return math.Abs(got)
	}
	return math.Abs(got-want) / math.Abs(want)
}

func jittered(n int, center, spread float64) []float32 {
	vals := make([]float32, n)
	for i := range vals {
		vals[i] = float32(center + math.Sin(float64(i)*1.6180339887)*spread)
	}
	return vals
}

func TestAggregateSample_StddevMatchesRawRecomputation(t *testing.T) {
	cases := []struct {
		name           string
		center, spread float64
		n              int
	}{
		{"ordinary", 3.2, 0.9, 20000},
		{"long_poll_30s_ms_units", 30000, 0.05, 100000},
		{"long_poll_30s_s_units", 30, 0.00005, 100000},
		{"long_renew_2400s_ms_units", 2.4e6, 0.5, 100000},
		// Mean exceeds the spread by roughly ten orders of magnitude, where
		// the old sum-of-squares formula lost the spread entirely.
		{"mean_dwarfs_spread", 1e7, 1e-3, 50000},
		{"mean_dwarfs_spread_larger", 1e9, 1e-2, 50000},
	}
	for _, tc := range cases {
		t.Run(tc.name, func(t *testing.T) {
			vals := jittered(tc.n, tc.center, tc.spread)
			sink := NewInmemSink(100000*time.Hour, 1000000*time.Hour)
			for _, v := range vals {
				sink.AddSample([]string{"x"}, v)
			}
			agg := sink.Data()[0].Samples["x"].AggregateSample
			wantMean, wantSD := recountValues(vals)

			if agg.Count != tc.n {
				t.Fatalf("count: got %d want %d", agg.Count, tc.n)
			}
			if relDiff(agg.Mean(), wantMean) > 1e-12 {
				t.Fatalf("mean: got %g want %g", agg.Mean(), wantMean)
			}
			if relDiff(agg.Stddev(), wantSD) > 1e-7 {
				t.Fatalf("stddev: got %g want %g", agg.Stddev(), wantSD)
			}
			if math.IsNaN(agg.Stddev()) {
				t.Fatal("stddev must never be NaN")
			}

			var mn, mx float32 = vals[0], vals[0]
			for _, v := range vals {
				if v < mn {
					mn = v
				}
				if v > mx {
					mx = v
				}
			}
			if agg.Min != float64(mn) {
				t.Fatalf("min: got %g want %g", agg.Min, mn)
			}
			if agg.Max != float64(mx) {
				t.Fatalf("max: got %g want %g", agg.Max, mx)
			}
		})
	}
}

func TestAggregateSample_CounterStddevMatchesRawRecomputation(t *testing.T) {
	sink := NewInmemSink(100000*time.Hour, 1000000*time.Hour)
	vals := []float32{1e6 + 1, 1e6 - 1, 1e6, 1e6 + 2, 1e6 - 3}
	for _, v := range vals {
		sink.IncrCounter([]string{"c"}, v)
	}
	agg := sink.Data()[0].Counters["c"].AggregateSample
	_, wantSD := recountValues(vals)
	if relDiff(agg.Stddev(), wantSD) > 1e-7 {
		t.Fatalf("counter stddev: got %g want %g", agg.Stddev(), wantSD)
	}
}

// Welford accumulation is homogeneous: scaling every input by 1000 must scale
// both the mean and the standard deviation by exactly 1000. This is the
// in-memory counterpart of recording the same batch in milliseconds and
// seconds.
func TestAggregateSample_UnitScaling(t *testing.T) {
	base := make([]float64, 10000)
	for i := range base {
		base[i] = 30 + math.Sin(float64(i))*0.00005
	}
	build := func(factor float64) *AggregateSample {
		a := &AggregateSample{}
		for _, v := range base {
			a.Ingest(v*factor, 1)
		}
		return a
	}
	ms, secs := build(1000), build(1)
	if relDiff(ms.Stddev()/secs.Stddev(), 1000) > 1e-12 {
		t.Fatalf("stddev ratio: got %g want 1000", ms.Stddev()/secs.Stddev())
	}
	if relDiff(ms.Mean()/secs.Mean(), 1000) > 1e-12 {
		t.Fatalf("mean ratio: got %g want 1000", ms.Mean()/secs.Mean())
	}
}

func TestAggregateSample_EmptyAndSingle(t *testing.T) {
	a := &AggregateSample{}
	if a.Stddev() != 0 || a.Mean() != 0 {
		t.Fatal("empty aggregate must report zero mean and stddev")
	}
	a.Ingest(1e9, 1)
	if a.Stddev() != 0 || math.IsNaN(a.Stddev()) {
		t.Fatalf("single value must report zero, non-NaN stddev, got %g", a.Stddev())
	}
}

// Sum, SumSq, Min and Max keep their historical accumulation semantics.
func TestAggregateSample_LegacyFieldsUnchanged(t *testing.T) {
	a := &AggregateSample{}
	for _, v := range []float64{20, 22} {
		a.Ingest(v, 1)
	}
	if a.Sum != 42 || a.SumSq != 884 || a.Min != 20 || a.Max != 22 {
		t.Fatalf("legacy fields drifted: %+v", a)
	}
	if a.Stddev() != math.Sqrt(2) {
		t.Fatalf("stddev: got %g want %g", a.Stddev(), math.Sqrt(2))
	}
}

// The HTTP summary's Mean and Stddev must agree with the aggregate, including
// on streams whose mean dwarfs the spread.
func TestDisplayMetrics_StddevConsistency(t *testing.T) {
	sink := NewInmemSink(100000*time.Hour, 1000000*time.Hour)
	vals := jittered(50000, 1e9, 0.01)
	for _, v := range vals {
		sink.AddSampleWithLabels([]string{"http", "latency"}, v, []Label{{"route", "r"}})
	}
	raw, err := sink.DisplayMetrics(nil, nil)
	if err != nil {
		t.Fatal(err)
	}
	summary := raw.(MetricsSummary)
	if len(summary.Samples) != 1 {
		t.Fatalf("want 1 sample, got %d", len(summary.Samples))
	}
	sv := summary.Samples[0]
	if sv.Mean != sv.AggregateSample.Mean() {
		t.Fatalf("summary mean %g != aggregate mean %g", sv.Mean, sv.AggregateSample.Mean())
	}
	if sv.Stddev != sv.AggregateSample.Stddev() {
		t.Fatalf("summary stddev %g != aggregate stddev %g", sv.Stddev, sv.AggregateSample.Stddev())
	}
	_, wantSD := recountValues(vals)
	if relDiff(sv.Stddev, wantSD) > 1e-7 {
		t.Fatalf("summary stddev: got %g want %g", sv.Stddev, wantSD)
	}
}

// The sink must keep a private copy of labels: mutating the caller's slice
// after the call cannot change what was recorded.
func TestInmemSink_RecordedLabelsAreImmutable(t *testing.T) {
	sink := NewInmemSink(100000*time.Hour, 1000000*time.Hour)
	key := []string{"http", "latency"}
	labels := []Label{{Name: "route", Value: "r1"}, {Name: "method", Value: "GET"}}
	keyCopy := append([]string{}, key...)
	labelCopy := append([]Label{}, labels...)

	sink.AddSampleWithLabels(key, 3.25, labels)
	sink.IncrCounterWithLabels(key, 1, labels)
	sink.SetGaugeWithLabels(key, 42, labels)

	if !reflect.DeepEqual(key, keyCopy) {
		t.Fatalf("key slice was modified: %v", key)
	}
	if !reflect.DeepEqual(labels, labelCopy) {
		t.Fatalf("label slice was modified: %v", labels)
	}

	key[0] = "CHANGED"
	labels[0].Value = "MUTATED"
	labels[1] = Label{Name: "x", Value: "y"}

	intv := sink.Data()[0]
	intv.RLock()
	defer intv.RUnlock()
	for _, sv := range intv.Samples {
		for _, l := range sv.Labels {
			if l.Value == "MUTATED" {
				t.Fatal("recorded sample label followed caller mutation")
			}
		}
	}
	for _, sv := range intv.Counters {
		for _, l := range sv.Labels {
			if l.Value == "MUTATED" {
				t.Fatal("recorded counter label followed caller mutation")
			}
		}
	}
	for _, gv := range intv.Gauges {
		for _, l := range gv.Labels {
			if l.Value == "MUTATED" {
				t.Fatal("recorded gauge label followed caller mutation")
			}
		}
	}
}
