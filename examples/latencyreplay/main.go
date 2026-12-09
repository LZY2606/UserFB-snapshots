// Copyright 2026 The Prometheus Authors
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

// A replay of a synthetic request-latency stream into bucket-limited native
// histograms. The same requests are recorded once in seconds and once in
// milliseconds, scraped periodically, and the quantiles derived from the last
// scrape are printed next to the quantiles of the raw samples.
package main

import (
	"flag"
	"fmt"
	"math"
	"math/rand"
	"sort"
	"testing"

	dto "github.com/prometheus/client_model/go"

	"github.com/prometheus/client_golang/prometheus"
)

func quantile(h *dto.Histogram, q float64) float64 {
	type b struct{ lo, hi, n float64 }
	var bs []b
	base := math.Exp2(math.Exp2(-float64(h.GetSchema())))
	add := func(spans []*dto.BucketSpan, deltas []int64, sign float64) {
		idx, cnt, d := int32(0), int64(0), 0
		for _, sp := range spans {
			idx += sp.GetOffset()
			for j := uint32(0); j < sp.GetLength(); j++ {
				cnt += deltas[d]
				d++
				hi := math.Pow(base, float64(idx))
				lo := hi / base
				if sign < 0 {
					lo, hi = -hi, -lo
				}
				bs = append(bs, b{lo, hi, float64(cnt)})
				idx++
			}
		}
	}
	add(h.GetNegativeSpan(), h.GetNegativeDelta(), -1)
	add(h.GetPositiveSpan(), h.GetPositiveDelta(), 1)
	zt := h.GetZeroThreshold()
	bs = append(bs, b{-zt, zt, float64(h.GetZeroCount())})
	sort.Slice(bs, func(i, j int) bool { return bs[i].hi < bs[j].hi })
	rank := q * float64(h.GetSampleCount())
	acc := 0.0
	for _, x := range bs {
		if acc+x.n >= rank && x.n > 0 {
			f := (rank - acc) / x.n
			if x.lo > 0 {
				return x.lo * math.Pow(x.hi/x.lo, f)
			}
			return x.lo + (x.hi-x.lo)*f
		}
		acc += x.n
	}
	return math.NaN()
}

func main() {
	n := flag.Int("n", 60000, "number of requests")
	every := flag.Int("scrape-every", 1000, "scrape after this many requests")
	maxBuckets := flag.Uint("max-buckets", 100, "NativeHistogramMaxBucketNumber")
	seed := flag.Int64("seed", 7, "random seed")
	flag.Parse()

	r := rand.New(rand.NewSource(*seed))
	lat := make([]float64, *n)
	for i := range lat {
		// Quiet traffic first; the last quarter is a slow period with a
		// much wider spread.
		sigma := 0.25
		if i >= *n*3/4 {
			sigma = 1.1
		}
		lat[i] = 0.025 * math.Exp(sigma*r.NormFloat64())
	}
	sorted := append([]float64(nil), lat...)
	sort.Float64s(sorted)

	for _, unit := range []struct {
		name  string
		scale float64
	}{{"seconds", 1}, {"milliseconds", 1000}} {
		h := prometheus.NewHistogram(prometheus.HistogramOpts{
			Name:                           "request_duration_" + unit.name,
			Help:                           "Request latency.",
			NativeHistogramBucketFactor:    1.0027,
			NativeHistogramMaxBucketNumber: uint32(*maxBuckets),
		})
		var last dto.Metric
		for i, v := range lat {
			h.Observe(v * unit.scale)
			if (i+1)%*every == 0 {
				last.Reset()
				if err := h.(prometheus.Metric).Write(&last); err != nil {
					panic(err)
				}
			}
		}
		last.Reset()
		if err := h.(prometheus.Metric).Write(&last); err != nil {
			panic(err)
		}
		allocs := testing.AllocsPerRun(200, func() {
			var m dto.Metric
			_ = h.(prometheus.Metric).Write(&m)
		})
		hist := last.GetHistogram()
		nb := 0
		for _, sp := range hist.GetPositiveSpan() {
			nb += int(sp.GetLength())
		}
		fmt.Printf("%-12s schema=%d spans=%d buckets=%d count=%d allocs/scrape=%.0f\n",
			unit.name, hist.GetSchema(), len(hist.GetPositiveSpan()), nb, hist.GetSampleCount(), allocs)
		for _, q := range []float64{0.5, 0.9, 0.99} {
			raw := sorted[int(q*float64(len(sorted)-1))] * unit.scale
			est := quantile(hist, q)
			fmt.Printf("  p%-4g raw=%-12.6g scraped=%-12.6g rel=%+.2f%%\n", q*100, raw, est, 100*(est/raw-1))
		}
	}
}
