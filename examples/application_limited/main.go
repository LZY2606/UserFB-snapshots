// SPDX-FileCopyrightText: 2026 The Pion community <https://pion.ly>
// SPDX-License-Identifier: MIT

// Command application_limited demonstrates how SendSideBWE treats
// application limited phases. It sends synthetic RTP packets through an
// in-memory writer, drives the estimator with real TWCC feedback and shows
// that the target bitrate grows while the application is unlimited, only
// holds (or lowers) while the application is limited, and grows again once
// the limitation is lifted.
package main

import (
	"fmt"
	"os"
	"time"

	"github.com/pion/interceptor"
	"github.com/pion/interceptor/pkg/gcc"
	"github.com/pion/rtcp"
	"github.com/pion/rtp"
)

const (
	twccExtID      = 1
	transportCCURI = "http://www.ietf.org/id/draft-holmer-rmcat-transport-wide-cc-extensions-01"
	initialBitrate = 1_000_000
	payloadSize    = 1400
)

type clock struct{ now time.Time }

func (c *clock) Now() time.Time          { return c.now }
func (c *clock) advance(d time.Duration) { c.now = c.now.Add(d) }

func fatalf(format string, args ...any) {
	fmt.Fprintf(os.Stderr, format+"\n", args...)
	os.Exit(1)
}

func main() {
	// A manual clock keeps the example deterministic; production code would
	// use the default time.Now.
	clk := &clock{now: time.Time{}.Add(1 << 22 * 64 * time.Millisecond)}
	bwe, err := gcc.NewSendSideBWE(
		gcc.SendSideBWEPacer(gcc.NewNoOpPacer()),
		gcc.SendSideBWENow(clk.Now),
		gcc.SendSideBWEInitialBitrate(initialBitrate),
	)
	if err != nil {
		fatalf("NewSendSideBWE: %v", err)
	}
	defer func() {
		if err := bwe.Close(); err != nil {
			fatalf("Close: %v", err)
		}
	}()

	streamInfo := &interceptor.StreamInfo{
		SSRC:                1,
		RTPHeaderExtensions: []interceptor.RTPHeaderExtension{{URI: transportCCURI, ID: twccExtID}},
	}
	writer := bwe.AddStream(streamInfo, interceptor.RTPWriterFunc(
		func(header *rtp.Header, payload []byte, _ interceptor.Attributes) (int, error) {
			// In a real application the packet would go out on the wire here.
			return header.MarshalSize() + len(payload), nil
		},
	))

	var twccSeq uint16
	departures := map[uint16]time.Time{}
	send := func(n int) (first uint16) {
		for i := 0; i < n; i++ {
			clk.advance(10 * time.Millisecond)
			header := &rtp.Header{SSRC: 1, SequenceNumber: twccSeq}
			ext, err := (&rtp.TransportCCExtension{TransportSequence: twccSeq}).Marshal()
			if err != nil {
				fatalf("marshal extension: %v", err)
			}
			if err := header.SetExtension(twccExtID, ext); err != nil {
				fatalf("set extension: %v", err)
			}
			if i == 0 {
				first = twccSeq
			}
			departures[twccSeq] = clk.Now()
			twccSeq++
			if _, err := writer.Write(header, make([]byte, payloadSize), nil); err != nil {
				fatalf("write: %v", err)
			}
		}

		return first
	}

	// feedback reports all n packets starting at base as arrived 5ms after
	// their departure, as a real marshaled TWCC report.
	feedback := func(base uint16, n int) {
		arrivals := make([]time.Time, 0, n)
		for i := 0; i < n; i++ {
			arrivals = append(arrivals, departures[base+uint16(i)].Add(5*time.Millisecond))
		}
		referenceUnits := int64(arrivals[0].Sub(time.Time{}) / (64 * time.Millisecond))
		refTime := time.Time{}.Add(time.Duration(referenceUnits) * 64 * time.Millisecond)
		chunks := []rtcp.PacketStatusChunk{}
		deltas := []*rtcp.RecvDelta{}
		previous := refTime
		for i := 0; i < n; i += 7 {
			end := min(i+7, n)
			chunk := &rtcp.StatusVectorChunk{
				Type:       rtcp.TypeTCCStatusVectorChunk,
				SymbolSize: rtcp.TypeTCCSymbolSizeTwoBit,
			}
			for _, arrival := range arrivals[i:end] {
				units := arrival.Sub(previous).Microseconds()
				previous = arrival
				if units <= 63750 {
					chunk.SymbolList = append(chunk.SymbolList, rtcp.TypeTCCPacketReceivedSmallDelta)
					deltas = append(deltas, &rtcp.RecvDelta{Type: rtcp.TypeTCCPacketReceivedSmallDelta, Delta: units})
				} else {
					chunk.SymbolList = append(chunk.SymbolList, rtcp.TypeTCCPacketReceivedLargeDelta)
					deltas = append(deltas, &rtcp.RecvDelta{Type: rtcp.TypeTCCPacketReceivedLargeDelta, Delta: units})
				}
			}
			chunks = append(chunks, chunk)
		}
		report := &rtcp.TransportLayerCC{
			BaseSequenceNumber: base,
			PacketStatusCount:  uint16(n), //nolint:gosec // G115
			ReferenceTime:      uint32(referenceUnits) & 0xffffff,
			PacketChunks:       chunks,
			RecvDeltas:         deltas,
		}
		report.Header = rtcp.Header{
			Type:   rtcp.TypeTransportSpecificFeedback,
			Count:  rtcp.FormatTCC,
			Length: uint16(report.MarshalSize()/4 - 1), //nolint:gosec // G115
		}
		wire, err := report.Marshal()
		if err != nil {
			fatalf("marshal feedback: %v", err)
		}
		parsed, err := rtcp.Unmarshal(wire)
		if err != nil {
			fatalf("unmarshal feedback: %v", err)
		}
		if err := bwe.WriteRTCP(parsed, nil); err != nil {
			fatalf("WriteRTCP: %v", err)
		}
	}

	round := func() {
		clk.advance(220 * time.Millisecond)
		base := send(3)
		feedback(base, 3)
	}

	// Unlimited: the estimate grows.
	round()
	round()
	round()
	grown := bwe.GetTargetBitrate()
	if grown <= initialBitrate {
		fatalf("expected the target to grow while unlimited, got %d", grown)
	}
	fmt.Printf("unlimited:   target grew to %d bit/s\n", grown)

	// Limited: the estimate only holds (or would decrease on loss/overuse).
	if err := bwe.SetApplicationLimited(true); err != nil {
		fatalf("SetApplicationLimited: %v", err)
	}
	if !bwe.ApplicationLimited() {
		fatalf("expected ApplicationLimited to be true")
	}
	round()
	round()
	held := bwe.GetTargetBitrate()
	round()
	if held2 := bwe.GetTargetBitrate(); held2 != held {
		fatalf("expected the target to hold while limited, got %d then %d", held, held2)
	}
	fmt.Printf("limited:     target held at %d bit/s\n", held)

	// Unlimited again: the estimate grows again.
	if err := bwe.SetApplicationLimited(false); err != nil {
		fatalf("SetApplicationLimited: %v", err)
	}
	round()
	round()
	resumed := bwe.GetTargetBitrate()
	if resumed <= held {
		fatalf("expected the target to grow after un-limiting, got %d <= %d", resumed, held)
	}
	fmt.Printf("unlimited:   target grew to %d bit/s\n", resumed)

	fmt.Println("APPLICATION_LIMITED_OK")
}
