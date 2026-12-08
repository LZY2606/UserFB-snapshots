// Licensed to Elasticsearch B.V. under one or more contributor
// license agreements. See the NOTICE file distributed with
// this work for additional information regarding copyright
// ownership. Elasticsearch B.V. licenses this file to you under
// the Apache License, Version 2.0 (the "License"); you may
// not use this file except in compliance with the License.
// You may obtain a copy of the License at
//
//     http://www.apache.org/licenses/LICENSE-2.0
//
// Unless required by applicable law or agreed to in writing,
// software distributed under the License is distributed on an
// "AS IS" BASIS, WITHOUT WARRANTIES OR CONDITIONS OF ANY
// KIND, either express or implied.  See the License for the
// specific language governing permissions and limitations
// under the License.

// Replays lumberjack v2 traffic against an in-process v2 server.
//
// Two modes:
//
//	tst-replay -mode frames   different shippers lay out the frames of a
//	                          window differently (plain data frames,
//	                          compressed frames, both) and the TCP stream is
//	                          cut into random pieces. Every window must come
//	                          out of the server unchanged and be ACKed with
//	                          its event count.
//	tst-replay -mode allocs   many small compressed windows (one compressed
//	                          frame per window), events kept as raw JSON;
//	                          prints heap allocations per KiB of wire data.
package main

import (
	"bufio"
	"bytes"
	"encoding/binary"
	"encoding/json"
	"flag"
	"fmt"
	"io"
	"math/rand"
	"net"
	"os"
	"reflect"
	"runtime"
	"strings"
	"time"

	"github.com/klauspost/compress/zlib"

	v2 "github.com/elastic/go-lumber/server/v2"
)

func dataFrame(seq uint32, payload []byte) []byte {
	b := []byte{'2', 'J'}
	b = binary.BigEndian.AppendUint32(b, seq)
	b = binary.BigEndian.AppendUint32(b, uint32(len(payload)))
	return append(b, payload...)
}

func compressedFrame(inner []byte, level int) []byte {
	var zb bytes.Buffer
	w, _ := zlib.NewWriterLevel(&zb, level)
	_, _ = w.Write(inner)
	_ = w.Close()
	b := []byte{'2', 'C'}
	b = binary.BigEndian.AppendUint32(b, uint32(zb.Len()))
	return append(b, zb.Bytes()...)
}

func windowFrame(n int) []byte {
	return binary.BigEndian.AppendUint32([]byte{'2', 'W'}, uint32(n))
}

func makeEvent(rng *rand.Rand, seq int) []byte {
	msgs := []string{"GET /index.html 200", "connection reset by peer", "用户登录成功", "disk usage 91%", "retrying in 5s"}
	m := map[string]interface{}{
		"@timestamp": fmt.Sprintf("2026-12-01T10:%02d:%02d.%03dZ", rng.Intn(60), rng.Intn(60), rng.Intn(1000)),
		"seq":        seq,
		"message":    strings.Repeat(msgs[rng.Intn(len(msgs))]+" ", 1+rng.Intn(4)),
		"host":       map[string]interface{}{"name": fmt.Sprintf("web-%02d", rng.Intn(20))},
	}
	b, _ := json.Marshal(m)
	return b
}

// layout describes how the events of one window are put on the wire:
// a list of groups, each either plain data frames ("J<n>") or one
// compressed frame holding n data frames ("C<n>").
func layoutWindow(rng *rand.Rand, frames [][]byte, single bool) ([]byte, string) {
	out := windowFrame(len(frames))
	if single {
		out = append(out, compressedFrame(bytes.Join(frames, nil), 3)...)
		return out, fmt.Sprintf("C%d", len(frames))
	}
	var desc []string
	for i := 0; i < len(frames); {
		g := 1 + rng.Intn(len(frames)-i)
		grp := bytes.Join(frames[i:i+g], nil)
		if rng.Intn(2) == 0 {
			out = append(out, compressedFrame(grp, 1+rng.Intn(9))...)
			desc = append(desc, fmt.Sprintf("C%d", g))
		} else {
			out = append(out, grp...)
			desc = append(desc, fmt.Sprintf("J%d", g))
		}
		i += g
	}
	return out, strings.Join(desc, "+")
}

func listen(opts ...v2.Option) (*v2.Server, string) {
	l, err := net.Listen("tcp", "127.0.0.1:0")
	if err != nil {
		panic(err)
	}
	s, err := v2.NewWithListener(l, opts...)
	if err != nil {
		panic(err)
	}
	return s, l.Addr().String()
}

func frames(n int) {
	srv, addr := listen(v2.Timeout(5 * time.Second))
	defer srv.Close()
	bad := 0
	for c := 0; c < n; c++ {
		rng := rand.New(rand.NewSource(int64(c + 1)))
		count := 2 + rng.Intn(12)
		evs := make([][]byte, count)
		js := make([][]byte, count)
		want := make([]interface{}, count)
		for i := range evs {
			evs[i] = makeEvent(rng, i)
			js[i] = dataFrame(uint32(i+1), evs[i])
			_ = json.Unmarshal(evs[i], &want[i])
		}
		wire, desc := layoutWindow(rng, js, c%3 == 0)
		chunk := []int{1, 7, 64, 1500}[rng.Intn(4)]

		conn, err := net.Dial("tcp", addr)
		if err != nil {
			panic(err)
		}
		closed := make(chan struct{})
		ack := make(chan uint32, 8)
		go func() {
			defer close(closed)
			var hdr [6]byte
			for {
				if _, err := io.ReadFull(conn, hdr[:]); err != nil {
					return
				}
				if v := binary.BigEndian.Uint32(hdr[2:]); v != 0 {
					ack <- v
				}
			}
		}()
		for off := 0; off < len(wire); off += chunk {
			end := off + chunk
			if end > len(wire) {
				end = len(wire)
			}
			if _, err := conn.Write(wire[off:end]); err != nil {
				break
			}
		}
		status := "ok"
		select {
		case b := <-srv.ReceiveChan():
			if !reflect.DeepEqual(b.Events, want) {
				status = fmt.Sprintf("batch differs (%d events)", len(b.Events))
			}
			b.ACK()
			select {
			case v := <-ack:
				if int(v) != count {
					status = fmt.Sprintf("ACK %d", v)
				}
			case <-closed:
				status = "connection dropped before ACK"
			case <-time.After(2 * time.Second):
				status = "no ACK"
			}
		case <-closed:
			status = "connection dropped, no batch"
		case <-time.After(2 * time.Second):
			status = "no batch"
		}
		_ = conn.Close()
		if status != "ok" {
			bad++
		}
		fmt.Printf("case %2d  window=%-2d layout=%-16s tcp-chunk=%-4d  %s\n", c+1, count, desc, chunk, status)
	}
	fmt.Printf("%d/%d cases failed\n", bad, n)
}

func rawJSON(b []byte, v interface{}) error {
	*(v.(*interface{})) = json.RawMessage(append([]byte(nil), b...))
	return nil
}

func allocs(windows, per int) {
	srv, addr := listen(v2.JSONDecoder(rawJSON))
	defer srv.Close()
	run := func(windows int, seed int64) float64 {
		rng := rand.New(rand.NewSource(seed))
		var stream []byte
		seq := 0
		for w := 0; w < windows; w++ {
			js := make([][]byte, per)
			for i := range js {
				seq++
				js[i] = dataFrame(uint32(seq), makeEvent(rng, seq))
			}
			wire, _ := layoutWindow(rng, js, true)
			stream = append(stream, wire...)
		}
		total := windows * per
		conn, err := net.Dial("tcp", addr)
		if err != nil {
			panic(err)
		}
		defer conn.Close()
		acked := make(chan struct{})
		go func() {
			defer close(acked)
			br := bufio.NewReader(conn)
			var hdr [6]byte
			for got := 0; got < total; {
				if _, err := io.ReadFull(br, hdr[:]); err != nil {
					return
				}
				got += int(binary.BigEndian.Uint32(hdr[2:]))
			}
		}()
		runtime.GC()
		var m0, m1 runtime.MemStats
		runtime.ReadMemStats(&m0)
		go func() { _, _ = conn.Write(stream) }()
		for n := 0; n < total; {
			b := <-srv.ReceiveChan()
			n += len(b.Events)
			b.ACK()
		}
		<-acked
		runtime.ReadMemStats(&m1)
		return float64(m1.Mallocs-m0.Mallocs) * 1024 / float64(len(stream))
	}
	run(100, 7)
	v := run(windows, 42)
	fmt.Printf("%d windows x %d events, one compressed frame each: %.1f allocs/KiB\n", windows, per, v)
}

func main() {
	mode := flag.String("mode", "frames", "frames|allocs")
	cases := flag.Int("cases", 24, "frames: number of replayed windows")
	windows := flag.Int("windows", 2000, "allocs: number of windows")
	per := flag.Int("per", 1, "allocs: events per window")
	flag.Parse()
	switch *mode {
	case "frames":
		frames(*cases)
	case "allocs":
		allocs(*windows, *per)
	default:
		fmt.Fprintln(os.Stderr, "unknown mode")
		os.Exit(2)
	}
}
