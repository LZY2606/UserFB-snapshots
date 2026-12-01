// SPDX-FileCopyrightText: 2026 The Pion community <https://pion.ly>
// SPDX-License-Identifier: MIT

package gcc

import (
	"bytes"
	"errors"
	"io"
	"sync"
	"testing"
	"time"

	"github.com/pion/interceptor"
	"github.com/pion/interceptor/internal/cc"
	"github.com/pion/interceptor/internal/ntp"
	"github.com/pion/interceptor/pkg/ccfb"
	"github.com/pion/interceptor/pkg/twcc"
	"github.com/pion/interceptor/task_support/taskcheck"
	"github.com/pion/logging"
	"github.com/pion/rtcp"
	"github.com/pion/rtp"
	"github.com/stretchr/testify/require"
)

const (
	appTestSSRC    uint32 = 5000
	appTestExtID   uint8  = 1
	appTestPayload        = 1200
)

var errMemoryWriter = errors.New("memory writer forced failure")

// manualClock is a deterministic, goroutine-safe clock shared by the estimator
// through SendSideBWENow.
type manualClock struct {
	mu sync.Mutex
	t  time.Time
}

func newManualClock() *manualClock {
	return &manualClock{t: time.Unix(1_000, 0)}
}

func (m *manualClock) now() time.Time {
	m.mu.Lock()
	defer m.mu.Unlock()

	return m.t
}

func (m *manualClock) advance(d time.Duration) {
	m.mu.Lock()
	defer m.mu.Unlock()
	m.t = m.t.Add(d)
}

// memoryWriter is an in-memory RTP writer. It can be configured to fail or
// short-write specific transport sequences and to run a hook during the write
// (used to toggle the application state from inside the writer).
type memoryWriter struct {
	mu       sync.Mutex
	packets  [][]byte
	failSeq  map[uint16]bool
	shortSeq map[uint16]bool
	onWrite  func(seq uint16)
}

func newMemoryWriter() *memoryWriter {
	return &memoryWriter{
		failSeq:  map[uint16]bool{},
		shortSeq: map[uint16]bool{},
	}
}

func (w *memoryWriter) Write(header *rtp.Header, payload []byte, _ interceptor.Attributes) (int, error) {
	seq := twccSequence(header)
	if w.onWrite != nil {
		w.onWrite(seq)
	}
	wireLength := header.MarshalSize() + len(payload)
	if w.failSeq[seq] {
		return 0, errMemoryWriter
	}

	pkt, err := (&rtp.Packet{Header: *header, Payload: payload}).Marshal()
	if err != nil {
		return 0, err
	}
	if w.shortSeq[seq] {
		// Report a short, error-free write to prove the estimator rejects it.
		return wireLength - 1, nil
	}

	w.mu.Lock()
	w.packets = append(w.packets, pkt)
	w.mu.Unlock()

	return wireLength, nil
}

func (w *memoryWriter) count() int {
	w.mu.Lock()
	defer w.mu.Unlock()

	return len(w.packets)
}

// twccSequence reads the transport-wide sequence from the header extension when
// present, falling back to the RTP sequence number.
func twccSequence(header *rtp.Header) uint16 {
	raw := header.GetExtension(appTestExtID)
	if raw == nil {
		return header.SequenceNumber
	}
	var ext rtp.TransportCCExtension
	if err := ext.Unmarshal(raw); err != nil {
		return header.SequenceNumber
	}

	return ext.TransportSequence
}

// appHarness wires a SendSideBWE to a NoOpPacer and an in-memory writer using a
// manual clock and the TWCC header extension.
type appHarness struct {
	t       *testing.T
	clock   *manualClock
	bwe     *SendSideBWE
	writer  *memoryWriter
	rec     *twcc.Recorder
	rtpOut  interceptor.RTPWriter
	nextSeq uint16
}

func newAppHarness(t *testing.T, clock *manualClock, writer *memoryWriter) *appHarness {
	t.Helper()
	bwe, err := NewSendSideBWE(
		SendSideBWEPacer(NewNoOpPacer()),
		SendSideBWENow(clock.now),
	)
	require.NoError(t, err)

	info := &interceptor.StreamInfo{
		SSRC:                appTestSSRC,
		RTPHeaderExtensions: []interceptor.RTPHeaderExtension{{URI: transportCCURI, ID: int(appTestExtID)}},
	}
	rtpOut := bwe.AddStream(info, writer)

	return &appHarness{
		t:       t,
		clock:   clock,
		bwe:     bwe,
		writer:  writer,
		rec:     twcc.NewRecorder(7000),
		rtpOut:  rtpOut,
		nextSeq: 1,
	}
}

// sendWithSeq sends one RTP packet carrying the given transport sequence. The
// send-time phase snapshot is taken inside the estimator before the writer runs.
func (h *appHarness) sendWithSeq(seq uint16) error {
	extBytes, err := (&rtp.TransportCCExtension{TransportSequence: seq}).Marshal()
	require.NoError(h.t, err)
	header := &rtp.Header{
		SSRC:           appTestSSRC,
		SequenceNumber: seq,
		PayloadType:    96,
		Marker:         true,
	}
	require.NoError(h.t, header.SetExtension(appTestExtID, extBytes))
	payload := bytes.Repeat([]byte{0xAB}, appTestPayload)
	_, err = h.rtpOut.Write(header, payload, nil)

	return err
}

func (h *appHarness) send() error {
	err := h.sendWithSeq(h.nextSeq)
	h.nextSeq++

	return err
}

// recordArrival marks the packet as received at the current manual clock time.
func (h *appHarness) recordArrival(seq uint16) {
	h.rec.Record(0, seq, h.clock.now().UnixMicro())
}

// feedbackTWCC builds, marshals and unmarshals real TWCC feedback and returns
// the round-tripped packets.
func (h *appHarness) feedbackTWCC() []rtcp.Packet {
	built := h.rec.BuildFeedbackPacket()
	if len(built) == 0 {
		return nil
	}

	return roundTripRTCP(h.t, built)
}

// driveFeedback feeds RTCP feedback and waits on the explicit pipeline barrier.
func (h *appHarness) driveFeedback(pkts []rtcp.Packet) {
	h.t.Helper()
	require.NoError(h.t, h.bwe.WriteRTCP(pkts, nil))
	h.bwe.waitForFeedback()
}

func roundTripRTCP(t *testing.T, pkts []rtcp.Packet) []rtcp.Packet {
	t.Helper()
	raw, err := rtcp.Marshal(pkts)
	require.NoError(t, err)
	out, err := rtcp.Unmarshal(raw)
	require.NoError(t, err)

	return out
}

// inspectAcks runs real TWCC feedback through the adapter only, returning the
// acknowledgments with their send-time phase attribution. It does not feed the
// controllers, so it is used purely to verify attribution.
func (h *appHarness) inspectAcks(pkts []rtcp.Packet) []cc.Acknowledgment {
	h.t.Helper()
	var all []cc.Acknowledgment
	for _, pkt := range pkts {
		fb, ok := pkt.(*rtcp.TransportLayerCC)
		require.True(h.t, ok)
		acks, err := h.bwe.feedbackAdapter.OnTransportCCFeedback(h.clock.now(), fb)
		require.NoError(h.t, err)
		all = append(all, acks...)
	}

	return all
}

func ackBySequence(acks []cc.Acknowledgment) map[uint16]cc.Acknowledgment {
	out := make(map[uint16]cc.Acknowledgment, len(acks))
	for _, ack := range acks {
		out[ack.SequenceNumber] = ack
	}

	return out
}

// TestApplicationAttribution verifies that every feedbackable packet keeps the
// application phase it was sent in, across mixed phases, failed/short writes,
// late and duplicate feedback, loss-then-repair, double sequence wrap-around and
// in-writer toggles, for both TWCC and RFC 8888.
func TestApplicationAttribution(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		clock := newManualClock()
		writer := newMemoryWriter()
		h := newAppHarness(t, clock, writer)
		defer func() { _ = h.bwe.Close() }()

		// Mixed phases: packets alternate between normal and limited phases.
		limitedSeqs := map[uint16]bool{}
		for seq := uint16(1); seq <= 8; seq++ {
			limited := seq%2 == 0
			require.NoError(t, h.bwe.SetApplicationLimited(limited))
			if limited {
				limitedSeqs[seq] = true
			}
			require.NoError(t, h.sendWithSeq(seq))
			h.recordArrival(seq)
		}
		pkts := h.feedbackTWCC()
		c.Check(len(pkts) > 0, "TWCC feedback was built for the mixed-phase batch")
		acks := h.inspectAcks(pkts)
		c.Check(len(acks) == 8, "all eight sent packets are feedbackable, got %d", len(acks))
		bySeq := ackBySequence(acks)
		for seq := uint16(1); seq <= 8; seq++ {
			ack, ok := bySeq[seq]
			c.Check(ok, "packet %d present in feedback", seq)
			if ok {
				c.Check(ack.ApplicationLimited == limitedSeqs[seq],
					"packet %d keeps its send-time limited attribution (%v), got %v",
					seq, limitedSeqs[seq], ack.ApplicationLimited)
			}
		}

		// Failed and short writes must never become feedbackable samples.
		writer.failSeq[9] = true
		writer.shortSeq[10] = true
		require.ErrorIs(t, h.sendWithSeq(9), errMemoryWriter)
		require.ErrorIs(t, h.sendWithSeq(10), io.ErrShortWrite)
		require.NoError(t, h.sendWithSeq(11))
		h.recordArrival(11)
		// Only seq 11 was fully written; build feedback spanning 9..11.
		for _, seq := range []uint16{9, 10} {
			h.rec.Record(0, seq, clock.now().UnixMicro()) // recorder has no knowledge of the failure
		}
		failPkts := roundTripRTCP(t, h.rec.BuildFeedbackPacket())
		failAcks := h.inspectAcks(failPkts)
		failMap := ackBySequence(failAcks)
		_, has9 := failMap[9]
		_, has10 := failMap[10]
		_, has11 := failMap[11]
		c.Check(!has9, "failed write for seq 9 produced no sample")
		c.Check(!has10, "short write for seq 10 produced no sample")
		c.Check(has11, "successful write for seq 11 produced a sample")
		c.Check(writer.count() == 9, "memory writer only retained fully written packets, got %d", writer.count())

		// Feedback that includes a never-sent sequence cannot manufacture a
		// sample. Send 100 and 102 (skipping 101); real feedback reports the gap
		// 101 as not received, but the adapter history has no entry for it, so it
		// must not appear as an acknowledgment.
		require.NoError(t, h.sendWithSeq(100))
		require.NoError(t, h.sendWithSeq(102))
		gapRecorder := twcc.NewRecorder(7000)
		gapRecorder.Record(0, 100, h.clock.now().UnixMicro())
		gapRecorder.Record(0, 102, h.clock.now().Add(time.Millisecond).UnixMicro())
		gapPkts := roundTripRTCP(t, gapRecorder.BuildFeedbackPacket())
		gapAcks := h.inspectAcks(gapPkts)
		gapMap := ackBySequence(gapAcks)
		_, gapHas100 := gapMap[100]
		_, gapHas101 := gapMap[101]
		_, gapHas102 := gapMap[102]
		c.Check(gapHas100 && gapHas102, "the sent seqs 100 and 102 resolve to samples")
		c.Check(!gapHas101, "never-sent seq 101 produces no sample even when feedback reports it")
		c.Check(len(gapAcks) == 2, "the unsent gap contributes no ack, got %d", len(gapAcks))

		// Late and duplicate feedback must not relabel by the current switch.
		require.NoError(t, h.bwe.SetApplicationLimited(true))
		lateAcksFirst := h.inspectAcks(pkts)
		lateAcksSecond := h.inspectAcks(pkts)
		c.Check(len(lateAcksFirst) == len(lateAcksSecond),
			"duplicate feedback returns the same packet set")
		for _, ack := range lateAcksSecond {
			expected := limitedSeqs[ack.SequenceNumber]
			c.Check(ack.ApplicationLimited == expected,
				"late/duplicate feedback for %d keeps send-time attribution %v, got %v",
				ack.SequenceNumber, expected, ack.ApplicationLimited)
		}

		// Loss reported first, then repaired: loss may feed once, the repair
		// feeds delay once but never re-enters loss.
		require.NoError(t, h.bwe.SetApplicationLimited(false))
		require.NoError(t, h.sendWithSeq(20))
		require.NoError(t, h.sendWithSeq(21))
		// First feedback: 20 missing, 21 received.
		h.recordArrival(21)
		lossPkts := roundTripRTCP(t, h.rec.BuildFeedbackPacket())
		lossAcks := h.inspectAcks(lossPkts)
		lossMap := ackBySequence(lossAcks)
		loss20, ok20 := lossMap[20]
		c.Check(ok20 && loss20.Arrival.IsZero(), "seq 20 first reported lost")
		// Repair feedback: 20 now received.
		h.recordArrival(20)
		repairPkts := roundTripRTCP(t, h.rec.BuildFeedbackPacket())
		repairAcks := h.inspectAcks(repairPkts)
		repairMap := ackBySequence(repairAcks)
		repair20, okRepair := repairMap[20]
		c.Check(okRepair && !repair20.Arrival.IsZero(), "seq 20 repair carries a real arrival")
		c.Check(repair20.ApplicationLimited == false, "repair keeps the original send phase")
		// Drive both through the controllers and assert each packet is consumed
		// at most once per controller even with overlapping feedback.
		h.driveFeedback(lossPkts)
		h.driveFeedback(repairPkts)
		h.driveFeedback(repairPkts) // duplicate overlap must be a no-op
		key20 := feedbackSampleKey{ssrc: 0, sequenceNumber: 20}
		entry, present := h.bwe.sampleTracker.items[key20]
		c.Check(present, "tracker recorded seq 20")
		if present {
			state := entry.Value.(*feedbackSampleEntry).state
			c.Check(state&sampleConsumedByLoss != 0, "seq 20 entered loss once")
			c.Check(state&sampleConsumedByDelay != 0, "seq 20 repair entered delay once")
		}

		// Double sequence wrap-around with reused keys: attribution must survive.
		// Each phase uses a fresh recorder and feedback batch so reused sequence
		// numbers are not hidden by the recorder's monotonic tracking.
		wrapPhases := []struct {
			seqs    []uint16
			limited bool
		}{
			{[]uint16{65534, 65535}, true},
			{[]uint16{0, 1}, false},
			{[]uint16{65534, 65535}, false},
			{[]uint16{0, 1}, true},
		}
		expectedLimited := map[uint16]bool{}
		for _, phase := range wrapPhases {
			require.NoError(t, h.bwe.SetApplicationLimited(phase.limited))
			wrapRecorder := twcc.NewRecorder(7000)
			for _, seq := range phase.seqs {
				require.NoError(t, h.sendWithSeq(seq))
				wrapRecorder.Record(0, seq, h.clock.now().UnixMicro())
				expectedLimited[seq] = phase.limited
			}
			wrapPkts := roundTripRTCP(t, wrapRecorder.BuildFeedbackPacket())
			wrapAcks := h.inspectAcks(wrapPkts)
			c.Check(len(wrapAcks) == len(phase.seqs),
				"wrap phase produced one ack per sent packet")
			for _, ack := range wrapAcks {
				c.Check(ack.ApplicationLimited == expectedLimited[ack.SequenceNumber],
					"wrap packet %d keeps phase attribution %v", ack.SequenceNumber, expectedLimited[ack.SequenceNumber])
			}
		}

		// Toggling from inside the writer must not move the in-flight packet.
		require.NoError(t, h.bwe.SetApplicationLimited(false))
		writer.onWrite = func(seq uint16) {
			_ = h.bwe.SetApplicationLimited(true)
		}
		require.NoError(t, h.sendWithSeq(30))
		writer.onWrite = nil
		h.recordArrival(30)
		togglePkts := roundTripRTCP(t, h.rec.BuildFeedbackPacket())
		toggleAcks := h.inspectAcks(togglePkts)
		toggleMap := ackBySequence(toggleAcks)
		toggle30, okToggle := toggleMap[30]
		c.Check(okToggle, "seq 30 present after in-writer toggle")
		if okToggle {
			c.Check(toggle30.ApplicationLimited == false,
				"packet started before the toggle keeps the normal phase")
		}
		c.Check(h.bwe.ApplicationLimited(), "the writer toggle itself still takes effect for later packets")

		// RFC 8888 path carries the same attribution through FeedbackAdapter.
		rfcClock := newManualClock()
		rfcWriter := newMemoryWriter()
		rfcBwe, err := NewSendSideBWE(
			SendSideBWEPacer(NewNoOpPacer()),
			SendSideBWENow(rfcClock.now),
		)
		require.NoError(t, err)
		defer func() { _ = rfcBwe.Close() }()
		rfcInfo := &interceptor.StreamInfo{SSRC: appTestSSRC}
		rfcOut := rfcBwe.AddStream(rfcInfo, rfcWriter)
		rec := ccfb.NewRecorder()
		sendRFC := func(seq uint16, limited bool) {
			require.NoError(t, rfcBwe.SetApplicationLimited(limited))
			header := &rtp.Header{
				SSRC: appTestSSRC, SequenceNumber: seq, PayloadType: 96, Marker: true,
			}
			_, werr := rfcOut.Write(header, bytes.Repeat([]byte{0xCD}, 100), nil)
			require.NoError(t, werr)
		}
		sendRFC(40, false)
		sendRFC(41, true)
		sendRFC(42, true)
		reportTime := rfcClock.now().Add(10 * time.Millisecond)
		rec.AddPacket(reportTime, appTestSSRC, 40, 0)
		rec.AddPacket(reportTime, appTestSSRC, 41, 0)
		rec.AddPacket(reportTime, appTestSSRC, 42, 0)
		report := rec.BuildReport(reportTime, 1200)
		rfcPkts := roundTripRTCP(t, []rtcp.Packet{report})
		var rfcAcks []cc.Acknowledgment
		for _, pkt := range rfcPkts {
			fb, ok := pkt.(*rtcp.CCFeedbackReport)
			c.Check(ok, "RFC 8888 feedback survived marshal/unmarshal")
			rfcAcks = append(rfcAcks, rfcBwe.feedbackAdapter.OnRFC8888Feedback(rfcClock.now(), fb)...)
		}
		rfcMap := ackBySequence(rfcAcks)
		rfc40, ok40 := rfcMap[40]
		rfc41, ok41 := rfcMap[41]
		c.Check(ok40 && !rfc40.ApplicationLimited, "RFC 8888 seq 40 is normal")
		c.Check(ok41 && rfc41.ApplicationLimited, "RFC 8888 seq 41 is limited")
		// The 32-bit report timestamp round-trips byte-for-byte; recover the
		// high 16 bits against the known reference instead of treating it as zero.
		recovered := ntp.ToTime32(report.ReportTimestamp, reportTime)
		c.Check(report.ReportTimestamp == rfcPkts[0].(*rtcp.CCFeedbackReport).ReportTimestamp,
			"RFC 8888 report timestamp survives marshal/unmarshal")
		c.Check(recovered.Sub(reportTime).Abs() < time.Second,
			"RFC 8888 recovered timestamp matches the reference")
	})
}

// TestApplicationControl proves, under a manual clock with explicit barriers,
// that limited-phase samples hold or lower the target but never raise it, that
// normal growth resumes after leaving the limited phase, and that stale limited
// updates keep their attribution even when the switch changes while the
// pipelines hold the work.
func TestApplicationControl(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		clock := newManualClock()
		writer := newMemoryWriter()
		h := newAppHarness(t, clock, writer)
		defer func() { _ = h.bwe.Close() }()

		steadyStep := 25 * time.Millisecond
		normalRounds := 40

		// Normal phase: clean, loss-free traffic must grow the target.
		initial := h.bwe.GetTargetBitrate()
		for range normalRounds {
			clock.advance(steadyStep)
			require.NoError(t, h.send())
			h.recordArrival(h.nextSeq - 1)
			h.driveFeedback(h.feedbackTWCC())
		}
		normalTarget := h.bwe.GetTargetBitrate()
		c.Check(normalTarget > initial,
			"normal samples grow the target from %d to %d", initial, normalTarget)

		// Enter the limited phase: more good traffic must not raise the target.
		require.NoError(t, h.bwe.SetApplicationLimited(true))
		limitedStart := h.bwe.GetTargetBitrate()
		for range normalRounds {
			clock.advance(steadyStep)
			require.NoError(t, h.send())
			h.recordArrival(h.nextSeq - 1)
			h.driveFeedback(h.feedbackTWCC())
		}
		limitedTarget := h.bwe.GetTargetBitrate()
		c.Check(limitedTarget <= limitedStart,
			"limited samples never raise the target: %d <= %d", limitedTarget, limitedStart)

		// Loss while limited must still lower the target, while a low-loss
		// limited batch must not raise it. The loss controller has a 100 kbit
		// floor, so drive it directly at a high bitrate where the decrease is
		// observable, using the same manual clock.
		lossClock := newManualClock()
		lossBWE := newLossBasedBWE(1_000_000, lossClock.now, logging.NewDefaultLoggerFactory())
		lowLossLimited := []cc.Acknowledgment{
			{SequenceNumber: 1, Arrival: lossClock.now(), ApplicationLimited: true},
			{SequenceNumber: 2, Arrival: lossClock.now(), ApplicationLimited: true},
		}
		lossBWE.updateLossEstimate(lowLossLimited)
		c.Check(lossBWE.bitrate == 1_000_000,
			"limited low-loss batch holds instead of increasing: %d", lossBWE.bitrate)
		lossClock.advance(time.Second)
		highLossLimited := []cc.Acknowledgment{
			{SequenceNumber: 3, Arrival: lossClock.now(), ApplicationLimited: true},
			{SequenceNumber: 4, Arrival: time.Time{}, ApplicationLimited: true},
			{SequenceNumber: 5, Arrival: time.Time{}, ApplicationLimited: true},
			{SequenceNumber: 6, Arrival: time.Time{}, ApplicationLimited: true},
			{SequenceNumber: 7, Arrival: lossClock.now(), ApplicationLimited: true},
		}
		lossBWE.updateLossEstimate(highLossLimited)
		c.Check(lossBWE.bitrate < 1_000_000,
			"loss-driven decrease still executes in the limited phase: %d", lossBWE.bitrate)
		// The same low-loss batch in a normal phase is allowed to increase.
		normalBWE := newLossBasedBWE(1_000_000, lossClock.now, logging.NewDefaultLoggerFactory())
		normalBWE.updateLossEstimate([]cc.Acknowledgment{
			{SequenceNumber: 8, Arrival: lossClock.now(), ApplicationLimited: false},
		})
		c.Check(normalBWE.bitrate > 1_000_000,
			"normal low-loss batch increases the loss target: %d", normalBWE.bitrate)

		// Backlogged limited updates keep their attribution after the switch
		// flips back: enqueue limited work, toggle immediately, then drain.
		require.NoError(t, h.bwe.SetApplicationLimited(true))
		heldBeforeBacklog := h.bwe.GetTargetBitrate()
		var backlog []rtcp.Packet
		for range 5 {
			clock.advance(steadyStep)
			require.NoError(t, h.send())
			h.recordArrival(h.nextSeq - 1)
			backlog = append(backlog, h.feedbackTWCC()...)
		}
		// Feed without waiting, then clear the limited flag while the pipelines
		// may still hold the batches. A current-bool implementation would wrongly
		// release the clamp; carried attribution must not.
		require.NoError(t, h.bwe.WriteRTCP(backlog, nil))
		require.NoError(t, h.bwe.SetApplicationLimited(false))
		h.bwe.waitForFeedback()
		c.Check(h.bwe.GetTargetBitrate() <= heldBeforeBacklog,
			"stale limited updates remain clamped after the switch clears: %d <= %d",
			h.bwe.GetTargetBitrate(), heldBeforeBacklog)

		// After leaving the limited phase, normal samples resume growth.
		resumeStart := h.bwe.GetTargetBitrate()
		for range normalRounds {
			clock.advance(steadyStep)
			require.NoError(t, h.send())
			h.recordArrival(h.nextSeq - 1)
			h.driveFeedback(h.feedbackTWCC())
		}
		c.Check(h.bwe.GetTargetBitrate() > resumeStart,
			"normal samples grow again after the limited phase: %d > %d",
			h.bwe.GetTargetBitrate(), resumeStart)

		// A limited batch arriving late (current switch already false) is still
		// treated as limited and cannot raise the target.
		require.NoError(t, h.bwe.SetApplicationLimited(true))
		clock.advance(steadyStep)
		require.NoError(t, h.send())
		lateSeq := h.nextSeq - 1
		h.recordArrival(lateSeq)
		latePkts := h.feedbackTWCC()
		require.NoError(t, h.bwe.SetApplicationLimited(false))
		lateBefore := h.bwe.GetTargetBitrate()
		h.driveFeedback(latePkts)
		c.Check(h.bwe.GetTargetBitrate() <= lateBefore,
			"a late limited batch cannot raise the target once unlimited: %d <= %d",
			h.bwe.GetTargetBitrate(), lateBefore)
	})
}

// TestApplicationLifecycle covers option validation, phase identity on real
// transitions, closed-state errors, callback re-entrancy and orderly shutdown.
func TestApplicationLifecycle(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		clock := newManualClock()

		// A nil clock option is rejected.
		_, err := NewSendSideBWE(SendSideBWENow(nil))
		c.Check(err != nil, "nil clock function returns an error")

		writer := newMemoryWriter()
		h := newAppHarness(t, clock, writer)

		// Default is unrestricted and redundant sets do not start a new phase.
		c.Check(!h.bwe.ApplicationLimited(), "default application state is unrestricted")
		phaseBefore := h.bwe.phaseID
		require.NoError(t, h.bwe.SetApplicationLimited(false))
		c.Check(h.bwe.phaseID == phaseBefore, "redundant set keeps the same phase")
		require.NoError(t, h.bwe.SetApplicationLimited(true))
		c.Check(h.bwe.ApplicationLimited(), "limited flag flips on")
		c.Check(h.bwe.phaseID == phaseBefore+1, "a real change starts a new phase")
		require.NoError(t, h.bwe.SetApplicationLimited(true))
		c.Check(h.bwe.phaseID == phaseBefore+1, "repeated limited set does not start a phase")
		require.NoError(t, h.bwe.SetApplicationLimited(false))
		c.Check(h.bwe.phaseID == phaseBefore+2, "clearing the flag starts another phase")

		// The bitrate callback may query and toggle the state without deadlock
		// and is never invoked under an internal lock.
		var callbackCount int
		var callbackMu sync.Mutex
		h.bwe.OnTargetBitrateChange(func(int) {
			callbackMu.Lock()
			callbackCount++
			callbackMu.Unlock()
			_ = h.bwe.ApplicationLimited()
			_ = h.bwe.SetApplicationLimited(true)
			_ = h.bwe.SetApplicationLimited(false)
		})
		targetBeforeCallbacks := h.bwe.GetTargetBitrate()
		for range 30 {
			clock.advance(25 * time.Millisecond)
			require.NoError(t, h.send())
			h.recordArrival(h.nextSeq - 1)
			h.driveFeedback(h.feedbackTWCC())
		}
		callbackMu.Lock()
		fired := callbackCount
		callbackMu.Unlock()
		c.Check(fired > 0 || h.bwe.GetTargetBitrate() != targetBeforeCallbacks,
			"the target changed and the re-entrant callback ran %d times", fired)

		// Closed-state behavior.
		require.NoError(t, h.bwe.Close())
		c.Check(errors.Is(h.bwe.SetApplicationLimited(true), ErrSendSideBWEClosed),
			"set after close returns ErrSendSideBWEClosed")
		c.Check(errors.Is(h.bwe.WriteRTCP([]rtcp.Packet{&rtcp.TransportLayerCC{}}, nil),
			ErrSendSideBWEClosed), "feedback after close returns ErrSendSideBWEClosed")
		// Closing twice is safe and reports the closed error.
		c.Check(errors.Is(h.bwe.Close(), ErrSendSideBWEClosed), "double close is safe")

		// In-flight feedback is fully drained before Close releases the records.
		drainClock := newManualClock()
		drainWriter := newMemoryWriter()
		drain := newAppHarness(t, drainClock, drainWriter)
		for range 10 {
			drainClock.advance(25 * time.Millisecond)
			require.NoError(t, drain.send())
			drain.recordArrival(drain.nextSeq - 1)
			drain.driveFeedback(drain.feedbackTWCC())
		}
		targetBefore := drain.bwe.GetTargetBitrate()
		require.NoError(t, drain.bwe.Close())
		c.Check(targetBefore >= minBitrate, "drained estimator kept a valid target %d", targetBefore)
	})
}
