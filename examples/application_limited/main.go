// SPDX-FileCopyrightText: 2026 The Pion community <https://pion.ly>
// SPDX-License-Identifier: MIT

// application_limited demonstrates marking a SendSideBWE as application
// limited. While the application throttles its own media (for example when a
// camera drops its frame rate), the reduced traffic must not be interpreted as
// available headroom: GCC may hold or lower the target bitrate in a limited
// phase but never raises it.
package main

import (
	"bytes"
	"fmt"
	"sync"
	"time"

	"github.com/pion/interceptor"
	"github.com/pion/interceptor/pkg/gcc"
	"github.com/pion/interceptor/pkg/twcc"
	"github.com/pion/rtcp"
	"github.com/pion/rtp"
)

const (
	ssrc       uint32 = 4242
	extID      uint8  = 1
	payloadLen        = 1000
)

// memoryWriter stores fully written RTP packets and always reports the real
// wire length on success.
type memoryWriter struct {
	mu      sync.Mutex
	packets [][]byte
}

func (w *memoryWriter) Write(header *rtp.Header, payload []byte, _ interceptor.Attributes) (int, error) {
	pkt, err := (&rtp.Packet{Header: *header, Payload: payload}).Marshal()
	if err != nil {
		return 0, err
	}
	w.mu.Lock()
	w.packets = append(w.packets, pkt)
	w.mu.Unlock()

	return len(pkt), nil
}

func main() {
	// A fixed, monotonic clock keeps the example deterministic and offline.
	now := time.Unix(1_000, 0)
	clock := func() time.Time { return now }

	bwe, err := gcc.NewSendSideBWE(
		gcc.SendSideBWEPacer(gcc.NewNoOpPacer()),
		gcc.SendSideBWENow(clock),
	)
	if err != nil {
		panic(err)
	}
	defer func() {
		if err := bwe.Close(); err != nil {
			panic(err)
		}
	}()

	writer := &memoryWriter{}
	info := &interceptor.StreamInfo{
		SSRC:                ssrc,
		RTPHeaderExtensions: []interceptor.RTPHeaderExtension{{URI: transportCCURI(), ID: int(extID)}},
	}
	rtpWriter := bwe.AddStream(info, writer)
	recorder := twcc.NewRecorder(9000)

	// The estimator updates asynchronously. The public bitrate callback feeds a
	// notifier channel; settle() drains it until no update arrives for a short
	// quiet window, so measurements wait on real events instead of sleeping to
	// guess pipeline progress.
	notify := make(chan struct{}, 256)
	bwe.OnTargetBitrateChange(func(int) {
		select {
		case notify <- struct{}{}:
		default:
		}
	})
	settle := func() {
		overall := time.NewTimer(5 * time.Second)
		defer overall.Stop()
		quiet := time.NewTimer(50 * time.Millisecond)
		defer quiet.Stop()
		for {
			select {
			case <-notify:
				if !quiet.Stop() {
					select {
					case <-quiet.C:
					default:
					}
				}
				quiet.Reset(50 * time.Millisecond)
			case <-quiet.C:
				return
			case <-overall.C:
				return
			}
		}
	}

	sendAndReport := func(seq uint16, arrival time.Time) {
		ext, err := (&rtp.TransportCCExtension{TransportSequence: seq}).Marshal()
		if err != nil {
			panic(err)
		}
		header := &rtp.Header{SSRC: ssrc, SequenceNumber: seq, PayloadType: 96, Marker: true}
		if err := header.SetExtension(extID, ext); err != nil {
			panic(err)
		}
		if _, err := rtpWriter.Write(header, bytes.Repeat([]byte{0xAA}, payloadLen), nil); err != nil {
			panic(err)
		}
		recorder.Record(0, seq, arrival.UnixMicro())
	}

	drainFeedback := func() {
		for _, pkt := range recorder.BuildFeedbackPacket() {
			if err := bwe.WriteRTCP([]rtcp.Packet{pkt}, nil); err != nil {
				panic(err)
			}
		}
	}

	// Normal phase: steady, loss-free traffic grows the target.
	normalStart := bwe.GetTargetBitrate()
	for seq := uint16(1); seq <= 40; seq++ {
		now = now.Add(25 * time.Millisecond)
		sendAndReport(seq, now)
		drainFeedback()
	}
	settle()
	normalTarget := bwe.GetTargetBitrate()
	fmt.Printf("normal phase:        target %d -> %d, limited=%v\n",
		normalStart, normalTarget, bwe.ApplicationLimited())

	// Application-limited phase: the app stops producing as much media. The
	// clamp is carried with each sample, so even batches still in the
	// asynchronous pipelines can never raise the target.
	if err := bwe.SetApplicationLimited(true); err != nil {
		panic(err)
	}
	// The first limited packet closes the still-open normal arrival group. That
	// trailing group is normal data and may produce one final normal update, so
	// drain it before snapshotting the limited baseline. All subsequent groups
	// are fully limited and can only hold or lower the target.
	now = now.Add(25 * time.Millisecond)
	sendAndReport(41, now)
	drainFeedback()
	settle()
	limitedStart := bwe.GetTargetBitrate()
	for seq := uint16(42); seq <= 80; seq++ {
		now = now.Add(25 * time.Millisecond)
		sendAndReport(seq, now)
		drainFeedback()
	}
	settle()
	limitedTarget := bwe.GetTargetBitrate()
	fmt.Printf("limited phase:       target %d -> %d, limited=%v\n",
		limitedStart, limitedTarget, bwe.ApplicationLimited())

	// Leaving the limited phase lets normal samples drive growth again.
	if err := bwe.SetApplicationLimited(false); err != nil {
		panic(err)
	}
	resumeStart := bwe.GetTargetBitrate()
	for seq := uint16(81); seq <= 120; seq++ {
		now = now.Add(25 * time.Millisecond)
		sendAndReport(seq, now)
		drainFeedback()
	}
	settle()
	resumeTarget := bwe.GetTargetBitrate()
	fmt.Printf("normal again:        target %d -> %d, limited=%v\n",
		resumeStart, resumeTarget, bwe.ApplicationLimited())
	fmt.Printf("fully written packets: %d\n", len(writer.packets))

	if limitedTarget > limitedStart {
		panic("application-limited samples must not raise the target")
	}
	if resumeTarget <= resumeStart {
		panic("normal samples after leaving the limited phase should grow the target")
	}

	fmt.Println("APPLICATION_LIMITED_OK")
}

// transportCCURI returns the TWCC header extension URI without importing the
// unexported constant from the gcc package.
func transportCCURI() string {
	return "http://www.ietf.org/id/draft-holmer-rmcat-transport-wide-cc-extensions-01"
}
