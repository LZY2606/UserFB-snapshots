// Command asymlab replays captured NTPv5 exchanges through the ntp package
// and compares the reported clock offset against the reference offset that
// was recorded alongside each exchange.
//
// Each capture record holds the client transmit/receive times, the reference
// offset of the server clock and the raw server response (which carries a
// Correction extension field filled in by the transparent-clock switches on
// the lab path).
//
// Usage:
//
//	go run ./cmd/asymlab [capture files...]
package main

import (
	"encoding/binary"
	"errors"
	"flag"
	"fmt"
	"math"
	"net"
	"os"
	"path/filepath"
	"runtime"
	"time"

	"github.com/beevik/ntp"
)

type record struct {
	t1, t4 time.Time
	ref    time.Duration
	resp   []byte
}

func load(path string) ([]record, error) {
	data, err := os.ReadFile(path)
	if err != nil {
		return nil, err
	}
	const magic = "NTPCAP1\n"
	if len(data) < len(magic) || string(data[:len(magic)]) != magic {
		return nil, errors.New("not a capture file")
	}
	data = data[len(magic):]
	var recs []record
	for len(data) > 0 {
		if len(data) < 26 {
			return nil, errors.New("truncated record header")
		}
		n := int(binary.BigEndian.Uint16(data[0:]))
		t1 := int64(binary.BigEndian.Uint64(data[2:]))
		t4 := int64(binary.BigEndian.Uint64(data[10:]))
		ref := int64(binary.BigEndian.Uint64(data[18:]))
		data = data[26:]
		if len(data) < n {
			return nil, errors.New("truncated record body")
		}
		recs = append(recs, record{
			t1:   time.Unix(0, t1).UTC(),
			t4:   time.Unix(0, t4).UTC(),
			ref:  time.Duration(ref),
			resp: data[:n:n],
		})
		data = data[n:]
	}
	return recs, nil
}

// replayConn plays back one recorded response per query. The client cookie
// of the outgoing request is copied into the recorded response.
type replayConn struct {
	rec     *record
	corr    bool
	resp    [2048]byte
	respLen int
	phase   int
}

func (c *replayConn) now() time.Time {
	if c.phase == 0 {
		return c.rec.t1
	}
	return c.rec.t4
}

func (c *replayConn) Write(b []byte) (int, error) {
	if len(b) < 48 {
		return 0, errors.New("short request")
	}
	n := copy(c.resp[:], c.rec.resp)
	copy(c.resp[24:32], b[24:32])
	if !c.corr {
		// Drop the trailing Correction extension field when it was not
		// requested.
		if n >= 48+28 && binary.BigEndian.Uint16(c.resp[n-28:]) == 0xf506 {
			n -= 28
		}
	}
	c.respLen = n
	return len(b), nil
}

func (c *replayConn) Read(b []byte) (int, error) {
	c.phase = 1
	return copy(b, c.resp[:c.respLen]), nil
}

func (c *replayConn) Close() error                       { return nil }
func (c *replayConn) LocalAddr() net.Addr                { return nil }
func (c *replayConn) RemoteAddr() net.Addr               { return nil }
func (c *replayConn) SetDeadline(t time.Time) error      { return nil }
func (c *replayConn) SetReadDeadline(t time.Time) error  { return nil }
func (c *replayConn) SetWriteDeadline(t time.Time) error { return nil }

type stats struct {
	ok, fail   int
	sum, sumsq float64
	firstErr   error
	mallocs    uint64
	bytes      uint64
}

func run(recs []record, corr bool) stats {
	c := &replayConn{corr: corr}
	opt := ntp.QueryOptions{
		Version:           5,
		RequestCorrection: corr,
		GetSystemTime:     c.now,
		Dialer: func(la, ra string) (net.Conn, error) {
			return c, nil
		},
	}

	var st stats
	var m0, m1 runtime.MemStats
	runtime.GC()
	runtime.ReadMemStats(&m0)
	for i := range recs {
		c.rec, c.phase = &recs[i], 0
		r, err := ntp.QueryWithOptions("lab-server:123", opt)
		if err != nil {
			st.fail++
			if st.firstErr == nil {
				st.firstErr = err
			}
			continue
		}
		st.ok++
		d := float64(r.ClockOffset - recs[i].ref)
		st.sum += d
		st.sumsq += d * d
	}
	runtime.ReadMemStats(&m1)
	st.mallocs = m1.Mallocs - m0.Mallocs
	st.bytes = m1.TotalAlloc - m0.TotalAlloc
	return st
}

func (st stats) print(label string, n int) {
	fmt.Printf("  %-16s ok=%-5d err=%-4d", label, st.ok, st.fail)
	if st.ok > 0 {
		mean := st.sum / float64(st.ok)
		sd := math.Sqrt(max(st.sumsq/float64(st.ok)-mean*mean, 0))
		fmt.Printf(" mean(offset-ref)=%+.1fns sd=%.1fns", mean, sd)
	}
	fmt.Printf(" per-query allocs=%.1f bytes=%.0f\n",
		float64(st.mallocs)/float64(n), float64(st.bytes)/float64(n))
	if st.firstErr != nil {
		fmt.Printf("  %-16s first error: %v\n", "", st.firstErr)
	}
}

func main() {
	flag.Parse()
	files := flag.Args()
	if len(files) == 0 {
		dir := filepath.Join("cmd", "asymlab", "testdata")
		files, _ = filepath.Glob(filepath.Join(dir, "*.cap"))
	}
	if len(files) == 0 {
		fmt.Fprintln(os.Stderr, "no capture files")
		os.Exit(2)
	}
	for _, f := range files {
		recs, err := load(f)
		if err != nil {
			fmt.Fprintf(os.Stderr, "%s: %v\n", f, err)
			os.Exit(1)
		}
		fmt.Printf("%s: %d exchanges, first at %s, reference offset %v\n",
			filepath.Base(f), len(recs), recs[0].t1.Format(time.RFC3339Nano), recs[0].ref)
		run(recs, false).print("corrections off", len(recs))
		run(recs, true).print("corrections on", len(recs))
	}
}
