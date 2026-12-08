// SPDX-FileCopyrightText: 2026 The Pion community <https://pion.ly>
// SPDX-License-Identifier: MIT

// Command flightreplay replays server flights the way some embedded DTLS 1.2
// peers send them: every retransmission lowers the MTU and re-fragments the
// handshake messages, and the path drops and reorders records. Several
// handshakes run side by side, each with its own reassembly buffer (the one
// Conn uses). It reports when each handshake's messages become available and
// the reassembly memory high-water mark.
package main

import (
	"bytes"
	"flag"
	"fmt"
	"math/rand"
	"runtime"
	"strconv"
	"strings"

	"github.com/pion/dtls/v4/internal/fragmentbuffer"
	"github.com/pion/dtls/v4/pkg/protocol/handshake"
)

type message struct {
	seq  uint16
	typ  handshake.Type
	body []byte
}

type frag struct {
	m   *message
	off int
	n   int
}

type record struct {
	wire  []byte
	frags []frag
}

type conn struct {
	flight  []*message
	plan    [][]record // per transmission, already shuffled and with losses applied
	fb      *fragmentbuffer.FragmentBuffer
	next    uint16
	have    map[uint16][]bool
	done    int // transmission in which the flight completed, 0 if not
	reject  int
	corrupt int
}

func main() {
	seed := flag.Int64("seed", 7, "random seed for loss and reordering")
	loss := flag.Float64("loss", 0.25, "record loss rate for all but the last transmission")
	certSize := flag.Int("cert", 38000, "certificate message size in bytes")
	conns := flag.Int("conns", 6, "concurrent handshakes")
	mtuList := flag.String("mtus", "1400,1100,800,576,576", "MTU of each transmission; the last one is lossless")
	flag.Parse()

	rng := rand.New(rand.NewSource(*seed))
	var mtus []int
	for _, field := range strings.Split(*mtuList, ",") {
		mtu, err := strconv.Atoi(strings.TrimSpace(field))
		if err != nil || mtu < 40 {
			fmt.Printf("bad -mtus value %q\n", field)

			return
		}
		mtus = append(mtus, mtu)
	}
	var cs []*conn
	for i := 0; i < *conns; i++ {
		mk := func(seq uint16, t handshake.Type, n int) *message {
			b := make([]byte, n)
			rng.Read(b)
			return &message{seq: seq, typ: t, body: b}
		}
		c := &conn{fb: fragmentbuffer.New(), next: 1, have: map[uint16][]bool{}}
		c.flight = []*message{
			mk(1, handshake.TypeServerHello, 94),
			mk(2, handshake.TypeCertificate, *certSize-rng.Intn(*certSize/4)),
			mk(3, handshake.TypeServerKeyExchange, 297),
			mk(4, handshake.TypeCertificateRequest, 38),
			mk(5, handshake.TypeServerHelloDone, 0),
		}
		for _, m := range c.flight {
			c.have[m.seq] = make([]bool, len(m.body))
		}
		for t, mtu := range mtus {
			var kept []record
			for _, idx := range rng.Perm(len(packFlight(c.flight, mtu))) {
				if t < len(mtus)-1 && rng.Float64() < *loss {
					continue
				}
				kept = append(kept, packFlight(c.flight, mtu)[idx])
			}
			c.plan = append(c.plan, kept)
		}
		c.fb.AdvanceTo(1)
		cs = append(cs, c)
	}

	var ms runtime.MemStats
	for i := 0; i < 10; i++ {
		runtime.GC()
	}
	runtime.ReadMemStats(&ms)
	base := ms.HeapAlloc
	var peakLive uint64
	peakUnique := 0
	readBuf := make([]byte, 0, 2048)

	for t := range mtus {
		for step := 0; ; step++ {
			active := false
			for _, c := range cs {
				if step >= len(c.plan[t]) {
					continue
				}
				active = true
				c.feed(c.plan[t][step], readBuf, t+1)
			}
			if !active {
				break
			}
			runtime.GC()
			runtime.ReadMemStats(&ms)
			if ms.HeapAlloc > base && ms.HeapAlloc-base > peakLive {
				peakLive = ms.HeapAlloc - base
			}
			u := 0
			for _, c := range cs {
				u += c.pendingUnique()
			}
			peakUnique = max(peakUnique, u)
		}
		complete := 0
		for _, c := range cs {
			if c.done != 0 {
				complete++
			}
		}
		fmt.Printf("after transmission %d (mtu=%d): %d/%d handshakes have the whole flight\n", t+1, mtus[t], complete, len(cs))
	}
	for i, c := range cs {
		state := fmt.Sprintf("complete in transmission %d", c.done)
		if c.done == 0 {
			state = fmt.Sprintf("STUCK waiting for seq %d (%s)", c.next, c.flight[c.next-1].typ)
		}
		fmt.Printf("handshake %d: cert=%dB %s, rejected records=%d, corrupted messages=%d\n",
			i, len(c.flight[1].body), state, c.reject, c.corrupt)
	}
	fmt.Printf("reassembly peak live heap %d B, peak buffered unique bytes %d B, ratio %.2f\n",
		peakLive, peakUnique, float64(peakLive)/float64(max(peakUnique, 1)))
}

func (c *conn) feed(r record, readBuf []byte, transmission int) {
	readBuf = append(readBuf[:0], r.wire...)
	if _, err := c.fb.Push(0, readBuf); err != nil {
		c.reject++
	} else {
		for _, f := range r.frags {
			h := c.have[f.m.seq]
			for i := f.off; i < f.off+f.n; i++ {
				h[i] = true
			}
		}
	}
	for i := range readBuf {
		readBuf[i] = 0
	}
	for out, _ := c.fb.Pop(); out != nil; out, _ = c.fb.Pop() {
		if int(c.next) > len(c.flight) || !bytes.Equal(out[handshake.HeaderLength:], c.flight[c.next-1].body) {
			c.corrupt++
		}
		c.next++
		if int(c.next) > len(c.flight) && c.done == 0 {
			c.done = transmission
		}
	}
}

func (c *conn) pendingUnique() int {
	n := 0
	for seq, h := range c.have {
		if seq < c.next {
			continue
		}
		for _, b := range h {
			if b {
				n++
			}
		}
	}

	return n
}

// packFlight fragments every message to fit the MTU and packs fragments into records.
func packFlight(flight []*message, mtu int) []record {
	limit := mtu - 13
	var out []record
	var cur record
	add := func(f frag) {
		size := handshake.HeaderLength + f.n
		if len(cur.wire) > 0 && len(cur.wire)+size > limit {
			out = append(out, cur)
			cur = record{}
		}
		h := handshake.Header{
			Type: f.m.typ, Length: uint32(len(f.m.body)), MessageSequence: f.m.seq,
			FragmentOffset: uint32(f.off), FragmentLength: uint32(f.n),
		}
		raw, _ := h.Marshal()
		cur.wire = append(cur.wire, raw...)
		cur.wire = append(cur.wire, f.m.body[f.off:f.off+f.n]...)
		cur.frags = append(cur.frags, f)
	}
	for _, m := range flight {
		if len(m.body) == 0 {
			add(frag{m: m})

			continue
		}
		step := limit - handshake.HeaderLength
		for off := 0; off < len(m.body); off += step {
			add(frag{m: m, off: off, n: min(step, len(m.body)-off)})
		}
	}
	if len(cur.wire) > 0 {
		out = append(out, cur)
	}

	return out
}
