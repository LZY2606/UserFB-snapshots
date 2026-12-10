package prometheus

// Regression tests for the native-histogram bucket accounting fix: after
// schema reduction (bucket-width halving) or zero-bucket widening, every
// exported bucket must equal a fresh bucketing of all observations under
// the schema and zero threshold reported by that scrape. In particular,
// the key-halving merge has to map negative bucket keys (observations with
// absolute value below 1, as produced by second-scaled latencies) correctly.

import (
	"math"
	"math/rand"
	"testing"

	dto "github.com/prometheus/client_model/go"
)

// nhcDecode reconstructs absolute key -> population from the span/delta
// encoding. The delta cumulative count is one stream across all spans;
// span offsets only reposition the key cursor.
func nhcDecode(spans []*dto.BucketSpan, deltas []int64) map[int]int64 {
	out := map[int]int64{}
	d := 0
	pos := 0
	var cnt int64
	for _, sp := range spans {
		start := pos + int(sp.GetOffset())
		for j := uint32(0); j < sp.GetLength(); j++ {
			cnt += deltas[d]
			d++
			key := start + int(j)
			if cnt != 0 {
				out[key] = cnt
			} else {
				delete(out, key)
			}
		}
		pos = start + int(sp.GetLength())
	}
	return out
}

// nhcKey returns the key of the reported-schema bucket whose upper bound
// getLe(key, schema) is the smallest boundary >= x. It is an independent
// oracle from the key formula used by Observe.
func nhcKey(x float64, schema int32) int {
	lo, hi := -1<<18, 1<<18
	for lo < hi {
		mid := lo + (hi-lo)/2
		if getLe(mid, schema) >= x {
			hi = mid
		} else {
			lo = mid + 1
		}
	}
	return lo
}

func nhcAssertInvariant(t *testing.T, h Histogram, raw []float64, where string) {
	t.Helper()
	m := &dto.Metric{}
	if err := h.Write(m); err != nil {
		t.Fatalf("%s: Write: %v", where, err)
	}
	his := m.GetHistogram()
	schema := his.GetSchema()
	zt := his.GetZeroThreshold()

	wantPos := map[int]int64{}
	wantNeg := map[int]int64{}
	var wantZero uint64
	for _, v := range raw {
		if math.IsNaN(v) {
			continue
		}
		switch {
		case v > zt:
			wantPos[nhcKey(math.Abs(v), schema)]++
		case v < -zt:
			wantNeg[nhcKey(math.Abs(v), schema)]++
		default:
			wantZero++
		}
	}

	gotPos := nhcDecode(his.GetPositiveSpan(), his.GetPositiveDelta())
	gotNeg := nhcDecode(his.GetNegativeSpan(), his.GetNegativeDelta())
	if !nhcMapsEqual(gotPos, wantPos) {
		t.Fatalf("%s: positive buckets differ at schema=%d zt=%v\n got=%v\nwant=%v",
			where, schema, zt, gotPos, wantPos)
	}
	if !nhcMapsEqual(gotNeg, wantNeg) {
		t.Fatalf("%s: negative buckets differ at schema=%d zt=%v\n got=%v\nwant=%v",
			where, schema, zt, gotNeg, wantNeg)
	}
	if got := his.GetZeroCount(); got != wantZero {
		t.Fatalf("%s: zero count got %d want %d (schema=%d zt=%v)", where, got, wantZero, schema, zt)
	}
	if got := his.GetSampleCount(); got != uint64(len(raw)) {
		t.Fatalf("%s: sample count got %d want %d", where, got, len(raw))
	}
}

func nhcMapsEqual(a, b map[int]int64) bool {
	if len(a) != len(b) {
		return false
	}
	for k, v := range a {
		if b[k] != v {
			return false
		}
	}
	return true
}

// TestTaskNativeHistogramRebucketInvariant reproduces the incident setup
// from examples/latencyreplay: factor 1.0027 (initial schema 8), a ~100
// bucket cap, second-scaled latencies with a slow tail. The seconds copy
// uses negative bucket keys for the sub-1 observations, which is exactly
// where the truncated key-halving merge corrupted counts.
func TestTaskNativeHistogramRebucketInvariant(t *testing.T) {
	r := rand.New(rand.NewSource(7))
	n := 12000
	lat := make([]float64, n)
	for i := range lat {
		sigma := 0.25
		if i >= n*3/4 {
			sigma = 1.1
		}
		lat[i] = 0.025 * math.Exp(sigma*r.NormFloat64())
	}

	for _, scale := range []float64{1, 1000} {
		h := NewHistogram(HistogramOpts{
			Name:                           "task_rebucket",
			Help:                           "regression",
			NativeHistogramBucketFactor:    1.0027,
			NativeHistogramMaxBucketNumber: 100,
		})
		observed := make([]float64, 0, n)
		for i, v := range lat {
			sv := v * scale
			h.Observe(sv)
			observed = append(observed, sv)
			if (i+1)%2000 == 0 {
				nhcAssertInvariant(t, h, observed, scaleName(scale)+"@"+itoaNH(i+1))
			}
		}
		nhcAssertInvariant(t, h, observed, scaleName(scale)+"@final")
	}
}

// TestTaskNativeHistogramRebucketRandomized sweeps factors, bucket caps,
// zero-threshold limits, signs and observation scales, checking the
// invariant at the end of each run.
func TestTaskNativeHistogramRebucketRandomized(t *testing.T) {
	factors := []float64{1.0027, 1.05, 1.2, 2, 4, 17}
	maxZero := []float64{0, 1e-6, 0.125, 1, 8}
	for seed := int64(1); seed <= 5; seed++ {
		r := rand.New(rand.NewSource(100 + seed))
		h := NewHistogram(HistogramOpts{
			Name:                            "task_rebucket_rand",
			Help:                            "regression",
			NativeHistogramBucketFactor:     factors[r.Intn(len(factors))],
			NativeHistogramMaxBucketNumber:  uint32(1 + r.Intn(120)),
			NativeHistogramMaxZeroThreshold: maxZero[r.Intn(len(maxZero))],
		})
		n := 1500
		observed := make([]float64, 0, n)
		for i := 0; i < n; i++ {
			var v float64
			switch r.Intn(4) {
			case 0:
				v = 0
			case 1:
				v = math.Pow(2, float64(r.Intn(30)-15))
			case 2:
				v = getLe(r.Intn(80)-40, int32(8-r.Intn(13)))
			default:
				v = math.Pow(10, -7+r.Float64()*12)
			}
			if r.Intn(2) == 0 {
				v = -v
			}
			h.Observe(v)
			observed = append(observed, v)
		}
		nhcAssertInvariant(t, h, observed, "rand"+itoaNH(int(seed)))
	}
}

func scaleName(s float64) string {
	if s == 1 {
		return "seconds"
	}
	return "milliseconds"
}

func itoaNH(i int) string {
	if i == 0 {
		return "0"
	}
	neg := i < 0
	if neg {
		i = -i
	}
	var buf [20]byte
	pos := len(buf)
	for i > 0 {
		pos--
		buf[pos] = byte('0' + i%10)
		i /= 10
	}
	if neg {
		pos--
		buf[pos] = '-'
	}
	return string(buf[pos:])
}
