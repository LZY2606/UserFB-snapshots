// Copyright IBM Corp. 2013, 2026
// SPDX-License-Identifier: MIT

package metrics

import (
	"strings"
	"testing"
)

// TestSinkLineFormat drains the metric queue directly and checks each line,
// mirroring the assertions of the socket-based connection tests without
// binding a local port.
func TestStatsiteSink_LineFormat(t *testing.T) {
	q := make(chan string, 64)
	s := &StatsiteSink{metricQueue: q}

	s.SetGauge([]string{"gauge", "val"}, float32(1))
	s.SetGaugeWithLabels([]string{"gauge_labels", "val"}, float32(2), []Label{{"a", "label"}})
	s.SetPrecisionGauge([]string{"gauge", "val"}, float64(1))
	s.SetPrecisionGaugeWithLabels([]string{"gauge_labels", "val"}, float64(2), []Label{{"a", "label"}})
	s.EmitKey([]string{"key", "other"}, float32(3))
	s.IncrCounter([]string{"counter", "me"}, float32(4))
	s.IncrCounterWithLabels([]string{"counter_labels", "me"}, float32(5), []Label{{"a", "label"}})
	s.AddSample([]string{"sample", "slow thingy"}, float32(6))
	s.AddSampleWithLabels([]string{"sample_labels", "slow thingy"}, float32(7), []Label{{"a", "label"}})

	want := []string{
		"gauge.val:1.000000|g\n",
		"gauge_labels.val.label:2.000000|g\n",
		"gauge.val:1.000000|g\n",
		"gauge_labels.val.label:2.000000|g\n",
		"key.other:3.000000|kv\n",
		"counter.me:4.000000|c\n",
		"counter_labels.me.label:5.000000|c\n",
		"sample.slow_thingy:6.000000|ms\n",
		"sample_labels.slow_thingy.label:7.000000|ms\n",
	}
	close(q)
	var got []string
	for line := range q {
		got = append(got, line)
	}
	if strings.Join(got, "") != strings.Join(want, "") {
		t.Fatalf("lines mismatch:\n got %q\nwant %q", got, want)
	}
}

func TestStatsdSink_LineFormat(t *testing.T) {
	q := make(chan string, 64)
	s := &StatsdSink{metricQueue: q}

	s.SetGauge([]string{"gauge", "val"}, float32(1))
	s.SetGaugeWithLabels([]string{"gauge_labels", "val"}, float32(2), []Label{{"a", "label"}})
	s.SetPrecisionGauge([]string{"gauge", "val"}, float64(1))
	s.SetPrecisionGaugeWithLabels([]string{"gauge_labels", "val"}, float64(2), []Label{{"a", "label"}})
	s.EmitKey([]string{"key", "other"}, float32(3))
	s.IncrCounter([]string{"counter", "me"}, float32(4))
	s.IncrCounterWithLabels([]string{"counter_labels", "me"}, float32(5), []Label{{"a", "label"}})
	s.AddSample([]string{"sample", "slow thingy"}, float32(6))
	s.AddSampleWithLabels([]string{"sample_labels", "slow thingy"}, float32(7), []Label{{"a", "label"}})

	want := []string{
		"gauge.val:1.000000|g\n",
		"gauge_labels.val.label:2.000000|g\n",
		"gauge.val:1.000000|g\n",
		"gauge_labels.val.label:2.000000|g\n",
		"key.other:3.000000|kv\n",
		"counter.me:4.000000|c\n",
		"counter_labels.me.label:5.000000|c\n",
		"sample.slow_thingy:6.000000|ms\n",
		"sample_labels.slow_thingy.label:7.000000|ms\n",
	}
	close(q)
	var got []string
	for line := range q {
		got = append(got, line)
	}
	if strings.Join(got, "") != strings.Join(want, "") {
		t.Fatalf("lines mismatch:\n got %q\nwant %q", got, want)
	}
}
