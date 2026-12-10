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

// rtpPacket models one packet on the wire: its 32-bit RTP timestamp and the
// instant it arrives at the receiver.
type rtpPacket struct {
	rtpTimestamp uint32
	arrival      time.Time
}

// rfc3550OfflineJitter is an independent reference implementation of the
// RFC 3550 appendix A.8 interarrival jitter, computed in RTP clock-tick units
// (rather than seconds like the recorder under test) and converted to seconds
// only at the end. It returns the jitter visible after every received packet.
func rfc3550OfflineJitter(t *testing.T, clockRate float64, packets []rtpPacket) []float64 {
	t.Helper()
	out := make([]float64, len(packets))
	if len(packets) == 0 {
		return out
	}
	var (
		jitTicks      float64
		lastUnwrapped int64
		lastArrival   time.Time
	)
	for i, p := range packets {
		if i == 0 {
			lastUnwrapped = int64(p.rtpTimestamp)
			lastArrival = p.arrival
			continue
		}
		// Signed modular difference handles the 32-bit wrap-around.
		deltaTicks := int64(int32(p.rtpTimestamp - uint32(lastUnwrapped))) //nolint:gosec // G115
		lastUnwrapped += deltaTicks
		arrivalTicks := p.arrival.Sub(lastArrival).Seconds() * clockRate
		d := arrivalTicks - float64(deltaTicks)
		jitTicks += (math.Abs(d) - jitTicks) / 16.0
		lastArrival = p.arrival
		out[i] = jitTicks / clockRate
	}
	return out
}

// gaussianStream builds a deterministic 20 ms-packetized audio/video stream.
func gaussianStream(
	rng *rand.Rand,
	clockRate float64,
	packets int,
	initialRTP uint32,
	jitterStdDev time.Duration,
	freqOffsetPPM float64,
) []rtpPacket {
	const packetInterval = 20 * time.Millisecond
	ticksPerPacket := clockRate * packetInterval.Seconds()
	base := time.Date(2025, time.January, 1, 0, 0, 0, 0, time.UTC)
	stream := make([]rtpPacket, packets)
	var rtpClock float64
	for i := 0; i < packets; i++ {
		sendTime := packetInterval * time.Duration(i)
		// Sender clock runs at (1 + ppm*1e-6) relative to the wall clock.
		rtpClock = ticksPerPacket * float64(i) * (1 + freqOffsetPPM*1e-6)
		noise := time.Duration(rng.NormFloat64() * float64(jitterStdDev))
		stream[i] = rtpPacket{
			rtpTimestamp: initialRTP + uint32(int64(rtpClock)), //nolint:gosec // G115
			arrival:      base.Add(sendTime).Add(50 * time.Millisecond).Add(noise),
		}
	}
	return stream
}

// replayThroughRecorder feeds packets through the real marshal/parse path and
// snapshots the reported jitter after each one.
func replayThroughRecorder(t *testing.T, ssrc uint32, clockRate float64, stream []rtpPacket) []float64 {
	t.Helper()
	rec := newRecorder(ssrc, clockRate, logging.NewDefaultLoggerFactory())
	rec.Start()
	defer rec.Stop()

	reported := make([]float64, len(stream))
	payload := make([]byte, 10)
	for i, p := range stream {
		raw, err := rtp.Packet{Header: rtp.Header{
			Version:        2,
			PayloadType:    111,
			SequenceNumber: uint16(i), //nolint:gosec // G115
			Timestamp:      p.rtpTimestamp,
			SSRC:           ssrc,
		}, Payload: payload}.Marshal()
		require.NoError(t, err)
		rec.QueueIncomingRTP(p.arrival, raw, nil)
		reported[i] = rec.GetStats().InboundRTPStreamStats.Jitter
	}
	return reported
}

// assertJitterMatches compares recorder output against the offline RFC 3550
// reference at every instant: 1% relative error, with a 0.2 us absolute floor
// when the reference value is very small.
func assertJitterMatches(t *testing.T, expected, actual []float64) {
	t.Helper()
	require.Len(t, actual, len(expected))
	for i, ref := range expected {
		tolerance := math.Max(0.01*ref, 0.2e-6)
		assert.InDelta(t, ref, actual[i], tolerance,
			"packet %d: recorder jitter %v diverges from RFC3550 reference %v", i, actual[i], ref)
	}
}

func TestJitterAccuracy_Gaussian48kHz(t *testing.T) {
	rng := rand.New(rand.NewSource(42))
	stream := gaussianStream(rng, 48000, 3000, 12345, 4*time.Millisecond, 0)
	reference := rfc3550OfflineJitter(t, 48000, stream)
	reported := replayThroughRecorder(t, 7, 48000, stream)
	assertJitterMatches(t, reference, reported)
	// The observed steady-state jitter of a sigma=4 ms link is about 4.5 ms.
	assert.InDelta(t, 4.5e-3, reference[len(reference)-1], 1.5e-3)
}

func TestJitterAccuracy_SmallJitter48kHz(t *testing.T) {
	rng := rand.New(rand.NewSource(7))
	stream := gaussianStream(rng, 48000, 3000, 12345, 100*time.Microsecond, 0)
	reference := rfc3550OfflineJitter(t, 48000, stream)
	reported := replayThroughRecorder(t, 7, 48000, stream)
	assertJitterMatches(t, reference, reported)
	assert.InDelta(t, 0.11e-3, reference[len(reference)-1], 0.06e-3)
}

func TestJitterAccuracy_ClockRates(t *testing.T) {
	for _, rate := range []float64{8000, 44100, 48000, 90000} {
		t.Run("", func(t *testing.T) {
			rng := rand.New(rand.NewSource(99))
			stream := gaussianStream(rng, rate, 2000, 12345, 2*time.Millisecond, 0)
			reference := rfc3550OfflineJitter(t, rate, stream)
			reported := replayThroughRecorder(t, 7, rate, stream)
			assertJitterMatches(t, reference, reported)
		})
	}
}

func TestJitterAccuracy_FrequencyOffset(t *testing.T) {
	for _, ppm := range []float64{-500, 500, 250} {
		rng := rand.New(rand.NewSource(11))
		// Stable delay, no stochastic jitter: only the clock skew drives D.
		stream := gaussianStream(rng, 48000, 2000, 12345, 0, ppm)
		reference := rfc3550OfflineJitter(t, 48000, stream)
		reported := replayThroughRecorder(t, 7, 48000, stream)
		assertJitterMatches(t, reference, reported)
		// The truncating implementation quantized the steady-state transit
		// difference away and reported zero for a skewed clock. The corrected
		// recorder must track the non-zero RFC 3550 reference instead.
		final := reference[len(reference)-1]
		assert.Greater(t, final, 0.0, "skew must not be reported as zero jitter")
		assert.Greater(t, reported[len(reported)-1], 0.0)
	}
}

func TestJitterAccuracy_TimestampWrapAndLargeInitial(t *testing.T) {
	// Start close to the 32-bit ceiling and run long enough to wrap repeatedly.
	rng := rand.New(rand.NewSource(123))
	stream := gaussianStream(rng, 90000, 30000, uint32(math.MaxUint32)-1000, 2*time.Millisecond, 0)
	reference := rfc3550OfflineJitter(t, 90000, stream)
	reported := replayThroughRecorder(t, 7, 90000, stream)
	assertJitterMatches(t, reference, reported)
	// No bogus multi-thousand-second spikes: jitter stays in the millisecond
	// regime for the whole replay.
	for i, j := range reported {
		assert.Less(t, j, 1.0, "jitter spike at packet %d: %v s", i, j)
	}
}

func TestJitterAccuracy_ReorderingAndLoss(t *testing.T) {
	rng := rand.New(rand.NewSource(321))
	base := gaussianStream(rng, 48000, 2000, 12345, 3*time.Millisecond, 0)

	// Reorder: swap arrival times of a random 10% of adjacent pairs, keeping
	// the RTP timestamps attached to their original packets.
	stream := make([]rtpPacket, len(base))
	copy(stream, base)
	for i := 1; i < len(stream)-1; i += 2 {
		if rng.Float64() < 0.1 {
			stream[i].arrival, stream[i+1].arrival = stream[i+1].arrival, stream[i].arrival
		}
	}
	reference := rfc3550OfflineJitter(t, 48000, stream)
	reported := replayThroughRecorder(t, 7, 48000, stream)
	assertJitterMatches(t, reference, reported)

	// Loss: drop a random 10% of packets entirely.
	lost := make([]rtpPacket, 0, len(base))
	for _, p := range base {
		if rng.Float64() > 0.1 {
			lost = append(lost, p)
		}
	}
	reference = rfc3550OfflineJitter(t, 48000, lost)
	reported = replayThroughRecorder(t, 7, 48000, lost)
	assertJitterMatches(t, reference, reported)
}

func TestJitterAccuracy_CombinedStress(t *testing.T) {
	rng := rand.New(rand.NewSource(2026))
	stream := gaussianStream(rng, 48000, 5000, uint32(math.MaxUint32)-50000, 2*time.Millisecond, 300)
	for i := 1; i < len(stream)-1; i += 3 {
		if rng.Float64() < 0.08 {
			stream[i].arrival, stream[i+1].arrival = stream[i+1].arrival, stream[i].arrival
		}
	}
	pruned := make([]rtpPacket, 0, len(stream))
	for _, p := range stream {
		if rng.Float64() > 0.05 {
			pruned = append(pruned, p)
		}
	}
	reference := rfc3550OfflineJitter(t, 48000, pruned)
	reported := replayThroughRecorder(t, 7, 48000, pruned)
	assertJitterMatches(t, reference, reported)
}
