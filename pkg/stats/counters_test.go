// SPDX-FileCopyrightText: 2026 The Pion community <https://pion.ly>
// SPDX-License-Identifier: MIT

package stats

import (
	"math/rand"
	"testing"
	"time"

	"github.com/pion/interceptor/internal/sequencenumber"
	"github.com/pion/logging"
	"github.com/pion/rtp"
	"github.com/stretchr/testify/assert"
	"github.com/stretchr/testify/require"
)

// TestCountersMatchReferenceAtEveryStep verifies that the five non-jitter
// inbound counters are identical to an independently computed model after every
// single packet, across CSRCs, extensions, padding, reordering and loss.
func TestCountersMatchReferenceAtEveryStep(t *testing.T) {
	const (
		ssrc      uint32 = 555
		clockRate        = 48000.0
		packets          = 1200
	)
	base := time.Date(2025, time.January, 2, 0, 0, 0, 0, time.UTC)
	rng := rand.New(rand.NewSource(2025))

	type wire struct {
		raw     []byte
		arrival time.Time
		seq     uint16
	}
	wires := make([]wire, 0, packets)
	for i := 0; i < packets; i++ {
		hdr := rtp.Header{
			Version:        2,
			PayloadType:    97,
			SequenceNumber: uint16(i * 2), //nolint:gosec // G115 leaves gaps later via loss
			Timestamp:      uint32(i * 960),
			SSRC:           ssrc,
		}
		switch i % 4 {
		case 1:
			hdr.CSRC = []uint32{7}
		case 2:
			hdr.CSRC = []uint32{1, 2, 3}
			require.NoError(t, hdr.SetExtension(2, []byte{1, 2, 3, 4}))
		case 3:
			hdr.Padding = true
			hdr.PaddingSize = 4
		}
		payload := make([]byte, 20+i%7)
		raw, err := rtp.Packet{Header: hdr, Payload: payload}.Marshal()
		require.NoError(t, err)
		wires = append(wires, wire{
			raw:     raw,
			arrival: base.Add(time.Duration(i) * 20 * time.Millisecond).Add(time.Duration(rng.Intn(2000)) * time.Microsecond),
			seq:     hdr.SequenceNumber,
		})
	}

	// Drop ~8% (loss) and swap a few adjacent arrivals (reordering).
	pruned := make([]wire, 0, len(wires))
	for _, w := range wires {
		if rng.Float64() > 0.08 {
			pruned = append(pruned, w)
		}
	}
	for i := 1; i < len(pruned)-1; i += 5 {
		if rng.Float64() < 0.5 {
			pruned[i].arrival, pruned[i+1].arrival = pruned[i+1].arrival, pruned[i].arrival
		}
	}

	rec := newRecorder(ssrc, clockRate, logging.NewDefaultLoggerFactory())
	rec.Start()
	defer rec.Stop()

	// Independent reference model.
	var (
		unwrap                        sequencenumber.Unwrapper
		refReceived                   uint64
		refFirstSeq, refHighestSeq    int64
		refHeaderBytes, refTotalBytes uint64
		refLastArrival                time.Time
		seqInit                       bool
	)
	for step, w := range pruned {
		// Reference parsing through the public rtp package, a separate path
		// from the recorder's hand-rolled parser.
		var pkt rtp.Packet
		require.NoError(t, pkt.Unmarshal(w.raw))
		require.Equal(t, ssrc, pkt.SSRC)

		rec.QueueIncomingRTP(w.arrival, w.raw, nil)
		got := rec.GetStats().InboundRTPStreamStats

		unwrapped := unwrap.Unwrap(w.seq)
		if !seqInit {
			refFirstSeq, seqInit = unwrapped, true
		}
		if unwrapped > refHighestSeq {
			refHighestSeq = unwrapped
		}
		refReceived++
		expected := refHighestSeq - refFirstSeq + 1
		refLost := expected - int64(refReceived) //nolint:gosec // G115

		paddingLen := 0
		if pkt.Header.Padding {
			paddingLen = int(pkt.Header.PaddingSize)
		}
		refHeaderBytes += uint64(pkt.Header.MarshalSize() + paddingLen)
		refTotalBytes += uint64(len(pkt.Payload))
		refLastArrival = w.arrival

		assert.Equalf(t, refReceived, got.PacketsReceived, "step %d PacketsReceived", step)
		assert.Equalf(t, refLost, got.PacketsLost, "step %d PacketsLost", step)
		assert.Equalf(t, refHeaderBytes, got.HeaderBytesReceived, "step %d HeaderBytesReceived", step)
		assert.Equalf(t, refTotalBytes, got.BytesReceived, "step %d BytesReceived", step)
		assert.Equalf(t, refLastArrival, got.LastPacketReceivedTimestamp, "step %d LastPacketReceivedTimestamp", step)
	}
}
