// Command octetreplay replays an octet counting (RFC 6587) syslog capture
// through the octetcounting parser, delivering it to the parser in chunks the
// way a TCP connection would, and compares the results with a single read of
// the whole capture.
//
//	go run ./cmd/octetreplay -chunk 1 octetcounting/testdata/octet_sample.log
//	go run ./cmd/octetreplay -rand 1-64 -seed 3 octetcounting/testdata/octet_sample.log
package main

import (
	"bytes"
	"flag"
	"fmt"
	"io"
	"math/rand"
	"os"
	"reflect"
	"runtime"

	syslog "github.com/influxdata/go-syslog/v3"
	"github.com/influxdata/go-syslog/v3/octetcounting"
	"github.com/influxdata/go-syslog/v3/rfc5424"
)

// chunked delivers data in chunks whose sizes are chosen by next.
type chunked struct {
	data []byte
	next func() int
}

func (c *chunked) Read(p []byte) (int, error) {
	if len(c.data) == 0 {
		return 0, io.EOF
	}
	n := c.next()
	if n > len(p) {
		n = len(p)
	}
	if n > len(c.data) {
		n = len(c.data)
	}
	copy(p, c.data[:n])
	c.data = c.data[n:]
	return n, nil
}

func parse(data []byte, next func() int, max int, strict bool) ([]*syslog.Result, uint64, uint64) {
	var res []*syslog.Result
	opts := []syslog.ParserOption{
		syslog.WithListener(func(r *syslog.Result) { res = append(res, r) }),
		syslog.WithMaxMessageLength(max),
	}
	if !strict {
		opts = append(opts, syslog.WithBestEffort())
	}
	p := octetcounting.NewParser(opts...)
	var r io.Reader = bytes.NewReader(data)
	if next != nil {
		r = &chunked{data: data, next: next}
	}
	var m0, m1 runtime.MemStats
	runtime.ReadMemStats(&m0)
	p.Parse(r)
	runtime.ReadMemStats(&m1)
	return res, m1.Mallocs - m0.Mallocs, m1.TotalAlloc - m0.TotalAlloc
}

func describe(r *syslog.Result) string {
	s := ""
	if r.Message != nil {
		if m, ok := r.Message.(*rfc5424.SyslogMessage); ok && m.Message != nil {
			s = *m.Message
			if len(s) > 40 {
				s = s[:40] + "..."
			}
		}
	}
	if r.Error != nil {
		return fmt.Sprintf("message %q, error %q", s, r.Error.Error())
	}
	return fmt.Sprintf("message %q", s)
}

func main() {
	chunk := flag.Int("chunk", 0, "deliver the capture in chunks of this size (0: whole reads)")
	rnd := flag.String("rand", "", "deliver the capture in chunks of random size in this range, e.g. 1-64")
	seed := flag.Int64("seed", 1, "seed for -rand")
	max := flag.Int("max", 8192, "maximum message length")
	strict := flag.Bool("strict", false, "disable best effort mode")
	flag.Parse()
	if flag.NArg() != 1 {
		fmt.Fprintln(os.Stderr, "usage: octetreplay [flags] capture")
		os.Exit(2)
	}
	data, err := os.ReadFile(flag.Arg(0))
	if err != nil {
		fmt.Fprintln(os.Stderr, err)
		os.Exit(1)
	}

	var next func() int
	switch {
	case *rnd != "":
		var lo, hi int
		if _, err := fmt.Sscanf(*rnd, "%d-%d", &lo, &hi); err != nil || lo < 1 || hi < lo {
			fmt.Fprintln(os.Stderr, "bad -rand range")
			os.Exit(2)
		}
		r := rand.New(rand.NewSource(*seed))
		next = func() int { return lo + r.Intn(hi-lo+1) }
	case *chunk > 0:
		n := *chunk
		next = func() int { return n }
	}

	whole, _, _ := parse(data, nil, *max, *strict)
	got, mallocs, bytesAlloc := parse(data, next, *max, *strict)

	errs := 0
	for _, r := range got {
		if r.Error != nil {
			errs++
		}
	}
	fmt.Printf("input: %d bytes\n", len(data))
	fmt.Printf("results: %d (%d with error), whole read: %d\n", len(got), errs, len(whole))
	for i := 0; i < len(got) || i < len(whole); i++ {
		if i >= len(got) || i >= len(whole) || !reflect.DeepEqual(got[i], whole[i]) {
			fmt.Printf("first difference with the whole read at result #%d\n", i)
			if i < len(whole) {
				fmt.Printf("  whole read: %s\n", describe(whole[i]))
			}
			if i < len(got) {
				fmt.Printf("  this run:   %s\n", describe(got[i]))
			}
			break
		}
	}

	// Allocations of the RFC 5424 parsing alone, for the same messages
	m := rfc5424.NewMachine(rfc5424.WithBestEffort())
	var msgs [][]byte
	for i := 0; i < len(data); {
		j := bytes.IndexByte(data[i:], ' ')
		var l int
		if j < 0 {
			break
		}
		if _, err := fmt.Sscanf(string(data[i:i+j]), "%d", &l); err != nil || i+j+1+l > len(data) {
			break
		}
		msgs = append(msgs, data[i+j+1:i+j+1+l])
		i += j + 1 + l
	}
	var m0, m1 runtime.MemStats
	runtime.ReadMemStats(&m0)
	for _, msg := range msgs {
		m.Parse(msg)
	}
	runtime.ReadMemStats(&m1)
	if len(got) > 0 && len(msgs) > 0 {
		fmt.Printf("parser: %.2f allocs/result, %.0f B/result\n", float64(mallocs)/float64(len(got)), float64(bytesAlloc)/float64(len(got)))
		fmt.Printf("rfc5424 only: %.2f allocs/message, %.0f B/message\n", float64(m1.Mallocs-m0.Mallocs)/float64(len(msgs)), float64(m1.TotalAlloc-m0.TotalAlloc)/float64(len(msgs)))
	}
}
