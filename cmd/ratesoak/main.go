// Command ratesoak drives a limiter the way our API gateway does and prints
// what actually gets through.
//
//	go run ./cmd/ratesoak            # both scenarios
//	go run ./cmd/ratesoak -mode soak # many concurrent clients, some slow
//	go run ./cmd/ratesoak -mode burst
package main

import (
	"flag"
	"fmt"
	"math/rand"
	"net/http"
	"net/http/httptest"
	"runtime"
	"strconv"
	"sync"
	"sync/atomic"
	"time"

	"github.com/go-chi/httprate"
)

type slowWriter struct {
	h     http.Header
	delay time.Duration
}

func (s *slowWriter) Header() http.Header {
	if s.delay > 0 {
		d := s.delay
		s.delay = 0
		time.Sleep(d)
	}
	return s.h
}
func (s *slowWriter) Write(b []byte) (int, error) { return len(b), nil }
func (s *slowWriter) WriteHeader(int)             {}

func soak(limit int, window time.Duration, workers int, dur time.Duration, slowFrac float64) {
	rl := httprate.NewRateLimiter(limit, window)
	var admitted, total atomic.Int64
	var wg sync.WaitGroup
	start := time.Now()
	stop := start.Add(dur)
	for g := 0; g < workers; g++ {
		wg.Add(1)
		go func(g int) {
			defer wg.Done()
			rng := rand.New(rand.NewSource(int64(g)))
			req := httptest.NewRequest("GET", "/api", nil)
			for time.Now().Before(stop) {
				w := &slowWriter{h: http.Header{}}
				if rng.Float64() < slowFrac {
					w.delay = time.Duration(rng.Int63n(int64(window / 2)))
				}
				total.Add(1)
				if !rl.OnLimit(w, req, "tenant-42") {
					admitted.Add(1)
				}
				time.Sleep(time.Duration(rng.Int63n(int64(200 * time.Microsecond))))
			}
		}(g)
	}
	wg.Wait()
	el := time.Since(start)
	nominal := float64(limit) * float64(el) / float64(window)
	fmt.Printf("soak: limit=%d per %v, %d workers, %.0f%% slow writers, %v\n", limit, window, workers, slowFrac*100, el.Round(time.Millisecond))
	fmt.Printf("  requests=%d admitted=%d  configured≈%.0f  admitted/configured=%.3f\n",
		total.Load(), admitted.Load(), nominal, float64(admitted.Load())/nominal)
}

func heapMiB() float64 {
	runtime.GC()
	runtime.GC()
	var m runtime.MemStats
	runtime.ReadMemStats(&m)
	return float64(m.HeapInuse) / (1 << 20)
}

func burst(window time.Duration, keys int) {
	rl := httprate.NewRateLimiter(100, window)
	w := &slowWriter{h: http.Header{}}
	req := httptest.NewRequest("GET", "/api", nil)
	names := make([]string, keys)
	for i := range names {
		names[i] = "10." + strconv.Itoa(i>>16) + "." + strconv.Itoa((i>>8)&255) + "." + strconv.Itoa(i&255)
	}
	base := heapMiB()
	fmt.Printf("burst: window=%v, heap before=%.1f MiB\n", window, base)
	for _, k := range names {
		rl.OnLimit(w, req, k)
	}
	fmt.Printf("  after %d distinct clients in one window: heap=%.1f MiB\n", keys, heapMiB())
	for i := 1; i <= 5; i++ {
		time.Sleep(window)
		for j := 0; j < 200; j++ {
			rl.OnLimit(w, req, names[j])
		}
		fmt.Printf("  window +%d, 200 clients: heap=%.1f MiB\n", i, heapMiB())
	}
	runtime.KeepAlive(rl)
	runtime.KeepAlive(names)
}

func main() {
	mode := flag.String("mode", "all", "soak | burst | all")
	flag.Parse()
	if *mode == "soak" || *mode == "all" {
		soak(50, 50*time.Millisecond, 64, 2*time.Second, 0.02)
	}
	if *mode == "burst" || *mode == "all" {
		burst(200*time.Millisecond, 300000)
	}
}
