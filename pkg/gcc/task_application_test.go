// SPDX-FileCopyrightText: 2026 The Pion community <https://pion.ly>
// SPDX-License-Identifier: MIT

package gcc

import (
	"errors"
	"math"
	"sync"
	"testing"
	"time"

	"github.com/pion/interceptor"
	"github.com/pion/interceptor/internal/cc"
	"github.com/pion/interceptor/internal/ntp"
	"github.com/pion/interceptor/task_support/taskcheck"
	"github.com/pion/rtcp"
	"github.com/pion/rtp"
)

const (
	appTestTWCCExtID      = 1
	appTestInitialBitrate = 1_000_000
	appTestPayloadSize    = 1400
)

var errAppTestInjected = errors.New("injected write failure")

// twccGridBase is aligned to the 64ms TWCC reference time grid and small
// enough to keep reference times inside the 24 bit field.
var twccGridBase = time.Time{}.Add(1 << 22 * 64 * time.Millisecond)

type manualClock struct {
	mu  sync.Mutex
	now time.Time
}

func newManualClock(base time.Time) *manualClock {
	return &manualClock{now: base}
}

func (c *manualClock) Now() time.Time {
	c.mu.Lock()
	defer c.mu.Unlock()

	return c.now
}

func (c *manualClock) advance(d time.Duration) {
	c.mu.Lock()
	defer c.mu.Unlock()
	c.now = c.now.Add(d)
}

// memWriter is an in-memory RTPWriter with injectable failures.
type memWriter struct {
	mu        sync.Mutex
	writes    int
	failNext  error
	shortNext bool
	onWrite   func()
}

func (w *memWriter) Write(header *rtp.Header, payload []byte, _ interceptor.Attributes) (int, error) {
	w.mu.Lock()
	defer w.mu.Unlock()
	if w.onWrite != nil {
		w.onWrite()
	}
	wireLength := header.MarshalSize() + len(payload)
	if err := w.failNext; err != nil {
		w.failNext = nil

		return 0, err
	}
	if w.shortNext {
		w.shortNext = false

		return wireLength - 1, nil
	}
	w.writes++

	return wireLength, nil
}

// recordingPacer records target bitrate updates pushed by the estimator.
type recordingPacer struct {
	*NoOpPacer
	bitrateCh chan int
}

func (p *recordingPacer) SetTargetBitrate(bitrate int) {
	p.bitrateCh <- bitrate
}

// fbPacket describes one packet status in a feedback report. A zero arrival
// means "not received".
type fbPacket struct {
	seq     uint16
	arrival time.Time
}

type sentPacket struct {
	seq uint16
	dep time.Time
}

func arrivedFb(pkts []sentPacket) []fbPacket {
	out := make([]fbPacket, 0, len(pkts))
	for _, p := range pkts {
		out = append(out, fbPacket{seq: p.seq, arrival: p.dep.Add(5 * time.Millisecond)})
	}

	return out
}

// buildTWCCFeedback builds a TWCC report covering the given contiguous
// packets and finalizes its header so it survives a Marshal/Unmarshal round
// trip.
func buildTWCCFeedback(packets []fbPacket) rtcp.Packet {
	firstArrival := time.Time{}
	for _, p := range packets {
		if !p.arrival.IsZero() && (firstArrival.IsZero() || p.arrival.Before(firstArrival)) {
			firstArrival = p.arrival
		}
	}
	var referenceUnits int64
	if !firstArrival.IsZero() {
		referenceUnits = int64(firstArrival.Sub(time.Time{}) / (64 * time.Millisecond))
	}
	refTime := time.Time{}.Add(time.Duration(referenceUnits) * 64 * time.Millisecond)

	chunks := []rtcp.PacketStatusChunk{}
	deltas := []*rtcp.RecvDelta{}
	previousArrival := refTime
	// RecvDelta.Delta is expressed in microseconds; the wire encoding packs
	// it in 250µs units, so small deltas cover [0, 63750]µs.
	for i := 0; i < len(packets); i += 7 {
		end := min(i+7, len(packets))
		chunk := &rtcp.StatusVectorChunk{
			Type:       rtcp.TypeTCCStatusVectorChunk,
			SymbolSize: rtcp.TypeTCCSymbolSizeTwoBit,
		}
		for _, p := range packets[i:end] {
			if p.arrival.IsZero() {
				chunk.SymbolList = append(chunk.SymbolList, rtcp.TypeTCCPacketNotReceived)

				continue
			}
			delta := p.arrival.Sub(previousArrival)
			previousArrival = p.arrival
			units := delta.Microseconds()
			if units >= 0 && units <= 63750 {
				chunk.SymbolList = append(chunk.SymbolList, rtcp.TypeTCCPacketReceivedSmallDelta)
				deltas = append(deltas, &rtcp.RecvDelta{Type: rtcp.TypeTCCPacketReceivedSmallDelta, Delta: units})
			} else {
				chunk.SymbolList = append(chunk.SymbolList, rtcp.TypeTCCPacketReceivedLargeDelta)
				deltas = append(deltas, &rtcp.RecvDelta{Type: rtcp.TypeTCCPacketReceivedLargeDelta, Delta: units})
			}
		}
		chunks = append(chunks, chunk)
	}

	feedback := &rtcp.TransportLayerCC{
		BaseSequenceNumber: packets[0].seq,
		PacketStatusCount:  uint16(len(packets)), //nolint:gosec // G115
		ReferenceTime:      uint32(referenceUnits) & 0xffffff,
		PacketChunks:       chunks,
		RecvDeltas:         deltas,
	}
	feedback.Header = rtcp.Header{
		Type:   rtcp.TypeTransportSpecificFeedback,
		Count:  rtcp.FormatTCC,
		Length: uint16(feedback.MarshalSize()/4 - 1), //nolint:gosec // G115
	}

	return feedback
}

// buildRFC8888Feedback builds an RFC 8888 congestion control feedback report
// covering the given contiguous packets.
func buildRFC8888Feedback(mediaSSRC uint32, reportTime time.Time, packets []fbPacket) rtcp.Packet {
	blocks := make([]rtcp.CCFeedbackMetricBlock, 0, len(packets))
	for _, p := range packets {
		mb := rtcp.CCFeedbackMetricBlock{Received: !p.arrival.IsZero(), ECN: rtcp.ECNNonECT}
		if mb.Received {
			offset := reportTime.Sub(p.arrival)
			mb.ArrivalTimeOffset = uint16(offset * 1024 / time.Second) //nolint:gosec // G115
		}
		blocks = append(blocks, mb)
	}

	return &rtcp.CCFeedbackReport{
		SenderSSRC: 1,
		ReportBlocks: []rtcp.CCFeedbackReportBlock{{
			MediaSSRC:     mediaSSRC,
			BeginSequence: packets[0].seq,
			MetricBlocks:  blocks,
		}},
		ReportTimestamp: ntp.ToNTP32(reportTime),
	}
}

// appBench drives a SendSideBWE through an in-memory writer with real
// marshaled feedback.
type appBench struct {
	c         *taskcheck.C
	bwe       *SendSideBWE
	clock     *manualClock
	writer    *memWriter
	rtpWriter interceptor.RTPWriter
	useTWCC   bool
	ssrc      uint32
	twccSeq   uint16
	rtpSeq    uint16
}

func twccStreamInfo(ssrc uint32) *interceptor.StreamInfo {
	return &interceptor.StreamInfo{
		SSRC:                ssrc,
		RTPHeaderExtensions: []interceptor.RTPHeaderExtension{{URI: transportCCURI, ID: appTestTWCCExtID}},
	}
}

func newAppBench(
	c *taskcheck.C, clock *manualClock, streamInfo *interceptor.StreamInfo, pacer Pacer, useTWCC bool, opts ...Option,
) *appBench {
	writer := &memWriter{}
	opts = append([]Option{SendSideBWEPacer(pacer), SendSideBWENow(clock.Now)}, opts...)
	bwe, err := NewSendSideBWE(opts...)
	if err != nil {
		c.Check(false, "NewSendSideBWE: %v", err)

		return nil
	}
	bench := &appBench{
		c:         c,
		bwe:       bwe,
		clock:     clock,
		writer:    writer,
		useTWCC:   useTWCC,
		ssrc:      streamInfo.SSRC,
		rtpWriter: bwe.AddStream(streamInfo, writer),
	}

	return bench
}

// sendOne sends a single packet at the current clock time.
func (b *appBench) sendOne() (sentPacket, error) {
	header := &rtp.Header{SSRC: b.ssrc, SequenceNumber: b.rtpSeq}
	b.rtpSeq++
	seq := header.SequenceNumber
	if b.useTWCC {
		seq = b.twccSeq
		b.twccSeq++
		ext, err := (&rtp.TransportCCExtension{TransportSequence: seq}).Marshal()
		if err != nil {
			return sentPacket{}, err
		}
		if err := header.SetExtension(appTestTWCCExtID, ext); err != nil {
			return sentPacket{}, err
		}
	}
	dep := b.clock.Now()
	_, err := b.rtpWriter.Write(header, make([]byte, appTestPayloadSize), nil)

	return sentPacket{seq: seq, dep: dep}, err
}

// send transmits n packets, advancing the clock 10ms between packets so every
// packet forms its own departure group.
func (b *appBench) send(n int) []sentPacket {
	out := make([]sentPacket, 0, n)
	for i := 0; i < n; i++ {
		b.clock.advance(10 * time.Millisecond)
		pkt, err := b.sendOne()
		b.c.Check(err == nil, "send: %v", err)
		if err != nil {
			return out
		}
		out = append(out, pkt)
	}

	return out
}

// sendAndForget transmits n packets without collecting them.
func (b *appBench) sendAndForget(n int) {
	for i := 0; i < n; i++ {
		b.clock.advance(time.Millisecond)
		if _, err := b.sendOne(); err != nil {
			b.c.Check(false, "send: %v", err)

			return
		}
	}
}

// feedback marshals and unmarshals a real feedback report for the given
// packets and writes it to the estimator. When flush is true it waits until
// the asynchronous delay pipelines consumed the report.
func (b *appBench) feedback(packets []fbPacket, flush bool) {
	var pkt rtcp.Packet
	if b.useTWCC {
		pkt = buildTWCCFeedback(packets)
	} else {
		pkt = buildRFC8888Feedback(b.ssrc, b.clock.Now().Add(2*time.Second), packets)
	}
	wire, err := pkt.Marshal()
	b.c.Check(err == nil, "marshal feedback: %v", err)
	if err != nil {
		return
	}
	parsed, err := rtcp.Unmarshal(wire)
	b.c.Check(err == nil, "unmarshal feedback: %v", err)
	b.c.Check(len(parsed) == 1, "expected one feedback packet")
	if err != nil || len(parsed) != 1 {
		return
	}
	b.c.Check(b.bwe.WriteRTCP(parsed, nil) == nil, "WriteRTCP failed")
	if flush {
		flushDelayPipe(b.bwe)
	}
}

func (b *appBench) feedbackArrived(pkts []sentPacket) {
	b.feedback(arrivedFb(pkts), true)
}

// round advances the clock and sends three packets whose arrivals track their
// departures, then waits until the feedback is consumed.
func (b *appBench) round() {
	b.clock.advance(220 * time.Millisecond)
	b.feedbackArrived(b.send(3))
}

// flushDelayPipe is an explicit barrier: the sends complete only after the
// arrival group and rate goroutines received (and therefore processed) every
// previously queued batch.
func flushDelayPipe(bwe *SendSideBWE) {
	bwe.delayController.ackPipe <- nil
	bwe.delayController.ackRatePipe <- nil
}

func delayTargetOf(bwe *SendSideBWE) int {
	return bwe.GetStats()["delayTargetBitrate"].(int) //nolint:forcetypeassert
}

func delayMeasurementOf(bwe *SendSideBWE) float64 {
	return bwe.GetStats()["delayMeasurement"].(float64) //nolint:forcetypeassert
}

func lossControllerBitrate(bwe *SendSideBWE) int {
	bwe.lossController.lock.Lock()
	defer bwe.lossController.lock.Unlock()

	return bwe.lossController.bitrate
}

func averageLossOf(bwe *SendSideBWE) float64 {
	bwe.lossController.lock.Lock()
	defer bwe.lossController.lock.Unlock()

	return bwe.lossController.averageLoss
}

func TestApplicationAttribution(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		// The FeedbackAdapter carries the send-time attribution for both
		// feedback types and hands every sent packet to each controller at
		// most once.
		t0 := twccGridBase
		adapter := cc.NewFeedbackAdapter()
		hdr := &rtp.Header{SSRC: 1, SequenceNumber: 1}
		ext, err := (&rtp.TransportCCExtension{TransportSequence: 1}).Marshal()
		c.Check(err == nil, "marshal ext: %v", err)
		c.Check(hdr.SetExtension(appTestTWCCExtID, ext) == nil, "set ext")
		attrs := interceptor.Attributes{}
		attrs.Set(cc.TwccExtensionAttributesKey, uint8(appTestTWCCExtID))
		c.Check(adapter.OnSentWithAttribution(t0, hdr, 100, attrs, true, 7) == nil, "OnSent")

		twccFeedback := func(symbol uint16, deltas ...*rtcp.RecvDelta) *rtcp.TransportLayerCC {
			feedback := &rtcp.TransportLayerCC{
				BaseSequenceNumber: 1,
				PacketStatusCount:  1,
				ReferenceTime:      1,
				PacketChunks: []rtcp.PacketStatusChunk{&rtcp.StatusVectorChunk{
					Type:       rtcp.TypeTCCStatusVectorChunk,
					SymbolSize: rtcp.TypeTCCSymbolSizeTwoBit,
					SymbolList: []uint16{symbol},
				}},
				RecvDeltas: deltas,
			}
			feedback.Header = rtcp.Header{
				Type:   rtcp.TypeTransportSpecificFeedback,
				Count:  rtcp.FormatTCC,
				Length: uint16(feedback.MarshalSize()/4 - 1), //nolint:gosec // G115
			}

			return feedback
		}

		acks, err := adapter.OnTransportCCFeedback(t0, twccFeedback(
			rtcp.TypeTCCPacketReceivedSmallDelta, &rtcp.RecvDelta{Type: rtcp.TypeTCCPacketReceivedSmallDelta, Delta: 4},
		))
		c.Check(err == nil, "feedback: %v", err)
		gotOk1 := len(acks) == 1
		c.Check(gotOk1, "expected one ack")
		if gotOk1 {
			c.Check(acks[0].AppLimited, "TWCC ack must keep the send-time limited attribution")
			c.Check(acks[0].Phase == 7, "TWCC ack must keep the send-time phase, got %d", acks[0].Phase)
			c.Check(acks[0].LossSample && acks[0].DelaySample, "first report must sample both controllers")
		}
		acks, err = adapter.OnTransportCCFeedback(t0, twccFeedback(
			rtcp.TypeTCCPacketReceivedSmallDelta, &rtcp.RecvDelta{Type: rtcp.TypeTCCPacketReceivedSmallDelta, Delta: 4},
		))
		c.Check(err == nil, "feedback: %v", err)
		gotOk2 := len(acks) == 1
		c.Check(gotOk2, "expected one ack")
		if gotOk2 {
			c.Check(!acks[0].LossSample && !acks[0].DelaySample, "duplicate report must not resample")
			c.Check(acks[0].AppLimited && acks[0].Phase == 7, "attribution must survive duplicates")
		}

		// First lost, later received: one loss sample, then one delay
		// sample, but never a second loss sample.
		adapter = cc.NewFeedbackAdapter()
		c.Check(adapter.OnSentWithAttribution(t0, hdr, 100, attrs, true, 3) == nil, "OnSent")
		acks, err = adapter.OnTransportCCFeedback(t0, twccFeedback(rtcp.TypeTCCPacketNotReceived))
		c.Check(err == nil, "feedback: %v", err)
		gotOk3 := len(acks) == 1
		c.Check(gotOk3, "expected one ack")
		if gotOk3 {
			c.Check(acks[0].LossSample && !acks[0].DelaySample, "first lost report must sample loss only")
		}
		acks, err = adapter.OnTransportCCFeedback(t0, twccFeedback(
			rtcp.TypeTCCPacketReceivedSmallDelta, &rtcp.RecvDelta{Type: rtcp.TypeTCCPacketReceivedSmallDelta, Delta: 4},
		))
		c.Check(err == nil, "feedback: %v", err)
		gotOk4 := len(acks) == 1
		c.Check(gotOk4, "expected one ack")
		if gotOk4 {
			c.Check(!acks[0].LossSample && acks[0].DelaySample, "late arrival must sample delay only")
			c.Check(acks[0].AppLimited && acks[0].Phase == 3, "late arrival must keep the original attribution")
		}
		acks, err = adapter.OnTransportCCFeedback(t0, twccFeedback(rtcp.TypeTCCPacketNotReceived))
		c.Check(err == nil, "feedback: %v", err)
		gotOk5 := len(acks) == 1
		c.Check(gotOk5, "expected one ack")
		if gotOk5 {
			c.Check(!acks[0].LossSample && !acks[0].DelaySample, "late loss report must not resample")
		}

		// RFC 8888 reports carry the same attribution.
		adapter = cc.NewFeedbackAdapter()
		rfc8888Header := &rtp.Header{SSRC: 42, SequenceNumber: 500}
		c.Check(adapter.OnSentWithAttribution(t0, rfc8888Header, 120, nil, true, 5) == nil, "OnSent")
		report := &rtcp.CCFeedbackReport{
			SenderSSRC: 1,
			ReportBlocks: []rtcp.CCFeedbackReportBlock{{
				MediaSSRC:     42,
				BeginSequence: 500,
				MetricBlocks:  []rtcp.CCFeedbackMetricBlock{{Received: true, ArrivalTimeOffset: 100}},
			}},
			ReportTimestamp: ntp.ToNTP32(time.Unix(1_700_000_000, 0)),
		}
		wire, err := report.Marshal()
		c.Check(err == nil, "marshal: %v", err)
		parsed, err := rtcp.Unmarshal(wire)
		c.Check(err == nil, "unmarshal: %v", err)
		acks = nil
		gotOk6 := len(parsed) == 1
		c.Check(gotOk6, "packet count")
		if gotOk6 {
			ccReport, ok := parsed[0].(*rtcp.CCFeedbackReport)
			c.Check(ok, "report type")
			if ok {
				acks = adapter.OnRFC8888Feedback(t0, ccReport)
			}
		}
		gotOk7 := len(acks) == 1
		c.Check(gotOk7, "expected one ack")
		if gotOk7 {
			c.Check(acks[0].AppLimited && acks[0].Phase == 5, "RFC8888 ack must keep the send-time attribution")
			c.Check(acks[0].LossSample && acks[0].DelaySample, "first RFC8888 report must sample both controllers")
		}
		// Feedback for a sequence number that was never sent produces nothing.
		report.ReportBlocks[0].BeginSequence = 600
		acks = adapter.OnRFC8888Feedback(t0, report)
		c.Check(len(acks) == 0, "never-sent sequence numbers must not produce samples")

		// Arrival groups never span phases and rate windows never mix bytes
		// of different phases.
		groupIn := make(chan []cc.Acknowledgment)
		groups := make(chan arrivalGroup, 8)
		accumulator := newArrivalGroupAccumulator()
		accumulatorDone := make(chan struct{})
		go func() {
			accumulator.run(groupIn, func(g arrivalGroup) { groups <- g })
			close(accumulatorDone)
		}()
		groupAcks := []cc.Acknowledgment{}
		for i, phase := range []uint64{0, 0, 1, 1, 2, 2} {
			groupAcks = append(groupAcks, cc.Acknowledgment{
				SequenceNumber: uint16(i), //nolint:gosec // G115
				Departure:      t0.Add(time.Duration(i) * time.Millisecond),
				Arrival:        t0.Add(time.Duration(i)*time.Millisecond + 2*time.Millisecond),
				Phase:          phase,
				AppLimited:     phase == 1,
			})
		}
		// A departure gap in the last packet closes the trailing group.
		groupAcks = append(groupAcks, cc.Acknowledgment{
			SequenceNumber: 6,
			Departure:      t0.Add(20 * time.Millisecond),
			Arrival:        t0.Add(22 * time.Millisecond),
			Phase:          2,
		})
		groupIn <- groupAcks
		close(groupIn)
		<-accumulatorDone
		collected := []arrivalGroup{}
		close(groups)
		for g := range groups {
			collected = append(collected, g)
		}
		gotOk8 := len(collected) == 3
		c.Check(gotOk8, "expected one group per phase, got %d", len(collected))
		if gotOk8 {
			c.Check(collected[0].phase == 0 && !collected[0].appLimited, "group 0 attribution")
			c.Check(collected[1].phase == 1 && collected[1].appLimited, "group 1 attribution")
			c.Check(collected[2].phase == 2 && !collected[2].appLimited, "group 2 attribution")
		}

		rateIn := make(chan []cc.Acknowledgment)
		rates := make(chan int, 8)
		rateDone := make(chan struct{})
		go func() {
			newRateCalculator(500*time.Millisecond).run(rateIn, func(r int) { rates <- r })
			close(rateDone)
		}()
		rateIn <- []cc.Acknowledgment{
			{Arrival: t0, Size: 1000, Phase: 0},
			{Arrival: t0.Add(100 * time.Millisecond), Size: 1000, Phase: 0},
		}
		rateIn <- []cc.Acknowledgment{{Arrival: t0.Add(200 * time.Millisecond), Size: 500, Phase: 1}}
		close(rateIn)
		<-rateDone
		close(rates)
		collectedRates := []int{}
		for r := range rates {
			collectedRates = append(collectedRates, r)
		}
		gotOk9 := len(collectedRates) == 3
		c.Check(gotOk9, "expected three rate updates, got %d", len(collectedRates))
		if gotOk9 {
			c.Check(collectedRates[2] == 500*8,
				"rate window must reset at the phase boundary, got %d", collectedRates[2])
		}

		// End to end: mixed phases through the estimator. The arrival offset
		// jumps by 100ms at the phase boundary; no cross-phase arrival delta
		// may be measured.
		clock := newManualClock(twccGridBase)
		bench := newAppBench(c, clock, twccStreamInfo(21), NewNoOpPacer(), true,
			SendSideBWEInitialBitrate(appTestInitialBitrate))
		if bench == nil {
			return
		}
		bench.feedbackArrived(bench.send(3))
		c.Check(delayMeasurementOf(bench.bwe) == 0, "no cross-phase measurement expected")
		c.Check(bench.bwe.SetApplicationLimited(true) == nil, "limit")
		clock.advance(220 * time.Millisecond)
		jumped := bench.send(3)
		jumpedFb := make([]fbPacket, 0, len(jumped))
		for _, p := range jumped {
			jumpedFb = append(jumpedFb, fbPacket{seq: p.seq, arrival: p.dep.Add(105 * time.Millisecond)})
		}
		bench.feedback(jumpedFb, true)
		c.Check(delayMeasurementOf(bench.bwe) == 0,
			"arrival deltas across a phase boundary must not be measured, got %v", delayMeasurementOf(bench.bwe))
		c.Check(bench.bwe.SetApplicationLimited(false) == nil, "unlimit")
		clock.advance(220 * time.Millisecond)
		stabilized := bench.send(3)
		stabilizedFb := make([]fbPacket, 0, len(stabilized))
		for _, p := range stabilized {
			stabilizedFb = append(stabilizedFb, fbPacket{seq: p.seq, arrival: p.dep.Add(105 * time.Millisecond)})
		}
		bench.feedback(stabilizedFb, true)
		c.Check(delayMeasurementOf(bench.bwe) == 0,
			"arrival deltas across a phase boundary must not be measured, got %v", delayMeasurementOf(bench.bwe))
		c.Check(delayTargetOf(bench.bwe) > appTestInitialBitrate,
			"unlimited phases must still grow the delay target")
		c.Check(bench.bwe.Close() == nil, "close")

		// Failed and short writes must not become feedback-able samples.
		clock = newManualClock(twccGridBase)
		bench = newAppBench(c, clock, twccStreamInfo(22), NewNoOpPacer(), true,
			SendSideBWEInitialBitrate(appTestInitialBitrate))
		if bench == nil {
			return
		}
		bench.writer.failNext = errAppTestInjected
		_, err = bench.sendOne()
		c.Check(err != nil, "injected write failure must be returned")
		bench.writer.shortNext = true
		_, err = bench.sendOne()
		c.Check(err != nil, "short write must be reported")
		sent := bench.send(2)
		bench.feedback([]fbPacket{
			{seq: 0}, // failed write, never recorded
			{seq: 1}, // short write, never recorded
			{seq: 2, arrival: sent[0].dep.Add(5 * time.Millisecond)},
			{seq: 3, arrival: sent[1].dep.Add(5 * time.Millisecond)},
		}, true)
		c.Check(averageLossOf(bench.bwe) == 0,
			"failed or short writes must not become loss samples, got %v", averageLossOf(bench.bwe))
		bench.feedback([]fbPacket{{seq: 10}, {seq: 11}, {seq: 12}}, true)
		c.Check(averageLossOf(bench.bwe) == 0,
			"never-sent sequence numbers must not produce samples, got %v", averageLossOf(bench.bwe))
		c.Check(bench.bwe.Close() == nil, "close")

		// Late, duplicate and conflicting reports must not resample; a packet
		// first reported lost and later received feeds delay once but never
		// loss again.
		clock = newManualClock(twccGridBase)
		bench = newAppBench(c, clock, twccStreamInfo(23), NewNoOpPacer(), true,
			SendSideBWEInitialBitrate(appTestInitialBitrate))
		if bench == nil {
			return
		}
		first := bench.send(5)
		firstFb := arrivedFb(first)
		bench.feedback(firstFb, true)
		c.Check(averageLossOf(bench.bwe) == 0, "no loss expected")
		lossAfterFirst := lossControllerBitrate(bench.bwe)
		clock.advance(250 * time.Millisecond)
		bench.feedback(firstFb, true) // duplicate report
		c.Check(averageLossOf(bench.bwe) == 0, "duplicate report must not resample")
		c.Check(lossControllerBitrate(bench.bwe) == lossAfterFirst,
			"duplicate report must not grow the loss target again")
		lostFb := make([]fbPacket, 0, len(first))
		for _, p := range first {
			lostFb = append(lostFb, fbPacket{seq: p.seq})
		}
		bench.feedback(lostFb, true) // late conflicting loss reports
		c.Check(averageLossOf(bench.bwe) == 0,
			"late loss reports for arrived packets must not resample, got %v", averageLossOf(bench.bwe))

		second := bench.send(5)
		secondFb := make([]fbPacket, 0, len(second))
		for i, p := range second {
			if i == 2 {
				secondFb = append(secondFb, fbPacket{seq: p.seq}) // reported lost
			} else {
				secondFb = append(secondFb, fbPacket{seq: p.seq, arrival: p.dep.Add(5 * time.Millisecond)})
			}
		}
		bench.feedback(secondFb, true)
		lossAfterLost := averageLossOf(bench.bwe)
		c.Check(lossAfterLost > 0, "first lost report must feed the loss controller")
		clock.advance(250 * time.Millisecond)
		bench.feedback([]fbPacket{{seq: second[2].seq, arrival: second[2].dep.Add(500 * time.Millisecond)}}, true)
		c.Check(averageLossOf(bench.bwe) == lossAfterLost,
			"late arrival of a lost packet must not re-enter the loss controller (%v != %v)",
			averageLossOf(bench.bwe), lossAfterLost)
		c.Check(bench.bwe.Close() == nil, "close")

		// Two full TWCC sequence number wraparounds: attribution follows the
		// latest send of a sequence number, evicted and never-sent sequence
		// numbers produce no samples.
		clock = newManualClock(twccGridBase)
		bench = newAppBench(c, clock, twccStreamInfo(24), NewNoOpPacer(), true,
			SendSideBWEInitialBitrate(appTestInitialBitrate))
		if bench == nil {
			return
		}
		bench.sendAndForget(2 * 65536)
		c.Check(bench.bwe.SetApplicationLimited(true) == nil, "limit")
		wrapped := bench.send(6) // sequence numbers 0..5 of the third wrap
		wrapFb := make([]fbPacket, 0, 1001)
		for i := 0; i <= 1000; i++ {
			pkt := fbPacket{seq: uint16(i)} //nolint:gosec // G115
			if i < len(wrapped) {
				pkt.arrival = wrapped[i].dep.Add(5 * time.Millisecond)
			}
			wrapFb = append(wrapFb, pkt)
		}
		bench.feedback(wrapFb, true)
		c.Check(averageLossOf(bench.bwe) == 0,
			"evicted or never-sent sequence numbers must not produce samples, got %v", averageLossOf(bench.bwe))
		c.Check(lossControllerBitrate(bench.bwe) == appTestInitialBitrate,
			"samples from the limited wrap must not raise the loss target")
		c.Check(delayTargetOf(bench.bwe) == appTestInitialBitrate,
			"samples from the limited wrap must not raise the delay target")
		c.Check(bench.bwe.SetApplicationLimited(false) == nil, "unlimit")
		more := bench.send(3)
		bench.feedbackArrived(more)
		c.Check(delayTargetOf(bench.bwe) == int(1.08*appTestInitialBitrate),
			"unlimited samples after the wrap must grow the delay target again, got %d",
			delayTargetOf(bench.bwe))
		c.Check(bench.bwe.Close() == nil, "close")

		// Toggling inside the writer callback: the packet being written keeps
		// the phase it started with.
		clock = newManualClock(twccGridBase)
		bench = newAppBench(c, clock, twccStreamInfo(25), NewNoOpPacer(), true,
			SendSideBWEInitialBitrate(appTestInitialBitrate))
		if bench == nil {
			return
		}
		toggled := false
		bench.writer.onWrite = func() {
			if !toggled {
				toggled = true
				_ = bench.bwe.SetApplicationLimited(true)
			}
		}
		callbackPkts := make([]sentPacket, 0, 4)
		for i := 0; i < 3; i++ { // same departure time: a single departure group
			pkt, sendErr := bench.sendOne()
			gotOk10 := sendErr == nil
			c.Check(gotOk10, "send: %v", sendErr)
			if gotOk10 {
				return
			}
			callbackPkts = append(callbackPkts, pkt)
		}
		c.Check(toggled && bench.bwe.ApplicationLimited(), "writer callback must have toggled the state")
		bench.feedback(arrivedFb(callbackPkts), true)
		c.Check(lossControllerBitrate(bench.bwe) == int(increaseFactor*appTestInitialBitrate),
			"the packet sent during the toggling callback must keep its unlimited attribution, got %d",
			lossControllerBitrate(bench.bwe))
		pkt, err := bench.sendOne()
		c.Check(err == nil, "send: %v", err)
		bench.feedback(arrivedFb([]sentPacket{pkt}), true)
		c.Check(lossControllerBitrate(bench.bwe) == int(increaseFactor*appTestInitialBitrate),
			"later packets must be limited and hold the loss target, got %d", lossControllerBitrate(bench.bwe))
		c.Check(bench.bwe.Close() == nil, "close")

		// Querying and toggling inside the bitrate change callback must not
		// deadlock.
		clock = newManualClock(twccGridBase)
		bench = newAppBench(c, clock, twccStreamInfo(26), NewNoOpPacer(), true,
			SendSideBWEInitialBitrate(appTestInitialBitrate))
		if bench == nil {
			return
		}
		callbackRan := make(chan struct{}, 1)
		var toggleOnce sync.Once
		bench.bwe.OnTargetBitrateChange(func(int) {
			_ = bench.bwe.ApplicationLimited()
			toggleOnce.Do(func() { _ = bench.bwe.SetApplicationLimited(true) })
			select {
			case callbackRan <- struct{}{}:
			default:
			}
		})
		bench.round()
		bench.round()
		select {
		case <-callbackRan:
			c.Check(true, "bitrate change callback ran")
		case <-time.After(10 * time.Second):
			c.Check(false, "bitrate change callback did not run")
		}
		c.Check(bench.bwe.ApplicationLimited(), "toggle from the bitrate callback must take effect")
		c.Check(bench.bwe.Close() == nil, "close")

		// RFC 8888 feedback end to end: dedup, loss-then-arrival and limited
		// attribution behave the same as with TWCC.
		clock = newManualClock(time.Unix(1_700_000_000, 0))
		bench = newAppBench(c, clock, &interceptor.StreamInfo{SSRC: 7}, NewNoOpPacer(), false,
			SendSideBWEInitialBitrate(appTestInitialBitrate))
		if bench == nil {
			return
		}
		bench.feedbackArrived(bench.send(5))
		c.Check(averageLossOf(bench.bwe) == 0, "no loss expected")
		c.Check(lossControllerBitrate(bench.bwe) == int(increaseFactor*appTestInitialBitrate),
			"RFC8888 loss samples must grow the loss target, got %d", lossControllerBitrate(bench.bwe))
		c.Check(bench.bwe.SetApplicationLimited(true) == nil, "limit")
		clock.advance(250 * time.Millisecond)
		bench.feedbackArrived(bench.send(3))
		c.Check(lossControllerBitrate(bench.bwe) == int(increaseFactor*appTestInitialBitrate),
			"limited RFC8888 samples must hold the loss target, got %d", lossControllerBitrate(bench.bwe))
		lost := bench.send(5)
		rfcLostFb := make([]fbPacket, 0, len(lost))
		for i, p := range lost {
			if i == 2 {
				rfcLostFb = append(rfcLostFb, fbPacket{seq: p.seq})
			} else {
				rfcLostFb = append(rfcLostFb, fbPacket{seq: p.seq, arrival: p.dep.Add(5 * time.Millisecond)})
			}
		}
		bench.feedback(rfcLostFb, true)
		rfcLoss := averageLossOf(bench.bwe)
		c.Check(rfcLoss > 0, "RFC8888 lost report must feed the loss controller")
		bench.feedback(rfcLostFb, true) // duplicate
		c.Check(averageLossOf(bench.bwe) == rfcLoss, "duplicate RFC8888 report must not resample")
		bench.feedback([]fbPacket{{seq: lost[2].seq, arrival: lost[2].dep.Add(500 * time.Millisecond)}}, true)
		c.Check(averageLossOf(bench.bwe) == rfcLoss,
			"late RFC8888 arrival of a lost packet must not re-enter the loss controller")
		c.Check(bench.bwe.Close() == nil, "close")
	})
}

func TestApplicationControl(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		clock := newManualClock(twccGridBase)
		bench := newAppBench(c, clock, twccStreamInfo(31), NewNoOpPacer(), true,
			SendSideBWEInitialBitrate(appTestInitialBitrate))
		if bench == nil {
			return
		}
		bwe := bench.bwe

		// Unlimited baseline: the delay target grows.
		previous := appTestInitialBitrate
		bench.round() // initializes the delay pipeline
		for i := 0; i < 3; i++ {
			bench.round()
			target := delayTargetOf(bwe)
			c.Check(target > previous, "unlimited round must grow the delay target (%d <= %d)", target, previous)
			previous = target
		}

		// While limited, neither target may grow.
		c.Check(bwe.SetApplicationLimited(true) == nil, "limit")
		bench.round() // may still include the straddling unlimited group
		heldDelay := delayTargetOf(bwe)
		heldLoss := lossControllerBitrate(bwe)
		heldTarget := bwe.GetTargetBitrate()
		bench.round()
		c.Check(delayTargetOf(bwe) == heldDelay, "limited round must hold the delay target")
		c.Check(lossControllerBitrate(bwe) == heldLoss, "limited round must hold the loss target")
		bench.round()
		c.Check(delayTargetOf(bwe) == heldDelay, "limited round must hold the delay target")
		c.Check(lossControllerBitrate(bwe) == heldLoss, "limited round must hold the loss target")
		c.Check(bwe.GetTargetBitrate() == heldTarget, "limited rounds must not grow the merged target")

		// Loss induced decreases still apply while limited.
		clock.advance(220 * time.Millisecond)
		lossy := bench.send(10)
		lossyFb := make([]fbPacket, 0, len(lossy))
		for i, p := range lossy {
			if i%2 == 0 {
				lossyFb = append(lossyFb, fbPacket{seq: p.seq, arrival: p.dep.Add(5 * time.Millisecond)})
			} else {
				lossyFb = append(lossyFb, fbPacket{seq: p.seq})
			}
		}
		bench.feedback(lossyFb, true)
		c.Check(lossControllerBitrate(bwe) < heldLoss,
			"loss induced decrease must apply while limited (%d !< %d)", lossControllerBitrate(bwe), heldLoss)
		c.Check(delayTargetOf(bwe) == heldDelay, "delay target must still hold while limited")
		c.Check(bwe.GetTargetBitrate() < heldTarget, "merged target must follow the loss decrease")

		// After un-limiting, normal samples grow again.
		c.Check(bwe.SetApplicationLimited(false) == nil, "unlimit")
		before := delayTargetOf(bwe)
		bench.round()
		grown := delayTargetOf(bwe)
		c.Check(grown > before, "unlimited samples after un-limiting must grow again (%d <= %d)", grown, before)
		bench.round()
		c.Check(delayTargetOf(bwe) > grown, "growth must continue")

		// Updates queued in the asynchronous pipelines keep the attribution
		// of their samples, even if the state flips before they are
		// delivered.
		c.Check(bwe.SetApplicationLimited(true) == nil, "limit")
		bench.round() // straddling unlimited group may increase once
		t2 := delayTargetOf(bwe)
		bench.round() // fully limited, must hold
		c.Check(delayTargetOf(bwe) == t2, "limited round must hold the delay target")

		bwe.lock.Lock()
		clock.advance(570 * time.Millisecond)
		bench.feedback(arrivedFb(bench.send(3)), false) // queued behind the held lock
		c.Check(bwe.SetApplicationLimited(false) == nil, "unlimit while updates are stuck")
		bwe.lock.Unlock()
		flushDelayPipe(bwe)
		c.Check(delayTargetOf(bwe) == t2,
			"stuck limited updates must keep their limited attribution (%d != %d)", delayTargetOf(bwe), t2)

		clock.advance(570 * time.Millisecond)
		bench.feedbackArrived(bench.send(3))
		want := int(math.Pow(1.08, 1.0) * float64(t2))
		c.Check(delayTargetOf(bwe) == want,
			"exactly one increase must be applied after un-limiting (%d != %d)", delayTargetOf(bwe), want)
		c.Check(bwe.Close() == nil, "close")
	})
}

func TestApplicationLifecycle(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		_, err := NewSendSideBWE(SendSideBWENow(nil))
		c.Check(err != nil, "nil now function must be rejected")

		clock := newManualClock(twccGridBase)
		bench := newAppBench(c, clock, twccStreamInfo(41), NewNoOpPacer(), true,
			SendSideBWEInitialBitrate(appTestInitialBitrate))
		if bench == nil {
			return
		}
		bwe := bench.bwe

		c.Check(!bwe.ApplicationLimited(), "default application limited state must be false")
		_, id0 := bwe.phase.snapshot()
		c.Check(id0 == 0, "initial phase id = %d, want 0", id0)

		c.Check(bwe.SetApplicationLimited(true) == nil, "limit")
		c.Check(bwe.ApplicationLimited(), "state must be limited")
		_, id1 := bwe.phase.snapshot()
		c.Check(id1 == id0+1, "a real toggle must establish a new phase (%d != %d+1)", id1, id0)

		c.Check(bwe.SetApplicationLimited(true) == nil, "no-op limit")
		_, id2 := bwe.phase.snapshot()
		c.Check(id2 == id1, "a no-op set must not establish a new phase (%d != %d)", id2, id1)

		c.Check(bwe.SetApplicationLimited(false) == nil, "unlimit")
		c.Check(!bwe.ApplicationLimited(), "state must be unlimited")
		_, id3 := bwe.phase.snapshot()
		c.Check(id3 == id2+1, "a real toggle must establish a new phase (%d != %d+1)", id3, id2)

		// The configured clock drives the loss controller.
		bench.feedbackArrived(bench.send(3))
		bwe.lossController.lock.Lock()
		lastLossUpdate := bwe.lossController.lastLossUpdate
		bwe.lossController.lock.Unlock()
		c.Check(lastLossUpdate.Equal(clock.Now()),
			"loss controller must use the configured clock (%v != %v)", lastLossUpdate, clock.Now())
		c.Check(bwe.Close() == nil, "close")

		// Close waits for in-flight control work before releasing.
		pacer := &recordingPacer{NoOpPacer: NewNoOpPacer(), bitrateCh: make(chan int, 8)}
		clock = newManualClock(twccGridBase)
		bench = newAppBench(c, clock, twccStreamInfo(42), pacer, true,
			SendSideBWEInitialBitrate(appTestInitialBitrate))
		if bench == nil {
			return
		}
		bench.round()
		bench.round()
		for drained := false; !drained; { // drain earlier pacer notifications
			select {
			case <-pacer.bitrateCh:
			default:
				drained = true
			}
		}
		bench.bwe.lock.Lock()
		clock.advance(220 * time.Millisecond)
		bench.feedback(arrivedFb(bench.send(3)), false) // in-flight, stuck behind the lock
		closeDone := make(chan error, 1)
		go func() { closeDone <- bench.bwe.Close() }()
		bench.bwe.lock.Unlock()
		select {
		case err := <-closeDone:
			c.Check(err == nil, "Close: %v", err)
		case <-time.After(10 * time.Second):
			c.Check(false, "Close did not return")

			return
		}
		select {
		case bitrate := <-pacer.bitrateCh:
			c.Check(bitrate > 0, "in-flight control update must reach the pacer before Close returns")
		default:
			c.Check(false, "Close returned before in-flight control work finished")
		}

		// After Close, state changes and feedback are rejected.
		err = bench.bwe.SetApplicationLimited(true)
		c.Check(errors.Is(err, ErrSendSideBWEClosed),
			"SetApplicationLimited after Close must return ErrSendSideBWEClosed, got %v", err)
		err = bench.bwe.WriteRTCP(nil, nil)
		c.Check(errors.Is(err, ErrSendSideBWEClosed),
			"WriteRTCP after Close must return ErrSendSideBWEClosed, got %v", err)
	})
}
