// Copyright IBM Corp. 2013, 2026
// SPDX-License-Identifier: MIT

package metrics

import (
	"reflect"
	"testing"
	"time"
)

// TestInmemSink_DoesNotAliasLabels verifies the library neither mutates the
// caller's label slice nor retains a view that a later caller mutation can
// change.
func TestInmemSink_DoesNotAliasLabels(t *testing.T) {
	inm := NewInmemSink(time.Hour, 24*time.Hour)

	// Give the slice spare capacity: appending host/service labels in place
	// would both corrupt the caller's slice and expose the append to it.
	labels := make([]Label, 2, 8)
	labels[0] = Label{"route", "read"}
	labels[1] = Label{"method", "GET"}
	orig := append([]Label(nil), labels...)

	inm.AddSampleWithLabels([]string{"sample"}, 1, labels)
	inm.IncrCounterWithLabels([]string{"counter"}, 1, labels)
	inm.SetGaugeWithLabels([]string{"gauge"}, 1, labels)
	inm.SetPrecisionGaugeWithLabels([]string{"precision"}, 1, labels)

	if !reflect.DeepEqual(labels, orig) {
		t.Fatalf("input labels were modified: %v", labels)
	}

	// Mutate the caller's slice after recording; stored labels must not follow.
	labels[0].Value = "mutated"
	labels[1] = Label{"method", "POST"}

	data := inm.Data()[0]
	for name, sv := range data.Samples {
		if !reflect.DeepEqual(sv.Labels, orig) {
			t.Fatalf("sample %s labels changed: %v", name, sv.Labels)
		}
	}
	for name, sv := range data.Counters {
		if !reflect.DeepEqual(sv.Labels, orig) {
			t.Fatalf("counter %s labels changed: %v", name, sv.Labels)
		}
	}
	if g := data.Gauges["gauge;route=read;method=GET"]; !reflect.DeepEqual(g.Labels, orig) {
		t.Fatalf("gauge labels changed: %v", g.Labels)
	}
}

// TestMetrics_DoesNotMutateLabels verifies Metrics does not append host or
// service labels into the caller's slice.
func TestMetrics_DoesNotMutateLabels(t *testing.T) {
	inm := NewInmemSink(time.Hour, 24*time.Hour)
	cfg := DefaultConfig("svc")
	cfg.EnableRuntimeMetrics = false
	cfg.HostName = "host-1"
	cfg.EnableHostname = false
	cfg.EnableHostnameLabel = true
	cfg.EnableServiceLabel = true
	m, err := New(cfg, inm)
	if err != nil {
		t.Fatal(err)
	}

	labels := make([]Label, 2, 8)
	labels[0] = Label{"route", "read"}
	labels[1] = Label{"method", "GET"}
	orig := append([]Label(nil), labels...)

	m.AddSampleWithLabels([]string{"latency"}, 1, labels)
	if !reflect.DeepEqual(labels, orig) {
		t.Fatalf("Metrics modified the caller's labels: %v", labels)
	}

	labels[0].Value = "mutated"
	sv, ok := inm.Data()[0].Samples["latency;route=read;method=GET;host=host-1;service=svc"]
	if !ok {
		t.Fatalf("missing sample")
	}
	want := []Label{{"route", "read"}, {"method", "GET"}, {"host", "host-1"}, {"service", "svc"}}
	if !reflect.DeepEqual(sv.Labels, want) {
		t.Fatalf("stored labels changed: %v", sv.Labels)
	}
}
