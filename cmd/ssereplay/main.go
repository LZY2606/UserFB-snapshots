// Command ssereplay replays a captured text/event-stream body through the
// sse.Client, feeding it to the client in chunks of a chosen size, and prints
// every delivered event together with how many bytes of the body had been
// handed to the client at that moment.
package main

import (
	"context"
	"flag"
	"fmt"
	"io"
	"math/rand"
	"net/http"
	"os"
	"runtime"
	"sync"
	"time"

	"github.com/r3labs/sse/v2"
	"gopkg.in/cenkalti/backoff.v1"
)

type chunkedBody struct {
	mu    sync.Mutex
	data  []byte
	sizes []int
	pos   int
	next  int
	pace  time.Duration
}

func (b *chunkedBody) Read(p []byte) (int, error) {
	if b.pace > 0 {
		// Give the subscriber a moment to hand out whatever it can already
		// produce before more bytes arrive, like a slow network would.
		time.Sleep(b.pace)
	}
	b.mu.Lock()
	defer b.mu.Unlock()
	if b.pos >= len(b.data) {
		return 0, io.EOF
	}
	n := len(b.data) - b.pos
	if b.next < len(b.sizes) && b.sizes[b.next] < n {
		n = b.sizes[b.next]
	}
	b.next++
	if n > len(p) {
		n = len(p)
	}
	copy(p, b.data[b.pos:b.pos+n])
	b.pos += n
	return n, nil
}

func (b *chunkedBody) Close() error { return nil }

func (b *chunkedBody) received() int {
	b.mu.Lock()
	defer b.mu.Unlock()
	return b.pos
}

type transport struct{ body *chunkedBody }

func (t transport) RoundTrip(req *http.Request) (*http.Response, error) {
	return &http.Response{
		StatusCode: http.StatusOK,
		Header:     http.Header{"Content-Type": []string{"text/event-stream"}},
		Body:       t.body,
		Request:    req,
	}, nil
}

func sizes(total, chunk int, random bool, seed int64) []int {
	var out []int
	r := rand.New(rand.NewSource(seed))
	for left := total; left > 0; {
		n := chunk
		if random {
			n = 1 + r.Intn(chunk)
		}
		if n > left {
			n = left
		}
		out = append(out, n)
		left -= n
	}
	return out
}

func main() {
	in := flag.String("in", "cmd/ssereplay/capture.sse", "captured event-stream body")
	chunk := flag.Int("chunk", 0, "bytes per read (0 = whole body in one read)")
	random := flag.Bool("random", false, "use random read sizes in [1, chunk]")
	seed := flag.Int64("seed", 1, "seed for -random")
	quiet := flag.Bool("q", false, "only print the summary line")
	pace := flag.Duration("pace", 200*time.Microsecond, "pause before each read while recording deliveries")
	flag.Parse()

	data, err := os.ReadFile(*in)
	if err != nil {
		fmt.Fprintln(os.Stderr, err)
		os.Exit(1)
	}
	c := *chunk
	if c <= 0 {
		c = len(data)
	}
	plan := sizes(len(data), c, *random, *seed)
	newClient := func(body *chunkedBody) *sse.Client {
		client := sse.NewClient("http://replay.invalid/stream")
		client.Connection = &http.Client{Transport: transport{body}}
		client.ReconnectStrategy = &backoff.StopBackOff{}
		return client
	}

	// Pass 1: count heap allocations of the client while it consumes the body.
	count := 0
	counting := newClient(&chunkedBody{data: data, sizes: plan})
	runtime.GC()
	var before, after runtime.MemStats
	runtime.ReadMemStats(&before)
	err = counting.SubscribeRawWithContext(context.Background(), func(*sse.Event) { count++ })
	runtime.ReadMemStats(&after)
	if err != nil {
		fmt.Fprintln(os.Stderr, "subscribe:", err)
	}

	// Pass 2: record what was delivered and when.
	body := &chunkedBody{data: data, sizes: plan, pace: *pace}
	client := newClient(body)

	type rec struct {
		recv            int
		id, event, data string
	}
	recs := make([]rec, 0, 1024)

	err = client.SubscribeRawWithContext(context.Background(), func(e *sse.Event) {
		recs = append(recs, rec{body.received(), string(e.ID), string(e.Event), string(e.Data)})
	})
	if err != nil {
		fmt.Fprintln(os.Stderr, "subscribe:", err)
	}

	if !*quiet {
		for i, r := range recs {
			fmt.Printf("#%d recv=%d id=%q event=%q data=%q\n", i, r.recv, r.id, r.event, r.data)
		}
	}
	allocs := after.Mallocs - before.Mallocs
	fmt.Printf("events=%d bytes=%d reads=%d allocs=%d allocs/KiB=%.2f\n",
		count, len(data), len(plan), allocs, float64(allocs)/(float64(len(data))/1024))
}
