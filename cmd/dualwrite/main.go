// Command dualwrite replays a small, fixed stream of measures through one
// engine that writes to both the Prometheus handler and the OTLP SDK handler,
// then prints what each side ended up exposing so the two can be compared.
//
//	go run ./cmd/dualwrite
package main

import (
	"bufio"
	"bytes"
	"context"
	"fmt"
	"io"
	"log"
	"math"
	"math/rand"
	"net/http"
	"net/http/httptest"
	"os"
	"runtime"
	"sort"
	"strconv"
	"strings"
	"sync"
	"time"

	colmetricpb "go.opentelemetry.io/proto/otlp/collector/metrics/v1"
	commonpb "go.opentelemetry.io/proto/otlp/common/v1"
	metricpb "go.opentelemetry.io/proto/otlp/metrics/v1"
	"google.golang.org/protobuf/proto"

	stats "github.com/segmentio/stats/v5"
	_ "github.com/segmentio/stats/v5/httpstats" // registers the http bucket sets
	"github.com/segmentio/stats/v5/otlp"
	"github.com/segmentio/stats/v5/prometheus"
)

type httpMetrics struct {
	http struct {
		rtt time.Duration `metric:"rtt.seconds" type:"histogram"`
	} `metric:"http"`
}

type collector struct {
	mu   sync.Mutex
	last *colmetricpb.ExportMetricsServiceRequest
}

func (c *collector) ServeHTTP(w http.ResponseWriter, r *http.Request) {
	body, _ := io.ReadAll(r.Body)
	req := &colmetricpb.ExportMetricsServiceRequest{}
	if err := proto.Unmarshal(body, req); err != nil {
		http.Error(w, err.Error(), http.StatusBadRequest)
		return
	}
	c.mu.Lock()
	c.last = req
	c.mu.Unlock()
	w.Header().Set("Content-Type", "application/x-protobuf")
	w.WriteHeader(http.StatusOK)
}

func main() {
	log.SetOutput(io.Discard)
	ctx := context.Background()
	col := &collector{}
	srv := httptest.NewServer(col)
	defer srv.Close()

	oh, err := otlp.NewSDKHandler(ctx, otlp.SDKConfig{
		Protocol:       otlp.ProtocolHTTPProtobuf,
		EndpointURL:    srv.URL + "/v1/metrics",
		ExportInterval: time.Hour,
	})
	if err != nil {
		fmt.Fprintln(os.Stderr, err)
		os.Exit(1)
	}
	ph := &prometheus.Handler{}
	eng := stats.NewEngine("svc", stats.MultiHandler(ph, oh), stats.T("region", "eu"))
	eng.SetBuckets("queue.wait", 5*time.Millisecond, 20*time.Millisecond, 50*time.Millisecond,
		100*time.Millisecond, 250*time.Millisecond, time.Second, math.Inf(+1))

	rng := rand.New(rand.NewSource(7))
	routes := []string{"/a", "/b"}
	for i := 0; i < 4000; i++ {
		route := routes[i%2]
		eng.Incr("jobs.done", stats.T("route", route))
		eng.Add("jobs.weight", float64(rng.Intn(2000))/1000, stats.T("route", route))
		eng.Add("worker.busy", time.Duration(200+rng.Intn(9000))*time.Microsecond, stats.T("route", route))
		rtt := time.Duration(math.Exp(rng.NormFloat64()*0.35+math.Log(0.18)) * float64(time.Second))
		var hm httpMetrics
		hm.http.rtt = rtt
		eng.Report(&hm, stats.T("route", route))
		eng.Observe("queue.wait", rtt/3, stats.T("route", route))
	}
	oh.Flush()

	var text bytes.Buffer
	ph.WriteStats(&text)
	promVals := parseText(text.String())

	fmt.Println("== counters (route=/a)")
	fmt.Printf("%-22s %16s %16s\n", "series", "prometheus", "otlp")
	otlpSums, otlpHists := flatten(col.last)
	for _, c := range [][2]string{
		{"svc_jobs_done_total", "svc.jobs.done"},
		{"svc_jobs_weight_total", "svc.jobs.weight"},
		{"svc_worker_busy_total", "svc.worker.busy"},
	} {
		fmt.Printf("%-22s %16.6g %16.6g\n", c[1], promVals[c[0]+`{region="eu",route="/a"}`], otlpSums[c[1]+"|/a"])
	}

	for _, h := range [][2]string{{"svc_http_rtt_seconds", "svc.http.rtt.seconds"}, {"svc_queue_wait", "svc.queue.wait"}} {
		fmt.Printf("\n== histogram %s (route=/a)\n", h[1])
		pb, pc := promBuckets(promVals, h[0], `region="eu",route="/a"`)
		fmt.Printf("prometheus bounds %v\n", pb)
		fmt.Printf("prometheus p50=%.4gs p99=%.4gs count=%v\n", quantile(pb, pc, 0.5), quantile(pb, pc, 0.99), promVals[h[0]+`_count{region="eu",route="/a"}`])
		if dp := otlpHists[h[1]+"|/a"]; dp != nil {
			cum := make([]float64, len(dp.BucketCounts))
			var acc float64
			for i, c := range dp.BucketCounts {
				acc += float64(c)
				cum[i] = acc
			}
			fmt.Printf("otlp       bounds %v\n", dp.ExplicitBounds)
			fmt.Printf("otlp       p50=%.4gs p99=%.4gs count=%d\n", quantile(dp.ExplicitBounds, cum, 0.5), quantile(dp.ExplicitBounds, cum, 0.99), dp.Count)
		} else {
			fmt.Println("otlp       (series missing)")
		}
	}

	fmt.Println("\n== allocation per HandleMeasures call (one measure, 3 fields, 3 tags)")
	for _, side := range []struct {
		name string
		h    stats.Handler
	}{{"prometheus", &prometheus.Handler{}}, {"otlp", oh}} {
		b, n := allocs(side.h)
		fmt.Printf("%-10s %8.0f B/op %6.1f allocs/op\n", side.name, b, n)
	}
	_ = oh.Shutdown(ctx)
}

func allocs(h stats.Handler) (float64, float64) {
	tags := []stats.Tag{{Name: "host", Value: "h1"}, {Name: "region", Value: "eu"}, {Name: "route", Value: "/a"}}
	m := stats.Measure{Name: "svc.api", Tags: tags, Fields: []stats.Field{
		stats.MakeField("calls", 1, stats.Counter),
		stats.MakeField("bytes", 512, stats.Counter),
		stats.MakeField("latency", 3*time.Millisecond, stats.Histogram),
	}}
	routes := []string{"/a", "/b", "/c", "/d"}
	for i := 0; i < 200; i++ {
		tags[2].Value = routes[i%4]
		h.HandleMeasures(time.Time{}, m)
	}
	const n = 20000
	var before, after runtime.MemStats
	runtime.GC()
	runtime.ReadMemStats(&before)
	for i := 0; i < n; i++ {
		tags[2].Value = routes[i%4]
		h.HandleMeasures(time.Time{}, m)
	}
	runtime.ReadMemStats(&after)
	return float64(after.TotalAlloc-before.TotalAlloc) / n, float64(after.Mallocs-before.Mallocs) / n
}

func flatten(req *colmetricpb.ExportMetricsServiceRequest) (map[string]float64, map[string]*metricpb.HistogramDataPoint) {
	sums := map[string]float64{}
	hists := map[string]*metricpb.HistogramDataPoint{}
	if req == nil {
		return sums, hists
	}
	for _, rm := range req.ResourceMetrics {
		for _, sm := range rm.ScopeMetrics {
			for _, m := range sm.Metrics {
				if s := m.GetSum(); s != nil {
					for _, dp := range s.DataPoints {
						v := dp.GetAsDouble()
						if _, ok := dp.Value.(*metricpb.NumberDataPoint_AsInt); ok {
							v = float64(dp.GetAsInt())
						}
						sums[m.Name+"|"+route(dp.Attributes)] = v
					}
				}
				if hh := m.GetHistogram(); hh != nil {
					for _, dp := range hh.DataPoints {
						hists[m.Name+"|"+route(dp.Attributes)] = dp
					}
				}
			}
		}
	}
	return sums, hists
}

func route(attrs []*commonpb.KeyValue) string {
	for _, kv := range attrs {
		if kv.Key == "route" {
			return kv.Value.GetStringValue()
		}
	}
	return ""
}

func parseText(s string) map[string]float64 {
	out := map[string]float64{}
	sc := bufio.NewScanner(strings.NewReader(s))
	for sc.Scan() {
		line := sc.Text()
		if line == "" || line[0] == '#' {
			continue
		}
		i := strings.LastIndexByte(line, ' ')
		if i < 0 {
			continue
		}
		v, err := strconv.ParseFloat(line[i+1:], 64)
		if err == nil {
			out[line[:i]] = v
		}
	}
	return out
}

func promBuckets(vals map[string]float64, name, labels string) ([]float64, []float64) {
	type b struct{ le, c float64 }
	var bs []b
	prefix := name + "_bucket{"
	for k, v := range vals {
		if !strings.HasPrefix(k, prefix) || !strings.Contains(k, labels) {
			continue
		}
		i := strings.Index(k, `le="`)
		le := k[i+4:]
		le = le[:strings.IndexByte(le, '"')]
		f, _ := strconv.ParseFloat(le, 64)
		bs = append(bs, b{f, v})
	}
	sort.Slice(bs, func(i, j int) bool { return bs[i].le < bs[j].le })
	var bounds, cum []float64
	for _, x := range bs {
		if !math.IsInf(x.le, 1) {
			bounds = append(bounds, x.le)
		}
		cum = append(cum, x.c)
	}
	return bounds, cum
}

// quantile interpolates linearly inside the bucket holding the q-th
// observation, the way histogram_quantile does.
func quantile(bounds, cum []float64, q float64) float64 {
	if len(cum) == 0 || cum[len(cum)-1] == 0 {
		return math.NaN()
	}
	rank := q * cum[len(cum)-1]
	lower, prev := 0.0, 0.0
	for i, c := range cum {
		if c >= rank {
			if i >= len(bounds) {
				return lower
			}
			upper := bounds[i]
			if c == prev {
				return upper
			}
			return lower + (upper-lower)*(rank-prev)/(c-prev)
		}
		prev = c
		if i < len(bounds) {
			lower = bounds[i]
		}
	}
	return lower
}
