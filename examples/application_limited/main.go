// SPDX-FileCopyrightText: 2026 The Pion community <https://pion.ly>
// SPDX-License-Identifier: MIT

// Command application_limited demonstrates the explicit application-limited
// phase of pkg/gcc.SendSideBWE.
//
// It sends synthetic RTP packets (with Transport Wide Congestion Control
// extensions) through real SendSideBWE instances, feeds back
// marshaled/unmarshaled TWCC RTCP reports, toggles SetApplicationLimited and
// checks the observable output: the API state machine, exact wire-length
// accounting of the in-memory writer, and that a estimator that starts in the
// limited phase holds its target instead of growing.
//
// Run it offline from the repository root with:
//
//	go run -mod=vendor ./examples/application_limited
package main

import (
	"errors"
	"fmt"
	"os"
	"sync"
	"time"

	"github.com/pion/interceptor"
	"github.com/pion/interceptor/pkg/gcc"
	"github.com/pion/rtcp"
	"github.com/pion/rtp"
)

const twccExtID uint8 = 1

// transportCCURI is the URI of the Transport Wide Congestion Control header
// extension (draft-holmer-rmcat-transport-wide-cc-extensions-01).
const transportCCURI = "http://www.ietf.org/id/draft-holmer-rmcat-transport-wide-cc-extensions-01"

// initialBitrate mirrors gcc's default starting target in bits per second.
const initialBitrate = 10_000

const packetsPerRound = 8

// manualClock is a deterministic clock so the GCC timing gates do not depend
// on wall-clock scheduling.
type manualClock struct {
	mu sync.Mutex
	t  time.Time
}

func (c *manualClock) now() time.Time {
	c.mu.Lock()
	defer c.mu.Unlock()

	return c.t
}

func (c *manualClock) set(t time.Time) {
	c.mu.Lock()
	defer c.mu.Unlock()

	c.t = t
}

// countingWriter is an in-memory RTPWriter that accepts every packet and
// reports the real on-wire length (RTP header plus payload).
type countingWriter struct {
	mu      sync.Mutex
	packets int
	bytes   int
}

func (w *countingWriter) Write(header *rtp.Header, payload []byte, _ interceptor.Attributes) (int, error) {
	n := header.MarshalSize() + len(payload)
	w.mu.Lock()
	defer w.mu.Unlock()
	w.packets++
	w.bytes += n

	return n, nil
}

func (w *countingWriter) stats() (int, int) {
	w.mu.Lock()
	defer w.mu.Unlock()

	return w.packets, w.bytes
}

func must(ok bool, format string, args ...any) {
	if !ok {
		fmt.Fprintf(os.Stderr, "EXAMPLE CHECK FAILED: "+format+"\n", args...)
		os.Exit(1)
	}
}

// sendTWCCPacket writes one synthetic RTP packet carrying a TWCC sequence and
// verifies the writer returned the exact wire length.
func sendTWCCPacket(writer interceptor.RTPWriter, seq uint16, payloadSize int) error {
	header := &rtp.Header{SSRC: 1, SequenceNumber: seq, PayloadType: 100}
	ext, err := (&rtp.TransportCCExtension{TransportSequence: seq}).Marshal()
	if err != nil {
		return err
	}
	if err := header.SetExtension(twccExtID, ext); err != nil {
		return err
	}
	n, err := writer.Write(header, make([]byte, payloadSize), nil)
	if err != nil {
		return err
	}
	if want := header.MarshalSize() + payloadSize; n != want {
		return fmt.Errorf("short write for seq %d: got %d, want %d", seq, n, want)
	}

	return nil
}

// twccFeedback builds a real TWCC report for count consecutive packets all
// reported received with identical 2.5 ms deltas, then round-trips it through
// Marshal/Unmarshal so the example exercises the wire format.
func twccFeedback(base uint16, reference uint32, count int) ([]rtcp.Packet, error) {
	deltas := make([]*rtcp.RecvDelta, count)
	for i := range deltas {
		deltas[i] = &rtcp.RecvDelta{Type: rtcp.TypeTCCPacketReceivedSmallDelta, Delta: 2500}
	}
	fb := &rtcp.TransportLayerCC{
		SenderSSRC:         0x12345678,
		MediaSSRC:          1,
		BaseSequenceNumber: base,
		PacketStatusCount:  uint16(count),
		ReferenceTime:      reference,
		PacketChunks: []rtcp.PacketStatusChunk{&rtcp.RunLengthChunk{
			Type:               rtcp.TypeTCCRunLengthChunk,
			PacketStatusSymbol: rtcp.TypeTCCPacketReceivedSmallDelta,
			RunLength:          uint16(count),
		}},
		RecvDeltas: deltas,
	}
	fb.Header = rtcp.Header{
		Count:  rtcp.FormatTCC,
		Type:   rtcp.TypeTransportSpecificFeedback,
		Length: uint16(fb.MarshalSize()/4 - 1), //nolint:gosec // example packet is small
	}
	raw, err := fb.Marshal()
	if err != nil {
		return nil, err
	}

	return rtcp.Unmarshal(raw)
}

// runRecipe sends and feeds count consecutive recipe rounds starting at
// startRound. Packet TWCC sequences are startSeq + round*packetsPerRound + i
// and match the feedback base sequence.
func runRecipe(bwe *gcc.SendSideBWE, writer interceptor.RTPWriter, clock *manualClock, baseTime time.Time, startRound, count, startSeq int) error {
	seq := uint16(startSeq) //nolint:gosec // example sequences are small
	for round := startRound; round < startRound+count; round++ {
		for i := 0; i < packetsPerRound; i++ {
			clock.set(baseTime.Add(time.Duration(round)*64*time.Millisecond + time.Duration(i+1)*2*time.Millisecond))
			if err := sendTWCCPacket(writer, seq, 100); err != nil {
				return err
			}
			seq++
		}
		clock.set(baseTime.Add(time.Duration(round)*1000*time.Millisecond + 500*time.Millisecond))
		pkts, err := twccFeedback(uint16(round*packetsPerRound), uint32(round), packetsPerRound) //nolint:gosec
		if err != nil {
			return err
		}
		if err := bwe.WriteRTCP(pkts, nil); err != nil {
			return err
		}
	}

	return nil
}

func newExampleBWE(clock *manualClock, sink *countingWriter) (*gcc.SendSideBWE, interceptor.RTPWriter) {
	bwe, err := gcc.NewSendSideBWE(
		gcc.SendSideBWEPacer(gcc.NewNoOpPacer()),
		gcc.SendSideBWENow(clock.now),
	)
	must(err == nil, "create SendSideBWE: %v", err)

	streamInfo := &interceptor.StreamInfo{
		SSRC:                1,
		RTPHeaderExtensions: []interceptor.RTPHeaderExtension{{URI: transportCCURI, ID: int(twccExtID)}},
	}
	writer := bwe.AddStream(streamInfo, sink)

	return bwe, writer
}

func main() {
	baseTime := time.Unix(1_700_000_000, 0)

	// A nil clock is a configuration error.
	_, err := gcc.NewSendSideBWE(gcc.SendSideBWENow(nil))
	must(errors.Is(err, gcc.ErrSendSideBWENowNil), "nil clock option must fail, got %v", err)

	// ------------------------------------------------------------------
	// Part 1: the application-limited state machine with real traffic.
	// ------------------------------------------------------------------
	clock := &manualClock{t: baseTime}
	sink := &countingWriter{}
	bwe, writer := newExampleBWE(clock, sink)

	must(!bwe.ApplicationLimited(), "default ApplicationLimited must be false")

	// Four unrestricted rounds of synthetic RTP plus real TWCC feedback.
	must(runRecipe(bwe, writer, clock, baseTime, 0, 4, 0) == nil, "unrestricted recipe")
	time.Sleep(150 * time.Millisecond) // let the async feedback pipelines settle
	unrestrictedTarget := bwe.GetTargetBitrate()
	packets, wireBytes := sink.stats()
	fmt.Printf("walkthrough phase=unrestricted packets=%d wireBytes=%d targetBitrate=%d state=%s\n",
		packets, wireBytes, unrestrictedTarget, bwe.GetStats()["state"])
	must(packets == 4*packetsPerRound, "unrestricted packet count, got %d", packets)
	must(wireBytes > packets*100, "wire bytes must include RTP headers, got %d", wireBytes)
	must(unrestrictedTarget > 0, "target bitrate must be positive")

	// Toggle the explicit application-limited phase and keep sending. Setting
	// the same value again is a no-op (no new phase).
	must(bwe.SetApplicationLimited(true) == nil, "SetApplicationLimited(true)")
	must(bwe.ApplicationLimited(), "ApplicationLimited must be true after enabling")
	must(bwe.SetApplicationLimited(true) == nil, "repeated SetApplicationLimited(true) is accepted")
	must(runRecipe(bwe, writer, clock, baseTime, 4, 4, 4*packetsPerRound) == nil, "limited recipe")
	time.Sleep(250 * time.Millisecond) // drain the two async feedback pipelines
	limitedWalkTarget := bwe.GetTargetBitrate()
	packets, wireBytes = sink.stats()
	fmt.Printf("walkthrough phase=application-limited packets=%d wireBytes=%d targetBitrate=%d\n",
		packets, wireBytes, limitedWalkTarget)
	must(packets == 8*packetsPerRound, "total packet count after both batches, got %d", packets)

	must(bwe.SetApplicationLimited(false) == nil, "SetApplicationLimited(false)")
	must(!bwe.ApplicationLimited(), "ApplicationLimited must be false after clearing")
	must(bwe.Close() == nil, "Close SendSideBWE")
	err = bwe.SetApplicationLimited(true)
	must(errors.Is(err, gcc.ErrSendSideBWEClosed),
		"SetApplicationLimited after Close must return ErrSendSideBWEClosed, got %v", err)

	// ------------------------------------------------------------------
	// Part 2: a estimator that is limited from the start must not grow.
	//
	// Every sample belongs to the limited phase, so the delay and loss
	// candidates can only hold or lower their targets; the manual clock and
	// the recipe give the same deterministic increase inputs that normally
	// raise the target by 1.08x per update.
	// ------------------------------------------------------------------
	limitedClock := &manualClock{t: baseTime}
	limitedSink := &countingWriter{}
	limitedBWE, limitedWriter := newExampleBWE(limitedClock, limitedSink)
	must(limitedBWE.SetApplicationLimited(true) == nil, "limited-only scenario starts limited")
	must(runRecipe(limitedBWE, limitedWriter, limitedClock, baseTime, 0, 6, 0) == nil, "limited-only recipe")
	time.Sleep(300 * time.Millisecond) // explicit settle for the async pipelines
	limitedOnlyTarget := limitedBWE.GetTargetBitrate()
	limitedPackets, limitedBytes := limitedSink.stats()
	fmt.Printf("limited-from-start packets=%d wireBytes=%d targetBitrate=%d (initial=%d)\n",
		limitedPackets, limitedBytes, limitedOnlyTarget, initialBitrate)
	must(limitedPackets == 6*packetsPerRound, "limited-only packet count, got %d", limitedPackets)
	must(limitedOnlyTarget <= initialBitrate,
		"limited phase must hold the target at or below %d, got %d", initialBitrate, limitedOnlyTarget)
	must(limitedBWE.Close() == nil, "Close limited-only SendSideBWE")

	fmt.Println("APPLICATION_LIMITED_EXAMPLE_OK")
}
