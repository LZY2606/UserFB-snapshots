package otlp

import (
	"context"
	"math"
	"sync"
	"testing"
	"time"

	"go.opentelemetry.io/otel/attribute"
	otelmetric "go.opentelemetry.io/otel/metric"
	sdkmetric "go.opentelemetry.io/otel/sdk/metric"
	"go.opentelemetry.io/otel/sdk/metric/metricdata"
	"go.opentelemetry.io/otel/sdk/resource"

	"github.com/segmentio/stats/v5"
)

// newManualHandler builds an SDKHandler backed by a ManualReader instead of a
// network exporter, so aggregation results can be collected in-process without
// binding a port. The returned reader is how tests read what would have been
// exported over OTLP.
func newManualHandler(t *testing.T) (*SDKHandler, *sdkmetric.ManualReader) {
	t.Helper()
	reader := sdkmetric.NewManualReader()
	provider := sdkmetric.NewMeterProvider(
		sdkmetric.WithReader(reader),
		sdkmetric.WithResource(resource.Empty()),
	)
	t.Cleanup(func() { _ = provider.Shutdown(context.Background()) })

	h := &SDKHandler{
		provider:    provider,
		meter:       provider.Meter("github.com/segmentio/stats"),
		shutdownCtx: context.Background(),
		instruments: map[stats.Key]instrument{},
		attrs:       newAttributeCache(),
	}
	return h, reader
}

func collect(t *testing.T, reader *sdkmetric.ManualReader) metricdata.ResourceMetrics {
	t.Helper()
	var rm metricdata.ResourceMetrics
	if err := reader.Collect(context.Background(), &rm); err != nil {
		t.Fatalf("collect metrics: %v", err)
	}
	return rm
}

// findMetric walks a collection and returns the aggregated metric carrying
// name, or fails the test.
func findMetric(t *testing.T, rm metricdata.ResourceMetrics, name string) metricdata.Metrics {
	t.Helper()
	for _, sm := range rm.ScopeMetrics {
		for _, m := range sm.Metrics {
			if m.Name == name {
				return m
			}
		}
	}
	t.Fatalf("metric %q not found", name)
	return metricdata.Metrics{}
}

func floatSums(t *testing.T, m metricdata.Metrics) []metricdata.DataPoint[float64] {
	t.Helper()
	sum, ok := m.Data.(metricdata.Sum[float64])
	if !ok {
		t.Fatalf("expected float64 Sum for %q, got %T", m.Name, m.Data)
	}
	return sum.DataPoints
}

func floatHistograms(t *testing.T, m metricdata.Metrics) []metricdata.HistogramDataPoint[float64] {
	t.Helper()
	hist, ok := m.Data.(metricdata.Histogram[float64])
	if !ok {
		t.Fatalf("expected float64 Histogram for %q, got %T", m.Name, m.Data)
	}
	return hist.DataPoints
}

// TestFractionalCounterNotTruncated covers the first reconciliation failure:
// sub-one float increments used to be cast to int64, so the OTLP series
// under-reported (or stayed at zero) while Prometheus summed the fractions.
func TestFractionalCounterNotTruncated(t *testing.T) {
	h, reader := newManualHandler(t)
	now := time.Now()

	var want float64
	for range 1000 {
		h.HandleMeasures(now, stats.Measure{
			Name:   "jobs.weight",
			Fields: []stats.Field{stats.MakeField("share", 0.25, stats.Counter)},
			Tags:   []stats.Tag{{Name: "route", Value: "/a"}},
		})
		want += 0.25
	}

	dp := floatSums(t, findMetric(t, collect(t, reader), "jobs.weight.share"))
	if len(dp) != 1 {
		t.Fatalf("expected 1 series, got %d", len(dp))
	}
	if dp[0].Value != want {
		t.Errorf("fractional counter = %v, want %v", dp[0].Value, want)
	}
	if dp[0].Value == 0 {
		t.Fatal("fractional counter was truncated to zero")
	}
}

// TestDurationCounterRecordedInSeconds covers the nine-orders-of-magnitude
// failure: durations were handed to the SDK as nanoseconds while Prometheus
// converts them to seconds.
func TestDurationCounterRecordedInSeconds(t *testing.T) {
	h, reader := newManualHandler(t)

	h.HandleMeasures(time.Now(), stats.Measure{
		Name:   "worker.busy",
		Fields: []stats.Field{stats.MakeField("total", 250*time.Millisecond, stats.Counter)},
	})
	h.HandleMeasures(time.Now(), stats.Measure{
		Name:   "worker.busy",
		Fields: []stats.Field{stats.MakeField("total", 750*time.Millisecond, stats.Counter)},
	})

	dp := floatSums(t, findMetric(t, collect(t, reader), "worker.busy.total"))
	if len(dp) != 1 {
		t.Fatalf("expected 1 series, got %d", len(dp))
	}
	if got := dp[0].Value; math.Abs(got-1.0) > 1e-12 {
		t.Errorf("duration counter = %v seconds, want 1.0 (nanoseconds would give %v)", got, 1e9)
	}
}

// TestHistogramUsesRegisteredBuckets pins explicit-bucket parity with the
// Prometheus exporter: registered boundaries (including a trailing +Inf),
// per-bucket counts, total count and sum.
func TestHistogramUsesRegisteredBuckets(t *testing.T) {
	measureName, fieldName := "svc.queue.wait", "seconds"
	stats.Buckets.SetKey(stats.Key{Measure: measureName, Field: fieldName},
		5*time.Millisecond, 20*time.Millisecond, 50*time.Millisecond,
		100*time.Millisecond, 250*time.Millisecond, time.Second, math.Inf(+1),
	)
	t.Cleanup(func() { delete(stats.Buckets, stats.Key{Measure: measureName, Field: fieldName}) })

	h, reader := newManualHandler(t)
	// Boundaries are resolved at instrument creation from the registry.
	h.HandleMeasures(time.Now(), stats.Measure{
		Name:   measureName,
		Fields: []stats.Field{stats.MakeField(fieldName, 10*time.Millisecond, stats.Histogram)},
		Tags:   []stats.Tag{{Name: "route", Value: "/a"}},
	})

	dps := floatHistograms(t, findMetric(t, collect(t, reader), measureName+"."+fieldName))
	if len(dps) != 1 {
		t.Fatalf("expected 1 histogram series, got %d", len(dps))
	}
	dp := dps[0]

	// +Inf is implicit on the OTLP side, so the six finite registered
	// boundaries remain and the monotonicity check is not violated.
	wantBounds := []float64{0.005, 0.02, 0.05, 0.1, 0.25, 1.0}
	if len(dp.Bounds) != len(wantBounds) {
		t.Fatalf("bounds = %v, want %v", dp.Bounds, wantBounds)
	}
	for i, b := range wantBounds {
		if dp.Bounds[i] != b {
			t.Errorf("bound[%d] = %v, want %v (full bounds %v)", i, dp.Bounds[i], b, dp.Bounds)
		}
	}
	// 10ms falls in (5ms, 20ms]: second bucket. BucketCounts has one entry
	// more than Bounds (the implicit overflow bucket).
	wantCounts := []uint64{0, 1, 0, 0, 0, 0, 0}
	if len(dp.BucketCounts) != len(wantCounts) {
		t.Fatalf("bucket counts = %v, want %v", dp.BucketCounts, wantCounts)
	}
	for i, c := range wantCounts {
		if dp.BucketCounts[i] != c {
			t.Errorf("bucket count[%d] = %d, want %d (full counts %v)", i, dp.BucketCounts[i], c, dp.BucketCounts)
		}
	}
	if dp.Count != 1 {
		t.Errorf("count = %d, want 1", dp.Count)
	}
	if math.Abs(dp.Sum-0.01) > 1e-12 {
		t.Errorf("sum = %v seconds, want 0.01", dp.Sum)
	}
}

// TestHistogramDefaultBucketsMatchPrometheus ensures a histogram with no
// registered buckets gets the same boundaries on both exporters.
func TestHistogramDefaultBucketsMatchPrometheus(t *testing.T) {
	h, reader := newManualHandler(t)
	h.HandleMeasures(time.Now(), stats.Measure{
		Name:   "unregistered.latency",
		Fields: []stats.Field{stats.MakeField("value", 0.1, stats.Histogram)},
	})

	dp := floatHistograms(t, findMetric(t, collect(t, reader), "unregistered.latency.value"))[0]

	want := defaultHistogramBounds
	if len(dp.Bounds) != len(want) {
		t.Fatalf("default bounds = %v, want %v", dp.Bounds, want)
	}
	for i := range want {
		if dp.Bounds[i] != want[i] {
			t.Errorf("default bound[%d] = %v, want %v", i, dp.Bounds[i], want[i])
		}
	}
}

// TestUnsortedTagsCollapseToSingleSeries covers the component that bypasses
// the engine and reports the same label set in different orders. OTel must
// keep one data point whose value is the full total.
func TestUnsortedTagsCollapseToSingleSeries(t *testing.T) {
	h, reader := newManualHandler(t)
	now := time.Now()

	report := func(tags ...stats.Tag) {
		h.HandleMeasures(now, stats.Measure{
			Name:   "direct.reports",
			Fields: []stats.Field{stats.MakeField("count", 1, stats.Counter)},
			Tags:   tags,
		})
	}
	report(stats.T("a", "1"), stats.T("b", "2"), stats.T("c", "3"))
	report(stats.T("c", "3"), stats.T("a", "1"), stats.T("b", "2"))
	report(stats.T("b", "2"), stats.T("c", "3"), stats.T("a", "1"))

	dp := floatSums(t, findMetric(t, collect(t, reader), "direct.reports.count"))
	if len(dp) != 1 {
		t.Fatalf("expected a single series regardless of tag order, got %d: %+v", len(dp), dp)
	}
	if dp[0].Value != 3 {
		t.Errorf("series total = %v, want 3", dp[0].Value)
	}
}

// TestDuplicateTagNamesLastValueWins matches stats.SortTags semantics when a
// direct caller repeats a tag name.
func TestDuplicateTagNamesLastValueWins(t *testing.T) {
	h, reader := newManualHandler(t)

	h.HandleMeasures(time.Now(), stats.Measure{
		Name:   "dup.tags",
		Fields: []stats.Field{stats.MakeField("count", 1, stats.Counter)},
		Tags:   []stats.Tag{{Name: "k", Value: "first"}, {Name: "k", Value: "last"}},
	})
	h.HandleMeasures(time.Now(), stats.Measure{
		Name:   "dup.tags",
		Fields: []stats.Field{stats.MakeField("count", 1, stats.Counter)},
		Tags:   []stats.Tag{stats.T("k", "last")},
	})

	dp := floatSums(t, findMetric(t, collect(t, reader), "dup.tags.count"))
	if len(dp) != 1 {
		t.Fatalf("expected 1 series after last-value-wins dedup, got %d", len(dp))
	}
	val, ok := dp[0].Attributes.Value("k")
	if !ok || val.AsString() != "last" {
		t.Errorf("duplicate tag resolved to %v (ok=%v), want last", val, ok)
	}
	if dp[0].Value != 2 {
		t.Errorf("total = %v, want 2", dp[0].Value)
	}
}

// TestConcurrentReportsOneTotal drives many goroutines at one series; the
// cumulative value must equal the exact number of reports.
func TestConcurrentReportsOneTotal(t *testing.T) {
	h, reader := newManualHandler(t)

	const goroutines, perGoroutine = 16, 500
	var wg sync.WaitGroup
	for range goroutines {
		wg.Add(1)
		go func() {
			defer wg.Done()
			for range perGoroutine {
				h.HandleMeasures(time.Now(), stats.Measure{
					Name:   "concurrent.work",
					Fields: []stats.Field{stats.MakeField("count", 0.5, stats.Counter)},
					// Deliberately shuffled so normalization is exercised under race.
					Tags: []stats.Tag{{Name: "z", Value: "1"}, {Name: "a", Value: "2"}},
				})
			}
		}()
	}
	wg.Wait()

	dp := floatSums(t, findMetric(t, collect(t, reader), "concurrent.work.count"))
	if len(dp) != 1 {
		t.Fatalf("expected 1 series, got %d", len(dp))
	}
	want := float64(goroutines*perGoroutine) * 0.5
	if math.Abs(dp[0].Value-want) > 1e-9*want {
		t.Errorf("concurrent total = %v, want %v", dp[0].Value, want)
	}
}

// TestExponentialHistogramIgnoresAdvisoryBounds keeps the documented
// ExponentialHistogram behavior: the base-2 view wins over explicit bounds.
func TestExponentialHistogramIgnoresAdvisoryBounds(t *testing.T) {
	ctx := context.Background()
	reader := sdkmetric.NewManualReader()
	view := sdkmetric.NewView(
		sdkmetric.Instrument{Kind: sdkmetric.InstrumentKindHistogram},
		sdkmetric.Stream{
			Aggregation: sdkmetric.AggregationBase2ExponentialHistogram{
				MaxSize:  160,
				MaxScale: 20,
			},
		},
	)
	provider := sdkmetric.NewMeterProvider(
		sdkmetric.WithReader(reader),
		sdkmetric.WithView(view),
		sdkmetric.WithResource(resource.Empty()),
	)
	t.Cleanup(func() { _ = provider.Shutdown(ctx) })

	h := &SDKHandler{
		provider:    provider,
		meter:       provider.Meter("github.com/segmentio/stats"),
		shutdownCtx: ctx,
		instruments: map[stats.Key]instrument{},
		attrs:       newAttributeCache(),
	}
	h.HandleMeasures(time.Now(), stats.Measure{
		Name:   "exp.hist",
		Fields: []stats.Field{stats.MakeField("v", 0.1, stats.Histogram)},
	})

	m := findMetric(t, collect(t, reader), "exp.hist.v")
	if _, ok := m.Data.(metricdata.ExponentialHistogram[float64]); !ok {
		t.Fatalf("expected ExponentialHistogram under the base-2 view, got %T", m.Data)
	}
}

// TestGaugeRecordsLatestValue ensures gauges remain absolute-value snapshots.
func TestGaugeRecordsLatestValue(t *testing.T) {
	h, reader := newManualHandler(t)
	for _, v := range []float64{100, 50, 75} {
		h.HandleMeasures(time.Now(), stats.Measure{
			Name:   "gauge.test",
			Fields: []stats.Field{stats.MakeField("value", v, stats.Gauge)},
		})
	}
	gauge, ok := findMetric(t, collect(t, reader), "gauge.test.value").Data.(metricdata.Gauge[float64])
	if !ok {
		t.Fatalf("expected Gauge, got %T", gauge)
	}
	if len(gauge.DataPoints) != 1 || gauge.DataPoints[0].Value != 75 {
		t.Fatalf("gauge should hold the latest value 75, got %+v", gauge.DataPoints)
	}
}

// TestAttributeCacheOrderIndependent verifies the cache directly: different
// orderings and engine-sorted input all hit the same entry.
func TestAttributeCacheOrderIndependent(t *testing.T) {
	cache := newAttributeCache()
	a := cache.get([]stats.Tag{{Name: "a", Value: "1"}, {Name: "b", Value: "2"}})
	b := cache.get([]stats.Tag{{Name: "b", Value: "2"}, {Name: "a", Value: "1"}})
	if a != b {
		t.Fatal("tag order produced different cache entries")
	}
	if len(cache.entries) != 1 {
		t.Fatalf("expected 1 cached set, got %d", len(cache.entries))
	}
	var got attribute.Set
	for _, e := range cache.entries {
		got = e.set
	}
	if got.Len() != 2 {
		t.Fatalf("normalized set len = %d, want 2", got.Len())
	}
}

// Keep a compile-time reference to the option helpers so a refactor that
// removes the pre-spread slices fails here rather than silently regressing
// allocations.
var (
	_ otelmetric.AddOption    = emptyAddOptions[0]
	_ otelmetric.RecordOption = emptyRecOptions[0]
)
