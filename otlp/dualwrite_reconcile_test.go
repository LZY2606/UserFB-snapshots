package otlp

import (
	"math"
	"sort"
	"strconv"
	"strings"
	"sync"
	"testing"
	"time"

	"github.com/segmentio/stats/v5"
	"github.com/segmentio/stats/v5/prometheus"
)

// promSeries is one parsed Prometheus text-exposition sample.
type promSeries struct {
	name   string
	labels map[string]string
	value  float64
}

// parsePromText parses the subset of the text exposition format these tests
// produce: name{labels} value and name value lines, skipping comments.
func parsePromText(t *testing.T, text string) []promSeries {
	t.Helper()
	var out []promSeries
	for _, line := range strings.Split(text, "\n") {
		if line == "" || strings.HasPrefix(line, "#") {
			continue
		}
		sp := strings.LastIndexByte(line, ' ')
		if sp < 0 {
			t.Fatalf("malformed sample: %q", line)
		}
		val, err := strconv.ParseFloat(line[sp+1:], 64)
		if err != nil {
			t.Fatalf("parse sample value %q: %v", line, err)
		}
		s := promSeries{labels: map[string]string{}, value: val}
		head := line[:sp]
		if open := strings.IndexByte(head, '{'); open >= 0 {
			s.name = head[:open]
			labelBody := strings.TrimSuffix(head[open+1:], "}")
			if labelBody != "" {
				for _, pair := range strings.Split(labelBody, ",") {
					eq := strings.IndexByte(pair, '=')
					k := pair[:eq]
					v := strings.Trim(pair[eq+1:], `"`)
					s.labels[k] = v
				}
			}
		} else {
			s.name = head
		}
		out = append(out, s)
	}
	return out
}

func closeEnough(a, b float64) bool {
	if a == b {
		return true
	}
	scale := math.Max(math.Abs(a), math.Abs(b))
	if scale == 0 {
		return true
	}
	return math.Abs(a-b)/scale <= 1e-9
}

// TestDualWriteReconciliation drives one fixed stream of measures through
// both exporters and reconciles every counter and histogram series. This is
// the dual-write parity check the migration needs; it runs fully in-process.
func TestDualWriteReconciliation(t *testing.T) {
	// Unique registered histogram so no other test can touch the entry.
	histKey := stats.Key{Measure: "recon.queue", Field: "wait"}
	stats.Buckets.SetKey(histKey,
		5*time.Millisecond, 20*time.Millisecond, 50*time.Millisecond,
		100*time.Millisecond, 250*time.Millisecond, time.Second, math.Inf(+1),
	)
	t.Cleanup(func() { delete(stats.Buckets, histKey) })

	prom := &prometheus.Handler{}
	otlp, reader := newManualHandler(t)
	dual := stats.MultiHandler(prom, otlp)

	routeTag := func(r string) []stats.Tag { return []stats.Tag{stats.T("route", r)} }
	now := time.Now()

	// Fixed, deterministic stream.
	var fracTotal, durTotal float64
	for i := range 100 {
		route := []string{"/a", "/b"}[i%2]
		// Fractional counter that the old integer path truncated to zero.
		dual.HandleMeasures(now, stats.Measure{
			Name:   "recon.weight",
			Fields: []stats.Field{stats.MakeField("share", 0.375, stats.Counter)},
			Tags:   routeTag(route),
		})
		fracTotal += 0.375

		// Duration counter, must be seconds on both sides.
		d := time.Duration(1000+i*100) * time.Microsecond
		dual.HandleMeasures(now, stats.Measure{
			Name:   "recon.worker",
			Fields: []stats.Field{stats.MakeField("busy", d, stats.Counter)},
			Tags:   routeTag(route),
		})
		durTotal += d.Seconds()

		// Registered-bucket histogram.
		dual.HandleMeasures(now, stats.Measure{
			Name:   "recon.queue",
			Fields: []stats.Field{stats.MakeField("wait", time.Duration(i)*time.Millisecond, stats.Histogram)},
			Tags:   routeTag(route),
		})

		// Unregistered-bucket histogram: both sides must pick the same defaults.
		dual.HandleMeasures(now, stats.Measure{
			Name:   "recon.plain",
			Fields: []stats.Field{stats.MakeField("latency", float64(i%500)/1000.0, stats.Histogram)},
			Tags:   routeTag(route),
		})
	}

	// Direct-handler reports with deliberately shuffled tag order. These must
	// land on the same series as engine-style sorted tags on both exporters.
	for range 25 {
		prom.HandleMeasures(now, stats.Measure{
			Name:   "recon.direct",
			Fields: []stats.Field{stats.MakeField("hits", 1, stats.Counter)},
			Tags:   []stats.Tag{stats.T("z", "9"), stats.T("a", "1"), stats.T("m", "5")},
		})
		otlp.HandleMeasures(now, stats.Measure{
			Name:   "recon.direct",
			Fields: []stats.Field{stats.MakeField("hits", 1, stats.Counter)},
			Tags:   []stats.Tag{stats.T("m", "5"), stats.T("z", "9"), stats.T("a", "1")},
		})
	}

	var sb strings.Builder
	prom.WriteStats(&sb)
	promText := parsePromText(t, sb.String())
	rm := collect(t, reader)

	t.Run("fractional counter", func(t *testing.T) {
		otlpDP := floatSums(t, findMetric(t, rm, "recon.weight.share"))
		if len(otlpDP) != 2 {
			t.Fatalf("expected 2 route series, got %d", len(otlpDP))
		}
		var otlpSum float64
		for _, dp := range otlpDP {
			otlpSum += dp.Value
		}
		if !closeEnough(otlpSum, fracTotal) {
			t.Errorf("otlp fractional total %v != real total %v", otlpSum, fracTotal)
		}
		var promSum float64
		for _, s := range promText {
			if s.name == "recon_weight_share_total" {
				promSum += s.value
			}
		}
		if !closeEnough(promSum, fracTotal) {
			t.Errorf("prometheus fractional total %v != real total %v", promSum, fracTotal)
		}
		if !closeEnough(otlpSum, promSum) {
			t.Errorf("exporters disagree: otlp %v vs prometheus %v", otlpSum, promSum)
		}
	})

	t.Run("duration counter in seconds", func(t *testing.T) {
		var otlpSum float64
		for _, dp := range floatSums(t, findMetric(t, rm, "recon.worker.busy")) {
			otlpSum += dp.Value
		}
		var promSum float64
		for _, s := range promText {
			if s.name == "recon_worker_busy_total" {
				promSum += s.value
			}
		}
		if !closeEnough(otlpSum, durTotal) || !closeEnough(promSum, durTotal) {
			t.Errorf("duration totals otlp=%v prom=%v real=%v", otlpSum, promSum, durTotal)
		}
		if otlpSum > 1000 {
			t.Errorf("otlp duration looks like nanoseconds: %v", otlpSum)
		}
	})

	t.Run("registered histogram buckets", func(t *testing.T) {
		dp := floatHistograms(t, findMetric(t, rm, "recon.queue.wait"))
		if len(dp) != 2 {
			t.Fatalf("expected 2 histogram series, got %d", len(dp))
		}
		// Aggregate both routes for comparison with prometheus totals.
		otlpBounds := dp[0].Bounds
		otlpPerBucket := make([]uint64, len(dp[0].BucketCounts))
		var otlpCount uint64
		var otlpSum float64
		for _, d := range dp {
			if len(d.Bounds) != len(otlpBounds) {
				t.Fatalf("bounds differ across series: %v vs %v", d.Bounds, otlpBounds)
			}
			for i, c := range d.BucketCounts {
				otlpPerBucket[i] += c
			}
			otlpCount += d.Count
			otlpSum += d.Sum
		}

		// Bounds must equal the registered finite boundaries in seconds.
		wantBounds := []float64{0.005, 0.02, 0.05, 0.1, 0.25, 1}
		if len(otlpBounds) != len(wantBounds) {
			t.Fatalf("otlp bounds %v, want %v", otlpBounds, wantBounds)
		}
		for i := range wantBounds {
			if otlpBounds[i] != wantBounds[i] {
				t.Errorf("otlp bound[%d]=%v want %v", i, otlpBounds[i], wantBounds[i])
			}
		}

		// Prometheus cumulative bucket counts per finite le.
		var promCum []uint64
		for _, b := range wantBounds {
			le := strconv.FormatFloat(b, 'g', -1, 64)
			var total uint64
			for _, s := range promText {
				if s.name == "recon_queue_wait_bucket" && s.labels["le"] == le {
					total += uint64(s.value)
				}
			}
			promCum = append(promCum, total)
		}
		// Convert OTLP non-cumulative counts to cumulative and compare.
		var cum uint64
		for i, c := range otlpPerBucket[:len(wantBounds)] {
			cum += c
			if cum != promCum[i] {
				t.Errorf("bucket le=%v cumulative otlp=%d prometheus=%d", wantBounds[i], cum, promCum[i])
			}
		}

		// count: +Inf bucket on prometheus equals OTLP count.
		var promCount uint64
		for _, s := range promText {
			if s.name == "recon_queue_wait_bucket" && s.labels["le"] == "+Inf" {
				promCount += uint64(s.value)
			}
		}
		if promCount != otlpCount {
			t.Errorf("count otlp=%d prometheus(+Inf)=%d", otlpCount, promCount)
		}
		var promCountSeries float64
		for _, s := range promText {
			if s.name == "recon_queue_wait_count" {
				promCountSeries += s.value
			}
		}
		if promCountSeries != float64(otlpCount) {
			t.Errorf("_count series total=%v otlp=%d", promCountSeries, otlpCount)
		}

		var promSum float64
		for _, s := range promText {
			if s.name == "recon_queue_wait_sum" {
				promSum += s.value
			}
		}
		if !closeEnough(otlpSum, promSum) {
			t.Errorf("histogram sum otlp=%v prometheus=%v", otlpSum, promSum)
		}
	})

	t.Run("default histogram buckets match", func(t *testing.T) {
		dp := floatHistograms(t, findMetric(t, rm, "recon.plain.latency"))
		otlpBounds := dp[0].Bounds
		// Prometheus default bucket le values (finite only; +Inf is separate).
		var promBounds []float64
		seen := map[float64]bool{}
		for _, s := range promText {
			if s.name != "recon_plain_latency_bucket" || s.labels["le"] == "+Inf" {
				continue
			}
			v, _ := strconv.ParseFloat(s.labels["le"], 64)
			if !seen[v] {
				seen[v] = true
				promBounds = append(promBounds, v)
			}
		}
		sort.Float64s(promBounds)
		if len(promBounds) != len(otlpBounds) {
			t.Fatalf("default bucket count otlp=%d prometheus=%d (%v vs %v)",
				len(otlpBounds), len(promBounds), otlpBounds, promBounds)
		}
		for i := range promBounds {
			if promBounds[i] != otlpBounds[i] {
				t.Errorf("default bound[%d] otlp=%v prometheus=%v", i, otlpBounds[i], promBounds[i])
			}
		}
	})

	t.Run("shuffled direct tags one series", func(t *testing.T) {
		otlpDP := floatSums(t, findMetric(t, rm, "recon.direct.hits"))
		if len(otlpDP) != 1 || otlpDP[0].Value != 25 {
			t.Fatalf("otlp direct series = %+v, want single series totaling 25", otlpDP)
		}
		var count int
		var promTotal float64
		for _, s := range promText {
			if s.name == "recon_direct_hits_total" {
				count++
				promTotal += s.value
			}
		}
		if count != 1 || promTotal != 25 {
			t.Errorf("prometheus direct series count=%d total=%v, want 1 series totaling 25", count, promTotal)
		}
	})
}

// TestDualWriteConcurrentReconciliation makes many goroutines report the same
// fractional series to both exporters concurrently and checks both totals.
func TestDualWriteConcurrentReconciliation(t *testing.T) {
	prom := &prometheus.Handler{}
	otlp, reader := newManualHandler(t)
	dual := stats.MultiHandler(prom, otlp)

	const goroutines, perGoroutine = 12, 250
	var wg sync.WaitGroup
	for range goroutines {
		wg.Add(1)
		go func(g int) {
			defer wg.Done()
			for i := range perGoroutine {
				dual.HandleMeasures(time.Now(), stats.Measure{
					Name: "recon.concurrent",
					// Shuffle tag order per call to force normalization under race.
					Fields: []stats.Field{stats.MakeField("share", 0.125, stats.Counter)},
					Tags: []stats.Tag{
						{Name: "g", Value: strconv.Itoa(g % 3)},
						{Name: "a", Value: strconv.Itoa(i % 2)},
					},
				})
			}
		}(0)
	}
	wg.Wait()

	want := float64(goroutines*perGoroutine) * 0.125

	var otlpTotal float64
	for _, dp := range floatSums(t, findMetric(t, collect(t, reader), "recon.concurrent.share")) {
		otlpTotal += dp.Value
	}
	if !closeEnough(otlpTotal, want) {
		t.Errorf("otlp concurrent total %v, want %v", otlpTotal, want)
	}

	var sb strings.Builder
	prom.WriteStats(&sb)
	var promTotal float64
	for _, s := range parsePromText(t, sb.String()) {
		if s.name == "recon_concurrent_share_total" {
			promTotal += s.value
		}
	}
	if !closeEnough(promTotal, want) {
		t.Errorf("prometheus concurrent total %v, want %v", promTotal, want)
	}
	if !closeEnough(otlpTotal, promTotal) {
		t.Errorf("exporters disagree under concurrency: otlp=%v prom=%v", otlpTotal, promTotal)
	}
}
