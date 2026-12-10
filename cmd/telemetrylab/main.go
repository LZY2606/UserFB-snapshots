// Command telemetrylab replays synthetic request-latency logs through the
// library the same way our services do, and prints what the in-memory sink
// and the statsite exporter report next to a recount from the raw log.
package main

import (
	"bufio"
	"fmt"
	"math"
	"math/rand"
	"net"
	"os"
	"strconv"
	"strings"
	"testing"
	"time"

	metrics "github.com/hashicorp/go-metrics"
)

type stream struct {
	name   string
	unit   string
	center float64
	spread float64
	n      int
}

func gen(r *rand.Rand, s stream) []float32 {
	out := make([]float32, s.n)
	for i := range out {
		out[i] = float32(s.center + s.spread*r.NormFloat64())
	}
	return out
}

func recount(vals []float32) (mean, sd float64) {
	var sum float64
	for _, v := range vals {
		sum += float64(v)
	}
	mean = sum / float64(len(vals))
	var ss float64
	for _, v := range vals {
		d := float64(v) - mean
		ss += d * d
	}
	return mean, math.Sqrt(ss / float64(len(vals)-1))
}

func newMetrics(sink metrics.MetricSink) *metrics.Metrics {
	cfg := metrics.DefaultConfig("edge-api")
	cfg.EnableRuntimeMetrics = false
	cfg.HostName = "edge-07"
	cfg.EnableHostname = false
	cfg.EnableHostnameLabel = true
	cfg.EnableServiceLabel = true
	m, err := metrics.New(cfg, sink)
	if err != nil {
		panic(err)
	}
	return m
}

func inmemReplay() {
	fmt.Println("== in-memory sink vs raw log recount ==")
	r := rand.New(rand.NewSource(20261209))
	streams := []stream{
		{"kv.read", "ms", 3.2, 0.9, 20000},
		{"catalog.longpoll", "ms", 30000, 0.05, 100000},
		{"catalog.longpoll", "s", 30, 0.00005, 100000},
		{"session.renew", "ms", 2.4e6, 0.5, 100000},
	}
	for _, s := range streams {
		sink := metrics.NewInmemSink(100000*time.Hour, 1000000*time.Hour)
		m := newMetrics(sink)
		vals := gen(r, s)
		labels := []metrics.Label{{Name: "route", Value: s.name}}
		for _, v := range vals {
			m.AddSampleWithLabels([]string{"http", "latency"}, v, labels)
		}
		data := sink.Data()
		var agg *metrics.AggregateSample
		for _, sv := range data[len(data)-1].Samples {
			agg = sv.AggregateSample
		}
		mean, sd := recount(vals)
		fmt.Printf("%-17s unit=%-2s n=%-6d sink mean=%-14.6f stddev=%-12.6g | log mean=%-14.6f stddev=%.6g\n",
			s.name, s.unit, agg.Count, agg.Mean(), agg.Stddev(), mean, sd)
	}
}

func statsiteReplay() {
	fmt.Println("== statsite export, timer kept in seconds ==")
	ln, err := net.Listen("tcp", "127.0.0.1:0")
	if err != nil {
		fmt.Println("listen:", err)
		return
	}
	defer ln.Close()
	got := make(chan []float64, 1)
	go func() {
		conn, err := ln.Accept()
		if err != nil {
			got <- nil
			return
		}
		defer conn.Close()
		_ = conn.SetReadDeadline(time.Now().Add(1500 * time.Millisecond))
		var vals []float64
		sc := bufio.NewScanner(conn)
		for sc.Scan() {
			line := sc.Text()
			c := strings.LastIndexByte(line, ':')
			p := strings.IndexByte(line, '|')
			if c < 0 || p < c {
				continue
			}
			f, err := strconv.ParseFloat(line[c+1:p], 64)
			if err == nil {
				vals = append(vals, f)
			}
		}
		got <- vals
	}()
	sink, err := metrics.NewStatsiteSink(ln.Addr().String())
	if err != nil {
		fmt.Println("statsite:", err)
		return
	}
	r := rand.New(rand.NewSource(7))
	vals := make([]float32, 3000)
	for i := range vals {
		// cache hits: 0.1-300 microseconds, expressed in seconds
		vals[i] = float32(math.Exp(math.Log(1e-7) + r.Float64()*math.Log(3000)))
		sink.AddSampleWithLabels([]string{"cache", "hit"}, vals[i], []metrics.Label{{Name: "tier", Value: "l1"}})
	}
	time.Sleep(400 * time.Millisecond)
	sink.Shutdown()
	exported := <-got
	zeros := 0
	var es float64
	for _, v := range exported {
		if v == 0 {
			zeros++
		}
		es += v
	}
	m, _ := recount(vals)
	if len(exported) == 0 {
		fmt.Println("no lines received")
		return
	}
	fmt.Printf("emitted=%d received=%d zero-valued=%d  exported mean=%.9f s  raw mean=%.9f s\n",
		len(vals), len(exported), zeros, es/float64(len(exported)), m)
}

func allocReport() {
	fmt.Println("== per-sample allocations ==")
	sink := metrics.NewInmemSink(100000*time.Hour, 1000000*time.Hour)
	m := newMetrics(sink)
	key := []string{"http", "latency"}
	labels := []metrics.Label{{Name: "route", Value: "kv.read"}, {Name: "method", Value: "GET"}}
	a := testing.AllocsPerRun(20000, func() { m.AddSampleWithLabels(key, 3.25, labels) })
	c := testing.AllocsPerRun(20000, func() { m.IncrCounterWithLabels(key, 1, labels) })
	fmt.Printf("AddSampleWithLabels allocs/op=%.1f  IncrCounterWithLabels allocs/op=%.1f\n", a, c)
}

func main() {
	inmemReplay()
	statsiteReplay()
	allocReport()
	os.Exit(0)
}
