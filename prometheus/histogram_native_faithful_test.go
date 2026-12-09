// Copyright 2015 The Prometheus Authors
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.
// You may obtain a copy of the License at
//
// http://www.apache.org/licenses/LICENSE-2.0
//
// Unless required by applicable law or agreed to in writing, software
// distributed under the License is distributed on an "AS IS" BASIS,
// WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
// See the License for the specific language governing permissions and
// limitations under the License.

package prometheus

import (
	"math"
	"math/rand"
	"sort"
	"sync"
	"testing"
	"time"

	dto "github.com/prometheus/client_model/go"
)

// sparseKeyFor mirrors the bucket index calculation performed by Observe for
// a finite, non-zero observation at the given schema.
func sparseKeyFor(v float64, schema int32) int {
	frac, exp := math.Frexp(math.Abs(v))
	if schema > 0 {
		bounds := nativeHistogramBounds[schema]
		return sort.SearchFloat64s(bounds, frac) + (exp-1)*len(bounds)
	}
	key := exp
	if frac == 0.5 {
		key--
	}
	offset := (1 << -schema) - 1
	return (key + offset) >> -schema
}

// decodeSparseMetric turns the dto span/delta encoding back into a map of
// absolute bucket index -> count.
func decodeSparseMetric(spans []*dto.BucketSpan, deltas []int64) map[int]int64 {
	out := map[int]int64{}
	if len(spans) == 0 {
		return out
	}
	nextIdx := 0
	deltaPos := 0
	var cumulative int64
	for si, span := range spans {
		if si == 0 {
			nextIdx = int(span.GetOffset())
		} else {
			nextIdx += int(span.GetOffset())
		}
		for range span.GetLength() {
			cumulative += deltas[deltaPos]
			deltaPos++
			out[nextIdx] = cumulative
			nextIdx++
		}
	}
	return out
}

// expectedSparseBucketing re-buckets all raw observations using the reported
// schema and zero threshold, exactly as a faithful histogram with no history
// loss would. Infinities follow the same special-casing as Observe.
func expectedSparseBucketing(obs []float64, schema int32, zeroThreshold float64) (zero uint64, pos, neg map[int]int64) {
	pos = map[int]int64{}
	neg = map[int]int64{}
	for _, v := range obs {
		if math.IsNaN(v) {
			continue
		}
		isInf := math.IsInf(v, 0)
		av := v
		if isInf {
			if v > 0 {
				av = math.MaxFloat64
			} else {
				av = -math.MaxFloat64
			}
		}
		if math.Abs(av) <= zeroThreshold {
			zero++
			continue
		}
		key := sparseKeyFor(av, schema)
		if isInf {
			key++
		}
		if v > 0 {
			pos[key]++
		} else {
			neg[key]++
		}
	}
	return zero, pos, neg
}

func assertMetricMatchesRaw(t *testing.T, h Histogram, raw []float64) {
	t.Helper()
	m := &dto.Metric{}
	if err := h.Write(m); err != nil {
		t.Fatalf("Write: %v", err)
	}
	his := m.GetHistogram()
	schema := his.GetSchema()
	zeroThreshold := his.GetZeroThreshold()

	wantZero, wantPos, wantNeg := expectedSparseBucketing(raw, schema, zeroThreshold)
	gotPos := decodeSparseMetric(his.GetPositiveSpan(), his.GetPositiveDelta())
	gotNeg := decodeSparseMetric(his.GetNegativeSpan(), his.GetNegativeDelta())

	if his.GetZeroCount() != wantZero {
		t.Errorf("zero count: got %d want %d", his.GetZeroCount(), wantZero)
	}
	if !mapsEqualInt64(gotPos, wantPos) {
		t.Errorf("positive buckets mismatch at schema %d zeroThreshold %g:\n got %v\nwant %v",
			schema, zeroThreshold, gotPos, wantPos)
	}
	if !mapsEqualInt64(gotNeg, wantNeg) {
		t.Errorf("negative buckets mismatch at schema %d zeroThreshold %g:\n got %v\nwant %v",
			schema, zeroThreshold, gotNeg, wantNeg)
	}
	var bucketSum uint64 = his.GetZeroCount()
	for _, c := range gotPos {
		bucketSum += uint64(c)
	}
	for _, c := range gotNeg {
		bucketSum += uint64(c)
	}
	nonNaN := 0
	var sum float64
	for _, v := range raw {
		if !math.IsNaN(v) {
			nonNaN++
			sum += v
		}
	}
	if bucketSum != uint64(nonNaN) {
		t.Errorf("bucket population sum %d != non-NaN observation count %d", bucketSum, nonNaN)
	}
	if his.GetSampleCount() != uint64(len(raw)) {
		t.Errorf("sample count: got %d want %d", his.GetSampleCount(), len(raw))
	}
	if !math.IsNaN(sum) {
		gotSum := his.GetSampleSum()
		if math.Abs(gotSum-sum) > 1e-9*math.Max(1, math.Abs(sum)) {
			t.Errorf("sample sum: got %g want %g", gotSum, sum)
		}
	}
}

// mapsEqualInt64 compares bucket counts, ignoring zero-count entries. The
// histogram legitimately retains empty bucket indices between scrapes (to
// avoid reallocating) and the span encoding inserts zero entries for small
// gaps; neither changes any observation's bucketing. Only non-zero
// populations have to match exactly.
func mapsEqualInt64(a, b map[int]int64) bool {
	for k, v := range a {
		if v == 0 {
			continue
		}
		if b[k] != v {
			return false
		}
	}
	for k, v := range b {
		if v == 0 {
			continue
		}
		if a[k] != v {
			return false
		}
	}
	return true
}

// TestNativeHistogramFaithfulBucketing drives a bucket-limited native
// histogram through many schema reductions and zero-bucket widenings while
// scraping frequently, and asserts after every scrape that every reported
// bucket, the zero bucket, count and sum match re-bucketing all raw
// observations under the reported schema and zero threshold.
func TestNativeHistogramFaithfulBucketing(t *testing.T) {
	rng := rand.New(rand.NewSource(20260209))

	// Span magnitudes from far below 1 to far above 1, both signs, plus
	// zeros and infinities.
	makeStream := func(n int, scale float64) []float64 {
		obs := make([]float64, n)
		for i := range n {
			switch i % 17 {
			case 0:
				obs[i] = 0
			case 1:
				obs[i] = math.Inf(+1)
			case 2:
				obs[i] = math.Inf(-1)
			case 3:
				obs[i] = -rng.Float64() * 1000 * scale
			case 4:
				obs[i] = rng.Float64() * 1e-6 * scale
			default:
				v := rng.NormFloat64() * 3 * scale
				if rng.Intn(7) == 0 {
					v *= 100 // occasional heavy tail, forces bucket limit
				}
				obs[i] = v
			}
		}
		return obs
	}

	cases := []struct {
		name             string
		scale            float64
		maxBuckets       uint32
		maxZeroThreshold float64
	}{
		{"seconds unit, tight limit", 1.0, 8, 1.0},
		{"milliseconds unit, tight limit", 1000.0, 8, 1000.0},
		{"wider limit", 1.0, 24, 1.0},
		{"no zero bucket widening", 1.0, 6, 0},
		{"unlimited buckets", 1.0, 0, 0},
	}

	for _, tc := range cases {
		t.Run(tc.name, func(t *testing.T) {
			h := NewHistogram(HistogramOpts{
				Name:                            "faithful",
				Help:                            "faithful",
				NativeHistogramBucketFactor:     1.0027,
				NativeHistogramMaxBucketNumber:  tc.maxBuckets,
				NativeHistogramMinResetDuration: time.Hour,
				NativeHistogramMaxZeroThreshold: tc.maxZeroThreshold,
			})
			raw := makeStream(400, tc.scale)
			seen := make([]float64, 0, len(raw))
			for i, v := range raw {
				h.Observe(v)
				seen = append(seen, v)
				// Scrape often, including right after the first observation
				// and repeatedly, to exercise hot/cold merging.
				if i%3 == 0 || i == len(raw)-1 {
					assertMetricMatchesRaw(t, h, seen)
				}
				if i == len(raw)/2 {
					assertMetricMatchesRaw(t, h, seen)
					assertMetricMatchesRaw(t, h, seen)
				}
			}
			assertMetricMatchesRaw(t, h, seen)
		})
	}
}

// TestNativeHistogramConcurrentObserveAndScrape hammers a bucket-limited
// native histogram with concurrent observations spanning many magnitudes
// (forcing repeated schema reductions and zero-bucket widenings) while other
// goroutines scrape continuously. It is primarily intended for the race
// detector; every scrape must also remain self-consistent.
func TestNativeHistogramConcurrentObserveAndScrape(t *testing.T) {
	if testing.Short() {
		t.Skip("Skipping test in short mode.")
	}
	rng := rand.New(rand.NewSource(99))
	h := NewHistogram(HistogramOpts{
		Name: "concurrent", Help: "h",
		NativeHistogramBucketFactor:     1.0027,
		NativeHistogramMaxBucketNumber:  12,
		NativeHistogramMinResetDuration: time.Hour,
		NativeHistogramMaxZeroThreshold: 1,
	})

	const workers, scrapers = 4, 2
	const perWorker = 2000
	var observers, scraperWG sync.WaitGroup
	stop := make(chan struct{})

	for range workers {
		observers.Add(1)
		go func(seed int64) {
			defer observers.Done()
			r := rand.New(rand.NewSource(seed))
			for i := range perWorker {
				v := r.NormFloat64()
				switch i % 11 {
				case 0:
					v *= 1000
				case 1:
					v *= 1e-4
				case 2:
					v = 0
				}
				h.Observe(v)
			}
		}(rng.Int63())
	}
	for range scrapers {
		scraperWG.Add(1)
		go func() {
			defer scraperWG.Done()
			out := &dto.Metric{}
			for {
				select {
				case <-stop:
					return
				default:
					if err := h.Write(out); err != nil {
						t.Errorf("Write: %v", err)
						return
					}
					// Every reported snapshot must be internally consistent.
					his := out.GetHistogram()
					var sum uint64 = his.GetZeroCount()
					var cur int64
					for _, d := range his.GetPositiveDelta() {
						cur += d
						if cur < 0 {
							t.Error("negative positive bucket population")
							return
						}
						sum += uint64(cur)
					}
					cur = 0
					for _, d := range his.GetNegativeDelta() {
						cur += d
						if cur < 0 {
							t.Error("negative negative bucket population")
							return
						}
						sum += uint64(cur)
					}
					if sum != his.GetSampleCount() {
						t.Errorf("bucket sum %d != sample count %d", sum, his.GetSampleCount())
						return
					}
				}
			}
		}()
	}
	observers.Wait()
	close(stop)
	scraperWG.Wait()
}

// TestHalveSparseKeyTruncation guards the exact key mapping used when a schema
// is reduced by one. Negative keys must truncate toward zero; the previous
// (key+1)/2 implementation rounded them away from zero, which shifted sub-1
// observations into larger-magnitude buckets and biased quantiles high.
func TestHalveSparseKeyTruncation(t *testing.T) {
	cases := []struct {
		key  int
		want int
	}{
		{4, 2}, {3, 2}, {2, 1}, {1, 1}, {0, 0},
		{-1, 0}, {-2, -1}, {-3, -1}, {-4, -2}, {-5, -2},
		{-100, -50}, {-101, -50}, {101, 51},
	}
	for _, c := range cases {
		if got := halveSparseKey(c.key); got != c.want {
			t.Errorf("halveSparseKey(%d) = %d, want %d", c.key, got, c.want)
		}
	}
}

// TestNativeHistogramSubUnitNegativeReduction directly reproduces the
// reported incident shape: many sub-1 observations of both signs forcing a
// schema reduction, after which every reported bucket must match re-bucketing
// the raw observations at the reported (coarser) schema.
func TestNativeHistogramSubUnitNegativeReduction(t *testing.T) {
	rng := rand.New(rand.NewSource(7))
	h := NewHistogram(HistogramOpts{
		Name: "subunit", Help: "h",
		NativeHistogramBucketFactor:     1.0027,
		NativeHistogramMaxBucketNumber:  6,
		NativeHistogramMinResetDuration: time.Hour,
	})
	var raw []float64
	for range 200 {
		// Values in (-0.8, 0.8): all land on small-magnitude bucket indices,
		// the exact region the old negative-key rounding bug corrupted.
		v := (rng.Float64() - 0.5) * 1.6
		h.Observe(v)
		raw = append(raw, v)
	}
	assertMetricMatchesRaw(t, h, raw)
}

// TestNativeHistogramFaithfulAfterUnitScaling checks the reported incident:
// the same durations recorded once in seconds and once in milliseconds must
// each match re-bucketing of their own raw observations after reductions.
func TestNativeHistogramFaithfulAfterUnitScaling(t *testing.T) {
	rng := rand.New(rand.NewSource(424242))
	seconds := NewHistogram(HistogramOpts{
		Name: "seconds", Help: "h",
		NativeHistogramBucketFactor:     1.0027,
		NativeHistogramMaxBucketNumber:  12,
		NativeHistogramMinResetDuration: time.Hour,
		NativeHistogramMaxZeroThreshold: 1,
	})
	millis := NewHistogram(HistogramOpts{
		Name: "millis", Help: "h",
		NativeHistogramBucketFactor:     1.0027,
		NativeHistogramMaxBucketNumber:  12,
		NativeHistogramMinResetDuration: time.Hour,
		NativeHistogramMaxZeroThreshold: 1000,
	})
	var secRaw, msRaw []float64
	for range 300 {
		// Mostly sub-second latencies with a slow-traffic tail.
		v := rng.Float64() * 0.9
		if rng.Intn(6) == 0 {
			v += rng.Float64() * 20
		}
		seconds.Observe(v)
		millis.Observe(v * 1000)
		secRaw = append(secRaw, v)
		msRaw = append(msRaw, v*1000)
	}
	assertMetricMatchesRaw(t, seconds, secRaw)
	assertMetricMatchesRaw(t, millis, msRaw)
}
