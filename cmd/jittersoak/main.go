// SPDX-FileCopyrightText: 2026 The Pion community <https://pion.ly>
// SPDX-License-Identifier: MIT

// Command jittersoak replays a synthetic receive-side RTP stream through the
// stats interceptor on a simulated clock and prints what it reports.
package main

import (
	"flag"
	"fmt"
	"math"
	"math/rand"
	"os"
	"runtime"
	"time"

	"github.com/pion/interceptor"
	"github.com/pion/interceptor/pkg/stats"
	"github.com/pion/rtp"
)

type packetReader struct {
	pkts [][]byte
	next int
}

func (p *packetReader) Read(b []byte, a interceptor.Attributes) (int, interceptor.Attributes, error) {
	n := copy(b, p.pkts[p.next])
	p.next++

	return n, nil, nil
}

func main() {
	clockRate := flag.Uint("clock", 48000, "RTP clock rate in Hz")
	interval := flag.Duration("interval", 20*time.Millisecond, "packet interval")
	sigma := flag.Duration("sigma", 4*time.Millisecond, "std-dev of per-packet network delay noise")
	count := flag.Int("n", 30000, "number of packets")
	seed := flag.Int64("seed", 1, "random seed")
	startTS := flag.Uint("ts", 1000, "first RTP timestamp")
	flag.Parse()

	rng := rand.New(rand.NewSource(*seed)) //nolint:gosec
	start := time.Unix(1_700_000_000, 0)
	type arrival struct {
		at  time.Time
		raw []byte
	}
	arrivals := make([]arrival, 0, *count)
	ext := []byte{0x30, 0x00, 0x12}
	for i := 0; i < *count; i++ {
		send := start.Add(time.Duration(i) * *interval)
		delay := 30*time.Millisecond + time.Duration(rng.NormFloat64()*float64(*sigma))
		delay = max(delay, time.Millisecond)
		ts := uint32(*startTS) + uint32(uint64(i)*uint64(*interval)*uint64(*clockRate)/uint64(time.Second)) //nolint:gosec
		hdr := rtp.Header{
			Version: 2, PayloadType: 111, SequenceNumber: uint16(i), Timestamp: ts, SSRC: 0x1234, //nolint:gosec
		}
		_ = hdr.SetExtension(1, ext)
		raw, err := (&rtp.Packet{Header: hdr, Payload: make([]byte, 160)}).Marshal()
		if err != nil {
			panic(err)
		}
		arrivals = append(arrivals, arrival{at: send.Add(delay), raw: raw})
	}
	// deliver in arrival order
	for i := 1; i < len(arrivals); i++ {
		for j := i; j > 0 && arrivals[j].at.Before(arrivals[j-1].at); j-- {
			arrivals[j], arrivals[j-1] = arrivals[j-1], arrivals[j]
		}
	}

	now := start
	factory, err := stats.NewInterceptor(stats.SetNowFunc(func() time.Time { return now }))
	if err != nil {
		panic(err)
	}
	var getter stats.Getter
	factory.OnNewPeerConnection(func(_ string, g stats.Getter) { getter = g })
	icpt, err := factory.NewInterceptor("")
	if err != nil {
		panic(err)
	}
	src := &packetReader{}
	for _, a := range arrivals {
		src.pkts = append(src.pkts, a.raw)
	}
	reader := icpt.BindRemoteStream(&interceptor.StreamInfo{SSRC: 0x1234, ClockRate: uint32(*clockRate)}, src) //nolint:gosec
	time.Sleep(10 * time.Millisecond)                                                                          // let the recorder start

	buf := make([]byte, 1500)
	var ms0, ms1 runtime.MemStats
	runtime.ReadMemStats(&ms0)
	maxJitter, sumJitter := 0.0, 0.0
	samples := 0
	for i, a := range arrivals {
		now = a.at
		if _, _, err := reader.Read(buf, nil); err != nil {
			panic(err)
		}
		if i%25 == 0 {
			j := getter.Get(0x1234).InboundRTPStreamStats.Jitter
			maxJitter = math.Max(maxJitter, j)
			sumJitter += j
			samples++
		}
	}
	runtime.ReadMemStats(&ms1)
	// discount the allocations made by the sampling Get calls themselves
	var g0, g1 runtime.MemStats
	runtime.ReadMemStats(&g0)
	for i := 0; i < samples; i++ {
		_ = getter.Get(0x1234)
	}
	runtime.ReadMemStats(&g1)
	ms1.Mallocs -= g1.Mallocs - g0.Mallocs
	st := getter.Get(0x1234)
	_ = icpt.Close()

	fmt.Fprintf(os.Stdout,
		"clock=%dHz interval=%v sigma=%v packets=%d mean_jitter=%.3fms max_jitter=%.3fms final_jitter=%.3fms lost=%d allocs_per_packet=%.2f\n",
		*clockRate, *interval, *sigma, *count, sumJitter/float64(samples)*1000, maxJitter*1000, st.InboundRTPStreamStats.Jitter*1000, st.InboundRTPStreamStats.PacketsLost,
		float64(ms1.Mallocs-ms0.Mallocs)/float64(len(arrivals)))
}
