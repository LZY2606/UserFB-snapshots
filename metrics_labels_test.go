// Copyright IBM Corp. 2013, 2026
// SPDX-License-Identifier: MIT

package metrics

import (
	"reflect"
	"testing"
	"time"
)

// Through Metrics, with host and service labels enabled, the caller's key and
// label slices must be passed through unmodified, and recorded labels must not
// track later mutation of the caller's slices.
func TestMetrics_CallerSlicesNotMutated(t *testing.T) {
	sink := NewInmemSink(100000*time.Hour, 1000000*time.Hour)
	cfg := DefaultConfig("edge-api")
	cfg.EnableRuntimeMetrics = false
	cfg.HostName = "edge-07"
	cfg.EnableHostname = false
	cfg.EnableHostnameLabel = true
	cfg.EnableServiceLabel = true
	m, err := New(cfg, sink)
	if err != nil {
		t.Fatal(err)
	}

	key := []string{"http", "latency"}
	keyCopy := append([]string{}, key...)
	labels := []Label{{Name: "route", Value: "r1"}}
	labelCopy := append([]Label{}, labels...)

	m.AddSampleWithLabels(key, 3.25, labels)
	m.IncrCounterWithLabels(key, 1, labels)

	if !reflect.DeepEqual(key, keyCopy) {
		t.Fatalf("key slice modified: %v", key)
	}
	if !reflect.DeepEqual(labels, labelCopy) {
		t.Fatalf("label slice modified: %v", labels)
	}

	// Reuse and overwrite the caller's backing array.
	labels[0] = Label{Name: "route", Value: "MUTATED"}
	m.AddSampleWithLabels(key, 9, labels)

	intv := sink.Data()[0]
	intv.RLock()
	defer intv.RUnlock()
	// The first emission is keyed by its original label value and must keep
	// it; the reuse creates a separate metric rather than rewriting history.
	first, ok := intv.Samples["http.latency;route=r1;host=edge-07;service=edge-api"]
	if !ok {
		t.Fatalf("first sample keyed by original label missing: %v", intv.Samples)
	}
	for _, l := range first.Labels {
		if l.Name == "route" && l.Value != "r1" {
			t.Fatalf("first recorded label changed to %q", l.Value)
		}
	}
}
