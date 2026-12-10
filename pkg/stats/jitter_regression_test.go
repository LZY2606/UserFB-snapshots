// SPDX-FileCopyrightText: 2026 The Pion community <https://pion.ly>
// SPDX-License-Identifier: MIT

package stats

import (
	"math"
	"math/rand"
	"testing"
	"time"

	"github.com/pion/logging"
	"github.com/pion/rtp"
	"github.com/stretchr/testify/assert"
	"github.com/stretchr/testify/require"
)

// buggyTruncatingJitter reproduces the pre-fix recorder algorithm: the arrival
// interval is truncated to whole 32-bit RTP ticks before a modular transit
// subtraction. It is retained only to prove the regression scenarios below
// actually defeated the old implementation.
func buggyTruncatingJitter(clockRate float64, packets []rtpPacket) []float64 {
	out := make([]float64, len(packets))
	var (
		jitter    float64
		lastArr   time.Time
		lastRTP   uint32
		lastTrans int
		init      bool
	)
	for i, p := range packets {
		if !init {
			lastArr, lastRTP, init = p.arrival, p.rtpTimestamp, true
			continue
		}
		units := p.arrival.Sub(lastArr).Seconds() * clockRate
		arrival := lastRTP + uint32(units) //nolint:gosec // G115
		transit := int(arrival) - int(p.rtpTimestamp)
		d := transit - lastTrans
		if d < 0 {
			d = -d
		}
		jitter += (1.0 / 16.0) * (float64(d)/clockRate - jitter)
		lastTrans = transit
		lastArr = p.arrival
		lastRTP = p.rtpTimestamp
		out[i] = jitter
	}
	return out
}

// TestRegression_TruncationBias shows the old truncating estimator over-reports
// jitter on a clean low-jitter link, while the recorder matches the RFC value.
func TestRegression_TruncationBias(t *testing.T) {
	rng := rand.New(rand.NewSource(5))
	stream := gaussianStream(rng, 48000, 4000, 12345, 100*time.Microsecond, 0)
	reference := rfc3550OfflineJitter(t, 48000, stream)
	reported := replayThroughRecorder(t, 7, 48000, stream)
	buggy := buggyTruncatingJitter(48000, stream)

	assertJitterMatches(t, reference, reported)

	// Quantization inflates the old estimate well beyond the 1% envelope.
	bias := 0.0
	for i := 100; i < len(reference); i++ {
		tolerance := math.Max(0.01*reference[i], 0.2e-6)
		if math.Abs(buggy[i]-reference[i]) > tolerance {
			bias++
		}
	}
	assert.Greater(t, bias, float64(len(stream)-100)/2,
		"the old truncating estimator should over-report most packets")
}

// TestRegression_WrapSpike forces a 32-bit RTP timestamp wrap on every packet
// together with arrival intervals that do not line up exactly with the RTP
// delta. The old modular transit subtraction flips sign across the high bit and
// spikes to thousands of seconds; the corrected recorder must never do that.
func TestRegression_WrapSpike(t *testing.T) {
	const clockRate = 48000.0
	const packets = 500
	base := time.Date(2025, time.January, 1, 0, 0, 0, 0, time.UTC)
	stream := make([]rtpPacket, packets)
	ts := uint32(math.MaxUint32 - 50)
	for i := range stream {
		// Advance almost a full 32-bit cycle so every packet wraps.
		ts += uint32(math.MaxUint32) - 7
		arrival := base.Add(time.Duration(i) * 20 * time.Millisecond)
		if i%5 == 0 {
			arrival = arrival.Add(3 * time.Millisecond)
		}
		stream[i] = rtpPacket{rtpTimestamp: ts, arrival: arrival}
	}

	reference := rfc3550OfflineJitter(t, clockRate, stream)
	reported := replayThroughRecorder(t, 7, clockRate, stream)
	buggy := buggyTruncatingJitter(clockRate, stream)

	assertJitterMatches(t, reference, reported)

	spiked := false
	for _, j := range buggy {
		if j > 1.0 { // thousands of seconds, i.e. far above any real jitter
			spiked = true
			break
		}
	}
	assert.True(t, spiked, "the old estimator must exhibit the wrap spike on this input")

	for i, j := range reported {
		assert.Less(t, j, 1.0, "recorder jitter must never spike, packet %d: %v s", i, j)
	}
}

// TestRegression_FrequencyOffsetNotZero verifies a constant sub-tick interarrival
// offset (the regime a small clock skew or stable delay bias lands in) is not
// reported as zero jitter. The truncating estimator rounds every arrival delta
// down to the same whole RTP tick as the timestamp delta, so D is always zero
// even though the RFC 3550 value is a constant, non-zero 50 us.
func TestRegression_FrequencyOffsetNotZero(t *testing.T) {
	const (
		clockRate = 8000.0
		packets   = 3000
		tickDelta = 160 // exactly one 20 ms audio frame at 8 kHz
	)
	base := time.Date(2025, time.January, 1, 0, 0, 0, 0, time.UTC)
	stream := make([]rtpPacket, packets)
	ts := uint32(4242)
	for i := range stream {
		// Arrivals are perfectly regular but offset by a constant 50 us per
		// packet relative to the RTP clock, below one 125 us tick.
		stream[i] = rtpPacket{
			rtpTimestamp: ts,
			arrival:      base.Add(time.Duration(i) * (20*time.Millisecond + 50*time.Microsecond)),
		}
		ts += tickDelta
	}

	reference := rfc3550OfflineJitter(t, clockRate, stream)
	reported := replayThroughRecorder(t, 3, clockRate, stream)
	buggy := buggyTruncatingJitter(clockRate, stream)

	assertJitterMatches(t, reference, reported)
	assert.Greater(t, reported[len(reported)-1], 0.0)
	assert.InDelta(t, 50e-6, reported[len(reported)-1], 1e-6)

	// The old estimator quantizes the offset away and stays exactly zero.
	for i, j := range buggy {
		assert.InDelta(t, 0.0, j, 1e-12, "old estimator must read zero at packet %d", i)
	}
}

// TestJitter_MarshalRoundTrip exercises packets carrying CSRCs, extensions and
// padding through the real wire path to ensure the header-length parser agrees
// with rtp.Header.MarshalSize and jitter still matches the reference.
func TestJitter_MarshalRoundTrip(t *testing.T) {
	const clockRate = 90000.0
	rng := rand.New(rand.NewSource(77))
	stream := gaussianStream(rng, clockRate, 1500, 999, 1500*time.Microsecond, 0)

	rec := newRecorder(7, clockRate, logging.NewDefaultLoggerFactory())
	rec.Start()
	defer rec.Stop()

	reported := make([]float64, len(stream))
	payload := make([]byte, 12)
	for i, p := range stream {
		hdr := rtp.Header{
			Version:        2,
			PayloadType:    96,
			SequenceNumber: uint16(i), //nolint:gosec // G115
			Timestamp:      p.rtpTimestamp,
			SSRC:           7,
			CSRC:           []uint32{1, 2},
		}
		require.NoError(t, hdr.SetExtension(1, []byte{0xAA, 0xBB}))
		raw, err := rtp.Packet{Header: hdr, Payload: payload}.Marshal()
		require.NoError(t, err)
		rec.QueueIncomingRTP(p.arrival, raw, nil)
		reported[i] = rec.GetStats().InboundRTPStreamStats.Jitter
	}
	reference := rfc3550OfflineJitter(t, clockRate, stream)
	assertJitterMatches(t, reference, reported)
}
