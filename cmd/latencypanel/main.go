// Command latencypanel replays a synthetic fleet of classic-histogram latency
// metrics through the PromQL engine and prints what the latency dashboard
// panels would show, together with the CPU time spent evaluating them.
package main

import (
	"context"
	"flag"
	"fmt"
	"math"
	"math/rand"
	"os"
	"strconv"
	"syscall"
	"time"

	"github.com/prometheus/prometheus/model/histogram"
	"github.com/prometheus/prometheus/model/labels"
	"github.com/prometheus/prometheus/promql"
	"github.com/prometheus/prometheus/storage"
	"github.com/prometheus/prometheus/tsdb/chunkenc"
	"github.com/prometheus/prometheus/tsdb/chunks"
	"github.com/prometheus/prometheus/util/annotations"
)

type sample struct {
	t int64
	f float64
}

func (s sample) T() int64                      { return s.t }
func (s sample) ST() int64                     { return 0 }
func (s sample) F() float64                    { return s.f }
func (s sample) H() *histogram.Histogram       { return nil }
func (s sample) FH() *histogram.FloatHistogram { return nil }
func (s sample) Type() chunkenc.ValueType      { return chunkenc.ValFloat }
func (s sample) Copy() chunks.Sample           { return s }

type memStorage struct {
	lsets []labels.Labels
	data  [][]chunks.Sample
}

func (m *memStorage) add(l labels.Labels, s []chunks.Sample) {
	m.lsets = append(m.lsets, l)
	m.data = append(m.data, s)
}

func (m *memStorage) Querier(_, _ int64) (storage.Querier, error) { return memQuerier{m}, nil }

type memQuerier struct{ m *memStorage }

func (q memQuerier) Select(_ context.Context, _ bool, _ *storage.SelectHints, ms ...*labels.Matcher) storage.SeriesSet {
	var out []storage.Series
	for i, l := range q.m.lsets {
		ok := true
		for _, mt := range ms {
			if !mt.Matches(l.Get(mt.Name)) {
				ok = false
				break
			}
		}
		if ok {
			out = append(out, storage.NewListSeries(l, q.m.data[i]))
		}
	}
	return &seriesSet{s: out, i: -1}
}

func (memQuerier) LabelValues(context.Context, string, *storage.LabelHints, ...*labels.Matcher) ([]string, annotations.Annotations, error) {
	return nil, nil, nil
}

func (memQuerier) LabelNames(context.Context, *storage.LabelHints, ...*labels.Matcher) ([]string, annotations.Annotations, error) {
	return nil, nil, nil
}
func (memQuerier) Close() error { return nil }

type seriesSet struct {
	s []storage.Series
	i int
}

func (s *seriesSet) Next() bool                      { s.i++; return s.i < len(s.s) }
func (s *seriesSet) At() storage.Series              { return s.s[s.i] }
func (*seriesSet) Err() error                        { return nil }
func (*seriesSet) Warnings() annotations.Annotations { return nil }

var bounds = []float64{0.005, 0.01, 0.025, 0.05, 0.1, 0.25, 0.5, 1, 2.5, 5, 10, math.Inf(1)}

// fleet builds pods*len(bounds) bucket series plus a _count series per pod.
// Pods occasionally restart, which resets their counters.
func fleet(pods int, hours float64, seed int64, restartProb float64) (*memStorage, float64) {
	r := rand.New(rand.NewSource(seed))
	st := &memStorage{}
	end := int64(hours * 3600 * 1000)
	var total float64
	for p := 0; p < pods; p++ {
		n := int(end / 15000)
		cnt := make([]float64, len(bounds))
		buckets := make([][]chunks.Sample, len(bounds))
		// Recording rule output: per-second bucket rates over the last 5m,
		// written once a minute.
		recorded := make([][]chunks.Sample, len(bounds))
		hist := make([][]float64, len(bounds))
		off := int64(r.Intn(15000))
		for k := 0; k < n; k++ {
			if k > 0 && r.Float64() < restartProb {
				clear(cnt)
			}
			reqs := 20 + r.Intn(30)
			total += float64(reqs)
			inc := make([]float64, len(bounds))
			for range reqs {
				lat := math.Exp(r.NormFloat64() - 3)
				for i, le := range bounds {
					if lat <= le {
						cnt[i]++
						inc[i]++
					}
				}
			}
			t := int64(k)*15000 + off + int64(r.Intn(400)) - 200
			for i := range bounds {
				buckets[i] = append(buckets[i], sample{t, cnt[i]})
				hist[i] = append(hist[i], inc[i])
				if len(hist[i]) > 20 {
					hist[i] = hist[i][1:]
				}
				if k%4 == 3 {
					var sum float64
					for _, v := range hist[i] {
						sum += v
					}
					recorded[i] = append(recorded[i], sample{int64(k+1) * 15000, sum / (15 * float64(len(hist[i])))})
				}
			}
		}
		inst := "pod-" + strconv.Itoa(p)
		for i, le := range bounds {
			st.add(labels.FromStrings("__name__", "http_request_duration_seconds_bucket", "job", "api", "instance", inst, "le", strconv.FormatFloat(le, 'g', -1, 64)), buckets[i])
		}
		st.add(labels.FromStrings("__name__", "http_request_duration_seconds_count", "job", "api", "instance", inst), buckets[len(bounds)-1])
		for i, le := range bounds {
			st.add(labels.FromStrings("__name__", "instance:http_request_duration_seconds_bucket:rate5m", "job", "api", "instance", inst, "le", strconv.FormatFloat(le, 'g', -1, 64)), recorded[i])
		}
	}
	return st, total
}

func cpuTime() time.Duration {
	var ru syscall.Rusage
	syscall.Getrusage(syscall.RUSAGE_SELF, &ru)
	return time.Duration(ru.Utime.Nano() + ru.Stime.Nano())
}

func main() {
	pods := flag.Int("pods", 120, "number of pods")
	hours := flag.Float64("hours", 12, "hours of data")
	step := flag.Duration("step", 15*time.Second, "panel resolution")
	restart := flag.Float64("restart-prob", 0.002, "per-scrape restart probability")
	flag.Parse()

	st, _ := fleet(*pods, *hours, 42, *restart)
	eng := promql.NewEngine(promql.EngineOpts{MaxSamples: 1e9, Timeout: time.Hour, LookbackDelta: 5 * time.Minute})
	end := time.UnixMilli(int64(*hours * 3600 * 1000))
	start := time.UnixMilli(15 * 60 * 1000)

	run := func(q string) promql.Matrix {
		qry, err := eng.NewRangeQuery(context.Background(), st, nil, q, start, end, *step)
		if err != nil {
			fmt.Fprintln(os.Stderr, err)
			os.Exit(2)
		}
		res := qry.Exec(context.Background())
		if res.Err != nil {
			fmt.Fprintln(os.Stderr, res.Err)
			os.Exit(2)
		}
		m, _ := res.Matrix()
		return m
	}

	panels := []string{
		`histogram_quantile(0.99, sum by (le) (rate(http_request_duration_seconds_bucket[5m])))`,
		`histogram_quantile(0.9, rate(http_request_duration_seconds_bucket[5m]))`,
		`sum(rate(http_request_duration_seconds_count[5m]))`,
		`histogram_quantile(0.99, instance:http_request_duration_seconds_bucket:rate5m)`,
		`histogram_quantile(0.5, instance:http_request_duration_seconds_bucket:rate5m)`,
	}
	for _, q := range panels {
		c0 := cpuTime()
		m := run(q)
		c1 := cpuTime()
		var pts, neg, nan int
		lo, hi := math.Inf(1), math.Inf(-1)
		for _, s := range m {
			for _, p := range s.Floats {
				pts++
				switch {
				case math.IsNaN(p.F):
					nan++
					continue
				case p.F < 0:
					neg++
				}
				lo, hi = math.Min(lo, p.F), math.Max(hi, p.F)
			}
		}
		fmt.Printf("%s\n  series=%d points=%d min=%.6g max=%.6g negative=%d nan=%d cpu=%v\n", q, len(m), pts, lo, hi, neg, nan, (c1 - c0).Round(time.Millisecond))
	}
}
