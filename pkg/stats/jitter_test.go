// SPDX-FileCopyrightText: 2026 The Pion community <https://pion.ly>
// SPDX-License-Identifier: MIT

package stats

import (
	"math"
	"math/rand"
	"testing"
	"time"

	"github.com/pion/interceptor"
	"github.com/pion/logging"
	"github.com/pion/rtp"
	"github.com/stretchr/testify/require"
)

// rfc3550JitterRef is an independent implementation of the RFC 3550
// section A.8 arrival-interval jitter recurrence, keeping the EWMA in seconds.
type rfc3550JitterRef struct {
	rate   float64
	have   bool
	lastAt time.Time
	lastTS uint32

	jitter float64
}

func (r *rfc3550JitterRef) observe(at time.Time, timestamp uint32) float64 {
	if !r.have {
		r.have = true
		r.lastAt = at
		r.lastTS = timestamp

		return 0
	}

	arrivalInterval := at.Sub(r.lastAt).Seconds()
	// Signed 32-bit delta of the modular RTP timestamps: handles 32-bit
	// wraparound and out-of-order pairs exactly like the RFC reference code.
	timestampDelta := float64(int32(timestamp-r.lastTS)) / r.rate
	d := math.Abs(arrivalInterval - timestampDelta)
	r.jitter += (d - r.jitter) / 16.0

	r.lastAt = at
	r.lastTS = timestamp

	return r.jitter
}

type jitterTracePacket struct {
	at  time.Time
	ts  uint32
	seq uint16
	raw []byte
}

type jitterTraceConfig struct {
	rate          int
	interval      time.Duration
	sigma         time.Duration
	packets       int
	seed          int64
	startTS       uint32
	ppm           float64
	extension     bool
	sortByArrival bool
	shuffle       bool
	dropEvery     int
}

func buildJitterTrace(t *testing.T, cfg jitterTraceConfig) []jitterTracePacket {
	t.Helper()

	rng := rand.New(rand.NewSource(cfg.seed)) //nolint:gosec
	start := time.Unix(1_700_000_000, 0)
	extensionPayload := []byte{0x30, 0x00, 0x12}

	trace := make([]jitterTracePacket, 0, cfg.packets)
	for i := 0; i < cfg.packets; i++ {
		sendAt := start.Add(time.Duration(i) * cfg.interval)
		delay := 30 * time.Millisecond
		if cfg.sigma > 0 {
			delay += time.Duration(rng.NormFloat64() * float64(cfg.sigma))
			if delay < time.Millisecond {
				delay = time.Millisecond
			}
		}

		nominalUnits := uint64(i) * uint64(cfg.interval) * uint64(cfg.rate) / uint64(time.Second)
		var timestamp uint32
		if cfg.ppm != 0 {
			timestamp = uint32(float64(cfg.startTS) + float64(nominalUnits)*(1.0+cfg.ppm/1e6))
		} else {
			timestamp = cfg.startTS + uint32(nominalUnits) //nolint:gosec // test fixture
		}

		header := rtp.Header{
			Version:        2,
			PayloadType:    111,
			SequenceNumber: uint16(i), //nolint:gosec // test fixture
			Timestamp:      timestamp,
			SSRC:           0x1234,
		}
		if cfg.extension {
			require.NoError(t, header.SetExtension(1, extensionPayload))
		}
		raw, err := (&rtp.Packet{Header: header, Payload: make([]byte, 160)}).Marshal()
		require.NoError(t, err)

		trace = append(trace, jitterTracePacket{
			at:  sendAt.Add(delay),
			ts:  timestamp,
			seq: uint16(i), //nolint:gosec // test fixture
			raw: raw,
		})
	}

	if cfg.dropEvery > 0 {
		kept := trace[:0:0]
		for i, pkt := range trace {
			if (i+1)%cfg.dropEvery == 0 {
				continue
			}
			kept = append(kept, pkt)
		}
		trace = kept
	}

	if cfg.sortByArrival {
		// Sort by arrival time with an insertion sort, as the soak reproducer
		// and a real capture replay would deliver packets.
		for i := 1; i < len(trace); i++ {
			for j := i; j > 0 && trace[j].at.Before(trace[j-1].at); j-- {
				trace[j], trace[j-1] = trace[j-1], trace[j]
			}
		}
	}
	if cfg.shuffle {
		rng.Shuffle(len(trace), func(i, j int) {
			trace[i], trace[j] = trace[j], trace[i]
		})
	}

	return trace
}

// assertJitterMatchesReference replays the trace through the real recorder
// and compares the reported Jitter after every packet with the offline RFC
// 3550 reference, using the task's tolerance (1% relative, 0.2 us absolute).
func assertJitterMatchesReference(t *testing.T, cfg jitterTraceConfig) {
	t.Helper()

	trace := buildJitterTrace(t, cfg)
	recorder := newRecorder(0x1234, float64(cfg.rate), logging.NewDefaultLoggerFactory())
	recorder.Start()

	ref := &rfc3550JitterRef{rate: float64(cfg.rate)}
	for i, pkt := range trace {
		recorder.QueueIncomingRTP(pkt.at, pkt.raw, nil)
		got := recorder.GetStats().InboundRTPStreamStats.Jitter
		want := ref.observe(pkt.at, pkt.ts)

		tolerance := math.Max(0.01*math.Abs(want), 0.2e-6)
		require.InDelta(t, want, got, tolerance,
			"jitter mismatch at packet %d (rate=%d seed=%d): got %.9f s want %.9f s",
			i, cfg.rate, cfg.seed, got, want)
	}
}

func TestIncomingJitterMatchesRFC3550(t *testing.T) {
	t.Parallel()

	testCases := []struct {
		name string
		cfg  jitterTraceConfig
	}{
		{
			name: "48kHz gaussian 4ms seed1",
			cfg: jitterTraceConfig{
				rate: 48000, interval: 20 * time.Millisecond, sigma: 4 * time.Millisecond,
				packets: 3000, seed: 1, startTS: 1000, extension: true, sortByArrival: true,
			},
		},
		{
			name: "48kHz gaussian 100us",
			cfg: jitterTraceConfig{
				rate: 48000, interval: 20 * time.Millisecond, sigma: 100 * time.Microsecond,
				packets: 2000, seed: 1, startTS: 1000, extension: true, sortByArrival: true,
			},
		},
		{
			name: "8kHz",
			cfg: jitterTraceConfig{
				rate: 8000, interval: 20 * time.Millisecond, sigma: 4 * time.Millisecond,
				packets: 1000, seed: 7, startTS: 1000, sortByArrival: true,
			},
		},
		{
			name: "90kHz",
			cfg: jitterTraceConfig{
				rate: 90000, interval: 20 * time.Millisecond, sigma: 4 * time.Millisecond,
				packets: 1000, seed: 7, startTS: 1000, sortByArrival: true,
			},
		},
		{
			name: "clock frequency offset 500ppm stable delay",
			cfg: jitterTraceConfig{
				rate: 48000, interval: 20 * time.Millisecond, packets: 2000,
				seed: 11, startTS: 1000, ppm: 500,
			},
		},
		{
			name: "clock frequency offset negative 1000ppm",
			cfg: jitterTraceConfig{
				rate: 48000, interval: 20 * time.Millisecond, packets: 2000,
				seed: 11, startTS: 1000, ppm: -1000,
			},
		},
		{
			name: "large initial timestamp crossing 32-bit wrap",
			cfg: jitterTraceConfig{
				rate: 48000, interval: 20 * time.Millisecond, sigma: 4 * time.Millisecond,
				packets: 2000, seed: 3, startTS: math.MaxUint32 - 500, sortByArrival: true,
			},
		},
		{
			name: "wrap at 8kHz long-ish trace",
			cfg: jitterTraceConfig{
				rate: 8000, interval: 20 * time.Millisecond, sigma: 2 * time.Millisecond,
				packets: 5000, seed: 5, startTS: math.MaxUint32 - 100, sortByArrival: true,
			},
		},
		{
			name: "reordered and lossy with extensions",
			cfg: jitterTraceConfig{
				rate: 48000, interval: 20 * time.Millisecond, sigma: 8 * time.Millisecond,
				packets: 2000, seed: 9, startTS: 42, extension: true, shuffle: true, dropEvery: 37,
			},
		},
		{
			name: "wrap reorder and loss at 90kHz",
			cfg: jitterTraceConfig{
				rate: 90000, interval: 20 * time.Millisecond, sigma: 3 * time.Millisecond,
				packets: 2000, seed: 21, startTS: math.MaxUint32 - 100000,
				sortByArrival: true, dropEvery: 13,
			},
		},
	}

	for _, tc := range testCases {
		t.Run(tc.name, func(t *testing.T) {
			t.Parallel()
			assertJitterMatchesReference(t, tc.cfg)
		})
	}
}

func TestIncomingJitterNoSpikeOnWrapBoundary(t *testing.T) {
	t.Parallel()

	// Hand-crafted pairs straddling the 32-bit timestamp boundary with
	// matching arrival intervals must produce ordinary millisecond jitter,
	// never a thousands-of-seconds jump.
	recorder := newRecorder(0x1234, 48000, logging.NewDefaultLoggerFactory())
	recorder.Start()

	base := time.Unix(1_700_000_000, 0)
	packets := []struct {
		at time.Time
		ts uint32
	}{
		{at: base, ts: math.MaxUint32 - 960},
		{at: base.Add(20 * time.Millisecond), ts: math.MaxUint32},
		{at: base.Add(40 * time.Millisecond), ts: 960},
		{at: base.Add(60 * time.Millisecond), ts: 1920},
	}
	for _, pkt := range packets {
		raw, err := (&rtp.Packet{Header: rtp.Header{
			Version:        2,
			SequenceNumber: 1,
			Timestamp:      pkt.ts,
			SSRC:           0x1234,
		}, Payload: make([]byte, 10)}).Marshal()
		require.NoError(t, err)
		recorder.QueueIncomingRTP(pkt.at, raw, nil)
		jitter := recorder.GetStats().InboundRTPStreamStats.Jitter
		require.Less(t, jitter, 0.01, "jitter must stay small across wrap, got %v s", jitter)
	}
}

func TestIncomingRTPAllocationWithoutAttributes(t *testing.T) {
	// AllocsPerRun forbids parallel tests (it pins GOMAXPROCS=1).
	for _, withExtension := range []bool{false, true} {
		t.Run(map[bool]string{false: "plain", true: "extension"}[withExtension], func(t *testing.T) {
			// AllocsPerRun forbids parallel tests (it pins GOMAXPROCS=1).

			header := rtp.Header{
				Version:        2,
				PayloadType:    111,
				SequenceNumber: 1,
				Timestamp:      12345,
				SSRC:           0x1234,
			}
			if withExtension {
				require.NoError(t, header.SetExtension(1, []byte{0x30, 0x00, 0x12}))
			}
			raw, err := (&rtp.Packet{Header: header, Payload: make([]byte, 160)}).Marshal()
			require.NoError(t, err)

			var now time.Time
			factory, err := NewInterceptor(SetNowFunc(func() time.Time { return now }))
			require.NoError(t, err)
			interceptorInstance, err := factory.NewInterceptor("")
			require.NoError(t, err)
			t.Cleanup(func() { _ = interceptorInstance.Close() })

			reader := interceptorInstance.BindRemoteStream(
				&interceptor.StreamInfo{SSRC: 0x1234, ClockRate: 48000},
				interceptor.RTPReaderFunc(func(b []byte, _ interceptor.Attributes) (int, interceptor.Attributes, error) {
					return copy(b, raw), nil, nil
				}),
			)
			// The default recorder is started from a goroutine in getRecorder.
			time.Sleep(50 * time.Millisecond)

			buf := make([]byte, 1500)
			allocs := testing.AllocsPerRun(200, func() {
				n, _, readErr := reader.Read(buf, nil)
				require.NoError(t, readErr)
				require.Equal(t, len(raw), n)
			})
			require.LessOrEqual(t, allocs, 0.5,
				"expected at most 0.5 allocations per packet, got %.4f", allocs)
		})
	}
}
